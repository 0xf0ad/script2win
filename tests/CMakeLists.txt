find_package(PkgConfig REQUIRED)
pkg_check_modules(GLIB REQUIRED glib-2.0)
find_package(Threads REQUIRED)

add_library(insn_count MODULE plugin/insn_count.c)
target_include_directories(insn_count PRIVATE
    "${PROJECT_SOURCE_DIR}/.deps/qemu-src/include/qemu" ${GLIB_INCLUDE_DIRS})

add_executable(emulator_tests emulator/emulator_test.cpp)
target_include_directories(emulator_tests PRIVATE support)
target_link_libraries(emulator_tests PRIVATE
    s2w_emulator s2w_defaults s2w_style Threads::Threads)
target_compile_definitions(emulator_tests PRIVATE
    S2W_PROBE_BUILD="${S2W_PROBE_BUILD}"
    S2W_SOURCE_DIR="${PROJECT_SOURCE_DIR}"
    S2W_INSN_PLUGIN="$<TARGET_FILE:insn_count>")
add_dependencies(emulator_tests insn_count)

# One CTest entry per TEST() in the source.
file(STRINGS emulator/emulator_test.cpp test_lines REGEX "^TEST\\(")
foreach(line IN LISTS test_lines)
    string(REGEX REPLACE "^TEST\\(([A-Za-z0-9_]+)\\).*" "\\1" name "${line}")
    add_test(NAME emulator.${name} COMMAND emulator_tests ${name})
    # 77 is TEST_SKIPPED in support/test.h.
    set_tests_properties(emulator.${name} PROPERTIES TIMEOUT 300 SKIP_RETURN_CODE 77)
endforeach()
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS emulator/emulator_test.cpp)

# Not part of CTest: measures how often runs diverge (see the source).
add_executable(determinism_stress stress/determinism_stress.cpp)
target_link_libraries(determinism_stress PRIVATE
    s2w_emulator s2w_defaults s2w_style Threads::Threads)
target_compile_definitions(determinism_stress PRIVATE S2W_PROBE_BUILD="${S2W_PROBE_BUILD}")
