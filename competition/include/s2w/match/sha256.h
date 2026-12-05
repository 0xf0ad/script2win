/*
 * SHA-256 (FIPS 180-4), to identify firmware: a replay or a tournament
 * records the hash of every ELF it played, and verifying a replay refuses
 * firmware whose hash differs.
 */
#ifndef S2W_MATCH_SHA256_H
#define S2W_MATCH_SHA256_H

#include <stddef.h>
#include <stdint.h>

typedef struct S2wSha256 {
    uint32_t state[8];
    uint64_t length;      /* bytes hashed so far */
    uint8_t block[64];
    size_t used;          /* bytes waiting in `block` */
} S2wSha256;

void s2w_sha256_init(S2wSha256 *s);
void s2w_sha256_update(S2wSha256 *s, const void *data, size_t len);
/* Finishes and writes the hash as 64 lowercase hex digits and a NUL. */
void s2w_sha256_hex(S2wSha256 *s, char hex[65]);

/* The hash of a whole file. Returns 0, or -1 with the reason in `error`. */
int s2w_sha256_file(const char *path, char hex[65], char *error, size_t error_size);

#endif
