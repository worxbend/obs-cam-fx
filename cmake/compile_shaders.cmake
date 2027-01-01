# Compiles all GLSL 450 Vulkan compute shaders in shaders/*.comp into SPIR-V 1.0
# and generates ${CMAKE_BINARY_DIR}/generated/embedded_shaders.cpp.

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

# Canonical list of all 27 compute shader stems matching EffectRegistry & VulkanEngine.
set(CAMFX_SHADER_NAMES
    # Group 1: Signature effects
    pixelize
    halftone
    ascii

    # Group 2: Painterly & Illustrative
    kuwahara_tensor
    kuwahara_blur
    kuwahara
    watercolor_wash
    watercolor
    charcoal
    woodcut

    # Group 3: Retro Display & Print
    crt
    gameboy
    risograph
    dither

    # Group 4: Cyber, 3D & Temporal
    glitch
    neon_edges_detect
    neon_edges_blur
    neon_edges
    relief_sculpture
    motion_echo

    # Group 5: Privacy Mask (MediaPipe 468-pt Face Mesh & Iris Tracking)
    redacted_bar

    # Group 6: Liquid & Physics (Pure-GPU Motion-Reactive Simulations)
    water_ripple
    fluid_ink
    steam_glass
    motion_fire
    ferrofluid

    # Reactive post-overlay (Blink reality-glitch & wink eye-ripple/sparkles)
    blink_fx_overlay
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
        message(FATAL_ERROR "obs-cam-fx: required shader source missing: ${_src}")
    endif()
endforeach()

set(CAMFX_EMBEDDED_SHADERS_CPP "${CAMFX_GENERATED_DIR}/embedded_shaders.cpp")

string(JOIN ";" _shader_list_arg ${CAMFX_COMPILED_SHADER_NAMES})

add_custom_command(
    OUTPUT "${CAMFX_EMBEDDED_SHADERS_CPP}"
    COMMAND "${CMAKE_COMMAND}"
        "-DSPIRV_DIR=${CAMFX_SPIRV_DIR}"
        "-DOUT_CPP=${CAMFX_EMBEDDED_SHADERS_CPP}"
        "-DSHADER_NAMES=${_shader_list_arg}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/gen_embedded_shaders.cmake"
    DEPENDS ${CAMFX_SPV_OUTPUTS} "${CMAKE_CURRENT_SOURCE_DIR}/cmake/gen_embedded_shaders.cmake"
    COMMENT "Generating embedded SPIR-V shader table (${CAMFX_EMBEDDED_SHADERS_CPP})"
    VERBATIM
)
