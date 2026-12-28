#include "app_config.hpp"
#include "core/format_utils.hpp"

#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <string>
#include <vector>

namespace {

int g_failures = 0;

void check(bool cond, const char* expr, int line) {
    if (!cond) {
        std::cerr << "FAIL [app_config_test.cpp:" << line << "]: " << expr << "\n";
        ++g_failures;
    }
}

#define CHECK(expr) check((expr), #expr, __LINE__)

bool parse_vec(const std::vector<const char*>& args, camfx::AppConfig& cfg, std::string& err) {
    cfg = camfx::AppConfig{};
    err.clear();
    return camfx::parse_cli_args(static_cast<int>(args.size()), args.data(), cfg, err);
}

void test_defaults() {
    camfx::AppConfig cfg;
    std::string err;
    CHECK(parse_vec({"obs-cam-fx"}, cfg, err));
    CHECK(err.empty());
    CHECK(!cfg.show_help);
    CHECK(!cfg.show_version);
    CHECK(!cfg.list_devices);
    CHECK(!cfg.list_effects);
    CHECK(cfg.device.empty());
    CHECK(cfg.width == 1280);
    CHECK(cfg.height == 720);
    CHECK(cfg.fps == 30);
    CHECK(cfg.image_path.empty());
    CHECK(cfg.out_path == camfx::kDefaultOutPath);
    CHECK(cfg.test_source.empty());
    CHECK(cfg.effect.empty());
    CHECK(std::fabs(cfg.strength - 1.0f) < 1e-6f);
    CHECK(!cfg.param1.has_value());
    CHECK(!cfg.param2.has_value());
    CHECK(!cfg.param3.has_value());
    CHECK(!cfg.palette.has_value());
    CHECK(cfg.fx_enabled);
    CHECK(!cfg.mirror);
    CHECK(cfg.jpeg_quality == 88);
    CHECK(cfg.host == "127.0.0.1");
    CHECK(cfg.port == camfx::kDefaultPort);
    CHECK(cfg.serve);
    CHECK(cfg.loopback.empty());
    CHECK(!cfg.use_cpu);
    CHECK(cfg.gpu == -1);
    CHECK(cfg.threads >= 1 && cfg.threads <= 4);
    CHECK(cfg.max_frames == 0);
    CHECK(!cfg.quiet);
    CHECK(!cfg.verbose);
    CHECK(camfx::app_version() != nullptr && std::string(camfx::app_version()).size() > 0);
}

void test_immediate_actions() {
    camfx::AppConfig cfg;
    std::string err;

    CHECK(parse_vec({"obs-cam-fx", "-h"}, cfg, err));
    CHECK(cfg.show_help);

    CHECK(parse_vec({"obs-cam-fx", "--help", "--unknown-after-help"}, cfg, err));
    CHECK(cfg.show_help);

    CHECK(parse_vec({"obs-cam-fx", "-V"}, cfg, err));
    CHECK(cfg.show_version);

    CHECK(parse_vec({"obs-cam-fx", "--version"}, cfg, err));
    CHECK(cfg.show_version);

    CHECK(parse_vec({"obs-cam-fx", "-l"}, cfg, err));
    CHECK(cfg.list_devices);

    CHECK(parse_vec({"obs-cam-fx", "--list-devices"}, cfg, err));
    CHECK(cfg.list_devices);

    CHECK(parse_vec({"obs-cam-fx", "--list-effects"}, cfg, err));
    CHECK(cfg.list_effects);
}

void test_valid_full_options() {
    camfx::AppConfig cfg;
    std::string err;

    CHECK(parse_vec({
        "obs-cam-fx",
        "-d", "/dev/video0",
        "--width", "1920",
        "--height", "1080",
        "--fps", "60",
        "--effect", "halftone",
        "--strength", "0.75",
        "--param1", "0.25",
        "--param2", "0.5",
        "--param3", "0.9",
        "--palette", "3",
        "--no-fx",
        "--fx",
        "--mirror",
        "--jpeg-quality", "95",
        "--host", "0.0.0.0",
        "-p", "9090",
        "--loopback", "10",
        "--no-server",
        "--gpu", "0",
        "--threads", "8",
        "--max-frames", "120",
        "-v",
    }, cfg, err));
    CHECK(err.empty());
    CHECK(cfg.device == "/dev/video0");
    CHECK(cfg.width == 1920);
    CHECK(cfg.height == 1080);
    CHECK(cfg.fps == 60);
    CHECK(cfg.effect == "halftone");
    CHECK(std::fabs(cfg.strength - 0.75f) < 1e-5f);
    CHECK(cfg.param1.has_value() && std::fabs(*cfg.param1 - 0.25f) < 1e-5f);
    CHECK(cfg.param2.has_value() && std::fabs(*cfg.param2 - 0.5f) < 1e-5f);
    CHECK(cfg.param3.has_value() && std::fabs(*cfg.param3 - 0.9f) < 1e-5f);
    CHECK(cfg.palette.has_value() && *cfg.palette == 3);
    CHECK(cfg.fx_enabled);
    CHECK(cfg.mirror);
    CHECK(cfg.jpeg_quality == 95);
    CHECK(cfg.host == "0.0.0.0");
    CHECK(cfg.port == 9090);
    CHECK(cfg.loopback == "/dev/video10");
    CHECK(!cfg.serve);
    CHECK(cfg.gpu == 0);
    CHECK(cfg.threads == 8);
    CHECK(cfg.max_frames == 120);
    CHECK(cfg.verbose);

    // Image mode with --out and --cpu and --no-server and --no-mirror and -q
    CHECK(parse_vec({
        "obs-cam-fx",
        "--image", "in.jpg",
        "--out", "out.jpg",
        "--cpu",
        "--no-server",
        "--mirror",
        "--no-mirror",
        "--no-fx",
        "-q",
    }, cfg, err));
    CHECK(cfg.image_path == "in.jpg");
    CHECK(cfg.out_path == "out.jpg");
    CHECK(cfg.use_cpu);
    CHECK(!cfg.serve);
    CHECK(!cfg.mirror);
    CHECK(!cfg.fx_enabled);
    CHECK(cfg.quiet);

    // Test source mode
    CHECK(parse_vec({
        "obs-cam-fx",
        "--test-source", "sample.jpg",
        "--max-frames", "30",
        "--port", "8888",
        "--loopback", "/dev/video4",
    }, cfg, err));
    CHECK(cfg.test_source == "sample.jpg");
    CHECK(cfg.max_frames == 30);
    CHECK(cfg.port == 8888);
    CHECK(cfg.loopback == "/dev/video4");
}

void test_validation_and_edge_cases() {
    camfx::AppConfig cfg;
    std::string err;

    // Unknown option
    CHECK(!parse_vec({"obs-cam-fx", "--bogus-flag"}, cfg, err));
    CHECK(!err.empty());

    // Missing values
    CHECK(!parse_vec({"obs-cam-fx", "--effect"}, cfg, err));
    CHECK(!parse_vec({"obs-cam-fx", "--port"}, cfg, err));
    CHECK(!parse_vec({"obs-cam-fx", "--strength"}, cfg, err));
    CHECK(!parse_vec({"obs-cam-fx", "--image"}, cfg, err));
    CHECK(!parse_vec({"obs-cam-fx", "--device", "   "}, cfg, err));
    CHECK(!parse_vec({"obs-cam-fx", "--effect", ""}, cfg, err));
    CHECK(!parse_vec({"obs-cam-fx", "--image", ""}, cfg, err));

    // Invalid numbers
    CHECK(!parse_vec({"obs-cam-fx", "--port", "abc"}, cfg, err));
    CHECK(!parse_vec({"obs-cam-fx", "--port", "0"}, cfg, err));
    CHECK(!parse_vec({"obs-cam-fx", "--port", "65536"}, cfg, err));
    CHECK(!parse_vec({"obs-cam-fx", "--width", "63"}, cfg, err));
    CHECK(!parse_vec({"obs-cam-fx", "--width", "8193"}, cfg, err));
    CHECK(!parse_vec({"obs-cam-fx", "--height", "16"}, cfg, err));
    CHECK(!parse_vec({"obs-cam-fx", "--fps", "0"}, cfg, err));
    CHECK(!parse_vec({"obs-cam-fx", "--fps", "1001"}, cfg, err));
    CHECK(!parse_vec({"obs-cam-fx", "--jpeg-quality", "0"}, cfg, err));
    CHECK(!parse_vec({"obs-cam-fx", "--jpeg-quality", "101"}, cfg, err));
    CHECK(!parse_vec({"obs-cam-fx", "--strength", "-0.01"}, cfg, err));
    CHECK(!parse_vec({"obs-cam-fx", "--strength", "1.01"}, cfg, err));
    CHECK(!parse_vec({"obs-cam-fx", "--strength", "nan"}, cfg, err));
    CHECK(!parse_vec({"obs-cam-fx", "--param1", "-0.1"}, cfg, err));
    CHECK(!parse_vec({"obs-cam-fx", "--param2", "1.5"}, cfg, err));
    CHECK(!parse_vec({"obs-cam-fx", "--param3", "abc"}, cfg, err));
    CHECK(!parse_vec({"obs-cam-fx", "--palette", "-1"}, cfg, err));
    CHECK(!parse_vec({"obs-cam-fx", "--palette", "8"}, cfg, err));
    CHECK(!parse_vec({"obs-cam-fx", "--threads", "0"}, cfg, err));
    CHECK(!parse_vec({"obs-cam-fx", "--threads", "65"}, cfg, err));
    CHECK(!parse_vec({"obs-cam-fx", "--gpu", "-2"}, cfg, err));
    CHECK(!parse_vec({"obs-cam-fx", "--gpu", "64"}, cfg, err));
    CHECK(!parse_vec({"obs-cam-fx", "--max-frames", "-1"}, cfg, err));

    // Invalid host & effect token
    CHECK(!parse_vec({"obs-cam-fx", "--host", "localhost"}, cfg, err));
    CHECK(!parse_vec({"obs-cam-fx", "--host", "999.0.0.1"}, cfg, err));
    CHECK(!parse_vec({"obs-cam-fx", "--effect", "-bad"}, cfg, err));
    CHECK(!parse_vec({"obs-cam-fx", "--effect", "bad name!"}, cfg, err));

    // Conflicting options
    CHECK(!parse_vec({"obs-cam-fx", "--cpu", "--gpu", "0"}, cfg, err));
    CHECK(!parse_vec({"obs-cam-fx", "--quiet", "--verbose"}, cfg, err));
    CHECK(!parse_vec({"obs-cam-fx", "--image", "a.jpg", "--test-source", "b.jpg"}, cfg, err));
    CHECK(!parse_vec({"obs-cam-fx", "--test-source", "a.jpg", "--device", "0"}, cfg, err));
    CHECK(!parse_vec({"obs-cam-fx", "--out", "out.jpg"}, cfg, err));
    CHECK(!parse_vec({"obs-cam-fx", "--no-server"}, cfg, err));
    CHECK(!parse_vec({"obs-cam-fx", "--device", "/dev/video2", "--loopback", "2"}, cfg, err));
    CHECK(!parse_vec({"obs-cam-fx", "--device", "2", "--loopback", "2"}, cfg, err));
    CHECK(!parse_vec({"obs-cam-fx", "--device", "2", "--loopback", "/dev/video2"}, cfg, err));
    CHECK(!parse_vec({"obs-cam-fx", "--loopback", "-1"}, cfg, err));
    CHECK(!parse_vec({"obs-cam-fx", "--loopback", "video2"}, cfg, err));

    // Blink & wink CLI flags (auto-enable, explicit --no-blink, invalid values)
    CHECK(parse_vec({"obs-cam-fx", "--blink"}, cfg, err));
    CHECK(cfg.blink_enabled);

    CHECK(parse_vec({"obs-cam-fx", "--blink-mode", "swap"}, cfg, err));
    CHECK(cfg.blink_enabled && cfg.blink_mode == "swap");

    CHECK(parse_vec({"obs-cam-fx", "--wink-left", "toggle_fx"}, cfg, err));
    CHECK(cfg.blink_enabled && cfg.wink_left == "toggle_fx");

    CHECK(parse_vec({"obs-cam-fx", "--wink-right", "reset"}, cfg, err));
    CHECK(cfg.blink_enabled && cfg.wink_right == "reset");

    CHECK(parse_vec({"obs-cam-fx", "--no-blink", "--blink-mode", "swap"}, cfg, err));
    CHECK(!cfg.blink_enabled && cfg.blink_mode == "swap");

    CHECK(parse_vec({"obs-cam-fx", "--blink-mode", "off"}, cfg, err));
    CHECK(!cfg.blink_enabled && cfg.blink_mode == "off");

    CHECK(!parse_vec({"obs-cam-fx", "--blink-mode", "bogus"}, cfg, err));
    CHECK(!parse_vec({"obs-cam-fx", "--wink-left", "bogus"}, cfg, err));
    CHECK(!parse_vec({"obs-cam-fx", "--wink-right", "bogus"}, cfg, err));

    // parse_strict_int64 helper sanity
    int64_t v64 = 0;
    CHECK(camfx::parse_strict_int64("123456789012", v64) && v64 == 123456789012LL);
    CHECK(camfx::parse_strict_int64("-42", v64) && v64 == -42LL);
    CHECK(!camfx::parse_strict_int64("12abc", v64));
    CHECK(!camfx::parse_strict_int64("", v64));

    // Null argv safety
    CHECK(!camfx::parse_cli_args(2, nullptr, cfg, err));
    const char* bad_argv[2] = {"obs-cam-fx", nullptr};
    CHECK(!camfx::parse_cli_args(2, bad_argv, cfg, err));

    // Direct validate_app_config NaN / embedded NUL checks
    cfg = camfx::AppConfig{};
    cfg.strength = std::numeric_limits<float>::quiet_NaN();
    CHECK(!camfx::validate_app_config(cfg, err));

    cfg = camfx::AppConfig{};
    cfg.out_path = std::string("bad\0out.jpg", 11);
    CHECK(!camfx::validate_app_config(cfg, err));

    cfg = camfx::AppConfig{};
    cfg.host = std::string("127.0.0.1\0extra", 15);
    CHECK(!camfx::validate_app_config(cfg, err));
}

} // namespace

int main() {
    test_defaults();
    test_immediate_actions();
    test_valid_full_options();
    test_validation_and_edge_cases();

    if (g_failures > 0) {
        std::cerr << "app_config_test: " << g_failures << " failure(s)\n";
        return 1;
    }
    std::cout << "app_config_test: ALL PASSED\n";
    return 0;
}
