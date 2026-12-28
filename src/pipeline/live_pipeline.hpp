#pragma once

#include "capture/jpeg_encoder.hpp"
#include "capture/v4l2_camera.hpp"
#include "capture/v4l2_output.hpp"
#include "core/latest_slot.hpp"
#include "pipeline/frame_processor.hpp"
#include "server/stream_server.hpp"

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace camfx {

struct PipelineFrame {
    FrameRGB rgb;
    int64_t t_ms = 0;

    friend void swap(PipelineFrame& a, PipelineFrame& b) noexcept {
        using std::swap;
        swap(a.rgb, b.rgb);
        swap(a.t_ms, b.t_ms);
    }
};

struct LiveOptions {
    int jpeg_quality = 88;
    uint64_t max_frames = 0;
    bool always_process = false;
};

struct LiveStatus {
    double fps = 0.0;
    double fx_ms = 0.0;
    double encode_ms = 0.0;
    bool idle = true;
    std::string effect;
    std::string backend;
    bool fx_enabled = true;
    float strength = 1.0f;
    float param1 = 0.5f;
    float param2 = 0.5f;
    float param3 = 0.5f;
    int palette = 0;
    bool mirror = false;
    uint64_t frames = 0;
    uint64_t dropped = 0;
    uint64_t rejected = 0;
    std::string rejected_note;
    double avg_fx_ms = 0.0;
    uint64_t fx_frames = 0;

    // Blink & Wink Trigger status/telemetry
    bool blink_enabled = false;
    std::string blink_mode = "subliminal";
    std::string wink_left = "ripple";
    std::string wink_right = "palette";
    double eye_ms = 0.0;
    bool face_found = false;
    float ear_left = 0.0f;
    float ear_right = 0.0f;
    uint64_t blink_count = 0;
    uint64_t wink_left_count = 0;
    uint64_t wink_right_count = 0;
    std::string last_eye_event;
};

class LivePipeline {
public:
    LivePipeline(FrameProcessor& processor, StreamServer* server, V4L2Output* loopback,
                 const LiveOptions& options, const RenderSettings& initial);
    ~LivePipeline();

    LivePipeline(const LivePipeline&) = delete;
    LivePipeline& operator=(const LivePipeline&) = delete;

    void start();
    void stop();

    void submit(PipelineFrame& frame);
    void apply_control(const ControlRequest& request);

    LiveStatus status() const;
    std::string telemetry_json(double capture_fps) const;
    bool finished() const { return finished_.load(std::memory_order_acquire); }
    std::vector<std::string> take_messages();

private:
    class MessageThrottle;

    void fx_loop();
    void sink_loop();
    bool has_consumer() const;
    void push_message(std::string text);

    FrameProcessor& processor_;
    StreamServer* server_ = nullptr;
    V4L2Output* loopback_ = nullptr;
    const LiveOptions opt_;

    LatestSlot<PipelineFrame> in_slot_;
    LatestSlot<FrameRGB> out_slot_;
    std::thread fx_thread_;
    std::thread sink_thread_;
    std::atomic<bool> stop_{false};
    std::atomic<bool> finished_{false};
    std::atomic<bool> encode_owed_{false};
    bool started_ = false;

    mutable std::mutex settings_mu_;
    RenderSettings settings_{};
    uint64_t rejected_ = 0;
    std::string rejected_note_;

    mutable std::mutex status_mu_;
    LiveStatus status_{};
    double sum_fx_ms_ = 0.0;

    std::mutex messages_mu_;
    std::vector<std::string> messages_;
};

} // namespace camfx
