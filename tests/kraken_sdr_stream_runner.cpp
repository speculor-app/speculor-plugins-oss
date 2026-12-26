// kraken_sdr streaming from a stand-in librtlsdr (fake_rtlsdr.h) that lists the
// five receivers of a KrakenSDR: what its blocks say of their samples, and that
// each port carries the receiver with its serial when the receivers were plugged
// in again, in another order, after the plugin loaded.

#include "fake_rtlsdr.h"

#include <speculor/sdr_params.h>
#include <testing/fake_host.h>
#include <testing/plugin_under_test.h>

#include <cmath>
#include <cstdio>
#include <cstdlib>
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

constexpr int kChannels = 5;
constexpr uint32_t kRate = 2400000;
constexpr uint32_t kReportedRate = kRate - 3;
constexpr int64_t kUtc = 1'700'000'000'000'000'000;
constexpr uint32_t kBlock = 65536;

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

bool set_bool(PluginUnderTest& p, const char* name, bool v)
{
    return set(p, name, [&](SpcParameterDesc& d) { d.bool_val.value = v ? 1 : 0; });
}

struct Block {
    uint32_t records = 0;
    uint64_t sequence = 0;
    int64_t timestamp_ns = 0;
    double rate = 0, center = 0, bandwidth = 0, gain = 0;
    bool agc = false;
    int16_t first = 0;
};

// The receivers as plugged in after the plugin loaded: another dongle first, then
// the KrakenSDR's in reverse, so channel k (serial 1000 + k) is at index 5 - k.
constexpr uint32_t index_of(int k)
{
    return static_cast<uint32_t>(kChannels - k);
}

// what channel k's receiver delivers, and the level its port carries for it
constexpr unsigned char byte_of(int k)
{
    return static_cast<unsigned char>(100 + 20 * k);
}

constexpr int16_t level_of(int k)
{
    return static_cast<int16_t>((byte_of(k) * 2 - 255) * 128);
}

// The block the node sends next on each port; false when it sends none.
bool next_blocks(PluginUnderTest& p, Block (&b)[kChannels])
{
    SpcData out[kChannels]{};
    if (p.process(nullptr, 0, out, kChannels) != 0) return false;
    for (int k = 0; k < kChannels; ++k) {
        if (!out[k].table) return false;
        const SpcTable& t = *out[k].table;
        b[k] = {t.record_count, t.sequence, t.timestamp_ns, t.sample_rate_hz, t.center_freq_hz,
                t.bandwidth_hz, t.gain_db, t.agc_enabled != 0,
                t.record_count ? static_cast<const int16_t*>(t.data)[0] : int16_t{0}};
    }
    return true;
}

// `samples` to each of the five receivers, at the level of its channel
bool deliver_all(uint32_t samples)
{
    bool ok = true;
    for (int k = 0; k < kChannels; ++k) {
        const std::vector<unsigned char> bytes(size_t{samples} * 2, byte_of(k));
        ok &= fake_rtlsdr_deliver_to(index_of(k), bytes.data(),
                                     static_cast<uint32_t>(bytes.size())) == 0;
    }
    return ok;
}

bool each_port_its_receiver(const Block (&b)[kChannels])
{
    for (int k = 0; k < kChannels; ++k)
        if (b[k].first != level_of(k)) return false;
    return true;
}

bool alike(const Block (&b)[kChannels])
{
    for (int k = 1; k < kChannels; ++k)
        if (b[k].records != b[0].records || b[k].sequence != b[0].sequence ||
            b[k].timestamp_ns != b[0].timestamp_ns || b[k].center != b[0].center ||
            b[k].gain != b[0].gain)
            return false;
    return true;
}

}  // namespace

int main(int argc, char** argv)
{
    if (argc < 2) {
        std::fprintf(stderr, "usage: %s <path-to-kraken-sdr-plugin>\n", argv[0]);
        return 2;
    }
    std::setvbuf(stdout, nullptr, _IONBF, 0);

    const FakeReceiver kraken[kChannels] = {{"RTL2838UHIDIR", "1000"},
                                            {"RTL2838UHIDIR", "1001"},
                                            {"RTL2838UHIDIR", "1002"},
                                            {"RTL2838UHIDIR", "1003"},
                                            {"RTL2838UHIDIR", "1004"}};
    fake_rtlsdr_set_receivers(kraken, kChannels);

    PluginUnderTest plugin;
    if (!plugin.load(argv[1]) || !plugin.create()) {
        std::fprintf(stderr, "FAIL: %s\n", plugin.error().c_str());
        return 1;
    }
    const FakeReceiver replugged[kChannels + 1] = {{"RTL2838UHIDIR", "00000001"},
                                                   {"RTL2838UHIDIR", "1004"},
                                                   {"RTL2838UHIDIR", "1003"},
                                                   {"RTL2838UHIDIR", "1002"},
                                                   {"RTL2838UHIDIR", "1001"},
                                                   {"RTL2838UHIDIR", "1000"}};
    fake_rtlsdr_set_receivers(replugged, kChannels + 1);
    FakeHost host;
    host.serve_tables(plugin.descriptor());
    plugin.set_host_services(host.services());
    check(set_int(plugin, SPC_SDR_CENTER_FREQ, 100'000'000) &&
              set_int(plugin, SPC_SDR_SAMPLE_RATE, kRate) &&
              set_bool(plugin, SPC_SDR_AGC_ENABLED, false) &&
              set(plugin, SPC_SDR_GAIN, [](SpcParameterDesc& d) { d.float_val.value = 30.0f; }),
          "five receivers at 100 MHz, 2.4 MS/s, 30 dB");
    check(plugin.start() == 0, "starts");

    host.set_time_ns(1'000'000'000, kUtc);
    check(deliver_all(kBlock / 2), "half a block reaches each receiver");
    host.set_time_ns(1'020'000'000, kUtc + 20'000'000);
    check(deliver_all(kBlock / 2), "and the other half 20 ms later");
    Block b[kChannels];
    check(next_blocks(plugin, b), "the node sends a block on each port");
    const int64_t first =
        kUtc - static_cast<int64_t>(static_cast<double>(kBlock / 2) * 1e9 / kReportedRate);
    check(alike(b) && b[0].records == kBlock, "five blocks alike, of 65536 samples");
    check(each_port_its_receiver(b), "each port carrying the receiver with its serial");
    check(b[0].sequence == 1, "the first numbered 1");
    check(std::llabs(b[0].timestamp_ns - first) <= 1000,
          "stamped when its first sample was taken, in the first delivery");
    check(b[0].rate == kReportedRate && b[0].center == 100'000'007.0,
          "stating the rate and centre the receivers report");
    check(std::abs(b[0].gain - 29.7) < 1e-9 && !b[0].agc,
          "and the gain step the tuners took, 29.7 dB for 30");
    check(b[0].bandwidth == kReportedRate, "and the rate as its bandwidth, with no IF filter set");

    check(set_int(plugin, SPC_SDR_BANDWIDTH, 1'000'000) && set_bool(plugin, "noise_source", true),
          "an IF filter of 1 MHz and the noise source on, while running");
    check(deliver_all(kBlock) && next_blocks(plugin, b) && alike(b) && b[0].sequence == 2,
          "the node sends the second block");
    check(b[0].bandwidth == 1e6, "it states the IF filter where it is narrower than the rate");
    check(std::abs(b[0].gain - 8.7) < 1e-9 && !b[0].agc,
          "and the calibration gain while the noise source is on, 8.7 dB at 100 MHz");

    check(set_bool(plugin, "noise_source", false) && set_bool(plugin, SPC_SDR_AGC_ENABLED, true),
          "the noise source off and AGC on");
    check(deliver_all(kBlock) && next_blocks(plugin, b) && b[0].sequence == 3,
          "the node sends the third block");
    check(b[0].gain == SPC_UNSET_GAIN && b[0].agc, "it states no gain under AGC");

    plugin.destroy();
    std::printf("%s: %d failure(s)\n", failures ? "FAILED" : "PASSED", failures);
    return failures ? 1 : 0;
}
