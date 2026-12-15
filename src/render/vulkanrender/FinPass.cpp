#include "FinPass.hpp"
#include "vulkan/Shader.hpp"
#include "Resource.hpp"
#include "PassCommon.hpp"

using namespace wallpaper::vulkan;

// Precompiled SPIR-V (Vulkan 1.0) for the built-in fullscreen present pass so warm startups
// never need to load dxcompiler.dll just to compile a pass-through quad shader.
static constexpr unsigned int k_fin_vert_spv[254] = {
    0x07230203u, 0x00010000u, 0x0008000bu, 0x00000021u, 0x00000000u, 0x00020011u, 0x00000001u, 0x0006000bu,
    0x00000001u, 0x4c534c47u, 0x6474732eu, 0x3035342eu, 0x00000000u, 0x0003000eu, 0x00000000u, 0x00000001u,
    0x0009000fu, 0x00000000u, 0x00000004u, 0x6e69616du, 0x00000000u, 0x00000009u, 0x0000000bu, 0x00000013u,
    0x00000018u, 0x00030003u, 0x00000002u, 0x000001c2u, 0x00040005u, 0x00000004u, 0x6e69616du, 0x00000000u,
    0x00050005u, 0x00000009u, 0x65545f76u, 0x6f6f6378u, 0x00006472u, 0x00050005u, 0x0000000bu, 0x545f6e69u,
    0x6f637865u, 0x0064726fu, 0x00060005u, 0x00000011u, 0x505f6c67u, 0x65567265u, 0x78657472u, 0x00000000u,
    0x00060006u, 0x00000011u, 0x00000000u, 0x505f6c67u, 0x7469736fu, 0x006e6f69u, 0x00070006u, 0x00000011u,
    0x00000001u, 0x505f6c67u, 0x746e696fu, 0x657a6953u, 0x00000000u, 0x00070006u, 0x00000011u, 0x00000002u,
    0x435f6c67u, 0x4470696cu, 0x61747369u, 0x0065636eu, 0x00070006u, 0x00000011u, 0x00000003u, 0x435f6c67u,
    0x446c6c75u, 0x61747369u, 0x0065636eu, 0x00030005u, 0x00000013u, 0x00000000u, 0x00050005u, 0x00000018u,
    0x505f6e69u, 0x7469736fu, 0x006e6f69u, 0x00040047u, 0x00000009u, 0x0000001eu, 0x00000000u, 0x00040047u,
    0x0000000bu, 0x0000001eu, 0x00000001u, 0x00030047u, 0x00000011u, 0x00000002u, 0x00050048u, 0x00000011u,
    0x00000000u, 0x0000000bu, 0x00000000u, 0x00050048u, 0x00000011u, 0x00000001u, 0x0000000bu, 0x00000001u,
    0x00050048u, 0x00000011u, 0x00000002u, 0x0000000bu, 0x00000003u, 0x00050048u, 0x00000011u, 0x00000003u,
    0x0000000bu, 0x00000004u, 0x00040047u, 0x00000018u, 0x0000001eu, 0x00000000u, 0x00020013u, 0x00000002u,
    0x00030021u, 0x00000003u, 0x00000002u, 0x00030016u, 0x00000006u, 0x00000020u, 0x00040017u, 0x00000007u,
    0x00000006u, 0x00000002u, 0x00040020u, 0x00000008u, 0x00000003u, 0x00000007u, 0x0004003bu, 0x00000008u,
    0x00000009u, 0x00000003u, 0x00040020u, 0x0000000au, 0x00000001u, 0x00000007u, 0x0004003bu, 0x0000000au,
    0x0000000bu, 0x00000001u, 0x00040017u, 0x0000000du, 0x00000006u, 0x00000004u, 0x00040015u, 0x0000000eu,
    0x00000020u, 0x00000000u, 0x0004002bu, 0x0000000eu, 0x0000000fu, 0x00000001u, 0x0004001cu, 0x00000010u,
    0x00000006u, 0x0000000fu, 0x0006001eu, 0x00000011u, 0x0000000du, 0x00000006u, 0x00000010u, 0x00000010u,
    0x00040020u, 0x00000012u, 0x00000003u, 0x00000011u, 0x0004003bu, 0x00000012u, 0x00000013u, 0x00000003u,
    0x00040015u, 0x00000014u, 0x00000020u, 0x00000001u, 0x0004002bu, 0x00000014u, 0x00000015u, 0x00000000u,
    0x00040017u, 0x00000016u, 0x00000006u, 0x00000003u, 0x00040020u, 0x00000017u, 0x00000001u, 0x00000016u,
    0x0004003bu, 0x00000017u, 0x00000018u, 0x00000001u, 0x0004002bu, 0x00000006u, 0x0000001au, 0x3f800000u,
    0x00040020u, 0x0000001fu, 0x00000003u, 0x0000000du, 0x00050036u, 0x00000002u, 0x00000004u, 0x00000000u,
    0x00000003u, 0x000200f8u, 0x00000005u, 0x0004003du, 0x00000007u, 0x0000000cu, 0x0000000bu, 0x0003003eu,
    0x00000009u, 0x0000000cu, 0x0004003du, 0x00000016u, 0x00000019u, 0x00000018u, 0x00050051u, 0x00000006u,
    0x0000001bu, 0x00000019u, 0x00000000u, 0x00050051u, 0x00000006u, 0x0000001cu, 0x00000019u, 0x00000001u,
    0x00050051u, 0x00000006u, 0x0000001du, 0x00000019u, 0x00000002u, 0x00070050u, 0x0000000du, 0x0000001eu,
    0x0000001bu, 0x0000001cu, 0x0000001du, 0x0000001au, 0x00050041u, 0x0000001fu, 0x00000020u, 0x00000013u,
    0x00000015u, 0x0003003eu, 0x00000020u, 0x0000001eu, 0x000100fdu, 0x00010038u,
};

static constexpr unsigned int k_fin_frag_spv[141] = {
    0x07230203u, 0x00010000u, 0x0008000bu, 0x00000014u, 0x00000000u, 0x00020011u, 0x00000001u, 0x0006000bu,
    0x00000001u, 0x4c534c47u, 0x6474732eu, 0x3035342eu, 0x00000000u, 0x0003000eu, 0x00000000u, 0x00000001u,
    0x0007000fu, 0x00000004u, 0x00000004u, 0x6e69616du, 0x00000000u, 0x00000009u, 0x00000011u, 0x00030010u,
    0x00000004u, 0x00000007u, 0x00030003u, 0x00000002u, 0x000001c2u, 0x00040005u, 0x00000004u, 0x6e69616du,
    0x00000000u, 0x00050005u, 0x00000009u, 0x5f74756fu, 0x6f6c6f43u, 0x00000072u, 0x00050005u, 0x0000000du,
    0x65545f75u, 0x72757478u, 0x00000065u, 0x00050005u, 0x00000011u, 0x65545f76u, 0x6f6f6378u, 0x00006472u,
    0x00040047u, 0x00000009u, 0x0000001eu, 0x00000000u, 0x00040047u, 0x0000000du, 0x00000021u, 0x00000001u,
    0x00040047u, 0x0000000du, 0x00000022u, 0x00000000u, 0x00040047u, 0x00000011u, 0x0000001eu, 0x00000000u,
    0x00020013u, 0x00000002u, 0x00030021u, 0x00000003u, 0x00000002u, 0x00030016u, 0x00000006u, 0x00000020u,
    0x00040017u, 0x00000007u, 0x00000006u, 0x00000004u, 0x00040020u, 0x00000008u, 0x00000003u, 0x00000007u,
    0x0004003bu, 0x00000008u, 0x00000009u, 0x00000003u, 0x00090019u, 0x0000000au, 0x00000006u, 0x00000001u,
    0x00000000u, 0x00000000u, 0x00000000u, 0x00000001u, 0x00000000u, 0x0003001bu, 0x0000000bu, 0x0000000au,
    0x00040020u, 0x0000000cu, 0x00000000u, 0x0000000bu, 0x0004003bu, 0x0000000cu, 0x0000000du, 0x00000000u,
    0x00040017u, 0x0000000fu, 0x00000006u, 0x00000002u, 0x00040020u, 0x00000010u, 0x00000001u, 0x0000000fu,
    0x0004003bu, 0x00000010u, 0x00000011u, 0x00000001u, 0x00050036u, 0x00000002u, 0x00000004u, 0x00000000u,
    0x00000003u, 0x000200f8u, 0x00000005u, 0x0004003du, 0x0000000bu, 0x0000000eu, 0x0000000du, 0x0004003du,
    0x0000000fu, 0x00000012u, 0x00000011u, 0x00050057u, 0x00000007u, 0x00000013u, 0x0000000eu, 0x00000012u,
    0x0003003eu, 0x00000009u, 0x00000013u, 0x000100fdu, 0x00010038u,
};

struct VertexInput {
    std::array<float, 3> pos;
    std::array<float, 2> color;
};

constexpr std::array vertex_input = {
    VertexInput { { -1.0f, -1.0f, 0.0f }, { 0.0f, 1.0f } },
    VertexInput { { -1.0f, 1.0f, 0.0f }, { 0.0f, 0.0f } },
    VertexInput { { 1.0f, -1.0f, 0.0f }, { 1.0f, 1.0f } },
    VertexInput { { 1.0f, 1.0f, 0.0f }, { 1.0f, 0.0f } },
};

FinPass::FinPass(const Desc& desc): m_sample_count(desc.sample_count) {}
FinPass::~FinPass() {}

bool FinPass::referencesRenderTarget(std::string_view render_target) const {
    // The final present pass samples only the render-graph result target. Text bridge target
    // resizes never need to rebind this pass unless the default result image itself was recreated.
    return m_desc.result == render_target;
}
namespace
{
std::optional<VmaImageParameters> CreateMultisampleColorImage(
    const Device& device,
    VkExtent3D extent,
    VkFormat format,
    VkSampleCountFlagBits sample_count) {
    VmaImageParameters image;
    VkImageCreateInfo info {
        .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
        .pNext = nullptr,
        .imageType = VK_IMAGE_TYPE_2D,
        .format = format,
        .extent = extent,
        .mipLevels = 1,
        .arrayLayers = 1,
        .samples = sample_count,
        .tiling = VK_IMAGE_TILING_OPTIMAL,
        .usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT,
        .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
        .queueFamilyIndexCount = 0,
        .pQueueFamilyIndices = nullptr,
        .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
    };
    image.extent = extent;

    VmaAllocationCreateInfo vma_info {};
    vma_info.usage = VMA_MEMORY_USAGE_GPU_ONLY;
    VVK_CHECK_ACT(return std::nullopt,
                  vvk::CreateImage(device.vma_allocator(), info, vma_info, image.handle));

    VkImageViewCreateInfo view_info {
        .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
        .pNext = nullptr,
        .image = *image.handle,
        .viewType = VK_IMAGE_VIEW_TYPE_2D,
        .format = format,
        .components = {},
        .subresourceRange =
            VkImageSubresourceRange {
                .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
                .baseMipLevel = 0,
                .levelCount = 1,
                .baseArrayLayer = 0,
                .layerCount = 1,
            },
    };
    VVK_CHECK_ACT(return std::nullopt,
                  device.handle().CreateImageView(view_info, image.view));
    return image;
}

bool EnsureMultisampleColorImage(const Device& device,
                                 VkExtent3D extent,
                                 VkFormat format,
                                 VkSampleCountFlagBits sample_count,
                                 VmaImageParameters& image) {
    if (sample_count == VK_SAMPLE_COUNT_1_BIT) return true;
    if (image.handle && image.extent.width == extent.width &&
        image.extent.height == extent.height && image.extent.depth == extent.depth) {
        return true;
    }

    auto next = CreateMultisampleColorImage(device, extent, format, sample_count);
    if (! next.has_value()) return false;
    image = std::move(*next);
    return true;
}

std::optional<vvk::RenderPass> CreateRenderPass(const vvk::Device& device,
                                                VkFormat format,
                                                VkImageLayout final_layout,
                                                VkSampleCountFlagBits sample_count) {
    const auto plan = BuildFinalOutputAttachmentPlan(sample_count);
    std::array<VkAttachmentDescription, 2> attachments {};
    attachments[0] = VkAttachmentDescription {
        .format = format,
        .samples = plan.sample_count,
        .loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
        .storeOp = plan.uses_resolve ? VK_ATTACHMENT_STORE_OP_DONT_CARE
                                     : VK_ATTACHMENT_STORE_OP_STORE,
        .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
        .stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
        .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
        .finalLayout = plan.uses_resolve ? VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL
                                         : final_layout,
    };
    if (plan.uses_resolve) {
        attachments[1] = VkAttachmentDescription {
            .format = format,
            .samples = VK_SAMPLE_COUNT_1_BIT,
            .loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
            .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
            .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
            .stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
            .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
            .finalLayout = final_layout,
        };
    }

    VkAttachmentReference color_ref {
        .attachment = plan.color_attachment,
        .layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
    };
    VkAttachmentReference resolve_ref {
        .attachment = plan.resolve_attachment,
        .layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
    };
    VkSubpassDescription subpass {
        .pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS,
        .colorAttachmentCount = 1,
        .pColorAttachments = &color_ref,
        .pResolveAttachments = plan.uses_resolve ? &resolve_ref : nullptr,
    };

    VkRenderPassCreateInfo create_info {
        .sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO,
        .pNext = nullptr,
        .attachmentCount = plan.attachment_count,
        .pAttachments = attachments.data(),
        .subpassCount = 1,
        .pSubpasses = &subpass,
    };
    vvk::RenderPass pass;
    const VkResult result = device.CreateRenderPass(create_info, pass);
    if (result == VK_SUCCESS) return pass;
    VVK_CHECK(result);
    return std::nullopt;
}
} // namespace

void FinPass::setPresent(ImageParameters img) { m_desc.vk_present = img; }
void FinPass::setPresentLayout(VkImageLayout layout) { m_desc.present_layout = layout; }
void FinPass::setPresentFormat(VkFormat format) { m_desc.present_format = format; }
void FinPass::setPresentQueueIndex(uint32_t i) { m_desc.present_queue_index = i; }

void FinPass::prepare(Scene& scene, const Device& device, RenderingResources& rr) {
    {
        auto tex_name = std::string(m_desc.result);
        if (scene.renderTargets.count(tex_name) == 0) return;
        auto& rt = scene.renderTargets.at(tex_name);
        if (auto opt = device.tex_cache().Query(tex_name, ToTexKey(rt), ! rt.allowReuse);
            opt.has_value()) {
            m_desc.vk_result = opt.value();
        }
    }
    std::vector<Uni_ShaderSpv> spvs;
    {
        auto vs         = std::make_unique<ShaderSpv>();
        vs->entry_point = "main";
        vs->stage       = wallpaper::ShaderType::VERTEX;
        vs->spirv.assign(std::begin(k_fin_vert_spv), std::end(k_fin_vert_spv));
        auto fs         = std::make_unique<ShaderSpv>();
        fs->entry_point = "main";
        fs->stage       = wallpaper::ShaderType::FRAGMENT;
        fs->spirv.assign(std::begin(k_fin_frag_spv), std::end(k_fin_frag_spv));
        spvs.push_back(std::move(vs));
        spvs.push_back(std::move(fs));
    }

    VkVertexInputBindingDescription                bind_description;
    std::vector<VkVertexInputAttributeDescription> attr_descriptions;
    {
        bind_description.stride    = (sizeof(VertexInput));
        bind_description.inputRate = VK_VERTEX_INPUT_RATE_VERTEX;
        bind_description.binding   = (0);
        VkVertexInputAttributeDescription attr_pos, attr_color;
        attr_pos.binding    = (0);
        attr_pos.location   = (0);
        attr_pos.format     = VK_FORMAT_R32G32B32_SFLOAT;
        attr_pos.offset     = offsetof(VertexInput, pos);
        attr_color.binding  = (0);
        attr_color.location = (1);
        attr_color.format   = VK_FORMAT_R32G32_SFLOAT;
        attr_color.offset   = (offsetof(VertexInput, color));

        attr_descriptions.push_back(attr_pos);
        attr_descriptions.push_back(attr_color);

        {
            auto& buf = m_desc.vertex_buf;
            if (!rr.vertex_buf->allocateSubRef(sizeof(decltype(vertex_input)), buf)) return;
            if (!rr.vertex_buf->writeToBuf(buf, { (uint8_t*)vertex_input.data(), buf.size })) return;
        }
    }
    DescriptorSetInfo descriptor_info;
    {
        descriptor_info.push_descriptor = true;
        descriptor_info.bindings.resize(1);
        auto& binding           = descriptor_info.bindings.back();
        binding.binding         = (1);
        binding.descriptorCount = (1);
        binding.descriptorType  = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        binding.stageFlags      = VK_SHADER_STAGE_FRAGMENT_BIT;
    }
    {
        auto opt = CreateRenderPass(
            device.handle(), m_desc.present_format, m_desc.present_layout, m_sample_count);
        if (! opt.has_value()) return;
        auto pass = std::move(opt.value());

        if (! EnsureMultisampleColorImage(
                device,
                VkExtent3D { device.out_extent().width, device.out_extent().height, 1 },
                m_desc.present_format,
                m_sample_count,
                m_msaa_color)) {
            return;
        }

        descriptor_info.push_descriptor = true;
        GraphicsPipeline pipeline;
        pipeline.toDefault();
        pipeline.multisample = BuildFinalOutputMultisampleState(m_sample_count);
        m_desc.pipeline.debug_name = "FinPass";
        pipeline.addDescriptorSetInfo(spanone { descriptor_info })
            .setTopology(VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP)
            .addInputBindingDescription(spanone { bind_description })
            .addInputAttributeDescription(attr_descriptions);
        for (auto& spv : spvs) pipeline.addStage(std::move(spv));

        if (! pipeline.create(device, pass, m_desc.pipeline)) return;
    }
    /*
    if(m_desc.present_layout == vk::ImageLayout::ePresentSrcKHR || m_desc.present_layout ==
    vk::ImageLayout::eSharedPresentKHR) m_desc.render_layout = m_desc.present_layout; else
    m_desc.render_layout = vk::ImageLayout::eColorAttachmentOptimal;
    */

    m_desc.render_layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;

    {
        auto& sc           = scene.clearColor;
        m_desc.clear_value = VkClearValue { { sc[0], sc[1], sc[2], 1.0f } };
    }
    setPrepared();
}

void FinPass::refreshResources(Scene& scene, const Device& device, RenderingResources&) {
    // The final composite pass keeps its fullscreen mesh and pipeline across resource-only
    // refreshes. The only scene-owned object it samples is the render-graph result texture, so we
    // can re-query that cache entry and keep the existing pipeline hot instead of recompiling it.
    auto tex_name = std::string(m_desc.result);
    if (scene.renderTargets.count(tex_name) == 0) {
        setPrepared(false);
        return;
    }
    auto& rt = scene.renderTargets.at(tex_name);
    if (auto opt = device.tex_cache().Query(tex_name, ToTexKey(rt), !rt.allowReuse);
        opt.has_value()) {
        m_desc.vk_result = opt.value();
    } else {
        setPrepared(false);
    }
}

void FinPass::execute(const Device& device, RenderingResources& rr) {
    rr.endActiveRenderPass();
    auto& cmd    = rr.command;
    auto& outext = m_desc.vk_present.extent;

    if (m_fb_cache_extent.width != outext.width || m_fb_cache_extent.height != outext.height ||
        m_fb_cache_extent.depth != outext.depth) {
        m_fb_cache.clear();
        m_fb_cache_extent = outext;
    }
    if (! EnsureMultisampleColorImage(device,
                                      outext,
                                      m_desc.present_format,
                                      m_sample_count,
                                      m_msaa_color)) {
        setPrepared(false);
        return;
    }

    VkImageSubresourceRange base_srang {
        .aspectMask     = VK_IMAGE_ASPECT_COLOR_BIT,
        .baseMipLevel   = 0,
        .levelCount     = VK_REMAINING_MIP_LEVELS,
        .baseArrayLayer = 0,
        .layerCount     = VK_REMAINING_ARRAY_LAYERS,
    };
    auto fb_it = m_fb_cache.find(m_desc.vk_present.view);
    if (fb_it == m_fb_cache.end()) {
        const auto plan = BuildFinalOutputAttachmentPlan(m_sample_count);
        std::array<VkImageView, 2> attachments {
            plan.uses_resolve ? *m_msaa_color.view : m_desc.vk_present.view,
            m_desc.vk_present.view,
        };
        VkFramebufferCreateInfo info {
            .sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO,
            .pNext = nullptr,
            .renderPass = *m_desc.pipeline.pass,
            .attachmentCount = plan.attachment_count,
            .pAttachments = attachments.data(),
            .width = m_desc.vk_present.extent.width,
            .height = m_desc.vk_present.extent.height,
            .layers = 1,
        };
        vvk::Framebuffer fb;
        if (device.handle().CreateFramebuffer(info, fb) != VK_SUCCESS) return;
        fb_it = m_fb_cache.emplace(m_desc.vk_present.view, std::move(fb)).first;
    }
    const VkFramebuffer active_fb = *fb_it->second;
    {
        VkDescriptorImageInfo desc_img {
            .sampler     = m_desc.vk_result.sampler,
            .imageView   = m_desc.vk_result.view,
            .imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
        };
        VkWriteDescriptorSet wset {
            .sType           = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
            .pNext           = nullptr,
            .dstSet          = {},
            .dstBinding      = 1,
            .descriptorCount = 1,
            .descriptorType  = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
            .pImageInfo      = &desc_img,
        };
        cmd.PushDescriptorSetKHR(VK_PIPELINE_BIND_POINT_GRAPHICS, *m_desc.pipeline.layout, 0, wset);
    }

    // Acquire ownership from the external/foreign consumer before rendering.
    if (m_desc.present_queue_index != device.graphics_queue().family_index) {
        VkImageMemoryBarrier imb {
            .sType               = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
            .pNext               = nullptr,
            .srcAccessMask       = 0,
            .dstAccessMask       = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
            .oldLayout           = m_desc.present_layout,
            .newLayout           = m_desc.present_layout,
            .srcQueueFamilyIndex = m_desc.present_queue_index,
            .dstQueueFamilyIndex = device.graphics_queue().family_index,
            .image               = m_desc.vk_present.handle,
            .subresourceRange    = base_srang,
        };

        cmd.PipelineBarrier(VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                            VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                            0,
                            imb);
    }
    VkRenderPassBeginInfo pass_begin_info {
        .sType       = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,
        .pNext       = nullptr,
        .renderPass  = *m_desc.pipeline.pass,
        .framebuffer = active_fb,
        .renderArea =
            VkRect2D {
                .offset = { 0, 0 },
                .extent = { outext.width, outext.height },
            },
        .clearValueCount = 0,
        .pClearValues    = nullptr,
    };
    cmd.BeginRenderPass(pass_begin_info, VK_SUBPASS_CONTENTS_INLINE);

    cmd.BindPipeline(VK_PIPELINE_BIND_POINT_GRAPHICS, *m_desc.pipeline.handle);
    VkViewport viewport {
        .x        = 0,
        .y        = (float)outext.height,
        .width    = (float)outext.width,
        .height   = -(float)outext.height,
        .minDepth = 0.0f,
        .maxDepth = 1.0f,
    };
    VkRect2D scissor { { 0, 0 }, { outext.width, outext.height } };
    cmd.SetViewport(0, viewport);
    cmd.SetScissor(0, scissor);

    cmd.BindVertexBuffers(
        0, 1, std::array { rr.vertex_buf->gpuBuf() }.data(), &m_desc.vertex_buf.offset);
    cmd.Draw(4, 1, 0, 0);
    cmd.EndRenderPass();

    // Release ownership to the external/foreign consumer (triggers CCS/aux resolve on Intel ANV).
    if (m_desc.present_queue_index != device.graphics_queue().family_index) {
        VkImageMemoryBarrier imb {
            .sType               = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
            .pNext               = nullptr,
            .srcAccessMask       = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
            .dstAccessMask       = 0,
            .oldLayout           = m_desc.present_layout,
            .newLayout           = m_desc.present_layout,
            .srcQueueFamilyIndex = device.graphics_queue().family_index,
            .dstQueueFamilyIndex = m_desc.present_queue_index,
            .image               = m_desc.vk_present.handle,
            .subresourceRange    = base_srang,
        };

        cmd.PipelineBarrier(VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                            VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
                            0,
                            imb);
    }
}
void FinPass::destory(const Device&, RenderingResources& rr) {
    setPrepared(false);
    clearReleaseTexs();
    m_fb_cache.clear();
    m_fb_cache_extent = {};
    if (m_desc.vertex_buf) rr.vertex_buf->unallocateSubRef(m_desc.vertex_buf);
    m_desc.vertex_buf = {};
    m_msaa_color = {};
}
