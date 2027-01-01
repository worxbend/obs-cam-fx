#include "capture/capture_health.hpp"
#include "core/latest_slot.hpp"
#include "effects/cpu_fallback.hpp"
#include "effects/effect_registry.hpp"
#include "gpu/embedded_shaders.hpp"
#include "gpu/vulkan_engine.hpp"
#include "pipeline/frame_processor.hpp"
#include "pipeline/live_pipeline.hpp"
#include "test_utils.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace {

using camfx::test_utils::kAllowVulkan;

int g_failures = 0;

void check(bool cond, const std::string& msg, int line) {
    if (!cond) {
        std::cerr << "FAIL [vulkan_fx_test.cpp:" << line << "]: " << msg << "\n";
        ++g_failures;
    }
}

#define CHECK(cond, msg) check((cond), (msg), __LINE__)

std::vector<uint8_t> make_test_image(int w, int h) {
    return camfx::test_utils::make_synthetic_portrait_rgb(w, h);
}

std::vector<uint8_t> shift_x(const std::vector<uint8_t>& src, int w, int h, int dx) {
    std::vector<uint8_t> dst(src.size());
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const int sx = std::clamp(x - dx, 0, w - 1);
            const size_t di = (static_cast<size_t>(y) * w + x) * 3u;
            const size_t si = (static_cast<size_t>(y) * w + sx) * 3u;
            dst[di + 0] = src[si + 0];
            dst[di + 1] = src[si + 1];
            dst[di + 2] = src[si + 2];
        }
    }
    return dst;
}

std::vector<uint8_t> flip_x(const std::vector<uint8_t>& src, int w, int h) {
    std::vector<uint8_t> dst(src.size());
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const int sx = w - 1 - x;
            const size_t di = (static_cast<size_t>(y) * w + x) * 3u;
            const size_t si = (static_cast<size_t>(y) * w + sx) * 3u;
            dst[di + 0] = src[si + 0];
            dst[di + 1] = src[si + 1];
            dst[di + 2] = src[si + 2];
        }
    }
    return dst;
}

struct ImageMetrics {
    double mean_luma = 0.0;
    double stddev_luma = 0.0;
    double mad_from_ref = 0.0;
    uint8_t max_abs_diff = 0;
};

ImageMetrics compute_metrics(const std::vector<uint8_t>& img, const std::vector<uint8_t>& ref) {
    ImageMetrics m;
    const size_t pixels = img.size() / 3u;
    if (pixels == 0) return m;
    double sum_l = 0.0;
    double sum_l2 = 0.0;
    double sum_diff = 0.0;
    uint8_t max_d = 0;
    for (size_t i = 0; i < pixels; ++i) {
        const double r = img[i * 3 + 0];
        const double g = img[i * 3 + 1];
        const double b = img[i * 3 + 2];
        const double l = 0.2126 * r + 0.7152 * g + 0.0722 * b;
        sum_l += l;
        sum_l2 += l * l;
        if (ref.size() == img.size()) {
            for (size_t c = 0; c < 3; ++c) {
                const int d = std::abs(static_cast<int>(img[i * 3 + c]) - static_cast<int>(ref[i * 3 + c]));
                sum_diff += static_cast<double>(d);
                if (d > max_d) max_d = static_cast<uint8_t>(d);
            }
        }
    }
    m.mean_luma = sum_l / static_cast<double>(pixels);
    const double var = std::max(0.0, sum_l2 / static_cast<double>(pixels) - m.mean_luma * m.mean_luma);
    m.stddev_luma = std::sqrt(var);
    m.mad_from_ref = (ref.size() == img.size()) ? (sum_diff / static_cast<double>(img.size())) : 0.0;
    m.max_abs_diff = max_d;
    return m;
}

camfx::EffectRenderParams default_params_for(const camfx::EffectInfo& e) {
    camfx::EffectRenderParams p;
    p.effect_id = std::string(e.id);
    p.strength = 1.0f;
    p.param1 = e.param1.default_value;
    p.param2 = e.param2.default_value;
    p.param3 = e.param3.default_value;
    p.palette = e.default_palette;
    p.mirror = false;
    p.reset_state = true;
    p.time_sec = std::max(e.one_shot_time_sec, 0.5f);
    p.dt_sec = 1.0f / 30.0f;
    return p;
}

template <typename Engine>
void run_engine_suite(Engine& engine, const std::string& label,
                      const std::vector<uint8_t>& img, int w, int h, bool is_gpu) {
    (void)is_gpu;
    const std::vector<uint8_t> shifted = shift_x(img, w, h, 14);
    const std::vector<uint8_t> mirrored = flip_x(img, w, h);

    std::vector<uint8_t> out;
    std::string err;

    // 1. Test ALL 21 effects: init, run without error, non-black, finite, visibly transformed
    for (const camfx::EffectInfo& e : camfx::all_effects()) {
        camfx::EffectRenderParams p = default_params_for(e);
        err.clear();
        bool ok = engine.process_frame(img.data(), w, h, p, out, err);
        CHECK(ok, label + " effect '" + std::string(e.id) + "' frame 0 failed: " + err);
        CHECK(out.size() == img.size(), label + " effect '" + std::string(e.id) + "' wrong output size");

        // For motion_echo, frame 0 cleanly initializes trails to zero (no black flash),
        // so feed a shifted frame 1 to trigger motion trails!
        if (e.id == "motion_echo") {
            p.reset_state = false;
            p.time_sec += p.dt_sec;
            ok = engine.process_frame(shifted.data(), w, h, p, out, err);
            CHECK(ok, label + " motion_echo frame 1 failed: " + err);
            const ImageMetrics m = compute_metrics(out, shifted);
            CHECK(m.mean_luma > 5.0, label + " motion_echo output is black (luma=" + std::to_string(m.mean_luma) + ")");
            CHECK(m.stddev_luma > 2.0, label + " motion_echo output has zero variance");
            CHECK(m.mad_from_ref > 1.0, label + " motion_echo output not visibly transformed (MAD=" + std::to_string(m.mad_from_ref) + ")");
            continue;
        }

        const ImageMetrics m = compute_metrics(out, img);
        CHECK(std::isfinite(m.mean_luma) && std::isfinite(m.mad_from_ref),
              label + " effect '" + std::string(e.id) + "' non-finite stats");
        CHECK(m.mean_luma > 3.0,
              label + " effect '" + std::string(e.id) + "' produced black output (mean_luma=" + std::to_string(m.mean_luma) + ")");
        CHECK(m.stddev_luma > 1.0,
              label + " effect '" + std::string(e.id) + "' produced flat constant output (stddev=" + std::to_string(m.stddev_luma) + ")");
        CHECK(m.mad_from_ref > 0.5,
              label + " effect '" + std::string(e.id) + "' output indistinguishable from input (MAD=" + std::to_string(m.mad_from_ref) + ")");
    }

    // 2. Multi-frame temporal evolution for motion-reactive effects
    {
        const std::vector<uint8_t> shifted2 = shift_x(img, w, h, 28);
        for (std::string_view motion_fx : {"motion_echo", "water_ripple", "fluid_ink", "steam_glass", "motion_fire", "ferrofluid"}) {
            const auto* e = camfx::find_effect(motion_fx);
            CHECK(e != nullptr, label + " missing motion effect " + std::string(motion_fx));
            if (!e) continue;
            camfx::EffectRenderParams p = default_params_for(*e);
            std::vector<uint8_t> f0, f1, f2;
            CHECK(engine.process_frame(img.data(), w, h, p, f0, err), label + " " + std::string(motion_fx) + " f0 failed: " + err);
            p.reset_state = false;
            p.time_sec += p.dt_sec;
            CHECK(engine.process_frame(shifted.data(), w, h, p, f1, err), label + " " + std::string(motion_fx) + " f1 failed: " + err);
            p.time_sec += p.dt_sec;
            CHECK(engine.process_frame(shifted2.data(), w, h, p, f2, err), label + " " + std::string(motion_fx) + " f2 failed: " + err);
            const ImageMetrics ev = compute_metrics(f2, f0);
            CHECK(ev.mad_from_ref > 2.0, label + " " + std::string(motion_fx) + " did not evolve with motion (MAD=" + std::to_string(ev.mad_from_ref) + ")");
        }
    }

    // 3. strength = 0.0 passthrough on ALL 21 effects!
    for (const camfx::EffectInfo& e : camfx::all_effects()) {
        camfx::EffectRenderParams p = default_params_for(e);
        p.strength = 0.0f;
        p.mirror = false;
        err.clear();
        CHECK(engine.process_frame(img.data(), w, h, p, out, err),
              label + " strength=0 failed for " + std::string(e.id) + ": " + err);
        const ImageMetrics m = compute_metrics(out, img);
        CHECK(m.max_abs_diff <= 2,
              label + " strength=0 did not passthrough for " + std::string(e.id) +
                  " (max_diff=" + std::to_string(m.max_abs_diff) + ", MAD=" + std::to_string(m.mad_from_ref) + ")");
    }

    // 4. mirror = true horizontal flip check (both strength=0 and active effect)
    {
        const auto* e = camfx::find_effect("pixelize");
        camfx::EffectRenderParams p = default_params_for(*e);
        p.strength = 0.0f;
        p.mirror = true;
        CHECK(engine.process_frame(img.data(), w, h, p, out, err), label + " mirror+strength=0 failed: " + err);
        const ImageMetrics m_mir = compute_metrics(out, mirrored);
        const ImageMetrics m_orig = compute_metrics(out, img);
        CHECK(m_mir.max_abs_diff <= 2, label + " mirror=true strength=0 did not match flipped input (max_diff=" + std::to_string(m_mir.max_abs_diff) + ")");
        CHECK(m_orig.mad_from_ref > 15.0, label + " test image not asymmetric enough for mirror check");

        // Also check mirror=true with strength=1.0 on halftone (deterministic spatial effect)
        const auto* ht = camfx::find_effect("halftone");
        camfx::EffectRenderParams p_unmir = default_params_for(*ht);
        p_unmir.mirror = false;
        std::vector<uint8_t> out_unmir, out_mir;
        CHECK(engine.process_frame(img.data(), w, h, p_unmir, out_unmir, err), label + " halftone unmir failed");
        camfx::EffectRenderParams p_mir = p_unmir;
        p_mir.mirror = true;
        CHECK(engine.process_frame(img.data(), w, h, p_mir, out_mir, err), label + " halftone mir failed");
        const ImageMetrics diff_lr = compute_metrics(out_mir, out_unmir);
        CHECK(diff_lr.mad_from_ref > 10.0, label + " mirror=true with active effect produced identical unmirrored output");
    }

    // 5. Blink & Wink GPU/CPU post-overlay check (reality glitch + eye sparkle ripple)
    {
        const auto* e = camfx::find_effect("pixelize");
        camfx::EffectRenderParams p_base = default_params_for(*e);
        std::vector<uint8_t> out_base, out_ov;
        CHECK(engine.process_frame(img.data(), w, h, p_base, out_base, err), label + " blink overlay base failed");

        camfx::EffectRenderParams p_ov = p_base;
        p_ov.blink_overlay.glitch_intensity = 0.85f;
        p_ov.blink_overlay.glitch_seed = 2.74f;
        p_ov.blink_overlay.ripple_age = 0.28f;
        p_ov.blink_overlay.ripple_x = 0.44f;
        p_ov.blink_overlay.ripple_y = 0.42f;
        p_ov.blink_overlay.ripple_style = 0;
        CHECK(engine.process_frame(img.data(), w, h, p_ov, out_ov, err), label + " blink overlay pass failed: " + err);
        const ImageMetrics diff_ov = compute_metrics(out_ov, out_base);
        CHECK(diff_ov.mad_from_ref > 3.0,
              label + " blink_fx_overlay produced no visible effect (MAD=" + std::to_string(diff_ov.mad_from_ref) + ")");
    }

    // 6. Error paths, resolution changes, and shader edge-case regressions
    {
        camfx::EffectRenderParams p = default_params_for(camfx::default_effect());
        CHECK(!engine.process_frame(nullptr, w, h, p, out, err), label + " nullptr input must fail");
        CHECK(!engine.process_frame(img.data(), 0, h, p, out, err), label + " 0 width must fail");
        CHECK(!engine.process_frame(img.data(), w, -4, p, out, err), label + " negative height must fail");
        CHECK(!engine.process_frame(img.data(), 8193, h, p, out, err), label + " >8192 width must fail");
        p.effect_id = "no_such_effect";
        CHECK(!engine.process_frame(img.data(), w, h, p, out, err), label + " unknown effect must fail");

        // Mid-stream resolution change
        const std::vector<uint8_t> small_img = make_test_image(160, 120);
        p = default_params_for(*camfx::find_effect("halftone"));
        CHECK(engine.process_frame(small_img.data(), 160, 120, p, out, err), label + " resize 160x120 failed: " + err);
        CHECK(out.size() == small_img.size(), label + " resized output size mismatch");

        // redacted_bar with has_tracker_data=true, face_found=false must passthrough
        p = default_params_for(*camfx::find_effect("redacted_bar"));
        p.face_mask.has_tracker_data = true;
        p.face_mask.face_found = false;
        p.face_mask.packed.fill(0.0f);
        CHECK(engine.process_frame(small_img.data(), 160, 120, p, out, err), label + " redacted_bar no-face failed: " + err);
        CHECK(compute_metrics(out, small_img).max_abs_diff <= 1, label + " redacted_bar no-face must passthrough");

        // redacted_bar with coinciding eyes (normalize(0) regression) + negative time_sec
        p.face_mask = camfx::make_synthetic_face_mask();
        p.face_mask.has_tracker_data = true;
        p.face_mask.left_eye_x = 0.5f;
        p.face_mask.left_eye_y = 0.5f;
        p.face_mask.right_eye_x = 0.5f;
        p.face_mask.right_eye_y = 0.5f;
        p.face_mask.packed[2 * 4 + 0] = 0.5f;
        p.face_mask.packed[2 * 4 + 1] = 0.5f;
        p.face_mask.packed[2 * 4 + 2] = 0.5f;
        p.face_mask.packed[2 * 4 + 3] = 0.5f;
        p.time_sec = -5.0f;
        CHECK(engine.process_frame(small_img.data(), 160, 120, p, out, err), label + " redacted_bar coinciding eyes failed: " + err);
        CHECK(compute_metrics(out, small_img).mean_luma > 3.0, label + " redacted_bar coinciding eyes produced degenerate output");

        // Uniform dark frame on glitch Palette 2 & uniform gray on neon_edges (pow/atan NaN regressions)
        const std::vector<uint8_t> black(160 * 120 * 3, 0);
        p = default_params_for(*camfx::find_effect("glitch"));
        p.palette = 2;
        p.time_sec = -1.0f;
        CHECK(engine.process_frame(black.data(), 160, 120, p, out, err), label + " glitch pal2 dark frame failed: " + err);

        const std::vector<uint8_t> flat(160 * 120 * 3, 128);
        p = default_params_for(*camfx::find_effect("neon_edges"));
        CHECK(engine.process_frame(flat.data(), 160, 120, p, out, err), label + " neon_edges flat frame failed: " + err);
    }
}

void test_embedded_shaders_match_registry() {
    CHECK(camfx::embedded_shader_count() >= 27, "Expected >= 27 embedded SPIR-V shaders");
    const camfx::EmbeddedShader* ov = camfx::find_embedded_shader("blink_fx_overlay");
    CHECK(ov != nullptr && ov->words != nullptr && ov->word_count > 0,
          "Missing embedded SPIR-V shader 'blink_fx_overlay'");
    for (const camfx::EffectInfo& e : camfx::all_effects()) {
        for (const camfx::EffectPass& pass : e.passes) {
            const camfx::EmbeddedShader* sh = camfx::find_embedded_shader(pass.shader_name);
            CHECK(sh != nullptr && sh->words != nullptr && sh->word_count > 0,
                  "Missing embedded SPIR-V shader '" + std::string(pass.shader_name) +
                      "' referenced by effect '" + std::string(e.id) + "'");
        }
    }
}

void test_frame_processor_bypass_and_mirror(bool force_cpu, bool expect_vulkan) {
    constexpr int W = 160;
    constexpr int H = 120;
    camfx::FrameRGB in;
    in.width = W;
    in.height = H;
    in.data = make_test_image(W, H);

    camfx::FrameProcessor proc({force_cpu, -1, 4});
    std::string err;
    CHECK(proc.init(err), "FrameProcessor::init failed: " + err);
    if (force_cpu) {
        CHECK(!proc.uses_vulkan(), "Expected FrameProcessor with force_cpu=true to stay on CPU");
    } else if (expect_vulkan) {
        CHECK(proc.uses_vulkan(), "Expected FrameProcessor to use Vulkan GPU");
    } else {
        CHECK(!proc.uses_vulkan(), "Expected FrameProcessor to fall back to CPU without Vulkan");
        CHECK(!proc.take_runtime_warning().empty(), "Expected fallback warning when Vulkan is unavailable");
    }

    camfx::RenderSettings s;
    s.effect = &camfx::default_effect();
    s.fx_enabled = false;
    s.mirror = true;

    camfx::FrameRGB out;
    camfx::FrameStats stats;
    proc.process(in, 0.0f, 1.0f / 30.0f, s, out, stats);
    CHECK(!stats.fx_applied, "fx_enabled=false should not apply fx");
    const std::vector<uint8_t> mirrored = flip_x(in.data, W, H);
    const ImageMetrics m = compute_metrics(out.data, mirrored);
    CHECK(m.max_abs_diff == 0, "FrameProcessor bypass+mirror must match flipped input exactly");

    // Bounds & aliasing guards on copy_rgb_with_mirror and fit_cover_rgb
    {
        camfx::FrameRGB bad_in;
        bad_in.width = 64;
        bad_in.height = 64;
        bad_in.data.resize(10); // truncated
        camfx::FrameRGB dst = out;
        camfx::copy_rgb_with_mirror(bad_in, true, dst);
        CHECK(dst.width == 0 && dst.height == 0 && dst.data.empty(),
              "copy_rgb_with_mirror must clear output on truncated input");
        CHECK(!camfx::fit_cover_rgb(bad_in, 32, 32, dst),
              "fit_cover_rgb must reject truncated source buffer");

        // In-place aliasing for copy_rgb_with_mirror and fit_cover_rgb
        camfx::FrameRGB aliased = in;
        camfx::copy_rgb_with_mirror(aliased, true, aliased);
        CHECK(compute_metrics(aliased.data, mirrored).max_abs_diff == 0,
              "in-place copy_rgb_with_mirror(mirror=true) must match flipped input");
        CHECK(camfx::fit_cover_rgb(aliased, 80, 60, aliased),
              "in-place fit_cover_rgb must succeed");
        CHECK(aliased.width == 80 && aliased.height == 60 && aliased.data.size() == 80u * 60u * 3u,
              "in-place fit_cover_rgb output dimensions mismatch");

        // FrameProcessor::process with invalid input must clear stale output
        camfx::FrameRGB stale = out;
        proc.process(bad_in, std::numeric_limits<float>::quiet_NaN(),
                     std::numeric_limits<float>::quiet_NaN(), s, stale, stats);
        CHECK(stale.width == 0 && stale.height == 0 && stale.data.empty(),
              "FrameProcessor::process must clear stale output on invalid input");
    }

    // Explicit out-of-range --gpu index must fail init
    if constexpr (kAllowVulkan) {
        camfx::VulkanEngine uninit_vk;
        std::vector<uint8_t> tmp_out;
        std::string vk_err;
        CHECK(!uninit_vk.process_frame(in.data.data(), W, H, {}, tmp_out, vk_err),
              "Uninitialized VulkanEngine::process_frame must fail");
        CHECK(!uninit_vk.init(63, vk_err), "Out-of-range VulkanEngine::init(63) must fail");

        camfx::FrameProcessor bad_gpu_proc({false, 63, 2});
        CHECK(!bad_gpu_proc.init(vk_err), "FrameProcessor::init with out-of-range gpu_index must fail");
    }
}

void test_live_pipeline_and_resilience_primitives() {
    // 1. LatestSlot::try_take and published_count
    {
        camfx::LatestSlot<int> slot;
        int out = 0;
        CHECK(!slot.try_take(out), "empty LatestSlot::try_take must return false");
        int a = 42;
        int b = 99;
        slot.publish(a);
        slot.publish(b);
        CHECK(slot.published_count() == 2 && slot.dropped_count() == 1,
              "LatestSlot published/dropped count mismatch");
        CHECK(slot.try_take(out) && out == 99, "LatestSlot::try_take must return latest value");
        CHECK(!slot.try_take(out), "LatestSlot::try_take after consume must return false");
    }

    // 2. CaptureHealth needs_reopen() & FatalExit progression
    {
        camfx::CaptureHealth health;
        const auto d = health.classify_grab_failure(1000, 1, true);
        CHECK(d.action == camfx::GrabFailureAction::Reopen && health.needs_reopen(),
              "disconnected grab must set needs_reopen()");
        for (int i = 0; i < camfx::CaptureHealth::kMaxReopenAttempts; ++i) {
            const auto r = health.plan_reopen(1000 + i * 100);
            CHECK(r.action == camfx::ReopenAction::Reopen, "expected Reopen before max attempts");
            (void)health.record_reopen_failure(1050 + i * 100);
            CHECK(health.needs_reopen(), "needs_reopen() must stay true after reopen failure");
        }
        const auto fatal = health.plan_reopen(3000);
        CHECK(fatal.action == camfx::ReopenAction::FatalExit,
              "plan_reopen() must return FatalExit after kMaxReopenAttempts");
    }

    // 3. LivePipeline end-to-end CPU test (start/stop, control apply, telemetry, max_frames)
    {
        camfx::FrameProcessor proc({true, -1, 2});
        std::string err;
        CHECK(proc.init(err), "LivePipeline FrameProcessor init failed: " + err);

        camfx::LiveOptions opt;
        opt.max_frames = 3;
        opt.always_process = true;

        camfx::RenderSettings init_settings;
        init_settings.effect = &camfx::default_effect();

        camfx::LivePipeline pipe(proc, nullptr, nullptr, opt, init_settings);

        // Apply valid & invalid controls
        camfx::ControlRequest ctrl;
        ctrl.effect = "halftone";
        ctrl.wink_left = "toggle_fx";
        pipe.apply_control(ctrl);
        auto st = pipe.status();
        CHECK(st.effect == "halftone", "LivePipeline::apply_control effect switch failed");
        CHECK(st.blink_enabled && st.wink_left == "toggle_fx",
              "LivePipeline::apply_control wink_left should auto-enable blink_enabled");

        camfx::ControlRequest bad_ctrl;
        bad_ctrl.effect = "not_a_real_effect";
        pipe.apply_control(bad_ctrl);
        st = pipe.status();
        CHECK(st.rejected == 1 && !st.rejected_note.empty(), "LivePipeline should record rejected control");
        CHECK(!pipe.take_messages().empty(), "LivePipeline should queue rejection message");

        const std::string tjson = pipe.telemetry_json(30.0);
        CHECK(tjson.find("\"effect\":\"halftone\"") != std::string::npos, "telemetry_json missing effect");

        pipe.start();
        const std::vector<uint8_t> rgb = make_test_image(96, 72);
        for (int i = 0; i < 6 && !pipe.finished(); ++i) {
            camfx::PipelineFrame f;
            f.rgb.width = 96;
            f.rgb.height = 72;
            f.rgb.data = rgb;
            f.t_ms = i * 33;
            pipe.submit(f);
            std::this_thread::sleep_for(std::chrono::milliseconds(15));
        }
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        while (!pipe.finished() && std::chrono::steady_clock::now() < deadline) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        pipe.stop();
        CHECK(pipe.finished() && pipe.status().frames >= 3,
              "LivePipeline should process max_frames and finish cleanly");
    }
}

} // namespace

int main() {
    test_embedded_shaders_match_registry();

    const char* req_vk_env = std::getenv("CAMFX_REQUIRE_VULKAN");
    const bool require_vk = (req_vk_env != nullptr && std::string_view(req_vk_env) == "1");

    constexpr int W = 320;
    constexpr int H = 240;
    const std::vector<uint8_t> img = make_test_image(W, H);

    bool ran_vulkan = false;
    if constexpr (kAllowVulkan) {
        const auto devices = camfx::list_vulkan_devices();
        bool has_compute_vk = false;
        for (const auto& d : devices) {
            std::cout << "Detected Vulkan[" << d.index << "]: " << d.name
                      << " (" << d.type << ", " << d.vram_mb << " MB VRAM, compute="
                      << (d.has_compute ? "yes" : "no") << ")\n";
            if (d.has_compute) has_compute_vk = true;
        }
        if (require_vk) {
            CHECK(has_compute_vk, "Expected at least one Vulkan compute device (CAMFX_REQUIRE_VULKAN=1)");
        }
        if (has_compute_vk) {
            camfx::VulkanEngine vk;
            std::string err;
            CHECK(vk.init(-1, err), "VulkanEngine::init failed: " + err);
            if (vk.is_ready()) {
                ran_vulkan = true;
                std::cout << "Running VulkanEngine test suite on: " << vk.backend_label() << "\n";
                run_engine_suite(vk, "Vulkan", img, W, H, true);
            }
        } else if (!require_vk) {
            std::cout << "Skipping VulkanEngine test suite (no Vulkan compute device available)\n";
        }
    } else {
        std::cout << "Skipping VulkanEngine test suite (built with ASan/TSan)\n";
    }

    // CPU fallback engine suite
    {
        camfx::CpuFallback cpu(4);
        std::cout << "Running CpuFallback test suite (4 threads)\n";
        run_engine_suite(cpu, "CpuFallback", img, W, H, false);
    }

    test_frame_processor_bypass_and_mirror(!kAllowVulkan, ran_vulkan);
    test_live_pipeline_and_resilience_primitives();

    if (g_failures > 0) {
        std::cerr << "vulkan_fx_test: " << g_failures << " failure(s)\n";
        return 1;
    }
    std::cout << "vulkan_fx_test: ALL PASSED (all " << camfx::all_effects().size()
              << " effects verified on "
              << (ran_vulkan ? "Vulkan GPU + CPU fallback" : "CPU fallback") << ")\n";
    return 0;
}
