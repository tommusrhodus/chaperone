// Hex digits, for the keys in config.txt and in the setup script's output.
#ifndef HEX_H
#define HEX_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

int  hex_digit(char c);                                          // its value, or -1
bool hex_read32(uint8_t out[32], const char *s, size_t size);    // exactly 64 digits
void hex_write32(char out[65], const uint8_t in[32]);

#endif
