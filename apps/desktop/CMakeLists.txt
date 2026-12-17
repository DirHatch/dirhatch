# SPDX-License-Identifier: MPL-2.0

# Core5Compat: for Scintilla (third_party), so Qt can follow its links.
find_package(Qt6 6.12 REQUIRED COMPONENTS Core Widgets Protobuf Core5Compat)
qt_standard_project_setup()

# C++ code for the UI <-> core messages, generated from the shared schema.
qt_add_protobuf(dirhatch_ipc
    PROTO_FILES "${PROJECT_SOURCE_DIR}/proto/dirhatch/ipc/ipc.proto"
    PROTO_INCLUDES "${PROJECT_SOURCE_DIR}/proto")

# Warnings for our own code only, not for generated code.
if(MSVC)
    set(DIRHATCH_WARNINGS /W4 /permissive-)
else()
    set(DIRHATCH_WARNINGS -Wall -Wextra -Wpedantic)
endif()

configure_file(src/buildinfo.h.in "${CMAKE_CURRENT_BINARY_DIR}/generated/buildinfo.h" @ONLY)

# Everything except main(), so tests can link it.
qt_add_library(dirhatch_desktop STATIC
    src/commandline.cpp
    src/commandline.h
    src/connectionmanager.cpp
    src/copydialogs.cpp
    src/copydialogs.h
    src/copyjob.cpp
    src/copyjob.h
    src/connectionmanager.h
    src/coreclient.cpp
    src/coreclient.h
    src/directorymodel.cpp
    src/directorymodel.h
    src/editorview.cpp
    src/editorview.h
    src/filepanel.cpp
    src/filepanel.h
    src/framing.cpp
    src/framing.h
    src/keys.h
    src/mainwindow.cpp
    src/mainwindow.h
    src/shellquote.cpp
    src/shellquote.h
    src/syntax.cpp
    src/syntax.h
    src/terminalscreen.cpp
    src/terminalscreen.h
    src/terminalsession.cpp
    src/terminalsession.h
    src/terminalwidget.cpp
    src/terminalwidget.h)
target_include_directories(dirhatch_desktop PUBLIC
    src
    "${CMAKE_CURRENT_BINARY_DIR}/generated")
target_compile_options(dirhatch_desktop PRIVATE ${DIRHATCH_WARNINGS})
target_link_libraries(dirhatch_desktop PUBLIC Qt6::Widgets Qt6::Protobuf dirhatch_ipc)
target_link_libraries(dirhatch_desktop PRIVATE vterm scintilla lexilla)

qt_add_executable(dirhatch src/main.cpp)
target_compile_options(dirhatch PRIVATE ${DIRHATCH_WARNINGS})
target_link_libraries(dirhatch PRIVATE dirhatch_desktop)
set_target_properties(dirhatch PROPERTIES
    WIN32_EXECUTABLE TRUE
    MACOSX_BUNDLE TRUE
    MACOSX_BUNDLE_BUNDLE_NAME "DirHatch"
    MACOSX_BUNDLE_GUI_IDENTIFIER "io.dirhatch.DirHatch"
    MACOSX_BUNDLE_BUNDLE_VERSION "${PROJECT_VERSION}"
    MACOSX_BUNDLE_SHORT_VERSION_STRING "${PROJECT_VERSION}")
if(APPLE)
    set_target_properties(dirhatch PROPERTIES OUTPUT_NAME "DirHatch")
endif()

if(BUILD_TESTING)
    add_subdirectory(tests)
endif()
