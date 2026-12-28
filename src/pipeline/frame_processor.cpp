#include "pipeline/frame_processor.hpp"

#include "core/format_utils.hpp"
#include "gpu/embedded_shaders.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <utility>

namespace camfx {

namespace {

using Clock = std::chrono::steady_clock;

} // namespace

void copy_rgb_with_mirror(const FrameRGB& in, bool mirror, FrameRGB& out) {
    if (in.width <= 0 || in.height <= 0) {
        out.width = 0;
        out.height = 0;
        out.data.clear();
        return;
    }
    const size_t bytes = static_cast<size_t>(in.width) * static_cast<size_t>(in.height) * 3u;
    if (in.data.size() < bytes) {
        out.width = 0;
        out.height = 0;
        out.data.clear();
        return;
    }
    if (&in == &out) {
        if (!mirror) return;
        const int w = out.width;
        const int h = out.height;
        for (int y = 0; y < h; ++y) {
            uint8_t* row = out.data.data() + static_cast<size_t>(y) * static_cast<size_t>(w) * 3u;
            for (int x = 0; x < w / 2; ++x) {
                const int rx = w - 1 - x;
                std::swap(row[static_cast<size_t>(x) * 3u + 0], row[static_cast<size_t>(rx) * 3u + 0]);
                std::swap(row[static_cast<size_t>(x) * 3u + 1], row[static_cast<size_t>(rx) * 3u + 1]);
                std::swap(row[static_cast<size_t>(x) * 3u + 2], row[static_cast<size_t>(rx) * 3u + 2]);
            }
        }
        return;
    }
    out.width = in.width;
    out.height = in.height;
    out.data.resize(bytes);
    if (!mirror) {
        std::memcpy(out.data.data(), in.data.data(), bytes);
        return;
    }
    const int w = in.width;
    const int h = in.height;
    for (int y = 0; y < h; ++y) {
        const uint8_t* src = in.data.data() + static_cast<size_t>(y) * static_cast<size_t>(w) * 3u;
        uint8_t* dst = out.data.data() + static_cast<size_t>(y) * static_cast<size_t>(w) * 3u;
        for (int x = 0; x < w; ++x) {
            const int sx = w - 1 - x;
            dst[static_cast<size_t>(x) * 3u + 0] = src[static_cast<size_t>(sx) * 3u + 0];
            dst[static_cast<size_t>(x) * 3u + 1] = src[static_cast<size_t>(sx) * 3u + 1];
            dst[static_cast<size_t>(x) * 3u + 2] = src[static_cast<size_t>(sx) * 3u + 2];
        }
    }
}

bool fit_cover_rgb(const FrameRGB& src, int out_w, int out_h, FrameRGB& dst) {
    if (src.width <= 0 || src.height <= 0 || out_w <= 0 || out_h <= 0) return false;
    const size_t src_bytes = static_cast<size_t>(src.width) * static_cast<size_t>(src.height) * 3u;
    if (src.data.size() < src_bytes) return false;
    if (&src == &dst) {
        FrameRGB tmp;
        if (!fit_cover_rgb(src, out_w, out_h, tmp)) return false;
        dst = std::move(tmp);
        return true;
    }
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

void FrameProcessor::trigger_eye_event(EyeTriggerEvent ev) {
    pending_manual_event_.store(static_cast<int>(ev), std::memory_order_release);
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
        in.data.size() < static_cast<size_t>(in.width) * static_cast<size_t>(in.height) * 3u) {
        out.width = 0;
        out.height = 0;
        out.data.clear();
        return;
    }

    const float safe_time = sanitize_finite(time_sec, 0.0f);
    const float clamped_dt = clamp_finite(dt_sec, 0.001f, 0.25f, 1.0f / 30.0f);
    const std::string_view current_fx_id = settings.effect ? settings.effect->id : std::string_view{};
    const bool needs_face_mask = settings.fx_enabled && is_face_mask_effect(current_fx_id);
    const bool need_tracker = settings.blink.enabled || needs_face_mask;

    // Step 1: Optional Eye, Blink & 468-pt 3D Face Mesh Tracking (CPU ncnn BlazeFace + FaceMesh-Attention)
    EyeMeasurement eye{};
    if (need_tracker) {
        if (!eye_init_attempted_) {
            eye_init_attempted_ = true;
            std::string eye_err;
            const int eye_threads = std::clamp(opt_.threads, 1, 4);
            if (!eye_tracker_.init(eye_threads, eye_err)) {
                set_warning("Face/Eye tracker unavailable (" + eye_err + ")");
            }
        }
        if (eye_tracker_.is_ready()) {
            const auto t_eye = Clock::now();
            (void)eye_tracker_.process(in.data.data(), in.width, in.height, eye);
            stats.eye_ms = ms_since(t_eye);
        }
    }

    // Hold last valid face mesh briefly (0.35s) to prevent single-frame mask flicker
    if (eye.face_found) {
        last_valid_eye_ = eye;
        face_hold_sec_ = 0.35f;
    } else if (face_hold_sec_ > 0.0f) {
        face_hold_sec_ = std::max(0.0f, face_hold_sec_ - clamped_dt);
    }
    const EyeMeasurement& mask_eye = eye.face_found
                                         ? eye
                                         : (face_hold_sec_ > 0.0f ? last_valid_eye_ : eye);

    // Map tracked eye centers into output screen space (flip X if mirrored)
    float scr_lx = eye.face_found ? (settings.mirror ? (1.0f - eye.left_eye_x) : eye.left_eye_x) : last_left_eye_x_;
    float scr_ly = eye.face_found ? eye.left_eye_y : last_left_eye_y_;
    float scr_rx = eye.face_found ? (settings.mirror ? (1.0f - eye.right_eye_x) : eye.right_eye_x) : last_right_eye_x_;
    float scr_ry = eye.face_found ? eye.right_eye_y : last_right_eye_y_;
    if (eye.face_found) {
        last_left_eye_x_ = scr_lx;
        last_left_eye_y_ = scr_ly;
        last_right_eye_x_ = scr_rx;
        last_right_eye_y_ = scr_ry;
    }

    BlinkOutput bout = blink_trigger_.update(
        eye.face_found, eye.left_ear, eye.right_ear,
        scr_lx, scr_ly, scr_rx, scr_ry,
        clamped_dt, settings.blink, current_fx_id);

    const int manual_raw = pending_manual_event_.exchange(0, std::memory_order_acq_rel);
    if (manual_raw != 0) {
        const auto ev = static_cast<EyeTriggerEvent>(manual_raw);
        BlinkConfig eff_cfg = settings.blink;
        eff_cfg.enabled = true;
        if (ev == EyeTriggerEvent::Blink && eff_cfg.blink_mode == BlinkMode::Off) {
            eff_cfg.blink_mode = BlinkMode::Subliminal;
        }
        if (ev == EyeTriggerEvent::WinkLeft && eff_cfg.wink_left == WinkLeftAction::Off) {
            eff_cfg.wink_left = WinkLeftAction::Ripple;
        }
        if (ev == EyeTriggerEvent::WinkRight && eff_cfg.wink_right == WinkRightAction::Off) {
            eff_cfg.wink_right = WinkRightAction::Palette;
        }
        const float ex = (ev == EyeTriggerEvent::WinkLeft) ? scr_lx
                       : (ev == EyeTriggerEvent::WinkRight) ? scr_rx
                       : 0.5f * (scr_lx + scr_rx);
        const float ey = (ev == EyeTriggerEvent::WinkLeft) ? scr_ly
                       : (ev == EyeTriggerEvent::WinkRight) ? scr_ry
                       : 0.5f * (scr_ly + scr_ry);
        bout = blink_trigger_.fire_manual(ev, ex, ey, eff_cfg, current_fx_id);
    }

    stats.blink_out = bout;
    stats.blink_telemetry = blink_trigger_.telemetry();

    const bool effective_fx_enabled = bout.toggle_fx ? !settings.fx_enabled : settings.fx_enabled;

    if (!effective_fx_enabled || settings.effect == nullptr) {
        copy_rgb_with_mirror(in, settings.mirror, out);
        if (bout.overlay.active()) {
            apply_blink_overlay_rgb(out.data.data(), out.width, out.height, safe_time, bout.overlay, opt_.threads);
        }
        stats.total_ms = ms_since(t0);
        stats.fx_applied = false;
        return;
    }

    // Resolve active effect for this frame (subliminal flash temporarily overrides effect!)
    const EffectInfo* render_fx = settings.effect;
    bool using_subliminal = false;
    if (!bout.subliminal_effect.empty()) {
        if (const EffectInfo* sub = find_effect(bout.subliminal_effect)) {
            render_fx = sub;
            using_subliminal = true;
        }
    }

    EffectRenderParams rp;
    rp.effect_id = std::string(render_fx->id);
    rp.strength = using_subliminal ? 1.0f : settings.strength;
    rp.param1 = using_subliminal ? render_fx->param1.default_value : settings.param1;
    rp.param2 = using_subliminal ? render_fx->param2.default_value : settings.param2;
    rp.param3 = using_subliminal ? render_fx->param3.default_value : settings.param3;
    rp.palette = using_subliminal
                     ? render_fx->default_palette
                     : std::clamp(settings.palette, 0, render_fx->max_palette);
    rp.mirror = settings.mirror;
    rp.reset_state = settings.reset_state || bout.reset_temporal;
    rp.time_sec = safe_time;
    rp.dt_sec = clamped_dt;
    rp.blink_overlay = bout.overlay;
    if (is_face_mask_effect(render_fx->id)) {
        rp.face_mask = build_face_mask_gpu_data(mask_eye, settings.mirror);
    }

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
