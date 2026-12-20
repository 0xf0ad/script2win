# The orchestrator: firmware in the emulator driving robots in the world.
# The only part of the code base that depends on both.
# Compiles file `input` (relative to the source tree, or absolute) into NAME.cpp
# in the build tree, holding its bytes as `NAME[]` and `NAME_size`.
function(s2w_embed input name)
    get_filename_component(path ${input} ABSOLUTE BASE_DIR ${PROJECT_SOURCE_DIR})
    add_custom_command(
        OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/${name}.cpp
        COMMAND ${CMAKE_COMMAND} -DINPUT=${path}
                -DOUTPUT=${CMAKE_CURRENT_BINARY_DIR}/${name}.cpp -DNAME=${name}
                -P ${CMAKE_CURRENT_SOURCE_DIR}/embed.cmake
        DEPENDS ${path} ${CMAKE_CURRENT_SOURCE_DIR}/embed.cmake
        COMMENT "Embedding ${input}")
endfunction()

# The viewer page and the Webots PROTOs, compiled in so the tools need no
# files beside them. The page cannot list a folder, so it is given the names of
# the pictures in tsawer/, its backgrounds, separated by '/'.
file(GLOB pictures RELATIVE ${PROJECT_SOURCE_DIR}/tsawer CONFIGURE_DEPENDS
    ${PROJECT_SOURCE_DIR}/tsawer/*.jpg ${PROJECT_SOURCE_DIR}/tsawer/*.jpeg
    ${PROJECT_SOURCE_DIR}/tsawer/*.png ${PROJECT_SOURCE_DIR}/tsawer/*.webp)
list(FILTER pictures INCLUDE REGEX "^[A-Za-z0-9 ._()-]+$")
string(REPLACE ";" "/" S2W_PICTURES "${pictures}")
configure_file(${PROJECT_SOURCE_DIR}/viewer/viewer.html
    ${CMAKE_CURRENT_BINARY_DIR}/viewer.html @ONLY)
s2w_embed(${CMAKE_CURRENT_BINARY_DIR}/viewer.html s2w_viewer_html)
s2w_embed(webots/protos/S2wRobot.proto s2w_webots_robot_proto)
s2w_embed(webots/protos/S2wStation.proto s2w_webots_station_proto)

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
    src/webots.cpp
    ${CMAKE_CURRENT_BINARY_DIR}/s2w_viewer_html.cpp
    ${CMAKE_CURRENT_BINARY_DIR}/s2w_webots_robot_proto.cpp
    ${CMAKE_CURRENT_BINARY_DIR}/s2w_webots_station_proto.cpp)
target_include_directories(s2w_match PUBLIC include)
target_link_libraries(s2w_match PUBLIC s2w_sim s2w_emulator PRIVATE s2w_style)
target_compile_options(s2w_match PRIVATE -Wpedantic)

add_executable(s2w-match tools/s2w_match.cpp)
target_link_libraries(s2w-match PRIVATE s2w_match s2w_defaults s2w_style)

add_executable(s2w-replay tools/s2w_replay.cpp)
target_link_libraries(s2w-replay PRIVATE s2w_match s2w_defaults s2w_style)

add_executable(s2w-webots tools/s2w_webots.cpp)
target_link_libraries(s2w-webots PRIVATE s2w_match s2w_style)

add_executable(s2w-abilities tools/s2w_abilities.cpp)
target_link_libraries(s2w-abilities PRIVATE s2w_match s2w_style)

find_package(Threads REQUIRED)
add_executable(s2w-tournament tools/s2w_tournament.cpp)
target_link_libraries(s2w-tournament PRIVATE s2w_match s2w_defaults s2w_style Threads::Threads)
