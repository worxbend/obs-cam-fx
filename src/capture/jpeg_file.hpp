#pragma once

#include "capture/v4l2_camera.hpp"

#include <string>

namespace camfx {

[[nodiscard]] bool load_jpeg_file(const std::string& path, FrameRGB& out, std::string& err);
[[nodiscard]] bool save_jpeg_file(const std::string& path, const FrameRGB& frame, int quality, std::string& err);

} // namespace camfx
