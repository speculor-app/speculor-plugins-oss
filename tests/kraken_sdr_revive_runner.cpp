// kraken_sdr with receivers that stop delivering, from a stand-in librtlsdr
// (fake_rtlsdr.h): a silent receiver's port carries zeros while the others go
// on, and the receiver is opened again, set up as the array is, until it
// delivers. Also the gain while the noise source is on, and the supplies being
// off after the stop. Time is the host's, so half a minute is one step.

#include "fake_rtlsdr.h"

#include <speculor/sdr_params.h>
#include <testing/fake_host.h>
#include <testing/plugin_under_test.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <functional>
#include <initializer_list>
#include <memory>
#include <mutex>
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

constexpr uint32_t kChannels = 5;
constexpr int kCalGain = 87;        // 8.7 dB, the calibration gain at 100 MHz
constexpr int kOperatingGain = 297; // the R820T step for 30 dB
constexpr uint32_t kBlock = 65536;
constexpr int32_t kRate = 1'000'000;
constexpr int64_t kSecond = 1'000'000'000;
// delivered in the 5 s a receiver's rate is measured over: 38 are half of it
constexpr int kBlocksInWindow = 50;

// what the plugin logged, from any of its threads
std::mutex log_mutex;
std::vector<std::string> logged;

int times_logged(const char* text)
{
    std::lock_guard lock(log_mutex);
    return static_cast<int>(std::count_if(logged.begin(), logged.end(), [&](const auto& line) {
        return line.find(text) != std::string::npos;
    }));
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

bool set_bool(PluginUnderTest& p, const char* name, bool v)
{
    return set(p, name, [&](SpcParameterDesc& d) { d.bool_val.value = v ? 1 : 0; });
}

bool set_float(PluginUnderTest& p, const char* name, float v)
{
    return set(p, name, [&](SpcParameterDesc& d) { d.float_val.value = v; });
}

bool editable(PluginUnderTest& p, const char* name)
{
    auto desc = std::make_unique<SpcParameterDesc>();
    return p.get_parameter(name, desc.get()) == 0 && (desc->flags & SPC_PARAM_FLAG_DISABLED) == 0;
}

bool all_at(int gain)
{
    for (uint32_t k = 0; k < kChannels; ++k)
        if (fake_rtlsdr_gain(k) != gain) return false;
    return true;
}

struct Node {
    PluginUnderTest& plugin;
    FakeHost& host;
    SpcData out[kChannels]{};

    // One step, and whether it sent blocks.
    bool step()
    {
        std::fill(std::begin(out), std::end(out), SpcData{});
        plugin.process(nullptr, 0, out, kChannels);
        return out[0].table != nullptr;
    }

    // Whether port `k`'s last block holds zeros.
    bool zeros(uint32_t k) const
    {
        const auto* iq = static_cast<const int16_t*>(out[k].table->data);
        return std::all_of(iq, iq + size_t{kBlock} * 2, [](int16_t v) { return v == 0; });
    }

    // The time a receiver's rate is measured over, in which each receiver that
    // `delivers` at step `i` hands over a block. Whether the node sent blocks
    // at the last step.
    bool window(const std::function<bool(uint32_t k, int i)>& delivers)
    {
        static const std::vector<unsigned char> bytes(size_t{kBlock} * 2, 200);
        bool sent = false;
        for (int i = 0; i < kBlocksInWindow; ++i) {
            for (uint32_t k = 0; k < kChannels; ++k)
                if (delivers(k, i) &&
                    fake_rtlsdr_deliver_to(k, bytes.data(), static_cast<uint32_t>(bytes.size())) != 0)
                    check(false, "receiver " + std::to_string(k) + " takes its delivery");
            host.advance_ns(5 * kSecond / kBlocksInWindow);
            sent = step();
        }
        return sent;
    }

    // Steps without any time passing until `done`, as the receivers are opened
    // again on a thread of the plugin's own.
    bool until(const std::function<bool()>& done)
    {
        const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(20);
        while (!done()) {
            if (std::chrono::steady_clock::now() > end) return false;
            step();
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        return true;
    }
};

void the_gain_with_the_noise_source_on(PluginUnderTest& p)
{
    check(all_at(kCalGain), "every tuner at the calibration gain");
    check(set_float(p, SPC_SDR_GAIN, 20.0f) && all_at(kCalGain),
          "a manual gain set with the noise source on leaves it there");
    check(set_bool(p, SPC_SDR_AGC_ENABLED, true) && all_at(kCalGain) &&
              set_bool(p, SPC_SDR_AGC_ENABLED, false) && all_at(kCalGain),
          "and so does AGC, on and off again");
    check(set_float(p, "cal_gain_db", 20.0f) && all_at(197), "a calibration gain set holds at once");
    check(set_float(p, "cal_gain_db", -1.0f) && all_at(kCalGain), "and so does the automatic one");
    check(set_int(p, SPC_SDR_CENTER_FREQ, 200'000'000) && all_at(166) &&
              set_int(p, SPC_SDR_CENTER_FREQ, 100'000'000) && all_at(kCalGain),
          "which goes by the band tuned to");
    check(set_float(p, SPC_SDR_GAIN, 30.0f) && set_bool(p, "noise_source", false) &&
              all_at(kOperatingGain),
          "every tuner back at the operating gain with the noise source off");
}

void one_receiver_falls_silent(PluginUnderTest& p, Node& node)
{
    constexpr uint32_t quiet = 2;
    check(set_bool(p, "noise_source", true), "the noise source on again");
    node.window([](uint32_t k, int) { return k != quiet; });
    check(node.until([] { return fake_rtlsdr_opens(quiet) == 2 && fake_rtlsdr_gain(quiet) >= 0; }),
          "a receiver that delivers nothing is opened again");
    check(!fake_rtlsdr_opened_here(quiet), "off the node's own thread");
    check(fake_rtlsdr_gain(quiet) == kCalGain,
          "and comes back at the calibration gain, as the noise source is still on");

    bool sent = true;
    for (int w = 0; w < 2; ++w)
        sent &= node.window([](uint32_t k, int i) { return k != quiet || i % 2 != 0; });
    check(sent && node.zeros(quiet) && !node.zeros(0) && !node.zeros(4),
          "its port carries zeros while it delivers below half its rate");
    check(times_logged("ring overflow") == times_logged("ch2 0,"),
          "and the samples nobody reads then are not told of as lost");
    check(node.window([](uint32_t, int) { return true; }) && !node.zeros(quiet),
          "it rejoins once it has delivered at its rate");
    check(set_bool(p, "noise_source", false) && all_at(kOperatingGain),
          "every tuner back at the operating gain");
}

void all_fall_silent(PluginUnderTest& p, Node& node)
{
    check(set_bool(p, "bias_tee_ch1", true) && fake_rtlsdr_gpios(0) == 1u << 2,
          "channel 1's bias tee on, a GPIO of channel 0's receiver");

    const auto opened = [](std::initializer_list<int> times) {
        for (uint32_t k = 0; k < kChannels; ++k)
            if (fake_rtlsdr_opens(k) != times.begin()[k] || fake_rtlsdr_gain(k) < 0) return false;
        return true;
    };
    node.host.advance_ns(30 * kSecond);
    check(!node.step() && node.until([&] { return opened({2, 2, 3, 2, 2}); }),
          "with no receiver delivering, each is opened again");
    check(fake_rtlsdr_gpios(0) == 1u << 2, "and the bias tee is on again");

    fake_rtlsdr_plug(3, false);
    node.host.advance_ns(30 * kSecond);
    node.step();
    check(node.until([&] {
        return opened({3, 3, 4, 2, 3}) && times_logged("ch3 could not be opened again") == 1;
    }), "half a minute later again, and one that was pulled out is told of");
    node.host.advance_ns(30 * kSecond);
    node.step();
    check(node.until([&] { return opened({4, 4, 5, 2, 4}); }) &&
              times_logged("ch3 could not be opened again") == 1,
          "once, however long it stays out");

    fake_rtlsdr_plug(3, true);
    node.host.advance_ns(30 * kSecond);
    node.step();
    check(node.until([&] { return opened({5, 5, 6, 3, 5}); }), "it is opened once it is back");
    const bool sent = node.window([](uint32_t, int) { return true; });
    bool heard = sent;
    for (uint32_t k = 0; sent && k < kChannels; ++k) heard &= !node.zeros(k);
    check(heard, "and every port carries its receiver's samples again");
}

}  // namespace

int main(int argc, char** argv)
{
    if (argc < 2) {
        std::fprintf(stderr, "usage: %s <path-to-kraken-sdr-plugin>\n", argv[0]);
        return 2;
    }
    std::setvbuf(stdout, nullptr, _IONBF, 0);

    PluginUnderTest plugin;
    if (!plugin.load(argv[1]) || !plugin.create()) {
        std::fprintf(stderr, "FAIL: %s\n", plugin.error().c_str());
        return 1;
    }
    check(editable(plugin, SPC_SDR_CENTER_FREQ) && editable(plugin, "noise_source"),
          "its settings can be edited with no KrakenSDR plugged in");

    const FakeReceiver kraken[kChannels] = {{"RTL2838UHIDIR", "1000"},
                                            {"RTL2838UHIDIR", "1001"},
                                            {"RTL2838UHIDIR", "1002"},
                                            {"RTL2838UHIDIR", "1003"},
                                            {"RTL2838UHIDIR", "1004"}};
    fake_rtlsdr_set_receivers(kraken, kChannels);
    FakeHost host;
    host.serve_tables(plugin.descriptor());
    host.services()->log = [](SpcHost*, SpcLogLevel, const char* message) {
        std::lock_guard lock(log_mutex);
        logged.emplace_back(message);
    };
    plugin.set_host_services(host.services());
    check(set_int(plugin, SPC_SDR_CENTER_FREQ, 100'000'000) &&
              set_int(plugin, SPC_SDR_SAMPLE_RATE, kRate) &&
              set_bool(plugin, SPC_SDR_AGC_ENABLED, false) &&
              set_float(plugin, SPC_SDR_GAIN, 30.0f) && set_bool(plugin, "noise_source", true),
          "five receivers at 100 MHz, 1 MS/s, 30 dB, the noise source on");
    check(plugin.start() == 0, "starts");

    Node node{plugin, host};
    the_gain_with_the_noise_source_on(plugin);
    one_receiver_falls_silent(plugin, node);
    all_fall_silent(plugin, node);

    plugin.stop();
    check(fake_rtlsdr_gpios(0) == 0, "the bias tee and the noise source are off after the stop");
    plugin.destroy();
    std::printf("%s: %d failure(s)\n", failures ? "FAILED" : "PASSED", failures);
    return failures ? 1 : 0;
}
