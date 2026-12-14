#include "Instance.hpp"
#include "Device.hpp"

#include <cstdio>
#include <algorithm>
#include <utility>
#include <vector>
#include "utils/Logging.h"

using namespace wallpaper::vulkan;

// VULKAN_HPP_DEFAULT_DISPATCH_LOADER_DYNAMIC_STORAGE

constexpr std::array<InstanceLayer, 0> base_inst_layers {};

constexpr std::array base_inst_exts {
    Extension { false, VK_EXT_DEBUG_UTILS_EXTENSION_NAME },
#ifdef VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME
    Extension { false, VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME },
#endif
};

namespace
{

VkBool32 DebugUtilsMessengerCallback(VkDebugUtilsMessageSeverityFlagBitsEXT      messageSeverity,
                                     VkDebugUtilsMessageTypeFlagsEXT             messageType,
                                     const VkDebugUtilsMessengerCallbackDataEXT* pCallbackData,
                                     void*                                       pUserData) {
    VkBool32 result = VK_FALSE;
    if (messageSeverity >= VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT) {
        result |= VK_TRUE;

        std::printf("validation layer: %s\n", pCallbackData->pMessage);
    }
    return result;
}

vvk::DebugUtilsMessenger SetupDebugCallback(vvk::Instance& instance) {
    return instance.CreateDebugUtilsMessenger(VkDebugUtilsMessengerCreateInfoEXT {
        .sType           = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT,
        .pNext           = nullptr,
        .flags           = 0,
        .messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT |
                           VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT |
                           VK_DEBUG_UTILS_MESSAGE_SEVERITY_INFO_BIT_EXT |
                           VK_DEBUG_UTILS_MESSAGE_SEVERITY_VERBOSE_BIT_EXT,
        .messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT |
                       VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT |
                       VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT,
        .pfnUserCallback = DebugUtilsMessengerCallback,
        .pUserData       = nullptr,
    });
}

VkResult CreatInstance(vvk::Instance* inst, std::span<const std::string_view> exts,
                       std::span<const std::string_view> layers, vvk::InstanceDispatch& dld) {
    VkApplicationInfo app_info {
        .sType              = VK_STRUCTURE_TYPE_APPLICATION_INFO,
        .pNext              = nullptr,
        .pApplicationName   = WP_APPLICATION_NAME,
        .applicationVersion = WP_VULKAN_VERSION,
        .pEngineName        = "vulkan",
        .apiVersion         = WP_VULKAN_VERSION,
    };

    std::vector<const char*> extension_names_c;
    std::transform(exts.begin(), exts.end(), std::back_inserter(extension_names_c), [](auto& ext) {
        return ext.data();
    });

    std::vector<const char*> layer_names_c;
    std::transform(
        layers.begin(), layers.end(), std::back_inserter(layer_names_c), [](auto& layer) {
            return layer.data();
        });

    return vvk::Instance::Create(*inst, app_info, layer_names_c, extension_names_c, dld);
}
void EnumateExts(wallpaper::Set<std::string>& set, const vvk::InstanceDispatch& dld) {
    if (auto rv = vvk::EnumerateInstanceExtensionProperties(dld); rv.has_value()) {
        for (const auto& ext : *rv) {
            set.insert(ext.extensionName);
        }
    }
}
void EnumateLayers(wallpaper::Set<std::string>& set, const vvk::InstanceDispatch& dld) {
    if (auto rv = vvk::EnumerateInstanceLayerProperties(dld); rv.has_value()) {
        for (const auto& ext : *rv) {
            set.insert(ext.layerName);
        }
    }
}
} // namespace

bool Instance::ChoosePhysicalDevice(const CheckGpuOp&             checkgpu,
                                    std::span<const std::uint8_t> uuid,
                                    PhysicalDevicePreference      preference) {
    auto deviceList = m_vinst.EnumeratePhysicalDevices();

    VkInstanceCreateInfo crea;
    auto                 logGpu = [](const VkPhysicalDeviceProperties& props) {
        LOG_INFO("vulkan device: %s", props.deviceName);
    };

    vvk::PhysicalDevice        final_gpu;
    VkPhysicalDeviceProperties final_props;

    auto preferenceMatches = [](VkPhysicalDeviceType type, PhysicalDevicePreference preference) {
        switch (preference) {
        case PhysicalDevicePreference::PreferIntegrated:
            return type == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU;
        case PhysicalDevicePreference::PreferDiscrete:
            return type == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU;
        case PhysicalDevicePreference::Default:
            return true;
        }
        return true;
    };

    std::vector<std::pair<vvk::PhysicalDevice, VkPhysicalDeviceProperties>> candidates;
    for (const auto& d : deviceList) {
        VkPhysicalDeviceIDProperties device_id_props {
            .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES, .pNext = NULL
        };
        VkPhysicalDeviceProperties2 props2 { .sType =
                                                 VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2,
                                             .pNext = &device_id_props };
        d.GetProperties2KHR(props2);
        auto& props = props2.properties;
        if (uuid.size() > 0) {
            decltype(uuid) device_uuid { device_id_props.deviceUUID };
            if (std::equal(uuid.begin(), uuid.end(), device_uuid.begin(), device_uuid.end())) {
                /*
                for(const auto& p:device_uuid) {
                    printf("%02x ", p);
                }
                */
                final_props = props;
                final_gpu   = d;
                break;
            }
        } else {
            if (checkgpu(d)) {
                candidates.emplace_back(d, props);
            }
        }
    }
    if (! final_gpu && ! candidates.empty()) {
        auto preferred =
            std::find_if(candidates.begin(), candidates.end(), [&](const auto& candidate) {
                return preferenceMatches(candidate.second.deviceType, preference);
            });
        if (preferred == candidates.end()) preferred = candidates.begin();
        final_gpu   = preferred->first;
        final_props = preferred->second;
    }
    if (final_gpu) {
        logGpu(final_props);
        m_gpu = final_gpu;
        return true;
    } else {
        LOG_ERROR("failed to find GPU with vulkan support");
        return false;
    }
}

const vvk::Instance&       Instance::inst() const { return m_vinst; };
const vvk::PhysicalDevice& Instance::gpu() const { return m_gpu; }
const vvk::SurfaceKHR&     Instance::surface() const { return m_surface; }

bool Instance::offscreen() const { return ! m_surface; }

void Instance::setSurface(VkSurfaceKHR sf) {
    m_surface = vvk::SurfaceKHR(sf, *m_vinst, m_vinst.Dispatch());
}

bool Instance::supportExt(std::string_view name) const { return exists(m_extensions, name); }
bool Instance::supportLayer(std::string_view name) const { return exists(m_layers, name); }

void Instance::Destroy() {}

void Instance::Abandon() {
    m_surface.abandon();
    m_debug_utils.abandon();
    m_vinst.abandon();
}

bool Instance::Create(Instance& inst, std::span<const Extension> instExts,
                      std::span<const InstanceLayer> instLayers) {
    if (vvk::LoadLibrary(inst.m_vklib, inst.m_dld) != VK_SUCCESS || ! vvk::Load(inst.m_dld)) {
        LOG_ERROR("failed to load Vulkan loader library");
        return false;
    }

    EnumateExts(inst.m_extensions, inst.m_dld);
    Set<std::string> exts, layers;
    std::array       test_exts_array { std::span<const Extension>(base_inst_exts), instExts };
    for (auto& test_exts : test_exts_array) {
        for (auto& ext : test_exts) {
            bool ok = inst.supportExt(ext.name);
            if (ok) exts.insert(std::string(ext.name));
            if (ext.required && ! ok) {
                LOG_ERROR("required vulkan instance extension \"%s\" is not supported",
                          ext.name.data());
                return false;
            }
        }
    }

    EnumateLayers(inst.m_layers, inst.m_dld);
    std::array test_layers_array { std::span<const InstanceLayer>(base_inst_layers), instLayers };
    for (auto& test_layers : test_layers_array) {
        for (auto& layer : test_layers) {
            bool ok = inst.supportLayer(layer.name);
            if (ok) layers.insert(std::string(layer.name));
            if (layer.required && ! ok) {
                LOG_ERROR("required vulkan instance layer \"%s\" is not supported",
                          layer.name.data());
                return false;
            }
        }
    }

    std::vector<std::string_view> exts_vec { exts.begin(), exts.end() },
        layers_vec { layers.begin(), layers.end() };

    VVK_CHECK_BOOL_RE(CreatInstance(&inst.m_vinst, exts_vec, layers_vec, inst.m_dld));
    vvk::Load(*inst.m_vinst, inst.m_dld);

    if (inst.supportExt(VK_EXT_DEBUG_UTILS_EXTENSION_NAME)) {
        inst.m_debug_utils = SetupDebugCallback(inst.m_vinst);
    }

    // VK_CHECK_RESULT_ACT(return false, CreatInstance(&inst.m_inst, exts_vec, layers_vec));
    // VK_CHECK_RESULT_ACT(return false, setupDebugCallback(&inst.m_inst, inst.m_debug_utils));
    /*
    if(!ChoosePhysicalDevice(inst.m_inst, inst.m_gpu, checkgpu, uuid)) {
        if(uuid.size() > 0) {
            // to do
        }
        return false;
    }
    */
    return true;
}
