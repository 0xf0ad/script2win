/*
 * s2w-emu: run one ESP32-C3 firmware in lockstep and talk to it on UART1.
 *
 * Builds a flash image from the ELF, runs --rounds rounds of --budget ticks,
 * delivers each --send at the start of its round, and prints the guest's
 * UART1 output (and the console, with --console) line by line:
 *
 *   s2w-emu --elf app.elf --rounds 33 --send "30:PING hi"
 */
#include <ctype.h>
#include <errno.h>
#include <inttypes.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <vector>

#include "s2w/emu/emulator.h"
#include "s2w/emu/flash_image.h"
#include "s2w/emu/stop.h"

static const char usage[] =
    "usage: s2w-emu --elf APP.elf [options]\n"
    "  --rounds N          rounds to run (default 60)\n"
    "  --budget N          ticks (instruction slots) per round (default 100000)\n"
    "  --shift N           one tick = 2^N ns of virtual time (default 9)\n"
    "  --seed N            seed for the guest RNG (default 0)\n"
    "  --send ROUND:TEXT   deliver TEXT plus newline to UART1 before round ROUND\n"
    "  --console           also print the UART0 console\n"
    "  --no-sandbox        run without bubblewrap (QEMU's seccomp filter stays on);\n"
    "                      without this, s2w-emu refuses to run if the sandbox fails\n"
    "  --qemu PATH  --rom-dir PATH  --bootloader PATH  --partition-table PATH\n"
    "  --esptool-python PATH   python that has esptool installed\n";

/* One --send: `text` plus a newline, delivered before round `round`. */
typedef struct {
    uint64_t round;
    const char *text;
} Send;

/* The command line; parse_args() sets the defaults. */
typedef struct {
    const char *elf;
    const char *qemu;
    const char *rom_dir;
    const char *bootloader;
    const char *partition_table;
    const char *python;
    uint64_t rounds;
    uint64_t budget;
    uint64_t shift;
    uint64_t seed;
    std::vector<Send> sends;
    bool console;
    bool sandbox;
} Options;

/* Collects guest output and prints it one complete line at a time. */
typedef struct {
    char data[8192];
    size_t len;
} LineBuffer;

/* Parses a whole non-negative number: decimal, or hexadecimal with 0x. */
static bool parse_number(const char *text, uint64_t *value) {
    unsigned long long v;
    char *end;

    if (!isdigit((unsigned char)text[0]))   return false;

    errno = 0;
    v = strtoull(text, &end, 0);
    if (errno != 0 || *end != '\0')         return false;
 
    *value = v;
    return true;
}

static int bad_usage(void) {
    fputs(usage, stderr);
    return 2;
}

static int bad_number(const char *option, const char *value) {
    fprintf(stderr, "s2w-emu: not a valid number for %s: %s\n", option, value);
    return 2;
}

/* Parses a --send value, "ROUND:TEXT". */
static int parse_send(Options *o, const char *spec) {
    const char *colon = strchr(spec, ':');
    char round[32];
    size_t len;
    Send send;

    if (colon == NULL || colon == spec || (size_t)(colon - spec) >= sizeof round)
        return bad_usage();

    len = (size_t)(colon - spec);
    memcpy(round, spec, len);
    round[len] = '\0';
    if (!parse_number(round, &send.round))
        return bad_number("--send", spec);

    send.text = colon + 1;
    o->sends.push_back(send);
    return 0;
}

/* Returns 0, or the exit status after printing what is wrong. */
static int parse_args(int argc, char **argv, Options *o)
{
    o->elf = NULL;
    o->qemu = S2W_DEFAULT_QEMU;
    o->rom_dir = S2W_DEFAULT_ROM_DIR;
    o->bootloader = S2W_DEFAULT_BOOTLOADER;
    o->partition_table = S2W_DEFAULT_PARTITION_TABLE;
    o->python = S2W_DEFAULT_ESPTOOL_PYTHON;
    o->rounds = 60;
    o->budget = 100000;
    o->shift = 9;
    o->seed = 0;
    o->console = false;
    o->sandbox = true;

    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        const char *v;
        int rc = 0;

        if (strcmp(a, "--console") == 0) {
            o->console = true;
            continue;
        }
        if (strcmp(a, "--no-sandbox") == 0) {
            o->sandbox = false;
            continue;
        }
        if (i + 1 >= argc)                         return bad_usage();
        
        v = argv[++i];

        if      (!strcmp(a, "--elf"))              o->elf = v;
        else if (!strcmp(a, "--qemu"))             o->qemu = v;
        else if (!strcmp(a, "--rom-dir"))          o->rom_dir = v;
        else if (!strcmp(a, "--bootloader"))       o->bootloader = v;
        else if (!strcmp(a, "--partition-table"))  o->partition_table = v;
        else if (!strcmp(a, "--esptool-python"))   o->python = v;
        else if (!strcmp(a, "--rounds"))           rc = parse_number(v, &o->rounds) ? 0 : bad_number(a, v);
        else if (!strcmp(a, "--budget"))           rc = parse_number(v, &o->budget) ? 0 : bad_number(a, v);
        else if (!strcmp(a, "--shift"))            rc = parse_number(v, &o->shift) && o->shift <= 10 ? 0 : bad_number(a, v);
        else if (!strcmp(a, "--seed"))             rc = parse_number(v, &o->seed) ? 0 : bad_number(a, v);
        else if (!strcmp(a, "--send"))             rc = parse_send(o, v);
        else                                       return bad_usage();

        if (rc != 0)                               return rc;
    }
    return o->elf != NULL ? 0 : bad_usage();
}

/* Joins every --send for `round`, each followed by a newline. */
static bool round_input(const Options *o, uint64_t round, char *input, size_t *len) {
    *len = 0;
    for (size_t i = 0; i < o->sends.size(); i++) {
        size_t n;

        if (o->sends[i].round != round)         continue;
        n = strlen(o->sends[i].text);
        if (*len + n + 1 > S2W_EMU_MAX_INPUT)   return false;
        memcpy(input + *len, o->sends[i].text, n);
        *len += n;
        input[(*len)++] = '\n';
    }
    return true;
}

/*
 * Prints a line of guest output, with anything but printable ASCII and tabs as
 * \xNN: some bytes command the terminal, to clear it or to fill the clipboard.
 */
static void print_line(const char *tag, uint32_t round, const char *line, size_t len) {
    printf("[round %" PRIu32 "] %s: ", round, tag);
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)line[i];

        if (c == '\t' || (c >= 0x20 && c <= 0x7e))
            putchar(c);
        else
            printf("\\x%02x", c);
    }
    putchar('\n');
}

/*
 * Prints each complete line in `text`, tagged with the round it finished in.
 * A partial line waits in `b` for the next round; overlong lines are split.
 */
static void print_lines(const char *tag, uint32_t round, LineBuffer *b, const char *text, size_t len) {
    for (size_t i = 0; i < len; i++) {
        char c = text[i];
        if (c == '\n' || b->len == sizeof b->data) {
            if (c == '\n' && b->len > 0 && b->data[b->len - 1] == '\r')
                b->len--; /* the console ends its lines with \r\n */
            print_line(tag, round, b->data, b->len);
            b->len = 0;
            if (c == '\n')  continue;
        }
        b->data[b->len++] = c;
    }
}

int main(int argc, char **argv) {
    static S2wRound round; /* large: keep it off the stack */
    static LineBuffer link;
    static LineBuffer console;
    Options o;
    char flash[PATH_MAX];
    char error[8192];
    char input[S2W_EMU_MAX_INPUT];
    const char *tmp = getenv("TMPDIR");
    S2wImageInputs image;
    S2wEmuConfig config;
    S2wEmu *emu;
    int fd;
    int rc = parse_args(argc, argv, &o);

    if (rc != 0)    return rc;

    /* Refuse to run unsandboxed unless asked to. */
    if (o.sandbox && s2w_emu_check_sandbox(S2W_DEFAULT_BWRAP, error, sizeof(error)) != S2W_EMU_OK) {
        fprintf(stderr, "s2w-emu: the sandbox is not available: %s\n"
                        "Install bubblewrap and allow unprivileged user namespaces "
                        "(see README.md), or pass --no-sandbox.\n", error);
        return 1;
    }

    /*
     * Build the flash image in a temporary file, made by mkstemp() under a name
     * no one can guess: esptool writes it by name. From here to the end, Ctrl-C
     * must not leave it or the emulator's files behind.
     */
    if (tmp == NULL || tmp[0] == '\0')  tmp = "/tmp";

    s2w_stop_catch();
    snprintf(flash, sizeof(flash), "%s/s2w-cli-XXXXXX", tmp);
    fd = mkstemp(flash);
    if (fd < 0) {
        fprintf(stderr, "s2w-emu: cannot create a file in %s: %s\n", tmp, strerror(errno));
        return 1;
    }
    close(fd);
    image.app_elf = o.elf;
    image.bootloader = o.bootloader;
    image.partition_table = o.partition_table;
    image.python = o.python;
    if (s2w_build_flash_image(&image, flash, error, sizeof(error)) != 0) {
        fprintf(stderr, "s2w-emu: %s\n", error);
        unlink(flash);
        s2w_stop_release();
        return 1;
    }

    /* Power the chip on. */
    s2w_emu_config_init(&config);
    config.qemu = o.qemu;
    config.rom_dir = o.rom_dir;
    config.flash = flash;
    config.icount_shift = (unsigned)o.shift;
    config.seed = o.seed;
    if (o.sandbox)
        config.bwrap = S2W_DEFAULT_BWRAP;
    emu = s2w_emu_open(&config, error, sizeof(error));
    unlink(flash); /* the emulator works on its own copy */
    if (emu == NULL) {
        fprintf(stderr, "s2w-emu: %s\n", s2w_stop_asked() ? "stopped" : error);
        s2w_stop_release();
        return 1;
    }

    /* Run the rounds; any emulator failure ends the program. */
    for (uint64_t r = 1; r <= o.rounds; r++) {
        size_t input_len;

        if (!round_input(&o, r, input, &input_len)) {
            fprintf(stderr, "s2w-emu: input for round %" PRIu64 " exceeds %d bytes\n", r,
                    S2W_EMU_MAX_INPUT);
            rc = 1;
            break;
        }
        rc = s2w_emu_run(emu, o.budget, input, input_len, &round) == S2W_EMU_OK ? 0 : 1;
        if (s2w_stop_asked()) {
            fprintf(stderr, "s2w-emu: stopped\n");
            rc = 1;
            break;
        }
        if (rc != 0) {
            fprintf(stderr, "s2w-emu: %s\n", s2w_emu_error(emu));
            break;
        }
        print_lines("uart1", round.number, &link, round.uart1, round.uart1_len);
        if (o.console) {
            print_lines("uart0", round.number, &console, round.console, round.console_len);
        }
    }
    if (rc == 0)
        printf("ran %" PRIu64 " rounds of %" PRIu64 " ticks: %" PRIu64
               " instructions executed, %" PRIu64 " ticks granted, %" PRIu32 " guest resets\n",
               o.rounds, o.budget, round.total_instructions, o.rounds * o.budget,
               round.guest_resets);
    s2w_emu_close(emu);
    s2w_stop_release();
    return rc;
}
