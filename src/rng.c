#include "rng.h"

#include <string.h>

#include "monocypher.h"

void rng_init(rng_state *r, const uint8_t seed[32], const void *noise, size_t noise_size,
              uint8_t next_seed[32])
{
	static const char label[] = "chaperone rng v1";
	uint8_t out[64];
	crypto_blake2b_ctx ctx;
	crypto_blake2b_init(&ctx, sizeof out);
	crypto_blake2b_update(&ctx, (const uint8_t *)label, sizeof label);
	crypto_blake2b_update(&ctx, seed, 32);
	crypto_blake2b_update(&ctx, noise, noise_size);
	crypto_blake2b_final(&ctx, out);
	memcpy(r->key, out, 32);
	memcpy(next_seed, out + 32, 32);
	r->counter = 0;
	crypto_wipe(out, sizeof out);
}

void rng_fill(void *ctx, uint8_t *out, size_t size)
{
	rng_state *r = ctx;
	uint8_t nonce[8];
	for (int i = 0; i < 8; i++) nonce[i] = (uint8_t)(r->counter >> (8 * i));
	r->counter++;
	memset(out, 0, size);
	crypto_chacha20_djb(out, out, size, r->key, nonce, 0);
}
