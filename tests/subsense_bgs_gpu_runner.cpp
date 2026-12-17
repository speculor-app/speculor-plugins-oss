// subsense_bgs on the GPU: a four-channel frame is read as its three colours,
// and a frame of 16-bit levels is refused rather than read as bytes.
//
// usage: spc_subsense_bgs_gpu_tests <path-to-subsense_bgs>
// SKIPs (exit 0) without a Vulkan device.

#include "display_gpu_harness.h"

#include <testing/fake_host.h>

#include <gpu/gpu_host.h>

#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

using spc::gpu::VulkanContext;

namespace {

int failures = 0;

void check(bool ok, const std::string& what)
{
    std::printf("  %s: %s\n", ok ? "ok  " : "FAIL", what.c_str());
    if (!ok) ++failures;
}

constexpr uint32_t kW = 64, kH = 48;

class Node {
public:
    bool open(const std::string& path)
    {
        if (!p_.load(path) || !p_.create()) {
            std::printf("  cannot load %s: %s\n", path.c_str(), p_.error().c_str());
            return false;
        }
        if (auto vk = VulkanContext::get_shared())
            host_.lend_gpu(spc::gpu::host_device(*vk),
                           {&spc::gpu::host_buffer, &spc::gpu::host_share_buffer,
                            &spc::gpu::host_unshare_buffer, &spc::gpu::host_read_buffer});
        p_.set_host_services(host_.services());
        return p_.start() == 0;
    }
    ~Node() { p_.stop(); }

    // record_gpu over a frame of `px`; `rc` what it returned
    std::vector<uint8_t> mask(VulkanContext& ctx, std::vector<uint8_t>& px, SpcPixelFormat format, uint32_t bytes,
                              uint64_t sequence, int& rc)
    {
        SpcFrame in{};
        in.data = px.data();
        in.width = kW;
        in.height = kH;
        in.stride = kW * bytes;
        in.format = format;
        in.sequence = sequence;
        SpcData input{};
        input.type = SPC_DATA_FRAME;
        input.frame = &in;
        std::vector<uint8_t> m;
        if (!display_test::record_gpu_gray(ctx, p_, &input, 1, 2, rc, m)) m.clear();
        return m;
    }

private:
    spc::testing::PluginUnderTest p_;
    spc::testing::FakeHost host_;
};

bool in_block(uint32_t frame, uint32_t x, uint32_t y)
{
    return x >= 10 + 3 * frame && x < 18 + 3 * frame && y >= 20 && y < 28;
}

// A chequer of 4-pixel cells and a bright block crossing it 3 pixels a frame;
// `bytes` 4 adds a fourth channel of its own.
std::vector<uint8_t> clip_frame(uint32_t frame, uint32_t bytes)
{
    std::vector<uint8_t> px(static_cast<size_t>(kW) * kH * bytes);
    for (uint32_t y = 0; y < kH; ++y)
        for (uint32_t x = 0; x < kW; ++x) {
            const bool block = in_block(frame, x, y);
            const bool cell = ((x / 4) + (y / 4)) % 2 != 0;
            uint8_t* p = &px[(static_cast<size_t>(y) * kW + x) * bytes];
            p[0] = static_cast<uint8_t>(block ? 230 : cell ? 150 : 70);
            p[1] = static_cast<uint8_t>(block ? 220 : cell ? 120 : 90);
            p[2] = static_cast<uint8_t>(block ? 40 : cell ? 60 : 140);
            if (bytes == 4) p[3] = static_cast<uint8_t>(x * 7 + y * 13);
        }
    return px;
}

void four_channels_are_read_as_three(const std::string& path, VulkanContext& ctx)
{
    std::printf("a four-channel frame\n");
    Node rgb, rgba;
    if (!rgb.open(path) || !rgba.open(path)) return check(false, "opens");
    constexpr uint32_t frames = 8;
    bool same = true;
    size_t found = 0;
    for (uint32_t i = 0; i < frames; ++i) {
        auto a = clip_frame(i, 3), b = clip_frame(i, 4);
        int rc_a = -1, rc_b = -1;
        const auto ma = rgb.mask(ctx, a, SPC_PIXEL_FORMAT_RGB24, 3, i, rc_a);
        const auto mb = rgba.mask(ctx, b, SPC_PIXEL_FORMAT_RGBA32, 4, i, rc_b);
        same = same && rc_a == 0 && rc_b == 0 && !ma.empty() && ma == mb;
        if (i + 1 == frames && !ma.empty())
            for (uint32_t y = 0; y < kH; ++y)
                for (uint32_t x = 0; x < kW; ++x) found += in_block(i, x, y) && ma[y * kW + x] != 0;
    }
    check(found > 32, "the block is found in colour (" + std::to_string(found) + " of its 64 pixels)");
    check(same, "is masked as the same frame without its fourth channel");
}

void sixteen_bits_are_refused(const std::string& path, VulkanContext& ctx)
{
    std::printf("a frame of 16-bit levels\n");
    Node node;
    if (!node.open(path)) return check(false, "opens");
    std::vector<uint8_t> px(static_cast<size_t>(kW) * kH * 2, 0x40);
    int rc = 0;
    node.mask(ctx, px, SPC_PIXEL_FORMAT_GRAY16, 2, 0, rc);
    check(rc != 0, "is refused");
}

}  // namespace

int main(int argc, char** argv)
{
    if (argc < 2) {
        std::fprintf(stderr, "usage: %s <path-to-subsense_bgs>\n", argv[0]);
        return 2;
    }
    auto ctx = VulkanContext::get_shared();
    if (!ctx || !ctx->valid) {
        std::printf("SKIPPED: no Vulkan device\n");
        return 0;
    }
    const std::string path = argv[1];
    four_channels_are_read_as_three(path, *ctx);
    sixteen_bits_are_refused(path, *ctx);
    std::printf("%s: %d failure(s)\n", failures ? "FAILED" : "PASSED", failures);
    return failures ? 1 : 0;
}
