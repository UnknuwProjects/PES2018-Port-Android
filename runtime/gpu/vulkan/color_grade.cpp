#include "color_grade.h"

#ifndef PES17_HAVE_VULKAN
void vk::grade::SetParams(const Params&) {}
vk::grade::Params vk::grade::Current() { return Params{}; }
bool vk::grade::Active() { return false; }
vk::grade::Image vk::grade::Record(VkDevice_T*, VkPhysicalDevice_T*, VkCommandBuffer_T*,
                                   uint32_t, Image, uint32_t, uint32_t) { return nullptr; }
void vk::grade::Destroy(VkDevice_T*) {}
#else

#include <atomic>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include "util.h"
#include "../../env.h"
#include "../../log.h"

namespace
{
    namespace shaders
    {
#include "grade/shaders.h"
    }

    // The presenter's frames in flight at their deepest, as the
    // upscaler counts them: two, or three under the deep queue.
    constexpr uint32_t kSlots = 3;
    uint32_t SlotsInUse()
    {
        static const uint32_t slots = env::Flag("PES17_TESTING_DEEP_QUEUE") ? kSlots : 2;
        return slots;
    }
    constexpr VkFormat kFormat = VK_FORMAT_R8G8B8A8_UNORM;

    // The fragment shader's push constants (grade/grade.frag).
    struct Constants
    {
        float brightness, contrast, saturation, temperature, tint, gamma, sharpness, pad;
        float texel[2];
    };

    struct Image
    {
        VkImage image = VK_NULL_HANDLE;
        VkDeviceMemory memory = VK_NULL_HANDLE;
        VkImageView view = VK_NULL_HANDLE;
        VkFramebuffer framebuffer = VK_NULL_HANDLE;
    };

    struct Slot
    {
        Image output;
        VkDescriptorSet set = VK_NULL_HANDLE;
    };

    struct State
    {
        bool tried = false, ready = false;
        VkSampler sampler = VK_NULL_HANDLE;
        VkDescriptorSetLayout setLayout = VK_NULL_HANDLE;
        VkDescriptorPool pool = VK_NULL_HANDLE;
        VkPipelineLayout layout = VK_NULL_HANDLE;
        VkRenderPass pass = VK_NULL_HANDLE;
        VkShaderModule vs = VK_NULL_HANDLE, fs = VK_NULL_HANDLE;
        VkPipeline pipeline = VK_NULL_HANDLE;
        Slot slots[kSlots];
        uint32_t width = 0, height = 0;
        std::map<VkImage, VkImageView> sourceViews;
    } g;

    // The grade in force. The panel writes it from the UI thread
    // while the presenter reads it once a present; a mutex is plenty
    // at that rate and keeps the seven values one consistent set.
    std::mutex gParamsLock;
    vk::grade::Params gParams = [] {
        vk::grade::Params p;
        if (const char* text = std::getenv("PES17_GRADE"))
        {
            float values[7] = { p.brightness, p.contrast, p.saturation, p.temperature,
                                p.tint, p.gamma, p.sharpness };
            const char* at = text;
            for (float& value : values)
            {
                char* end = nullptr;
                const float parsed = std::strtof(at, &end);
                if (end == at) break;
                value = parsed;
                at = *end == ',' ? end + 1 : end;
            }
            p = { values[0], values[1], values[2], values[3], values[4], values[5], values[6] };
        }
        return vk::grade::Clamped(p);
    }();
    std::atomic<bool> gLoggedActive{ false };

    bool Check(VkResult result, const char* what)
    {
        if (result == VK_SUCCESS) return true;
        LOGW("colour grade: %s failed (%d); the picture is shown ungraded", what, int(result));
        return false;
    }

    VkShaderModule Module(VkDevice device, const uint32_t* code, size_t bytes)
    {
        VkShaderModuleCreateInfo info{ VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO };
        info.codeSize = bytes;
        info.pCode = code;
        VkShaderModule module = VK_NULL_HANDLE;
        return Check(vkCreateShaderModule(device, &info, nullptr, &module), "a shader module")
                   ? module : VK_NULL_HANDLE;
    }

    bool Setup(VkDevice device)
    {
        g.tried = true;

        VkSamplerCreateInfo sampler{ VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO };
        sampler.magFilter = sampler.minFilter = VK_FILTER_LINEAR;
        sampler.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
        sampler.addressModeU = sampler.addressModeV = sampler.addressModeW =
            VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        sampler.maxLod = 0.0f;
        if (!Check(vkCreateSampler(device, &sampler, nullptr, &g.sampler), "the sampler"))
            return false;

        VkDescriptorSetLayoutBinding binding{
            0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr };
        VkDescriptorSetLayoutCreateInfo setLayout{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
        setLayout.bindingCount = 1;
        setLayout.pBindings = &binding;
        if (!Check(vkCreateDescriptorSetLayout(device, &setLayout, nullptr, &g.setLayout),
                   "the descriptor set layout"))
            return false;

        VkDescriptorPoolSize size{ VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, kSlots };
        VkDescriptorPoolCreateInfo pool{ VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO };
        pool.maxSets = kSlots;
        pool.poolSizeCount = 1;
        pool.pPoolSizes = &size;
        if (!Check(vkCreateDescriptorPool(device, &pool, nullptr, &g.pool), "the descriptor pool"))
            return false;
        VkDescriptorSetLayout layouts[kSlots];
        for (auto& l : layouts) l = g.setLayout;
        VkDescriptorSet sets[kSlots];
        VkDescriptorSetAllocateInfo allocate{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO };
        allocate.descriptorPool = g.pool;
        allocate.descriptorSetCount = kSlots;
        allocate.pSetLayouts = layouts;
        if (!Check(vkAllocateDescriptorSets(device, &allocate, sets), "the descriptor sets"))
            return false;
        for (uint32_t i = 0; i < kSlots; i++) g.slots[i].set = sets[i];

        g.vs = Module(device, shaders::grade_grade_vert, sizeof(shaders::grade_grade_vert));
        g.fs = Module(device, shaders::grade_grade_frag, sizeof(shaders::grade_grade_frag));
        if (!g.vs || !g.fs) return false;

        VkPushConstantRange range{ VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(Constants) };
        VkPipelineLayoutCreateInfo layout{ VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
        layout.setLayoutCount = 1;
        layout.pSetLayouts = &g.setLayout;
        layout.pushConstantRangeCount = 1;
        layout.pPushConstantRanges = &range;
        if (!Check(vkCreatePipelineLayout(device, &layout, nullptr, &g.layout), "a pipeline layout"))
            return false;

        // One colour attachment, its old contents dropped, left in
        // TRANSFER_SRC for the presenter's blit into the window.
        VkAttachmentDescription attachment{};
        attachment.format = kFormat;
        attachment.samples = VK_SAMPLE_COUNT_1_BIT;
        attachment.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        attachment.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        attachment.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        attachment.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        attachment.finalLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        VkAttachmentReference colour{ 0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
        VkSubpassDescription subpass{};
        subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
        subpass.colorAttachmentCount = 1;
        subpass.pColorAttachments = &colour;
        VkSubpassDependency dependencies[2]{};
        dependencies[0].srcSubpass = VK_SUBPASS_EXTERNAL;
        dependencies[0].dstSubpass = 0;
        dependencies[0].srcStageMask = VK_PIPELINE_STAGE_TRANSFER_BIT;
        dependencies[0].dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        dependencies[0].dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
        dependencies[1].srcSubpass = 0;
        dependencies[1].dstSubpass = VK_SUBPASS_EXTERNAL;
        dependencies[1].srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        dependencies[1].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
        dependencies[1].dstStageMask = VK_PIPELINE_STAGE_TRANSFER_BIT;
        dependencies[1].dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
        VkRenderPassCreateInfo pass{ VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO };
        pass.attachmentCount = 1;
        pass.pAttachments = &attachment;
        pass.subpassCount = 1;
        pass.pSubpasses = &subpass;
        pass.dependencyCount = 2;
        pass.pDependencies = dependencies;
        if (!Check(vkCreateRenderPass(device, &pass, nullptr, &g.pass), "a render pass"))
            return false;

        VkPipelineShaderStageCreateInfo stages[2]{};
        stages[0] = { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0,
                      VK_SHADER_STAGE_VERTEX_BIT, g.vs, "main", nullptr };
        stages[1] = { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0,
                      VK_SHADER_STAGE_FRAGMENT_BIT, g.fs, "main", nullptr };
        VkPipelineVertexInputStateCreateInfo vertexInput{
            VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };
        VkPipelineInputAssemblyStateCreateInfo assembly{
            VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO };
        assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;
        VkPipelineViewportStateCreateInfo viewport{
            VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO };
        viewport.viewportCount = 1;
        viewport.scissorCount = 1;
        VkPipelineRasterizationStateCreateInfo raster{
            VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO };
        raster.polygonMode = VK_POLYGON_MODE_FILL;
        raster.cullMode = VK_CULL_MODE_NONE;
        raster.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
        raster.lineWidth = 1.0f;
        VkPipelineMultisampleStateCreateInfo multisample{
            VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO };
        multisample.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
        VkPipelineColorBlendAttachmentState blendAttachment{};
        blendAttachment.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                                         VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
        VkPipelineColorBlendStateCreateInfo blend{
            VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO };
        blend.attachmentCount = 1;
        blend.pAttachments = &blendAttachment;
        const VkDynamicState dynamicStates[] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR };
        VkPipelineDynamicStateCreateInfo dynamic{
            VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO };
        dynamic.dynamicStateCount = 2;
        dynamic.pDynamicStates = dynamicStates;
        VkGraphicsPipelineCreateInfo info{ VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO };
        info.stageCount = 2;
        info.pStages = stages;
        info.pVertexInputState = &vertexInput;
        info.pInputAssemblyState = &assembly;
        info.pViewportState = &viewport;
        info.pRasterizationState = &raster;
        info.pMultisampleState = &multisample;
        info.pColorBlendState = &blend;
        info.pDynamicState = &dynamic;
        info.layout = g.layout;
        info.renderPass = g.pass;
        if (!Check(vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &info, nullptr, &g.pipeline),
                   "a pipeline"))
            return false;
        LOGI("colour grade: pass ready (%u slots)", SlotsInUse());
        return true;
    }

    void DestroyImage(VkDevice device, Image& image)
    {
        if (image.framebuffer) vkDestroyFramebuffer(device, image.framebuffer, nullptr);
        if (image.view) vkDestroyImageView(device, image.view, nullptr);
        if (image.image) vkDestroyImage(device, image.image, nullptr);
        if (image.memory) vkFreeMemory(device, image.memory, nullptr);
        image = {};
    }

    VkImageView View(VkDevice device, VkImage image)
    {
        VkImageViewCreateInfo info{ VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };
        info.image = image;
        info.viewType = VK_IMAGE_VIEW_TYPE_2D;
        info.format = kFormat;
        info.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
        VkImageView view = VK_NULL_HANDLE;
        return Check(vkCreateImageView(device, &info, nullptr, &view), "an image view")
                   ? view : VK_NULL_HANDLE;
    }

    bool MakeImage(VkDevice device, VkPhysicalDevice physical, Image& out,
                   uint32_t width, uint32_t height)
    {
        VkImageCreateInfo info{ VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
        info.imageType = VK_IMAGE_TYPE_2D;
        info.format = kFormat;
        info.extent = { width, height, 1 };
        info.mipLevels = 1;
        info.arrayLayers = 1;
        info.samples = VK_SAMPLE_COUNT_1_BIT;
        info.tiling = VK_IMAGE_TILING_OPTIMAL;
        info.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
        info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        if (!Check(vkCreateImage(device, &info, nullptr, &out.image), "an image")) return false;
        VkMemoryRequirements needs{};
        vkGetImageMemoryRequirements(device, out.image, &needs);
        VkPhysicalDeviceMemoryProperties memory{};
        vkGetPhysicalDeviceMemoryProperties(physical, &memory);
        VkMemoryAllocateInfo allocate{ VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
        allocate.allocationSize = needs.size;
        allocate.memoryTypeIndex = vk::util::FindMemory(
            memory, needs.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        if (allocate.memoryTypeIndex == UINT32_MAX ||
            !Check(vkAllocateMemory(device, &allocate, nullptr, &out.memory), "image memory") ||
            !Check(vkBindImageMemory(device, out.image, out.memory, 0), "image memory"))
            return false;
        out.view = View(device, out.image);
        if (!out.view) return false;
        VkFramebufferCreateInfo framebuffer{ VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO };
        framebuffer.renderPass = g.pass;
        framebuffer.attachmentCount = 1;
        framebuffer.pAttachments = &out.view;
        framebuffer.width = width;
        framebuffer.height = height;
        framebuffer.layers = 1;
        return Check(vkCreateFramebuffer(device, &framebuffer, nullptr, &out.framebuffer),
                     "a framebuffer");
    }

    // The slots' images, made again when the window's picture changes
    // size, as the upscaler's are: in-flight frames may still use the
    // old ones, so the device is let go idle first. Source views are
    // dropped with them -- an upscaler output recreated at the new
    // size can land on a handle a stale view still names.
    bool Resize(VkDevice device, VkPhysicalDevice physical, uint32_t width, uint32_t height)
    {
        if (g.width == width && g.height == height) return true;
        vkDeviceWaitIdle(device);
        for (auto& slot : g.slots) DestroyImage(device, slot.output);
        for (auto& [image, view] : g.sourceViews)
            if (view) vkDestroyImageView(device, view, nullptr);
        g.sourceViews.clear();
        g.width = g.height = 0;
        for (uint32_t i = 0; i < SlotsInUse(); i++)
            if (!MakeImage(device, physical, g.slots[i].output, width, height)) return false;
        g.width = width;
        g.height = height;
        LOGI("colour grade: %ux%u", width, height);
        return true;
    }
}

void vk::grade::SetParams(const Params& params)
{
    const Params clamped = Clamped(params);
    {
        std::lock_guard lock(gParamsLock);
        gParams = clamped;
    }
    if (!Neutral(clamped) && !gLoggedActive.exchange(true))
        LOGI("colour grade: on (brightness %.2f, contrast %.2f, saturation %.2f, "
             "temperature %.2f, tint %.2f, gamma %.2f, sharpness %.2f)",
             clamped.brightness, clamped.contrast, clamped.saturation, clamped.temperature,
             clamped.tint, clamped.gamma, clamped.sharpness);
    if (Neutral(clamped)) gLoggedActive = false;
}

vk::grade::Params vk::grade::Current()
{
    std::lock_guard lock(gParamsLock);
    return gParams;
}

bool vk::grade::Active()
{
    return !Neutral(Current());
}

VkImage vk::grade::Record(VkDevice device, VkPhysicalDevice physical, VkCommandBuffer commands,
                          uint32_t slot, VkImage source, uint32_t width, uint32_t height)
{
    if (!width || !height || !source || slot >= kSlots) return VK_NULL_HANDLE;
    if (!g.tried) g.ready = Setup(device);
    if (!g.ready) return VK_NULL_HANDLE;
    if (!Resize(device, physical, width, height)) { g.ready = false; return VK_NULL_HANDLE; }
    Slot& s = g.slots[slot];

    VkImageView& view = g.sourceViews[source];
    if (!view) view = View(device, source);
    if (!view) return VK_NULL_HANDLE;
    VkDescriptorImageInfo image{ g.sampler, view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
    VkWriteDescriptorSet write{ VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET };
    write.dstSet = s.set;
    write.dstBinding = 0;
    write.descriptorCount = 1;
    write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    write.pImageInfo = &image;
    vkUpdateDescriptorSets(device, 1, &write, 0, nullptr);

    // The picture is read by a shader, then handed back in the layout
    // its owner expects, as the upscaler leaves it.
    vk::util::Barrier(commands, source, VK_IMAGE_ASPECT_COLOR_BIT,
                      VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                      VK_ACCESS_MEMORY_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
                      VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);

    VkRenderPassBeginInfo begin{ VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO };
    begin.renderPass = g.pass;
    begin.framebuffer = s.output.framebuffer;
    begin.renderArea = { { 0, 0 }, { width, height } };
    vkCmdBeginRenderPass(commands, &begin, VK_SUBPASS_CONTENTS_INLINE);
    const VkViewport viewport{ 0.0f, 0.0f, float(width), float(height), 0.0f, 1.0f };
    const VkRect2D scissor{ { 0, 0 }, { width, height } };
    vkCmdSetViewport(commands, 0, 1, &viewport);
    vkCmdSetScissor(commands, 0, 1, &scissor);
    vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, g.pipeline);
    vkCmdBindDescriptorSets(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, g.layout, 0, 1, &s.set, 0,
                            nullptr);
    const Params p = Current();
    const Constants constants{ p.brightness, p.contrast, p.saturation, p.temperature,
                               p.tint, p.gamma, p.sharpness, 0.0f,
                               { 1.0f / float(width), 1.0f / float(height) } };
    vkCmdPushConstants(commands, g.layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(constants),
                       &constants);
    vkCmdDraw(commands, 4, 1, 0, 0);
    vkCmdEndRenderPass(commands);

    vk::util::Barrier(commands, source, VK_IMAGE_ASPECT_COLOR_BIT,
                      VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                      0, VK_ACCESS_TRANSFER_READ_BIT,
                      VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
    return s.output.image;
}

void vk::grade::Destroy(VkDevice device)
{
    for (auto& slot : g.slots) DestroyImage(device, slot.output);
    for (auto& [image, view] : g.sourceViews)
        if (view) vkDestroyImageView(device, view, nullptr);
    g.sourceViews.clear();
    if (g.pipeline) vkDestroyPipeline(device, g.pipeline, nullptr);
    if (g.layout) vkDestroyPipelineLayout(device, g.layout, nullptr);
    if (g.pass) vkDestroyRenderPass(device, g.pass, nullptr);
    for (VkShaderModule m : { g.vs, g.fs }) if (m) vkDestroyShaderModule(device, m, nullptr);
    if (g.pool) vkDestroyDescriptorPool(device, g.pool, nullptr);
    if (g.setLayout) vkDestroyDescriptorSetLayout(device, g.setLayout, nullptr);
    if (g.sampler) vkDestroySampler(device, g.sampler, nullptr);
    g = State{};
}
#endif
