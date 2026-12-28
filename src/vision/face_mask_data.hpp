#pragma once

// Compact GPU-ready face contour and eye-tracking payload packed into AuxBufA
// (binding 7, vec4[]) for the redacted_bar privacy mask shader.

#include <array>
#include <cstdint>
#include <string_view>

namespace camfx {

inline constexpr uint32_t kFaceOvalCount = 36;

// Exact vec4 slot offsets inside AuxBufA (binding 7):
//   [0]      (face_found, face_cx, face_cy, head_roll)
//   [1]      (face_rx, face_ry, mouth_open, brow_raise)
//   [2]      (left_eye_x, left_eye_y, right_eye_x, right_eye_y)
//   [3]      (eye_span, left_ear, right_ear, 0.0)
//   [4]      (bbox_min_x, bbox_min_y, bbox_max_x, bbox_max_y)
//   [5..40]  36 face oval contour vertices: (u, v, z_norm, 0.0)
inline constexpr uint32_t kFaceAuxOvalOffset = 5;
inline constexpr uint32_t kFaceAuxTotalVec4s = kFaceAuxOvalOffset + kFaceOvalCount; // 41

struct FaceMaskGpuData {
    // True once populated by FrameProcessor (even if no face is currently visible).
    // When false (e.g. direct unit-test invocation of VulkanEngine/CpuFallback),
    // the engine synthesizes a canonical centered portrait mask so tests exercise full rendering.
    bool has_tracker_data = false;
    bool face_found = false;

    float face_cx = 0.5f;
    float face_cy = 0.48f;
    float head_roll = 0.0f;
    float face_rx = 0.16f;
    float face_ry = 0.24f;
    float mouth_open = 0.0f;
    float brow_raise = 0.0f;

    float left_eye_x = 0.56f;
    float left_eye_y = 0.42f;
    float right_eye_x = 0.44f;
    float right_eye_y = 0.42f;
    float eye_span = 0.12f;
    float left_ear = 0.30f;
    float right_ear = 0.30f;

    // Raw tightly packed float4 buffer (kFaceAuxTotalVec4s * 4 floats) ready for GPU upload.
    std::array<float, kFaceAuxTotalVec4s * 4> packed{};
};

// Returns true for face-mesh privacy mask effects that require live landmark data in AuxBufA.
[[nodiscard]] inline bool is_face_mask_effect(const std::string_view id) noexcept {
    return id == "redacted_bar";
}

struct EyeMeasurement;

// Builds a canonical centered portrait mask (used as deterministic fallback in unit tests
// or --image mode when no live human face is present).
FaceMaskGpuData make_synthetic_face_mask();

// Packs live 468-point MediaPipe Face Mesh oval + eye signals into AuxBufA layout.
// Applies horizontal mirror flip to all screen-space UVs and head roll when `mirror == true`.
FaceMaskGpuData build_face_mask_gpu_data(const EyeMeasurement& eye, bool mirror);

} // namespace camfx
