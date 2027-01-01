# obs-cam-fx

**Real-time Vulkan GPU visual effects studio for OBS Studio on Linux.**

One self-contained C++20 binary that opens your V4L2 webcam once, runs **21 real-time GPU visual effects** through **27 embedded SPIR-V 1.0 Vulkan Compute shaders** (with automatic multi-threaded CPU fallback) plus **real-time eye-tracking blink/wink triggers**, and serves the result as an **OBS Browser Source**, an **MJPEG stream**, or a **`v4l2loopback` virtual camera**.

Built in the same zero-bloat Linux studio architecture as `obs-smartcam` and `anime-cam` (default port `8789`, so all three can run side by side without port conflicts).

---

## Highlights

- **21 GPU Visual Effects** implemented natively in Vulkan Compute (with matching multi-threaded CPU fallback):
  - **Signature (3)**:
    - **Retro Pixel Art (`pixelize`)**: Adaptive block quantization, Bayer ordered dithering, perceptual retro palettes (PICO-8, GameBoy DMG, Endesga-32, Cyberpunk), and sprite edge outlining.
    - **CMYK & Pop-Art Halftone (`halftone`)**: 4-angle rotated CMYK offset screens (`15° / 75° / 0° / 45°`), dot/diamond/line/crosshatch shapes, newsprint grain, and Warhol 2×2 Pop-Art mode.
    - **Terminal ASCII & Glyph Matrix (`ascii`)**: Embedded 8×8 GPU bitmap font atlas (`128` glyphs across ASCII, 2×2 Blocks, Braille, and Katakana) mapping luminance + Sobel directional edges into crisp terminal, ANSI color, amber CRT, or ink-on-paper renders.
  - **Painterly & Illustrative (4)**: `kuwahara` (4-pass anisotropic oil painting), `watercolor` (4-pass wet-on-wet wash + backruns), `charcoal` (crosshatch + XDoG), `woodcut` (flow-aligned linocut carving).
  - **Retro Display & Print (4)**: `crt` (curved phosphor CRT + aperture grille + VHS wear), `gameboy` (authentic 4-shade DMG dot-matrix LCD), `risograph` (misregistered soy-ink plates), `dither` (Obra-Dinn 1-bit blue-noise/Bayer).
  - **Cyber, 3D & Temporal (4)**: `glitch` (motion-reactive datamosh & RGB slice tear), `neon_edges` (4-pass glowing cyberpunk wireframe), `relief_sculpture` (3D metallic/marble MatCap bas-relief), `motion_echo` (prismatic frame-delta ghost trails).
  - **Privacy Masks (1)**: `redacted_bar` (eye-tracked rotating `[REDACTED]` intelligence bar, documentary mosaic eye censor, cyber glitch stripe, or full-face mosaic).
  - **Liquid & Physics (5 — pure-GPU motion-reactive simulations)**: `water_ripple` (2D shallow-water wave PDE + Snell refraction + Jacobian caustics), `fluid_ink` (pure-GPU Lucas-Kanade optical flow + Navier-Stokes swirling ink & liquid oil warp), `steam_glass` (wipeable foggy/frosted glass + refractive sliding raindrops), `motion_fire` (buoyant curl-noise flames, rising embers & heat shimmer), `ferrofluid` (motion-magnetized liquid mercury & Rosensweig spikes with thin-film iridescence).
- **Real-Time Blink & Wink Triggers (Eye Tracking)**:
  - Embeds Apache-2.0 **MediaPipe BlazeFace** + **468-pt Face Landmark with Attention** models in `.rodata` and runs them via static CPU-only `ncnn` (SIMD + `SimpleOMP`), keeping the Vulkan compute queue completely free for 60+ FPS shaders.
  - Blink modes (`--blink-mode`): `subliminal` (brief alternate-effect flash + glitch slice), `swap` (cycle effects), `palette` (cycle palettes), `glitch` (reality-glitch burst), or `off`.
  - Independent wink actions (`--wink-left`: `ripple` / `toggle_fx` / `off`; `--wink-right`: `palette` / `reset` / `off`) rendered via the embedded `blink_fx_overlay` Vulkan compute shader.
- **Zero-Allocation Vulkan 1.0 Compute Engine**:
  - Dynamically loads `libvulkan.so.1` via `dlopen` (zero link-time Vulkan SDK or header dependency, automatic multi-threaded CPU fallback via `--cpu` or when no Vulkan GPU/driver is present).
  - Persistent mapped staging buffers (`VK_WHOLE_SIZE`), aligned 32-bit PCIe write-combining transfers, single-submission multi-pass command buffers, device-loss/timeout recovery, and zero-overhead idle gating when no viewer is connected.

---

## Quick Start

### 1. Build from Source

Dependencies: C++20 compiler (`g++` or `clang++`), `cmake` ≥ 3.20, `ninja`, `pkg-config`, `libturbojpeg`, `glslc` (from `shaderc`) or `glslangValidator`, and optionally `node` (for the embedded web JS syntax test). `ncnn` is fetched automatically via CMake `FetchContent` with SHA-256 verification (or loaded from `third_party/ncnn` / `-DFETCHCONTENT_SOURCE_DIR_NCNN=<path>` for offline builds).

```bash
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
CAMFX_REQUIRE_VULKAN=1 ctest --test-dir build --output-on-failure
```

To run the sanitizer suites:

```bash
# AddressSanitizer + UndefinedBehaviorSanitizer + LeakSanitizer
cmake -S . -B build-asan -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo -DCAMFX_SANITIZERS=ON
cmake --build build-asan -j
ctest --test-dir build-asan --output-on-failure

# ThreadSanitizer (tsan_safe target set)
cmake -S . -B build-tsan -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo -DCAMFX_TSAN=ON
cmake --build build-tsan -j --target tsan_safe_tests
setarch "$(uname -m)" -R ctest --test-dir build-tsan -L tsan_safe --output-on-failure
```

### 2. List Effects & Run Live

```bash
# List all 21 effects, parameters, and palettes
./build/obs-cam-fx --list-effects

# List connected V4L2 webcams
./build/obs-cam-fx --list-devices

# Launch live on camera 0 with CMYK Halftone
./build/obs-cam-fx --device 0 --effect halftone

# Launch with eye-tracked Blink & Wink Triggers enabled
./build/obs-cam-fx --device 0 --effect pixelize --blink --blink-mode subliminal --wink-left ripple --wink-right palette

# Launch with the eye-tracked [REDACTED] privacy bar
./build/obs-cam-fx --device 0 --effect redacted_bar

# One-shot image processing (GPU or --cpu)
./build/obs-cam-fx --image photo.jpg --effect halftone --out out.jpg

# Test live server with a still JPEG instead of a webcam
./build/obs-cam-fx --test-source photo.jpg --effect neon_edges
```

### 3. Connect to OBS Studio

Add **Sources → `+` → Browser**:
- **URL (query param or path):**
  - `http://127.0.0.1:8789/camera?effect=halftone&palette=0&strength=1`
  - `http://127.0.0.1:8789/camera/pixelize?palette=0&strength=1`
  - Raw MJPEG Media Source: `http://127.0.0.1:8789/video?effect=halftone`
- **Width × Height:** `1280 × 720` or `1920 × 1080` (matching `--width` / `--height`)
- **Scene Switching:** Multiple OBS Browser Sources with different `?effect=...` URLs automatically apply their effect when their scene becomes visible/active and pause streaming when hidden.
- **Control Dashboard & Gallery:** Open `http://127.0.0.1:8789/help` in any browser for live sliders, palette switching, blink/wink configuration, and copyable OBS URLs.
- **Virtual Camera (`v4l2loopback`):** Pass `--loopback /dev/video10` (default MJPEG `--jpeg-quality` is `88`) to stream into Zoom, Meet, Discord, or OBS Video Capture.

---

## Interactive Controls (OBS *Interact* on `/camera`)

| Key | Action |
|---|---|
| `n` / `p` (or `e`) | Next / previous effect |
| `1` – `4` | Switch effect palette (`0`..`3`) |
| `[` / `]` | Strength `-0.1` / `+0.1` |
| `-` / `=` | Primary control (`param1`) `-0.1` / `+0.1` |
| `b` | Cycle Blink Trigger mode (`off` → `subliminal` → `swap` → `palette` → `glitch`) |
| `o` | Toggle FX on / off (bypass) |
| `m` | Toggle mirror |
| `r` | Reset temporal / blink state |
| `d` | Toggle live debug HUD (FPS, GPU ms, active params) |

---

## All 21 Effects & 1280×720 Vulkan Performance

Measured on **AMD Radeon RX 580 (RADV POLARIS10)** at `1280×720` (steady-state full Vulkan GPU round-trip: upload + multi-pass compute + readback):

| # | Effect ID | Category | 720p GPU Time | 720p FPS |
|---:|---|---|---:|---:|
| 1 | `pixelize` | Signature (default) | 2.85 ms | 351 FPS |
| 2 | `halftone` | Signature | 2.95 ms | 339 FPS |
| 3 | `ascii` | Signature | 2.62 ms | 381 FPS |
| 4 | `kuwahara` | Painterly | 8.68 ms | 115 FPS |
| 5 | `watercolor` | Painterly | 3.28 ms | 305 FPS |
| 6 | `charcoal` | Painterly | 3.09 ms | 323 FPS |
| 7 | `woodcut` | Painterly | 4.59 ms | 218 FPS |
| 8 | `crt` | Retro Display | 2.82 ms | 354 FPS |
| 9 | `gameboy` | Retro Display | 2.59 ms | 386 FPS |
| 10 | `risograph` | Print & Halftone | 2.55 ms | 393 FPS |
| 11 | `dither` | Print & Halftone | 2.64 ms | 379 FPS |
| 12 | `glitch` | Cyber | 2.79 ms | 359 FPS |
| 13 | `neon_edges` | Cyber | 3.69 ms | 271 FPS |
| 14 | `relief_sculpture` | 3D & Sculpture | 2.84 ms | 352 FPS |
| 15 | `motion_echo` | Temporal & Generative | 2.79 ms | 359 FPS |
| 16 | `redacted_bar` | Privacy Masks | 2.60 ms | 385 FPS |
| 17 | `water_ripple` | Liquid & Physics | 3.74 ms | 267 FPS |
| 18 | `fluid_ink` | Liquid & Physics | 7.71 ms | 130 FPS |
| 19 | `steam_glass` | Liquid & Physics | 3.92 ms | 255 FPS |
| 20 | `motion_fire` | Liquid & Physics | 3.34 ms | 299 FPS |
| 21 | `ferrofluid` | Liquid & Physics | 5.80 ms | 172 FPS |

---

## HTTP, Control API & Security

| Endpoint | Description |
|---|---|
| `GET /camera/<effect>` | OBS Browser Source page (also `/`, `/camera?effect=<id>`) |
| `GET /help` | Interactive studio control dashboard & OBS URL builder |
| `GET /video` | Live `multipart/x-mixed-replace` MJPEG stream (also `/video?effect=<id>`) |
| `GET /snapshot.jpg` | Single live JPEG frame (also `/snapshot.jpg?effect=<id>`) |
| `GET /api/status` (`/health`) | JSON capabilities, Vulkan backend, and all 21 effect definitions |
| `GET /api/state` & `GET /api/events` | Current telemetry JSON & live Server-Sent Events stream |
| `POST /api/control?...` | Live updates: `effect`, `fx`, `strength`, `param1`–`param3`, `palette`, `mirror`, `blink`, `blink_mode`, `wink_left`, `wink_right`, `reset=1` |

### Built-In Security & Resource Limits

- **Loopback by default**: Binds to `127.0.0.1:8789` unless `--host` is explicitly configured.
- **CSRF & DNS-rebinding protection**: Validates `Host` (including port matching on wildcard binds), `Origin` (RFC 6454 default-port handling), and `Sec-Fetch-Site` on state-mutating `POST /api/control` requests; rejects cross-site navigations to `/camera` with `403 Forbidden`; blocks blind cross-site GET state mutations on non-loopback LAN binds when Fetch Metadata is absent.
- **Bounded client & parser limits**: Up to `16` concurrent MJPEG clients and `32` concurrent SSE clients (excess clients receive `503 Service Unavailable` without evicting live viewers); `8 KiB` HTTP request header limit (`431 Request Header Fields Too Large`).

---

## Packaging & Releases

Build audited self-contained Linux artifacts (standalone binary, `.tar.gz`, Type-2 `.AppImage`, `.deb`, and `SHA256SUMS-<arch>.txt`):

```bash
./scripts/package.sh
```

Release binaries target `amd64` and `arm64` on an Ubuntu 22.04 (`glibc >= 2.35`) baseline and are audited for `DT_NEEDED` (glibc base only), non-executable `GNU_STACK`, PIE, Full RELRO, and zero `RPATH`/`RUNPATH`.

---

## License & Third-Party Notices

- `obs-cam-fx` C++20 source code, embedded 8×8 glyph atlas, and all 27 GLSL/SPIR-V compute shaders are released under the [MIT License](LICENSE).
- Embedded eye-tracking models (MediaPipe BlazeFace & Face Landmark with Attention) are **Apache-2.0** licensed, and statically linked runtime libraries (`libjpeg-turbo`, CPU-only `ncnn`, GCC runtime) are documented in [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).
