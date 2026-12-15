#ifndef B64_H
#define B64_H

#include <stddef.h>
#include <stdint.h>

// Base64 of data into out (NUL-terminated), with or without '=' padding.
// out needs 4 * ((size + 2) / 3) + 1 bytes.
void b64_encode(char *out, const uint8_t *data, size_t size, int pad);

#endif
