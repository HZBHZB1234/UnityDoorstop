/*
 * limbus_hash.h — SHA-256 for the framework self-update.
 *
 * The digest comes from Windows CNG (bcrypt.dll), which ships with the OS: the
 * updater hashes the downloaded zip and every extracted file against the sha256
 * values the release manifest carries, which is what makes a bad download harmless.
 */
#ifndef LIMBUS_HASH_H
#define LIMBUS_HASH_H

#include <wchar.h>

/* Hashes a file with SHA-256. Returns 1 on success and fills `out_hex` with the
 * lowercase hex digest (65 bytes including the NUL); 0 on failure. */
int limb_sha256_file(const wchar_t *path, char out_hex[65]);

#endif
