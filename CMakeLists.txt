# 3.16 is the oldest CMake this has been written for (Ubuntu 20.04 and later).
cmake_minimum_required(VERSION 3.16)
project(script2win LANGUAGES C CXX)

# Host code is C-style C++: structs and functions, the C and POSIX libraries,
# and return codes. std::vector is the only part of the C++ library in use;
# no exceptions or RTTI.
set(CMAKE_CXX_STANDARD 11)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS ON)
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE RelWithDebInfo)
endif()

add_library(s2w_style INTERFACE)
target_compile_options(s2w_style INTERFACE -Wall -Wextra -Wformat=2 -fno-exceptions -fno-rtti)

# Produced by emulator/qemu/build.sh and scripts/build-firmware.sh.
set(S2W_QEMU "${PROJECT_SOURCE_DIR}/.deps/qemu-build/qemu-system-riscv32"
    CACHE FILEPATH "Patched Espressif QEMU")
set(S2W_ROM_DIR "${PROJECT_SOURCE_DIR}/.deps/qemu-src/pc-bios"
    CACHE PATH "Directory holding esp32c3-rom.bin")
set(S2W_PROBE_BUILD "${PROJECT_SOURCE_DIR}/firmware/examples/m1_probe/build"
    CACHE PATH "ESP-IDF build directory of the probe firmware")

find_program(S2W_BWRAP bwrap)

# Finds a Python that runs esptool 5 or later (ESP-IDF 6.x ships it): the
# active ESP-IDF environment, the usual install locations, then python3.
function(s2w_find_esptool_python out)
    set(candidates)
    if(DEFINED ENV{IDF_PYTHON_ENV_PATH})
        list(APPEND candidates "$ENV{IDF_PYTHON_ENV_PATH}/bin/python")
    endif()
    set(roots "$ENV{HOME}/.espressif")
    if(DEFINED ENV{IDF_TOOLS_PATH})
        list(INSERT roots 0 "$ENV{IDF_TOOLS_PATH}")
    endif()
    foreach(root IN LISTS roots)
        file(GLOB found LIST_DIRECTORIES false
            "${root}/python_env/*/bin/python"          # ESP-IDF install.sh
            "${root}/python/*/venv/bin/python"         # EIM, with IDF_TOOLS_PATH
            "${root}/tools/python/*/venv/bin/python")  # EIM, default location
        list(SORT found ORDER DESCENDING)
        list(APPEND candidates ${found})
    endforeach()
    find_program(S2W_SYSTEM_PYTHON NAMES python3 python)
    if(S2W_SYSTEM_PYTHON)
        list(APPEND candidates "${S2W_SYSTEM_PYTHON}")
    endif()

    # In the build folder: -m would run an esptool.py lying in the current one.
    foreach(python IN LISTS candidates)
        execute_process(COMMAND "${python}" -m esptool version
            WORKING_DIRECTORY "${CMAKE_BINARY_DIR}"
            OUTPUT_VARIABLE version RESULT_VARIABLE rc ERROR_QUIET)
        if(rc EQUAL 0 AND version MATCHES "v([0-9]+)\\.")
            if(CMAKE_MATCH_1 GREATER_EQUAL 5)
                set(${out} "${python}" PARENT_SCOPE)
                return()
            endif()
        endif()
    endforeach()
    set(${out} "" PARENT_SCOPE)
endfunction()

set(S2W_ESPTOOL_PYTHON "" CACHE FILEPATH "Python that has esptool 5 or later")
if(NOT S2W_ESPTOOL_PYTHON)
    s2w_find_esptool_python(found)
    if(found)
        set(S2W_ESPTOOL_PYTHON "${found}" CACHE FILEPATH "Python that has esptool 5 or later" FORCE)
        message(STATUS "esptool: ${found}")
    else()
        message(WARNING "No Python with esptool 5 or later was found. Activate ESP-IDF 6.x, "
                        "or run: pip install 'esptool>=5', then reconfigure, or pass "
                        "-DS2W_ESPTOOL_PYTHON=/path/to/python.")
        set(S2W_ESPTOOL_PYTHON python3)
    endif()
endif()

add_subdirectory(emulator)
add_subdirectory(simulator)
add_subdirectory(competition)
add_subdirectory(webots)

include(CTest)
if(BUILD_TESTING)
    add_subdirectory(tests)
endif()
