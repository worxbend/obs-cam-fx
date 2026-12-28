// obs-cam-fx: real-time Vulkan GPU compute camera effects for OBS (16 effects)
// -> MJPEG/SSE/HTTP studio server + optional v4l2loopback virtual camera.

#include "app_config.hpp"
#include "capture/capture_health.hpp"
#include "capture/jpeg_file.hpp"
#include "capture/v4l2_camera.hpp"
#include "capture/v4l2_output.hpp"
#include "cli_runtime.hpp"
#include "core/format_utils.hpp"
#include "effects/effect_registry.hpp"
#include "features/blink_trigger.hpp"
#include "gpu/embedded_shaders.hpp"
#include "gpu/vulkan_engine.hpp"
#include "pipeline/frame_processor.hpp"
#include "pipeline/live_pipeline.hpp"
#include "pipeline/signal_mask.hpp"
#include "server/stream_server.hpp"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cinttypes>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <iostream>
#include <memory>
#include <poll.h>
#include <random>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <unistd.h>
#include <vector>

namespace {

static_assert(std::atomic<bool>::is_always_lock_free,
              "std::atomic<bool> must be lock-free for signal handling");
std::atomic<bool> g_stop{false};

void signal_handler(int) {
    g_stop.store(true, std::memory_order_relaxed);
}

bool stop_requested() {
    return g_stop.load(std::memory_order_relaxed);
}

void install_signal_handlers() {
    struct sigaction sa {};
    sa.sa_handler = signal_handler;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0;
    ::sigaction(SIGINT, &sa, nullptr);
    ::sigaction(SIGTERM, &sa, nullptr);

    struct sigaction ign {};
    ign.sa_handler = SIG_IGN;
    sigemptyset(&ign.sa_mask);
    ::sigaction(SIGPIPE, &ign, nullptr);
}

void report_error(std::string_view message) {
    std::cerr << "Error: " << message << "\n";
}

using Clock = std::chrono::steady_clock;

void sleep_interruptible_ms(int64_t ms) {
    const int64_t end = camfx::steady_now_ms() + ms;
    while (!stop_requested() && camfx::steady_now_ms() < end) {
        const int64_t rem = std::min<int64_t>(25, end - camfx::steady_now_ms());
        if (rem > 0) {
            std::this_thread::sleep_for(std::chrono::milliseconds(rem));
        }
    }
}

void print_version() {
    std::cout << camfx::kAppName << " " << camfx::app_version()
              << " (" << camfx::all_effects().size() << " effects, "
              << camfx::embedded_shader_count() << " embedded SPIR-V shaders)\n";
}

void print_effects() {
    std::cout << "Available GPU effects (--effect <id>, /camera/<id>, POST /api/control?effect=<id>):\n";
    std::string_view last_cat;
    for (const camfx::EffectInfo& e : camfx::all_effects()) {
        if (e.category != last_cat) {
            last_cat = e.category;
            std::cout << "\n[" << last_cat << "]\n";
        }
        std::printf("  %-19s %s%s\n",
                    std::string(e.id).c_str(),
                    std::string(e.display_name).c_str(),
                    e.id == camfx::default_effect().id ? " (default)" : "");
        std::printf("  %-19s %s\n", "", std::string(e.description).c_str());
        std::printf("  %-19s param1: %s (%.2f) | param2: %s (%.2f) | param3: %s (%.2f)\n",
                    "",
                    std::string(e.param1.label).c_str(), e.param1.default_value,
                    std::string(e.param2.label).c_str(), e.param2.default_value,
                    std::string(e.param3.label).c_str(), e.param3.default_value);
        std::printf("  %-19s palettes: 0=%s, 1=%s, 2=%s, 3=%s (default: %d)\n",
                    "",
                    std::string(e.palettes[0]).c_str(),
                    std::string(e.palettes[1]).c_str(),
                    std::string(e.palettes[2]).c_str(),
                    std::string(e.palettes[3]).c_str(),
                    e.default_palette);
    }
    std::cout << std::flush;
}

camfx::InputWaitStatus wait_for_stdin_ready() {
    constexpr int kPollSliceMs = 100;
    while (!stop_requested()) {
        pollfd pfd{};
        pfd.fd = STDIN_FILENO;
        pfd.events = POLLIN;
        const int pr = ::poll(&pfd, 1, kPollSliceMs);
        if (pr > 0) {
            if ((pfd.revents & POLLNVAL) != 0 ||
                ((pfd.revents & POLLERR) != 0 && (pfd.revents & POLLIN) == 0)) {
                return camfx::InputWaitStatus::Error;
            }
            return camfx::InputWaitStatus::Ready;
        }
        if (pr < 0) {
            if (errno == EINTR) continue;
            return camfx::InputWaitStatus::Error;
        }
    }
    return camfx::InputWaitStatus::Interrupted;
}

bool select_live_device(const camfx::AppConfig& cfg, std::string& chosen_path, std::string& err) {
    camfx::DeviceSelectIO io{
        []() { return camfx::list_video_devices(); },
        []() { return ::isatty(STDIN_FILENO) != 0; },
        []() { return wait_for_stdin_ready(); },
        []() { return stop_requested(); },
        &std::cin,
        &std::cout,
        cfg.loopback,
    };
    return camfx::select_device(cfg.device, io, chosen_path, err);
}

camfx::RenderSettings make_render_settings(const camfx::AppConfig& cfg, const camfx::EffectInfo& effect) {
    camfx::RenderSettings s;
    s.effect = &effect;
    s.fx_enabled = cfg.fx_enabled;
    s.strength = cfg.strength;
    s.param1 = cfg.param1.value_or(effect.param1.default_value);
    s.param2 = cfg.param2.value_or(effect.param2.default_value);
    s.param3 = cfg.param3.value_or(effect.param3.default_value);
    s.palette = std::clamp(cfg.palette.value_or(effect.default_palette), 0, effect.max_palette);
    s.mirror = cfg.mirror;
    s.reset_state = true;
    s.blink.enabled = cfg.blink_enabled;
    (void)camfx::parse_blink_mode(cfg.blink_mode, s.blink.blink_mode);
    (void)camfx::parse_wink_left(cfg.wink_left, s.blink.wink_left);
    (void)camfx::parse_wink_right(cfg.wink_right, s.blink.wink_right);
    return s;
}

std::string make_instance_id() {
    std::random_device rd;
    const uint64_t value = (static_cast<uint64_t>(rd()) << 32) ^ static_cast<uint64_t>(rd());
    char buf[17];
    std::snprintf(buf, sizeof(buf), "%016" PRIx64, value);
    return buf;
}

// Horizontally shifts `src` by `dx` pixels (clamped at borders) for motion_echo one-shot warmup.
void shift_frame_x(const camfx::FrameRGB& src, int dx, camfx::FrameRGB& dst) {
    dst.width = src.width;
    dst.height = src.height;
    dst.data.resize(src.data.size());
    for (int y = 0; y < src.height; ++y) {
        const uint8_t* row_s = src.data.data() + static_cast<size_t>(y) * src.width * 3;
        uint8_t* row_d = dst.data.data() + static_cast<size_t>(y) * src.width * 3;
        for (int x = 0; x < src.width; ++x) {
            const int sx = std::clamp(x - dx, 0, src.width - 1);
            row_d[x * 3 + 0] = row_s[sx * 3 + 0];
            row_d[x * 3 + 1] = row_s[sx * 3 + 1];
            row_d[x * 3 + 2] = row_s[sx * 3 + 2];
        }
    }
}

int run_image_mode(const camfx::AppConfig& cfg, const camfx::EffectInfo& effect) {
    std::string err;
    camfx::FrameRGB frame;
    if (!camfx::load_jpeg_file(cfg.image_path, frame, err)) {
        report_error(err);
        return 1;
    }

    camfx::ProcessorOptions popt{cfg.use_cpu, cfg.gpu, cfg.threads};
    camfx::FrameProcessor processor(popt);
    if (!processor.init(err)) {
        report_error(err);
        return 1;
    }
    if (const std::string warn = processor.take_runtime_warning(); !warn.empty() && !cfg.quiet) {
        std::cerr << "Warning: " << warn << "\n";
    }

    camfx::RenderSettings settings = make_render_settings(cfg, effect);
    camfx::FrameRGB out;
    camfx::FrameStats stats;

    // On GPU, run the full effect warm-up count so iterative/temporal effects
    // (glitch, motion_echo) render richly on a still JPEG.
    const int warmup = processor.uses_vulkan()
                           ? std::max(1, effect.one_shot_warmup_frames)
                           : std::min(std::max(1, effect.one_shot_warmup_frames), 4);
    const float dt = 1.0f / 30.0f;
    camfx::FrameRGB shifted;

    for (int i = 0; i < warmup; ++i) {
        settings.reset_state = (i == 0);
        const float t = effect.one_shot_time_sec + static_cast<float>(i) * dt;

        const camfx::FrameRGB* input_ptr = &frame;
        if (effect.id == "motion_echo" && warmup > 1) {
            const int dx = (warmup - 1 - i) * 6;
            shift_frame_x(frame, dx, shifted);
            input_ptr = &shifted;
        }
        processor.process(*input_ptr, t, dt, settings, out, stats);
    }

    if (const std::string warn = processor.take_runtime_warning(); !warn.empty() && !cfg.quiet) {
        std::cerr << "Warning: " << warn << "\n";
    }
    if (!camfx::save_jpeg_file(cfg.out_path, out, cfg.jpeg_quality, err)) {
        report_error(err);
        return 1;
    }
    if (!cfg.quiet) {
        std::cout << "Wrote " << cfg.out_path << " (" << out.width << "x" << out.height
                  << ", effect " << (cfg.fx_enabled ? effect.id : std::string_view("off"))
                  << ", " << processor.backend_label() << ", ";
        std::printf("%.2f ms", stats.fx_ms);
        if (warmup > 1) {
            std::cout << ", " << warmup << " warmup frames";
        }
        std::cout << ")\n" << std::flush;
    }
    return 0;
}

std::string build_info_json(const camfx::AppConfig& cfg,
                            const camfx::FrameProcessor& processor,
                            const std::string& source,
                            const std::string& instance,
                            int width, int height, int fps) {
    auto os = camfx::make_json_stream(2);
    os << "{\"ok\":true,\"name\":\"" << camfx::kAppName << "\",\"version\":";
    camfx::write_json_string(os, camfx::app_version());
    os << ",\"instance\":";
    camfx::write_json_string(os, instance);
    os << ",\"backend\":";
    camfx::write_json_string(os, processor.backend_label());
    os << ",\"source\":";
    camfx::write_json_string(os, source);
    os << ",\"width\":" << width << ",\"height\":" << height << ",\"fps\":" << fps
       << ",\"loopback\":";
    camfx::write_json_string(os, cfg.loopback);
    os << ",\"embedded_shaders\":" << camfx::embedded_shader_count()
       << ",\"effects\":[";
    const auto& fx_list = camfx::all_effects();
    for (size_t i = 0; i < fx_list.size(); ++i) {
        if (i > 0) os << ",";
        camfx::write_json_string(os, fx_list[i].id);
    }
    os << "],\"camera_urls\":{";
    for (size_t i = 0; i < fx_list.size(); ++i) {
        if (i > 0) os << ",";
        camfx::write_json_string(os, fx_list[i].id);
        os << ":";
        camfx::write_json_string(os, "/camera/" + std::string(fx_list[i].id));
    }
    os << "},\"effect_info\":" << camfx::effects_json_array() << "}";
    return os.str();
}

class LiveApp {
public:
    LiveApp(const camfx::AppConfig& cfg, const camfx::EffectInfo& effect)
        : cfg_(cfg), effect_(effect) {}

    int run() {
        if (!open_source()) return stop_requested() ? 0 : 1;
        if (!init_processor()) return 1;
        if (stop_requested()) return 0;
        if (!start_server() || !open_loopback()) return 1;

        camfx::LiveOptions lopt;
        lopt.jpeg_quality = cfg_.jpeg_quality;
        lopt.max_frames = static_cast<uint64_t>(std::max(0, cfg_.max_frames));
        lopt.always_process = cfg_.max_frames > 0;

        pipeline_ = std::make_unique<camfx::LivePipeline>(
            *processor_,
            cfg_.serve ? &server_ : nullptr,
            cfg_.loopback.empty() ? nullptr : &loopback_,
            lopt,
            make_render_settings(cfg_, effect_));

        print_banner();
        pipeline_->start();
        const auto t_start = Clock::now();
        capture_loop();
        const double elapsed = std::chrono::duration<double>(Clock::now() - t_start).count();
        const camfx::LiveStatus final_status = pipeline_->status();
        pipeline_->stop();
        if (cfg_.serve) server_.stop();
        loopback_.close();
        camera_.close();
        print_messages();
        print_summary(final_status, elapsed);
        return fatal_capture_error_ ? 1 : 0;
    }

private:
    static constexpr int kSnapshotWaitMs = 5000;
    static constexpr int64_t kTtyStatusIntervalMs = 250;
    static constexpr int64_t kLogStatusIntervalMs = 2000;
    static constexpr int64_t kTelemetryIntervalMs = 200;

    bool open_source() {
        std::string err;
        if (!cfg_.test_source.empty()) {
            camfx::FrameRGB image;
            if (!camfx::load_jpeg_file(cfg_.test_source, image, err)) {
                report_error(err);
                return false;
            }
            if (!camfx::fit_cover_rgb(image, cfg_.width, cfg_.height, test_frame_)) {
                report_error("Could not scale test source image");
                return false;
            }
            width_ = cfg_.width;
            height_ = cfg_.height;
            fps_ = cfg_.fps;
            source_label_ = "test-source:" + cfg_.test_source;
            return true;
        }
        if (!select_live_device(cfg_, device_path_, err)) {
            if (!stop_requested()) report_error(err);
            return false;
        }
        if (!camera_.open(device_path_, cfg_.width, cfg_.height, cfg_.fps, err)) {
            report_error(err);
            return false;
        }
        width_ = camera_.width();
        height_ = camera_.height();
        fps_ = camera_.fps();
        source_label_ = device_path_;
        return true;
    }

    bool init_processor() {
        camfx::ProcessorOptions popt{cfg_.use_cpu, cfg_.gpu, cfg_.threads};
        processor_ = std::make_unique<camfx::FrameProcessor>(popt);
        std::string err;
        if (!processor_->init(err)) {
            report_error(err);
            return false;
        }
        if (const std::string warn = processor_->take_runtime_warning(); !warn.empty() && !cfg_.quiet) {
            std::cerr << "Warning: " << warn << "\n";
        }
        return true;
    }

    bool start_server() {
        if (!cfg_.serve) return true;
        camfx::ServerConfig scfg;
        scfg.host = cfg_.host;
        scfg.port = cfg_.port;
        scfg.snapshot_wait_ms = kSnapshotWaitMs;
        for (const camfx::EffectInfo& e : camfx::all_effects()) {
            scfg.camera_effects.emplace_back(e.id);
        }
        std::string err;
        bool started = false;
        {
            camfx::ScopedStopSignalMask sig_mask;
            started = server_.start(scfg, err);
        }
        if (!started) {
            report_error(err);
            return false;
        }
        server_.set_info_json(build_info_json(cfg_, *processor_, source_label_, make_instance_id(),
                                              width_, height_, fps_));
        return true;
    }

    bool open_loopback() {
        if (cfg_.loopback.empty()) return true;
        if ((width_ % 2) != 0) {
            report_error("--loopback needs an even frame width");
            return false;
        }
        std::string err;
        if (!loopback_.open(cfg_.loopback, width_, height_, fps_, err)) {
            report_error(err);
            return false;
        }
        return true;
    }

    void print_banner() const {
        if (cfg_.quiet) return;
        if (cfg_.test_source.empty()) {
            std::cout << "Camera   : " << device_path_ << " (" << width_ << "x" << height_
                      << " @ " << fps_ << " FPS, " << camera_.pixel_format() << ")\n";
        } else {
            std::cout << "Source   : " << cfg_.test_source << " (" << width_ << "x" << height_
                      << " @ " << fps_ << " FPS test source)\n";
        }
        std::cout << "Backend  : " << processor_->backend_label() << "\n"
                  << "Effect   : " << effect_.id << " (" << effect_.display_name << ")"
                  << (cfg_.fx_enabled ? "" : " [BYPASS]") << "\n";
        if (cfg_.blink_enabled) {
            std::cout << "Blink FX : ON (blink=" << cfg_.blink_mode
                      << ", wink_left=" << cfg_.wink_left
                      << ", wink_right=" << cfg_.wink_right << ")\n";
        }
        if (cfg_.verbose) {
            const auto devs = camfx::list_vulkan_devices();
            for (const auto& d : devs) {
                std::cout << "Vulkan[" << d.index << "]: " << d.name << " (" << d.type
                          << ", " << d.vram_mb << " MB VRAM)\n";
            }
        }
        if (!cfg_.loopback.empty()) {
            std::cout << "Loopback : " << loopback_.path() << " (" << loopback_.width()
                      << "x" << loopback_.height() << " YUYV)\n";
        }
        if (cfg_.serve) {
            const std::string base = server_.base_url();
            std::cout << "OBS Source : " << base << "camera/" << effect_.id << "\n"
                      << "Studio UI  : " << base << "help\n"
                      << "MJPEG      : " << base << "video  (snapshot: " << base << "snapshot.jpg)\n"
                      << "Control    : curl -X POST '" << base << "api/control?effect=halftone'\n";
        }
        std::cout << "Press Ctrl+C to stop.\n" << std::flush;
    }

    void end_status_line() {
        if (status_line_open_) {
            std::cout << "\n" << std::flush;
            status_line_open_ = false;
        }
    }

    void print_messages() {
        if (!pipeline_) return;
        for (const std::string& m : pipeline_->take_messages()) {
            end_status_line();
            std::cerr << "Warning: " << m << "\n";
        }
    }

    void print_status_line(const camfx::LiveStatus& st) {
        if (cfg_.quiet) return;
        const bool tty = ::isatty(STDOUT_FILENO) != 0;
        const int64_t now = camfx::steady_now_ms();
        if (!tty) {
            if (!cfg_.verbose || now - last_status_ms_ < kLogStatusIntervalMs) return;
        } else if (now - last_status_ms_ < kTtyStatusIntervalMs) {
            return;
        }
        last_status_ms_ = now;
        char line[320];
        if (st.idle) {
            std::snprintf(line, sizeof(line), "[frame %6" PRIu64 "] idle - no viewer (capture %.0f FPS)",
                          st.frames, capture_fps_);
        } else {
            std::snprintf(line, sizeof(line),
                          "[frame %6" PRIu64 "] %5.1f FPS | fx %.2f ms | enc %.2f ms | %s%s (pal %d) | viewers %d",
                          st.frames, st.fps, st.fx_ms, st.encode_ms,
                          st.effect.c_str(), st.fx_enabled ? "" : " [OFF]",
                          st.palette, cfg_.serve ? server_.video_client_count() : 0);
        }
        if (tty) {
            std::printf("\r%s\033[K", line);
            status_line_open_ = true;
        } else {
            std::printf("%s\n", line);
        }
        std::fflush(stdout);
    }

    void print_summary(const camfx::LiveStatus& st, double elapsed_sec) {
        end_status_line();
        if (cfg_.quiet) return;
        std::printf("Processed %" PRIu64 " frames in %.2f s", st.frames, elapsed_sec);
        if (st.frames > 0 && elapsed_sec > 0.0) {
            std::printf(" (%.1f FPS overall)", static_cast<double>(st.frames) / elapsed_sec);
        }
        std::printf("\n");
        if (st.fx_frames > 0) {
            std::printf("Average FX time: %.2f ms (%s)\n", st.avg_fx_ms, st.backend.c_str());
        }
        std::fflush(stdout);
    }

    void service() {
        if (cfg_.serve) {
            camfx::ControlRequest req;
            if (server_.take_control(req)) {
                pipeline_->apply_control(req);
            }
            const int64_t now = camfx::steady_now_ms();
            if (now - last_telemetry_ms_ >= kTelemetryIntervalMs) {
                last_telemetry_ms_ = now;
                server_.publish_state(pipeline_->telemetry_json(capture_fps_));
            }
        }
        print_messages();
        print_status_line(pipeline_->status());
    }

    void capture_loop() {
        camfx::PipelineFrame frame;
        camfx::CaptureHealth health;
        uint64_t cap_frames = 0;
        auto cap_win_start = Clock::now();
        const int64_t frame_period_us = 1'000'000 / std::max(1, fps_);
        auto next_test_tick = Clock::now();

        while (!stop_requested() && !pipeline_->finished()) {
            if (!cfg_.test_source.empty()) {
                frame.rgb.width = test_frame_.width;
                frame.rgb.height = test_frame_.height;
                frame.rgb.data = test_frame_.data;
                frame.t_ms = camfx::steady_now_ms();
                pipeline_->submit(frame);
                ++cap_frames;
                service();

                next_test_tick += std::chrono::microseconds(frame_period_us);
                const auto now = Clock::now();
                if (next_test_tick > now) {
                    const auto rem_ms = std::chrono::duration_cast<std::chrono::milliseconds>(next_test_tick - now).count();
                    if (rem_ms > 0) sleep_interruptible_ms(rem_ms);
                } else {
                    next_test_tick = now;
                }
            } else {
                bool do_reopen = health.needs_reopen();
                if (!do_reopen) {
                    const int64_t t0 = camfx::steady_now_ms();
                    std::string err;
                    if (camera_.grab_rgb(frame.rgb, 250, err)) {
                        health.record_success();
                        frame.t_ms = camfx::steady_now_ms();
                        pipeline_->submit(frame);
                        ++cap_frames;
                    } else if (!stop_requested()) {
                        const int64_t now = camfx::steady_now_ms();
                        const auto dec = health.classify_grab_failure(now, now - t0, camera_.disconnected());
                        if (dec.should_log) {
                            end_status_line();
                            std::cerr << "Warning: camera grab failed: " << err << "\n";
                        }
                        if (dec.action == camfx::GrabFailureAction::Reopen) {
                            do_reopen = true;
                        } else if (dec.backoff_ms > 0) {
                            sleep_interruptible_ms(dec.backoff_ms);
                        }
                    }
                }
                if (do_reopen && !stop_requested()) {
                    const int64_t now = camfx::steady_now_ms();
                    const auto rdec = health.plan_reopen(now);
                    if (rdec.action == camfx::ReopenAction::FatalExit) {
                        end_status_line();
                        report_error("Camera disconnected permanently");
                        fatal_capture_error_ = true;
                        break;
                    }
                    camera_.close();
                    sleep_interruptible_ms(rdec.backoff_ms);
                    if (stop_requested()) break;
                    std::string reopen_err;
                    if (camera_.open(device_path_, cfg_.width, cfg_.height, cfg_.fps, reopen_err)) {
                        health.record_reopen_success();
                    } else if (health.record_reopen_failure(camfx::steady_now_ms())) {
                        end_status_line();
                        std::cerr << "Warning: camera reopen failed: " << reopen_err << "\n";
                    }
                }
                service();
            }

            const auto now = Clock::now();
            const double dt = std::chrono::duration<double>(now - cap_win_start).count();
            if (dt >= 0.5) {
                capture_fps_ = static_cast<double>(cap_frames) / dt;
                cap_frames = 0;
                cap_win_start = now;
            }
        }
    }

    const camfx::AppConfig& cfg_;
    const camfx::EffectInfo& effect_;

    std::string device_path_;
    std::string source_label_;
    int width_ = 0;
    int height_ = 0;
    int fps_ = 30;
    camfx::FrameRGB test_frame_;
    camfx::V4L2Camera camera_;
    camfx::V4L2Output loopback_;
    camfx::StreamServer server_;
    std::unique_ptr<camfx::FrameProcessor> processor_;
    std::unique_ptr<camfx::LivePipeline> pipeline_;

    double capture_fps_ = 0.0;
    int64_t last_status_ms_ = 0;
    int64_t last_telemetry_ms_ = 0;
    bool status_line_open_ = false;
    bool fatal_capture_error_ = false;
};

} // namespace

int main(int argc, char** argv) {
    install_signal_handlers();

    camfx::AppConfig cfg;
    std::string err;
    if (!camfx::parse_cli_args(argc, argv, cfg, err)) {
        report_error(err);
        return 2;
    }

    if (cfg.show_help) {
        camfx::print_cli_help(argc > 0 ? argv[0] : camfx::kAppName);
        return 0;
    }
    if (cfg.show_version) {
        print_version();
        return 0;
    }
    if (cfg.list_devices) {
        camfx::print_devices(camfx::list_video_devices());
        return 0;
    }
    if (cfg.list_effects) {
        print_effects();
        return 0;
    }

    const camfx::EffectInfo* effect = &camfx::default_effect();
    if (!cfg.effect.empty()) {
        effect = camfx::find_effect(cfg.effect);
        if (!effect) {
            report_error("Unknown --effect '" + cfg.effect + "' (available: " + camfx::effect_ids_csv() + ")");
            return 2;
        }
    }

    if (!cfg.image_path.empty()) {
        return run_image_mode(cfg, *effect);
    }

    LiveApp app(cfg, *effect);
    return app.run();
}
