#include "config.h"

#include <stdlib.h>
#include <string.h>

static int hexval(char ch)
{
	if (ch >= '0' && ch <= '9') return ch - '0';
	if (ch >= 'a' && ch <= 'f') return ch - 'a' + 10;
	if (ch >= 'A' && ch <= 'F') return ch - 'A' + 10;
	return -1;
}

static bool hex32(uint8_t out[32], const char *v, size_t n)
{
	if (n != 64) return false;
	for (int i = 0; i < 32; i++) {
		int hi = hexval(v[2*i]), lo = hexval(v[2*i+1]);
		if (hi < 0 || lo < 0) return false;
		out[i] = (uint8_t)(hi << 4 | lo);
	}
	return true;
}

static bool copy(char *dst, size_t cap, const char *v, size_t n)
{
	if (n == 0 || n >= cap) return false;
	memcpy(dst, v, n);
	dst[n] = 0;
	return true;
}

const char *config_parse(app_config *c, const char *text, size_t size)
{
	memset(c, 0, sizeof *c);
	bool have_host_key = false, have_key = false;
	size_t at = 0;
	while (at < size) {
		size_t end = at;
		while (end < size && text[end] != '\n') end++;
		size_t len = end - at;
		if (len > 0 && text[at + len - 1] == '\r') len--;
		const char *line = text + at;
		const char *eq = memchr(line, '=', len);
		if (eq && line[0] != '#') {
			size_t klen = (size_t)(eq - line);
			const char *v = eq + 1;
			size_t vlen = len - klen - 1;
			if (klen == 4 && !memcmp(line, "host", 4)) {
				if (!copy(c->host, sizeof c->host, v, vlen)) return "bad host";
			} else if (klen == 4 && !memcmp(line, "port", 4)) {
				char num[8];
				if (!copy(num, sizeof num, v, vlen)) return "bad port";
				c->port = atoi(num);
			} else if (klen == 4 && !memcmp(line, "user", 4)) {
				if (!copy(c->user, sizeof c->user, v, vlen)) return "bad user";
			} else if (klen == 7 && !memcmp(line, "command", 7)) {
				if (!copy(c->command, sizeof c->command, v, vlen)) return "bad command";
			} else if (klen == 7 && !memcmp(line, "hostkey", 7)) {
				if (!hex32(c->host_key, v, vlen)) return "bad hostkey";
				have_host_key = true;
			} else if (klen == 3 && !memcmp(line, "key", 3)) {
				if (!hex32(c->key, v, vlen)) return "bad key";
				have_key = true;
			}
		}
		at = end + 1;
	}
	if (!c->host[0]) return "no host";
	if (c->port <= 0 || c->port > 65535) return "no port";
	if (!c->user[0]) return "no user";
	if (!c->command[0]) return "no command";
	if (!have_host_key) return "no hostkey";
	if (!have_key) return "no key";
	return NULL;
}
