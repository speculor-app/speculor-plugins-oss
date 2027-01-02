#pragma once
// A stand-in librtlsdr for the RTL-SDR source tests. Linked into the test, it
// is the library the plugin finds already loaded when it asks for librtlsdr by
// name. It lists the receivers a test gives it, any number of them open at
// once, and hands an open receiver's read the bytes a test delivers to it. A
// receiver reports a rate 3 Hz below the one it was set to and a centre 7 Hz
// above, and its tuner's gain steps are the R820T's; it cannot read the USB
// strings of a receiver that is open.

#include <cstdint>

#if defined(_WIN32)
#if defined(FAKE_RTLSDR_BUILD)
#define FAKE_RTLSDR_API extern "C" __declspec(dllexport)
#else
#define FAKE_RTLSDR_API extern "C" __declspec(dllimport)
#endif
#else
#define FAKE_RTLSDR_API extern "C" __attribute__((visibility("default")))
#endif

struct FakeReceiver {
    const char* product;
    const char* serial;
};

// The receivers plugged in from now on, the first at index 0, none of them open
// or set to anything.
FAKE_RTLSDR_API void fake_rtlsdr_set_receivers(const FakeReceiver* receivers, uint32_t count);

// Hands `len` bytes to the read of the receiver at `index` and returns once its
// callback has taken them: 0, or -1 when no read takes them within five seconds.
FAKE_RTLSDR_API int fake_rtlsdr_deliver_to(uint32_t index, const unsigned char* bytes,
                                          uint32_t len);

// As fake_rtlsdr_deliver_to, to the first open receiver.
FAKE_RTLSDR_API int fake_rtlsdr_deliver(const unsigned char* bytes, uint32_t len);

// The first open receiver's index, or -1.
FAKE_RTLSDR_API int fake_rtlsdr_opened();

// The direct sampling of the receiver opened last.
FAKE_RTLSDR_API int fake_rtlsdr_direct_sampling();

// The buffer length the last read of the receiver opened last asked for, in bytes.
FAKE_RTLSDR_API uint32_t fake_rtlsdr_buf_len();

// The manual gain the receiver at `index` was last set to, in tenths of a dB, or
// -1 while its tuner or its RTL2832U is on automatic gain.
FAKE_RTLSDR_API int fake_rtlsdr_gain(uint32_t index);

// How many times the receiver at `index` has been opened.
FAKE_RTLSDR_API int fake_rtlsdr_opens(uint32_t index);

// Whether it was the calling thread that opened it last.
FAKE_RTLSDR_API bool fake_rtlsdr_opened_here(uint32_t index);

// The GPIOs of the receiver at `index` that are switched on, a bit each. They
// stay as they are when it is closed.
FAKE_RTLSDR_API uint32_t fake_rtlsdr_gpios(uint32_t index);

// Pulls the receiver at `index` out, which ends its read with an error, or
// plugs it in again. One that is out keeps its index, without USB strings, and
// does not open.
FAKE_RTLSDR_API void fake_rtlsdr_plug(uint32_t index, bool in);
