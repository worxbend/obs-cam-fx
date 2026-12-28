# Compiles all GLSL 450 Vulkan compute shaders in shaders/*.comp into SPIR-V 1.0
# and generates ${CMAKE_BINARY_DIR}/generated/embedded_shaders.{hpp,cpp}.

find_program(CAMFX_GLSLC NAMES glslc)
find_program(CAMFX_GLSLANG NAMES glslangValidator)

if(NOT CAMFX_GLSLC AND NOT CAMFX_GLSLANG)
    message(FATAL_ERROR "obs-cam-fx: neither glslc nor glslangValidator was found in PATH")
endif()

if(CAMFX_GLSLC)
    message(STATUS "obs-cam-fx: shader compiler = ${CAMFX_GLSLC}")
else()
    message(STATUS "obs-cam-fx: shader compiler = ${CAMFX_GLSLANG}")
endif()

# Canonical list of all 37 compute shader stems matching EffectRegistry & VulkanEngine.
set(CAMFX_SHADER_NAMES
    # Group 1: Signature effects
    pixelize
    halftone
    voronoi_stipple_init
    voronoi_stipple_density
    voronoi_stipple_splat
    voronoi_stipple_jfa
    voronoi_stipple_accum
    voronoi_stipple_relax
    voronoi_stipple_render
    ascii
    mandelbulb

    # Group 2: Painterly & Illustrative
    kuwahara_tensor
    kuwahara_blur
    kuwahara
    stained_glass
    watercolor_wash
    watercolor
    charcoal
    woodcut

    # Group 3: Retro Display & Print
    crt
    gameboy
    risograph
    dither
    thermal

    # Group 4: Cyber, 3D Fractal, Optical & Temporal
    matrix_rain
    glitch
    neon_edges_detect
    neon_edges_blur
    neon_edges
    hologram
    julia_face
    reaction_diffusion_step
    reaction_diffusion
    relief_sculpture
    kaleidoscope
    slit_scan
    motion_echo
)

set(CAMFX_SPIRV_DIR "${CMAKE_BINARY_DIR}/shaders")
set(CAMFX_GENERATED_DIR "${CMAKE_BINARY_DIR}/generated")
file(MAKE_DIRECTORY "${CAMFX_SPIRV_DIR}")
file(MAKE_DIRECTORY "${CAMFX_GENERATED_DIR}")

set(CAMFX_SPV_OUTPUTS)
set(CAMFX_COMPILED_SHADER_NAMES)

foreach(_shader IN LISTS CAMFX_SHADER_NAMES)
    set(_src "${CMAKE_CURRENT_SOURCE_DIR}/shaders/${_shader}.comp")
    set(_spv "${CAMFX_SPIRV_DIR}/${_shader}.spv")
    if(EXISTS "${_src}")
        if(CAMFX_GLSLC)
            add_custom_command(
                OUTPUT "${_spv}"
                COMMAND "${CAMFX_GLSLC}" --target-env=vulkan1.0 -O -fshader-stage=compute "${_src}" -o "${_spv}"
                DEPENDS "${_src}"
                COMMENT "Compiling SPIR-V compute shader: ${_shader}.comp"
                VERBATIM
            )
        else()
            add_custom_command(
                OUTPUT "${_spv}"
                COMMAND "${CAMFX_GLSLANG}" -V --target-env vulkan1.0 -S comp "${_src}" -o "${_spv}"
                DEPENDS "${_src}"
                COMMENT "Compiling SPIR-V compute shader: ${_shader}.comp"
                VERBATIM
            )
        endif()
        list(APPEND CAMFX_SPV_OUTPUTS "${_spv}")
        list(APPEND CAMFX_COMPILED_SHADER_NAMES "${_shader}")
    else()
        message(WARNING "obs-cam-fx: shader source missing (will be absent from embedded SPIR-V table): ${_src}")
    endif()
endforeach()

set(CAMFX_EMBEDDED_SHADERS_CPP "${CAMFX_GENERATED_DIR}/embedded_shaders.cpp")
set(CAMFX_EMBEDDED_SHADERS_HPP "${CAMFX_GENERATED_DIR}/embedded_shaders_gen.hpp")

string(JOIN ";" _shader_list_arg ${CAMFX_COMPILED_SHADER_NAMES})

add_custom_command(
    OUTPUT "${CAMFX_EMBEDDED_SHADERS_CPP}" "${CAMFX_EMBEDDED_SHADERS_HPP}"
    COMMAND "${CMAKE_COMMAND}"
        "-DSPIRV_DIR=${CAMFX_SPIRV_DIR}"
        "-DOUT_CPP=${CAMFX_EMBEDDED_SHADERS_CPP}"
        "-DOUT_HPP=${CAMFX_EMBEDDED_SHADERS_HPP}"
        "-DSHADER_NAMES=${_shader_list_arg}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/gen_embedded_shaders.cmake"
    DEPENDS ${CAMFX_SPV_OUTPUTS} "${CMAKE_CURRENT_SOURCE_DIR}/cmake/gen_embedded_shaders.cmake"
    COMMENT "Generating embedded SPIR-V shader table (${CAMFX_EMBEDDED_SHADERS_CPP})"
    VERBATIM
)
