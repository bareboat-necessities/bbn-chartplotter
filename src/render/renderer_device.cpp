/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "render/renderer_impl.hpp"

#include "chart_frag_spv.hpp"
#include "chart_vert_spv.hpp"
#include "solid_vert_spv.hpp"
#include "uniform_vert_spv.hpp"
#include "glyph_vert_spv.hpp"
#include "raster_frag_spv.hpp"
#include "raster_vert_spv.hpp"
#include "terrain_frag_spv.hpp"
#include "terrain_vert_spv.hpp"
#include "chain_frag_spv.hpp"
#include "chain_vert_spv.hpp"
#include "night_frag_spv.hpp"
#include "radar_vert_spv.hpp"
#include "radar_frag_spv.hpp"
#include "night_vert_spv.hpp"

namespace chart {
namespace {

[[noreturn]] void sdlError(const char* operation) {
    throw std::runtime_error(std::string(operation) + " failed: " + SDL_GetError());
}

template<class T, class Query>
std::vector<T> enumerate(Query query, const char* operation) {
    for (;;) {
        std::uint32_t count{};
        check(query(&count, static_cast<T*>(nullptr)), operation);
        if (count == 0) {
            return {};
        }
        std::vector<T> values(count);
        const VkResult result = query(&count, values.data());
        if (result != VK_INCOMPLETE) {
            check(result, operation);
            values.resize(count);
            return values;
        }
    }
}

std::optional<QueueFamilies> findQueues(VkPhysicalDevice device, VkSurfaceKHR surface) {
    std::uint32_t count{};
    vkGetPhysicalDeviceQueueFamilyProperties(device, &count, nullptr);
    std::vector<VkQueueFamilyProperties> families(count);
    vkGetPhysicalDeviceQueueFamilyProperties(device, &count, families.data());
    std::optional<std::uint32_t> graphics;
    std::optional<std::uint32_t> present;
    for (std::uint32_t index = 0; index < count; ++index) {
        if (families[index].queueCount == 0) {
            continue;
        }
        VkBool32 presents{};
        check(vkGetPhysicalDeviceSurfaceSupportKHR(device, index, surface, &presents),
              "Vulkan presentation support query");
        const bool renders = (families[index].queueFlags & VK_QUEUE_GRAPHICS_BIT) != 0;
        if (renders && presents) {
            return QueueFamilies{index, index};
        }
        if (renders && !graphics) {
            graphics = index;
        }
        if (presents && !present) {
            present = index;
        }
    }
    if (graphics && present) {
        return QueueFamilies{*graphics, *present};
    }
    return std::nullopt;
}

std::vector<VkSurfaceFormatKHR> surfaceFormats(VkPhysicalDevice device, VkSurfaceKHR surface) {
    return enumerate<VkSurfaceFormatKHR>([&](auto* count, VkSurfaceFormatKHR* formats) {
        return vkGetPhysicalDeviceSurfaceFormatsKHR(device, surface, count, formats);
    }, "Vulkan surface format query");
}

VkSurfaceFormatKHR selectFormat(std::span<const VkSurfaceFormatKHR> formats) {
    if (formats.empty()) {
        throw std::runtime_error("Vulkan surface has no presentation formats");
    }
    if (formats.size() == 1 && formats.front().format == VK_FORMAT_UNDEFINED) {
        return {VK_FORMAT_B8G8R8A8_UNORM, formats.front().colorSpace};
    }
    for (auto format : {VK_FORMAT_B8G8R8A8_UNORM, VK_FORMAT_R8G8B8A8_UNORM,
                        VK_FORMAT_B8G8R8A8_SRGB, VK_FORMAT_R8G8B8A8_SRGB}) {
        const auto match = std::ranges::find_if(formats, [format](auto candidate) {
            return candidate.format == format && candidate.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
        });
        if (match != formats.end()) {
            return *match;
        }
    }
    return formats.front();
}

} // namespace

void Renderer::Impl::createInstance() {
    unsigned count{};
    if (SDL_Vulkan_GetInstanceExtensions(window_, &count, nullptr) != SDL_TRUE) {
        sdlError("SDL Vulkan extension query");
    }
    std::vector<const char*> extensions(count);
    if (SDL_Vulkan_GetInstanceExtensions(window_, &count, extensions.data()) != SDL_TRUE) {
        sdlError("SDL Vulkan extension query");
    }
    auto application = vkInfo<VkApplicationInfo>(VK_STRUCTURE_TYPE_APPLICATION_INFO);
    application.pApplicationName = "NOAA ENC Chartplotter";
    application.apiVersion = VK_API_VERSION_1_0;
    auto configuration = vkInfo<VkInstanceCreateInfo>(VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO);
    configuration.pApplicationInfo = &application;
    configuration.enabledExtensionCount = count;
    configuration.ppEnabledExtensionNames = extensions.data();
    check(vkCreateInstance(&configuration, nullptr, &instance_), "Vulkan instance creation");
    if (SDL_Vulkan_CreateSurface(window_, instance_, &surface_) != SDL_TRUE) {
        sdlError("SDL Vulkan surface creation");
    }
}

void Renderer::Impl::selectDevice() {
    const auto devices = enumerate<VkPhysicalDevice>([&](auto* count, auto* values) {
        return vkEnumeratePhysicalDevices(instance_, count, values);
    }, "Vulkan physical device query");
    int bestScore = -1;
    for (const auto candidate : devices) {
        VkPhysicalDeviceProperties properties{};
        vkGetPhysicalDeviceProperties(candidate, &properties);
        int score{};
        switch (properties.deviceType) {
        case VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU:
            score = 4;
            break;
        case VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU:
            score = 3;
            break;
        case VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU:
            score = 2;
            break;
        case VK_PHYSICAL_DEVICE_TYPE_CPU:
            score = 0;
            break;
        default:
            score = 1;
            break;
        }
        if (score <= bestScore) {
            continue;
        }
        const auto extensions = enumerate<VkExtensionProperties>([&](auto* count, auto* values) {
            return vkEnumerateDeviceExtensionProperties(candidate, nullptr, count, values);
        }, "Vulkan device extension query");
        const auto hasSwapchain = std::ranges::any_of(extensions, [](const auto& extension) {
            return std::string_view(extension.extensionName) == VK_KHR_SWAPCHAIN_EXTENSION_NAME;
        });
        if (!hasSwapchain) {
            continue;
        }
        const auto families = findQueues(candidate, surface_);
        if (families && !surfaceFormats(candidate, surface_).empty()) {
            bestScore = score;
            physical_ = candidate;
            deviceProperties_ = properties;
            queues_ = *families;
        }
    }
    if (!physical_) {
        throw std::runtime_error("No Vulkan device can render to this window");
    }
    vkGetPhysicalDeviceMemoryProperties(physical_, &memoryProperties_);
}

void Renderer::Impl::createDevice() {
    const float priority = 1.0F;
    const std::array indices{queues_.graphics, queues_.present};
    const std::uint32_t count = queues_.graphics == queues_.present ? 1 : 2;
    std::array<VkDeviceQueueCreateInfo, 2> queueInfo{};
    for (std::uint32_t index = 0; index < count; ++index) {
        auto& info = queueInfo[index];
        info.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
        info.queueFamilyIndex = indices[index];
        info.queueCount = 1;
        info.pQueuePriorities = &priority;
    }
    constexpr const char* extension = VK_KHR_SWAPCHAIN_EXTENSION_NAME;
    auto configuration = vkInfo<VkDeviceCreateInfo>(VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO);
    configuration.queueCreateInfoCount = count;
    configuration.pQueueCreateInfos = queueInfo.data();
    configuration.enabledExtensionCount = 1;
    configuration.ppEnabledExtensionNames = &extension;
    check(vkCreateDevice(physical_, &configuration, nullptr, &device_), "Vulkan device creation");
    vkGetDeviceQueue(device_, queues_.graphics, 0, &graphicsQueue_);
    vkGetDeviceQueue(device_, queues_.present, 0, &presentQueue_);
}

void Renderer::Impl::createFrames() {
    auto pool = vkInfo<VkCommandPoolCreateInfo>(VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO);
    pool.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    pool.queueFamilyIndex = queues_.graphics;
    check(vkCreateCommandPool(device_, &pool, nullptr, &commandPool_), "Vulkan command pool creation");
    auto allocation = vkInfo<VkCommandBufferAllocateInfo>(VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO);
    allocation.commandPool = commandPool_;
    allocation.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    allocation.commandBufferCount = static_cast<std::uint32_t>(frames_.size());
    std::array<VkCommandBuffer, framesInFlight> commands{};
    check(vkAllocateCommandBuffers(device_, &allocation, commands.data()), "Vulkan command allocation");
    auto fence = vkInfo<VkFenceCreateInfo>(VK_STRUCTURE_TYPE_FENCE_CREATE_INFO);
    fence.flags = VK_FENCE_CREATE_SIGNALED_BIT;
    const auto semaphore = vkInfo<VkSemaphoreCreateInfo>(VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO);
    for (std::size_t index = 0; index < frames_.size(); ++index) {
        auto& frame = frames_[index];
        frame.commands = commands[index];
        check(vkCreateFence(device_, &fence, nullptr, &frame.ready), "Vulkan frame fence creation");
        check(vkCreateSemaphore(device_, &semaphore, nullptr, &frame.imageAvailable),
              "Vulkan image-available semaphore creation");
    }
}

void Renderer::Impl::createTextureResources() {
    auto sampler = vkInfo<VkSamplerCreateInfo>(VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO);
    sampler.magFilter = VK_FILTER_LINEAR;
    sampler.minFilter = VK_FILTER_LINEAR;
    sampler.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sampler.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sampler.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    check(vkCreateSampler(device_, &sampler, nullptr, &textureSampler_), "Vulkan chart texture sampler creation");

    const VkDescriptorSetLayoutBinding textureBinding{
        0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
    auto descriptors = vkInfo<VkDescriptorSetLayoutCreateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO);
    descriptors.bindingCount = 1;
    descriptors.pBindings = &textureBinding;
    check(vkCreateDescriptorSetLayout(device_, &descriptors, nullptr, &textureDescriptors_),
          "Vulkan chart texture descriptor layout creation");
    const std::array symbolBindings{textureBinding, VkDescriptorSetLayoutBinding{
        1, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, nullptr}};
    descriptors.bindingCount = static_cast<std::uint32_t>(symbolBindings.size());
    descriptors.pBindings = symbolBindings.data();
    check(vkCreateDescriptorSetLayout(device_, &descriptors, nullptr, &symbolDescriptors_),
          "Vulkan symbol atlas descriptor layout creation");

    VkPushConstantRange pushConstants{VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof(ChartTransform)};
    auto layout = vkInfo<VkPipelineLayoutCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO);
    layout.setLayoutCount = 1;
    layout.pSetLayouts = &symbolDescriptors_;
    layout.pushConstantRangeCount = 1;
    layout.pPushConstantRanges = &pushConstants;
    check(vkCreatePipelineLayout(device_, &layout, nullptr, &pipelineLayout_), "Vulkan chart pipeline layout creation");
    layout.pSetLayouts = &textureDescriptors_;
    pushConstants.size = sizeof(RasterTransform);
    check(vkCreatePipelineLayout(device_, &layout, nullptr, &rasterLayout_),
          "Vulkan raster pipeline layout creation");
    pushConstants = {VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(TerrainTransform)};
    const std::array terrainDescriptors{textureDescriptors_, textureDescriptors_, textureDescriptors_, textureDescriptors_};
    layout.setLayoutCount = terrainDescriptors.size();
    layout.pSetLayouts = terrainDescriptors.data();
    check(vkCreatePipelineLayout(device_, &layout, nullptr, &terrainLayout_),
          "Vulkan terrain pipeline layout creation");
    pushConstants.size = sizeof(MooringChain);
    layout.setLayoutCount = 0;
    layout.pSetLayouts = nullptr;
    check(vkCreatePipelineLayout(device_, &layout, nullptr, &mooringChainLayout_),
          "Vulkan mooring chain pipeline layout creation");
    pushConstants.size = sizeof(NightShadow);
    check(vkCreatePipelineLayout(device_, &layout, nullptr, &nightLayout_), "Vulkan night shadow pipeline layout creation");

    setBlankAtlas(requestedBasemapPalette_);
}

VkSampleCountFlagBits Renderer::Impl::sampleCount(VkFormat format, VkExtent2D extent) const {
    const unsigned limit = options_.samples ? options_.samples :
        deviceProperties_.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU ? 4U : 1U;
    if (limit == 1) return VK_SAMPLE_COUNT_1_BIT;
    VkImageFormatProperties properties{};
    const auto result = vkGetPhysicalDeviceImageFormatProperties(
        physical_, format, VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_OPTIMAL,
        VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSIENT_ATTACHMENT_BIT, 0, &properties);
    if (result != VK_SUCCESS || extent.width > properties.maxExtent.width ||
        extent.height > properties.maxExtent.height) {
        return VK_SAMPLE_COUNT_1_BIT;
    }
    const auto supported = properties.sampleCounts & deviceProperties_.limits.framebufferColorSampleCounts;
    for (const auto count : {VK_SAMPLE_COUNT_4_BIT, VK_SAMPLE_COUNT_2_BIT}) {
        if (static_cast<unsigned>(count) <= limit && (supported & count)) {
            return count;
        }
    }
    return VK_SAMPLE_COUNT_1_BIT;
}

VkFormat Renderer::Impl::depthFormat(VkSampleCountFlagBits samples, VkExtent2D extent) const {
    if (!(deviceProperties_.limits.framebufferDepthSampleCounts & samples)) return VK_FORMAT_UNDEFINED;
    for (const auto format : {VK_FORMAT_D32_SFLOAT, VK_FORMAT_D16_UNORM}) {
        VkImageFormatProperties properties{};
        if (vkGetPhysicalDeviceImageFormatProperties(
                physical_, format, VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_OPTIMAL,
                VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSIENT_ATTACHMENT_BIT,
                0, &properties) == VK_SUCCESS && (properties.sampleCounts & samples) &&
            extent.width <= properties.maxExtent.width && extent.height <= properties.maxExtent.height) {
            return format;
        }
    }
    return VK_FORMAT_UNDEFINED;
}

void Renderer::Impl::destroyPipelines(PipelineSet& set) const {
    for (const auto* group : {&set.chart, &set.reliefFill, &set.reliefChartFill}) {
        for (auto pipeline : group->formats) vkDestroyPipeline(device_, pipeline, nullptr);
    }
    for (auto pipeline : {set.raster, set.terrain, set.terrainShade, set.mooringChain, set.night, set.radar}) {
        vkDestroyPipeline(device_, pipeline, nullptr);
    }
    vkDestroyRenderPass(device_, set.renderPass, nullptr);
    set = {};
}

void Renderer::Impl::createPipeline(VkFormat format) {
    const terrain_trace::Scope preparation("vulkan_render_pass_preparation");
    // Swapchain changes can alter the supported attachment configuration.
    if (renderPass_) {
        pipelineSets_.push_back({pipelineFormat_, pipelineSamples_, pipelineDepth_, renderPass_, pipeline_,
                                 rasterPipeline_, reliefFillPipeline_, reliefChartFillPipeline_,
                                 terrainPipeline_, terrainShadePipeline_, mooringChainPipeline_,
                                 nightPipeline_, radarPipeline_});
    }
    pipeline_ = {};
    rasterPipeline_ = {};
    reliefFillPipeline_ = {};
    reliefChartFillPipeline_ = {};
    terrainPipeline_ = {};
    terrainShadePipeline_ = {};
    mooringChainPipeline_ = {};
    nightPipeline_ = {};
    radarPipeline_ = {};
    renderPass_ = {};
    pipelineFormat_ = format;
    pipelineSamples_ = samples_;
    pipelineDepth_ = depthFormat_;
    const auto cached = std::ranges::find_if(pipelineSets_, [&](const PipelineSet& set) {
        return set.format == format && set.samples == samples_ && set.depth == depthFormat_;
    });
    if (cached != pipelineSets_.end()) {
        renderPass_ = cached->renderPass;
        pipeline_ = cached->chart;
        rasterPipeline_ = cached->raster;
        reliefFillPipeline_ = cached->reliefFill;
        reliefChartFillPipeline_ = cached->reliefChartFill;
        terrainPipeline_ = cached->terrain;
        terrainShadePipeline_ = cached->terrainShade;
        mooringChainPipeline_ = cached->mooringChain;
        nightPipeline_ = cached->night;
        radarPipeline_ = cached->radar;
        pipelineSets_.erase(cached);
        if ((pendingRaster_ || activeRaster_) && !rasterPipeline_) {
            createDrawPipeline(format, DrawPass::raster, rasterPipeline_);
        }
        return;
    }
    // A surface format change leaves sets for the old format unusable.
    std::erase_if(pipelineSets_, [&](PipelineSet& set) {
        if (set.format == format) return false;
        destroyPipelines(set);
        return true;
    });

    VkAttachmentDescription colorAttachment{};
    colorAttachment.format = format;
    colorAttachment.samples = samples_;
    colorAttachment.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    colorAttachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    colorAttachment.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    colorAttachment.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    colorAttachment.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    colorAttachment.finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    auto resolveAttachment = colorAttachment;
    resolveAttachment.samples = VK_SAMPLE_COUNT_1_BIT;
    resolveAttachment.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    const bool multisampled = samples_ != VK_SAMPLE_COUNT_1_BIT;
    if (multisampled) {
        // Present and read back the resolved image. The multisample color
        // attachment is transient and never needs to be stored on its own.
        colorAttachment.storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    }
    const bool hasDepth = depthFormat_ != VK_FORMAT_UNDEFINED;
    auto depthAttachment = colorAttachment;
    depthAttachment.format = depthFormat_;
    depthAttachment.storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    depthAttachment.finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
    const std::array attachments{colorAttachment, multisampled ? resolveAttachment : depthAttachment, depthAttachment};
    const VkAttachmentReference colorReference{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    const VkAttachmentReference resolveReference{1, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    const VkAttachmentReference depthReference{multisampled ? 2U : 1U, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL};
    VkSubpassDescription subpass{};
    subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpass.colorAttachmentCount = 1;
    subpass.pColorAttachments = &colorReference;
    subpass.pResolveAttachments = multisampled ? &resolveReference : nullptr;
    subpass.pDepthStencilAttachment = hasDepth ? &depthReference : nullptr;
    // Each transient attachment is shared by successive frames on this queue.
    // Serialize its previous reads and writes before clearing it again.
    VkSubpassDependency dependency{
        VK_SUBPASS_EXTERNAL, 0, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
        VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
        multisampled ? VkAccessFlags{VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT} : 0U,
        VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_COLOR_ATTACHMENT_READ_BIT, 0};
    if (hasDepth) {
        constexpr auto depthStages = VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
        constexpr auto depthAccess = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
        dependency.srcStageMask |= depthStages;
        dependency.dstStageMask |= depthStages;
        dependency.srcAccessMask |= depthAccess;
        dependency.dstAccessMask |= depthAccess;
    }
    auto renderPass = vkInfo<VkRenderPassCreateInfo>(VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO);
    renderPass.attachmentCount = 1U + multisampled + hasDepth;
    renderPass.pAttachments = attachments.data();
    renderPass.subpassCount = 1;
    renderPass.pSubpasses = &subpass;
    renderPass.dependencyCount = 1;
    renderPass.pDependencies = &dependency;
    check(vkCreateRenderPass(device_, &renderPass, nullptr, &renderPass_), "Vulkan chart render pass creation");
    createDrawPipeline(format, DrawPass::chart, pipeline_);
    if (pendingRaster_ || activeRaster_) {
        createDrawPipeline(format, DrawPass::raster, rasterPipeline_);
    }
}

void Renderer::Impl::createDrawPipeline(VkFormat format, DrawPass pass, ChartPipelines& output) const {
    for (unsigned i = 0; i < output.formats.size(); ++i) {
        createDrawPipeline(format, pass, output.formats[i], static_cast<VertexFormat>(i));
    }
}

void Renderer::Impl::createDrawPipeline(VkFormat format, DrawPass pass, VkPipeline& output,
                                        VertexFormat vertices) const {
    const auto started = terrain_trace::now();
    using Words = std::span<const std::uint32_t>;
    const bool rasterOverlay = pass == DrawPass::raster;
    const bool reliefChartFill = pass == DrawPass::reliefChartFill;
    const bool reliefFill = pass == DrawPass::reliefFill || reliefChartFill;
    const bool terrainShade = pass == DrawPass::terrainShade;
    const bool terrain = pass == DrawPass::terrain || terrainShade;
    const bool chain = pass == DrawPass::mooringChain;
    const bool radar = pass == DrawPass::radar;
    const bool night = pass == DrawPass::night;
    const std::array variants{Words(chart_vert_spv), Words(solid_vert_spv), Words(uniform_vert_spv),
                              Words(glyph_vert_spv)};
    const Shader vertex(device_, terrain ? Words(terrain_vert_spv) : chain ? Words(chain_vert_spv) :
                        radar ? Words(radar_vert_spv) : night ? Words(night_vert_spv) :
                        rasterOverlay ? Words(raster_vert_spv) : variants[static_cast<unsigned>(vertices)]);
    const Shader fragment(device_, terrain ? Words(terrain_frag_spv) : chain ? Words(chain_frag_spv) :
                          radar ? Words(radar_frag_spv) : night ? Words(night_frag_spv) :
                          rasterOverlay ? Words(raster_frag_spv) : Words(chart_frag_spv));
    const VkBool32 srgbTarget = srgbFormat(format);
    const VkSpecializationMapEntry map{0, 0, sizeof(srgbTarget)};
    const VkSpecializationInfo specialization{1, &map, sizeof(srgbTarget), &srgbTarget};
    const std::array<VkBool32, 2> fillConstants{srgbTarget, VK_TRUE};
    const std::array fillMap{map, VkSpecializationMapEntry{1, sizeof(VkBool32), sizeof(VkBool32)}};
    const VkSpecializationInfo fillSpecialization{2, fillMap.data(), sizeof(fillConstants), fillConstants.data()};
    const std::array<VkBool32, 2> terrainConstants{srgbTarget, terrainShade ? VK_TRUE : VK_FALSE};
    const VkSpecializationInfo terrainSpecialization{2, fillMap.data(), sizeof(terrainConstants), terrainConstants.data()};
    std::array<VkPipelineShaderStageCreateInfo, 2> stages{};
    stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    stages[0].module = vertex.module;
    stages[0].pName = "main";
    stages[0].pSpecializationInfo = rasterOverlay || terrain || chain || radar || night ? nullptr : &specialization;
    stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    stages[1].module = fragment.module;
    stages[1].pName = "main";
    // These streams have no atlas coordinates. Specialize out the atlas
    // derivatives and filtering even in the ordinary chart pass.
    const bool fill = pass == DrawPass::reliefFill || vertices == VertexFormat::solid ||
                      vertices == VertexFormat::uniform;
    stages[1].pSpecializationInfo = terrain ? &terrainSpecialization :
        fill && !chain ? &fillSpecialization : &specialization;

    VkVertexInputBindingDescription binding{0, sizeof(Vertex), VK_VERTEX_INPUT_RATE_VERTEX};
    std::array<VkVertexInputAttributeDescription, 6> attributes{{
        {0, 0, VK_FORMAT_R32G32_SFLOAT, offsetof(Vertex, x)},
        {1, 0, VK_FORMAT_R32G32_SFLOAT, offsetof(Vertex, offsetX)},
        {2, 0, VK_FORMAT_R8G8B8A8_UNORM, offsetof(Vertex, rgba)},
        {3, 0, VK_FORMAT_R32G32_SFLOAT, offsetof(Vertex, u)},
        {4, 0, VK_FORMAT_R32_SFLOAT, offsetof(Vertex, offsetScale)},
    }};
    auto vertexInput = vkInfo<VkPipelineVertexInputStateCreateInfo>(
        VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO);
    if (!rasterOverlay && !terrain && !chain && !night && !radar) {
        vertexInput.vertexBindingDescriptionCount = 1;
        vertexInput.pVertexBindingDescriptions = &binding;
        vertexInput.vertexAttributeDescriptionCount = 5;
        if (vertices == VertexFormat::solid) {
            binding.stride = sizeof(SolidVertex);
            attributes[1] = {2, 0, VK_FORMAT_R8G8B8A8_UNORM, offsetof(SolidVertex, rgba)};
            vertexInput.vertexAttributeDescriptionCount = 2;
        } else if (vertices == VertexFormat::uniform) {
            binding.stride = sizeof(LocalPosition);
            vertexInput.vertexAttributeDescriptionCount = 1;
        } else if (vertices == VertexFormat::glyph) {
            binding = {0, sizeof(GlyphInstance), VK_VERTEX_INPUT_RATE_INSTANCE};
            attributes[1] = {1, 0, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(GlyphInstance, u0)};
            attributes[2] = {2, 0, VK_FORMAT_R8G8B8A8_UNORM, offsetof(GlyphInstance, rgba)};
            attributes[3] = {3, 0, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(GlyphInstance, offsets)};
            attributes[4] = {4, 0, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(GlyphInstance, offsets) + 16};
            attributes[5] = {5, 0, VK_FORMAT_R32_SFLOAT, offsetof(GlyphInstance, scale)};
            vertexInput.vertexAttributeDescriptionCount = 6;
        }
        vertexInput.pVertexAttributeDescriptions = attributes.data();
    }
    auto assembly = vkInfo<VkPipelineInputAssemblyStateCreateInfo>(
        VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO);
    assembly.topology = rasterOverlay ? VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP
        : VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    auto viewport = vkInfo<VkPipelineViewportStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO);
    viewport.viewportCount = 1;
    viewport.scissorCount = 1;
    auto raster = vkInfo<VkPipelineRasterizationStateCreateInfo>(
        VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO);
    raster.polygonMode = VK_POLYGON_MODE_FILL;
    raster.lineWidth = 1.0F;
    auto multisample = vkInfo<VkPipelineMultisampleStateCreateInfo>(
        VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO);
    multisample.rasterizationSamples = samples_;
    auto depth = vkInfo<VkPipelineDepthStencilStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO);
    // Terrain in front of a mooring chain hides it. The chain never hides terrain.
    depth.depthTestEnable = terrain || reliefFill || chain;
    depth.depthWriteEnable = terrain || reliefChartFill;
    depth.depthCompareOp = reliefChartFill || chain ? VK_COMPARE_OP_LESS_OR_EQUAL :
                          reliefFill ? VK_COMPARE_OP_EQUAL : VK_COMPARE_OP_LESS;
    VkPipelineColorBlendAttachmentState attachment{};
    attachment.blendEnable = VK_TRUE;
    attachment.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
    attachment.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    attachment.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
    attachment.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    if (terrainShade) {
        attachment.srcColorBlendFactor = VK_BLEND_FACTOR_DST_COLOR;
        attachment.dstColorBlendFactor = VK_BLEND_FACTOR_ZERO;
        attachment.srcAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
        attachment.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
    }
    attachment.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                                VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
    auto blend = vkInfo<VkPipelineColorBlendStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO);
    blend.attachmentCount = 1;
    blend.pAttachments = &attachment;
    const std::array states{VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    auto dynamic = vkInfo<VkPipelineDynamicStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO);
    dynamic.dynamicStateCount = static_cast<std::uint32_t>(states.size());
    dynamic.pDynamicStates = states.data();
    auto pipeline = vkInfo<VkGraphicsPipelineCreateInfo>(VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO);
    pipeline.stageCount = static_cast<std::uint32_t>(stages.size());
    pipeline.pStages = stages.data();
    pipeline.pVertexInputState = &vertexInput;
    pipeline.pInputAssemblyState = &assembly;
    pipeline.pViewportState = &viewport;
    pipeline.pRasterizationState = &raster;
    pipeline.pMultisampleState = &multisample;
    pipeline.pDepthStencilState = depthFormat_ != VK_FORMAT_UNDEFINED ? &depth : nullptr;
    pipeline.pColorBlendState = &blend;
    pipeline.pDynamicState = &dynamic;
    pipeline.layout = terrain ? terrainLayout_ : chain ? mooringChainLayout_ : radar ? radarLayout_ : night ? nightLayout_ :
                      rasterOverlay ? rasterLayout_ : pipelineLayout_;
    pipeline.renderPass = renderPass_;
    check(vkCreateGraphicsPipelines(device_, VK_NULL_HANDLE, 1, &pipeline, nullptr, &output),
          "Vulkan chart pipeline creation");
    terrain_trace::duration("vulkan_graphics_pipeline_creation", started, {}, static_cast<int>(pass));
}

void Renderer::Impl::destroyFramebuffers() {
    for (auto& image : images_) {
        vkDestroyFramebuffer(device_, image.framebuffer, nullptr);
        image.framebuffer = {};
    }
    destroyAttachment(multisampleColor_);
    destroyAttachment(depth_);
}

void Renderer::Impl::destroyImages() {
    destroyFramebuffers();
    for (auto& image : images_) {
        vkDestroySemaphore(device_, image.presentReady, nullptr);
        vkDestroyImageView(device_, image.view, nullptr);
    }
    images_.clear();
    vkDestroySwapchainKHR(device_, swapchain_, nullptr);
    swapchain_ = {};
}

bool Renderer::Impl::prepareDrawable() {
    if (!swapchainDirty_ || (SDL_GetWindowFlags(window_) & SDL_WINDOW_MINIMIZED)) return false;
    int drawableWidth{}, drawableHeight{};
    SDL_Vulkan_GetDrawableSize(window_, &drawableWidth, &drawableHeight);
    return drawableWidth > 0 && drawableHeight > 0 &&
        recreateSwapchain(drawableWidth, drawableHeight);
}

bool Renderer::Impl::recreateSwapchain(int width, int height) {
    const terrain_trace::Scope preparation("vulkan_swapchain_preparation");
#if CHART_API_RECYCLE_GPU_MEMORY
    // The multisample and depth images matter more than idle memory.
    idleMemory_.trim(device_, 0);
#endif
    VkSurfaceCapabilitiesKHR capabilities{};
    check(vkGetPhysicalDeviceSurfaceCapabilitiesKHR(physical_, surface_, &capabilities),
          "Vulkan surface capabilities query");
    auto extent = capabilities.currentExtent;
    if (extent.width == std::numeric_limits<std::uint32_t>::max()) {
        extent.width = std::clamp(static_cast<std::uint32_t>(width), capabilities.minImageExtent.width,
                                  capabilities.maxImageExtent.width);
        extent.height = std::clamp(static_cast<std::uint32_t>(height), capabilities.minImageExtent.height,
                                   capabilities.maxImageExtent.height);
    }
    if (extent.width == 0 || extent.height == 0) {
        return false;
    }
    if (swapchain_) {
        check(vkDeviceWaitIdle(device_), "Vulkan swapchain retirement");
        completedSerial_ = serial_;
        destroyFramebuffers();
        destroyImages();
    }
    const auto surfaceFormat = selectFormat(surfaceFormats(physical_, surface_));
    auto info = vkInfo<VkSwapchainCreateInfoKHR>(VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR);
    info.surface = surface_;
    info.minImageCount = capabilities.minImageCount + 1;
    if (capabilities.maxImageCount != 0) {
        info.minImageCount = std::min(info.minImageCount, capabilities.maxImageCount);
    }
    info.imageFormat = surfaceFormat.format;
    info.imageColorSpace = surfaceFormat.colorSpace;
    info.imageExtent = extent;
    info.imageArrayLayers = 1;
    info.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    snapshotSupported_ = (capabilities.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_SRC_BIT) &&
                         surfaceFormat.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR &&
                         snapshotFormat(surfaceFormat.format);
    if (snapshotSupported_) {
        info.imageUsage |= VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    }
    const std::array queueIndices{queues_.graphics, queues_.present};
    if (queueIndices[0] != queueIndices[1]) {
        info.imageSharingMode = VK_SHARING_MODE_CONCURRENT;
        info.queueFamilyIndexCount = static_cast<std::uint32_t>(queueIndices.size());
        info.pQueueFamilyIndices = queueIndices.data();
    }
    info.preTransform = capabilities.currentTransform;
    for (auto alpha : {VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR, VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR,
                       VK_COMPOSITE_ALPHA_POST_MULTIPLIED_BIT_KHR, VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR}) {
        if (capabilities.supportedCompositeAlpha & alpha) {
            info.compositeAlpha = alpha;
            break;
        }
    }
    info.presentMode = VK_PRESENT_MODE_FIFO_KHR;
    if (options_.mailbox) {
        const auto modes = enumerate<VkPresentModeKHR>([&](auto* count, auto* values) {
            return vkGetPhysicalDeviceSurfacePresentModesKHR(physical_, surface_, count, values);
        }, "Vulkan present mode query");
        if (std::ranges::find(modes, VK_PRESENT_MODE_MAILBOX_KHR) != modes.end()) {
            info.presentMode = VK_PRESENT_MODE_MAILBOX_KHR;
        } else if (!mailboxReported_) {
            std::clog << "Vulkan mailbox presentation unavailable; using FIFO\n";
            mailboxReported_ = true;
        }
    }
    info.clipped = VK_TRUE;
    const auto result = vkCreateSwapchainKHR(device_, &info, nullptr, &swapchain_);
    if (result == VK_ERROR_OUT_OF_DATE_KHR) {
        return false;
    }
    check(result, "Vulkan swapchain creation");
    format_ = surfaceFormat.format;
    extent_ = extent;
    chooseAttachments();
    createImages();
    createFramebuffers();
    swapchainDirty_ = false;
    return true;
}

void Renderer::Impl::chooseAttachments() {
    auto samples = sampleCount(format_, extent_);
    auto depth = depthFormat(samples, extent_);
    if (depth == VK_FORMAT_UNDEFINED && samples != VK_SAMPLE_COUNT_1_BIT) {
        depth = depthFormat(VK_SAMPLE_COUNT_1_BIT, extent_);
        if (depth != VK_FORMAT_UNDEFINED) samples = VK_SAMPLE_COUNT_1_BIT;
    }
    if (!renderPass_ || pipelineFormat_ != format_ || samples != samples_ || depth != depthFormat_) {
        samples_ = samples;
        depthFormat_ = depth;
        createPipeline(format_);
    }
}

bool Renderer::Impl::createAttachment(AttachmentImage& attachment, VkFormat format, VkImageUsageFlags usage,
                                      VkImageAspectFlags aspect) {
    const auto available = [](VkResult result, const char* operation) {
        if (gpuMemoryExhausted(result)) {
            return false;
        }
        check(result, operation);
        return true;
    };
    auto image = vkInfo<VkImageCreateInfo>(VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO);
    image.imageType = VK_IMAGE_TYPE_2D;
    image.format = format;
    image.extent = {extent_.width, extent_.height, 1};
    image.mipLevels = 1;
    image.arrayLayers = 1;
    image.samples = samples_;
    image.tiling = VK_IMAGE_TILING_OPTIMAL;
    image.usage = usage | VK_IMAGE_USAGE_TRANSIENT_ATTACHMENT_BIT;
    image.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    if (!available(vkCreateImage(device_, &image, nullptr, &attachment.image),
                   "Vulkan transient chart image creation")) {
        return false;
    }

    VkMemoryRequirements requirements{};
    vkGetImageMemoryRequirements(device_, attachment.image, &requirements);
    auto type = memoryType(requirements.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT |
                                                        VK_MEMORY_PROPERTY_LAZILY_ALLOCATED_BIT);
    if (!type) {
        type = memoryType(requirements.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    }
    if (!type) {
        return false;
    }
    auto allocation = vkInfo<VkMemoryAllocateInfo>(VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO);
    allocation.allocationSize = requirements.size;
    allocation.memoryTypeIndex = *type;
    try {
        // Multisampling is optional. Leave the same managed headroom as
        // basemap work for authoritative chart coverage and fallback terrain.
        const auto priority = samples_ == VK_SAMPLE_COUNT_1_BIT ? currentJobPriority() : Priority::visibleBasemap;
        attachment.reservation = reserveGpu(options_, ResourceKind::gpuOther, requirements.size, priority);
    } catch (const GpuBudgetExceeded&) {
        return false;
    }
    if (!available(vkAllocateMemory(device_, &allocation, nullptr, &attachment.memory),
                   "Vulkan transient chart allocation")) {
        return false;
    }
    attachment.bytes = requirements.size;
    if (!available(vkBindImageMemory(device_, attachment.image, attachment.memory, 0),
                   "Vulkan transient chart memory binding")) {
        return false;
    }

    auto view = vkInfo<VkImageViewCreateInfo>(VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO);
    view.image = attachment.image;
    view.viewType = VK_IMAGE_VIEW_TYPE_2D;
    view.format = format;
    view.subresourceRange = {aspect, 0, 1, 0, 1};
    return available(vkCreateImageView(device_, &view, nullptr, &attachment.view),
                     "Vulkan transient chart image view creation");
}

void Renderer::Impl::destroyAttachment(AttachmentImage& attachment) {
    vkDestroyImageView(device_, attachment.view, nullptr);
    vkDestroyImage(device_, attachment.image, nullptr);
    vkFreeMemory(device_, attachment.memory, nullptr);
    attachment = {};
}

void Renderer::Impl::createImages() {
    const auto handles = enumerate<VkImage>([&](auto* count, auto* values) {
        return vkGetSwapchainImagesKHR(device_, swapchain_, count, values);
    }, "Vulkan swapchain image query");
    images_.resize(handles.size());
    for (std::size_t index = 0; index < handles.size(); ++index) {
        auto& entry = images_[index];
        entry.image = handles[index];
        auto view = vkInfo<VkImageViewCreateInfo>(VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO);
        view.image = entry.image;
        view.viewType = VK_IMAGE_VIEW_TYPE_2D;
        view.format = format_;
        view.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        check(vkCreateImageView(device_, &view, nullptr, &entry.view), "Vulkan chart image view creation");
        const auto semaphore = vkInfo<VkSemaphoreCreateInfo>(VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO);
        // Reacquiring this image also retires the presentation queue's wait on its semaphore.
        check(vkCreateSemaphore(device_, &semaphore, nullptr, &entry.presentReady),
              "Vulkan present-ready semaphore creation");
    }
}

void Renderer::Impl::createFramebuffers() {
    const auto configuredSamples = samples_;
    const auto configuredDepth = depthFormat_;
    const auto useSingleSample = [&] {
        destroyAttachment(multisampleColor_);
        samples_ = VK_SAMPLE_COUNT_1_BIT;
        if (depthFormat_ != VK_FORMAT_UNDEFINED) depthFormat_ = depthFormat(samples_, extent_);
    };
    const auto attachDepth = [&] {
        if (createAttachment(depth_, depthFormat_, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT,
                             VK_IMAGE_ASPECT_DEPTH_BIT)) return true;
        destroyAttachment(depth_);
        return false;
    };
    if (samples_ != VK_SAMPLE_COUNT_1_BIT &&
        !createAttachment(multisampleColor_, format_, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, VK_IMAGE_ASPECT_COLOR_BIT)) {
        useSingleSample();
    }
    if (depthFormat_ != VK_FORMAT_UNDEFINED && !attachDepth()) {
        const bool multisampled = samples_ != VK_SAMPLE_COUNT_1_BIT;
        if (multisampled) useSingleSample();
        if (!multisampled || depthFormat_ == VK_FORMAT_UNDEFINED || !attachDepth()) {
            depthFormat_ = VK_FORMAT_UNDEFINED;
            std::clog << "Vulkan relief depth attachment unavailable\n";
        }
    }
    if (depthFormat_ != configuredDepth) selectedView_.reset();
    if (samples_ != configuredSamples || depthFormat_ != configuredDepth) createPipeline(format_);
    for (auto& entry : images_) {
        const bool multisampled = samples_ != VK_SAMPLE_COUNT_1_BIT;
        const bool hasDepth = depthFormat_ != VK_FORMAT_UNDEFINED;
        const std::array attachments{multisampled ? multisampleColor_.view : entry.view,
                                     multisampled ? entry.view : depth_.view, depth_.view};
        auto framebuffer = vkInfo<VkFramebufferCreateInfo>(VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO);
        framebuffer.renderPass = renderPass_;
        framebuffer.attachmentCount = 1U + multisampled + hasDepth;
        framebuffer.pAttachments = attachments.data();
        framebuffer.width = extent_.width;
        framebuffer.height = extent_.height;
        framebuffer.layers = 1;
        check(vkCreateFramebuffer(device_, &framebuffer, nullptr, &entry.framebuffer),
              "Vulkan framebuffer creation");
    }
}

std::optional<std::uint32_t> Renderer::Impl::memoryType(std::uint32_t allowed,
                                                       VkMemoryPropertyFlags flags) const {
    for (std::uint32_t type = 0; type < memoryProperties_.memoryTypeCount; ++type) {
        if ((allowed & (1U << type)) && (memoryProperties_.memoryTypes[type].propertyFlags & flags) == flags) {
            return type;
        }
    }
    return std::nullopt;
}

#if CHART_API_RECYCLE_GPU_MEMORY
IdleGpuMemory::Block Renderer::Impl::allocateMemory(const VkMemoryAllocateInfo& info, bool mapped,
                                                    const char* operation) const {
    if (const auto block = idleMemory_.take(info.allocationSize, info.memoryTypeIndex, mapped)) return *block;
    // Idle memory has no reservation. It may use only what the budget has left.
    if (options_.resources) idleMemory_.trim(device_, gpuUploadHeadroom());
    IdleGpuMemory::Block block{{}, info.allocationSize, info.memoryTypeIndex};
    auto result = vkAllocateMemory(device_, &info, nullptr, &block.memory);
    if (gpuMemoryExhausted(result) && !idleMemory_.empty()) {
        idleMemory_.trim(device_, 0);
        result = vkAllocateMemory(device_, &info, nullptr, &block.memory);
    }
    checkGpuAllocation(result, operation);
    if (mapped) {
        void* address{};
        result = vkMapMemory(device_, block.memory, 0, VK_WHOLE_SIZE, 0, &address);
        if (result != VK_SUCCESS) vkFreeMemory(device_, block.memory, nullptr);
        checkGpuAllocation(result, "Vulkan chart memory mapping");
        block.mapped = static_cast<std::byte*>(address);
    }
    return block;
}
#endif

void Renderer::Impl::createBuffer(Buffer& target, VkDeviceSize capacity, BufferPurpose purpose, Priority priority) const {
    Buffer buffer;
    buffer.device = device_;
    auto info = vkInfo<VkBufferCreateInfo>(VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO);
    info.size = capacity;
    switch (purpose) {
    case BufferPurpose::geometry:
        info.usage = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        break;
    case BufferPurpose::radar:
        info.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
        break;
    case BufferPurpose::overlay:
        info.usage = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT;
        break;
    case BufferPurpose::terrainIndex:
        info.usage = VK_BUFFER_USAGE_INDEX_BUFFER_BIT;
        break;
    case BufferPurpose::upload:
        info.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
        break;
    case BufferPurpose::readback:
        info.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        break;
    case BufferPurpose::uniform:
        info.usage = VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT;
        break;
    }
    checkGpuAllocation(vkCreateBuffer(device_, &info, nullptr, &buffer.buffer), "Vulkan chart buffer creation");
    VkMemoryRequirements requirements{};
    vkGetBufferMemoryRequirements(device_, buffer.buffer, &requirements);
    constexpr auto host = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    std::optional<std::uint32_t> type;
    if (purpose == BufferPurpose::readback) {
        type = memoryType(requirements.memoryTypeBits, host | VK_MEMORY_PROPERTY_HOST_CACHED_BIT);
        if (!type) {
            type = memoryType(requirements.memoryTypeBits, host);
        }
    } else if (purpose == BufferPurpose::radar || purpose == BufferPurpose::overlay || purpose == BufferPurpose::terrainIndex ||
               purpose == BufferPurpose::uniform) {
        type = memoryType(requirements.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT | host);
        if (!type) type = memoryType(requirements.memoryTypeBits, host);
    } else if (purpose == BufferPurpose::upload) {
        type = memoryType(requirements.memoryTypeBits, host);
    } else {
        // Pi and other unified-memory GPUs can fill the final buffer without a transfer.
        if (deviceProperties_.deviceType != VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) {
            type = memoryType(requirements.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT | host);
        }
        if (!type) {
            type = memoryType(requirements.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        }
    }
    if (!type) {
        throw std::runtime_error("No usable memory type for a Vulkan chart buffer");
    }
    auto allocate = vkInfo<VkMemoryAllocateInfo>(VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO);
    allocate.allocationSize = requirements.size;
#if CHART_API_RECYCLE_GPU_MEMORY
    allocate.allocationSize = IdleGpuMemory::rounded(requirements.size);
#endif
    allocate.memoryTypeIndex = *type;
    ResourceKind kind = ResourceKind::gpuOther;
    switch (purpose) {
    case BufferPurpose::geometry:
    case BufferPurpose::overlay:
    case BufferPurpose::radar:
    case BufferPurpose::terrainIndex: kind = ResourceKind::gpuGeometry; break;
    case BufferPurpose::upload:
    case BufferPurpose::readback: kind = ResourceKind::gpuStaging; break;
    case BufferPurpose::uniform: break;
    }
    buffer.reservation = reserveGpu(options_, kind, requirements.size, priority);
    const auto flags = memoryProperties_.memoryTypes[*type].propertyFlags;
#if CHART_API_RECYCLE_GPU_MEMORY
    const auto block = allocateMemory(allocate, (flags & host) == host, "Vulkan chart buffer memory allocation");
    buffer.memory = block.memory;
    buffer.mapped = block.mapped;
    buffer.owner = {&idleMemory_, block.bytes, block.type};
    checkGpuAllocation(vkBindBufferMemory(device_, buffer.buffer, buffer.memory, 0), "Vulkan chart buffer memory binding");
#else
    checkGpuAllocation(vkAllocateMemory(device_, &allocate, nullptr, &buffer.memory), "Vulkan chart buffer memory allocation");
    checkGpuAllocation(vkBindBufferMemory(device_, buffer.buffer, buffer.memory, 0), "Vulkan chart buffer memory binding");
    if ((flags & host) == host) {
        void* mapped{};
        checkGpuAllocation(vkMapMemory(device_, buffer.memory, 0, capacity, 0, &mapped), "Vulkan chart memory mapping");
        buffer.mapped = static_cast<std::byte*>(mapped);
    }
#endif
    buffer.capacity = capacity;
    target.swap(buffer);
}

std::unique_ptr<Texture> Renderer::Impl::createTexture(VkExtent2D extent, std::span<const std::uint8_t> rgba,
                                                       const SymbolAtlas* symbols, Priority priority) const {
    if (rgba.size() % 4 != 0 || rgba.size() / 4 != VkDeviceSize{extent.width} * extent.height) {
        throw std::invalid_argument("Invalid Vulkan chart texture pixels");
    }
    auto texture = createWritableTexture(extent, symbols, priority);
    std::memcpy(texture->staging.mapped, rgba.data(), rgba.size());
    return texture;
}

std::unique_ptr<Texture> Renderer::Impl::createWhiteTexture(VkExtent2D extent, const SymbolAtlas& atlas) const {
    if (atlas.opacity.size() != VkDeviceSize{extent.width} * extent.height) {
        throw std::invalid_argument("Invalid opacity of a Vulkan chart texture");
    }
    auto texture = createWritableTexture(extent, &atlas, currentJobPriority());
    auto* pixel = texture->staging.mapped;
    for (const auto opacity : atlas.opacity) {
        const std::array<std::uint8_t, 4> rgba{255, 255, 255, opacity};
        std::memcpy(pixel, rgba.data(), rgba.size());
        pixel += rgba.size();
    }
    return texture;
}

std::unique_ptr<Texture> Renderer::Impl::createWritableTexture(VkExtent2D extent, const SymbolAtlas* symbols,
                                                               Priority priority,
                                                               std::shared_ptr<TextureDescriptorPool> sharedPool,
                                                               std::optional<TerrainTileId> terrainId) const {
    std::optional<terrain_trace::Scope> allocation;
    if (terrainId) allocation.emplace("texture_allocation", terrainId);
    const auto limit = deviceProperties_.limits.maxImageDimension2D;
    if (extent.width == 0 || extent.height == 0 || extent.width > limit || extent.height > limit ||
        static_cast<std::size_t>(extent.width) > std::numeric_limits<std::size_t>::max() / 4 / extent.height) {
        throw std::invalid_argument("Invalid Vulkan chart texture dimensions or pixels");
    }
    auto texture = std::make_unique<Texture>(device_);
    texture->extent = extent;

    auto image = vkInfo<VkImageCreateInfo>(VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO);
    image.imageType = VK_IMAGE_TYPE_2D;
    image.format = textureFormat;
    image.extent = {extent.width, extent.height, 1};
    image.mipLevels = 1;
    image.arrayLayers = 1;
    image.samples = VK_SAMPLE_COUNT_1_BIT;
    image.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    checkGpuAllocation(vkCreateImage(device_, &image, nullptr, &texture->image), "Vulkan chart texture creation");

    VkMemoryRequirements requirements{};
    vkGetImageMemoryRequirements(device_, texture->image, &requirements);
    const auto type = memoryType(requirements.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (!type) {
        throw std::runtime_error("No usable memory type for a Vulkan chart texture");
    }
    auto allocate = vkInfo<VkMemoryAllocateInfo>(VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO);
    allocate.allocationSize = requirements.size;
#if CHART_API_RECYCLE_GPU_MEMORY
    allocate.allocationSize = IdleGpuMemory::rounded(requirements.size);
#endif
    allocate.memoryTypeIndex = *type;
    {
        std::optional<terrain_trace::Scope> reservation;
        if (terrainId) reservation.emplace("gpu_resource_reservation", terrainId);
        texture->reservation = reserveGpu(options_, ResourceKind::gpuTexture, requirements.size, priority);
    }
#if CHART_API_RECYCLE_GPU_MEMORY
    texture->memory = allocateMemory(allocate, false, "Vulkan chart texture memory allocation").memory;
    texture->owner = {&idleMemory_, allocate.allocationSize, allocate.memoryTypeIndex};
#else
    checkGpuAllocation(vkAllocateMemory(device_, &allocate, nullptr, &texture->memory), "Vulkan chart texture memory allocation");
#endif
    checkGpuAllocation(vkBindImageMemory(device_, texture->image, texture->memory, 0), "Vulkan chart texture memory binding");

    auto view = vkInfo<VkImageViewCreateInfo>(VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO);
    view.image = texture->image;
    view.viewType = VK_IMAGE_VIEW_TYPE_2D;
    view.format = textureFormat;
    view.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    checkGpuAllocation(vkCreateImageView(device_, &view, nullptr, &texture->view), "Vulkan chart texture view creation");

    const std::array poolSizes{VkDescriptorPoolSize{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1},
                               VkDescriptorPoolSize{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1}};
    texture->sharedDescriptors = std::move(sharedPool);
    if (!texture->sharedDescriptors) {
        auto pool = vkInfo<VkDescriptorPoolCreateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO);
        pool.maxSets = 1;
        pool.poolSizeCount = symbols ? 2U : 1U;
        pool.pPoolSizes = poolSizes.data();
        checkGpuAllocation(vkCreateDescriptorPool(device_, &pool, nullptr, &texture->descriptors),
                           "Vulkan chart texture descriptor pool creation");
    }
    auto set = vkInfo<VkDescriptorSetAllocateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO);
    set.descriptorPool = texture->sharedDescriptors ? texture->sharedDescriptors->handle : texture->descriptors;
    set.descriptorSetCount = 1;
    set.pSetLayouts = symbols ? &symbolDescriptors_ : &textureDescriptors_;
    const auto allocated = vkAllocateDescriptorSets(device_, &set, &texture->descriptor);
    if (allocated == VK_ERROR_OUT_OF_POOL_MEMORY || allocated == VK_ERROR_FRAGMENTED_POOL) {
        throw GpuBudgetExceeded("Vulkan chart texture descriptor allocation");
    }
    checkGpuAllocation(allocated, "Vulkan chart texture descriptor allocation");
    const VkDescriptorImageInfo descriptor{textureSampler_, texture->view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    std::array<VkWriteDescriptorSet, 2> writes{};
    writes[0] = vkInfo<VkWriteDescriptorSet>(VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET);
    writes[0].dstSet = texture->descriptor;
    writes[0].dstBinding = 0;
    writes[0].descriptorCount = 1;
    writes[0].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    writes[0].pImageInfo = &descriptor;
    VkDescriptorBufferInfo palette{};
    if (symbols) {
        // Matches the std140 Palette block in chart.vert and chart.frag.
        struct ShaderPalette {
            std::array<std::uint32_t, paletteTokenCount> colors{};
            std::array<float, 4> uv{}, sizeAndRepeat{}, inkAndShift{};
        } data;
        static_assert(sizeof(data) == 67 * 16);
        auto& colors = data.colors;
        for (std::uint32_t index = 0; index < colors.size(); ++index) {
            colors[index] = index < symbols->palette.size() ? symbols->palette[index] : paletteToken(index);
        }
        colors[worldCoastlinePaletteIndex] = worldCoastlineColor(symbols->background);
        const auto& pattern = symbols->waterPattern;
        texture->waterPattern = pattern;
        data.uv = pattern.uv;
        data.sizeAndRepeat = {pattern.glyphSize[0], pattern.glyphSize[1], pattern.repeat[0], pattern.repeat[1]};
        const auto channel = [&](unsigned shift) { return static_cast<float>((pattern.ink >> shift) & 255U) / 255; };
        data.inkAndShift = {channel(0), channel(8), channel(16), pattern.rowShift};
        createBuffer(texture->palette, sizeof(data), BufferPurpose::uniform, priority);
        if (!texture->palette.mapped) throw std::runtime_error("No host-visible memory for the Vulkan palette");
        std::memcpy(texture->palette.mapped, &data, sizeof(data));
        palette = {texture->palette.buffer, 0, sizeof(data)};
        writes[1] = vkInfo<VkWriteDescriptorSet>(VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET);
        writes[1].dstSet = texture->descriptor;
        writes[1].dstBinding = 1;
        writes[1].descriptorCount = 1;
        writes[1].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
        writes[1].pBufferInfo = &palette;
    }
    {
        std::optional<terrain_trace::Scope> descriptorUpdate;
        if (terrainId) descriptorUpdate.emplace("gpu_descriptor_update", terrainId);
        vkUpdateDescriptorSets(device_, symbols ? 2U : 1U, writes.data(), 0, nullptr);
    }

    allocation.reset();
    std::optional<terrain_trace::Scope> staging;
    if (terrainId) staging.emplace("staging_allocation", terrainId);
    createBuffer(texture->staging, VkDeviceSize{extent.width} * extent.height * 4, BufferPurpose::upload, priority);
    return texture;
}

} // namespace chart
