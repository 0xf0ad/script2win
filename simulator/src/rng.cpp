/* xoshiro256** (Blackman and Vigna), seeded with splitmix64. */
#include "s2w/sim/rng.h"

static uint64_t splitmix64(uint64_t *state) {
    uint64_t z = (*state += 0x9e3779b97f4a7c15ull);

    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ull;
    z = (z ^ (z >> 27)) * 0x94d049bb133111ebull;
    return z ^ (z >> 31);
}

static uint64_t rotl(uint64_t x, int k) {
    return (x << k) | (x >> (64 - k));
}

void s2w_rng_seed(S2wRng *rng, uint64_t seed, uint64_t stream) {
    /* Mix the stream number in first, so (seed, 1) and (seed, 2) start far apart. */
    uint64_t state = seed;
    uint64_t salt = stream;

    state ^= splitmix64(&salt);
    for (int i = 0; i < 4; i++)
        rng->s[i] = splitmix64(&state);
}

uint64_t s2w_rng_next(S2wRng *rng) {
    uint64_t *s = rng->s;
    uint64_t result = rotl(s[1] * 5, 7) * 9;
    uint64_t t = s[1] << 17;

    s[2] ^= s[0];
    s[3] ^= s[1];
    s[1] ^= s[2];
    s[0] ^= s[3];
    s[2] ^= t;
    s[3] = rotl(s[3], 45);
    return result;
}

uint32_t s2w_rng_below(S2wRng *rng, uint32_t n) {
    /* Lemire's method: multiply, and reject the few values that would bias it. */
    uint32_t x = (uint32_t)(s2w_rng_next(rng) >> 32);
    uint64_t m = (uint64_t)x * n;
    uint32_t low = (uint32_t)m;

    if (low < n) {
        uint32_t threshold = (0u - n) % n;

        while (low < threshold) {
            x = (uint32_t)(s2w_rng_next(rng) >> 32);
            m = (uint64_t)x * n;
            low = (uint32_t)m;
        }
    }
    return (uint32_t)(m >> 32);
}

int32_t s2w_rng_noise(S2wRng *rng, int32_t amplitude) {
    if (amplitude <= 0)
        return 0;
    /* In 64 bits: a draw above 2^31 - 1 would not fit an int32 before the subtraction. */
    return (int32_t)((int64_t)s2w_rng_below(rng, (uint32_t)amplitude * 2 + 1) - amplitude);
}
