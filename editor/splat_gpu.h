/**
 * @file editor/splat_gpu.h
 * @brief GPU compute path for the Gaussian-splat render option (editor/splat.h).
 *
 * The SDL3 host's Vulkan backend (field/backend/vulkan_backend.h) only owns
 * the layer textures/quad pipelines, so this file — part of the editor host,
 * NOT of the field submodule — builds its own compute pipeline on top of the
 * same device and records into the same per-frame command buffer:
 *
 *   renderer_begin_frame ──► upload dirty layers ──► splat_gpu_frame():
 *     uploads the CPU-built screen-space splat list (editor/splat.h:
 *     affine iso projection + single-axis depth sort + 16×16 tile bucketing)
 *     into per-frame-in-flight SSBOs, then dispatches one 16×16-tile
 *     workgroup per tile (shaders/splat.comp). Each workgroup composites its
 *     tile's splats front-to-back:  C = Σ Tᵢ αᵢ cᵢ,  αᵢ(p) = σᵢ·exp(-½ dᵀΣ'⁻¹d),
 *     early-out at alpha saturation, writing premultiplied rgba8 to a storage
 *     image. The shader clips to the viewport via the SN stencil texture
 *     (renderer layer slot 5) so panels drawn over the viewport are untouched.
 *   ──► renderer_begin_render ──► renderer_draw_layer(BG/NG) ──► splat_gpu_draw():
 *     fullscreen quad sampling the splat image with premultiplied-alpha
 *     blending, drawn between NG and FG (hover highlight stays on top).
 *
 * Only compiled for the Vulkan backend (LOOM_RENDERER_VULKAN); the OpenGL 3.3
 * backend has no compute path, so there (and in --headless) the viewport
 * rasterizes the same splats on the CPU into the NG layer.
 */
#pragma once

#if defined(LOOM_RENDERER_VULKAN)

#include "splat.h"

/* SPIR-V compiled at build time by glslangValidator (CMakeLists.txt);
 * #embed paths are relative to this file. */
static const char splat_comp_spv_data[] = {
    #embed "../shaders/splat.comp.spv"
    , 0
};
static const uint32_t* splat_comp_spv = (const uint32_t*)splat_comp_spv_data;
static const size_t  splat_comp_spv_len = sizeof(splat_comp_spv_data);
static const char splat_vert_spv_data[] = {
    #embed "../shaders/splat.vert.spv"
    , 0
};
static const uint32_t* splat_vert_spv = (const uint32_t*)splat_vert_spv_data;
static const size_t  splat_vert_spv_len = sizeof(splat_vert_spv_data);
static const char splat_frag_spv_data[] = {
    #embed "../shaders/splat.frag.spv"
    , 0
};
static const uint32_t* splat_frag_spv = (const uint32_t*)splat_frag_spv_data;
static const size_t  splat_frag_spv_len = sizeof(splat_frag_spv_data);

/** @brief Push constants — must match the PC block in shaders/splat.comp. */
typedef struct {
    uint32_t frame_w, frame_h;
    uint32_t grid_x, grid_y;
    int32_t  vp_l, vp_t, vp_r, vp_b;
    uint32_t vp_node;
    uint32_t ntiles;   /* tile count; the index lists start at raw[2*ntiles] */
} SplatPush;

/** @brief Editor-owned splat GPU state (created on the backend's device). */
typedef struct {
    bool     ok;
    bool     image_ready;   ///< a dispatch has run since the last resize
    bool     logged;        ///< one-time dispatch log printed
    int      image_layout;  ///< 0 = undefined, 1 = general, 2 = shader-read-only
    uint32_t w, h;

    /* compute */
    VkDescriptorSetLayout dsl;
    VkPipelineLayout      compute_layout;
    VkPipeline            compute_pipeline;
    VkDescriptorPool      pool;
    VkDescriptorSet       sets[VK_MAX_FRAMES_IN_FLIGHT];

    /* per-frame-in-flight upload buffers (persistently mapped):
     * splat_buf = proj array (SplatProj each), data_buf = tiles then indices */
    VkBuffer     splat_buf[VK_MAX_FRAMES_IN_FLIGHT];
    VkDeviceMemory splat_mem[VK_MAX_FRAMES_IN_FLIGHT];
    void*        splat_map[VK_MAX_FRAMES_IN_FLIGHT];
    VkBuffer     data_buf[VK_MAX_FRAMES_IN_FLIGHT];
    VkDeviceMemory data_mem[VK_MAX_FRAMES_IN_FLIGHT];
    void*        data_map[VK_MAX_FRAMES_IN_FLIGHT];
    VkDeviceSize splat_cap, data_cap;   /* bytes */

    /* splat output: storage image, also sampled by the overlay pass */
    VkImage        out_image;
    VkDeviceMemory out_mem;
    VkImageView    out_view;
    VkSampler      out_sampler;

    /* overlay graphics pipeline (fullscreen quad, premultiplied blend) */
    VkDescriptorSetLayout draw_dsl;
    VkPipelineLayout      overlay_layout;
    VkPipeline            overlay_pipeline;
    VkDescriptorSet       draw_set;
} SplatGpu;

/** @brief Create a host-visible, persistently mapped SSBO. Recreates in place. */
static bool splat_gpu_create_buffer(RendererContext* restrict ctx, VkDeviceSize size,
                                    VkBuffer* buf, VkDeviceMemory* mem, void** mapped) {
    if (*mem) {
        if (*mapped) vkUnmapMemory(ctx->device, *mem);
        vkDestroyBuffer(ctx->device, *buf, nullptr);
        vkFreeMemory(ctx->device, *mem, nullptr);
        *buf = VK_NULL_HANDLE;
        *mem = VK_NULL_HANDLE;
        *mapped = nullptr;
    }
    VkBufferCreateInfo bi = {
        .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
        .size = size,
        .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
        .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
    };
    if (vkCreateBuffer(ctx->device, &bi, nullptr, buf) != VK_SUCCESS) return false;
    VkMemoryRequirements mr;
    vkGetBufferMemoryRequirements(ctx->device, *buf, &mr);
    VkMemoryAllocateInfo ai = {
        .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
        .allocationSize = mr.size,
        .memoryTypeIndex = vk_find_memory_type(ctx->physical_device, mr.memoryTypeBits,
                                                VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                                VK_MEMORY_PROPERTY_HOST_COHERENT_BIT),
    };
    if (ai.memoryTypeIndex == UINT32_MAX) return false;
    if (vkAllocateMemory(ctx->device, &ai, nullptr, mem) != VK_SUCCESS) return false;
    vkBindBufferMemory(ctx->device, *buf, *mem, 0);
    if (vkMapMemory(ctx->device, *mem, 0, size, 0, mapped) != VK_SUCCESS) return false;
    return true;
}

/** @brief (Re)create the rgba8 storage image sampled by the overlay pass. */
static bool splat_gpu_create_image(SplatGpu* restrict g, RendererContext* restrict ctx,
                                    uint32_t w, uint32_t h) {
    if (g->out_image) {
        vkDestroySampler(ctx->device, g->out_sampler, nullptr);
        vkDestroyImageView(ctx->device, g->out_view, nullptr);
        vkDestroyImage(ctx->device, g->out_image, nullptr);
        vkFreeMemory(ctx->device, g->out_mem, nullptr);
        g->out_image = VK_NULL_HANDLE;
        g->out_mem = VK_NULL_HANDLE;
    }
    VkImageCreateInfo ii = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
        .imageType = VK_IMAGE_TYPE_2D,
        .format = VK_FORMAT_R8G8B8A8_UNORM,
        .extent = { w, h, 1 },
        .mipLevels = 1,
        .arrayLayers = 1,
        .samples = VK_SAMPLE_COUNT_1_BIT,
        .tiling = VK_IMAGE_TILING_OPTIMAL,
        .usage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
        .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
        .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
    };
    if (vkCreateImage(ctx->device, &ii, nullptr, &g->out_image) != VK_SUCCESS) return false;
    VkMemoryRequirements mr;
    vkGetImageMemoryRequirements(ctx->device, g->out_image, &mr);
    VkMemoryAllocateInfo ai = {
        .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
        .allocationSize = mr.size,
        .memoryTypeIndex = vk_find_memory_type(ctx->physical_device, mr.memoryTypeBits,
                                                VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT),
    };
    if (ai.memoryTypeIndex == UINT32_MAX) return false;
    if (vkAllocateMemory(ctx->device, &ai, nullptr, &g->out_mem) != VK_SUCCESS) return false;
    vkBindImageMemory(ctx->device, g->out_image, g->out_mem, 0);
    VkImageViewCreateInfo vi = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
        .image = g->out_image,
        .viewType = VK_IMAGE_VIEW_TYPE_2D,
        .format = VK_FORMAT_R8G8B8A8_UNORM,
        .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 },
    };
    if (vkCreateImageView(ctx->device, &vi, nullptr, &g->out_view) != VK_SUCCESS) return false;
    VkSamplerCreateInfo si = {
        .sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
        .magFilter = VK_FILTER_NEAREST,
        .minFilter = VK_FILTER_NEAREST,
        .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
        .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
        .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
    };
    if (vkCreateSampler(ctx->device, &si, nullptr, &g->out_sampler) != VK_SUCCESS) return false;
    g->w = w;
    g->h = h;
    g->image_layout = 0;
    return true;
}

/** @brief Write one frame's compute descriptor set. */
static void splat_gpu_write_set(SplatGpu* restrict g, RendererContext* restrict ctx, int f) {
    VkDescriptorBufferInfo bi[2] = {
        { g->splat_buf[f], 0, g->splat_cap },
        { g->data_buf[f],  0, g->data_cap  },
    };
    VkDescriptorImageInfo out_ii = { VK_NULL_HANDLE, g->out_view, VK_IMAGE_LAYOUT_GENERAL };
    VkDescriptorImageInfo sn_ii  = { ctx->layers[SN].sampler, ctx->layers[SN].view,
                                    VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
    VkWriteDescriptorSet w[4] = {
        { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = g->sets[f],
          .dstBinding = 0, .descriptorCount = 1,
          .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &bi[0] },
        { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = g->sets[f],
          .dstBinding = 1, .descriptorCount = 1,
          .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &bi[1] },
        { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = g->sets[f],
          .dstBinding = 2, .descriptorCount = 1,
          .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, .pImageInfo = &out_ii },
        { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = g->sets[f],
          .dstBinding = 3, .descriptorCount = 1,
          .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &sn_ii },
    };
    vkUpdateDescriptorSets(ctx->device, 4, w, 0, nullptr);
}

/** @brief Write the overlay pass's descriptor set (samples the splat image). */
static void splat_gpu_write_draw_set(SplatGpu* restrict g, RendererContext* restrict ctx) {
    VkDescriptorImageInfo ii = { g->out_sampler, g->out_view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
    VkWriteDescriptorSet w = {
        .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = g->draw_set,
        .dstBinding = 0, .descriptorCount = 1,
        .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &ii,
    };
    vkUpdateDescriptorSets(ctx->device, 1, &w, 0, nullptr);
}

/** @brief Create the splat GPU state on the backend's device. @return false → CPU fallback. */
static bool splat_gpu_init(SplatGpu* restrict g, RendererContext* restrict ctx,
                           uint32_t w, uint32_t h) {
    memset(g, 0, sizeof(*g));
    g->w = w;
    g->h = h;
    VkDevice dev = ctx->device;

    VkDescriptorSetLayoutBinding b[4] = {
        { 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr },
        { 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr },
        { 2, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,  1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr },
        { 3, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr },
    };
    VkDescriptorSetLayoutCreateInfo dl = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .bindingCount = 4, .pBindings = b,
    };
    if (vkCreateDescriptorSetLayout(dev, &dl, nullptr, &g->dsl) != VK_SUCCESS) return false;

    VkPushConstantRange pcr = {
        .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT, .offset = 0, .size = sizeof(SplatPush),
    };
    VkPipelineLayoutCreateInfo pl = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
        .setLayoutCount = 1, .pSetLayouts = &g->dsl,
        .pushConstantRangeCount = 1, .pPushConstantRanges = &pcr,
    };
    if (vkCreatePipelineLayout(dev, &pl, nullptr, &g->compute_layout) != VK_SUCCESS) return false;

    VkShaderModule cs = vk_create_shader_module(dev, splat_comp_spv, splat_comp_spv_len);
    VkPipelineShaderStageCreateInfo stage = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
        .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = cs, .pName = "main",
    };
    VkComputePipelineCreateInfo cp = {
        .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
        .stage = stage, .layout = g->compute_layout,
    };
    VkResult r = vkCreateComputePipelines(dev, VK_NULL_HANDLE, 1, &cp, nullptr, &g->compute_pipeline);
    vkDestroyShaderModule(dev, cs, nullptr);
    if (r != VK_SUCCESS) {
        fprintf(stderr, "[splat] compute pipeline creation failed\n");
        return false;
    }

    VkDescriptorPoolSize ps[3] = {
        { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 2 * VK_MAX_FRAMES_IN_FLIGHT },
        { VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, VK_MAX_FRAMES_IN_FLIGHT },
        { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, VK_MAX_FRAMES_IN_FLIGHT + 1 },
    };
    VkDescriptorPoolCreateInfo dp = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
        .maxSets = VK_MAX_FRAMES_IN_FLIGHT + 1,
        .poolSizeCount = 3, .pPoolSizes = ps,
    };
    if (vkCreateDescriptorPool(dev, &dp, nullptr, &g->pool) != VK_SUCCESS) return false;

    if (!splat_gpu_create_image(g, ctx, w, h)) return false;

    g->splat_cap = 1u << 20;
    g->data_cap  = 1u << 18;
    bool bok = true;
    for (int f = 0; f < VK_MAX_FRAMES_IN_FLIGHT; ++f) {
        bok &= splat_gpu_create_buffer(ctx, g->splat_cap, &g->splat_buf[f], &g->splat_mem[f], &g->splat_map[f]);
        bok &= splat_gpu_create_buffer(ctx, g->data_cap,  &g->data_buf[f],  &g->data_mem[f],  &g->data_map[f]);
    }
    if (!bok) return false;

    {
        VkDescriptorSetLayout layouts[VK_MAX_FRAMES_IN_FLIGHT];
        for (int f = 0; f < VK_MAX_FRAMES_IN_FLIGHT; ++f) layouts[f] = g->dsl;
        VkDescriptorSetAllocateInfo sa = {
            .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
            .descriptorPool = g->pool,
            .descriptorSetCount = VK_MAX_FRAMES_IN_FLIGHT,
            .pSetLayouts = layouts,
        };
        if (vkAllocateDescriptorSets(dev, &sa, g->sets) != VK_SUCCESS) return false;
    }
    for (int f = 0; f < VK_MAX_FRAMES_IN_FLIGHT; ++f)
        splat_gpu_write_set(g, ctx, f);

    /* --- overlay graphics pipeline (premultiplied-alpha textured quad) --- */
    VkDescriptorSetLayoutBinding db = {
        0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr,
    };
    VkDescriptorSetLayoutCreateInfo ddl = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .bindingCount = 1, .pBindings = &db,
    };
    if (vkCreateDescriptorSetLayout(dev, &ddl, nullptr, &g->draw_dsl) != VK_SUCCESS) return false;
    VkPipelineLayoutCreateInfo opl = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
        .setLayoutCount = 1, .pSetLayouts = &g->draw_dsl,
    };
    if (vkCreatePipelineLayout(dev, &opl, nullptr, &g->overlay_layout) != VK_SUCCESS) return false;
    {
        VkDescriptorSetAllocateInfo sa = {
            .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
            .descriptorPool = g->pool, .descriptorSetCount = 1, .pSetLayouts = &g->draw_dsl,
        };
        if (vkAllocateDescriptorSets(dev, &sa, &g->draw_set) != VK_SUCCESS) return false;
    }
    splat_gpu_write_draw_set(g, ctx);

    VkShaderModule vs = vk_create_shader_module(dev, splat_vert_spv, splat_vert_spv_len);
    VkShaderModule fs = vk_create_shader_module(dev, splat_frag_spv, splat_frag_spv_len);
    VkPipelineShaderStageCreateInfo stages[2] = {
        { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
          .stage = VK_SHADER_STAGE_VERTEX_BIT, .module = vs, .pName = "main" },
        { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
          .stage = VK_SHADER_STAGE_FRAGMENT_BIT, .module = fs, .pName = "main" },
    };
    VkVertexInputBindingDescription bind_desc = {
        .binding = 0, .stride = 4 * sizeof(float), .inputRate = VK_VERTEX_INPUT_RATE_VERTEX,
    };
    VkVertexInputAttributeDescription attr[2] = {
        { .location = 0, .binding = 0, .format = VK_FORMAT_R32G32_SFLOAT, .offset = 0 },
        { .location = 1, .binding = 0, .format = VK_FORMAT_R32G32_SFLOAT, .offset = 2 * sizeof(float) },
    };
    VkPipelineVertexInputStateCreateInfo vi = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO,
        .vertexBindingDescriptionCount = 1, .pVertexBindingDescriptions = &bind_desc,
        .vertexAttributeDescriptionCount = 2, .pVertexAttributeDescriptions = attr,
    };
    VkPipelineInputAssemblyStateCreateInfo ia = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
        .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
    };
    VkPipelineViewportStateCreateInfo vp = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
        .viewportCount = 1, .scissorCount = 1,   /* dynamic */
    };
    VkPipelineRasterizationStateCreateInfo rs = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
        .polygonMode = VK_POLYGON_MODE_FILL,
        .cullMode = VK_CULL_MODE_NONE,
        .lineWidth = 1.0f,
    };
    VkPipelineMultisampleStateCreateInfo ms = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
        .rasterizationSamples = ctx->msaa_samples,
    };
    VkPipelineColorBlendAttachmentState blend = {
        .blendEnable = VK_TRUE,
        .srcColorBlendFactor = VK_BLEND_FACTOR_ONE,               /* premultiplied */
        .dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA,
        .colorBlendOp = VK_BLEND_OP_ADD,
        .srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE,
        .dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA,
        .alphaBlendOp = VK_BLEND_OP_ADD,
        .colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                          VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT,
    };
    VkPipelineColorBlendStateCreateInfo cb = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
        .attachmentCount = 1, .pAttachments = &blend,
    };
    VkDynamicState dyn[2] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR };
    VkPipelineDynamicStateCreateInfo ds = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
        .dynamicStateCount = 2, .pDynamicStates = dyn,
    };
    VkGraphicsPipelineCreateInfo gp = {
        .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
        .stageCount = 2, .pStages = stages,
        .pVertexInputState = &vi,
        .pInputAssemblyState = &ia,
        .pViewportState = &vp,
        .pRasterizationState = &rs,
        .pMultisampleState = &ms,
        .pColorBlendState = &cb,
        .pDynamicState = &ds,
        .layout = g->overlay_layout,
        .renderPass = ctx->render_pass,
        .subpass = 0,
    };
    r = vkCreateGraphicsPipelines(dev, VK_NULL_HANDLE, 1, &gp, nullptr, &g->overlay_pipeline);
    vkDestroyShaderModule(dev, vs, nullptr);
    vkDestroyShaderModule(dev, fs, nullptr);
    if (r != VK_SUCCESS) {
        fprintf(stderr, "[splat] overlay pipeline creation failed\n");
        return false;
    }

    g->ok = true;
    return true;
}

/** @brief Grow the per-frame buffers if the splat list outgrew them. */
static bool splat_gpu_grow(SplatGpu* restrict g, RendererContext* restrict ctx,
                           VkDeviceSize need_splat, VkDeviceSize need_data) {
    vkDeviceWaitIdle(ctx->device);
    bool ok = true;
    if (need_splat > g->splat_cap) {
        g->splat_cap = need_splat * 2;
        for (int f = 0; f < VK_MAX_FRAMES_IN_FLIGHT; ++f)
            ok &= splat_gpu_create_buffer(ctx, g->splat_cap,
                                          &g->splat_buf[f], &g->splat_mem[f], &g->splat_map[f]);
    }
    if (need_data > g->data_cap) {
        g->data_cap = need_data * 2;
        for (int f = 0; f < VK_MAX_FRAMES_IN_FLIGHT; ++f)
            ok &= splat_gpu_create_buffer(ctx, g->data_cap,
                                          &g->data_buf[f], &g->data_mem[f], &g->data_map[f]);
    }
    if (ok)
        for (int f = 0; f < VK_MAX_FRAMES_IN_FLIGHT; ++f)
            splat_gpu_write_set(g, ctx, f);
    return ok;
}

/**
 * @brief One frame's splat dispatch. Records into the CURRENT command buffer,
 *        so it must be called after renderer_begin_frame() and before
 *        renderer_begin_render() (outside the render pass).
 * @param vp_bounds  viewport entity bounds (pixel clip)
 * @param vp_node    viewport node index (SN stencil clip)
 */
static void splat_gpu_frame(SplatGpu* restrict g, RendererContext* restrict ctx,
                           const SplatCache* restrict cache,
                           const ltrb32u* restrict vp_bounds, uint32_t vp_node,
                           uint32_t fw, uint32_t fh) {
    if (!g->ok || !cache->built) return;
    const uint32_t f = ctx->current_frame;
    VkCommandBuffer cmd = ctx->command_buffers[f];

    const uint32_t ntiles = cache->tiles_x * cache->tiles_y;
    const VkDeviceSize need_splat = (VkDeviceSize)cache->proj_count * sizeof(SplatProj);
    const VkDeviceSize need_data  = ((VkDeviceSize)ntiles * 2 + cache->tile_entries) * sizeof(uint32_t);
    if (need_splat > g->splat_cap || need_data > g->data_cap) {
        if (!splat_gpu_grow(g, ctx, need_splat, need_data)) return;
    }
    if (cache->proj_count)
        memcpy(g->splat_map[f], cache->proj, need_splat);
    if (ntiles)
        memcpy(g->data_map[f], cache->tiles, (VkDeviceSize)ntiles * 2 * sizeof(uint32_t));
    if (cache->tile_entries)
        memcpy((uint8_t*)g->data_map[f] + (VkDeviceSize)ntiles * 2 * sizeof(uint32_t),
               cache->tile_idx, (VkDeviceSize)cache->tile_entries * sizeof(uint32_t));

    /* storage image → GENERAL for the compute write */
    if (g->image_layout != 1) {
        VkImageMemoryBarrier bar = {
            .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
            .srcAccessMask = g->image_layout == 2 ? VK_ACCESS_SHADER_READ_BIT : 0,
            .dstAccessMask = VK_ACCESS_SHADER_WRITE_BIT,
            .oldLayout = g->image_layout == 2 ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL
                                             : VK_IMAGE_LAYOUT_UNDEFINED,
            .newLayout = VK_IMAGE_LAYOUT_GENERAL,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = g->out_image,
            .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 },
        };
        vkCmdPipelineBarrier(cmd,
            g->image_layout == 2 ? VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT
                                 : VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0,
            0, nullptr, 0, nullptr, 1, &bar);
        g->image_layout = 1;
    }

    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, g->compute_pipeline);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, g->compute_layout,
                            0, 1, &g->sets[f], 0, nullptr);
    SplatPush pc = {
        .frame_w = fw, .frame_h = fh,
        .grid_x = (fw + SPLAT_TILE - 1) / SPLAT_TILE,
        .grid_y = (fh + SPLAT_TILE - 1) / SPLAT_TILE,
        .vp_l = (int32_t)vp_bounds->l, .vp_t = (int32_t)vp_bounds->t,
        .vp_r = (int32_t)vp_bounds->r, .vp_b = (int32_t)vp_bounds->b,
        .vp_node = vp_node,
        .ntiles = ntiles,
    };
    vkCmdPushConstants(cmd, g->compute_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc), &pc);
    vkCmdDispatch(cmd, pc.grid_x, pc.grid_y, 1);

    /* GENERAL → SHADER_READ_ONLY for the overlay draw in the render pass */
    {
        VkImageMemoryBarrier bar = {
            .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
            .srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT,
            .dstAccessMask = VK_ACCESS_SHADER_READ_BIT,
            .oldLayout = VK_IMAGE_LAYOUT_GENERAL,
            .newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = g->out_image,
            .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 },
        };
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                             VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0,
                             0, nullptr, 0, nullptr, 1, &bar);
    }
    g->image_layout = 2;
    g->image_ready = true;
    if (!g->logged) {
        g->logged = true;
        fprintf(stderr, "[splat] GPU compute path: %u splats, %ux%u tiles of 16x16, %ux%u px\n",
                cache->proj_count, pc.grid_x, pc.grid_y, fw, fh);
    }
}

/**
 * @brief Draw the splat overlay (fullscreen quad, premultiplied blend).
 *        Must be called INSIDE the render pass, after renderer_begin_render().
 */
static void splat_gpu_draw(SplatGpu* restrict g, RendererContext* restrict ctx) {
    if (!g->ok || !g->image_ready) return;
    VkCommandBuffer cmd = ctx->command_buffers[ctx->current_frame];
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, g->overlay_pipeline);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, g->overlay_layout,
                            0, 1, &g->draw_set, 0, nullptr);
    VkDeviceSize off = 0;
    vkCmdBindVertexBuffers(cmd, 0, 1, &ctx->quad_vbo, &off);
    vkCmdDraw(cmd, 6, 1, 0, 0);
}

/** @brief Resize the splat output image (window resize). */
static void splat_gpu_resize(SplatGpu* restrict g, RendererContext* restrict ctx,
                             uint32_t w, uint32_t h) {
    if (!g->ok) return;
    vkDeviceWaitIdle(ctx->device);
    if (!splat_gpu_create_image(g, ctx, w, h)) {
        g->ok = false;
        return;
    }
    g->image_ready = false;
    for (int f = 0; f < VK_MAX_FRAMES_IN_FLIGHT; ++f)
        splat_gpu_write_set(g, ctx, f);
    splat_gpu_write_draw_set(g, ctx);
}

/** @brief Destroy all splat GPU resources (device still alive). */
static void splat_gpu_destroy(SplatGpu* restrict g, RendererContext* restrict ctx) {
    if (!g->ok) return;
    vkDeviceWaitIdle(ctx->device);
    for (int f = 0; f < VK_MAX_FRAMES_IN_FLIGHT; ++f) {
        if (g->splat_mem[f]) {
            if (g->splat_map[f]) vkUnmapMemory(ctx->device, g->splat_mem[f]);
            vkDestroyBuffer(ctx->device, g->splat_buf[f], nullptr);
            vkFreeMemory(ctx->device, g->splat_mem[f], nullptr);
        }
        if (g->data_mem[f]) {
            if (g->data_map[f]) vkUnmapMemory(ctx->device, g->data_mem[f]);
            vkDestroyBuffer(ctx->device, g->data_buf[f], nullptr);
            vkFreeMemory(ctx->device, g->data_mem[f], nullptr);
        }
    }
    if (g->compute_pipeline) vkDestroyPipeline(ctx->device, g->compute_pipeline, nullptr);
    if (g->compute_layout)   vkDestroyPipelineLayout(ctx->device, g->compute_layout, nullptr);
    if (g->overlay_pipeline) vkDestroyPipeline(ctx->device, g->overlay_pipeline, nullptr);
    if (g->overlay_layout)   vkDestroyPipelineLayout(ctx->device, g->overlay_layout, nullptr);
    if (g->dsl)      vkDestroyDescriptorSetLayout(ctx->device, g->dsl, nullptr);
    if (g->draw_dsl) vkDestroyDescriptorSetLayout(ctx->device, g->draw_dsl, nullptr);
    if (g->pool)     vkDestroyDescriptorPool(ctx->device, g->pool, nullptr);
    if (g->out_sampler) vkDestroySampler(ctx->device, g->out_sampler, nullptr);
    if (g->out_view)    vkDestroyImageView(ctx->device, g->out_view, nullptr);
    if (g->out_image)   vkDestroyImage(ctx->device, g->out_image, nullptr);
    if (g->out_mem)     vkFreeMemory(ctx->device, g->out_mem, nullptr);
    memset(g, 0, sizeof(*g));
}

#endif /* LOOM_RENDERER_VULKAN */
