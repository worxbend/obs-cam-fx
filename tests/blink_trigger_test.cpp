#include "capture/jpeg_file.hpp"
#include "features/blink_trigger.hpp"
#include "vision/eye_tracker.hpp"
#include "vision/face_mask_data.hpp"

#include <cmath>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <limits>
#include <string>
#include <vector>

namespace {

int g_failures = 0;

void check(bool cond, const std::string& msg, int line) {
    if (!cond) {
        std::cerr << "FAIL [blink_trigger_test.cpp:" << line << "]: " << msg << "\n";
        ++g_failures;
    }
}

#define CHECK(cond, msg) check((cond), (msg), __LINE__)

void test_parsers() {
    camfx::BlinkMode bm = camfx::BlinkMode::Off;
    CHECK(camfx::parse_blink_mode("subliminal", bm) && bm == camfx::BlinkMode::Subliminal, "parse subliminal");
    CHECK(camfx::parse_blink_mode("swap", bm) && bm == camfx::BlinkMode::Swap, "parse swap");
    CHECK(camfx::parse_blink_mode("palette", bm) && bm == camfx::BlinkMode::Palette, "parse palette");
    CHECK(camfx::parse_blink_mode("glitch", bm) && bm == camfx::BlinkMode::Glitch, "parse glitch");
    CHECK(camfx::parse_blink_mode("off", bm) && bm == camfx::BlinkMode::Off, "parse off");
    CHECK(!camfx::parse_blink_mode("invalid", bm), "reject invalid blink mode");

    camfx::WinkLeftAction wl = camfx::WinkLeftAction::Off;
    CHECK(camfx::parse_wink_left("ripple", wl) && wl == camfx::WinkLeftAction::Ripple, "parse ripple");
    CHECK(camfx::parse_wink_left("toggle_fx", wl) && wl == camfx::WinkLeftAction::ToggleFx, "parse toggle_fx");
    CHECK(camfx::parse_wink_left("off", wl) && wl == camfx::WinkLeftAction::Off, "parse left off");
    CHECK(!camfx::parse_wink_left("bogus", wl), "reject invalid wink_left");

    camfx::WinkRightAction wr = camfx::WinkRightAction::Off;
    CHECK(camfx::parse_wink_right("palette", wr) && wr == camfx::WinkRightAction::Palette, "parse palette");
    CHECK(camfx::parse_wink_right("reset", wr) && wr == camfx::WinkRightAction::Reset, "parse reset");
    CHECK(camfx::parse_wink_right("off", wr) && wr == camfx::WinkRightAction::Off, "parse right off");
    CHECK(!camfx::parse_wink_right("bogus", wr), "reject invalid wink_right");
}

void test_blink_subliminal_and_cooldown() {
    camfx::BlinkTrigger trig;
    camfx::BlinkConfig cfg;
    cfg.enabled = true;
    cfg.blink_mode = camfx::BlinkMode::Subliminal;

    const float dt = 1.0f / 30.0f;

    // 10 open-eye frames: baseline stabilizes, no triggers
    for (int i = 0; i < 10; ++i) {
        auto o = trig.update(true, 0.30f, 0.30f, 0.42f, 0.44f, 0.58f, 0.44f, dt, cfg, "halftone");
        CHECK(o.event == camfx::EyeTriggerEvent::None, "open eyes should not trigger");
        CHECK(o.subliminal_effect.empty(), "open eyes should not flash subliminal");
    }

    // 3 closed-eye frames (~100 ms): must trigger Blink once
    camfx::BlinkOutput fired{};
    int blink_fires = 0;
    for (int i = 0; i < 3; ++i) {
        auto o = trig.update(true, 0.08f, 0.08f, 0.42f, 0.44f, 0.58f, 0.44f, dt, cfg, "halftone");
        if (o.event == camfx::EyeTriggerEvent::Blink) {
            ++blink_fires;
            fired = o;
        }
    }
    CHECK(blink_fires == 1, "expected exactly 1 blink event per eye closure");
    CHECK(!fired.subliminal_effect.empty() && fired.subliminal_effect != "halftone",
          "subliminal flash should pick a different effect from current");
    CHECK(fired.overlay.glitch_intensity > 0.8f, "blink should activate glitch overlay");

    // Reopen briefly and immediately blink again within cooldown (<0.42s): must be suppressed
    for (int i = 0; i < 2; ++i) {
        (void)trig.update(true, 0.30f, 0.30f, 0.42f, 0.44f, 0.58f, 0.44f, dt, cfg, "halftone");
    }
    int suppressed_fires = 0;
    for (int i = 0; i < 3; ++i) {
        auto o = trig.update(true, 0.08f, 0.08f, 0.42f, 0.44f, 0.58f, 0.44f, dt, cfg, "halftone");
        if (o.event == camfx::EyeTriggerEvent::Blink) ++suppressed_fires;
    }
    CHECK(suppressed_fires == 0, "blink during cooldown must be suppressed");
    CHECK(trig.telemetry().blink_count == 1, "telemetry blink_count should be 1");
}

void test_blink_swap_palette_and_glitch() {
    const float dt = 1.0f / 30.0f;

    // Swap mode
    {
        camfx::BlinkTrigger trig;
        camfx::BlinkConfig cfg{true, camfx::BlinkMode::Swap, camfx::WinkLeftAction::Off, camfx::WinkRightAction::Off};
        for (int i = 0; i < 5; ++i) (void)trig.update(true, 0.30f, 0.30f, 0.4f, 0.4f, 0.6f, 0.4f, dt, cfg, "pixelize");
        camfx::BlinkOutput fired{};
        for (int i = 0; i < 3; ++i) {
            auto o = trig.update(true, 0.08f, 0.08f, 0.4f, 0.4f, 0.6f, 0.4f, dt, cfg, "pixelize");
            if (o.event == camfx::EyeTriggerEvent::Blink) fired = o;
        }
        CHECK(!fired.set_permanent_effect.empty() && fired.set_permanent_effect != "pixelize",
              "Swap mode should permanently swap to another effect");
    }

    // Palette mode
    {
        camfx::BlinkTrigger trig;
        camfx::BlinkConfig cfg{true, camfx::BlinkMode::Palette, camfx::WinkLeftAction::Off, camfx::WinkRightAction::Off};
        for (int i = 0; i < 5; ++i) (void)trig.update(true, 0.30f, 0.30f, 0.4f, 0.4f, 0.6f, 0.4f, dt, cfg, "pixelize");
        camfx::BlinkOutput fired{};
        for (int i = 0; i < 3; ++i) {
            auto o = trig.update(true, 0.08f, 0.08f, 0.4f, 0.4f, 0.6f, 0.4f, dt, cfg, "pixelize");
            if (o.event == camfx::EyeTriggerEvent::Blink) fired = o;
        }
        CHECK(fired.cycle_palette, "Palette mode should set cycle_palette");
        CHECK(fired.overlay.glitch_intensity > 0.5f, "Palette mode should trigger glitch pulse");
    }

    // Glitch mode
    {
        camfx::BlinkTrigger trig;
        camfx::BlinkConfig cfg{true, camfx::BlinkMode::Glitch, camfx::WinkLeftAction::Off, camfx::WinkRightAction::Off};
        for (int i = 0; i < 5; ++i) (void)trig.update(true, 0.30f, 0.30f, 0.4f, 0.4f, 0.6f, 0.4f, dt, cfg, "pixelize");
        camfx::BlinkOutput fired{};
        for (int i = 0; i < 3; ++i) {
            auto o = trig.update(true, 0.08f, 0.08f, 0.4f, 0.4f, 0.6f, 0.4f, dt, cfg, "pixelize");
            if (o.event == camfx::EyeTriggerEvent::Blink) fired = o;
        }
        CHECK(fired.set_permanent_effect.empty() && !fired.cycle_palette && fired.subliminal_effect.empty(),
              "Glitch mode should only fire overlay");
        CHECK(fired.overlay.glitch_intensity > 0.8f, "Glitch mode should fire glitch burst");
    }
}

void test_left_and_right_winks() {
    const float dt = 1.0f / 30.0f;

    // Left wink -> Ripple at exact left-eye coordinates
    {
        camfx::BlinkTrigger trig;
        camfx::BlinkConfig cfg{true, camfx::BlinkMode::Subliminal, camfx::WinkLeftAction::Ripple, camfx::WinkRightAction::Palette};
        for (int i = 0; i < 6; ++i) {
            (void)trig.update(true, 0.31f, 0.31f, 0.38f, 0.41f, 0.62f, 0.41f, dt, cfg, "halftone");
        }
        // Brief 2-frame (~66ms) asymmetry must NOT fire a wink yet
        for (int i = 0; i < 2; ++i) {
            auto o = trig.update(true, 0.08f, 0.31f, 0.38f, 0.41f, 0.62f, 0.41f, dt, cfg, "halftone");
            CHECK(o.event == camfx::EyeTriggerEvent::None, "66ms asymmetry should not prematurely trigger wink");
        }
        // Holding for 3 more frames (~166ms total) must trigger WinkLeft
        camfx::BlinkOutput fired{};
        for (int i = 0; i < 3; ++i) {
            auto o = trig.update(true, 0.08f, 0.31f, 0.38f, 0.41f, 0.62f, 0.41f, dt, cfg, "halftone");
            if (o.event == camfx::EyeTriggerEvent::WinkLeft) fired = o;
        }
        CHECK(fired.event == camfx::EyeTriggerEvent::WinkLeft, "held left eye closure should trigger WinkLeft");
        CHECK(fired.overlay.ripple_age > 0.0f && fired.overlay.ripple_style == 0, "left wink should launch style-0 ripple");
        CHECK(std::abs(fired.overlay.ripple_x - 0.38f) < 1e-3f && std::abs(fired.overlay.ripple_y - 0.41f) < 1e-3f,
              "ripple should originate from winking left eye coordinates");
    }

    // Left wink -> ToggleFx
    {
        camfx::BlinkTrigger trig;
        camfx::BlinkConfig cfg{true, camfx::BlinkMode::Off, camfx::WinkLeftAction::ToggleFx, camfx::WinkRightAction::Off};
        for (int i = 0; i < 5; ++i) (void)trig.update(true, 0.30f, 0.30f, 0.4f, 0.4f, 0.6f, 0.4f, dt, cfg, "pixelize");
        camfx::BlinkOutput fired{};
        for (int i = 0; i < 6; ++i) {
            auto o = trig.update(true, 0.07f, 0.30f, 0.4f, 0.4f, 0.6f, 0.4f, dt, cfg, "pixelize");
            if (o.event == camfx::EyeTriggerEvent::WinkLeft) fired = o;
        }
        CHECK(fired.toggle_fx, "left wink ToggleFx should set toggle_fx=true");
    }

    // Right wink -> Palette + motion_echo temporal reset
    {
        camfx::BlinkTrigger trig;
        camfx::BlinkConfig cfg{true, camfx::BlinkMode::Off, camfx::WinkLeftAction::Off, camfx::WinkRightAction::Palette};
        for (int i = 0; i < 5; ++i) (void)trig.update(true, 0.30f, 0.30f, 0.4f, 0.4f, 0.63f, 0.45f, dt, cfg, "motion_echo");
        camfx::BlinkOutput fired{};
        for (int i = 0; i < 6; ++i) {
            auto o = trig.update(true, 0.30f, 0.07f, 0.4f, 0.4f, 0.63f, 0.45f, dt, cfg, "motion_echo");
            if (o.event == camfx::EyeTriggerEvent::WinkRight) fired = o;
        }
        CHECK(fired.event == camfx::EyeTriggerEvent::WinkRight, "held right eye closure should trigger WinkRight");
        CHECK(fired.cycle_palette && fired.reset_temporal, "right wink on motion_echo should cycle palette & reset trails");
        CHECK(fired.overlay.ripple_style == 1 && std::abs(fired.overlay.ripple_x - 0.63f) < 1e-3f,
              "right wink should fire style-1 ripple from right eye");
    }

    // Right wink -> Reset
    {
        camfx::BlinkTrigger trig;
        camfx::BlinkConfig cfg{true, camfx::BlinkMode::Off, camfx::WinkLeftAction::Off, camfx::WinkRightAction::Reset};
        for (int i = 0; i < 5; ++i) (void)trig.update(true, 0.30f, 0.30f, 0.4f, 0.4f, 0.6f, 0.4f, dt, cfg, "pixelize");
        camfx::BlinkOutput fired{};
        for (int i = 0; i < 6; ++i) {
            auto o = trig.update(true, 0.30f, 0.07f, 0.4f, 0.4f, 0.6f, 0.4f, dt, cfg, "pixelize");
            if (o.event == camfx::EyeTriggerEvent::WinkRight) fired = o;
        }
        CHECK(fired.event == camfx::EyeTriggerEvent::WinkRight && fired.reset_temporal && !fired.cycle_palette,
              "WinkRightAction::Reset should set reset_temporal without cycling palette");
    }
}

void test_blink_edge_cases_and_nan_resilience() {
    const float dt = 1.0f / 30.0f;
    const float kNan = std::numeric_limits<float>::quiet_NaN();
    const float kInf = std::numeric_limits<float>::infinity();

    // 1. fire_manual() with Off actions must NOT increment counters or emit events
    {
        camfx::BlinkTrigger trig;
        camfx::BlinkConfig off_cfg{true, camfx::BlinkMode::Off, camfx::WinkLeftAction::Off, camfx::WinkRightAction::Off};
        auto o1 = trig.fire_manual(camfx::EyeTriggerEvent::Blink, 0.5f, 0.5f, off_cfg, "pixelize");
        auto o2 = trig.fire_manual(camfx::EyeTriggerEvent::WinkLeft, 0.4f, 0.4f, off_cfg, "pixelize");
        auto o3 = trig.fire_manual(camfx::EyeTriggerEvent::WinkRight, 0.6f, 0.4f, off_cfg, "pixelize");
        CHECK(o1.event == camfx::EyeTriggerEvent::None && o2.event == camfx::EyeTriggerEvent::None &&
              o3.event == camfx::EyeTriggerEvent::None,
              "Off actions in fire_manual must not emit events");
        const auto t = trig.telemetry();
        CHECK(t.blink_count == 0 && t.wink_left_count == 0 && t.wink_right_count == 0,
              "Off actions in fire_manual must not increment telemetry counters");
    }

    // 2. Subliminal expiration + cfg.enabled=false overlay decay + reset()
    {
        camfx::BlinkTrigger trig;
        camfx::BlinkConfig cfg{true, camfx::BlinkMode::Subliminal, camfx::WinkLeftAction::Ripple, camfx::WinkRightAction::Palette};
        auto m = trig.fire_manual(camfx::EyeTriggerEvent::Blink, 0.5f, 0.5f, cfg, "halftone");
        CHECK(!m.subliminal_effect.empty() && m.overlay.glitch_intensity > 0.9f,
              "fire_manual Blink should trigger subliminal and glitch overlay");

        cfg.enabled = false;
        camfx::BlinkOutput last{};
        for (int i = 0; i < 12; ++i) {
            last = trig.update(true, 0.08f, 0.08f, 0.4f, 0.4f, 0.6f, 0.4f, dt, cfg, "halftone");
        }
        CHECK(last.subliminal_effect.empty(), "subliminal flash should expire after >0.22s");
        CHECK(!last.overlay.active(), "glitch overlay should decay cleanly when cfg.enabled=false");
        CHECK(trig.telemetry().blink_count == 1, "disabled BlinkTrigger must not fire new blinks");

        trig.reset();
        CHECK(!trig.telemetry().face_found && !trig.telemetry().closed_left && !trig.telemetry().closed_right,
              "reset() should clear tracking & closure state");
    }

    // 3. face_found=false mid-closure resets closure timer
    {
        camfx::BlinkTrigger trig;
        camfx::BlinkConfig cfg{true, camfx::BlinkMode::Glitch, camfx::WinkLeftAction::Off, camfx::WinkRightAction::Off};
        for (int i = 0; i < 5; ++i) (void)trig.update(true, 0.30f, 0.30f, 0.4f, 0.4f, 0.6f, 0.4f, dt, cfg, "pixelize");
        (void)trig.update(true, 0.08f, 0.08f, 0.4f, 0.4f, 0.6f, 0.4f, 0.02f, cfg, "pixelize");
        (void)trig.update(false, 0.0f, 0.0f, 0.4f, 0.4f, 0.6f, 0.4f, dt, cfg, "pixelize");
        auto o = trig.update(true, 0.08f, 0.08f, 0.4f, 0.4f, 0.6f, 0.4f, 0.02f, cfg, "pixelize");
        CHECK(o.event == camfx::EyeTriggerEvent::None, "face_found=false should reset closure accumulation");
    }

    // 4. NaN/Inf resilience: must NEVER poison EMA/baseline or emit NaN ripple coords
    {
        camfx::BlinkTrigger trig;
        camfx::BlinkConfig cfg{true, camfx::BlinkMode::Glitch, camfx::WinkLeftAction::Ripple, camfx::WinkRightAction::Palette};
        for (int i = 0; i < 5; ++i) (void)trig.update(true, 0.30f, 0.30f, 0.4f, 0.4f, 0.6f, 0.4f, dt, cfg, "pixelize");

        // Inject NaN EAR, dt, and eye coordinates
        (void)trig.update(true, kNan, kNan, kNan, kInf, kNan, -kInf, kNan, cfg, "pixelize");
        const auto m_nan = trig.fire_manual(camfx::EyeTriggerEvent::WinkLeft, kNan, kInf, cfg, "pixelize");
        CHECK(std::isfinite(m_nan.overlay.ripple_x) && std::isfinite(m_nan.overlay.ripple_y),
              "fire_manual with NaN/Inf eye coords must sanitize ripple_x/y");
        const auto t = trig.telemetry();
        CHECK(std::isfinite(t.ear_left) && std::isfinite(t.ear_right) &&
              std::isfinite(t.baseline_left) && std::isfinite(t.baseline_right),
              "NaN EAR frame must not poison BlinkTrigger EMA/baseline");

        // Subsequent legitimate blink must still fire!
        bool fired = false;
        for (int i = 0; i < 4; ++i) {
            auto o = trig.update(true, 0.07f, 0.07f, 0.4f, 0.4f, 0.6f, 0.4f, dt, cfg, "pixelize");
            if (o.event == camfx::EyeTriggerEvent::Blink) fired = true;
        }
        CHECK(fired, "BlinkTrigger must still detect blinks after a NaN input frame");
    }

    // 5. FaceMaskGpuData NaN/Inf sanitization
    {
        camfx::EyeMeasurement bad_eye{};
        bad_eye.face_found = true;
        bad_eye.face_x = kNan;
        bad_eye.face_y = kInf;
        bad_eye.face_w = kInf;
        bad_eye.face_h = -kInf;
        bad_eye.left_eye_x = kNan;
        bad_eye.left_eye_y = kNan;
        bad_eye.right_eye_x = kInf;
        bad_eye.right_eye_y = -kInf;
        bad_eye.eye_span = kNan;
        bad_eye.head_roll = kNan;
        bad_eye.mouth_open = kInf;
        bad_eye.brow_raise = kNan;
        bad_eye.left_ear = kNan;
        bad_eye.right_ear = kInf;
        bad_eye.landmarks.fill(kNan);

        const camfx::FaceMaskGpuData fm = camfx::build_face_mask_gpu_data(bad_eye, false);
        CHECK(fm.has_tracker_data && fm.face_found, "build_face_mask_gpu_data flags mismatch");
        bool all_finite = std::isfinite(fm.face_cx) && std::isfinite(fm.face_cy) &&
                          std::isfinite(fm.head_roll) && std::isfinite(fm.face_rx) &&
                          std::isfinite(fm.face_ry) && std::isfinite(fm.left_eye_x) &&
                          std::isfinite(fm.left_eye_y) && std::isfinite(fm.right_eye_x) &&
                          std::isfinite(fm.right_eye_y) && std::isfinite(fm.eye_span);
        for (float v : fm.packed) {
            if (!std::isfinite(v)) {
                all_finite = false;
                break;
            }
        }
        CHECK(all_finite, "build_face_mask_gpu_data must sanitize all NaN/Inf values");
    }
}

void test_eye_tracker_embedded_models() {
    camfx::EyeTracker tracker;
    // Uninitialized error path
    {
        std::vector<uint8_t> blank(64 * 64 * 3, 128);
        camfx::EyeMeasurement m{};
        CHECK(!tracker.process(blank.data(), 64, 64, m), "Uninitialized EyeTracker::process must return false");
    }

    std::string err;
    CHECK(tracker.init(2, err), "EyeTracker::init failed: " + err);
    if (!tracker.is_ready()) return;

    // Invalid input error paths
    {
        std::vector<uint8_t> small(16 * 16 * 3, 128);
        camfx::EyeMeasurement m{};
        CHECK(!tracker.process(nullptr, 320, 240, m), "EyeTracker::process(nullptr) must return false");
        CHECK(!tracker.process(small.data(), 16, 16, m), "EyeTracker::process(<32px) must return false");
        CHECK(!tracker.process(small.data(), 0, 240, m), "EyeTracker::process(0 width) must return false");
    }

    // 1. Blank uniform image must not hallucinate a face
    {
        std::vector<uint8_t> blank(320 * 240 * 3, 128);
        camfx::EyeMeasurement m{};
        CHECK(tracker.process(blank.data(), 320, 240, m), "EyeTracker::process failed on blank image");
        CHECK(!m.face_found, "EyeTracker should not detect a face in a uniform blank image");
    }

    // 2. Committed portrait fixture (must exist — never silently skip!)
#ifdef CAMFX_TEST_FIXTURES_DIR
    const std::string portrait_path = std::string(CAMFX_TEST_FIXTURES_DIR) + "/portrait.jpg";
#else
    const std::string portrait_path = "tests/fixtures/portrait.jpg";
#endif
    CHECK(std::filesystem::exists(portrait_path), "Missing required portrait test fixture: " + portrait_path);
    if (std::filesystem::exists(portrait_path)) {
        camfx::FrameRGB img;
        CHECK(camfx::load_jpeg_file(portrait_path, img, err), "Failed to load portrait fixture: " + err);
        if (!img.data.empty()) {
            camfx::EyeMeasurement m0{}, m1{}, m2{};
            CHECK(tracker.process(img.data.data(), img.width, img.height, m0), "EyeTracker frame 0 failed");
            CHECK(tracker.process(img.data.data(), img.width, img.height, m1), "EyeTracker frame 1 failed");
            CHECK(tracker.process(img.data.data(), img.width, img.height, m2), "EyeTracker frame 2 failed");

            std::cout << "EyeTracker on portrait.jpg (" << img.width << "x" << img.height << "): "
                      << "face=" << (m0.face_found ? "YES" : "NO")
                      << " score=" << m0.face_score
                      << " EAR_L=" << m0.left_ear << " EAR_R=" << m0.right_ear
                      << " L=(" << m0.left_eye_x << "," << m0.left_eye_y << ")"
                      << " R=(" << m0.right_eye_x << "," << m0.right_eye_y << ")\n";

            CHECK(m0.face_found && m1.face_found && m2.face_found,
                  "EyeTracker should detect and track face across consecutive frames");
            CHECK(m0.left_ear > 0.14f && m0.left_ear < 0.55f,
                  "Expected open-eye left_ear in (0.14, 0.55), got " + std::to_string(m0.left_ear));
            CHECK(m0.right_ear > 0.14f && m0.right_ear < 0.55f,
                  "Expected open-eye right_ear in (0.14, 0.55), got " + std::to_string(m0.right_ear));
            CHECK(m0.left_eye_x > m0.right_eye_x,
                  "In an unmirrored portrait, anatomical subject left eye should be at larger X than right eye");
            CHECK(std::abs(m2.left_eye_x - m0.left_eye_x) < 0.05f &&
                  std::abs(m2.left_eye_y - m0.left_eye_y) < 0.05f,
                  "Inter-frame ROI tracking should keep eye coordinates consistent");

            // Resolution change must cleanly reset ROI tracking
            std::vector<uint8_t> other(160 * 120 * 3, 64);
            camfx::EyeMeasurement m_res{};
            CHECK(tracker.process(other.data(), 160, 120, m_res), "EyeTracker resolution change failed");
            CHECK(!m_res.face_found, "Uniform resized frame must not carry stale face track");
        }
    }
}

} // namespace

int main() {
    test_parsers();
    test_blink_subliminal_and_cooldown();
    test_blink_swap_palette_and_glitch();
    test_left_and_right_winks();
    test_blink_edge_cases_and_nan_resilience();
    test_eye_tracker_embedded_models();

    if (g_failures > 0) {
        std::cerr << "blink_trigger_test: " << g_failures << " failure(s)\n";
        return 1;
    }
    std::cout << "blink_trigger_test: ALL PASSED\n";
    return 0;
}
