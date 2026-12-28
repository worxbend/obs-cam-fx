# Changelog

All notable changes to `obs-cam-fx` are recorded here. The format follows
[Keep a Changelog](https://keepachangelog.com/en/1.1.0/) and the project uses
[Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [Unreleased]

## [0.1.0] - 2026-12-28

First release of `obs-cam-fx`, a self-contained real-time Vulkan GPU visual effects studio for
OBS Studio on Linux.

### Added

- **25 real-time visual effects** across **37 embedded SPIR-V 1.0 compute shaders** with automatic
  multi-threaded C++20 CPU fallback (`--cpu` or when no Vulkan GPU/driver is present):
  - *Signature*: `pixelize`, `halftone`, `voronoi_stipple` (7-stage JFA+1 & Lloyd relaxation),
    `ascii` (embedded 8×8 glyph atlas across ASCII, Blocks, Braille, Katakana), `mandelbulb`
    (3-pass 3D raymarched Mandelbulb portrait sculpture).
  - *Painterly & Illustrative*: `kuwahara`, `stained_glass`, `watercolor`, `charcoal`, `woodcut`.
  - *Retro Display & Print*: `crt`, `gameboy`, `risograph`, `dither`, `thermal`.
  - *Cyber, 3D Fractal, Optical & Temporal*: `matrix_rain`, `glitch`, `neon_edges`, `hologram`,
    `julia_face`, `reaction_diffusion` (persistent Gray-Scott Turing simulation),
    `relief_sculpture`, `kaleidoscope`, `slit_scan`, `motion_echo`.
- Zero-SDK dynamic Vulkan 1.0 compute engine (`dlopen("libvulkan.so.1")`) with persistent mapped
  staging buffers and single-submission multi-pass command buffers.
- Decoupled 3-stage live pipeline with zero-overhead idle gating, latest-wins frame slots, and
  automatic V4L2 camera reconnect backoff.
- Built-in HTTP/1.1 studio server on default port `8789`:
  - OBS Browser Source view at `/camera/<effect>` with keyboard shortcuts (`n`/`p`, `1`–`4`,
    `[`/`]`, `-`/`=`, `m`, `o`, `r`, `d`) and debug HUD.
  - Interactive control dashboard & gallery at `/help`.
  - Live MJPEG stream at `/video`, `/snapshot.jpg`, `/api/status`, `/api/state`, SSE
    `/api/events`, and `POST /api/control`.
- Optional `v4l2loopback` virtual camera output (`--loopback /dev/videoN`), one-shot JPEG mode
  (`--image` / `--out`), and still-image live testing (`--test-source`).
- Self-contained Linux release packaging for `amd64` and `arm64` (Ubuntu 22.04 / `glibc >= 2.35`
  baseline): standalone binary, `.tar.gz`, Type-2 `.AppImage`, `.deb`, and `SHA256SUMS.txt` with
  Sigstore SLSA build provenance attestations.

[Unreleased]: https://github.com/worxbend/obs-cam-fx/compare/v0.1.0...HEAD
[0.1.0]: https://github.com/worxbend/obs-cam-fx/releases/tag/v0.1.0
