# The orchestrator: firmware in the emulator driving robots in the world.
# The only part of the code base that depends on both.
# The viewer page, compiled in so the tools need no files beside them.
set(S2W_VIEWER_PAGE ${PROJECT_SOURCE_DIR}/viewer/viewer.html)
add_custom_command(
    OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/viewer_html.cpp
    COMMAND ${CMAKE_COMMAND} -DINPUT=${S2W_VIEWER_PAGE}
            -DOUTPUT=${CMAKE_CURRENT_BINARY_DIR}/viewer_html.cpp -DNAME=s2w_viewer_html
            -P ${CMAKE_CURRENT_SOURCE_DIR}/embed.cmake
    DEPENDS ${S2W_VIEWER_PAGE} ${CMAKE_CURRENT_SOURCE_DIR}/embed.cmake
    COMMENT "Embedding viewer/viewer.html")

add_library(s2w_match
    src/link.cpp
    src/match.cpp
    src/config.cpp
    src/json.cpp
    src/sha256.cpp
    src/replay.cpp
    src/tournament.cpp
    src/ability_stats.cpp
    src/viewer.cpp
    ${CMAKE_CURRENT_BINARY_DIR}/viewer_html.cpp)
target_include_directories(s2w_match PUBLIC include)
target_link_libraries(s2w_match PUBLIC s2w_sim s2w_emulator PRIVATE s2w_style)
target_compile_options(s2w_match PRIVATE -Wpedantic)

add_executable(s2w-match tools/s2w_match.cpp)
target_link_libraries(s2w-match PRIVATE s2w_match s2w_defaults s2w_style)

add_executable(s2w-replay tools/s2w_replay.cpp)
target_link_libraries(s2w-replay PRIVATE s2w_match s2w_defaults s2w_style)

add_executable(s2w-abilities tools/s2w_abilities.cpp)
target_link_libraries(s2w-abilities PRIVATE s2w_match s2w_style)

find_package(Threads REQUIRED)
add_executable(s2w-tournament tools/s2w_tournament.cpp)
target_link_libraries(s2w-tournament PRIVATE s2w_match s2w_defaults s2w_style Threads::Threads)
