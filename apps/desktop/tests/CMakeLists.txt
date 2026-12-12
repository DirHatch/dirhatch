# SPDX-License-Identifier: MPL-2.0

find_package(Qt6 REQUIRED COMPONENTS Test)

qt_add_executable(tst_framing tst_framing.cpp)
target_compile_options(tst_framing PRIVATE ${DIRHATCH_WARNINGS})
target_link_libraries(tst_framing PRIVATE dirhatch_desktop Qt6::Test)
add_test(NAME tst_framing COMMAND tst_framing)

# Runs the real Go core built by this project.
qt_add_executable(tst_coreclient tst_coreclient.cpp)
target_compile_options(tst_coreclient PRIVATE ${DIRHATCH_WARNINGS})
target_link_libraries(tst_coreclient PRIVATE dirhatch_desktop Qt6::Test)
target_compile_definitions(tst_coreclient PRIVATE
    DIRHATCH_CORE_PROGRAM="$<TARGET_FILE_DIR:dirhatch>/dirhatch-core${CMAKE_EXECUTABLE_SUFFIX}")
add_dependencies(tst_coreclient dirhatch-core)
add_test(NAME tst_coreclient COMMAND tst_coreclient)
