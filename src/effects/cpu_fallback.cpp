#include "effects/cpu_fallback.hpp"

#include "core/glyph_atlas.hpp"
#include "effects/effect_registry.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <thread>

namespace camfx {

namespace {

constexpr float kPi = 3.14159265359f;
constexpr float kTau = 6.28318530718f;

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
    return static_cast<uint8_t>(clampf(v, 0.0f, 1.0f) * 255.0f + 0.5f);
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
    const size_t idx = (static_cast<size_t>(cy) * static_cast<size_t>(w) + static_cast<size_t>(sx)) * 3;
    return {img[idx] * (1.0f / 255.0f), img[idx + 1] * (1.0f / 255.0f), img[idx + 2] * (1.0f / 255.0f)};
}

inline Vec3 sample_bilinear(const uint8_t* img, int w, int h, float u, float v, bool mirror) {
    const float fx = clampf(u, 0.0f, 1.0f) * static_cast<float>(w - 1);
    const float fy = clampf(v, 0.0f, 1.0f) * static_cast<float>(h - 1);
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

template <typename Fn>
void parallel_rows(int height, int threads, Fn&& fn) {
    const int n = std::clamp(threads, 1, std::max(1, height / 16));
    if (n <= 1) {
        fn(0, height);
        return;
    }
    std::vector<std::thread> workers;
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
    for (auto& w : workers) {
        w.join();
    }
}

Vec3 thermal_lut(int pal, float t) {
    static constexpr Vec3 kIronbow[8] = {
        {0.024f, 0.016f, 0.078f}, {0.118f, 0.043f, 0.329f}, {0.400f, 0.067f, 0.490f}, {0.682f, 0.129f, 0.369f},
        {0.886f, 0.357f, 0.125f}, {0.969f, 0.663f, 0.133f}, {0.992f, 0.894f, 0.408f}, {1.000f, 0.992f, 0.941f},
    };
    static constexpr Vec3 kInferno[8] = {
        {0.000f, 0.000f, 0.016f}, {0.122f, 0.047f, 0.282f}, {0.333f, 0.059f, 0.427f}, {0.533f, 0.133f, 0.416f},
        {0.729f, 0.212f, 0.333f}, {0.890f, 0.349f, 0.200f}, {0.976f, 0.584f, 0.039f}, {0.988f, 1.000f, 0.643f},
    };
    static constexpr Vec3 kArctic[8] = {
        {0.016f, 0.063f, 0.161f}, {0.043f, 0.235f, 0.541f}, {0.071f, 0.525f, 0.671f}, {0.345f, 0.808f, 0.839f},
        {0.816f, 0.953f, 0.969f}, {0.965f, 0.808f, 0.345f}, {0.941f, 0.471f, 0.141f}, {1.000f, 0.961f, 0.878f},
    };
    const float x = clampf(t, 0.0f, 1.0f) * 7.0f;
    const int i0 = std::min(static_cast<int>(std::floor(x)), 6);
    const float f = x - static_cast<float>(i0);
    if (pal == 3) {
        const float v = clampf(t, 0.0f, 1.0f);
        return {v, v, v};
    }
    const Vec3* lut = (pal == 1) ? kInferno : (pal == 2 ? kArctic : kIronbow);
    return mix3(lut[i0], lut[i0 + 1], f);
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

} // namespace

CpuFallback::CpuFallback(int threads) : threads_(std::clamp(threads, 1, 64)) {}

void CpuFallback::set_threads(int threads) {
    threads_ = std::clamp(threads, 1, 64);
}

void CpuFallback::ensure_state(int width, int height, const std::string& effect_id, bool reset) {
    const size_t n = static_cast<size_t>(width) * static_cast<size_t>(height);
    const bool changed = (state_w_ != width || state_h_ != height || active_effect_id_ != effect_id);
    if (changed || reset || force_reset_) {
        state_w_ = width;
        state_h_ = height;
        active_effect_id_ = effect_id;
        frame_index_ = 0;
        prev_rgb_.assign(n * 3, 0);
        state_a_.assign(n * 4, 0.0f);
        state_b_.assign(n * 4, 0.0f);
        force_reset_ = false;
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

    const size_t n = static_cast<size_t>(width) * static_cast<size_t>(height);
    out_rgb.resize(n * 3);

    const bool had_reset = force_reset_ || params.reset_state ||
                           state_w_ != width || state_h_ != height || active_effect_id_ != params.effect_id;
    ensure_state(width, height, params.effect_id, params.reset_state);
    if (had_reset) {
        std::memcpy(prev_rgb_.data(), in_rgb, n * 3);
    }

    const std::string_view fx = info->id;
    const float str = clampf(params.strength, 0.0f, 1.0f);
    const float p1 = clampf(params.param1, 0.0f, 1.0f);
    const float p2 = clampf(params.param2, 0.0f, 1.0f);
    const float p3 = clampf(params.param3, 0.0f, 1.0f);
    const int pal = std::clamp(params.palette, 0, info->max_palette);
    const bool mir = params.mirror;
    const float time_sec = params.time_sec;

    // Special stateful Gray-Scott reaction-diffusion update
    if (fx == "reaction_diffusion") {
        if (had_reset) {
            for (int y = 0; y < height; ++y) {
                for (int x = 0; x < width; ++x) {
                    const size_t i = (static_cast<size_t>(y) * width + x) * 4;
                    const bool seed = hash21(x / 6, y / 6, 91u) > 0.88f;
                    state_a_[i + 0] = seed ? 0.5f : 1.0f;
                    state_a_[i + 1] = seed ? 0.25f : 0.0f;
                }
            }
        }
        const float F0 = mixf(0.0367f, 0.0545f, p1);
        const float k0 = mixf(0.0649f, 0.0600f, p1);
        const float dt = mixf(0.65f, 1.0f, p2);
        for (int step = 0; step < 6; ++step) {
            parallel_rows(height, threads_, [&](int y0, int y1) {
                for (int y = y0; y < y1; ++y) {
                    const int ym = std::max(0, y - 1);
                    const int yp = std::min(height - 1, y + 1);
                    for (int x = 0; x < width; ++x) {
                        const int xm = std::max(0, x - 1);
                        const int xp = std::min(width - 1, x + 1);
                        const size_t ic = (static_cast<size_t>(y) * width + x) * 4;
                        const float u = state_a_[ic];
                        const float v = state_a_[ic + 1];
                        const float lap_u =
                            0.25f * (state_a_[(static_cast<size_t>(y) * width + xm) * 4] +
                                     state_a_[(static_cast<size_t>(y) * width + xp) * 4] +
                                     state_a_[(static_cast<size_t>(ym) * width + x) * 4] +
                                     state_a_[(static_cast<size_t>(yp) * width + x) * 4]) - u;
                        const float lap_v =
                            0.25f * (state_a_[(static_cast<size_t>(y) * width + xm) * 4 + 1] +
                                     state_a_[(static_cast<size_t>(y) * width + xp) * 4 + 1] +
                                     state_a_[(static_cast<size_t>(ym) * width + x) * 4 + 1] +
                                     state_a_[(static_cast<size_t>(yp) * width + x) * 4 + 1]) - v;
                        const float L = luma709(load_rgb(in_rgb, width, height, x, y, mir));
                        const float F = clampf(F0 + 0.012f * (L - 0.5f), 0.014f, 0.082f);
                        const float k = clampf(k0 - 0.004f * (L - 0.5f), 0.044f, 0.070f);
                        const float uvv = u * v * v;
                        state_b_[ic + 0] = clampf(u + (0.2097f * lap_u - uvv + F * (1.0f - u)) * dt, 0.0f, 1.0f);
                        state_b_[ic + 1] = clampf(v + (0.1050f * lap_v + uvv - (F + k) * v) * dt, 0.0f, 1.0f);
                    }
                }
            });
            state_a_.swap(state_b_);
        }
    }

    parallel_rows(height, threads_, [&](int y0, int y1) {
        const float aspect = static_cast<float>(width) / std::max(1.0f, static_cast<float>(height));
        for (int y = y0; y < y1; ++y) {
            const float v_uv = (static_cast<float>(y) + 0.5f) / static_cast<float>(height);
            for (int x = 0; x < width; ++x) {
                const float u_uv = (static_cast<float>(x) + 0.5f) / static_cast<float>(width);
                const Vec3 orig = load_rgb(in_rgb, width, height, x, y, mir);
                Vec3 out = orig;

                if (fx == "pixelize") {
                    const int B = std::clamp(static_cast<int>(std::round(mixf(3.0f, 20.0f, p1))), 2, 24);
                    const int bx = (x / B) * B + B / 2;
                    const int by = (y / B) * B + B / 2;
                    Vec3 c = load_rgb(in_rgb, width, height, bx, by, mir);
                    const float bval = (bayer4(x / B, y / B) - 0.5f) * p2 * 0.22f;
                    c = {clampf(c.x + bval, 0.0f, 1.0f), clampf(c.y + bval, 0.0f, 1.0f), clampf(c.z + bval, 0.0f, 1.0f)};
                    out = pico8_quant(c, pal);
                } else if (fx == "halftone") {
                    const float pitch = mixf(4.5f, 22.0f, p1);
                    const float ang = 0.785398f;
                    const float ca = std::cos(ang), sa = std::sin(ang);
                    const float gx = (ca * x + sa * y) / pitch;
                    const float gy = (-sa * x + ca * y) / pitch;
                    const float fx_c = gx - (std::floor(gx) + 0.5f);
                    const float fy_c = gy - (std::floor(gy) + 0.5f);
                    const float d = std::sqrt(fx_c * fx_c + fy_c * fy_c);
                    const float L = luma709(orig);
                    const float ink = 1.0f - smoothstepf(std::sqrt((1.0f - L) * 0.5f) - 0.06f,
                                                         std::sqrt((1.0f - L) * 0.5f) + 0.06f, d);
                    const Vec3 paper{0.96f, 0.94f, 0.90f};
                    out = (pal == 1) ? mix3(paper, {0.08f, 0.08f, 0.10f}, ink)
                                     : mix3(paper, orig * 0.85f, clampf(ink * 1.1f, 0.0f, 1.0f));
                } else if (fx == "voronoi_stipple") {
                    const float cell = mixf(10.0f, 4.5f, p1);
                    const int cx = static_cast<int>(std::floor(x / cell));
                    const int cy = static_cast<int>(std::floor(y / cell));
                    float best_d = 1e9f;
                    int best_sx = x, best_sy = y;
                    for (int dy = -1; dy <= 1; ++dy) {
                        for (int dx = -1; dx <= 1; ++dx) {
                            const float sx = (cx + dx + 0.15f + 0.70f * hash21(cx + dx, cy + dy, 1u)) * cell;
                            const float sy = (cy + dy + 0.15f + 0.70f * hash21(cx + dx, cy + dy, 2u)) * cell;
                            const float dist = std::hypot(x - sx, y - sy);
                            if (dist < best_d) {
                                best_d = dist;
                                best_sx = static_cast<int>(sx);
                                best_sy = static_cast<int>(sy);
                            }
                        }
                    }
                    const Vec3 sc = load_rgb(in_rgb, width, height, best_sx, best_sy, mir);
                    const float tone = (pal == 3) ? luma709(sc) : (1.0f - luma709(sc));
                    const float rad = cell * 0.48f * std::pow(clampf(tone, 0.0f, 1.0f), 0.65f) * mixf(0.6f, 1.4f, p2);
                    const float cov = 1.0f - smoothstepf(rad - 0.65f, rad + 0.65f, best_d);
                    const Vec3 bg = (pal == 3) ? Vec3{0.05f, 0.06f, 0.09f} : Vec3{0.96f, 0.94f, 0.90f};
                    const Vec3 fg = (pal == 1) ? sc : ((pal == 3) ? Vec3{0.0f, 0.95f, 0.85f} : Vec3{0.08f, 0.08f, 0.10f});
                    out = mix3(bg, fg, cov);
                } else if (fx == "ascii") {
                    const int C = std::clamp(static_cast<int>(std::round(mixf(6.0f, 18.0f, p1))), 6, 18);
                    const int cx = (x / C) * C + C / 2;
                    const int cy = (y / C) * C + C / 2;
                    const Vec3 cell_c = load_rgb(in_rgb, width, height, cx, cy, mir);
                    float tone = smoothstepf(0.05f, 0.95f, luma709(cell_c));
                    if (pal == 3) tone = 1.0f - tone;
                    const int bank = std::clamp(static_cast<int>(p2 * 4.0f), 0, 3);
                    const uint32_t gid = (bank == 0) ? static_cast<uint32_t>(std::round(tone * 15.0f))
                                       : (bank == 1) ? (48u + static_cast<uint32_t>(std::round(tone * 4.0f)))
                                       : (bank == 2) ? (64u + static_cast<uint32_t>(std::round(tone * 31.0f)))
                                                     : (96u + static_cast<uint32_t>(std::round(tone * 31.0f)));
                    const int gx = ((x % C) * 8) / C;
                    const int gy = ((y % C) * 8) / C;
                    const float bit = static_cast<float>(sample_glyph_pixel(gid, gx, gy));
                    const Vec3 bg = (pal == 3) ? Vec3{0.95f, 0.93f, 0.90f} : Vec3{0.02f, 0.04f, 0.03f};
                    const Vec3 fg = (pal == 0) ? Vec3{0.0f, 1.0f, 0.4f} * (0.35f + 0.65f * tone)
                                  : (pal == 1) ? Vec3{1.0f, 0.69f, 0.0f} * (0.35f + 0.65f * tone)
                                  : (pal == 2) ? cell_c * 1.15f
                                               : Vec3{0.10f, 0.11f, 0.13f};
                    out = mix3(bg, fg, bit);
                } else if (fx == "mandelbulb" || fx == "julia_face") {
                    const float L = luma709(orig);
                    const float gx = luma709(load_rgb(in_rgb, width, height, x + 2, y, mir)) -
                                     luma709(load_rgb(in_rgb, width, height, x - 2, y, mir));
                    const float gy = luma709(load_rgb(in_rgb, width, height, x, y + 2, mir)) -
                                     luma709(load_rgb(in_rgb, width, height, x, y - 2, mir));
                    float zx = (u_uv - 0.5f) * aspect * mixf(1.5f, 3.0f, p1);
                    float zy = (v_uv - 0.5f) * mixf(1.5f, 3.0f, p1);
                    const float cx_c = -0.745f + 0.25f * (L - 0.5f) + 0.04f * std::cos(time_sec);
                    const float cy_c = 0.186f + 0.20f * (gx - gy) + 0.04f * std::sin(time_sec);
                    int iter = 0;
                    const int max_it = 24;
                    float trap = 1e6f;
                    for (; iter < max_it; ++iter) {
                        const float r2 = zx * zx + zy * zy;
                        if (r2 > 16.0f) break;
                        const float nx = zx * zx - zy * zy + cx_c;
                        const float ny = 2.0f * zx * zy + cy_c;
                        zx = nx; zy = ny;
                        trap = std::min(trap, std::min(std::abs(zx), std::abs(zy)));
                    }
                    const float nu = static_cast<float>(iter) / static_cast<float>(max_it);
                    const float fil = std::exp(-4.0f * trap);
                    const Vec3 pal_c{
                        0.5f + 0.5f * std::cos(kTau * (nu * 1.8f + 0.00f + pal * 0.18f)),
                        0.5f + 0.5f * std::cos(kTau * (nu * 1.8f + 0.22f + pal * 0.18f)),
                        0.5f + 0.5f * std::cos(kTau * (nu * 1.8f + 0.45f + pal * 0.18f)),
                    };
                    const float rim = clampf(std::hypot(gx, gy) * 3.5f, 0.0f, 1.0f);
                    out = mix3(pal_c * (0.35f + 0.85f * fil) * (0.25f + 0.95f * L),
                               orig * (0.5f + 0.7f * fil), p3 * 0.45f) + Vec3{0.2f, 0.8f, 0.9f} * rim * 0.4f;
                } else if (fx == "kuwahara") {
                    // 4-quadrant Kuwahara oil filter with impasto saturation & subtle canvas weave
                    const int r = std::clamp(static_cast<int>(std::round(mixf(2.0f, 5.0f, p1))), 2, 5);
                    Vec3 best_mean = orig;
                    float best_var = 1e9f;
                    static constexpr int kQx[4] = {-1, 1, -1, 1};
                    static constexpr int kQy[4] = {-1, -1, 1, 1};
                    for (int q = 0; q < 4; ++q) {
                        Vec3 sum{0.0f, 0.0f, 0.0f};
                        float sum_l = 0.0f;
                        float sum_l2 = 0.0f;
                        int cnt = 0;
                        for (int dy = 0; dy <= r; ++dy) {
                            for (int dx = 0; dx <= r; ++dx) {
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
                    const float sat = mixf(1.08f, 1.32f, p2);
                    Vec3 painted{
                        clampf(l + (best_mean.x - l) * sat, 0.0f, 1.0f),
                        clampf(l + (best_mean.y - l) * sat, 0.0f, 1.0f),
                        clampf(l + (best_mean.z - l) * sat, 0.0f, 1.0f),
                    };
                    const float canvas = 1.0f + (std::sin(x * 0.9f) * std::cos(y * 0.9f)) * 0.035f * p3;
                    out = painted * canvas;
                } else if (fx == "watercolor") {
                    const int r = 2;
                    Vec3 sum{0, 0, 0};
                    float wsum = 0.0f;
                    for (int dy = -r; dy <= r; ++dy) {
                        for (int dx = -r; dx <= r; ++dx) {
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
                } else if (fx == "stained_glass") {
                    const float S = mixf(14.0f, 40.0f, p1);
                    const int cx = static_cast<int>(std::floor(x / S));
                    const int cy = static_cast<int>(std::floor(y / S));
                    float d1 = 1e9f, d2 = 1e9f;
                    int bx = x, by = y;
                    for (int dy = -1; dy <= 1; ++dy) {
                        for (int dx = -1; dx <= 1; ++dx) {
                            const float sx = (cx + dx + 0.15f + 0.70f * hash21(cx + dx, cy + dy, 5u)) * S;
                            const float sy = (cy + dy + 0.15f + 0.70f * hash21(cx + dx, cy + dy, 9u)) * S;
                            const float d = std::hypot(x - sx, y - sy);
                            if (d < d1) { d2 = d1; d1 = d; bx = static_cast<int>(sx); by = static_cast<int>(sy); }
                            else if (d < d2) { d2 = d; }
                        }
                    }
                    const float edge = (d2 - d1) * 0.5f;
                    const float lead = smoothstepf(mixf(1.2f, 3.5f, p2) - 0.5f, mixf(1.2f, 3.5f, p2) + 0.5f, edge);
                    const Vec3 pane = mix3(load_rgb(in_rgb, width, height, bx, by, mir), orig, 0.3f) * 1.15f;
                    out = mix3({0.07f, 0.07f, 0.08f}, pane, lead);
                } else if (fx == "charcoal" || fx == "woodcut") {
                    const float L = luma709(orig);
                    const float gx = luma709(load_rgb(in_rgb, width, height, x + 1, y, mir)) -
                                     luma709(load_rgb(in_rgb, width, height, x - 1, y, mir));
                    const float gy = luma709(load_rgb(in_rgb, width, height, x, y + 1, mir)) -
                                     luma709(load_rgb(in_rgb, width, height, x, y - 1, mir));
                    const float edge = clampf(std::hypot(gx, gy) * 3.5f, 0.0f, 1.0f);
                    const float sp = mixf(4.5f, 10.0f, p1);
                    const float hatch = (std::sin((x + y) * (kTau / sp)) * 0.5f + 0.5f);
                    const float ink = (fx == "woodcut")
                        ? ((L < hatch * 0.85f || edge > 0.35f) ? 1.0f : 0.0f)
                        : clampf(edge * 0.9f + (1.0f - L) * (0.45f + 0.55f * hatch), 0.0f, 1.0f);
                    const Vec3 paper = (pal == 3 && fx == "charcoal") ? Vec3{0.14f, 0.14f, 0.15f} : Vec3{0.95f, 0.92f, 0.85f};
                    const Vec3 ink_c = (pal == 1) ? Vec3{0.50f, 0.16f, 0.12f} : Vec3{0.08f, 0.08f, 0.08f};
                    out = mix3(paper, ink_c, ink);
                } else if (fx == "crt") {
                    const float px_n = u_uv * 2.0f - 1.0f;
                    const float py_n = v_uv * 2.0f - 1.0f;
                    const float k = mixf(0.0f, 0.22f, p1);
                    const float r2 = px_n * px_n + py_n * py_n;
                    const float wu = (px_n * (1.0f + k * r2) / (1.0f + 0.3f * k)) * 0.5f + 0.5f;
                    const float wv = (py_n * (1.0f + k * r2) / (1.0f + 0.3f * k)) * 0.5f + 0.5f;
                    if (wu < 0.0f || wu > 1.0f || wv < 0.0f || wv > 1.0f) {
                        out = {0.015f, 0.017f, 0.02f};
                    } else {
                        const float off = 0.002f * (0.5f + p3);
                        Vec3 c{
                            sample_bilinear(in_rgb, width, height, wu + off, wv, mir).x,
                            sample_bilinear(in_rgb, width, height, wu, wv, mir).y,
                            sample_bilinear(in_rgb, width, height, wu - off, wv, mir).z,
                        };
                        const float scan = mixf(1.0f, 0.65f + 0.35f * std::cos(wv * 240.0f * kTau), p2);
                        out = c * scan;
                    }
                } else if (fx == "gameboy") {
                    static constexpr int kSizes[5] = {3, 4, 5, 6, 8};
                    const int cell = kSizes[std::clamp(static_cast<int>(p1 * 4.99f), 0, 4)];
                    const int cx = (x / cell) * cell + cell / 2;
                    const int cy = (y / cell) * cell + cell / 2;
                    const float L = clampf((luma709(load_rgb(in_rgb, width, height, cx, cy, mir)) - 0.5f) *
                                           mixf(0.8f, 1.5f, p2) + 0.54f, 0.0f, 1.0f);
                    const float q = std::floor(clampf((L + (bayer4(x / cell, y / cell) - 0.5f) * 0.32f) * 3.0f + 0.5f, 0.0f, 3.0f)) / 3.0f;
                    const bool gap = ((x % cell) == 0 || (y % cell) == 0) && p3 > 0.2f;
                    const Vec3 dark = (pal == 2) ? Vec3{0.05f, 0.01f, 0.02f} : Vec3{0.12f, 0.16f, 0.10f};
                    const Vec3 light = (pal == 1) ? Vec3{0.88f, 0.89f, 0.86f}
                                     : (pal == 2) ? Vec3{1.00f, 0.17f, 0.17f}
                                     : (pal == 3) ? Vec3{0.96f, 0.73f, 0.31f}
                                                  : Vec3{0.77f, 0.81f, 0.63f};
                    out = mix3(dark, light, gap ? clampf(q + 0.15f, 0.0f, 1.0f) : q);
                } else if (fx == "risograph") {
                    const int off = static_cast<int>(std::round(mixf(0.0f, 8.0f, p1)));
                    const Vec3 c0 = load_rgb(in_rgb, width, height, x - off, y + off / 2, mir);
                    const Vec3 c1 = load_rgb(in_rgb, width, height, x + off, y - off / 2, mir);
                    const float d0 = 1.0f - luma709(c0);
                    const float d1 = 1.0f - luma709(c1);
                    const float g = hash21(x, y, 31u);
                    const float m0 = smoothstepf(g - 0.25f, g + 0.25f, d0 * 1.05f);
                    const float m1 = smoothstepf(g - 0.25f, g + 0.25f, d1 * 0.85f);
                    const Vec3 paper{0.96f, 0.94f, 0.89f};
                    const Vec3 ink0 = (pal == 2) ? Vec3{0.85f, 0.21f, 0.27f} : Vec3{1.00f, 0.32f, 0.29f};
                    const Vec3 ink1 = (pal == 2) ? Vec3{0.11f, 0.21f, 0.40f} : Vec3{0.00f, 0.51f, 0.54f};
                    out = paper * mix3({1, 1, 1}, ink0, m0) * mix3({1, 1, 1}, ink1, m1);
                } else if (fx == "dither") {
                    const int cell = (p1 < 0.33f) ? 1 : (p1 < 0.72f ? 2 : 3);
                    const float L = luma709(load_rgb(in_rgb, width, height, (x / cell) * cell, (y / cell) * cell, mir));
                    const float thresh = mixf(bayer8(x / cell, y / cell), hash21(x / cell, y / cell, 7u), p3);
                    const float bit = (L >= thresh) ? 1.0f : 0.0f;
                    const Vec3 dark = (pal == 1) ? Vec3{0.06f, 0.13f, 0.07f} : Vec3{0.12f, 0.12f, 0.11f};
                    const Vec3 light = (pal == 1) ? Vec3{0.55f, 0.94f, 0.43f}
                                     : (pal == 2) ? Vec3{1.00f, 0.69f, 0.23f}
                                     : (pal == 3) ? Vec3{0.66f, 0.85f, 1.00f}
                                                  : Vec3{0.92f, 0.91f, 0.86f};
                    out = mix3(dark, light, bit);
                } else if (fx == "thermal") {
                    const float Y = luma709(orig);
                    const float Cr = 0.5f * orig.x - 0.4187f * orig.y - 0.0813f * orig.z;
                    const float Cb = -0.1687f * orig.x - 0.3313f * orig.y + 0.5f * orig.z;
                    const float warm = smoothstepf(-0.015f, 0.135f, Cr) * (1.0f - smoothstepf(-0.075f, 0.065f, Cb));
                    const float T = clampf((0.74f * Y + 0.32f * warm - 0.48f) * mixf(0.75f, 1.85f, p1) + 0.50f, 0.0f, 1.0f);
                    out = thermal_lut(pal, T);
                } else if (fx == "matrix_rain") {
                    const int C = std::clamp(static_cast<int>(std::round(mixf(8.0f, 20.0f, p1))), 8, 20);
                    const int col_id = x / C;
                    const int row_id = y / C;
                    const float spd = mixf(5.0f, 20.0f, p2) * (0.7f + 0.6f * hash21(col_id, 0, 11u));
                    const float period = 28.0f;
                    const float head = std::fmod(time_sec * spd + hash21(col_id, 1, 13u) * period, period);
                    float d = std::fmod(head - static_cast<float>(row_id) + period * 4.0f, period);
                    const float trail = (d < 14.0f) ? std::pow(1.0f - d / 14.0f, 1.6f) : 0.0f;
                    const uint32_t gid = 96u + (pcg_hash(static_cast<uint32_t>(col_id * 31 + row_id * 17 + static_cast<int>(time_sec * 4.0f))) % 32u);
                    const float bit = static_cast<float>(sample_glyph_pixel(gid, ((x % C) * 8) / C, ((y % C) * 8) / C));
                    const float L = luma709(orig);
                    const Vec3 tint = (pal == 1) ? Vec3{0.0f, 0.85f, 1.0f}
                                    : (pal == 2) ? Vec3{1.0f, 0.14f, 0.28f}
                                    : (pal == 3) ? Vec3{1.0f, 0.67f, 0.0f}
                                                 : Vec3{0.0f, 0.92f, 0.32f};
                    out = tint * (bit * (0.12f * trail + L * (0.55f + 0.95f * trail)) + 0.12f * L);
                } else if (fx == "glitch") {
                    const int band = y / 16;
                    const uint32_t tq = static_cast<uint32_t>(std::floor(time_sec * 12.0f));
                    const float rnd = hash21(band, static_cast<int>(tq), 41u);
                    const int dx = (rnd > 0.72f) ? static_cast<int>((rnd - 0.86f) * 200.0f * p1) : 0;
                    const int sp = static_cast<int>(mixf(2.0f, 14.0f, p1));
                    out = {
                        load_rgb(in_rgb, width, height, x + dx + sp, y, mir).x,
                        load_rgb(in_rgb, width, height, x + dx, y, mir).y,
                        load_rgb(in_rgb, width, height, x + dx - sp, y, mir).z,
                    };
                } else if (fx == "neon_edges") {
                    const float gx = luma709(load_rgb(in_rgb, width, height, x + 1, y, mir)) -
                                     luma709(load_rgb(in_rgb, width, height, x - 1, y, mir));
                    const float gy = luma709(load_rgb(in_rgb, width, height, x, y + 1, mir)) -
                                     luma709(load_rgb(in_rgb, width, height, x, y - 1, mir));
                    const float mag = clampf(std::hypot(gx, gy) * mixf(2.5f, 7.0f, p1), 0.0f, 1.0f);
                    const Vec3 cA = (pal == 1) ? Vec3{0.62f, 0.0f, 1.0f} : Vec3{1.0f, 0.08f, 0.58f};
                    const Vec3 cB = (pal == 1) ? Vec3{0.22f, 1.0f, 0.08f} : Vec3{0.0f, 0.94f, 1.0f};
                    const Vec3 neon = mix3(cA, cB, v_uv);
                    out = orig * (0.25f * p2) + neon * (mag * (1.0f + p3));
                } else if (fx == "hologram") {
                    const float L = luma709(orig);
                    const float scan = 0.78f + 0.22f * std::sin(y * mixf(0.8f, 2.4f, p1) + time_sec * 3.5f);
                    const Vec3 main_c = (pal == 1) ? Vec3{0.0f, 1.0f, 0.62f}
                                      : (pal == 2) ? Vec3{1.0f, 0.62f, 0.0f}
                                      : (pal == 3) ? Vec3{0.77f, 0.30f, 1.0f}
                                                   : Vec3{0.0f, 0.85f, 1.0f};
                    out = main_c * (0.15f + 0.95f * L) * scan;
                } else if (fx == "reaction_diffusion") {
                    const size_t ic = (static_cast<size_t>(y) * width + x) * 4;
                    const float v_val = smoothstepf(0.04f, 0.35f, state_a_[ic + 1]);
                    const Vec3 low = (pal == 1) ? Vec3{0.96f, 0.95f, 0.92f} : Vec3{0.02f, 0.06f, 0.12f};
                    const Vec3 hi = (pal == 1) ? Vec3{0.08f, 0.10f, 0.14f}
                                  : (pal == 2) ? Vec3{1.00f, 0.15f, 0.58f}
                                  : (pal == 3) ? orig * 1.25f
                                               : Vec3{0.05f, 0.85f, 0.78f};
                    out = mix3(low, hi, v_val) * (0.45f + 0.75f * luma709(orig));
                } else if (fx == "relief_sculpture") {
                    const float gx = luma709(load_rgb(in_rgb, width, height, x + 2, y, mir)) -
                                     luma709(load_rgb(in_rgb, width, height, x - 2, y, mir));
                    const float gy = luma709(load_rgb(in_rgb, width, height, x, y + 2, mir)) -
                                     luma709(load_rgb(in_rgb, width, height, x, y - 2, mir));
                    const float sc = mixf(2.0f, 10.0f, p1);
                    const float nx = -gx * sc, ny = -gy * sc, nz = 1.0f;
                    const float inv = 1.0f / std::sqrt(nx * nx + ny * ny + nz * nz);
                    const float phi = (p2 - 0.5f) * kTau;
                    const float diff = clampf((nx * std::cos(phi) + ny * std::sin(phi) + nz) * inv * 0.6f + 0.35f, 0.0f, 1.0f);
                    const Vec3 base = (pal == 1) ? Vec3{1.0f, 0.78f, 0.34f}
                                    : (pal == 2) ? Vec3{0.92f, 0.91f, 0.88f}
                                    : (pal == 3) ? Vec3{0.72f, 0.48f, 0.26f}
                                                 : Vec3{0.88f, 0.92f, 0.96f};
                    out = base * diff;
                } else if (fx == "kaleidoscope") {
                    const float cx = (u_uv - 0.5f) * aspect;
                    const float cy = v_uv - 0.5f;
                    const float r = std::hypot(cx, cy);
                    const float theta = (r > 1e-6f) ? std::atan2(cy, cx) : 0.0f;
                    const float N = std::clamp(std::round(mixf(4.0f, 16.0f, p1)), 4.0f, 16.0f);
                    const float sector = kTau / N;
                    float a = std::fmod(theta + time_sec * mixf(0.0f, 0.8f, p2), sector);
                    if (a < 0.0f) a += sector;
                    a = std::abs(a - 0.5f * sector);
                    const float su = 0.5f + (std::cos(a) * r) / aspect;
                    const float sv = 0.5f + std::sin(a) * r;
                    out = sample_bilinear(in_rgb, width, height, clampf(su, 0.0f, 1.0f), clampf(sv, 0.0f, 1.0f), mir);
                } else if (fx == "slit_scan") {
                    const size_t ic = (static_cast<size_t>(y) * width + x) * 4;
                    const float s = (pal == 1) ? u_uv : v_uv;
                    const float phase = time_sec * mixf(0.08f, 0.55f, p1);
                    const float sweep_id = std::floor(phase) + 1.0f;
                    const float head = phase - std::floor(phase);
                    if (had_reset || state_a_[ic + 3] < 0.5f) {
                        state_a_[ic + 0] = orig.x;
                        state_a_[ic + 1] = orig.y;
                        state_a_[ic + 2] = orig.z;
                        state_a_[ic + 3] = 0.0f;
                    }
                    if (s <= head && state_a_[ic + 3] < sweep_id) {
                        state_a_[ic + 0] = orig.x;
                        state_a_[ic + 1] = orig.y;
                        state_a_[ic + 2] = orig.z;
                        state_a_[ic + 3] = sweep_id;
                    }
                    const Vec3 frozen{state_a_[ic], state_a_[ic + 1], state_a_[ic + 2]};
                    const float line = std::exp(-std::pow((s - head) / mixf(0.004f, 0.015f, p2), 2.0f));
                    out = (s <= head ? frozen : orig) + Vec3{0.1f, 0.95f, 1.0f} * line;
                } else if (fx == "motion_echo") {
                    const size_t ic = (static_cast<size_t>(y) * width + x) * 4;
                    const Vec3 prev = load_rgb(prev_rgb_.data(), width, height, x, y, mir);
                    const float delta = std::hypot(orig.x - prev.x, std::hypot(orig.y - prev.y, orig.z - prev.z));
                    const float m = smoothstepf(mixf(0.18f, 0.03f, p2), mixf(0.30f, 0.14f, p2), delta);
                    const float dec = mixf(0.75f, 0.96f, p1);
                    state_a_[ic + 0] = std::max(state_a_[ic + 0] * dec, orig.x * m);
                    state_a_[ic + 1] = std::max(state_a_[ic + 1] * (dec * 0.97f), orig.y * m);
                    state_a_[ic + 2] = std::max(state_a_[ic + 2] * (dec * 0.94f), orig.z * m);
                    const Vec3 echo{state_a_[ic], state_a_[ic + 1], state_a_[ic + 2]};
                    out = {1.0f - (1.0f - orig.x) * (1.0f - echo.x),
                           1.0f - (1.0f - orig.y) * (1.0f - echo.y),
                           1.0f - (1.0f - orig.z) * (1.0f - echo.z)};
                }

                const Vec3 final_c = mix3(orig, {clampf(out.x, 0.0f, 1.0f),
                                                 clampf(out.y, 0.0f, 1.0f),
                                                 clampf(out.z, 0.0f, 1.0f)}, str);
                const size_t oidx = (static_cast<size_t>(y) * width + x) * 3;
                out_rgb[oidx + 0] = to_u8(final_c.x);
                out_rgb[oidx + 1] = to_u8(final_c.y);
                out_rgb[oidx + 2] = to_u8(final_c.z);
            }
        }
    });

    std::memcpy(prev_rgb_.data(), in_rgb, n * 3);
    ++frame_index_;
    return true;
}

} // namespace camfx
