#include "effects/effect_registry.hpp"
#include "server/http_protocol.hpp"
#include "server/stream_server.hpp"
#include "test_utils.hpp"

#include <arpa/inet.h>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstring>
#include <iostream>
#include <netinet/in.h>
#include <poll.h>
#include <string>
#include <string_view>
#include <sys/socket.h>
#include <thread>
#include <unistd.h>
#include <vector>

namespace {

int g_failures = 0;

void check(bool cond, const char* expr, int line) {
    if (!cond) {
        std::cerr << "FAIL [server_test.cpp:" << line << "]: " << expr << "\n";
        ++g_failures;
    }
}

#define CHECK(expr) check((expr), #expr, __LINE__)

int pick_ephemeral_port() {
    return camfx::test_utils::pick_ephemeral_port(-1);
}

int connect_local(int port) {
    int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = htons(static_cast<uint16_t>(port));
    if (::connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
        ::close(fd);
        return -1;
    }
    return fd;
}

bool send_all(int fd, std::string_view data) {
    size_t sent = 0;
    while (sent < data.size()) {
        ssize_t n = ::send(fd, data.data() + sent, data.size() - sent, MSG_NOSIGNAL);
        if (n < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        sent += static_cast<size_t>(n);
    }
    return true;
}

std::string recv_until_eof(int fd, int timeout_ms = 2000) {
    std::string out;
    char buf[4096];
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    while (true) {
        const auto rem = std::chrono::duration_cast<std::chrono::milliseconds>(
                             deadline - std::chrono::steady_clock::now())
                             .count();
        if (rem <= 0) break;
        pollfd pfd{};
        pfd.fd = fd;
        pfd.events = POLLIN;
        int pr = ::poll(&pfd, 1, static_cast<int>(rem));
        if (pr <= 0) break;
        ssize_t n = ::recv(fd, buf, sizeof(buf), 0);
        if (n <= 0) break;
        out.append(buf, static_cast<size_t>(n));
    }
    return out;
}

std::string recv_until_contains(int fd, std::string_view needle, int timeout_ms = 2000) {
    std::string out;
    char buf[4096];
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    while (out.find(needle) == std::string::npos) {
        const auto rem = std::chrono::duration_cast<std::chrono::milliseconds>(
                             deadline - std::chrono::steady_clock::now())
                             .count();
        if (rem <= 0) break;
        pollfd pfd{};
        pfd.fd = fd;
        pfd.events = POLLIN;
        int pr = ::poll(&pfd, 1, static_cast<int>(rem));
        if (pr <= 0) break;
        ssize_t n = ::recv(fd, buf, sizeof(buf), 0);
        if (n <= 0) break;
        out.append(buf, static_cast<size_t>(n));
    }
    return out;
}

std::string http_request(int port, const std::string& raw) {
    int fd = connect_local(port);
    if (fd < 0) return {};
    if (!send_all(fd, raw)) {
        ::close(fd);
        return {};
    }
    std::string resp = recv_until_eof(fd);
    ::close(fd);
    return resp;
}

void test_http_protocol_unit() {
    camfx::HttpRequestLine line;
    CHECK(camfx::parse_http_request_line("GET /camera/kuwahara?palette=2&mirror=1 HTTP/1.1\r\nHost: 127.0.0.1:8789\r\n", line));
    CHECK(line.method == "GET");
    CHECK(line.target == "/camera/kuwahara");
    CHECK(line.query == "palette=2&mirror=1");
    CHECK(line.version == "HTTP/1.1");

    CHECK(camfx::find_query_param(line.query, "palette") == std::optional<std::string_view>("2"));
    CHECK(camfx::find_query_param(line.query, "mirror") == std::optional<std::string_view>("1"));
    CHECK(!camfx::find_query_param(line.query, "missing").has_value());

    CHECK(camfx::is_loopback_origin("http://127.0.0.1:8789"));
    CHECK(camfx::is_loopback_origin("http://localhost:3000"));
    CHECK(!camfx::is_loopback_origin("https://evil.example"));

    CHECK(camfx::is_allowed_host("127.0.0.1:8789", "127.0.0.1", 8789));
    CHECK(camfx::is_allowed_host("localhost:8789", "127.0.0.1", 8789));
    CHECK(camfx::is_allowed_host("[::1]:8789", "127.0.0.1", 8789));
    CHECK(!camfx::is_allowed_host("127.0.0.1:9999", "127.0.0.1", 8789));
    CHECK(!camfx::is_allowed_host("evil.example:8789", "127.0.0.1", 8789));
    CHECK(!camfx::is_allowed_host("127.0.0.1@evil.example:8789", "127.0.0.1", 8789));
    CHECK(!camfx::is_allowed_host("127.0.0.1/path", "127.0.0.1", 8789));
    CHECK(!camfx::is_allowed_host("127.0.0.1\\path", "127.0.0.1", 8789));
    // Wildcard 0.0.0.0 must still enforce explicit port match.
    CHECK(camfx::is_allowed_host("cam.local:8789", "0.0.0.0", 8789));
    CHECK(!camfx::is_allowed_host("cam.local:9999", "0.0.0.0", 8789));

    // Header block validation (bare LF, obs-fold, CTL chars, invalid tokens)
    CHECK(camfx::validate_http_header_block("GET /health HTTP/1.1\r\nHost: 127.0.0.1:8789\r\n\r\n"));
    CHECK(!camfx::validate_http_header_block("GET /health HTTP/1.1\nHost: 127.0.0.1:8789\n\n"));
    CHECK(!camfx::validate_http_header_block("GET /health HTTP/1.1\r\nHost: 127.0.0.1:8789\r\n folded: yes\r\n\r\n"));
    CHECK(!camfx::validate_http_header_block("GET /health HTTP/1.1\r\nBad Header: 1\r\n\r\n"));
    CHECK(!camfx::validate_http_header_block(std::string_view("GET /health HTTP/1.1\r\nHost: 127.0.0.1\x01\r\n\r\n", 41)));
    CHECK(!camfx::validate_http_header_block("GET /health HTTP/1.1\r\n: no-name\r\n\r\n"));

    // Request line validation edge cases
    camfx::HttpRequestLine bad_line;
    CHECK(!camfx::parse_http_request_line("get / HTTP/1.1\r\n", bad_line));
    CHECK(!camfx::parse_http_request_line("GET relative HTTP/1.1\r\n", bad_line));
    CHECK(!camfx::parse_http_request_line("GET / HTTP/2.0\r\n", bad_line));
    CHECK(camfx::parse_http_request_line("OPTIONS * HTTP/1.1\r\n", bad_line));
    CHECK(!camfx::parse_http_request_line("GET * HTTP/1.1\r\n", bad_line));

    // Header extractors: duplicate Host/Origin and conflicting Sec-Fetch-Site
    {
        const auto hdup = camfx::extract_host_header(
            "GET / HTTP/1.1\r\nHost: 127.0.0.1:8789\r\nHost: evil.example\r\n\r\n");
        CHECK(hdup.present && hdup.duplicate);

        const auto odup = camfx::extract_origin_header(
            "POST /api/control HTTP/1.1\r\nOrigin: http://127.0.0.1:8789\r\nOrigin: https://evil.example\r\n\r\n");
        CHECK(odup.present && odup.ambiguous);

        const auto sfs_conflict = camfx::extract_sec_fetch_site(
            "GET /camera HTTP/1.1\r\nSec-Fetch-Site: same-origin\r\nSec-Fetch-Site: none\r\n\r\n");
        CHECK(sfs_conflict == "cross-site");
    }

    // Origin default-port 80 omission bypass & non-loopback GET mutation guard
    {
        const camfx::OriginHeader lan_no_port{true, false, "http://192.168.1.50"};
        const camfx::OriginHeader lan_port_8789{true, false, "http://192.168.1.50:8789"};
        const camfx::OriginHeader no_origin{false, false, {}};
        const camfx::OriginHeader ambig_origin{true, true, {}};

        CHECK(!camfx::is_allowed_origin_for_request(ambig_origin, "", "127.0.0.1:8789", "127.0.0.1", 8789));
        CHECK(!camfx::is_allowed_origin_for_request(no_origin, "cross-site", "127.0.0.1:8789", "127.0.0.1", 8789));
        // Omitted port in http:// Origin means port 80, NOT wildcard bind_port 8789!
        CHECK(!camfx::is_allowed_origin_for_request(lan_no_port, "", "192.168.1.50:8789", "192.168.1.50", 8789));
        CHECK(!camfx::is_allowed_origin_for_request(lan_no_port, "", "192.168.1.50", "0.0.0.0", 8789));
        CHECK(camfx::is_allowed_origin_for_request(lan_no_port, "", "192.168.1.50", "192.168.1.50", 80));
        CHECK(camfx::is_allowed_origin_for_request(lan_no_port, "", "192.168.1.50", "0.0.0.0", 80));
        CHECK(camfx::is_allowed_origin_for_request(lan_port_8789, "", "192.168.1.50:8789", "192.168.1.50", 8789));
        CHECK(camfx::is_allowed_origin_for_request(lan_port_8789, "", "192.168.1.50:8789", "0.0.0.0", 8789));

        // Blind cross-site GET mutation guard on non-loopback binds
        CHECK(camfx::is_allowed_get_control_mutation(no_origin, "", "127.0.0.1:8789", "127.0.0.1", 8789));
        CHECK(camfx::is_allowed_get_control_mutation(no_origin, "", "127.0.0.1:8789", "0.0.0.0", 8789));
        CHECK(!camfx::is_allowed_get_control_mutation(no_origin, "cross-site", "127.0.0.1:8789", "127.0.0.1", 8789));
        CHECK(!camfx::is_allowed_get_control_mutation(no_origin, "", "192.168.1.50:8789", "192.168.1.50", 8789));
        CHECK(!camfx::is_allowed_get_control_mutation(no_origin, "", "192.168.1.50:8789", "0.0.0.0", 8789));
        CHECK(!camfx::is_allowed_get_control_mutation(no_origin, "same-site", "192.168.1.50:8789", "192.168.1.50", 8789));
        CHECK(camfx::is_allowed_get_control_mutation(no_origin, "same-origin", "192.168.1.50:8789", "192.168.1.50", 8789));
        CHECK(camfx::is_allowed_get_control_mutation(no_origin, "none", "192.168.1.50:8789", "192.168.1.50", 8789));
        CHECK(camfx::is_allowed_get_control_mutation(lan_port_8789, "", "192.168.1.50:8789", "192.168.1.50", 8789));
    }

    camfx::ControlRequest creq;
    CHECK(camfx::parse_control_query(
        "effect=halftone&strength=0.8&param1=0.2&param2=0.5&param3=0.9&palette=3&mirror=1&fx=1&reset=1"
        "&blink=1&blink_mode=swap&wink_left=ripple&wink_right=reset&blink_test=blink",
        creq));
    CHECK(creq.effect == std::optional<std::string>("halftone"));
    CHECK(creq.strength.has_value() && std::fabs(*creq.strength - 0.8f) < 1e-5f);
    CHECK(creq.param1.has_value() && std::fabs(*creq.param1 - 0.2f) < 1e-5f);
    CHECK(creq.param2.has_value() && std::fabs(*creq.param2 - 0.5f) < 1e-5f);
    CHECK(creq.param3.has_value() && std::fabs(*creq.param3 - 0.9f) < 1e-5f);
    CHECK(creq.palette == std::optional<int>(3));
    CHECK(creq.mirror == std::optional<bool>(true));
    CHECK(creq.fx_enabled == std::optional<bool>(true));
    CHECK(creq.reset_state == std::optional<bool>(true));
    CHECK(creq.blink_enabled == std::optional<bool>(true));
    CHECK(creq.blink_mode == std::optional<std::string>("swap"));
    CHECK(creq.wink_left == std::optional<std::string>("ripple"));
    CHECK(creq.wink_right == std::optional<std::string>("reset"));
    CHECK(creq.blink_test == std::optional<std::string>("blink"));

    // Invalid control queries (including malformed/out-of-range floats)
    camfx::ControlRequest bad;
    CHECK(!camfx::parse_control_query("", bad));
    CHECK(!camfx::parse_control_query("unknown=1", bad));
    CHECK(!camfx::parse_control_query("palette=9", bad));
    CHECK(!camfx::parse_control_query("mirror=yes", bad));
    CHECK(!camfx::parse_control_query("effect=foo&effect=bar", bad));
    CHECK(!camfx::parse_control_query("strength=-0.01", bad));
    CHECK(!camfx::parse_control_query("strength=1.01", bad));
    CHECK(!camfx::parse_control_query("strength=nan", bad));
    CHECK(!camfx::parse_control_query("strength=inf", bad));
    CHECK(!camfx::parse_control_query("strength=1e5", bad));
    CHECK(!camfx::parse_control_query("strength=.", bad));
    CHECK(!camfx::parse_control_query("strength=0.123456789012345678901234567890123", bad));

    // URL control param precedence: ?effect= overrides /camera/<effect>, first query effect wins
    camfx::ControlRequest ureq;
    CHECK(camfx::parse_url_control_params("/camera/halftone", "effect=ascii&effect=crt&palette=2&fit=contain&strength=99", ureq));
    CHECK(ureq.effect == std::optional<std::string>("ascii"));
    CHECK(ureq.palette == std::optional<int>(2));
    CHECK(!ureq.strength.has_value());
}

void test_stream_server_integration() {
    camfx::StreamServer server;
    camfx::ServerConfig cfg;
    cfg.host = "127.0.0.1";
    cfg.snapshot_wait_ms = 800;
    for (const camfx::EffectInfo& e : camfx::all_effects()) {
        cfg.camera_effects.emplace_back(e.id);
    }

    int port = -1;
    std::string err;
    bool started = false;
    for (int attempt = 0; attempt < 5; ++attempt) {
        port = pick_ephemeral_port();
        if (port <= 0) continue;
        cfg.port = port;
        if (server.start(cfg, err)) {
            started = true;
            break;
        }
    }
    CHECK(started);
    if (!started) {
        std::cerr << "Failed to start StreamServer: " << err << "\n";
        return;
    }

    const std::string host_hdr = "127.0.0.1:" + std::to_string(port);
    const std::string info_json = R"({"ok":true,"name":"obs-cam-fx","effects":["pixelize","halftone"]})";
    server.set_info_json(info_json);
    server.publish_state(R"({"effect":"pixelize","fps":60.0})");
    CHECK(server.base_url() == "http://" + host_hdr + "/");

    // 1. GET /api/status & /health
    {
        const std::string r = http_request(port, "GET /api/status HTTP/1.1\r\nHost: " + host_hdr + "\r\n\r\n");
        CHECK(r.find("HTTP/1.1 200 OK") == 0);
        CHECK(r.find("application/json") != std::string::npos);
        CHECK(r.find(info_json) != std::string::npos);

        const std::string h = http_request(port, "HEAD /health HTTP/1.1\r\nHost: " + host_hdr + "\r\n\r\n");
        CHECK(h.find("HTTP/1.1 200 OK") == 0);
        const size_t sep = h.find("\r\n\r\n");
        CHECK(sep != std::string::npos && sep + 4 == h.size());
    }

    // 2. GET /help & /camera/<effect>
    {
        const std::string help = http_request(port, "GET /help HTTP/1.1\r\nHost: " + host_hdr + "\r\n\r\n");
        CHECK(help.find("HTTP/1.1 200 OK") == 0);
        CHECK(help.find("text/html") != std::string::npos);
        CHECK(help.find("Content-Security-Policy:") != std::string::npos);

        const std::string cam = http_request(port, "GET /camera/halftone HTTP/1.1\r\nHost: " + host_hdr + "\r\n\r\n");
        CHECK(cam.find("HTTP/1.1 200 OK") == 0);
        CHECK(cam.find("text/html") != std::string::npos);

        const std::string cam2 = http_request(port, "GET /camera/motion_echo HTTP/1.1\r\nHost: " + host_hdr + "\r\n\r\n");
        CHECK(cam2.find("HTTP/1.1 200 OK") == 0);

        // Drain path-triggered control from /camera/<effect>
        camfx::ControlRequest path_req;
        CHECK(server.take_control(path_req));
        CHECK(path_req.effect == std::optional<std::string>("motion_echo"));

        // Query-param effect selection on /camera?effect=... (ignoring page-only params fit/debug)
        const std::string cam_q = http_request(
            port,
            "GET /camera?effect=kuwahara&palette=2&strength=0.85&param1=0.3&mirror=1&debug=1&fit=contain HTTP/1.1\r\n"
            "Host: " + host_hdr + "\r\n\r\n");
        CHECK(cam_q.find("HTTP/1.1 200 OK") == 0);
        camfx::ControlRequest q_req;
        CHECK(server.take_control(q_req));
        CHECK(q_req.effect == std::optional<std::string>("kuwahara"));
        CHECK(q_req.palette == std::optional<int>(2));
        CHECK(q_req.strength.has_value() && std::fabs(*q_req.strength - 0.85f) < 1e-5f);
        CHECK(q_req.param1.has_value() && std::fabs(*q_req.param1 - 0.3f) < 1e-5f);
        CHECK(q_req.mirror == std::optional<bool>(true));

        // HEAD must not mutate control state
        const std::string cam_head = http_request(
            port,
            "HEAD /camera?effect=ascii HTTP/1.1\r\nHost: " + host_hdr + "\r\n\r\n");
        CHECK(cam_head.find("HTTP/1.1 200 OK") == 0);
        CHECK(!server.take_control(q_req));

        // Cross-site top-level navigation to /camera must be rejected with 403
        // (prevents auto-POST CSRF gadget in camera_page.hpp).
        const std::string cam_xs = http_request(
            port,
            "GET /camera?fx=0&effect=ascii HTTP/1.1\r\n"
            "Host: " + host_hdr + "\r\n"
            "Sec-Fetch-Site: cross-site\r\n\r\n");
        CHECK(cam_xs.find("HTTP/1.1 403") == 0);
        CHECK(cam_xs.find("<script>") == std::string::npos);
        CHECK(!server.take_control(q_req));

        const std::string cam_path_xs = http_request(
            port,
            "GET /camera/halftone HTTP/1.1\r\n"
            "Host: " + host_hdr + "\r\n"
            "Sec-Fetch-Site: cross-site\r\n\r\n");
        CHECK(cam_path_xs.find("HTTP/1.1 403") == 0);
        CHECK(!server.take_control(q_req));

        // Legitimate direct navigation / bookmark (Sec-Fetch-Site: none) still works.
        const std::string cam_none = http_request(
            port,
            "GET /camera/halftone HTTP/1.1\r\n"
            "Host: " + host_hdr + "\r\n"
            "Sec-Fetch-Site: none\r\n\r\n");
        CHECK(cam_none.find("HTTP/1.1 200 OK") == 0);
        CHECK(server.take_control(q_req));
        CHECK(q_req.effect == std::optional<std::string>("halftone"));

        const std::string not_found = http_request(port, "GET /camera/no_such_effect HTTP/1.1\r\nHost: " + host_hdr + "\r\n\r\n");
        CHECK(not_found.find("HTTP/1.1 404") == 0);
    }

    // 3. POST /api/control + take_control + security checks
    {
        const std::string ok = http_request(
            port,
            "POST /api/control?effect=kuwahara&strength=0.65&param1=0.4&palette=2&mirror=1&reset=1 HTTP/1.1\r\n"
            "Host: " + host_hdr + "\r\n"
            "Origin: http://" + host_hdr + "\r\n\r\n");
        CHECK(ok.find("HTTP/1.1 204 No Content") == 0);

        camfx::ControlRequest req;
        CHECK(server.take_control(req));
        CHECK(req.effect == std::optional<std::string>("kuwahara"));
        CHECK(req.strength.has_value() && std::fabs(*req.strength - 0.65f) < 1e-5f);
        CHECK(req.param1.has_value() && std::fabs(*req.param1 - 0.4f) < 1e-5f);
        CHECK(req.palette == std::optional<int>(2));
        CHECK(req.mirror == std::optional<bool>(true));
        CHECK(req.reset_state == std::optional<bool>(true));
        CHECK(!server.take_control(req)); // consumed

        // Bad query -> 400
        const std::string bad = http_request(port, "POST /api/control?palette=99 HTTP/1.1\r\nHost: " + host_hdr + "\r\n\r\n");
        CHECK(bad.find("HTTP/1.1 400") == 0);

        // Wrong method -> 405
        const std::string mna = http_request(port, "GET /api/control?effect=pixelize HTTP/1.1\r\nHost: " + host_hdr + "\r\n\r\n");
        CHECK(mna.find("HTTP/1.1 405") == 0);

        // Cross-origin -> 403
        const std::string xorig = http_request(
            port,
            "POST /api/control?effect=pixelize HTTP/1.1\r\n"
            "Host: " + host_hdr + "\r\n"
            "Origin: https://attacker.example\r\n\r\n");
        CHECK(xorig.find("HTTP/1.1 403") == 0);

        // Evil Host header -> 403
        const std::string bad_host = http_request(
            port,
            "GET /api/status HTTP/1.1\r\nHost: evil.example\r\n\r\n");
        CHECK(bad_host.find("HTTP/1.1 403") == 0);

        // Missing Host on HTTP/1.1 -> 400; HTTP/1.0 without Host -> 200
        const std::string no_host_11 = http_request(port, "GET /api/status HTTP/1.1\r\n\r\n");
        CHECK(no_host_11.find("HTTP/1.1 400") == 0);
        const std::string no_host_10 = http_request(port, "GET /api/status HTTP/1.0\r\n\r\n");
        CHECK(no_host_10.find("HTTP/1.1 200 OK") == 0);

        // Duplicate Host -> 400
        const std::string dup_host = http_request(
            port,
            "GET /api/status HTTP/1.1\r\nHost: " + host_hdr + "\r\nHost: " + host_hdr + "\r\n\r\n");
        CHECK(dup_host.find("HTTP/1.1 400") == 0);

        // Duplicate Origin -> 403
        const std::string dup_orig = http_request(
            port,
            "POST /api/control?fx=0 HTTP/1.1\r\n"
            "Host: " + host_hdr + "\r\n"
            "Origin: http://" + host_hdr + "\r\n"
            "Origin: https://evil.example\r\n\r\n");
        CHECK(dup_orig.find("HTTP/1.1 403") == 0);

        // 431 Request Header Fields Too Large
        const std::string huge_hdr =
            "GET /api/status HTTP/1.1\r\nHost: " + host_hdr + "\r\nX-Pad: " + std::string(9000, 'A') + "\r\n\r\n";
        const std::string too_large = http_request(port, huge_hdr);
        CHECK(too_large.find("HTTP/1.1 431") == 0);

        // Mid-header EOF -> 400
        {
            int fd = connect_local(port);
            CHECK(fd >= 0);
            if (fd >= 0) {
                CHECK(send_all(fd, "GET /api/status HTTP/1.1\r\nHost: " + host_hdr));
                ::shutdown(fd, SHUT_WR);
                const std::string eof_resp = recv_until_eof(fd);
                CHECK(eof_resp.find("HTTP/1.1 400") == 0);
                ::close(fd);
            }
        }

        // OPTIONS preflight -> 204
        const std::string opts = http_request(
            port,
            "OPTIONS /api/control HTTP/1.1\r\n"
            "Host: " + host_hdr + "\r\n"
            "Origin: http://" + host_hdr + "\r\n\r\n");
        CHECK(opts.find("HTTP/1.1 204") == 0);
        CHECK(opts.find("Access-Control-Allow-Origin: http://" + host_hdr) != std::string::npos);
    }

    // 4. GET /snapshot.jpg
    {
        const std::vector<uint8_t> fake_jpeg = {0xFF, 0xD8, 0xFF, 0xE0, 0x00, 0x10, 0x4A, 0x46, 0x49, 0x46, 0xFF, 0xD9};
        std::thread pub([&] {
            std::this_thread::sleep_for(std::chrono::milliseconds(40));
            server.publish_video(fake_jpeg);
        });
        const std::string snap = http_request(port, "GET /snapshot.jpg?effect=halftone HTTP/1.1\r\nHost: " + host_hdr + "\r\n\r\n");
        pub.join();

        camfx::ControlRequest snap_req;
        CHECK(server.take_control(snap_req));
        CHECK(snap_req.effect == std::optional<std::string>("halftone"));

        CHECK(snap.find("HTTP/1.1 200 OK") == 0);
        CHECK(snap.find("Content-Type: image/jpeg") != std::string::npos);
        const size_t body_pos = snap.find("\r\n\r\n");
        CHECK(body_pos != std::string::npos);
        if (body_pos != std::string::npos) {
            const std::string body = snap.substr(body_pos + 4);
            CHECK(body.size() == fake_jpeg.size());
            CHECK(std::memcmp(body.data(), fake_jpeg.data(), fake_jpeg.size()) == 0);
        }
    }

    // 5. GET /api/state & SSE /api/events
    {
        const std::string st = http_request(port, "GET /api/state HTTP/1.1\r\nHost: " + host_hdr + "\r\n\r\n");
        CHECK(st.find("HTTP/1.1 200 OK") == 0);
        CHECK(st.find("pixelize") != std::string::npos);

        int sse_fd = connect_local(port);
        CHECK(sse_fd >= 0);
        if (sse_fd >= 0) {
            CHECK(send_all(sse_fd, "GET /api/events HTTP/1.1\r\nHost: " + host_hdr + "\r\n\r\n"));
            const std::string init_chunk = recv_until_contains(sse_fd, "data: ", 1500);
            CHECK(init_chunk.find("text/event-stream") != std::string::npos);
            CHECK(init_chunk.find("pixelize") != std::string::npos);

            server.publish_state(R"({"effect":"kuwahara","fps":59.5})");
            const std::string update_chunk = recv_until_contains(sse_fd, "kuwahara", 1500);
            CHECK(update_chunk.find("kuwahara") != std::string::npos);
            ::close(sse_fd);
        }

        // SSE client limit (32): excess connection must get 503 without evicting live clients.
        std::vector<int> sse_fds;
        sse_fds.reserve(32);
        for (int i = 0; i < 32; ++i) {
            int fd = connect_local(port);
            CHECK(fd >= 0);
            if (fd < 0) break;
            CHECK(send_all(fd, "GET /api/events HTTP/1.1\r\nHost: " + host_hdr + "\r\n\r\n"));
            const std::string init = recv_until_contains(fd, "data: ", 1500);
            CHECK(init.find("HTTP/1.1 200 OK") == 0);
            sse_fds.push_back(fd);
        }
        if (sse_fds.size() == 32) {
            const std::string excess = http_request(
                port, "GET /api/events HTTP/1.1\r\nHost: " + host_hdr + "\r\n\r\n");
            CHECK(excess.find("HTTP/1.1 503") == 0);
            // Verify oldest live client (sse_fds[0]) was NOT evicted and still receives updates!
            server.publish_state(R"({"effect":"woodcut","fps":60.0})");
            const std::string alive = recv_until_contains(sse_fds.front(), "woodcut", 1500);
            CHECK(alive.find("woodcut") != std::string::npos);
        }
        for (int fd : sse_fds) ::close(fd);
    }

    // 6. MJPEG /video
    {
        int mjpg_fd = connect_local(port);
        CHECK(mjpg_fd >= 0);
        if (mjpg_fd >= 0) {
            CHECK(send_all(mjpg_fd, "GET /video?effect=ascii&palette=1 HTTP/1.1\r\nHost: " + host_hdr + "\r\n\r\n"));
            const std::string hdr = recv_until_contains(mjpg_fd, "multipart/x-mixed-replace", 1500);
            CHECK(hdr.find("multipart/x-mixed-replace") != std::string::npos);
            CHECK(server.wants_video_frame());

            camfx::ControlRequest vid_req;
            CHECK(server.take_control(vid_req));
            CHECK(vid_req.effect == std::optional<std::string>("ascii"));
            CHECK(vid_req.palette == std::optional<int>(1));

            const std::vector<uint8_t> frame_bytes = {0xFF, 0xD8, 0x01, 0x02, 0x03, 0x04, 0xFF, 0xD9};
            server.publish_video(frame_bytes);
            const std::string chunk = recv_until_contains(mjpg_fd, "image/jpeg", 1500);
            CHECK(chunk.find("image/jpeg") != std::string::npos);
            ::close(mjpg_fd);
        }
    }

    server.stop();
}

} // namespace

int main() {
    test_http_protocol_unit();
    test_stream_server_integration();

    if (g_failures > 0) {
        std::cerr << "server_test: " << g_failures << " failure(s)\n";
        return 1;
    }
    std::cout << "server_test: ALL PASSED\n";
    return 0;
}
