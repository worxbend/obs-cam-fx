#include "app_config.hpp"

#include "core/format_utils.hpp"
#include "effects/effect_registry.hpp"
#include "features/blink_trigger.hpp"

#include <algorithm>
#include <arpa/inet.h>
#include <iostream>
#include <netinet/in.h>
#include <string>
#include <string_view>
#include <thread>
#include <utility>

namespace camfx {

namespace {

bool check_int_range(int value, int lo, int hi, const char* err_msg, std::string& err) {
    if (value < lo || value > hi) {
        err = err_msg;
        return false;
    }
    return true;
}

bool check_float_range(float value, float lo, float hi, const char* err_msg, std::string& err) {
    if (!(value >= lo && value <= hi)) {
        err = err_msg;
        return false;
    }
    return true;
}

bool has_nul(std::string_view s) {
    return s.find('\0') != std::string_view::npos;
}

bool is_cli_name(std::string_view s) {
    return is_name_token(s) && s.front() != '-';
}

bool normalize_loopback_path(std::string& loopback) {
    constexpr std::string_view kDevPrefix = "/dev/";
    int idx = -1;
    if (parse_strict_int(loopback, idx)) {
        if (idx < 0) return false;
        loopback = "/dev/video" + std::to_string(idx);
        return true;
    }
    return !has_nul(loopback) && loopback.starts_with(kDevPrefix) && loopback.size() > kDevPrefix.size();
}

std::string normalize_device_for_compare(std::string_view dev) {
    int idx = -1;
    if (parse_strict_int(dev, idx) && idx >= 0) {
        return "/dev/video" + std::to_string(idx);
    }
    return std::string(dev);
}

class CliArgCursor {
public:
    CliArgCursor(int argc, const char* const* argv, std::string& err)
        : argc_(argc), argv_(argv), err_(err) {}

    [[nodiscard]] bool has_next() const noexcept { return index_ < argc_; }

    [[nodiscard]] bool next_flag(std::string& flag) {
        if (argv_[index_] == nullptr) {
            err_ = "Invalid CLI argument (null entry)";
            return false;
        }
        flag = argv_[index_++];
        return true;
    }

    [[nodiscard]] bool need_val(const std::string& flag, std::string& out) {
        if (index_ >= argc_ || argv_[index_] == nullptr) {
            err_ = "Missing value for " + flag;
            return false;
        }
        out = argv_[index_++];
        return true;
    }

    [[nodiscard]] bool need_non_empty_val(const std::string& flag, std::string& out) {
        std::string val;
        if (!need_val(flag, val)) return false;
        if (val.empty()) {
            err_ = "Empty value for " + flag;
            return false;
        }
        out = std::move(val);
        return true;
    }

    [[nodiscard]] bool need_non_blank_val(const std::string& flag, std::string& out) {
        std::string val;
        if (!need_val(flag, val)) return false;
        if (trim(val).empty()) {
            err_ = "Empty value for " + flag;
            return false;
        }
        out = std::move(val);
        return true;
    }

    [[nodiscard]] bool parse_int(const std::string& flag, int& target) {
        std::string val;
        if (!need_val(flag, val)) return false;
        if (!parse_strict_int(val, target)) {
            err_ = "Invalid integer value for " + flag + ": '" + val + "'";
            return false;
        }
        return true;
    }

    [[nodiscard]] bool parse_float(const std::string& flag, float& target) {
        std::string val;
        if (!need_val(flag, val)) return false;
        if (!parse_strict_float(val, target)) {
            err_ = "Invalid numeric value for " + flag + ": '" + val + "'";
            return false;
        }
        return true;
    }

private:
    int argc_ = 0;
    const char* const* argv_ = nullptr;
    int index_ = 1;
    std::string& err_;
};

} // namespace

const char* app_version() {
#ifdef CAMFX_VERSION
    return CAMFX_VERSION;
#else
    return "0.1.0";
#endif
}

void print_cli_help(const char* argv0) {
    const char* prog = (argv0 != nullptr && argv0[0] != '\0') ? argv0 : kAppName;
    std::cout
        << kAppName << " " << app_version()
        << " - real-time Vulkan GPU compute camera effects for OBS (" << all_effects().size() << " effects)\n"
        << "\n"
        << "Usage:\n"
        << "  " << prog << " [options]\n"
        << "  " << prog << " --image <in.jpg> [--out <out.jpg>] --effect <name> [options]\n"
        << "  " << prog << " --test-source <in.jpg> [options]\n"
        << "\n"
        << "Quick start (OBS):\n"
        << "  1. Run:  " << prog << " --effect halftone\n"
        << "  2. OBS -> Sources -> + -> Browser, URL:\n"
        << "       http://127.0.0.1:" << kDefaultPort << "/camera?effect=halftone\n"
        << "       (or http://127.0.0.1:" << kDefaultPort << "/camera/halftone)\n"
        << "     or open  http://127.0.0.1:" << kDefaultPort << "/help  for the interactive studio & gallery.\n"
        << "\n"
        << "Camera & Input:\n"
        << "  -l, --list-devices            List V4L2 video capture devices and exit\n"
        << "  -d, --device <sel>            Camera by index, /dev/videoN path, or name substring\n"
        << "      --width <px>              Capture width, 64..8192 (default: 1280)\n"
        << "      --height <px>             Capture height, 64..8192 (default: 720)\n"
        << "      --fps <n>                 Capture frame rate, 1..1000 (default: 30)\n"
        << "      --mirror                  Flip the output horizontally (selfie view)\n"
        << "      --test-source <file.jpg>  Feed a still JPEG into the live pipeline instead of a webcam\n"
        << "\n"
        << "Effects:\n"
        << "      --list-effects            List all " << all_effects().size() << " GPU effects with parameters & palettes and exit\n"
        << "  -e, --effect <name>           Effect ID (default: " << default_effect().id << ")\n"
        << "      --strength <0..1>         Blend between original and effect (default: 1.0)\n"
        << "      --param1 <0..1>           Primary effect control (default: effect-specific)\n"
        << "      --param2 <0..1>           Secondary effect control (default: effect-specific)\n"
        << "      --param3 <0..1>           Tertiary effect control (default: effect-specific)\n"
        << "      --palette <0..7>          Color/material palette index (default: effect-specific)\n"
        << "      --no-fx                   Start in passthrough mode (toggle live with 'o')\n"
        << "\n"
        << "Blink & Wink Triggers (Eye Tracking):\n"
        << "      --blink                   Enable real-time eye tracking blink & wink triggers\n"
        << "      --blink-mode <mode>       off | subliminal | swap | palette | glitch (default: subliminal)\n"
        << "      --wink-left <action>      off | ripple | toggle_fx (default: ripple)\n"
        << "      --wink-right <action>     off | palette | reset (default: palette)\n"
        << "\n"
        << "Output & Server:\n"
        << "      --host <ip>               HTTP bind IPv4 address (default: 127.0.0.1)\n"
        << "  -p, --port <port>             HTTP port, 1..65535 (default: " << kDefaultPort << ")\n"
        << "      --jpeg-quality <n>        MJPEG / snapshot / --out quality, 1..100 (default: 88)\n"
        << "      --loopback <dev>          Also write YUYV frames to a v4l2loopback device (/dev/videoN or N)\n"
        << "      --no-server               Do not start the HTTP server (requires --loopback)\n"
        << "\n"
        << "One-shot Image Mode:\n"
        << "      --image <file.jpg>        Process one JPEG and exit\n"
        << "      --out <file.jpg>          Output path for --image (default: " << kDefaultOutPath << ")\n"
        << "\n"
        << "Compute & Runtime:\n"
        << "      --cpu                     Force multi-threaded CPU fallback (no Vulkan)\n"
        << "      --gpu <index>             Select Vulkan device index, 0..63 (default: -1 auto)\n"
        << "      --threads <n>             CPU worker threads, 1..64 (default: min(4, cores))\n"
        << "      --max-frames <n>          Stop after n processed frames; 0 = unlimited (default: 0)\n"
        << "  -q, --quiet                   Suppress status output\n"
        << "  -v, --verbose                 Extra diagnostics (GPU info, timings)\n"
        << "  -V, --version                 Show version and exit\n"
        << "  -h, --help                    Show this help and exit\n"
        << "\n"
        << "Available effects (" << all_effects().size() << "):\n"
        << "  " << effect_ids_csv() << "\n";
}

bool validate_app_config(AppConfig& cfg, std::string& err) {
    in_addr host_addr{};
    if (has_nul(cfg.host) || ::inet_pton(AF_INET, cfg.host.c_str(), &host_addr) != 1) {
        err = "Invalid --host (expected IPv4 address, e.g. 127.0.0.1): '" + cfg.host + "'";
        return false;
    }
    if (!check_int_range(cfg.port, 1, 65535, "Invalid --port (expected 1..65535)", err)) return false;
    if (!check_int_range(cfg.threads, 1, 64, "Invalid --threads (expected 1..64)", err)) return false;
    if (!check_int_range(cfg.gpu, -1, 63, "Invalid --gpu (expected 0..63, or -1 for auto)", err)) return false;
    if (cfg.use_cpu && cfg.gpu != -1) {
        err = "Conflicting options: --cpu and --gpu cannot be combined";
        return false;
    }
    if (cfg.max_frames < 0) {
        err = "Invalid --max-frames (must be >= 0)";
        return false;
    }
    if (cfg.quiet && cfg.verbose) {
        err = "Conflicting options: --quiet and --verbose cannot be combined";
        return false;
    }
    if (cfg.width < 64 || cfg.width > 8192 || cfg.height < 64 || cfg.height > 8192) {
        err = "Invalid capture dimensions (--width and --height must be in 64..8192)";
        return false;
    }
    if (!check_int_range(cfg.fps, 1, 1000, "Invalid --fps (expected 1..1000)", err)) return false;
    if (!check_int_range(cfg.jpeg_quality, 1, 100, "Invalid --jpeg-quality (expected 1..100)", err)) return false;

    if (!cfg.effect.empty() && !is_cli_name(cfg.effect)) {
        err = "Invalid --effect name: '" + cfg.effect + "'";
        return false;
    }
    if (!check_float_range(cfg.strength, 0.0f, 1.0f, "Invalid --strength (expected 0..1)", err)) return false;
    if (cfg.param1 && !check_float_range(*cfg.param1, 0.0f, 1.0f, "Invalid --param1 (expected 0..1)", err)) return false;
    if (cfg.param2 && !check_float_range(*cfg.param2, 0.0f, 1.0f, "Invalid --param2 (expected 0..1)", err)) return false;
    if (cfg.param3 && !check_float_range(*cfg.param3, 0.0f, 1.0f, "Invalid --param3 (expected 0..1)", err)) return false;
    if (cfg.palette && !check_int_range(*cfg.palette, 0, 7, "Invalid --palette (expected 0..7)", err)) return false;

    BlinkMode bm{};
    if (!parse_blink_mode(cfg.blink_mode, bm)) {
        err = "Invalid --blink-mode (expected off|subliminal|swap|palette|glitch): '" + cfg.blink_mode + "'";
        return false;
    }
    WinkLeftAction wl{};
    if (!parse_wink_left(cfg.wink_left, wl)) {
        err = "Invalid --wink-left (expected off|ripple|toggle_fx): '" + cfg.wink_left + "'";
        return false;
    }
    WinkRightAction wr{};
    if (!parse_wink_right(cfg.wink_right, wr)) {
        err = "Invalid --wink-right (expected off|palette|reset): '" + cfg.wink_right + "'";
        return false;
    }

    if (cfg.out_path.empty() || has_nul(cfg.out_path)) {
        err = "Invalid --out path";
        return false;
    }
    if (has_nul(cfg.image_path) || has_nul(cfg.device) || has_nul(cfg.test_source)) {
        err = "Invalid path argument (embedded NUL byte)";
        return false;
    }
    if (!cfg.image_path.empty() && !cfg.test_source.empty()) {
        err = "Conflicting options: --image and --test-source cannot be combined";
        return false;
    }
    if (!cfg.test_source.empty() && !cfg.device.empty()) {
        err = "Conflicting options: --test-source and --device cannot be combined";
        return false;
    }
    if (!cfg.loopback.empty()) {
        if (!normalize_loopback_path(cfg.loopback)) {
            err = "Invalid --loopback (expected /dev/videoN or a device number): '" + cfg.loopback + "'";
            return false;
        }
        if (cfg.loopback == normalize_device_for_compare(cfg.device)) {
            err = "--device and --loopback must not be the same device (" + cfg.loopback + ")";
            return false;
        }
    }
    if (!cfg.serve && cfg.loopback.empty() && cfg.image_path.empty()) {
        err = "--no-server requires --loopback <device>";
        return false;
    }
    return true;
}

bool parse_cli_args(int argc, const char* const* argv, AppConfig& cfg, std::string& err) {
    if (argc > 1 && argv == nullptr) {
        err = "Invalid CLI arguments (null argv)";
        return false;
    }
    constexpr int kDefaultMaxThreads = 4;
    cfg.threads = std::min(kDefaultMaxThreads, static_cast<int>(std::max(1u, std::thread::hardware_concurrency())));

    CliArgCursor cursor(argc, argv, err);
    bool has_out = false;
    bool explicit_blink_toggle = false;

    while (cursor.has_next()) {
        std::string flag;
        if (!cursor.next_flag(flag)) return false;

        if (flag == "-h" || flag == "--help") {
            cfg.show_help = true;
            return true;
        }
        if (flag == "-V" || flag == "--version") {
            cfg.show_version = true;
            return true;
        }
        if (flag == "-l" || flag == "--list-devices") {
            cfg.list_devices = true;
        } else if (flag == "--list-effects") {
            cfg.list_effects = true;
        } else if (flag == "--fx") {
            cfg.fx_enabled = true;
        } else if (flag == "--no-fx") {
            cfg.fx_enabled = false;
        } else if (flag == "--mirror") {
            cfg.mirror = true;
        } else if (flag == "--no-mirror") {
            cfg.mirror = false;
        } else if (flag == "--blink") {
            cfg.blink_enabled = true;
            explicit_blink_toggle = true;
        } else if (flag == "--no-blink") {
            cfg.blink_enabled = false;
            explicit_blink_toggle = true;
        } else if (flag == "--blink-mode") {
            if (!cursor.need_non_empty_val(flag, cfg.blink_mode)) return false;
            if (!explicit_blink_toggle && cfg.blink_mode != "off") cfg.blink_enabled = true;
        } else if (flag == "--wink-left") {
            if (!cursor.need_non_empty_val(flag, cfg.wink_left)) return false;
            if (!explicit_blink_toggle && cfg.wink_left != "off") cfg.blink_enabled = true;
        } else if (flag == "--wink-right") {
            if (!cursor.need_non_empty_val(flag, cfg.wink_right)) return false;
            if (!explicit_blink_toggle && cfg.wink_right != "off") cfg.blink_enabled = true;
        } else if (flag == "--no-server") {
            cfg.serve = false;
        } else if (flag == "--cpu") {
            cfg.use_cpu = true;
        } else if (flag == "-q" || flag == "--quiet") {
            cfg.quiet = true;
        } else if (flag == "-v" || flag == "--verbose") {
            cfg.verbose = true;
        } else if (flag == "-d" || flag == "--device") {
            if (!cursor.need_non_blank_val(flag, cfg.device)) return false;
        } else if (flag == "--width") {
            if (!cursor.parse_int(flag, cfg.width)) return false;
        } else if (flag == "--height") {
            if (!cursor.parse_int(flag, cfg.height)) return false;
        } else if (flag == "--fps") {
            if (!cursor.parse_int(flag, cfg.fps)) return false;
        } else if (flag == "--image") {
            if (!cursor.need_non_empty_val(flag, cfg.image_path)) return false;
        } else if (flag == "--test-source") {
            if (!cursor.need_non_empty_val(flag, cfg.test_source)) return false;
        } else if (flag == "--out") {
            if (!cursor.need_non_empty_val(flag, cfg.out_path)) return false;
            has_out = true;
        } else if (flag == "-e" || flag == "--effect") {
            if (!cursor.need_non_empty_val(flag, cfg.effect)) return false;
        } else if (flag == "--strength") {
            if (!cursor.parse_float(flag, cfg.strength)) return false;
        } else if (flag == "--param1") {
            float v = 0.0f;
            if (!cursor.parse_float(flag, v)) return false;
            cfg.param1 = v;
        } else if (flag == "--param2") {
            float v = 0.0f;
            if (!cursor.parse_float(flag, v)) return false;
            cfg.param2 = v;
        } else if (flag == "--param3") {
            float v = 0.0f;
            if (!cursor.parse_float(flag, v)) return false;
            cfg.param3 = v;
        } else if (flag == "--palette") {
            int p = 0;
            if (!cursor.parse_int(flag, p)) return false;
            cfg.palette = p;
        } else if (flag == "--jpeg-quality") {
            if (!cursor.parse_int(flag, cfg.jpeg_quality)) return false;
        } else if (flag == "--host") {
            if (!cursor.need_val(flag, cfg.host)) return false;
        } else if (flag == "-p" || flag == "--port") {
            if (!cursor.parse_int(flag, cfg.port)) return false;
        } else if (flag == "--loopback") {
            if (!cursor.need_non_empty_val(flag, cfg.loopback)) return false;
        } else if (flag == "--gpu") {
            if (!cursor.parse_int(flag, cfg.gpu)) return false;
        } else if (flag == "--threads") {
            if (!cursor.parse_int(flag, cfg.threads)) return false;
        } else if (flag == "--max-frames") {
            if (!cursor.parse_int(flag, cfg.max_frames)) return false;
        } else {
            err = "Unknown option: " + flag + " (use --help)";
            return false;
        }
    }

    if (cfg.list_devices || cfg.list_effects) {
        return true;
    }
    if (has_out && cfg.image_path.empty()) {
        err = "--out is only valid together with --image";
        return false;
    }
    return validate_app_config(cfg, err);
}

} // namespace camfx
