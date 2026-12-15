// Checks sha256.c against the FIPS 180-2 test vectors.
#include <stdio.h>
#include <string.h>
#include "sha256.h"

static int check(const char *name, const void *data, size_t n, const char *want)
{
	uint8_t h[32];
	char hex[65];
	sha256(h, data, n);
	for (int i = 0; i < 32; i++) sprintf(hex + 2*i, "%02x", h[i]);
	int ok = strcmp(hex, want) == 0;
	printf("%s %s\n", ok ? "ok  " : "FAIL", name);
	return !ok;
}

int main(void)
{
	int bad = 0;
	bad += check("empty", "", 0, "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
	bad += check("abc", "abc", 3, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
	const char *m = "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
	bad += check("448 bits", m, strlen(m), "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
	static char a[1000000];
	memset(a, 'a', sizeof a);
	bad += check("million a", a, sizeof a, "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0");
	sha256_ctx c;
	uint8_t h1[32], h2[32];
	sha256_init(&c);
	for (int i = 0; i < 1000; i++) sha256_update(&c, a, 1000);
	sha256_final(&c, h1);
	sha256(h2, a, sizeof a);
	int same = memcmp(h1, h2, 32) == 0;
	printf("%s incremental\n", same ? "ok  " : "FAIL");
	return bad + !same;
}
