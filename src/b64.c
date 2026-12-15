#include "b64.h"

void b64_encode(char *out, const uint8_t *data, size_t size, int pad)
{
	static const char abc[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
	size_t o = 0;
	for (size_t i = 0; i < size; i += 3) {
		uint32_t v = (uint32_t)data[i] << 16;
		if (i + 1 < size) v |= (uint32_t)data[i + 1] << 8;
		if (i + 2 < size) v |= data[i + 2];
		out[o++] = abc[v >> 18 & 63];
		out[o++] = abc[v >> 12 & 63];
		if (i + 1 < size) out[o++] = abc[v >> 6 & 63]; else if (pad) out[o++] = '=';
		if (i + 2 < size) out[o++] = abc[v & 63]; else if (pad) out[o++] = '=';
	}
	out[o] = 0;
}
