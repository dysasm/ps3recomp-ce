# Vulkan backend bring-up smoke test (Linux and Windows): loader, optional
# window, pump, present and shutdown, twice, with no command stream.
if(PS3RECOMP_RSX_VULKAN)
    add_executable(test_vulkan_backend_smoke
        libs/video/tests/test_vulkan_backend_smoke.c
        runtime/host/host_stubs.c
    )
    target_link_libraries(test_vulkan_backend_smoke PRIVATE ps3recomp_runtime)
    if(NOT WIN32)
        target_link_libraries(test_vulkan_backend_smoke PRIVATE m)
    endif()
    target_include_directories(test_vulkan_backend_smoke PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/libs/video"
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
        "${PS3RECOMP_VULKAN_INCLUDE_DIR}"
    )
    set_target_properties(test_vulkan_backend_smoke PROPERTIES LINKER_LANGUAGE CXX)
endif()

# ---------------------------------------------------------------------------
# POSIX host harness
# ---------------------------------------------------------------------------
# Drives the cellGcm -> RSX -> backend bridge with no lifted game, so a backend
# can be brought up and regression-tested without a game binary or a recompiler
# run. Builds on any POSIX host: it picks Metal on Apple and the null backend's
# headless software path everywhere else, so Linux -- which has no real backend
# yet -- can still run the whole guest command stream end to end in CI.
if(UNIX)
    add_executable(ps3recomp_host
        runtime/host/host_posix.c
        runtime/host/host_stubs.c
    )
    target_link_libraries(ps3recomp_host PRIVATE ps3recomp_runtime)
    if(NOT WIN32)
        # glibc keeps the math functions in a separate library; MSVC does not.
        target_link_libraries(ps3recomp_host PRIVATE m)
    endif()
    target_include_directories(ps3recomp_host PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/libs/video"
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
    )
    # The runtime carries C++ (and, with translation on, spirv-cross), so the
    # C++ driver must do the final link or the standard library goes missing.
    set_target_properties(ps3recomp_host PROPERTIES LINKER_LANGUAGE CXX)

    # Frame replay: a capture (RSX_CAPTURE=...) played back through the draw
    # engine and the headless Metal backend with no game -- see rsx_replay.c.
    # (Linux: through the Vulkan draw engine.)
    if(ZLIB_FOUND AND (APPLE OR (CMAKE_SYSTEM_NAME STREQUAL "Linux" AND PS3RECOMP_RSX_VULKAN)))
        add_executable(rsx_replay
            runtime/host/rsx_replay.c
            runtime/host/host_stubs.c
        )
        target_link_libraries(rsx_replay PRIVATE ps3recomp_runtime)
        target_include_directories(rsx_replay PRIVATE
            "${CMAKE_CURRENT_SOURCE_DIR}/libs/video"
            "${CMAKE_CURRENT_SOURCE_DIR}/include"
        )
        set_target_properties(rsx_replay PROPERTIES LINKER_LANGUAGE CXX)
    endif()

    # Guest shader translation, decompilers -> HLSL -> MSL, with no GPU: the
    # regression net for the Metal backend's shader path on every platform.
    if(PS3RECOMP_MSL_TRANSLATION)
        add_executable(test_shader_msl
            libs/video/tests/test_shader_msl.c
            libs/video/rsx_shader_msl.cpp
            libs/video/rsx_vp_decompiler.c
            libs/video/rsx_fp_decompiler.c
        )
        target_include_directories(test_shader_msl PRIVATE
            "${CMAKE_CURRENT_SOURCE_DIR}/libs/video"
            "${CMAKE_CURRENT_SOURCE_DIR}/include"
        )
        target_link_libraries(test_shader_msl PRIVATE ps3recomp_msl_translation)

        # The polygon offset through the engine and the Metal backend on the
        # GPU; the guest programs need the translation above.
        if(APPLE)
            add_executable(test_metal_poly_offset
                libs/video/tests/test_metal_poly_offset.m
                libs/video/tests/metal_test_standins.c   # the fork's runtime hooks
                runtime/platform/env_cache.c
                libs/video/rsx_tiling.c
                libs/video/rsx_shader_msl.cpp
                libs/video/rsx_dispatch.c
                libs/video/rsx_vertex_compact.c
                libs/video/rsx_texture_layout.c
                libs/video/rsx_vp_decompiler.c
                libs/video/rsx_fp_decompiler.c
            )
            set_source_files_properties(
                "${CMAKE_CURRENT_SOURCE_DIR}/libs/video/tests/test_metal_poly_offset.m"
                PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
            target_include_directories(test_metal_poly_offset PRIVATE
                "${CMAKE_CURRENT_SOURCE_DIR}/libs/video"
                "${CMAKE_CURRENT_SOURCE_DIR}/include"
            )
            target_link_libraries(test_metal_poly_offset PRIVATE
                ps3recomp_msl_translation
                "-framework Metal" "-framework QuartzCore" "-framework AppKit")
            # Only what the engine and the backend reach; the rest of the
            # runtime is not linked in.
            target_link_options(test_metal_poly_offset PRIVATE "-Wl,-dead_strip")

            # SET_ZMIN_MAX_CONTROL's depth clamp, the same way.
            add_executable(test_metal_depth_clamp
                libs/video/tests/test_metal_depth_clamp.m
                libs/video/tests/metal_test_standins.c   # the fork's runtime hooks
                runtime/platform/env_cache.c
                libs/video/rsx_shader_msl.cpp
                libs/video/rsx_dispatch.c
                libs/video/rsx_vertex_compact.c
                libs/video/rsx_texture_layout.c
                libs/video/rsx_vp_decompiler.c
                libs/video/rsx_fp_decompiler.c
                libs/video/rsx_tiling.c
            )
            set_source_files_properties(
                "${CMAKE_CURRENT_SOURCE_DIR}/libs/video/tests/test_metal_depth_clamp.m"
                PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
            target_include_directories(test_metal_depth_clamp PRIVATE
                "${CMAKE_CURRENT_SOURCE_DIR}/libs/video"
                "${CMAKE_CURRENT_SOURCE_DIR}/include"
            )
            target_link_libraries(test_metal_depth_clamp PRIVATE
                ps3recomp_msl_translation
                "-framework Metal" "-framework QuartzCore" "-framework AppKit")
            target_link_options(test_metal_depth_clamp PRIVATE "-Wl,-dead_strip")

            # Point size (SET_POINT_SIZE, the output mask's point-size bit)
            # through the engine and the Metal backend: one point drawn, the
            # pixels it lit counted.
            add_executable(test_metal_point_size
                libs/video/tests/test_metal_point_size.m
                libs/video/tests/metal_test_standins.c   # the fork's runtime hooks
                runtime/platform/env_cache.c
                libs/video/rsx_shader_msl.cpp
                libs/video/rsx_dispatch.c
                libs/video/rsx_vertex_compact.c
                libs/video/rsx_texture_layout.c
                libs/video/rsx_vp_decompiler.c
                libs/video/rsx_fp_decompiler.c
                libs/video/rsx_tiling.c
            )
            set_source_files_properties(
                "${CMAKE_CURRENT_SOURCE_DIR}/libs/video/tests/test_metal_point_size.m"
                PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
            target_include_directories(test_metal_point_size PRIVATE
                "${CMAKE_CURRENT_SOURCE_DIR}/libs/video"
                "${CMAKE_CURRENT_SOURCE_DIR}/include"
            )
            target_link_libraries(test_metal_point_size PRIVATE
                ps3recomp_msl_translation
                "-framework Metal" "-framework QuartzCore" "-framework AppKit")
            target_link_options(test_metal_point_size PRIVATE "-Wl,-dead_strip")

            # SET_TRANSFORM_BRANCH_BITS read by the vertex program at run
            # time, the same way.
            add_executable(test_metal_vp_branch_bits
                libs/video/tests/test_metal_vp_branch_bits.m
                libs/video/tests/metal_test_standins.c   # the fork's runtime hooks
                runtime/platform/env_cache.c
                libs/video/rsx_shader_msl.cpp
                libs/video/rsx_dispatch.c
                libs/video/rsx_vertex_compact.c
                libs/video/rsx_texture_layout.c
                libs/video/rsx_vp_decompiler.c
                libs/video/rsx_fp_decompiler.c
                libs/video/rsx_tiling.c
            )
            set_source_files_properties(
                "${CMAKE_CURRENT_SOURCE_DIR}/libs/video/tests/test_metal_vp_branch_bits.m"
                PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
            target_include_directories(test_metal_vp_branch_bits PRIVATE
                "${CMAKE_CURRENT_SOURCE_DIR}/libs/video"
                "${CMAKE_CURRENT_SOURCE_DIR}/include"
            )
            target_link_libraries(test_metal_vp_branch_bits PRIVATE
                ps3recomp_msl_translation
                "-framework Metal" "-framework QuartzCore" "-framework AppKit")
            target_link_options(test_metal_vp_branch_bits PRIVATE "-Wl,-dead_strip")
        endif()
    endif()

    # The HLSL -> SPIR-V translation cache, memory and disk. Needs glslang
    # only, no GPU.
    if(PS3RECOMP_SPIRV_TRANSLATION)
        add_executable(test_shader_spirv
            libs/video/tests/test_shader_spirv.c
            libs/video/rsx_shader_spirv.cpp
        )
        target_include_directories(test_shader_spirv PRIVATE
            "${CMAKE_CURRENT_SOURCE_DIR}/libs/video"
            "${CMAKE_CURRENT_SOURCE_DIR}/include"
        )
        target_link_libraries(test_shader_spirv PRIVATE glslang::glslang glslang::SPIRV)
        if(TARGET glslang::glslang-default-resource-limits)
            target_link_libraries(test_shader_spirv PRIVATE
                glslang::glslang-default-resource-limits)
        endif()
        set_target_properties(test_shader_spirv PROPERTIES LINKER_LANGUAGE CXX)

        # Direct and read-back engine presents leave the same frame
        # (PS3RECOMP_VK_DIRECT_PRESENT). Needs a Vulkan device (lavapipe in
        # CI); skips without one.
        if(SDL2_FOUND)
            add_executable(test_vulkan_direct_present
                libs/video/tests/test_vulkan_direct_present.c
                libs/video/tests/metal_test_standins.c   # the fork's runtime hooks
                runtime/platform/env_cache.c
                libs/video/rsx_shader_spirv.cpp
                libs/video/rsx_draw_engine.c
                libs/video/rsx_dispatch.c
                libs/video/rsx_vertex_compact.c
                libs/video/rsx_vertex_fetch.c
                libs/video/rsx_texture_layout.c
                libs/video/rsx_vp_decompiler.c
                libs/video/rsx_fp_decompiler.c
                libs/video/rsx_tiling.c
            )
            set_source_files_properties(
                "${CMAKE_CURRENT_SOURCE_DIR}/libs/video/tests/test_vulkan_direct_present.c"
                PROPERTIES COMPILE_DEFINITIONS PS3RECOMP_RSX_VULKAN=1)
            target_include_directories(test_vulkan_direct_present PRIVATE
                "${CMAKE_CURRENT_SOURCE_DIR}/libs/video"
                "${CMAKE_CURRENT_SOURCE_DIR}/include"
            )
            if(TARGET SDL2::SDL2)
                target_link_libraries(test_vulkan_direct_present PRIVATE SDL2::SDL2)
            else()
                target_include_directories(test_vulkan_direct_present PRIVATE ${SDL2_INCLUDE_DIRS})
                target_link_libraries(test_vulkan_direct_present PRIVATE ${SDL2_LIBRARIES})
            endif()
            target_link_libraries(test_vulkan_direct_present PRIVATE
                glslang::glslang glslang::SPIRV ${CMAKE_DL_LIBS} Threads::Threads m)
            if(TARGET glslang::glslang-default-resource-limits)
                target_link_libraries(test_vulkan_direct_present PRIVATE
                    glslang::glslang-default-resource-limits)
            endif()
            set_target_properties(test_vulkan_direct_present PROPERTIES LINKER_LANGUAGE CXX)

            add_executable(test_vulkan_point_sprite
                libs/video/tests/test_vulkan_point_sprite.c
                libs/video/tests/metal_test_standins.c   # the fork's runtime hooks
                runtime/platform/env_cache.c
                libs/video/rsx_shader_spirv.cpp
                libs/video/rsx_dispatch.c
                libs/video/rsx_vertex_compact.c
                libs/video/rsx_vertex_fetch.c
                libs/video/rsx_texture_layout.c
                libs/video/rsx_vp_decompiler.c
                libs/video/rsx_fp_decompiler.c
                libs/video/rsx_tiling.c
            )
            set_source_files_properties(
                "${CMAKE_CURRENT_SOURCE_DIR}/libs/video/tests/test_vulkan_point_sprite.c"
                PROPERTIES COMPILE_DEFINITIONS PS3RECOMP_RSX_VULKAN=1)
            target_include_directories(test_vulkan_point_sprite PRIVATE
                "${CMAKE_CURRENT_SOURCE_DIR}/libs/video"
                "${CMAKE_CURRENT_SOURCE_DIR}/include"
            )
            if(TARGET SDL2::SDL2)
                target_link_libraries(test_vulkan_point_sprite PRIVATE SDL2::SDL2)
            else()
                target_include_directories(test_vulkan_point_sprite PRIVATE ${SDL2_INCLUDE_DIRS})
                target_link_libraries(test_vulkan_point_sprite PRIVATE ${SDL2_LIBRARIES})
            endif()
            target_link_libraries(test_vulkan_point_sprite PRIVATE
                glslang::glslang glslang::SPIRV ${CMAKE_DL_LIBS} Threads::Threads m)
            if(TARGET glslang::glslang-default-resource-limits)
                target_link_libraries(test_vulkan_point_sprite PRIVATE
                    glslang::glslang-default-resource-limits)
            endif()
            set_target_properties(test_vulkan_point_sprite PROPERTIES LINKER_LANGUAGE CXX)
        endif()
    endif()
endif()

# ---------------------------------------------------------------------------
# Vulkan (Windows for now): libs/video/rsx_vulkan_engine.c, RSX_BACKEND=vulkan
# ---------------------------------------------------------------------------
# Headers and glslang (static) from the LunarG Vulkan SDK ($VULKAN_SDK). The
# loader, vulkan-1.dll, is opened at run time, so a machine without a Vulkan
# driver still runs the D3D12 backend; without the SDK at configure time the
# backend compiles to stubs that say so. Only the two Vulkan files see the
# SDK's include directory.
if(WIN32 AND DEFINED ENV{VULKAN_SDK})
    file(TO_CMAKE_PATH "$ENV{VULKAN_SDK}" PS3RECOMP_VKSDK)
    if(EXISTS "${PS3RECOMP_VKSDK}/Include/vulkan/vulkan.h" AND EXISTS "${PS3RECOMP_VKSDK}/Lib/glslang.lib")
        message(STATUS "ps3recomp: Vulkan backend with the SDK at ${PS3RECOMP_VKSDK}")
        set_property(SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/libs/video/rsx_vulkan_engine.c"
                            "${CMAKE_CURRENT_SOURCE_DIR}/libs/video/rsx_shader_spirv.cpp"
                     APPEND PROPERTY INCLUDE_DIRECTORIES "${PS3RECOMP_VKSDK}/Include")
        set_property(SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/libs/video/rsx_vulkan_engine.c"
                     APPEND PROPERTY COMPILE_DEFINITIONS PS3RECOMP_HAVE_VULKAN=1)
        set_property(SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/libs/video/rsx_shader_spirv.cpp"
                     APPEND PROPERTY COMPILE_DEFINITIONS PS3RECOMP_HAVE_GLSLANG_SPIRV=1)
        foreach(lib glslang MachineIndependent GenericCodeGen OSDependent SPIRV
                    glslang-default-resource-limits SPIRV-Tools-opt SPIRV-Tools)
            target_link_libraries(ps3recomp_runtime PRIVATE "${PS3RECOMP_VKSDK}/Lib/${lib}.lib")
        endforeach()
    endif()
endif()

# Frame replay on Windows: the same harness over the D3D12 draw-engine
# backend, headless.
if(WIN32 AND ZLIB_FOUND)
    add_executable(rsx_replay
        runtime/host/rsx_replay.c
        runtime/host/host_stubs.c
    )
    target_link_libraries(rsx_replay PRIVATE ps3recomp_runtime dbghelp user32 gdi32 winmm)
    target_include_directories(rsx_replay PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/libs/video"
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
    )
    set_target_properties(rsx_replay PROPERTIES LINKER_LANGUAGE CXX)
    # A PDB when the runtime carries debug records: RSX_REPLAY_PROF names
    # the engine's functions through it.
    if(PS3RECOMP_DEBUG_INFO AND MSVC)
        target_compile_options(rsx_replay PRIVATE /Z7)
        target_link_options(rsx_replay PRIVATE /DEBUG)
    endif()
endif()
