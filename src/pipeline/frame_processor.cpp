#include "pipeline/frame_processor.hpp"

#include "gpu/embedded_shaders.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>

namespace camfx {

namespace {

using Clock = std::chrono::steady_clock;

double ms_since(Clock::time_point t0) {
    return std::chrono::duration<double, std::milli>(Clock::now() - t0).count();
}

} // namespace

void copy_rgb_with_mirror(const FrameRGB& in, bool mirror, FrameRGB& out) {
    out.width = in.width;
    out.height = in.height;
    const size_t bytes = static_cast<size_t>(in.width) * static_cast<size_t>(in.height) * 3;
    out.data.resize(bytes);
    if (!mirror) {
        std::memcpy(out.data.data(), in.data.data(), bytes);
        return;
    }
    const int w = in.width;
    const int h = in.height;
    for (int y = 0; y < h; ++y) {
        const uint8_t* src = in.data.data() + static_cast<size_t>(y) * w * 3;
        uint8_t* dst = out.data.data() + static_cast<size_t>(y) * w * 3;
        for (int x = 0; x < w; ++x) {
            const int sx = w - 1 - x;
            dst[x * 3 + 0] = src[sx * 3 + 0];
            dst[x * 3 + 1] = src[sx * 3 + 1];
            dst[x * 3 + 2] = src[sx * 3 + 2];
        }
    }
}

bool fit_cover_rgb(const FrameRGB& src, int out_w, int out_h, FrameRGB& dst) {
    if (src.width <= 0 || src.height <= 0 || out_w <= 0 || out_h <= 0) return false;
    int crop_w = src.width;
    int crop_h = src.height;
    if (static_cast<int64_t>(src.width) * out_h > static_cast<int64_t>(src.height) * out_w) {
        crop_w = std::max(1, static_cast<int>(static_cast<int64_t>(src.height) * out_w / out_h));
    } else {
        crop_h = std::max(1, static_cast<int>(static_cast<int64_t>(src.width) * out_h / out_w));
    }
    const int x0 = (src.width - crop_w) / 2;
    const int y0 = (src.height - crop_h) / 2;

    dst.width = out_w;
    dst.height = out_h;
    dst.data.resize(static_cast<size_t>(out_w) * static_cast<size_t>(out_h) * 3);

    for (int y = 0; y < out_h; ++y) {
        const float sy = static_cast<float>(y0) +
                         (static_cast<float>(y) + 0.5f) * static_cast<float>(crop_h) / static_cast<float>(out_h) - 0.5f;
        const int iy0 = std::clamp(static_cast<int>(std::floor(sy)), 0, src.height - 1);
        const int iy1 = std::min(iy0 + 1, src.height - 1);
        const float fy = std::clamp(sy - static_cast<float>(iy0), 0.0f, 1.0f);

        uint8_t* row_out = dst.data.data() + static_cast<size_t>(y) * out_w * 3;
        for (int x = 0; x < out_w; ++x) {
            const float sx = static_cast<float>(x0) +
                             (static_cast<float>(x) + 0.5f) * static_cast<float>(crop_w) / static_cast<float>(out_w) - 0.5f;
            const int ix0 = std::clamp(static_cast<int>(std::floor(sx)), 0, src.width - 1);
            const int ix1 = std::min(ix0 + 1, src.width - 1);
            const float fx = std::clamp(sx - static_cast<float>(ix0), 0.0f, 1.0f);

            const uint8_t* p00 = src.data.data() + (static_cast<size_t>(iy0) * src.width + ix0) * 3;
            const uint8_t* p10 = src.data.data() + (static_cast<size_t>(iy0) * src.width + ix1) * 3;
            const uint8_t* p01 = src.data.data() + (static_cast<size_t>(iy1) * src.width + ix0) * 3;
            const uint8_t* p11 = src.data.data() + (static_cast<size_t>(iy1) * src.width + ix1) * 3;

            for (int c = 0; c < 3; ++c) {
                const float top = p00[c] + (p10[c] - p00[c]) * fx;
                const float bot = p01[c] + (p11[c] - p01[c]) * fx;
                const float val = top + (bot - top) * fy;
                row_out[x * 3 + c] = static_cast<uint8_t>(std::clamp(val + 0.5f, 0.0f, 255.0f));
            }
        }
    }
    return true;
}

FrameProcessor::FrameProcessor(const ProcessorOptions& options)
    : opt_(options), cpu_(options.threads) {}

bool FrameProcessor::init(std::string& err) {
    cpu_.set_threads(opt_.threads);
    if (opt_.use_cpu) {
        using_vulkan_.store(false, std::memory_order_release);
        return true;
    }

    if (embedded_shader_count() == 0) {
        if (opt_.gpu_index >= 0) {
            err = "No embedded SPIR-V shaders are built into this binary";
            return false;
        }
        set_warning("No embedded SPIR-V shaders available; using CPU fallback");
        using_vulkan_.store(false, std::memory_order_release);
        return true;
    }

    std::string vk_err;
    if (vulkan_.init(opt_.gpu_index, vk_err)) {
        using_vulkan_.store(true, std::memory_order_release);
        backend_epoch_.fetch_add(1, std::memory_order_release);
        return true;
    }

    if (opt_.gpu_index >= 0) {
        err = vk_err;
        return false;
    }
    set_warning("Vulkan GPU unavailable (" + vk_err + "); falling back to CPU");
    using_vulkan_.store(false, std::memory_order_release);
    backend_epoch_.fetch_add(1, std::memory_order_release);
    return true;
}

void FrameProcessor::request_state_reset() {
    vulkan_.request_state_reset();
    cpu_.request_state_reset();
}

std::string FrameProcessor::backend_label() const {
    if (using_vulkan_.load(std::memory_order_acquire) && vulkan_.is_ready()) {
        return vulkan_.backend_label();
    }
    return "CPU (" + std::to_string(opt_.threads) + " threads)";
}

void FrameProcessor::set_warning(std::string msg) {
    std::lock_guard<std::mutex> lk(warn_mu_);
    warning_ = std::move(msg);
}

std::string FrameProcessor::take_runtime_warning() {
    std::lock_guard<std::mutex> lk(warn_mu_);
    std::string out;
    out.swap(warning_);
    return out;
}

void FrameProcessor::process(const FrameRGB& in, float time_sec, float dt_sec,
                             const RenderSettings& settings, FrameRGB& out, FrameStats& stats) {
    stats = FrameStats{};
    const auto t0 = Clock::now();

    if (in.width <= 0 || in.height <= 0 ||
        in.data.size() < static_cast<size_t>(in.width) * static_cast<size_t>(in.height) * 3) {
        return;
    }

    if (!settings.fx_enabled || settings.effect == nullptr) {
        copy_rgb_with_mirror(in, settings.mirror, out);
        stats.total_ms = ms_since(t0);
        stats.fx_applied = false;
        return;
    }

    EffectRenderParams rp;
    rp.effect_id = std::string(settings.effect->id);
    rp.strength = settings.strength;
    rp.param1 = settings.param1;
    rp.param2 = settings.param2;
    rp.param3 = settings.param3;
    rp.palette = std::clamp(settings.palette, 0, settings.effect->max_palette);
    rp.mirror = settings.mirror;
    rp.reset_state = settings.reset_state;
    rp.time_sec = time_sec;
    rp.dt_sec = std::clamp(dt_sec, 0.001f, 0.25f);

    out.width = in.width;
    out.height = in.height;

    std::string err;
    const auto t_fx = Clock::now();
    bool ok = false;
    if (using_vulkan_.load(std::memory_order_acquire) && vulkan_.is_ready()) {
        ok = vulkan_.process_frame(in.data.data(), in.width, in.height, rp, out.data, err);
        if (ok) {
            stats.used_gpu = true;
        } else {
            set_warning("Vulkan pass failed (" + err + "); falling back to CPU for this frame");
            ok = cpu_.process_frame(in.data.data(), in.width, in.height, rp, out.data, err);
            stats.used_gpu = false;
        }
    } else {
        ok = cpu_.process_frame(in.data.data(), in.width, in.height, rp, out.data, err);
        stats.used_gpu = false;
    }

    if (!ok) {
        set_warning("Effect processing failed: " + err);
        copy_rgb_with_mirror(in, settings.mirror, out);
    }

    stats.fx_ms = ms_since(t_fx);
    stats.total_ms = ms_since(t0);
    stats.fx_applied = ok;
}

} // namespace camfx
