#include "fake_rtlsdr.h"

#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

struct rtlsdr_dev {
    int unused;
};

using ReadCallback = void (*)(unsigned char* buf, uint32_t len, void* ctx);

namespace {

struct Receiver {
    std::string product;
    std::string serial;
};

constexpr int kR820tGains[] = {0,   9,   14,  27,  37,  77,  87,  125, 144, 157,
                               166, 197, 207, 229, 254, 280, 297, 328, 338, 364,
                               372, 386, 402, 421, 434, 439, 445, 480, 496};
constexpr int kR820t = 5;  // RTLSDR_TUNER_R820T

std::mutex mu;
std::condition_variable changed;
std::vector<Receiver> receivers;
rtlsdr_dev device{};
int opened = -1;
uint32_t rate = 0;
uint32_t center = 0;
int direct = 0;
uint32_t buf_len = 0;
bool reading = false;
bool cancelled = false;
const unsigned char* pending = nullptr;
uint32_t pending_len = 0;

void copy(char* to, const std::string& from)
{
    std::snprintf(to, 256, "%s", from.c_str());
}

}  // namespace

FAKE_RTLSDR_API void fake_rtlsdr_set_receivers(const FakeReceiver* list, uint32_t count)
{
    std::lock_guard lock(mu);
    receivers.clear();
    for (uint32_t i = 0; i < count; ++i) receivers.push_back({list[i].product, list[i].serial});
    opened = -1;
    rate = center = buf_len = 0;
    direct = 0;
}

FAKE_RTLSDR_API int fake_rtlsdr_deliver(const unsigned char* bytes, uint32_t len)
{
    std::unique_lock lock(mu);
    if (!changed.wait_for(lock, std::chrono::seconds(5), [] { return reading && !pending; }))
        return -1;
    pending = bytes;
    pending_len = len;
    changed.notify_all();
    changed.wait_for(lock, std::chrono::seconds(5), [] { return !pending || !reading; });
    const bool taken = !pending;
    pending = nullptr;
    return taken ? 0 : -1;
}

FAKE_RTLSDR_API int fake_rtlsdr_opened()
{
    std::lock_guard lock(mu);
    return opened;
}

FAKE_RTLSDR_API int fake_rtlsdr_direct_sampling()
{
    std::lock_guard lock(mu);
    return direct;
}

FAKE_RTLSDR_API uint32_t fake_rtlsdr_buf_len()
{
    std::lock_guard lock(mu);
    return buf_len;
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
    if (index >= receivers.size() || static_cast<int>(index) == opened) return -1;
    copy(manufacturer, "RTLSDRBlog");
    copy(product, receivers[index].product);
    copy(serial, receivers[index].serial);
    return 0;
}

FAKE_RTLSDR_API int rtlsdr_open(rtlsdr_dev** dev, uint32_t index)
{
    std::lock_guard lock(mu);
    if (index >= receivers.size() || opened >= 0) return -1;
    opened = static_cast<int>(index);
    *dev = &device;
    return 0;
}

FAKE_RTLSDR_API int rtlsdr_close(rtlsdr_dev*)
{
    std::lock_guard lock(mu);
    opened = -1;
    return 0;
}

FAKE_RTLSDR_API int rtlsdr_set_center_freq(rtlsdr_dev*, uint32_t hz)
{
    std::lock_guard lock(mu);
    center = hz;
    return 0;
}

FAKE_RTLSDR_API uint32_t rtlsdr_get_center_freq(rtlsdr_dev*)
{
    std::lock_guard lock(mu);
    return center ? center + 7 : 0;
}

FAKE_RTLSDR_API int rtlsdr_set_sample_rate(rtlsdr_dev*, uint32_t hz)
{
    std::lock_guard lock(mu);
    rate = hz;
    return 0;
}

FAKE_RTLSDR_API uint32_t rtlsdr_get_sample_rate(rtlsdr_dev*)
{
    std::lock_guard lock(mu);
    return rate ? rate - 3 : 0;
}

FAKE_RTLSDR_API int rtlsdr_set_tuner_gain_mode(rtlsdr_dev*, int)
{
    return 0;
}

FAKE_RTLSDR_API int rtlsdr_set_tuner_gain(rtlsdr_dev*, int)
{
    return 0;
}

FAKE_RTLSDR_API int rtlsdr_get_tuner_gains(rtlsdr_dev*, int* gains)
{
    if (gains) std::memcpy(gains, kR820tGains, sizeof kR820tGains);
    return static_cast<int>(std::size(kR820tGains));
}

FAKE_RTLSDR_API int rtlsdr_set_agc_mode(rtlsdr_dev*, int)
{
    return 0;
}

FAKE_RTLSDR_API int rtlsdr_set_tuner_bandwidth(rtlsdr_dev*, uint32_t)
{
    return 0;
}

FAKE_RTLSDR_API int rtlsdr_set_direct_sampling(rtlsdr_dev*, int on)
{
    std::lock_guard lock(mu);
    direct = on;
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

FAKE_RTLSDR_API int rtlsdr_read_async(rtlsdr_dev*, ReadCallback cb, void* ctx, uint32_t,
                                      uint32_t len)
{
    std::unique_lock lock(mu);
    buf_len = len;
    reading = true;
    cancelled = false;
    changed.notify_all();
    for (;;) {
        changed.wait(lock, [] { return pending || cancelled; });
        if (cancelled) break;
        const unsigned char* bytes = pending;
        const uint32_t n = pending_len;
        // the callback may cancel, as librtlsdr allows from inside it
        lock.unlock();
        cb(const_cast<unsigned char*>(bytes), n, ctx);
        lock.lock();
        pending = nullptr;
        changed.notify_all();
    }
    reading = false;
    changed.notify_all();
    return 0;
}

FAKE_RTLSDR_API int rtlsdr_cancel_async(rtlsdr_dev*)
{
    std::lock_guard lock(mu);
    cancelled = true;
    changed.notify_all();
    return 0;
}
