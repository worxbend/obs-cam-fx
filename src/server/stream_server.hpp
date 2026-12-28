#pragma once

#include "core/format_utils.hpp"
#include "server/http_protocol.hpp"
#include "server/mjpeg_channel.hpp"
#include "server/socket_io.hpp"
#include "server/sse_channel.hpp"

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace camfx {

inline constexpr int kDefaultHttpPort = kDefaultPort;

struct ServerConfig {
    std::string host = "127.0.0.1";
    int port = kDefaultHttpPort;
    int snapshot_wait_ms = 500;
    // Effect IDs with a dedicated Browser Source page at GET /camera/<effect>.
    std::vector<std::string> camera_effects;
};

// Live control request collected from POST /api/control.
struct ControlRequest {
    std::optional<std::string> effect; // [A-Za-z0-9_.-]{1,64}
    std::optional<bool> fx_enabled;    // fx=0|1
    std::optional<float> strength;     // 0..1
    std::optional<float> param1;       // 0..1
    std::optional<float> param2;       // 0..1
    std::optional<float> param3;       // 0..1
    std::optional<int> palette;        // 0..7
    std::optional<bool> mirror;        // 0|1
    std::optional<bool> reset_state;   // reset=1
    std::optional<bool> blink_enabled;       // blink=0|1
    std::optional<std::string> blink_mode;   // off|subliminal|swap|palette|glitch
    std::optional<std::string> wink_left;    // off|ripple|toggle_fx
    std::optional<std::string> wink_right;   // off|palette|reset
    std::optional<std::string> blink_test;   // blink|wink_left|wink_right

    [[nodiscard]] bool any() const {
        return effect.has_value() || fx_enabled.has_value() || strength.has_value() ||
               param1.has_value() || param2.has_value() || param3.has_value() ||
               palette.has_value() || mirror.has_value() || reset_state.has_value() ||
               blink_enabled.has_value() || blink_mode.has_value() ||
               wink_left.has_value() || wink_right.has_value() || blink_test.has_value();
    }
};

[[nodiscard]] bool parse_control_query(std::string_view query, ControlRequest& out);
[[nodiscard]] bool parse_url_control_params(std::string_view target, std::string_view query,
                                            ControlRequest& out);

inline bool is_allowed_origin_for_request(const OriginHeader& origin, std::string_view sec_fetch_site,
                                          std::string_view host_header, const ServerConfig& cfg) {
    return is_allowed_origin_for_request(origin, sec_fetch_site, host_header, cfg.host, cfg.port);
}

class StreamServer {
public:
    StreamServer() = default;
    ~StreamServer();

    StreamServer(const StreamServer&) = delete;
    StreamServer& operator=(const StreamServer&) = delete;

    [[nodiscard]] bool start(const ServerConfig& cfg, std::string& err);
    void stop();

    void publish_video(std::vector<uint8_t> jpeg);
    [[nodiscard]] bool wants_video_frame() const;
    void set_info_json(std::string json);
    void publish_state(std::string json);
    [[nodiscard]] bool take_control(ControlRequest& out);

    int video_client_count() const { return mjpeg_.client_count(); }
    size_t sse_client_count() const { return state_sse_.client_count(); }
    std::string base_url() const;

private:
    enum class HttpReadStatus {
        Ok,
        ClosedOrTimeout,
        Malformed,
        HeadersTooLarge,
    };

    struct HttpResponseSpec {
        const char* status = "200 OK";
        const char* content_type = "text/plain";
        std::string_view body{};
        std::string_view origin{};
        std::string_view extra_headers{};
        bool head_only = false;
        bool no_content = false;
    };

    struct HttpRequestContext {
        HttpRequestLine line{};
        std::string_view cors_origin{};
        bool origin_allowed = false;
        bool get_control_allowed = false;
        bool is_get = false;
        bool is_head = false;
        bool is_post = false;
    };

    enum class RouteOutcome {
        NotMatched,
        Responded,
        OwnershipTransferred,
    };

    bool open_listen_socket(const ServerConfig& cfg, ScopedFd& out_sock, std::string& err);
    void accept_loop();
    void run_maintenance();
    void enqueue_http_client(ScopedFd client_fd);
    void http_worker_loop();
    HttpReadStatus read_http_request(int client_fd, std::string& out) const;
    void handle_client(ScopedFd fd);
    void send_http_response(int fd, const HttpResponseSpec& resp) const;
    void send_options_response(int fd, std::string_view origin) const;
    void send_method_not_allowed(int fd, std::string_view allow_header,
                                 std::string_view origin, bool head_only,
                                 std::string_view extra_headers = {}) const;
    void send_bad_request(int fd, bool head_only) const;
    void send_cross_origin_forbidden(int fd, std::string_view extra_headers = {},
                                     bool head_only = false) const;
    bool is_camera_page_target(std::string_view target) const;
    void apply_url_control_params(const HttpRequestContext& req);
    RouteOutcome handle_page_route(int fd, const HttpRequestContext& req);
    RouteOutcome handle_video_route(int fd, const HttpRequestContext& req);
    RouteOutcome handle_snapshot_route(int fd, const HttpRequestContext& req);
    RouteOutcome handle_api_route(int fd, const HttpRequestContext& req);
    RouteOutcome handle_state_route(int fd, const HttpRequestContext& req) const;
    RouteOutcome handle_control_api_route(int fd, const HttpRequestContext& req);
    RouteOutcome handle_sse_route(int fd, const HttpRequestContext& req, SseChannel& channel);
    std::string status_json() const;

    ServerConfig cfg_{};
    int listen_fd_ = -1;
    int wake_fd_ = -1;
    std::atomic<bool> running_{false};
    std::thread accept_thread_;

    std::mutex http_queue_mu_;
    std::condition_variable http_queue_cv_;
    std::deque<ScopedFd> http_client_queue_;
    bool http_stopping_ = false;
    std::vector<std::thread> http_workers_;

    mutable std::mutex info_mu_;
    std::string info_json_;

    std::mutex control_mu_;
    ControlRequest pending_control_;
    bool control_pending_ = false;

    SseChannel state_sse_;
    MjpegChannel mjpeg_;
};

} // namespace camfx
