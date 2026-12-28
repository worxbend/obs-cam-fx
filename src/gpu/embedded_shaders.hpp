#pragma once

#include <cstddef>
#include <cstdint>
#include <string_view>

namespace camfx {

struct EmbeddedShader {
    std::string_view name;
    const uint32_t* words = nullptr;
    size_t word_count = 0;
};

// Implemented by CMake-generated embedded_shaders.cpp.
const EmbeddedShader* find_embedded_shader(std::string_view name);
size_t embedded_shader_count();

} // namespace camfx
