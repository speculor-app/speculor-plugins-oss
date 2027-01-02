#include "fake_rtlsdr.h"

#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

struct rtlsdr_dev {
    uint32_t index;
};

using ReadCallback = void (*)(unsigned char* buf, uint32_t len, void* ctx);

namespace {

struct Receiver {
    std::string product;
    std::string serial;
    bool open = false;
    uint32_t rate = 0;
    uint32_t center = 0;
    int direct = 0;
    uint32_t buf_len = 0;
    int gain = 0;
    bool manual = false;
    bool agc = false;
    uint32_t gpios = 0;
    bool out = false;
    int opens = 0;
    std::thread::id opened_by;
    bool reading = false;
    bool cancelled = false;
    const unsigned char* pending = nullptr;
    uint32_t pending_len = 0;
};

constexpr int kR820tGains[] = {0,   9,   14,  27,  37,  77,  87,  125, 144, 157,
                               166, 197, 207, 229, 254, 280, 297, 328, 338, 364,
                               372, 386, 402, 421, 434, 439, 445, 480, 496};
constexpr int kR820t = 5;  // RTLSDR_TUNER_R820T
constexpr uint32_t kMaxReceivers = 8;

std::mutex mu;
std::condition_variable changed;
std::vector<Receiver> receivers;
rtlsdr_dev handles[kMaxReceivers];
int last_opened = -1;

void copy(char* to, const std::string& from)
{
    std::snprintf(to, 256, "%s", from.c_str());
}

Receiver& of(const rtlsdr_dev* dev)
{
    return receivers[dev->index];
}

int first_open()
{
    for (size_t i = 0; i < receivers.size(); ++i)
        if (receivers[i].open) return static_cast<int>(i);
    return -1;
}

}  // namespace

FAKE_RTLSDR_API void fake_rtlsdr_set_receivers(const FakeReceiver* list, uint32_t count)
{
    std::lock_guard lock(mu);
    receivers.clear();
    for (uint32_t i = 0; i < count && i < kMaxReceivers; ++i) {
        receivers.push_back({list[i].product, list[i].serial});
        handles[i].index = i;
    }
    last_opened = -1;
}

FAKE_RTLSDR_API int fake_rtlsdr_deliver_to(uint32_t index, const unsigned char* bytes, uint32_t len)
{
    std::unique_lock lock(mu);
    if (index >= receivers.size()) return -1;
    Receiver& r = receivers[index];
    if (!changed.wait_for(lock, std::chrono::seconds(5), [&] { return r.reading && !r.pending; }))
        return -1;
    r.pending = bytes;
    r.pending_len = len;
    changed.notify_all();
    changed.wait_for(lock, std::chrono::seconds(5), [&] { return !r.pending || !r.reading; });
    const bool taken = !r.pending;
    r.pending = nullptr;
    return taken ? 0 : -1;
}

FAKE_RTLSDR_API int fake_rtlsdr_deliver(const unsigned char* bytes, uint32_t len)
{
    const int index = fake_rtlsdr_opened();
    return index < 0 ? -1 : fake_rtlsdr_deliver_to(static_cast<uint32_t>(index), bytes, len);
}

FAKE_RTLSDR_API int fake_rtlsdr_opened()
{
    std::lock_guard lock(mu);
    return first_open();
}

FAKE_RTLSDR_API int fake_rtlsdr_direct_sampling()
{
    std::lock_guard lock(mu);
    return last_opened < 0 ? 0 : receivers[last_opened].direct;
}

FAKE_RTLSDR_API uint32_t fake_rtlsdr_buf_len()
{
    std::lock_guard lock(mu);
    return last_opened < 0 ? 0 : receivers[last_opened].buf_len;
}

FAKE_RTLSDR_API int fake_rtlsdr_gain(uint32_t index)
{
    std::lock_guard lock(mu);
    if (index >= receivers.size()) return -1;
    const Receiver& r = receivers[index];
    return r.manual && !r.agc ? r.gain : -1;
}

FAKE_RTLSDR_API int fake_rtlsdr_opens(uint32_t index)
{
    std::lock_guard lock(mu);
    return index < receivers.size() ? receivers[index].opens : 0;
}

FAKE_RTLSDR_API bool fake_rtlsdr_opened_here(uint32_t index)
{
    std::lock_guard lock(mu);
    return index < receivers.size() && receivers[index].opened_by == std::this_thread::get_id();
}

FAKE_RTLSDR_API uint32_t fake_rtlsdr_gpios(uint32_t index)
{
    std::lock_guard lock(mu);
    return index < receivers.size() ? receivers[index].gpios : 0;
}

FAKE_RTLSDR_API void fake_rtlsdr_plug(uint32_t index, bool in)
{
    std::lock_guard lock(mu);
    Receiver& r = receivers[index];
    r.out = !in;
    if (in) r.open = false;  // whoever had it open keeps what is left of the old one
    changed.notify_all();
}

FAKE_RTLSDR_API uint32_t rtlsdr_get_device_count()
{
    std::lock_guard lock(mu);
    return static_cast<uint32_t>(receivers.size());
}

FAKE_RTLSDR_API const char* rtlsdr_get_device_name(uint32_t)
{
    return "Generic RTL2832U OEM";
}

FAKE_RTLSDR_API int rtlsdr_get_device_usb_strings(uint32_t index, char* manufacturer,
                                                  char* product, char* serial)
{
    std::lock_guard lock(mu);
    if (index >= receivers.size() || receivers[index].open || receivers[index].out) return -1;
    copy(manufacturer, "RTLSDRBlog");
    copy(product, receivers[index].product);
    copy(serial, receivers[index].serial);
    return 0;
}

FAKE_RTLSDR_API int rtlsdr_open(rtlsdr_dev** dev, uint32_t index)
{
    std::lock_guard lock(mu);
    if (index >= receivers.size() || receivers[index].open || receivers[index].out) return -1;
    Receiver& r = receivers[index];
    r.open = true;
    r.gain = 0;
    r.manual = false;
    r.agc = false;
    ++r.opens;
    r.opened_by = std::this_thread::get_id();
    last_opened = static_cast<int>(index);
    *dev = &handles[index];
    return 0;
}

FAKE_RTLSDR_API int rtlsdr_close(rtlsdr_dev* dev)
{
    std::lock_guard lock(mu);
    of(dev).open = false;
    return 0;
}

FAKE_RTLSDR_API int rtlsdr_set_center_freq(rtlsdr_dev* dev, uint32_t hz)
{
    std::lock_guard lock(mu);
    of(dev).center = hz;
    return 0;
}

FAKE_RTLSDR_API uint32_t rtlsdr_get_center_freq(rtlsdr_dev* dev)
{
    std::lock_guard lock(mu);
    const uint32_t center = of(dev).center;
    return center ? center + 7 : 0;
}

FAKE_RTLSDR_API int rtlsdr_set_sample_rate(rtlsdr_dev* dev, uint32_t hz)
{
    std::lock_guard lock(mu);
    of(dev).rate = hz;
    return 0;
}

FAKE_RTLSDR_API uint32_t rtlsdr_get_sample_rate(rtlsdr_dev* dev)
{
    std::lock_guard lock(mu);
    const uint32_t rate = of(dev).rate;
    return rate ? rate - 3 : 0;
}

FAKE_RTLSDR_API int rtlsdr_set_tuner_gain_mode(rtlsdr_dev* dev, int manual)
{
    std::lock_guard lock(mu);
    of(dev).manual = manual != 0;
    return 0;
}

FAKE_RTLSDR_API int rtlsdr_set_tuner_gain(rtlsdr_dev* dev, int gain)
{
    std::lock_guard lock(mu);
    of(dev).gain = gain;
    return 0;
}

FAKE_RTLSDR_API int rtlsdr_get_tuner_gains(rtlsdr_dev*, int* gains)
{
    if (gains) std::memcpy(gains, kR820tGains, sizeof kR820tGains);
    return static_cast<int>(std::size(kR820tGains));
}

FAKE_RTLSDR_API int rtlsdr_set_agc_mode(rtlsdr_dev* dev, int on)
{
    std::lock_guard lock(mu);
    of(dev).agc = on != 0;
    return 0;
}

FAKE_RTLSDR_API int rtlsdr_set_bias_tee_gpio(rtlsdr_dev* dev, int gpio, int on)
{
    std::lock_guard lock(mu);
    const uint32_t bit = 1u << gpio;
    of(dev).gpios = on ? of(dev).gpios | bit : of(dev).gpios & ~bit;
    return 0;
}

FAKE_RTLSDR_API int rtlsdr_set_bias_tee(rtlsdr_dev* dev, int on)
{
    return rtlsdr_set_bias_tee_gpio(dev, 0, on);
}

FAKE_RTLSDR_API int rtlsdr_set_tuner_bandwidth(rtlsdr_dev*, uint32_t)
{
    return 0;
}

FAKE_RTLSDR_API int rtlsdr_set_direct_sampling(rtlsdr_dev* dev, int on)
{
    std::lock_guard lock(mu);
    of(dev).direct = on;
    return 0;
}

FAKE_RTLSDR_API int rtlsdr_get_tuner_type(rtlsdr_dev*)
{
    return kR820t;
}

FAKE_RTLSDR_API int rtlsdr_reset_buffer(rtlsdr_dev*)
{
    return 0;
}

FAKE_RTLSDR_API int rtlsdr_read_async(rtlsdr_dev* dev, ReadCallback cb, void* ctx, uint32_t,
                                      uint32_t len)
{
    std::unique_lock lock(mu);
    Receiver& r = of(dev);
    r.buf_len = len;
    r.reading = true;
    r.cancelled = false;
    changed.notify_all();
    for (;;) {
        changed.wait(lock, [&] { return r.pending || r.cancelled || r.out; });
        if (r.cancelled || r.out) break;
        const unsigned char* bytes = r.pending;
        const uint32_t n = r.pending_len;
        // the callback may cancel, as librtlsdr allows from inside it
        lock.unlock();
        cb(const_cast<unsigned char*>(bytes), n, ctx);
        lock.lock();
        r.pending = nullptr;
        changed.notify_all();
    }
    r.reading = false;
    changed.notify_all();
    return r.cancelled ? 0 : -1;
}

FAKE_RTLSDR_API int rtlsdr_cancel_async(rtlsdr_dev* dev)
{
    std::lock_guard lock(mu);
    of(dev).cancelled = true;
    changed.notify_all();
    return 0;
}
