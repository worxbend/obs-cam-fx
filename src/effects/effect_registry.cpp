#include "effects/effect_registry.hpp"

#include "core/format_utils.hpp"

#include <sstream>

namespace camfx {

namespace {

std::vector<EffectInfo> build_effect_registry() {
    std::vector<EffectInfo> list;
    list.reserve(25);

    // =========================================================================
    // Group 1: Signature Effects (5)
    // =========================================================================

    list.push_back(EffectInfo{
        .id = "pixelize",
        .display_name = "Retro Pixel Art",
        .category = "Signature",
        .description = "Adaptive block-quantized pixel art with Bayer ordered dithering, perceptual retro palettes, and sprite edge outlining.",
        .param1 = {"Pixel Size", 0.29f},
        .param2 = {"Dither Strength", 0.40f},
        .param3 = {"Edge Outline", 0.45f},
        .palettes = {"PICO-8", "GameBoy DMG", "Endesga-32", "Cyberpunk"},
        .default_palette = 0,
        .max_palette = 7,
        .temporal = true,
        .one_shot_warmup_frames = 1,
        .one_shot_time_sec = 0.0f,
        .passes = {
            {"pixelize", DispatchKind::Full2D, 0, 0.0f, 0.0f, 0.0f, false},
            {"pixelize", DispatchKind::Full2D, 1, 0.0f, 0.0f, 0.0f, false},
        },
    });

    list.push_back(EffectInfo{
        .id = "halftone",
        .display_name = "CMYK & Pop-Art Halftone",
        .category = "Signature",
        .description = "4-angle rotated CMYK offset halftone screening (15/75/0/45 deg) with dot/diamond/line/crosshatch shapes and Warhol Pop-Art mode.",
        .param1 = {"Screen Pitch", 0.32f},
        .param2 = {"Dot Shape", 0.10f},
        .param3 = {"Grain & Contrast", 0.45f},
        .palettes = {"CMYK Newsprint", "Noir Manga", "Pop-Art Duotone", "Warhol 2x2 Quad"},
        .default_palette = 0,
        .max_palette = 3,
        .temporal = false,
        .one_shot_warmup_frames = 1,
        .one_shot_time_sec = 0.0f,
        .passes = {
            {"halftone", DispatchKind::Full2D, 0, 0.0f, 0.0f, 0.0f, false},
        },
    });

    list.push_back(EffectInfo{
        .id = "voronoi_stipple",
        .display_name = "Weighted Voronoi Stippling",
        .category = "Signature",
        .description = "Secord (2002) density-weighted Voronoi stippling on GPU via multi-pass Jump Flooding (JFA+1), atomic centroids, and Lloyd relaxation.",
        .param1 = {"Site Count", 0.40f},
        .param2 = {"Dot Size", 0.45f},
        .param3 = {"Relaxation Speed", 0.45f},
        .palettes = {"India Ink", "Pointillism Color", "Blueprint", "Neon Chalkboard"},
        .default_palette = 0,
        .max_palette = 3,
        .temporal = true,
        .one_shot_warmup_frames = 20,
        .one_shot_time_sec = 0.0f,
        // Handled by VulkanEngine::record_voronoi_passes() with dynamic JFA step count;
        // list all 7 shader names here for introspection and validation.
        .passes = {
            {"voronoi_stipple_init", DispatchKind::Full2D, 0, 0.0f, 0.0f, 0.0f, false},
            {"voronoi_stipple_density", DispatchKind::Half2D, 1, 0.0f, 0.0f, 0.0f, false},
            {"voronoi_stipple_splat", DispatchKind::Full2D, 2, 0.0f, 0.0f, 0.0f, false},
            {"voronoi_stipple_jfa", DispatchKind::Half2D, 3, 0.0f, 0.0f, 0.0f, false},
            {"voronoi_stipple_accum", DispatchKind::Half2D, 4, 0.0f, 0.0f, 0.0f, false},
            {"voronoi_stipple_relax", DispatchKind::Full2D, 5, 0.0f, 0.0f, 0.0f, false},
            {"voronoi_stipple_render", DispatchKind::Full2D, 6, 0.0f, 0.0f, 0.0f, false},
        },
    });

    list.push_back(EffectInfo{
        .id = "ascii",
        .display_name = "Terminal ASCII & Glyph Matrix",
        .category = "Signature",
        .description = "Embedded 8x8 bitmap font GPU renderer mapping luminance and Sobel edges to ASCII, Blocks, Braille, or Katakana glyphs.",
        .param1 = {"Cell Size", 0.14f},
        .param2 = {"Character Set", 0.10f},
        .param3 = {"Glow & CRT", 0.45f},
        .palettes = {"Terminal Green", "Amber CRT", "Full-Color ANSI", "Ink on Paper"},
        .default_palette = 2,
        .max_palette = 3,
        .temporal = true,
        .one_shot_warmup_frames = 1,
        .one_shot_time_sec = 0.0f,
        .passes = {
            {"ascii", DispatchKind::Full2D, 0, 0.0f, 0.0f, 0.0f, false},
            {"ascii", DispatchKind::Full2D, 1, 0.0f, 0.0f, 0.0f, false},
        },
    });

    list.push_back(EffectInfo{
        .id = "mandelbulb",
        .display_name = "Mandelbulb Face",
        .category = "Signature",
        .description = "Real-time 3D GPU-raymarched Mandelbulb fractal sculpted by live portrait luminance relief, Sobel surface normals, and Fresnel lighting.",
        .param1 = {"Fractal Power", 0.50f},
        .param2 = {"Fractal Detail", 0.55f},
        .param3 = {"Fresnel & Glow", 0.55f},
        .palettes = {"Gold & Obsidian", "Iridescent Bismuth", "Cosmic Nebula", "Marble & Jade"},
        .default_palette = 0,
        .max_palette = 3,
        .temporal = true,
        .one_shot_warmup_frames = 1,
        .one_shot_time_sec = 0.6f,
        .passes = {
            {"mandelbulb", DispatchKind::Full2D, 0, 0.0f, 0.0f, 0.0f, false},
            {"mandelbulb", DispatchKind::Half2D, 1, 0.0f, 0.0f, 0.0f, false},
            {"mandelbulb", DispatchKind::Full2D, 2, 0.0f, 0.0f, 0.0f, false},
        },
    });

    // =========================================================================
    // Group 2: Painterly & Illustrative (5)
    // =========================================================================

    list.push_back(EffectInfo{
        .id = "kuwahara",
        .display_name = "Anisotropic Kuwahara Oil",
        .category = "Painterly",
        .description = "Multi-pass impasto oil painting with Di Zenzo Scharr structure tensor, Gaussian smoothing, and 8-sector anisotropic Kuwahara brushwork.",
        .param1 = {"Brush Radius", 0.55f},
        .param2 = {"Edge Sharpness", 0.60f},
        .param3 = {"Impasto & Canvas", 0.45f},
        .palettes = {"Natural Oil", "Van Gogh Impasto", "Rembrandt Chiaroscuro", "Monet Pastel"},
        .default_palette = 0,
        .max_palette = 3,
        .temporal = true,
        .one_shot_warmup_frames = 1,
        .one_shot_time_sec = 0.0f,
        .passes = {
            {"kuwahara_tensor", DispatchKind::Full2D, 0, 0.0f, 0.0f, 0.0f, false},
            {"kuwahara_blur", DispatchKind::Full2D, 1, 0.0f, 0.0f, 0.0f, false},
            {"kuwahara_blur", DispatchKind::Full2D, 2, 1.0f, 0.0f, 0.0f, false},
            {"kuwahara", DispatchKind::Full2D, 3, 0.0f, 0.0f, 0.0f, false},
        },
    });

    list.push_back(EffectInfo{
        .id = "stained_glass",
        .display_name = "Lead-Camed Stained Glass",
        .category = "Painterly",
        .description = "Cathedral stained-glass Voronoi mosaic with uniform beveled lead cames, wavy glass refraction, and backlit jewel speculars.",
        .param1 = {"Cell Size", 0.38f},
        .param2 = {"Lead Width", 0.45f},
        .param3 = {"Jewel Backlight", 0.60f},
        .palettes = {"Cathedral Jewel", "Tiffany Lamp", "Arctic Frost", "Gothic Rose"},
        .default_palette = 0,
        .max_palette = 3,
        .temporal = true,
        .one_shot_warmup_frames = 1,
        .one_shot_time_sec = 0.0f,
        .passes = {
            {"stained_glass", DispatchKind::Full2D, 0, 0.0f, 0.0f, 0.0f, false},
            {"stained_glass", DispatchKind::Full2D, 1, 0.0f, 0.0f, 0.0f, false},
            {"stained_glass", DispatchKind::Full2D, 2, 0.0f, 0.0f, 0.0f, false},
            {"stained_glass", DispatchKind::Full2D, 3, 0.0f, 0.0f, 0.0f, false},
        },
    });

    list.push_back(EffectInfo{
        .id = "watercolor",
        .display_name = "Wet-on-Wet Watercolor",
        .category = "Painterly",
        .description = "Multi-pass wet-on-wet watercolor with edge-preserving bilateral washes, pigment backruns, granulation, and cold-press paper.",
        .param1 = {"Wash & Wobble", 0.55f},
        .param2 = {"Pigment Backruns", 0.60f},
        .param3 = {"Paper & Granulation", 0.55f},
        .palettes = {"Cold-Press Natural", "Botanical", "Indigo & Sienna", "Sunset Gouache"},
        .default_palette = 0,
        .max_palette = 3,
        .temporal = true,
        .one_shot_warmup_frames = 1,
        .one_shot_time_sec = 0.0f,
        .passes = {
            {"watercolor_wash", DispatchKind::Full2D, 0, 0.0f, 0.0f, 0.0f, false},
            {"watercolor_wash", DispatchKind::Full2D, 1, 1.0f, 0.0f, 0.0f, false},
            {"watercolor_wash", DispatchKind::Full2D, 2, 2.0f, 0.0f, 0.0f, false},
            {"watercolor", DispatchKind::Full2D, 3, 0.0f, 0.0f, 0.0f, false},
        },
    });

    list.push_back(EffectInfo{
        .id = "charcoal",
        .display_name = "Crosshatched Charcoal & Ink",
        .category = "Painterly",
        .description = "Expressive hand-drawn portrait combining XDoG charcoal outlines, 4-layer organic crosshatching, smudging, and laid paper tooth.",
        .param1 = {"Hatch Spacing", 0.45f},
        .param2 = {"XDoG Outlines", 0.55f},
        .param3 = {"Smudge & Paper", 0.50f},
        .palettes = {"Vine Charcoal", "Sanguine Chalk", "Archival Graphite", "Chiaroscuro Chalk"},
        .default_palette = 0,
        .max_palette = 3,
        .temporal = true,
        .one_shot_warmup_frames = 1,
        .one_shot_time_sec = 0.0f,
        .passes = {
            {"charcoal", DispatchKind::Full2D, 0, 0.0f, 0.0f, 0.0f, false},
            {"charcoal", DispatchKind::Full2D, 1, 0.0f, 0.0f, 0.0f, false},
            {"charcoal", DispatchKind::Full2D, 2, 0.0f, 0.0f, 0.0f, false},
        },
    });

    list.push_back(EffectInfo{
        .id = "woodcut",
        .display_name = "Flow-Aligned Woodcut",
        .category = "Painterly",
        .description = "Linocut and woodblock relief engraving with Moire-free LIC flow-aligned carved grooves, key-block contours, and duotone ink.",
        .param1 = {"Groove Spacing", 0.42f},
        .param2 = {"Block Contrast", 0.58f},
        .param3 = {"Woodgrain & Ink", 0.45f},
        .palettes = {"Classic Linocut", "Ukiyo-e Woodblock", "Poster Print", "Copperplate Sepia"},
        .default_palette = 0,
        .max_palette = 3,
        .temporal = true,
        .one_shot_warmup_frames = 1,
        .one_shot_time_sec = 0.0f,
        .passes = {
            {"woodcut", DispatchKind::Full2D, 0, 0.0f, 0.0f, 0.0f, false},
            {"woodcut", DispatchKind::Full2D, 1, 0.0f, 0.0f, 0.0f, false},
            {"woodcut", DispatchKind::Full2D, 2, 0.0f, 0.0f, 0.0f, false},
            {"woodcut", DispatchKind::Full2D, 3, 0.0f, 0.0f, 0.0f, false},
        },
    });

    // =========================================================================
    // Group 3: Retro Display & Print (5)
    // =========================================================================

    list.push_back(EffectInfo{
        .id = "crt",
        .display_name = "CRT Phosphor / VHS",
        .category = "Retro Display",
        .description = "Curved glass phosphor CRT with RGB aperture grille/slot masks, beam-modulated scanlines, NTSC chroma bleed, bloom, and VHS wear.",
        .param1 = {"Curvature & Bezel", 0.40f},
        .param2 = {"Scanlines & Mask", 0.55f},
        .param3 = {"Bloom & VHS Wear", 0.35f},
        .palettes = {"Trinitron Grille", "Consumer Slot TV", "Arcade CRT", "VHS Deck 1988"},
        .default_palette = 0,
        .max_palette = 3,
        .temporal = false,
        .one_shot_warmup_frames = 1,
        .one_shot_time_sec = 1.2f,
        .passes = {
            {"crt", DispatchKind::Full2D, 0, 0.0f, 0.0f, 0.0f, false},
            {"crt", DispatchKind::Full2D, 1, 0.0f, 0.0f, 0.0f, false},
            {"crt", DispatchKind::Full2D, 2, 0.0f, 0.0f, 0.0f, false},
        },
    });

    list.push_back(EffectInfo{
        .id = "gameboy",
        .display_name = "Dot-Matrix Handheld LCD",
        .category = "Retro Display",
        .description = "Authentic 4-shade handheld dot-matrix LCD with Bayer 4x4 dithering, inter-dot grid, reflective drop shadows, and LCD ghosting.",
        .param1 = {"Dot Matrix Size", 0.45f},
        .param2 = {"Contrast & Dither", 0.50f},
        .param3 = {"Grid & Ghosting", 0.50f},
        .palettes = {"DMG Olive", "Pocket Gray", "Virtual Red LED", "Backlit Amber"},
        .default_palette = 0,
        .max_palette = 3,
        .temporal = true,
        .one_shot_warmup_frames = 1,
        .one_shot_time_sec = 0.0f,
        .passes = {
            {"gameboy", DispatchKind::Full2D, 0, 0.0f, 0.0f, 0.0f, false},
            {"gameboy", DispatchKind::Full2D, 1, 0.0f, 0.0f, 0.0f, false},
        },
    });

    list.push_back(EffectInfo{
        .id = "risograph",
        .display_name = "Risograph Overprint",
        .category = "Print & Halftone",
        .description = "Multi-drum soy-ink Risograph print with physical plate misregistration, stochastic stencil grain, and subtractive overprinting.",
        .param1 = {"Misregistration", 0.45f},
        .param2 = {"Grain & Contrast", 0.50f},
        .param3 = {"Paper & Ink", 0.55f},
        .palettes = {"Coral & Teal", "CMY Indie Zine", "Crimson & Navy", "Mint & Violet"},
        .default_palette = 0,
        .max_palette = 3,
        .temporal = false,
        .one_shot_warmup_frames = 1,
        .one_shot_time_sec = 0.0f,
        .passes = {
            {"risograph", DispatchKind::Full2D, 0, 0.0f, 0.0f, 0.0f, false},
            {"risograph", DispatchKind::Full2D, 1, 0.0f, 0.0f, 0.0f, false},
        },
    });

    list.push_back(EffectInfo{
        .id = "dither",
        .display_name = "1-Bit Obra-Dinn Dither",
        .category = "Print & Halftone",
        .description = "Crisp 1-bit duotone dithering with DoG unsharp facial boost, Sobel feature inking, and CDF-equalized Bayer 8x8 / Blue-Noise mix.",
        .param1 = {"Pixel Scale", 0.45f},
        .param2 = {"Unsharp & Edge Ink", 0.55f},
        .param3 = {"Bayer / Blue-Noise", 0.45f},
        .palettes = {"Macintosh 1-Bit", "IBM 5151 Green", "Zenith Amber", "Commodore Indigo"},
        .default_palette = 0,
        .max_palette = 3,
        .temporal = true,
        .one_shot_warmup_frames = 1,
        .one_shot_time_sec = 0.0f,
        .passes = {
            {"dither", DispatchKind::Full2D, 0, 0.0f, 0.0f, 0.0f, false},
            {"dither", DispatchKind::Full2D, 1, 0.0f, 0.0f, 0.0f, false},
        },
    });

    list.push_back(EffectInfo{
        .id = "thermal",
        .display_name = "FLIR Thermal Infrared",
        .category = "Retro Display",
        .description = "FLIR LWIR thermal vision with skin-warmth radiance synthesis, perceptual Ironbow/Inferno/Arctic LUTs, bloom, and isotherm contours.",
        .param1 = {"Thermal Gain", 0.50f},
        .param2 = {"Isotherm Contours", 0.45f},
        .param3 = {"Bloom & Sensor Grit", 0.45f},
        .palettes = {"Ironbow", "Inferno", "Arctic", "White-Hot"},
        .default_palette = 0,
        .max_palette = 3,
        .temporal = true,
        .one_shot_warmup_frames = 1,
        .one_shot_time_sec = 0.0f,
        .passes = {
            {"thermal", DispatchKind::Full2D, 0, 0.0f, 0.0f, 0.0f, false},
            {"thermal", DispatchKind::Full2D, 1, 0.0f, 0.0f, 0.0f, false},
            {"thermal", DispatchKind::Full2D, 2, 0.0f, 0.0f, 0.0f, false},
        },
    });

    // =========================================================================
    // Group 4: Cyber, 3D Fractal, Optical & Temporal (10)
    // =========================================================================

    list.push_back(EffectInfo{
        .id = "matrix_rain",
        .display_name = "Matrix Digital Rain",
        .category = "Cyber",
        .description = "Falling columns of animated 8x8 bitmap glyphs from the shared GPU atlas whose glowing trails reveal the live camera silhouette.",
        .param1 = {"Glyph Cell Size", 0.25f},
        .param2 = {"Rain Speed", 0.45f},
        .param3 = {"Phosphor Bloom", 0.55f},
        .palettes = {"Classic Phosphor", "Cyber Cyan", "Crimson Breach", "Amber Terminal"},
        .default_palette = 0,
        .max_palette = 3,
        .temporal = false,
        .one_shot_warmup_frames = 1,
        .one_shot_time_sec = 2.5f,
        .passes = {
            {"matrix_rain", DispatchKind::Full2D, 0, 0.0f, 0.0f, 0.0f, false},
            {"matrix_rain", DispatchKind::Full2D, 1, 0.0f, 0.0f, 0.0f, false},
            {"matrix_rain", DispatchKind::Full2D, 2, 0.0f, 0.0f, 0.0f, false},
        },
    });

    list.push_back(EffectInfo{
        .id = "glitch",
        .display_name = "Cyber Glitch / Datamosh",
        .category = "Cyber",
        .description = "Motion-reactive horizontal slice tearing, 16x16 macroblock datamosh smearing, RGB channel splitting, and block bit-crush.",
        .param1 = {"Tear & RGB Split", 0.55f},
        .param2 = {"Motion Sensitivity", 0.55f},
        .param3 = {"Datamosh & Crush", 0.45f},
        .palettes = {"RGB Broadcast", "VHS Cyan-Magenta", "Corrupted Terminal", "Thermal Overdrive"},
        .default_palette = 0,
        .max_palette = 3,
        .temporal = true,
        .one_shot_warmup_frames = 4,
        .one_shot_time_sec = 1.7f,
        .passes = {
            {"glitch", DispatchKind::Full2D, 0, 0.0f, 0.0f, 0.0f, true},
            {"glitch", DispatchKind::Full2D, 1, 0.0f, 0.0f, 0.0f, true},
        },
    });

    list.push_back(EffectInfo{
        .id = "neon_edges",
        .display_name = "Cyberpunk Neon Edges",
        .category = "Cyber",
        .description = "Multi-pass glowing cyberpunk wireframe extracting noise-suppressed Sobel contours with synthwave gradients and separable neon bloom.",
        .param1 = {"Edge Sensitivity", 0.50f},
        .param2 = {"Backdrop Dim", 0.22f},
        .param3 = {"Neon Bloom", 0.65f},
        .palettes = {"Synthwave Outrun", "Cyberpunk Toxic", "Plasma Inferno", "Arctic Tron"},
        .default_palette = 0,
        .max_palette = 3,
        .temporal = true,
        .one_shot_warmup_frames = 1,
        .one_shot_time_sec = 0.0f,
        .passes = {
            {"neon_edges_detect", DispatchKind::Full2D, 0, 0.0f, 0.0f, 0.0f, false},
            {"neon_edges_blur", DispatchKind::Full2D, 1, 0.0f, 0.0f, 0.0f, false},
            {"neon_edges_blur", DispatchKind::Full2D, 2, 1.0f, 0.0f, 0.0f, false},
            {"neon_edges", DispatchKind::Full2D, 3, 0.0f, 0.0f, 0.0f, false},
        },
    });

    list.push_back(EffectInfo{
        .id = "hologram",
        .display_name = "Volumetric Sci-Fi Hologram",
        .category = "Cyber",
        .description = "Translucent 3D holographic projection with luminance-derived Fresnel edge glow, pseudo-depth parallax, scanlines, and flicker.",
        .param1 = {"Scanlines & Sweep", 0.50f},
        .param2 = {"Depth Parallax", 0.45f},
        .param3 = {"Fresnel & Flicker", 0.60f},
        .palettes = {"Starship Cyan", "Tactical Emerald", "Imperial Amber", "Psionic Violet"},
        .default_palette = 0,
        .max_palette = 3,
        .temporal = false,
        .one_shot_warmup_frames = 1,
        .one_shot_time_sec = 1.4f,
        .passes = {
            {"hologram", DispatchKind::Full2D, 0, 0.0f, 0.0f, 0.0f, false},
            {"hologram", DispatchKind::Full2D, 1, 0.0f, 0.0f, 0.0f, false},
        },
    });

    list.push_back(EffectInfo{
        .id = "julia_face",
        .display_name = "Julia Fractal Portrait",
        .category = "3D & Fractal",
        .description = "Live camera-modulated Julia set fractal portrait combining smooth escape-time potentials, geometric orbit traps, and facial lighting.",
        .param1 = {"Zoom & Modulation", 0.45f},
        .param2 = {"Detail & Orbit", 0.50f},
        .param3 = {"Portrait Presence", 0.55f},
        .palettes = {"Bioluminescent Reef", "Solar Corona", "Cosmic Amethyst", "Live Chroma Prism"},
        .default_palette = 0,
        .max_palette = 3,
        .temporal = false,
        .one_shot_warmup_frames = 1,
        .one_shot_time_sec = 0.8f,
        .passes = {
            {"julia_face", DispatchKind::Full2D, 0, 0.0f, 0.0f, 0.0f, false},
        },
    });

    list.push_back(EffectInfo{
        .id = "reaction_diffusion",
        .display_name = "Gray-Scott Reaction-Diffusion",
        .category = "Temporal & Generative",
        .description = "Persistent multi-substep GPU Gray-Scott Turing pattern simulation whose feed/kill rates are steered by live camera luminance and edges.",
        .param1 = {"Turing Regime", 0.40f},
        .param2 = {"Evolution Speed", 0.75f},
        .param3 = {"3D Emboss & Face", 0.60f},
        .palettes = {"Bioluminescent Coral", "Porcelain Ink", "Neon Mycelium", "Live Chromatic Skin"},
        .default_palette = 0,
        .max_palette = 3,
        .temporal = true,
        .one_shot_warmup_frames = 48,
        .one_shot_time_sec = 0.0f,
        .passes = {
            {"reaction_diffusion_step", DispatchKind::Full2D, 0, 0.0f, 0.0f, 0.0f, false},
            {"reaction_diffusion_step", DispatchKind::Full2D, 1, 1.0f, 0.0f, 0.0f, false},
            {"reaction_diffusion_step", DispatchKind::Full2D, 2, 2.0f, 0.0f, 0.0f, false},
            {"reaction_diffusion_step", DispatchKind::Full2D, 3, 3.0f, 0.0f, 0.0f, false},
            {"reaction_diffusion", DispatchKind::Full2D, 4, 0.0f, 0.0f, 0.0f, false},
        },
    });

    list.push_back(EffectInfo{
        .id = "relief_sculpture",
        .display_name = "3D Bas-Relief Sculpture",
        .category = "3D & Fractal",
        .description = "Multi-scale camera heightfield and crevice AO rendered with Scharr normals and analytical Chrome, Gold, Marble, or Bronze MatCaps.",
        .param1 = {"Relief Depth", 0.55f},
        .param2 = {"Light Azimuth", 0.35f},
        .param3 = {"Engraving & AO", 0.50f},
        .palettes = {"Liquid Chrome", "Burnished Gold", "Carrara Marble", "Patina Bronze"},
        .default_palette = 0,
        .max_palette = 3,
        .temporal = false,
        .one_shot_warmup_frames = 1,
        .one_shot_time_sec = 0.0f,
        .passes = {
            {"relief_sculpture", DispatchKind::Full2D, 0, 0.0f, 0.0f, 0.0f, false},
            {"relief_sculpture", DispatchKind::Full2D, 1, 0.0f, 0.0f, 0.0f, false},
            {"relief_sculpture", DispatchKind::Full2D, 2, 0.0f, 0.0f, 0.0f, false},
        },
    });

    list.push_back(EffectInfo{
        .id = "kaleidoscope",
        .display_name = "N-Fold Prism Kaleidoscope",
        .category = "Optical",
        .description = "Seam-free N-fold polar mirror kaleidoscope (4 to 16 segments) with smooth rotation and optical prism chromatic dispersion.",
        .param1 = {"Segments (4-16)", 0.33f},
        .param2 = {"Rotation Speed", 0.30f},
        .param3 = {"Prism Dispersion", 0.45f},
        .palettes = {"Crystal Prism", "Stained Glass", "Iridescent Oil", "Golden Mandala"},
        .default_palette = 0,
        .max_palette = 3,
        .temporal = false,
        .one_shot_warmup_frames = 1,
        .one_shot_time_sec = 1.0f,
        .passes = {
            {"kaleidoscope", DispatchKind::Full2D, 0, 0.0f, 0.0f, 0.0f, false},
        },
    });

    list.push_back(EffectInfo{
        .id = "slit_scan",
        .display_name = "Slit-Scan Time-Warp",
        .category = "Temporal & Generative",
        .description = "Persistent temporal progressive scanline time-warp ribbon (vertical, horizontal, radial iris, or mirror) with glowing laser sweep.",
        .param1 = {"Sweep Speed", 0.35f},
        .param2 = {"Laser Width", 0.40f},
        .param3 = {"Ribbon Persistence", 0.15f},
        .palettes = {"Vertical Cascade", "Horizontal Ribbon", "Radial Iris", "Dual Mirror Split"},
        .default_palette = 0,
        .max_palette = 3,
        .temporal = true,
        .one_shot_warmup_frames = 16,
        .one_shot_time_sec = 1.5f,
        .passes = {
            {"slit_scan", DispatchKind::Full2D, 0, 0.0f, 0.0f, 0.0f, true},
        },
    });

    list.push_back(EffectInfo{
        .id = "motion_echo",
        .display_name = "Chromatic Motion Echo",
        .category = "Temporal & Generative",
        .description = "Persistent temporal ghosting and prismatic RGB/spectral motion trails driven by denoised frame-to-frame motion delta.",
        .param1 = {"Trail Persistence", 0.65f},
        .param2 = {"Motion Sensitivity", 0.55f},
        .param3 = {"Chromatic Split", 0.65f},
        .palettes = {"Prismatic RGB", "Cyber Synthwave", "Solar Afterimage", "Spectral Ghost"},
        .default_palette = 0,
        .max_palette = 3,
        .temporal = true,
        .one_shot_warmup_frames = 8,
        .one_shot_time_sec = 0.0f,
        .passes = {
            {"motion_echo", DispatchKind::Full2D, 0, 0.0f, 0.0f, 0.0f, true},
            {"motion_echo", DispatchKind::Full2D, 1, 0.0f, 0.0f, 0.0f, true},
        },
    });

    return list;
}

} // namespace

const std::vector<EffectInfo>& all_effects() {
    static const std::vector<EffectInfo> kRegistry = build_effect_registry();
    return kRegistry;
}

const EffectInfo* find_effect(std::string_view id) {
    for (const EffectInfo& e : all_effects()) {
        if (e.id == id) {
            return &e;
        }
    }
    return nullptr;
}

const EffectInfo& default_effect() {
    return all_effects().front();
}

std::string effect_ids_csv() {
    std::string out;
    bool first = true;
    for (const EffectInfo& e : all_effects()) {
        if (!first) out += ", ";
        first = false;
        out.append(e.id.data(), e.id.size());
    }
    return out;
}

std::string effects_json_array() {
    auto os = make_json_stream(2);
    os << "[";
    const auto& list = all_effects();
    for (size_t i = 0; i < list.size(); ++i) {
        const EffectInfo& e = list[i];
        if (i > 0) os << ",";
        os << "{\"id\":";
        write_json_string(os, e.id);
        os << ",\"name\":";
        write_json_string(os, e.display_name);
        os << ",\"category\":";
        write_json_string(os, e.category);
        os << ",\"description\":";
        write_json_string(os, e.description);
        os << ",\"temporal\":" << (e.temporal ? "true" : "false")
           << ",\"passes\":" << e.passes.size()
           << ",\"default_palette\":" << e.default_palette
           << ",\"max_palette\":" << e.max_palette
           << ",\"params\":["
           << "{\"label\":";
        write_json_string(os, e.param1.label);
        os << ",\"default\":" << e.param1.default_value << "},{\"label\":";
        write_json_string(os, e.param2.label);
        os << ",\"default\":" << e.param2.default_value << "},{\"label\":";
        write_json_string(os, e.param3.label);
        os << ",\"default\":" << e.param3.default_value << "}],\"palettes\":[";
        for (size_t p = 0; p < e.palettes.size(); ++p) {
            if (p > 0) os << ",";
            write_json_string(os, e.palettes[p]);
        }
        os << "]}";
    }
    os << "]";
    return os.str();
}

} // namespace camfx
