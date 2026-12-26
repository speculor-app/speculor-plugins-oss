// subsense_bgs on the GPU: a four-channel frame is read as its three colours,
// a frame on the GPU whose rows are padded is read by its rows, a frame of
// 16-bit levels is refused rather than read as bytes, and each pixel's
// sensitivity adapts as it does on the CPU.
//
// usage: spc_subsense_bgs_gpu_tests <path-to-subsense_bgs>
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

// a frame of `px`, and `detect` as its detect mask when given
struct Inputs {
    Inputs(std::vector<uint8_t>& px, SpcPixelFormat format, uint32_t bytes, uint64_t sequence,
           std::vector<uint8_t>* detect)
    {
        frames[0].data = px.data();
        frames[0].width = kW;
        frames[0].height = kH;
        frames[0].stride = kW * bytes;
        frames[0].format = format;
        frames[0].sequence = sequence;
        if (detect) {
            frames[1].data = detect->data();
            frames[1].width = kW;
            frames[1].height = kH;
            frames[1].stride = kW;
            frames[1].format = SPC_PIXEL_FORMAT_GRAY8;
            count = 2;
        }
        for (uint32_t i = 0; i < count; ++i) {
            data[i].type = SPC_DATA_FRAME;
            data[i].frame = &frames[i];
        }
    }
    Inputs(const Inputs&) = delete;
    Inputs& operator=(const Inputs&) = delete;

    SpcFrame frames[2]{};
    SpcData data[2]{};
    uint32_t count = 1;
};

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
                              uint64_t sequence, int& rc, std::vector<uint8_t>* detect = nullptr)
    {
        Inputs in(px, format, bytes, sequence, detect);
        std::vector<uint8_t> m;
        if (!display_test::record_gpu_gray(ctx, p_, in.data, in.count, 2, rc, m)) m.clear();
        return m;
    }

    // record_gpu over a packed RGB24 frame `px` lent on the GPU with padded rows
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

    // process() over a frame of `px`: the CPU's mask, empty when none came
    std::vector<uint8_t> cpu_mask(std::vector<uint8_t>& px, SpcPixelFormat format, uint32_t bytes,
                                  uint64_t sequence, std::vector<uint8_t>* detect = nullptr)
    {
        Inputs in(px, format, bytes, sequence, detect);
        SpcData outputs[2]{};
        if (p_.process(in.data, in.count, outputs, 2) != 0 || !outputs[0].frame) return {};
        const SpcFrame* f = outputs[0].frame;
        std::vector<uint8_t> m(static_cast<size_t>(kW) * kH);
        for (uint32_t y = 0; y < kH; ++y)
            std::memcpy(&m[static_cast<size_t>(y) * kW], f->data + static_cast<size_t>(y) * f->stride, kW);
        return m;
    }

    // the mask of either path
    std::vector<uint8_t> mask_on(bool gpu, VulkanContext& ctx, std::vector<uint8_t>& px, SpcPixelFormat format,
                                 uint32_t bytes, uint64_t sequence, std::vector<uint8_t>* detect = nullptr)
    {
        int rc = 0;
        return gpu ? mask(ctx, px, format, bytes, sequence, rc, detect) : cpu_mask(px, format, bytes, sequence, detect);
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

void padded_rows_on_the_gpu_are_read_by_row(const std::string& path, VulkanContext& ctx)
{
    std::printf("a frame on the GPU whose rows are padded\n");
    Node packed, padded;
    if (!packed.open(path) || !padded.open(path)) return check(false, "opens");
    bool same = true;
    for (uint32_t i = 0; i < 8; ++i) {
        auto px = clip_frame(i, 3);
        int rc_a = -1, rc_b = -1;
        const auto ma = packed.mask(ctx, px, SPC_PIXEL_FORMAT_RGB24, 3, i, rc_a);
        const auto mb = padded.lent_mask(ctx, px, kW * 3 + 12, i, rc_b);
        same = same && rc_a == 0 && rc_b == 0 && !ma.empty() && ma == mb;
    }
    check(same, "is masked as the same frame with its rows packed");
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

constexpr uint32_t kBlockX = 24, kBlockY = 16, kBlock = 16;

bool in_still_block(uint32_t x, uint32_t y)
{
    return x >= kBlockX && x < kBlockX + kBlock && y >= kBlockY && y < kBlockY + kBlock;
}

// two pixels in from the block's edge, where the texture LBSP sees is unchanged
bool inside_still_block(uint32_t x, uint32_t y)
{
    return x >= kBlockX + 2 && x < kBlockX + kBlock - 2 && y >= kBlockY + 2 && y < kBlockY + kBlock - 2;
}

int noise(uint32_t x, uint32_t y, uint32_t frame)
{
    return static_cast<int>(((x * 73856093u) ^ (y * 19349663u) ^ (frame * 83492791u)) % 3u) - 1;
}

// The chequer of clip_frame, still but for a level of noise, the block painted
// over when `paint`.
std::vector<uint8_t> still_frame(uint32_t frame, bool paint)
{
    std::vector<uint8_t> px(static_cast<size_t>(kW) * kH * 3);
    for (uint32_t y = 0; y < kH; ++y)
        for (uint32_t x = 0; x < kW; ++x) {
            const bool cell = ((x / 4) + (y / 4)) % 2 != 0;
            const bool block = paint && in_still_block(x, y);
            const int n = noise(x, y, frame);
            uint8_t* p = &px[(static_cast<size_t>(y) * kW + x) * 3];
            p[0] = static_cast<uint8_t>(block ? 230 : (cell ? 150 : 70) + n);
            p[1] = static_cast<uint8_t>(block ? 220 : (cell ? 120 : 90) + n);
            p[2] = static_cast<uint8_t>(block ? 40 : (cell ? 60 : 140) + n);
        }
    return px;
}

// A gentle slope, still but for a level of noise, the block's levels `lift` higher.
std::vector<uint8_t> slope_frame(uint32_t frame, uint32_t bytes, int lift)
{
    std::vector<uint8_t> px(static_cast<size_t>(kW) * kH * bytes);
    for (uint32_t y = 0; y < kH; ++y)
        for (uint32_t x = 0; x < kW; ++x) {
            const int up = (in_still_block(x, y) ? lift : 0) + noise(x, y, frame);
            const int slope = static_cast<int>(x + y) / 4;
            uint8_t* p = &px[(static_cast<size_t>(y) * kW + x) * bytes];
            p[0] = static_cast<uint8_t>(100 + slope + up);
            if (bytes == 3) {
                p[1] = static_cast<uint8_t>(80 + static_cast<int>(x) / 4 + up);
                p[2] = static_cast<uint8_t>(60 + static_cast<int>(y) / 4 + up);
            }
        }
    return px;
}

// `block` counts the pixels `in` the block; `rest` those outside it.
struct Tally {
    size_t found = 0, block = 0, stray = 0, rest = 0;

    void add(const std::vector<uint8_t>& m, bool (*in)(uint32_t, uint32_t) = in_still_block)
    {
        for (uint32_t y = 0; y < kH; ++y)
            for (uint32_t x = 0; x < kW; ++x) {
                const bool on = m[static_cast<size_t>(y) * kW + x] != 0;
                if (in(x, y)) {
                    ++block;
                    found += on;
                } else if (!in_still_block(x, y)) {
                    ++rest;
                    stray += on;
                }
            }
    }
    double found_share() const { return block ? static_cast<double>(found) / static_cast<double>(block) : 0.0; }
    double stray_share() const { return rest ? static_cast<double>(stray) / static_cast<double>(rest) : 1.0; }
    double any_share() const
    {
        return block + rest ? static_cast<double>(found + stray) / static_cast<double>(block + rest) : 1.0;
    }
};

std::string percent(double share)
{
    return std::to_string(static_cast<int>(share * 100.0 + 0.5)) + "%";
}

// Run `frames` frames of the slope, the block's levels `lift` higher from `from`
// on, tallying the masks of frames [a, b) and [b, frames) inside the block.
bool run_lift(bool gpu, const std::string& path, VulkanContext& ctx, SpcPixelFormat format, uint32_t bytes,
              uint32_t frames, uint32_t from, int lift, uint32_t a, uint32_t b, Tally& before, Tally& after)
{
    Node node;
    if (!node.open(path)) return false;
    for (uint32_t i = 0; i < frames; ++i) {
        auto px = slope_frame(i, bytes, i >= from ? lift : 0);
        const auto m = node.mask_on(gpu, ctx, px, format, bytes, i);
        if (m.empty()) return false;
        if (i >= a && i < b) before.add(m, inside_still_block);
        if (i >= b) after.add(m, inside_still_block);
    }
    return true;
}

// A pixel's thresholds tighten while it stays background, from the initial 30
// levels towards half that: a change of 22 levels in colour alone passes for
// background while they are new, and is found once the background has been
// still a while.
void thresholds_tighten_on_a_still_background(const std::string& path, VulkanContext& ctx, SpcPixelFormat format,
                                               uint32_t bytes, const char* what)
{
    std::printf("%s\n", what);
    for (bool gpu : {false, true}) {
        const std::string on = gpu ? "GPU: " : "CPU: ";
        Tally unused, early, quiet, late;
        if (!run_lift(gpu, path, ctx, format, bytes, 15, 10, 22, 0, 10, unused, early) ||
            !run_lift(gpu, path, ctx, format, bytes, 105, 100, 22, 80, 100, quiet, late))
            return check(false, on + "gives masks");
        check(early.found_share() <= 0.1,
              on + "a change of 22 levels passes for background while the thresholds are new (" +
                  percent(early.found_share()) + " found)");
        check(quiet.any_share() <= 0.01,
              on + "a still background stays quiet (" + percent(quiet.any_share()) + " foreground)");
        check(late.found_share() >= 0.9,
              on + "the change is found once the background has been still (" + percent(late.found_share()) + ")");
    }
}

// A pixel that stays foreground widens its thresholds until what covers it
// matches its samples, and then takes it into them.
void what_stays_is_taken_in(const std::string& path, VulkanContext& ctx)
{
    std::printf("an object that stays\n");
    for (bool gpu : {false, true}) {
        const std::string on = gpu ? "GPU: " : "CPU: ";
        Node node;
        if (!node.open(path)) return check(false, on + "opens");
        Tally first, last;
        bool ok = true;
        for (uint32_t i = 0; ok && i < 300; ++i) {
            auto px = still_frame(i, i >= 20);
            const auto m = node.mask_on(gpu, ctx, px, SPC_PIXEL_FORMAT_RGB24, 3, i);
            ok = !m.empty();
            if (ok && i >= 20 && i < 25) first.add(m);
            if (ok && i >= 280) last.add(m);
        }
        if (!ok) return check(false, on + "gives masks");
        check(first.found_share() >= 0.9, on + "is found when it appears (" + percent(first.found_share()) + ")");
        check(last.found_share() <= 0.1,
              on + "is background 260 frames on (" + percent(last.found_share()) + " still found)");
    }
}

// A pixel the detect mask leaves out is never foreground.
void the_detect_mask_holds(const std::string& path, VulkanContext& ctx)
{
    std::printf("a detect mask over the left of the frame\n");
    std::vector<uint8_t> detect(static_cast<size_t>(kW) * kH, 0);
    for (uint32_t y = 0; y < kH; ++y)
        for (uint32_t x = 0; x < kBlockX + kBlock / 2; ++x) detect[static_cast<size_t>(y) * kW + x] = 255;
    for (bool gpu : {false, true}) {
        const std::string on = gpu ? "GPU: " : "CPU: ";
        Node node;
        if (!node.open(path)) return check(false, on + "opens");
        size_t kept = 0, kept_found = 0, outside_found = 0;
        bool ok = true;
        for (uint32_t i = 0; ok && i < 25; ++i) {
            auto px = still_frame(i, i >= 20);
            const auto m = node.mask_on(gpu, ctx, px, SPC_PIXEL_FORMAT_RGB24, 3, i, &detect);
            ok = !m.empty();
            for (uint32_t y = 0; ok && y < kH; ++y)
                for (uint32_t x = 0; x < kW; ++x) {
                    const bool fg = m[static_cast<size_t>(y) * kW + x] != 0;
                    if (detect[static_cast<size_t>(y) * kW + x] == 0) {
                        outside_found += fg;
                    } else if (i >= 20 && in_still_block(x, y)) {
                        ++kept;
                        kept_found += fg;
                    }
                }
        }
        if (!ok) return check(false, on + "gives masks");
        check(kept && kept_found * 10 >= kept * 9,
              on + "the block is found where the mask keeps it (" + std::to_string(kept_found) + " of " +
                  std::to_string(kept) + ")");
        check(outside_found == 0, on + "and nothing where it leaves the frame out (" +
                                      std::to_string(outside_found) + " pixels)");
    }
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
    padded_rows_on_the_gpu_are_read_by_row(path, *ctx);
    sixteen_bits_are_refused(path, *ctx);
    thresholds_tighten_on_a_still_background(path, *ctx, SPC_PIXEL_FORMAT_RGB24, 3, "a still background in colour");
    thresholds_tighten_on_a_still_background(path, *ctx, SPC_PIXEL_FORMAT_GRAY8, 1, "a still background in grey");
    what_stays_is_taken_in(path, *ctx);
    the_detect_mask_holds(path, *ctx);
    std::printf("%s: %d failure(s)\n", failures ? "FAILED" : "PASSED", failures);
    return failures ? 1 : 0;
}
