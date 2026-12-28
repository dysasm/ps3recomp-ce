# ---------------------------------------------------------------------------
# Install
# ---------------------------------------------------------------------------
install(TARGETS ps3recomp_runtime
    ARCHIVE DESTINATION lib
    LIBRARY DESTINATION lib
)

install(DIRECTORY include/ps3emu
    DESTINATION include
    FILES_MATCHING PATTERN "*.h"
)

# ---------------------------------------------------------------------------
# The SPIR-V translation cache's key for the translator (rsx_shader_spirv.cpp:
# kTranslatorBuild): a hash of the translator's own source and binding plan,
# so a cache stays valid across builds and releases that did not change them,
# and one made by a release (a shipped cache/spirv) matches the players'
# builds of it. Line endings are left out of the hash: a checkout with CRLF
# keys the same. Last in this file: set_source_files_properties above
# replaces a source's definitions, this appends. Editing either file runs the
# configure again.
# ---------------------------------------------------------------------------
set(_spv_id_files
    "${CMAKE_CURRENT_SOURCE_DIR}/libs/video/rsx_shader_spirv.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/libs/video/rsx_shader_spirv.h")
set(_spv_id_text "")
foreach(_f IN LISTS _spv_id_files)
    file(READ "${_f}" _t)
    string(REPLACE "\r" "" _t "${_t}")
    string(APPEND _spv_id_text "${_t}")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_f}")
endforeach()
string(SHA256 _spv_id "${_spv_id_text}")
string(SUBSTRING "${_spv_id}" 0 23 PS3RECOMP_SPIRV_TRANSLATOR_ID)
set_property(SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/libs/video/rsx_shader_spirv.cpp"
             APPEND PROPERTY COMPILE_DEFINITIONS
             "RSX_SPIRV_TRANSLATOR_ID=\"${PS3RECOMP_SPIRV_TRANSLATOR_ID}\"")
message(STATUS "  SPIR-V cache: translator ${PS3RECOMP_SPIRV_TRANSLATOR_ID}")

# ---------------------------------------------------------------------------
# Summary
# ---------------------------------------------------------------------------
message(STATUS "")
message(STATUS "ps3recomp runtime v${PROJECT_VERSION}")
message(STATUS "  C compiler:   ${CMAKE_C_COMPILER_ID} ${CMAKE_C_COMPILER_VERSION}")
message(STATUS "  C++ compiler: ${CMAKE_CXX_COMPILER_ID} ${CMAKE_CXX_COMPILER_VERSION}")
message(STATUS "  Build type:   ${CMAKE_BUILD_TYPE}")
message(STATUS "")
