#include "features/blink_trigger.hpp"

#include "core/format_utils.hpp"

#include <algorithm>
#include <array>
#include <cmath>

namespace camfx {

namespace {

constexpr std::array<std::string_view, 3> kRealityCycle = {
    "pixelize",
    "halftone",
    "neon_edges",
};

// Relative EAR thresholds against each eye's auto-calibrated open baseline:
// Hysteresis prevents flicker at the boundary.
constexpr float kCloseRatio = 0.64f;
constexpr float kOpenRatio = 0.75f;
constexpr float kOtherOpenRatio = 0.76f;

// Confirmation & cooldown timings (seconds)
constexpr float kBlinkMinHoldS = 0.035f;   // snappy blink trigger (~1-2 frames at 30 FPS)
constexpr float kWinkMinHoldS = 0.115f;    // prevents false winks during slightly asymmetric blinks
constexpr float kBlinkCooldownS = 0.42f;
constexpr float kWinkCooldownS = 0.65f;
constexpr float kSubliminalDurationS = 0.22f;

} // namespace

std::string_view blink_mode_name(BlinkMode m) noexcept {
    switch (m) {
        case BlinkMode::Off: return "off";
        case BlinkMode::Subliminal: return "subliminal";
        case BlinkMode::Swap: return "swap";
        case BlinkMode::Palette: return "palette";
        case BlinkMode::Glitch: return "glitch";
    }
    return "off";
}

bool parse_blink_mode(std::string_view s, BlinkMode& out) noexcept {
    if (s == "off") { out = BlinkMode::Off; return true; }
    if (s == "subliminal") { out = BlinkMode::Subliminal; return true; }
    if (s == "swap") { out = BlinkMode::Swap; return true; }
    if (s == "palette") { out = BlinkMode::Palette; return true; }
    if (s == "glitch") { out = BlinkMode::Glitch; return true; }
    return false;
}

std::string_view wink_left_name(WinkLeftAction a) noexcept {
    switch (a) {
        case WinkLeftAction::Off: return "off";
        case WinkLeftAction::Ripple: return "ripple";
        case WinkLeftAction::ToggleFx: return "toggle_fx";
    }
    return "off";
}

bool parse_wink_left(std::string_view s, WinkLeftAction& out) noexcept {
    if (s == "off") { out = WinkLeftAction::Off; return true; }
    if (s == "ripple") { out = WinkLeftAction::Ripple; return true; }
    if (s == "toggle_fx") { out = WinkLeftAction::ToggleFx; return true; }
    return false;
}

std::string_view wink_right_name(WinkRightAction a) noexcept {
    switch (a) {
        case WinkRightAction::Off: return "off";
        case WinkRightAction::Palette: return "palette";
        case WinkRightAction::Reset: return "reset";
    }
    return "off";
}

bool parse_wink_right(std::string_view s, WinkRightAction& out) noexcept {
    if (s == "off") { out = WinkRightAction::Off; return true; }
    if (s == "palette") { out = WinkRightAction::Palette; return true; }
    if (s == "reset") { out = WinkRightAction::Reset; return true; }
    return false;
}

std::string_view eye_event_name(EyeTriggerEvent e) noexcept {
    switch (e) {
        case EyeTriggerEvent::None: return "";
        case EyeTriggerEvent::Blink: return "blink";
        case EyeTriggerEvent::WinkLeft: return "wink_left";
        case EyeTriggerEvent::WinkRight: return "wink_right";
    }
    return "";
}

void BlinkTrigger::reset() noexcept {
    base_l_ = 0.28f;
    base_r_ = 0.28f;
    base_init_ = false;
    smooth_l_ = 0.28f;
    smooth_r_ = 0.28f;
    closed_l_ = false;
    closed_r_ = false;
    closed_both_s_ = 0.0f;
    closed_only_l_s_ = 0.0f;
    closed_only_r_s_ = 0.0f;
    fired_in_closure_ = false;
    blink_cooldown_s_ = 0.0f;
    wink_cooldown_s_ = 0.0f;
    glitch_timer_s_ = 0.0f;
    subliminal_timer_s_ = 0.0f;
    subliminal_fx_.clear();
    ripple_timer_s_ = 0.0f;
    last_face_ = false;
}

std::string BlinkTrigger::next_swap_effect(std::string_view current_effect) {
    for (size_t attempt = 0; attempt < kRealityCycle.size(); ++attempt) {
        const std::string_view cand = kRealityCycle[swap_cursor_ % kRealityCycle.size()];
        ++swap_cursor_;
        if (cand != current_effect) {
            return std::string(cand);
        }
    }
    return std::string(kRealityCycle[0]);
}

void BlinkTrigger::apply_event(EyeTriggerEvent ev, float eye_x, float eye_y,
                               const BlinkConfig& cfg, std::string_view current_effect,
                               BlinkOutput& out) {
    const float safe_x = clamp_finite(eye_x, 0.02f, 0.98f, 0.5f);
    const float safe_y = clamp_finite(eye_y, 0.02f, 0.98f, 0.5f);

    if (ev == EyeTriggerEvent::Blink) {
        if (cfg.blink_mode == BlinkMode::Off) return;
        out.event = ev;
        last_event_ = ev;
        ++blink_count_;
        glitch_seed_ += 1.37f;
        switch (cfg.blink_mode) {
            case BlinkMode::Off:
                break;
            case BlinkMode::Subliminal:
                subliminal_fx_ = next_swap_effect(current_effect);
                subliminal_timer_s_ = kSubliminalDurationS;
                glitch_duration_s_ = 0.28f;
                glitch_timer_s_ = glitch_duration_s_;
                break;
            case BlinkMode::Swap:
                out.set_permanent_effect = next_swap_effect(current_effect);
                glitch_duration_s_ = 0.22f;
                glitch_timer_s_ = glitch_duration_s_;
                break;
            case BlinkMode::Palette:
                out.cycle_palette = true;
                glitch_duration_s_ = 0.18f;
                glitch_timer_s_ = glitch_duration_s_;
                break;
            case BlinkMode::Glitch:
                glitch_duration_s_ = 0.26f;
                glitch_timer_s_ = glitch_duration_s_;
                break;
        }
    } else if (ev == EyeTriggerEvent::WinkLeft) {
        if (cfg.wink_left == WinkLeftAction::Off) return;
        out.event = ev;
        last_event_ = ev;
        ++wink_l_count_;
        if (cfg.wink_left == WinkLeftAction::Ripple) {
            ripple_x_ = safe_x;
            ripple_y_ = safe_y;
            ripple_style_ = 0;
            ripple_duration_s_ = 0.72f;
            ripple_timer_s_ = ripple_duration_s_;
        } else if (cfg.wink_left == WinkLeftAction::ToggleFx) {
            out.toggle_fx = true;
            ripple_x_ = safe_x;
            ripple_y_ = safe_y;
            ripple_style_ = 0;
            ripple_duration_s_ = 0.48f;
            ripple_timer_s_ = ripple_duration_s_;
        }
    } else if (ev == EyeTriggerEvent::WinkRight) {
        if (cfg.wink_right == WinkRightAction::Off) return;
        out.event = ev;
        last_event_ = ev;
        ++wink_r_count_;
        if (cfg.wink_right == WinkRightAction::Palette) {
            out.cycle_palette = true;
            if (current_effect == "motion_echo") {
                out.reset_temporal = true;
            }
            ripple_x_ = safe_x;
            ripple_y_ = safe_y;
            ripple_style_ = 1;
            ripple_duration_s_ = 0.62f;
            ripple_timer_s_ = ripple_duration_s_;
        } else if (cfg.wink_right == WinkRightAction::Reset) {
            out.reset_temporal = true;
            ripple_x_ = safe_x;
            ripple_y_ = safe_y;
            ripple_style_ = 1;
            ripple_duration_s_ = 0.65f;
            ripple_timer_s_ = ripple_duration_s_;
        }
    }
}

BlinkOutput BlinkTrigger::fire_manual(EyeTriggerEvent ev, float eye_x, float eye_y,
                                      const BlinkConfig& cfg, std::string_view current_effect) {
    BlinkOutput out;
    if (ev != EyeTriggerEvent::None) {
        apply_event(ev, eye_x, eye_y, cfg, current_effect, out);
    }
    if (subliminal_timer_s_ > 0.0f) {
        out.subliminal_effect = subliminal_fx_;
    }
    if (glitch_timer_s_ > 0.0f && glitch_duration_s_ > 1e-4f) {
        out.overlay.glitch_intensity = std::clamp(glitch_timer_s_ / glitch_duration_s_, 0.0f, 1.0f);
        out.overlay.glitch_seed = glitch_seed_;
    }
    if (ripple_timer_s_ > 0.0f && ripple_duration_s_ > 1e-4f) {
        out.overlay.ripple_age = std::clamp(1.0f - (ripple_timer_s_ / ripple_duration_s_), 0.002f, 0.999f);
        out.overlay.ripple_x = ripple_x_;
        out.overlay.ripple_y = ripple_y_;
        out.overlay.ripple_style = ripple_style_;
    }
    return out;
}

BlinkOutput BlinkTrigger::update(bool face_found,
                                 float ear_left, float ear_right,
                                 float left_eye_x, float left_eye_y,
                                 float right_eye_x, float right_eye_y,
                                 float dt_sec,
                                 const BlinkConfig& cfg,
                                 std::string_view current_effect) {
    BlinkOutput out;
    const float dt = clamp_finite(dt_sec, 0.001f, 0.25f, 1.0f / 30.0f);

    blink_cooldown_s_ = std::max(0.0f, blink_cooldown_s_ - dt);
    wink_cooldown_s_ = std::max(0.0f, wink_cooldown_s_ - dt);
    glitch_timer_s_ = std::max(0.0f, glitch_timer_s_ - dt);
    subliminal_timer_s_ = std::max(0.0f, subliminal_timer_s_ - dt);
    ripple_timer_s_ = std::max(0.0f, ripple_timer_s_ - dt);
    if (subliminal_timer_s_ <= 0.0f) {
        subliminal_fx_.clear();
    }

    last_face_ = face_found;
    if (!face_found || !cfg.enabled) {
        closed_l_ = false;
        closed_r_ = false;
        closed_both_s_ = 0.0f;
        closed_only_l_s_ = 0.0f;
        closed_only_r_s_ = 0.0f;
        fired_in_closure_ = false;
    } else if (std::isfinite(ear_left) && std::isfinite(ear_right)) {
        const float el = clamp_finite(ear_left, 0.0f, 0.70f, smooth_l_);
        const float er = clamp_finite(ear_right, 0.0f, 0.70f, smooth_r_);
        const float safe_lx = clamp_finite(left_eye_x, 0.02f, 0.98f, 0.42f);
        const float safe_ly = clamp_finite(left_eye_y, 0.02f, 0.98f, 0.44f);
        const float safe_rx = clamp_finite(right_eye_x, 0.02f, 0.98f, 0.58f);
        const float safe_ry = clamp_finite(right_eye_y, 0.02f, 0.98f, 0.44f);

        if (!base_init_) {
            smooth_l_ = el;
            smooth_r_ = er;
            base_l_ = clamp_finite(el, 0.18f, 0.42f, 0.28f);
            base_r_ = clamp_finite(er, 0.18f, 0.42f, 0.28f);
            base_init_ = true;
        } else {
            // Light 1-frame smoothing keeps rapid blinks sharp while suppressing sensor jitter.
            smooth_l_ = 0.72f * el + 0.28f * smooth_l_;
            smooth_r_ = 0.72f * er + 0.28f * smooth_r_;
        }

        // Update hysteresis closed state for each eye independently
        const float close_thr_l = base_l_ * kCloseRatio;
        const float open_thr_l = base_l_ * kOpenRatio;
        const float close_thr_r = base_r_ * kCloseRatio;
        const float open_thr_r = base_r_ * kOpenRatio;

        closed_l_ = closed_l_ ? (smooth_l_ < open_thr_l) : (smooth_l_ < close_thr_l);
        closed_r_ = closed_r_ ? (smooth_r_ < open_thr_r) : (smooth_r_ < close_thr_r);

        // Adaptive open-eye baseline: tracks natural open-eye EAR smoothly, ignores blink dips!
        if (!closed_l_ && !closed_r_) {
            const float up_alpha = std::min(1.0f, dt * 1.6f);
            const float dn_alpha = std::min(1.0f, dt * 0.25f);
            if (smooth_l_ > base_l_) base_l_ += (smooth_l_ - base_l_) * up_alpha;
            else if (smooth_l_ > 0.16f) base_l_ += (smooth_l_ - base_l_) * dn_alpha;
            if (smooth_r_ > base_r_) base_r_ += (smooth_r_ - base_r_) * up_alpha;
            else if (smooth_r_ > 0.16f) base_r_ += (smooth_r_ - base_r_) * dn_alpha;
            base_l_ = clamp_finite(base_l_, 0.16f, 0.44f, 0.28f);
            base_r_ = clamp_finite(base_r_, 0.16f, 0.44f, 0.28f);
        }

        if (closed_l_ && closed_r_) {
            closed_both_s_ += dt;
            closed_only_l_s_ = 0.0f;
            closed_only_r_s_ = 0.0f;
            if (!fired_in_closure_ && closed_both_s_ >= kBlinkMinHoldS &&
                blink_cooldown_s_ <= 0.0f && cfg.blink_mode != BlinkMode::Off) {
                apply_event(EyeTriggerEvent::Blink,
                            0.5f * (safe_lx + safe_rx),
                            0.5f * (safe_ly + safe_ry),
                            cfg, current_effect, out);
                blink_cooldown_s_ = kBlinkCooldownS;
                fired_in_closure_ = true;
            }
        } else if (closed_l_ && !closed_r_ && smooth_r_ >= base_r_ * kOtherOpenRatio) {
            closed_only_l_s_ += dt;
            closed_both_s_ = 0.0f;
            closed_only_r_s_ = 0.0f;
            if (!fired_in_closure_ && closed_only_l_s_ >= kWinkMinHoldS &&
                wink_cooldown_s_ <= 0.0f && cfg.wink_left != WinkLeftAction::Off) {
                apply_event(EyeTriggerEvent::WinkLeft, safe_lx, safe_ly, cfg, current_effect, out);
                wink_cooldown_s_ = kWinkCooldownS;
                fired_in_closure_ = true;
            }
        } else if (closed_r_ && !closed_l_ && smooth_l_ >= base_l_ * kOtherOpenRatio) {
            closed_only_r_s_ += dt;
            closed_both_s_ = 0.0f;
            closed_only_l_s_ = 0.0f;
            if (!fired_in_closure_ && closed_only_r_s_ >= kWinkMinHoldS &&
                wink_cooldown_s_ <= 0.0f && cfg.wink_right != WinkRightAction::Off) {
                apply_event(EyeTriggerEvent::WinkRight, safe_rx, safe_ry, cfg, current_effect, out);
                wink_cooldown_s_ = kWinkCooldownS;
                fired_in_closure_ = true;
            }
        } else if (!closed_l_ && !closed_r_) {
            closed_both_s_ = 0.0f;
            closed_only_l_s_ = 0.0f;
            closed_only_r_s_ = 0.0f;
            fired_in_closure_ = false;
        }
    }

    if (subliminal_timer_s_ > 0.0f) {
        out.subliminal_effect = subliminal_fx_;
    }
    if (glitch_timer_s_ > 0.0f && glitch_duration_s_ > 1e-4f) {
        out.overlay.glitch_intensity = std::clamp(glitch_timer_s_ / glitch_duration_s_, 0.0f, 1.0f);
        out.overlay.glitch_seed = glitch_seed_;
    }
    if (ripple_timer_s_ > 0.0f && ripple_duration_s_ > 1e-4f) {
        out.overlay.ripple_age = std::clamp(1.0f - (ripple_timer_s_ / ripple_duration_s_), 0.002f, 0.999f);
        out.overlay.ripple_x = ripple_x_;
        out.overlay.ripple_y = ripple_y_;
        out.overlay.ripple_style = ripple_style_;
    }
    return out;
}

BlinkTelemetry BlinkTrigger::telemetry() const {
    BlinkTelemetry t;
    t.face_found = last_face_;
    t.ear_left = smooth_l_;
    t.ear_right = smooth_r_;
    t.baseline_left = base_l_;
    t.baseline_right = base_r_;
    t.closed_left = closed_l_;
    t.closed_right = closed_r_;
    t.blink_count = blink_count_;
    t.wink_left_count = wink_l_count_;
    t.wink_right_count = wink_r_count_;
    t.last_event = std::string(eye_event_name(last_event_));
    return t;
}

} // namespace camfx
