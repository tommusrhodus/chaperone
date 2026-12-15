// SHA-256 (FIPS 180-4). SSH's curve25519-sha256 key exchange needs it,
// and Monocypher does not include it.
#ifndef SHA256_H
#define SHA256_H

#include <stddef.h>
#include <stdint.h>

typedef struct {
	uint32_t state[8];
	uint64_t length;      // bytes hashed so far
	uint8_t  block[64];
	size_t   used;        // bytes waiting in block
} sha256_ctx;

void sha256_init(sha256_ctx *ctx);
void sha256_update(sha256_ctx *ctx, const void *data, size_t size);
void sha256_final(sha256_ctx *ctx, uint8_t hash[32]);
void sha256(uint8_t hash[32], const void *data, size_t size);

#endif
