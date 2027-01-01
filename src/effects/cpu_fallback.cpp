#include "effects/cpu_fallback.hpp"

#include "core/format_utils.hpp"
#include "core/glyph_atlas.hpp"
#include "effects/effect_registry.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <functional>
#include <mutex>
#include <string_view>
#include <thread>
#include <vector>

namespace camfx {

namespace {

constexpr float kTau = 6.28318530718f;

enum class CpuEffect {
    Unknown,
    Pixelize,
    Halftone,
    Ascii,
    Kuwahara,
    Watercolor,
    Charcoal,
    Woodcut,
    Crt,
    Gameboy,
    Risograph,
    Dither,
    Glitch,
    NeonEdges,
    ReliefSculpture,
    MotionEcho,
    RedactedBar,
    WaterRipple,
    FluidInk,
    SteamGlass,
    MotionFire,
    Ferrofluid,
};

CpuEffect classify_effect(std::string_view fx) noexcept {
    if (fx == "pixelize") return CpuEffect::Pixelize;
    if (fx == "halftone") return CpuEffect::Halftone;
    if (fx == "ascii") return CpuEffect::Ascii;
    if (fx == "kuwahara") return CpuEffect::Kuwahara;
    if (fx == "watercolor") return CpuEffect::Watercolor;
    if (fx == "charcoal") return CpuEffect::Charcoal;
    if (fx == "woodcut") return CpuEffect::Woodcut;
    if (fx == "crt") return CpuEffect::Crt;
    if (fx == "gameboy") return CpuEffect::Gameboy;
    if (fx == "risograph") return CpuEffect::Risograph;
    if (fx == "dither") return CpuEffect::Dither;
    if (fx == "glitch") return CpuEffect::Glitch;
    if (fx == "neon_edges") return CpuEffect::NeonEdges;
    if (fx == "relief_sculpture") return CpuEffect::ReliefSculpture;
    if (fx == "motion_echo") return CpuEffect::MotionEcho;
    if (fx == "redacted_bar") return CpuEffect::RedactedBar;
    if (fx == "water_ripple") return CpuEffect::WaterRipple;
    if (fx == "fluid_ink") return CpuEffect::FluidInk;
    if (fx == "steam_glass") return CpuEffect::SteamGlass;
    if (fx == "motion_fire") return CpuEffect::MotionFire;
    if (fx == "ferrofluid") return CpuEffect::Ferrofluid;
    return CpuEffect::Unknown;
}

struct Vec3 {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
};

inline Vec3 operator+(Vec3 a, Vec3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
inline Vec3 operator-(Vec3 a, Vec3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
inline Vec3 operator*(Vec3 a, float s) { return {a.x * s, a.y * s, a.z * s}; }
inline Vec3 operator*(Vec3 a, Vec3 b) { return {a.x * b.x, a.y * b.y, a.z * b.z}; }

inline float clampf(float v, float lo, float hi) {
    return std::max(lo, std::min(hi, v));
}

inline float mixf(float a, float b, float t) {
    return a + (b - a) * t;
}

inline Vec3 mix3(Vec3 a, Vec3 b, float t) {
    return {mixf(a.x, b.x, t), mixf(a.y, b.y, t), mixf(a.z, b.z, t)};
}

inline float smoothstepf(float e0, float e1, float x) {
    const float t = clampf((x - e0) / std::max(e1 - e0, 1e-6f), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

inline float luma709(Vec3 c) {
    return 0.2126f * c.x + 0.7152f * c.y + 0.0722f * c.z;
}

inline uint8_t to_u8(float v) {
    return static_cast<uint8_t>(clamp_finite(v, 0.0f, 1.0f, 0.0f) * 255.0f + 0.5f);
}

inline uint32_t pcg_hash(uint32_t v) {
    uint32_t state = v * 747796405u + 2891336453u;
    uint32_t word = ((state >> ((state >> 28u) + 4u)) ^ state) * 277803737u;
    return (word >> 22u) ^ word;
}

inline float hash21(int x, int y, uint32_t seed = 0u) {
    uint32_t h = pcg_hash(static_cast<uint32_t>(x) + pcg_hash(static_cast<uint32_t>(y) + 0x9E3779B9u + seed));
    return static_cast<float>(h & 0x00FFFFFFu) * (1.0f / 16777216.0f);
}

inline float bayer4(int x, int y) {
    uint32_t u = static_cast<uint32_t>(x) & 3u;
    uint32_t v = static_cast<uint32_t>(y) & 3u;
    uint32_t z = u ^ v;
    uint32_t r = ((z & 1u) << 3u) | ((v & 1u) << 2u) | (z & 2u) | ((v & 2u) >> 1u);
    return (static_cast<float>(r) + 0.5f) / 16.0f;
}

inline float bayer8(int x, int y) {
    uint32_t u = static_cast<uint32_t>(x) & 7u;
    uint32_t v = static_cast<uint32_t>(y) & 7u;
    uint32_t z = u ^ v;
    uint32_t r = ((z & 1u) << 5u) | ((v & 1u) << 4u) |
                 ((z & 2u) << 2u) | ((v & 2u) << 1u) |
                 ((z & 4u) >> 1u) | ((v & 4u) >> 2u);
    return (static_cast<float>(r) + 0.5f) / 64.0f;
}

inline Vec3 load_rgb(const uint8_t* img, int w, int h, int x, int y, bool mirror) {
    const int cx = std::clamp(x, 0, w - 1);
    const int cy = std::clamp(y, 0, h - 1);
    const int sx = mirror ? (w - 1 - cx) : cx;
    const size_t idx = (static_cast<size_t>(cy) * static_cast<size_t>(w) + static_cast<size_t>(sx)) * 3u;
    return {img[idx] * (1.0f / 255.0f), img[idx + 1] * (1.0f / 255.0f), img[idx + 2] * (1.0f / 255.0f)};
}

inline Vec3 sample_bilinear(const uint8_t* img, int w, int h, float u, float v, bool mirror) {
    const float fx = clamp_finite(u, 0.0f, 1.0f, 0.0f) * static_cast<float>(w - 1);
    const float fy = clamp_finite(v, 0.0f, 1.0f, 0.0f) * static_cast<float>(h - 1);
    const int x0 = static_cast<int>(std::floor(fx));
    const int y0 = static_cast<int>(std::floor(fy));
    const float tx = fx - static_cast<float>(x0);
    const float ty = fy - static_cast<float>(y0);
    const Vec3 c00 = load_rgb(img, w, h, x0, y0, mirror);
    const Vec3 c10 = load_rgb(img, w, h, x0 + 1, y0, mirror);
    const Vec3 c01 = load_rgb(img, w, h, x0, y0 + 1, mirror);
    const Vec3 c11 = load_rgb(img, w, h, x0 + 1, y0 + 1, mirror);
    return mix3(mix3(c00, c10, tx), mix3(c01, c11, tx), ty);
}

// Exception-safe ad-hoc row parallelism for standalone callers without a persistent RowPool.
template <typename Fn>
void parallel_rows_jthread(int height, int threads, Fn&& fn) {
    const int n = std::clamp(threads, 1, std::max(1, height / 16));
    if (n <= 1) {
        fn(0, height);
        return;
    }
    std::vector<std::jthread> workers;
    workers.reserve(static_cast<size_t>(n - 1));
    for (int t = 0; t < n; ++t) {
        const int y0 = (height * t) / n;
        const int y1 = (height * (t + 1)) / n;
        if (t + 1 == n) {
            fn(y0, y1);
        } else {
            workers.emplace_back([&, y0, y1] { fn(y0, y1); });
        }
    }
}

Vec3 pico8_quant(Vec3 c, int pal) {
    static constexpr Vec3 kPico8[16] = {
        {0.00f, 0.00f, 0.00f}, {0.11f, 0.17f, 0.33f}, {0.49f, 0.15f, 0.33f}, {0.00f, 0.53f, 0.32f},
        {0.67f, 0.32f, 0.21f}, {0.37f, 0.34f, 0.31f}, {0.76f, 0.76f, 0.78f}, {1.00f, 0.95f, 0.91f},
        {1.00f, 0.00f, 0.30f}, {1.00f, 0.64f, 0.00f}, {1.00f, 0.93f, 0.15f}, {0.00f, 0.89f, 0.21f},
        {0.16f, 0.68f, 1.00f}, {0.51f, 0.46f, 0.61f}, {1.00f, 0.47f, 0.66f}, {1.00f, 0.80f, 0.67f},
    };
    static constexpr Vec3 kDmg[4] = {
        {0.059f, 0.220f, 0.059f}, {0.188f, 0.384f, 0.188f}, {0.545f, 0.675f, 0.059f}, {0.608f, 0.737f, 0.059f},
    };
    if (pal == 1) {
        int idx = std::clamp(static_cast<int>(std::floor(luma709(c) * 4.0f)), 0, 3);
        return kDmg[idx];
    }
    if (pal == 7) {
        return {std::round(c.x * 5.0f) / 5.0f, std::round(c.y * 5.0f) / 5.0f, std::round(c.z * 5.0f) / 5.0f};
    }
    Vec3 best = kPico8[0];
    float best_d = 1e9f;
    for (const Vec3& p : kPico8) {
        const float rbar = 0.5f * (c.x + p.x);
        const float dr = c.x - p.x, dg = c.y - p.y, db = c.z - p.z;
        const float d = (2.0f + rbar) * dr * dr + 4.0f * dg * dg + (3.0f - rbar) * db * db;
        if (d < best_d) {
            best_d = d;
            best = p;
        }
    }
    return best;
}

template <typename DispatchFn>
void apply_blink_overlay_impl(uint8_t* rgb, int width, int height,
                              float time_sec, const BlinkOverlayParams& overlay,
                              std::vector<uint8_t>& scratch,
                              DispatchFn&& dispatch_rows) {
    if (!rgb || width <= 0 || height <= 0 || !overlay.active()) return;

    const size_t bytes = static_cast<size_t>(width) * static_cast<size_t>(height) * 3u;
    scratch.resize(bytes);
    std::memcpy(scratch.data(), rgb, bytes);
    const uint8_t* src = scratch.data();

    const float safe_time = (std::isfinite(time_sec) && time_sec >= 0.0f)
                                ? std::fmod(time_sec, 100000.0f)
                                : 0.0f;
    const float aspect = static_cast<float>(width) / std::max(1.0f, static_cast<float>(height));
    const float glitch = clamp_finite(overlay.glitch_intensity, 0.0f, 1.0f, 0.0f);
    const float seed = sanitize_finite(overlay.glitch_seed, 0.0f);
    const float r_age = clamp_finite(overlay.ripple_age, 0.0f, 1.0f, 0.0f);
    const float eye_x = clamp_finite(overlay.ripple_x, 0.0f, 1.0f, 0.5f);
    const float eye_y = clamp_finite(overlay.ripple_y, 0.0f, 1.0f, 0.5f);
    const bool right_style = (overlay.ripple_style != 0);

    auto hash11 = [](float p) {
        p = std::fmod(p * 0.1031f, 1.0f);
        if (p < 0.0f) p += 1.0f;
        p *= p + 33.33f;
        p *= p + p;
        float r = std::fmod(p, 1.0f);
        return r < 0.0f ? r + 1.0f : r;
    };

    auto sample_src = [&](float u, float v) -> Vec3 {
        const float cu = clamp_finite(u, 0.0f, 1.0f, 0.0f) * static_cast<float>(width - 1);
        const float cv = clamp_finite(v, 0.0f, 1.0f, 0.0f) * static_cast<float>(height - 1);
        const int ix = std::clamp(static_cast<int>(cu + 0.5f), 0, width - 1);
        const int iy = std::clamp(static_cast<int>(cv + 0.5f), 0, height - 1);
        const size_t idx = (static_cast<size_t>(iy) * static_cast<size_t>(width) + static_cast<size_t>(ix)) * 3u;
        return {src[idx] * (1.0f / 255.0f), src[idx + 1] * (1.0f / 255.0f), src[idx + 2] * (1.0f / 255.0f)};
    };

    auto star4 = [](float dx, float dy, float size, float rot) -> float {
        const float c = std::cos(rot);
        const float s = std::sin(rot);
        const float inv = 1.0f / std::max(size, 1e-4f);
        const float px = (c * dx - s * dy) * inv;
        const float py = (s * dx + c * dy) * inv;
        const float d2 = px * px + py * py;
        if (d2 > 9.0f) return 0.0f;
        const float core = std::exp(-d2 * 14.0f);
        const float rays = std::exp(-std::abs(px) * 10.0f) * std::exp(-std::abs(py) * 1.9f) +
                           std::exp(-std::abs(py) * 10.0f) * std::exp(-std::abs(px) * 1.9f);
        return clampf(core + 0.72f * rays * std::exp(-std::sqrt(d2) * 1.3f), 0.0f, 1.5f);
    };

    struct Sparkle {
        float x, y, sz, rot, twinkle;
        Vec3 col;
    };
    std::array<Sparkle, 18> sparkles{};
    const bool ripple_on = (r_age > 0.001f && r_age < 0.999f);
    const Vec3 col_primary = right_style ? Vec3{0.18f, 0.94f, 1.00f} : Vec3{1.00f, 0.84f, 0.28f};
    const Vec3 col_secondary = right_style ? Vec3{1.00f, 0.22f, 0.78f} : Vec3{0.28f, 0.96f, 1.00f};
    const float fade = ripple_on ? (1.0f - r_age) * smoothstepf(0.0f, 0.08f, r_age) : 0.0f;
    const float radius = mixf(0.015f, 0.38f, std::pow(r_age, 0.72f));
    const float width_r = mixf(0.018f, 0.036f, r_age);
    const float radius2 = std::max(0.005f, radius - 0.048f);

    if (ripple_on) {
        for (int i = 0; i < 18; ++i) {
            const float fi = static_cast<float>(i);
            const float ang = (fi / 18.0f) * kTau + (hash11(fi * 3.17f + 0.7f) - 0.5f) * 0.45f;
            const float spd = mixf(0.14f, 0.42f, hash11(fi * 7.13f + 1.9f));
            const float travel = spd * std::pow(r_age, 0.78f);
            sparkles[i].x = std::cos(ang) * travel;
            sparkles[i].y = std::sin(ang) * travel + 0.06f * r_age * r_age;
            sparkles[i].sz = mixf(0.010f, 0.022f, hash11(fi * 11.3f + 2.3f)) * (1.0f - 0.65f * r_age);
            sparkles[i].rot = safe_time * 3.0f + fi;
            sparkles[i].twinkle = 0.55f + 0.45f * std::sin(safe_time * 24.0f + fi * 2.3f);
            sparkles[i].col = mix3({1.0f, 1.0f, 1.0f}, mix3(col_primary, col_secondary, hash11(fi * 5.7f)), 0.55f);
        }
    }

    const float tq = std::floor(safe_time * 28.0f) + seed * 13.7f;

    dispatch_rows([&](int y0, int y1) {
        for (int y = y0; y < y1; ++y) {
            const float v = (static_cast<float>(y) + 0.5f) / static_cast<float>(height);
            float tear = 0.0f;
            float chroma_dx = 0.0f;
            if (glitch > 0.005f) {
                const float g2 = glitch * glitch;
                const float band_big = std::floor(v * 14.0f);
                const float band_fine = std::floor(v * 48.0f);
                const float r_big = hash11(band_big + tq * 1.91f);
                const float r_fine = hash11(band_fine + tq * 3.17f);
                if (r_big > 0.62f) tear += (r_big - 0.81f) * 0.24f * g2;
                if (r_fine > 0.78f) tear += (r_fine - 0.89f) * 0.16f * glitch;
                chroma_dx = (0.006f + 0.022f * g2) * (0.6f + 0.8f * hash11(band_fine + seed));
            }
            const float scan = (glitch > 0.005f)
                                   ? mixf(1.0f, 0.92f + 0.08f * std::sin(static_cast<float>(y) * 1.8f + safe_time * 60.0f), glitch)
                                   : 1.0f;
            const float flash = (glitch > 0.005f) ? (glitch * glitch * glitch * 0.16f) : 0.0f;

            for (int x = 0; x < width; ++x) {
                const float u = (static_cast<float>(x) + 0.5f) / static_cast<float>(width);
                float su = u + tear;
                if (su < 0.0f) su += 1.0f;
                if (su >= 1.0f) su -= 1.0f;
                float sv = v;

                Vec3 ripple_add{0.0f, 0.0f, 0.0f};
                float ring_chroma = 0.0f;
                if (ripple_on) {
                    const float dx = (u - eye_x) * aspect;
                    const float dy = v - eye_y;
                    const float dist = std::sqrt(dx * dx + dy * dy);
                    if (dist < radius + 0.22f) {
                        const float inv_d = (dist > 1e-4f) ? (1.0f / dist) : 0.0f;
                        const float d_r = (dist - radius) / width_r;
                        const float ring = std::exp(-d_r * d_r);
                        const float d_r2 = (dist - radius2) / (width_r * 0.65f);
                        const float ring2 = std::exp(-d_r2 * d_r2) * 0.55f;
                        const float disp = (ring - 0.45f * ring2) * 0.022f * fade;
                        su -= (dx * inv_d / aspect) * disp;
                        sv -= (dy * inv_d) * disp;
                        ring_chroma = ring * 0.008f * fade;

                        const Vec3 rc = mix3(col_primary, col_secondary, smoothstepf(0.0f, 0.35f, dist));
                        const float w_ring = (ring * 0.95f + ring2 * 0.65f) * fade;
                        ripple_add.x += rc.x * w_ring;
                        ripple_add.y += rc.y * w_ring;
                        ripple_add.z += rc.z * w_ring;

                        for (const Sparkle& sp : sparkles) {
                            const float sdx = dx - sp.x;
                            const float sdy = dy - sp.y;
                            if (std::abs(sdx) < sp.sz * 3.0f && std::abs(sdy) < sp.sz * 3.0f) {
                                const float sv_val = star4(sdx, sdy, sp.sz, sp.rot) * sp.twinkle * fade * 1.15f;
                                ripple_add.x += sp.col.x * sv_val;
                                ripple_add.y += sp.col.y * sv_val;
                                ripple_add.z += sp.col.z * sv_val;
                            }
                        }
                    }
                }

                const float total_dx = chroma_dx + ring_chroma;
                Vec3 col;
                if (total_dx > 1e-5f) {
                    col.x = sample_src(su + total_dx, sv).x;
                    col.y = sample_src(su, sv).y;
                    col.z = sample_src(su - total_dx, sv).z;
                } else {
                    col = sample_src(su, sv);
                }

                col.x = col.x * scan + 0.75f * flash;
                col.y = col.y * scan + 0.96f * flash;
                col.z = col.z * scan + 1.00f * flash;

                const float rx = clampf(ripple_add.x, 0.0f, 1.0f);
                const float ry = clampf(ripple_add.y, 0.0f, 1.0f);
                const float rz = clampf(ripple_add.z, 0.0f, 1.0f);
                col.x = 1.0f - (1.0f - clampf(col.x, 0.0f, 1.0f)) * (1.0f - rx) + std::max(0.0f, ripple_add.x - 1.0f) * 0.4f;
                col.y = 1.0f - (1.0f - clampf(col.y, 0.0f, 1.0f)) * (1.0f - ry) + std::max(0.0f, ripple_add.y - 1.0f) * 0.4f;
                col.z = 1.0f - (1.0f - clampf(col.z, 0.0f, 1.0f)) * (1.0f - rz) + std::max(0.0f, ripple_add.z - 1.0f) * 0.4f;

                const size_t oidx = (static_cast<size_t>(y) * static_cast<size_t>(width) + static_cast<size_t>(x)) * 3u;
                rgb[oidx + 0] = to_u8(col.x);
                rgb[oidx + 1] = to_u8(col.y);
                rgb[oidx + 2] = to_u8(col.z);
            }
        }
    });
}

} // namespace

// Lightweight persistent row-parallel worker pool (zero per-frame OS thread spawns).
class CpuFallback::RowPool {
public:
    explicit RowPool(int threads) { resize(threads); }

    ~RowPool() { shutdown(); }

    RowPool(const RowPool&) = delete;
    RowPool& operator=(const RowPool&) = delete;

    void resize(int threads) {
        const int target_workers = std::clamp(threads, 1, 64) - 1;
        if (static_cast<int>(workers_.size()) == target_workers) return;
        shutdown();
        if (target_workers <= 0) return;

        {
            std::lock_guard<std::mutex> lk(mu_);
            stop_ = false;
        }
        try {
            workers_.reserve(static_cast<size_t>(target_workers));
            for (int i = 0; i < target_workers; ++i) {
                workers_.emplace_back([this, i] { worker_loop(i); });
            }
        } catch (...) {
            shutdown();
        }
    }

    template <typename Fn>
    void run(int height, Fn&& fn) {
        const int total_threads = static_cast<int>(workers_.size()) + 1;
        const int active_threads = std::clamp(total_threads, 1, std::max(1, height / 16));
        if (active_threads <= 1) {
            fn(0, height);
            return;
        }
        const int active_workers = active_threads - 1;
        std::function<void(int, int)> task_fn = [&](int y0, int y1) { fn(y0, y1); };
        {
            std::lock_guard<std::mutex> lk(mu_);
            task_ = &task_fn;
            task_height_ = height;
            task_slices_ = active_threads;
            active_workers_ = active_workers;
            remaining_ = active_workers;
            ++generation_;
        }
        cv_work_.notify_all();

        // Caller thread executes the final slice while workers execute 0..active_workers-1.
        const int caller_y0 = (height * active_workers) / active_threads;
        fn(caller_y0, height);

        std::unique_lock<std::mutex> lk(mu_);
        cv_done_.wait(lk, [&] { return remaining_ == 0; });
        task_ = nullptr;
    }

private:
    void shutdown() noexcept {
        {
            std::lock_guard<std::mutex> lk(mu_);
            stop_ = true;
            ++generation_;
        }
        cv_work_.notify_all();
        for (auto& w : workers_) {
            if (w.joinable()) w.join();
        }
        workers_.clear();
    }

    void worker_loop(int worker_idx) {
        uint64_t seen_gen = 0;
        while (true) {
            const std::function<void(int, int)>* fn = nullptr;
            int y0 = 0;
            int y1 = 0;
            bool participate = false;
            {
                std::unique_lock<std::mutex> lk(mu_);
                cv_work_.wait(lk, [&] { return stop_ || generation_ != seen_gen; });
                if (stop_) return;
                seen_gen = generation_;
                if (worker_idx < active_workers_ && task_ != nullptr) {
                    participate = true;
                    fn = task_;
                    y0 = (task_height_ * worker_idx) / task_slices_;
                    y1 = (task_height_ * (worker_idx + 1)) / task_slices_;
                }
            }
            if (participate) {
                (*fn)(y0, y1);
                std::lock_guard<std::mutex> lk(mu_);
                if (--remaining_ == 0) {
                    cv_done_.notify_one();
                }
            }
        }
    }

    std::mutex mu_;
    std::condition_variable cv_work_;
    std::condition_variable cv_done_;
    std::vector<std::thread> workers_;
    const std::function<void(int, int)>* task_ = nullptr;
    int task_height_ = 0;
    int task_slices_ = 1;
    int active_workers_ = 0;
    int remaining_ = 0;
    uint64_t generation_ = 0;
    bool stop_ = false;
};

CpuFallback::CpuFallback(int threads)
    : threads_(std::clamp(threads, 1, 64)),
      pool_(std::make_unique<RowPool>(threads_)) {}

CpuFallback::~CpuFallback() = default;

void CpuFallback::set_threads(int threads) {
    threads_ = std::clamp(threads, 1, 64);
    if (pool_) pool_->resize(threads_);
}

void CpuFallback::ensure_motion_state(int width, int height, bool reset) {
    const size_t n = static_cast<size_t>(width) * static_cast<size_t>(height);
    const bool changed = (state_w_ != width || state_h_ != height ||
                          prev_rgb_.size() != n * 3u || state_a_.size() != n * 4u);
    if (changed || reset) {
        state_w_ = width;
        state_h_ = height;
        prev_rgb_.assign(n * 3u, 0);
        state_a_.assign(n * 4u, 0.0f);
    }
}

bool CpuFallback::process_frame(const uint8_t* in_rgb, int width, int height,
                                const EffectRenderParams& params,
                                std::vector<uint8_t>& out_rgb,
                                std::string& err) {
    if (!in_rgb || width <= 0 || height <= 0 || width > 8192 || height > 8192) {
        err = "Invalid frame dimensions for CPU fallback";
        return false;
    }
    const EffectInfo* info = find_effect(params.effect_id);
    if (!info) {
        err = "Unknown effect: " + params.effect_id;
        return false;
    }

    const CpuEffect fx_kind = classify_effect(info->id);
    const size_t n = static_cast<size_t>(width) * static_cast<size_t>(height);
    out_rgb.resize(n * 3u);

    const bool effect_changed = (active_effect_id_ != info->id);
    const bool had_reset = force_reset_ || params.reset_state || effect_changed ||
                           state_w_ != width || state_h_ != height;
    if (effect_changed) {
        active_effect_id_ = std::string(info->id);
        frame_index_ = 0;
    } else if (had_reset) {
        frame_index_ = 0;
    }
    force_reset_ = false;

    const float str = clamp_finite(params.strength, 0.0f, 1.0f, 1.0f);
    const float p1 = clamp_finite(params.param1, 0.0f, 1.0f, 0.5f);
    const float p2 = clamp_finite(params.param2, 0.0f, 1.0f, 0.5f);
    const float p3 = clamp_finite(params.param3, 0.0f, 1.0f, 0.5f);
    const int pal = std::clamp(params.palette, 0, info->max_palette);

    const bool uses_motion_state =
        (fx_kind == CpuEffect::MotionEcho ||
         fx_kind == CpuEffect::WaterRipple ||
         fx_kind == CpuEffect::FluidInk ||
         fx_kind == CpuEffect::SteamGlass ||
         fx_kind == CpuEffect::MotionFire ||
         fx_kind == CpuEffect::Ferrofluid);
    if (uses_motion_state) {
        ensure_motion_state(width, height, had_reset);
        if (had_reset) {
            std::memcpy(prev_rgb_.data(), in_rgb, n * 3u);
            if (fx_kind == CpuEffect::SteamGlass) {
                for (size_t i = 0; i < n; ++i) state_a_[i * 4u] = mixf(0.35f, 0.92f, p1);
            }
        }
    } else {
        state_w_ = width;
        state_h_ = height;
    }
    const bool mir = params.mirror;
    const float safe_time = (std::isfinite(params.time_sec) && params.time_sec >= 0.0f)
                                ? std::fmod(params.time_sec, 100000.0f)
                                : 0.0f;

    static const FaceMaskGpuData kSyntheticFaceMask = make_synthetic_face_mask();
    const FaceMaskGpuData& fmask = params.face_mask.has_tracker_data ? params.face_mask : kSyntheticFaceMask;

    // Precompute frame-constant effect parameters outside the per-pixel loops.
    const int pix_block = std::clamp(static_cast<int>(std::round(mixf(3.0f, 20.0f, p1))), 2, 24);
    const float ht_pitch = mixf(4.5f, 22.0f, p1);
    const float ht_ca = std::cos(0.785398f);
    const float ht_sa = std::sin(0.785398f);
    const int ascii_cell = std::clamp(static_cast<int>(std::round(mixf(6.0f, 18.0f, p1))), 6, 18);
    const int ascii_bank = std::clamp(static_cast<int>(p2 * 4.0f), 0, 3);
    const Vec3 ascii_bg = (pal == 3) ? Vec3{0.95f, 0.93f, 0.90f} : Vec3{0.02f, 0.04f, 0.03f};
    const int kuwa_r = std::clamp(static_cast<int>(std::round(mixf(2.0f, 5.0f, p1))), 2, 5);
    const float kuwa_sat = mixf(1.08f, 1.32f, p2);
    const float hatch_freq = kTau / mixf(4.5f, 10.0f, p1);
    const Vec3 draw_paper = (pal == 3 && fx_kind == CpuEffect::Charcoal)
                                ? Vec3{0.14f, 0.14f, 0.15f}
                                : Vec3{0.95f, 0.92f, 0.85f};
    const Vec3 draw_ink = (pal == 1) ? Vec3{0.50f, 0.16f, 0.12f} : Vec3{0.08f, 0.08f, 0.08f};
    const float crt_k = mixf(0.0f, 0.22f, p1);
    const float crt_inv_scale = 1.0f / (1.0f + 0.3f * crt_k);
    const float crt_off = 0.002f * (0.5f + p3);
    static constexpr int kGbSizes[5] = {3, 4, 5, 6, 8};
    const int gb_cell = kGbSizes[std::clamp(static_cast<int>(p1 * 4.99f), 0, 4)];
    const float gb_contrast = mixf(0.8f, 1.5f, p2);
    const Vec3 gb_dark = (pal == 2) ? Vec3{0.05f, 0.01f, 0.02f} : Vec3{0.12f, 0.16f, 0.10f};
    const Vec3 gb_light = (pal == 1) ? Vec3{0.88f, 0.89f, 0.86f}
                        : (pal == 2) ? Vec3{1.00f, 0.17f, 0.17f}
                        : (pal == 3) ? Vec3{0.96f, 0.73f, 0.31f}
                                     : Vec3{0.77f, 0.81f, 0.63f};
    const int riso_off = static_cast<int>(std::round(mixf(0.0f, 8.0f, p1)));
    const Vec3 riso_ink0 = (pal == 2) ? Vec3{0.85f, 0.21f, 0.27f} : Vec3{1.00f, 0.32f, 0.29f};
    const Vec3 riso_ink1 = (pal == 2) ? Vec3{0.11f, 0.21f, 0.40f} : Vec3{0.00f, 0.51f, 0.54f};
    const int dither_cell = (p1 < 0.33f) ? 1 : (p1 < 0.72f ? 2 : 3);
    const Vec3 dither_dark = (pal == 1) ? Vec3{0.06f, 0.13f, 0.07f} : Vec3{0.12f, 0.12f, 0.11f};
    const Vec3 dither_light = (pal == 1) ? Vec3{0.55f, 0.94f, 0.43f}
                            : (pal == 2) ? Vec3{1.00f, 0.69f, 0.23f}
                            : (pal == 3) ? Vec3{0.66f, 0.85f, 1.00f}
                                         : Vec3{0.92f, 0.91f, 0.86f};
    const uint32_t glitch_tq = static_cast<uint32_t>(std::floor(safe_time * 12.0f));
    const int glitch_sp = static_cast<int>(mixf(2.0f, 14.0f, p1));
    const float neon_gain = mixf(2.5f, 7.0f, p1);
    const Vec3 neon_cA = (pal == 1) ? Vec3{0.62f, 0.0f, 1.0f} : Vec3{1.0f, 0.08f, 0.58f};
    const Vec3 neon_cB = (pal == 1) ? Vec3{0.22f, 1.0f, 0.08f} : Vec3{0.0f, 0.94f, 1.0f};
    const float relief_sc = mixf(2.0f, 10.0f, p1);
    const float relief_phi = (p2 - 0.5f) * kTau;
    const float relief_cphi = std::cos(relief_phi);
    const float relief_sphi = std::sin(relief_phi);
    const Vec3 relief_base = (pal == 1) ? Vec3{1.0f, 0.78f, 0.34f}
                           : (pal == 2) ? Vec3{0.92f, 0.91f, 0.88f}
                           : (pal == 3) ? Vec3{0.72f, 0.48f, 0.26f}
                                        : Vec3{0.88f, 0.92f, 0.96f};
    const float echo_lo = mixf(0.18f, 0.03f, p2);
    const float echo_hi = mixf(0.30f, 0.14f, p2);
    const float echo_dec = mixf(0.75f, 0.96f, p1);

    // Precompute redacted_bar eye geometry once per frame.
    const float aspect = static_cast<float>(width) / std::max(1.0f, static_cast<float>(height));
    const float rb_elx = fmask.left_eye_x * aspect;
    const float rb_ely = fmask.left_eye_y;
    const float rb_erx = fmask.right_eye_x * aspect;
    const float rb_ery = fmask.right_eye_y;
    const float rb_mx = 0.5f * (rb_elx + rb_erx);
    const float rb_my = 0.5f * (rb_ely + rb_ery);
    float rb_vx = rb_elx - rb_erx;
    float rb_vy = rb_ely - rb_ery;
    const float rb_ed = std::max(0.045f, std::hypot(rb_vx, rb_vy));
    if (rb_vx < 0.0f) {
        rb_vx = -rb_vx;
        rb_vy = -rb_vy;
    }
    const float rb_vlen = std::hypot(rb_vx, rb_vy);
    const float rb_axx = (rb_vlen > 1e-4f) ? (rb_vx / rb_vlen) : 1.0f;
    const float rb_axy = (rb_vlen > 1e-4f) ? (rb_vy / rb_vlen) : 0.0f;
    const float rb_sc = mixf(0.82f, 1.38f, p1);
    const float rb_hw = rb_ed * 1.18f * rb_sc;
    const float rb_hh = rb_ed * 0.34f * rb_sc;
    const int rb_blk = std::max(8, static_cast<int>(mixf(12.0f, 32.0f, p1)));

    const float inv_w = 1.0f / static_cast<float>(width);
    const float inv_h = 1.0f / static_cast<float>(height);

    pool_->run(height, [&](int y0, int y1) {
        for (int y = y0; y < y1; ++y) {
            const float v_uv = (static_cast<float>(y) + 0.5f) * inv_h;
            int glitch_dx = 0;
            if (fx_kind == CpuEffect::Glitch) {
                const int band = y / 16;
                const float rnd = hash21(band, static_cast<int>(glitch_tq), 41u);
                glitch_dx = (rnd > 0.72f) ? static_cast<int>((rnd - 0.86f) * 200.0f * p1) : 0;
            }
            for (int x = 0; x < width; ++x) {
                const float u_uv = (static_cast<float>(x) + 0.5f) * inv_w;
                const Vec3 orig = load_rgb(in_rgb, width, height, x, y, mir);
                Vec3 out = orig;

                switch (fx_kind) {
                    case CpuEffect::Pixelize: {
                        const int bx = (x / pix_block) * pix_block + pix_block / 2;
                        const int by = (y / pix_block) * pix_block + pix_block / 2;
                        Vec3 c = load_rgb(in_rgb, width, height, bx, by, mir);
                        const float bval = (bayer4(x / pix_block, y / pix_block) - 0.5f) * p2 * 0.22f;
                        c = {clampf(c.x + bval, 0.0f, 1.0f), clampf(c.y + bval, 0.0f, 1.0f), clampf(c.z + bval, 0.0f, 1.0f)};
                        out = pico8_quant(c, pal);
                        break;
                    }
                    case CpuEffect::Halftone: {
                        const float gx = (ht_ca * x + ht_sa * y) / ht_pitch;
                        const float gy = (-ht_sa * x + ht_ca * y) / ht_pitch;
                        const float fx_c = gx - (std::floor(gx) + 0.5f);
                        const float fy_c = gy - (std::floor(gy) + 0.5f);
                        const float d = std::sqrt(fx_c * fx_c + fy_c * fy_c);
                        const float L = luma709(orig);
                        const float rad = std::sqrt(std::max(0.0f, (1.0f - L) * 0.5f));
                        const float ink = 1.0f - smoothstepf(rad - 0.06f, rad + 0.06f, d);
                        const Vec3 paper{0.96f, 0.94f, 0.90f};
                        out = (pal == 1) ? mix3(paper, {0.08f, 0.08f, 0.10f}, ink)
                                         : mix3(paper, orig * 0.85f, clampf(ink * 1.1f, 0.0f, 1.0f));
                        break;
                    }
                    case CpuEffect::Ascii: {
                        const int cx = (x / ascii_cell) * ascii_cell + ascii_cell / 2;
                        const int cy = (y / ascii_cell) * ascii_cell + ascii_cell / 2;
                        const Vec3 cell_c = load_rgb(in_rgb, width, height, cx, cy, mir);
                        float tone = smoothstepf(0.05f, 0.95f, luma709(cell_c));
                        if (pal == 3) tone = 1.0f - tone;
                        const uint32_t gid = (ascii_bank == 0) ? static_cast<uint32_t>(std::round(tone * 15.0f))
                                           : (ascii_bank == 1) ? (48u + static_cast<uint32_t>(std::round(tone * 4.0f)))
                                           : (ascii_bank == 2) ? (64u + static_cast<uint32_t>(std::round(tone * 31.0f)))
                                                               : (96u + static_cast<uint32_t>(std::round(tone * 31.0f)));
                        const int gx = ((x % ascii_cell) * 8) / ascii_cell;
                        const int gy = ((y % ascii_cell) * 8) / ascii_cell;
                        const float bit = static_cast<float>(sample_glyph_pixel(gid, gx, gy));
                        const Vec3 fg = (pal == 0) ? Vec3{0.0f, 1.0f, 0.4f} * (0.35f + 0.65f * tone)
                                      : (pal == 1) ? Vec3{1.0f, 0.69f, 0.0f} * (0.35f + 0.65f * tone)
                                      : (pal == 2) ? cell_c * 1.15f
                                                   : Vec3{0.10f, 0.11f, 0.13f};
                        out = mix3(ascii_bg, fg, bit);
                        break;
                    }
                    case CpuEffect::Kuwahara: {
                        Vec3 best_mean = orig;
                        float best_var = 1e9f;
                        static constexpr int kQx[4] = {-1, 1, -1, 1};
                        static constexpr int kQy[4] = {-1, -1, 1, 1};
                        for (int q = 0; q < 4; ++q) {
                            Vec3 sum{0.0f, 0.0f, 0.0f};
                            float sum_l = 0.0f;
                            float sum_l2 = 0.0f;
                            int cnt = 0;
                            for (int dy = 0; dy <= kuwa_r; ++dy) {
                                for (int dx = 0; dx <= kuwa_r; ++dx) {
                                    const Vec3 s = load_rgb(in_rgb, width, height, x + dx * kQx[q], y + dy * kQy[q], mir);
                                    sum = sum + s;
                                    const float l = luma709(s);
                                    sum_l += l;
                                    sum_l2 += l * l;
                                    ++cnt;
                                }
                            }
                            const float inv_n = 1.0f / static_cast<float>(cnt);
                            const float mean_l = sum_l * inv_n;
                            const float var = std::max(0.0f, sum_l2 * inv_n - mean_l * mean_l);
                            if (var < best_var) {
                                best_var = var;
                                best_mean = sum * inv_n;
                            }
                        }
                        const float l = luma709(best_mean);
                        Vec3 painted{
                            clampf(l + (best_mean.x - l) * kuwa_sat, 0.0f, 1.0f),
                            clampf(l + (best_mean.y - l) * kuwa_sat, 0.0f, 1.0f),
                            clampf(l + (best_mean.z - l) * kuwa_sat, 0.0f, 1.0f),
                        };
                        const float canvas = 1.0f + (std::sin(x * 0.9f) * std::cos(y * 0.9f)) * 0.035f * p3;
                        out = painted * canvas;
                        break;
                    }
                    case CpuEffect::Watercolor: {
                        Vec3 sum{0, 0, 0};
                        float wsum = 0.0f;
                        for (int dy = -2; dy <= 2; ++dy) {
                            for (int dx = -2; dx <= 2; ++dx) {
                                const Vec3 s = load_rgb(in_rgb, width, height, x + dx, y + dy, mir);
                                const Vec3 diff = s - orig;
                                const float d2 = diff.x * diff.x + diff.y * diff.y + diff.z * diff.z;
                                const float wgt = std::exp(-d2 * 18.0f);
                                sum = sum + s * wgt;
                                wsum += wgt;
                            }
                        }
                        out = sum * (1.0f / std::max(wsum, 1e-5f));
                        const float paper = 0.95f + 0.06f * (hash21(x / 2, y / 2) - 0.5f);
                        out = out * paper;
                        break;
                    }
                    case CpuEffect::Charcoal:
                    case CpuEffect::Woodcut: {
                        const float L = luma709(orig);
                        const float gx = luma709(load_rgb(in_rgb, width, height, x + 1, y, mir)) -
                                         luma709(load_rgb(in_rgb, width, height, x - 1, y, mir));
                        const float gy = luma709(load_rgb(in_rgb, width, height, x, y + 1, mir)) -
                                         luma709(load_rgb(in_rgb, width, height, x, y - 1, mir));
                        const float edge = clampf(std::hypot(gx, gy) * 3.5f, 0.0f, 1.0f);
                        const float hatch = std::sin(static_cast<float>(x + y) * hatch_freq) * 0.5f + 0.5f;
                        const float ink = (fx_kind == CpuEffect::Woodcut)
                                              ? ((L < hatch * 0.85f || edge > 0.35f) ? 1.0f : 0.0f)
                                              : clampf(edge * 0.9f + (1.0f - L) * (0.45f + 0.55f * hatch), 0.0f, 1.0f);
                        out = mix3(draw_paper, draw_ink, ink);
                        break;
                    }
                    case CpuEffect::Crt: {
                        const float px_n = u_uv * 2.0f - 1.0f;
                        const float py_n = v_uv * 2.0f - 1.0f;
                        const float r2 = px_n * px_n + py_n * py_n;
                        const float scale_k = (1.0f + crt_k * r2) * crt_inv_scale;
                        const float wu = px_n * scale_k * 0.5f + 0.5f;
                        const float wv = py_n * scale_k * 0.5f + 0.5f;
                        if (wu < 0.0f || wu > 1.0f || wv < 0.0f || wv > 1.0f) {
                            out = {0.015f, 0.017f, 0.02f};
                        } else {
                            Vec3 c{
                                sample_bilinear(in_rgb, width, height, wu + crt_off, wv, mir).x,
                                sample_bilinear(in_rgb, width, height, wu, wv, mir).y,
                                sample_bilinear(in_rgb, width, height, wu - crt_off, wv, mir).z,
                            };
                            const float scan = mixf(1.0f, 0.65f + 0.35f * std::cos(wv * 240.0f * kTau), p2);
                            out = c * scan;
                        }
                        break;
                    }
                    case CpuEffect::Gameboy: {
                        const int cx = (x / gb_cell) * gb_cell + gb_cell / 2;
                        const int cy = (y / gb_cell) * gb_cell + gb_cell / 2;
                        const float L = clampf((luma709(load_rgb(in_rgb, width, height, cx, cy, mir)) - 0.5f) *
                                               gb_contrast + 0.54f, 0.0f, 1.0f);
                        const float q = std::floor(clampf((L + (bayer4(x / gb_cell, y / gb_cell) - 0.5f) * 0.32f) * 3.0f + 0.5f, 0.0f, 3.0f)) / 3.0f;
                        const bool gap = ((x % gb_cell) == 0 || (y % gb_cell) == 0) && p3 > 0.2f;
                        out = mix3(gb_dark, gb_light, gap ? clampf(q + 0.15f, 0.0f, 1.0f) : q);
                        break;
                    }
                    case CpuEffect::Risograph: {
                        const Vec3 c0 = load_rgb(in_rgb, width, height, x - riso_off, y + riso_off / 2, mir);
                        const Vec3 c1 = load_rgb(in_rgb, width, height, x + riso_off, y - riso_off / 2, mir);
                        const float d0 = 1.0f - luma709(c0);
                        const float d1 = 1.0f - luma709(c1);
                        const float g = hash21(x, y, 31u);
                        const float m0 = smoothstepf(g - 0.25f, g + 0.25f, d0 * 1.05f);
                        const float m1 = smoothstepf(g - 0.25f, g + 0.25f, d1 * 0.85f);
                        const Vec3 paper{0.96f, 0.94f, 0.89f};
                        out = paper * mix3({1, 1, 1}, riso_ink0, m0) * mix3({1, 1, 1}, riso_ink1, m1);
                        break;
                    }
                    case CpuEffect::Dither: {
                        const float L = luma709(load_rgb(in_rgb, width, height, (x / dither_cell) * dither_cell,
                                                         (y / dither_cell) * dither_cell, mir));
                        const float thresh = mixf(bayer8(x / dither_cell, y / dither_cell),
                                                  hash21(x / dither_cell, y / dither_cell, 7u), p3);
                        const float bit = (L >= thresh) ? 1.0f : 0.0f;
                        out = mix3(dither_dark, dither_light, bit);
                        break;
                    }
                    case CpuEffect::Glitch: {
                        out = {
                            load_rgb(in_rgb, width, height, x + glitch_dx + glitch_sp, y, mir).x,
                            load_rgb(in_rgb, width, height, x + glitch_dx, y, mir).y,
                            load_rgb(in_rgb, width, height, x + glitch_dx - glitch_sp, y, mir).z,
                        };
                        break;
                    }
                    case CpuEffect::NeonEdges: {
                        const float gx = luma709(load_rgb(in_rgb, width, height, x + 1, y, mir)) -
                                         luma709(load_rgb(in_rgb, width, height, x - 1, y, mir));
                        const float gy = luma709(load_rgb(in_rgb, width, height, x, y + 1, mir)) -
                                         luma709(load_rgb(in_rgb, width, height, x, y - 1, mir));
                        const float mag = clampf(std::hypot(gx, gy) * neon_gain, 0.0f, 1.0f);
                        const Vec3 neon = mix3(neon_cA, neon_cB, v_uv);
                        out = orig * (0.25f * p2) + neon * (mag * (1.0f + p3));
                        break;
                    }
                    case CpuEffect::ReliefSculpture: {
                        const float gx = luma709(load_rgb(in_rgb, width, height, x + 2, y, mir)) -
                                         luma709(load_rgb(in_rgb, width, height, x - 2, y, mir));
                        const float gy = luma709(load_rgb(in_rgb, width, height, x, y + 2, mir)) -
                                         luma709(load_rgb(in_rgb, width, height, x, y - 2, mir));
                        const float nx = -gx * relief_sc;
                        const float ny = -gy * relief_sc;
                        const float nz = 1.0f;
                        const float inv = 1.0f / std::sqrt(nx * nx + ny * ny + nz * nz);
                        const float diff = clampf((nx * relief_cphi + ny * relief_sphi + nz) * inv * 0.6f + 0.35f, 0.0f, 1.0f);
                        out = relief_base * diff;
                        break;
                    }
                    case CpuEffect::MotionEcho: {
                        const size_t ic = (static_cast<size_t>(y) * static_cast<size_t>(width) + static_cast<size_t>(x)) * 4u;
                        const Vec3 prev = load_rgb(prev_rgb_.data(), width, height, x, y, mir);
                        const float delta = std::hypot(orig.x - prev.x, std::hypot(orig.y - prev.y, orig.z - prev.z));
                        const float m = smoothstepf(echo_lo, echo_hi, delta);
                        state_a_[ic + 0] = std::max(state_a_[ic + 0] * echo_dec, orig.x * m);
                        state_a_[ic + 1] = std::max(state_a_[ic + 1] * (echo_dec * 0.97f), orig.y * m);
                        state_a_[ic + 2] = std::max(state_a_[ic + 2] * (echo_dec * 0.94f), orig.z * m);
                        const Vec3 echo{state_a_[ic], state_a_[ic + 1], state_a_[ic + 2]};
                        out = {1.0f - (1.0f - orig.x) * (1.0f - echo.x),
                               1.0f - (1.0f - orig.y) * (1.0f - echo.y),
                               1.0f - (1.0f - orig.z) * (1.0f - echo.z)};
                        break;
                    }
                    case CpuEffect::RedactedBar: {
                        if (!fmask.face_found) {
                            out = orig;
                        } else {
                            const float rx = u_uv * aspect - rb_mx;
                            const float ry = v_uv - rb_my;
                            const float lx = rx * rb_axx + ry * rb_axy;
                            const float ly = -rx * rb_axy + ry * rb_axx;
                            if (std::abs(lx) <= rb_hw && std::abs(ly) <= rb_hh) {
                                if (pal == 1) {
                                    out = load_rgb(in_rgb, width, height, (x / rb_blk) * rb_blk + rb_blk / 2,
                                                   (y / rb_blk) * rb_blk + rb_blk / 2, mir);
                                } else if (pal == 2) {
                                    const float nv = std::fmod(std::abs(std::sin((x / 6) * 12.9898f + (y / 4) * 78.233f + safe_time * 8.0f)) * 43758.5f, 1.0f);
                                    out = (nv > 0.72f) ? Vec3{0.14f, 0.96f, 1.00f} : Vec3{0.05f, 0.04f, 0.10f};
                                } else {
                                    const bool stripe = (std::abs(ly) < rb_hh * 0.38f && std::abs(lx) < rb_hw * 0.80f &&
                                                         ((static_cast<int>((lx / rb_hw + 1.0f) * 18.0f)) & 1) == 0);
                                    out = stripe ? Vec3{0.94f, 0.95f, 0.98f} : Vec3{0.03f, 0.03f, 0.04f};
                                }
                            } else {
                                out = orig;
                            }
                        }
                        break;
                    }
                    case CpuEffect::WaterRipple: {
                        const size_t ic = (static_cast<size_t>(y) * static_cast<size_t>(width) + static_cast<size_t>(x)) * 4u;
                        const Vec3 prev = load_rgb(prev_rgb_.data(), width, height, x, y, mir);
                        const float delta = std::hypot(orig.x - prev.x, std::hypot(orig.y - prev.y, orig.z - prev.z));
                        const float m = smoothstepf(mixf(0.20f, 0.03f, p2), mixf(0.36f, 0.16f, p2), delta);
                        const float dec = mixf(0.82f, 0.96f, p3);
                        state_a_[ic + 0] = clampf(std::max(state_a_[ic + 0] * dec, m), 0.0f, 1.0f);
                        const float ring_d = std::hypot((u_uv - 0.5f) * aspect, v_uv - 0.48f);
                        const float wave = std::sin(ring_d * 42.0f - safe_time * 5.0f) * (0.28f + 0.72f * state_a_[ic + 0]);
                        const float nx = std::cos(u_uv * 28.0f + safe_time * 3.0f) * 0.014f * (0.4f + p1) + wave * 0.018f;
                        const float ny = std::sin(v_uv * 24.0f - safe_time * 2.5f) * 0.014f * (0.4f + p1) + wave * 0.018f;
                        const Vec3 refr = sample_bilinear(in_rgb, width, height, u_uv + nx, v_uv + ny, mir);
                        const float caustic = std::max(0.0f, wave) * (0.28f + 0.42f * p3);
                        const Vec3 tint = (pal == 1) ? Vec3{0.82f, 0.86f, 0.94f}
                                        : (pal == 3) ? Vec3{0.55f, 0.82f, 1.00f}
                                                     : Vec3{0.86f, 0.97f, 1.04f};
                        const Vec3 glow = (pal == 3) ? Vec3{0.08f, 0.92f, 1.00f} : Vec3{0.65f, 0.95f, 1.00f};
                        out = refr * tint + glow * caustic;
                        break;
                    }
                    case CpuEffect::FluidInk: {
                        const size_t ic = (static_cast<size_t>(y) * static_cast<size_t>(width) + static_cast<size_t>(x)) * 4u;
                        const Vec3 prev = load_rgb(prev_rgb_.data(), width, height, x, y, mir);
                        const float delta = std::hypot(orig.x - prev.x, std::hypot(orig.y - prev.y, orig.z - prev.z));
                        const float m = smoothstepf(0.04f, 0.22f, delta);
                        const float gx = luma709(load_rgb(in_rgb, width, height, x + 2, y, mir)) -
                                         luma709(load_rgb(in_rgb, width, height, x - 2, y, mir));
                        const float gy = luma709(load_rgb(in_rgb, width, height, x, y + 2, mir)) -
                                         luma709(load_rgb(in_rgb, width, height, x, y - 2, mir));
                        const float dec = mixf(0.78f, 0.95f, p2);
                        state_a_[ic + 0] = clampf(std::max(state_a_[ic + 0] * dec, std::max(m, std::hypot(gx, gy) * 1.4f)), 0.0f, 1.2f);
                        const float dye = state_a_[ic + 0] * (0.45f + 0.65f * p3);
                        const float swirl_u = u_uv + (-gy * 0.06f + std::sin(v_uv * 10.0f + safe_time) * 0.012f) * p1;
                        const float swirl_v = v_uv + ( gx * 0.06f + std::cos(u_uv * 10.0f - safe_time) * 0.012f) * p1;
                        const Vec3 warped = sample_bilinear(in_rgb, width, height, swirl_u, swirl_v, mir);
                        if (pal == 1) {
                            out = mix3(warped * Vec3{1.0f, 0.97f, 0.91f}, Vec3{0.05f, 0.06f, 0.08f}, clampf(dye * 0.85f, 0.0f, 0.92f));
                        } else if (pal == 2) {
                            out = warped * (1.0f + clampf(dye * 0.25f, 0.0f, 0.35f));
                        } else {
                            const Vec3 ink = (pal == 3)
                                                 ? Vec3{0.72f + 0.25f * std::sin(u_uv * 6.0f + safe_time),
                                                        0.80f + 0.18f * std::cos(v_uv * 6.0f), 0.96f}
                                                 : mix3({0.06f, 0.94f, 1.00f}, {1.00f, 0.16f, 0.68f}, u_uv);
                            out = mix3(warped, ink, clampf(dye * 0.72f, 0.0f, 0.85f));
                        }
                        break;
                    }
                    case CpuEffect::SteamGlass: {
                        const size_t ic = (static_cast<size_t>(y) * static_cast<size_t>(width) + static_cast<size_t>(x)) * 4u;
                        const Vec3 prev = load_rgb(prev_rgb_.data(), width, height, x, y, mir);
                        const float delta = std::hypot(orig.x - prev.x, std::hypot(orig.y - prev.y, orig.z - prev.z));
                        const float wipe = smoothstepf(mixf(0.18f, 0.03f, p2), mixf(0.32f, 0.14f, p2), delta);
                        const float target_fog = mixf(0.35f, 0.94f, p1);
                        const float regrow = mixf(0.01f, 0.05f, p3);
                        float fog = state_a_[ic + 0];
                        fog = clampf(fog + (target_fog - fog) * regrow - wipe * 0.75f, 0.0f, 1.0f);
                        state_a_[ic + 0] = fog;
                        const Vec3 blur = (load_rgb(in_rgb, width, height, x - 3, y, mir) +
                                           load_rgb(in_rgb, width, height, x + 3, y, mir) +
                                           load_rgb(in_rgb, width, height, x, y - 3, mir) +
                                           load_rgb(in_rgb, width, height, x, y + 3, mir) + orig) * 0.2f;
                        const Vec3 tint = (pal == 1) ? Vec3{0.95f, 0.94f, 0.92f}
                                        : (pal == 2) ? Vec3{0.82f, 0.93f, 1.00f}
                                        : (pal == 3) ? Vec3{0.16f, 0.20f, 0.34f}
                                                     : Vec3{0.74f, 0.82f, 0.90f};
                        const Vec3 foggy = mix3(blur, tint, fog * 0.45f);
                        out = mix3(orig, foggy, fog);
                        break;
                    }
                    case CpuEffect::MotionFire: {
                        const size_t ic = (static_cast<size_t>(y) * static_cast<size_t>(width) + static_cast<size_t>(x)) * 4u;
                        const Vec3 prev = load_rgb(prev_rgb_.data(), width, height, x, y, mir);
                        const float delta = std::hypot(orig.x - prev.x, std::hypot(orig.y - prev.y, orig.z - prev.z));
                        const float m = smoothstepf(mixf(0.20f, 0.03f, p2), mixf(0.36f, 0.16f, p2), delta);
                        const float gx = luma709(load_rgb(in_rgb, width, height, x + 2, y, mir)) -
                                         luma709(load_rgb(in_rgb, width, height, x - 2, y, mir));
                        const float gy = luma709(load_rgb(in_rgb, width, height, x, y + 2, mir)) -
                                         luma709(load_rgb(in_rgb, width, height, x, y - 2, mir));
                        const float edge = smoothstepf(0.14f, 0.42f, std::hypot(gx, gy));
                        const float dec = mixf(0.78f, 0.93f, p1);
                        const float temp = clampf(std::max(state_a_[ic + 0] * dec, std::max(m * 1.15f, edge * 0.65f)), 0.0f, 1.25f);
                        state_a_[ic + 0] = temp;
                        const Vec3 fire_c = (pal == 1) ? mix3({0.06f, 0.42f, 1.00f}, {0.92f, 0.98f, 1.00f}, clampf(temp, 0.0f, 1.0f))
                                          : (pal == 2) ? mix3({0.04f, 0.70f, 0.30f}, {0.92f, 1.00f, 0.80f}, clampf(temp, 0.0f, 1.0f))
                                          : (pal == 3) ? mix3({0.68f, 0.28f, 0.38f}, {1.00f, 0.90f, 0.82f}, clampf(temp, 0.0f, 1.0f))
                                                       : mix3({0.95f, 0.24f, 0.02f}, {1.00f, 0.96f, 0.75f}, clampf(temp, 0.0f, 1.0f));
                        const float fa = smoothstepf(0.08f, 0.72f, temp);
                        out = {1.0f - (1.0f - orig.x) * (1.0f - clampf(fire_c.x * fa, 0.0f, 1.0f)),
                               1.0f - (1.0f - orig.y) * (1.0f - clampf(fire_c.y * fa, 0.0f, 1.0f)),
                               1.0f - (1.0f - orig.z) * (1.0f - clampf(fire_c.z * fa, 0.0f, 1.0f))};
                        break;
                    }
                    case CpuEffect::Ferrofluid: {
                        const size_t ic = (static_cast<size_t>(y) * static_cast<size_t>(width) + static_cast<size_t>(x)) * 4u;
                        const Vec3 prev = load_rgb(prev_rgb_.data(), width, height, x, y, mir);
                        const float delta = std::hypot(orig.x - prev.x, std::hypot(orig.y - prev.y, orig.z - prev.z));
                        const float m = smoothstepf(mixf(0.18f, 0.03f, p2), mixf(0.34f, 0.16f, p2), delta);
                        state_a_[ic + 0] = clampf(std::max(state_a_[ic + 0] * 0.90f, m), 0.0f, 1.0f);
                        const float mag = state_a_[ic + 0];
                        const float sp = 0.5f + 0.5f * std::cos(u_uv * aspect * 26.0f + safe_time * 2.0f) *
                                         std::cos(v_uv * 26.0f - safe_time * 1.6f);
                        const float gx = luma709(load_rgb(in_rgb, width, height, x + 2, y, mir)) -
                                         luma709(load_rgb(in_rgb, width, height, x - 2, y, mir));
                        const float gy = luma709(load_rgb(in_rgb, width, height, x, y + 2, mir)) -
                                         luma709(load_rgb(in_rgb, width, height, x, y - 2, mir));
                        const float nx = -(gx * 3.0f + (sp - 0.5f) * (0.4f + 1.2f * mag) * p1);
                        const float ny = -(gy * 3.0f + (sp - 0.5f) * (0.4f + 1.2f * mag) * p1);
                        const float inv = 1.0f / std::sqrt(nx * nx + ny * ny + 1.0f);
                        const float nz = inv;
                        const float fres = std::pow(clampf(1.0f - nz, 0.0f, 1.0f), 2.5f);
                        const Vec3 irid{
                            0.5f + 0.5f * std::cos(kTau * (nz * 1.6f + mag)),
                            0.5f + 0.5f * std::cos(kTau * (nz * 1.6f + mag + 0.33f)),
                            0.5f + 0.5f * std::cos(kTau * (nz * 1.6f + mag + 0.67f)),
                        };
                        const Vec3 base = (pal == 1) ? Vec3{0.06f, 0.07f, 0.10f}
                                        : (pal == 2) ? Vec3{0.85f, 0.64f, 0.18f}
                                        : (pal == 3) ? Vec3{0.08f, 0.10f, 0.18f}
                                                     : Vec3{0.76f, 0.80f, 0.86f};
                        out = mix3(base * (0.4f + 0.6f * nz), orig, 0.30f) + irid * (fres * (0.35f + 0.65f * p3));
                        break;
                    }
                    case CpuEffect::Unknown:
                        break;
                }

                const Vec3 final_c = mix3(orig, {clampf(out.x, 0.0f, 1.0f),
                                                 clampf(out.y, 0.0f, 1.0f),
                                                 clampf(out.z, 0.0f, 1.0f)}, str);
                const size_t oidx = (static_cast<size_t>(y) * static_cast<size_t>(width) + static_cast<size_t>(x)) * 3u;
                out_rgb[oidx + 0] = to_u8(final_c.x);
                out_rgb[oidx + 1] = to_u8(final_c.y);
                out_rgb[oidx + 2] = to_u8(final_c.z);
            }
        }
    });

    if (params.blink_overlay.active()) {
        apply_blink_overlay_impl(out_rgb.data(), width, height, safe_time, params.blink_overlay,
                                 overlay_scratch_,
                                 [&](auto&& row_fn) { pool_->run(height, row_fn); });
    }

    if (uses_motion_state) {
        std::memcpy(prev_rgb_.data(), in_rgb, n * 3u);
    }
    ++frame_index_;
    return true;
}

void apply_blink_overlay_rgb(uint8_t* rgb, int width, int height,
                             float time_sec, const BlinkOverlayParams& overlay,
                             int threads) {
    if (!rgb || width <= 0 || height <= 0 || !overlay.active()) return;
    std::vector<uint8_t> scratch;
    const int use_threads = std::clamp(threads, 1, 64);
    apply_blink_overlay_impl(rgb, width, height, time_sec, overlay, scratch,
                             [&](auto&& row_fn) { parallel_rows_jthread(height, use_threads, row_fn); });
}

} // namespace camfx
