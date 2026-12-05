/*
 * Match settings in a TOML file. configs/default.toml lists every key with
 * its default and meaning; docs/configuration.md explains them.
 *
 * A file may set any of the keys; the others keep the values already in the
 * config (normally s2w_match_config_init()'s). Only the part of TOML these
 * settings need is accepted: [table] headers, `key = whole number` lines,
 * `enabled = true` or `false`, and comments. Anything else is an error that
 * names the line: an unknown table or key, a key given twice, a number out of
 * range, a fraction, a string.
 */
#ifndef S2W_MATCH_CONFIG_H
#define S2W_MATCH_CONFIG_H

#include <stddef.h>
#include <stdio.h>

#include <vector>

#include "s2w/match/match.h"

/* Applies the settings in file `path`. Returns 0, or -1 with `error` set. */
int s2w_match_config_load(S2wMatchConfig *config, const char *path, char *error,
                          size_t error_size);

/* The same, from `len` bytes of text; `name` labels the error messages. */
int s2w_match_config_parse(S2wMatchConfig *config, const char *text, size_t len,
                           const char *name, char *error, size_t error_size);

/* Writes every setting as TOML that loads back to the same values. */
void s2w_match_config_write(const S2wMatchConfig *config, FILE *out);

/* The same, as text in `out` (not NUL-terminated). */
void s2w_match_config_format(const S2wMatchConfig *config, std::vector<char> *out);

#endif
