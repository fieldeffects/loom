/**
 * @file editor/mesh_gpu.h
 * @brief GPU mesh render path for the vertical slice — the extracted
 *        Surface-Nets meshes rendered through a real mesh pipeline.
 *
 * Part of the editor host, NOT of the field submodule: it builds on the same
 * device and per-frame command buffer as the backend (field/backend/
 * vulkan_backend.h), exactly like the old splat GPU path did:
 *
 *   renderer_begin_frame -> editor_remesh_dirty (CPU) -> mesh_gpu_frame():
 *       1. upload changed chunk meshes into their persistent host-visible
 *          vertex buffers (grown buffers retire after MAX_FRAMES_IN_FLIGHT)
 *       2. shadow pass: depth-only, directional light ortho matrix,
 *          fit to the workspace (editor/meshsw.h: editor_light_matrix)
 *       3. mesh pass: offscreen MSAA colour + depth, the SAME pipeline for
 *          extracted chunks and regular meshes (extras):
 *          PBR-lite + 3x3 PCF shadows + triplanar micro-detail + debug
 *          modes (wireframe / normals / material ids / dirty flash)
 *   -> renderer_begin_render -> draw_layer(BG/NG) -> mesh_gpu_draw():
 *       fullscreen overlay quad sampling the resolved image, clipped to the
 *       viewport node via the SN stencil, composited between NG and FG so
 *       the hover marker and toolbar stay on top.
 *   -> draw_layer(FG/TL/ST) -> end_frame
 *
 * Only compiled for the Vulkan backend (LOOM_RENDERER_VULKAN). The OpenGL
 * backend and --headless use the software rasteriser instead
 * (editor/meshsw.h — same camera, light and palette).
 */
#pragma once

#if defined(LOOM_RENDERER_VULKAN)

#include "meshsw.h"
#include "viewport.h"
#include "texture.h"  /* texture_load_png — albedo texture (TEXTURE checkbox) */

#include <stddef.h>   /* offsetof */
#include <time.h>     /* clock() — upload-phase budget + LOOM_PERF phase timers */

/* SPIR-V compiled at build time by the glslang submodule (CMakeLists.txt);
 * #embed paths are relative to this file. */
static const char mesh_vert_spv_data[] = {
    #embed "../shaders/mesh.vert.spv"
    , 0
};
static const uint32_t* mesh_vert_spv = (const uint32_t*)mesh_vert_spv_data;
static const size_t mesh_vert_spv_len = sizeof(mesh_vert_spv_data);

static const char mesh_frag_spv_data[] = {
    #embed "../shaders/mesh.frag.spv"
    , 0
};
static const uint32_t* mesh_frag_spv = (const uint32_t*)mesh_frag_spv_data;
static const size_t mesh_frag_spv_len = sizeof(mesh_frag_spv_data);

static const char shadow_vert_spv_data[] = {
    #embed "../shaders/shadow.vert.spv"
    , 0
};
static const uint32_t* shadow_vert_spv = (const uint32_t*)shadow_vert_spv_data;
static const size_t shadow_vert_spv_len = sizeof(shadow_vert_spv_data);

static const char overlay_vert_spv_data[] = {
    #embed "../shaders/overlay.vert.spv"
    , 0
};
static const uint32_t* overlay_vert_spv = (const uint32_t*)overlay_vert_spv_data;
static const size_t overlay_vert_spv_len = sizeof(overlay_vert_spv_data);

static const char overlay_frag_spv_data[] = {
    #embed "../shaders/overlay.frag.spv"
    , 0
};
static const uint32_t* overlay_frag_spv = (const uint32_t*)overlay_frag_spv_data;
static const size_t overlay_frag_spv_len = sizeof(overlay_frag_spv_data);

/** @brief The per-frame uniform block. MUST match the UBO in
 *         shaders/mesh.vert / mesh.frag member-for-member (all vec4/mat4
 *         aligned — no std140 padding traps). */
typedef struct {
    float vp[16];
    float light_vp[16];
    float sun[4];        /* xyz dir toward light, w intensity */
    float view[4];       /* xyz camera forward, w unused */
    float params[4];     /* x ambient, y debug mode, z time, w point-light count */
    float mats[8][4];    /* rgb albedo + a roughness, per material id */
    float points[EDITOR_MAX_POINT_LIGHTS][4];  /* xyz world pos, w intensity */
    float pcols[EDITOR_MAX_POINT_LIGHTS][4];   /* rgb colour */
    float tex[4];        /* x: albedo texture on (0/1), yz: world min xy, w: mapping mode (0 planar / 1 triplanar) */
    float tex2[4];       /* xyz: 1/world extent per axis (uv scale), w: world min z */
    float tex3[4];       /* x: texture-border blend on (0/1) — mix slot1/slot2 by the
                            interpolated vertex tw instead of the flat material pick */
} MeshUBO;

/** @brief One host-visible vertex buffer per chunk / extra mesh, with one
 *         slot PER FRAME IN FLIGHT. renderer_begin_frame waits on the frame's
 *         fence before we re-record it, so by the time mesh_gpu_frame uploads
 *         into slot f, the GPU has finished the frame that last read slot f —
 *         a plain memcpy into a single shared buffer would race with that
 *         in-flight draw (torn vertices = glitchy holes at dirty-chunk
 *         borders). Same per-frame pattern as the layer staging buffers. */
typedef struct {
    VkBuffer       buf[VK_MAX_FRAMES_IN_FLIGHT];
    VkDeviceMemory mem[VK_MAX_FRAMES_IN_FLIGHT];
    void*          map[VK_MAX_FRAMES_IN_FLIGHT];
    VkDeviceSize   cap;
    uint32_t       rev[VK_MAX_FRAMES_IN_FLIGHT];  ///< mesh revision last copied into each slot
    float          flash; ///< dirty-view flash (1 = remeshed this frame)
} MeshBuf;

/** @brief A grown-out buffer kept alive until its in-flight use ends. */
typedef struct {
    VkBuffer       buf;
    VkDeviceMemory mem;
    void*          map;
    int            frames_left;
} RetiredBuf;

/** @brief Editor-owned mesh GPU state (created on the backend's device). */
typedef struct {
    bool     ok;
    uint32_t w, h;
    uint32_t diag_done;   ///< one-shot first-frame diagnostic printed
    uint32_t nosnclip;    ///< LOOM_MESH_NOSNCLIP: composite everywhere (debug)
    uint32_t frame_no;    ///< mesh frames presented (dump trigger)

    /* shared mesh descriptor: UBO (0) + shadow sampler (1) + albedo
     * textures (2..2+EDITOR_TEX_MAX-1, one per texture index) */
    VkDescriptorSetLayout dsl;
    VkDescriptorPool      pool;
    VkDescriptorSet       sets[VK_MAX_FRAMES_IN_FLIGHT];
    VkBuffer              ubo_buf[VK_MAX_FRAMES_IN_FLIGHT];
    VkDeviceMemory        ubo_mem[VK_MAX_FRAMES_IN_FLIGHT];
    void*                 ubo_map[VK_MAX_FRAMES_IN_FLIGHT];

    /* pipelines: fill + wireframe variants, and the depth-only shadow pass */
    VkPipelineLayout mesh_layout;
    VkPipeline       mesh_pipeline;
    VkPipeline       wire_pipeline;
    VkPipelineLayout shadow_layout;
    VkPipeline       shadow_pipeline;

    /* offscreen MSAA colour + depth, resolved to a sampled image */
    VkRenderPass  mesh_pass;
    VkFramebuffer mesh_fb;
    VkImage       color_img, depth_img, resolve_img;
    VkDeviceMemory color_mem, depth_mem, resolve_mem;
    VkImageView   color_view, depth_view, resolve_view;
    VkSampler     resolve_sampler;
    VkSampleCountFlagBits samples;

    /* directional shadow map */
    VkRenderPass  shadow_pass;
    VkFramebuffer shadow_fb;
    VkImage       shadow_img;
    VkDeviceMemory shadow_mem;
    VkImageView   shadow_view;
    VkSampler     shadow_sampler;
    uint32_t      shadow_size;

    /* overlay composite inside the backend's render pass */
    VkDescriptorSetLayout overlay_dsl;
    VkPipelineLayout      overlay_layout;
    VkPipeline            overlay_pipeline;
    VkDescriptorSet       overlay_set;
    VkSampler             sn_sampler;

    /* albedo textures (TEXTURE checkbox): one slot per texture index — slot n
     * is assets/<n>.png, bound at mesh descriptor binding 2+n, sampled by the
     * fragment stage for vertices whose material id is n+1 (mat 1 -> binding
     * 2, mat 2 -> binding 3). 1x1 white default per slot; gated by ubo.tex.x */
    VkSampler      tex_sampler;
    VkImage        tex_img[EDITOR_TEX_MAX];
    VkDeviceMemory tex_mem[EDITOR_TEX_MAX];
    VkImageView    tex_view[EDITOR_TEX_MAX];
    /* replaced images kept alive until shutdown (may be sampled in flight) */
    VkImage        tex_old_img[EDITOR_TEX_MAX];
    VkDeviceMemory tex_old_mem[EDITOR_TEX_MAX];
    VkImageView    tex_old_view[EDITOR_TEX_MAX];
    bool           tex_on;
    int            tex_mode;      ///< uv mapping: 0 planar, 1 triplanar
    int            tex_blend_on;  ///< texture-border blend on (BLEND toggle) -> ubo.tex3.x
    bool           tex_loaded[EDITOR_TEX_MAX];
    uint32_t       tex_w[EDITOR_TEX_MAX], tex_h[EDITOR_TEX_MAX];

    /* persistent per-mesh vertex buffers (parallel to the volume's chunks,
     * plus slots for extra regular meshes) */
    MeshBuf*     bufs;
    uint32_t     buf_cap;
    MeshBuf      extra[2];
    uint32_t     extra_count;
    RetiredBuf   retired[16];
    uint32_t     retired_count;

    double       time;
} MeshGpu;

/* --- helpers ------------------------------------------------------------------ */

static void mesh_gpu_write_overlay(MeshGpu* restrict g, RendererContext* restrict ctx);

/** @brief Create a persistently mapped host-visible buffer. Recreates in place. */
static bool mesh_gpu_buffer(RendererContext* restrict ctx, VkDeviceSize size,
                            VkBufferUsageFlags usage,
                            VkBuffer* buf, VkDeviceMemory* mem, void** mapped) {
    if (*mem) {
        if (*mapped) vkUnmapMemory(ctx->device, *mem);
        vkDestroyBuffer(ctx->device, *buf, nullptr);
        vkFreeMemory(ctx->device, *mem, nullptr);
        *buf = VK_NULL_HANDLE;
        *mem = VK_NULL_HANDLE;
        *mapped = nullptr;
    }
    if (size == 0) size = 16;
    VkBufferCreateInfo bi = {
        .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
        .size = size,
        .usage = usage,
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

/** @brief Grow a mesh buffer: allocate a bigger buffer for EVERY frame slot,
 *         retiring the old slots (they may still be bound in flight). */
static bool mesh_gpu_grow(RendererContext* restrict ctx, MeshGpu* restrict g,
                          MeshBuf* restrict b, VkDeviceSize need) {
    for (int f = 0; f < VK_MAX_FRAMES_IN_FLIGHT; ++f) {
        if (!b->mem[f]) continue;
        if (g->retired_count < 16) {
            RetiredBuf* r = &g->retired[g->retired_count++];
            r->buf = b->buf[f];
            r->mem = b->mem[f];
            r->map = b->map[f];
            r->frames_left = VK_MAX_FRAMES_IN_FLIGHT + 1;
        } else {
            vkDeviceWaitIdle(ctx->device);
            if (b->map[f]) vkUnmapMemory(ctx->device, b->mem[f]);
            vkDestroyBuffer(ctx->device, b->buf[f], nullptr);
            vkFreeMemory(ctx->device, b->mem[f], nullptr);
        }
        b->buf[f] = VK_NULL_HANDLE;
        b->mem[f] = VK_NULL_HANDLE;
        b->map[f] = nullptr;
        b->rev[f] = 0;
    }
    const VkDeviceSize new_cap = need * 2;
    for (int f = 0; f < VK_MAX_FRAMES_IN_FLIGHT; ++f)
        if (!mesh_gpu_buffer(ctx, new_cap, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT,
                             &b->buf[f], &b->mem[f], &b->map[f])) {
            /* roll back the slots we managed to allocate */
            for (int k = 0; k < f; ++k) {
                if (b->map[k]) vkUnmapMemory(ctx->device, b->mem[k]);
                vkDestroyBuffer(ctx->device, b->buf[k], nullptr);
                vkFreeMemory(ctx->device, b->mem[k], nullptr);
                b->buf[k] = VK_NULL_HANDLE; b->mem[k] = VK_NULL_HANDLE; b->map[k] = nullptr;
            }
            return false;
        }
    b->cap = new_cap;
    return true;
}

/** @brief Tick the retire ring (called once per frame). */
static void mesh_gpu_retire_tick(RendererContext* restrict ctx, MeshGpu* restrict g) {
    for (uint32_t i = 0; i < g->retired_count; ++i) {
        RetiredBuf* r = &g->retired[i];
        if (--r->frames_left > 0) continue;
        if (r->map) vkUnmapMemory(ctx->device, r->mem);
        vkDestroyBuffer(ctx->device, r->buf, nullptr);
        vkFreeMemory(ctx->device, r->mem, nullptr);
        *r = g->retired[--g->retired_count];
        --i;
    }
}

/** @brief (Re)create the offscreen MSAA/depth/resolve images + framebuffer. */
static bool mesh_gpu_create_targets(MeshGpu* restrict g, RendererContext* restrict ctx,
                                    uint32_t w, uint32_t h) {
    VkDevice dev = ctx->device;
    /* destroy previous */
    if (g->mesh_fb) {
        vkDestroyFramebuffer(dev, g->mesh_fb, nullptr);
        g->mesh_fb = VK_NULL_HANDLE;
    }
    struct { VkImage* img; VkDeviceMemory* mem; VkImageView* view; } imgs[3] = {
        { &g->color_img,   &g->color_mem,   &g->color_view   },
        { &g->depth_img,   &g->depth_mem,   &g->depth_view   },
        { &g->resolve_img, &g->resolve_mem, &g->resolve_view },
    };
    for (int i = 0; i < 3; ++i) {
        if (*imgs[i].view) vkDestroyImageView(dev, *imgs[i].view, nullptr);
        if (*imgs[i].img)  vkDestroyImage(dev, *imgs[i].img, nullptr);
        if (*imgs[i].mem)  vkFreeMemory(dev, *imgs[i].mem, nullptr);
        *imgs[i].view = VK_NULL_HANDLE;
        *imgs[i].img = VK_NULL_HANDLE;
        *imgs[i].mem = VK_NULL_HANDLE;
    }

    const VkFormat color_fmt = VK_FORMAT_R8G8B8A8_UNORM;
    const VkFormat depth_fmt = VK_FORMAT_D32_SFLOAT;
    g->samples = ctx->msaa_samples;
    /* framebufferDepthSampleCounts is the OR over all depth formats; the
     * concrete D32_SFLOAT image may support fewer sample counts (Mesa/ANV
     * rejects 4x depth with VK_ERROR_FORMAT_NOT_SUPPORTED). Query the exact
     * image params and clamp the depth attachment — attachments in one render
     * pass may legally have different sample counts. */
    VkSampleCountFlagBits depth_ok = VK_SAMPLE_COUNT_1_BIT;
    {
        VkImageFormatProperties ifp;
        if (vkGetPhysicalDeviceImageFormatProperties(ctx->physical_device, depth_fmt,
                                                     VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_OPTIMAL,
                                                     VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT, 0,
                                                     &ifp) == VK_SUCCESS)
            depth_ok = ifp.sampleCounts;
    }
    VkSampleCountFlagBits depth_samples = VK_SAMPLE_COUNT_1_BIT;
    for (VkSampleCountFlagBits s = VK_SAMPLE_COUNT_8_BIT; s > VK_SAMPLE_COUNT_1_BIT; s >>= 1)
        if ((g->samples & s) && (depth_ok & s)) { depth_samples = s; break; }
    for (int i = 0; i < 3; ++i) {
        const bool depth = i == 1;
        VkImageCreateInfo ii = {
            .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
            .imageType = VK_IMAGE_TYPE_2D,
            .format = depth ? depth_fmt : color_fmt,
            .extent = { w, h, 1 },
            .mipLevels = 1,
            .arrayLayers = 1,
            .samples = depth ? depth_samples : (i == 0 ? g->samples : VK_SAMPLE_COUNT_1_BIT),
            .tiling = VK_IMAGE_TILING_OPTIMAL,
            /* per-attachment usage: D32_SFLOAT does not support
             * COLOR_ATTACHMENT, so OR-ing it into every image makes strict
             * drivers (Mesa/ANV) reject the depth image with
             * VK_ERROR_FORMAT_NOT_SUPPORTED */
            .usage = depth ? VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT
                           : (VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
                              (i == 2 ? VK_IMAGE_USAGE_SAMPLED_BIT : 0)),
            .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
            .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
        };
        if (vkCreateImage(dev, &ii, nullptr, imgs[i].img) != VK_SUCCESS) return false;
        VkMemoryRequirements mr;
        vkGetImageMemoryRequirements(dev, *imgs[i].img, &mr);
        VkMemoryAllocateInfo ai = {
            .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
            .allocationSize = mr.size,
            .memoryTypeIndex = vk_find_memory_type(ctx->physical_device, mr.memoryTypeBits,
                                                   VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT),
        };
        if (ai.memoryTypeIndex == UINT32_MAX) return false;
        if (vkAllocateMemory(dev, &ai, nullptr, imgs[i].mem) != VK_SUCCESS) return false;
        vkBindImageMemory(dev, *imgs[i].img, *imgs[i].mem, 0);
        VkImageViewCreateInfo vi = {
            .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
            .image = *imgs[i].img,
            .viewType = VK_IMAGE_VIEW_TYPE_2D,
            .format = ii.format,
            .subresourceRange = { depth ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT,
                                  0, 1, 0, 1 },
        };
        if (vkCreateImageView(dev, &vi, nullptr, imgs[i].view) != VK_SUCCESS) return false;
    }

    /* render pass: msaa colour -> resolve (sampled), msaa depth */
    VkAttachmentDescription at[3] = {
        {   /* 0: msaa colour */
            .format = color_fmt,
            .samples = g->samples,
            .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
            .storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
            .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
            .finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
        },
        {   /* 1: resolve target (sampled by the overlay) */
            .format = color_fmt,
            .samples = VK_SAMPLE_COUNT_1_BIT,
            .loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
            .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
            .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
            .finalLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
        },
        {   /* 2: msaa depth (clamped to what the depth format supports) */
            .format = depth_fmt,
            .samples = depth_samples,
            .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
            .storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
            .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
            .finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
        },
    };
    VkAttachmentReference cref = { 0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
    VkAttachmentReference rref = { 1, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
    VkAttachmentReference dref = { 2, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL };
    VkSubpassDescription sp = {
        .pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS,
        .colorAttachmentCount = 1,
        .pColorAttachments = &cref,
        .pResolveAttachments = &rref,
        .pDepthStencilAttachment = &dref,
    };
    VkSubpassDependency dep = {
        .srcSubpass = VK_SUBPASS_EXTERNAL,
        .dstSubpass = 0,
        .srcStageMask = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
        .dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
        .srcAccessMask = VK_ACCESS_SHADER_READ_BIT,
        .dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
    };
    VkRenderPassCreateInfo rp = {
        .sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO,
        .attachmentCount = 3,
        .pAttachments = at,
        .subpassCount = 1,
        .pSubpasses = &sp,
        .dependencyCount = 1,
        .pDependencies = &dep,
    };
    if (g->mesh_pass) vkDestroyRenderPass(dev, g->mesh_pass, nullptr);
    if (vkCreateRenderPass(dev, &rp, nullptr, &g->mesh_pass) != VK_SUCCESS) return false;

    VkImageView views[3] = { g->color_view, g->resolve_view, g->depth_view };
    VkFramebufferCreateInfo fb = {
        .sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO,
        .renderPass = g->mesh_pass,
        .attachmentCount = 3,
        .pAttachments = views,
        .width = w,
        .height = h,
        .layers = 1,
    };
    if (vkCreateFramebuffer(dev, &fb, nullptr, &g->mesh_fb) != VK_SUCCESS) return false;
    g->w = w;
    g->h = h;

    /* overlay set rebind (resolve image changed); the set is allocated by
     * mesh_gpu_create_pipelines, so this is a no-op on the first create */
    if (g->overlay_set)
        mesh_gpu_write_overlay(g, ctx);
    return true;
}

/** @brief Write the overlay descriptor set (resolved scene + SN stencil).
 *         R_LAYER_SN is editor.h's enum value 5 (not visible here). */
static void mesh_gpu_write_overlay(MeshGpu* restrict g, RendererContext* restrict ctx) {
    VkDescriptorImageInfo ii[2] = {
        { g->resolve_sampler, g->resolve_view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL },
        { g->sn_sampler, ctx->layers[5].view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL },
    };
    VkWriteDescriptorSet ws[2] = {
        { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = g->overlay_set,
          .dstBinding = 0, .descriptorCount = 1,
          .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &ii[0] },
        { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = g->overlay_set,
          .dstBinding = 1, .descriptorCount = 1,
          .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &ii[1] },
    };
    vkUpdateDescriptorSets(ctx->device, 2, ws, 0, nullptr);
}

/** @brief Create the shadow map + its depth-only pass. */
static bool mesh_gpu_create_shadow(MeshGpu* restrict g, RendererContext* restrict ctx) {
    VkDevice dev = ctx->device;
    g->shadow_size = 2048;
    VkImageCreateInfo ii = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
        .imageType = VK_IMAGE_TYPE_2D,
        .format = VK_FORMAT_D32_SFLOAT,
        .extent = { g->shadow_size, g->shadow_size, 1 },
        .mipLevels = 1,
        .arrayLayers = 1,
        .samples = VK_SAMPLE_COUNT_1_BIT,
        .tiling = VK_IMAGE_TILING_OPTIMAL,
        .usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
        .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
        .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
    };
    if (vkCreateImage(dev, &ii, nullptr, &g->shadow_img) != VK_SUCCESS) return false;
    VkMemoryRequirements mr;
    vkGetImageMemoryRequirements(dev, g->shadow_img, &mr);
    VkMemoryAllocateInfo ai = {
        .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
        .allocationSize = mr.size,
        .memoryTypeIndex = vk_find_memory_type(ctx->physical_device, mr.memoryTypeBits,
                                               VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT),
    };
    if (ai.memoryTypeIndex == UINT32_MAX) return false;
    if (vkAllocateMemory(dev, &ai, nullptr, &g->shadow_mem) != VK_SUCCESS) return false;
    vkBindImageMemory(dev, g->shadow_img, g->shadow_mem, 0);
    VkImageViewCreateInfo vi = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
        .image = g->shadow_img,
        .viewType = VK_IMAGE_VIEW_TYPE_2D,
        .format = VK_FORMAT_D32_SFLOAT,
        .subresourceRange = { VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1 },
    };
    if (vkCreateImageView(dev, &vi, nullptr, &g->shadow_view) != VK_SUCCESS) return false;
    VkSamplerCreateInfo si = {
        .sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
        .magFilter = VK_FILTER_LINEAR,
        .minFilter = VK_FILTER_LINEAR,
        .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
        .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
        .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
        .compareEnable = VK_FALSE,
    };
    if (vkCreateSampler(dev, &si, nullptr, &g->shadow_sampler) != VK_SUCCESS) return false;

    VkAttachmentDescription at = {
        .format = VK_FORMAT_D32_SFLOAT,
        .samples = VK_SAMPLE_COUNT_1_BIT,
        .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
        .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
        .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
        .finalLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
    };
    VkAttachmentReference dref = { 0, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL };
    VkSubpassDescription sp = {
        .pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS,
        .pDepthStencilAttachment = &dref,
    };
    VkRenderPassCreateInfo rp = {
        .sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO,
        .attachmentCount = 1,
        .pAttachments = &at,
        .subpassCount = 1,
        .pSubpasses = &sp,
    };
    if (vkCreateRenderPass(dev, &rp, nullptr, &g->shadow_pass) != VK_SUCCESS) return false;
    VkFramebufferCreateInfo fb = {
        .sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO,
        .renderPass = g->shadow_pass,
        .attachmentCount = 1,
        .pAttachments = &g->shadow_view,
        .width = g->shadow_size,
        .height = g->shadow_size,
        .layers = 1,
    };
    if (vkCreateFramebuffer(dev, &fb, nullptr, &g->shadow_fb) != VK_SUCCESS) return false;
    return true;
}

/** @brief (Re)create one albedo texture slot's image from tightly packed
 *  RGBA8 pixels and point every frame's mesh descriptor set at it (binding
 *  2 + slot). One-shot staging-buffer upload; the queue is waited on before
 *  return. slot is 0-based (texture index n lives at slot n-1). */
static bool mesh_gpu_create_tex_image(MeshGpu* restrict g, RendererContext* restrict ctx,
                                      int slot, const uint8_t* restrict px,
                                      uint32_t w, uint32_t h) {
    VkDevice dev = ctx->device;
    /* the previous image is NOT destroyed here: it may still be sampled by an
     * in-flight frame (the toggle happens mid-frame from the UI poll). It is
     * retired to tex_old_* and released in mesh_gpu_destroy. */
    if (g->tex_view[slot]) { g->tex_old_view[slot] = g->tex_view[slot]; g->tex_view[slot] = VK_NULL_HANDLE; }
    if (g->tex_img[slot])  { g->tex_old_img[slot]  = g->tex_img[slot];  g->tex_img[slot]  = VK_NULL_HANDLE; }
    if (g->tex_mem[slot])  { g->tex_old_mem[slot]  = g->tex_mem[slot];  g->tex_mem[slot]  = VK_NULL_HANDLE; }

    VkImageCreateInfo img = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
        .imageType = VK_IMAGE_TYPE_2D,
        .format = VK_FORMAT_R8G8B8A8_UNORM,
        .extent = { w, h, 1 },
        .mipLevels = 1, .arrayLayers = 1,
        .samples = VK_SAMPLE_COUNT_1_BIT,
        .tiling = VK_IMAGE_TILING_OPTIMAL,
        .usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
        .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
        .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
    };
    if (vkCreateImage(dev, &img, nullptr, &g->tex_img[slot]) != VK_SUCCESS) return false;
    VkMemoryRequirements mr;
    vkGetImageMemoryRequirements(dev, g->tex_img[slot], &mr);
    VkMemoryAllocateInfo ai = {
        .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
        .allocationSize = mr.size,
        .memoryTypeIndex = vk_find_memory_type(ctx->physical_device, mr.memoryTypeBits,
                                                VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT),
    };
    if (ai.memoryTypeIndex == UINT32_MAX) return false;
    if (vkAllocateMemory(dev, &ai, nullptr, &g->tex_mem[slot]) != VK_SUCCESS) return false;
    vkBindImageMemory(dev, g->tex_img[slot], g->tex_mem[slot], 0);

    VkImageViewCreateInfo vi = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
        .image = g->tex_img[slot],
        .viewType = VK_IMAGE_VIEW_TYPE_2D,
        .format = VK_FORMAT_R8G8B8A8_UNORM,
        .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 },
    };
    if (vkCreateImageView(dev, &vi, nullptr, &g->tex_view[slot]) != VK_SUCCESS) return false;

    /* staging buffer + one-shot upload (same pattern as renderer_upload_layer) */
    const VkDeviceSize size = (VkDeviceSize)w * h * 4;
    VkBuffer sbuf = VK_NULL_HANDLE;
    VkDeviceMemory smem = VK_NULL_HANDLE;
    if (!vk_create_buffer(dev, ctx->physical_device, size, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                          VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                          &sbuf, &smem))
        return false;
    void* map = nullptr;
    vkMapMemory(dev, smem, 0, size, 0, &map);
    memcpy(map, px, (size_t)size);
    vkUnmapMemory(dev, smem);

    VkCommandBufferAllocateInfo cai = {
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
        .commandPool = ctx->command_pool,
        .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
        .commandBufferCount = 1,
    };
    VkCommandBuffer cmd;
    vkAllocateCommandBuffers(dev, &cai, &cmd);
    VkCommandBufferBeginInfo bi = {
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
        .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
    };
    vkBeginCommandBuffer(cmd, &bi);
    VkImageMemoryBarrier bar = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
        .srcAccessMask = 0,
        .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
        .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
        .newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .image = g->tex_img[slot],
        .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 },
    };
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                         0, 0, nullptr, 0, nullptr, 1, &bar);
    VkBufferImageCopy region = {
        .bufferOffset = 0, .bufferRowLength = 0, .bufferImageHeight = 0,
        .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
        .imageOffset = { 0, 0, 0 },
        .imageExtent = { w, h, 1 },
    };
    vkCmdCopyBufferToImage(cmd, sbuf, g->tex_img[slot], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
    bar.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    bar.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    bar.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    bar.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                         0, 0, nullptr, 0, nullptr, 1, &bar);
    vkEndCommandBuffer(cmd);
    VkSubmitInfo si = {
        .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
        .commandBufferCount = 1, .pCommandBuffers = &cmd,
    };
    vkQueueSubmit(ctx->graphics_queue, 1, &si, VK_NULL_HANDLE);
    vkQueueWaitIdle(ctx->graphics_queue);
    vkFreeCommandBuffers(dev, ctx->command_pool, 1, &cmd);
    vkDestroyBuffer(dev, sbuf, nullptr);
    vkFreeMemory(dev, smem, nullptr);

    /* point every frame's mesh set at the new texture (binding 2 + slot) */
    for (int i = 0; i < VK_MAX_FRAMES_IN_FLIGHT; ++i) {
        VkDescriptorImageInfo ii = { g->tex_sampler, g->tex_view[slot],
                                      VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
        VkWriteDescriptorSet ws = {
            .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
            .dstSet = g->sets[i],
            .dstBinding = (uint32_t)(2 + slot), .descriptorCount = 1,
            .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
            .pImageInfo = &ii,
        };
        vkUpdateDescriptorSets(dev, 1, &ws, 0, nullptr);
    }
    g->tex_w[slot] = w;
    g->tex_h[slot] = h;
    return true;
}

/** @brief TEXTURE checkbox handler: toggle the mesh albedo textures.
 *  `on` flips the shader flag immediately; the RGBA8 pixels (decoded and
 *  owned by the editor, one per slot, 1-based slot n at array index n-1) are
 *  uploaded once each, on the first enable. Without a live device (headless)
 *  only the flag is tracked. */
static void mesh_gpu_set_textures(MeshGpu* restrict g, RendererContext* restrict ctx,
                                  const uint8_t* const* restrict px,
                                  const uint32_t* restrict w, const uint32_t* restrict h,
                                  int count, bool on) {
    g->tex_on = on;
    if (!g->ok || !ctx->device) return;
    for (int s = 0; s < count && s < EDITOR_TEX_MAX; ++s) {
        if (on && px[s] && !g->tex_loaded[s]) {
            if (mesh_gpu_create_tex_image(g, ctx, s, px[s], w[s], h[s])) {
                g->tex_loaded[s] = true;
                fprintf(stderr, "[mesh] albedo texture slot %d (%ux%u) uploaded to mesh binding %d\n",
                        s + 1, w[s], h[s], 2 + s);
            } else {
                fprintf(stderr, "[mesh] albedo texture slot %d upload failed\n", s + 1);
            }
        }
    }
    if (on && !g->tex_loaded[0])
        g->tex_on = false;   /* nothing uploaded: keep the shader gate off */
}

/** @brief Fill the shared graphics-pipeline state both pipelines need. */
static bool mesh_gpu_create_pipelines(MeshGpu* restrict g, RendererContext* restrict ctx) {
    VkDevice dev = ctx->device;

    /* mesh + shadow descriptor: UBO + shadow sampler + one albedo texture
     * per slot (binding 2+n = texture index n+1, picked by the vertex
     * material id in the fragment stage) */
    VkDescriptorSetLayoutBinding b[2 + EDITOR_TEX_MAX] = {
        { 0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1,
          VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, nullptr },
        { 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr },
    };
    for (int s = 0; s < EDITOR_TEX_MAX; ++s)
        b[2 + s] = (VkDescriptorSetLayoutBinding){ (uint32_t)(2 + s),
            VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr };
    VkDescriptorSetLayoutCreateInfo dl = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .bindingCount = 2 + EDITOR_TEX_MAX, .pBindings = b,
    };
    if (vkCreateDescriptorSetLayout(dev, &dl, nullptr, &g->dsl) != VK_SUCCESS) return false;

    VkPushConstantRange pcr = {
        .stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
        .offset = 0, .size = 16,
    };
    VkPipelineLayoutCreateInfo mpl = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
        .setLayoutCount = 1, .pSetLayouts = &g->dsl,
        .pushConstantRangeCount = 1, .pPushConstantRanges = &pcr,
    };
    if (vkCreatePipelineLayout(dev, &mpl, nullptr, &g->mesh_layout) != VK_SUCCESS) return false;
    VkPipelineLayoutCreateInfo spl = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
        .setLayoutCount = 1, .pSetLayouts = &g->dsl,
    };
    if (vkCreatePipelineLayout(dev, &spl, nullptr, &g->shadow_layout) != VK_SUCCESS) return false;

    /* vertex input: pos3f + normal3f + mat u32 + nmat u32 + tw f32 (40 B) */
    VkVertexInputBindingDescription bind = {
        .binding = 0, .stride = sizeof(SNVertex), .inputRate = VK_VERTEX_INPUT_RATE_VERTEX,
    };
    VkVertexInputAttributeDescription attr[5] = {
        { 0, 0, VK_FORMAT_R32G32B32_SFLOAT,  offsetof(SNVertex, px) },
        { 1, 0, VK_FORMAT_R32G32B32_SFLOAT,  offsetof(SNVertex, nx) },
        { 2, 0, VK_FORMAT_R32_UINT,          offsetof(SNVertex, mat) },
        { 3, 0, VK_FORMAT_R32_SFLOAT,        offsetof(SNVertex, tw) },
        { 4, 0, VK_FORMAT_R32_UINT,          offsetof(SNVertex, nmat) },
    };
    VkPipelineVertexInputStateCreateInfo vi = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO,
        .vertexBindingDescriptionCount = 1, .pVertexBindingDescriptions = &bind,
        .vertexAttributeDescriptionCount = 5, .pVertexAttributeDescriptions = attr,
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
        /* No face culling for the slice: depth testing handles self-occlusion,
         * and this removes any dependency on the world->Vulkan winding
         * orientation (y-down NDC). Culling is a later micro-optimisation. */
        .cullMode = VK_CULL_MODE_NONE,
        .frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE,
        .lineWidth = 1.0f,
    };
    VkPipelineMultisampleStateCreateInfo ms = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
        .rasterizationSamples = g->samples,
    };
    VkPipelineDepthStencilStateCreateInfo ds = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO,
        .depthTestEnable = VK_TRUE,
        .depthWriteEnable = VK_TRUE,
        .depthCompareOp = VK_COMPARE_OP_LESS,
    };
    VkPipelineColorBlendAttachmentState blend = {
        .blendEnable = VK_FALSE,
        .colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                          VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT,
    };
    VkPipelineColorBlendStateCreateInfo cb = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
        .attachmentCount = 1, .pAttachments = &blend,
    };
    VkDynamicState dyn[2] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR };
    VkPipelineDynamicStateCreateInfo dy = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
        .dynamicStateCount = 2, .pDynamicStates = dyn,
    };

    VkShaderModule vs = vk_create_shader_module(dev, mesh_vert_spv, mesh_vert_spv_len);
    VkShaderModule fs = vk_create_shader_module(dev, mesh_frag_spv, mesh_frag_spv_len);
    VkPipelineShaderStageCreateInfo stages[2] = {
        { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
          .stage = VK_SHADER_STAGE_VERTEX_BIT, .module = vs, .pName = "main" },
        { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
          .stage = VK_SHADER_STAGE_FRAGMENT_BIT, .module = fs, .pName = "main" },
    };
    VkGraphicsPipelineCreateInfo gp = {
        .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
        .stageCount = 2, .pStages = stages,
        .pVertexInputState = &vi,
        .pInputAssemblyState = &ia,
        .pViewportState = &vp,
        .pRasterizationState = &rs,
        .pMultisampleState = &ms,
        .pDepthStencilState = &ds,
        .pColorBlendState = &cb,
        .pDynamicState = &dy,
        .layout = g->mesh_layout,
        .renderPass = g->mesh_pass,
        .subpass = 0,
    };
    VkResult r = vkCreateGraphicsPipelines(dev, VK_NULL_HANDLE, 1, &gp, nullptr, &g->mesh_pipeline);

    /* wireframe variant (debug view 1): same state, line polygon mode,
     * no cull so thin edges stay visible from both sides */
    rs.polygonMode = VK_POLYGON_MODE_LINE;
    rs.cullMode = VK_CULL_MODE_NONE;
    r = r == VK_SUCCESS
        ? vkCreateGraphicsPipelines(dev, VK_NULL_HANDLE, 1, &gp, nullptr, &g->wire_pipeline)
        : r;
    vkDestroyShaderModule(dev, vs, nullptr);
    vkDestroyShaderModule(dev, fs, nullptr);
    if (r != VK_SUCCESS) {
        LOOM_ERR("[mesh] pipeline creation failed\n");
        return false;
    }

    /* shadow pipeline: vertex-only, depth bias to fight acne on the PCF side */
    VkShaderModule svs = vk_create_shader_module(dev, shadow_vert_spv, shadow_vert_spv_len);
    VkPipelineShaderStageCreateInfo sstage = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
        .stage = VK_SHADER_STAGE_VERTEX_BIT, .module = svs, .pName = "main",
    };
    VkPipelineDepthStencilStateCreateInfo sds = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO,
        .depthTestEnable = VK_TRUE,
        .depthWriteEnable = VK_TRUE,
        .depthCompareOp = VK_COMPARE_OP_LESS,
    };
    /* front-face cull for the shadow pass (Peter-panning stays small on
     * smooth SDF surfaces; the fragment bias handles the rest) */
    rs.polygonMode = VK_POLYGON_MODE_FILL;
    rs.cullMode = VK_CULL_MODE_NONE;
    VkGraphicsPipelineCreateInfo sg = {
        .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
        .stageCount = 1, .pStages = &sstage,
        .pVertexInputState = &vi,
        .pInputAssemblyState = &ia,
        .pViewportState = &vp,
        .pRasterizationState = &rs,
        .pMultisampleState = &(VkPipelineMultisampleStateCreateInfo){
            .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
            .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT,
        },
        .pDepthStencilState = &sds,
        .pColorBlendState = &(VkPipelineColorBlendStateCreateInfo){
            .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
            .attachmentCount = 0,
        },
        .pDynamicState = &dy,
        .layout = g->shadow_layout,
        .renderPass = g->shadow_pass,
        .subpass = 0,
    };
    r = vkCreateGraphicsPipelines(dev, VK_NULL_HANDLE, 1, &sg, nullptr, &g->shadow_pipeline);
    vkDestroyShaderModule(dev, svs, nullptr);
    if (r != VK_SUCCESS) {
        LOOM_ERR("[mesh] shadow pipeline creation failed\n");
        return false;
    }

    /* --- overlay pipeline (inside the backend's render pass) --- */
    VkDescriptorSetLayoutBinding ob[2] = {
        { 0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr },
        { 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr },
    };
    VkDescriptorSetLayoutCreateInfo odl = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .bindingCount = 2, .pBindings = ob,
    };
    if (vkCreateDescriptorSetLayout(dev, &odl, nullptr, &g->overlay_dsl) != VK_SUCCESS) return false;
    VkPushConstantRange opcr = {
        .stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT, .offset = 0, .size = 16,
    };
    VkPipelineLayoutCreateInfo opl = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
        .setLayoutCount = 1, .pSetLayouts = &g->overlay_dsl,
        .pushConstantRangeCount = 1, .pPushConstantRanges = &opcr,
    };
    if (vkCreatePipelineLayout(dev, &opl, nullptr, &g->overlay_layout) != VK_SUCCESS) return false;
    VkVertexInputBindingDescription qbind = {
        .binding = 0, .stride = 4 * sizeof(float), .inputRate = VK_VERTEX_INPUT_RATE_VERTEX,
    };
    VkVertexInputAttributeDescription qattr[2] = {
        { 0, 0, VK_FORMAT_R32G32_SFLOAT, 0 },
        { 1, 0, VK_FORMAT_R32G32_SFLOAT, 2 * sizeof(float) },
    };
    VkPipelineVertexInputStateCreateInfo qvi = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO,
        .vertexBindingDescriptionCount = 1, .pVertexBindingDescriptions = &qbind,
        .vertexAttributeDescriptionCount = 2, .pVertexAttributeDescriptions = qattr,
    };
    VkPipelineColorBlendAttachmentState oblend = {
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
    VkShaderModule ovs = vk_create_shader_module(dev, overlay_vert_spv, overlay_vert_spv_len);
    VkShaderModule ofs = vk_create_shader_module(dev, overlay_frag_spv, overlay_frag_spv_len);
    VkPipelineShaderStageCreateInfo ostages[2] = {
        { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
          .stage = VK_SHADER_STAGE_VERTEX_BIT, .module = ovs, .pName = "main" },
        { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
          .stage = VK_SHADER_STAGE_FRAGMENT_BIT, .module = ofs, .pName = "main" },
    };
    VkGraphicsPipelineCreateInfo ogp = {
        .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
        .stageCount = 2, .pStages = ostages,
        .pVertexInputState = &qvi,
        .pInputAssemblyState = &ia,
        .pViewportState = &vp,
        .pRasterizationState = &(VkPipelineRasterizationStateCreateInfo){
            .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
            .polygonMode = VK_POLYGON_MODE_FILL,
            .cullMode = VK_CULL_MODE_NONE,
            .lineWidth = 1.0f,
        },
        .pMultisampleState = &(VkPipelineMultisampleStateCreateInfo){
            .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
            .rasterizationSamples = ctx->msaa_samples,
        },
        .pColorBlendState = &(VkPipelineColorBlendStateCreateInfo){
            .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
            .attachmentCount = 1, .pAttachments = &oblend,
        },
        .pDynamicState = &dy,
        .layout = g->overlay_layout,
        .renderPass = ctx->render_pass,
        .subpass = 0,
    };
    r = vkCreateGraphicsPipelines(dev, VK_NULL_HANDLE, 1, &ogp, nullptr, &g->overlay_pipeline);
    vkDestroyShaderModule(dev, ovs, nullptr);
    vkDestroyShaderModule(dev, ofs, nullptr);
    if (r != VK_SUCCESS) {
        LOOM_ERR("[mesh] overlay pipeline creation failed\n");
        return false;
    }

    /* descriptor pool + sets */
    VkDescriptorPoolSize ps[3] = {
        { VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 2 * VK_MAX_FRAMES_IN_FLIGHT },
        { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
          (uint32_t)((2 + EDITOR_TEX_MAX) * VK_MAX_FRAMES_IN_FLIGHT + 3) },
        /* mesh sets: shadow + one albedo texture per slot; overlay: sn */
    };
    VkDescriptorPoolCreateInfo dp = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
        .maxSets = VK_MAX_FRAMES_IN_FLIGHT + 1,
        .poolSizeCount = 2, .pPoolSizes = ps,
    };
    if (vkCreateDescriptorPool(dev, &dp, nullptr, &g->pool) != VK_SUCCESS) return false;
    {
        VkDescriptorSetLayout layouts[VK_MAX_FRAMES_IN_FLIGHT];
        for (int i = 0; i < VK_MAX_FRAMES_IN_FLIGHT; ++i) layouts[i] = g->dsl;
        VkDescriptorSetAllocateInfo sa = {
            .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
            .descriptorPool = g->pool,
            .descriptorSetCount = VK_MAX_FRAMES_IN_FLIGHT,
            .pSetLayouts = layouts,
        };
        if (vkAllocateDescriptorSets(dev, &sa, g->sets) != VK_SUCCESS) return false;
    }
    {
        VkDescriptorSetAllocateInfo sa = {
            .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
            .descriptorPool = g->pool,
            .descriptorSetCount = 1,
            .pSetLayouts = &g->overlay_dsl,
        };
        if (vkAllocateDescriptorSets(dev, &sa, &g->overlay_set) != VK_SUCCESS) return false;
    }

    /* samplers + per-frame UBOs */
    VkSamplerCreateInfo rsi = {
        .sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
        .magFilter = VK_FILTER_LINEAR,
        .minFilter = VK_FILTER_LINEAR,
        .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
        .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
        .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
    };
    if (vkCreateSampler(dev, &rsi, nullptr, &g->resolve_sampler) != VK_SUCCESS) return false;
    if (vkCreateSampler(dev, &rsi, nullptr, &g->sn_sampler) != VK_SUCCESS) return false;
    /* albedo texture sampler: REPEAT — the uv comes from world xz, not [0,1] */
    VkSamplerCreateInfo tsi = {
        .sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
        .magFilter = VK_FILTER_LINEAR,
        .minFilter = VK_FILTER_LINEAR,
        .addressModeU = VK_SAMPLER_ADDRESS_MODE_REPEAT,
        .addressModeV = VK_SAMPLER_ADDRESS_MODE_REPEAT,
        .addressModeW = VK_SAMPLER_ADDRESS_MODE_REPEAT,
    };
    if (vkCreateSampler(dev, &tsi, nullptr, &g->tex_sampler) != VK_SUCCESS) return false;
    /* default albedo textures: 1x1 white per slot (TEXTURE off = no visible
     * change; unloaded slots sample white, i.e. plain material colour) */
    static const uint8_t white[4] = { 255, 255, 255, 255 };
    for (int s = 0; s < EDITOR_TEX_MAX; ++s)
        if (!mesh_gpu_create_tex_image(g, ctx, s, white, 1, 1)) return false;
    for (int i = 0; i < VK_MAX_FRAMES_IN_FLIGHT; ++i)
        if (!mesh_gpu_buffer(ctx, sizeof(MeshUBO), VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT,
                             &g->ubo_buf[i], &g->ubo_mem[i], &g->ubo_map[i]))
            return false;

    /* write the mesh sets (UBO + shadow sampler + one albedo texture per slot) */
    for (int i = 0; i < VK_MAX_FRAMES_IN_FLIGHT; ++i) {
        VkDescriptorBufferInfo bi = { g->ubo_buf[i], 0, sizeof(MeshUBO) };
        VkDescriptorImageInfo sii = { g->shadow_sampler, g->shadow_view,
                                      VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
        VkDescriptorImageInfo tii[EDITOR_TEX_MAX];
        for (int s = 0; s < EDITOR_TEX_MAX; ++s)
            tii[s] = (VkDescriptorImageInfo){ g->tex_sampler, g->tex_view[s],
                                              VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
        VkWriteDescriptorSet ws[2 + EDITOR_TEX_MAX] = {
            { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = g->sets[i],
              .dstBinding = 0, .descriptorCount = 1,
              .descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, .pBufferInfo = &bi },
            { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = g->sets[i],
              .dstBinding = 1, .descriptorCount = 1,
              .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &sii },
        };
        for (int s = 0; s < EDITOR_TEX_MAX; ++s)
            ws[2 + s] = (VkWriteDescriptorSet){
                .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = g->sets[i],
                .dstBinding = (uint32_t)(2 + s), .descriptorCount = 1,
                .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &tii[s] };
        vkUpdateDescriptorSets(dev, 2 + EDITOR_TEX_MAX, ws, 0, nullptr);
    }
    return true;
}

/** @brief Create the mesh GPU state on the backend's device. */
static bool mesh_gpu_init(MeshGpu* restrict g, RendererContext* restrict ctx,
                          uint32_t w, uint32_t h) {
    memset(g, 0, sizeof(*g));
    g->nosnclip = getenv("LOOM_MESH_NOSNCLIP") != nullptr;
    if (!mesh_gpu_create_shadow(g, ctx)) return false;
    if (!mesh_gpu_create_targets(g, ctx, w, h)) return false;
    if (!mesh_gpu_create_pipelines(g, ctx)) return false;
    mesh_gpu_write_overlay(g, ctx);   /* the set exists now */
    g->extra_count = 1;
    for (uint32_t i = 0; i < g->extra_count; ++i) {
        g->extra[i].cap = 64;
        for (int f = 0; f < VK_MAX_FRAMES_IN_FLIGHT; ++f)
            if (!mesh_gpu_buffer(ctx, 64, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT,
                                 &g->extra[i].buf[f], &g->extra[i].mem[f], &g->extra[i].map[f]))
                return false;
    }
    g->ok = true;
    LOOM_ERR("[mesh] GPU path ready: offscreen %ux%u MSAA x%u, shadow %u^2\n",
            w, h, (unsigned)ctx->msaa_samples, g->shadow_size);
    return true;
}

/** @brief Upload one mesh into its buffer if its revision moved.
 * @return 1 when a copy happened (buffer-upload metric). */
static uint32_t mesh_gpu_upload(RendererContext* restrict ctx, MeshGpu* restrict g,
                                MeshBuf* restrict b, const SNMesh* restrict m, uint32_t f) {
    if (m->vert_count == 0) return 0;
    const VkDeviceSize need = (VkDeviceSize)m->vert_count * sizeof(SNVertex);
    if (b->cap < need) {
        if (!mesh_gpu_grow(ctx, g, b, need)) return 0;
    }
    /* slot f is safe to write: renderer_begin_frame waited on frame f's fence,
     * so the GPU is done with the frame that last read this slot */
    if (b->rev[f] == m->revision && b->cap >= need) return 0;
    memcpy(b->map[f], m->v, (size_t)need);
    b->rev[f] = m->revision;
    b->flash = 1.0f;
    return 1;
}

/** @brief Copy a 2D RGBA8 image to a host buffer and write it as a PPM.
 *         Calls vkDeviceWaitIdle first so the content is settled. */
static void mesh_gpu_dump_image(RendererContext* restrict ctx, VkImage img,
                                uint32_t w, uint32_t h, const char* restrict path,
                                const char* restrict tag) {
    vkDeviceWaitIdle(ctx->device);
    const VkDeviceSize size = (VkDeviceSize)w * h * 4;
    VkBuffer buf = VK_NULL_HANDLE;
    VkDeviceMemory mem = VK_NULL_HANDLE;
    void* map = nullptr;
    if (!mesh_gpu_buffer(ctx, size, VK_BUFFER_USAGE_TRANSFER_DST_BIT, &buf, &mem, &map))
        { LOOM_ERR("[mesh] dump: buffer alloc failed\n"); return; }
    VkCommandBufferAllocateInfo cai = {
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
        .commandPool = ctx->command_pool, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
        .commandBufferCount = 1,
    };
    VkCommandBuffer dcmd;
    if (vkAllocateCommandBuffers(ctx->device, &cai, &dcmd) != VK_SUCCESS) return;
    vkBeginCommandBuffer(dcmd, &(VkCommandBufferBeginInfo){
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
        .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT });
    VkImageMemoryBarrier to_src = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
        .srcAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
        .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT,
        .oldLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
        .newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .image = img,
        .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 },
    };
    vkCmdPipelineBarrier(dcmd, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                         VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &to_src);
    VkBufferImageCopy region = {
        .bufferOffset = 0, .bufferRowLength = 0, .bufferImageHeight = 0,
        .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
        .imageOffset = { 0, 0, 0 }, .imageExtent = { w, h, 1 },
    };
    vkCmdCopyImageToBuffer(dcmd, img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, buf, 1, &region);
    VkImageMemoryBarrier to_shader = to_src;
    to_shader.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    to_shader.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    to_shader.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    to_shader.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    vkCmdPipelineBarrier(dcmd, VK_PIPELINE_STAGE_TRANSFER_BIT,
                         VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, nullptr, 0, nullptr, 1, &to_shader);
    vkEndCommandBuffer(dcmd);
    VkFence fence;
    vkCreateFence(ctx->device, &(VkFenceCreateInfo){ .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO },
                  nullptr, &fence);
    vkQueueSubmit(ctx->graphics_queue, 1, &(VkSubmitInfo){
        .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &dcmd },
        fence);
    vkWaitForFences(ctx->device, 1, &fence, VK_TRUE, UINT64_MAX);
    vkDestroyFence(ctx->device, fence, nullptr);
    vkFreeCommandBuffers(ctx->device, ctx->command_pool, 1, &dcmd);

    uint64_t nonzero = 0;
    const uint8_t* px = (const uint8_t*)map;
    for (uint32_t i = 0; i < w * h; ++i)
        if (px[i * 4] || px[i * 4 + 1] || px[i * 4 + 2] || px[i * 4 + 3]) ++nonzero;
    const uint8_t* c = px + (size_t)(h / 2 * w + w / 2) * 4;
    LOOM_ERR("[mesh] dump %s: %llu/%u px non-zero, center RGBA=(%u,%u,%u,%u)\n",
            tag, (unsigned long long)nonzero, w * h, c[0], c[1], c[2], c[3]);
    FILE* fp = fopen(path, "wb");
    if (fp) {
        fprintf(fp, "P6\n%u %u\n255\n", w, h);
        for (uint32_t i = 0; i < w * h; ++i)
            fwrite(px + (size_t)i * 4, 1, 3, fp);
        fclose(fp);
    }
    vkUnmapMemory(ctx->device, mem);
    vkDestroyBuffer(ctx->device, buf, nullptr);
    vkFreeMemory(ctx->device, mem, nullptr);
}

/**
 * @brief Read back the resolved offscreen mesh image + the GPU SN stencil
 *        layer and write PPMs. Debug tool (LOOM_MESH_DUMP=1): proves
 *        whether the mesh pass rendered (mesh_resolve.ppm) and what the
 *        overlay's clip input looks like on-device (mesh_sn.ppm).
 */
static void mesh_gpu_dump_resolve(MeshGpu* restrict g, RendererContext* restrict ctx,
                                  const char* restrict path) {
    mesh_gpu_dump_image(ctx, g->resolve_img, g->w, g->h, path, "resolve");
    mesh_gpu_dump_image(ctx, ctx->layers[5].image, g->w, g->h, "mesh_sn.ppm", "sn-layer");
}

/**
 * @brief One frame's mesh work: upload changed buffers, shadow pass, mesh
 *        pass. Records into the CURRENT command buffer — call after
 *        renderer_begin_frame() and before renderer_begin_render().
 * @return number of vertex-buffer uploads this frame.
 */
static uint32_t mesh_gpu_frame(MeshGpu* restrict g, RendererContext* restrict ctx,
                               const EditorCam* restrict cam, const EditorLight* restrict light,
                               const EditorPointLight* restrict points, uint32_t point_count,
                               const MaterialParams mats[8],
                               const SNMesh* restrict chunks, uint32_t chunk_count,
                               const SNMesh* restrict* restrict extra, const int32_t* restrict extra_ids,
                               uint32_t extra_count_in,
                               int debug_mode, const SField* restrict world,
                               const ltrb32u* restrict vp_bounds, uint32_t vp_node,
                               double upload_budget_s) {
    (void)vp_bounds;
    (void)extra_ids;
    if (!g->ok) return 0;
    const uint32_t f = ctx->current_frame;
    VkCommandBuffer cmd = ctx->command_buffers[f];
    mesh_gpu_retire_tick(ctx, g);
    g->time += 1.0 / 60.0;

    /* LOOM_MESH_DUMP=1: on the 4th frame, read back the resolved offscreen
     * image and write it as a PPM — splits "mesh pass rendered nothing"
     * from "overlay/composite dropped it". Done with its own one-time command
     * buffer BEFORE this frame's mesh pass is recorded (the image still
     * holds last frame's render). */
    if (g->frame_no == 3 && getenv("LOOM_MESH_DUMP"))
        mesh_gpu_dump_resolve(g, ctx, "mesh_resolve.ppm");
    ++g->frame_no;

    /* --- UBO --- */
    MeshUBO* ubo = (MeshUBO*)g->ubo_map[f];
    editor_cam_vp(cam, ubo->vp);
    editor_light_matrix(light, world->bmin, world->bmax, ubo->light_vp);
    ubo->sun[0] = light->dx; ubo->sun[1] = light->dy; ubo->sun[2] = light->dz;
    ubo->sun[3] = light->intensity;
    const float wl = sqrtf(cam->wx * cam->wx + cam->wy * cam->wy + cam->wz * cam->wz);
    ubo->view[0] = -cam->wx / wl; ubo->view[1] = -cam->wy / wl; ubo->view[2] = -cam->wz / wl;
    ubo->view[3] = 0.0f;
    ubo->params[0] = light->ambient;
    ubo->params[1] = (float)debug_mode;
    ubo->params[2] = (float)g->time;
    ubo->params[3] = (float)(point_count > EDITOR_MAX_POINT_LIGHTS ? EDITOR_MAX_POINT_LIGHTS : point_count);
    ubo->tex[0] = g->tex_on ? 1.0f : 0.0f;   /* TEXTURE checkbox */
    ubo->tex[1] = (float)world->bmin.x;     /* uv = (world - bmin) * inv_extent */
    ubo->tex[2] = (float)world->bmin.y;
    ubo->tex[3] = (float)g->tex_mode;        /* 0 planar, 1 triplanar */
    const float wex = (float)(world->bmax.x - world->bmin.x);
    const float wey = (float)(world->bmax.y - world->bmin.y);
    const float wez = (float)(world->bmax.z - world->bmin.z);
    ubo->tex2[0] = wex > 0.5f ? 1.0f / wex : 0.05f;   /* degenerate world: tile */
    ubo->tex2[1] = wey > 0.5f ? 1.0f / wey : 0.05f;
    ubo->tex2[2] = wez > 0.5f ? 1.0f / wez : 0.05f;
    ubo->tex2[3] = (float)world->bmin.z;
    ubo->tex3[0] = g->tex_blend_on ? 1.0f : 0.0f;   /* BLEND toggle: smooth 1/2 texture border */
    ubo->tex3[1] = 0.0f;
    ubo->tex3[2] = 0.0f;
    ubo->tex3[3] = 0.0f;
    for (int i = 0; i < 8; ++i) {
        ubo->mats[i][0] = mats[i].r;
        ubo->mats[i][1] = mats[i].g;
        ubo->mats[i][2] = mats[i].b;
        ubo->mats[i][3] = mats[i].rough;
    }
    for (int i = 0; i < EDITOR_MAX_POINT_LIGHTS; ++i) {
        if (i < (int)point_count) {
            ubo->points[i][0] = points[i].x;
            ubo->points[i][1] = points[i].y;
            ubo->points[i][2] = points[i].z;
            ubo->points[i][3] = points[i].intensity;
            ubo->pcols[i][0] = points[i].r;
            ubo->pcols[i][1] = points[i].g;
            ubo->pcols[i][2] = points[i].b;
            ubo->pcols[i][3] = 0.0f;
        } else {
            ubo->points[i][0] = 0.0f; ubo->points[i][1] = 0.0f;
            ubo->points[i][2] = 0.0f; ubo->points[i][3] = 0.0f;
            ubo->pcols[i][0] = 0.0f; ubo->pcols[i][1] = 0.0f;
            ubo->pcols[i][2] = 0.0f; ubo->pcols[i][3] = 0.0f;
        }
    }

    /* --- upload changed chunk meshes (only these copy) --- */
    if (g->buf_cap < chunk_count) {
        g->bufs = realloc(g->bufs, chunk_count * sizeof(MeshBuf));
        memset(g->bufs + g->buf_cap, 0, (chunk_count - g->buf_cap) * sizeof(MeshBuf));
        g->buf_cap = chunk_count;
    }
    /* --- upload changed chunk meshes (only these copy) — BUDGETED: a
     *     GENERATE drain can leave hundreds of freshly remeshed chunks whose
     *     revision moved; uploading all of them in one frame stalls the loop
     *     for seconds (per-buffer vkAllocateMemory/vkMapMemory). Stop after
     *     upload_budget_s; the rest upload on later frames (the per-slot rev
     *     check picks them up), so the mesh appears progressively. --- */
    uint32_t uploads = 0;
    const clock_t up0 = clock();
    double up_spent = 0.0;
    for (uint32_t i = 0; i < chunk_count; ++i) {
        if (i > 0 && up_spent >= upload_budget_s) break;
        uploads += mesh_gpu_upload(ctx, g, &g->bufs[i], &chunks[i], f);
        up_spent = (double)(clock() - up0) / CLOCKS_PER_SEC;
    }
    for (uint32_t i = 0; i < chunk_count; ++i)
        g->bufs[i].flash *= 0.85f;
    const uint32_t ec = extra_count_in < 2 ? extra_count_in : 2;
    for (uint32_t i = 0; i < ec; ++i) {
        uploads += mesh_gpu_upload(ctx, g, &g->extra[i], extra[i], f);
        g->extra[i].flash *= 0.85f;
    }
#if defined(LOOM_PERF)
    if (uploads > 0)
        LOOM_ERR("[perf] mesh_gpu uploads: %u in %.1fms (budget %.1fms)\n",
                uploads, up_spent * 1e3, upload_budget_s * 1e3);
#endif

    if (!g->diag_done) {
        g->diag_done = 1;
        uint32_t ne = 0;
        uint64_t vv = 0;
        for (uint32_t i = 0; i < chunk_count; ++i)
            if (chunks[i].vert_count) { ++ne; vv += chunks[i].vert_count; }
        LOOM_ERR("[mesh] first frame: %u/%u chunks non-empty, %llu verts, "
                        "%u uploads, clip=%s\n",
                ne, chunk_count, (unsigned long long)vv, uploads,
                g->nosnclip ? "BYPASSED" : "on");
    }

    /* --- shadow pass (depth-only) --- */
#if defined(LOOM_PERF)
    const clock_t sh0 = clock();
#endif
    VkClearDepthStencilValue scd = { 1.0f, 0 };
    VkRenderPassBeginInfo sb = {
        .sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,
        .renderPass = g->shadow_pass,
        .framebuffer = g->shadow_fb,
        .renderArea = { { 0, 0 }, { g->shadow_size, g->shadow_size } },
        .clearValueCount = 1,
        .pClearValues = &(VkClearValue){ .depthStencil = scd },
    };
    vkCmdBeginRenderPass(cmd, &sb, VK_SUBPASS_CONTENTS_INLINE);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, g->shadow_pipeline);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, g->shadow_layout,
                            0, 1, &g->sets[f], 0, nullptr);
    const VkViewport svp = { 0, 0, (float)g->shadow_size, (float)g->shadow_size, 0, 1 };
    vkCmdSetViewport(cmd, 0, 1, &svp);
    vkCmdSetScissor(cmd, 0, 1, &(VkRect2D){ { 0, 0 }, { g->shadow_size, g->shadow_size } });
    for (uint32_t i = 0; i < chunk_count; ++i) {
        if (chunks[i].vert_count == 0 || g->bufs[i].cap == 0) continue;
        const VkDeviceSize off = 0;
        vkCmdBindVertexBuffers(cmd, 0, 1, &g->bufs[i].buf[f], &off);
        vkCmdDraw(cmd, chunks[i].vert_count, 1, 0, 0);
    }
    for (uint32_t i = 0; i < ec; ++i) {
        if (extra[i]->vert_count == 0 || g->extra[i].cap == 0) continue;
        const VkDeviceSize off = 0;
        vkCmdBindVertexBuffers(cmd, 0, 1, &g->extra[i].buf[f], &off);
        vkCmdDraw(cmd, extra[i]->vert_count, 1, 0, 0);
    }
    vkCmdEndRenderPass(cmd);
#if defined(LOOM_PERF)
    const double sh_ms = (double)(clock() - sh0) / CLOCKS_PER_SEC * 1e3;
#endif

    /* shadow map: depth attachment -> sampled */
    {
        VkImageMemoryBarrier bar = {
            .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
            .srcAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
            .dstAccessMask = VK_ACCESS_SHADER_READ_BIT,
            .oldLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,  /* pass final */
            .newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = g->shadow_img,
            .subresourceRange = { VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1 },
        };
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT,
                             VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0,
                             0, nullptr, 0, nullptr, 1, &bar);
    }

    if (debug_mode == VP_MODE_SDF) {
        /* the software SDF-slice draws on NG; clear the mesh target so the
         * mesh overlay composites to fully transparent this frame (the
         * voxel WIREFRAME is an FG overlay and does NOT clear the mesh) */
        VkClearValue clears[3];
        memset(clears, 0, sizeof clears);
        clears[0].color = (VkClearColorValue){ { 0.0f, 0.0f, 0.0f, 0.0f } };   /* att 0: MSAA colour */
        clears[1].color = (VkClearColorValue){ { 0.0f, 0.0f, 0.0f, 0.0f } };   /* att 1: resolve (DONT_CARE) */
        clears[2].depthStencil = (VkClearDepthStencilValue){ 1.0f, 0 };        /* att 2: depth — MUST be 1.0 */
        VkRenderPassBeginInfo mb = {
            .sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,
            .renderPass = g->mesh_pass,
            .framebuffer = g->mesh_fb,
            .renderArea = { { 0, 0 }, { g->w, g->h } },
            .clearValueCount = 3,   /* attachments: 0 colour, 1 resolve, 2 depth */
            .pClearValues = clears,
        };
        vkCmdBeginRenderPass(cmd, &mb, VK_SUBPASS_CONTENTS_INLINE);
        vkCmdEndRenderPass(cmd);
        return uploads;
    }

    /* --- mesh pass (offscreen MSAA + depth) --- */
#if defined(LOOM_PERF)
    const clock_t mp0 = clock();
#endif
    VkClearValue clears[3] = {
        { .color = { { 0.0f, 0.0f, 0.0f, 0.0f } } },   /* att 0: MSAA colour */
        { .color = { { 0.0f, 0.0f, 0.0f, 0.0f } } },   /* att 1: resolve (DONT_CARE) */
        { .depthStencil = { 1.0f, 0 } },               /* att 2: depth — MUST be 1.0 */
    };
    VkRenderPassBeginInfo mb = {
        .sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,
        .renderPass = g->mesh_pass,
        .framebuffer = g->mesh_fb,
        .renderArea = { { 0, 0 }, { g->w, g->h } },
        .clearValueCount = 3,   /* one per attachment, indexed by attachment */
        .pClearValues = clears,
    };
    vkCmdBeginRenderPass(cmd, &mb, VK_SUBPASS_CONTENTS_INLINE);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS,
                      debug_mode == VP_MODE_WIREFRAME ? g->wire_pipeline : g->mesh_pipeline);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, g->mesh_layout,
                            0, 1, &g->sets[f], 0, nullptr);
    /* Y-flip viewport, same convention as the backend's pass: the camera
     * writes y-down NDC (ndc.y = +1 is the TOP of the field), and the
     * negative-height viewport maps that to image row 0 — keeping the
     * offscreen image 1:1 with the overlay quad's UV sampling. A positive
     * height here renders the whole scene upside-down. */
    const VkViewport mvp = { 0, (float)g->h, (float)g->w, -(float)g->h, 0, 1 };
    vkCmdSetViewport(cmd, 0, 1, &mvp);
    vkCmdSetScissor(cmd, 0, 1, &(VkRect2D){ { 0, 0 }, { g->w, g->h } });
    const VkDeviceSize off = 0;
    for (uint32_t i = 0; i < chunk_count; ++i) {
        if (chunks[i].vert_count == 0 || g->bufs[i].cap == 0) continue;
        const float pc[4] = { g->bufs[i].flash, (float)i, 0, 0 };
        vkCmdPushConstants(cmd, g->mesh_layout,
                           VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
                           0, sizeof pc, pc);
        vkCmdBindVertexBuffers(cmd, 0, 1, &g->bufs[i].buf[f], &off);
        vkCmdDraw(cmd, chunks[i].vert_count, 1, 0, 0);
    }
    for (uint32_t i = 0; i < ec; ++i) {
        if (extra[i]->vert_count == 0 || g->extra[i].cap == 0) continue;
        const float pc[4] = { 0.0f, -1.0f, 0, 0 };
        vkCmdPushConstants(cmd, g->mesh_layout,
                           VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
                           0, sizeof pc, pc);
        vkCmdBindVertexBuffers(cmd, 0, 1, &g->extra[i].buf[f], &off);
        vkCmdDraw(cmd, extra[i]->vert_count, 1, 0, 0);
    }
    vkCmdEndRenderPass(cmd);

    /* resolved image: colour attachment -> sampled (before the backend pass) */
    {
        VkImageMemoryBarrier bar = {
            .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
            .srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
            .dstAccessMask = VK_ACCESS_SHADER_READ_BIT,
            .oldLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,  /* pass final */
            .newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = g->resolve_img,
            .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 },
        };
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                             VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0,
                             0, nullptr, 0, nullptr, 1, &bar);
    }
#if defined(LOOM_PERF)
    LOOM_ERR("[perf] mesh_gpu frame: uploads %u %.1fms | shadow %.1fms | meshpass %.1fms\n",
            uploads, up_spent * 1e3, sh_ms,
            (double)(clock() - mp0) / CLOCKS_PER_SEC * 1e3);
#endif
    return uploads;
}

/**
 * @brief Draw the mesh overlay inside the backend's render pass (after the
 *        NG layer, before FG). Clips to the viewport node via the SN stencil.
 */
static void mesh_gpu_draw(MeshGpu* restrict g, RendererContext* restrict ctx,
                          uint32_t vp_node) {
    if (!g->ok) return;
    VkCommandBuffer cmd = ctx->command_buffers[ctx->current_frame];
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, g->overlay_pipeline);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, g->overlay_layout,
                            0, 1, &g->overlay_set, 0, nullptr);
    const float pc[4] = { (float)vp_node, (float)g->nosnclip, 0, 0 };
    vkCmdPushConstants(cmd, g->overlay_layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof pc, pc);
    const VkDeviceSize off = 0;
    vkCmdBindVertexBuffers(cmd, 0, 1, &ctx->quad_vbo, &off);
    vkCmdDraw(cmd, 6, 1, 0, 0);
}

/** @brief Resize the offscreen targets (window resize). */
static void mesh_gpu_resize(MeshGpu* restrict g, RendererContext* restrict ctx,
                            uint32_t w, uint32_t h) {
    if (!g->ok) return;
    if (w == g->w && h == g->h) return;   /* startup sends a same-size event */
    vkDeviceWaitIdle(ctx->device);
    if (!mesh_gpu_create_targets(g, ctx, w, h)) {
        LOOM_ERR("[mesh] offscreen resize failed — mesh path disabled\n");
        g->ok = false;
    }
}

/** @brief Destroy all mesh GPU resources (device still alive). */
/**
 * @brief Drop ALL per-chunk vertex buffers (and the retire ring) — used when
 *        the world is re-initialised (terragen SIZE X/Y change): chunk indices
 *        restart from 0, so stale buffers and their revision stamps must go.
 *        Offscreen targets, pipelines and the extra meshes stay alive.
 */
static void mesh_gpu_reset_chunks(MeshGpu* restrict g, RendererContext* restrict ctx) {
    if (!g->ok) return;
    vkDeviceWaitIdle(ctx->device);
    VkDevice dev = ctx->device;
    for (uint32_t i = 0; i < g->buf_cap; ++i)
        for (int f = 0; f < VK_MAX_FRAMES_IN_FLIGHT; ++f) {
            if (g->bufs[i].map[f]) vkUnmapMemory(dev, g->bufs[i].mem[f]);
            vkDestroyBuffer(dev, g->bufs[i].buf[f], nullptr);
            vkFreeMemory(dev, g->bufs[i].mem[f], nullptr);
        }
    free(g->bufs);
    g->bufs = nullptr;
    g->buf_cap = 0;
    for (uint32_t i = 0; i < g->retired_count; ++i) {
        if (g->retired[i].map) vkUnmapMemory(dev, g->retired[i].mem);
        vkDestroyBuffer(dev, g->retired[i].buf, nullptr);
        vkFreeMemory(dev, g->retired[i].mem, nullptr);
    }
    g->retired_count = 0;
}

static void mesh_gpu_destroy(MeshGpu* restrict g, RendererContext* restrict ctx) {
    if (!g->ok) return;
    vkDeviceWaitIdle(ctx->device);
    VkDevice dev = ctx->device;
    for (uint32_t i = 0; i < g->buf_cap; ++i)
        for (int f = 0; f < VK_MAX_FRAMES_IN_FLIGHT; ++f) {
            if (g->bufs[i].map[f]) vkUnmapMemory(dev, g->bufs[i].mem[f]);
            vkDestroyBuffer(dev, g->bufs[i].buf[f], nullptr);
            vkFreeMemory(dev, g->bufs[i].mem[f], nullptr);
        }
    free(g->bufs);
    for (uint32_t i = 0; i < 2; ++i)
        for (int f = 0; f < VK_MAX_FRAMES_IN_FLIGHT; ++f) {
            if (g->extra[i].map[f]) vkUnmapMemory(dev, g->extra[i].mem[f]);
            vkDestroyBuffer(dev, g->extra[i].buf[f], nullptr);
            vkFreeMemory(dev, g->extra[i].mem[f], nullptr);
        }
    for (uint32_t i = 0; i < g->retired_count; ++i) {
        if (g->retired[i].map) vkUnmapMemory(dev, g->retired[i].mem);
        vkDestroyBuffer(dev, g->retired[i].buf, nullptr);
        vkFreeMemory(dev, g->retired[i].mem, nullptr);
    }
    for (int i = 0; i < VK_MAX_FRAMES_IN_FLIGHT; ++i) {
        if (g->ubo_map[i]) vkUnmapMemory(dev, g->ubo_mem[i]);
        vkDestroyBuffer(dev, g->ubo_buf[i], nullptr);
        vkFreeMemory(dev, g->ubo_mem[i], nullptr);
    }
    vkDestroySampler(dev, g->resolve_sampler, nullptr);
    vkDestroySampler(dev, g->sn_sampler, nullptr);
    vkDestroySampler(dev, g->shadow_sampler, nullptr);
    vkDestroySampler(dev, g->tex_sampler, nullptr);
    for (int s = 0; s < EDITOR_TEX_MAX; ++s) {
        if (g->tex_view[s]) vkDestroyImageView(dev, g->tex_view[s], nullptr);
        if (g->tex_img[s])  vkDestroyImage(dev, g->tex_img[s], nullptr);
        if (g->tex_mem[s])  vkFreeMemory(dev, g->tex_mem[s], nullptr);
        if (g->tex_old_view[s]) vkDestroyImageView(dev, g->tex_old_view[s], nullptr);
        if (g->tex_old_img[s])  vkDestroyImage(dev, g->tex_old_img[s], nullptr);
        if (g->tex_old_mem[s])  vkFreeMemory(dev, g->tex_old_mem[s], nullptr);
    }
    vkDestroyImageView(dev, g->shadow_view, nullptr);
    vkDestroyImage(dev, g->shadow_img, nullptr);
    vkFreeMemory(dev, g->shadow_mem, nullptr);
    vkDestroyFramebuffer(dev, g->shadow_fb, nullptr);
    vkDestroyRenderPass(dev, g->shadow_pass, nullptr);
    vkDestroyImageView(dev, g->color_view, nullptr);
    vkDestroyImageView(dev, g->depth_view, nullptr);
    vkDestroyImageView(dev, g->resolve_view, nullptr);
    vkDestroyImage(dev, g->color_img, nullptr);
    vkDestroyImage(dev, g->depth_img, nullptr);
    vkDestroyImage(dev, g->resolve_img, nullptr);
    vkFreeMemory(dev, g->color_mem, nullptr);
    vkFreeMemory(dev, g->depth_mem, nullptr);
    vkFreeMemory(dev, g->resolve_mem, nullptr);
    vkDestroyFramebuffer(dev, g->mesh_fb, nullptr);
    vkDestroyRenderPass(dev, g->mesh_pass, nullptr);
    vkDestroyPipeline(dev, g->mesh_pipeline, nullptr);
    vkDestroyPipeline(dev, g->wire_pipeline, nullptr);
    vkDestroyPipeline(dev, g->shadow_pipeline, nullptr);
    vkDestroyPipeline(dev, g->overlay_pipeline, nullptr);
    vkDestroyPipelineLayout(dev, g->mesh_layout, nullptr);
    vkDestroyPipelineLayout(dev, g->shadow_layout, nullptr);
    vkDestroyPipelineLayout(dev, g->overlay_layout, nullptr);
    vkDestroyDescriptorSetLayout(dev, g->dsl, nullptr);
    vkDestroyDescriptorSetLayout(dev, g->overlay_dsl, nullptr);
    vkDestroyDescriptorPool(dev, g->pool, nullptr);
    memset(g, 0, sizeof(*g));
}

#endif /* LOOM_RENDERER_VULKAN */
