# SPDX-License-Identifier: MPL-2.0

find_package(Qt6 REQUIRED COMPONENTS Test)

set(_core_program "$<TARGET_FILE_DIR:dirhatch>/dirhatch-core${CMAKE_EXECUTABLE_SUFFIX}")

qt_add_executable(tst_framing tst_framing.cpp)
target_compile_options(tst_framing PRIVATE ${DIRHATCH_WARNINGS})
target_link_libraries(tst_framing PRIVATE dirhatch_desktop Qt6::Test)
add_test(NAME tst_framing COMMAND tst_framing)

# The tests below run the real Go core built by this project.
foreach(_test IN ITEMS tst_coreclient tst_directorymodel)
    qt_add_executable(${_test} ${_test}.cpp)
    target_compile_options(${_test} PRIVATE ${DIRHATCH_WARNINGS})
    target_link_libraries(${_test} PRIVATE dirhatch_desktop Qt6::Test)
    target_compile_definitions(${_test} PRIVATE DIRHATCH_CORE_PROGRAM="${_core_program}")
    add_dependencies(${_test} dirhatch-core)
    add_test(NAME ${_test} COMMAND ${_test})
endforeach()
set_tests_properties(tst_directorymodel PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# Large-folder benchmark. Not a ctest test: run it by hand, preferably with a
# release build: bench_listing --help
qt_add_executable(bench_listing bench_listing.cpp)
target_compile_options(bench_listing PRIVATE ${DIRHATCH_WARNINGS})
target_link_libraries(bench_listing PRIVATE dirhatch_desktop)
target_compile_definitions(bench_listing PRIVATE DIRHATCH_CORE_PROGRAM="${_core_program}")
add_dependencies(bench_listing dirhatch-core)
