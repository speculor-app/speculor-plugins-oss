// subsense_bgs on the CPU: the texture descriptor compares the places its
// pattern draws, a four-channel frame is read as its three colours, and the
// masks of a fixed clip are the same on every platform.
//
// usage: spc_subsense_bgs_tests <path-to-subsense_bgs>

#include <testing/fake_host.h>
#include <testing/plugin_under_test.h>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace {

int failures = 0;

void check(bool ok, const std::string& what)
{
    std::printf("  %s: %s\n", ok ? "ok  " : "FAIL", what.c_str());
    if (!ok) ++failures;
}

struct Picture {
    uint32_t w = 0, h = 0;
    SpcPixelFormat format = SPC_PIXEL_FORMAT_GRAY8;
    std::vector<uint8_t> px;

    uint32_t bytes() const { return format == SPC_PIXEL_FORMAT_GRAY8 ? 1 : format == SPC_PIXEL_FORMAT_RGBA32 ? 4 : 3; }
};

class Node {
public:
    bool open(const std::string& path, int desc_threshold = 3)
    {
        if (!p_.load(path) || !p_.create()) {
            std::printf("  cannot load %s: %s\n", path.c_str(), p_.error().c_str());
            return false;
        }
        p_.set_host_services(host_.services());
        SpcParameterDesc d{};
        if (p_.get_parameter("initial_desc_threshold", &d) != 0) return false;
        d.int_val.value = desc_threshold;
        return p_.set_parameter("initial_desc_threshold", &d) == 0 && p_.start() == 0;
    }
    ~Node() { p_.stop(); }

    // the mask of `pic`, rows of w bytes; empty when none came
    std::vector<uint8_t> mask(Picture& pic, uint64_t sequence)
    {
        SpcFrame in{};
        in.data = pic.px.data();
        in.width = pic.w;
        in.height = pic.h;
        in.stride = pic.w * pic.bytes();
        in.format = pic.format;
        in.sequence = sequence;
        SpcData input{};
        input.type = SPC_DATA_FRAME;
        input.frame = &in;
        SpcData outputs[2]{};
        if (p_.process(&input, 1, outputs, 2) != 0 || !outputs[0].frame) return {};
        const SpcFrame* f = outputs[0].frame;
        std::vector<uint8_t> m(static_cast<size_t>(f->width) * f->height);
        for (uint32_t y = 0; y < f->height; ++y)
            std::memcpy(&m[static_cast<size_t>(y) * f->width], f->data + static_cast<size_t>(y) * f->stride, f->width);
        return m;
    }

private:
    spc::testing::PluginUnderTest p_;
    spc::testing::FakeHost host_;
};

Picture flat(uint32_t w, uint32_t h, uint8_t level)
{
    return {w, h, SPC_PIXEL_FORMAT_GRAY8, std::vector<uint8_t>(static_cast<size_t>(w) * h, level)};
}

// Two of a pixel's neighbours change and nothing else: its texture changed if,
// and only if, its pattern compares those places.
void the_descriptor_compares_its_pattern(const std::string& path)
{
    std::printf("the texture descriptor\n");
    constexpr uint32_t n = 32, cx = 16, cy = 16;
    const struct {
        int dx, dy;
        bool compared;
        const char* what;
    } cases[] = {
        {1, 2, true, "compares the row two below a pixel"},
        {2, 0, false, "and not two places either side of it"},
    };
    for (const auto& c : cases) {
        Node node;
        if (!node.open(path, 1)) return check(false, "opens");
        Picture pic = flat(n, n, 100);
        for (uint64_t i = 0; i < 3; ++i) node.mask(pic, i);
        pic.px[(cy + c.dy) * n + cx - c.dx] = 200;
        pic.px[(cy + c.dy) * n + cx + c.dx] = 200;
        const auto m = node.mask(pic, 3);
        check(!m.empty() && (m[cy * n + cx] != 0) == c.compared, c.what);
    }
}

// A chequer of 4-pixel cells, whose edges the model's jittered samples blur,
// and a bright block crossing it 3 pixels a frame.
Picture clip_frame(uint32_t frame, SpcPixelFormat format)
{
    constexpr uint32_t w = 64, h = 48;
    Picture pic{w, h, format, {}};
    const uint32_t bytes = pic.bytes();
    pic.px.resize(static_cast<size_t>(w) * h * bytes);
    for (uint32_t y = 0; y < h; ++y)
        for (uint32_t x = 0; x < w; ++x) {
            const bool block = x >= 10 + 3 * frame && x < 18 + 3 * frame && y >= 20 && y < 28;
            const bool cell = ((x / 4) + (y / 4)) % 2 != 0;
            const uint8_t rgb[3] = {
                static_cast<uint8_t>(block ? 230 : cell ? 150 : 70),
                static_cast<uint8_t>(block ? 220 : cell ? 120 : 90),
                static_cast<uint8_t>(block ? 40 : cell ? 60 : 140),
            };
            uint8_t* p = &pic.px[(static_cast<size_t>(y) * w + x) * bytes];
            if (bytes == 1) {
                p[0] = static_cast<uint8_t>((rgb[0] + rgb[1] + rgb[2]) / 3);
                continue;
            }
            std::memcpy(p, rgb, 3);
            if (bytes == 4) p[3] = static_cast<uint8_t>(x * 7 + y * 13);
        }
    return pic;
}

constexpr uint32_t kClipFrames = 6;

void four_channels_are_read_as_three(const std::string& path)
{
    std::printf("a four-channel frame\n");
    Node rgb, rgba;
    if (!rgb.open(path) || !rgba.open(path)) return check(false, "opens");
    bool same = true;
    for (uint32_t i = 0; i < kClipFrames; ++i) {
        Picture a = clip_frame(i, SPC_PIXEL_FORMAT_RGB24), b = clip_frame(i, SPC_PIXEL_FORMAT_RGBA32);
        const auto ma = rgb.mask(a, i), mb = rgba.mask(b, i);
        same = same && !ma.empty() && ma == mb;
    }
    check(same, "is masked as the same frame without its fourth channel");
}

uint64_t fnv1a(uint64_t h, const std::vector<uint8_t>& bytes)
{
    for (uint8_t b : bytes) h = (h ^ b) * 0x100000001b3ull;
    return h;
}

std::string hex(uint64_t v)
{
    char s[19];
    std::snprintf(s, sizeof s, "0x%016llx", static_cast<unsigned long long>(v));
    return s;
}

// The model's random draws are mapped from mt19937's output, which the
// standard fixes, and no frame here is late enough for the thresholds to
// adapt, so these masks are exact on every platform.
void the_masks_are_the_same_everywhere(const std::string& path)
{
    std::printf("a fixed clip\n");
    const struct {
        SpcPixelFormat format;
        uint64_t expected;
        const char* what;
    } cases[] = {
        {SPC_PIXEL_FORMAT_RGB24, 0x296f08a83feb2cf5ull, "in colour gives the masks it gives everywhere"},
        {SPC_PIXEL_FORMAT_GRAY8, 0x58daf765fea7cb23ull, "in grey gives the masks it gives everywhere"},
    };
    for (const auto& c : cases) {
        Node node;
        if (!node.open(path)) return check(false, "opens");
        uint64_t h = 0xcbf29ce484222325ull;
        size_t foreground = 0;
        for (uint32_t i = 0; i < kClipFrames; ++i) {
            Picture pic = clip_frame(i, c.format);
            const auto m = node.mask(pic, i);
            h = fnv1a(h, m);
            for (uint8_t v : m) foreground += v != 0;
        }
        check(h == c.expected,
              std::string(c.what) + " (" + std::to_string(foreground) + " foreground, checksum " + hex(h) + ")");
    }
}

}  // namespace

int main(int argc, char** argv)
{
    if (argc < 2) {
        std::fprintf(stderr, "usage: %s <path-to-subsense_bgs>\n", argv[0]);
        return 2;
    }
    const std::string path = argv[1];
    the_descriptor_compares_its_pattern(path);
    four_channels_are_read_as_three(path);
    the_masks_are_the_same_everywhere(path);
    std::printf("%s: %d failure(s)\n", failures ? "FAILED" : "PASSED", failures);
    return failures ? 1 : 0;
}
