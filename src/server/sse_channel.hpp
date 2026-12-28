#pragma once

#include "server/socket_io.hpp"

#include <atomic>
#include <cstddef>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace camfx {

class SseChannel {
public:
    enum class AttachResult {
        Attached,
        TooManyClients,
        Closed,
        Failed,
    };

    SseChannel();
    ~SseChannel() { close_all(); }

    SseChannel(const SseChannel&) = delete;
    SseChannel& operator=(const SseChannel&) = delete;

    void reset(std::string initial_json);
    std::string snapshot() const;
    void publish(std::string json);
    [[nodiscard]] AttachResult attach(int client_fd, std::string_view origin, int wake_fd,
                                      const std::atomic<bool>& running);
    void prune_disconnected();
    void close_all();
    size_t client_count() const;

private:
    struct Client {
        ScopedFd fd;
        std::string pending;
        size_t pending_offset = 0;
        int stall_count = 0;
        bool dirty = false;
    };

    static void close_client(Client& c) noexcept;
    static bool flush_pending_locked(int fd, Client& c);
    static bool send_frame_locked(int fd, Client& c, const std::string& sse_msg);
    void prune_disconnected_locked();
    template <typename Keep>
    void retain_clients_locked(Keep&& keep);

    mutable std::mutex mu_;
    std::string latest_json_;
    std::vector<Client> clients_;
    size_t pending_attaches_ = 0;
    bool closed_ = false;
};

} // namespace camfx
