#pragma once

#include <cerrno>
#include <cstdint>
#include <string>
#include <sys/ioctl.h>
#include <system_error>
#include <unistd.h>

struct v4l2_capability;

namespace camfx::capture_detail {

inline constexpr int kMaxImageDim = 8192;
inline constexpr int kMinFps = 1;
inline constexpr int kMaxFps = 1000;

struct FdGuard {
    int fd = -1;
    explicit FdGuard(int f) noexcept : fd(f) {}
    ~FdGuard() {
        if (fd >= 0) {
            ::close(fd);
        }
    }
    FdGuard(const FdGuard&) = delete;
    FdGuard& operator=(const FdGuard&) = delete;
};

template <class T>
class CloseUnlessCommitted {
public:
    explicit CloseUnlessCommitted(T& obj) noexcept : obj_(obj) {}
    ~CloseUnlessCommitted() {
        if (!committed_) {
            obj_.close();
        }
    }
    CloseUnlessCommitted(const CloseUnlessCommitted&) = delete;
    CloseUnlessCommitted& operator=(const CloseUnlessCommitted&) = delete;

    void commit() noexcept { committed_ = true; }

private:
    T& obj_;
    bool committed_ = false;
};

inline int xioctl(int fd, unsigned long req, void* arg) {
    int r;
    do {
        r = ::ioctl(fd, req, arg);
    } while (r == -1 && errno == EINTR);
    return r;
}

inline std::string format_errno(int err_no) {
    return std::generic_category().message(err_no);
}

inline std::string fourcc_to_string(uint32_t fmt) {
    const char s[5] = {
        static_cast<char>(fmt & 0xFF),
        static_cast<char>((fmt >> 8) & 0xFF),
        static_cast<char>((fmt >> 16) & 0xFF),
        static_cast<char>((fmt >> 24) & 0xFF),
        '\0',
    };
    return std::string(s);
}

[[nodiscard]] int open_v4l2_char_device(const std::string& device_path, v4l2_capability& cap,
                                        std::string& err);
[[nodiscard]] uint32_t v4l2_node_caps(const v4l2_capability& cap);

} // namespace camfx::capture_detail
