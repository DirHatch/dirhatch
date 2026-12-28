# SPDX-License-Identifier: MPL-2.0

find_package(Qt6 REQUIRED COMPONENTS Test)

set(_core_program "$<TARGET_FILE_DIR:dirhatch>/dirhatch-core${CMAKE_EXECUTABLE_SUFFIX}")

foreach(_test IN ITEMS tst_framing tst_terminalscreen tst_theme tst_themeimport tst_update)
    qt_add_executable(${_test} ${_test}.cpp)
    target_compile_options(${_test} PRIVATE ${DIRHATCH_WARNINGS})
    target_link_libraries(${_test} PRIVATE dirhatch_desktop Qt6::Test)
    add_test(NAME ${_test} COMMAND ${_test})
endforeach()

# The tests below run the real Go core built by this project.
foreach(_test IN ITEMS tst_coreclient tst_directorymodel tst_terminalsession tst_mainwindow)
    qt_add_executable(${_test} ${_test}.cpp)
    target_compile_options(${_test} PRIVATE ${DIRHATCH_WARNINGS})
    target_link_libraries(${_test} PRIVATE dirhatch_desktop Qt6::Test)
    target_compile_definitions(${_test} PRIVATE DIRHATCH_CORE_PROGRAM="${_core_program}")
    add_dependencies(${_test} dirhatch-core)
    add_test(NAME ${_test} COMMAND ${_test})
endforeach()
target_sources(tst_mainwindow PRIVATE testkeys.h)
# The viewer and editor test drives Scintilla directly.
target_link_libraries(tst_mainwindow PRIVATE scintilla)
# Remote panels against the test SSH server.
qt_add_executable(tst_remote tst_remote.cpp testkeys.h)
target_compile_options(tst_remote PRIVATE ${DIRHATCH_WARNINGS})
target_link_libraries(tst_remote PRIVATE dirhatch_desktop Qt6::Test)
target_compile_definitions(tst_remote PRIVATE
    DIRHATCH_CORE_PROGRAM="${_core_program}"
    DIRHATCH_TEST_SSHD="${DIRHATCH_TEST_SSHD}")
add_dependencies(tst_remote dirhatch-core dirhatch-test-sshd)
add_test(NAME tst_remote COMMAND tst_remote)

set_tests_properties(tst_theme tst_themeimport tst_update tst_directorymodel tst_terminalsession tst_mainwindow tst_remote PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# Benchmarks. Not ctest tests: run them by hand from a release build, for
# example bench_listing --help.
foreach(_bench IN ITEMS bench_listing bench_terminal)
    qt_add_executable(${_bench} ${_bench}.cpp benchutil.h)
    target_compile_options(${_bench} PRIVATE ${DIRHATCH_WARNINGS})
    target_link_libraries(${_bench} PRIVATE dirhatch_desktop)
    target_compile_definitions(${_bench} PRIVATE DIRHATCH_CORE_PROGRAM="${_core_program}")
    add_dependencies(${_bench} dirhatch-core)
endforeach()
