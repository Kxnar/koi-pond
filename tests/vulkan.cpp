// Headless CPU vs Vulkan compute comparison on lavapipe (no window required).
// Runs shaders/pond_grid.comp through libvulkan.so.1 and compares its cell grid
// against koi::Pond::compose().
#include "vk_renderer.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <unistd.h>
#include <vector>

using namespace koi;
using namespace koi::vkpond;

namespace {

constexpr uint32_t kPalRef[Eye + 1] = {
    0x19191b, 0x304849, 0x496464, 0x203024, 0x467042, 0x619459, 0x385c39, 0xb58acb, 0xebddf6,
    0xefbb57, 0xe5ded5, 0xdf4834, 0xa83a29, 0xefb449, 0xc88025, 0xa5a4a2, 0xb9b4ad, 0x100f13};

constexpr uint32_t kPalAlt[Eye + 1] = {
    0x0e1c26, 0x2a5c72, 0x5ca4b8, 0x18382e, 0x36805c, 0x62b886, 0x266248, 0xd47ea8, 0xf7e3ee,
    0xffd152, 0xf2eee8, 0xe83b4a, 0x9e2d40, 0xf4c44e, 0xd47c2a, 0x9ab0bc, 0xc8d4dc, 0x090b10};

struct HeadlessCompute {
    VkInstance instance = VK_NULL_HANDLE;
    VkPhysicalDevice phys = VK_NULL_HANDLE;
    VkDevice device = VK_NULL_HANDLE;
    VkQueue queue = VK_NULL_HANDLE;
    uint32_t queue_family = 0;
    VkPhysicalDeviceMemoryProperties mem_props{};
    VkCommandPool cmd_pool = VK_NULL_HANDLE;
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    VkShaderModule comp_mod = VK_NULL_HANDLE;
    VkDescriptorSetLayout dsl = VK_NULL_HANDLE;
    VkPipelineLayout layout = VK_NULL_HANDLE;
    VkPipeline pipeline = VK_NULL_HANDLE;
    VkDescriptorPool desc_pool = VK_NULL_HANDLE;
    VkDescriptorSet desc_set = VK_NULL_HANDLE;
    std::string device_name;

    bool init() {
        // Prefer lavapipe for deterministic headless testing when available.
        if (!std::getenv("VK_DRIVER_FILES") && !std::getenv("VK_ICD_FILENAMES")) {
            const char *lvp_paths[] = {
                "/usr/share/vulkan/icd.d/lvp_icd.json",
                "/usr/share/vulkan/icd.d/lvp_icd.x86_64.json",
            };
            for (const char *p : lvp_paths) {
                if (access(p, R_OK) == 0) {
                    setenv("VK_DRIVER_FILES", p, 0);
                    break;
                }
            }
        }
        if (!koi_vk_load())
            return false;

        VkApplicationInfo app{};
        app.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
        app.pApplicationName = "koi-pond-vk-test";
        app.apiVersion = VK_MAKE_VERSION(1, 0, 0);

        VkInstanceCreateInfo ici{};
        ici.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
        ici.pApplicationInfo = &app;
        if (vkCreateInstance(&ici, nullptr, &instance) != VK_SUCCESS)
            return false;

        uint32_t count = 0;
        vkEnumeratePhysicalDevices(instance, &count, nullptr);
        if (count == 0)
            return false;
        std::vector<VkPhysicalDevice> devs(count);
        vkEnumeratePhysicalDevices(instance, &count, devs.data());

        // Prefer CPU (lavapipe) if present, else any compute-capable device.
        int best = -1;
        for (VkPhysicalDevice d : devs) {
            VkPhysicalDeviceProperties props{};
            vkGetPhysicalDeviceProperties(d, &props);
            uint32_t qcount = 0;
            vkGetPhysicalDeviceQueueFamilyProperties(d, &qcount, nullptr);
            std::vector<VkQueueFamilyProperties> qprops(qcount);
            vkGetPhysicalDeviceQueueFamilyProperties(d, &qcount, qprops.data());
            int qidx = -1;
            for (uint32_t i = 0; i < qcount; i++) {
                if (qprops[i].queueFlags & VK_QUEUE_COMPUTE_BIT) {
                    qidx = int(i);
                    break;
                }
            }
            if (qidx < 0)
                continue;
            int score = (props.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU) ? 100 : 50;
            if (score > best) {
                best = score;
                phys = d;
                queue_family = uint32_t(qidx);
                device_name = props.deviceName;
            }
        }
        if (!phys)
            return false;
        vkGetPhysicalDeviceMemoryProperties(phys, &mem_props);

        float prio = 1.0f;
        VkDeviceQueueCreateInfo qci{};
        qci.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
        qci.queueFamilyIndex = queue_family;
        qci.queueCount = 1;
        qci.pQueuePriorities = &prio;

        VkDeviceCreateInfo dci{};
        dci.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
        dci.queueCreateInfoCount = 1;
        dci.pQueueCreateInfos = &qci;
        if (vkCreateDevice(phys, &dci, nullptr, &device) != VK_SUCCESS)
            return false;
        vkGetDeviceQueue(device, queue_family, 0, &queue);

        VkCommandPoolCreateInfo cpci{};
        cpci.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
        cpci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
        cpci.queueFamilyIndex = queue_family;
        if (vkCreateCommandPool(device, &cpci, nullptr, &cmd_pool) != VK_SUCCESS)
            return false;

        VkCommandBufferAllocateInfo cbai{};
        cbai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
        cbai.commandPool = cmd_pool;
        cbai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        cbai.commandBufferCount = 1;
        if (vkAllocateCommandBuffers(device, &cbai, &cmd) != VK_SUCCESS)
            return false;

        VkShaderModuleCreateInfo smci{};
        smci.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
        smci.codeSize = pond_grid_comp_spv_len;
        smci.pCode = reinterpret_cast<const uint32_t *>(pond_grid_comp_spv);
        if (vkCreateShaderModule(device, &smci, nullptr, &comp_mod) != VK_SUCCESS)
            return false;

        VkDescriptorSetLayoutBinding binds[3]{};
        for (uint32_t i = 0; i < 3; i++) {
            binds[i].binding = i;
            binds[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            binds[i].descriptorCount = 1;
            binds[i].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
        }
        VkDescriptorSetLayoutCreateInfo dslci{};
        dslci.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
        dslci.bindingCount = 3;
        dslci.pBindings = binds;
        if (vkCreateDescriptorSetLayout(device, &dslci, nullptr, &dsl) != VK_SUCCESS)
            return false;

        VkPipelineLayoutCreateInfo plci{};
        plci.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
        plci.setLayoutCount = 1;
        plci.pSetLayouts = &dsl;
        if (vkCreatePipelineLayout(device, &plci, nullptr, &layout) != VK_SUCCESS)
            return false;

        VkComputePipelineCreateInfo cp{};
        cp.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
        cp.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        cp.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
        cp.stage.module = comp_mod;
        cp.stage.pName = "main";
        cp.layout = layout;
        if (vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &cp, nullptr, &pipeline) != VK_SUCCESS)
            return false;

        VkDescriptorPoolSize ps{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 3};
        VkDescriptorPoolCreateInfo dpci{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, nullptr, 0, 1,
                                        1, &ps};
        if (vkCreateDescriptorPool(device, &dpci, nullptr, &desc_pool) != VK_SUCCESS)
            return false;

        VkDescriptorSetAllocateInfo dsai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, nullptr,
                                         desc_pool, 1, &dsl};
        if (vkAllocateDescriptorSets(device, &dsai, &desc_set) != VK_SUCCESS)
            return false;

        return true;
    }

    int find_mem_type(uint32_t bits, VkFlags req) const {
        for (uint32_t i = 0; i < mem_props.memoryTypeCount; i++)
            if ((bits & (1u << i)) && (mem_props.memoryTypes[i].propertyFlags & req) == req)
                return int(i);
        return -1;
    }

    bool create_host_buf(VkDeviceSize sz, VkBuf &out) const {
        VkBufferCreateInfo bci{};
        bci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        bci.size = sz;
        bci.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
        bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        if (vkCreateBuffer(device, &bci, nullptr, &out.buf) != VK_SUCCESS)
            return false;
        VkMemoryRequirements mr{};
        vkGetBufferMemoryRequirements(device, out.buf, &mr);
        int mt = find_mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                                      VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        if (mt < 0) {
            out.destroy(device);
            return false;
        }
        VkMemoryAllocateInfo mai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, nullptr, mr.size,
                                 uint32_t(mt)};
        if (vkAllocateMemory(device, &mai, nullptr, &out.mem) != VK_SUCCESS ||
            vkBindBufferMemory(device, out.buf, out.mem, 0) != VK_SUCCESS ||
            vkMapMemory(device, out.mem, 0, sz, 0, &out.mapped) != VK_SUCCESS) {
            out.destroy(device);
            return false;
        }
        out.size = sz;
        return true;
    }

    bool dispatch(Pond &pond, double t, const uint32_t *colors, std::vector<uint32_t> &out_cells) {
        size_t ncells = size_t(pond.cols) * size_t(pond.rows);
        size_t grid_bytes = ncells * sizeof(uint32_t);
        VkBuf frame_buf, lily_buf, cell_buf;
        if (!create_host_buf(sizeof(GpuFrame), frame_buf) ||
            !create_host_buf(grid_bytes, lily_buf) ||
            !create_host_buf(grid_bytes, cell_buf)) {
            frame_buf.destroy(device);
            lily_buf.destroy(device);
            cell_buf.destroy(device);
            return false;
        }

        pond.setPalette(colors);
        const uint32_t *active_pal = pond.pal;
        fill_lily_grid(static_cast<uint32_t *>(lily_buf.mapped), t, active_pal, pond);
        std::memset(frame_buf.mapped, 0, sizeof(GpuFrame));
        fill_gpu_frame(*static_cast<GpuFrame *>(frame_buf.mapped), t, active_pal, pond);
        std::memset(cell_buf.mapped, 0, grid_bytes);

        VkDescriptorBufferInfo bi[3] = {
            {frame_buf.buf, 0, VK_WHOLE_SIZE},
            {lily_buf.buf, 0, VK_WHOLE_SIZE},
            {cell_buf.buf, 0, VK_WHOLE_SIZE},
        };
        VkWriteDescriptorSet writes[3]{};
        for (uint32_t i = 0; i < 3; i++) {
            writes[i] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, desc_set, i, 0, 1,
                         VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &bi[i], nullptr};
        }
        vkUpdateDescriptorSets(device, 3, writes, 0, nullptr);

        vkResetCommandBuffer(cmd, 0);
        VkCommandBufferBeginInfo cbbi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, nullptr,
                                      VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, nullptr};
        vkBeginCommandBuffer(cmd, &cbbi);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, layout, 0, 1, &desc_set, 0,
                                nullptr);
        vkCmdDispatch(cmd, uint32_t((pond.cols + 7) / 8), uint32_t((pond.rows + 7) / 8), 1);
        vkEndCommandBuffer(cmd);

        VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO, nullptr, 0, nullptr, nullptr, 1, &cmd, 0,
                        nullptr};
        bool ok = vkQueueSubmit(queue, 1, &si, VK_NULL_HANDLE) == VK_SUCCESS &&
                  vkQueueWaitIdle(queue) == VK_SUCCESS;
        if (ok) {
            out_cells.resize(ncells);
            std::memcpy(out_cells.data(), cell_buf.mapped, grid_bytes);
        }
        frame_buf.destroy(device);
        lily_buf.destroy(device);
        cell_buf.destroy(device);
        return ok;
    }

    void destroy() {
        if (device) {
            vkDeviceWaitIdle(device);
            if (desc_pool) vkDestroyDescriptorPool(device, desc_pool, nullptr);
            if (pipeline) vkDestroyPipeline(device, pipeline, nullptr);
            if (layout) vkDestroyPipelineLayout(device, layout, nullptr);
            if (dsl) vkDestroyDescriptorSetLayout(device, dsl, nullptr);
            if (comp_mod) vkDestroyShaderModule(device, comp_mod, nullptr);
            if (cmd_pool) vkDestroyCommandPool(device, cmd_pool, nullptr);
            vkDestroyDevice(device, nullptr);
        }
        if (instance)
            vkDestroyInstance(instance, nullptr);
        device = VK_NULL_HANDLE;
        instance = VK_NULL_HANDLE;
    }
    ~HeadlessCompute() { destroy(); }
};

struct Scene {
    const char *name;
    int w, h;
    double t;
    const uint32_t *pal;
    Weather weather;
    bool with_effects;
};

static EffectFrame make_effects(int w, int h, double unit) {
    EffectFrame fx{};
    fx.musicEnabled = false;
    fx.flash = 0.6;
    fx.fish[0].active = true;
    fx.fish[0].head = {w * 0.45, h * 0.5};
    fx.fish[0].phase = 0.9;
    for (int i = 0; i < segments; i++) {
        double a = 0.5 + 0.03 * i;
        fx.fish[0].back[i] = {std::cos(a), std::sin(a)};
    }
    fx.count = 16;
    for (int i = 0; i < fx.count; i++)
        fx.rings[i] = {{hash(i, 11) * w, hash(i, 23) * h}, (20 + 180 * hash(i, 37)) * unit, 0.8};
    return fx;
}

} // namespace

int main(int argc, char **argv) {
    bool allow_skip = (argc == 2 && std::strcmp(argv[1], "--allow-skip") == 0);
    HeadlessCompute vk;
    if (!vk.init()) {
        std::fprintf(stderr, "SKIP: Vulkan compute device unavailable\n");
        return allow_skip ? 0 : 77;
    }
    std::printf("Vulkan device: %s\n", vk.device_name.c_str());

    // Thresholds set from lavapipe measurements across all scenes below:
    //   normal t: diff 0.01-0.04%, char 0.004-0.024%, gt2 0.00-0.016%, mean_ch < 0.002
    //   t = 1e5:  diff 0.20% (float wave phase precision), char 0.03%, gt2 0.01%
    constexpr double kMaxDiffFrac = 0.005;     // 0.50% of grid cells
    constexpr double kMaxCharFrac = 0.0015;    // 0.15% character mismatches
    constexpr double kMaxGt2Frac = 0.001;      // 0.10% cells with >2 channel delta
    constexpr double kMaxMeanChDiff = 0.05;    // mean per-channel delta across grid

    const Scene scenes[] = {
        {"clear_1080p_t0", 1920, 1080, 0.0, kPalRef, {Weather::Clear, 1.0}, false},
        {"clear_1080p_t4", 1920, 1080, 4.25, kPalRef, {Weather::Clear, 1.0}, false},
        {"clear_1080p_edge", 1920, 1080, 16.5, kPalRef, {Weather::Clear, 1.0}, false},
        {"clear_1080p_1e5", 1920, 1080, 1e5, kPalRef, {Weather::Clear, 1.0}, false},
        {"rain_1080p", 1920, 1080, 17.5, kPalRef, {Weather::Rain, 1.5}, false},
        {"snow_portrait_alt", 1080, 1920, 31.0, kPalAlt, {Weather::Snow, 1.2}, false},
        {"breeze_effects", 1920, 1080, 52.3, kPalRef, {Weather::Breeze, 1.0}, true},
        {"nonmult_503x311", 503, 311, 22.4, kPalAlt, {Weather::Clear, 1.0}, false},
    };

    bool ok = true;
    for (const auto &sc : scenes) {
        Pond pond(sc.w, sc.h);
        pond.weather = sc.weather;
        EffectFrame fx{};
        if (sc.with_effects) {
            fx = make_effects(sc.w, sc.h, pond.unit);
            pond.effects = &fx;
        }
        pond.compose(sc.t, sc.pal, true);

        std::vector<uint32_t> gpu_grid;
        if (!vk.dispatch(pond, sc.t, sc.pal, gpu_grid)) {
            std::fprintf(stderr, "FAIL: Vulkan dispatch failed for %s\n", sc.name);
            return 1;
        }

        // Lily cells are pre-resolved on CPU and must pass through identically.
        size_t lily_diffs = 0;
        for (const auto &lc : pond.lily_cells) {
            uint32_t cpu_bits = (uint32_t(uint8_t(pond.grid[lc.idx].ch)) << 24u) |
                                uint32_t(pond.grid[lc.idx].rgb);
            if (cpu_bits != gpu_grid[lc.idx])
                lily_diffs++;
        }

        size_t n = pond.grid.size();
        size_t diff_any = 0, diff_char = 0, diff_col_only = 0, diff_gt2 = 0;
        int max_ch_same_char = 0, max_ch_any = 0;
        uint64_t sum_ch_all = 0;
        for (size_t i = 0; i < n; i++) {
            uint32_t cpu_bits = (uint32_t(uint8_t(pond.grid[i].ch)) << 24u) | uint32_t(pond.grid[i].rgb);
            uint32_t gpu_bits = gpu_grid[i];
            if (cpu_bits == gpu_bits)
                continue;
            diff_any++;
            uint8_t cch = uint8_t(cpu_bits >> 24u), gch = uint8_t(gpu_bits >> 24u);
            uint32_t crgb = cch ? (cpu_bits & 0xffffffu) : pond.pal[Water];
            uint32_t grgb = gch ? (gpu_bits & 0xffffffu) : pond.pal[Water];
            int dr = std::abs(int((crgb >> 16) & 255u) - int((grgb >> 16) & 255u));
            int dg = std::abs(int((crgb >> 8) & 255u) - int((grgb >> 8) & 255u));
            int db = std::abs(int(crgb & 255u) - int(grgb & 255u));
            int m = std::max({dr, dg, db});
            sum_ch_all += uint64_t(dr + dg + db);
            if (m > max_ch_any) max_ch_any = m;
            if (m > 2) diff_gt2++;
            if (cch != gch) {
                diff_char++;
            } else {
                diff_col_only++;
                if (m > max_ch_same_char) max_ch_same_char = m;
            }
        }
        double diff_frac = double(diff_any) / double(n);
        double char_frac = double(diff_char) / double(n);
        double gt2_frac = double(diff_gt2) / double(n);
        double mean_ch = double(sum_ch_all) / double(n * 3);

        std::printf("%-18s cells=%5zu diff=%4zu (%.2f%%) char=%4zu col=%4zu "
                    "gt2=%4zu max_same=%2d max_any=%3d mean_ch=%.4f\n",
                    sc.name, n, diff_any, diff_frac * 100.0, diff_char, diff_col_only, diff_gt2,
                    max_ch_same_char, max_ch_any, mean_ch);

        if (lily_diffs > 0 || diff_frac > kMaxDiffFrac || char_frac > kMaxCharFrac ||
            gt2_frac > kMaxGt2Frac || mean_ch > kMaxMeanChDiff) {
            std::fprintf(stderr, "FAIL [%s]: exceeded Vulkan/CPU tolerance (lily_diffs=%zu)\n",
                         sc.name, lily_diffs);
            ok = false;
        }
    }
    if (ok)
        std::printf("[PASS] Vulkan compute vs CPU (%zu scenes)\n",
                    sizeof(scenes) / sizeof(scenes[0]));
    return ok ? 0 : 1;
}
