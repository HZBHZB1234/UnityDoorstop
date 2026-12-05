/*
 * limbus_hash.h — SHA-256 for the framework self-update.
 *
 * The digest comes from Windows CNG (bcrypt.dll), which ships with the OS: the
 * updater hashes the downloaded zip and every extracted file against the sha256
 * values the release manifest carries, which is what makes a bad download harmless.
 *
 * The streaming API exists because tools/native-test.ps1 checks it against the
 * FIPS 180-4 vectors (long messages included); the updater itself only needs
 * limb_sha256_file.
 */
#ifndef LIMBUS_HASH_H
#define LIMBUS_HASH_H

#include <wchar.h>

/* CNG handles are kept as void* so this header needs no windows.h/bcrypt.h (the
 * freestanding translation units order ../crt.h before the SDK headers). */
typedef struct {
    void *alg;              /* BCRYPT_ALG_HANDLE */
    void *hash;             /* BCRYPT_HASH_HANDLE */
    unsigned char *object;  /* m_ObjectLength scratch, owned by the handle */
    int failed;             /* a BCrypt call failed after init */
} limb_sha256_ctx;

/* Starts a streamed digest. Returns 1 on success, 0 when CNG is unavailable. */
int limb_sha256_init(limb_sha256_ctx *ctx);

void limb_sha256_update(limb_sha256_ctx *ctx, const void *data, unsigned int len);

/* Fills `digest` (32 bytes) and releases the handle; a failed stream yields zeros. */
void limb_sha256_final(limb_sha256_ctx *ctx, unsigned char digest[32]);

/* Lowercase hex, 65 bytes including the NUL. */
void limb_sha256_hex(const unsigned char digest[32], char out[65]);

/* Hashes a file with SHA-256. Returns 1 on success and fills `out_hex` with the
 * lowercase hex digest (65 bytes including the NUL); 0 on failure. */
int limb_sha256_file(const wchar_t *path, char out_hex[65]);

#endif
