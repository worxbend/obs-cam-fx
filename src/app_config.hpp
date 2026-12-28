#pragma once

#include "core/format_utils.hpp"

#include <optional>
#include <string>

namespace camfx {

inline constexpr const char* kAppName = "obs-cam-fx";
inline constexpr const char* kDefaultOutPath = "obs-cam-fx-out.jpg";

[[nodiscard]] const char* app_version();

struct AppConfig {
    // Immediate actions
    bool show_help = false;
    bool show_version = false;
    bool list_devices = false;
    bool list_effects = false;

    // Capture / input
    std::string device;
    int width = 1280;
    int height = 720;
    int fps = 30;
    std::string image_path;
    std::string out_path = kDefaultOutPath;
    std::string test_source;

    // GPU FX settings
    std::string effect;                // --effect <name>; empty = default_effect()
    float strength = 1.0f;             // --strength 0..1
    std::optional<float> param1;       // --param1 0..1 (nullopt = effect default)
    std::optional<float> param2;       // --param2 0..1 (nullopt = effect default)
    std::optional<float> param3;       // --param3 0..1 (nullopt = effect default)
    std::optional<int> palette;        // --palette 0..7 (nullopt = effect default)
    bool fx_enabled = true;            // --no-fx => passthrough
    bool mirror = false;               // --mirror

    // Blink & Wink Trigger (Eye Tracking)
    bool blink_enabled = false;            // --blink / --no-blink
    std::string blink_mode = "subliminal"; // --blink-mode off|subliminal|swap|palette|glitch
    std::string wink_left = "ripple";      // --wink-left off|ripple|toggle_fx
    std::string wink_right = "palette";    // --wink-right off|palette|reset

    // Output
    int jpeg_quality = 88;             // --jpeg-quality 1..100
    std::string host = "127.0.0.1";    // --host
    int port = kDefaultPort;           // -p/--port (default 8789)
    bool serve = true;                 // --no-server
    std::string loopback;              // --loopback /dev/videoN or N

    // Runtime
    bool use_cpu = false;              // --cpu
    int gpu = -1;                      // --gpu <index> (-1 = auto)
    int threads = 4;                   // --threads 1..64
    int max_frames = 0;                // --max-frames (0 = unlimited)
    bool quiet = false;                // -q/--quiet
    bool verbose = false;              // -v/--verbose
};

[[nodiscard]] bool validate_app_config(AppConfig& cfg, std::string& err);
[[nodiscard]] bool parse_cli_args(int argc, const char* const* argv, AppConfig& cfg, std::string& err);
void print_cli_help(const char* argv0);

} // namespace camfx
