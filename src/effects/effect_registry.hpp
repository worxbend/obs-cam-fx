#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace camfx {

enum class DispatchKind : uint8_t {
    Full2D, // ceil(W/16) x ceil(H/16) x 1
    Half2D, // ceil(W_h/16) x ceil(H_h/16) x 1
};

struct EffectPass {
    std::string_view shader_name;
    DispatchKind dispatch = DispatchKind::Full2D;
    uint32_t pass_index = 0;
    float aux0 = 0.0f;
    float aux1 = 0.0f;
    float aux2 = 0.0f;
    bool pass_dt_in_aux0 = false;
};

struct EffectParamSpec {
    std::string_view label;
    float default_value = 0.5f;
};

struct EffectInfo {
    std::string_view id;
    std::string_view display_name;
    std::string_view category;
    std::string_view description;

    EffectParamSpec param1;
    EffectParamSpec param2;
    EffectParamSpec param3;

    std::array<std::string_view, 4> palettes;
    int default_palette = 0;
    int max_palette = 3; // pixelize supports extended palettes 0..7

    bool temporal = false;
    bool needs_prev_frame = false; // requires PrevBuf (previous frame) uploaded/copied on GPU
    int one_shot_warmup_frames = 1; // frames run in --image mode so temporal/iterative effects converge
    float one_shot_time_sec = 0.0f; // initial time_sec for animated effects in --image mode

    std::vector<EffectPass> passes;
};

// All 21 registered effects in canonical display order.
const std::vector<EffectInfo>& all_effects();

// Lookup by exact effect ID (case-sensitive). Returns nullptr if unknown.
const EffectInfo* find_effect(std::string_view id);

// Default effect ("pixelize").
const EffectInfo& default_effect();

// Comma-separated list of all effect IDs.
std::string effect_ids_csv();

// JSON array of all effects with full metadata (for /api/status and /help).
std::string effects_json_array();

} // namespace camfx
