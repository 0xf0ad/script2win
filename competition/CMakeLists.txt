# The orchestrator: firmware in the emulator driving robots in the world.
# The only part of the code base that depends on both.
add_library(s2w_match
    src/link.cpp
    src/match.cpp
    src/config.cpp)
target_include_directories(s2w_match PUBLIC include)
target_link_libraries(s2w_match PUBLIC s2w_sim s2w_emulator PRIVATE s2w_style)
target_compile_options(s2w_match PRIVATE -Wpedantic)

add_executable(s2w-match tools/s2w_match.cpp)
target_link_libraries(s2w-match PRIVATE s2w_match s2w_defaults s2w_style)
