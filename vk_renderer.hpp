// Two-pass Vulkan renderer for Koi Pond (compute cell-grid + fullscreen glyph blit).
// Keeps CPU work per frame to ~0.015 ms (only 3 fish spines + 5.4 KB UBO upload).
#pragma once

#include "vk_min.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

// Embedded SPIR-V shaders generated at build time.
#include "pond_blit_frag_spv.h"
#include "pond_blit_vert_spv.h"
#include "pond_grid_comp_spv.h"

namespace vkpond {

struct GpuFin {
    float root[2];
    float axis[2];
    float len, inv_len, width, inv_width;
    float sweep, bend, light;
    uint32_t color_idx;
    uint32_t is_tail, pad0, pad1, pad2;
};
static_assert(sizeof(GpuFin) == 64, "GpuFin std430 size mismatch");

struct GpuFish {
    int32_t bbox[4];
    int32_t eyes[4];
    float L, inv_L, depth, seg_half;
    int32_t id, pad0, pad1, pad2;
    GpuFin fins[5];
    float spine_mid_dir[38][4];
    float seg_r[38][4];
};
static_assert(sizeof(GpuFish) == 1600, "GpuFish std430 size mismatch");

struct GpuFrame {
    int32_t w, h, cw, ch, cols, rows;
    float unit, t;
    uint32_t pal[18];
    uint32_t pad_u0, pad_u1;
    float wave_data[31][4];
    float ring_data[4][4];
    GpuFish fishes[3];
};
static_assert(sizeof(GpuFrame) == 5472, "GpuFrame std430 size mismatch");

struct BlitPushConstants {
    int32_t cw, ch, cols;
    uint32_t water_rgb;
};

struct VkBuf {
    VkBuffer buf = VK_NULL_HANDLE;
    VkDeviceMemory mem = VK_NULL_HANDLE;
    void *mapped = nullptr;
    VkDeviceSize size = 0;

    void destroy(VkDevice dev) {
        if (mapped) {
            vkUnmapMemory(dev, mem);
            mapped = nullptr;
        }
        if (buf) {
            vkDestroyBuffer(dev, buf, nullptr);
            buf = VK_NULL_HANDLE;
        }
        if (mem) {
            vkFreeMemory(dev, mem, nullptr);
            mem = VK_NULL_HANDLE;
        }
        size = 0;
    }
};

struct VkContext {
    VkInstance instance = VK_NULL_HANDLE;
    VkPhysicalDevice phys = VK_NULL_HANDLE;
    VkDevice device = VK_NULL_HANDLE;
    VkQueue queue = VK_NULL_HANDLE;
    uint32_t queue_family = 0;
    VkPhysicalDeviceMemoryProperties mem_props{};
    VkCommandPool cmd_pool = VK_NULL_HANDLE;

    VkShaderModule comp_mod = VK_NULL_HANDLE;
    VkShaderModule vert_mod = VK_NULL_HANDLE;
    VkShaderModule frag_mod = VK_NULL_HANDLE;

    VkDescriptorSetLayout comp_dsl = VK_NULL_HANDLE;
    VkDescriptorSetLayout blit_dsl = VK_NULL_HANDLE;
    VkPipelineLayout comp_layout = VK_NULL_HANDLE;
    VkPipelineLayout blit_layout = VK_NULL_HANDLE;
    VkPipeline comp_pipeline = VK_NULL_HANDLE;
    VkSampler atlas_sampler = VK_NULL_HANDLE;

    bool init() {
        VkApplicationInfo app_info{};
        app_info.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
        app_info.pApplicationName = "koi-pond";
        app_info.apiVersion = VK_MAKE_VERSION(1, 0, 0);

        const char *inst_exts[] = {"VK_KHR_surface", "VK_KHR_wayland_surface"};
        VkInstanceCreateInfo ici{};
        ici.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
        ici.pApplicationInfo = &app_info;
        ici.enabledExtensionCount = 2;
        ici.ppEnabledExtensionNames = inst_exts;

        if (vkCreateInstance(&ici, nullptr, &instance) != VK_SUCCESS)
            return false;

        uint32_t dev_count = 0;
        vkEnumeratePhysicalDevices(instance, &dev_count, nullptr);
        if (dev_count == 0) {
            destroy();
            return false;
        }
        std::vector<VkPhysicalDevice> devs(dev_count);
        vkEnumeratePhysicalDevices(instance, &dev_count, devs.data());

        // Prefer real hardware GPU (integrated or discrete); avoid software lavapipe.
        int best_score = -1;
        for (VkPhysicalDevice d : devs) {
            VkPhysicalDeviceProperties props{};
            vkGetPhysicalDeviceProperties(d, &props);
            if (props.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU)
                continue;
            uint32_t qcount = 0;
            vkGetPhysicalDeviceQueueFamilyProperties(d, &qcount, nullptr);
            std::vector<VkQueueFamilyProperties> qprops(qcount);
            vkGetPhysicalDeviceQueueFamilyProperties(d, &qcount, qprops.data());
            int qidx = -1;
            for (uint32_t i = 0; i < qcount; i++) {
                if ((qprops[i].queueFlags & (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT)) ==
                    (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT)) {
                    qidx = int(i);
                    break;
                }
            }
            if (qidx < 0)
                continue;
            int score = (props.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU) ? 100
                        : (props.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU ? 80 : 10);
            if (score > best_score) {
                best_score = score;
                phys = d;
                queue_family = uint32_t(qidx);
            }
        }
        if (!phys) {
            destroy();
            return false;
        }
        vkGetPhysicalDeviceMemoryProperties(phys, &mem_props);

        float prio = 1.0f;
        VkDeviceQueueCreateInfo qci{};
        qci.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
        qci.queueFamilyIndex = queue_family;
        qci.queueCount = 1;
        qci.pQueuePriorities = &prio;

        const char *dev_exts[] = {"VK_KHR_swapchain"};
        VkDeviceCreateInfo dci{};
        dci.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
        dci.queueCreateInfoCount = 1;
        dci.pQueueCreateInfos = &qci;
        dci.enabledExtensionCount = 1;
        dci.ppEnabledExtensionNames = dev_exts;

        if (vkCreateDevice(phys, &dci, nullptr, &device) != VK_SUCCESS) {
            destroy();
            return false;
        }
        vkGetDeviceQueue(device, queue_family, 0, &queue);

        VkCommandPoolCreateInfo cpci{};
        cpci.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
        cpci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
        cpci.queueFamilyIndex = queue_family;
        if (vkCreateCommandPool(device, &cpci, nullptr, &cmd_pool) != VK_SUCCESS) {
            destroy();
            return false;
        }

        auto make_shader = [&](const unsigned char *code, size_t len, VkShaderModule &mod) {
            VkShaderModuleCreateInfo smci{};
            smci.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
            smci.codeSize = len;
            smci.pCode = reinterpret_cast<const uint32_t *>(code);
            return vkCreateShaderModule(device, &smci, nullptr, &mod) == VK_SUCCESS;
        };
        if (!make_shader(pond_grid_comp_spv, pond_grid_comp_spv_len, comp_mod) ||
            !make_shader(pond_blit_vert_spv, pond_blit_vert_spv_len, vert_mod) ||
            !make_shader(pond_blit_frag_spv, pond_blit_frag_spv_len, frag_mod)) {
            destroy();
            return false;
        }

        // Compute descriptor set layout: 3 SSBOs (frame, lily, cell)
        VkDescriptorSetLayoutBinding comp_binds[3]{};
        for (uint32_t i = 0; i < 3; i++) {
            comp_binds[i].binding = i;
            comp_binds[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            comp_binds[i].descriptorCount = 1;
            comp_binds[i].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
        }
        VkDescriptorSetLayoutCreateInfo cdsl{};
        cdsl.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
        cdsl.bindingCount = 3;
        cdsl.pBindings = comp_binds;
        if (vkCreateDescriptorSetLayout(device, &cdsl, nullptr, &comp_dsl) != VK_SUCCESS) {
            destroy();
            return false;
        }

        // Blit descriptor set layout: 1 SSBO (cell) + 1 sampler2D (glyph atlas)
        VkDescriptorSetLayoutBinding blit_binds[2]{};
        blit_binds[0].binding = 0;
        blit_binds[0].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        blit_binds[0].descriptorCount = 1;
        blit_binds[0].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
        blit_binds[1].binding = 1;
        blit_binds[1].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        blit_binds[1].descriptorCount = 1;
        blit_binds[1].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
        VkDescriptorSetLayoutCreateInfo bdsl{};
        bdsl.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
        bdsl.bindingCount = 2;
        bdsl.pBindings = blit_binds;
        if (vkCreateDescriptorSetLayout(device, &bdsl, nullptr, &blit_dsl) != VK_SUCCESS) {
            destroy();
            return false;
        }

        VkPipelineLayoutCreateInfo cpl{};
        cpl.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
        cpl.setLayoutCount = 1;
        cpl.pSetLayouts = &comp_dsl;
        if (vkCreatePipelineLayout(device, &cpl, nullptr, &comp_layout) != VK_SUCCESS) {
            destroy();
            return false;
        }

        VkPushConstantRange pcr{VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(BlitPushConstants)};
        VkPipelineLayoutCreateInfo bpl{};
        bpl.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
        bpl.setLayoutCount = 1;
        bpl.pSetLayouts = &blit_dsl;
        bpl.pushConstantRangeCount = 1;
        bpl.pPushConstantRanges = &pcr;
        if (vkCreatePipelineLayout(device, &bpl, nullptr, &blit_layout) != VK_SUCCESS) {
            destroy();
            return false;
        }

        VkComputePipelineCreateInfo cp{};
        cp.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
        cp.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        cp.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
        cp.stage.module = comp_mod;
        cp.stage.pName = "main";
        cp.layout = comp_layout;
        if (vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &cp, nullptr, &comp_pipeline) !=
            VK_SUCCESS) {
            destroy();
            return false;
        }

        VkSamplerCreateInfo sci{};
        sci.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
        sci.magFilter = VK_FILTER_NEAREST;
        sci.minFilter = VK_FILTER_NEAREST;
        sci.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
        sci.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        sci.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        if (vkCreateSampler(device, &sci, nullptr, &atlas_sampler) != VK_SUCCESS) {
            destroy();
            return false;
        }
        return true;
    }

    int find_mem_type(uint32_t bits, VkFlags req) const {
        for (uint32_t i = 0; i < mem_props.memoryTypeCount; i++) {
            if ((bits & (1u << i)) && (mem_props.memoryTypes[i].propertyFlags & req) == req)
                return int(i);
        }
        return -1;
    }

    bool create_buffer(VkDeviceSize sz, VkFlags usage, VkFlags mem_flags, VkBuf &out,
                       bool map = false) const {
        VkBufferCreateInfo bci{};
        bci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        bci.size = sz;
        bci.usage = usage;
        bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        if (vkCreateBuffer(device, &bci, nullptr, &out.buf) != VK_SUCCESS)
            return false;
        VkMemoryRequirements mr{};
        vkGetBufferMemoryRequirements(device, out.buf, &mr);
        int mt = find_mem_type(mr.memoryTypeBits, mem_flags);
        if (mt < 0) {
            out.destroy(device);
            return false;
        }
        VkMemoryAllocateInfo mai{};
        mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        mai.allocationSize = mr.size;
        mai.memoryTypeIndex = uint32_t(mt);
        if (vkAllocateMemory(device, &mai, nullptr, &out.mem) != VK_SUCCESS ||
            vkBindBufferMemory(device, out.buf, out.mem, 0) != VK_SUCCESS) {
            out.destroy(device);
            return false;
        }
        out.size = sz;
        if (map && vkMapMemory(device, out.mem, 0, sz, 0, &out.mapped) != VK_SUCCESS) {
            out.destroy(device);
            return false;
        }
        return true;
    }

    void destroy() {
        if (device) {
            vkDeviceWaitIdle(device);
            if (atlas_sampler)
                vkDestroySampler(device, atlas_sampler, nullptr);
            if (comp_pipeline)
                vkDestroyPipeline(device, comp_pipeline, nullptr);
            if (comp_layout)
                vkDestroyPipelineLayout(device, comp_layout, nullptr);
            if (blit_layout)
                vkDestroyPipelineLayout(device, blit_layout, nullptr);
            if (comp_dsl)
                vkDestroyDescriptorSetLayout(device, comp_dsl, nullptr);
            if (blit_dsl)
                vkDestroyDescriptorSetLayout(device, blit_dsl, nullptr);
            if (comp_mod)
                vkDestroyShaderModule(device, comp_mod, nullptr);
            if (vert_mod)
                vkDestroyShaderModule(device, vert_mod, nullptr);
            if (frag_mod)
                vkDestroyShaderModule(device, frag_mod, nullptr);
            if (cmd_pool)
                vkDestroyCommandPool(device, cmd_pool, nullptr);
            vkDestroyDevice(device, nullptr);
        }
        if (instance)
            vkDestroyInstance(instance, nullptr);
        instance = VK_NULL_HANDLE;
        phys = VK_NULL_HANDLE;
        device = VK_NULL_HANDLE;
        queue = VK_NULL_HANDLE;
        queue_family = 0;
        cmd_pool = VK_NULL_HANDLE;
        comp_mod = vert_mod = frag_mod = VK_NULL_HANDLE;
        comp_dsl = blit_dsl = VK_NULL_HANDLE;
        comp_layout = blit_layout = VK_NULL_HANDLE;
        comp_pipeline = VK_NULL_HANDLE;
        atlas_sampler = VK_NULL_HANDLE;
    }

    ~VkContext() { destroy(); }
};

struct VkOutput {
    VkContext *ctx = nullptr;
    VkSurfaceKHR surface = VK_NULL_HANDLE;
    VkSwapchainKHR swapchain = VK_NULL_HANDLE;
    int32_t format = VK_FORMAT_B8G8R8A8_UNORM;
    int width = 0, height = 0;

    VkRenderPass render_pass = VK_NULL_HANDLE;
    VkPipeline blit_pipeline = VK_NULL_HANDLE;
    std::vector<VkImage> swap_images;
    std::vector<VkImageView> swap_views;
    std::vector<VkFramebuffer> framebuffers;

    VkBuf frame_buf;
    VkBuf lily_buf;
    VkBuf cell_buf;
    VkImage atlas_img = VK_NULL_HANDLE;
    VkDeviceMemory atlas_mem = VK_NULL_HANDLE;
    VkImageView atlas_view = VK_NULL_HANDLE;

    VkDescriptorPool desc_pool = VK_NULL_HANDLE;
    VkDescriptorSet comp_ds = VK_NULL_HANDLE;
    VkDescriptorSet blit_ds = VK_NULL_HANDLE;

    VkCommandBuffer upload_cmd = VK_NULL_HANDLE;
    std::vector<VkCommandBuffer> draw_cmds;
    VkSemaphore img_avail = VK_NULL_HANDLE;
    VkSemaphore render_done = VK_NULL_HANDLE;
    VkFence in_flight = VK_NULL_HANDLE;

    std::array<uint32_t, 18> uploaded_pal{};
    bool pal_uploaded = false;
    bool cmds_recorded = false;

    template <class PondT>
    bool init(VkContext *c, wl_display *dpy, wl_surface *wl_surf, int w, int h, PondT &pond) {
        destroy();
        ctx = c;
        width = w;
        height = h;

        VkWaylandSurfaceCreateInfoKHR wsci{};
        wsci.sType = VK_STRUCTURE_TYPE_WAYLAND_SURFACE_CREATE_INFO_KHR;
        wsci.display = dpy;
        wsci.surface = wl_surf;
        if (vkCreateWaylandSurfaceKHR(ctx->instance, &wsci, nullptr, &surface) != VK_SUCCESS)
            return false;

        VkBool32 supported = VK_FALSE;
        vkGetPhysicalDeviceSurfaceSupportKHR(ctx->phys, ctx->queue_family, surface, &supported);
        if (!supported) {
            destroy();
            return false;
        }

        VkSurfaceCapabilitiesKHR caps{};
        vkGetPhysicalDeviceSurfaceCapabilitiesKHR(ctx->phys, surface, &caps);
        uint32_t fmt_count = 0;
        vkGetPhysicalDeviceSurfaceFormatsKHR(ctx->phys, surface, &fmt_count, nullptr);
        std::vector<VkSurfaceFormatKHR> fmts(fmt_count);
        vkGetPhysicalDeviceSurfaceFormatsKHR(ctx->phys, surface, &fmt_count, fmts.data());
        format = fmts.empty() ? VK_FORMAT_B8G8R8A8_UNORM : fmts[0].format;
        for (const auto &f : fmts) {
            if (f.format == VK_FORMAT_B8G8R8A8_UNORM || f.format == VK_FORMAT_R8G8B8A8_UNORM) {
                format = f.format;
                break;
            }
        }

        uint32_t pm_count = 0;
        vkGetPhysicalDeviceSurfacePresentModesKHR(ctx->phys, surface, &pm_count, nullptr);
        std::vector<int32_t> pms(pm_count);
        if (pm_count)
            vkGetPhysicalDeviceSurfacePresentModesKHR(ctx->phys, surface, &pm_count, pms.data());
        int32_t present_mode = VK_PRESENT_MODE_FIFO_KHR;
        for (int32_t pm : pms) {
            if (pm == VK_PRESENT_MODE_MAILBOX_KHR) {
                present_mode = VK_PRESENT_MODE_MAILBOX_KHR;
                break;
            }
            if (pm == VK_PRESENT_MODE_IMMEDIATE_KHR)
                present_mode = VK_PRESENT_MODE_IMMEDIATE_KHR;
        }

        uint32_t img_count = std::max(caps.minImageCount, 2u);
        if (caps.maxImageCount > 0 && img_count > caps.maxImageCount)
            img_count = caps.maxImageCount;

        VkSwapchainCreateInfoKHR sc{};
        sc.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR;
        sc.surface = surface;
        sc.minImageCount = img_count;
        sc.imageFormat = format;
        sc.imageColorSpace = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
        sc.imageExtent = {uint32_t(w), uint32_t(h)};
        sc.imageArrayLayers = 1;
        sc.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
        sc.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
        sc.preTransform = caps.currentTransform;
        sc.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
        sc.presentMode = present_mode;
        sc.clipped = VK_TRUE;
        if (vkCreateSwapchainKHR(ctx->device, &sc, nullptr, &swapchain) != VK_SUCCESS) {
            destroy();
            return false;
        }

        uint32_t sc_count = 0;
        vkGetSwapchainImagesKHR(ctx->device, swapchain, &sc_count, nullptr);
        swap_images.resize(sc_count);
        vkGetSwapchainImagesKHR(ctx->device, swapchain, &sc_count, swap_images.data());

        // Render pass
        VkAttachmentDescription att{};
        att.format = format;
        att.samples = VK_SAMPLE_COUNT_1_BIT;
        att.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        att.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        att.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        att.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        att.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        att.finalLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;

        VkAttachmentReference ref{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
        VkSubpassDescription sub{};
        sub.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
        sub.colorAttachmentCount = 1;
        sub.pColorAttachments = &ref;

        VkSubpassDependency dep{};
        dep.srcSubpass = VK_SUBPASS_EXTERNAL;
        dep.dstSubpass = 0;
        dep.srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        dep.dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        dep.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;

        VkRenderPassCreateInfo rpci{};
        rpci.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
        rpci.attachmentCount = 1;
        rpci.pAttachments = &att;
        rpci.subpassCount = 1;
        rpci.pSubpasses = &sub;
        rpci.dependencyCount = 1;
        rpci.pDependencies = &dep;
        if (vkCreateRenderPass(ctx->device, &rpci, nullptr, &render_pass) != VK_SUCCESS) {
            destroy();
            return false;
        }

        // Graphics pipeline (fullscreen triangle)
        VkPipelineShaderStageCreateInfo stages[2]{};
        stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
        stages[0].module = ctx->vert_mod;
        stages[0].pName = "main";
        stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
        stages[1].module = ctx->frag_mod;
        stages[1].pName = "main";

        VkPipelineVertexInputStateCreateInfo vi{};
        vi.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
        VkPipelineInputAssemblyStateCreateInfo ia{};
        ia.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
        ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        VkPipelineViewportStateCreateInfo vp{};
        vp.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
        vp.viewportCount = 1;
        vp.scissorCount = 1;
        VkPipelineRasterizationStateCreateInfo rs{};
        rs.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
        rs.polygonMode = VK_POLYGON_MODE_FILL;
        rs.cullMode = VK_CULL_MODE_NONE;
        rs.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
        rs.lineWidth = 1.0f;
        VkPipelineMultisampleStateCreateInfo ms{};
        ms.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
        ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
        VkPipelineColorBlendAttachmentState cba{};
        cba.colorWriteMask = 0xf;
        VkPipelineColorBlendStateCreateInfo cb{};
        cb.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
        cb.attachmentCount = 1;
        cb.pAttachments = &cba;
        int32_t dyn_states[2] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
        VkPipelineDynamicStateCreateInfo ds{};
        ds.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
        ds.dynamicStateCount = 2;
        ds.pDynamicStates = dyn_states;

        VkGraphicsPipelineCreateInfo gpci{};
        gpci.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
        gpci.stageCount = 2;
        gpci.pStages = stages;
        gpci.pVertexInputState = &vi;
        gpci.pInputAssemblyState = &ia;
        gpci.pViewportState = &vp;
        gpci.pRasterizationState = &rs;
        gpci.pMultisampleState = &ms;
        gpci.pColorBlendState = &cb;
        gpci.pDynamicState = &ds;
        gpci.layout = ctx->blit_layout;
        gpci.renderPass = render_pass;
        if (vkCreateGraphicsPipelines(ctx->device, VK_NULL_HANDLE, 1, &gpci, nullptr,
                                      &blit_pipeline) != VK_SUCCESS) {
            destroy();
            return false;
        }

        // Image views & framebuffers
        swap_views.resize(sc_count, VK_NULL_HANDLE);
        framebuffers.resize(sc_count, VK_NULL_HANDLE);
        for (uint32_t i = 0; i < sc_count; i++) {
            VkImageViewCreateInfo iv{};
            iv.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
            iv.image = swap_images[i];
            iv.viewType = VK_IMAGE_VIEW_TYPE_2D;
            iv.format = format;
            iv.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
            if (vkCreateImageView(ctx->device, &iv, nullptr, &swap_views[i]) != VK_SUCCESS) {
                destroy();
                return false;
            }
            VkFramebufferCreateInfo fb{};
            fb.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
            fb.renderPass = render_pass;
            fb.attachmentCount = 1;
            fb.pAttachments = &swap_views[i];
            fb.width = uint32_t(w);
            fb.height = uint32_t(h);
            fb.layers = 1;
            if (vkCreateFramebuffer(ctx->device, &fb, nullptr, &framebuffers[i]) != VK_SUCCESS) {
                destroy();
                return false;
            }
        }

        // GPU buffers
        size_t grid_bytes = size_t(pond.cols) * size_t(pond.rows) * sizeof(uint32_t);
        if (!ctx->create_buffer(sizeof(GpuFrame), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                                VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                    VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                                frame_buf, true) ||
            !ctx->create_buffer(grid_bytes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                                VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                    VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                                lily_buf, true) ||
            !ctx->create_buffer(grid_bytes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                                VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, cell_buf, false)) {
            destroy();
            return false;
        }

        // Command buffers (1 upload + 1 pre-recorded per swapchain image) & sync
        std::vector<VkCommandBuffer> all_cmds(sc_count + 1, VK_NULL_HANDLE);
        VkCommandBufferAllocateInfo cbai{};
        cbai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
        cbai.commandPool = ctx->cmd_pool;
        cbai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        cbai.commandBufferCount = sc_count + 1;
        if (vkAllocateCommandBuffers(ctx->device, &cbai, all_cmds.data()) != VK_SUCCESS) {
            destroy();
            return false;
        }
        upload_cmd = all_cmds[0];
        draw_cmds.assign(all_cmds.begin() + 1, all_cmds.end());
        VkSemaphoreCreateInfo smi{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, nullptr, 0};
        VkFenceCreateInfo fci{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, nullptr,
                              VK_FENCE_CREATE_SIGNALED_BIT};
        if (vkCreateSemaphore(ctx->device, &smi, nullptr, &img_avail) != VK_SUCCESS ||
            vkCreateSemaphore(ctx->device, &smi, nullptr, &render_done) != VK_SUCCESS ||
            vkCreateFence(ctx->device, &fci, nullptr, &in_flight) != VK_SUCCESS) {
            destroy();
            return false;
        }

        // Upload 94-glyph R8_UNORM atlas texture
        pond.prepareGlyphs();
        uint32_t aw = uint32_t(94 * pond.cw);
        uint32_t ah = uint32_t(pond.ch);
        VkImageCreateInfo ici{};
        ici.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
        ici.imageType = VK_IMAGE_TYPE_2D;
        ici.format = VK_FORMAT_R8_UNORM;
        ici.extent = {aw, ah, 1};
        ici.mipLevels = 1;
        ici.arrayLayers = 1;
        ici.samples = VK_SAMPLE_COUNT_1_BIT;
        ici.tiling = VK_IMAGE_TILING_OPTIMAL;
        ici.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
        ici.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        if (vkCreateImage(ctx->device, &ici, nullptr, &atlas_img) != VK_SUCCESS) {
            destroy();
            return false;
        }
        VkMemoryRequirements mr{};
        vkGetImageMemoryRequirements(ctx->device, atlas_img, &mr);
        int mt = ctx->find_mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        if (mt < 0) {
            destroy();
            return false;
        }
        VkMemoryAllocateInfo mai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, nullptr, mr.size,
                                 uint32_t(mt)};
        if (vkAllocateMemory(ctx->device, &mai, nullptr, &atlas_mem) != VK_SUCCESS ||
            vkBindImageMemory(ctx->device, atlas_img, atlas_mem, 0) != VK_SUCCESS) {
            destroy();
            return false;
        }
        VkImageViewCreateInfo aiv{};
        aiv.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
        aiv.image = atlas_img;
        aiv.viewType = VK_IMAGE_VIEW_TYPE_2D;
        aiv.format = VK_FORMAT_R8_UNORM;
        aiv.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        if (vkCreateImageView(ctx->device, &aiv, nullptr, &atlas_view) != VK_SUCCESS) {
            destroy();
            return false;
        }

        // Stage glyph atlas bytes (recover 0..255 alpha from tmask)
        VkBuf staging;
        if (!ctx->create_buffer(size_t(aw) * size_t(ah), VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                                VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                    VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                                staging, true)) {
            destroy();
            return false;
        }
        auto *dst = static_cast<uint8_t *>(staging.mapped);
        std::memset(dst, 0, size_t(aw) * size_t(ah));
        for (int c = 33; c < 127; c++) {
            const auto &g = pond.glyphs[c];
            int x_off = (c - 33) * pond.cw;
            for (int y = 0; y < pond.ch; y++) {
                for (int x = 0; x < pond.cw; x++) {
                    uint16_t tv = g.tmask[y * pond.cw + x];
                    dst[y * aw + x_off + x] = uint8_t(std::min<int>(255, (tv * 255 + 128) / 256));
                }
            }
        }
        // One-time copy staging -> atlas_img
        VkCommandBufferBeginInfo cbbi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, nullptr,
                                      VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, nullptr};
        vkBeginCommandBuffer(upload_cmd, &cbbi);
        VkImageMemoryBarrier b1{};
        b1.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        b1.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        b1.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        b1.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        b1.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b1.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b1.image = atlas_img;
        b1.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        vkCmdPipelineBarrier(upload_cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                             VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &b1);
        VkBufferImageCopy reg{};
        reg.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        reg.imageExtent = {aw, ah, 1};
        vkCmdCopyBufferToImage(upload_cmd, staging.buf, atlas_img,
                               VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &reg);
        VkImageMemoryBarrier b2 = b1;
        b2.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        b2.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        b2.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        b2.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        vkCmdPipelineBarrier(upload_cmd, VK_PIPELINE_STAGE_TRANSFER_BIT,
                             VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, nullptr, 0, nullptr, 1,
                             &b2);
        vkEndCommandBuffer(upload_cmd);
        VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO, nullptr, 0, nullptr, nullptr, 1, &upload_cmd,
                        0, nullptr};
        vkQueueSubmit(ctx->queue, 1, &si, VK_NULL_HANDLE);
        vkQueueWaitIdle(ctx->queue);
        staging.destroy(ctx->device);

        // Descriptor pool & sets
        VkDescriptorPoolSize psizes[2] = {
            {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 4},
            {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1},
        };
        VkDescriptorPoolCreateInfo dpci{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, nullptr, 0, 2,
                                        2, psizes};
        if (vkCreateDescriptorPool(ctx->device, &dpci, nullptr, &desc_pool) != VK_SUCCESS) {
            destroy();
            return false;
        }
        VkDescriptorSetLayout dsls[2] = {ctx->comp_dsl, ctx->blit_dsl};
        VkDescriptorSet dsets[2]{};
        VkDescriptorSetAllocateInfo dsai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, nullptr,
                                         desc_pool, 2, dsls};
        if (vkAllocateDescriptorSets(ctx->device, &dsai, dsets) != VK_SUCCESS) {
            destroy();
            return false;
        }
        comp_ds = dsets[0];
        blit_ds = dsets[1];

        VkDescriptorBufferInfo bi_frame{frame_buf.buf, 0, VK_WHOLE_SIZE};
        VkDescriptorBufferInfo bi_lily{lily_buf.buf, 0, VK_WHOLE_SIZE};
        VkDescriptorBufferInfo bi_cell{cell_buf.buf, 0, VK_WHOLE_SIZE};
        VkDescriptorImageInfo ii_atlas{ctx->atlas_sampler, atlas_view,
                                       VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        VkWriteDescriptorSet writes[5]{};
        writes[0] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, comp_ds, 0, 0, 1,
                     VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &bi_frame, nullptr};
        writes[1] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, comp_ds, 1, 0, 1,
                     VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &bi_lily, nullptr};
        writes[2] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, comp_ds, 2, 0, 1,
                     VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &bi_cell, nullptr};
        writes[3] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, blit_ds, 0, 0, 1,
                     VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &bi_cell, nullptr};
        writes[4] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, blit_ds, 1, 0, 1,
                     VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &ii_atlas, nullptr, nullptr};
        vkUpdateDescriptorSets(ctx->device, 5, writes, 0, nullptr);
        pal_uploaded = false;
        cmds_recorded = false;
        return true;
    }

    template <class PondT>
    void record_draw_cmds(const PondT &pond, uint32_t water_rgb) {
        for (size_t i = 0; i < draw_cmds.size(); i++) {
            VkCommandBuffer c = draw_cmds[i];
            vkResetCommandBuffer(c, 0);
            VkCommandBufferBeginInfo cbbi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, nullptr, 0,
                                          nullptr};
            vkBeginCommandBuffer(c, &cbbi);

            vkCmdBindPipeline(c, VK_PIPELINE_BIND_POINT_COMPUTE, ctx->comp_pipeline);
            vkCmdBindDescriptorSets(c, VK_PIPELINE_BIND_POINT_COMPUTE, ctx->comp_layout, 0, 1,
                                    &comp_ds, 0, nullptr);
            vkCmdDispatch(c, uint32_t((pond.cols + 7) / 8), uint32_t((pond.rows + 7) / 8), 1);

            VkBufferMemoryBarrier bmb{};
            bmb.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
            bmb.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
            bmb.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
            bmb.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            bmb.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            bmb.buffer = cell_buf.buf;
            bmb.offset = 0;
            bmb.size = VK_WHOLE_SIZE;
            vkCmdPipelineBarrier(c, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                                 VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, nullptr, 1, &bmb, 0,
                                 nullptr);

            VkRenderPassBeginInfo rpbi{};
            rpbi.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
            rpbi.renderPass = render_pass;
            rpbi.framebuffer = framebuffers[i];
            rpbi.renderArea = {{0, 0}, {uint32_t(width), uint32_t(height)}};
            vkCmdBeginRenderPass(c, &rpbi, VK_SUBPASS_CONTENTS_INLINE);
            vkCmdBindPipeline(c, VK_PIPELINE_BIND_POINT_GRAPHICS, blit_pipeline);
            VkViewport vp{0.f, 0.f, float(width), float(height), 0.f, 1.f};
            VkRect2D sc{{0, 0}, {uint32_t(width), uint32_t(height)}};
            vkCmdSetViewport(c, 0, 1, &vp);
            vkCmdSetScissor(c, 0, 1, &sc);
            vkCmdBindDescriptorSets(c, VK_PIPELINE_BIND_POINT_GRAPHICS, ctx->blit_layout, 0, 1,
                                    &blit_ds, 0, nullptr);
            BlitPushConstants pc{pond.cw, pond.ch, pond.cols, water_rgb};
            vkCmdPushConstants(c, ctx->blit_layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(pc),
                               &pc);
            vkCmdDraw(c, 3, 1, 0, 0);
            vkCmdEndRenderPass(c);
            vkEndCommandBuffer(c);
        }
        cmds_recorded = true;
    }

    template <class PondT>
    bool render(double t, const uint32_t *colors, PondT &pond) {
        if (!ctx || !swapchain)
            return false;
        vkWaitForFences(ctx->device, 1, &in_flight, VK_TRUE, ~0ULL);

        // Update static lily buffer and pre-recorded command buffers only when palette changes
        if (!pal_uploaded || std::memcmp(uploaded_pal.data(), colors, 18 * 4) != 0) {
            bool water_changed = !cmds_recorded || (uploaded_pal[0] != colors[0]);
            std::memcpy(uploaded_pal.data(), colors, 18 * 4);
            pond.pal = colors;
            pond.resolveLilies();
            auto *lgrid = static_cast<uint32_t *>(lily_buf.mapped);
            std::memset(lgrid, 0, size_t(pond.cols) * size_t(pond.rows) * sizeof(uint32_t));
            for (const auto &lc : pond.lily_cells)
                lgrid[lc.idx] = (uint32_t(uint8_t(lc.cell.ch)) << 24u) | lc.cell.rgb;
            pal_uploaded = true;
            if (water_changed)
                record_draw_cmds(pond, colors[0]);
        }

        uint32_t img_idx = 0;
        VkResult ar = vkAcquireNextImageKHR(ctx->device, swapchain, 5000000ULL, img_avail,
                                            VK_NULL_HANDLE, &img_idx);
        if (ar == VK_TIMEOUT || ar == VK_NOT_READY)
            return true; // Compositor hasn't released a swapchain image (e.g. locked/hidden)
        if (ar == VK_ERROR_OUT_OF_DATE_KHR)
            return false;
        if (ar != VK_SUCCESS && ar != VK_SUBOPTIMAL_KHR)
            return false;

        // Fill GpuFrame (5.4 KB) on CPU (~0.015 ms)
        auto *f = static_cast<GpuFrame *>(frame_buf.mapped);
        f->w = pond.w;
        f->h = pond.h;
        f->cw = pond.cw;
        f->ch = pond.ch;
        f->cols = pond.cols;
        f->rows = pond.rows;
        f->unit = float(pond.unit);
        f->t = float(t);
        std::memcpy(f->pal, colors, 18 * sizeof(uint32_t));

        auto fract_d = [](double x) { return x - std::floor(x); };
        auto hash_d = [](int x, int y) {
            uint32_t v = uint32_t(x) * 0x8da6b343u + uint32_t(y) * 0xd8163841u;
            v = (v ^ (v >> 16)) * 0x7feb352du;
            return (v ^ (v >> 15)) * (1.0 / 4294967296.);
        };
        for (int i = 0; i < 31; i++) {
            const auto &wc = pond.waves[i];
            f->wave_data[i][0] = float(pond.w * fract_d(wc.x0 + t * wc.vx));
            f->wave_data[i][1] = float(wc.y);
            f->wave_data[i][2] = float(wc.span);
            f->wave_data[i][3] = float(t * .52 + wc.phase0);
        }
        for (int i = 0; i < 4; i++) {
            double a = t * (1.0 / 9.0) + i * .25, k = fract_d(a);
            if (k > .45) {
                f->ring_data[i][3] = 0.0f;
            } else {
                int seed = i + int(a) * 4;
                f->ring_data[i][0] = float((.08 + .84 * hash_d(seed, 23)) * pond.w);
                f->ring_data[i][1] = float((.08 + .84 * hash_d(seed, 27)) * pond.h);
                f->ring_data[i][2] = float((11 + 240 * k) * pond.unit);
                f->ring_data[i][3] = float((1.0 - k / .45) * .8);
            }
        }

        // 3 fish in draw order: (id=2, 385), (id=1, 425), (id=0, 518)
        static constexpr int fish_ids[3] = {2, 1, 0};
        static constexpr double fish_sizes[3] = {385.0, 425.0, 518.0};
        static constexpr int offsets[3][16] = {
            {0, -210, -190, -120, -40, 110, 180, 10, -190, -280, -180, -40, 90, 200, 200, 110},
            {0, 210, 220, 160, 110, 140, 140, 150, 120, 130, 150, 150, 120, 70, 90, 110},
            {0, 30, -10, -120, -240, -350, -270, -190, -80, 30, 120, -20, -160, -210, -220, -160}};
        for (int fi = 0; fi < 3; fi++) {
            int id = fish_ids[fi];
            double L = fish_sizes[fi] * pond.unit;
            const auto &path = pond.paths[id];
            double beat = t * (2.85 + id * .38) + id * 1.76;
            double phase = fract_d(t * (1.0 / 68.)) * 16;
            int iphase = int(phase);
            auto pace = [&](int i) { return offsets[id][(iphase + i + 16) & 15]; };
            double pf = fract_d(phase);
            double a = pace(-1), b = pace(0), c = pace(1), d = pace(2);
            double drift = b + .5 * pf *
                                   ((c - a) + pf * (2 * a - 5 * b + 4 * c - d +
                                                    pf * (3 * b - 3 * c + d - a)));
            double s = path.samples.size() * phase * (1.0 / 16.0) * (id ? 2 : 1) +
                       pond.unit * (drift + 12 * std::sin(.7 * t) + 6 * std::sin(beat * .5));
            double depth = .91 + .085 * std::sin(t * .66 + id * 2.);

            constexpr int count = 38;
            double sx[count + 1], sy[count + 1], dx[count + 1], dy[count + 1];
            auto p0 = path.at(s);
            sx[0] = p0.x;
            sy[0] = p0.y;
            double seg_len = L * .758 / count;
            for (int i = 1; i <= count; i++) {
                double u = (i - .5) / count;
                double sa = s - L * .758 * u;
                auto dp = path.at(sa - 3) - path.at(sa + 3);
                double sway = (.03 + .48 * u * u) * std::sin(beat - u * 5.7);
                double cs = std::cos(sway), sn = std::sin(sway);
                double rx = dp.x * cs - dp.y * sn;
                double ry = dp.y * cs + dp.x * sn;
                double inv_len = 1.0 / std::sqrt(rx * rx + ry * ry);
                dx[i] = rx * inv_len;
                dy[i] = ry * inv_len;
                sx[i] = sx[i - 1] + dx[i] * seg_len;
                sy[i] = sy[i - 1] + dy[i] * seg_len;
            }

            GpuFish &gf = f->fishes[fi];
            gf.L = float(L);
            gf.inv_L = float(1.0 / L);
            gf.depth = float(depth);
            gf.seg_half = float(L * .379 / count);
            gf.id = id;

            // Fins (4 pectoral/pelvic + 1 tail)
            uint32_t fin_col = (id == 1) ? 14u : 15u; // Honey : Fin
            int fin_idx = 0;
            double bx0 = 1e9, by0 = 1e9, bx1 = -1e9, by1 = -1e9;
            auto expand = [&](double x, double y, double rx, double ry) {
                bx0 = std::min(bx0, x - rx);
                bx1 = std::max(bx1, x + rx);
                by0 = std::min(by0, y - ry);
                by1 = std::max(by1, y + ry);
            };
            auto set_fin = [&](double rx, double ry, double ax, double ay, double len, double wid,
                               double sweep, double bend, double light, bool tail) {
                GpuFin &fn = gf.fins[fin_idx++];
                fn.root[0] = float(rx);
                fn.root[1] = float(ry);
                fn.axis[0] = float(ax);
                fn.axis[1] = float(ay);
                fn.len = float(len);
                fn.inv_len = float(1.0 / len);
                fn.width = float(wid);
                fn.inv_width = float(1.0 / wid);
                fn.sweep = float(sweep);
                fn.bend = float(bend);
                fn.light = float(light);
                fn.color_idx = fin_col;
                fn.is_tail = tail ? 1u : 0u;
                expand(rx + ax * (len * .5), ry + ay * (len * .5), len, len);
            };
            for (double side : {-1., 1.}) {
                for (int k : {12, 25}) {
                    double fk = (k == 12) ? 1.0 : .66;
                    double nx = -dy[k] * side, ny = dx[k] * side;
                    double rx = sx[k] + nx * (L * .064 * fk);
                    double ry = sy[k] + ny * (L * .064 * fk);
                    double ang = .79 + .19 * std::sin(beat + side * .6 + k * .4);
                    double cs = std::cos(ang), sn = std::sin(ang);
                    set_fin(rx, ry, dx[k] * cs + nx * sn, dy[k] * cs + ny * sn, L * .154 * fk,
                            L * .048 * fk, -.24 * side, -.69 * side, .71 * depth, false);
                }
            }
            set_fin(sx[count] - dx[count] * (L * .012), sy[count] - dy[count] * (L * .012),
                    dx[count], dy[count], L * .265, L * .098, .48 * std::sin(beat - 5.6),
                    1.02 * std::sin(beat - 7.4), .93 * depth, true);

            double radius = .118 * L;
            double half_seg = L * .379 / count;
            for (int i = 1; i <= count; i++) {
                double mx = (sx[i] + sx[i - 1]) * .5;
                double my = (sy[i] + sy[i - 1]) * .5;
                double sr = std::min(radius, L * pond.seg_max_half[i] * 1.12 + half_seg +
                                                 std::max(pond.cw, pond.ch));
                gf.spine_mid_dir[i - 1][0] = float(mx);
                gf.spine_mid_dir[i - 1][1] = float(my);
                gf.spine_mid_dir[i - 1][2] = float(dx[i]);
                gf.spine_mid_dir[i - 1][3] = float(dy[i]);
                gf.seg_r[i - 1][0] = float(sr);
                gf.seg_r[i - 1][1] = float(sr * sr);
                expand(mx, my, sr, sr);
            }

            // Eyes
            double ex0 = sx[4] + (-dy[4]) * (L * .059 * -1.0);
            double ey0 = sy[4] + (dx[4]) * (L * .059 * -1.0);
            double ex1 = sx[4] + (-dy[4]) * (L * .059 * 1.0);
            double ey1 = sy[4] + (dx[4]) * (L * .059 * 1.0);
            gf.eyes[0] = int(ex0 / pond.cw);
            gf.eyes[1] = int(ey0 / pond.ch);
            gf.eyes[2] = int(ex1 / pond.cw);
            gf.eyes[3] = int(ey1 / pond.ch);
            expand(ex0, ey0, pond.cw, pond.ch);
            expand(ex1, ey1, pond.cw, pond.ch);

            gf.bbox[0] = std::max(0, int(bx0 / pond.cw) - 1);
            gf.bbox[1] = std::max(0, int(by0 / pond.ch) - 1);
            gf.bbox[2] = std::min(pond.cols - 1, int(bx1 / pond.cw) + 1);
            gf.bbox[3] = std::min(pond.rows - 1, int(by1 / pond.ch) + 1);
        }

        vkResetFences(ctx->device, 1, &in_flight);
        VkCommandBuffer c = draw_cmds[img_idx];
        VkFlags wait_stage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO, nullptr, 1, &img_avail, &wait_stage, 1,
                        &c, 1, &render_done};
        if (vkQueueSubmit(ctx->queue, 1, &si, in_flight) != VK_SUCCESS)
            return false;

        VkPresentInfoKHR pi{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR, nullptr, 1, &render_done, 1,
                            &swapchain, &img_idx, nullptr};
        VkResult pr = vkQueuePresentKHR(ctx->queue, &pi);
        return (pr == VK_SUCCESS || pr == VK_SUBOPTIMAL_KHR);
    }

    void destroy() {
        if (!ctx || !ctx->device)
            return;
        vkDeviceWaitIdle(ctx->device);
        if (in_flight)
            vkDestroyFence(ctx->device, in_flight, nullptr);
        if (render_done)
            vkDestroySemaphore(ctx->device, render_done, nullptr);
        if (img_avail)
            vkDestroySemaphore(ctx->device, img_avail, nullptr);
        if (desc_pool)
            vkDestroyDescriptorPool(ctx->device, desc_pool, nullptr);
        if (atlas_view)
            vkDestroyImageView(ctx->device, atlas_view, nullptr);
        if (atlas_img)
            vkDestroyImage(ctx->device, atlas_img, nullptr);
        if (atlas_mem)
            vkFreeMemory(ctx->device, atlas_mem, nullptr);
        frame_buf.destroy(ctx->device);
        lily_buf.destroy(ctx->device);
        cell_buf.destroy(ctx->device);
        for (auto fb : framebuffers)
            if (fb)
                vkDestroyFramebuffer(ctx->device, fb, nullptr);
        for (auto iv : swap_views)
            if (iv)
                vkDestroyImageView(ctx->device, iv, nullptr);
        if (blit_pipeline)
            vkDestroyPipeline(ctx->device, blit_pipeline, nullptr);
        if (render_pass)
            vkDestroyRenderPass(ctx->device, render_pass, nullptr);
        if (swapchain)
            vkDestroySwapchainKHR(ctx->device, swapchain, nullptr);
        if (surface)
            vkDestroySurfaceKHR(ctx->instance, surface, nullptr);
        ctx = nullptr;
        surface = VK_NULL_HANDLE;
        swapchain = VK_NULL_HANDLE;
        width = height = 0;
        render_pass = VK_NULL_HANDLE;
        blit_pipeline = VK_NULL_HANDLE;
        swap_images.clear();
        swap_views.clear();
        framebuffers.clear();
        atlas_img = VK_NULL_HANDLE;
        atlas_mem = VK_NULL_HANDLE;
        atlas_view = VK_NULL_HANDLE;
        desc_pool = VK_NULL_HANDLE;
        comp_ds = blit_ds = VK_NULL_HANDLE;
        upload_cmd = VK_NULL_HANDLE;
        draw_cmds.clear();
        img_avail = render_done = VK_NULL_HANDLE;
        in_flight = VK_NULL_HANDLE;
        pal_uploaded = false;
        cmds_recorded = false;
    }

    ~VkOutput() { destroy(); }
};

} // namespace vkpond
