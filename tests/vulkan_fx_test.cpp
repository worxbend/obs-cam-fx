#include "effects/cpu_fallback.hpp"
#include "effects/effect_registry.hpp"
#include "gpu/embedded_shaders.hpp"
#include "gpu/vulkan_engine.hpp"
#include "pipeline/frame_processor.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <string>
#include <string_view>
#include <vector>

namespace {

// Avoid third-party Vulkan ICD dlopen leak/race noise under ASan/TSan.
#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
constexpr bool kAllowVulkan = false;
#elif defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer)
constexpr bool kAllowVulkan = false;
#else
constexpr bool kAllowVulkan = true;
#endif
#else
constexpr bool kAllowVulkan = true;
#endif

int g_failures = 0;

void check(bool cond, const std::string& msg, int line) {
    if (!cond) {
        std::cerr << "FAIL [vulkan_fx_test.cpp:" << line << "]: " << msg << "\n";
        ++g_failures;
    }
}

#define CHECK(cond, msg) check((cond), (msg), __LINE__)

// Generates a rich asymmetric synthetic portrait/scene RGB24 image with gradients,
// high-contrast geometric edges, skin-tone face region, and left-right asymmetry
// (so mirror flips are unmistakable).
std::vector<uint8_t> make_test_image(int w, int h) {
    std::vector<uint8_t> img(static_cast<size_t>(w) * static_cast<size_t>(h) * 3u);
    for (int y = 0; y < h; ++y) {
        const float v = static_cast<float>(y) / static_cast<float>(h - 1);
        for (int x = 0; x < w; ++x) {
            const float u = static_cast<float>(x) / static_cast<float>(w - 1);

            // Asymmetric studio background gradient (warm left, cool deep blue right)
            float r = 0.15f + 0.55f * (1.0f - u) + 0.15f * std::sin(v * 10.0f);
            float g = 0.18f + 0.35f * v + 0.10f * std::cos(u * 12.0f);
            float b = 0.20f + 0.60f * u;

            // Bright corner marker on top-left only (strong mirror test signal)
            if (x < w / 5 && y < h / 4) {
                r = 0.96f;
                g = 0.12f;
                b = 0.08f;
            }
            // Dark checker patch on bottom-right
            if (x > (w * 3) / 4 && y > (h * 3) / 4) {
                const bool chk = (((x / 8) + (y / 8)) & 1) == 0;
                r = chk ? 0.92f : 0.06f;
                g = chk ? 0.92f : 0.06f;
                b = chk ? 0.88f : 0.08f;
            }

            // Center portrait oval with warm skin tone & facial shading
            const float dx = (u - 0.52f) / 0.22f;
            const float dy = (v - 0.48f) / 0.32f;
            const float d2 = dx * dx + dy * dy;
            if (d2 < 1.0f) {
                const float shade = 0.65f + 0.35f * std::sqrt(std::max(0.0f, 1.0f - d2));
                r = 0.86f * shade;
                g = 0.64f * shade;
                b = 0.50f * shade;

                // Dark eyes for strong local edge contrast
                const float ex1 = (u - 0.44f) / 0.03f;
                const float ey1 = (v - 0.42f) / 0.025f;
                const float ex2 = (u - 0.60f) / 0.03f;
                const float ey2 = (v - 0.42f) / 0.025f;
                if (ex1 * ex1 + ey1 * ey1 < 1.0f || ex2 * ex2 + ey2 * ey2 < 1.0f) {
                    r = 0.05f;
                    g = 0.05f;
                    b = 0.08f;
                }
            }

            const size_t i = (static_cast<size_t>(y) * static_cast<size_t>(w) + static_cast<size_t>(x)) * 3u;
            img[i + 0] = static_cast<uint8_t>(std::clamp(r, 0.0f, 1.0f) * 255.0f + 0.5f);
            img[i + 1] = static_cast<uint8_t>(std::clamp(g, 0.0f, 1.0f) * 255.0f + 0.5f);
            img[i + 2] = static_cast<uint8_t>(std::clamp(b, 0.0f, 1.0f) * 255.0f + 0.5f);
        }
    }
    return img;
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
    const std::vector<uint8_t> shifted = shift_x(img, w, h, 14);
    const std::vector<uint8_t> mirrored = flip_x(img, w, h);

    std::vector<uint8_t> out;
    std::string err;

    // 1. Test ALL 25 effects: init, run without error, non-black, finite, visibly transformed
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

        // For reaction_diffusion, run a few steps so Turing pattern grows visibly
        if (e.id == "reaction_diffusion") {
            const int steps = is_gpu ? 10 : 3;
            for (int f = 1; f < steps; ++f) {
                p.reset_state = false;
                p.time_sec += p.dt_sec;
                ok = engine.process_frame(img.data(), w, h, p, out, err);
                CHECK(ok, label + " reaction_diffusion step failed: " + err);
            }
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

    // 2. Multi-frame temporal evolution for voronoi_stipple, reaction_diffusion, slit_scan, motion_echo
    {
        // voronoi_stipple (on GPU runs full JFA+Lloyd relaxation; on CPU runs stateful stipple)
        const auto* e = camfx::find_effect("voronoi_stipple");
        CHECK(e != nullptr, "voronoi_stipple missing");
        camfx::EffectRenderParams p = default_params_for(*e);
        std::vector<uint8_t> f0, fN;
        CHECK(engine.process_frame(img.data(), w, h, p, f0, err), label + " voronoi f0 failed: " + err);
        const int frames = is_gpu ? 10 : 3;
        for (int i = 1; i < frames; ++i) {
            p.reset_state = false;
            p.time_sec += p.dt_sec;
            CHECK(engine.process_frame(img.data(), w, h, p, fN, err), label + " voronoi fN failed: " + err);
        }
        if (is_gpu) {
            const ImageMetrics ev = compute_metrics(fN, f0);
            CHECK(ev.mad_from_ref > 1.0, label + " voronoi_stipple did not evolve across Lloyd relaxation frames (MAD=" + std::to_string(ev.mad_from_ref) + ")");
        }
    }
    {
        // reaction_diffusion temporal evolution
        const auto* e = camfx::find_effect("reaction_diffusion");
        camfx::EffectRenderParams p = default_params_for(*e);
        std::vector<uint8_t> f0, fN;
        CHECK(engine.process_frame(img.data(), w, h, p, f0, err), label + " reaction_diffusion f0 failed: " + err);
        const int frames = is_gpu ? 12 : 4;
        for (int i = 1; i < frames; ++i) {
            p.reset_state = false;
            p.time_sec += p.dt_sec;
            CHECK(engine.process_frame(img.data(), w, h, p, fN, err), label + " reaction_diffusion fN failed: " + err);
        }
        const ImageMetrics ev = compute_metrics(fN, f0);
        CHECK(ev.mad_from_ref > 1.0, label + " reaction_diffusion did not evolve over frames (MAD=" + std::to_string(ev.mad_from_ref) + ")");
    }
    {
        // slit_scan temporal sweep evolution
        const auto* e = camfx::find_effect("slit_scan");
        camfx::EffectRenderParams p = default_params_for(*e);
        p.time_sec = 0.2f;
        std::vector<uint8_t> f0, fN;
        CHECK(engine.process_frame(img.data(), w, h, p, f0, err), label + " slit_scan f0 failed: " + err);
        for (int i = 1; i <= 8; ++i) {
            p.reset_state = false;
            p.time_sec += 0.12f;
            const auto& cur = (i % 2 == 0) ? img : shifted;
            CHECK(engine.process_frame(cur.data(), w, h, p, fN, err), label + " slit_scan fN failed: " + err);
        }
        const ImageMetrics ev = compute_metrics(fN, f0);
        CHECK(ev.mad_from_ref > 1.0, label + " slit_scan did not evolve across sweep frames (MAD=" + std::to_string(ev.mad_from_ref) + ")");
    }
    {
        // motion_echo temporal trail evolution
        const auto* e = camfx::find_effect("motion_echo");
        camfx::EffectRenderParams p = default_params_for(*e);
        std::vector<uint8_t> f0, f1, f2;
        CHECK(engine.process_frame(img.data(), w, h, p, f0, err), label + " motion_echo f0 failed: " + err);
        p.reset_state = false;
        p.time_sec += p.dt_sec;
        CHECK(engine.process_frame(shifted.data(), w, h, p, f1, err), label + " motion_echo f1 failed: " + err);
        p.time_sec += p.dt_sec;
        const std::vector<uint8_t> shifted2 = shift_x(img, w, h, 28);
        CHECK(engine.process_frame(shifted2.data(), w, h, p, f2, err), label + " motion_echo f2 failed: " + err);
        const ImageMetrics ev = compute_metrics(f2, f0);
        CHECK(ev.mad_from_ref > 2.0, label + " motion_echo did not evolve with motion (MAD=" + std::to_string(ev.mad_from_ref) + ")");
    }

    // 3. strength = 0.0 passthrough on ALL 25 effects!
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
}

void test_embedded_shaders_match_registry() {
    CHECK(camfx::embedded_shader_count() >= 37, "Expected >= 37 embedded SPIR-V shaders");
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

    if (g_failures > 0) {
        std::cerr << "vulkan_fx_test: " << g_failures << " failure(s)\n";
        return 1;
    }
    std::cout << "vulkan_fx_test: ALL PASSED (all " << camfx::all_effects().size()
              << " effects verified on "
              << (ran_vulkan ? "Vulkan GPU + CPU fallback" : "CPU fallback") << ")\n";
    return 0;
}
