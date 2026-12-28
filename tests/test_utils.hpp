#pragma once

#include <algorithm>
#include <arpa/inet.h>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#include <vector>

namespace camfx::test_utils {

// Avoid third-party Vulkan ICD dlopen leak/race noise under ASan/TSan.
#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
inline constexpr bool kAllowVulkan = false;
#elif defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer)
inline constexpr bool kAllowVulkan = false;
#else
inline constexpr bool kAllowVulkan = true;
#endif
#else
inline constexpr bool kAllowVulkan = true;
#endif

inline int pick_ephemeral_port(int fallback = -1) {
    int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return fallback;
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;
    int port = fallback;
    if (::bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0) {
        socklen_t len = sizeof(addr);
        if (::getsockname(fd, reinterpret_cast<sockaddr*>(&addr), &len) == 0) {
            port = ntohs(addr.sin_port);
        }
    }
    ::close(fd);
    return port;
}

// Generates a rich asymmetric synthetic portrait/scene RGB24 image with gradients,
// high-contrast geometric edges, skin-tone face region, and left-right asymmetry.
inline std::vector<uint8_t> make_synthetic_portrait_rgb(int w, int h) {
    std::vector<uint8_t> img(static_cast<size_t>(w) * static_cast<size_t>(h) * 3u);
    const float denom_x = static_cast<float>(std::max(1, w - 1));
    const float denom_y = static_cast<float>(std::max(1, h - 1));
    for (int y = 0; y < h; ++y) {
        const float v = static_cast<float>(y) / denom_y;
        for (int x = 0; x < w; ++x) {
            const float u = static_cast<float>(x) / denom_x;

            float r = 0.15f + 0.55f * (1.0f - u) + 0.15f * std::sin(v * 10.0f);
            float g = 0.18f + 0.35f * v + 0.10f * std::cos(u * 12.0f);
            float b = 0.20f + 0.60f * u;

            if (x < w / 5 && y < h / 4) {
                r = 0.96f;
                g = 0.12f;
                b = 0.08f;
            }
            if (x > (w * 3) / 4 && y > (h * 3) / 4) {
                const bool chk = (((x / 8) + (y / 8)) & 1) == 0;
                r = chk ? 0.92f : 0.06f;
                g = chk ? 0.92f : 0.06f;
                b = chk ? 0.88f : 0.08f;
            }

            const float dx = (u - 0.52f) / 0.22f;
            const float dy = (v - 0.48f) / 0.32f;
            const float d2 = dx * dx + dy * dy;
            if (d2 < 1.0f) {
                const float shade = 0.65f + 0.35f * std::sqrt(std::max(0.0f, 1.0f - d2));
                r = 0.86f * shade;
                g = 0.64f * shade;
                b = 0.50f * shade;

                const float ex1 = (u - 0.44f) / 0.03f;
                const float ey1 = (v - 0.42f) / 0.025f;
                const float ex2 = (u - 0.60f) / 0.03f;
                const float ey2 = (v - 0.42f) / 0.025f;
                if (ex1 * ex1 + ey1 * ey1 < 1.0f || ex2 * ex2 + ey2 * ey2 < 1.0f) {
                    r = 0.05f;
                    g = 0.05f;
                    b = 0.08f;
                }
            }

            const size_t i = (static_cast<size_t>(y) * static_cast<size_t>(w) + static_cast<size_t>(x)) * 3u;
            img[i + 0] = static_cast<uint8_t>(std::clamp(r, 0.0f, 1.0f) * 255.0f + 0.5f);
            img[i + 1] = static_cast<uint8_t>(std::clamp(g, 0.0f, 1.0f) * 255.0f + 0.5f);
            img[i + 2] = static_cast<uint8_t>(std::clamp(b, 0.0f, 1.0f) * 255.0f + 0.5f);
        }
    }
    return img;
}

} // namespace camfx::test_utils
