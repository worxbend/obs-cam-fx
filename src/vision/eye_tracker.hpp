#pragma once

// Lightweight CPU ncnn eye & blink tracker built on Apache-2.0 MediaPipe
// BlazeFace + Face Landmark with Attention (468 face landmarks + refined
// 71-point left/right eye contours & 5-point irises).

#include <array>
#include <cstdint>
#include <memory>
#include <string>

namespace camfx {

struct EyeMeasurement {
    bool face_found = false;
    float face_score = 0.0f;

    // Normalized [0, 1] bounding box in unmirrored source image coordinates.
    float face_x = 0.0f;
    float face_y = 0.0f;
    float face_w = 0.0f;
    float face_h = 0.0f;

    // Anatomical subject left & right Eye Aspect Ratios (vertical / horizontal).
    // Typical open eye: ~0.24..0.38; closed eye: ~0.04..0.15.
    float left_ear = 0.0f;
    float right_ear = 0.0f;

    // Normalized [0, 1] iris / eye centers in unmirrored source image coordinates.
    float left_eye_x = 0.5f;
    float left_eye_y = 0.5f;
    float right_eye_x = 0.5f;
    float right_eye_y = 0.5f;
    float eye_span = 0.08f; // inter-ocular distance normalized to frame width

    // Live head roll (radians) & normalized facial expression signals (0..1)
    float head_roll = 0.0f;
    float mouth_open = 0.0f; // speech openness (lips 13-14 / eye span)
    float brow_raise = 0.0f; // eyebrow elevation above eyes

    // All 468 MediaPipe 3D Face Mesh landmarks: [i*3 + 0]=u, [i*3 + 1]=v, [i*3 + 2]=z_norm
    std::array<float, 468 * 3> landmarks{};

    // Refined 16-pt attention eye contours in normalized [0, 1] unmirrored UVs: [i*2 + 0]=u, [i*2 + 1]=v
    std::array<float, 16 * 2> left_eye_contour{};
    std::array<float, 16 * 2> right_eye_contour{};
};

class EyeTracker {
public:
    EyeTracker();
    ~EyeTracker();

    EyeTracker(const EyeTracker&) = delete;
    EyeTracker& operator=(const EyeTracker&) = delete;

    // Loads embedded Apache-2.0 models (falling back to models_dir on disk if not embedded).
    [[nodiscard]] bool init(int threads, std::string& err, const std::string& models_dir = "models");
    [[nodiscard]] bool is_ready() const noexcept;

    // Resets inter-frame ROI tracking cache (e.g., on resolution change or manual reset).
    void reset() noexcept;

    // Runs face/eye landmark tracking on an RGB24 frame.
    // Returns true if inference ran cleanly (check `out.face_found` for detection).
    [[nodiscard]] bool process(const uint8_t* rgb, int width, int height, EyeMeasurement& out);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace camfx
