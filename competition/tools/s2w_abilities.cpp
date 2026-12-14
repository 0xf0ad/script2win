/*
 * s2w-abilities: how robots used each ability over many recorded matches,
 * and whether they win clearly more often when they use one (overused).
 *
 *   s2w-abilities tournament/              every replay under a folder
 *   s2w-abilities on/ off/                 two tournaments, one with an ability switched off
 *
 * See docs/abilities.md.
 */
#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include <vector>

#include "s2w/match/ability_stats.h"

static const char usage[] =
    "usage: s2w-abilities [--margin POINTS] REPLAY.jsonl|FOLDER ...\n"
    "  Reads replays, and every .jsonl file under each folder (a tournament's --out folder\n"
    "  holds its replays), and reports how each ability was used and whether robots win\n"
    "  more often in the matches in which they use it. A match read twice counts once.\n"
    "  --margin     how many points more a robot must win when using an ability for it to\n"
    "               be called overused, if the 95% interval also lies above 0 (default 10)\n"
    "  Exit status 0; 1 if a replay was cut short or unreadable (the report leaves it out);\n"
    "  2 if no replay was read.\n";

static int bad_usage(void) {
    fputs(usage, stderr);
    return 2;
}

typedef struct Found {
    size_t at;  /* offset of its path in the pool */
    bool named; /* on the command line, rather than found in a folder */
} Found;

typedef struct File {
    const char *path;
    bool named;
} File;

static void add(std::vector<char> *pool, std::vector<Found> *found, const char *path,
                bool named) {
    Found f;

    f.at = pool->size();
    f.named = named;
    pool->insert(pool->end(), path, path + strlen(path) + 1);
    found->push_back(f);
}

static bool is_jsonl(const char *name) {
    size_t n = strlen(name);

    return n > 6 && strcmp(name + n - 6, ".jsonl") == 0;
}

/* Every .jsonl file under `dir`; links to folders are not followed. Returns false on an error. */
static bool walk(const char *dir, std::vector<char> *pool, std::vector<Found> *found) {
    DIR *d = opendir(dir);
    struct dirent *e;
    bool ok = true;

    if (d == NULL) {
        fprintf(stderr, "s2w-abilities: cannot read %s: %s\n", dir, strerror(errno));
        return false;
    }
    while ((e = readdir(d)) != NULL) {
        char path[4096];
        struct stat st;

        if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0)
            continue;
        if (snprintf(path, sizeof path, "%s/%s", dir, e->d_name) >= (int)sizeof path) {
            fprintf(stderr, "s2w-abilities: path too long under %s\n", dir);
            ok = false;
            continue;
        }
        if (lstat(path, &st) != 0)
            continue;
        if (S_ISDIR(st.st_mode))
            ok = walk(path, pool, found) && ok;
        else if (is_jsonl(e->d_name) && (S_ISREG(st.st_mode) ||
                                          (stat(path, &st) == 0 && S_ISREG(st.st_mode))))
            add(pool, found, path, false);
    }
    closedir(d);
    return ok;
}

static int by_path(const void *a, const void *b) {
    return strcmp(((const File *)a)->path, ((const File *)b)->path);
}

int main(int argc, char **argv) {
    double margin = 0.10;
    std::vector<char> pool;
    std::vector<Found> found;
    std::vector<File> files;
    std::vector<S2wAbilityEntry> entries, one;
    std::vector<uint64_t> keys;
    std::vector<S2wAbilityRobot> robots;
    std::vector<char> report;
    S2wAbilitySummary summary;
    size_t read = 0, again = 0, short_ = 0, broken = 0;
    int paths = 0;
    bool ok = true;

    for (int i = 1; i < argc; i++) {
        struct stat st;

        if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
            fputs(usage, stdout);
            return 0;
        }
        if (strcmp(argv[i], "--margin") == 0) {
            char *end;

            if (++i == argc)
                return bad_usage();
            margin = strtod(argv[i], &end) / 100.0;
            if (*end != '\0' || end == argv[i] || !(margin > 0 && margin <= 1)) {
                fprintf(stderr, "s2w-abilities: --margin must be more than 0 and at most "
                                "100 points\n");
                return 2;
            }
            continue;
        }
        if (argv[i][0] == '-')
            return bad_usage();
        paths++;
        if (stat(argv[i], &st) != 0) {
            fprintf(stderr, "s2w-abilities: %s: %s\n", argv[i], strerror(errno));
            ok = false;
        } else if (S_ISDIR(st.st_mode)) {
            ok = walk(argv[i], &pool, &found) && ok;
        } else {
            add(&pool, &found, argv[i], true);
        }
    }
    if (paths == 0)
        return bad_usage();

    for (size_t i = 0; i < found.size(); i++) {
        File f;

        f.path = pool.data() + found[i].at;
        f.named = found[i].named;
        files.push_back(f);
    }
    if (!files.empty())
        qsort(files.data(), files.size(), sizeof files[0], by_path);
    for (size_t i = 0; i < files.size(); i++) {
        char error[4096];
        uint64_t key;
        bool seen = false;
        int rc;

        one.clear();
        rc = s2w_ability_read_replay(files[i].path, &one, &key, error, sizeof error);
        if (rc == S2W_ABILITY_NOT_A_REPLAY) {
            /* A tournament's folder also holds its results. */
            if (files[i].named) {
                fprintf(stderr, "s2w-abilities: %s\n", error);
                broken++;
            }
            continue;
        }
        if (rc != S2W_ABILITY_READ_OK) {
            fprintf(stderr, "s2w-abilities: %s\n", error);
            if (rc == S2W_ABILITY_UNFINISHED)
                short_++;
            else
                broken++;
            continue;
        }
        for (size_t k = 0; k < keys.size() && !seen; k++)
            seen = keys[k] == key;
        if (seen) {
            again++;
            continue;
        }
        keys.push_back(key);
        entries.insert(entries.end(), one.begin(), one.end());
        read++;
    }
    if (read == 0) {
        fprintf(stderr, "s2w-abilities: no finished replay was read\n");
        return 2;
    }

    s2w_ability_summarise(&entries, margin, &summary, &robots);
    printf("%zu match%s", read, read == 1 ? "" : "es");
    if (again > 0)
        printf(", and %zu read again and counted once", again);
    if (short_ + broken > 0)
        printf("; left out: %zu cut short, %zu unreadable", short_, broken);
    printf(".\n");
    s2w_ability_report(&summary, &robots, &report);
    fwrite(report.data(), 1, report.size(), stdout);
    return ok && short_ + broken == 0 ? 0 : 1;
}
