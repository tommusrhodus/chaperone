// Checks the fingerprint's picture. The first fingerprint is the one in the
// app's demo screens, drawn by the design handoff's randomart.py, which
// matched `ssh-keygen -lv` for a real key. The second is a key made up for
// this test, drawn by ssh-keygen itself.
#include "randomart.h"

#include <stdbool.h>
#include <stdio.h>
#include <string.h>

static int failures;

static void expect(const char *name, const uint8_t digest[32], const char *want)
{
	char art[ART_H][ART_W + 1], all[ART_H * (ART_W + 1) + 1] = "";
	randomart(art, digest);
	for (int i = 0; i < ART_H; i++) { strcat(all, art[i]); strcat(all, "\n"); }
	bool ok = !strcmp(all, want);
	printf("%s %s\n", ok ? "ok  " : "FAIL", name);
	if (!ok) { failures++; printf("%s", all); }
}

int main(void)
{
	expect("the demo's fingerprint", (const uint8_t[32]){ 0x29, 0x72, 0xbb, 0x04, 0x4d, 0x96, 0xdf, 0x28, 0x71, 0xba, 0x03, 0x4c, 0x95, 0xde, 0x27, 0x70, 0xb9, 0x02, 0x4b, 0x94, 0xdd, 0x26, 0x6f, 0xb8, 0x01, 0x4a, 0x93, 0xdc, 0x25, 0x6e, 0xb7, 0x00 },
	       "+--[ED25519 256]--+\n"
	       "| .E+o+oo .       |\n"
	       "|  =o*o=.=        |\n"
	       "| . +==*O..       |\n"
	       "|  .+.*=**+.      |\n"
	       "|    = B=So.      |\n"
	       "|     =.=         |\n"
	       "|      =          |\n"
	       "|     . o         |\n"
	       "|      .          |\n"
	       "+----[SHA256]-----+\n");
	expect("a key ssh-keygen drew", (const uint8_t[32]){ 0x77, 0x26, 0x3d, 0x8c, 0xac, 0x2d, 0xfc, 0x58, 0x4b, 0x7c, 0xa5, 0x8e, 0x63, 0x85, 0x51, 0xb6, 0xc8, 0x9e, 0xce, 0x05, 0xa0, 0x61, 0xf5, 0x63, 0x64, 0x23, 0x2d, 0x4b, 0xb9, 0x27, 0xe3, 0x94 },
	       "+--[ED25519 256]--+\n"
	       "|       .oo+      |\n"
	       "|      o ==..o    |\n"
	       "|     . + B++ .   |\n"
	       "|      . Eo*=.    |\n"
	       "|       oS===* .  |\n"
	       "|       ..=++o+   |\n"
	       "|        +o=oo    |\n"
	       "|         *==     |\n"
	       "|        ..+..    |\n"
	       "+----[SHA256]-----+\n");

	printf("%s\n", failures ? "FAILED" : "all passed");
	return failures != 0;
}
