#pragma once

#include "capture/v4l2_camera.hpp"
#include "effects/cpu_fallback.hpp"
#include "effects/effect_registry.hpp"
#include "gpu/vulkan_engine.hpp"

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>

namespace camfx {

struct ProcessorOptions {
    bool use_cpu = false;
    int gpu_index = -1;
    int threads = 4;
};

struct RenderSettings {
    const EffectInfo* effect = nullptr;
    bool fx_enabled = true;
    float strength = 1.0f;
    float param1 = 0.5f;
    float param2 = 0.5f;
    float param3 = 0.5f;
    int palette = 0;
    bool mirror = false;
    bool reset_state = false;
};

struct FrameStats {
    double fx_ms = 0.0;
    double total_ms = 0.0;
    bool fx_applied = false;
    bool used_gpu = false;
};

// Applies horizontal mirror flip or straight copy for passthrough (--no-fx).
void copy_rgb_with_mirror(const FrameRGB& in, bool mirror, FrameRGB& out);

// Scales `src` to `out_w x out_h` with center-crop cover framing (for --test-source).
[[nodiscard]] bool fit_cover_rgb(const FrameRGB& src, int out_w, int out_h, FrameRGB& dst);

class FrameProcessor {
public:
    explicit FrameProcessor(const ProcessorOptions& options);

    FrameProcessor(const FrameProcessor&) = delete;
    FrameProcessor& operator=(const FrameProcessor&) = delete;

    [[nodiscard]] bool init(std::string& err);

    // Process one RGB24 frame. `time_sec` and `dt_sec` drive animated/temporal shaders.
    void process(const FrameRGB& in, float time_sec, float dt_sec,
                 const RenderSettings& settings, FrameRGB& out, FrameStats& stats);

    void request_state_reset();

    [[nodiscard]] bool uses_vulkan() const noexcept { return using_vulkan_.load(std::memory_order_acquire); }
    [[nodiscard]] std::string backend_label() const;
    [[nodiscard]] uint64_t backend_epoch() const noexcept { return backend_epoch_.load(std::memory_order_acquire); }

    std::string take_runtime_warning();

private:
    void set_warning(std::string msg);

    ProcessorOptions opt_{};
    VulkanEngine vulkan_;
    CpuFallback cpu_;

    std::atomic<bool> using_vulkan_{false};
    std::atomic<uint64_t> backend_epoch_{0};

    mutable std::mutex warn_mu_;
    std::string warning_;
};

} // namespace camfx
