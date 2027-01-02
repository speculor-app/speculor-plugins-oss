#include "rtl_sdr_device.h"
#include <spc_clock.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <thread>

#ifdef _WIN32
#include <io.h>
#include <fcntl.h>
#include <excpt.h>  // EXCEPTION_EXECUTE_HANDLER
#else
#include <unistd.h>
#include <fcntl.h>
#endif

namespace {
// temporarily suppress stderr output from third-party libraries
// (librtlsdr hardcodes fprintf(stderr) for tuner detection messages)
struct StderrSuppressor {
    int saved_fd = -1;
    StderrSuppressor() {
        std::fflush(stderr);
#ifdef _WIN32
        saved_fd = _dup(_fileno(stderr));
        int null_fd = _open("NUL", _O_WRONLY);
        if (null_fd >= 0) { _dup2(null_fd, _fileno(stderr)); _close(null_fd); }
#else
        saved_fd = dup(fileno(stderr));
        int null_fd = open("/dev/null", O_WRONLY);
        if (null_fd >= 0) { dup2(null_fd, fileno(stderr)); close(null_fd); }
#endif
    }
    ~StderrSuppressor() {
        if (saved_fd < 0) return;
        std::fflush(stderr);
#ifdef _WIN32
        _dup2(saved_fd, _fileno(stderr));
        _close(saved_fd);
#else
        dup2(saved_fd, fileno(stderr));
        close(saved_fd);
#endif
    }
};

// A call into librtlsdr that fails where it crashes: the host contains a crash
// on its own threads only, and abandons what it called then.
template <class Call>
int contained([[maybe_unused]] SpcLogContext* log, [[maybe_unused]] const char* name, Call call)
{
#ifdef _WIN32
    __try {
        return call();
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        SPC_LOG_ERROR(log, "RTL-SDR: %s crashed (0x%08lx)", name, GetExceptionCode());
        return -1;
    }
#else
    return call();
#endif
}
} // anonymous namespace

namespace spc::rtlsdr {

static constexpr uint32_t RING_CAPACITY = 2097152; // ~1 second at 2 MHz
static_assert((RING_CAPACITY & (RING_CAPACITY - 1)) == 0, "the ring's positions are masked");

RtlSdrApi RtlSdrDevice::api_{};
spc::sdr::LibHandle RtlSdrDevice::dll_handle_ = nullptr;

// ── API loading ─────────────────────────────────────────────────────

bool RtlSdrDevice::load_api(SpcLogContext* log)
{
    if (api_.loaded) return true;

#ifdef _WIN32
    dll_handle_ = spc::sdr::lib_open("rtlsdr.dll");
#else
    // .so.0 is rtl-sdr up to 0.6, .so.2 from 2.0; the plain name comes only
    // with a distro's development package
    for (const char* name : {"librtlsdr.so.0", "librtlsdr.so.2", "librtlsdr.so"}) {
        dll_handle_ = spc::sdr::lib_open(name);
        if (dll_handle_) break;
    }
#endif
    if (!dll_handle_) {
        // librtlsdr is dlopen'd, not linked, so it is invisible to the
        // packaging: on POSIX it comes from the distro, and nothing in the
        // archive hints at that. Warn on every failed load — each attempt is
        // user-initiated (scan click or pipeline start), and the device-scan
        // UI surfaces these lines, so a repeat scan must re-emit the fix.
#ifdef _WIN32
        SPC_LOG_WARN(log, "RTL-SDR: rtlsdr.dll not found. It ships in this "
                          "plugin's vendor/ folder — re-extract the bundle "
                          "if it is missing.");
#else
        SPC_LOG_WARN(log, "RTL-SDR: librtlsdr not found (tried librtlsdr.so.0, "
                          "librtlsdr.so.2 and librtlsdr.so). Install it, then restart: "
                          "Debian/Ubuntu 'sudo apt install rtl-sdr', "
                          "Fedora 'sudo dnf install rtl-sdr', "
                          "Arch 'sudo pacman -S rtl-sdr'. RTL-SDR and "
                          "KrakenSDR list no devices until then.");
#endif
        return false;
    }

    bool ok = true;
    ok &= spc::sdr::load_fn(dll_handle_, "rtlsdr_get_device_count",       api_.GetDeviceCount);
    ok &= spc::sdr::load_fn(dll_handle_, "rtlsdr_get_device_name",        api_.GetDeviceName);
    ok &= spc::sdr::load_fn(dll_handle_, "rtlsdr_get_device_usb_strings", api_.GetDeviceUsbStrings);
    ok &= spc::sdr::load_fn(dll_handle_, "rtlsdr_open",                   api_.Open);
    ok &= spc::sdr::load_fn(dll_handle_, "rtlsdr_close",                  api_.Close);
    ok &= spc::sdr::load_fn(dll_handle_, "rtlsdr_set_center_freq",        api_.SetCenterFreq);
    ok &= spc::sdr::load_fn(dll_handle_, "rtlsdr_get_center_freq",        api_.GetCenterFreq);
    ok &= spc::sdr::load_fn(dll_handle_, "rtlsdr_set_sample_rate",        api_.SetSampleRate);
    ok &= spc::sdr::load_fn(dll_handle_, "rtlsdr_get_sample_rate",        api_.GetSampleRate);
    ok &= spc::sdr::load_fn(dll_handle_, "rtlsdr_set_tuner_gain_mode",    api_.SetTunerGainMode);
    ok &= spc::sdr::load_fn(dll_handle_, "rtlsdr_set_tuner_gain",         api_.SetTunerGain);
    ok &= spc::sdr::load_fn(dll_handle_, "rtlsdr_get_tuner_gains",        api_.GetTunerGains);
    ok &= spc::sdr::load_fn(dll_handle_, "rtlsdr_set_agc_mode",           api_.SetAgcMode);
    ok &= spc::sdr::load_fn(dll_handle_, "rtlsdr_reset_buffer",           api_.ResetBuffer);
    ok &= spc::sdr::load_fn(dll_handle_, "rtlsdr_read_async",             api_.ReadAsync);
    ok &= spc::sdr::load_fn(dll_handle_, "rtlsdr_cancel_async",           api_.CancelAsync);

    // optional functions (don't fail if missing — older library versions)
    spc::sdr::load_fn(dll_handle_, "rtlsdr_set_tuner_bandwidth",  api_.SetTunerBandwidth);
    spc::sdr::load_fn(dll_handle_, "rtlsdr_set_direct_sampling",  api_.SetDirectSampling);
    spc::sdr::load_fn(dll_handle_, "rtlsdr_set_offset_tuning",    api_.SetOffsetTuning);
    spc::sdr::load_fn(dll_handle_, "rtlsdr_set_bias_tee",         api_.SetBiasTee);
    spc::sdr::load_fn(dll_handle_, "rtlsdr_set_bias_tee_gpio",    api_.SetBiasTeeGpio);
    spc::sdr::load_fn(dll_handle_, "rtlsdr_set_freq_correction",  api_.SetFreqCorrection);
    spc::sdr::load_fn(dll_handle_, "rtlsdr_set_testmode",         api_.SetTestmode);
    spc::sdr::load_fn(dll_handle_, "rtlsdr_set_tuner_if_gain",    api_.SetTunerIfGain);
    spc::sdr::load_fn(dll_handle_, "rtlsdr_get_tuner_type",       api_.GetTunerType);
    spc::sdr::load_fn(dll_handle_, "rtlsdr_set_dithering",       api_.SetDithering);

    if (!ok) {
        spc::sdr::lib_close(dll_handle_);
        dll_handle_ = nullptr;
        api_ = {};
        return false;
    }

    api_.loaded = true;
    return true;
}

// ── constructor / destructor ────────────────────────────────────────

RtlSdrDevice::RtlSdrDevice(SpcLogContext* log, SpcHost* host)
    : log_(log), host_(host), ring_(static_cast<size_t>(RING_CAPACITY) * 2)
{
}

RtlSdrDevice::~RtlSdrDevice()
{
    close();
}

// ── enumeration ─────────────────────────────────────────────────────

std::vector<RtlSdrDeviceInfo> RtlSdrDevice::enumerate()
{
    std::vector<RtlSdrDeviceInfo> result;
    if (!load_api()) return result;

    uint32_t count = api_.GetDeviceCount();
    for (uint32_t i = 0; i < count; ++i) {
        RtlSdrDeviceInfo info{};
        info.index = i;

        const char* name = api_.GetDeviceName(i);
        if (name) std::strncpy(info.name, name, sizeof(info.name) - 1);

        api_.GetDeviceUsbStrings(i, info.manufacturer, info.product, info.serial);
        result.push_back(info);
    }
    return result;
}

const RtlSdrDeviceInfo* RtlSdrDevice::find(const std::string& id, uint32_t index,
                                           const std::vector<RtlSdrDeviceInfo>& found)
{
    if (id.empty()) {
        for (const auto& f : found)
            if (f.index == index) return &f;
        return nullptr;
    }
    const auto at = id.rfind('@');
    const std::string serial = at == std::string::npos ? "" : id.substr(0, at);
    const RtlSdrDeviceInfo* only = nullptr;
    int same = 0;
    for (const auto& f : found) {
        if (id == std::string(f.serial) + "@" + std::to_string(f.index)) return &f;
        if (!serial.empty() && serial == f.serial) {
            only = &f;
            ++same;
        }
    }
    return same == 1 ? only : nullptr;
}

// ── lifecycle ───────────────────────────────────────────────────────

bool RtlSdrDevice::open(uint32_t device_index)
{
    if (dev_) close();
    if (!api_.loaded) return false;

    // Read before opening: librtlsdr opens the receiver again to read them,
    // which can fail once it is open, and a V4 would then pass for a V3.
    char product[256]{};
    char serial[256]{};
    char manufacturer[256]{};
    api_.GetDeviceUsbStrings(device_index, manufacturer, product, serial);

    int open_rc;
    {
        StderrSuppressor quiet;
        open_rc = contained(log_, "rtlsdr_open", [&] { return api_.Open(&dev_, device_index); });
    }
    if (open_rc != 0) {
        dev_ = nullptr;
        return false;
    }

    is_v4_ = (std::string_view(product).find("R828D") != std::string_view::npos)
           || (std::string_view(product).find("Blog V4") != std::string_view::npos);

    SPC_LOG_INFO(log_, "Opened RTL-SDR device %u [%s] (%s)", device_index, serial,
                 is_v4_ ? "V4/R828D" : "V3/R820T2");
    return true;
}

// Best-effort "disable bias-T before releasing the device" — folded into
// close() so every teardown path (stop, re-open, destructor) gets it. The
// librtlsdr GPIO write is a USB control transfer that has been seen to fault
// *inside* the driver during teardown under rapid open/close cycling; left
// unguarded (it used to run in the plugin's stop() before close()), that SEH
// is caught by the host and abandons stop(), so Close() never runs and the
// leaked open handle wedges the next rtlsdr_open(). Contain it here so close()
// always reaches Close(dev_).
void RtlSdrDevice::disable_bias_tee_safe()
{
    if (!dev_) return;
    contained(log_, "rtlsdr_set_bias_tee", [this] {
        if (api_.SetBiasTee) api_.SetBiasTee(dev_, 0);
        for (int gpio = 1; gpios_on_ >> gpio != 0; ++gpio)  // SetBiasTee's is 0
            if ((gpios_on_ >> gpio & 1u) != 0) api_.SetBiasTeeGpio(dev_, gpio, 0);
        return 0;
    });
    gpios_on_ = 0;
}

void RtlSdrDevice::close()
{
    if (!dev_) return;
    stop_streaming();
    if (faulted_.load(std::memory_order_acquire)) {
        // The dongle faulted mid-stream. Its librtlsdr/libusb transfer state is
        // inconsistent; issuing more USB ops on it (bias-T GPIO write,
        // rtlsdr_close) has been seen to wedge for seconds and to walk libusb's
        // corrupted transfer list. Abandon the handle rather than poke a dead
        // device — a faulted dongle needs a replug/restart to recover anyway,
        // and the leaked handle is released when the process exits.
        SPC_LOG_WARN(log_, "RTL-SDR device faulted — abandoning handle without "
                           "further USB I/O (replug or restart to recover)");
        dev_ = nullptr;
        is_v4_ = false;
        return;
    }
    disable_bias_tee_safe();  // must not skip the Close() below on a fault
    contained(log_, "rtlsdr_close", [this] { return api_.Close(dev_); });
    SPC_LOG_INFO(log_, "RTL-SDR device closed");
    dev_ = nullptr;
    is_v4_ = false;
}

// ── tuning ──────────────────────────────────────────────────────────

bool RtlSdrDevice::set_center_freq(uint32_t freq_hz)
{
    const bool ok = dev_ && api_.SetCenterFreq(dev_, freq_hz) == 0;
    tuned();
    return ok;
}

bool RtlSdrDevice::set_sample_rate(uint32_t rate_hz)
{
    const bool ok = dev_ && api_.SetSampleRate(dev_, rate_hz) == 0;
    tuned();
    return ok;
}

bool RtlSdrDevice::set_bandwidth(uint32_t bw_hz)
{
    return dev_ && api_.SetTunerBandwidth && api_.SetTunerBandwidth(dev_, bw_hz) == 0;
}

uint32_t RtlSdrDevice::get_center_freq() const
{
    return (dev_ && api_.GetCenterFreq) ? api_.GetCenterFreq(dev_) : 0;
}

uint32_t RtlSdrDevice::get_sample_rate() const
{
    return (dev_ && api_.GetSampleRate) ? api_.GetSampleRate(dev_) : 0;
}

void RtlSdrDevice::tuned()
{
    rate_hz_.store(get_sample_rate(), std::memory_order_relaxed);
    center_hz_.store(get_center_freq(), std::memory_order_relaxed);
}

// ── gain ────────────────────────────────────────────────────────────

bool RtlSdrDevice::set_agc(bool enabled)
{
    return dev_ && api_.SetAgcMode(dev_, enabled ? 1 : 0) == 0;
}

bool RtlSdrDevice::set_tuner_gain_mode(bool manual)
{
    return dev_ && api_.SetTunerGainMode(dev_, manual ? 1 : 0) == 0;
}

bool RtlSdrDevice::set_tuner_gain(int gain_tenths_db)
{
    return dev_ && api_.SetTunerGain(dev_, gain_tenths_db) == 0;
}

int RtlSdrDevice::query_tuner_gains(int* gains, int max_count)
{
    if (!dev_) return 0;
    // first call with nullptr returns the count
    int count = api_.GetTunerGains(dev_, nullptr);
    if (count <= 0) return 0;
    if (count > max_count) count = max_count;

    std::vector<int> all_gains(static_cast<size_t>(count));
    api_.GetTunerGains(dev_, all_gains.data());
    std::memcpy(gains, all_gains.data(), static_cast<size_t>(count) * sizeof(int));
    return count;
}

// ── hardware ────────────────────────────────────────────────────────

bool RtlSdrDevice::set_direct_sampling(int mode)
{
    if (!dev_ || !api_.SetDirectSampling) return false;
    bool ok;
    { StderrSuppressor quiet; ok = api_.SetDirectSampling(dev_, mode) == 0; }
    tuned();
    return ok;
}

bool RtlSdrDevice::set_offset_tuning(bool enabled)
{
    return dev_ && api_.SetOffsetTuning && api_.SetOffsetTuning(dev_, enabled ? 1 : 0) == 0;
}

bool RtlSdrDevice::set_bias_tee(bool enabled)
{
    return dev_ && api_.SetBiasTee && api_.SetBiasTee(dev_, enabled ? 1 : 0) == 0;
}

bool RtlSdrDevice::set_bias_tee_gpio(int gpio, bool enabled)
{
    if (!dev_ || !api_.SetBiasTeeGpio) return false;
    const uint32_t bit = 1u << gpio;
    gpios_on_ = enabled ? gpios_on_ | bit : gpios_on_ & ~bit;
    return api_.SetBiasTeeGpio(dev_, gpio, enabled ? 1 : 0) == 0;
}

bool RtlSdrDevice::set_freq_correction(int ppm)
{
    if (!dev_ || !api_.SetFreqCorrection) return false;
    // librtlsdr returns -2 when the requested ppm is already set — a no-op,
    // not a failure.
    const int rc = api_.SetFreqCorrection(dev_, ppm);
    return rc == 0 || rc == -2;
}

bool RtlSdrDevice::set_testmode(bool enabled)
{
    return dev_ && api_.SetTestmode && api_.SetTestmode(dev_, enabled ? 1 : 0) == 0;
}

bool RtlSdrDevice::set_tuner_if_gain(int stage, int gain_tenths_db)
{
    return dev_ && api_.SetTunerIfGain && api_.SetTunerIfGain(dev_, stage, gain_tenths_db) == 0;
}

bool RtlSdrDevice::set_dithering(bool enabled)
{
    return dev_ && api_.SetDithering && api_.SetDithering(dev_, enabled ? 1 : 0) == 0;
}

int RtlSdrDevice::get_tuner_type()
{
    if (!dev_ || !api_.GetTunerType) return 0;
    return api_.GetTunerType(dev_);
}

// ── streaming ───────────────────────────────────────────────────────

void RtlSdrDevice::async_callback(unsigned char* buf, uint32_t len, void* ctx)
{
    auto* self = static_cast<RtlSdrDevice*>(ctx);
    if (!self->streaming_.load(std::memory_order_relaxed)) {
        // The librtlsdr fork documents cancel_async as safe only from this
        // callback thread; the cross-thread cancel in stop_streaming() is the
        // common practice but rides on non-atomic flags. Repeating it here
        // guarantees the async loop actually exits.
        self->api_.CancelAsync(self->dev_);
        return;
    }
    self->deliver(buf, len / 2);
}

void RtlSdrDevice::deliver(const unsigned char* buf, uint32_t count)
{
    const int64_t arrived = spc::clock::now_utc_ns(host_);
    std::lock_guard lock(mutex_);
    while (delivered_ - taken_ + count > RING_CAPACITY && !deliveries_.empty()) {
        const uint64_t end = deliveries_.front().end;
        dropped_.fetch_add(end - taken_, std::memory_order_relaxed);
        taken_ = end;
        deliveries_.pop_front();
    }
    // unsigned 8-bit I/Q, whose middle is 127.5, to int16 levels of +-32640
    constexpr uint64_t mask = uint64_t{RING_CAPACITY} * 2 - 1;
    for (uint64_t i = 0; i < uint64_t{count} * 2; ++i)
        ring_[(delivered_ * 2 + i) & mask] = static_cast<int16_t>((buf[i] * 2 - 255) * 128);
    delivered_ += count;
    deliveries_.push_back({delivered_, arrived, rate_hz_.load(std::memory_order_relaxed),
                           center_hz_.load(std::memory_order_relaxed)});
}

void RtlSdrDevice::read_thread_fn()
{
    // rtlsdr_read_async blocks until rtlsdr_cancel_async is called; buf_num 0
    // takes librtlsdr's count of buffers
    int ret = api_.ReadAsync(dev_, async_callback, this, 0, buf_len_);
    if (ret != 0 && streaming_.load(std::memory_order_relaxed)) {
        // Error while we still wanted to stream = a real device fault (unplug /
        // I/O error): close() abandons the handle rather than poke a dead
        // dongle. A non-zero return AFTER we flipped streaming_ (our own stop,
        // via the callback-thread cancel) is just librtlsdr's cancel-time
        // NOT_FOUND — the transfers were reaped, the device is fine, and close()
        // releases it normally so it can reopen next start.
        faulted_.store(true, std::memory_order_release);
        SPC_LOG_ERROR(log_, "RTL-SDR async read exited with error %d", ret);
    }
    streaming_.store(false, std::memory_order_release);
    read_exited_.store(true, std::memory_order_release);
}

void RtlSdrDevice::request_stop_streaming()
{
    // Abort-phase interrupt: flip streaming_ so the read thread's own
    // async_callback cancels from inside libusb_handle_events — librtlsdr's
    // documented-safe cancel. A cross-thread rtlsdr_cancel_async races
    // librtlsdr's non-atomic async_status and has been seen to make
    // handle_events return LIBUSB_ERROR_NOT_FOUND, tripping a librtlsdr
    // use-after-free. stop_streaming() joins and has a bounded fallback.
    streaming_.store(false, std::memory_order_release);
}

bool RtlSdrDevice::start_streaming()
{
    if (!dev_ || streaming_) return false;
    {
        std::lock_guard lock(mutex_);
        taken_ = delivered_ = 0;
        deliveries_.clear();
    }
    dropped_.store(0, std::memory_order_relaxed);
    // about 32 ms a delivery, in librtlsdr's units of 16 KiB; its default is
    // 64 ms at 2 MS/s
    const auto bytes = static_cast<uint32_t>(get_sample_rate() * 0.064);
    buf_len_ = std::clamp((bytes + 8192u) / 16384u, 1u, 16u) * 16384u;

    if (api_.ResetBuffer(dev_) != 0) {
        SPC_LOG_ERROR(log_, "Failed to reset RTL-SDR buffer");
        return false;
    }

    faulted_.store(false, std::memory_order_release);
    read_exited_.store(false, std::memory_order_release);
    streaming_.store(true, std::memory_order_release);
    read_thread_ = std::thread(&RtlSdrDevice::read_thread_fn, this);

    SPC_LOG_INFO(log_, "RTL-SDR streaming started");
    return true;
}

void RtlSdrDevice::stop_streaming()
{
    if (!read_thread_.joinable()) return;
    // Prefer librtlsdr's documented-safe cancel: flip streaming_ so the read
    // thread's own async_callback cancels from inside libusb_handle_events.
    // Give it a bounded window to exit; only if it doesn't (a stalled device
    // with no completing transfer left to run the callback) fall back to the
    // cross-thread rtlsdr_cancel_async, which can race librtlsdr's non-atomic
    // async_status and make handle_events return NOT_FOUND — tripping a
    // librtlsdr use-after-free (see request_stop_streaming).
    streaming_.store(false, std::memory_order_release);
    // a deadline, since a 2 ms sleep lasts a timer tick, 15.6 ms on Windows
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
    while (!read_exited_.load(std::memory_order_acquire) &&
           std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    if (!read_exited_.load(std::memory_order_acquire) && dev_ && api_.CancelAsync)
        api_.CancelAsync(dev_);
    // always join — destroying a joinable std::thread calls std::terminate()
    read_thread_.join();
    SPC_LOG_INFO(log_, "RTL-SDR streaming stopped");
}

uint32_t RtlSdrDevice::read_iq(int16_t* buffer, uint32_t max_samples, Taken* taken)
{
    std::lock_guard lock(mutex_);
    uint64_t count = std::min<uint64_t>(max_samples, delivered_ - taken_);
    if (count == 0) return 0;
    if (taken) {
        // a delivery arrives as its last sample is taken
        const Delivery& d = deliveries_.front();
        const uint64_t left = d.end - taken_;
        count = std::min(count, left);
        taken->first_utc_ns = d.arrived_utc_ns;
        if (d.rate_hz)
            taken->first_utc_ns -= static_cast<int64_t>(static_cast<double>(left) * 1e9 / d.rate_hz);
        taken->rate_hz = d.rate_hz;
        taken->center_hz = d.center_hz;
    }
    constexpr uint64_t mask = uint64_t{RING_CAPACITY} * 2 - 1;
    for (uint64_t i = 0; i < count * 2; ++i)
        buffer[i] = ring_[(taken_ * 2 + i) & mask];
    taken_ += count;
    while (!deliveries_.empty() && deliveries_.front().end <= taken_)
        deliveries_.pop_front();
    return static_cast<uint32_t>(count);
}

uint32_t RtlSdrDevice::available() const
{
    std::lock_guard lock(mutex_);
    return static_cast<uint32_t>(delivered_ - taken_);
}

} // namespace spc::rtlsdr
