/*
 * Turns a participant's ELF into a bootable flash image.
 *
 * The platform supplies the bootloader and partition table; a participant
 * only supplies the application ELF.
 */
#ifndef S2W_EMU_FLASH_IMAGE_H
#define S2W_EMU_FLASH_IMAGE_H

#include <stddef.h>

typedef struct S2wImageInputs {
    const char *app_elf;
    const char *bootloader;      /* bootloader.bin */
    const char *partition_table; /* partition-table.bin */
    const char *python;          /* a Python that has esptool installed */
} S2wImageInputs;

/*
 * Writes a 4 MB flash image to `output`. Returns 0, or -1 with the reason
 * (including esptool's output) in `error` if the ELF is not a usable
 * ESP32-C3 application.
 */
int s2w_build_flash_image(const S2wImageInputs *in, const char *output, char *error,
                          size_t error_size);

#endif
