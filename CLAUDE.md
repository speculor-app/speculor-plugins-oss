# CLAUDE.md — Speculor Open-Source Plugins

## Scope & Platform Constraints

Speculor — and everything under it (`speculor-app`, `speculor-sdk`, `speculor-plugins`, `speculor-plugins-oss`) — is a **generic, multi-purpose pipeline engine for multi-sensor / multi-camera fusion**, not a single-machine tool. Design, optimize, and review accordingly:

- **Must run on any hardware.** Every feature works, or degrades with a clear message, from low-end CPUs and integrated GPUs through high-end discrete GPUs, plus headless / edge boxes. "It runs fine on the dev's box" is not the bar: if a choice works only on strong hardware, surface the tradeoff rather than assuming it.
- **The typical deployment is one to four cameras of 4 MP or more, 4K among them.** Each frame's latency comes first: spending more CPU, GPU or power to cut it is the right trade, so a frame's work runs in parallel where that helps. Judge and benchmark at 4 MP and 4K with one to four streams, not at 1080p or at high stream counts.
- **Per-stream costs stay low**, so that more sensors degrade gracefully. Avoid redundant work, per-frame allocations, busy-waits, and contention on shared resources (GPU queues, VRAM, memory bandwidth, threads).

## Workflow rules

- **Never commit or push** unless the user explicitly asks.
- **Commit messages and PR titles follow Conventional Commits** (`type(scope): subject` — full rules in `CONTRIBUTING.md`, enforced by CI on PRs). Release notes are generated from `feat`/`fix`/`perf` subjects, so write them for a user reading the changelog. Applies to all four Speculor repos.
- **ALWAYS merge PRs with a merge commit — never squash, never rebase.** `gh pr merge <n> --merge --delete-branch`. Applies to every Speculor repo, whatever a given repo's existing history happens to show, and regardless of whether the PR has one commit or twenty. Squashing throws away the per-commit messages, which are the record of *why* each change was made. After merging: `git checkout main && git pull`, then drop the local branch.
- **Never merge with a red Build check.** CI builds against the latest *published* SDK bundle from `speculor-sdk-dist`, so a PR that needs unreleased SDK API stays open until that SDK release is published (this exact skew broke main on 2026-07-04: `sdr_source_helpers.h` was merged before any bundle contained it). Build (Linux) / Build (Windows) / Conventional commits are required checks on `main`.
- **Every new plugin ships with tests, and must be added to `tests/CMakeLists.txt` by name.** Unlike `speculor-plugins`, the list here is explicit — a plugin missing from it is never tested, which is indistinguishable from a plugin that passes. Add it to `_candidates` for conformance, then add a behavioural test for whatever contract it actually has. Verify with `ctest -R <name>` rather than assuming registration worked. See **Tests** below.
- **Update docs before committing** — keep README.md, this file, NOTICE and
  THIRD_PARTY_NOTICES.md in sync with plugin/licensing changes.
- This is a **public, mixed-license** repo. Treat licensing carefully: every
  third-party-derived or copyleft-linked addition needs a `plugins/<name>/LICENSE`
  and a `THIRD_PARTY_NOTICES.md` entry. Putting code in a public repo does **not**
  by itself make bundling copyleft (e.g. GPL) code safe — that needs separate review.
  - **Comments**: none by default. Write one only where a reader would otherwise get the code wrong: an invariant the code relies on, a lock or ordering rule, a library or platform quirk, a *why* the code cannot show. One line where possible. Never restate the code, say what a function obviously does, narrate changes or history, or cite bugs, reviews or tests in a comment — that belongs in the commit message (requirement tags such as `// covers REL-4` stay). The SDK's public headers keep terse API docs: what a call promises, who owns what, which thread, how long a pointer lives. Code you change sheds the comments around it that fail this rule.
  - **Don't add co-authored to commits, merge and PRs description.** Keep comments and PRs description clean of co-authored messages.

## What this repo is

The public home for Speculor plugins that carry **open-source obligations**, kept
separate from the closed first-party `speculor-plugins` catalog. It builds against
the public [Speculor SDK bundle](https://github.com/speculor-app/speculor-sdk-dist/releases)
(source: private `speculor-sdk`) like `speculor-plugin-examples`.

## Layout

```
common/gpu/        # copy_rows: a GPU input whose rows are padded, copied packed for a shader that reads packed rows
common/bgs/        # LITIV-derived CPU algorithm sources (Apache-2.0, © 2015 P-L St-Charles)
  vibe/            #   Vibe.{hpp,cpp}, VibeUtils.hpp
  subsense/        #   SuBSENSE.{hpp,cpp}, SuBSENSEUtils.hpp, LBSP.hpp
plugins/
  vibe_bgs/        # ViBe BGS plugin (CPU + Vulkan GPU)
  subsense_bgs/    # SuBSENSE BGS plugin (CPU + Vulkan GPU)
  rtl_sdr/         # RTL-SDR I/Q source — source plugin (SPC_NODE_SOURCE); links librtlsdr GPL-2.0+ at runtime
  nesdr/           # NooElec NESDR I/Q source; compiles rtl_sdr's device layer. Same ports/params as rtl_sdr plus
                   #   model and if_gain_stage, but gates each hardware control on a per-model capability table
                   #   (nesdr_models.*).
                   #   SPC_MATURITY_EXPERIMENTAL: never run against a NESDR — the table comes from NooElec's
                   #   published specs, and the tests only prove the plugin gates what its own table claims.
                   #   The assumptions are enumerated in its README; check them before trusting a profile
  kraken_sdr/      # KrakenSDR 5-channel coherent RTL-SDR array source (5 signal ports); compiles rtl_sdr's device layer; links librtlsdr GPL-2.0+ at runtime
  adsb_display/    # ADS-B map (CPU + Vulkan GPU; GPL-3.0). Draws one spc::draw::DrawList with
                   #   CpuDrawer in process() or GpuDrawer in record_gpu(); the static layers (tiles, airspace,
                   #   airports, rings) are drawn on the CPU only when the view changes, and reach the GPU as one Image
  cmake/           # FindRtlSdr.cmake (header locator) + RtlSdr.cmake (downloader)
cmake/deps/        # OpenAIP.cmake: fetches adsb_display's airport and airspace data (needs OPENAIP_API_KEY)
scripts/           # bundles.yaml (which bundle ships each plugin) + the scripts that prepare adsb_display's data
tests/             # see Tests below
```

## Build

```bash
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_PREFIX_PATH=/path/to/SpeculorSDK-<ver>-<platform>
cmake --build build
```

Output: `build/plugins/<bundle>/` (the root set via `SPC_PLUGIN_OUTPUT_DIR`, each plugin's
bundle in `CMakeLists.txt`, in sync with `scripts/bundles.yaml`). No vcpkg — the SDK bundle
is self-contained.

## How the BGS plugins consume the SDK

The CPU algorithm under `common/bgs/` is compiled into each plugin via
`target_sources(... ${SPC_OSS_COMMON_DIR}/bgs/<algo>/<Algo>.cpp)`. The shared
`CoreBgs`/`CoreParameters` base, the `coreUtils`/`pcg32` headers and OpenCV come from
`SpeculorSDK::spclib` (kept linked). The moved headers include the base via SDK
angle-includes (`<bgs/CoreBgs.hpp>`, `<include/pcg32.hpp>`); `${SPC_OSS_COMMON_DIR}`
on the include path resolves the plugin's own `<bgs/vibe/Vibe.hpp>`. The two `bgs/`
include trees are disjoint, so there is no collision.

## Tests

`-DSPECULOR_BUILD_TESTS=ON` builds `tests/`; run with `ctest --test-dir build --output-on-failure`, with the SDK's `bin` on `PATH` on Windows or its `lib` on `LD_LIBRARY_PATH` on Linux, as CI does. Every one runs on both platforms in CI, and `Build (Linux)` / `Build (Windows)` are required checks.

The app's nightly also runs this suite under ASan + UBSan (`build.sh --sanitize=address --plugin-tests`, in `build-asan/plugins-oss-build`). It builds against the SDK's source rather than a bundle, instrumented and without LTO, so that tree configures the plugins with `SPC_ENABLE_IPO=OFF`. A UBSan report or a leak fails its test there; leaks in third-party code are listed, with their reasons, in the app's `tests/lsan.supp`.

**The plugin list is explicit, and that is the trap.** `tests/CMakeLists.txt` holds a `_candidates` list filtered through `if(TARGET ...)` — the filter exists so a plugin held back by the release gate drops out instead of failing the configure, *not* to discover new plugins. Nothing warns you about a plugin you never added; it is simply never tested, which reads exactly like a plugin that passes. (`speculor-plugins` auto-discovers instead, because at ~150 plugins a hand-written list would be stale within a week.)

Each tier is registered per plugin so a failure names the plugin:

| Tier | Runner | Covers |
|---|---|---|
| `conformance.<plugin>` | `conformance_runner.cpp` | every plugin — loadable, ABI-honest |
| `behaviour.<plugin>` | `bgs_behaviour_runner.cpp` | BGS pair — image in, foreground mask out; with the pool dry, no write into a frame already handed on |
| `behaviour.<plugin>_model` | `subsense_bgs_runner.cpp`, `vibe_bgs_runner.cpp` | SuBSENSE's texture pattern, four-channel frames, a fixed clip's masks the same on every platform; ViBe's model made again for a new sample count, float frames refused |
| `behaviour.<plugin>_gpu` | `subsense_bgs_gpu_runner.cpp`, `vibe_bgs_gpu_runner.cpp`, `display_gpu_harness.cpp` | SuBSENSE on the GPU: four-channel frames, padded rows on the GPU, 16-bit frames refused, each pixel's thresholds adapting as on the CPU, the detect mask. ViBe on the GPU: four-channel frames, padded rows from the CPU or on the GPU, float frames refused, 16-bit colours told from the background as on the CPU. SKIP without a Vulkan device |
| `nohardware.<plugin>` | `sdr_nohardware_runner.cpp` | SDR sources — no-device paths |
| `stream.<plugin>` | `rtl_sdr_stream_runner.cpp`, `kraken_sdr_stream_runner.cpp`, `fake_rtlsdr.cpp` | rtl_sdr, nesdr and kraken_sdr streaming from a stand-in librtlsdr: the receiver opened, a block's levels, time, tuning, gain and sequence, what a node that falls behind loses; rtl_sdr and nesdr going on once a receiver that was pulled out is back |
| `revive.kraken_sdr` | `kraken_sdr_revive_runner.cpp`, `fake_rtlsdr.cpp` | receivers that go quiet or are pulled out opened again by their serial while the others stream, at the gain the array is on; the gain while the noise source is on; the supplies off after the stop |
| `model.vibe` | `vibe_model_runner.cpp` | the ViBe model compiled in directly: its background image before the first frame, and after the sample count changes |
| `models.<plugin>` | `nesdr_models_runner.cpp` | nesdr's per-model capability gating |
| `display.<plugin>` | `adsb_display_runner.cpp` | waypoint round-trip, hostile inputs |
| `display.<plugin>_view` | `adsb_display_view_runner.cpp` | where the map looks and what it draws there: zoom and radius, presses, drags and clicks, rings, tiles, the list |
| `display.<plugin>_parity` | `adsb_display_parity_runner.cpp`, `display_gpu_harness.cpp` | the same map from `process()` and `record_gpu()`; SKIPs without a Vulkan device |

Conformance is the floor, not the goal: it proves the plugin loads and answers the ABI honestly, never that it works. Pick the tier that matches the plugin's contract — and where no hardware exists in CI, the no-device paths are still worth asserting, since the librtlsdr heap corruption and the unbounded-stop bugs both lived there.

The harness ships in the bundle at `include/speculor_common/testing/`, which `spc_add_plugin_test` puts on the include path — so a runner includes it as `<testing/conformance.h>`, `<testing/plugin_under_test.h>`, `<testing/fake_host.h>`. `PluginUnderTest` loads the built plugin through its exported `spc_plugin`, `FakeHost` stands in for `SpcHost`, and `run_conformance()` returns a report rather than asserting.

It arrives with the bundle CI already downloads — but a harness fix only reaches this repo when a **new bundle is published**, since the build resolves the latest published release rather than a pinned version.

## CI

`.github/workflows/build.yml` downloads the latest published SDK bundle from
`speculor-sdk-dist`, builds the plugins on Windows + Linux, and runs `ctest`.
The SDK's release workflow starts it on `main` once a new bundle is published,
so a break the new SDK brings shows on release day. `shape-drift.yml` converts
tar1090's aircraft shapes again every Monday and fails when the committed
`aircraft_shapes.h` differs.
