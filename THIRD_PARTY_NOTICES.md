# Third-party notices

The `obs-cam-fx` C++20 source code, embedded 8×8 glyph atlas, and all 22 GLSL/SPIR-V compute
shaders are released under the [MIT License](LICENSE). All embedded eye-tracking models are
**Apache-2.0** licensed. There are **no** proprietary, GPL, or non-commercial model weights in
this repository or its release binaries.

A self-contained release binary statically links the runtime libraries and embeds the model weights
listed below, each under its own terms. The full licence texts are in `licenses/`;
`scripts/package.sh` joins this file and those texts into `THIRD-PARTY-NOTICES.txt` in the release
tarball and AppImage, and appends them to the `.deb` copyright file.

## Statically linked libraries & embedded models

| Component | Licence | Text |
|---|---|---|
| [libjpeg-turbo](https://libjpeg-turbo.org/) (the distribution's `libturbojpeg.a`; Ubuntu 22.04 for release builds) | IJG licence, Modified BSD-3-Clause, zlib | `licenses/libjpeg-turbo-LICENSE.md`, `licenses/libjpeg-turbo-README.ijg` |
| [Tencent ncnn](https://github.com/Tencent/ncnn) (CPU-only static runtime for eye tracking) | BSD-3-Clause | https://github.com/Tencent/ncnn/blob/master/LICENSE.txt |
| [Google MediaPipe](https://github.com/google-ai-edge/mediapipe) BlazeFace & Face Landmark with Attention models (converted to ncnn format) | Apache-2.0 | https://www.apache.org/licenses/LICENSE-2.0 |
| GCC runtime (`libstdc++`, `libgcc`), linked with `-static-libstdc++ -static-libgcc` | GPL-3.0-or-later with the GCC Runtime Library Exception 3.1, which permits distributing the linked binary under other terms | https://www.gnu.org/licenses/gcc-exception-3.1.html |

This software is based in part on the work of the Independent JPEG Group.

## Dynamically loaded system libraries (not distributed)

| Component | Use | Notes |
|---|---|---|
| GNU C Library (`glibc`) | Standard C runtime | Linked dynamically; Ubuntu 22.04 (`glibc >= 2.35`) baseline |
| Vulkan loader (`libvulkan.so.1`) | GPU compute dispatch | Loaded at run time via `dlopen("libvulkan.so.1")`; zero link-time SDK dependency. Clean-room Vulkan 1.0 C ABI declarations in `src/gpu/vk_api.hpp` match the Khronos Vulkan specification (Apache-2.0) |
