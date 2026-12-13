# SPDX-License-Identifier: MPL-2.0

# libvterm (MIT): see libvterm/README.md.
file(GLOB _vterm_sources CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/libvterm/src/*.c")
add_library(vterm STATIC ${_vterm_sources})
target_include_directories(vterm PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/libvterm/include")
set_target_properties(vterm PROPERTIES C_STANDARD 99 C_STANDARD_REQUIRED ON POSITION_INDEPENDENT_CODE ON)
if(MSVC)
    target_compile_definitions(vterm PRIVATE _CRT_SECURE_NO_WARNINGS)
endif()
