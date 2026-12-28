#pragma once

#include "capture/v4l2_camera.hpp"
#include "core/format_utils.hpp"

#include <functional>
#include <iostream>
#include <string>
#include <string_view>
#include <vector>

namespace camfx {

template <class DeviceT>
inline bool device_is_loopback(const DeviceT& d) {
    if constexpr (requires { static_cast<bool>(d.is_loopback); }) {
        if (static_cast<bool>(d.is_loopback)) return true;
    }
    return to_lower(d.driver) == "v4l2 loopback";
}

inline void print_devices(const std::vector<VideoDeviceInfo>& devs, std::ostream& out = std::cout) {
    if (devs.empty()) {
        out << "No V4L2 video capture devices found.\n";
        return;
    }
    out << "Available video capture devices:\n";
    for (const auto& d : devs) {
        out << "  [" << d.index << "] " << d.path << " — " << d.name << " (";
        for (size_t i = 0; i < d.formats.size(); ++i) {
            if (i > 0) out << ", ";
            out << d.formats[i];
        }
        out << ") [" << d.bus_info << "]";
        if (device_is_loopback(d)) {
            out << " (v4l2loopback virtual camera, never auto-selected)";
        }
        out << "\n";
    }
}

[[nodiscard]] inline bool resolve_device_by_index(const std::vector<VideoDeviceInfo>& devs,
                                                  int idx, std::string& chosen_path) {
    for (const auto& d : devs) {
        if (d.index == idx) {
            chosen_path = d.path;
            return true;
        }
    }
    return false;
}

[[nodiscard]] inline bool resolve_device_by_name(const std::vector<VideoDeviceInfo>& devs,
                                                 std::string_view needle,
                                                 std::string& chosen_path) {
    const std::string want = to_lower(trim(needle));
    if (want.empty()) return false;
    const VideoDeviceInfo* loopback_match = nullptr;
    for (const auto& d : devs) {
        if (to_lower(d.name).find(want) == std::string::npos) continue;
        if (!device_is_loopback(d)) {
            chosen_path = d.path;
            return true;
        }
        if (!loopback_match) loopback_match = &d;
    }
    if (loopback_match) {
        chosen_path = loopback_match->path;
        return true;
    }
    return false;
}

enum class InputWaitStatus {
    Ready,
    Interrupted,
    Error,
};

struct DeviceSelectIO {
    std::function<std::vector<VideoDeviceInfo>()> list_devices;
    std::function<bool()> is_interactive;
    std::function<InputWaitStatus()> wait_for_input;
    std::function<bool()> stop_requested;
    std::istream* in = &std::cin;
    std::ostream* out = &std::cout;
    std::string exclude_path;
};

namespace detail {

inline bool is_auto_selectable(const VideoDeviceInfo& d, const DeviceSelectIO& io) {
    if (device_is_loopback(d)) return false;
    return io.exclude_path.empty() || d.path != io.exclude_path;
}

inline const VideoDeviceInfo* first_auto_selectable(const std::vector<VideoDeviceInfo>& devs,
                                                    const DeviceSelectIO& io) {
    for (const auto& d : devs) {
        if (is_auto_selectable(d, io)) return &d;
    }
    return nullptr;
}

[[nodiscard]] inline bool select_device_interactive(const std::vector<VideoDeviceInfo>& devs,
                                                    const VideoDeviceInfo& default_dev,
                                                    const DeviceSelectIO& io,
                                                    std::string& chosen_path,
                                                    std::string& err) {
    std::ostream& out = io.out ? *io.out : std::cout;
    const auto is_stopped = [&]() -> bool { return io.stop_requested && io.stop_requested(); };
    const auto fail_interrupted = [&]() -> bool {
        out << "\n" << std::flush;
        err = "Interrupted";
        return false;
    };

    out << "Select device index [" << default_dev.index << "]: " << std::flush;
    if (is_stopped()) return fail_interrupted();

    if (io.wait_for_input) {
        const InputWaitStatus st = io.wait_for_input();
        if (st == InputWaitStatus::Interrupted || is_stopped()) return fail_interrupted();
        if (st == InputWaitStatus::Error) {
            err = "Device selection aborted (poll error on stdin)";
            return false;
        }
    }

    std::string line;
    if (!io.in || !std::getline(*io.in, line)) {
        if (is_stopped()) return fail_interrupted();
        err = "Device selection aborted (EOF on stdin)";
        return false;
    }
    if (is_stopped()) return fail_interrupted();

    const std::string trimmed = trim(line);
    if (trimmed.empty()) {
        chosen_path = default_dev.path;
        return true;
    }
    int idx = -1;
    if (!parse_strict_int(trimmed, idx) || idx < 0 || !resolve_device_by_index(devs, idx, chosen_path)) {
        err = "Invalid selection: " + trimmed;
        return false;
    }
    return true;
}

} // namespace detail

[[nodiscard]] inline bool select_device(std::string_view device_arg,
                                        const DeviceSelectIO& io,
                                        std::string& chosen_path,
                                        std::string& err) {
    if (device_arg.starts_with("/dev/")) {
        chosen_path = std::string(device_arg);
        return true;
    }
    const std::string arg = trim(device_arg);
    if (!device_arg.empty() && arg.empty()) {
        err = "Invalid --device argument";
        return false;
    }
    int requested_idx = -1;
    const bool by_index = !arg.empty() && parse_strict_int(arg, requested_idx);
    if (by_index && requested_idx < 0) {
        err = "Invalid --device index: " + arg;
        return false;
    }

    const auto devs = io.list_devices ? io.list_devices() : std::vector<VideoDeviceInfo>{};
    if (io.stop_requested && io.stop_requested()) {
        err = "Interrupted";
        return false;
    }
    if (devs.empty()) {
        err = "No V4L2 video capture devices found under /dev/video*";
        return false;
    }

    if (by_index) {
        if (!resolve_device_by_index(devs, requested_idx, chosen_path)) {
            err = "Device index out of range: " + arg;
            return false;
        }
        return true;
    }
    if (!arg.empty()) {
        if (!resolve_device_by_name(devs, arg, chosen_path)) {
            err = "No video capture device matches --device '" + arg + "'";
            return false;
        }
        return true;
    }

    std::ostream& out = io.out ? *io.out : std::cout;
    print_devices(devs, out);
    const VideoDeviceInfo* default_dev = detail::first_auto_selectable(devs, io);
    if (!default_dev) {
        err = "No real camera to auto-select (only v4l2loopback devices found)";
        return false;
    }
    if (!(io.is_interactive && io.is_interactive())) {
        chosen_path = default_dev->path;
        out << "Non-interactive stdin: auto-selected [" << default_dev->index << "] "
            << chosen_path << "\n";
        return true;
    }
    return detail::select_device_interactive(devs, *default_dev, io, chosen_path, err);
}

} // namespace camfx
