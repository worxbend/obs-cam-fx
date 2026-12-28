#pragma once

// Shared 8x8 bitmap glyph atlas uploaded once to Vulkan GlyphBuf (binding 6)
// and also sampled directly by the CPU fallback for `ascii` and `matrix_rain`.
//
// Packing contract (128 glyphs * 2 uint32_t = 256 uint32_t = 1024 bytes):
//   word0 = rows[g*2 + 0]: row 0 in bits 0..7, row 1 in 8..15, row 2 in 16..23, row 3 in 24..31
//   word1 = rows[g*2 + 1]: row 4 in bits 0..7, row 5 in 8..15, row 6 in 16..23, row 7 in 24..31
//   Within each row byte: bit 7 (0x80) = leftmost pixel (x=0), bit 0 (0x01) = rightmost pixel (x=7).
//
// Glyph Bank Layout (4 banks of 32 glyphs each):
//   Bank 0 ( 0..31): Perceptual ASCII density ramp (0..15: ' ' . , : ; i ! + = ? o a # % @ $),
//                    thin directional edges (16..19: - / | \),
//                    bold directional edges (20..23: = / H \),
//                    extra glyphs (24..31: * ~ ^ < > [ ] X)
//   Bank 1 (32..63): Exact 2x2 quadrant blocks (32..47: bit0=TL, bit1=TR, bit2=BL, bit3=BR),
//                    shade & block ramps (48..55: empty, 25%, 50%, 75%, full, low, mid, top),
//                    box/geometric glyphs (56..63)
//   Bank 2 (64..95): 32 density-ordered 2x4 Braille dot patterns
//   Bank 3 (96..127): 32 iconic half-width Katakana glyphs (for ASCII Katakana & Matrix Rain)

#include <array>
#include <cstddef>
#include <cstdint>

namespace camfx {

inline constexpr size_t kGlyphCount = 128;
inline constexpr size_t kGlyphWords = kGlyphCount * 2; // 256 uint32_t = 1024 bytes

// Returns the packed 256-word atlas ready for direct GPU upload into GlyphBuf.
const std::array<uint32_t, kGlyphWords>& glyph_atlas_words();

// Samples a single pixel (gx, gy in 0..7) of glyph `glyph_id` (0..127). Returns 0 or 1.
inline uint8_t sample_glyph_pixel(uint32_t glyph_id, int gx, int gy) {
    const auto& words = glyph_atlas_words();
    const uint32_t g = glyph_id & 127u;
    const int x = gx < 0 ? 0 : (gx > 7 ? 7 : gx);
    const int y = gy < 0 ? 0 : (gy > 7 ? 7 : gy);
    const uint32_t word = words[g * 2u + static_cast<uint32_t>(y >> 2)];
    const uint32_t row_byte = (word >> static_cast<uint32_t>((y & 3) * 8)) & 0xFFu;
    return static_cast<uint8_t>((row_byte >> static_cast<uint32_t>(7 - x)) & 1u);
}

} // namespace camfx
