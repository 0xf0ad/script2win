/*
 * Deterministic random numbers for the world simulator.
 *
 * xoshiro256** seeded through splitmix64. Integer-only, so a seed gives the
 * same sequence on every compiler and CPU. Never use rand() or the host clock
 * in the simulator: results must depend on the match seed alone.
 */
#ifndef S2W_SIM_RNG_H
#define S2W_SIM_RNG_H

#include <stdint.h>

typedef struct S2wRng {
    uint64_t s[4];
} S2wRng;

/* Independent streams drawn from one match seed. */
enum {
    S2W_STREAM_MAZE = 1,    /* maze layout and start positions */
    S2W_STREAM_SENSORS = 2, /* sensor noise; every robot gets the same stream */
    S2W_STREAM_RULES = 3,   /* tie-breaks, such as who wins the first contested cell */
    S2W_STREAM_DISRUPT = 4, /* what a speaker makes distance sensors read; the same for all */
    S2W_STREAM_GUEST = 16,  /* plus the robot number: its chip's hardware RNG seed */
};

/* Seeds `rng` for (`seed`, `stream`); different streams do not overlap in practice. */
void s2w_rng_seed(S2wRng *rng, uint64_t seed, uint64_t stream);

/* The next 64 random bits. */
uint64_t s2w_rng_next(S2wRng *rng);

/* Uniform in [0, n), without bias. `n` must be at least 1. */
uint32_t s2w_rng_below(S2wRng *rng, uint32_t n);

/* Uniform in [-amplitude, amplitude]; 0 (and no draw) if amplitude <= 0. */
int32_t s2w_rng_noise(S2wRng *rng, int32_t amplitude);

#endif
