find_package(Threads REQUIRED)

# Registers one CTest entry, PREFIX.NAME, per TEST(NAME) line in SOURCE.
function(s2w_add_tests target source prefix timeout)
    file(STRINGS ${source} test_lines REGEX "^TEST\\(")
    foreach(line IN LISTS test_lines)
        string(REGEX REPLACE "^TEST\\(([A-Za-z0-9_]+)\\).*" "\\1" name "${line}")
        add_test(NAME ${prefix}.${name} COMMAND ${target} ${name})
        # 77 is TEST_SKIPPED in support/test.h.
        set_tests_properties(${prefix}.${name} PROPERTIES TIMEOUT ${timeout} SKIP_RETURN_CODE 77)
    endforeach()
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${source})
endfunction()

# ---- world simulator: no emulator needed ----
add_executable(sim_tests simulator/sim_test.cpp)
target_include_directories(sim_tests PRIVATE support)
target_link_libraries(sim_tests PRIVATE s2w_sim s2w_style)
s2w_add_tests(sim_tests ${CMAKE_CURRENT_SOURCE_DIR}/simulator/sim_test.cpp sim 120)

# ---- emulator: real firmware in the patched QEMU ----
find_package(PkgConfig REQUIRED)
pkg_check_modules(GLIB REQUIRED glib-2.0)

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
s2w_add_tests(emulator_tests ${CMAKE_CURRENT_SOURCE_DIR}/emulator/emulator_test.cpp emulator 300)

# Not part of CTest: measures how often runs diverge (see the source).
add_executable(determinism_stress stress/determinism_stress.cpp)
target_link_libraries(determinism_stress PRIVATE
    s2w_emulator s2w_defaults s2w_style Threads::Threads)
target_compile_definitions(determinism_stress PRIVATE S2W_PROBE_BUILD="${S2W_PROBE_BUILD}")

# ---- matches: firmware in the emulator drives the world ----
add_executable(match_tests match/match_test.cpp)
target_include_directories(match_tests PRIVATE support)
target_link_libraries(match_tests PRIVATE s2w_match s2w_defaults s2w_style)
target_compile_definitions(match_tests PRIVATE S2W_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
s2w_add_tests(match_tests ${CMAKE_CURRENT_SOURCE_DIR}/match/match_test.cpp match 300)

# ---- replays, tournaments and pages ----
add_executable(replay_tests replay/replay_test.cpp)
target_include_directories(replay_tests PRIVATE support)
target_link_libraries(replay_tests PRIVATE s2w_match s2w_defaults s2w_style)
target_compile_definitions(replay_tests PRIVATE S2W_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
s2w_add_tests(replay_tests ${CMAKE_CURRENT_SOURCE_DIR}/replay/replay_test.cpp replay 300)

add_test(NAME replay.tournament_from_end_to_end
    COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/replay/tournament_test.sh
            $<TARGET_FILE:s2w-tournament> ${PROJECT_SOURCE_DIR} ${S2W_QEMU} "${S2W_BWRAP}"
            $<TARGET_FILE:s2w-abilities>)
set_tests_properties(replay.tournament_from_end_to_end PROPERTIES TIMEOUT 600
    SKIP_RETURN_CODE 77)

# ---- Webots worlds from replays: no Webots needed ----
add_executable(webots_tests webots/webots_test.cpp)
target_include_directories(webots_tests PRIVATE support)
target_link_libraries(webots_tests PRIVATE s2w_match s2w_style)
target_compile_definitions(webots_tests PRIVATE S2W_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
s2w_add_tests(webots_tests ${CMAKE_CURRENT_SOURCE_DIR}/webots/webots_test.cpp webots 60)

# ---- the director in Webots: skipped without Webots, QEMU or firmware ----
if(TARGET s2w_director)
    set(director $<TARGET_FILE:s2w_director>)
else()
    set(director "")
endif()
add_test(NAME webots.director_from_end_to_end
    COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/webots/director_test.sh
            $<TARGET_FILE:s2w-match> $<TARGET_FILE:s2w-webots> ${PROJECT_SOURCE_DIR}
            ${S2W_QEMU} "${S2W_BWRAP}" "${director}")
set_tests_properties(webots.director_from_end_to_end PROPERTIES TIMEOUT 900
    SKIP_RETURN_CODE 77)

# Not part of CTest: plays one two-robot match many times at once (see the source).
add_executable(match_stress stress/match_stress.cpp)
target_link_libraries(match_stress PRIVATE s2w_match s2w_defaults s2w_style Threads::Threads)
target_compile_definitions(match_stress PRIVATE S2W_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
