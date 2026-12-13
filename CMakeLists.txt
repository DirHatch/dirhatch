# SPDX-License-Identifier: MPL-2.0

cmake_minimum_required(VERSION 3.28)

file(STRINGS "${CMAKE_CURRENT_SOURCE_DIR}/version.txt" DIRHATCH_VERSION LIMIT_COUNT 1)
string(REGEX MATCH "^[0-9]+\\.[0-9]+\\.[0-9]+" DIRHATCH_VERSION_NUMBER "${DIRHATCH_VERSION}")
if(NOT DIRHATCH_VERSION_NUMBER)
    message(FATAL_ERROR "version.txt must start with MAJOR.MINOR.PATCH, got '${DIRHATCH_VERSION}'")
endif()

project(DirHatch VERSION ${DIRHATCH_VERSION_NUMBER} LANGUAGES C CXX)

include(CTest)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# The desktop app and the core check at startup that they come from the same
# build. Both get this ID.
set(DIRHATCH_GIT_COMMIT "nogit")
find_package(Git QUIET)
if(GIT_FOUND)
    execute_process(
        COMMAND "${GIT_EXECUTABLE}" rev-parse --short=12 HEAD
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        OUTPUT_VARIABLE _git_commit
        OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_QUIET
        RESULT_VARIABLE _git_result)
    if(_git_result EQUAL 0 AND _git_commit)
        set(DIRHATCH_GIT_COMMIT "${_git_commit}")
    endif()
endif()
set(DIRHATCH_BUILD_ID "${DIRHATCH_VERSION}+${DIRHATCH_GIT_COMMIT}")
message(STATUS "DirHatch ${DIRHATCH_VERSION}, build ${DIRHATCH_BUILD_ID}")

add_subdirectory(third_party)
# core first: the desktop tests use the test SSH server it defines.
add_subdirectory(core)
add_subdirectory(apps/desktop)
