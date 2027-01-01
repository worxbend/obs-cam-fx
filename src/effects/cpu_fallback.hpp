#pragma once

// Multi-threaded C++20 CPU fallback engine supporting all 21 effects for
// --cpu mode or machines without a Vulkan runtime/GPU.

#include "gpu/vulkan_engine.hpp"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace camfx {

// Applies the blink reality-glitch burst and/or wink eye ripple/sparkles directly to an RGB24 frame.
void apply_blink_overlay_rgb(uint8_t* rgb, int width, int height,
                             float time_sec, const BlinkOverlayParams& overlay,
                             int threads = 4);

class CpuFallback {
public:
    explicit CpuFallback(int threads = 4);
    ~CpuFallback();

    CpuFallback(const CpuFallback&) = delete;
    CpuFallback& operator=(const CpuFallback&) = delete;

    void set_threads(int threads);

    [[nodiscard]] bool process_frame(const uint8_t* in_rgb, int width, int height,
                                     const EffectRenderParams& params,
                                     std::vector<uint8_t>& out_rgb,
                                     std::string& err);

private:
    class RowPool;

    void ensure_motion_state(int width, int height, bool reset);

    int threads_ = 4;
    int state_w_ = 0;
    int state_h_ = 0;
    uint32_t frame_index_ = 0;
    std::string active_effect_id_;
    bool force_reset_ = true;

    std::vector<uint8_t> prev_rgb_;
    std::vector<float> state_a_; // persistent motion_echo trail buffer (W*H*4)
    std::vector<uint8_t> overlay_scratch_;
    std::unique_ptr<RowPool> pool_;
};

} // namespace camfx
