// First-time setup from the Playdate, as the Herdr phone app does it: log
// in once with the Mac password and install a login key of our own.
//
// Over that one password session it runs a short script (pair_command) that
// finds hc, prints 32 random bytes from the Mac, reads our public key from
// its input and writes it to ~/.ssh/authorized_keys, limited to running
// `hc connect` (replacing any earlier chaperone line). The login key is
// made from the device's noise and the Mac's random bytes together.
#ifndef PAIR_H
#define PAIR_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef void (*pair_send_fn)(void *ctx, const char *data, size_t size);

typedef struct {
	pair_send_fn send;
	void        *send_ctx;
	uint8_t      noise[32];      // from the device, gathered before connecting

	char    line[512];
	size_t  line_len;
	bool    done;                // the key is installed
	char    error[160];

	char    hc_path[256];
	uint8_t key_seed[32];        // the new login key
	uint8_t next_seed[32];       // the new rng.seed
} pairing;

// The script to run. keys_file is normally "$HOME/.ssh/authorized_keys".
void pair_command(char *out, size_t cap, const char *keys_file);

void pair_init(pairing *p, const uint8_t noise[32], pair_send_fn send, void *ctx);

// Output of the script.
void pair_data(pairing *p, const uint8_t *data, size_t size);

void pair_wipe(pairing *p);

#endif
