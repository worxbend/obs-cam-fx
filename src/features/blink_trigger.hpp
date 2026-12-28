#pragma once

// Pure-C++ zero-dependency Blink & Wink Trigger state machine + Reality Glitch
// / Subliminal Flash / Eye Ripple animation controller.

#include <cstdint>
#include <string>
#include <string_view>

namespace camfx {

enum class BlinkMode {
    Off,
    Subliminal, // Brief subliminal flash (halftone <-> pixelize <-> neon_edges) + glitch burst
    Swap,       // Permanently cycles effect (halftone -> pixelize -> neon_edges) + glitch burst
    Palette,    // Cycles current effect palette (0..3) + glitch pulse
    Glitch,     // Reality-glitch slice & RGB chromatic burst on current effect
};

enum class WinkLeftAction {
    Off,
    Ripple,    // Fires expanding glowing shockwave ripple & sparkles from winking left eye
    ToggleFx,  // Toggles FX ON/OFF (bypass) + localized eye flash
};

enum class WinkRightAction {
    Off,
    Palette,   // Switches palette (+ resets temporal trails when on motion_echo) + right-eye sparkle
    Reset,     // Resets temporal trails + glowing cyan eye ripple
};

enum class EyeTriggerEvent {
    None,
    Blink,
    WinkLeft,
    WinkRight,
};

struct BlinkConfig {
    bool enabled = false;
    BlinkMode blink_mode = BlinkMode::Subliminal;
    WinkLeftAction wink_left = WinkLeftAction::Ripple;
    WinkRightAction wink_right = WinkRightAction::Palette;
};

// GPU post-overlay state consumed by shaders/blink_fx_overlay.comp (and CpuFallback).
// All coordinates are in OUTPUT screen space (already mirror-adjusted).
struct BlinkOverlayParams {
    float glitch_intensity = 0.0f; // 0..1 decaying horizontal slice + RGB chromatic tear
    float glitch_seed = 0.0f;      // changes per blink for distinct slice patterns
    float ripple_age = 0.0f;       // 0..1 normalized lifetime (0 = inactive, >0..1 = active)
    float ripple_x = 0.5f;         // normalized [0, 1] screen X of winking eye
    float ripple_y = 0.5f;         // normalized [0, 1] screen Y of winking eye
    int ripple_style = 0;          // 0 = left-eye neon/gold sparkle ripple, 1 = right-eye cyan/magenta pulse

    [[nodiscard]] bool active() const noexcept {
        return glitch_intensity > 0.01f || (ripple_age > 0.001f && ripple_age < 1.0f);
    }
};

struct BlinkOutput {
    EyeTriggerEvent event = EyeTriggerEvent::None;

    // Concrete mutations to apply to live settings (empty/false = leave unchanged):
    std::string set_permanent_effect;   // BlinkMode::Swap
    std::string subliminal_effect;      // Non-empty while a brief subliminal flash is active
    bool cycle_palette = false;
    bool toggle_fx = false;
    bool reset_temporal = false;

    BlinkOverlayParams overlay{};
};

struct BlinkTelemetry {
    bool face_found = false;
    float ear_left = 0.0f;
    float ear_right = 0.0f;
    float baseline_left = 0.28f;
    float baseline_right = 0.28f;
    bool closed_left = false;
    bool closed_right = false;
    uint64_t blink_count = 0;
    uint64_t wink_left_count = 0;
    uint64_t wink_right_count = 0;
    std::string last_event;
};

[[nodiscard]] std::string_view blink_mode_name(BlinkMode m) noexcept;
[[nodiscard]] bool parse_blink_mode(std::string_view s, BlinkMode& out) noexcept;

[[nodiscard]] std::string_view wink_left_name(WinkLeftAction a) noexcept;
[[nodiscard]] bool parse_wink_left(std::string_view s, WinkLeftAction& out) noexcept;

[[nodiscard]] std::string_view wink_right_name(WinkRightAction a) noexcept;
[[nodiscard]] bool parse_wink_right(std::string_view s, WinkRightAction& out) noexcept;

[[nodiscard]] std::string_view eye_event_name(EyeTriggerEvent e) noexcept;

class BlinkTrigger {
public:
    void reset() noexcept;

    // Advance state machine by `dt_sec` with the latest Eye Aspect Ratios and screen-space eye UVs.
    // `current_effect` is used so subliminal/swap always picks a DIFFERENT effect from the trio
    // (`halftone`, `pixelize`, `neon_edges`).
    BlinkOutput update(bool face_found,
                       float ear_left, float ear_right,
                       float left_eye_x, float left_eye_y,
                       float right_eye_x, float right_eye_y,
                       float dt_sec,
                       const BlinkConfig& cfg,
                       std::string_view current_effect);

    // Manual trigger helper (useful for testing or HTTP/keyboard preview).
    BlinkOutput fire_manual(EyeTriggerEvent ev, float eye_x, float eye_y,
                            const BlinkConfig& cfg, std::string_view current_effect);

    [[nodiscard]] BlinkTelemetry telemetry() const;

private:
    std::string next_swap_effect(std::string_view current_effect);
    void apply_event(EyeTriggerEvent ev, float eye_x, float eye_y,
                     const BlinkConfig& cfg, std::string_view current_effect,
                     BlinkOutput& out);

    // Adaptive open-eye EAR baselines (auto-calibrate to each person's eye shape & distance).
    float base_l_ = 0.28f;
    float base_r_ = 0.28f;
    bool base_init_ = false;
    float smooth_l_ = 0.28f;
    float smooth_r_ = 0.28f;

    bool closed_l_ = false;
    bool closed_r_ = false;
    float closed_both_s_ = 0.0f;
    float closed_only_l_s_ = 0.0f;
    float closed_only_r_s_ = 0.0f;
    bool fired_in_closure_ = false;

    float blink_cooldown_s_ = 0.0f;
    float wink_cooldown_s_ = 0.0f;

    // Active animation timers
    float glitch_timer_s_ = 0.0f;
    float glitch_duration_s_ = 0.24f;
    float glitch_seed_ = 1.0f;

    float subliminal_timer_s_ = 0.0f;
    std::string subliminal_fx_;
    size_t swap_cursor_ = 0;

    float ripple_timer_s_ = 0.0f;
    float ripple_duration_s_ = 0.65f;
    float ripple_x_ = 0.5f;
    float ripple_y_ = 0.5f;
    int ripple_style_ = 0;

    // Telemetry
    bool last_face_ = false;
    uint64_t blink_count_ = 0;
    uint64_t wink_l_count_ = 0;
    uint64_t wink_r_count_ = 0;
    EyeTriggerEvent last_event_ = EyeTriggerEvent::None;
};

} // namespace camfx
