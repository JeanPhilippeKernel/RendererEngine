#include <ZEngine/Hardwares/VulkanGpuSelection.h>
#include <ZEngine/Windows/GLFWRuntime.h>
#ifndef GLFW_INCLUDE_NONE
#define GLFW_INCLUDE_NONE
#endif

#include <GLFW/glfw3.h>
#include <nlohmann/json.hpp>
#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>

namespace ZEngine::Hardwares
{
    namespace
    {
        int DeviceRank(VkPhysicalDeviceType type)
        {
            switch (type)
            {
                case VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU:
                    return 0;
                case VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU:
                    return 1;
                case VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU:
                    return 2;
                case VK_PHYSICAL_DEVICE_TYPE_OTHER:
                    return 3;
                case VK_PHYSICAL_DEVICE_TYPE_CPU:
                    return 4;
                default:
                    return 5;
            }
        }

        std::string DeviceId(const VkPhysicalDeviceVulkan11Properties& properties)
        {
            if (std::ranges::all_of(properties.deviceUUID, [](uint8_t byte) { return byte == 0; }))
            {
                return {};
            }
            constexpr char hex[] = "0123456789abcdef";
            std::string    id;
            id.reserve(2 * VK_UUID_SIZE);
            for (uint8_t byte : properties.deviceUUID)
            {
                id.push_back(hex[byte >> 4]);
                id.push_back(hex[byte & 0xf]);
            }
            return id;
        }

        const char* GetRejection(VkPhysicalDevice device, VkSurfaceKHR surface, const VkPhysicalDeviceProperties& properties, VkDriverId driver)
        {
            if (driver == VK_DRIVER_ID_INTEL_PROPRIETARY_WINDOWS)
            {
                return "Intel proprietary Windows Vulkan driver is unsupported";
            }
            if (properties.apiVersion < VK_API_VERSION_1_3)
            {
                return "Vulkan 1.3 is required";
            }

            VkPhysicalDeviceVulkan13Features v13 = {};
            v13.sType                            = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES;
            VkPhysicalDeviceVulkan12Features v12 = {};
            v12.sType                            = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;
            v12.pNext                            = &v13;
            VkPhysicalDeviceVulkan11Features v11 = {};
            v11.sType                            = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES;
            v11.pNext                            = &v12;
            VkPhysicalDeviceFeatures2 features   = {};
            features.sType                       = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
            features.pNext                       = &v11;
            vkGetPhysicalDeviceFeatures2(device, &features);
            if (!v11.shaderDrawParameters || !v12.timelineSemaphore || !v13.synchronization2)
            {
                return "Shader draw parameters, timeline semaphores and Synchronization2 are required";
            }

            uint32_t extension_count = 0;
            if (vkEnumerateDeviceExtensionProperties(device, nullptr, &extension_count, nullptr) != VK_SUCCESS)
            {
                return "Could not enumerate Vulkan device extensions";
            }
            std::vector<VkExtensionProperties> extensions(extension_count);
            if (vkEnumerateDeviceExtensionProperties(device, nullptr, &extension_count, extensions.data()) != VK_SUCCESS)
            {
                return "Could not read Vulkan device extensions";
            }
            const auto has_extension = [&](std::string_view name) { return std::ranges::any_of(extensions, [name](const auto& extension) { return name == extension.extensionName; }); };
            if (!has_extension(VK_KHR_SWAPCHAIN_EXTENSION_NAME))
            {
                return "VK_KHR_swapchain is required";
            }
#ifdef __APPLE__
            if (!has_extension("VK_KHR_portability_subset"))
            {
                return "VK_KHR_portability_subset is required";
            }
#endif
            uint32_t queue_count = 0;
            vkGetPhysicalDeviceQueueFamilyProperties(device, &queue_count, nullptr);
            std::vector<VkQueueFamilyProperties> queues(queue_count);
            vkGetPhysicalDeviceQueueFamilyProperties(device, &queue_count, queues.data());
            for (uint32_t i = 0; i < queue_count; ++i)
            {
                VkBool32 present = VK_FALSE;
                if ((queues[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) && vkGetPhysicalDeviceSurfaceSupportKHR(device, i, surface, &present) == VK_SUCCESS && present)
                {
                    uint32_t formats = 0;
                    uint32_t modes   = 0;
                    if (vkGetPhysicalDeviceSurfaceFormatsKHR(device, surface, &formats, nullptr) == VK_SUCCESS && formats && vkGetPhysicalDeviceSurfacePresentModesKHR(device, surface, &modes, nullptr) == VK_SUCCESS && modes)
                    {
                        return nullptr;
                    }
                    return "No swapchain formats or presentation modes are available";
                }
            }
            return "No graphics queue can present to the active window surface";
        }

        struct ProbeContext
        {
            Windows::GLFWRuntime Runtime  = {};
            GLFWwindow*          Window   = nullptr;
            VkInstance           Instance = VK_NULL_HANDLE;
            VkSurfaceKHR         Surface  = VK_NULL_HANDLE;

            ~ProbeContext()
            {
                if (Surface)
                {
                    vkDestroySurfaceKHR(Instance, Surface, nullptr);
                }
                if (Instance)
                {
                    vkDestroyInstance(Instance, nullptr);
                }
                if (Window)
                {
                    glfwDestroyWindow(Window);
                }
            }
        };
    } // namespace

    bool EnumerateVulkanGpus(VkInstance instance, VkSurfaceKHR surface, std::vector<VulkanGpuCandidate>& candidates)
    {
        candidates.clear();
        uint32_t count = 0;
        if (vkEnumeratePhysicalDevices(instance, &count, nullptr) != VK_SUCCESS)
        {
            return false;
        }
        if (count == 0)
        {
            return true;
        }
        std::vector<VkPhysicalDevice> devices(count);
        if (vkEnumeratePhysicalDevices(instance, &count, devices.data()) != VK_SUCCESS)
        {
            return false;
        }
        candidates.reserve(count);
        for (uint32_t i = 0; i < count; ++i)
        {
            const auto                 device = devices[i];
            VkPhysicalDeviceProperties basic  = {};
            vkGetPhysicalDeviceProperties(device, &basic);

            VkPhysicalDeviceDriverProperties driver = {};
            driver.sType                            = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES;
            VkPhysicalDeviceVulkan11Properties ids  = {};
            ids.sType                               = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_PROPERTIES;
            if (basic.apiVersion >= VK_API_VERSION_1_2)
            {
                ids.pNext                              = &driver;
                VkPhysicalDeviceProperties2 properties = {};
                properties.sType                       = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
                properties.pNext                       = &ids;
                vkGetPhysicalDeviceProperties2(device, &properties);
            }

            candidates.push_back({device, basic.deviceType, DeviceId(ids), basic.deviceName, GetRejection(device, surface, basic, driver.driverID)});
        }
        std::stable_sort(candidates.begin(), candidates.end(), [](const auto& a, const auto& b) { return DeviceRank(a.Type) < DeviceRank(b.Type); });
        return true;
    }

    bool HasUniqueVulkanGpuId(std::span<const VulkanGpuCandidate> candidates, std::string_view id)
    {
        return !id.empty() && std::ranges::count_if(candidates, [id](const auto& candidate) { return candidate.Id == id; }) == 1;
    }

    const VulkanGpuCandidate* SelectVulkanGpu(std::span<const VulkanGpuCandidate> candidates, std::string_view preferred)
    {
        if (!preferred.empty() && !HasUniqueVulkanGpuId(candidates, preferred))
        {
            return nullptr;
        }
        const VulkanGpuCandidate* best = nullptr;
        for (const auto& candidate : candidates)
        {
            if (!candidate.Rejection && (preferred.empty() || candidate.Id == preferred) && (!best || DeviceRank(candidate.Type) < DeviceRank(best->Type)))
            {
                best = &candidate;
            }
        }
        return best;
    }

    int WriteVulkanGpuReport(std::string_view output_path)
    {
        ProbeContext probe;
        if (!probe.Runtime.Acquire())
        {
            std::fprintf(stderr, "Could not initialize the window system for GPU detection.\n");
            return 1;
        }
        uint32_t     extension_count = 0;
        const char** extensions      = glfwGetRequiredInstanceExtensions(&extension_count);
        if (!extensions)
        {
            std::fprintf(stderr, "Vulkan presentation is unavailable.\n");
            return 1;
        }
        std::vector<const char*> required(extensions, extensions + extension_count);
        VkApplicationInfo        app = {};
        app.sType                    = VK_STRUCTURE_TYPE_APPLICATION_INFO;
        app.pApplicationName         = "Obelisk GPU detection";
        app.apiVersion               = VK_API_VERSION_1_3;
        VkInstanceCreateInfo info    = {};
        info.sType                   = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
        info.pApplicationInfo        = &app;
#ifdef __APPLE__
        required.push_back(VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME);
        info.flags = VK_INSTANCE_CREATE_ENUMERATE_PORTABILITY_BIT_KHR;
#endif
        info.enabledExtensionCount   = static_cast<uint32_t>(required.size());
        info.ppEnabledExtensionNames = required.data();
        if (vkCreateInstance(&info, nullptr, &probe.Instance) != VK_SUCCESS)
        {
            std::fprintf(stderr, "Could not create Vulkan 1.3 instance for GPU detection.\n");
            return 1;
        }

        glfwWindowHint(GLFW_CLIENT_API, GLFW_NO_API);
        glfwWindowHint(GLFW_VISIBLE, GLFW_FALSE);
        probe.Window = glfwCreateWindow(64, 64, "GPU detection", nullptr, nullptr);
        if (!probe.Window || glfwCreateWindowSurface(probe.Instance, probe.Window, nullptr, &probe.Surface) != VK_SUCCESS)
        {
            std::fprintf(stderr, "Could not create a presentation surface for GPU detection.\n");
            return 1;
        }
        std::vector<VulkanGpuCandidate> candidates;
        if (!EnumerateVulkanGpus(probe.Instance, probe.Surface, candidates))
        {
            std::fprintf(stderr, "Could not enumerate Vulkan GPUs.\n");
            return 1;
        }

        const auto* recommended = SelectVulkanGpu(candidates);
        auto        adapters    = nlohmann::json::array();
        if (recommended)
        {
            const auto preferred = candidates.begin() + (recommended - candidates.data());
            std::rotate(candidates.begin(), preferred, preferred + 1);
        }
        for (const auto& candidate : candidates)
        {
            const bool selectable = !candidate.Rejection && HasUniqueVulkanGpuId(candidates, candidate.Id);
            adapters.push_back({{"id", candidate.Id}, {"name", candidate.Name}, {"recommended", recommended && &candidate == &candidates.front()}, {"selectable", selectable},
                                {"isSoftware", candidate.Type == VK_PHYSICAL_DEVICE_TYPE_CPU},
                                {"reason", candidate.Rejection ? candidate.Rejection : selectable ? "" : "No unique GPU identifier; automatic selection only"}});
        }
        const nlohmann::json report = {
            { "version",                   1},
            {"adapters", std::move(adapters)}
        };
        std::ofstream output{std::filesystem::path(std::u8string(output_path.begin(), output_path.end()))};
        output << report.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace) << '\n';
        output.close();
        if (!output)
        {
            std::fprintf(stderr, "Could not write the GPU report.\n");
            return 1;
        }
        return 0;
    }
} // namespace ZEngine::Hardwares
