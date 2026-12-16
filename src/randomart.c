#include "randomart.h"

#include <string.h>

void randomart(char out[ART_H][ART_W + 1], const uint8_t digest[32])
{
	static const char ink[] = " .o+=*BOX@%&#/^SE";   // by how often a square was visited; S start, E end
	enum { W = ART_W - 2, H = ART_H - 2, START = 15, END = 16 };
	uint8_t seen[H][W] = {{0}};
	int x = W / 2, y = H / 2;
	for (int i = 0; i < 32; i++) {
		for (int bits = digest[i], k = 0; k < 4; k++, bits >>= 2) {
			x += bits & 1 ? 1 : -1;
			y += bits & 2 ? 1 : -1;
			x = x < 0 ? 0 : x >= W ? W - 1 : x;
			y = y < 0 ? 0 : y >= H ? H - 1 : y;
			if (seen[y][x] < START - 1) seen[y][x]++;
		}
	}
	seen[H / 2][W / 2] = START;
	seen[y][x] = END;

	strcpy(out[0], "+--[ED25519 256]--+");
	strcpy(out[ART_H - 1], "+----[SHA256]-----+");
	for (int r = 0; r < H; r++) {
		out[r + 1][0] = out[r + 1][W + 1] = '|';
		for (int c = 0; c < W; c++) out[r + 1][c + 1] = ink[seen[r][c]];
		out[r + 1][W + 2] = 0;
	}
}
