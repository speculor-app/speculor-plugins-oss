# One conformance test per plugin, so a failure names the plugin rather than
# reporting that "the plugin tests" broke.
#
# Which plugins exist depends on the release gate in the root CMakeLists, so the
# list is filtered by if(TARGET) instead of being hardcoded — a held-back plugin
# should drop out of the test list, not fail the configure.

if(MSVC)
    add_compile_definitions(_CRT_SECURE_NO_WARNINGS)
endif()

set(_candidates
    vibe_bgs
    subsense_bgs
    rtl_sdr
    nesdr
    kraken_sdr
    adsb_display
)

set(_present "")
foreach(_p ${_candidates})
    if(TARGET ${_p})
        list(APPEND _present ${_p})
    endif()
endforeach()

if(NOT _present)
    message(STATUS "[tests] no plugin targets built — skipping conformance tests")
    return()
endif()

spc_add_plugin_test(spc_plugin_conformance
    SOURCES conformance_runner.cpp
    PLUGINS ${_present}
)
# Lends a GPU plugin the machine's device, as the engine does.
spc_enable_gpu(spc_plugin_conformance)

foreach(_p ${_present})
    add_test(NAME conformance.${_p}
             COMMAND spc_plugin_conformance $<TARGET_FILE:${_p}>)
    # The SDK bundle's shared libraries sit beside the plugins rather than on
    # the loader path, and a plugin that cannot resolve them looks identical to
    # one that fails to export a vtable.
    set_tests_properties(conformance.${_p} PROPERTIES TIMEOUT 120)
endforeach()

message(STATUS "[tests] conformance registered for: ${_present}")

# ── behavioural: background subtraction ──────────────────────────────
# Only the BGS plugins share an input/output contract specific enough to assert
# against — image in, foreground mask out. The SDR sources need hardware and
# adsb_display needs a populated track table, so both are covered elsewhere.
set(_bgs "")
foreach(_p vibe_bgs subsense_bgs)
    if(TARGET ${_p})
        list(APPEND _bgs ${_p})
    endif()
endforeach()

if(_bgs)
    spc_add_plugin_test(spc_bgs_behaviour
        SOURCES bgs_behaviour_runner.cpp
        PLUGINS ${_bgs}
    )
    foreach(_p ${_bgs})
        add_test(NAME behaviour.${_p}
                 COMMAND spc_bgs_behaviour $<TARGET_FILE:${_p}>)
        # Slower than conformance: each case settles the model over ~180 frames.
        set_tests_properties(behaviour.${_p} PROPERTIES TIMEOUT 300)
    endforeach()
    message(STATUS "[tests] behaviour registered for: ${_bgs}")
endif()

# ── subsense_bgs: its descriptor, its frame formats, its masks everywhere ─
if(TARGET subsense_bgs)
    spc_add_plugin_test(spc_subsense_bgs_tests
        SOURCES subsense_bgs_runner.cpp
        PLUGINS subsense_bgs
    )
    add_test(NAME behaviour.subsense_bgs_model
             COMMAND spc_subsense_bgs_tests $<TARGET_FILE:subsense_bgs>)
    set_tests_properties(behaviour.subsense_bgs_model PROPERTIES TIMEOUT 120)
endif()

# SKIPs (exit 0) without a Vulkan device.
if(TARGET subsense_bgs AND SPC_VULKAN_FOUND)
    spc_add_plugin_test(spc_subsense_bgs_gpu_tests
        SOURCES subsense_bgs_gpu_runner.cpp display_gpu_harness.cpp
        PLUGINS subsense_bgs
    )
    spc_enable_gpu(spc_subsense_bgs_gpu_tests)
    add_test(NAME behaviour.subsense_bgs_gpu
             COMMAND spc_subsense_bgs_gpu_tests $<TARGET_FILE:subsense_bgs>)
    set_tests_properties(behaviour.subsense_bgs_gpu PROPERTIES TIMEOUT 120)
endif()

# ── vibe_bgs: its sample count and the frames it reads ───────────────
if(TARGET vibe_bgs)
    spc_add_plugin_test(spc_vibe_bgs_tests
        SOURCES vibe_bgs_runner.cpp
        PLUGINS vibe_bgs
    )
    add_test(NAME behaviour.vibe_bgs_model
             COMMAND spc_vibe_bgs_tests $<TARGET_FILE:vibe_bgs>)
    set_tests_properties(behaviour.vibe_bgs_model PROPERTIES TIMEOUT 120)

    # the ViBe model itself, compiled in as the plugin compiles it
    spc_add_plugin_test(spc_vibe_model_tests
        SOURCES vibe_model_runner.cpp ${SPC_OSS_COMMON_DIR}/bgs/vibe/Vibe.cpp
        PLUGINS vibe_bgs
    )
    target_include_directories(spc_vibe_model_tests PRIVATE ${SPC_OSS_COMMON_DIR})
    target_link_libraries(spc_vibe_model_tests PRIVATE SpeculorSDK::spclib)
    if(NOT MSVC)
        find_package(TBB QUIET)
        if(TARGET TBB::tbb)
            target_link_libraries(spc_vibe_model_tests PRIVATE TBB::tbb)
        else()
            target_link_libraries(spc_vibe_model_tests PRIVATE tbb)
        endif()
    endif()
    add_test(NAME model.vibe COMMAND spc_vibe_model_tests)
    set_tests_properties(model.vibe PROPERTIES TIMEOUT 120)
endif()

# SKIPs (exit 0) without a Vulkan device.
if(TARGET vibe_bgs AND SPC_VULKAN_FOUND)
    spc_add_plugin_test(spc_vibe_bgs_gpu_tests
        SOURCES vibe_bgs_gpu_runner.cpp display_gpu_harness.cpp
        PLUGINS vibe_bgs
    )
    spc_enable_gpu(spc_vibe_bgs_gpu_tests)
    add_test(NAME behaviour.vibe_bgs_gpu
             COMMAND spc_vibe_bgs_gpu_tests $<TARGET_FILE:vibe_bgs>)
    set_tests_properties(behaviour.vibe_bgs_gpu PROPERTIES TIMEOUT 120)
endif()

# ── no-hardware paths: SDR sources ───────────────────────────────────
# CI has no radio, but the paths worth covering do not need one: scanning with
# nothing attached, starting with no device selected, and the shutdown sequence
# — which is where the librtlsdr heap corruption and the unbounded-stop bugs
# both lived.
set(_sdr "")
foreach(_p rtl_sdr nesdr kraken_sdr)
    if(TARGET ${_p})
        list(APPEND _sdr ${_p})
    endif()
endforeach()

if(_sdr)
    spc_add_plugin_test(spc_sdr_nohardware
        SOURCES sdr_nohardware_runner.cpp
        PLUGINS ${_sdr}
    )
    foreach(_p ${_sdr})
        add_test(NAME nohardware.${_p}
                 COMMAND spc_sdr_nohardware $<TARGET_FILE:${_p}>)
        set_tests_properties(nohardware.${_p} PROPERTIES TIMEOUT 120)
    endforeach()
    message(STATUS "[tests] no-hardware registered for: ${_sdr}")
endif()

# ── RTL-SDR sources streaming from a stand-in librtlsdr ──────────────
# fake_rtlsdr is linked into the test as rtlsdr.dll / librtlsdr.so.2, so the
# plugin's load of librtlsdr by name finds it already loaded. The tests share a
# folder of their own with it, away from the real rtlsdr.dll and the other tests.
# An empty librtlsdr.so.0 there ends the search for that name, which the plugin
# tries first, before a real one of the machine's.
set(_rtl "")
foreach(_p rtl_sdr nesdr)
    if(TARGET ${_p})
        list(APPEND _rtl ${_p})
    endif()
endforeach()

if(_rtl OR TARGET kraken_sdr)
    set(_fake_dir ${CMAKE_CURRENT_BINARY_DIR}/fake_rtlsdr)
    add_library(fake_rtlsdr SHARED fake_rtlsdr.cpp)
    target_compile_definitions(fake_rtlsdr PRIVATE FAKE_RTLSDR_BUILD)
    set_target_properties(fake_rtlsdr PROPERTIES
        OUTPUT_NAME rtlsdr
        SOVERSION 2
        RUNTIME_OUTPUT_DIRECTORY ${_fake_dir}
        LIBRARY_OUTPUT_DIRECTORY ${_fake_dir}
    )
    file(WRITE ${_fake_dir}/librtlsdr.so.0 "")
    set(_fake_env ENVIRONMENT_MODIFICATION "LD_LIBRARY_PATH=path_list_prepend:${_fake_dir}")
endif()

if(_rtl)
    spc_add_plugin_test(spc_sdr_stream
        SOURCES rtl_sdr_stream_runner.cpp
        PLUGINS ${_rtl}
    )
    target_link_libraries(spc_sdr_stream PRIVATE fake_rtlsdr)
    set_target_properties(spc_sdr_stream PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${_fake_dir})
    foreach(_p ${_rtl})
        add_test(NAME stream.${_p} COMMAND spc_sdr_stream $<TARGET_FILE:${_p}>)
        set_tests_properties(stream.${_p} PROPERTIES TIMEOUT 120 ${_fake_env})
    endforeach()
    message(STATUS "[tests] stream registered for: ${_rtl}")
endif()

# the five receivers of a KrakenSDR, open at once
if(TARGET kraken_sdr)
    spc_add_plugin_test(spc_kraken_stream
        SOURCES kraken_sdr_stream_runner.cpp
        PLUGINS kraken_sdr
    )
    target_link_libraries(spc_kraken_stream PRIVATE fake_rtlsdr)
    set_target_properties(spc_kraken_stream PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${_fake_dir})
    add_test(NAME stream.kraken_sdr COMMAND spc_kraken_stream $<TARGET_FILE:kraken_sdr>)
    set_tests_properties(stream.kraken_sdr PROPERTIES TIMEOUT 120 ${_fake_env})
    spc_add_plugin_test(spc_kraken_revive
        SOURCES kraken_sdr_revive_runner.cpp
        PLUGINS kraken_sdr
    )
    target_link_libraries(spc_kraken_revive PRIVATE fake_rtlsdr)
    set_target_properties(spc_kraken_revive PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${_fake_dir})
    add_test(NAME revive.kraken_sdr COMMAND spc_kraken_revive $<TARGET_FILE:kraken_sdr>)
    set_tests_properties(revive.kraken_sdr PROPERTIES TIMEOUT 120 ${_fake_env})
    message(STATUS "[tests] stream registered for: kraken_sdr")
endif()

# ── nesdr: the per-model capability table ────────────────────────────
# What nesdr adds over rtl_sdr is entirely the gating — which controls are real
# on which NooElec board — and none of it needs a radio: the profile is picked
# by the Model parameter, and the contract shows up in a parameter's DISABLED
# flag and in the value that stands after a set. Three of the gates exist
# because the ungated call misbehaves rather than no-ops (offset tuning is
# routed to the bias tee on an R820T2, direct sampling reaches an unwired pin,
# a SMArTee's bias tee is not on the GPIO at all).
if(TARGET nesdr)
    spc_add_plugin_test(spc_nesdr_models
        SOURCES nesdr_models_runner.cpp
        PLUGINS nesdr
    )
    add_test(NAME models.nesdr COMMAND spc_nesdr_models $<TARGET_FILE:nesdr>)
    set_tests_properties(models.nesdr PROPERTIES TIMEOUT 120)
    message(STATUS "[tests] model-capability registered for: nesdr")
endif()

# ── adsb_display: the parts that survive without a display ───────────
# Rendering cannot be asserted headlessly, but the waypoints list is what a
# .speculor file stores and restores — a lossy round-trip loses user data
# silently. The rest is robustness against inputs the GUI really produces.
if(TARGET adsb_display)
    spc_add_plugin_test(spc_adsb_display_tests
        SOURCES adsb_display_runner.cpp
        PLUGINS adsb_display
    )
    add_test(NAME display.adsb_display
             COMMAND spc_adsb_display_tests $<TARGET_FILE:adsb_display>)
    set_tests_properties(display.adsb_display PROPERTIES TIMEOUT 120)
    message(STATUS "[tests] display registered for: adsb_display")

    # Where the map looks and what it draws there: the view's zoom and
    # radius, presses, drags and clicks, rings, tiles, the list.
    spc_add_plugin_test(spc_adsb_display_view_tests
        SOURCES adsb_display_view_runner.cpp
        PLUGINS adsb_display
    )
    add_test(NAME display.adsb_display_view
             COMMAND spc_adsb_display_view_tests $<TARGET_FILE:adsb_display>)
    set_tests_properties(display.adsb_display_view PROPERTIES TIMEOUT 120)
endif()

# ── adsb_display draws the same map on the GPU as on the CPU ──────────
# The same aircraft and receiver position to process() and record_gpu(): the
# frames must agree. SKIPs (exit 0) without a Vulkan device.
if(TARGET adsb_display AND SPC_VULKAN_FOUND)
    spc_add_plugin_test(spc_adsb_display_parity_tests
        SOURCES adsb_display_parity_runner.cpp display_gpu_harness.cpp
        PLUGINS adsb_display
    )
    spc_enable_gpu(spc_adsb_display_parity_tests)
    add_test(NAME display.adsb_display_parity
             COMMAND spc_adsb_display_parity_tests $<TARGET_FILE:adsb_display>)
    set_tests_properties(display.adsb_display_parity PROPERTIES TIMEOUT 180)
    message(STATUS "[tests] display registered for: adsb_display_parity")
endif()

# On Windows a test only finds the libraries the plugins need (the SDK's, the
# app's, the vendor DLLs beside a bundle) when their folders are on PATH: the
# engine adds them with AddDllDirectory, a test calling LoadLibrary cannot, and
# a missing one stalls on a system error dialog until the test times out. The
# same folders speculor-plugins' tests use: the one that holds the plugins
# folder, and each plugin's vendor folder. POSIX finds them through the RPATH
# spc_add_plugin bakes in.
if(WIN32)
    get_filename_component(_spc_runtime_dir "${SPC_PLUGIN_OUTPUT_DIR}" DIRECTORY)
    set(_spc_dll_dirs "${_spc_runtime_dir}")
    foreach(_p ${_present})
        get_target_property(_spc_outdir ${_p} LIBRARY_OUTPUT_DIRECTORY)
        if(_spc_outdir)
            list(APPEND _spc_dll_dirs "${_spc_outdir}/vendor")
        endif()
    endforeach()
    list(REMOVE_DUPLICATES _spc_dll_dirs)
    set(_spc_dll_path_ops "")
    foreach(_d ${_spc_dll_dirs})
        file(TO_NATIVE_PATH "${_d}" _d_native)
        list(APPEND _spc_dll_path_ops "PATH=path_list_prepend:${_d_native}")
    endforeach()
    get_property(_spc_tests DIRECTORY PROPERTY TESTS)
    foreach(_t ${_spc_tests})
        set_tests_properties(${_t} PROPERTIES ENVIRONMENT_MODIFICATION "${_spc_dll_path_ops}")
    endforeach()
endif()
