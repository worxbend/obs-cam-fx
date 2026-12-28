# obs-cam-fx

**Real-time Vulkan GPU visual effects studio for OBS Studio on Linux.**

One self-contained C++20 binary that opens your V4L2 webcam once, runs **25 real-time GPU visual effects** through **37 embedded SPIR-V Vulkan Compute shaders** (with automatic multi-threaded CPU fallback), and serves the result as an **OBS Browser Source**, an **MJPEG stream**, or a **`v4l2loopback` virtual camera**.

Built in the same zero-bloat Linux studio architecture as `obs-smartcam` and `anime-cam` (default port `8789`, so all three can run side by side without port conflicts).

---

## Highlights

- **25 GPU Visual Effects** across 6 families — including all signature algorithms implemented natively in Vulkan Compute:
  - **Retro Pixel Art (`pixelize`)**: Adaptive block quantization, Bayer ordered dithering, retro palettes (PICO-8, GameBoy DMG, Endesga-32, Cyberpunk), and sprite contour outlining.
  - **CMYK & Pop-Art Halftone (`halftone`)**: 4-angle rotated CMYK offset screens (`15° / 75° / 0° / 45°`), dot/diamond/line/crosshatch shapes, newsprint grain, and Warhol 2×2 Pop-Art mode.
  - **Weighted Voronoi Stippling (`voronoi_stipple`)**: Authentic Secord (2002) density-weighted stippling on GPU via a **7-stage multi-pass pipeline** — half-res density + edge map, **Jump Flooding Algorithm (`JFA+1`)**, fixed-point atomic centroid accumulation, temporally damped Lloyd relaxation + respawn, and full-res neighborhood anti-aliased dot rendering.
  - **Bitmap-Font ASCII & Glyph Matrix (`ascii`)**: Embedded 8×8 GPU bitmap font atlas (`128` glyphs across ASCII, 2×2 Blocks, Braille, and Katakana) mapping luminance + Sobel directional edges into crisp terminal, ANSI color, amber CRT, or ink-on-paper renders.
  - **Face in the Representation of Mandelbulb (`mandelbulb`)**: Real-time 3-pass **3D raymarched Mandelbulb fractal** (`power 4..12`) whose distance field, surface relief, orbit-trap materials, and Fresnel lighting are sculpted directly by your live camera's portrait heightfield and Sobel normals.
  - **20 More Researched Camera Effects**:
    - *Painterly & Illustrative*: `kuwahara` (4-pass anisotropic oil painting), `stained_glass` (4-pass beveled lead-camed Voronoi glass), `watercolor` (3-pass wet-on-wet wash + backruns), `charcoal` (multi-angle crosshatch + XDoG), `woodcut` (flow-aligned linocut carving).
    - *Retro Display & Print*: `crt` (curved phosphor CRT + aperture grille + VHS jitter), `gameboy` (authentic DMG dot-matrix LCD), `risograph` (misregistered soy-ink plates), `dither` (Obra-Dinn 1-bit blue-noise/Bayer), `thermal` (FLIR Ironbow/Inferno/Arctic/White-Hot).
    - *Cyber & Glitch*: `matrix_rain` (GPU glyph-atlas digital rain silhouette), `glitch` (motion-reactive datamosh & RGB slice tear), `neon_edges` (4-pass glowing cyberpunk wireframe), `hologram` (3D volumetric hologram projection).
    - *3D, Fractal, Optical & Persistent Temporal*: `julia_face` (live portrait Julia fractal), `reaction_diffusion` (persistent GPU Gray-Scott Turing coral simulation), `relief_sculpture` (3D metallic/marble MatCap bas-relief), `kaleidoscope` (N-fold prism symmetry), `slit_scan` (temporal laser time-warp ribbon), `motion_echo` (prismatic frame-delta ghost trails).
- **Zero-Allocation Vulkan 1.0/1.1 Compute Engine**: Dynamically loads `libvulkan.so.1` via `dlopen` (zero link-time Vulkan SDK or header dependency, automatic CPU fallback via `--cpu` or when no GPU is present). Persistent mapped staging buffers, single-submission multi-pass command buffers with compute barriers, and zero-overhead idle gating when no viewer is connected.
- **200–430 FPS at 1280×720** on an AMD Radeon RX 580 (mean **3.3 ms / 301 FPS** across all 25 effects including full host↔GPU transfer).

---

## Quick Start

### 1. Build from Source

Dependencies: C++20 compiler (`g++` or `clang++`), `cmake` ≥ 3.20, `ninja`, `pkg-config`, `libturbojpeg`, and `glslc` (from `shaderc`) or `glslangValidator`.

```bash
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

### 2. List All Effects & Run Live

```bash
# List all 25 effects, parameters, and palettes
./build/obs-cam-fx --list-effects

# List connected V4L2 webcams
./build/obs-cam-fx --list-devices

# Launch live on camera 0 with Mandelbulb Face effect
./build/obs-cam-fx --device 0 --effect mandelbulb

# One-shot image processing (GPU or --cpu)
./build/obs-cam-fx --image photo.jpg --effect voronoi_stipple --out stippled.jpg

# Test live server with a still JPEG instead of a webcam
./build/obs-cam-fx --test-source photo.jpg --effect pixelize
```

### 3. Connect to OBS Studio

Add **Sources → `+` → Browser**:
- **URL:** `http://127.0.0.1:8789/camera/<effect>` (for example `http://127.0.0.1:8789/camera/pixelize?palette=0&strength=1`)
- **Width × Height:** `1280 × 720` (matching `--width` / `--height`)
- **Control Dashboard & Gallery:** Open `http://127.0.0.1:8789/help` in any browser for live sliders, palette switching, and copyable OBS URLs.
- **Virtual Camera (`v4l2loopback`):** Pass `--loopback /dev/video10` to stream into Zoom, Meet, Discord, or OBS Video Capture.

---

## Interactive Controls (OBS *Interact* on `/camera`)

| Key | Action |
|---|---|
| `n` / `p` (or `→` / `←`) | Next / previous effect |
| `1` – `4` | Switch effect palette (`0`..`3`) |
| `[` / `]` | Strength `-0.1` / `+0.1` |
| `-` / `=` | Primary control (`param1`) `-0.1` / `+0.1` |
| `o` | Toggle FX on / off (bypass) |
| `m` | Toggle mirror |
| `r` | Reset temporal / Voronoi / Turing state |
| `d` | Toggle live debug HUD (FPS, GPU ms, active params) |

---

## All 25 Effects & 1280×720 Vulkan Performance

Measured on **AMD Radeon RX 580 (RADV POLARIS10)** at `1280×720` (steady-state full round-trip: upload + multi-pass compute + readback):

| # | Effect ID | Category | Passes | 720p GPU Time | 720p FPS |
|---:|---|---|---:|---:|---:|
| 1 | `pixelize` | Signature | 2 | 2.85 ms | 351 FPS |
| 2 | `halftone` | Signature | 1 | 2.95 ms | 339 FPS |
| 3 | `voronoi_stipple` | Signature | 7-stage JFA+Lloyd | 4.48 ms | 223 FPS |
| 4 | `ascii` | Signature | 2 | 2.62 ms | 381 FPS |
| 5 | `mandelbulb` | Signature | 3 (3D raymarch) | 5.01 ms | 200 FPS |
| 6 | `kuwahara` | Painterly | 4 | 8.68 ms | 115 FPS |
| 7 | `stained_glass` | Painterly | 4 | 3.88 ms | 258 FPS |
| 8 | `watercolor` | Painterly | 3 | 3.28 ms | 305 FPS |
| 9 | `charcoal` | Illustrative | 1 | 3.09 ms | 323 FPS |
| 10 | `woodcut` | Illustrative | 2 | 4.59 ms | 218 FPS |
| 11 | `crt` | Retro Display | 1 | 2.82 ms | 354 FPS |
| 12 | `gameboy` | Retro Display | 1 | 2.59 ms | 386 FPS |
| 13 | `risograph` | Print | 1 | 2.55 ms | 393 FPS |
| 14 | `dither` | Print | 1 | 2.64 ms | 379 FPS |
| 15 | `thermal` | Retro Display | 1 | 3.07 ms | 326 FPS |
| 16 | `matrix_rain` | Cyber | 1 | 3.21 ms | 312 FPS |
| 17 | `glitch` | Cyber | 1 | 2.79 ms | 359 FPS |
| 18 | `neon_edges` | Cyber | 4 | 3.69 ms | 271 FPS |
| 19 | `hologram` | Cyber | 1 | 2.43 ms | 412 FPS |
| 20 | `julia_face` | 3D & Fractal | 1 | 2.35 ms | 425 FPS |
| 21 | `reaction_diffusion` | Temporal | 5 (4 PDE + render) | 3.03 ms | 330 FPS |
| 22 | `relief_sculpture` | 3D & Fractal | 1 | 2.84 ms | 352 FPS |
| 23 | `kaleidoscope` | Optical | 1 | 2.29 ms | 436 FPS |
| 24 | `slit_scan` | Temporal | 1 | 2.33 ms | 430 FPS |
| 25 | `motion_echo` | Temporal | 1 | 2.79 ms | 359 FPS |

---

## HTTP & Control API

| Endpoint | Description |
|---|---|
| `GET /camera/<effect>` | OBS Browser Source page (also `/` and `/camera`) |
| `GET /help` | Interactive studio control dashboard & OBS URL builder |
| `GET /video` | Live `multipart/x-mixed-replace` MJPEG stream |
| `GET /snapshot.jpg` | Single live JPEG frame |
| `GET /api/status` (`/health`) | JSON capabilities, Vulkan backend, and all 25 effect definitions |
| `GET /api/state` & `GET /api/events` | Current telemetry JSON & live Server-Sent Events stream |
| `POST /api/control?...` | Live updates: `effect`, `fx`, `strength`, `param1`, `param2`, `param3`, `palette`, `mirror`, `reset=1` |

---

## License

Released under the [MIT License](LICENSE).
