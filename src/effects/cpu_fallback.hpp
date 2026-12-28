#pragma once

// Multi-threaded C++20 CPU fallback engine supporting all 25 effects for
// --cpu mode or machines without a Vulkan runtime/GPU.

#include "gpu/vulkan_engine.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace camfx {

class CpuFallback {
public:
    explicit CpuFallback(int threads = 4);

    void set_threads(int threads);
    void request_state_reset() noexcept { force_reset_ = true; }

    [[nodiscard]] bool process_frame(const uint8_t* in_rgb, int width, int height,
                                     const EffectRenderParams& params,
                                     std::vector<uint8_t>& out_rgb,
                                     std::string& err);

private:
    struct RgbF {
        float r = 0.0f;
        float g = 0.0f;
        float b = 0.0f;
    };

    void ensure_state(int width, int height, const std::string& effect_id, bool reset);

    int threads_ = 4;
    int state_w_ = 0;
    int state_h_ = 0;
    uint32_t frame_index_ = 0;
    std::string active_effect_id_;
    bool force_reset_ = true;

    std::vector<uint8_t> prev_rgb_;
    std::vector<float> state_a_; // persistent scalar/channel buffer A (W*H*4)
    std::vector<float> state_b_; // persistent scratch buffer B (W*H*4)
};

} // namespace camfx
