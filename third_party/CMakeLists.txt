# SPDX-License-Identifier: MPL-2.0

# libvterm (MIT): see libvterm/README.md.
file(GLOB _vterm_sources CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/libvterm/src/*.c")
add_library(vterm STATIC ${_vterm_sources})
target_include_directories(vterm PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/libvterm/include")
set_target_properties(vterm PROPERTIES C_STANDARD 99 C_STANDARD_REQUIRED ON POSITION_INDEPENDENT_CODE ON)
if(MSVC)
    target_compile_definitions(vterm PRIVATE _CRT_SECURE_NO_WARNINGS)
endif()

# Scintilla (HPND-style permissive license): the editing component of the
# built-in viewer and editor (ADR-0015), with its Qt port. See
# scintilla/README.md.
find_package(Qt6 REQUIRED COMPONENTS Widgets Core5Compat)
file(GLOB _scintilla_sources CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/scintilla/src/*.cxx")
add_library(scintilla STATIC
    ${_scintilla_sources}
    scintilla/qt/ScintillaEditBase/PlatQt.cpp
    scintilla/qt/ScintillaEditBase/PlatQt.h
    scintilla/qt/ScintillaEditBase/ScintillaEditBase.cpp
    scintilla/qt/ScintillaEditBase/ScintillaEditBase.h
    scintilla/qt/ScintillaEditBase/ScintillaQt.cpp
    scintilla/qt/ScintillaEditBase/ScintillaQt.h)
# The widget's header needs headers from src/. SYSTEM: no warnings from
# them in our code.
target_include_directories(scintilla SYSTEM PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/scintilla/include"
    "${CMAKE_CURRENT_SOURCE_DIR}/scintilla/src"
    "${CMAKE_CURRENT_SOURCE_DIR}/scintilla/qt/ScintillaEditBase")
# Static library: no DLL import or export on Windows.
target_compile_definitions(scintilla PUBLIC SCINTILLA_QT=1 EXPORT_IMPORT_API=)
target_compile_definitions(scintilla PRIVATE $<$<NOT:$<CONFIG:Debug>>:NDEBUG=1>)
target_link_libraries(scintilla PUBLIC Qt6::Widgets PRIVATE Qt6::Core5Compat)
set_target_properties(scintilla PROPERTIES AUTOMOC ON CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
# Upstream still uses Q_OS_MAC.
target_compile_options(scintilla PRIVATE $<$<CXX_COMPILER_ID:Clang,AppleClang>:-Wno-deprecated-pragma>)

# Lexilla (same license as Scintilla): syntax-color lexers. See
# lexilla/README.md.
file(GLOB _lexilla_sources CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/lexilla/lexlib/*.cxx"
    "${CMAKE_CURRENT_SOURCE_DIR}/lexilla/lexers/*.cxx")
add_library(lexilla STATIC ${_lexilla_sources} lexilla/src/Lexilla.cxx)
target_include_directories(lexilla SYSTEM PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/lexilla/include")
target_include_directories(lexilla PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/lexilla/lexlib")
target_compile_definitions(lexilla PRIVATE LEXILLA_NO_EXPORT $<$<NOT:$<CONFIG:Debug>>:NDEBUG=1>)
target_link_libraries(lexilla PUBLIC scintilla)
set_target_properties(lexilla PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
