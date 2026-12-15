// The app's settings, written by tools/provision.py as config.txt:
//
//   host=192.168.1.10
//   port=22
//   user=jane
//   command=/Users/jane/.local/bin/hc connect
//   hostkey=<64 hex digits: the Mac's Ed25519 host key>
//   key=<64 hex digits: this device's Ed25519 private key seed>
#ifndef CONFIG_H
#define CONFIG_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
	char    host[128];
	int     port;
	char    user[64];
	char    command[256];
	uint8_t host_key[32];
	uint8_t key[32];
} app_config;

// Parses config.txt's contents. Returns NULL, or what is missing or wrong.
const char *config_parse(app_config *c, const char *text, size_t size);

#endif
