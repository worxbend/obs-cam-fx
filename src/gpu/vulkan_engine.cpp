#include "gpu/vulkan_engine.hpp"

#include "core/glyph_atlas.hpp"
#include "gpu/embedded_shaders.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>

namespace camfx {

namespace {

constexpr uint64_t kFenceTimeoutNs = 5'000'000'000ULL; // 5 s

const char* device_type_name(VkPhysicalDeviceType t) noexcept {
    switch (t) {
        case VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU: return "discrete";
        case VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU: return "integrated";
        case VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU: return "virtual";
        case VK_PHYSICAL_DEVICE_TYPE_CPU: return "cpu";
        default: return "other";
    }
}

int device_type_rank(VkPhysicalDeviceType t) noexcept {
    switch (t) {
        case VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU: return 4;
        case VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU: return 3;
        case VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU: return 2;
        case VK_PHYSICAL_DEVICE_TYPE_OTHER: return 1;
        case VK_PHYSICAL_DEVICE_TYPE_CPU: return 0;
        default: return 0;
    }
}

bool find_compute_queue_family(const VkInstanceDispatch& idisp, VkPhysicalDevice pd, uint32_t& out_family) {
    uint32_t count = 0;
    idisp.GetPhysicalDeviceQueueFamilyProperties(pd, &count, nullptr);
    if (count == 0) return false;
    std::vector<VkQueueFamilyProperties> props(count);
    idisp.GetPhysicalDeviceQueueFamilyProperties(pd, &count, props.data());

    // Prefer dedicated compute queue if available, else any compute-capable queue.
    int best = -1;
    for (uint32_t i = 0; i < count; ++i) {
        if ((props[i].queueFlags & VK_QUEUE_COMPUTE_BIT) != 0 && props[i].queueCount > 0) {
            if ((props[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) == 0) {
                out_family = i;
                return true;
            }
            if (best < 0) best = static_cast<int>(i);
        }
    }
    if (best >= 0) {
        out_family = static_cast<uint32_t>(best);
        return true;
    }
    return false;
}

uint64_t device_local_vram_mb(const VkPhysicalDeviceMemoryProperties& mp) {
    uint64_t bytes = 0;
    for (uint32_t i = 0; i < mp.memoryHeapCount && i < VK_MAX_MEMORY_HEAPS; ++i) {
        if ((mp.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) != 0) {
            bytes += mp.memoryHeaps[i].size;
        }
    }
    return bytes / (1024ULL * 1024ULL);
}

void rgb24_to_rgba8(const uint8_t* __restrict src, const uint8_t* __restrict alpha,
                    uint8_t* __restrict dst, size_t pixel_count) {
    // Use aligned 32-bit word writes to PCIe write-combining staging memory.
    auto* __restrict dst32 = reinterpret_cast<uint32_t*>(dst);
    if (alpha) {
        for (size_t i = 0; i < pixel_count; ++i) {
            const uint32_t r = src[0];
            const uint32_t g = src[1];
            const uint32_t b = src[2];
            const uint32_t a = alpha[i];
            dst32[i] = r | (g << 8u) | (b << 16u) | (a << 24u);
            src += 3;
        }
    } else {
        for (size_t i = 0; i < pixel_count; ++i) {
            const uint32_t r = src[0];
            const uint32_t g = src[1];
            const uint32_t b = src[2];
            dst32[i] = r | (g << 8u) | (b << 16u);
            src += 3;
        }
    }
}

void rgba8_to_rgb24(const uint8_t* __restrict src, uint8_t* __restrict dst, size_t pixel_count) {
    const auto* __restrict src32 = reinterpret_cast<const uint32_t*>(src);
    for (size_t i = 0; i < pixel_count; ++i) {
        const uint32_t p = src32[i];
        dst[0] = static_cast<uint8_t>(p & 0xFFu);
        dst[1] = static_cast<uint8_t>((p >> 8u) & 0xFFu);
        dst[2] = static_cast<uint8_t>((p >> 16u) & 0xFFu);
        dst += 3;
    }
}

} // namespace

std::vector<VulkanDeviceInfo> list_vulkan_devices() {
    std::vector<VulkanDeviceInfo> result;
    VkLoader loader;
    std::string err;
    if (!loader.load(err)) {
        return result;
    }

    VkApplicationInfo app{};
    app.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    app.pApplicationName = "obs-cam-fx";
    app.applicationVersion = VK_MAKE_VERSION(0, 1, 0);
    app.pEngineName = "obs-cam-fx";
    app.engineVersion = VK_MAKE_VERSION(0, 1, 0);
    app.apiVersion = VK_API_VERSION_1_0;

    VkInstanceCreateInfo ici{};
    ici.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    ici.pApplicationInfo = &app;

    VkInstance instance = VK_NULL_HANDLE;
    if (loader.create_instance()(&ici, nullptr, &instance) != VK_SUCCESS || instance == VK_NULL_HANDLE) {
        return result;
    }

    VkInstanceDispatch idisp{};
    if (loader.load_instance_dispatch(instance, idisp, err)) {
        uint32_t count = 0;
        if (idisp.EnumeratePhysicalDevices(instance, &count, nullptr) == VK_SUCCESS && count > 0) {
            std::vector<VkPhysicalDevice> devs(count);
            if (idisp.EnumeratePhysicalDevices(instance, &count, devs.data()) == VK_SUCCESS) {
                for (uint32_t i = 0; i < count; ++i) {
                    VkPhysicalDeviceProperties props{};
                    VkPhysicalDeviceMemoryProperties mprops{};
                    idisp.GetPhysicalDeviceProperties(devs[i], &props);
                    idisp.GetPhysicalDeviceMemoryProperties(devs[i], &mprops);
                    uint32_t qf = 0;
                    VulkanDeviceInfo info;
                    info.index = static_cast<int>(i);
                    info.name = props.deviceName;
                    info.type = device_type_name(props.deviceType);
                    info.api_version = props.apiVersion;
                    info.vram_mb = device_local_vram_mb(mprops);
                    info.has_compute = find_compute_queue_family(idisp, devs[i], qf);
                    result.push_back(std::move(info));
                }
            }
        }
    }
    if (idisp.DestroyInstance) {
        idisp.DestroyInstance(instance, nullptr);
    }
    return result;
}

VulkanEngine::~VulkanEngine() {
    shutdown();
}

std::string VulkanEngine::backend_label() const {
    if (!is_ready()) return "Vulkan (uninitialized)";
    return "Vulkan GPU (" + device_name_ + ")";
}

bool VulkanEngine::init(int gpu_index, std::string& err) {
    shutdown();

    if (!loader_.load(err)) {
        return false;
    }

    VkApplicationInfo app{};
    app.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    app.pApplicationName = "obs-cam-fx";
    app.applicationVersion = VK_MAKE_VERSION(0, 1, 0);
    app.pEngineName = "obs-cam-fx";
    app.engineVersion = VK_MAKE_VERSION(0, 1, 0);
    app.apiVersion = VK_API_VERSION_1_0;

    VkInstanceCreateInfo ici{};
    ici.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    ici.pApplicationInfo = &app;

    VkResult res = loader_.create_instance()(&ici, nullptr, &instance_);
    if (res != VK_SUCCESS) {
        err = std::string("vkCreateInstance failed: ") + vk_result_name(res);
        shutdown();
        return false;
    }
    if (!loader_.load_instance_dispatch(instance_, idisp_, err)) {
        shutdown();
        return false;
    }

    uint32_t dev_count = 0;
    res = idisp_.EnumeratePhysicalDevices(instance_, &dev_count, nullptr);
    if (res != VK_SUCCESS || dev_count == 0) {
        err = "No Vulkan physical devices found";
        shutdown();
        return false;
    }
    std::vector<VkPhysicalDevice> devs(dev_count);
    res = idisp_.EnumeratePhysicalDevices(instance_, &dev_count, devs.data());
    if (res != VK_SUCCESS || dev_count == 0) {
        err = "Failed to enumerate Vulkan physical devices";
        shutdown();
        return false;
    }

    int chosen = -1;
    uint32_t chosen_qf = 0;
    if (gpu_index >= 0) {
        if (static_cast<uint32_t>(gpu_index) >= dev_count) {
            err = "Requested --gpu " + std::to_string(gpu_index) + " out of range (found " +
                  std::to_string(dev_count) + " Vulkan devices)";
            shutdown();
            return false;
        }
        if (!find_compute_queue_family(idisp_, devs[static_cast<size_t>(gpu_index)], chosen_qf)) {
            err = "Vulkan device " + std::to_string(gpu_index) + " has no compute queue";
            shutdown();
            return false;
        }
        chosen = gpu_index;
    } else {
        int best_rank = -1;
        for (uint32_t i = 0; i < dev_count; ++i) {
            uint32_t qf = 0;
            if (!find_compute_queue_family(idisp_, devs[i], qf)) continue;
            VkPhysicalDeviceProperties props{};
            idisp_.GetPhysicalDeviceProperties(devs[i], &props);
            const int rank = device_type_rank(props.deviceType);
            if (rank > best_rank) {
                best_rank = rank;
                chosen = static_cast<int>(i);
                chosen_qf = qf;
            }
        }
    }

    if (chosen < 0) {
        err = "No Vulkan physical device supports compute shaders";
        shutdown();
        return false;
    }

    phys_device_ = devs[static_cast<size_t>(chosen)];
    device_index_ = chosen;
    queue_family_index_ = chosen_qf;

    VkPhysicalDeviceProperties props{};
    idisp_.GetPhysicalDeviceProperties(phys_device_, &props);
    device_name_ = props.deviceName;
    idisp_.GetPhysicalDeviceMemoryProperties(phys_device_, &mem_props_);

    if (props.limits.maxPushConstantsSize < sizeof(PushParams)) {
        err = "Vulkan device maxPushConstantsSize < 48 bytes";
        shutdown();
        return false;
    }

    const float queue_priority = 1.0f;
    VkDeviceQueueCreateInfo qci{};
    qci.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
    qci.queueFamilyIndex = queue_family_index_;
    qci.queueCount = 1;
    qci.pQueuePriorities = &queue_priority;

    VkDeviceCreateInfo dci{};
    dci.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    dci.queueCreateInfoCount = 1;
    dci.pQueueCreateInfos = &qci;

    res = idisp_.CreateDevice(phys_device_, &dci, nullptr, &device_);
    if (res != VK_SUCCESS) {
        err = std::string("vkCreateDevice failed: ") + vk_result_name(res);
        shutdown();
        return false;
    }
    if (!loader_.load_device_dispatch(idisp_, device_, ddisp_, err)) {
        shutdown();
        return false;
    }
    ddisp_.GetDeviceQueue(device_, queue_family_index_, 0, &queue_);

    // Command pool + primary command buffer + fence
    VkCommandPoolCreateInfo cpci{};
    cpci.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    cpci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    cpci.queueFamilyIndex = queue_family_index_;
    res = ddisp_.CreateCommandPool(device_, &cpci, nullptr, &cmd_pool_);
    if (res != VK_SUCCESS) {
        err = std::string("vkCreateCommandPool failed: ") + vk_result_name(res);
        shutdown();
        return false;
    }

    VkCommandBufferAllocateInfo cbai{};
    cbai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    cbai.commandPool = cmd_pool_;
    cbai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cbai.commandBufferCount = 1;
    res = ddisp_.AllocateCommandBuffers(device_, &cbai, &cmd_buf_);
    if (res != VK_SUCCESS) {
        err = std::string("vkAllocateCommandBuffers failed: ") + vk_result_name(res);
        shutdown();
        return false;
    }

    VkFenceCreateInfo fci{};
    fci.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
    res = ddisp_.CreateFence(device_, &fci, nullptr, &fence_);
    if (res != VK_SUCCESS) {
        err = std::string("vkCreateFence failed: ") + vk_result_name(res);
        shutdown();
        return false;
    }

    // Shared DescriptorSetLayout with all 9 storage buffer bindings (0..8)
    std::array<VkDescriptorSetLayoutBinding, kShaderBindingCount> bindings{};
    for (uint32_t i = 0; i < kShaderBindingCount; ++i) {
        bindings[i].binding = i;
        bindings[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        bindings[i].descriptorCount = 1;
        bindings[i].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    }
    VkDescriptorSetLayoutCreateInfo dslci{};
    dslci.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    dslci.bindingCount = static_cast<uint32_t>(bindings.size());
    dslci.pBindings = bindings.data();
    res = ddisp_.CreateDescriptorSetLayout(device_, &dslci, nullptr, &desc_layout_);
    if (res != VK_SUCCESS) {
        err = std::string("vkCreateDescriptorSetLayout failed: ") + vk_result_name(res);
        shutdown();
        return false;
    }

    // Shared PipelineLayout with 48-byte PushParams push constants
    VkPushConstantRange pcr{};
    pcr.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    pcr.offset = 0;
    pcr.size = sizeof(PushParams);

    VkPipelineLayoutCreateInfo plci{};
    plci.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    plci.setLayoutCount = 1;
    plci.pSetLayouts = &desc_layout_;
    plci.pushConstantRangeCount = 1;
    plci.pPushConstantRanges = &pcr;
    res = ddisp_.CreatePipelineLayout(device_, &plci, nullptr, &pipeline_layout_);
    if (res != VK_SUCCESS) {
        err = std::string("vkCreatePipelineLayout failed: ") + vk_result_name(res);
        shutdown();
        return false;
    }

    // DescriptorPool + single reusable DescriptorSet
    VkDescriptorPoolSize dps{};
    dps.type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    dps.descriptorCount = kShaderBindingCount;

    VkDescriptorPoolCreateInfo dpci{};
    dpci.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    dpci.maxSets = 1;
    dpci.poolSizeCount = 1;
    dpci.pPoolSizes = &dps;
    res = ddisp_.CreateDescriptorPool(device_, &dpci, nullptr, &desc_pool_);
    if (res != VK_SUCCESS) {
        err = std::string("vkCreateDescriptorPool failed: ") + vk_result_name(res);
        shutdown();
        return false;
    }

    VkDescriptorSetAllocateInfo dsai{};
    dsai.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    dsai.descriptorPool = desc_pool_;
    dsai.descriptorSetCount = 1;
    dsai.pSetLayouts = &desc_layout_;
    res = ddisp_.AllocateDescriptorSets(device_, &dsai, &desc_set_);
    if (res != VK_SUCCESS) {
        err = std::string("vkAllocateDescriptorSets failed: ") + vk_result_name(res);
        shutdown();
        return false;
    }

    // Pipeline cache
    VkPipelineCacheCreateInfo pcci{};
    pcci.sType = VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO;
    res = ddisp_.CreatePipelineCache(device_, &pcci, nullptr, &pipeline_cache_);
    if (res != VK_SUCCESS) {
        pipeline_cache_ = VK_NULL_HANDLE; // non-fatal
    }

    if (!upload_glyph_atlas(err)) {
        shutdown();
        return false;
    }

    force_reset_ = true;
    return true;
}

void VulkanEngine::shutdown() noexcept {
    if (device_ != VK_NULL_HANDLE) {
        if (ddisp_.DeviceWaitIdle) {
            (void)ddisp_.DeviceWaitIdle(device_);
        }
        for (auto& kv : pipelines_) {
            if (kv.second != VK_NULL_HANDLE && ddisp_.DestroyPipeline) {
                ddisp_.DestroyPipeline(device_, kv.second, nullptr);
            }
        }
        pipelines_.clear();

        destroy_frame_buffers();
        destroy_buffer(glyph_buf_);

        if (pipeline_cache_ != VK_NULL_HANDLE && ddisp_.DestroyPipelineCache) {
            ddisp_.DestroyPipelineCache(device_, pipeline_cache_, nullptr);
            pipeline_cache_ = VK_NULL_HANDLE;
        }
        if (desc_pool_ != VK_NULL_HANDLE && ddisp_.DestroyDescriptorPool) {
            ddisp_.DestroyDescriptorPool(device_, desc_pool_, nullptr);
            desc_pool_ = VK_NULL_HANDLE;
            desc_set_ = VK_NULL_HANDLE;
        }
        if (pipeline_layout_ != VK_NULL_HANDLE && ddisp_.DestroyPipelineLayout) {
            ddisp_.DestroyPipelineLayout(device_, pipeline_layout_, nullptr);
            pipeline_layout_ = VK_NULL_HANDLE;
        }
        if (desc_layout_ != VK_NULL_HANDLE && ddisp_.DestroyDescriptorSetLayout) {
            ddisp_.DestroyDescriptorSetLayout(device_, desc_layout_, nullptr);
            desc_layout_ = VK_NULL_HANDLE;
        }
        if (fence_ != VK_NULL_HANDLE && ddisp_.DestroyFence) {
            ddisp_.DestroyFence(device_, fence_, nullptr);
            fence_ = VK_NULL_HANDLE;
        }
        if (cmd_pool_ != VK_NULL_HANDLE && ddisp_.DestroyCommandPool) {
            ddisp_.DestroyCommandPool(device_, cmd_pool_, nullptr);
            cmd_pool_ = VK_NULL_HANDLE;
            cmd_buf_ = VK_NULL_HANDLE;
        }
        if (ddisp_.DestroyDevice) {
            ddisp_.DestroyDevice(device_, nullptr);
        }
        device_ = VK_NULL_HANDLE;
    }
    if (instance_ != VK_NULL_HANDLE) {
        if (idisp_.DestroyInstance) {
            idisp_.DestroyInstance(instance_, nullptr);
        }
        instance_ = VK_NULL_HANDLE;
    }
    idisp_ = {};
    ddisp_ = {};
    phys_device_ = VK_NULL_HANDLE;
    queue_ = VK_NULL_HANDLE;
    alloc_width_ = 0;
    alloc_height_ = 0;
    frame_index_ = 0;
    active_effect_id_.clear();
    force_reset_ = true;
    submission_pending_ = false;
    device_name_.clear();
    device_index_ = -1;
    loader_.unload();
}

bool VulkanEngine::find_memory_type(uint32_t type_bits, VkMemoryPropertyFlags required,
                                    VkMemoryPropertyFlags preferred, uint32_t& out_index,
                                    bool& out_coherent) const {
    const uint32_t count = std::min<uint32_t>(mem_props_.memoryTypeCount, VK_MAX_MEMORY_TYPES);
    // Pass 1: match both required and preferred flags.
    for (uint32_t i = 0; i < count; ++i) {
        if ((type_bits & (1u << i)) == 0) continue;
        const VkMemoryPropertyFlags pf = mem_props_.memoryTypes[i].propertyFlags;
        if ((pf & (required | preferred)) == (required | preferred)) {
            out_index = i;
            out_coherent = (pf & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) != 0;
            return true;
        }
    }
    // Pass 2: match required flags only.
    for (uint32_t i = 0; i < count; ++i) {
        if ((type_bits & (1u << i)) == 0) continue;
        const VkMemoryPropertyFlags pf = mem_props_.memoryTypes[i].propertyFlags;
        if ((pf & required) == required) {
            out_index = i;
            out_coherent = (pf & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) != 0;
            return true;
        }
    }
    return false;
}

bool VulkanEngine::create_buffer(VkDeviceSize size, VkBufferUsageFlags usage,
                                 VkMemoryPropertyFlags required, VkMemoryPropertyFlags preferred,
                                 bool map_persistent, GpuBuffer& out, std::string& err) {
    destroy_buffer(out);

    VkBufferCreateInfo bci{};
    bci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bci.size = std::max<VkDeviceSize>(size, 64);
    bci.usage = usage;
    bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;

    VkResult res = ddisp_.CreateBuffer(device_, &bci, nullptr, &out.buffer);
    if (res != VK_SUCCESS) {
        err = std::string("vkCreateBuffer failed: ") + vk_result_name(res);
        return false;
    }

    VkMemoryRequirements req{};
    ddisp_.GetBufferMemoryRequirements(device_, out.buffer, &req);

    uint32_t mem_idx = 0;
    bool coherent = false;
    if (!find_memory_type(req.memoryTypeBits, required, preferred, mem_idx, coherent)) {
        err = "No compatible Vulkan memory type found";
        destroy_buffer(out);
        return false;
    }

    VkMemoryAllocateInfo mai{};
    mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    mai.allocationSize = req.size;
    mai.memoryTypeIndex = mem_idx;
    res = ddisp_.AllocateMemory(device_, &mai, nullptr, &out.memory);
    if (res != VK_SUCCESS) {
        err = std::string("vkAllocateMemory failed: ") + vk_result_name(res);
        destroy_buffer(out);
        return false;
    }

    res = ddisp_.BindBufferMemory(device_, out.buffer, out.memory, 0);
    if (res != VK_SUCCESS) {
        err = std::string("vkBindBufferMemory failed: ") + vk_result_name(res);
        destroy_buffer(out);
        return false;
    }

    out.size = bci.size;
    out.coherent = coherent;

    if (map_persistent) {
        // Map VK_WHOLE_SIZE so non-coherent Flush/InvalidateMappedMemoryRanges(VK_WHOLE_SIZE)
        // always satisfy VUID-VkMappedMemoryRange-size-01390 regardless of nonCoherentAtomSize.
        res = ddisp_.MapMemory(device_, out.memory, 0, VK_WHOLE_SIZE, 0, &out.mapped);
        if (res != VK_SUCCESS || !out.mapped) {
            err = std::string("vkMapMemory failed: ") + vk_result_name(res);
            destroy_buffer(out);
            return false;
        }
    }
    return true;
}

void VulkanEngine::destroy_buffer(GpuBuffer& buf) noexcept {
    if (device_ == VK_NULL_HANDLE) return;
    if (buf.mapped && buf.memory != VK_NULL_HANDLE) {
        ddisp_.UnmapMemory(device_, buf.memory);
        buf.mapped = nullptr;
    }
    if (buf.buffer != VK_NULL_HANDLE) {
        ddisp_.DestroyBuffer(device_, buf.buffer, nullptr);
        buf.buffer = VK_NULL_HANDLE;
    }
    if (buf.memory != VK_NULL_HANDLE) {
        ddisp_.FreeMemory(device_, buf.memory, nullptr);
        buf.memory = VK_NULL_HANDLE;
    }
    buf.size = 0;
    buf.coherent = false;
}

bool VulkanEngine::upload_glyph_atlas(std::string& err) {
    const auto& words = glyph_atlas_words();
    const VkDeviceSize bytes = static_cast<VkDeviceSize>(words.size() * sizeof(uint32_t));

    // Host-visible staging buffer -> device-local GlyphBuf (or host-visible directly if UMA).
    GpuBuffer stage;
    if (!create_buffer(bytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                       VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT, VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                       true, stage, err)) {
        return false;
    }
    std::memcpy(stage.mapped, words.data(), static_cast<size_t>(bytes));
    if (!stage.coherent) {
        VkMappedMemoryRange rng{};
        rng.sType = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE;
        rng.memory = stage.memory;
        rng.offset = 0;
        rng.size = VK_WHOLE_SIZE;
        (void)ddisp_.FlushMappedMemoryRanges(device_, 1, &rng);
    }

    if (!create_buffer(bytes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                       VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0, false, glyph_buf_, err)) {
        destroy_buffer(stage);
        return false;
    }

    VkCommandBufferBeginInfo bi{};
    bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    (void)ddisp_.ResetCommandBuffer(cmd_buf_, 0);
    VkResult res = ddisp_.BeginCommandBuffer(cmd_buf_, &bi);
    if (res == VK_SUCCESS) {
        VkBufferCopy cp{0, 0, bytes};
        ddisp_.CmdCopyBuffer(cmd_buf_, stage.buffer, glyph_buf_.buffer, 1, &cp);
        res = ddisp_.EndCommandBuffer(cmd_buf_);
    }
    bool submitted = false;
    if (res == VK_SUCCESS) {
        (void)ddisp_.ResetFences(device_, 1, &fence_);
        VkSubmitInfo si{};
        si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
        si.commandBufferCount = 1;
        si.pCommandBuffers = &cmd_buf_;
        res = ddisp_.QueueSubmit(queue_, 1, &si, fence_);
        submitted = (res == VK_SUCCESS);
    }
    if (submitted) {
        res = ddisp_.WaitForFences(device_, 1, &fence_, VK_TRUE, kFenceTimeoutNs);
        if (res != VK_SUCCESS && ddisp_.DeviceWaitIdle) {
            (void)ddisp_.DeviceWaitIdle(device_);
        }
    }
    destroy_buffer(stage);
    if (res != VK_SUCCESS) {
        err = std::string("Failed to upload GPU glyph atlas: ") + vk_result_name(res);
        return false;
    }
    return true;
}

void VulkanEngine::destroy_frame_buffers() noexcept {
    destroy_buffer(staging_in_);
    destroy_buffer(staging_out_);
    destroy_buffer(staging_face_);
    destroy_buffer(input_buf_);
    destroy_buffer(output_buf_);
    destroy_buffer(ping_buf_);
    destroy_buffer(pong_buf_);
    destroy_buffer(prev_buf_);
    destroy_buffer(state_buf_);
    destroy_buffer(aux_a_buf_);
    destroy_buffer(aux_b_buf_);
    alloc_width_ = 0;
    alloc_height_ = 0;
}

bool VulkanEngine::ensure_frame_buffers(uint32_t width, uint32_t height, std::string& err) {
    if (alloc_width_ == width && alloc_height_ == height && input_buf_.buffer != VK_NULL_HANDLE) {
        return true;
    }
    const VkResult idle_res = ddisp_.DeviceWaitIdle(device_);
    if (idle_res == VK_ERROR_DEVICE_LOST) {
        err = "Vulkan device lost before buffer resize";
        shutdown();
        return false;
    }
    submission_pending_ = false;
    destroy_frame_buffers();

    const VkDeviceSize pixel_count = static_cast<VkDeviceSize>(width) * static_cast<VkDeviceSize>(height);
    const VkDeviceSize rgba8_bytes = pixel_count * 4ULL;
    const VkDeviceSize vec4_bytes = pixel_count * 16ULL;

    const VkDeviceSize aux_a_bytes = std::max<VkDeviceSize>(kAuxAMinElements, kFaceAuxTotalVec4s) * 16ULL;
    const VkDeviceSize aux_b_bytes = static_cast<VkDeviceSize>(kAuxBMinElements) * 4ULL;

    const VkBufferUsageFlags storage_rw =
        VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT;

    const VkDeviceSize face_bytes = static_cast<VkDeviceSize>(kFaceAuxTotalVec4s) * 16ULL;

    bool ok =
        create_buffer(rgba8_bytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                      VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT, VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                      true, staging_in_, err) &&
        create_buffer(rgba8_bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                      VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT,
                      VK_MEMORY_PROPERTY_HOST_COHERENT_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT,
                      true, staging_out_, err) &&
        create_buffer(face_bytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                      VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT, VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                      true, staging_face_, err) &&
        create_buffer(rgba8_bytes, storage_rw, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0, false, input_buf_, err) &&
        create_buffer(rgba8_bytes, storage_rw, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0, false, output_buf_, err) &&
        create_buffer(vec4_bytes, storage_rw, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0, false, ping_buf_, err) &&
        create_buffer(vec4_bytes, storage_rw, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0, false, pong_buf_, err) &&
        create_buffer(rgba8_bytes, storage_rw, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0, false, prev_buf_, err) &&
        create_buffer(vec4_bytes, storage_rw, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0, false, state_buf_, err) &&
        create_buffer(aux_a_bytes, storage_rw, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0, false, aux_a_buf_, err) &&
        create_buffer(aux_b_bytes, storage_rw, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0, false, aux_b_buf_, err);

    if (!ok) {
        destroy_frame_buffers();
        return false;
    }

    if (!update_descriptors(err)) {
        destroy_frame_buffers();
        return false;
    }

    alloc_width_ = width;
    alloc_height_ = height;
    force_reset_ = true;
    return true;
}

bool VulkanEngine::update_descriptors(std::string& err) {
    (void)err;
    const std::array<VkDescriptorBufferInfo, kShaderBindingCount> infos{{
        {input_buf_.buffer, 0, input_buf_.size},
        {output_buf_.buffer, 0, output_buf_.size},
        {ping_buf_.buffer, 0, ping_buf_.size},
        {pong_buf_.buffer, 0, pong_buf_.size},
        {prev_buf_.buffer, 0, prev_buf_.size},
        {state_buf_.buffer, 0, state_buf_.size},
        {glyph_buf_.buffer, 0, glyph_buf_.size},
        {aux_a_buf_.buffer, 0, aux_a_buf_.size},
        {aux_b_buf_.buffer, 0, aux_b_buf_.size},
    }};

    std::array<VkWriteDescriptorSet, kShaderBindingCount> writes{};
    for (uint32_t i = 0; i < kShaderBindingCount; ++i) {
        writes[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        writes[i].dstSet = desc_set_;
        writes[i].dstBinding = i;
        writes[i].descriptorCount = 1;
        writes[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        writes[i].pBufferInfo = &infos[i];
    }
    ddisp_.UpdateDescriptorSets(device_, static_cast<uint32_t>(writes.size()), writes.data(), 0, nullptr);
    return true;
}

VkPipeline VulkanEngine::get_or_create_pipeline(std::string_view shader_name, std::string& err) {
    const auto it = pipelines_.find(shader_name);
    if (it != pipelines_.end()) {
        return it->second;
    }
    const std::string key(shader_name);

    const EmbeddedShader* spv = find_embedded_shader(shader_name);
    if (!spv || !spv->words || spv->word_count == 0) {
        err = "Embedded SPIR-V shader not found: " + key;
        return VK_NULL_HANDLE;
    }

    VkShaderModuleCreateInfo smci{};
    smci.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    smci.codeSize = spv->word_count * sizeof(uint32_t);
    smci.pCode = spv->words;

    VkShaderModule mod = VK_NULL_HANDLE;
    VkResult res = ddisp_.CreateShaderModule(device_, &smci, nullptr, &mod);
    if (res != VK_SUCCESS) {
        err = "vkCreateShaderModule(" + key + ") failed: " + vk_result_name(res);
        return VK_NULL_HANDLE;
    }

    VkComputePipelineCreateInfo cpci{};
    cpci.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
    cpci.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    cpci.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    cpci.stage.module = mod;
    cpci.stage.pName = "main";
    cpci.layout = pipeline_layout_;
    cpci.basePipelineIndex = -1;

    VkPipeline pipe = VK_NULL_HANDLE;
    res = ddisp_.CreateComputePipelines(device_, pipeline_cache_, 1, &cpci, nullptr, &pipe);
    ddisp_.DestroyShaderModule(device_, mod, nullptr);

    if (res != VK_SUCCESS) {
        err = "vkCreateComputePipelines(" + key + ") failed: " + vk_result_name(res);
        return VK_NULL_HANDLE;
    }
    pipelines_.emplace(key, pipe);
    return pipe;
}

void VulkanEngine::cmd_compute_barrier(VkCommandBuffer cmd) const {
    VkMemoryBarrier mb{};
    mb.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
    mb.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    mb.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
    ddisp_.CmdPipelineBarrier(cmd,
                              VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                              VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                              0, 1, &mb, 0, nullptr, 0, nullptr);
}

void VulkanEngine::cmd_transfer_to_compute_barrier(VkCommandBuffer cmd) const {
    VkMemoryBarrier mb{};
    mb.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
    mb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    mb.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
    ddisp_.CmdPipelineBarrier(cmd,
                              VK_PIPELINE_STAGE_TRANSFER_BIT,
                              VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                              0, 1, &mb, 0, nullptr, 0, nullptr);
}

void VulkanEngine::cmd_compute_to_transfer_barrier(VkCommandBuffer cmd) const {
    VkMemoryBarrier mb{};
    mb.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
    mb.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    mb.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
    ddisp_.CmdPipelineBarrier(cmd,
                              VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                              VK_PIPELINE_STAGE_TRANSFER_BIT,
                              0, 1, &mb, 0, nullptr, 0, nullptr);
}

void VulkanEngine::cmd_transfer_to_host_barrier(VkCommandBuffer cmd) const {
    VkMemoryBarrier mb{};
    mb.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
    mb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    mb.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    ddisp_.CmdPipelineBarrier(cmd,
                              VK_PIPELINE_STAGE_TRANSFER_BIT,
                              VK_PIPELINE_STAGE_HOST_BIT,
                              0, 1, &mb, 0, nullptr, 0, nullptr);
}

bool VulkanEngine::record_standard_passes(VkCommandBuffer cmd, const EffectInfo& info,
                                          const EffectRenderParams& params, bool reset_state,
                                          std::string& err) {
    const uint32_t w = alloc_width_;
    const uint32_t h = alloc_height_;
    const uint32_t wh = (w + 1u) / 2u;
    const uint32_t hh = (h + 1u) / 2u;
    const uint32_t palette = static_cast<uint32_t>(std::clamp(params.palette, 0, 255));

    for (size_t i = 0; i < info.passes.size(); ++i) {
        const EffectPass& p = info.passes[i];
        VkPipeline pipe = get_or_create_pipeline(p.shader_name, err);
        if (pipe == VK_NULL_HANDLE) {
            return false;
        }

        PushParams pc{};
        pc.width = w;
        pc.height = h;
        pc.frame_index = frame_index_;
        pc.flags = pack_push_flags(params.mirror, reset_state, p.pass_index, palette);
        pc.time_sec = params.time_sec;
        pc.strength = std::clamp(params.strength, 0.0f, 1.0f);
        pc.param1 = std::clamp(params.param1, 0.0f, 1.0f);
        pc.param2 = std::clamp(params.param2, 0.0f, 1.0f);
        pc.param3 = std::clamp(params.param3, 0.0f, 1.0f);
        pc.aux0 = p.pass_dt_in_aux0 ? params.dt_sec : p.aux0;
        pc.aux1 = p.aux1;
        pc.aux2 = p.aux2;

        uint32_t gx = div_ceil(w, kWorkgroupSize2D);
        uint32_t gy = div_ceil(h, kWorkgroupSize2D);
        if (p.dispatch == DispatchKind::Half2D) {
            gx = div_ceil(wh, kWorkgroupSize2D);
            gy = div_ceil(hh, kWorkgroupSize2D);
        }

        ddisp_.CmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipe);
        ddisp_.CmdPushConstants(cmd, pipeline_layout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(PushParams), &pc);
        ddisp_.CmdDispatch(cmd, gx, gy, 1);

        if (i + 1 < info.passes.size()) {
            cmd_compute_barrier(cmd);
        }
    }
    return true;
}

bool VulkanEngine::record_blink_overlay_passes(VkCommandBuffer cmd, const EffectRenderParams& params,
                                               std::string& err) {
    VkPipeline pipe = get_or_create_pipeline("blink_fx_overlay", err);
    if (pipe == VK_NULL_HANDLE) {
        return false;
    }

    const uint32_t w = alloc_width_;
    const uint32_t h = alloc_height_;
    const uint32_t gx = div_ceil(w, kWorkgroupSize2D);
    const uint32_t gy = div_ceil(h, kWorkgroupSize2D);

    PushParams pc{};
    pc.width = w;
    pc.height = h;
    pc.frame_index = frame_index_;
    pc.time_sec = params.time_sec;
    pc.strength = 1.0f;
    pc.param1 = std::clamp(params.blink_overlay.glitch_intensity, 0.0f, 1.0f);
    pc.param2 = params.blink_overlay.glitch_seed;
    pc.param3 = std::clamp(params.blink_overlay.ripple_age, 0.0f, 1.0f);
    pc.aux0 = params.blink_overlay.ripple_x;
    pc.aux1 = params.blink_overlay.ripple_y;
    pc.aux2 = static_cast<float>(params.blink_overlay.ripple_style);

    ddisp_.CmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipe);

    // Pass 0: Copy OutputBuf -> PingBuf
    pc.flags = pack_push_flags(params.mirror, false, 0u, 0u);
    ddisp_.CmdPushConstants(cmd, pipeline_layout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(PushParams), &pc);
    ddisp_.CmdDispatch(cmd, gx, gy, 1);
    cmd_compute_barrier(cmd);

    // Pass 1: Reality-Glitch Burst + Localized Eye Ripple & Starlight Sparkles
    pc.flags = pack_push_flags(params.mirror, false, 1u, 0u);
    ddisp_.CmdPushConstants(cmd, pipeline_layout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(PushParams), &pc);
    ddisp_.CmdDispatch(cmd, gx, gy, 1);
    return true;
}

bool VulkanEngine::process_frame(const uint8_t* in_rgb, int width, int height,
                                 const EffectRenderParams& params,
                                 std::vector<uint8_t>& out_rgb,
                                 std::string& err) {
    if (!is_ready()) {
        err = "VulkanEngine is not initialized";
        return false;
    }
    if (submission_pending_) {
        const VkResult wait_res = ddisp_.WaitForFences(device_, 1, &fence_, VK_TRUE, kFenceTimeoutNs);
        if (wait_res == VK_SUCCESS) {
            submission_pending_ = false;
        } else {
            err = std::string("Previous Vulkan submission did not complete: ") + vk_result_name(wait_res);
            if (wait_res == VK_ERROR_DEVICE_LOST) {
                shutdown();
            }
            return false;
        }
    }
    if (!in_rgb || width <= 0 || height <= 0 || width > 8192 || height > 8192) {
        err = "Invalid frame dimensions for VulkanEngine";
        return false;
    }

    const EffectInfo* info = find_effect(params.effect_id);
    if (!info) {
        err = "Unknown effect: " + params.effect_id;
        return false;
    }

    const uint32_t uw = static_cast<uint32_t>(width);
    const uint32_t uh = static_cast<uint32_t>(height);
    if (!ensure_frame_buffers(uw, uh, err)) {
        return false;
    }

    const bool effect_changed = (active_effect_id_ != info->id);
    const bool reset_state = force_reset_ || params.reset_state || effect_changed;
    if (effect_changed) {
        active_effect_id_ = std::string(info->id);
        frame_index_ = 0;
    } else if (reset_state) {
        frame_index_ = 0;
    }

    const size_t pixel_count = static_cast<size_t>(uw) * static_cast<size_t>(uh);
    const VkDeviceSize rgba8_bytes = static_cast<VkDeviceSize>(pixel_count) * 4ULL;

    rgb24_to_rgba8(in_rgb, nullptr, static_cast<uint8_t*>(staging_in_.mapped), pixel_count);
    if (!staging_in_.coherent) {
        VkMappedMemoryRange rng{};
        rng.sType = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE;
        rng.memory = staging_in_.memory;
        rng.offset = 0;
        rng.size = VK_WHOLE_SIZE;
        (void)ddisp_.FlushMappedMemoryRanges(device_, 1, &rng);
    }

    const bool is_face_mask = is_face_mask_effect(info->id);
    const bool uses_prev_buf = (info->id == "glitch" || info->id == "motion_echo");
    VkDeviceSize aux_upload_bytes = 0;
    if (is_face_mask && staging_face_.mapped) {
        static const FaceMaskGpuData kSyntheticFaceMask = make_synthetic_face_mask();
        const FaceMaskGpuData& fm = params.face_mask.has_tracker_data ? params.face_mask : kSyntheticFaceMask;
        aux_upload_bytes = fm.packed.size() * sizeof(float);
        std::memcpy(staging_face_.mapped, fm.packed.data(), static_cast<size_t>(aux_upload_bytes));
        if (!staging_face_.coherent) {
            VkMappedMemoryRange rng{};
            rng.sType = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE;
            rng.memory = staging_face_.memory;
            rng.offset = 0;
            rng.size = VK_WHOLE_SIZE;
            (void)ddisp_.FlushMappedMemoryRanges(device_, 1, &rng);
        }
    }

    VkResult res = ddisp_.ResetCommandBuffer(cmd_buf_, 0);
    if (res != VK_SUCCESS) {
        err = std::string("vkResetCommandBuffer failed: ") + vk_result_name(res);
        return false;
    }

    VkCommandBufferBeginInfo bi{};
    bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    res = ddisp_.BeginCommandBuffer(cmd_buf_, &bi);
    if (res != VK_SUCCESS) {
        err = std::string("vkBeginCommandBuffer failed: ") + vk_result_name(res);
        return false;
    }

    // Upload InputBuf
    VkBufferCopy up_copy{0, 0, rgba8_bytes};
    ddisp_.CmdCopyBuffer(cmd_buf_, staging_in_.buffer, input_buf_.buffer, 1, &up_copy);

    if (reset_state) {
        ddisp_.CmdFillBuffer(cmd_buf_, state_buf_.buffer, 0, VK_WHOLE_SIZE, 0u);
        if (aux_upload_bytes == 0) {
            ddisp_.CmdFillBuffer(cmd_buf_, aux_a_buf_.buffer, 0, VK_WHOLE_SIZE, 0u);
        } else if (aux_upload_bytes < aux_a_buf_.size) {
            // Only clear the non-overlapping tail so CmdFillBuffer and CmdCopyBuffer have no WAW race.
            ddisp_.CmdFillBuffer(cmd_buf_, aux_a_buf_.buffer, aux_upload_bytes, VK_WHOLE_SIZE, 0u);
        }
        if (uses_prev_buf) {
            ddisp_.CmdCopyBuffer(cmd_buf_, staging_in_.buffer, prev_buf_.buffer, 1, &up_copy);
        }
    }

    if (aux_upload_bytes > 0 && staging_face_.buffer != VK_NULL_HANDLE) {
        VkBufferCopy aux_copy{0, 0, aux_upload_bytes};
        ddisp_.CmdCopyBuffer(cmd_buf_, staging_face_.buffer, aux_a_buf_.buffer, 1, &aux_copy);
    }

    cmd_transfer_to_compute_barrier(cmd_buf_);

    // Bind shared descriptor set 0 once for all passes
    ddisp_.CmdBindDescriptorSets(cmd_buf_, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline_layout_,
                                 0, 1, &desc_set_, 0, nullptr);

    bool recorded = record_standard_passes(cmd_buf_, *info, params, reset_state, err);
    if (recorded && params.blink_overlay.active()) {
        cmd_compute_barrier(cmd_buf_);
        recorded = record_blink_overlay_passes(cmd_buf_, params, err);
    }
    if (!recorded) {
        (void)ddisp_.EndCommandBuffer(cmd_buf_);
        return false;
    }

    cmd_compute_to_transfer_barrier(cmd_buf_);

    // Download OutputBuf and update PrevBuf only for effects that read PrevBuf (and not redundantly on reset)
    VkBufferCopy dl_copy{0, 0, rgba8_bytes};
    ddisp_.CmdCopyBuffer(cmd_buf_, output_buf_.buffer, staging_out_.buffer, 1, &dl_copy);
    if (!reset_state && uses_prev_buf) {
        ddisp_.CmdCopyBuffer(cmd_buf_, input_buf_.buffer, prev_buf_.buffer, 1, &dl_copy);
    }

    cmd_transfer_to_host_barrier(cmd_buf_);

    res = ddisp_.EndCommandBuffer(cmd_buf_);
    if (res != VK_SUCCESS) {
        err = std::string("vkEndCommandBuffer failed: ") + vk_result_name(res);
        return false;
    }

    res = ddisp_.ResetFences(device_, 1, &fence_);
    if (res != VK_SUCCESS) {
        err = std::string("vkResetFences failed: ") + vk_result_name(res);
        return false;
    }

    VkSubmitInfo si{};
    si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    si.commandBufferCount = 1;
    si.pCommandBuffers = &cmd_buf_;
    res = ddisp_.QueueSubmit(queue_, 1, &si, fence_);
    if (res != VK_SUCCESS) {
        err = std::string("vkQueueSubmit failed: ") + vk_result_name(res);
        if (res == VK_ERROR_DEVICE_LOST) {
            shutdown();
        }
        return false;
    }
    submission_pending_ = true;

    res = ddisp_.WaitForFences(device_, 1, &fence_, VK_TRUE, kFenceTimeoutNs);
    if (res != VK_SUCCESS) {
        err = std::string("vkWaitForFences failed: ") + vk_result_name(res);
        if (res == VK_ERROR_DEVICE_LOST) {
            shutdown();
        }
        return false;
    }
    submission_pending_ = false;

    if (!staging_out_.coherent) {
        VkMappedMemoryRange rng{};
        rng.sType = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE;
        rng.memory = staging_out_.memory;
        rng.offset = 0;
        rng.size = VK_WHOLE_SIZE;
        (void)ddisp_.InvalidateMappedMemoryRanges(device_, 1, &rng);
    }

    out_rgb.resize(pixel_count * 3);
    rgba8_to_rgb24(static_cast<const uint8_t*>(staging_out_.mapped), out_rgb.data(), pixel_count);

    force_reset_ = false;
    ++frame_index_;
    return true;
}

} // namespace camfx
