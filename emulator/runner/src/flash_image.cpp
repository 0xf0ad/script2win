/*
 * Builds a flash image from a participant's ELF with esptool, in the same two
 * steps ESP-IDF's build uses: elf2image (ELF -> app image), then merge-bin
 * (bootloader + partition table + app, padded to 4 MB).
 */
#include "s2w/emu/flash_image.h"

#include <errno.h>
#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <vector>

#include "process.h"
#include "s2w/emu/stop.h"

/* Layout of ESP-IDF's default single-app partition table. */
#define BOOTLOADER_MAX 0x8000 /* bootloader at 0x0, partition table at 0x8000 */
#define APP_MAX 0x100000      /* app partition at 0x10000, 1 MB */

/* Writes a printf-formatted message into the caller's error buffer. */

static void report(char *error, size_t error_size, const char *fmt, ...)
    __attribute__((format(printf, 3, 4)));

static void report(char *error, size_t error_size, const char *fmt, ...)
{
    va_list ap;

    va_start(ap, fmt);
    vsnprintf(error, error_size, fmt, ap);
    va_end(ap);
}

/*
 * A 32-bit (byte 4), little-endian (byte 5) ELF for machine 243, RISC-V
 * (bytes 18-19). Rejects obvious junk before esptool sees it.
 */
static bool is_riscv_elf(const char *path)
{
    unsigned char h[20];
    FILE *f = fopen(path, "rb");
    size_t n;

    if (f == NULL) {
        return false;
    }
    n = fread(h, 1, sizeof h, f);
    fclose(f);
    return n == sizeof h && h[0] == 0x7f && h[1] == 'E' && h[2] == 'L' && h[3] == 'F' &&
           h[4] == 1 && h[5] == 1 && h[18] == 243 && h[19] == 0;
}

/* Size in bytes, or -1 if the file cannot be read. */
static long long file_size(const char *path)
{
    struct stat st;

    return stat(path, &st) == 0 ? (long long)st.st_size : -1;
}

/*
 * What `python -m esptool` does, except that -m makes Python look for modules
 * in the current folder first: an esptool.py that came with someone's firmware
 * would run in place of the real one. (Python's own option for this, -P, needs
 * 3.11; -I would also hide an esptool installed with `pip install --user`.)
 */
static const char esptool_main[] =
    "import sys; sys.path[:] = [p for p in sys.path if p]; "
    "import runpy; runpy.run_module('esptool', run_name='__main__', alter_sys=True)";

/* Runs `esptool --chip esp32c3 ARGS...`; `args` ends with NULL. */
static int esptool(const S2wImageInputs *in, const char *const *args, char *error,
                   size_t error_size)
{
    std::vector<const char *> argv;
    char output[4096];
    int rc;

    argv.push_back(in->python);
    argv.push_back("-c");
    argv.push_back(esptool_main);
    argv.push_back("--chip");
    argv.push_back("esp32c3");
    for (int i = 0; args[i] != NULL; i++) {
        argv.push_back(args[i]);
    }
    argv.push_back(NULL);
    rc = s2w_run_command(argv.data(), output, sizeof output);
    if (s2w_stop_asked()) { /* Ctrl-C ends esptool too, with a long complaint */
        report(error, error_size, "stopped");
        return -1;
    }
    if (rc != 0) {
        report(error, error_size, "esptool failed:\n%s", output);
        return -1;
    }
    return 0;
}

int s2w_build_flash_image(const S2wImageInputs *in, const char *output, char *error,
                          size_t error_size)
{
    char app_bin[PATH_MAX];
    long long size;
    int result = -1;
    int fd;

    if (!is_riscv_elf(in->app_elf)) {
        report(error, error_size, "%s is not a 32-bit RISC-V ELF file", in->app_elf);
        return -1;
    }
    size = file_size(in->bootloader);
    if (size < 0) {
        report(error, error_size, "cannot read %s", in->bootloader);
        return -1;
    }
    if (size > BOOTLOADER_MAX) {
        report(error, error_size, "bootloader is too large");
        return -1;
    }
    /*
     * The intermediate app image sits next to the output, always deleted. It is
     * created first under a name no one can guess, so that esptool, which opens
     * it by name, cannot be sent through a link planted in a shared folder.
     */
    snprintf(app_bin, sizeof app_bin, "%s.app-XXXXXX.bin", output);
    fd = mkstemps(app_bin, 4);
    if (fd < 0) {
        report(error, error_size, "cannot create %s: %s", app_bin, strerror(errno));
        return -1;
    }
    close(fd);

    {
        /* The same arguments ESP-IDF's own build passes. */
        const char *const args[] = {
            "elf2image", "--flash-mode", "dio", "--flash-freq", "80m", "--flash-size", "4MB",
            "--elf-sha256-offset", "0xb0", "--flash-mmu-page-size", "64KB", "--min-rev", "3",
            "--min-rev-full", "3", "--max-rev-full", "199", "-o", app_bin, in->app_elf, NULL};

        if (esptool(in, args, error, error_size) != 0) {
            goto done;
        }
    }
    if (file_size(app_bin) > APP_MAX) {
        report(error, error_size, "application does not fit the 1 MB app partition");
        goto done;
    }
    {
        const char *const args[] = {
            "merge-bin", "--output", output, "--pad-to-size", "4MB", "--flash-mode", "dio",
            "--flash-freq", "80m", "--flash-size", "4MB", "0x0", in->bootloader, "0x8000",
            in->partition_table, "0x10000", app_bin, NULL};

        if (esptool(in, args, error, error_size) != 0) {
            goto done;
        }
    }
    result = 0;

done:
    unlink(app_bin);
    return result;
}
