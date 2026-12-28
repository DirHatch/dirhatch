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
    src/fileclipboard.cpp
    src/fileclipboard.h
    src/filepanel.cpp
    src/filepanel.h
    src/framing.cpp
    src/framing.h
    src/keys.h
    src/mainwindow.cpp
    src/mainwindow.h
    src/menus.cpp
    src/propertiesdialog.cpp
    src/propertiesdialog.h
    src/shellquote.cpp
    src/shellquote.h
    src/syntax.cpp
    src/syntax.h
    src/theme.cpp
    src/theme.h
    src/themedwidgets.cpp
    src/themedwidgets.h
    src/themeimport.cpp
    src/themeimport.h
    src/thememanager.cpp
    src/thememanager.h
    src/terminalscreen.cpp
    src/terminalscreen.h
    src/terminalsession.cpp
    src/terminalsession.h
    src/terminalwidget.cpp
    src/terminalwidget.h
    src/updatechecker.cpp
    src/updatechecker.h
    src/updatedialog.cpp
    src/updatedialog.h
    src/workspace.cpp
    src/workspace.h)
# The built-in themes. They have the format of the user's own theme files.
qt_add_resources(dirhatch_desktop "themes"
    PREFIX "/themes"
    BASE themes
    FILES
        themes/dirhatch-dark.json
        themes/dirhatch-light.json
        themes/matrix.json
        themes/swordfish.json)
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

# App icons, from the DirHatch logo kit (app-icon/).
if(APPLE)
    set_target_properties(dirhatch PROPERTIES
        OUTPUT_NAME "DirHatch"
        MACOSX_BUNDLE_ICON_FILE "dirhatch.icns")
    set_source_files_properties(icons/dirhatch.icns PROPERTIES
        MACOSX_PACKAGE_LOCATION "Resources")
    target_sources(dirhatch PRIVATE icons/dirhatch.icns)
    # Builds only change files inside the bundle, and the macOS icon cache
    # keys on the bundle's own date, so it would keep showing an old icon.
    add_custom_command(TARGET dirhatch POST_BUILD
        COMMAND touch "$<TARGET_BUNDLE_DIR:dirhatch>"
        VERBATIM)
elseif(WIN32)
    target_sources(dirhatch PRIVATE icons/dirhatch.rc)
else()
    # macOS and Windows take the icon from the bundle / .exe; elsewhere main()
    # sets it as the window icon from these resources.
    qt_add_resources(dirhatch "icons"
        PREFIX "/icons"
        BASE icons
        FILES
            icons/hicolor/16x16/apps/dirhatch.png
            icons/hicolor/22x22/apps/dirhatch.png
            icons/hicolor/24x24/apps/dirhatch.png
            icons/hicolor/32x32/apps/dirhatch.png
            icons/hicolor/48x48/apps/dirhatch.png
            icons/hicolor/64x64/apps/dirhatch.png
            icons/hicolor/128x128/apps/dirhatch.png
            icons/hicolor/256x256/apps/dirhatch.png
            icons/hicolor/512x512/apps/dirhatch.png)
endif()

if(BUILD_TESTING)
    add_subdirectory(tests)
endif()
