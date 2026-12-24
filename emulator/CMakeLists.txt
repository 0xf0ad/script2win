add_library(s2w_emulator
    runner/src/emulator.cpp
    runner/src/flash_image.cpp
    runner/src/process.cpp
    runner/src/stop.cpp)
target_include_directories(s2w_emulator
    PUBLIC runner/include
    # The wire format is defined once, in the QEMU overlay.
    PRIVATE qemu/overlay/include)
target_link_libraries(s2w_emulator PRIVATE s2w_style)
target_compile_options(s2w_emulator PRIVATE -Wpedantic)

# Defaults that point at this checkout, used by the CLI and the tests.
add_library(s2w_defaults INTERFACE)
set(bwrap_path "")
if(S2W_BWRAP)
    set(bwrap_path "${S2W_BWRAP}")
endif()
target_compile_definitions(s2w_defaults INTERFACE
    S2W_DEFAULT_QEMU="${S2W_QEMU}"
    S2W_DEFAULT_ROM_DIR="${S2W_ROM_DIR}"
    S2W_DEFAULT_BWRAP="${bwrap_path}"
    S2W_DEFAULT_ESPTOOL_PYTHON="${S2W_ESPTOOL_PYTHON}"
    S2W_DEFAULT_BOOTLOADER="${S2W_PROBE_BUILD}/bootloader/bootloader.bin"
    S2W_DEFAULT_PARTITION_TABLE="${S2W_PROBE_BUILD}/partition_table/partition-table.bin")

add_executable(s2w-emu runner/src/main.cpp)
target_link_libraries(s2w-emu PRIVATE s2w_emulator s2w_defaults s2w_style)
