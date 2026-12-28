#include "server/sse_channel.hpp"
#include "server/http_protocol.hpp"
#include "server/socket_io.hpp"

#include <cerrno>
#include <fcntl.h>
#include <string>
#include <string_view>
#include <sys/socket.h>
#include <utility>

namespace camfx {

namespace {

constexpr size_t kMaxSseClients = 32;
constexpr size_t kMaxSsePendingBytes = 64 * 1024;
constexpr int kMaxSseStalls = 16;

std::string make_sse_event(const std::string& json) {
    constexpr std::string_view kPrefix = "data: ";
    constexpr std::string_view kTerminator = "\n\n";
    std::string event;
    event.reserve(kPrefix.size() + json.size() + kTerminator.size());
    event += kPrefix;
    event += json;
    event += kTerminator;
    return event;
}

enum class SendProgress {
    Complete,
    WouldBlock,
    Failed,
};

SendProgress send_nonblocking(int fd, std::string_view data, size_t& offset, int& stall_count) {
    while (offset < data.size()) {
        const ssize_t n = ::send(fd, data.data() + offset, data.size() - offset,
                                 MSG_NOSIGNAL | MSG_DONTWAIT);
        if (n > 0) {
            offset += static_cast<size_t>(n);
            stall_count = 0;
            continue;
        }
        if (n < 0 && errno == EINTR) continue;
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            ++stall_count;
            return (stall_count < kMaxSseStalls) ? SendProgress::WouldBlock : SendProgress::Failed;
        }
        return SendProgress::Failed;
    }
    return SendProgress::Complete;
}

} // namespace

SseChannel::SseChannel() {
    clients_.reserve(kMaxSseClients);
}

void SseChannel::close_client(Client& c) noexcept {
    if (c.fd.valid()) {
        ::shutdown(c.fd.get(), SHUT_RDWR);
        c.fd.reset();
    }
}

void SseChannel::reset(std::string initial_json) {
    std::lock_guard<std::mutex> lk(mu_);
    for (auto& c : clients_) close_client(c);
    clients_.clear();
    clients_.reserve(kMaxSseClients);
    latest_json_ = std::move(initial_json);
    closed_ = false;
}

std::string SseChannel::snapshot() const {
    std::lock_guard<std::mutex> lk(mu_);
    return latest_json_;
}

bool SseChannel::flush_pending_locked(int fd, Client& c) {
    switch (send_nonblocking(fd, c.pending, c.pending_offset, c.stall_count)) {
        case SendProgress::Failed: return false;
        case SendProgress::WouldBlock: return true;
        case SendProgress::Complete: break;
    }
    c.pending.clear();
    c.pending_offset = 0;
    return true;
}

bool SseChannel::send_frame_locked(int fd, Client& c, const std::string& sse_msg) {
    if (c.pending_offset < c.pending.size()) {
        if (!flush_pending_locked(fd, c)) return false;
        if (c.pending_offset < c.pending.size()) {
            c.dirty = true;
            return true;
        }
    }
    size_t sent = 0;
    switch (send_nonblocking(fd, sse_msg, sent, c.stall_count)) {
        case SendProgress::Failed: return false;
        case SendProgress::Complete:
            c.dirty = false;
            return true;
        case SendProgress::WouldBlock: break;
    }
    if (sent == 0) {
        c.dirty = true;
        return true;
    }
    const size_t rem = sse_msg.size() - sent;
    if (rem > kMaxSsePendingBytes) return false;
    c.pending.assign(sse_msg, sent, rem);
    c.pending_offset = 0;
    c.dirty = false;
    return true;
}

template <typename Keep>
void SseChannel::retain_clients_locked(Keep&& keep) {
    auto it = clients_.begin();
    while (it != clients_.end()) {
        if (keep(*it)) {
            ++it;
        } else {
            close_client(*it);
            it = clients_.erase(it);
        }
    }
}

void SseChannel::prune_disconnected_locked() {
    std::string resync_msg;
    retain_clients_locked([&](Client& c) {
        if (peer_disconnected(c.fd.get())) return false;
        if (c.pending_offset < c.pending.size() && !flush_pending_locked(c.fd.get(), c)) return false;
        if (c.pending_offset == c.pending.size() && c.dirty) {
            if (resync_msg.empty()) resync_msg = make_sse_event(latest_json_);
            return send_frame_locked(c.fd.get(), c, resync_msg);
        }
        return true;
    });
}

void SseChannel::publish(std::string json) {
    std::lock_guard<std::mutex> lk(mu_);
    latest_json_ = std::move(json);
    if (clients_.empty()) return;
    const std::string sse_msg = make_sse_event(latest_json_);
    retain_clients_locked([&](Client& c) { return send_frame_locked(c.fd.get(), c, sse_msg); });
}

SseChannel::AttachResult SseChannel::attach(int client_fd, std::string_view origin, int wake_fd,
                                            const std::atomic<bool>& running) {
    std::string init_json;
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (closed_) return AttachResult::Closed;
        if (clients_.size() + pending_attaches_ >= kMaxSseClients) {
            prune_disconnected_locked();
        }
        if (clients_.size() + pending_attaches_ >= kMaxSseClients) {
            return AttachResult::TooManyClients;
        }
        ++pending_attaches_;
        init_json = latest_json_;
    }

    struct PendingGuard {
        std::mutex& mu;
        size_t& count;
        bool active = true;
        ~PendingGuard() {
            if (active) {
                std::lock_guard<std::mutex> lk(mu);
                if (count > 0) --count;
            }
        }
    } guard{mu_, pending_attaches_};

    std::string init_payload;
    init_payload.reserve(288 + init_json.size());
    init_payload += "HTTP/1.1 200 OK\r\n"
                    "Content-Type: text/event-stream\r\n"
                    "Cache-Control: no-cache\r\n"
                    "Connection: keep-alive\r\n";
    init_payload += kNoSniffHeader;
    init_payload += kCorpSameSite;
    init_payload += kVaryOriginHeader;
    append_loopback_cors_header(init_payload, origin);
    init_payload += "\r\n";
    init_payload += "data: ";
    init_payload += init_json;
    init_payload += "\n\n";

    if (!send_all_cancellable(client_fd, init_payload, wake_fd, running)) {
        return AttachResult::Failed;
    }

    const int flags = ::fcntl(client_fd, F_GETFL, 0);
    if (flags < 0 || ::fcntl(client_fd, F_SETFL, flags | O_NONBLOCK) != 0) {
        return AttachResult::Failed;
    }

    std::lock_guard<std::mutex> lk(mu_);
    if (pending_attaches_ > 0) --pending_attaches_;
    guard.active = false;

    if (closed_) return AttachResult::Closed;
    if (peer_disconnected(client_fd)) return AttachResult::Failed;

    Client cli;
    if (latest_json_ != init_json) {
        const std::string delta_msg = make_sse_event(latest_json_);
        if (!send_frame_locked(client_fd, cli, delta_msg)) return AttachResult::Failed;
    }

    if (clients_.size() >= kMaxSseClients) prune_disconnected_locked();
    if (clients_.size() >= kMaxSseClients) return AttachResult::Failed;

    cli.fd = ScopedFd(client_fd);
    clients_.push_back(std::move(cli));
    return AttachResult::Attached;
}

void SseChannel::prune_disconnected() {
    std::lock_guard<std::mutex> lk(mu_);
    prune_disconnected_locked();
}

void SseChannel::close_all() {
    std::lock_guard<std::mutex> lk(mu_);
    closed_ = true;
    for (auto& c : clients_) close_client(c);
    clients_.clear();
}

size_t SseChannel::client_count() const {
    std::lock_guard<std::mutex> lk(mu_);
    return clients_.size();
}

} // namespace camfx
