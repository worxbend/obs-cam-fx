cmake_minimum_required(VERSION 3.20)
if(POLICY CMP0135)
    cmake_policy(SET CMP0135 NEW)
endif()
project(obs-cam-fx VERSION 0.1.0 LANGUAGES C CXX ASM)

if(NOT DEFINED CAMFX_VERSION OR CAMFX_VERSION STREQUAL "")
    set(CAMFX_VERSION "${PROJECT_VERSION}")
endif()

option(CAMFX_EMBED_MODELS "Embed Apache-2.0 MediaPipe eye-tracking ncnn models in .rodata" ON)
option(CAMFX_STATIC_TURBOJPEG "Statically link libturbojpeg.a when available" ON)
option(CAMFX_REQUIRE_STATIC_TURBOJPEG "Fail configure if CAMFX_STATIC_TURBOJPEG=ON and libturbojpeg.a is not found" OFF)
option(CAMFX_SANITIZERS "Enable ASan+UBSan on obs-cam-fx libraries, executable, and test targets" OFF)
option(CAMFX_TSAN "Enable ThreadSanitizer on obs-cam-fx libraries, executable, and test targets" OFF)
option(CAMFX_BUILD_TESTS "Build obs-cam-fx CTest targets when test files are present" ON)

if(CAMFX_SANITIZERS AND CAMFX_TSAN)
    message(FATAL_ERROR "CAMFX_SANITIZERS and CAMFX_TSAN are mutually exclusive")
endif()
if(CAMFX_REQUIRE_STATIC_TURBOJPEG AND NOT CAMFX_STATIC_TURBOJPEG)
    message(FATAL_ERROR "CAMFX_REQUIRE_STATIC_TURBOJPEG=ON requires CAMFX_STATIC_TURBOJPEG=ON")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

include(CheckCXXCompilerFlag)
include(CheckPIESupported)
check_pie_supported()
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

find_package(Threads REQUIRED)
find_package(PkgConfig REQUIRED)
pkg_check_modules(TURBOJPEG REQUIRED IMPORTED_TARGET libturbojpeg)

# Resolve static libturbojpeg.a when available, falling back to PkgConfig::TURBOJPEG.
set(CAMFX_TURBOJPEG_TARGET PkgConfig::TURBOJPEG)
if(CAMFX_STATIC_TURBOJPEG)
    set(_turbojpeg_hints)
    if(TURBOJPEG_LIBDIR)
        list(APPEND _turbojpeg_hints "${TURBOJPEG_LIBDIR}")
    endif()
    if(TURBOJPEG_LIBRARY_DIRS)
        list(APPEND _turbojpeg_hints ${TURBOJPEG_LIBRARY_DIRS})
    endif()
    if(CMAKE_LIBRARY_ARCHITECTURE)
        list(APPEND _turbojpeg_hints "/usr/lib/${CMAKE_LIBRARY_ARCHITECTURE}")
    endif()
    find_library(TURBOJPEG_STATIC_LIB
        NAMES libturbojpeg.a
        HINTS ${_turbojpeg_hints}
    )
    if(TURBOJPEG_STATIC_LIB)
        set(CAMFX_TURBOJPEG_INCLUDE_DIRS "${TURBOJPEG_INCLUDE_DIRS}")
        if(NOT CAMFX_TURBOJPEG_INCLUDE_DIRS AND TURBOJPEG_INCLUDEDIR)
            set(CAMFX_TURBOJPEG_INCLUDE_DIRS "${TURBOJPEG_INCLUDEDIR}")
        endif()
        add_library(camfx_turbojpeg STATIC IMPORTED)
        set_target_properties(camfx_turbojpeg PROPERTIES
            IMPORTED_LOCATION "${TURBOJPEG_STATIC_LIB}"
        )
        if(CAMFX_TURBOJPEG_INCLUDE_DIRS)
            set_target_properties(camfx_turbojpeg PROPERTIES
                INTERFACE_INCLUDE_DIRECTORIES "${CAMFX_TURBOJPEG_INCLUDE_DIRS}"
            )
        endif()
        set(CAMFX_TURBOJPEG_TARGET camfx_turbojpeg)
        message(STATUS "obs-cam-fx: statically linking ${TURBOJPEG_STATIC_LIB}")
    elseif(CAMFX_REQUIRE_STATIC_TURBOJPEG)
        message(FATAL_ERROR "obs-cam-fx: CAMFX_REQUIRE_STATIC_TURBOJPEG=ON, but libturbojpeg.a was not found")
    else()
        message(STATUS "obs-cam-fx: libturbojpeg.a not found; using dynamic PkgConfig::TURBOJPEG")
    endif()
endif()

# Static CPU-only ncnn (SIMD + pthread SimpleOMP) for low-latency BlazeFace + FaceMesh
# eye/blink/wink tracking without competing with obs-cam-fx's own Vulkan compute queue.
set(NCNN_VULKAN OFF CACHE BOOL "" FORCE)
set(NCNN_SIMPLEOMP ON CACHE BOOL "" FORCE)
set(NCNN_SHARED_LIB OFF CACHE BOOL "" FORCE)
set(NCNN_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(NCNN_BUILD_TOOLS OFF CACHE BOOL "" FORCE)
set(NCNN_BUILD_BENCHMARK OFF CACHE BOOL "" FORCE)
set(NCNN_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(NCNN_PYTHON OFF CACHE BOOL "" FORCE)
set(NCNN_DISABLE_RTTI OFF CACHE BOOL "" FORCE)
set(NCNN_DISABLE_EXCEPTION OFF CACHE BOOL "" FORCE)
set(NCNN_INSTALL_SDK OFF CACHE BOOL "" FORCE)

if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/third_party/ncnn/CMakeLists.txt")
    add_subdirectory(third_party/ncnn EXCLUDE_FROM_ALL)
else()
    include(FetchContent)
    set(_ncnn_fetch_args)
    if(CMAKE_VERSION VERSION_GREATER_EQUAL "3.28")
        list(APPEND _ncnn_fetch_args EXCLUDE_FROM_ALL)
    endif()
    FetchContent_Declare(
        ncnn
        URL https://github.com/Tencent/ncnn/releases/download/20261020/ncnn-20261020-full-source.zip
        URL_HASH SHA256=699d9acc67489eee0993a551ca1ebc247bbf0f4e33babe1dec810e6a9a52b988
        ${_ncnn_fetch_args}
    )
    FetchContent_MakeAvailable(ncnn)
endif()

# Compile GLSL 450 compute shaders -> SPIR-V 1.0 and embed into generated C++ table.
include(cmake/compile_shaders.cmake)
include(cmake/embed_models.cmake)

set(CAMFX_CXX_WARN_FLAGS
    "$<$<COMPILE_LANGUAGE:CXX>:-Wall>"
    "$<$<COMPILE_LANGUAGE:CXX>:-Wextra>"
    "$<$<COMPILE_LANGUAGE:CXX>:-Wpedantic>"
)

set(CAMFX_SAN_COMPILE_FLAGS
    "$<$<COMPILE_LANGUAGE:CXX>:-U_FORTIFY_SOURCE>"
    "$<$<COMPILE_LANGUAGE:CXX>:-fsanitize=address,undefined>"
    "$<$<COMPILE_LANGUAGE:CXX>:-fno-omit-frame-pointer>"
    "$<$<COMPILE_LANGUAGE:CXX>:-fno-sanitize-recover=all>"
    "$<$<COMPILE_LANGUAGE:CXX>:-g1>"
    "$<$<COMPILE_LANGUAGE:CXX>:-D_GLIBCXX_ASSERTIONS>"
)
if(CAMFX_SANITIZERS)
    check_cxx_compiler_flag("-fsanitize=float-divide-by-zero" CAMFX_HAS_FLOAT_DIV_ZERO_SAN)
    if(CAMFX_HAS_FLOAT_DIV_ZERO_SAN)
        list(APPEND CAMFX_SAN_COMPILE_FLAGS
            "$<$<COMPILE_LANGUAGE:CXX>:-fsanitize=float-divide-by-zero>"
        )
    endif()
endif()

set(CAMFX_SAN_LINK_FLAGS -fsanitize=address,undefined)

set(CAMFX_TSAN_COMPILE_FLAGS
    "$<$<COMPILE_LANGUAGE:CXX>:-U_FORTIFY_SOURCE>"
    "$<$<COMPILE_LANGUAGE:CXX>:-fsanitize=thread>"
    "$<$<COMPILE_LANGUAGE:CXX>:-fno-omit-frame-pointer>"
    "$<$<COMPILE_LANGUAGE:CXX>:-fno-sanitize-recover=all>"
    "$<$<COMPILE_LANGUAGE:CXX>:-g1>"
    "$<$<COMPILE_LANGUAGE:CXX>:-D_GLIBCXX_ASSERTIONS>"
)
set(CAMFX_TSAN_LINK_FLAGS -fsanitize=thread)

function(camfx_apply_build_flags target link_scope)
    target_compile_options(${target} PRIVATE ${CAMFX_CXX_WARN_FLAGS})
    if(CAMFX_SANITIZERS)
        target_compile_options(${target} PRIVATE ${CAMFX_SAN_COMPILE_FLAGS})
        target_link_options(${target} ${link_scope} ${CAMFX_SAN_LINK_FLAGS})
    elseif(CAMFX_TSAN)
        target_compile_options(${target} PRIVATE ${CAMFX_TSAN_COMPILE_FLAGS})
        target_link_options(${target} ${link_scope} ${CAMFX_TSAN_LINK_FLAGS})
    endif()
endfunction()

# ---------------------------------------------------------------------------
# Libraries
# ---------------------------------------------------------------------------

add_library(obs_cam_fx_core STATIC
    src/app_config.cpp
    src/core/glyph_atlas.cpp
    src/effects/effect_registry.cpp
    src/features/blink_trigger.cpp
    src/vision/face_mask_data.cpp
    src/server/socket_io.cpp
    src/server/http_protocol.cpp
    src/server/mjpeg_channel.cpp
    src/server/sse_channel.cpp
    src/server/stream_server.cpp
)
target_include_directories(obs_cam_fx_core PUBLIC src)
target_link_libraries(obs_cam_fx_core PUBLIC Threads::Threads)
set_source_files_properties(src/app_config.cpp PROPERTIES
    COMPILE_DEFINITIONS "CAMFX_VERSION=\"${CAMFX_VERSION}\"")
camfx_apply_build_flags(obs_cam_fx_core INTERFACE)

add_library(obs_cam_fx_capture STATIC
    src/capture/v4l2_camera.cpp
    src/capture/jpeg_encoder.cpp
    src/capture/jpeg_file.cpp
    src/capture/v4l2_output.cpp
)
target_include_directories(obs_cam_fx_capture PUBLIC src)
target_link_libraries(obs_cam_fx_capture PUBLIC Threads::Threads PRIVATE ${CAMFX_TURBOJPEG_TARGET})
camfx_apply_build_flags(obs_cam_fx_capture INTERFACE)

add_library(obs_cam_fx_gpu STATIC
    src/gpu/vk_loader.cpp
    src/gpu/vulkan_engine.cpp
    src/effects/cpu_fallback.cpp
    ${CAMFX_EMBEDDED_SHADERS_CPP}
)
target_include_directories(obs_cam_fx_gpu PUBLIC src)
target_link_libraries(obs_cam_fx_gpu PUBLIC
    obs_cam_fx_core
    Threads::Threads
    ${CMAKE_DL_LIBS}
)
camfx_apply_build_flags(obs_cam_fx_gpu INTERFACE)

add_library(obs_cam_fx_vision STATIC
    src/vision/eye_tracker.cpp
)
camfx_configure_embedded_models(obs_cam_fx_vision)
target_include_directories(obs_cam_fx_vision PUBLIC src)
target_link_libraries(obs_cam_fx_vision PUBLIC
    obs_cam_fx_core
    ncnn
    Threads::Threads
)
camfx_apply_build_flags(obs_cam_fx_vision INTERFACE)

add_library(obs_cam_fx_pipeline STATIC
    src/pipeline/frame_processor.cpp
    src/pipeline/live_pipeline.cpp
)
target_include_directories(obs_cam_fx_pipeline PUBLIC src)
target_link_libraries(obs_cam_fx_pipeline PUBLIC
    obs_cam_fx_core
    obs_cam_fx_capture
    obs_cam_fx_gpu
    obs_cam_fx_vision
    Threads::Threads
)
camfx_apply_build_flags(obs_cam_fx_pipeline INTERFACE)

add_executable(obs-cam-fx
    src/main.cpp
)
target_include_directories(obs-cam-fx PRIVATE src)
target_link_libraries(obs-cam-fx PRIVATE
    obs_cam_fx_pipeline
    obs_cam_fx_gpu
    obs_cam_fx_capture
    obs_cam_fx_core
    Threads::Threads
    ${CMAKE_DL_LIBS}
)
target_link_options(obs-cam-fx PRIVATE
    -Wl,--as-needed
    -Wl,-z,relro,-z,now
    -Wl,-z,noexecstack
)
if(NOT CAMFX_SANITIZERS AND NOT CAMFX_TSAN)
    target_link_options(obs-cam-fx PRIVATE
        -static-libstdc++
        -static-libgcc
    )
endif()
camfx_apply_build_flags(obs-cam-fx PRIVATE)

# ---------------------------------------------------------------------------
# Tests
# ---------------------------------------------------------------------------

if(CAMFX_BUILD_TESTS)
    enable_testing()
    add_custom_target(tsan_safe_tests)

    function(camfx_add_test name)
        cmake_parse_arguments(ARG "" "WORKING_DIRECTORY" "SOURCES;LIBS;DEFS;ARGS;DEPENDS;LABELS" ${ARGN})
        if(NOT ARG_SOURCES)
            set(ARG_SOURCES "tests/${name}.cpp")
        endif()
        if(NOT EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/${ARG_SOURCES}")
            return()
        endif()
        add_executable(${name} ${ARG_SOURCES})
        target_include_directories(${name} PRIVATE src)
        if(ARG_LIBS)
            target_link_libraries(${name} PRIVATE ${ARG_LIBS})
        endif()
        if(ARG_DEFS)
            target_compile_definitions(${name} PRIVATE ${ARG_DEFS})
        endif()
        if(ARG_DEPENDS)
            add_dependencies(${name} ${ARG_DEPENDS})
        endif()
        camfx_apply_build_flags(${name} PRIVATE)
        add_test(NAME ${name} COMMAND ${name} ${ARG_ARGS})
        if(ARG_WORKING_DIRECTORY)
            set_tests_properties(${name} PROPERTIES WORKING_DIRECTORY "${ARG_WORKING_DIRECTORY}")
        endif()
        set_tests_properties(${name} PROPERTIES TIMEOUT 300)
        if(CAMFX_SANITIZERS)
            set_tests_properties(${name} PROPERTIES
                ENVIRONMENT "ASAN_OPTIONS=detect_leaks=1:halt_on_error=1:abort_on_error=1:detect_stack_use_after_return=1:strict_string_checks=1;UBSAN_OPTIONS=print_stacktrace=1:halt_on_error=1"
            )
        elseif(CAMFX_TSAN)
            set_tests_properties(${name} PROPERTIES
                ENVIRONMENT "TSAN_OPTIONS=halt_on_error=1:second_deadlock_stack=1"
            )
        endif()
        if(ARG_LABELS)
            set_tests_properties(${name} PROPERTIES LABELS "${ARG_LABELS}")
        endif()
        if("tsan_safe" IN_LIST ARG_LABELS)
            add_dependencies(tsan_safe_tests ${name})
        endif()
    endfunction()

    camfx_add_test(app_config_test
        LIBS obs_cam_fx_core
        LABELS core cli tsan_safe
    )
    camfx_add_test(effect_registry_test
        LIBS obs_cam_fx_core
        LABELS core effects tsan_safe
    )
    camfx_add_test(server_test
        LIBS obs_cam_fx_core
        LABELS server tsan_safe
    )
    camfx_add_test(vulkan_fx_test
        LIBS obs_cam_fx_gpu obs_cam_fx_pipeline obs_cam_fx_capture obs_cam_fx_core
        LABELS gpu effects tsan_safe
    )
    camfx_add_test(blink_trigger_test
        LIBS obs_cam_fx_core obs_cam_fx_vision obs_cam_fx_capture
        DEFS "CAMFX_TEST_FIXTURES_DIR=\"${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures\""
        LABELS core vision tsan_safe
    )
    camfx_add_test(cli_test
        LIBS obs_cam_fx_core obs_cam_fx_capture
        DEPENDS obs-cam-fx
        ARGS $<TARGET_FILE:obs-cam-fx>
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        LABELS cli
    )

    find_program(CAMFX_NODE NAMES node)
    if(CAMFX_NODE)
        add_test(NAME web_js_syntax COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/scripts/check_web_js.sh")
        set_tests_properties(web_js_syntax PROPERTIES LABELS "web;tsan_safe" TIMEOUT 60)
    endif()
endif()
