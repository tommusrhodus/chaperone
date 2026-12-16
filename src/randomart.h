// The picture ssh-keygen -lv draws of a key's fingerprint ("the drunken
// bishop"), so two fingerprints can be compared by eye.
#ifndef RANDOMART_H
#define RANDOMART_H

#include <stdint.h>

#define ART_W 19   // characters, frame included
#define ART_H 11

// digest is the SHA-256 of an Ed25519 key's blob.
void randomart(char out[ART_H][ART_W + 1], const uint8_t digest[32]);

#endif
