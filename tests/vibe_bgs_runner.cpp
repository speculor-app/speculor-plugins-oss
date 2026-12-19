// vibe_bgs on the CPU: a new sample count makes the model again rather than
// reading past the samples it holds, and a frame of float levels is refused
// rather than read as 16-bit ones.
//
// usage: spc_vibe_bgs_tests <path-to-vibe_bgs>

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

constexpr uint32_t kW = 64, kH = 48;

class Node {
public:
    bool open(const std::string& path)
    {
        if (!p_.load(path) || !p_.create()) {
            std::printf("  cannot load %s: %s\n", path.c_str(), p_.error().c_str());
            return false;
        }
        p_.set_host_services(host_.services());
        return p_.start() == 0;
    }
    ~Node() { p_.stop(); }

    bool set_int(const char* name, int value)
    {
        SpcParameterDesc d{};
        if (p_.get_parameter(name, &d) != 0) return false;
        d.int_val.value = value;
        return p_.set_parameter(name, &d) == 0;
    }

    // process() over a frame of `px`: what it returned, and the mask in `m`
    // when one came
    int mask(std::vector<uint8_t>& px, SpcPixelFormat format, uint32_t bytes, uint64_t sequence,
             std::vector<uint8_t>& m)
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
        SpcData outputs[2]{};
        m.clear();
        const int rc = p_.process(&input, 1, outputs, 2);
        if (rc == 0 && outputs[0].frame) {
            const SpcFrame* f = outputs[0].frame;
            m.resize(static_cast<size_t>(kW) * kH);
            for (uint32_t y = 0; y < kH; ++y)
                std::memcpy(&m[static_cast<size_t>(y) * kW], f->data + static_cast<size_t>(y) * f->stride, kW);
        }
        return rc;
    }

private:
    spc::testing::PluginUnderTest p_;
    spc::testing::FakeHost host_;
};

double foreground_share(const std::vector<uint8_t>& m)
{
    size_t n = 0;
    for (uint8_t v : m) n += v != 0;
    return m.empty() ? 1.0 : static_cast<double>(n) / static_cast<double>(m.size());
}

std::string percent(double share)
{
    return std::to_string(static_cast<int>(share * 100.0 + 0.5)) + "%";
}

// The model is made with 16 samples a pixel, then the count goes to 64 as the
// scene changes. Made again from that frame, the model takes the new scene for
// background.
void a_new_sample_count_makes_the_model_again(const std::string& path)
{
    std::printf("BG Samples raised mid-run\n");
    Node node;
    if (!node.open(path) || !node.set_int("bg_samples", 16)) return check(false, "opens with 16 samples");
    std::vector<uint8_t> m;
    for (uint32_t i = 0; i < 30; ++i) {
        std::vector<uint8_t> px(static_cast<size_t>(kW) * kH, 60);
        if (node.mask(px, SPC_PIXEL_FORMAT_GRAY8, 1, i, m) != 0 || m.empty())
            return check(false, "gives masks");
    }
    if (!node.set_int("bg_samples", 64)) return check(false, "takes 64 samples");
    std::vector<uint8_t> px(static_cast<size_t>(kW) * kH, 200);
    const int rc = node.mask(px, SPC_PIXEL_FORMAT_GRAY8, 1, 30, m);
    check(rc == 0 && !m.empty() && foreground_share(m) <= 0.05,
          "the next frame makes the model again (" + percent(foreground_share(m)) + " foreground)");
}

void a_float_frame_is_refused(const std::string& path)
{
    std::printf("a frame of float levels\n");
    Node node;
    if (!node.open(path)) return check(false, "opens");
    std::vector<uint8_t> px(static_cast<size_t>(kW) * kH * sizeof(float));
    const float level = 0.25f;
    for (size_t i = 0; i < px.size(); i += sizeof(float)) std::memcpy(&px[i], &level, sizeof(float));
    std::vector<uint8_t> m;
    const int rc = node.mask(px, SPC_PIXEL_FORMAT_FLOAT32, sizeof(float), 0, m);
    check(rc != 0 && m.empty(), "is refused");
}

}  // namespace

int main(int argc, char** argv)
{
    if (argc < 2) {
        std::fprintf(stderr, "usage: %s <path-to-vibe_bgs>\n", argv[0]);
        return 2;
    }
    const std::string path = argv[1];
    a_new_sample_count_makes_the_model_again(path);
    a_float_frame_is_refused(path);
    std::printf("%s: %d failure(s)\n", failures ? "FAILED" : "PASSED", failures);
    return failures ? 1 : 0;
}
