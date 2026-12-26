#include "display_gpu_harness.h"

#include <gpu/gpu_host.h>
#include <gpu/gpu_utils.h>

#include <cstdlib>
#include <cstring>
#include <map>
#include <utility>

using spc::gpu::VulkanContext;

namespace display_test {

namespace {

constexpr uint64_t kOutputHandle = 77;

// What the engine lends a recording node, reduced to one frame.
struct Pass : SpcGpuPass {
    VulkanContext* ctx;
    struct Buf {
        VkBuffer b = VK_NULL_HANDLE;
        VkDeviceMemory m = VK_NULL_HANDLE;
        void* map = nullptr;
    };
    std::vector<Buf> bufs;
    std::map<uint32_t, spc::gpu::StagingBuffer> scratch;
    std::vector<std::pair<void (*)(void*), void*>> releases;
    Buf output;

    explicit Pass(VulkanContext& c) : SpcGpuPass{}, ctx(&c) {
        acquire_ringed_output = [](SpcGpuPass* p, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t,
                                   uint64_t device_size, uint64_t, SpcGpuEdgeBuffer* out) {
            auto* self = static_cast<Pass*>(p);
            const Buf b = self->host_buffer(device_size);
            if (!b.b) return -1;
            self->output = b;
            *out = {};
            out->device_buffer = b.b;
            out->device_memory = b.m;
            out->gpu_handle = kOutputHandle;
            return 0;
        };
        acquire_ringed_upload = [](SpcGpuPass* p, uint32_t, uint64_t device_size, uint64_t staging_size,
                                   SpcGpuEdgeBuffer* out) {
            auto* self = static_cast<Pass*>(p);
            const Buf device = self->host_buffer(device_size);
            const Buf staging = self->host_buffer(staging_size);
            if (!device.b || !staging.b) return -1;
            *out = {};
            out->device_buffer = device.b;
            out->device_memory = device.m;
            out->staging_buffer = staging.b;
            out->staging_mapped = staging.map;
            out->staging_size = staging_size;
            return 0;
        };
        acquire_ringed_scratch = [](SpcGpuPass* p, uint32_t key, uint32_t, uint64_t size, SpcGpuEdgeBuffer* out) {
            auto* self = static_cast<Pass*>(p);
            auto& s = self->scratch[key];
            if (s.size < size) {
                s.destroy(*self->ctx);
                if (!s.allocate(*self->ctx, size, VK_BUFFER_USAGE_TRANSFER_SRC_BIT)) return -1;
            }
            *out = {};
            out->staging_buffer = s.buffer;
            out->staging_mapped = s.mapped;
            out->staging_size = s.size;
            return 0;
        };
        release_after_frame = [](SpcGpuPass* p, void (*release)(void*), void* arg) {
            static_cast<Pass*>(p)->releases.emplace_back(release, arg);
        };
    }

    Buf host_buffer(uint64_t size) {
        Buf b;
        if (!spc::gpu::create_buffer(*ctx, size, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
                                                     VK_BUFFER_USAGE_TRANSFER_SRC_BIT |
                                                     VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                                     VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                                     b.b, b.m) ||
            vkMapMemory(ctx->device, b.m, 0, VK_WHOLE_SIZE, 0, &b.map) != VK_SUCCESS)
            return {};
        bufs.push_back(b);
        return b;
    }

    ~Pass() {
        for (auto& [fn, arg] : releases) fn(arg);
        for (auto& b : bufs) {
            vkUnmapMemory(ctx->device, b.m);
            spc::gpu::destroy_buffer(*ctx, b.b, b.m);
        }
        for (auto& [k, s] : scratch) s.destroy(*ctx);
    }
};

bool submit(VulkanContext& ctx, VkCommandBuffer cmd) {
    VkFence fence = VK_NULL_HANDLE;
    VkFenceCreateInfo fi{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    if (vkCreateFence(ctx.device, &fi, nullptr, &fence) != VK_SUCCESS) return false;
    VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    si.commandBufferCount = 1;
    si.pCommandBuffers = &cmd;
    ctx.lock_queue_submit(ctx.compute_queue_family);
    VkResult r = vkQueueSubmit(ctx.compute_queue, 1, &si, fence);
    ctx.unlock_queue_submit(ctx.compute_queue_family);
    if (r == VK_SUCCESS) r = vkWaitForFences(ctx.device, 1, &fence, VK_TRUE, 5'000'000'000ULL);
    vkDestroyFence(ctx.device, fence, nullptr);
    return r == VK_SUCCESS;
}

// The plugin's record_gpu() into a command buffer, submitted and waited on if it succeeded.
bool run(VulkanContext& ctx, spc::testing::PluginUnderTest& p, SpcStep& step, Pass& pass, int& rc) {
    rc = -1;
    if (!p.vtable()->record_gpu) return false;
    VkCommandPool pool = VK_NULL_HANDLE;
    VkCommandPoolCreateInfo ci{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    ci.queueFamilyIndex = ctx.compute_queue_family;
    bool ok = vkCreateCommandPool(ctx.device, &ci, nullptr, &pool) == VK_SUCCESS;
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    ai.commandPool = pool;
    ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    ai.commandBufferCount = 1;
    ok = ok && vkAllocateCommandBuffers(ctx.device, &ai, &cmd) == VK_SUCCESS;
    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    ok = ok && vkBeginCommandBuffer(cmd, &bi) == VK_SUCCESS;
    pass.cmd_buffer_handle = cmd;
    if (ok) rc = p.vtable()->record_gpu(p.instance(), &step, &pass);
    ok = ok && rc == 0 && vkEndCommandBuffer(cmd) == VK_SUCCESS;
    for (auto& [k, s] : pass.scratch) s.flush(ctx);
    ok = ok && submit(ctx, cmd);
    if (pool) vkDestroyCommandPool(ctx.device, pool, nullptr);
    return ok;
}

}  // namespace

bool read_frame(const SpcFrame* f, Image& out) {
    if (!f || !f->data || f->format != SPC_PIXEL_FORMAT_RGB24) return false;
    out = {f->width, f->height, {}};
    out.px.resize(static_cast<size_t>(f->width) * f->height * 3);
    for (uint32_t y = 0; y < f->height; ++y)
        std::memcpy(&out.px[static_cast<size_t>(y) * f->width * 3], f->data + static_cast<size_t>(y) * f->stride,
                    static_cast<size_t>(f->width) * 3);
    return true;
}

bool record_gpu(VulkanContext& ctx, spc::testing::PluginUnderTest& p, SpcData* inputs, uint32_t input_count,
                Image& out) {
    Pass pass(ctx);
    SpcData outputs[1]{};
    SpcStep step{inputs, input_count, outputs, 1};
    int rc = -1;
    bool ok = run(ctx, p, step, pass, rc);

    const SpcFrame* f = outputs[0].frame;
    ok = ok && f && f->gpu_handle == kOutputHandle && (f->gpu_flags & SPC_GPU_FLAG_RESIDENT) &&
         f->format == SPC_PIXEL_FORMAT_RGB24 && pass.output.map;
    if (ok) {
        const uint32_t stride = (f->width + 3) / 4 * 12;
        out = {f->width, f->height, {}};
        out.px.resize(static_cast<size_t>(f->width) * f->height * 3);
        for (uint32_t y = 0; y < f->height; ++y)
            std::memcpy(&out.px[static_cast<size_t>(y) * f->width * 3],
                        static_cast<const uint8_t*>(pass.output.map) + static_cast<size_t>(y) * stride,
                        static_cast<size_t>(f->width) * 3);
    }
    return ok;
}

bool record_gpu_gray(VulkanContext& ctx, spc::testing::PluginUnderTest& p, SpcData* inputs, uint32_t input_count,
                     uint32_t output_count, int& rc, std::vector<uint8_t>& out) {
    Pass pass(ctx);
    std::vector<SpcData> outputs(output_count);
    SpcStep step{inputs, input_count, outputs.data(), output_count};
    if (!run(ctx, p, step, pass, rc)) return false;

    const SpcFrame* f = outputs.empty() ? nullptr : outputs[0].frame;
    if (!f || f->format != SPC_PIXEL_FORMAT_GRAY8) return false;
    const bool resident = f->gpu_handle == kOutputHandle && (f->gpu_flags & SPC_GPU_FLAG_RESIDENT);
    const uint8_t* src = resident ? static_cast<const uint8_t*>(pass.output.map) : f->data;
    const size_t stride = resident ? f->width : f->stride;
    if (!src) return false;
    out.resize(static_cast<size_t>(f->width) * f->height);
    for (uint32_t y = 0; y < f->height; ++y)
        std::memcpy(&out[static_cast<size_t>(y) * f->width], src + y * stride, f->width);
    return true;
}

LentFrame::LentFrame(VulkanContext& ctx, const std::vector<uint8_t>& px, uint32_t w, uint32_t h,
                     uint32_t row_bytes, uint32_t stride, SpcPixelFormat format, uint64_t sequence)
    : ctx_(ctx) {
    frame.width = w;
    frame.height = h;
    frame.stride = row_bytes;
    frame.format = format;
    frame.sequence = sequence;
    const VkDeviceSize bytes = (static_cast<VkDeviceSize>(stride) * h + 3) / 4 * 4;
    void* map = nullptr;
    if (!spc::gpu::create_buffer(ctx, bytes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                                 VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                                 buffer_, memory_) ||
        vkMapMemory(ctx.device, memory_, 0, VK_WHOLE_SIZE, 0, &map) != VK_SUCCESS)
        return;
    std::memset(map, 0xA5, static_cast<size_t>(bytes));
    for (uint32_t y = 0; y < h; ++y)
        std::memcpy(static_cast<uint8_t*>(map) + static_cast<size_t>(y) * stride,
                    &px[static_cast<size_t>(y) * row_bytes], row_bytes);
    vkUnmapMemory(ctx.device, memory_);
    SpcGpuBuffer b{};
    b.buffer = buffer_;
    b.memory = memory_;
    b.size = bytes;
    b.width = w;
    b.height = h;
    b.stride = stride;
    b.format = format;
    frame.gpu_handle = spc::gpu::host_share_buffer(spc::gpu::host_device(ctx).context, &b, nullptr, 0);
    frame.gpu_flags = SPC_GPU_FLAG_RESIDENT;
}

LentFrame::~LentFrame() {
    if (frame.gpu_handle) spc::gpu::host_unshare_buffer(spc::gpu::host_device(ctx_).context, frame.gpu_handle);
    spc::gpu::destroy_buffer(ctx_, buffer_, memory_);
}

double share_differing(const Image& a, const Image& b, int tol) {
    if (a.w != b.w || a.h != b.h || a.px.size() != b.px.size()) return 1.0;
    size_t bad = 0;
    for (size_t i = 0; i < a.px.size(); i += 3)
        for (size_t c = 0; c < 3; ++c)
            if (std::abs(int(a.px[i + c]) - int(b.px[i + c])) > tol) {
                ++bad;
                break;
            }
    return static_cast<double>(bad) / static_cast<double>(a.px.size() / 3);
}

}  // namespace display_test
