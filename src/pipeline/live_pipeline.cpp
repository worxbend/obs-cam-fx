#include "pipeline/live_pipeline.hpp"

#include "core/format_utils.hpp"
#include "pipeline/signal_mask.hpp"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace camfx {

namespace {

using Clock = std::chrono::steady_clock;

constexpr size_t kMaxPendingMessages = 32;
constexpr int64_t kMessageIntervalMs = 5000;
constexpr int kSlotWaitMs = 100;
constexpr double kFpsWindowS = 0.5;
constexpr double kFpsWindowMaxS = 2.0;

int64_t steady_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now().time_since_epoch()).count();
}

double ms_since(Clock::time_point t0) {
    return std::chrono::duration<double, std::milli>(Clock::now() - t0).count();
}

const char* json_bool(bool value) {
    return value ? "true" : "false";
}

void ema(double& acc, double sample, bool first) {
    constexpr double kAlpha = 0.15;
    acc = first ? sample : acc + kAlpha * (sample - acc);
}

void copy_settings(const RenderSettings& s, LiveStatus& st) {
    st.effect = s.effect ? std::string(s.effect->id) : std::string();
    st.fx_enabled = s.fx_enabled;
    st.strength = s.strength;
    st.param1 = s.param1;
    st.param2 = s.param2;
    st.param3 = s.param3;
    st.palette = s.palette;
    st.mirror = s.mirror;
}

} // namespace

class LivePipeline::MessageThrottle {
public:
    [[nodiscard]] bool allow() {
        const int64_t now = steady_ms();
        if (has_last_ && now - last_ms_ < kMessageIntervalMs) return false;
        has_last_ = true;
        last_ms_ = now;
        return true;
    }

private:
    int64_t last_ms_ = 0;
    bool has_last_ = false;
};

LivePipeline::LivePipeline(FrameProcessor& processor, StreamServer* server, V4L2Output* loopback,
                           const LiveOptions& options, const RenderSettings& initial)
    : processor_(processor), server_(server), loopback_(loopback), opt_(options), settings_(initial) {
    if (settings_.effect == nullptr) {
        settings_.effect = &default_effect();
    }
    status_.backend = processor_.backend_label();
    copy_settings(settings_, status_);
}

LivePipeline::~LivePipeline() {
    stop();
}

void LivePipeline::start() {
    if (started_) return;
    started_ = true;
    stop_.store(false, std::memory_order_release);
    in_slot_.reopen();
    out_slot_.reopen();
    ScopedStopSignalMask sig_mask;
    fx_thread_ = std::thread([this] {
        block_stop_signals_in_this_thread();
        fx_loop();
    });
    sink_thread_ = std::thread([this] {
        block_stop_signals_in_this_thread();
        sink_loop();
    });
}

void LivePipeline::stop() {
    if (!started_) return;
    stop_.store(true, std::memory_order_release);
    in_slot_.close();
    out_slot_.close();
    if (fx_thread_.joinable()) fx_thread_.join();
    if (sink_thread_.joinable()) sink_thread_.join();
    started_ = false;
}

void LivePipeline::submit(PipelineFrame& frame) {
    in_slot_.publish(frame);
}

bool LivePipeline::has_consumer() const {
    if (opt_.always_process) return true;
    if (loopback_ != nullptr && loopback_->is_open()) return true;
    return server_ != nullptr && server_->wants_video_frame();
}

void LivePipeline::push_message(std::string text) {
    std::lock_guard<std::mutex> lk(messages_mu_);
    if (messages_.size() < kMaxPendingMessages) {
        messages_.push_back(std::move(text));
    }
}

std::vector<std::string> LivePipeline::take_messages() {
    std::lock_guard<std::mutex> lk(messages_mu_);
    std::vector<std::string> out;
    out.swap(messages_);
    return out;
}

void LivePipeline::apply_control(const ControlRequest& request) {
    std::vector<std::string> notes;
    {
        std::lock_guard<std::mutex> lk(settings_mu_);
        if (request.effect) {
            if (const EffectInfo* fx = find_effect(*request.effect)) {
                const bool switched = (settings_.effect != fx);
                settings_.effect = fx;
                if (switched) {
                    // Load curated defaults for the newly selected effect unless explicitly overridden.
                    if (!request.param1) settings_.param1 = fx->param1.default_value;
                    if (!request.param2) settings_.param2 = fx->param2.default_value;
                    if (!request.param3) settings_.param3 = fx->param3.default_value;
                    if (!request.palette) settings_.palette = fx->default_palette;
                    settings_.reset_state = true;
                }
            } else {
                notes.push_back("ignored unknown effect '" + *request.effect + "'");
            }
        }
        if (request.fx_enabled) settings_.fx_enabled = *request.fx_enabled;
        if (request.strength) settings_.strength = clamp_finite(*request.strength, 0.0f, 1.0f, settings_.strength);
        if (request.param1) settings_.param1 = clamp_finite(*request.param1, 0.0f, 1.0f, settings_.param1);
        if (request.param2) settings_.param2 = clamp_finite(*request.param2, 0.0f, 1.0f, settings_.param2);
        if (request.param3) settings_.param3 = clamp_finite(*request.param3, 0.0f, 1.0f, settings_.param3);
        if (request.palette) {
            const int max_p = settings_.effect ? settings_.effect->max_palette : 3;
            settings_.palette = std::clamp(*request.palette, 0, max_p);
        }
        if (request.mirror) settings_.mirror = *request.mirror;
        if (request.reset_state && *request.reset_state) {
            settings_.reset_state = true;
        }
        if (!notes.empty()) {
            rejected_ += notes.size();
            rejected_note_ = notes.back();
        }
    }
    for (std::string& n : notes) {
        push_message(std::move(n));
    }
}

LiveStatus LivePipeline::status() const {
    RenderSettings s;
    uint64_t rej = 0;
    std::string rej_note;
    {
        std::lock_guard<std::mutex> lk(settings_mu_);
        s = settings_;
        rej = rejected_;
        rej_note = rejected_note_;
    }
    LiveStatus st;
    {
        std::lock_guard<std::mutex> lk(status_mu_);
        st = status_;
        if (st.fx_frames > 0) {
            st.avg_fx_ms = sum_fx_ms_ / static_cast<double>(st.fx_frames);
        }
    }
    copy_settings(s, st);
    st.dropped = in_slot_.dropped_count();
    st.rejected = rej;
    st.rejected_note = std::move(rej_note);
    return st;
}

std::string LivePipeline::telemetry_json(double capture_fps) const {
    const LiveStatus st = status();
    auto os = make_json_stream(2);
    os << "{\"fps\":" << sanitize_finite(static_cast<float>(st.fps))
       << ",\"fx_ms\":" << sanitize_finite(static_cast<float>(st.fx_ms))
       << ",\"encode_ms\":" << sanitize_finite(static_cast<float>(st.encode_ms))
       << ",\"capture_fps\":" << sanitize_finite(static_cast<float>(capture_fps))
       << ",\"effect\":";
    write_json_string(os, st.effect);
    os << ",\"backend\":";
    write_json_string(os, st.backend);
    os << ",\"fx\":" << json_bool(st.fx_enabled)
       << ",\"strength\":" << sanitize_finite(st.strength)
       << ",\"param1\":" << sanitize_finite(st.param1)
       << ",\"param2\":" << sanitize_finite(st.param2)
       << ",\"param3\":" << sanitize_finite(st.param3)
       << ",\"palette\":" << st.palette
       << ",\"mirror\":" << json_bool(st.mirror)
       << ",\"idle\":" << json_bool(st.idle)
       << ",\"frames\":" << st.frames
       << ",\"dropped\":" << st.dropped
       << ",\"rejected\":" << st.rejected
       << ",\"rejected_note\":";
    write_json_string(os, st.rejected_note);
    os << "}";
    return os.str();
}

void LivePipeline::fx_loop() {
    PipelineFrame frame;
    FrameRGB out;
    FrameStats fs;
    uint64_t processed = 0;
    uint64_t window_frames = 0;
    const auto t_origin = Clock::now();
    auto prev_frame_t = t_origin;
    auto window_start = t_origin;
    bool first_sample = true;
    MessageThrottle warning_throttle;
    uint64_t backend_epoch = processor_.backend_epoch();

    while (!stop_.load(std::memory_order_acquire)) {
        const bool got = in_slot_.wait_take(frame, kSlotWaitMs);
        const bool active = has_consumer() && !finished_.load(std::memory_order_acquire);

        if (got && active) {
            const bool for_http = server_ != nullptr && server_->wants_video_frame();
            RenderSettings s;
            {
                std::lock_guard<std::mutex> lk(settings_mu_);
                s = settings_;
                settings_.reset_state = false;
            }
            const auto now_t = Clock::now();
            const float time_sec = std::chrono::duration<float>(now_t - t_origin).count();
            const float dt_sec = std::clamp(std::chrono::duration<float>(now_t - prev_frame_t).count(),
                                            0.001f, 0.25f);
            prev_frame_t = now_t;

            processor_.process(frame.rgb, time_sec, dt_sec, s, out, fs);
            if (stop_.load(std::memory_order_acquire)) break;

            if (for_http) encode_owed_.store(true, std::memory_order_release);
            out_slot_.publish(out);
            ++processed;
            ++window_frames;

            std::string warn = processor_.take_runtime_warning();
            if (!warn.empty() && warning_throttle.allow()) {
                push_message(std::move(warn));
            }

            {
                std::lock_guard<std::mutex> lk(status_mu_);
                status_.frames = processed;
                status_.idle = false;
                if (backend_epoch != processor_.backend_epoch()) {
                    backend_epoch = processor_.backend_epoch();
                    status_.backend = processor_.backend_label();
                }
                if (fs.fx_applied) {
                    ema(status_.fx_ms, fs.fx_ms, first_sample);
                    first_sample = false;
                    ++status_.fx_frames;
                    sum_fx_ms_ += fs.fx_ms;
                } else {
                    status_.fx_ms = 0.0;
                    first_sample = true;
                }
            }

            if (opt_.max_frames > 0 && processed >= opt_.max_frames) {
                finished_.store(true, std::memory_order_release);
            }
        }

        const auto now = Clock::now();
        const double dt = std::chrono::duration<double>(now - window_start).count();
        std::lock_guard<std::mutex> lk(status_mu_);
        status_.idle = !active;
        if (dt >= kFpsWindowS && (window_frames >= 2 || !active || dt >= kFpsWindowMaxS)) {
            status_.fps = static_cast<double>(window_frames) / dt;
            window_frames = 0;
            window_start = now;
        }
    }
}

void LivePipeline::sink_loop() {
    JpegEncoder encoder;
    FrameRGB frame;
    std::vector<uint8_t> jpeg;
    bool first_encode = true;
    MessageThrottle error_throttle;
    const auto report = [&](std::string text) {
        if (error_throttle.allow()) push_message(std::move(text));
    };

    while (!stop_.load(std::memory_order_acquire)) {
        if (!out_slot_.wait_take(frame, kSlotWaitMs)) continue;
        if (frame.width <= 0 || frame.height <= 0) continue;

        const bool owed = encode_owed_.exchange(false, std::memory_order_acq_rel);
        if (server_ != nullptr && (owed || server_->wants_video_frame())) {
            const auto t0 = Clock::now();
            std::string err;
            if (encoder.encode_rgb(frame.data.data(), frame.width, frame.height, opt_.jpeg_quality,
                                   jpeg, err, JpegSubsampling::S444)) {
                server_->publish_video(std::move(jpeg));
                jpeg = std::vector<uint8_t>();
                const double ms = ms_since(t0);
                std::lock_guard<std::mutex> lk(status_mu_);
                ema(status_.encode_ms, ms, first_encode);
                first_encode = false;
            } else {
                report("JPEG encode failed: " + err);
            }
        }
        if (loopback_ != nullptr && loopback_->is_open()) {
            std::string err;
            if (!loopback_->write_rgb(frame.data.data(), frame.width, frame.height, err)) {
                report("loopback write failed: " + err);
            }
        }
    }
}

} // namespace camfx
