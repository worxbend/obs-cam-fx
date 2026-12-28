#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

struct v4l2_buffer;

namespace camfx {

struct VideoDeviceInfo {
    int index = 0;
    std::string path;
    std::string name;
    std::string driver;
    std::string bus_info;
    std::vector<std::string> formats;
    bool is_loopback = false;
};

struct FrameRGB {
    int width = 0;
    int height = 0;
    std::vector<uint8_t> data; // packed RGB24, width * height * 3 bytes
};

std::vector<VideoDeviceInfo> list_video_devices();
bool is_v4l2_loopback_driver(std::string_view driver);

[[nodiscard]] bool decode_mjpeg_frame(void* tj_handle, const uint8_t* src, size_t len,
                                      int expected_w, int expected_h, FrameRGB& out, std::string& err);

[[nodiscard]] bool decode_yuyv_frame(const uint8_t* src, size_t len, int width, int height,
                                     size_t bytesperline, FrameRGB& out);

class V4L2Camera {
public:
    V4L2Camera() = default;
    ~V4L2Camera();

    V4L2Camera(const V4L2Camera&) = delete;
    V4L2Camera& operator=(const V4L2Camera&) = delete;

    [[nodiscard]] bool open(const std::string& device_path, int req_width, int req_height,
                            int req_fps, std::string& err);
    void close();

    [[nodiscard]] bool grab_rgb(FrameRGB& out, int timeout_ms, std::string& err);

    int width() const { return width_; }
    int height() const { return height_; }
    int fps() const { return fps_; }
    size_t bytesperline() const { return bytesperline_; }
    bool disconnected() const { return disconnected_; }
    std::string pixel_format() const { return pixfmt_str_; }

private:
    struct MmapBuffer {
        void* start = nullptr;
        size_t length = 0;
    };

    struct RequeueGuard {
        V4L2Camera* cam = nullptr;
        uint32_t index = 0;
        bool armed = false;

        explicit RequeueGuard(V4L2Camera* camera) noexcept : cam(camera) {}
        RequeueGuard(V4L2Camera* camera, uint32_t idx) noexcept
            : cam(camera), index(idx), armed(camera != nullptr) {}
        ~RequeueGuard();

        RequeueGuard(const RequeueGuard&) = delete;
        RequeueGuard& operator=(const RequeueGuard&) = delete;

        void hold(uint32_t idx) noexcept {
            index = idx;
            armed = (cam != nullptr);
        }
        void release() noexcept { armed = false; }
    };

    bool negotiate_format(const std::string& device_path, int req_width, int req_height, std::string& err);
    void negotiate_fps(int req_fps);
    bool map_capture_buffers(std::string& err);
    bool decode_mjpeg(const uint8_t* src, size_t len, FrameRGB& out, std::string& err);
    bool decode_yuyv(const uint8_t* src, size_t len, FrameRGB& out) const;
    bool wait_for_frame(int timeout_ms, std::string& err);
    bool drain_latest_buffer(v4l2_buffer& out_latest, std::string& err);
    bool requeue_buffer(uint32_t index, int* out_errno = nullptr);

    int fd_ = -1;
    int width_ = 0;
    int height_ = 0;
    int fps_ = 30;
    uint32_t pixfmt_ = 0;
    std::string pixfmt_str_;
    size_t bytesperline_ = 0;
    bool streaming_ = false;
    bool disconnected_ = false;
    std::vector<MmapBuffer> buffers_;
    void* tj_handle_ = nullptr;
    std::vector<uint8_t> decode_scratch_;
};

} // namespace camfx
