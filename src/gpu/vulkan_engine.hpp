#pragma once

#include "effects/effect_registry.hpp"
#include "features/blink_trigger.hpp"
#include "gpu/shader_contract.hpp"
#include "gpu/vk_api.hpp"
#include "gpu/vk_loader.hpp"
#include "vision/face_mask_data.hpp"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace camfx {

struct VulkanDeviceInfo {
    int index = 0;
    std::string name;
    std::string type; // "discrete", "integrated", "virtual", "cpu", "other"
    uint32_t api_version = 0;
    uint64_t vram_mb = 0;
    bool has_compute = false;
};

struct EffectRenderParams {
    std::string effect_id = "pixelize";
    float strength = 1.0f;
    float param1 = 0.5f;
    float param2 = 0.5f;
    float param3 = 0.5f;
    int palette = 0;
    bool mirror = false;
    bool reset_state = false;
    float time_sec = 0.0f;
    float dt_sec = 1.0f / 60.0f;
    BlinkOverlayParams blink_overlay{};
    FaceMaskGpuData face_mask{};
};

// Enumerate available Vulkan compute devices via runtime dlopen("libvulkan.so.1").
// Returns an empty vector if libvulkan is absent or no Vulkan devices exist.
std::vector<VulkanDeviceInfo> list_vulkan_devices();

class VulkanEngine {
public:
    VulkanEngine() = default;
    ~VulkanEngine();

    VulkanEngine(const VulkanEngine&) = delete;
    VulkanEngine& operator=(const VulkanEngine&) = delete;

    // Initialize Vulkan instance, device, descriptor layout, pipeline layout, and glyph atlas.
    // gpu_index = -1 auto-selects the best GPU (discrete > integrated > virtual > other > cpu).
    [[nodiscard]] bool init(int gpu_index, std::string& err);
    void shutdown() noexcept;

    [[nodiscard]] bool is_ready() const noexcept { return device_ != VK_NULL_HANDLE; }
    [[nodiscard]] const std::string& device_name() const noexcept { return device_name_; }
    [[nodiscard]] int device_index() const noexcept { return device_index_; }
    [[nodiscard]] std::string backend_label() const;

    // Execute the effect in `params` on packed RGB24 input (`width * height * 3`)
    // and write packed RGB24 output (`out_rgb`, resized automatically).
    [[nodiscard]] bool process_frame(const uint8_t* in_rgb, int width, int height,
                                     const EffectRenderParams& params,
                                     std::vector<uint8_t>& out_rgb,
                                     std::string& err);

private:
    struct GpuBuffer {
        VkBuffer buffer = VK_NULL_HANDLE;
        VkDeviceMemory memory = VK_NULL_HANDLE;
        VkDeviceSize size = 0;
        void* mapped = nullptr;
        bool coherent = false;
    };

    bool find_memory_type(uint32_t type_bits, VkMemoryPropertyFlags required,
                          VkMemoryPropertyFlags preferred, uint32_t& out_index,
                          bool& out_coherent) const;
    bool create_buffer(VkDeviceSize size, VkBufferUsageFlags usage,
                       VkMemoryPropertyFlags required, VkMemoryPropertyFlags preferred,
                       bool map_persistent, GpuBuffer& out, std::string& err);
    void destroy_buffer(GpuBuffer& buf) noexcept;

    bool ensure_frame_buffers(uint32_t width, uint32_t height, std::string& err);
    void destroy_frame_buffers() noexcept;
    bool upload_glyph_atlas(std::string& err);
    bool update_descriptors(std::string& err);
    VkPipeline get_or_create_pipeline(std::string_view shader_name, std::string& err);

    void cmd_compute_barrier(VkCommandBuffer cmd) const;
    void cmd_transfer_to_compute_barrier(VkCommandBuffer cmd) const;
    void cmd_compute_to_transfer_barrier(VkCommandBuffer cmd) const;
    void cmd_transfer_to_host_barrier(VkCommandBuffer cmd) const;

    bool record_standard_passes(VkCommandBuffer cmd, const EffectInfo& info,
                                const EffectRenderParams& params, bool reset_state,
                                std::string& err);
    bool record_blink_overlay_passes(VkCommandBuffer cmd, const EffectRenderParams& params,
                                     std::string& err);

    VkLoader loader_;
    VkInstance instance_ = VK_NULL_HANDLE;
    VkInstanceDispatch idisp_{};
    VkPhysicalDevice phys_device_ = VK_NULL_HANDLE;
    VkPhysicalDeviceMemoryProperties mem_props_{};
    VkDevice device_ = VK_NULL_HANDLE;
    VkDeviceDispatch ddisp_{};
    VkQueue queue_ = VK_NULL_HANDLE;
    uint32_t queue_family_index_ = 0;

    VkCommandPool cmd_pool_ = VK_NULL_HANDLE;
    VkCommandBuffer cmd_buf_ = VK_NULL_HANDLE;
    VkFence fence_ = VK_NULL_HANDLE;

    VkDescriptorSetLayout desc_layout_ = VK_NULL_HANDLE;
    VkPipelineLayout pipeline_layout_ = VK_NULL_HANDLE;
    VkDescriptorPool desc_pool_ = VK_NULL_HANDLE;
    VkDescriptorSet desc_set_ = VK_NULL_HANDLE;
    VkPipelineCache pipeline_cache_ = VK_NULL_HANDLE;

    GpuBuffer glyph_buf_;
    GpuBuffer staging_in_;
    GpuBuffer staging_out_;
    GpuBuffer staging_face_;
    GpuBuffer input_buf_;
    GpuBuffer output_buf_;
    GpuBuffer ping_buf_;
    GpuBuffer pong_buf_;
    GpuBuffer prev_buf_;
    GpuBuffer state_buf_;
    GpuBuffer aux_a_buf_;
    GpuBuffer aux_b_buf_;

    struct TransparentStringHash {
        using is_transparent = void;
        size_t operator()(std::string_view sv) const noexcept { return std::hash<std::string_view>{}(sv); }
        size_t operator()(const std::string& s) const noexcept { return std::hash<std::string_view>{}(s); }
    };

    std::unordered_map<std::string, VkPipeline, TransparentStringHash, std::equal_to<>> pipelines_;

    uint32_t alloc_width_ = 0;
    uint32_t alloc_height_ = 0;
    uint32_t frame_index_ = 0;
    std::string active_effect_id_;
    bool force_reset_ = true;
    bool submission_pending_ = false;

    std::string device_name_;
    int device_index_ = -1;
};

} // namespace camfx
