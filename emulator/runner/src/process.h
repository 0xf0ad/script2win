/* Minimal process helper shared by the runner sources. */
#ifndef S2W_EMU_PROCESS_H
#define S2W_EMU_PROCESS_H

#include <stddef.h>

/*
 * Runs argv[0] (looked up on PATH, no shell) with stdout and stderr captured
 * into `output`, truncated to fit and always NUL-terminated. Returns the exit
 * status, or -1 if the program could not be started (reason in `output`).
 */
int s2w_run_command(const char *const argv[], char *output, size_t output_size);

#endif
