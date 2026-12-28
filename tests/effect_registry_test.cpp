#include "effects/effect_registry.hpp"

#include <iostream>
#include <set>
#include <string>
#include <string_view>

namespace {

int g_failures = 0;

void check(bool cond, const char* expr, int line) {
    if (!cond) {
        std::cerr << "FAIL [effect_registry_test.cpp:" << line << "]: " << expr << "\n";
        ++g_failures;
    }
}

#define CHECK(expr) check((expr), #expr, __LINE__)

bool check_json_balanced(std::string_view json) {
    if (json.size() < 2 || json.front() != '[' || json.back() != ']') return false;
    int brace_depth = 0;
    int bracket_depth = 0;
    bool in_str = false;
    bool escape = false;
    for (char c : json) {
        if (in_str) {
            if (escape) {
                escape = false;
            } else if (c == '\\') {
                escape = true;
            } else if (c == '"') {
                in_str = false;
            }
            continue;
        }
        if (c == '"') {
            in_str = true;
        } else if (c == '{') {
            ++brace_depth;
        } else if (c == '}') {
            if (--brace_depth < 0) return false;
        } else if (c == '[') {
            ++bracket_depth;
        } else if (c == ']') {
            if (--bracket_depth < 0) return false;
        }
    }
    return !in_str && brace_depth == 0 && bracket_depth == 0;
}

void test_registry_count_and_metadata() {
    const auto& effects = camfx::all_effects();
    CHECK(effects.size() >= 25);

    std::set<std::string_view> seen_ids;
    for (const camfx::EffectInfo& e : effects) {
        CHECK(!e.id.empty());
        CHECK(seen_ids.insert(e.id).second);
        CHECK(!e.display_name.empty());
        CHECK(!e.category.empty());
        CHECK(!e.description.empty());

        CHECK(!e.param1.label.empty());
        CHECK(!e.param2.label.empty());
        CHECK(!e.param3.label.empty());
        CHECK(e.param1.default_value >= 0.0f && e.param1.default_value <= 1.0f);
        CHECK(e.param2.default_value >= 0.0f && e.param2.default_value <= 1.0f);
        CHECK(e.param3.default_value >= 0.0f && e.param3.default_value <= 1.0f);

        for (std::string_view pal : e.palettes) {
            CHECK(!pal.empty());
        }
        CHECK(e.max_palette >= 3 && e.max_palette <= 7);
        CHECK(e.default_palette >= 0 && e.default_palette <= e.max_palette);
        CHECK(e.one_shot_warmup_frames >= 1);
        CHECK(!e.passes.empty());
        for (const camfx::EffectPass& pass : e.passes) {
            CHECK(!pass.shader_name.empty());
        }
    }

    // Verify key expected effects exist and temporal warmup is configured
    const std::string_view required_ids[] = {
        "pixelize", "halftone", "voronoi_stipple", "ascii", "mandelbulb",
        "kuwahara", "stained_glass", "watercolor", "charcoal", "woodcut",
        "crt", "gameboy", "risograph", "dither", "thermal",
        "matrix_rain", "glitch", "neon_edges", "hologram", "julia_face",
        "reaction_diffusion", "relief_sculpture", "kaleidoscope", "slit_scan", "motion_echo",
    };
    for (std::string_view id : required_ids) {
        const camfx::EffectInfo* found = camfx::find_effect(id);
        CHECK(found != nullptr);
        if (found) {
            CHECK(found->id == id);
        }
    }

    const camfx::EffectInfo* voronoi = camfx::find_effect("voronoi_stipple");
    const camfx::EffectInfo* rd = camfx::find_effect("reaction_diffusion");
    const camfx::EffectInfo* slit = camfx::find_effect("slit_scan");
    const camfx::EffectInfo* echo = camfx::find_effect("motion_echo");
    CHECK(voronoi && voronoi->temporal && voronoi->one_shot_warmup_frames >= 12);
    CHECK(rd && rd->temporal && rd->one_shot_warmup_frames >= 12);
    CHECK(slit && slit->temporal && slit->one_shot_warmup_frames >= 8);
    CHECK(echo && echo->temporal && echo->one_shot_warmup_frames >= 4);
}

void test_lookup_and_default() {
    const camfx::EffectInfo& def = camfx::default_effect();
    CHECK(def.id == "pixelize");
    CHECK(camfx::find_effect(def.id) == &def);

    // Case-sensitivity and unknown IDs
    CHECK(camfx::find_effect("Pixelize") == nullptr);
    CHECK(camfx::find_effect("PIXELIZE") == nullptr);
    CHECK(camfx::find_effect("") == nullptr);
    CHECK(camfx::find_effect("does_not_exist") == nullptr);

    // Every effect in all_effects() resolves to the exact pointer
    for (const camfx::EffectInfo& e : camfx::all_effects()) {
        CHECK(camfx::find_effect(e.id) == &e);
    }
}

void test_csv_and_json() {
    const std::string csv = camfx::effect_ids_csv();
    CHECK(!csv.empty());
    for (const camfx::EffectInfo& e : camfx::all_effects()) {
        CHECK(csv.find(e.id) != std::string::npos);
    }

    const std::string json = camfx::effects_json_array();
    CHECK(check_json_balanced(json));
    for (const camfx::EffectInfo& e : camfx::all_effects()) {
        const std::string needle = "\"id\":\"" + std::string(e.id) + "\"";
        CHECK(json.find(needle) != std::string::npos);
        CHECK(json.find(e.display_name) != std::string::npos);
        CHECK(json.find(e.category) != std::string::npos);
        CHECK(json.find(e.param1.label) != std::string::npos);
        CHECK(json.find(e.palettes[0]) != std::string::npos);
    }
    CHECK(json.find("\"temporal\":true") != std::string::npos);
    CHECK(json.find("\"temporal\":false") != std::string::npos);
}

} // namespace

int main() {
    test_registry_count_and_metadata();
    test_lookup_and_default();
    test_csv_and_json();

    if (g_failures > 0) {
        std::cerr << "effect_registry_test: " << g_failures << " failure(s)\n";
        return 1;
    }
    std::cout << "effect_registry_test: ALL PASSED (" << camfx::all_effects().size() << " effects verified)\n";
    return 0;
}
