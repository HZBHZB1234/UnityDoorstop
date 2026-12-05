/*
 * limbus_hash.h — SHA-256 for the framework self-update.
 *
 * A self-contained implementation (no CryptoAPI, no CRT): the updater hashes the
 * downloaded zip and every extracted file against the sha256 values the release
 * manifest carries, which is what makes a bad download harmless.
 */
#ifndef LIMBUS_HASH_H
#define LIMBUS_HASH_H

#include <wchar.h>

typedef struct {
    unsigned int state[8];
    unsigned long long bits;
    unsigned char buffer[64];
    unsigned int buffer_len;
} limb_sha256_ctx;

void limb_sha256_init(limb_sha256_ctx *ctx);
void limb_sha256_update(limb_sha256_ctx *ctx, const void *data, unsigned int len);
void limb_sha256_final(limb_sha256_ctx *ctx, unsigned char digest[32]);

/* Lowercase hex of a 32-byte digest, NUL terminated (65 bytes including NUL). */
void limb_sha256_hex(const unsigned char digest[32], char out[65]);

/* Hashes a file. Returns 1 on success and fills `out_hex`; 0 on failure. */
int limb_sha256_file(const wchar_t *path, char out_hex[65]);

#endif
