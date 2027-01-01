# Changelog

All notable changes to `obs-cam-fx` are recorded here. The format follows
[Keep a Changelog](https://keepachangelog.com/en/1.1.0/) and the project uses
[Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [Unreleased]

## [0.1.0] - 2027-01-02

First release of `obs-cam-fx`, a self-contained real-time Vulkan GPU visual effects studio for
OBS Studio on Linux.

### Added

- **21 real-time visual effects** across **27 embedded SPIR-V 1.0 compute shaders** with automatic
  multi-threaded C++20 CPU fallback (`--cpu` or when no Vulkan GPU/driver is present):
  - *Signature*: `pixelize`, `halftone`, `ascii` (embedded 8×8 glyph atlas across ASCII, Blocks,
    Braille, and Katakana).
  - *Painterly & Illustrative*: `kuwahara`, `watercolor`, `charcoal`, `woodcut`.
  - *Retro Display & Print*: `crt`, `gameboy`, `risograph`, `dither`.
  - *Cyber, 3D & Temporal*: `glitch`, `neon_edges`, `relief_sculpture`, `motion_echo`.
  - *Privacy Masks*: `redacted_bar` (eye-tracked rotating `[REDACTED]` bar, mosaic eye censor,
    cyber glitch bar, or full-face mosaic).
  - *Liquid & Physics (pure-GPU motion-reactive simulations)*: `water_ripple` (2D wave PDE +
    Snell refraction + Jacobian caustics), `fluid_ink` (pure-GPU Lucas-Kanade optical flow +
    Navier-Stokes ink & liquid warp), `steam_glass` (wipeable foggy/frosted glass + sliding
    raindrops), `motion_fire` (buoyant curl-noise flames, embers & heat shimmer), `ferrofluid`
    (motion-magnetized liquid mercury & Rosensweig spikes with thin-film iridescence).
- **Real-time eye-tracking Blink & Wink Triggers** powered by embedded Apache-2.0 MediaPipe
  BlazeFace + 468-pt Face Landmark with Attention models running on static CPU-only `ncnn`
  (`--blink`, `--blink-mode`, `--wink-left`, `--wink-right`, `b` hotkey, and `blink_fx_overlay`
  compute shader).
- Zero-SDK dynamic Vulkan 1.0 compute engine (`dlopen("libvulkan.so.1")`) with persistent mapped
  staging buffers (`VK_WHOLE_SIZE`), aligned 32-bit PCIe write-combining transfers, single-submission
  multi-pass command buffers, and fence-timeout / `VK_ERROR_DEVICE_LOST` recovery.
- Decoupled 3-stage live pipeline with zero-overhead idle gating, latest-wins frame slots,
  exception/OOM worker guards, and automatic V4L2 camera reconnect backoff (with non-zero exit on
  permanent disconnect).
- Built-in HTTP/1.1 studio server on default port `8789`:
  - OBS Browser Source view at `/camera/<effect>` (and `/camera?effect=<id>`) with keyboard
    shortcuts (`n`/`p`/`e`, `1`–`4`, `[`/`]`, `-`/`=`, `b`, `m`, `o`, `r`, `d`) and debug HUD.
  - Interactive control dashboard & gallery at `/help` (DOM-safe rendering without SSE thrashing).
  - Live MJPEG stream at `/video` (`S420`, `TJFLAG_FASTDCT`, default quality `88`), `/snapshot.jpg`,
    `/api/status`, `/api/state`, SSE `/api/events`, and `POST /api/control`.
  - Hardened CSRF/DNS-rebinding defenses: `Host`/`Origin`/`Sec-Fetch-Site` validation, cross-site
    `/camera` navigation `403` guard, non-loopback blind GET mutation guard, and non-evicting
    `503 Service Unavailable` caps for MJPEG (16) and SSE (32) clients.
- Optional `v4l2loopback` virtual camera output (`--loopback /dev/videoN`), one-shot JPEG mode
  (`--image` / `--out`), and still-image live testing (`--test-source`).
- Full CTest verification matrix (7 test suites including `web_js_syntax`, Vulkan GPU + CPU
  fallback, ASan+UBSan+LSan, and TSan `tsan_safe`) and self-contained Linux release packaging for
  `amd64` and `arm64` (Ubuntu 22.04 / `glibc >= 2.35` baseline): standalone binary, `.tar.gz`,
  Type-2 `.AppImage`, `.deb`, and `SHA256SUMS.txt` with Sigstore SLSA build provenance attestations.

[Unreleased]: https://github.com/worxbend/obs-cam-fx/compare/v0.1.0...HEAD
[0.1.0]: https://github.com/worxbend/obs-cam-fx/releases/tag/v0.1.0
