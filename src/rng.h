// Random bytes for SSH. The Playdate SDK has no secure random source, so the
// Mac writes a 32-byte seed (rng.seed) when it sets the app up. Each launch
// hashes that seed with whatever noise the device offers, saves a new seed
// before using any output, and draws bytes from ChaCha20 keyed by the rest.
#ifndef RNG_H
#define RNG_H

#include <stddef.h>
#include <stdint.h>

typedef struct {
	uint8_t  key[32];
	uint64_t counter;
} rng_state;

// next_seed must be saved in place of seed before rng_fill is used.
void rng_init(rng_state *r, const uint8_t seed[32], const void *noise, size_t noise_size,
              uint8_t next_seed[32]);

// Matches ssh_random_fn: ctx is the rng_state.
void rng_fill(void *ctx, uint8_t *out, size_t size);

#endif
