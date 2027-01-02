#include "rtl_sdr_device.h"
#include <speculor/sdr_source_helpers.h>
#include <speculor/sdr_params.h>
#include <spc_clock.h>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

// ── device registry ─────────────────────────────────────────────────

static struct RtlSdrRegistry {
    spc::sdr::DeviceEntry devices[spc::sdr::MAX_DEVICES];
    char ids[spc::sdr::MAX_DEVICES][SPC_PARAM_ENUM_ID_MAX]; // persistence keys
    uint32_t device_indices[spc::sdr::MAX_DEVICES]; // map enum index to hw index
    int count = 0;

    // set when two dongles report the same serial, which leaves the
    // enumeration index as the only thing telling them apart
    bool ambiguous_serials = false;

    bool initialized = false;

    void scan(SpcLogContext* log = nullptr)
    {
        count = 0;
        ambiguous_serials = false;

        // first entry = "None"
        devices[count].index = -1;
        std::strncpy(devices[count].label, "None", SPC_PARAM_ENUM_LABEL_MAX);
        ids[count][0] = '\0';
        device_indices[count] = UINT32_MAX;
        count++;

        if (!spc::rtlsdr::RtlSdrDevice::load_api(log)) {
            initialized = true;
            return;
        }

        auto hw = spc::rtlsdr::RtlSdrDevice::enumerate();
        for (const auto& dev : hw) {
            if (count >= spc::sdr::MAX_DEVICES) break;

            // Generic dongles all ship with the factory-default serial
            // 00000001, so two of them label identically — unreadable in the
            // combo box, and worse, indistinguishable to the project loader,
            // which resolves a saved option by label and would point both
            // nodes at one radio. Fall back to the enumeration index, the same
            // -d the rtl_test / rtl_eeprom tools take.
            const bool clash = std::count_if(hw.begin(), hw.end(), [&](const auto& o) {
                return std::strcmp(o.serial, dev.serial) == 0 &&
                       std::strcmp(o.name, dev.name) == 0;
            }) > 1;
            if (clash) ambiguous_serials = true;

            devices[count].index = static_cast<int>(dev.index);
            if (clash)
                std::snprintf(devices[count].label, SPC_PARAM_ENUM_LABEL_MAX,
                              "#%u %s", dev.index, dev.name);
            else
                std::snprintf(devices[count].label, SPC_PARAM_ENUM_LABEL_MAX,
                              "%s [%s]", dev.name, dev.serial);

            // Persistence key, preferred over the label by the project loader.
            // The serial alone will not do for the reason above; pairing it
            // with the index makes it unique for as long as the dongles stay
            // in the ports they were scanned in.
            std::snprintf(ids[count], SPC_PARAM_ENUM_ID_MAX, "%s@%u",
                          dev.serial, dev.index);

            device_indices[count] = dev.index;
            count++;
        }

        initialized = true;
    }
} g_registry;

// ── state ───────────────────────────────────────────────────────────

struct RtlSdrState {
    spc::HostServices host;

    // device; null while one that fell silent is looked for again
    std::unique_ptr<spc::rtlsdr::RtlSdrDevice> device;
    std::mutex device_mutex;  // the interrupt reads `device` while a step replaces it
    int64_t heard_ns = 0;     // when its last samples were read
    std::string refused;      // why it did not open again, as last told

    // parameters — Device group
    int32_t device_idx = 0;
    std::string device_id;  // the choice's id: the receiver's serial and its index when listed

    // parameters — Tuning group
    int32_t center_freq = 100000000; // 100 MHz
    int32_t sample_rate = 2048000; // Hz
    int32_t bandwidth = 0; // 0 = auto

    // parameters — Gain group
    int32_t agc_enabled = 1;
    float   gain_db = 30.0f; // manual tuner gain in dB, snapped to a hardware step

    // parameters — Hardware group
    int32_t direct_sampling = 0; // 0=off, 1=I-ADC, 2=Q-ADC
    // Direct-sampling mode currently programmed into the hardware. librtlsdr
    // RE-INITIALISES THE WHOLE TUNER on every set_direct_sampling call — even
    // a no-op "off" — silently resetting the bandwidth filter and the gain
    // registers. So the mode is only ever written on an actual transition,
    // and bandwidth + gain are re-applied afterwards.
    int32_t applied_ds = -1;     // -1 = nothing programmed yet
    int32_t offset_tuning = 0;
    int32_t bias_tee = 0;
    int32_t freq_correction = 0; // PPM
    int32_t test_mode = 0;
    int32_t dithering = 1;       // frequency dithering (improves R828D phase noise)
    int32_t if_gain_stage = 0;   // enum: stage 1-6
    int32_t if_gain = 0;         // tenths of dB

    // tuner gain steps, queried from this instance's device at open. Per
    // instance and not shared: two nodes driving two dongles can be on
    // different tuners (an R820T2 and an R828D snap to different steps).
    int gains[64];
    int gain_count = 0;
    int gain_step = 0;  // the manual gain the tuner last took, tenths of a dB

    // output
    std::vector<int16_t> batch_buffer;
    uint64_t sample_count = 0;
    uint64_t sequence = 0;   // the last block's
    uint64_t lost_told = 0;  // samples lost to a pipeline that fell behind, as last told
    int64_t told_ns = 0;
    bool told = false;
    bool streaming = false;
};

SPC_PLUGIN_CAST(RtlSdrState)
SPC_PLUGIN_HOST_SERVICES(RtlSdrState, host)

// ── descriptor & device scan ────────────────────────────────────────

static spc::DescriptorStorage g_desc;
static bool g_desc_initialized = false;

// Snap a requested dB gain to the nearest hardware-supported step and apply it.
// The tuner only supports a discrete set of gains (queried into s->gains at
// open); we keep the user-facing value a device-independent dB float so it
// persists cleanly, and snap here when applying.
static void apply_manual_gain(RtlSdrState* s, float gain_db)
{
    int target = static_cast<int>(gain_db * 10.0f + (gain_db >= 0.0f ? 0.5f : -0.5f)); // tenths dB
    if (s->gain_count > 0) {
        int best = s->gains[0];
        int best_d = target - best; if (best_d < 0) best_d = -best_d;
        for (int i = 1; i < s->gain_count; ++i) {
            int d = target - s->gains[i]; if (d < 0) d = -d;
            if (d < best_d) { best_d = d; best = s->gains[i]; }
        }
        target = best;
    }
    if (s->device->set_tuner_gain(target)) s->gain_step = target;
}

// Apply the AGC/manual gain configuration. When enabling AGC, the tuner's
// LNA/mixer gain-code registers are SEEDED with the manual gain first: the
// driver's auto branch never writes those code bits, and a cold start leaves
// them at the init array's minimum — measured on an RTL-SDR Blog V4, "AGC on
// from cold" then sits at minimum RF gain with the digital AGC amplifying the
// quantisation floor into a wall of noise, and stays there until a manual
// gain is set once. Seeding makes AGC-on deterministic: identical from a cold
// start and from a live toggle.
static void apply_gain_config(RtlSdrState* s)
{
    auto* dev = s->device.get();
    if (!dev) return;
    if (s->agc_enabled) {
        dev->set_tuner_gain_mode(true);
        apply_manual_gain(s, s->gain_db);
        dev->set_tuner_gain_mode(false);   // auto, keeping the seeded codes
        dev->set_agc(true);
    } else {
        dev->set_agc(false);
        dev->set_tuner_gain_mode(true);
        apply_manual_gain(s, s->gain_db);
    }
}

// Program the direct-sampling mode only when it actually changes, and repair
// what the driver's tuner re-init destroys (bandwidth filter, gain state).
static void apply_direct_sampling(RtlSdrState* s, int want)
{
    if (want == s->applied_ds || !s->device) return;
    s->device->set_direct_sampling(want);
    s->applied_ds = want;
    s->device->set_bandwidth(static_cast<uint32_t>(s->bandwidth));
    apply_gain_config(s);
}

static void scan_devices(SpcHost* svc)
{
    SpcLogContext log{};
    if (svc && svc->log) log = spc::log_context(svc);

    SPC_LOG_INFO(&log, "RTL-SDR: scanning for devices...");
    g_registry.scan(&log);

    if (!spc::rtlsdr::RtlSdrDevice::is_api_loaded()) {
        SPC_LOG_WARN(&log, "RTL-SDR: rtlsdr library not found");
    } else if (g_registry.count <= 1) {
#ifdef _WIN32
        SPC_LOG_WARN(&log, "RTL-SDR: no devices found — check the dongle is "
                           "plugged in and visible in Device Manager.");
#else
        SPC_LOG_WARN(&log, "RTL-SDR: no devices found — check the dongle is "
                           "plugged in ('lsusb' should list it, typically "
                           "ID 0bda:2838).");
#endif
    } else {
        SPC_LOG_INFO(&log, "RTL-SDR: found %d device(s)", g_registry.count - 1);
        for (int i = 1; i < g_registry.count; ++i)
            SPC_LOG_INFO(&log, "RTL-SDR:   [%d] %s", i, g_registry.devices[i].label);

        if (g_registry.ambiguous_serials)
            SPC_LOG_WARN(&log, "RTL-SDR: two or more dongles report the same serial "
                               "number, so the only thing telling them apart is the "
                               "#N enumeration index now shown in the device list — "
                               "and that index follows the USB port, so it moves if "
                               "they are replugged. Flash a unique serial to each "
                               "instead: 'rtl_eeprom -d 1 -s 00000002', then replug.");
    }
}

static const SpcNodeInfo* info()
{
    if (!g_desc_initialized) {
        spc::DescriptorBuilder("rtl_sdr", "RTL-SDR", "Signal/SDR/Sources")
            .author("Speculor").version("0.1.0")
            .source()
            .help("Streams I/Q data from RTL-SDR Blog V3 (R820T2) and V4 (R828D) receivers")
            .maturity(SPC_MATURITY_PREVIEW)
            .tags({"radio"})
            .output_signal("iq_out", "I/Q Output", {
                {"i", SPC_FIELD_INT16},
                {"q", SPC_FIELD_INT16},
            })
            // Device
            .enum_param("device", "Device", {"(no devices found)"}, 0, SPC_SDR_GROUP_DEVICE).listed()
                .param_help("Connected RTL-SDR receiver to use")
                .mandatory()
            // Tuning
            .int_param(SPC_SDR_CENTER_FREQ, "Center Freq (Hz)", 500000, 1766000000, 100000000, 1000, SPC_SDR_GROUP_TUNING)
                .param_help("Receiver center frequency in Hz (24 MHz - 1.766 GHz)")
            .int_param(SPC_SDR_SAMPLE_RATE, "Sample Rate (Hz)", 225001, 3200000, 2048000, 1000, SPC_SDR_GROUP_TUNING)
                .param_help("ADC sample rate in Hz (higher = wider bandwidth, more CPU)")
            .int_param(SPC_SDR_BANDWIDTH, "IF Bandwidth (Hz)", 0, 3200000, 0, 10000, SPC_SDR_GROUP_TUNING)
                .param_help("IF bandwidth in Hz (0 = automatic, matched to sample rate)")
            // Gain
            .bool_param(SPC_SDR_AGC_ENABLED, "AGC", true, SPC_SDR_GROUP_GAIN)
                .param_help("Automatic gain control")
            // Gain as a device-independent dB float (snapped to the nearest
            // hardware step when applied). Avoids the dynamic device-table enum,
            // whose options don't exist until the radio runs — which clamped a
            // saved gain index on every stopped save/load.
            .float_param(SPC_SDR_GAIN, "Manual Gain (dB)", 0.0f, 50.0f, 30.0f, 0.1f, SPC_SDR_GROUP_GAIN)
                .param_help("Manual tuner gain in dB, snapped to the nearest step the device supports (active when AGC is off)")
            // Hardware
            .enum_param(SPC_SDR_DIRECT_SAMPLING, "Direct Sampling", {"Off", "I-ADC", "Q-ADC"}, 0, SPC_SDR_GROUP_HARDWARE)
                .param_help("Direct sampling mode for HF reception below 24 MHz (V3 only)")
            .bool_param("offset_tuning", "Offset Tuning", false, SPC_SDR_GROUP_HARDWARE)
                .param_help("Avoid DC spike at center frequency for zero-IF tuners")
            .bool_param(SPC_SDR_BIAS_TEE, "Bias-T", false, SPC_SDR_GROUP_HARDWARE)
                .param_help("Enable bias-T voltage output on GPIO 0 for active antennas/LNAs")
            .int_param(SPC_SDR_FREQ_CORRECTION, "Freq Correction (PPM)", -100, 100, 0, 1, SPC_SDR_GROUP_HARDWARE)
                .param_help("Frequency correction in parts per million for crystal offset")
            .bool_param(SPC_SDR_DITHERING, "Frequency Dithering", true, SPC_SDR_GROUP_HARDWARE)
                .param_help("R820T/R820T2 only; the tuner rejects it on a V4's R828D. On "
                            "spreads the fractional-N PLL's spurs into a noise pedestal, "
                            "which is what you want for general reception. Off leaves "
                            "discrete spurs but holds the tuner's phase steady, which is "
                            "what narrowband or phase-sensitive work needs — a coherent "
                            "array requires it off, and kraken_sdr forces it")
            .bool_param("test_mode", "Test Mode", false, SPC_SDR_GROUP_HARDWARE)
                .param_help("Output 8-bit counter instead of samples (debug)")
            .int_param("if_gain", "IF Gain (0.1 dB)", -30, 90, 0, 10, SPC_SDR_GROUP_HARDWARE)
                .param_help("Intermediate frequency gain in tenths of dB (E4000 tuner only)")
            .build_into(g_desc);

        scan_devices(nullptr);
        g_desc_initialized = true;
    }

    return g_desc.get();
}

// ── lifecycle ───────────────────────────────────────────────────────

static SpcPluginInstance* create_instance()
{
    auto* s = new RtlSdrState{};
    s->batch_buffer.resize(8192 * 2);

    return reinterpret_cast<SpcPluginInstance*>(s);
}

static void destroy_instance(SpcPluginInstance* inst)
{
    auto* s = state(inst);
    s->device.reset();
    delete s;
}

// ── parameters ──────────────────────────────────────────────────────

static int set_parameter(SpcPluginInstance* inst, const char* name,
                         const SpcParameterDesc* value)
{
    auto* s = state(inst);
    auto* dev = s->device.get();
    bool live = dev && dev->is_open();

    if (spc::try_set_enum(name, value, "device", s->device_idx)) {
        const auto& e = value->enum_val;
        s->device_id = e.value >= 0 && e.value < SPC_PARAM_ENUM_MAX ? e.ids[e.value] : "";
        return 0;
    }

    if (spc::try_set_int(name, value, SPC_SDR_CENTER_FREQ, s->center_freq)) {
        if (live) {
            dev->set_center_freq(static_cast<uint32_t>(s->center_freq));
            // V3: auto-toggle direct sampling for HF, matching start() behavior
            // V4 uses a built-in upconverter and handles HF transparently.
            // Transition-guarded: re-programming the same mode on every retune
            // would re-initialise the tuner each time.
            if (!dev->is_v4()) {
                const int want = (s->center_freq < 24000000) ? 2 : s->direct_sampling;
                apply_direct_sampling(s, want);
            }
        }
        return 0;
    }
    if (spc::try_set_int(name, value, SPC_SDR_SAMPLE_RATE, s->sample_rate)) {
        if (live) dev->set_sample_rate(static_cast<uint32_t>(s->sample_rate));
        return 0;
    }
    if (spc::try_set_int(name, value, SPC_SDR_BANDWIDTH, s->bandwidth)) {
        if (live) dev->set_bandwidth(static_cast<uint32_t>(s->bandwidth));
        return 0;
    }
    if (spc::try_set_bool(name, value, SPC_SDR_AGC_ENABLED, s->agc_enabled)) {
        if (live) apply_gain_config(s);
        return 0;
    }
    if (spc::try_set_float(name, value, SPC_SDR_GAIN, s->gain_db)) {
        if (live && !s->agc_enabled) apply_manual_gain(s, s->gain_db);
        else SPC_LOG_INFO(&s->host.cached_log, "RTL-SDR: gain %.1f dB stored, not applied (live=%d agc=%d)",
                          static_cast<double>(s->gain_db), static_cast<int>(live), static_cast<int>(s->agc_enabled));
        return 0;
    }
    if (spc::try_set_enum(name, value, SPC_SDR_DIRECT_SAMPLING, s->direct_sampling)) {
        if (live) {
            const int want = (!dev->is_v4() && s->center_freq < 24000000)
                               ? 2 : s->direct_sampling;
            apply_direct_sampling(s, want);
        }
        return 0;
    }
    if (spc::try_set_bool(name, value, "offset_tuning", s->offset_tuning)) {
        if (live) dev->set_offset_tuning(s->offset_tuning != 0);
        return 0;
    }
    if (spc::try_set_bool(name, value, SPC_SDR_BIAS_TEE, s->bias_tee)) {
        if (live) dev->set_bias_tee(s->bias_tee != 0);
        return 0;
    }
    if (spc::try_set_int(name, value, SPC_SDR_FREQ_CORRECTION, s->freq_correction)) {
        if (live) dev->set_freq_correction(s->freq_correction);
        return 0;
    }
    if (spc::try_set_bool(name, value, SPC_SDR_DITHERING, s->dithering)) {
        if (live) {
            dev->set_dithering(s->dithering != 0);
            // Only reaches the PLL on the next programming of it.
            dev->set_center_freq(static_cast<uint32_t>(s->center_freq));
        }
        return 0;
    }
    if (spc::try_set_bool(name, value, "test_mode", s->test_mode)) {
        if (live) dev->set_testmode(s->test_mode != 0);
        return 0;
    }
    if (spc::try_set_int(name, value, "if_gain", s->if_gain)) {
        if (live) dev->set_tuner_if_gain(1, s->if_gain);
        return 0;
    }

    return SPC_NOT_FOUND;
}

static void param_rules(const SpcValue* values, uint32_t* states)
{
    spc::ParamRules r(info(), values, states);
    // the first option is "None": the user must scan and pick a real device
    const bool no_dev = r.choice("device") <= 0;
    r.missing("device", no_dev);
    for (const char* name : {SPC_SDR_CENTER_FREQ, SPC_SDR_SAMPLE_RATE, SPC_SDR_BANDWIDTH,
                             SPC_SDR_AGC_ENABLED, SPC_SDR_DIRECT_SAMPLING, "offset_tuning",
                             SPC_SDR_BIAS_TEE, SPC_SDR_FREQ_CORRECTION, SPC_SDR_DITHERING,
                             "test_mode", "if_gain"})
        r.disable(name, no_dev);
    r.disable(SPC_SDR_GAIN, no_dev || r.on(SPC_SDR_AGC_ENABLED));
}

static int list_options(uint32_t param, const SpcValue*, int refresh,
                        SpcHost* host_services,
                        SpcOptionSinkFn sink, void* sink_ctx)
{
    if (param != spc::param_index(info(), "device")) return SPC_NOT_FOUND;
    if (refresh) scan_devices(host_services);
    for (int i = 0; i < g_registry.count; ++i)
        sink(sink_ctx, g_registry.ids[i], g_registry.devices[i].label);
    return SPC_OK;
}

// ── streaming ───────────────────────────────────────────────────────

// Replaces the receiver, and closes the one there was.
static void set_device(RtlSdrState* s, std::unique_ptr<spc::rtlsdr::RtlSdrDevice> device)
{
    std::lock_guard lock(s->device_mutex);
    s->device.swap(device);
}

// Opens the receiver chosen, sets it up and starts its samples. Says why where
// that failed.
static std::string open_receiver(RtlSdrState* s)
{
    if (!spc::rtlsdr::RtlSdrDevice::is_api_loaded()) return "rtlsdr library not available";

    const auto found = spc::rtlsdr::RtlSdrDevice::enumerate();
    const uint32_t listed = s->device_idx < g_registry.count
                                ? g_registry.device_indices[s->device_idx] : UINT32_MAX;
    const auto* chosen = spc::rtlsdr::RtlSdrDevice::find(s->device_id, listed, found);
    if (!chosen) return "the saved device is not connected — rescan and select one";

    auto device = std::make_unique<spc::rtlsdr::RtlSdrDevice>(&s->host.cached_log, s->host.svc);
    if (!device->open(chosen->index))
        return "the device could not be opened — another program may be using it";
    set_device(s, std::move(device));
    s->lost_told = 0;

    // query the device's supported gain steps (used to snap the dB gain)
    s->gain_count = s->device->query_tuner_gains(s->gains, 64);

    // apply all parameters
    uint32_t rate = static_cast<uint32_t>(s->sample_rate);
    s->device->set_sample_rate(rate);

    // Direct sampling first: a freshly opened device is in normal tuner mode,
    // and a mode change re-initialises the tuner — anything set before it
    // (bandwidth, gain) would be silently undone.
    s->applied_ds = 0;
    // V3: auto-enable direct sampling for HF (<24 MHz); V4 uses upconverter
    const int want_ds = (!s->device->is_v4() && s->center_freq < 24000000)
                          ? 2 : s->direct_sampling;
    apply_direct_sampling(s, want_ds);

    // Before the frequency: the setting takes hold at the next PLL programming,
    // so applying it afterwards leaves the tuner as it was until something
    // retunes. R820T-only — the call fails on a V4's R828D, which is expected.
    s->device->set_dithering(s->dithering != 0);
    s->device->set_center_freq(static_cast<uint32_t>(s->center_freq));
    s->device->set_bandwidth(static_cast<uint32_t>(s->bandwidth));
    s->device->set_freq_correction(s->freq_correction);
    s->device->set_offset_tuning(s->offset_tuning != 0);
    s->device->set_bias_tee(s->bias_tee != 0);
    s->device->set_testmode(s->test_mode != 0);
    if (s->if_gain != 0)
        s->device->set_tuner_if_gain(1, s->if_gain);

    apply_gain_config(s);

    if (!s->device->start_streaming()) {
        set_device(s, nullptr);
        return "the device did not start streaming";
    }

    s->heard_ns = spc::clock::now_mono_ns(s->host);
    SPC_LOG_INFO(&s->host.cached_log, "RTL-SDR started (freq=%d Hz, rate=%u Hz, %s)",
                 s->center_freq, rate, s->device->is_v4() ? "V4" : "V3");
    return {};
}

static int start(SpcPluginInstance* inst)
{
    auto* s = state(inst);
    s->sample_count = 0;
    s->sequence = 0;
    s->told = false;

    if (s->device_idx == 0) {
        SPC_LOG_INFO(&s->host.cached_log, "RTL-SDR: no device selected");
        return 0;
    }
    const std::string refused = open_receiver(s);
    if (!refused.empty()) {
        SPC_LOG_ERROR(&s->host.cached_log, "RTL-SDR: %s", refused.c_str());
        return -1;
    }
    s->streaming = true;
    return 0;
}

static int stop(SpcPluginInstance* inst)
{
    auto* s = state(inst);
    s->streaming = false;
    if (s->device) {
        // close() disables bias-T (guarded) before releasing the device, so a
        // librtlsdr GPIO-write fault under rapid start/stop can't skip the
        // release and wedge the next open.
        s->device->close();
        s->device.reset();
    }
    SPC_LOG_INFO(&s->host.cached_log, "RTL-SDR stopped (%llu samples)",
                 static_cast<unsigned long long>(s->sample_count));
    return 0;
}

// Phase-1 abort (engine two-phase contract): interrupt the blocking async read
// so stop() is prompt and never waits a read timeout / gets detached. Runs
// concurrently with process(); only kicks librtlsdr's cancel, frees nothing.
static void request_stop(SpcPluginInstance* inst)
{
    auto* s = state(inst);
    std::lock_guard lock(s->device_mutex);
    if (s->device) s->device->request_stop_streaming();
}

// ── process ─────────────────────────────────────────────────────────

static constexpr uint32_t BATCH_SIZE = 4096;
static constexpr int64_t TELL_LOST_EVERY_NS = 5'000'000'000;
static constexpr int64_t SILENT_AFTER_NS = 5'000'000'000;

// Says, at most every few seconds, how many samples a pipeline that fell
// behind lost.
static void tell_lost(RtlSdrState* s)
{
    const uint64_t lost = s->device->dropped_samples();
    if (lost == s->lost_told) return;
    const int64_t now = spc::clock::now_mono_ns(s->host);
    if (s->told && now - s->told_ns < TELL_LOST_EVERY_NS) return;
    SPC_LOG_WARN(&s->host.cached_log, "RTL-SDR: the pipeline fell behind, and %llu samples were lost",
                 static_cast<unsigned long long>(lost - s->lost_told));
    s->lost_told = lost;
    s->told_ns = now;
    s->told = true;
}

// Opens a receiver that fell silent again, and tells once why it does not open.
static bool reopened(RtlSdrState* s)
{
    std::string refused = open_receiver(s);
    if (!refused.empty() && refused != s->refused)
        SPC_LOG_ERROR(&s->host.cached_log, "RTL-SDR: %s", refused.c_str());
    s->refused = std::move(refused);
    return s->refused.empty();
}

static int process(SpcPluginInstance* inst, SpcStep* step)
{
    SpcData* outputs = step->outputs;
    const uint32_t output_count = step->output_count;
    auto* s = state(inst);
    if (output_count < 1) return -1;

    if (!s->streaming) {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        return 0;
    }
    // the host waits longer after each failure, up to 5 s
    if (!s->device && !reopened(s)) return -1;

    tell_lost(s);
    const int64_t now = spc::clock::now_mono_ns(s->host);
    spc::rtlsdr::RtlSdrDevice::Taken taken;
    uint32_t batch = s->device->read_iq(s->batch_buffer.data(), BATCH_SIZE, &taken);
    if (batch == 0) {
        if (now - s->heard_ns >= SILENT_AFTER_NS) {
            SPC_LOG_ERROR(&s->host.cached_log, "RTL-SDR: no samples for 5 s, as of a device that "
                                               "was pulled out — it is opened again");
            set_device(s, nullptr);
            return -1;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
        return 0;
    }
    s->heard_ns = now;

    SpcTable* out = s->host.table(0, batch);
    if (!out) return -1;
    std::memcpy(out->data, s->batch_buffer.data(),
                static_cast<size_t>(batch) * 4);

    const double rate = taken.rate_hz;
    spc::sdr::set_iq_metadata(
        *out,
        rate,
        static_cast<double>(taken.center_hz),
        s->bandwidth > 0 ? std::min(rate, static_cast<double>(s->bandwidth)) : rate,
        s->agc_enabled ? SPC_UNSET_GAIN : s->gain_step / 10.0,
        s->agc_enabled != 0,
        8, // RTL-SDR native bit depth
        ++s->sequence,
        taken.first_utc_ns
    );

    outputs[0].type = SPC_DATA_SIGNAL;
    outputs[0].table = out;

    s->sample_count += batch;
    return 0;
}

// ── export ──────────────────────────────────────────────────────────

SPC_EXPORT_PLUGIN_SLOTS(
    .info               = info,
    .create_instance    = create_instance,
    .destroy_instance   = destroy_instance,
    .params_changed    = spc::params_by_name<info, set_parameter>,
    .param_rules        = param_rules,
    .list_options       = list_options,
    .process            = process,
    .start              = start,
    .stop               = stop,
    .set_host_services  = set_host_services,
    .interrupt          = request_stop
)
