#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace camfx {

void rgb24_to_yuyv(const uint8_t* rgb, int width, int height, uint8_t* yuyv);

class V4L2Output {
public:
    V4L2Output() = default;
    ~V4L2Output();

    V4L2Output(const V4L2Output&) = delete;
    V4L2Output& operator=(const V4L2Output&) = delete;

    [[nodiscard]] bool open(const std::string& device_path, int width, int height, int fps, std::string& err);
    bool is_open() const { return fd_ >= 0; }

    [[nodiscard]] bool write_rgb(const uint8_t* rgb, int width, int height, std::string& err);

    void close();

    int width() const { return width_; }
    int height() const { return height_; }
    const std::string& path() const { return path_; }

private:
    int fd_ = -1;
    int width_ = 0;
    int height_ = 0;
    size_t stride_ = 0;
    std::string path_;
    std::vector<uint8_t> yuyv_;
};

} // namespace camfx
