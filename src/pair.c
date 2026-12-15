#include "pair.h"

#include <stdio.h>
#include <string.h>

#include "b64.h"
#include "monocypher.h"
#include "monocypher-ed25519.h"

#define COMMENT "chaperone"

void pair_command(char *out, size_t cap, const char *keys_file)
{
	// Runs in the user's shell on the Mac. A login shell finds hc on the
	// PATH set in their profile; ~/.local/bin/hc is where Herdr installs it.
	snprintf(out, cap,
		"hc=$(\"$SHELL\" -lc 'command -v hc' 2>/dev/null </dev/null | tail -n 1); "
		"[ -x \"$hc\" ] || hc=\"$HOME/.local/bin/hc\"; "
		"[ -x \"$hc\" ] || { echo 'ERR hc is not installed on this Mac'; exit 1; }; "
		"case \"$hc\" in *'\"'*) echo 'ERR odd path to hc'; exit 1;; esac; "
		"echo \"HC $hc\"; "
		"echo \"RND $(head -c 32 /dev/urandom | od -An -tx1 | tr -d ' \\n')\"; "
		"IFS= read -r key || exit 1; "
		"printf '%%s' \"$key\" | grep -qE '^ssh-ed25519 [A-Za-z0-9+/]+=*$' || { echo 'ERR bad key'; exit 1; }; "
		"f=\"%s\"; mkdir -p \"$(dirname \"$f\")\" && touch \"$f\" && "
		"{ grep -v ' " COMMENT "$' \"$f\"; printf 'restrict,command=\"%%s connect\" %%s " COMMENT "\\n' \"$hc\" \"$key\"; } > \"$f.new\" && "
		"chmod 600 \"$f.new\" && mv \"$f.new\" \"$f\" && echo OK || echo 'ERR could not write authorized_keys'",
		keys_file);
}

void pair_init(pairing *p, const uint8_t noise[32], pair_send_fn send, void *ctx)
{
	memset(p, 0, sizeof *p);
	memcpy(p->noise, noise, 32);
	p->send = send;
	p->send_ctx = ctx;
}

static int hexval(char c)
{
	if (c >= '0' && c <= '9') return c - '0';
	if (c >= 'a' && c <= 'f') return c - 'a' + 10;
	return -1;
}

// Both secrets come from the device noise and the Mac's random bytes.
static void derive(pairing *p, const uint8_t mac[32])
{
	uint8_t out[64];
	crypto_blake2b_ctx c;
	crypto_blake2b_init(&c, 64);
	crypto_blake2b_update(&c, (const uint8_t *)"chaperone pair v1", 17);
	crypto_blake2b_update(&c, p->noise, 32);
	crypto_blake2b_update(&c, mac, 32);
	crypto_blake2b_final(&c, out);
	memcpy(p->key_seed, out, 32);
	memcpy(p->next_seed, out + 32, 32);
	crypto_wipe(out, sizeof out);
}

static void on_line(pairing *p, const char *line)
{
	if (p->done || p->error[0]) return;
	if (!strncmp(line, "HC ", 3)) {
		snprintf(p->hc_path, sizeof p->hc_path, "%s", line + 3);
	} else if (!strncmp(line, "RND ", 4)) {
		const char *h = line + 4;
		uint8_t mac[32];
		if (strlen(h) != 64) { snprintf(p->error, sizeof p->error, "bad random bytes from the Mac"); return; }
		for (int i = 0; i < 32; i++) {
			int hi = hexval(h[2*i]), lo = hexval(h[2*i+1]);
			if (hi < 0 || lo < 0) { snprintf(p->error, sizeof p->error, "bad random bytes from the Mac"); return; }
			mac[i] = (uint8_t)(hi << 4 | lo);
		}
		derive(p, mac);
		crypto_wipe(mac, sizeof mac);

		uint8_t secret[64], pub[32], seed[32];
		memcpy(seed, p->key_seed, 32);
		crypto_ed25519_key_pair(secret, pub, seed);
		crypto_wipe(secret, sizeof secret);
		uint8_t blob[51] = { 0, 0, 0, 11, 's','s','h','-','e','d','2','5','5','1','9', 0, 0, 0, 32 };
		memcpy(blob + 19, pub, 32);
		char key[100];
		memcpy(key, "ssh-ed25519 ", 12);
		b64_encode(key + 12, blob, sizeof blob, 1);
		strcat(key, "\n");
		p->send(p->send_ctx, key, strlen(key));
	} else if (!strcmp(line, "OK")) {
		if (p->hc_path[0]) p->done = true;
		else snprintf(p->error, sizeof p->error, "the Mac said OK too early");
	} else if (!strncmp(line, "ERR ", 4)) {
		snprintf(p->error, sizeof p->error, "%s", line + 4);
	}
	// Anything else (a login shell's greeting, say) is ignored.
}

void pair_data(pairing *p, const uint8_t *data, size_t size)
{
	for (size_t i = 0; i < size; i++) {
		char c = (char)data[i];
		if (c == '\n') {
			p->line[p->line_len] = 0;
			if (p->line_len > 0 && p->line[p->line_len - 1] == '\r') p->line[p->line_len - 1] = 0;
			on_line(p, p->line);
			p->line_len = 0;
		} else if (p->line_len + 1 < sizeof p->line) {
			p->line[p->line_len++] = c;
		}
	}
}

void pair_wipe(pairing *p)
{
	crypto_wipe(p, sizeof *p);
}
