#include "server/stream_server.hpp"
#include "core/format_utils.hpp"
#include "server/socket_io.hpp"
#include "server/web/camera_page.hpp"
#include "server/web/help_page.hpp"

#include <algorithm>
#include <arpa/inet.h>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <exception>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <new>
#include <optional>
#include <poll.h>
#include <string>
#include <string_view>
#include <sys/eventfd.h>
#include <sys/socket.h>
#include <sys/uio.h>
#include <system_error>
#include <unistd.h>
#include <utility>

namespace camfx {

namespace {

constexpr size_t kMaxHttpHeaderBytes = 8192;
constexpr size_t kHttpWorkerCount = 8;
constexpr size_t kMaxPendingHttpClients = 32;
constexpr int kListenBacklog = 32;
constexpr int kMinTcpPort = 1;
constexpr int kMaxTcpPort = 65535;
constexpr auto kMaintenanceInterval = std::chrono::milliseconds(150);
constexpr auto kAcceptErrorBackoff = std::chrono::milliseconds(20);
constexpr auto kFdExhaustionBackoff = std::chrono::milliseconds(50);
constexpr int kMinSnapshotWaitMs = 50;
constexpr int kMaxSnapshotWaitMs = 60'000;

constexpr std::string_view kDefaultInfoJson = R"({"ok":true,"effects":[]})";
constexpr std::string_view kInitialStateJson = "{}";
constexpr size_t kMaxControlNumberLen = 32;

std::string errno_message(std::string_view what, int err_no) {
    return std::string(what) + " failed: " + std::generic_category().message(err_no);
}

std::string bind_error_message(const ServerConfig& cfg, int err_no) {
    return errno_message("bind(" + cfg.host + ":" + std::to_string(cfg.port) + ")", err_no);
}

bool is_ipv4_loopback(in_addr addr) {
    return (ntohl(addr.s_addr) & 0xFF000000u) == 0x7F000000u;
}

bool is_ipv4_any(in_addr addr) {
    return addr.s_addr == htonl(INADDR_ANY);
}

bool ipv4_binds_overlap(in_addr a, in_addr b) {
    return a.s_addr == b.s_addr || is_ipv4_any(a) || is_ipv4_any(b);
}

bool probe_ipv4_bindable(in_addr addr, const ServerConfig& cfg, std::string& err) {
    ScopedFd probe_sock(::socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0));
    if (!probe_sock.valid()) {
        err = errno_message("socket()", errno);
        return false;
    }
    sockaddr_in probe_addr{};
    probe_addr.sin_family = AF_INET;
    probe_addr.sin_addr = addr;
    probe_addr.sin_port = 0;
    if (::bind(probe_sock.get(), reinterpret_cast<sockaddr*>(&probe_addr), sizeof(probe_addr)) != 0) {
        err = bind_error_message(cfg, errno);
        return false;
    }
    return true;
}

bool parse_listen_address(const ServerConfig& cfg, sockaddr_in& addr) {
    addr = {};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(static_cast<uint16_t>(cfg.port));
    return cfg.host.find('\0') == std::string::npos &&
           ::inet_pton(AF_INET, cfg.host.c_str(), &addr.sin_addr) == 1;
}

ScopedFd bind_listening_socket(const sockaddr_in& addr, const ServerConfig& cfg, std::string& err) {
    ScopedFd listen_sock(::socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0));
    if (!listen_sock.valid()) {
        err = errno_message("socket()", errno);
        return ScopedFd{};
    }
    const int reuse_addr = 1;
    (void)::setsockopt(listen_sock.get(), SOL_SOCKET, SO_REUSEADDR, &reuse_addr, sizeof(reuse_addr));

    if (::bind(listen_sock.get(), reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) != 0) {
        err = bind_error_message(cfg, errno);
        return ScopedFd{};
    }
    if (::listen(listen_sock.get(), kListenBacklog) != 0) {
        err = errno_message("listen()", errno);
        return ScopedFd{};
    }
    return listen_sock;
}

bool is_transient_accept_error(int err_no) {
    return err_no == EINTR || err_no == EAGAIN || err_no == EWOULDBLOCK || err_no == ECONNABORTED;
}

bool is_fd_exhaustion_error(int err_no) {
    return err_no == EMFILE || err_no == ENFILE;
}

bool is_head_request_prefix(std::string_view raw) {
    return raw.starts_with("HEAD ");
}

bool parse_unit_float(std::string_view v, float& out) {
    if (v.empty() || v.size() > kMaxControlNumberLen) return false;
    size_t i = (v[0] == '-') ? 1 : 0;
    size_t digits = 0;
    size_t dots = 0;
    for (; i < v.size(); ++i) {
        if (v[i] >= '0' && v[i] <= '9') ++digits;
        else if (v[i] == '.') ++dots;
        else return false;
    }
    if (digits == 0 || dots > 1) return false;
    float parsed = 0.0f;
    const auto res = std::from_chars(v.data(), v.data() + v.size(), parsed, std::chars_format::fixed);
    if (res.ec != std::errc{} || res.ptr != v.data() + v.size()) return false;
    if (!(parsed >= 0.0f && parsed <= 1.0f)) return false;
    out = (parsed == 0.0f) ? 0.0f : parsed;
    return true;
}

bool set_name(std::optional<std::string>& f, std::string_view v) {
    if (f || !is_name_token(v)) return false;
    f = std::string(v);
    return true;
}

bool set_bool(std::optional<bool>& f, std::string_view v) {
    bool b = false;
    if (f || !parse_strict_bool01(v, b)) return false;
    f = b;
    return true;
}

bool set_unit_float(std::optional<float>& f, std::string_view v) {
    float x = 0.0f;
    if (f || !parse_unit_float(v, x)) return false;
    f = x;
    return true;
}

bool set_palette(std::optional<int>& f, std::string_view v) {
    int p = -1;
    if (f || !parse_strict_int(v, p) || p < 0 || p > 7) return false;
    f = p;
    return true;
}

bool set_control_param(ControlRequest& req, std::string_view key, std::string_view value) {
    if (key == "effect") return set_name(req.effect, value);
    if (key == "fx") return set_bool(req.fx_enabled, value);
    if (key == "strength") return set_unit_float(req.strength, value);
    if (key == "param1") return set_unit_float(req.param1, value);
    if (key == "param2") return set_unit_float(req.param2, value);
    if (key == "param3") return set_unit_float(req.param3, value);
    if (key == "palette") return set_palette(req.palette, value);
    if (key == "mirror") return set_bool(req.mirror, value);
    if (key == "reset") return set_bool(req.reset_state, value);
    if (key == "blink") return set_bool(req.blink_enabled, value);
    if (key == "blink_mode") return set_name(req.blink_mode, value);
    if (key == "wink_left") return set_name(req.wink_left, value);
    if (key == "wink_right") return set_name(req.wink_right, value);
    if (key == "blink_test") return set_name(req.blink_test, value);
    return false;
}

void merge_control_request(ControlRequest& into, ControlRequest&& from) {
    if (from.effect) into.effect = std::move(from.effect);
    if (from.fx_enabled) into.fx_enabled = from.fx_enabled;
    if (from.strength) into.strength = from.strength;
    if (from.param1) into.param1 = from.param1;
    if (from.param2) into.param2 = from.param2;
    if (from.param3) into.param3 = from.param3;
    if (from.palette) into.palette = from.palette;
    if (from.mirror) into.mirror = from.mirror;
    if (from.reset_state && *from.reset_state) into.reset_state = true;
    if (from.blink_enabled) into.blink_enabled = from.blink_enabled;
    if (from.blink_mode) into.blink_mode = std::move(from.blink_mode);
    if (from.wink_left) into.wink_left = std::move(from.wink_left);
    if (from.wink_right) into.wink_right = std::move(from.wink_right);
    if (from.blink_test) into.blink_test = std::move(from.blink_test);
}

} // namespace

bool parse_control_query(std::string_view query, ControlRequest& out) {
    ControlRequest parsed;
    const bool ok = for_each_query_param(query, [&](std::string_view key, std::string_view value) {
        return set_control_param(parsed, key, value);
    });
    if (!ok || !parsed.any()) return false;
    out = std::move(parsed);
    return true;
}

StreamServer::~StreamServer() {
    stop();
}

bool StreamServer::open_listen_socket(const ServerConfig& cfg, ScopedFd& out_sock, std::string& err) {
    out_sock.reset();
    if (cfg.port < kMinTcpPort || cfg.port > kMaxTcpPort) {
        err = "Invalid port (expected 1..65535): " + std::to_string(cfg.port);
        return false;
    }
    sockaddr_in addr{};
    if (!parse_listen_address(cfg, addr)) {
        err = "Invalid bind IPv4 address: " + cfg.host;
        return false;
    }

    const bool was_running = (listen_fd_ >= 0 || running_.load(std::memory_order_acquire));
    in_addr running_addr{};
    const bool has_running_addr =
        was_running && (::inet_pton(AF_INET, cfg_.host.c_str(), &running_addr) == 1);
    const bool overlapping =
        has_running_addr && cfg.port == cfg_.port && ipv4_binds_overlap(addr.sin_addr, running_addr);
    if (overlapping) {
        if (is_ipv4_any(running_addr) && !is_ipv4_any(addr.sin_addr) &&
            !is_ipv4_loopback(addr.sin_addr) && !probe_ipv4_bindable(addr.sin_addr, cfg, err)) {
            return false;
        }
        stop();
    }

    ScopedFd listen_sock = bind_listening_socket(addr, cfg, err);
    if (!listen_sock.valid()) return false;
    if (!overlapping) stop();

    out_sock = std::move(listen_sock);
    return true;
}

bool StreamServer::start(const ServerConfig& cfg, std::string& err) {
    ScopedFd wake_sock(::eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC));
    if (!wake_sock.valid()) {
        err = errno_message("eventfd()", errno);
        return false;
    }
    ScopedFd listen_sock;
    if (!open_listen_socket(cfg, listen_sock, err)) return false;

    cfg_ = cfg;
    {
        std::lock_guard<std::mutex> lk(control_mu_);
        pending_control_ = ControlRequest{};
        control_pending_ = false;
    }
    state_sse_.reset(std::string(kInitialStateJson));
    mjpeg_.reset();

    listen_fd_ = listen_sock.release();
    wake_fd_ = wake_sock.release();

    {
        std::lock_guard<std::mutex> lk(http_queue_mu_);
        http_stopping_ = false;
    }
    running_.store(true, std::memory_order_release);

    try {
        http_workers_.reserve(kHttpWorkerCount);
        for (size_t i = 0; i < kHttpWorkerCount; ++i) {
            http_workers_.emplace_back(&StreamServer::http_worker_loop, this);
        }
        accept_thread_ = std::thread(&StreamServer::accept_loop, this);
    } catch (const std::exception& e) {
        stop();
        err = std::string("Failed to start server threads: ") + e.what();
        return false;
    }
    return true;
}

void StreamServer::stop() {
    running_.store(false, std::memory_order_release);
    {
        std::lock_guard<std::mutex> lk(http_queue_mu_);
        http_stopping_ = true;
    }
    http_queue_cv_.notify_all();
    state_sse_.close_all();

    if (wake_fd_ >= 0) {
        const uint64_t one = 1;
        const ssize_t wr = ::write(wake_fd_, &one, sizeof(one));
        (void)wr;
    }
    if (listen_fd_ >= 0) {
        ::shutdown(listen_fd_, SHUT_RDWR);
    }

    mjpeg_.close_all();

    if (accept_thread_.joinable()) accept_thread_.join();
    for (auto& w : http_workers_) {
        if (w.joinable()) w.join();
    }
    http_workers_.clear();

    {
        std::lock_guard<std::mutex> lk(http_queue_mu_);
        http_client_queue_.clear();
    }
    if (listen_fd_ >= 0) {
        ::close(listen_fd_);
        listen_fd_ = -1;
    }
    if (wake_fd_ >= 0) {
        ::close(wake_fd_);
        wake_fd_ = -1;
    }
}

bool StreamServer::wants_video_frame() const {
    return running_.load(std::memory_order_acquire) && mjpeg_.wants_frame();
}

void StreamServer::publish_video(std::vector<uint8_t> jpeg) {
    if (!running_.load(std::memory_order_acquire) || jpeg.empty()) return;
    mjpeg_.publish(std::move(jpeg));
}

void StreamServer::set_info_json(std::string json) {
    std::lock_guard<std::mutex> lk(info_mu_);
    info_json_ = std::move(json);
}

void StreamServer::publish_state(std::string json) {
    if (!running_.load(std::memory_order_acquire) || json.empty()) return;
    for (char& c : json) {
        if (c == '\n' || c == '\r') c = ' ';
    }
    state_sse_.publish(std::move(json));
}

bool StreamServer::take_control(ControlRequest& out) {
    std::lock_guard<std::mutex> lk(control_mu_);
    if (!control_pending_) return false;
    out = std::move(pending_control_);
    pending_control_ = ControlRequest{};
    control_pending_ = false;
    return true;
}

std::string StreamServer::base_url() const {
    return "http://" + cfg_.host + ":" + std::to_string(cfg_.port) + "/";
}

std::string StreamServer::status_json() const {
    std::lock_guard<std::mutex> lk(info_mu_);
    return info_json_.empty() ? std::string(kDefaultInfoJson) : info_json_;
}

void StreamServer::run_maintenance() {
    try { mjpeg_.reap_finished(); } catch (const std::bad_alloc&) {}
    try { state_sse_.prune_disconnected(); } catch (const std::bad_alloc&) {}
}

void StreamServer::enqueue_http_client(ScopedFd client_fd) {
    bool queued = false;
    try {
        std::lock_guard<std::mutex> lk(http_queue_mu_);
        if (!http_stopping_ && http_client_queue_.size() < kMaxPendingHttpClients) {
            http_client_queue_.push_back(std::move(client_fd));
            queued = true;
        }
    } catch (const std::bad_alloc&) {}
    if (queued) http_queue_cv_.notify_one();
}

void StreamServer::accept_loop() {
    auto last_maintenance = std::chrono::steady_clock::now();
    bool poll_wake_fd = (wake_fd_ >= 0);

    while (running_.load(std::memory_order_acquire)) {
        const auto now = std::chrono::steady_clock::now();
        if (now - last_maintenance >= kMaintenanceInterval) {
            run_maintenance();
            last_maintenance = now;
        }

        pollfd pfds[2]{};
        pfds[0].fd = listen_fd_;
        pfds[0].events = POLLIN;
        nfds_t nfds = 1;
        if (poll_wake_fd && wake_fd_ >= 0) {
            pfds[1].fd = wake_fd_;
            pfds[1].events = POLLIN;
            nfds = 2;
        }

        const int pr = ::poll(pfds, nfds, static_cast<int>(kMaintenanceInterval.count()));
        if (pr < 0) {
            if (errno == EINTR) continue;
            if (!running_.load(std::memory_order_acquire)) break;
            std::this_thread::sleep_for(kAcceptErrorBackoff);
            continue;
        }
        if (pr == 0) continue;
        if (nfds == 2 && (pfds[1].revents & (POLLIN | POLLERR | POLLHUP | POLLNVAL))) {
            if (!running_.load(std::memory_order_acquire)) break;
            if (pfds[1].revents & (POLLERR | POLLHUP | POLLNVAL)) poll_wake_fd = false;
        }
        if (pfds[0].revents & (POLLERR | POLLHUP | POLLNVAL)) {
            if (!running_.load(std::memory_order_acquire)) break;
            std::this_thread::sleep_for(kAcceptErrorBackoff);
            continue;
        }
        if (!(pfds[0].revents & POLLIN)) continue;

        const int cfd = ::accept4(listen_fd_, nullptr, nullptr, SOCK_CLOEXEC);
        if (cfd < 0) {
            const int accept_errno = errno;
            if (is_transient_accept_error(accept_errno)) continue;
            if (is_fd_exhaustion_error(accept_errno)) {
                run_maintenance();
                std::this_thread::sleep_for(kFdExhaustionBackoff);
            } else {
                if (!running_.load(std::memory_order_acquire)) break;
                std::this_thread::sleep_for(kAcceptErrorBackoff);
            }
            continue;
        }
        enqueue_http_client(ScopedFd(cfd));
    }
}

void StreamServer::http_worker_loop() {
    while (true) {
        ScopedFd client_fd;
        {
            std::unique_lock<std::mutex> lk(http_queue_mu_);
            http_queue_cv_.wait(lk, [&] {
                return http_stopping_ || !http_client_queue_.empty();
            });
            if (http_stopping_) break;
            client_fd = std::move(http_client_queue_.front());
            http_client_queue_.pop_front();
        }
        const int nodelay = 1;
        (void)::setsockopt(client_fd.get(), IPPROTO_TCP, TCP_NODELAY, &nodelay, sizeof(nodelay));
        try {
            handle_client(std::move(client_fd));
        } catch (const std::bad_alloc&) {}
    }
}

StreamServer::HttpReadStatus StreamServer::read_http_request(int client_fd, std::string& out) const {
    out.clear();
    out.reserve(1024);

    constexpr auto kFirstByteTimeout = std::chrono::milliseconds(500);
    constexpr auto kTotalTimeout = std::chrono::milliseconds(2000);
    const auto start = std::chrono::steady_clock::now();
    const auto first_byte_deadline = start + kFirstByteTimeout;
    const auto total_deadline = start + kTotalTimeout;

    char chunk[1024];
    while (running_.load(std::memory_order_acquire)) {
        const auto active_deadline = out.empty() ? first_byte_deadline : total_deadline;
        const SendContext read_ctx{wake_fd_, running_, active_deadline};
        const PollWaitStatus wait_status = wait_fd_until(client_fd, POLLIN, read_ctx);
        if (wait_status == PollWaitStatus::Retry) continue;
        if (wait_status != PollWaitStatus::Ready) return HttpReadStatus::ClosedOrTimeout;

        const size_t space = kMaxHttpHeaderBytes - out.size();
        const size_t to_read = std::min(space, sizeof(chunk));
        ssize_t n = 0;
        do {
            n = ::recv(client_fd, chunk, to_read, MSG_DONTWAIT);
        } while (n < 0 && errno == EINTR);

        if (n < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK) continue;
            return HttpReadStatus::ClosedOrTimeout;
        }
        if (n == 0) {
            return out.empty() ? HttpReadStatus::ClosedOrTimeout : HttpReadStatus::Malformed;
        }

        const size_t prev_len = out.size();
        out.append(chunk, static_cast<size_t>(n));
        const size_t search_from = (prev_len >= 3) ? (prev_len - 3) : 0;
        if (out.find("\r\n\r\n", search_from) != std::string::npos) return HttpReadStatus::Ok;
        if (out.size() >= kMaxHttpHeaderBytes) return HttpReadStatus::HeadersTooLarge;
    }
    return HttpReadStatus::ClosedOrTimeout;
}

void StreamServer::send_http_response(int fd, const HttpResponseSpec& resp) const {
    std::string hdr;
    hdr.reserve(320);
    hdr += "HTTP/1.1 ";
    hdr += resp.status;
    if (!resp.no_content) {
        hdr += "\r\nContent-Type: ";
        hdr += resp.content_type;
        hdr += "\r\nContent-Length: ";
        hdr += std::to_string(resp.body.size());
    }
    hdr += "\r\nCache-Control: no-store, no-cache\r\n";
    hdr += kNoSniffHeader;
    hdr += kVaryOriginHeader;
    append_loopback_cors_header(hdr, resp.origin);
    hdr += resp.extra_headers;
    hdr += "Connection: close\r\n\r\n";

    const bool omit_body = resp.head_only || resp.no_content;
    const SendContext ctx{wake_fd_, running_, std::chrono::steady_clock::now() + kSocketSendTimeout};
    iovec iov[2]{
        {const_cast<char*>(hdr.data()), hdr.size()},
        {const_cast<char*>(resp.body.data()), (omit_body ? 0 : resp.body.size())},
    };
    const size_t iov_count = (!omit_body && !resp.body.empty()) ? 2 : 1;
    if (send_iov_all_until(fd, iov, iov_count, ctx)) {
        graceful_close_http_socket(fd, running_);
    }
}

void StreamServer::send_options_response(int fd, std::string_view origin) const {
    std::string hdr;
    hdr.reserve(256);
    hdr += "HTTP/1.1 204 No Content\r\n"
           "Allow: GET, POST, OPTIONS\r\n"
           "Access-Control-Allow-Methods: GET, POST, OPTIONS\r\n"
           "Cache-Control: no-store, no-cache\r\n";
    hdr += kNoSniffHeader;
    hdr += kVaryOriginHeader;
    append_loopback_cors_header(hdr, origin);
    hdr += "Connection: close\r\n\r\n";
    if (send_all_cancellable(fd, hdr, wake_fd_, running_)) {
        graceful_close_http_socket(fd, running_);
    }
}

void StreamServer::send_method_not_allowed(int fd, std::string_view allow_header,
                                           std::string_view origin, bool head_only,
                                           std::string_view extra_headers) const {
    std::string extra = "Allow: ";
    extra += allow_header;
    extra += "\r\n";
    extra += extra_headers;
    send_http_response(fd, {.status = "405 Method Not Allowed",
                            .content_type = "text/plain",
                            .body = "Method Not Allowed",
                            .origin = origin,
                            .extra_headers = extra,
                            .head_only = head_only});
}

void StreamServer::send_bad_request(int fd, bool head_only) const {
    send_http_response(fd, {.status = "400 Bad Request",
                            .content_type = "text/plain",
                            .body = "Bad Request",
                            .head_only = head_only});
}

void StreamServer::send_cross_origin_forbidden(int fd, std::string_view extra_headers,
                                               bool head_only) const {
    send_http_response(fd, {.status = "403 Forbidden",
                            .content_type = "application/json",
                            .body = R"({"ok":false,"error":"cross_origin_forbidden"})",
                            .origin = {},
                            .extra_headers = extra_headers,
                            .head_only = head_only});
}

bool StreamServer::is_camera_page_target(std::string_view target) const {
    if (target == "/" || target == "/camera" || target == "/camera.html") return true;
    constexpr std::string_view kPrefix = "/camera/";
    if (!target.starts_with(kPrefix)) return false;
    const std::string_view fx = target.substr(kPrefix.size());
    return std::find(cfg_.camera_effects.begin(), cfg_.camera_effects.end(), fx) != cfg_.camera_effects.end();
}

bool parse_url_control_params(std::string_view target, std::string_view query, ControlRequest& out) {
    ControlRequest parsed;
    constexpr std::string_view kCamPrefix = "/camera/";
    if (target.starts_with(kCamPrefix)) {
        const std::string_view path_fx = target.substr(kCamPrefix.size());
        if (is_name_token(path_fx)) {
            parsed.effect = std::string(path_fx);
        }
    }
    bool query_effect_seen = false;
    (void)for_each_query_param(query, [&](std::string_view key, std::string_view value) {
        if (key == "effect") {
            // Query ?effect=... overrides path /camera/<effect>; first valid query effect wins
            // consistently with set_control_param's first-win semantics for other keys.
            if (!query_effect_seen && is_name_token(value)) {
                parsed.effect = std::string(value);
                query_effect_seen = true;
            }
        } else {
            // Ignore unknown/page-only keys (fit, flip, debug, t, ...) and malformed values.
            (void)set_control_param(parsed, key, value);
        }
        return true;
    });
    if (!parsed.any()) return false;
    out = std::move(parsed);
    return true;
}

void StreamServer::apply_url_control_params(const HttpRequestContext& req) {
    if (!req.is_get || !req.get_control_allowed) return;
    ControlRequest parsed;
    if (!parse_url_control_params(req.line.target, req.line.query, parsed)) return;
    std::lock_guard<std::mutex> lk(control_mu_);
    merge_control_request(pending_control_, std::move(parsed));
    control_pending_ = true;
}

StreamServer::RouteOutcome StreamServer::handle_page_route(int fd, const HttpRequestContext& req) {
    const bool is_help = (req.line.target == "/help");
    if (!is_help && !is_camera_page_target(req.line.target)) return RouteOutcome::NotMatched;
    if (!req.is_get && !req.is_head) {
        send_method_not_allowed(fd, "GET, HEAD", req.cors_origin, req.is_head);
        return RouteOutcome::Responded;
    }
    if (!is_help && !req.origin_allowed) {
        send_cross_origin_forbidden(fd, kPageSecurityHeaders, req.is_head);
        return RouteOutcome::Responded;
    }
    if (!is_help) {
        apply_url_control_params(req);
    }
    send_http_response(fd, {.status = "200 OK",
                            .content_type = "text/html; charset=utf-8",
                            .body = is_help ? kHelpPageHtml : kCameraPageHtml,
                            .origin = req.cors_origin,
                            .extra_headers = kPageSecurityHeaders,
                            .head_only = req.is_head});
    return RouteOutcome::Responded;
}

StreamServer::RouteOutcome StreamServer::handle_video_route(int fd, const HttpRequestContext& req) {
    const std::string_view target = req.line.target;
    if (target != "/video" && target != "/stream" && target != "/camera.mjpg") {
        return RouteOutcome::NotMatched;
    }
    if (!req.is_get) {
        send_method_not_allowed(fd, "GET", req.cors_origin, req.is_head, kCorpSameSite);
        return RouteOutcome::Responded;
    }
    if (!req.origin_allowed) {
        send_cross_origin_forbidden(fd, kCorpSameSite, false);
        return RouteOutcome::Responded;
    }
    const auto attach = mjpeg_.attach_stream(fd, req.cors_origin, wake_fd_);
    if (attach == MjpegChannel::AttachResult::Attached) {
        apply_url_control_params(req);
        return RouteOutcome::OwnershipTransferred;
    }
    if (attach == MjpegChannel::AttachResult::Closed) return RouteOutcome::Responded;
    send_http_response(fd, {.status = "503 Service Unavailable",
                            .content_type = "text/plain",
                            .body = (attach == MjpegChannel::AttachResult::TooManyClients)
                                        ? "Too many video clients"
                                        : "Unable to start video stream",
                            .origin = req.cors_origin,
                            .extra_headers = kCorpSameSite});
    return RouteOutcome::Responded;
}

StreamServer::RouteOutcome StreamServer::handle_snapshot_route(int fd, const HttpRequestContext& req) {
    if (req.line.target != "/snapshot.jpg") return RouteOutcome::NotMatched;
    if (!req.is_get && !req.is_head) {
        send_method_not_allowed(fd, "GET, HEAD", req.cors_origin, req.is_head, kCorpSameSite);
        return RouteOutcome::Responded;
    }
    if (!req.origin_allowed) {
        send_cross_origin_forbidden(fd, kCorpSameSite, req.is_head);
        return RouteOutcome::Responded;
    }
    apply_url_control_params(req);
    const auto jpg = mjpeg_.wait_snapshot(std::chrono::milliseconds(
        std::clamp(cfg_.snapshot_wait_ms, kMinSnapshotWaitMs, kMaxSnapshotWaitMs)));
    if (!running_.load(std::memory_order_acquire)) return RouteOutcome::Responded;

    if (jpg && !jpg->empty()) {
        const std::string_view jpg_view(reinterpret_cast<const char*>(jpg->data()), jpg->size());
        send_http_response(fd, {.status = "200 OK",
                                .content_type = "image/jpeg",
                                .body = jpg_view,
                                .origin = req.cors_origin,
                                .extra_headers = kCorpSameSite,
                                .head_only = req.is_head});
    } else {
        send_http_response(fd, {.status = "503 Service Unavailable",
                                .content_type = "text/plain",
                                .body = "No video frame available yet",
                                .origin = req.cors_origin,
                                .extra_headers = kCorpSameSite,
                                .head_only = req.is_head});
    }
    return RouteOutcome::Responded;
}

StreamServer::RouteOutcome StreamServer::handle_sse_route(int fd, const HttpRequestContext& req,
                                                          SseChannel& channel) {
    if (!req.is_get) {
        send_method_not_allowed(fd, "GET", req.cors_origin, req.is_head, kCorpSameSite);
        return RouteOutcome::Responded;
    }
    if (!req.origin_allowed) {
        send_cross_origin_forbidden(fd, kCorpSameSite, false);
        return RouteOutcome::Responded;
    }
    const auto attach = channel.attach(fd, req.cors_origin, wake_fd_, running_);
    if (attach == SseChannel::AttachResult::Attached) return RouteOutcome::OwnershipTransferred;
    if (attach == SseChannel::AttachResult::TooManyClients) {
        send_http_response(fd, {.status = "503 Service Unavailable",
                                .content_type = "text/plain",
                                .body = "Too many event clients",
                                .origin = req.cors_origin,
                                .extra_headers = kCorpSameSite});
    }
    return RouteOutcome::Responded;
}

StreamServer::RouteOutcome StreamServer::handle_state_route(int fd, const HttpRequestContext& req) const {
    if (!req.is_get && !req.is_head) {
        send_method_not_allowed(fd, "GET, HEAD", req.cors_origin, req.is_head, kCorpSameSite);
        return RouteOutcome::Responded;
    }
    if (!req.origin_allowed) {
        send_cross_origin_forbidden(fd, kCorpSameSite, req.is_head);
        return RouteOutcome::Responded;
    }
    const std::string body = state_sse_.snapshot();
    send_http_response(fd, {.status = "200 OK",
                            .content_type = "application/json",
                            .body = body,
                            .origin = req.cors_origin,
                            .extra_headers = kCorpSameSite,
                            .head_only = req.is_head});
    return RouteOutcome::Responded;
}

StreamServer::RouteOutcome StreamServer::handle_api_route(int fd, const HttpRequestContext& req) {
    const std::string_view target = req.line.target;
    if (target == "/health" || target == "/api/status") {
        if (!req.is_get && !req.is_head) {
            send_method_not_allowed(fd, "GET, HEAD", req.cors_origin, req.is_head);
            return RouteOutcome::Responded;
        }
        const std::string body = status_json();
        send_http_response(fd, {.status = "200 OK",
                                .content_type = "application/json",
                                .body = body,
                                .origin = req.cors_origin,
                                .head_only = req.is_head});
        return RouteOutcome::Responded;
    }
    if (target == "/api/state") return handle_state_route(fd, req);
    if (target == "/api/events") return handle_sse_route(fd, req, state_sse_);
    return handle_control_api_route(fd, req);
}

StreamServer::RouteOutcome StreamServer::handle_control_api_route(int fd, const HttpRequestContext& req) {
    if (req.line.target != "/api/control") return RouteOutcome::NotMatched;
    if (!req.is_post) {
        send_method_not_allowed(fd, "POST", req.cors_origin, req.is_head, kCorpSameSite);
        return RouteOutcome::Responded;
    }
    if (!req.origin_allowed) {
        send_cross_origin_forbidden(fd, kCorpSameSite, false);
        return RouteOutcome::Responded;
    }
    ControlRequest parsed;
    if (!parse_control_query(req.line.query, parsed)) {
        send_http_response(fd, {.status = "400 Bad Request",
                                .content_type = "application/json",
                                .body = R"({"ok":false,"error":"invalid_control_params"})",
                                .origin = req.cors_origin,
                                .extra_headers = kCorpSameSite});
        return RouteOutcome::Responded;
    }
    {
        std::lock_guard<std::mutex> lk(control_mu_);
        merge_control_request(pending_control_, std::move(parsed));
        control_pending_ = true;
    }
    send_http_response(fd, {.status = "204 No Content",
                            .origin = req.cors_origin,
                            .extra_headers = kCorpSameSite,
                            .no_content = true});
    return RouteOutcome::Responded;
}

void StreamServer::handle_client(ScopedFd fd) {
    std::string raw_req;
    const HttpReadStatus read_status = read_http_request(fd.get(), raw_req);
    if (read_status == HttpReadStatus::ClosedOrTimeout) return;
    if (read_status == HttpReadStatus::HeadersTooLarge) {
        send_http_response(fd.get(), {.status = "431 Request Header Fields Too Large",
                                      .content_type = "text/plain",
                                      .body = "Request Header Fields Too Large",
                                      .head_only = is_head_request_prefix(raw_req)});
        return;
    }
    if (read_status == HttpReadStatus::Malformed) {
        send_bad_request(fd.get(), is_head_request_prefix(raw_req));
        return;
    }
    const size_t hdr_end = raw_req.find("\r\n\r\n");
    if (hdr_end == std::string::npos) {
        send_bad_request(fd.get(), is_head_request_prefix(raw_req));
        return;
    }
    const std::string_view header_block(raw_req.data(), hdr_end + 2);

    HttpRequestContext req{};
    if (!parse_http_request_line(header_block, req.line) ||
        !validate_http_header_block(header_block)) {
        send_bad_request(fd.get(), is_head_request_prefix(raw_req));
        return;
    }

    const HostHeader host = extract_host_header(header_block);
    const OriginHeader origin = extract_origin_header(header_block);
    const std::string_view sec_fetch_site = extract_sec_fetch_site(header_block);
    req.is_get = (req.line.method == "GET");
    req.is_head = (req.line.method == "HEAD");
    req.is_post = (req.line.method == "POST");

    if (host.duplicate || (!host.present && req.line.version == "HTTP/1.1")) {
        send_bad_request(fd.get(), req.is_head);
        return;
    }
    if (host.present && !is_allowed_host(host.value, cfg_.host, cfg_.port)) {
        send_http_response(fd.get(), {.status = "403 Forbidden",
                                      .content_type = "text/plain",
                                      .body = "Forbidden",
                                      .head_only = req.is_head});
        return;
    }

    req.origin_allowed = is_allowed_origin_for_request(origin, sec_fetch_site, host.value, cfg_);
    req.get_control_allowed =
        is_allowed_get_control_mutation(origin, sec_fetch_site, host.value, cfg_.host, cfg_.port);
    req.cors_origin = req.origin_allowed ? origin.value : std::string_view{};

    if (req.line.method == "OPTIONS") {
        send_options_response(fd.get(), req.cors_origin);
        return;
    }

    auto dispatch = [&](RouteOutcome outcome) -> bool {
        if (outcome == RouteOutcome::OwnershipTransferred) {
            fd.release();
            return true;
        }
        return outcome == RouteOutcome::Responded;
    };

    if (dispatch(handle_page_route(fd.get(), req))) return;
    if (dispatch(handle_video_route(fd.get(), req))) return;
    if (dispatch(handle_snapshot_route(fd.get(), req))) return;
    if (dispatch(handle_api_route(fd.get(), req))) return;

    send_http_response(fd.get(), {.status = "404 Not Found",
                                  .content_type = "text/plain",
                                  .body = "Not Found",
                                  .origin = req.cors_origin,
                                  .head_only = req.is_head});
}

} // namespace camfx
