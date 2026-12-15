#pragma once
#include "VulkanPass.hpp"
#include <string>
#include <unordered_map>

#include "vulkan/Device.hpp"
#include "vulkan/StagingBuffer.hpp"
#include "vulkan/GraphicsPipeline.hpp"
#include "vulkanrender/FinalOutputMsaa.hpp"

#include "scene/Scene.h"
#include "SpecTexs.hpp"

namespace wallpaper
{
namespace vulkan
{

class FinPass : public VulkanPass {
public:
    struct Desc {
        // in
        const std::string_view result { SpecTex_Default };
        VkFormat               present_format;
        VkImageLayout          present_layout;
        uint32_t               present_queue_index;
        VkSampleCountFlagBits sample_count { VK_SAMPLE_COUNT_1_BIT };

        // prepared
        ImageParameters vk_result;
        ImageParameters vk_present;
        VkImageLayout   render_layout;
        VkClearValue    clear_value;

        StagingBufferRef   vertex_buf;
        vvk::Framebuffer   fb;
        PipelineParameters pipeline;
    };

    FinPass(const Desc&);
    virtual ~FinPass();

    void setPresent(ImageParameters);
    void setPresentLayout(VkImageLayout);
    void setPresentFormat(VkFormat);
    void setPresentQueueIndex(uint32_t);

    void prepare(Scene&, const Device&, RenderingResources&) override;
    void refreshResources(Scene&, const Device&, RenderingResources&) override;
    void execute(const Device&, RenderingResources&) override;
    void destory(const Device&, RenderingResources&) override;
    bool referencesRenderTarget(std::string_view) const override;

private:
    Desc                                        m_desc;
    VkSampleCountFlagBits                       m_sample_count { VK_SAMPLE_COUNT_1_BIT };
    VmaImageParameters                          m_msaa_color;
    VkExtent3D                                  m_fb_cache_extent {};
    std::unordered_map<VkImageView, vvk::Framebuffer> m_fb_cache;
};

} // namespace vulkan
} // namespace wallpaper
