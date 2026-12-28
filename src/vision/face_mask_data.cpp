#include "vision/face_mask_data.hpp"

#include "core/format_utils.hpp"
#include "vision/eye_tracker.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>

namespace camfx {

namespace {

constexpr float kPi = 3.14159265358979323846f;

// Canonical 36-vertex MediaPipe Face Oval contour (clockwise from top center forehead).
constexpr std::array<int, kFaceOvalCount> kFaceOvalIdxs = {
    10,  338, 297, 332, 284, 251, 389, 356, 454,
    323, 361, 288, 397, 365, 379, 378, 400, 377,
    152, 148, 176, 149, 150, 136, 172, 58,  132,
    93,  234, 127, 162, 21,  54,  103, 67,  109,
};

struct OvalVertex {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
};

void write_vec4(std::array<float, kFaceAuxTotalVec4s * 4>& dst, uint32_t slot,
                float x, float y, float z, float w) {
    const size_t base = static_cast<size_t>(slot) * 4u;
    dst[base + 0] = sanitize_finite(x);
    dst[base + 1] = sanitize_finite(y);
    dst[base + 2] = sanitize_finite(z);
    dst[base + 3] = sanitize_finite(w);
}

void pack_oval(FaceMaskGpuData& out, const std::array<OvalVertex, kFaceOvalCount>& oval) {
    float min_x = 1.0f, min_y = 1.0f, max_x = 0.0f, max_y = 0.0f;
    for (uint32_t i = 0; i < kFaceOvalCount; ++i) {
        const float ox = clamp_finite(oval[i].x, 0.0f, 1.0f, out.face_cx);
        const float oy = clamp_finite(oval[i].y, 0.0f, 1.0f, out.face_cy);
        const float oz = clamp_finite(oval[i].z, -2.0f, 2.0f, 0.0f);
        min_x = std::min(min_x, ox);
        min_y = std::min(min_y, oy);
        max_x = std::max(max_x, ox);
        max_y = std::max(max_y, oy);
        write_vec4(out.packed, kFaceAuxOvalOffset + i, ox, oy, oz, 0.0f);
    }

    // Expand bbox slightly for soft mask outer border
    const float pad_x = std::max(0.03f, (max_x - min_x) * 0.14f);
    const float pad_y = std::max(0.03f, (max_y - min_y) * 0.14f);
    write_vec4(out.packed, 4,
               clamp_finite(min_x - pad_x, 0.0f, 1.0f, 0.0f),
               clamp_finite(min_y - pad_y, 0.0f, 1.0f, 0.0f),
               clamp_finite(max_x + pad_x, 0.0f, 1.0f, 1.0f),
               clamp_finite(max_y + pad_y, 0.0f, 1.0f, 1.0f));

    write_vec4(out.packed, 0, out.face_found ? 1.0f : 0.0f, out.face_cx, out.face_cy, out.head_roll);
    write_vec4(out.packed, 1, out.face_rx, out.face_ry, out.mouth_open, out.brow_raise);
    write_vec4(out.packed, 2, out.left_eye_x, out.left_eye_y, out.right_eye_x, out.right_eye_y);
    write_vec4(out.packed, 3, out.eye_span, out.left_ear, out.right_ear, 0.0f);
}

} // namespace

FaceMaskGpuData make_synthetic_face_mask() {
    FaceMaskGpuData out{};
    out.has_tracker_data = false;
    out.face_found = true;
    out.face_cx = 0.52f;
    out.face_cy = 0.48f;
    out.head_roll = 0.0f;
    out.face_rx = 0.21f;
    out.face_ry = 0.31f;
    out.mouth_open = 0.25f;
    out.brow_raise = 0.30f;
    out.left_eye_x = 0.60f;
    out.left_eye_y = 0.42f;
    out.right_eye_x = 0.44f;
    out.right_eye_y = 0.42f;
    out.eye_span = 0.16f;
    out.left_ear = 0.30f;
    out.right_ear = 0.30f;

    std::array<OvalVertex, kFaceOvalCount> oval{};
    for (size_t i = 0; i < kFaceOvalCount; ++i) {
        const float ang = (static_cast<float>(i) / static_cast<float>(kFaceOvalCount)) * 2.0f * kPi;
        const float ux = out.face_cx + std::sin(ang) * out.face_rx;
        const float uy = out.face_cy - std::cos(ang) * out.face_ry;
        oval[i] = {ux, uy, 0.04f};
    }

    pack_oval(out, oval);
    return out;
}

FaceMaskGpuData build_face_mask_gpu_data(const EyeMeasurement& eye, bool mirror) {
    FaceMaskGpuData out{};
    out.has_tracker_data = true;
    out.face_found = eye.face_found;
    if (!eye.face_found) {
        write_vec4(out.packed, 0, 0.0f, 0.5f, 0.5f, 0.0f);
        return out;
    }

    auto map_x = [mirror](float x, float fallback) -> float {
        const float sx = clamp_finite(x, 0.0f, 1.0f, fallback);
        return std::clamp(mirror ? (1.0f - sx) : sx, 0.0f, 1.0f);
    };

    const float fx = clamp_finite(eye.face_x, 0.0f, 1.0f, 0.34f);
    const float fy = clamp_finite(eye.face_y, 0.0f, 1.0f, 0.24f);
    const float fw = clamp_finite(eye.face_w, 0.0f, 1.0f, 0.32f);
    const float fh = clamp_finite(eye.face_h, 0.0f, 1.0f, 0.48f);

    out.face_cx = map_x(fx + 0.5f * fw, 0.5f);
    out.face_cy = clamp_finite(fy + 0.5f * fh, 0.0f, 1.0f, 0.48f);
    out.face_rx = clamp_finite(0.5f * fw, 0.04f, 0.5f, 0.16f);
    out.face_ry = clamp_finite(0.5f * fh, 0.05f, 0.5f, 0.24f);
    const float roll = clamp_finite(eye.head_roll, -kPi, kPi, 0.0f);
    out.head_roll = mirror ? -roll : roll;
    out.mouth_open = clamp_finite(eye.mouth_open, 0.0f, 1.5f, 0.0f);
    out.brow_raise = clamp_finite(eye.brow_raise, 0.0f, 1.5f, 0.0f);

    out.left_eye_x = map_x(eye.left_eye_x, 0.56f);
    out.left_eye_y = clamp_finite(eye.left_eye_y, 0.0f, 1.0f, 0.42f);
    out.right_eye_x = map_x(eye.right_eye_x, 0.44f);
    out.right_eye_y = clamp_finite(eye.right_eye_y, 0.0f, 1.0f, 0.42f);
    out.eye_span = clamp_finite(eye.eye_span, 0.0f, 1.0f, 0.12f);
    out.left_ear = clamp_finite(eye.left_ear, 0.0f, 1.0f, 0.30f);
    out.right_ear = clamp_finite(eye.right_ear, 0.0f, 1.0f, 0.30f);

    std::array<OvalVertex, kFaceOvalCount> oval{};
    // Expand outer face oval slightly (+4.5%) so the mask cleanly covers jawline & hairline with zero skin leak
    for (size_t i = 0; i < kFaceOvalCount; ++i) {
        const size_t o = static_cast<size_t>(std::clamp(kFaceOvalIdxs[i], 0, 467)) * 3u;
        float x = map_x(eye.landmarks[o + 0], out.face_cx);
        float y = clamp_finite(eye.landmarks[o + 1], 0.0f, 1.0f, out.face_cy);
        const float z = clamp_finite(eye.landmarks[o + 2], -2.0f, 2.0f, 0.0f);
        x = clamp_finite(out.face_cx + (x - out.face_cx) * 1.045f, 0.0f, 1.0f, out.face_cx);
        y = clamp_finite(out.face_cy + (y - out.face_cy) * 1.045f, 0.0f, 1.0f, out.face_cy);
        oval[i] = {x, y, z};
    }

    pack_oval(out, oval);
    return out;
}

} // namespace camfx
