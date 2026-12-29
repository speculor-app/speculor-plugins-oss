# Speculor Open-Source Plugins

Open-source plugins for [Speculor](https://speculor.app) — the real-time
multi-camera / signal-processing platform. This repository is the public home for
Speculor plugins that carry **open-source obligations**: code derived from
permissively-licensed upstreams that should be readable in source form, plugins that
link copyleft libraries, and plugins that are themselves copyleft. They build against
the public Speculor SDK exactly like any other plugin.

> This is distinct from
> [speculor-plugin-examples](https://github.com/speculor-app/speculor-plugin-examples)
> (minimal teaching templates that vendor no third-party code). The plugins here are
> production algorithms with real third-party provenance.

## Plugins

| Plugin | In → Out | What it is | License notes |
|--------|----------|-----------|---------------|
| **vibe_bgs** | frame → frame | ViBe background subtraction (CPU + Vulkan GPU) | Apache-2.0; LITIV-derived; **ViBe is patent-encumbered** in some jurisdictions |
| **subsense_bgs** | frame → frame | SuBSENSE background subtraction (CPU + Vulkan GPU) | Apache-2.0; LITIV-derived |
| **rtl_sdr** | — → signal | RTL-SDR I/Q source (data-source plugin — captured by session recording, driven by reinjection replay) | Apache-2.0 plugin code; links **librtlsdr (GPL-2.0+)** at runtime |
| **nesdr** | — → signal | NooElec NESDR I/Q source: same ports and parameters as `rtl_sdr`, plus the model and the E4000's IF gain stage, but gates each hardware control on a per-model capability table, so a board without a Q-branch, a bias tee or an E4000 never gets told it has one. **Experimental — never run against a NESDR;** the table is built from published specs, use `rtl_sdr` for a tested path | Apache-2.0 plugin code; links **librtlsdr (GPL-2.0+)** at runtime |
| **kraken_sdr** | — → 5× signal | KrakenSDR 5-channel coherent RTL-SDR array source (data-source plugin; reuses the `rtl_sdr` device layer) | Apache-2.0 plugin code; links **librtlsdr (GPL-2.0+)** at runtime |
| **adsb_display** | table → frame | Interactive ADS-B map (CPU + Vulkan GPU): slippy-map tiles, aircraft markers with type-specific silhouettes, airspace and airport layers, trails, tooltips and an aircraft list | **GPL-3.0** — the only copyleft plugin here; marker artwork derives from [tar1090](https://github.com/wiedehopf/tar1090) |

> **Linux: `rtl_sdr`, `nesdr` and `kraken_sdr` need librtlsdr installed separately.** It
> is `dlopen`ed at runtime rather than linked, so it is in no Speculor archive
> and the plugins load fine without it — they simply report no devices. Install
> it with `sudo apt install librtlsdr-dev` (Debian/Ubuntu), `sudo dnf install
> rtl-sdr-devel` (Fedora) or `sudo pacman -S rtl-sdr` (Arch). The plugins look
> for `librtlsdr.so.0`, `librtlsdr.so.2`, the name in Ubuntu 24.04 and other
> newer distributions, and `librtlsdr.so`. Plugins built before `.so.2` was in
> that list find the library there only by the last name, which is in the
> development package. Windows ships `rtlsdr.dll` in the bundle's `vendor/`
> folder, so nothing extra is needed there.

The ViBe/SuBSENSE CPU algorithms live under `common/bgs/` (derived from the
[LITIV Framework](https://github.com/plstcharles/litiv), © 2015 Pierre-Luc
St-Charles, Apache-2.0). They compile into the plugins here and link the Speculor
SDK's `spclib` only for the shared `CoreBgs` base and OpenCV — so the SDK itself
ships no LITIV-derived code.

## Quick start

1. **Download the SDK bundle** from
   [speculor-sdk-dist releases](https://github.com/speculor-app/speculor-sdk-dist/releases)
   and extract it. It is self-contained (ships OpenCV, FFmpeg, Vulkan, spclib + the
   CMake config/helpers) — you need only CMake ≥ 3.24, Ninja and a C++20 compiler.
   The plugins build with SDK **1.0.0** or later. Speculor loads only plugins of its
   own plugin ABI (`SPC_ABI` in `speculor/plugin.h`), so take the bundle that matches
   yours: 1.2.0 for Speculor 0.32.0 and 0.33.0 (ABI 1), the latest 2.x for the
   releases after them (ABI 2).

2. **Build**, pointing `CMAKE_PREFIX_PATH` at the extracted folder:

   ```bash
   cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release \
     -DCMAKE_PREFIX_PATH=/path/to/SpeculorSDK-<ver>-<platform>
   cmake --build build
   ```

   > **Linux:** the BGS plugins link `spclib`, which pulls the SDK's VA-API-enabled
   > FFmpeg, and `adsb_display` links libcurl — install the system libraries first:
   > ```bash
   > sudo apt-get install -y libva-dev libdrm-dev libcurl4-openssl-dev
   > ```
   > `std::execution::par` in ViBe needs TBB on libstdc++ (`libtbb-dev`).

   > **rtl_sdr, nesdr, kraken_sdr:** `RtlSdr.cmake` downloads `rtl-sdr.h` (and, on
   > Windows, the prebuilt `rtlsdr.dll`) at configure time. Offline / no system header →
   > the plugins self-skip.

   > **adsb_display:** `OpenAIP.cmake` downloads the airspace and airport data at
   > configure time, with a free OpenAIP API key in `OPENAIP_API_KEY` (`-D` or the
   > environment). Without a key those two layers are empty.

3. **Copy the built plugins** from `build/plugins/` into Speculor's `plugins/`
   directory and restart the app.

## License

This repository is **mixed-license**. Repository-original code (plugin wrappers,
scaffolding, build files) is **Apache-2.0** — see the root [`LICENSE`](LICENSE) and
[`NOTICE`](NOTICE). Individual plugins carry their own obligations, and one is not
Apache-2.0 at all:

- `vibe_bgs`, `subsense_bgs` — Apache-2.0, contain LITIV-derived code; **ViBe is
  patent-encumbered** in some jurisdictions.
- `rtl_sdr`, `nesdr`, `kraken_sdr` — Apache-2.0 plugin code linking **librtlsdr (GPL-2.0+)** at runtime.
- `adsb_display` — **GPL-3.0-or-later**, the only copyleft plugin in this repository.
  Its aircraft marker shapes are generated from [tar1090](https://github.com/wiedehopf/tar1090)
  (GPL-3.0), which cannot be relicensed, so the plugin is distributed under the same
  terms. Redistributing a built binary carries the GPL-3.0 source-availability
  obligation for the plugin; that source is this repository. See
  [`plugins/adsb_display/LICENSE`](plugins/adsb_display/LICENSE).

See each `plugins/<name>/LICENSE` and the root
[`THIRD_PARTY_NOTICES.md`](THIRD_PARTY_NOTICES.md). The plugins load at runtime against
the Speculor engine (proprietary) through the documented plugin C ABI and link the
Speculor Plugin SDK (proprietary); those carry their own licenses, and the grants in
this repository do not extend to them.
