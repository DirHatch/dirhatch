# SPDX-License-Identifier: MPL-2.0

# Builds the Go core with the Go toolchain and puts it next to the desktop
# app executable (inside the bundle on macOS).

find_program(GO_EXECUTABLE go REQUIRED)

set(_buildinfo "github.com/DirHatch/dirhatch/core/internal/buildinfo")
set(_ldflags "-X ${_buildinfo}.Version=${DIRHATCH_VERSION} -X ${_buildinfo}.BuildID=${DIRHATCH_BUILD_ID}")
if(NOT CMAKE_BUILD_TYPE STREQUAL "Debug")
    string(PREPEND _ldflags "-s -w ")
endif()

set(_go_build "${GO_EXECUTABLE}" build -trimpath "-ldflags=${_ldflags}")
set(_core_out "$<TARGET_FILE_DIR:dirhatch>/dirhatch-core${CMAKE_EXECUTABLE_SUFFIX}")

set(_commands "")
list(LENGTH CMAKE_OSX_ARCHITECTURES _arch_count)
if(APPLE AND _arch_count GREATER 0)
    # One Go build per macOS architecture. Several are joined into one
    # universal binary with lipo.
    set(_slices "")
    foreach(_arch IN LISTS CMAKE_OSX_ARCHITECTURES)
        if(_arch STREQUAL "arm64")
            set(_goarch arm64)
        elseif(_arch STREQUAL "x86_64")
            set(_goarch amd64)
        else()
            message(FATAL_ERROR "Unsupported macOS architecture for the Go core: ${_arch}")
        endif()
        set(_slice "${CMAKE_CURRENT_BINARY_DIR}/dirhatch-core-${_arch}")
        list(APPEND _commands
            COMMAND "${CMAKE_COMMAND}" -E env CGO_ENABLED=0 GOOS=darwin GOARCH=${_goarch}
                    ${_go_build} -o "${_slice}" ./core/cmd/dirhatch-core)
        list(APPEND _slices "${_slice}")
    endforeach()
    find_program(LIPO_EXECUTABLE lipo REQUIRED)
    list(APPEND _commands COMMAND "${LIPO_EXECUTABLE}" -create -output "${_core_out}" ${_slices})
else()
    list(APPEND _commands
        COMMAND "${CMAKE_COMMAND}" -E env CGO_ENABLED=0
                ${_go_build} -o "${_core_out}" ./core/cmd/dirhatch-core)
endif()

# Always runs: the Go build cache decides what to rebuild.
add_custom_target(dirhatch-core ALL
    ${_commands}
    WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}"
    COMMENT "Building Go core"
    VERBATIM)
# The app target creates the output folder (the bundle on macOS).
add_dependencies(dirhatch-core dirhatch)

if(BUILD_TESTING)
    # Test SSH server for the desktop app's tests. Not shipped.
    set(DIRHATCH_TEST_SSHD "${CMAKE_CURRENT_BINARY_DIR}/dirhatch-test-sshd${CMAKE_EXECUTABLE_SUFFIX}"
        CACHE INTERNAL "")
    add_custom_target(dirhatch-test-sshd
        COMMAND "${CMAKE_COMMAND}" -E env CGO_ENABLED=0
                "${GO_EXECUTABLE}" build -o "${DIRHATCH_TEST_SSHD}" ./core/cmd/dirhatch-test-sshd
        WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}"
        COMMENT "Building test SSH server"
        VERBATIM)

    add_test(NAME go-test
        COMMAND "${GO_EXECUTABLE}" test ./...
        WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}")
endif()
