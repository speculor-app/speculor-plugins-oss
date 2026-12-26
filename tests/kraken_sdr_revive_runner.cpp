// kraken_sdr reviving a channel that stops delivering, from a stand-in librtlsdr
// (fake_rtlsdr.h): one receiver goes quiet while the noise source is on, the
// plugin restarts its stream, then after 30 s reopens it, while the other four
// stay open. The reopened receiver must come back at the gain the array is at.
// Takes about 40 s, the watchdog's own timing.

#include "fake_rtlsdr.h"

#include <speculor/sdr_params.h>
#include <testing/fake_host.h>
#include <testing/plugin_under_test.h>

#include <chrono>
#include <cstdio>
#include <memory>
#include <string>
#include <thread>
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
constexpr uint32_t kQuiet = 2;
constexpr int kCalGain = 87;        // 8.7 dB, the calibration gain at 100 MHz
constexpr int kOperatingGain = 297; // the R820T step for 30 dB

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

bool all_at(int gain)
{
    for (uint32_t k = 0; k < kChannels; ++k)
        if (fake_rtlsdr_gain(k) != gain) return false;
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
    FakeHost host;
    host.serve_tables(plugin.descriptor());
    plugin.set_host_services(host.services());
    check(set_int(plugin, SPC_SDR_CENTER_FREQ, 100'000'000) &&
              set_int(plugin, SPC_SDR_SAMPLE_RATE, 1'000'000) &&
              set_bool(plugin, SPC_SDR_AGC_ENABLED, false) &&
              set(plugin, SPC_SDR_GAIN, [](SpcParameterDesc& d) { d.float_val.value = 30.0f; }) &&
              set_bool(plugin, "noise_source", true),
          "five receivers at 100 MHz, 1 MS/s, 30 dB, the noise source on");
    check(plugin.start() == 0, "starts");
    check(all_at(kCalGain), "every tuner at the calibration gain");

    const std::vector<unsigned char> bytes(65536 * 2, 128);
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(70);
    bool delivered = true;
    while (fake_rtlsdr_opens(kQuiet) < 2 && std::chrono::steady_clock::now() < until) {
        for (uint32_t k = 0; k < kChannels; ++k)
            if (k != kQuiet)
                delivered &= fake_rtlsdr_deliver_to(k, bytes.data(),
                                                    static_cast<uint32_t>(bytes.size())) == 0;
        SpcData out[kChannels]{};
        plugin.process(nullptr, 0, out, kChannels);
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    check(delivered, "the other four receivers take every delivery");
    check(fake_rtlsdr_opens(kQuiet) == 2, "the quiet receiver is reopened, the others open");
    check(fake_rtlsdr_gain(kQuiet) == kCalGain,
          "and comes back at the calibration gain, as the noise source is still on");

    check(set_bool(plugin, "noise_source", false), "the noise source off");
    check(all_at(kOperatingGain), "every tuner back at the operating gain");

    plugin.stop();
    plugin.destroy();
    std::printf("%s: %d failure(s)\n", failures ? "FAILED" : "PASSED", failures);
    return failures ? 1 : 0;
}
