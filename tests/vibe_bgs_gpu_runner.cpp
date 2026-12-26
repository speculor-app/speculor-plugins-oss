// vibe_bgs on the GPU: a four-channel frame is read as its three colours, a
// frame of float levels is refused, a 16-bit colour is told from the
// background as on the CPU however far apart they are, and a frame whose rows
// are padded is read by its rows, from the CPU or already on the GPU.
//
// usage: spc_vibe_bgs_gpu_tests <path-to-vibe_bgs>
// SKIPs (exit 0) without a Vulkan device.

#include "display_gpu_harness.h"

#include <testing/fake_host.h>

#include <gpu/gpu_host.h>

#include <cstdint>
#include <cstdio>
#include <cstring>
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

// a frame of `px` whose rows are `stride` bytes apart
struct Input {
    Input(std::vector<uint8_t>& px, SpcPixelFormat format, uint32_t stride, uint64_t sequence)
    {
        frame.data = px.data();
        frame.width = kW;
        frame.height = kH;
        frame.stride = stride;
        frame.format = format;
        frame.sequence = sequence;
        data.type = SPC_DATA_FRAME;
        data.frame = &frame;
    }
    Input(const Input&) = delete;
    Input& operator=(const Input&) = delete;

    SpcFrame frame{};
    SpcData data{};
};

class Node {
public:
    bool open(const std::string& path, int threshold = 0)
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
        if (threshold) {
            SpcParameterDesc d{};
            if (p_.get_parameter("threshold", &d) != 0) return false;
            d.int_val.value = threshold;
            if (p_.set_parameter("threshold", &d) != 0) return false;
        }
        return p_.start() == 0;
    }
    ~Node() { p_.stop(); }

    // the mask of a frame of `px` on either path; `rc` what the call returned
    std::vector<uint8_t> mask(bool gpu, VulkanContext& ctx, std::vector<uint8_t>& px, SpcPixelFormat format,
                              uint32_t stride, uint64_t sequence, int& rc)
    {
        Input in(px, format, stride, sequence);
        std::vector<uint8_t> m;
        if (gpu) {
            if (!display_test::record_gpu_gray(ctx, p_, &in.data, 1, 2, rc, m)) m.clear();
            return m;
        }
        SpcData outputs[2]{};
        rc = p_.process(&in.data, 1, outputs, 2);
        if (rc != 0 || !outputs[0].frame) return {};
        const SpcFrame* f = outputs[0].frame;
        m.resize(static_cast<size_t>(kW) * kH);
        for (uint32_t y = 0; y < kH; ++y)
            std::memcpy(&m[static_cast<size_t>(y) * kW], f->data + static_cast<size_t>(y) * f->stride, kW);
        return m;
    }

    // the mask of a packed RGB24 frame `px` lent on the GPU with padded rows
    std::vector<uint8_t> lent_mask(VulkanContext& ctx, const std::vector<uint8_t>& px, uint32_t stride,
                                   uint64_t sequence, int& rc)
    {
        display_test::LentFrame in(ctx, px, kW, kH, kW * 3, stride, SPC_PIXEL_FORMAT_RGB24, sequence);
        SpcData data{};
        data.type = SPC_DATA_FRAME;
        data.frame = &in.frame;
        std::vector<uint8_t> m;
        if (!in.ok() || !display_test::record_gpu_gray(ctx, p_, &data, 1, 2, rc, m)) m.clear();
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

// A chequer of 4-pixel cells and a bright block crossing it 3 pixels a frame,
// `bytes` 3 or 4 a pixel, rows `stride` bytes apart; a fourth channel and the
// padding carry levels of their own.
std::vector<uint8_t> clip_frame(uint32_t frame, uint32_t bytes, uint32_t stride)
{
    std::vector<uint8_t> px(static_cast<size_t>(stride) * kH);
    for (size_t i = 0; i < px.size(); ++i) px[i] = static_cast<uint8_t>(i * 31);
    for (uint32_t y = 0; y < kH; ++y)
        for (uint32_t x = 0; x < kW; ++x) {
            const bool block = in_block(frame, x, y);
            const bool cell = ((x / 4) + (y / 4)) % 2 != 0;
            uint8_t* p = &px[static_cast<size_t>(y) * stride + static_cast<size_t>(x) * bytes];
            p[0] = static_cast<uint8_t>(block ? 230 : cell ? 150 : 70);
            p[1] = static_cast<uint8_t>(block ? 220 : cell ? 120 : 90);
            p[2] = static_cast<uint8_t>(block ? 40 : cell ? 60 : 140);
            if (bytes == 4) p[3] = static_cast<uint8_t>(x * 7 + y * 13);
        }
    return px;
}

// share of the pixels the two masks mark differently; 1 when either is missing
double share_differing(const std::vector<uint8_t>& a, const std::vector<uint8_t>& b)
{
    if (a.empty() || a.size() != b.size()) return 1.0;
    size_t n = 0;
    for (size_t i = 0; i < a.size(); ++i) n += (a[i] != 0) != (b[i] != 0);
    return static_cast<double>(n) / static_cast<double>(a.size());
}

size_t found_in_block(const std::vector<uint8_t>& m, uint32_t frame)
{
    size_t n = 0;
    for (uint32_t y = 0; y < kH && !m.empty(); ++y)
        for (uint32_t x = 0; x < kW; ++x) n += in_block(frame, x, y) && m[static_cast<size_t>(y) * kW + x] != 0;
    return n;
}

std::string percent(double share)
{
    return std::to_string(static_cast<int>(share * 100.0 + 0.5)) + "%";
}

// Two nodes, one given the clip as `format_b` with rows `stride_b` bytes
// apart: their masks agree but for the odd sample two writes race for.
void read_alike(const std::string& path, VulkanContext& ctx, SpcPixelFormat format_b, uint32_t bytes_b,
                uint32_t stride_b, const char* what, bool lent = false)
{
    std::printf("%s\n", what);
    Node a, b;
    if (!a.open(path) || !b.open(path)) return check(false, "opens");
    constexpr uint32_t frames = 8;
    double worst = 0.0;
    size_t found = 0;
    bool ok = true;
    for (uint32_t i = 0; ok && i < frames; ++i) {
        auto pa = clip_frame(i, 3, kW * 3), pb = clip_frame(i, bytes_b, lent ? kW * 3 : stride_b);
        int rc_a = -1, rc_b = -1;
        const auto ma = a.mask(true, ctx, pa, SPC_PIXEL_FORMAT_RGB24, kW * 3, i, rc_a);
        const auto mb = lent ? b.lent_mask(ctx, pb, stride_b, i, rc_b)
                             : b.mask(true, ctx, pb, format_b, stride_b, i, rc_b);
        ok = rc_a == 0 && rc_b == 0 && !ma.empty() && !mb.empty();
        const double d = share_differing(ma, mb);
        if (d > worst) worst = d;
        if (i + 1 == frames) found = found_in_block(ma, i);
    }
    if (!ok) return check(false, "gives masks");
    check(found > 32, "the block is found (" + std::to_string(found) + " of its 64 pixels)");
    check(worst <= 0.01, "is masked as the packed three-channel frame (" + percent(worst) + " of pixels differ)");
}

void a_float_frame_is_refused(const std::string& path, VulkanContext& ctx)
{
    std::printf("a frame of float levels\n");
    Node node;
    if (!node.open(path)) return check(false, "opens");
    std::vector<uint8_t> px(static_cast<size_t>(kW) * kH * sizeof(float));
    const float level = 0.25f;
    for (size_t i = 0; i < px.size(); i += sizeof(float)) std::memcpy(&px[i], &level, sizeof(float));
    int rc = 0;
    node.mask(true, ctx, px, SPC_PIXEL_FORMAT_FLOAT32, kW * sizeof(float), 0, rc);
    check(rc != 0, "is refused");
}

// a 16-bit colour frame of `bg`, the block where it starts `fg` when `paint`
std::vector<uint8_t> rgb48_frame(const uint16_t bg[3], const uint16_t fg[3], bool paint)
{
    std::vector<uint8_t> px(static_cast<size_t>(kW) * kH * 6);
    for (uint32_t y = 0; y < kH; ++y)
        for (uint32_t x = 0; x < kW; ++x) {
            const uint16_t* c = paint && in_block(0, x, y) ? fg : bg;
            std::memcpy(&px[(static_cast<size_t>(y) * kW + x) * 6], c, 6);
        }
    return px;
}

// An object 59,000 levels from the background in one channel: its distance
// squared needs more than 32 bits.
void a_far_16_bit_colour_is_found(const std::string& path, VulkanContext& ctx)
{
    std::printf("a 16-bit colour far from the background\n");
    const uint16_t bg[3] = {1000, 1000, 1000}, fg[3] = {60000, 30000, 1000};
    for (bool gpu : {false, true}) {
        const std::string on = gpu ? "GPU: " : "CPU: ";
        Node node;
        if (!node.open(path)) return check(false, on + "opens");
        size_t found = 0;
        bool ok = true;
        for (uint32_t i = 0; ok && i < 21; ++i) {
            auto px = rgb48_frame(bg, fg, i == 20);
            int rc = 0;
            const auto m = node.mask(gpu, ctx, px, SPC_PIXEL_FORMAT_RGB48, kW * 6, i, rc);
            ok = rc == 0 && !m.empty();
            if (ok && i == 20) found = found_in_block(m, 0);
        }
        if (!ok) return check(false, on + "gives masks");
        check(found == 64, on + "is found (" + std::to_string(found) + " of its 64 pixels)");
    }
}

// At Threshold 70 a 16-bit colour's threshold squared needs more than 31 bits.
void a_still_16_bit_colour_background_stays_quiet(const std::string& path, VulkanContext& ctx)
{
    std::printf("a still 16-bit colour background at Threshold 70\n");
    const uint16_t bg[3] = {20000, 30000, 40000};
    for (bool gpu : {false, true}) {
        const std::string on = gpu ? "GPU: " : "CPU: ";
        Node node;
        if (!node.open(path, 70)) return check(false, on + "opens");
        size_t fg = 0, all = 0;
        bool ok = true;
        for (uint32_t i = 0; ok && i < 30; ++i) {
            auto px = rgb48_frame(bg, bg, false);
            int rc = 0;
            const auto m = node.mask(gpu, ctx, px, SPC_PIXEL_FORMAT_RGB48, kW * 6, i, rc);
            ok = rc == 0 && !m.empty();
            if (ok && i >= 20) {
                for (uint8_t v : m) fg += v != 0;
                all += m.size();
            }
        }
        if (!ok) return check(false, on + "gives masks");
        const double share = all ? static_cast<double>(fg) / static_cast<double>(all) : 1.0;
        check(share <= 0.01, on + "stays background (" + percent(share) + " foreground)");
    }
}

}  // namespace

int main(int argc, char** argv)
{
    if (argc < 2) {
        std::fprintf(stderr, "usage: %s <path-to-vibe_bgs>\n", argv[0]);
        return 2;
    }
    auto ctx = VulkanContext::get_shared();
    if (!ctx || !ctx->valid) {
        std::printf("SKIPPED: no Vulkan device\n");
        return 0;
    }
    const std::string path = argv[1];
    read_alike(path, *ctx, SPC_PIXEL_FORMAT_RGBA32, 4, kW * 4, "a four-channel frame");
    read_alike(path, *ctx, SPC_PIXEL_FORMAT_RGB24, 3, kW * 3 + 20, "a frame whose rows are padded");
    read_alike(path, *ctx, SPC_PIXEL_FORMAT_RGB24, 3, kW * 3 + 12, "a frame on the GPU whose rows are padded", true);
    a_float_frame_is_refused(path, *ctx);
    a_far_16_bit_colour_is_found(path, *ctx);
    a_still_16_bit_colour_background_stays_quiet(path, *ctx);
    std::printf("%s: %d failure(s)\n", failures ? "FAILED" : "PASSED", failures);
    return failures ? 1 : 0;
}
