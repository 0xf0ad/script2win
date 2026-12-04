/*
 * A scratch directory for one test program run, removed when the process
 * that created it exits. Include after test.h.
 */
#ifndef S2W_SCRATCH_H
#define S2W_SCRATCH_H

#include <ftw.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

static char scratch_dir[PATH_MAX];
static pid_t scratch_owner;

static int remove_entry(const char *path, const struct stat *st, int type, struct FTW *ftw)
{
    (void)st;
    (void)type;
    (void)ftw;
    remove(path);
    return 0;
}

static void remove_scratch(void)
{
    /* Forked test processes inherit this handler; only the creator cleans up. */
    if (getpid() == scratch_owner) {
        nftw(scratch_dir, remove_entry, 8, FTW_DEPTH | FTW_PHYS);
    }
}

/* Writes the path of `name` in this run's scratch directory into `out`. */
static void scratch_path(char *out, size_t size, const char *name)
{
    if (scratch_dir[0] == '\0') {
        const char *tmp = getenv("TMPDIR");

        if (tmp == NULL || tmp[0] == '\0') {
            tmp = "/tmp";
        }
        snprintf(scratch_dir, sizeof scratch_dir, "%s/s2w-test-%d", tmp, (int)getpid());
        CHECK_MSG(mkdir(scratch_dir, 0700) == 0, "cannot create %s", scratch_dir);
        scratch_owner = getpid();
        atexit(remove_scratch);
    }
    int n = snprintf(out, size, "%s/%s", scratch_dir, name);
    CHECK(n >= 0 && (size_t)n < size);
}


#endif
