/*
 * s2w-replay: checks a recorded match, and turns it into a page to watch.
 *
 *   s2w-replay --verify match.jsonl     play it again; exit 0 if it came out the same
 *   s2w-replay --html match.jsonl       write match.html: the viewer with the match in it
 *
 * See docs/replay.md.
 */
#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <vector>

#include "s2w/match/replay.h"
#include "s2w/match/viewer.h"

static const char usage[] =
    "usage: s2w-replay --verify REPLAY.jsonl [--elf ROBOT0.elf ...] [options]\n"
    "       s2w-replay --html REPLAY.jsonl [--out PAGE.html]\n"
    "       s2w-replay --viewer PAGE.html\n"
    "  --verify     play the match again from its settings and firmware, and compare every\n"
    "               line; exit status 0 if the same, 1 if not, 2 if it could not be played\n"
    "  --elf        use this firmware for the next robot instead of the one recorded (its\n"
    "               SHA-256 must still match)\n"
    "  --html       write the viewer with the replay inside, to watch in a browser\n"
    "               (default: the replay's name with .html)\n"
    "  --viewer     write the viewer alone; it opens replay files you drop on it\n"
    "  --no-sandbox run QEMU without bubblewrap (its seccomp filter stays on)\n"
    "  --qemu PATH  --rom-dir PATH  --bootloader PATH  --partition-table PATH\n"
    "  --esptool-python PATH   python that has esptool installed\n";

static int bad_usage(void) {
    fputs(usage, stderr);
    return 2;
}

static int write_file(const char *path, const std::vector<char> *data) {
    FILE *f = fopen(path, "wb");
    bool ok;

    if (f == NULL) {
        fprintf(stderr, "s2w-replay: cannot write %s: %s\n", path, strerror(errno));
        return 2;
    }
    ok = fwrite(data->data(), 1, data->size(), f) == data->size();
    ok = fclose(f) == 0 && ok;
    if (!ok) {
        fprintf(stderr, "s2w-replay: cannot write %s\n", path);
        return 2;
    }
    return 0;
}

static int verify(const char *path, const S2wHost *host, const std::vector<const char *> *elves,
                  bool sandbox) {
    const char *override[S2W_MAX_ROBOTS] = {NULL};
    S2wVerifyResult result;
    char error[8192];

    if (sandbox && s2w_emu_check_sandbox(host->bwrap, error, sizeof error) != S2W_EMU_OK) {
        fprintf(stderr, "s2w-replay: the sandbox is not available: %s\n"
                        "Install bubblewrap and allow unprivileged user namespaces "
                        "(see docs/building.md), or pass --no-sandbox.\n", error);
        return 2;
    }
    if (elves->size() > S2W_MAX_ROBOTS) {
        fprintf(stderr, "s2w-replay: --elf given %zu times; a match has at most %d robots\n",
                elves->size(), S2W_MAX_ROBOTS);
        return 2;
    }
    for (size_t i = 0; i < elves->size(); i++)
        override[i] = (*elves)[i];
    if (s2w_replay_verify(path, host, override, &result, error, sizeof error) != 0) {
        fprintf(stderr, "s2w-replay: %s\n", error);
        return 2;
    }
    if (result.same) {
        printf("%s: the same, all %zu lines\n", path, result.lines);
        return 0;
    }
    if (result.round >= 0)
        printf("%s: differs from line %zu (round %" PRId64 "): %s\n", path, result.line,
               result.round, result.detail);
    else
        printf("%s: differs from line %zu: %s\n", path, result.line, result.detail);
    return 1;
}

static int html(const char *path, const char *out) {
    std::vector<char> replay;
    std::vector<char> page;
    char name[4096];
    char error[1024];

    if (s2w_read_file(path, &replay, error, sizeof error) != 0) {
        fprintf(stderr, "s2w-replay: %s\n", error);
        return 2;
    }
    if (out == NULL) {
        size_t n = strlen(path);

        if (n > 6 && strcmp(path + n - 6, ".jsonl") == 0)
            n -= 6;
        snprintf(name, sizeof name, "%.*s.html", (int)n, path);
        out = name;
    }
    if (s2w_viewer_page(S2W_VIEWER_REPLAY, replay.data(), replay.size(), &page, error,
                        sizeof error) != 0) {
        fprintf(stderr, "s2w-replay: %s: %s\n", path, error);
        return 2;
    }
    if (write_file(out, &page) != 0)
        return 2;
    printf("%s\n", out);
    return 0;
}

int main(int argc, char **argv) {
    std::vector<const char *> elves;
    const char *verify_path = NULL;
    const char *html_path = NULL;
    const char *viewer_path = NULL;
    const char *out = NULL;
    bool sandbox = true;
    S2wHost host;

    host.qemu = S2W_DEFAULT_QEMU;
    host.rom_dir = S2W_DEFAULT_ROM_DIR;
    host.bootloader = S2W_DEFAULT_BOOTLOADER;
    host.partition_table = S2W_DEFAULT_PARTITION_TABLE;
    host.python = S2W_DEFAULT_ESPTOOL_PYTHON;
    host.bwrap = S2W_DEFAULT_BWRAP;
    host.tmp_dir = getenv("TMPDIR") != NULL && getenv("TMPDIR")[0] != '\0' ? getenv("TMPDIR")
                                                                          : "/tmp";
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        const char *v;

        if (!strcmp(a, "--no-sandbox"))   { sandbox = false; continue; }
        if (i + 1 >= argc)                return bad_usage();
        v = argv[++i];
        if      (!strcmp(a, "--verify"))           verify_path = v;
        else if (!strcmp(a, "--html"))             html_path = v;
        else if (!strcmp(a, "--viewer"))           viewer_path = v;
        else if (!strcmp(a, "--out"))              out = v;
        else if (!strcmp(a, "--elf"))              elves.push_back(v);
        else if (!strcmp(a, "--qemu"))             host.qemu = v;
        else if (!strcmp(a, "--rom-dir"))          host.rom_dir = v;
        else if (!strcmp(a, "--bootloader"))       host.bootloader = v;
        else if (!strcmp(a, "--partition-table"))  host.partition_table = v;
        else if (!strcmp(a, "--esptool-python"))   host.python = v;
        else                                       return bad_usage();
    }
    if ((verify_path != NULL) + (html_path != NULL) + (viewer_path != NULL) != 1)
        return bad_usage();
    if (!sandbox)
        host.bwrap = NULL;
    if (verify_path != NULL)
        return verify(verify_path, &host, &elves, sandbox);
    if (html_path != NULL)
        return html(html_path, out);
    {
        std::vector<char> page;
        char error[256];

        if (s2w_viewer_page(S2W_VIEWER_EMPTY, NULL, 0, &page, error, sizeof error) != 0) {
            fprintf(stderr, "s2w-replay: %s\n", error);
            return 2;
        }
        return write_file(viewer_path, &page);
    }
}
