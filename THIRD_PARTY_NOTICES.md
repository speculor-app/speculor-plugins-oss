# Third-Party Notices — Speculor Open-Source Plugins

The plugins in this repository incorporate or link the third-party software listed
below. Each component is governed by its own license terms; nothing in `LICENSE`
modifies those terms. Per-plugin specifics are also recorded in each
`plugins/<name>/LICENSE`.

When compiled, every plugin additionally links the Speculor Plugin SDK and, through
it, the third-party libraries bundled in the SDK (OpenCV, FFmpeg — an LGPL-only
build — Vulkan, Eigen, libjpeg-turbo, and others). Those are reproduced in
`THIRD_PARTY_NOTICES.md` inside the SDK distribution you build against:
<https://github.com/speculor-app/speculor-sdk-dist/releases>.

## Summary

| Component | Version | License | SPDX |
|---|---|---|---|
| LITIV Framework (ViBe, SuBSENSE, LBSP) | git, © 2015 Pierre-Luc St-Charles | Apache License 2.0 | Apache-2.0 |
| librtlsdr (librtlsdr/librtlsdr fork) | 0.9.0 | GNU General Public License v2.0 or later | GPL-2.0-or-later |
| libusb (statically linked inside the shipped librtlsdr binary) | per upstream release | GNU Lesser General Public License v2.1 or later | LGPL-2.1-or-later |
| tar1090 aircraft shapes (in `adsb_display`) | git | GNU General Public License v3.0 (one shape CC BY 4.0) | GPL-3.0-or-later AND CC-BY-4.0 |
| openAIP data (with `adsb_display`) | — | Creative Commons Attribution-NonCommercial 4.0 | CC-BY-NC-4.0 |

## LITIV Framework (ViBe, SuBSENSE, LBSP)

- Project: <https://github.com/plstcharles/litiv>
- Author: Pierre-Luc St-Charles and contributors
- Copyright: © 2015 Pierre-Luc St-Charles
- License: Apache License 2.0.

The `vibe_bgs` and `subsense_bgs` plugins build on background-subtraction code under
`common/bgs/` that derives from the LITIV Framework: the ViBe sampler, the SuBSENSE
change detector, and the Local Binary Similarity Pattern (LBSP) descriptor. Each
derived source file carries the LITIV copyright and Apache-2.0 banner. Some LITIV
source is itself reimplemented from OpenCV; the OpenCV license (Apache-2.0) therefore
also applies to those portions.

**Patent note.** The ViBe algorithm (Barnich & Van Droogenbroeck, University of
Liège) is covered by patents in some jurisdictions. The Apache-2.0 patent grant in
the LITIV license is made by the LITIV authors and does not extend to the underlying
ViBe patent held by third parties. Recipients are responsible for determining whether
use of the ViBe-based motion detector requires a patent license in their jurisdiction.

## librtlsdr

- Project: <https://github.com/librtlsdr/librtlsdr>
- License: GNU General Public License, version 2 or later (GPL-2.0-or-later).
- Source: <https://github.com/librtlsdr/librtlsdr/tree/v0.9.0>

This fork rather than another because it is the only one exporting `rtlsdr_set_dithering`,
which a coherent array needs in order to stop the R820T2's sigma-delta modulator drifting
each tuner's phase independently. The Windows build shipped is the upstream
`rtlsdr-bin-w64_static` release, which links libusb statically.

The `rtl_sdr`, `nesdr` and `kraken_sdr` plugins use the RTL-SDR API (the NooElec
NESDR line is RTL2832U-based; the KrakenSDR is a five-channel RTL-SDR array).
The library (`rtlsdr.dll` / `librtlsdr.so`)
is **loaded at runtime** via `LoadLibrary`/`dlopen`; only the `rtl-sdr.h` header is
used at compile time. Redistributing the plugin alongside `rtlsdr.dll`/`librtlsdr.so`
carries the GPL's attribution and source-availability obligations for that library:
its license text is at <https://www.gnu.org/licenses/old-licenses/gpl-2.0.html>, its
source at the link above.

The Windows binary is upstream's static build, which has **libusb** (also
LGPL-2.1-or-later) linked into it, so redistributing it carries libusb's obligations
too: libusb's source is at <https://github.com/libusb/libusb>, and a recipient can
replace the whole library, which is loaded at runtime.

The full license text for each component is distributed with its upstream project and
applies unmodified.

## tar1090 aircraft shapes

- Project: <https://github.com/wiedehopf/tar1090>
- Copyright: Matthias Wirth and contributors
- License: GNU General Public License, version 3 (GPL-3.0).

`adsb_display` draws aircraft with marker shapes generated from tar1090's
`markers.js`, which makes the plugin GPL-3.0-or-later; see
`plugins/adsb_display/LICENSE`. The C-130 shape, by Peter Lowden, is marked in
tar1090 as licensed under CC BY 4.0
(<https://creativecommons.org/licenses/by/4.0/>).

## openAIP data

- Source: openAIP, <https://www.openaip.net>
- License: Creative Commons Attribution-NonCommercial 4.0 International,
  <https://creativecommons.org/licenses/by-nc/4.0/>.

The airport and airspace data `adsb_display` draws, `data/openaip/airports.json`
and `airspace.json`, is downloaded from openAIP's API when the plugin is built
and ships with it.
