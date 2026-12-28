#pragma once

#include <cstddef>
#include <string_view>

namespace camfx {

struct EmbeddedModelData {
    const char* name = nullptr;
    const unsigned char* param_data = nullptr;
    size_t param_size = 0;
    const unsigned char* bin_data = nullptr;
    size_t bin_size = 0;
};

[[nodiscard]] const EmbeddedModelData* find_embedded_model(std::string_view name);
[[nodiscard]] size_t embedded_model_count();

} // namespace camfx
