#pragma once

// =============================================================================
// UNIFIED GPU SHADER CONTRACT FOR ALL 16 OBS-CAM-FX EFFECTS (22 COMPUTE SHADERS)
// =============================================================================
//
// Target: GLSL 450 compiled to SPIR-V 1.0 (`glslc --target-env=vulkan1.0 -O`).
//
// 1. WORKGROUP SIZES
//    - All 2D image passes:  layout(local_size_x = 16, local_size_y = 16, local_size_z = 1) in;
//
// 2. PUSH CONSTANTS (48 bytes, std430, VK_SHADER_STAGE_COMPUTE_BIT)
//    layout(push_constant) uniform PushParams {
//        uint  width;        // frame width in pixels
//        uint  height;       // frame height in pixels
//        uint  frame_index;  // monotonically increasing per-effect frame counter (0 on first/reset frame)
//        uint  flags;        // bit 0:     mirror (1 = horizontal flip when reading InputBuf/PrevBuf)
//                            // bit 1:     reset_state (1 = first frame / effect switch / resize)
//                            // bits 8..15:  pass_index (0..255)
//                            // bits 16..23: palette_id (0..255, effects use 0..3; pixelize also supports 4..7)
//        float time_sec;     // elapsed seconds
//        float strength;     // 0..1 blend between original camera and effect output
//        float param1;       // 0..1 primary effect control
//        float param2;       // 0..1 secondary effect control
//        float param3;       // 0..1 tertiary effect control
//        float aux0;         // pass-specific (e.g., blur axis 0/1, dt_sec, ripple_x)
//        float aux1;         // pass-specific (e.g., ripple_y)
//        float aux2;         // pass-specific (e.g., ripple_style)
//    } pc;
//
// 3. DESCRIPTOR SET 0 (9 VK_DESCRIPTOR_TYPE_STORAGE_BUFFER bindings, all bound for every dispatch)
//    - binding 0: InputBuf  { uint pixels[]; }  // W*H packed RGBA8 little-endian
//    - binding 1: OutputBuf { uint pixels[]; }  // W*H packed RGBA8 little-endian (final output written here)
//    - binding 2: PingBuf   { vec4 data[];   }  // W*H float4 intermediate buffer A
//    - binding 3: PongBuf   { vec4 data[];   }  // W*H float4 intermediate buffer B
//    - binding 4: PrevBuf   { uint pixels[]; }  // W*H previous frame packed RGBA8 (updated for glitch & motion_echo)
//    - binding 5: StateBuf  { vec4 data[];   }  // W*H persistent temporal float4 state (zeroed on effect switch / resize)
//    - binding 6: GlyphBuf  { uint rows[];   }  // 128 glyphs * 2 uints = 256 uints (1024 bytes); see core/glyph_atlas.hpp
//    - binding 7: AuxBufA   { vec4 data[];   }  // auxiliary float4 buffer (face oval & eye data for redacted_bar)
//    - binding 8: AuxBufB   { uint data[];   }  // auxiliary uint buffer
//
// 4. MIRRORING INVARIANT
//    - Bit 0 of `pc.flags` (`(pc.flags & 1u) != 0u`) MUST be applied ONLY when reading InputBuf (0) or PrevBuf (4).
//    - All intermediate buffers (PingBuf, PongBuf, StateBuf, AuxBufA, AuxBufB) and OutputBuf are in output screen space.
//
// 5. MULTI-PASS BARRIER INVARIANT
//    - VulkanEngine inserts a global VkMemoryBarrier (SHADER_WRITE -> SHADER_READ | SHADER_WRITE, COMPUTE -> COMPUTE)
//      between every two dispatches inside the single per-frame command buffer.

#include <cstdint>

namespace camfx {

inline constexpr uint32_t kShaderBindingCount = 9;
inline constexpr uint32_t kWorkgroupSize2D = 16;

inline constexpr uint32_t kAuxAMinElements = 1024;
inline constexpr uint32_t kAuxBMinElements = 256;

inline constexpr uint32_t kFlagMirror = 1u << 0u;
inline constexpr uint32_t kFlagResetState = 1u << 1u;

struct alignas(4) PushParams {
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t frame_index = 0;
    uint32_t flags = 0;
    float time_sec = 0.0f;
    float strength = 1.0f;
    float param1 = 0.5f;
    float param2 = 0.5f;
    float param3 = 0.5f;
    float aux0 = 0.0f;
    float aux1 = 0.0f;
    float aux2 = 0.0f;
};

static_assert(sizeof(PushParams) == 48, "PushParams must be exactly 48 bytes (std430)");

inline uint32_t pack_push_flags(bool mirror, bool reset_state, uint32_t pass_index, uint32_t palette_id) {
    uint32_t f = 0;
    if (mirror) f |= kFlagMirror;
    if (reset_state) f |= kFlagResetState;
    f |= (pass_index & 0xFFu) << 8u;
    f |= (palette_id & 0xFFu) << 16u;
    return f;
}

inline uint32_t div_ceil(uint32_t a, uint32_t b) {
    return (a + b - 1u) / b;
}

} // namespace camfx
