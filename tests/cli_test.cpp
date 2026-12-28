#include "capture/jpeg_file.hpp"
#include "effects/effect_registry.hpp"

#include <algorithm>
#include <arpa/inet.h>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fcntl.h>
#include <filesystem>
#include <iostream>
#include <netinet/in.h>
#include <string>
#include <string_view>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

namespace {

// Avoid third-party Vulkan ICD dlopen leak/race noise under ASan/TSan.
#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
constexpr bool kAllowVulkan = false;
#elif defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer)
constexpr bool kAllowVulkan = false;
#else
constexpr bool kAllowVulkan = true;
#endif
#else
constexpr bool kAllowVulkan = true;
#endif

int g_failures = 0;

void check(bool cond, const std::string& msg, int line) {
    if (!cond) {
        std::cerr << "FAIL [cli_test.cpp:" << line << "]: " << msg << "\n";
        ++g_failures;
    }
}

#define CHECK(cond, msg) check((cond), (msg), __LINE__)

struct CmdResult {
    int exit_code = -1;
    std::string out;
    std::string err;
};

std::string read_all_fd(int fd) {
    std::string s;
    char buf[4096];
    while (true) {
        ssize_t n = ::read(fd, buf, sizeof(buf));
        if (n <= 0) break;
        s.append(buf, static_cast<size_t>(n));
    }
    return s;
}

CmdResult run_exec(const std::string& exe, const std::vector<std::string>& args) {
    CmdResult res;
    int out_pipe[2]{-1, -1};
    int err_pipe[2]{-1, -1};
    if (::pipe(out_pipe) != 0 || ::pipe(err_pipe) != 0) {
        return res;
    }

    pid_t pid = ::fork();
    if (pid < 0) {
        ::close(out_pipe[0]); ::close(out_pipe[1]);
        ::close(err_pipe[0]); ::close(err_pipe[1]);
        return res;
    }
    if (pid == 0) {
        ::dup2(out_pipe[1], STDOUT_FILENO);
        ::dup2(err_pipe[1], STDERR_FILENO);
        ::close(out_pipe[0]); ::close(out_pipe[1]);
        ::close(err_pipe[0]); ::close(err_pipe[1]);

        std::vector<char*> argv;
        argv.reserve(args.size() + 2);
        argv.push_back(const_cast<char*>(exe.c_str()));
        for (const std::string& a : args) {
            argv.push_back(const_cast<char*>(a.c_str()));
        }
        argv.push_back(nullptr);
        ::execv(exe.c_str(), argv.data());
        ::_exit(127);
    }

    ::close(out_pipe[1]);
    ::close(err_pipe[1]);
    res.out = read_all_fd(out_pipe[0]);
    res.err = read_all_fd(err_pipe[0]);
    ::close(out_pipe[0]);
    ::close(err_pipe[0]);

    int status = 0;
    if (::waitpid(pid, &status, 0) > 0 && WIFEXITED(status)) {
        res.exit_code = WEXITSTATUS(status);
    }
    return res;
}

int pick_ephemeral_port() {
    int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return 18789;
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;
    int port = 18789;
    if (::bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0) {
        socklen_t len = sizeof(addr);
        if (::getsockname(fd, reinterpret_cast<sockaddr*>(&addr), &len) == 0) {
            port = ntohs(addr.sin_port);
        }
    }
    ::close(fd);
    return port;
}

double frame_mad(const camfx::FrameRGB& a, const camfx::FrameRGB& b) {
    if (a.data.size() != b.data.size() || a.data.empty()) return 0.0;
    double sum = 0.0;
    for (size_t i = 0; i < a.data.size(); ++i) {
        sum += std::abs(static_cast<int>(a.data[i]) - static_cast<int>(b.data[i]));
    }
    return sum / static_cast<double>(a.data.size());
}

// Synthesizes an asymmetric 320x240 RGB24 portrait test fixture so cli_test is self-contained.
camfx::FrameRGB make_test_frame(int w, int h) {
    camfx::FrameRGB frame;
    frame.width = w;
    frame.height = h;
    frame.data.resize(static_cast<size_t>(w) * static_cast<size_t>(h) * 3u);
    for (int y = 0; y < h; ++y) {
        const float v = static_cast<float>(y) / static_cast<float>(std::max(1, h - 1));
        for (int x = 0; x < w; ++x) {
            const float u = static_cast<float>(x) / static_cast<float>(std::max(1, w - 1));
            float r = 0.16f + 0.56f * (1.0f - u) + 0.12f * std::sin(v * 9.0f);
            float g = 0.20f + 0.36f * v + 0.08f * std::cos(u * 11.0f);
            float b = 0.22f + 0.58f * u;
            if (x < w / 5 && y < h / 4) {
                r = 0.95f; g = 0.12f; b = 0.10f;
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
                    r = 0.05f; g = 0.05f; b = 0.08f;
                }
            }
            const size_t i = (static_cast<size_t>(y) * static_cast<size_t>(w) + static_cast<size_t>(x)) * 3u;
            frame.data[i + 0] = static_cast<uint8_t>(std::clamp(r, 0.0f, 1.0f) * 255.0f + 0.5f);
            frame.data[i + 1] = static_cast<uint8_t>(std::clamp(g, 0.0f, 1.0f) * 255.0f + 0.5f);
            frame.data[i + 2] = static_cast<uint8_t>(std::clamp(b, 0.0f, 1.0f) * 255.0f + 0.5f);
        }
    }
    return frame;
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::cerr << "Usage: cli_test <path-to-obs-cam-fx>\n";
        return 2;
    }
    const std::string exe = argv[1];
    const char* req_vk_env = std::getenv("CAMFX_REQUIRE_VULKAN");
    const bool require_vk = (req_vk_env != nullptr && std::string_view(req_vk_env) == "1");

    const std::string pid_str = std::to_string(static_cast<long>(::getpid()));
    const std::filesystem::path tmp_dir = std::filesystem::temp_directory_path();
    const std::string test_img = (tmp_dir / ("obs_cam_fx_cli_in_" + pid_str + ".jpg")).string();
    const std::string out_gpu = (tmp_dir / ("obs_cam_fx_cli_gpu_" + pid_str + ".jpg")).string();
    const std::string out_vor = (tmp_dir / ("obs_cam_fx_cli_vor_" + pid_str + ".jpg")).string();
    const std::string out_cpu = (tmp_dir / ("obs_cam_fx_cli_cpu_" + pid_str + ".jpg")).string();
    const std::string out_cpu_vor = (tmp_dir / ("obs_cam_fx_cli_cpu_vor_" + pid_str + ".jpg")).string();

    struct TempCleanup {
        std::vector<std::string> paths;
        ~TempCleanup() {
            std::error_code ec;
            for (const std::string& p : paths) {
                std::filesystem::remove(p, ec);
            }
        }
    } cleanup{{test_img, out_gpu, out_vor, out_cpu, out_cpu_vor}};

    // 1. --version
    {
        const CmdResult r = run_exec(exe, {"--version"});
        CHECK(r.exit_code == 0, "--version exit code != 0");
        CHECK(r.out.find("obs-cam-fx") != std::string::npos, "--version missing app name");
        CHECK(r.out.find("25 effects") != std::string::npos, "--version missing 25 effects");
        CHECK(r.out.find("37 embedded SPIR-V shaders") != std::string::npos, "--version missing 37 shaders");
    }

    // 2. --help
    {
        const CmdResult r = run_exec(exe, {"--help"});
        CHECK(r.exit_code == 0, "--help exit code != 0");
        CHECK(r.out.find("Usage:") != std::string::npos, "--help missing Usage");
        CHECK(r.out.find("--effect") != std::string::npos, "--help missing --effect");
    }

    // 3. --list-effects
    {
        const CmdResult r = run_exec(exe, {"--list-effects"});
        CHECK(r.exit_code == 0, "--list-effects exit code != 0");
        for (const camfx::EffectInfo& e : camfx::all_effects()) {
            CHECK(r.out.find(e.id) != std::string::npos,
                  "--list-effects missing effect id: " + std::string(e.id));
        }
    }

    // 4. Error handling for bad args / unknown effect
    {
        const CmdResult r1 = run_exec(exe, {"--not-a-valid-option"});
        CHECK(r1.exit_code == 2, "invalid option should exit 2");
        CHECK(!r1.err.empty(), "invalid option should write to stderr");

        const CmdResult r2 = run_exec(exe, {"--image", test_img, "--effect", "unknown_fx_xyz"});
        CHECK(r2.exit_code == 2, "unknown effect should exit 2");
        CHECK(r2.err.find("Unknown --effect") != std::string::npos, "unknown effect stderr mismatch");
    }

    // 5. Generate synthetic test JPEG and exercise --image & --test-source
    {
        const camfx::FrameRGB synth = make_test_frame(320, 240);
        std::string err;
        CHECK(camfx::save_jpeg_file(test_img, synth, 92, err), "Failed to save synthetic test image: " + err);

        camfx::FrameRGB orig;
        CHECK(camfx::load_jpeg_file(test_img, orig, err), "Failed to load synthetic test image: " + err);

        // CPU halftone
        {
            const CmdResult r = run_exec(exe, {"--image", test_img, "--effect", "halftone", "--cpu", "--out", out_cpu});
            CHECK(r.exit_code == 0, "--image CPU halftone failed: " + r.err);
            CHECK(r.out.find("CPU") != std::string::npos, "--image --cpu expected CPU backend: " + r.out);
            camfx::FrameRGB out;
            CHECK(camfx::load_jpeg_file(out_cpu, out, err), "Failed to load CPU output JPEG: " + err);
            CHECK(out.width == orig.width && out.height == orig.height, "CPU output dimensions mismatch");
            CHECK(frame_mad(out, orig) > 2.0, "CPU halftone output did not differ from input");
        }

        // CPU voronoi_stipple
        {
            const CmdResult r = run_exec(exe, {"--image", test_img, "--effect", "voronoi_stipple", "--cpu", "--out", out_cpu_vor});
            CHECK(r.exit_code == 0, "--image CPU voronoi_stipple failed: " + r.err);
            CHECK(r.out.find("CPU") != std::string::npos, "--image --cpu voronoi expected CPU backend: " + r.out);
            camfx::FrameRGB out;
            CHECK(camfx::load_jpeg_file(out_cpu_vor, out, err), "Failed to load CPU voronoi output JPEG: " + err);
            CHECK(out.width == orig.width && out.height == orig.height, "CPU voronoi output dimensions mismatch");
            CHECK(frame_mad(out, orig) > 5.0, "CPU voronoi_stipple output did not differ from input");
        }

        // Live --test-source pipeline smoke test (CPU)
        {
            const int port = pick_ephemeral_port();
            const CmdResult r = run_exec(exe, {
                "--test-source", test_img,
                "--cpu",
                "--max-frames", "5",
                "--width", "320",
                "--height", "240",
                "--fps", "60",
                "--port", std::to_string(port),
                "--effect", "neon_edges",
            });
            CHECK(r.exit_code == 0, "--test-source CPU live pipeline failed: " + r.err);
            CHECK(r.out.find("Processed 5 frames") != std::string::npos,
                  "--test-source CPU expected 5 processed frames, got: " + r.out);
        }

        if constexpr (kAllowVulkan) {
            // Default backend (Vulkan GPU when available, else automatic CPU fallback)
            {
                const CmdResult r = run_exec(exe, {"--image", test_img, "--effect", "pixelize", "--out", out_gpu});
                CHECK(r.exit_code == 0, "--image pixelize failed: " + r.err);
                const bool used_vk = (r.out.find("Vulkan GPU") != std::string::npos);
                if (require_vk) {
                    CHECK(used_vk, "--image pixelize expected Vulkan GPU backend: " + r.out);
                }
                camfx::FrameRGB out;
                CHECK(camfx::load_jpeg_file(out_gpu, out, err), "Failed to load pixelize output JPEG: " + err);
                CHECK(out.width == orig.width && out.height == orig.height, "pixelize output dimensions mismatch");
                CHECK(frame_mad(out, orig) > 2.0, "pixelize output did not differ from input");
            }

            // voronoi_stipple (verifies warmup frames when running on Vulkan GPU)
            {
                const CmdResult r = run_exec(exe, {"--image", test_img, "--effect", "voronoi_stipple", "--out", out_vor});
                CHECK(r.exit_code == 0, "--image voronoi_stipple failed: " + r.err);
                const bool used_vk = (r.out.find("Vulkan GPU") != std::string::npos);
                if (require_vk) {
                    CHECK(used_vk, "--image voronoi_stipple expected Vulkan GPU backend: " + r.out);
                }
                if (used_vk) {
                    CHECK(r.out.find("warmup frames") != std::string::npos,
                          "--image GPU voronoi_stipple expected warmup frames: " + r.out);
                }
                camfx::FrameRGB out;
                CHECK(camfx::load_jpeg_file(out_vor, out, err), "Failed to load Voronoi output JPEG: " + err);
                CHECK(out.width == orig.width && out.height == orig.height, "Voronoi output dimensions mismatch");
                CHECK(frame_mad(out, orig) > 5.0, "voronoi_stipple output did not differ from input");
            }

            // Live --test-source pipeline smoke test (default backend)
            {
                const int port = pick_ephemeral_port();
                const CmdResult r = run_exec(exe, {
                    "--test-source", test_img,
                    "--max-frames", "5",
                    "--width", "320",
                    "--height", "240",
                    "--fps", "60",
                    "--port", std::to_string(port),
                    "--effect", "neon_edges",
                });
                CHECK(r.exit_code == 0, "--test-source live pipeline failed: " + r.err);
                CHECK(r.out.find("Processed 5 frames") != std::string::npos,
                      "--test-source expected 5 processed frames, got: " + r.out);
                if (require_vk) {
                    CHECK(r.out.find("Vulkan GPU") != std::string::npos,
                          "--test-source expected Vulkan GPU backend: " + r.out);
                }
            }
        } else {
            std::cout << "Skipping default/Vulkan CLI checks (built with ASan/TSan)\n";
        }
    }

    if (g_failures > 0) {
        std::cerr << "cli_test: " << g_failures << " failure(s)\n";
        return 1;
    }
    std::cout << "cli_test: ALL PASSED\n";
    return 0;
}
