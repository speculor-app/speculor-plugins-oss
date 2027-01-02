// The RTL-SDR sources streaming from a stand-in librtlsdr (fake_rtlsdr.h): the
// receiver they open, what a block of samples holds and says of itself, what a
// node that falls behind loses, and a receiver that is pulled out and plugged in
// again. Both find the receiver again by its id; knowing a V4 is rtl_sdr's, as
// nesdr goes by its model.

#include "fake_rtlsdr.h"

#include <speculor/sdr_params.h>
#include <testing/fake_host.h>
#include <testing/plugin_under_test.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

namespace {

using spc::testing::FakeHost;
using spc::testing::PluginUnderTest;

int failures = 0;

void check(bool cond, const std::string& what)
{
    std::printf("  %-74s %s\n", what.c_str(), cond ? "ok" : "FAIL");
    if (!cond) ++failures;
}

constexpr uint32_t kRate = 2048000;
constexpr uint32_t kReportedRate = kRate - 3;
constexpr int64_t kUtc = 1'700'000'000'000'000'000;
constexpr uint32_t kDelivery = 65536;  // samples, 32 ms at kRate
constexpr uint32_t kBlock = 4096;
constexpr uint32_t kHeld = 2097152;    // the most samples a node holds

int16_t level(int byte)
{
    return static_cast<int16_t>((byte * 2 - 255) * 128);
}

template <class Fill>
bool set(PluginUnderTest& p, const char* name, Fill fill)
{
    auto desc = std::make_unique<SpcParameterDesc>();
    if (p.get_parameter(name, desc.get()) != 0) return false;
    fill(*desc);
    return p.set_parameter(name, desc.get()) == 0;
}

bool set_int(PluginUnderTest& p, const char* name, int32_t v)
{
    return set(p, name, [&](SpcParameterDesc& d) { d.int_val.value = v; });
}

// A node whose receiver is the listed one at `position` (0 is None), tuned to
// `center` at kRate with a manual gain of 30 dB.
bool make_node(PluginUnderTest& p, FakeHost& host, int position, int32_t center)
{
    if (!p.create()) return false;
    p.set_host_services(host.services());
    p.params()->list_options(host.services(), true);
    return set(p, "device", [&](SpcParameterDesc& d) { d.enum_val.value = position; }) &&
           set_int(p, SPC_SDR_CENTER_FREQ, center) && set_int(p, SPC_SDR_SAMPLE_RATE, kRate) &&
           set(p, SPC_SDR_AGC_ENABLED, [](SpcParameterDesc& d) { d.bool_val.value = 0; }) &&
           set(p, SPC_SDR_GAIN, [](SpcParameterDesc& d) { d.float_val.value = 30.0f; });
}

bool deliver(const std::vector<unsigned char>& bytes)
{
    return fake_rtlsdr_deliver(bytes.data(), static_cast<uint32_t>(bytes.size())) == 0;
}

std::vector<unsigned char> filled(uint32_t samples, int byte)
{
    return std::vector<unsigned char>(static_cast<size_t>(samples) * 2,
                                      static_cast<unsigned char>(byte));
}

struct Block {
    std::vector<int16_t> iq;
    uint64_t sequence = 0;
    int64_t timestamp_ns = 0;
    double rate = 0, center = 0, bandwidth = 0, gain = 0;
};

// The next block the node sends; false when it sends none.
bool next_block(PluginUnderTest& p, Block& b)
{
    SpcData out[1]{};
    if (p.process(nullptr, 0, out, 1) != 0 || !out[0].table) return false;
    const SpcTable& t = *out[0].table;
    const auto* iq = static_cast<const int16_t*>(t.data);
    b.iq.assign(iq, iq + static_cast<size_t>(t.record_count) * 2);
    b.sequence = t.sequence;
    b.timestamp_ns = t.timestamp_ns;
    b.rate = t.sample_rate_hz;
    b.center = t.center_freq_hz;
    b.bandwidth = t.bandwidth_hz;
    b.gain = t.gain_db;
    return true;
}

int times_logged(const FakeHost& host, const char* text)
{
    const auto& lines = host.log_lines();
    return static_cast<int>(std::count_if(lines.begin(), lines.end(), [&](const auto& line) {
        return line.find(text) != std::string::npos;
    }));
}

void the_receiver_chosen(PluginUnderTest& plugin)
{
    const FakeReceiver v3_then_v4[] = {{"RTL2838UHIDIR", "00000001"}, {"Blog V4", "00000002"}};
    const FakeReceiver v4_then_v3[] = {{"Blog V4", "00000002"}, {"RTL2838UHIDIR", "00000001"}};

    FakeHost host;
    fake_rtlsdr_set_receivers(v3_then_v4, 2);
    check(make_node(plugin, host, 2, 100'000'000), "the second receiver listed chosen");
    fake_rtlsdr_set_receivers(v4_then_v3, 2);
    check(plugin.start() == 0, "starts after the two receivers swapped ports");
    check(fake_rtlsdr_opened() == 0, "opens the receiver chosen, by its serial");
    plugin.destroy();
}

void a_v4(PluginUnderTest& plugin)
{
    const FakeReceiver v3_then_v4[] = {{"RTL2838UHIDIR", "00000001"}, {"Blog V4", "00000002"}};

    FakeHost host;
    fake_rtlsdr_set_receivers(v3_then_v4, 2);
    check(make_node(plugin, host, 2, 10'000'000), "a V4 chosen, tuned to 10 MHz");
    check(plugin.start() == 0, "starts");
    check(fake_rtlsdr_opened() == 1, "opens the V4");
    check(fake_rtlsdr_direct_sampling() == 0,
          "knows the V4 by what it read before opening it: no direct sampling");
    plugin.destroy();
}

void the_samples(PluginUnderTest& plugin)
{
    FakeHost host;
    host.serve_tables(plugin.descriptor());
    const FakeReceiver one[] = {{"RTL2838UHIDIR", "00000001"}};
    fake_rtlsdr_set_receivers(one, 1);
    check(make_node(plugin, host, 1, 100'000'000), "a receiver at 100 MHz, 2.048 MS/s, 30 dB");
    check(plugin.start() == 0, "starts");

    // 0 and 255 are the rails, 127 and 128 the levels either side of the middle
    std::vector<unsigned char> rails(2 * kDelivery);
    for (size_t i = 0; i < rails.size(); ++i)
        rails[i] = static_cast<unsigned char>("\x00\xff\x7f\x80"[i % 4]);
    host.set_time_ns(1'000'000'000, kUtc);
    check(deliver(rails), "a delivery reaches the node");
    check(fake_rtlsdr_buf_len() == 2 * kDelivery, "its read asks for a delivery every 32 ms");
    std::vector<Block> blocks;
    Block b;
    while (blocks.size() < 2 * kDelivery / kBlock && next_block(plugin, b)) blocks.push_back(b);
    check(blocks.size() == kDelivery / kBlock, "it goes out in blocks of 4096");
    if (blocks.size() != kDelivery / kBlock) {
        plugin.destroy();
        return;
    }

    const auto& iq = blocks[0].iq;
    check(iq[0] == level(0) && iq[1] == level(255) && iq[2] == level(127) && iq[3] == level(128),
          "an 8-bit level is read about 127.5: 0, 255, 127, 128 to -32640, 32640, -128, 128");
    bool counted = true, stamped = true, tuned = true, gain = true, bandwidth = true;
    for (size_t k = 0; k < blocks.size(); ++k) {
        const auto& blk = blocks[k];
        const uint64_t left = kDelivery - kBlock * k;
        const int64_t first = kUtc - static_cast<int64_t>(static_cast<double>(left) * 1e9 / kReportedRate);
        counted &= blk.sequence == k + 1;
        stamped &= std::llabs(blk.timestamp_ns - first) <= 1000;
        tuned &= blk.rate == kReportedRate && blk.center == 100'000'007.0;
        gain &= std::abs(blk.gain - 29.7) < 1e-9;
        bandwidth &= blk.bandwidth == kReportedRate;
    }
    check(counted, "the blocks' sequences count them from 1");
    check(stamped, "a block is stamped when its first sample was taken");
    check(tuned, "a block states the rate and centre the receiver reports");
    check(gain, "and the gain step the tuner took, 29.7 dB for 30");
    check(bandwidth, "and the rate as its bandwidth, with no IF filter set");

    check(set_int(plugin, SPC_SDR_BANDWIDTH, 1'000'000), "an IF filter of 1 MHz set while running");
    check(deliver(rails), "a delivery reaches the node");
    check(next_block(plugin, b) && b.bandwidth == 1e6,
          "a block states the IF filter where it is narrower than the rate");
    uint64_t last = b.sequence;
    while (next_block(plugin, b)) last = b.sequence;

    check(deliver(filled(6000, 128)), "6000 samples at 100 MHz reach the node");
    check(set_int(plugin, SPC_SDR_CENTER_FREQ, 101'000'000), "retuned to 101 MHz while running");
    check(deliver(filled(6000, 128)) && deliver(filled(kBlock, 128)),
          "then 6000 and 4096 samples at 101 MHz");
    std::vector<Block> mixed;
    while (mixed.size() < 8 && next_block(plugin, b)) mixed.push_back(b);
    const std::vector<size_t> sizes{4096, 1904, 4096, 1904, 4096};
    const std::vector<double> centres{100'000'007, 100'000'007, 101'000'007, 101'000'007,
                                      101'000'007};
    bool sized = mixed.size() == sizes.size(), centred = sized, numbered = sized;
    for (size_t k = 0; sized && k < mixed.size(); ++k) {
        sized &= mixed[k].iq.size() == sizes[k] * 2;
        centred &= mixed[k].center == centres[k];
        numbered &= mixed[k].sequence == last + 1 + k;
    }
    check(sized, "no block holds samples of two deliveries");
    check(centred, "each block states the centre its own samples were taken at");
    check(numbered, "the sequence counts every block, whatever its size");

    // each delivery of its own level, the node taking none until the last
    bool all = true;
    for (int k = 0; k < 40; ++k) all &= deliver(filled(kDelivery, k));
    check(all, "40 deliveries reach a node that takes none");
    const int let_go = 40 - static_cast<int>(kHeld / kDelivery);
    check(next_block(plugin, b) && b.iq[0] == level(let_go),
          "a node that falls behind loses the oldest deliveries");
    const auto lost = std::to_string(uint64_t{kDelivery} * let_go) + " samples were lost";
    check(times_logged(host, lost.c_str()) == 1, "and is told how many samples it lost");

    const auto asked = std::chrono::steady_clock::now();
    plugin.destroy();
    check(std::chrono::steady_clock::now() - asked < std::chrono::milliseconds(1500),
          "stops within a second while the receiver delivers nothing");
}

// A receiver that ends its samples, and one that falls silent without a word.
void a_receiver_that_comes_back(PluginUnderTest& plugin)
{
    constexpr int64_t kSecond = 1'000'000'000;
    const FakeReceiver two[] = {{"RTL2838UHIDIR", "00000001"}, {"RTL2838UHIDIR", "00000002"}};

    FakeHost host;
    host.serve_tables(plugin.descriptor());
    fake_rtlsdr_set_receivers(two, 2);
    check(make_node(plugin, host, 2, 100'000'000) && plugin.start() == 0,
          "the second of two receivers runs");
    const auto step = [&] {
        SpcData out[1]{};
        return plugin.process(nullptr, 0, out, 1);
    };
    Block b;
    check(deliver(filled(kBlock, 200)) && next_block(plugin, b) && b.sequence == 1,
          "and sends its samples");

    fake_rtlsdr_plug(1, false);
    host.advance_ns(4 * kSecond);
    check(step() == 0, "pulled out, it has nothing to send");
    host.advance_ns(kSecond);
    bool failed = step() != 0;
    for (int i = 0; i < 5; ++i) failed &= step() != 0;
    check(failed, "and after 5 s the node fails, which has the host wait before the next step");
    check(times_logged(host, "no samples for 5 s") == 1 && times_logged(host, "not connected") == 1,
          "saying once why");
    check(fake_rtlsdr_opens(0) == 0, "it takes no other receiver");
    check(set_int(plugin, SPC_SDR_CENTER_FREQ, 101'000'000), "retuned meanwhile to 101 MHz");

    fake_rtlsdr_plug(1, true);
    check(step() == 0 && fake_rtlsdr_opens(1) == 2, "plugged in again, it is opened");
    check(fake_rtlsdr_gain(1) == 297, "set to the gain there was");
    check(deliver(filled(kBlock, 200)) && next_block(plugin, b), "and sends its samples");
    check(b.center == 101'000'007 && b.rate == kReportedRate && b.sequence == 2,
          "at the rate and centre set, its sequence going on");

    host.advance_ns(5 * kSecond);
    check(step() != 0 && step() == 0 && fake_rtlsdr_opens(1) == 3,
          "a receiver that falls silent is closed and opened again");
    plugin.destroy();
}

}  // namespace

int main(int argc, char** argv)
{
    if (argc < 2) {
        std::fprintf(stderr, "usage: %s <path-to-rtl-sdr-plugin>\n", argv[0]);
        return 2;
    }
    std::setvbuf(stdout, nullptr, _IONBF, 0);

    PluginUnderTest plugin;
    if (!plugin.load(argv[1])) {
        std::fprintf(stderr, "FAIL: %s\n", plugin.error().c_str());
        return 1;
    }
    const SpcNodeInfo* d = plugin.descriptor();
    const bool rtl_sdr = d && std::strcmp(d->id, "rtl_sdr") == 0;
    std::printf("plugin: %s\n", d ? d->id : "<no descriptor>");

    the_receiver_chosen(plugin);
    if (rtl_sdr) a_v4(plugin);
    the_samples(plugin);
    a_receiver_that_comes_back(plugin);

    std::printf("%s: %d failure(s)\n", failures ? "FAILED" : "PASSED", failures);
    return failures ? 1 : 0;
}
