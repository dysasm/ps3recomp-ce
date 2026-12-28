# ---------------------------------------------------------------------------
# Tests
# ---------------------------------------------------------------------------
if(PS3RECOMP_BUILD_TESTS)
    include(CTest)
    # sync_stress is written directly against the Win32 threading API
    # (WaitForMultipleObjects, joinable HANDLEs, Interlocked*, CRITICAL_SECTION).
    # Off Windows all of that comes from runtime/platform/win32_compat.h, so
    # the suite runs everywhere -- and is the arm64 memory-model regression
    # net for the lv2 sync primitives.
    add_subdirectory(tests/sync_stress)
    # cellFiber switches contexts with Windows fibers on Windows and ucontext
    # everywhere else. Apple deprecated the ucontext routines and gates both
    # them and the shape of ucontext_t on _XOPEN_SOURCE, so whether that path
    # works on arm64 is a question to answer rather than assume.
    add_subdirectory(tests/fiber_switch)
    # The AArch64 switch as a standalone unit: a two-sided ABI probe, the
    # guard-page layout, thread pinning and the fail-closed invariants. It
    # compiles the backend itself, so it runs whether or not the runtime
    # selects it -- Apple arm64 is the only host its assembly implements.
    if(_ps3_fiber_arm64)
        add_subdirectory(tests/host_fiber)
    endif()
    # Syscall 14's address/flags classification as a plain unit test: the
    # check is pure, so the test links one runtime translation unit
    # (lv2_lock_line.c) and nothing else.
    add_subdirectory(tests/syscalls)
    # cellVdec through its guest API: the callback-only decoder always, and
    # real H.264 / MPEG-2 decode when FFmpeg is on (libs/codec/tests).
    add_subdirectory(libs/codec/tests)
    # cellGcm's FIFO walker without a backend: where GET_REPORT writes for
    # each report DMA context. Links the runtime like the POSIX host below.
    if(UNIX)
        add_subdirectory(tests/gcm_reports)
        # The per-call tile and zcull log lines, gated on PS3_VERBOSE.
        add_subdirectory(tests/gcm_tile_log)
        # The same walker's JUMP decode: the old and the new form.
        add_subdirectory(tests/gcm_fifo_jump)
    endif()
    # The guest write watch (default off) on synthetic guest memory.
    add_executable(test_vm_write_watch tests/test_vm_write_watch.c runtime/memory/vm_watch.c)
    target_include_directories(test_vm_write_watch PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include")
    if(WIN32)
        # The Windows watch path commits reserved pages (vm_commit_reserved):
        # the fork's stand-in commits everything, as for the SPU tests.
        target_sources(test_vm_write_watch PRIVATE runtime/spu/tests/fork_runtime_standins.c)
    endif()
    if(NOT WIN32)
        target_link_libraries(test_vm_write_watch PRIVATE Threads::Threads)
    endif()
    add_test(NAME vm_write_watch COMMAND test_vm_write_watch)
    add_test(NAME vm_write_watch_off COMMAND test_vm_write_watch off)
    add_test(NAME vm_write_watch_strict COMMAND test_vm_write_watch strict)
    set_tests_properties(vm_write_watch vm_write_watch_off vm_write_watch_strict PROPERTIES TIMEOUT 60)
    set_tests_properties(vm_write_watch_strict PROPERTIES WILL_FAIL TRUE)
    # The SPU halt's longjmp, plain and in a Control Flow Guard image, where
    # a cleared frame is a fail-fast.
    if(MSVC AND CMAKE_SIZEOF_VOID_P EQUAL 8)
        add_executable(test_cfg_longjmp runtime/spu/tests/test_cfg_longjmp.c)
        add_executable(test_cfg_longjmp_guard runtime/spu/tests/test_cfg_longjmp.c)
        foreach(_t test_cfg_longjmp test_cfg_longjmp_guard)
            target_include_directories(${_t} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/runtime/spu")
        endforeach()
        target_compile_options(test_cfg_longjmp_guard PRIVATE /guard:cf)
        target_link_options(test_cfg_longjmp_guard PRIVATE /guard:cf)
        add_test(NAME cfg_longjmp COMMAND test_cfg_longjmp)
        add_test(NAME cfg_longjmp_guard COMMAND test_cfg_longjmp_guard)
    endif()
    # Preservation sessions (copy on first write) of the write watch.
    add_executable(test_vm_preserve tests/test_vm_preserve.c runtime/memory/vm_watch.c)
    target_include_directories(test_vm_preserve PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include")
    if(NOT WIN32)
        target_link_libraries(test_vm_preserve PRIVATE Threads::Threads)
    endif()
    add_test(NAME vm_preserve COMMAND test_vm_preserve)
    set_tests_properties(vm_preserve PROPERTIES TIMEOUT 60)
    # Unarming freed blocks restores write access and clears watch state.
    add_executable(test_vm_watch_unarm tests/test_vm_watch_unarm.c runtime/platform/vm_watch.c)
    target_include_directories(test_vm_watch_unarm PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include")
    add_test(NAME vm_watch_unarm COMMAND test_vm_watch_unarm)
    set_tests_properties(vm_watch_unarm PROPERTIES TIMEOUT 60)
    # sys_memory_allocate's room check on sizes that carry past 4 GB.
    add_executable(test_sys_memory_wrap tests/test_sys_memory_wrap.c
        runtime/syscalls/sys_memory.c runtime/memory/vm_watch.c)
    target_include_directories(test_sys_memory_wrap PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include")
    if(WIN32)
        target_sources(test_sys_memory_wrap PRIVATE runtime/spu/tests/fork_runtime_standins.c)
    else()
        target_link_libraries(test_sys_memory_wrap PRIVATE Threads::Threads)
    endif()
    add_test(NAME sys_memory_wrap COMMAND test_sys_memory_wrap)
    # Each includes the one source it tests: cellAtrac's RIFF header walk on
    # chunk sizes near 4 GB (it never ended), the volume cellGame measures
    # free space on, and trophy unlocks across a read that fails.
    add_executable(test_atrac_riff libs/codec/tests/test_atrac_riff.c)
    add_executable(test_atrac_pad libs/codec/tests/test_atrac_pad.c)
    add_executable(test_game_space_root libs/system/tests/test_game_space_root.c)
    add_executable(test_savedata_hdd0_backup libs/system/tests/test_savedata_hdd0_backup.c)
    add_executable(test_msgdialog_host
        libs/system/tests/test_msgdialog_host.c
        libs/system/cellMsgDialog.c
        libs/system/cellSysutil.c)
    if(NOT WIN32)
        target_sources(test_msgdialog_host PRIVATE runtime/platform/win32_compat.c)
        target_compile_definitions(test_msgdialog_host PRIVATE _GNU_SOURCE)
        target_link_libraries(test_msgdialog_host PRIVATE Threads::Threads)
    endif()
    add_executable(test_trophy_unlocks libs/network/tests/test_trophy_unlocks.c)
    foreach(_t atrac_riff atrac_pad game_space_root savedata_hdd0_backup msgdialog_host trophy_unlocks)
        target_include_directories(test_${_t} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include")
        add_test(NAME ${_t} COMMAND test_${_t})
    endforeach()
    set_tests_properties(sys_memory_wrap atrac_riff atrac_pad game_space_root savedata_hdd0_backup msgdialog_host trophy_unlocks PROPERTIES TIMEOUT 60)
    # /dev_bdvd is read-only in the PPU cellFs handlers, the cellFs library and
    # the lv2 syscalls, with the error codes RPCS3 gives.
    add_executable(test_fs_disc tests/test_fs_disc.cpp tests/test_fs_disc_lib.c runtime/syscalls/sys_fs.c
        runtime/platform/ps3_dev_flash.c)
    # ppu_fs.cpp takes ppu_context from the header a port's lifter writes.
    file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/fs_disc/ppu_recomp.h" "#include \"runtime/ppu/ppu_context.h\"\n")
    target_include_directories(test_fs_disc PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/fs_disc" "${CMAKE_CURRENT_SOURCE_DIR}"
        "${CMAKE_CURRENT_SOURCE_DIR}/include" "${CMAKE_CURRENT_SOURCE_DIR}/runtime/ppu")
    if(NOT WIN32)
        target_sources(test_fs_disc PRIVATE runtime/platform/win32_compat.c)
        target_compile_definitions(test_fs_disc PRIVATE _GNU_SOURCE)
        target_link_libraries(test_fs_disc PRIVATE Threads::Threads)
    endif()
    add_test(NAME fs_disc COMMAND test_fs_disc)
    set_tests_properties(fs_disc PROPERTIES TIMEOUT 60)
    # PS3RECOMP_TRACE (include/ps3emu/ps3_trace.h): synthetic threads through
    # the API; the Python driver loads the JSON and checks that spans nest.
    add_executable(test_frame_trace tests/test_frame_trace.c)
    target_include_directories(test_frame_trace PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include")
    if(TARGET Threads::Threads)
        target_link_libraries(test_frame_trace PRIVATE Threads::Threads)
    endif()
    find_package(Python3 3.10 COMPONENTS Interpreter QUIET)
    if(Python3_Interpreter_FOUND)
        add_test(NAME frame_trace
            COMMAND "${Python3_EXECUTABLE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_frame_trace.py"
                $<TARGET_FILE:test_frame_trace>)
        set_tests_properties(frame_trace PROPERTIES TIMEOUT 120)
    endif()
    # PS3_LOG_FIRST, the saturating counter behind the "first n times" log lines.
    add_executable(test_log_first tests/test_log_first.c)
    target_include_directories(test_log_first PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include")
    add_test(NAME log_first COMMAND test_log_first)
    # PS3_CLOCK_STEP_CAP's arithmetic (runtime/syscalls/clock_step_cap.h): the
    # step limit, the 2% creep, the 250 ms bound and the off path, driven with
    # made-up host times. And the cap-on path's lock discipline: the test also
    # compiles sys_timer.c in with the host clock faked, so it needs the
    # runtime's include dir.
    add_executable(test_clock_step_cap tests/test_clock_step_cap.c runtime/platform/env_cache.c)
    target_include_directories(test_clock_step_cap PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include")
    if(NOT WIN32)
        find_package(Threads REQUIRED)
        target_link_libraries(test_clock_step_cap PRIVATE Threads::Threads)
    endif()
    add_test(NAME clock_step_cap COMMAND test_clock_step_cap)

    # ps3_fma / ps3_fmaf (runtime/ppu/ps3_fma.h) against the CPU's FMA instruction, bit for bit. The test calls the
    # integer functions directly (-mno-fma keeps the platform path off hardware FMA too); skips itself on a CPU without FMA.
    if(NOT MSVC AND CMAKE_SYSTEM_PROCESSOR MATCHES "x86_64|AMD64")
        add_executable(test_ps3_fma tests/test_ps3_fma.c)
        target_include_directories(test_ps3_fma PRIVATE runtime/ppu)
        target_compile_options(test_ps3_fma PRIVATE -UNDEBUG -mno-fma -ffp-contract=off)
        if(NOT WIN32)
            target_link_libraries(test_ps3_fma PRIVATE m)
        endif()
        add_test(NAME ps3_fma COMMAND test_ps3_fma)
        set_tests_properties(ps3_fma PROPERTIES TIMEOUT 120)
    endif()

    if(NOT WIN32)
        # The vector single-precision ops against the exact per-lane references.
        add_executable(test_spu_float_exact
            runtime/spu/tests/test_spu_float_exact.c)
        target_include_directories(test_spu_float_exact PRIVATE include runtime/spu)
        target_compile_options(test_spu_float_exact PRIVATE -UNDEBUG)
        target_link_libraries(test_spu_float_exact PRIVATE m)
        add_test(NAME spu_float_exact COMMAND test_spu_float_exact)
        set_tests_properties(spu_float_exact PROPERTIES TIMEOUT 300)
        # The vector forms against the scalar per-lane forms, directly.
        add_executable(test_spu_float_vector_scalar
            runtime/spu/tests/test_spu_float_vector_scalar.c)
        target_include_directories(test_spu_float_vector_scalar PRIVATE include runtime/spu)
        target_compile_options(test_spu_float_vector_scalar PRIVATE -UNDEBUG)
        target_link_libraries(test_spu_float_vector_scalar PRIVATE m)
        add_test(NAME spu_float_vector_scalar COMMAND test_spu_float_vector_scalar 4)
        set_tests_properties(spu_float_vector_scalar PROPERTIES TIMEOUT 300)
        # On x86 both take the ISA the runtime and lifted code are built for, so the SSE4.1
        # vector form is the one under test; no contraction, as in the runtime.
        if(PS3RECOMP_HAS_MSSE41)
            target_compile_options(test_spu_float_exact PRIVATE -msse4.1 -ffp-contract=off)
            target_compile_options(test_spu_float_vector_scalar PRIVATE -msse4.1 -ffp-contract=off)
        endif()

        # The interpreter's op/immediate decode at the opcode-width and
        # immediate-form boundaries, against ISA-layout encodings.
        add_executable(test_spu_decode
            runtime/spu/tests/test_spu_decode.c)
        target_include_directories(test_spu_decode PRIVATE include runtime/spu)
        target_compile_options(test_spu_decode PRIVATE -UNDEBUG)
        target_link_libraries(test_spu_decode PRIVATE m)
        add_test(NAME spu_decode COMMAND test_spu_decode)
        set_tests_properties(spu_decode PROPERTIES TIMEOUT 30)

        # Numeric edge cases of the conversion, double-extension and estimate
        # helpers (cflts/cfltu, fesd/frds, fi/frest).
        add_executable(test_spu_numeric_semantics
            runtime/spu/tests/test_spu_numeric_semantics.c)
        target_include_directories(test_spu_numeric_semantics PRIVATE include runtime/spu)
        target_compile_options(test_spu_numeric_semantics PRIVATE -UNDEBUG)
        target_link_libraries(test_spu_numeric_semantics PRIVATE m)
        add_test(NAME spu_numeric_semantics COMMAND test_spu_numeric_semantics)
        set_tests_properties(spu_numeric_semantics PROPERTIES TIMEOUT 30)

        # fi and cflts (NEON on ARM64) against their scalar references, in the
        # default FPCR and under round-toward-zero plus flush-to-zero.
        add_executable(test_spu_fi_cflts_neon
            runtime/spu/tests/test_spu_fi_cflts_neon.c)
        target_include_directories(test_spu_fi_cflts_neon PRIVATE include runtime/spu)
        target_compile_options(test_spu_fi_cflts_neon PRIVATE -UNDEBUG)
        target_link_libraries(test_spu_fi_cflts_neon PRIVATE m)
        add_test(NAME spu_fi_cflts_neon COMMAND test_spu_fi_cflts_neon)
        set_tests_properties(spu_fi_cflts_neon PROPERTIES TIMEOUT 300)

        add_executable(test_spu_lockline_wait
            runtime/spu/tests/test_spu_lockline_wait.c)
        target_include_directories(test_spu_lockline_wait PRIVATE include)
        target_compile_options(test_spu_lockline_wait PRIVATE -UNDEBUG)
        target_link_libraries(test_spu_lockline_wait PRIVATE Threads::Threads)
        add_test(NAME spu_lockline_wait COMMAND test_spu_lockline_wait)
        set_tests_properties(spu_lockline_wait PROPERTIES TIMEOUT 15)

    endif()
    add_executable(test_d3d12_frame_textures libs/video/tests/test_d3d12_frame_textures.c)
    add_test(NAME d3d12_frame_textures COMMAND test_d3d12_frame_textures)
    add_executable(test_d3d12_mip_plan
        libs/video/tests/test_d3d12_mip_plan.c libs/video/rsx_texture_layout.c)
    target_include_directories(test_d3d12_mip_plan PRIVATE include)
    add_test(NAME d3d12_mip_plan COMMAND test_d3d12_mip_plan)

    add_executable(test_rsx_present_policy tests/test_rsx_present_policy.c)
    target_include_directories(test_rsx_present_policy PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/libs/video")
    add_test(NAME rsx_present_policy COMMAND test_rsx_present_policy)

    add_executable(test_rsx_gpu_wait tests/test_rsx_gpu_wait.c)
    target_include_directories(test_rsx_gpu_wait PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/libs/video")
    add_test(NAME rsx_gpu_wait COMMAND test_rsx_gpu_wait)
    add_executable(test_rsx_fence_wait tests/test_rsx_fence_wait.c)
    target_include_directories(test_rsx_fence_wait PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/libs/video")
    add_test(NAME rsx_fence_wait COMMAND test_rsx_fence_wait)
    # The D3D12 engine's fence wait loop (libs/video/rsx_d3d12_fence_wait.h)
    # against a fake fence: stale wakes, slow and removed devices.
    add_executable(test_d3d12_fence_wait libs/video/tests/test_d3d12_fence_wait.c)
    add_test(NAME d3d12_fence_wait COMMAND test_d3d12_fence_wait)
    add_executable(test_rsx_point_sprite libs/video/tests/test_rsx_point_sprite.c)
    if(NOT MSVC)
        target_compile_options(test_rsx_point_sprite PRIVATE -UNDEBUG)
    else()
        target_compile_options(test_rsx_point_sprite PRIVATE /UNDEBUG)
    endif()
    add_test(NAME rsx_point_sprite COMMAND test_rsx_point_sprite)
    # The GameController-profile -> PS3 pad mapping against the state cellPad
    # hands the guest: pure C, no SDL and no device.
    add_executable(test_pad_gc_map
        libs/input/tests/test_pad_gc_map.c
        libs/input/pad_gc_map.c)
    target_include_directories(test_pad_gc_map PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
        "${CMAKE_CURRENT_SOURCE_DIR}/libs/input")
    if(NOT MSVC)
        target_compile_options(test_pad_gc_map PRIVATE -UNDEBUG)
    endif()
    if(NOT WIN32)
        target_link_libraries(test_pad_gc_map PRIVATE m)
    endif()
    add_test(NAME pad_gc_map COMMAND test_pad_gc_map)

    # vmx_fmaf (fused multiply-add without a libm call per lane) against fmaf.
    # Without -mfma it takes the double-rounding path; with it, the builtin.
    add_executable(test_vmx_fmaf tests/test_vmx_fmaf.c)
    target_compile_options(test_vmx_fmaf PRIVATE -UNDEBUG)
    if(NOT MSVC AND CMAKE_SYSTEM_PROCESSOR MATCHES "x86_64|AMD64")
        target_compile_options(test_vmx_fmaf PRIVATE -mno-fma)
    endif()
    if(NOT WIN32)
        target_link_libraries(test_vmx_fmaf PRIVATE m)
    endif()
    add_test(NAME vmx_fmaf COMMAND test_vmx_fmaf)
    set_tests_properties(vmx_fmaf PROPERTIES TIMEOUT 120)

    # SSE2 VMX saturating multiply-accumulate, saturating add/sub, and packed
    # integer compares against an independent wide-integer oracle (SIMD & scalar).
    add_executable(test_vmx_msum_sat tests/test_vmx_msum_sat.c)
    target_compile_options(test_vmx_msum_sat PRIVATE -UNDEBUG)
    add_test(NAME vmx_msum_sat COMMAND test_vmx_msum_sat)
    add_executable(test_vmx_msum_sat_scalar tests/test_vmx_msum_sat.c)
    target_compile_definitions(test_vmx_msum_sat_scalar PRIVATE PPU_VMX_FORCE_SCALAR=1)
    target_compile_options(test_vmx_msum_sat_scalar PRIVATE -UNDEBUG)
    add_test(NAME vmx_msum_sat_scalar COMMAND test_vmx_msum_sat_scalar)

    # Current colors are explicit shader inputs even when they equal the
    # hardware default; exercise both compact fetch entry points without a GPU.
    add_executable(test_vertex_current_color
        libs/video/tests/test_vertex_current_color.c
        libs/video/rsx_vertex_compact.c
        libs/video/rsx_dispatch.c)
    target_include_directories(test_vertex_current_color PRIVATE include libs/video)
    add_test(NAME vertex_current_color COMMAND test_vertex_current_color)

    # The dispatcher's bulk upload entries against one method at a time.
    add_executable(test_rsx_upload_runs
        libs/video/tests/test_rsx_upload_runs.c
        libs/video/rsx_dispatch.c)
    target_include_directories(test_rsx_upload_runs PRIVATE include libs/video)
    add_test(NAME rsx_upload_runs COMMAND test_rsx_upload_runs)

    # cellAudio's mixer pacing decision (libs/audio/audio_pace.h) against a
    # simulated clock and device queue: pure, so no runtime and no host audio.
    # The pacing is POSIX-only (WASAPI is untouched) and so is the test's clock.
    if(NOT WIN32)
        add_executable(test_audio_pace libs/audio/tests/test_audio_pace.c)
        add_test(NAME audio_pace COMMAND test_audio_pace)
    endif()
    # A cellAudio port's level: what cellAudioSetPortLevel and INITLEVEL answer
    # and how loud the mix then is, as measured in RPCS3.
    if(WIN32)
        add_executable(test_audio_port_level libs/audio/tests/test_audio_port_level.c runtime/platform/env_cache.c)
        target_include_directories(test_audio_port_level PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include")
        target_link_libraries(test_audio_port_level PRIVATE ole32 winmm)
        add_test(NAME audio_port_level COMMAND test_audio_port_level)
        set_tests_properties(audio_port_level PROPERTIES TIMEOUT 60)
    endif()
    # cellAudio's stereo output stage (libs/audio/audio_stereo.h): the 7.1
    # downmix's coefficients and the output limiter on synthetic signals.
    add_executable(test_audio_stereo libs/audio/tests/test_audio_stereo.c)
    if(NOT MSVC)
        target_link_libraries(test_audio_stereo PRIVATE m)
    endif()
    add_test(NAME audio_stereo COMMAND test_audio_stereo)
    # The clock GET_REPORT stamps reports with, and its drain-time scale.
    add_executable(test_gcm_report_clock libs/video/tests/test_gcm_report_clock.c)
    target_include_directories(test_gcm_report_clock PRIVATE include libs/video)
    if(NOT MSVC)
        target_link_libraries(test_gcm_report_clock PRIVATE m)
    endif()
    add_test(NAME gcm_report_clock COMMAND test_gcm_report_clock)
    # The present thread's clock, which the backends use on every platform.
    add_executable(test_present_thread_now libs/video/tests/test_present_thread_now.c)
    target_include_directories(test_present_thread_now PRIVATE include libs/video)
    add_test(NAME present_thread_now COMMAND test_present_thread_now)
    # BC1-3 decoded on the CPU, for a GPU without BC textures (the Vulkan
    # engine's fallback, libs/video/rsx_bc_decode.h).
    add_executable(test_bc_decode libs/video/tests/test_bc_decode.c)
    target_include_directories(test_bc_decode PRIVATE libs/video)
    add_test(NAME bc_decode COMMAND test_bc_decode)
    if(NOT WIN32)
        # The host audio SPSC ring: one producer and one consumer thread, so
        # this is the memory-model net for what a real-time audio callback
        # reads. pthreads and sched_yield(), hence POSIX only.
        add_executable(test_audio_ring_spsc
            libs/audio/tests/test_audio_ring_spsc.c)
        target_link_libraries(test_audio_ring_spsc PRIVATE Threads::Threads)
        add_test(NAME audio_ring_spsc COMMAND test_audio_ring_spsc)
        set_tests_properties(audio_ring_spsc PROPERTIES TIMEOUT 120)
    endif()


    find_package(Python3 3.10 COMPONENTS Interpreter QUIET)
    if(Python3_Interpreter_FOUND)
        add_test(NAME ppu_hle_toc
            COMMAND "${Python3_EXECUTABLE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tools/test_ppu_hle_toc.py")
        add_test(NAME ppu_hle_prx_stack_args
            COMMAND "${Python3_EXECUTABLE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tools/test_ppu_hle_prx_stack_args.py")
        add_test(NAME ppu_function_splice
            COMMAND "${Python3_EXECUTABLE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tools/test_ppu_function_splice.py")
        add_test(NAME check_public_tree
            COMMAND "${Python3_EXECUTABLE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tools/test_check_public_tree.py")
        add_test(NAME fetch_sdk_pins
            COMMAND "${Python3_EXECUTABLE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tools/test_fetch_sdk_pins.py")
        add_test(NAME spinlock_word_width
            COMMAND "${Python3_EXECUTABLE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tools/test_spinlock_word_width.py")
        add_test(NAME spurs_task_exit_code_initialize
            COMMAND "${Python3_EXECUTABLE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tools/test_spurs_task_exit_code_initialize.py")
        add_test(NAME spurs_taskset_size
            COMMAND "${Python3_EXECUTABLE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tools/test_spurs_taskset_size.py")
        add_test(NAME spu_sdcrz
            COMMAND "${Python3_EXECUTABLE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tools/test_spu_sdcrz.py")
        add_test(NAME spu_dma_repeat
            COMMAND "${Python3_EXECUTABLE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tools/test_spu_dma_repeat.py")
        add_test(NAME ppu_thread_syscall_slots
            COMMAND "${Python3_EXECUTABLE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tools/test_ppu_thread_syscall_slots.py")
        add_test(NAME spu_lifter_invalid_dp
            COMMAND "${Python3_EXECUTABLE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tools/test_spu_lifter_invalid_dp.py")
        add_test(NAME spu_lifter_cfl_scale
            COMMAND "${Python3_EXECUTABLE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tools/test_spu_lifter_cfl_scale.py")
        add_test(NAME ppu_fp_estimates
            COMMAND "${Python3_EXECUTABLE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tools/test_ppu_fp_estimates.py")
    endif()
    if(NOT WIN32)
        find_package(Python3 3.10 COMPONENTS Interpreter QUIET)
        if(Python3_Interpreter_FOUND)
            add_test(NAME spu_interpreter_mpyui
                COMMAND "${Python3_EXECUTABLE}"
                    "${CMAKE_CURRENT_SOURCE_DIR}/tools/test_spu_interpreter_mpyui.py")
            add_test(NAME spu_interpreter_double_arithmetic
                COMMAND "${Python3_EXECUTABLE}"
                    "${CMAKE_CURRENT_SOURCE_DIR}/tools/test_spu_interpreter_double_arithmetic.py")
            add_test(NAME spu_interpreter_rothmi
                COMMAND "${Python3_EXECUTABLE}"
                    "${CMAKE_CURRENT_SOURCE_DIR}/tools/test_spu_interpreter_rothmi.py")
            add_test(NAME spu_interpreter_xorbi
                COMMAND "${Python3_EXECUTABLE}"
                    "${CMAKE_CURRENT_SOURCE_DIR}/tools/test_spu_interpreter_xorbi.py")
            add_test(NAME ppu_ctr64
                COMMAND "${Python3_EXECUTABLE}"
                    "${CMAKE_CURRENT_SOURCE_DIR}/tools/test_ppu_ctr64.py")
            add_test(NAME spu_fnms_zero_extended
                COMMAND "${Python3_EXECUTABLE}"
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_spu_fnms_zero_extended.py")
        endif()
    endif()
    find_package(Python3 3.10 COMPONENTS Interpreter QUIET)
    if(Python3_Interpreter_FOUND)
        add_test(NAME loaded_image_memory
            COMMAND "${Python3_EXECUTABLE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tools/test_loaded_image_memory.py")
        add_test(NAME loader_memory_domain
            COMMAND "${Python3_EXECUTABLE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tools/test_loader_memory_domain.py")
        add_test(NAME mmapper_hle_heap
            COMMAND "${Python3_EXECUTABLE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tools/test_mmapper_hle_heap.py")
        add_test(NAME user_memory_domain
            COMMAND "${Python3_EXECUTABLE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tools/test_user_memory_domain.py")
    endif()
endif()
