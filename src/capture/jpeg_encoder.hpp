#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace camfx {

enum class JpegSubsampling { S420, S422, S444 };

class JpegEncoder {
public:
    JpegEncoder() = default;
    ~JpegEncoder();

    JpegEncoder(const JpegEncoder&) = delete;
    JpegEncoder& operator=(const JpegEncoder&) = delete;

    void reset();

    [[nodiscard]] bool encode_rgb(const uint8_t* rgb, int width, int height, int quality,
                                  std::vector<uint8_t>& out, std::string& err,
                                  JpegSubsampling subsampling = JpegSubsampling::S444);

private:
    void* tj_handle_ = nullptr;
    unsigned char* buf_ = nullptr;
    unsigned long buf_cap_ = 0;
};

} // namespace camfx
