# The world simulator: independent of the emulator and of QEMU.
add_library(s2w_sim
    src/rng.cpp
    src/maze.cpp
    src/world.cpp
    src/energy.cpp
    src/abilities.cpp
    src/agents.cpp)
target_include_directories(s2w_sim PUBLIC include)
target_link_libraries(s2w_sim PRIVATE s2w_style)
target_compile_options(s2w_sim PRIVATE -Wpedantic)

add_executable(s2w-sim tools/s2w_sim.cpp)
target_link_libraries(s2w-sim PRIVATE s2w_sim s2w_style)
