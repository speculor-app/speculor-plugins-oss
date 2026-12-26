#pragma once
// Drives a plugin's record_gpu() on the real device as the engine would for one
// frame: the rings handed out from the harness's own host-visible buffers, the
// command buffer submitted and waited on, the output read back.

// the harness includes windows.h
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <testing/plugin_under_test.h>

#include <gpu/vulkan_context.h>

#include <speculor/plugin.h>

#include <cstdint>
#include <vector>

namespace display_test {

// RGB24 rows of w * 3 bytes
struct Image {
    uint32_t w = 0, h = 0;
    std::vector<uint8_t> px;
};

// A frame process() made; false unless it is RGB24.
bool read_frame(const SpcFrame* f, Image& out);

// record_gpu() over `inputs`, its output frame read back.
bool record_gpu(spc::gpu::VulkanContext& ctx, spc::testing::PluginUnderTest& p, SpcData* inputs,
                uint32_t input_count, Image& out);

// record_gpu() over `inputs` of a node with `output_count` outputs, `rc` what it
// returned; output 0, a GRAY8 frame, read back as rows of `w` bytes. A frame it
// made on the CPU is read from its data.
bool record_gpu_gray(spc::gpu::VulkanContext& ctx, spc::testing::PluginUnderTest& p, SpcData* inputs,
                     uint32_t input_count, uint32_t output_count, int& rc, std::vector<uint8_t>& out);

// `px`, whose rows are `row_bytes` long, lent on the GPU with its rows `stride`
// bytes apart, as a drawing plugin upstream lends its padded output. The frame
// itself says packed rows, as the one the engine hands on does.
class LentFrame {
public:
    LentFrame(spc::gpu::VulkanContext& ctx, const std::vector<uint8_t>& px, uint32_t w, uint32_t h,
              uint32_t row_bytes, uint32_t stride, SpcPixelFormat format, uint64_t sequence);
    ~LentFrame();
    LentFrame(const LentFrame&) = delete;
    LentFrame& operator=(const LentFrame&) = delete;

    bool ok() const { return frame.gpu_handle != 0; }

    SpcFrame frame{};

private:
    spc::gpu::VulkanContext& ctx_;
    VkBuffer buffer_ = VK_NULL_HANDLE;
    VkDeviceMemory memory_ = VK_NULL_HANDLE;
};

// share of the pixels whose channels differ by more than `tol`; 1 for different sizes
double share_differing(const Image& a, const Image& b, int tol);

}  // namespace display_test
