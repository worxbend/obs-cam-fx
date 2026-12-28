#include "gpu/vk_loader.hpp"

#include <dlfcn.h>

namespace camfx {

namespace {

template <typename Pfn>
bool load_inst_fn(PFN_vkGetInstanceProcAddr get_proc, VkInstance instance, const char* name, Pfn& out, std::string& err) {
    out = reinterpret_cast<Pfn>(get_proc(instance, name));
    if (!out) {
        err = std::string("Missing Vulkan instance function: ") + name;
        return false;
    }
    return true;
}

template <typename Pfn>
bool load_dev_fn(PFN_vkGetDeviceProcAddr get_proc, VkDevice device, const char* name, Pfn& out, std::string& err) {
    out = reinterpret_cast<Pfn>(get_proc(device, name));
    if (!out) {
        err = std::string("Missing Vulkan device function: ") + name;
        return false;
    }
    return true;
}

} // namespace

VkLoader::~VkLoader() {
    unload();
}

bool VkLoader::load(std::string& err) {
    if (lib_ != nullptr) {
        return true;
    }
    constexpr const char* kCandidates[] = {"libvulkan.so.1", "libvulkan.so"};
    for (const char* name : kCandidates) {
        lib_ = ::dlopen(name, RTLD_NOW | RTLD_LOCAL);
        if (lib_ != nullptr) {
            break;
        }
    }
    if (!lib_) {
        const char* dl_err = ::dlerror();
        err = std::string("Failed to load libvulkan.so.1: ") + (dl_err ? dl_err : "not found");
        return false;
    }

    get_instance_proc_addr_ =
        reinterpret_cast<PFN_vkGetInstanceProcAddr>(::dlsym(lib_, "vkGetInstanceProcAddr"));
    if (!get_instance_proc_addr_) {
        err = "libvulkan.so.1 does not export vkGetInstanceProcAddr";
        unload();
        return false;
    }

    create_instance_ = reinterpret_cast<PFN_vkCreateInstance>(
        get_instance_proc_addr_(VK_NULL_HANDLE, "vkCreateInstance"));
    if (!create_instance_) {
        err = "Failed to resolve vkCreateInstance from Vulkan loader";
        unload();
        return false;
    }
    return true;
}

void VkLoader::unload() noexcept {
    if (lib_ != nullptr) {
        ::dlclose(lib_);
        lib_ = nullptr;
    }
    get_instance_proc_addr_ = nullptr;
    create_instance_ = nullptr;
}

bool VkLoader::load_instance_dispatch(VkInstance instance, VkInstanceDispatch& out, std::string& err) const {
    if (!get_instance_proc_addr_ || instance == VK_NULL_HANDLE) {
        err = "Vulkan loader not initialized";
        return false;
    }
    out = {};
    return load_inst_fn(get_instance_proc_addr_, instance, "vkDestroyInstance", out.DestroyInstance, err) &&
           load_inst_fn(get_instance_proc_addr_, instance, "vkEnumeratePhysicalDevices", out.EnumeratePhysicalDevices, err) &&
           load_inst_fn(get_instance_proc_addr_, instance, "vkGetPhysicalDeviceProperties", out.GetPhysicalDeviceProperties, err) &&
           load_inst_fn(get_instance_proc_addr_, instance, "vkGetPhysicalDeviceMemoryProperties", out.GetPhysicalDeviceMemoryProperties, err) &&
           load_inst_fn(get_instance_proc_addr_, instance, "vkGetPhysicalDeviceQueueFamilyProperties", out.GetPhysicalDeviceQueueFamilyProperties, err) &&
           load_inst_fn(get_instance_proc_addr_, instance, "vkCreateDevice", out.CreateDevice, err) &&
           load_inst_fn(get_instance_proc_addr_, instance, "vkGetDeviceProcAddr", out.GetDeviceProcAddr, err);
}

bool VkLoader::load_device_dispatch(const VkInstanceDispatch& idisp, VkDevice device,
                                    VkDeviceDispatch& out, std::string& err) const {
    if (!idisp.GetDeviceProcAddr || device == VK_NULL_HANDLE) {
        err = "Invalid Vulkan device for dispatch loading";
        return false;
    }
    out = {};
    auto gp = idisp.GetDeviceProcAddr;
    return load_dev_fn(gp, device, "vkDestroyDevice", out.DestroyDevice, err) &&
           load_dev_fn(gp, device, "vkGetDeviceQueue", out.GetDeviceQueue, err) &&
           load_dev_fn(gp, device, "vkDeviceWaitIdle", out.DeviceWaitIdle, err) &&
           load_dev_fn(gp, device, "vkQueueSubmit", out.QueueSubmit, err) &&
           load_dev_fn(gp, device, "vkQueueWaitIdle", out.QueueWaitIdle, err) &&

           load_dev_fn(gp, device, "vkCreateBuffer", out.CreateBuffer, err) &&
           load_dev_fn(gp, device, "vkDestroyBuffer", out.DestroyBuffer, err) &&
           load_dev_fn(gp, device, "vkGetBufferMemoryRequirements", out.GetBufferMemoryRequirements, err) &&
           load_dev_fn(gp, device, "vkAllocateMemory", out.AllocateMemory, err) &&
           load_dev_fn(gp, device, "vkFreeMemory", out.FreeMemory, err) &&
           load_dev_fn(gp, device, "vkBindBufferMemory", out.BindBufferMemory, err) &&
           load_dev_fn(gp, device, "vkMapMemory", out.MapMemory, err) &&
           load_dev_fn(gp, device, "vkUnmapMemory", out.UnmapMemory, err) &&
           load_dev_fn(gp, device, "vkFlushMappedMemoryRanges", out.FlushMappedMemoryRanges, err) &&
           load_dev_fn(gp, device, "vkInvalidateMappedMemoryRanges", out.InvalidateMappedMemoryRanges, err) &&

           load_dev_fn(gp, device, "vkCreateShaderModule", out.CreateShaderModule, err) &&
           load_dev_fn(gp, device, "vkDestroyShaderModule", out.DestroyShaderModule, err) &&
           load_dev_fn(gp, device, "vkCreatePipelineCache", out.CreatePipelineCache, err) &&
           load_dev_fn(gp, device, "vkDestroyPipelineCache", out.DestroyPipelineCache, err) &&
           load_dev_fn(gp, device, "vkCreateDescriptorSetLayout", out.CreateDescriptorSetLayout, err) &&
           load_dev_fn(gp, device, "vkDestroyDescriptorSetLayout", out.DestroyDescriptorSetLayout, err) &&
           load_dev_fn(gp, device, "vkCreatePipelineLayout", out.CreatePipelineLayout, err) &&
           load_dev_fn(gp, device, "vkDestroyPipelineLayout", out.DestroyPipelineLayout, err) &&
           load_dev_fn(gp, device, "vkCreateComputePipelines", out.CreateComputePipelines, err) &&
           load_dev_fn(gp, device, "vkDestroyPipeline", out.DestroyPipeline, err) &&

           load_dev_fn(gp, device, "vkCreateDescriptorPool", out.CreateDescriptorPool, err) &&
           load_dev_fn(gp, device, "vkDestroyDescriptorPool", out.DestroyDescriptorPool, err) &&
           load_dev_fn(gp, device, "vkAllocateDescriptorSets", out.AllocateDescriptorSets, err) &&
           load_dev_fn(gp, device, "vkUpdateDescriptorSets", out.UpdateDescriptorSets, err) &&

           load_dev_fn(gp, device, "vkCreateCommandPool", out.CreateCommandPool, err) &&
           load_dev_fn(gp, device, "vkDestroyCommandPool", out.DestroyCommandPool, err) &&
           load_dev_fn(gp, device, "vkAllocateCommandBuffers", out.AllocateCommandBuffers, err) &&
           load_dev_fn(gp, device, "vkResetCommandBuffer", out.ResetCommandBuffer, err) &&
           load_dev_fn(gp, device, "vkBeginCommandBuffer", out.BeginCommandBuffer, err) &&
           load_dev_fn(gp, device, "vkEndCommandBuffer", out.EndCommandBuffer, err) &&

           load_dev_fn(gp, device, "vkCmdBindPipeline", out.CmdBindPipeline, err) &&
           load_dev_fn(gp, device, "vkCmdBindDescriptorSets", out.CmdBindDescriptorSets, err) &&
           load_dev_fn(gp, device, "vkCmdPushConstants", out.CmdPushConstants, err) &&
           load_dev_fn(gp, device, "vkCmdDispatch", out.CmdDispatch, err) &&
           load_dev_fn(gp, device, "vkCmdCopyBuffer", out.CmdCopyBuffer, err) &&
           load_dev_fn(gp, device, "vkCmdFillBuffer", out.CmdFillBuffer, err) &&
           load_dev_fn(gp, device, "vkCmdPipelineBarrier", out.CmdPipelineBarrier, err) &&

           load_dev_fn(gp, device, "vkCreateFence", out.CreateFence, err) &&
           load_dev_fn(gp, device, "vkDestroyFence", out.DestroyFence, err) &&
           load_dev_fn(gp, device, "vkResetFences", out.ResetFences, err) &&
           load_dev_fn(gp, device, "vkWaitForFences", out.WaitForFences, err);
}

const char* vk_result_name(VkResult r) noexcept {
    switch (r) {
        case VK_SUCCESS: return "VK_SUCCESS";
        case VK_NOT_READY: return "VK_NOT_READY";
        case VK_TIMEOUT: return "VK_TIMEOUT";
        case VK_INCOMPLETE: return "VK_INCOMPLETE";
        case VK_ERROR_OUT_OF_HOST_MEMORY: return "VK_ERROR_OUT_OF_HOST_MEMORY";
        case VK_ERROR_OUT_OF_DEVICE_MEMORY: return "VK_ERROR_OUT_OF_DEVICE_MEMORY";
        case VK_ERROR_INITIALIZATION_FAILED: return "VK_ERROR_INITIALIZATION_FAILED";
        case VK_ERROR_DEVICE_LOST: return "VK_ERROR_DEVICE_LOST";
        case VK_ERROR_MEMORY_MAP_FAILED: return "VK_ERROR_MEMORY_MAP_FAILED";
        case VK_ERROR_LAYER_NOT_PRESENT: return "VK_ERROR_LAYER_NOT_PRESENT";
        case VK_ERROR_EXTENSION_NOT_PRESENT: return "VK_ERROR_EXTENSION_NOT_PRESENT";
        case VK_ERROR_FEATURE_NOT_PRESENT: return "VK_ERROR_FEATURE_NOT_PRESENT";
        case VK_ERROR_INCOMPATIBLE_DRIVER: return "VK_ERROR_INCOMPATIBLE_DRIVER";
        case VK_ERROR_TOO_MANY_OBJECTS: return "VK_ERROR_TOO_MANY_OBJECTS";
        case VK_ERROR_FORMAT_NOT_SUPPORTED: return "VK_ERROR_FORMAT_NOT_SUPPORTED";
        case VK_ERROR_FRAGMENTED_POOL: return "VK_ERROR_FRAGMENTED_POOL";
        default: return "VK_ERROR_UNKNOWN";
    }
}

} // namespace camfx
