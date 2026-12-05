/*
 * limbus_hash.c — SHA-256 for the framework self-update, via Windows CNG.
 *
 * The hash itself is bcrypt.dll's (an OS component, so nothing is shipped or
 * redistributed): BCRYPT_SHA256_ALGORITHM over the file in 64 KiB chunks.
 *
 * Freestanding build: no CRT, only the shims in ../crt.h + Win32.
 */
#include "limbus_hash.h"

#include "../crt.h"
#include "../util/logging.h"

#include <windows.h>
#include <bcrypt.h>

#define CHUNK_SIZE 65536

int limb_sha256_file(const wchar_t *path, char out_hex[65]) {
    static unsigned char chunk[CHUNK_SIZE];
    static const char hex[] = "0123456789abcdef";

    HANDLE file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                              OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE) {
        LOG("sha256: 无法打开 %s (%lu)", path, GetLastError());
        return 0;
    }

    BCRYPT_ALG_HANDLE alg = NULL;
    BCRYPT_HASH_HANDLE hash = NULL;
    unsigned char *object = NULL;
    unsigned char digest[32];
    int ok = 0;

    /* NTSTATUS: 0 (STATUS_SUCCESS) or negative on failure */
    if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, NULL, 0) != 0) {
        LOG("sha256: BCryptOpenAlgorithmProvider 失败 (%s)", path);
        goto done;
    }

    DWORD object_size = 0, got = 0;
    if (BCryptGetProperty(alg, BCRYPT_OBJECT_LENGTH, (PUCHAR)&object_size, sizeof(object_size),
                          &got, 0) != 0
        || object_size == 0) {
        LOG("sha256: 无法获取 CNG 对象大小 (%s)", path);
        goto done;
    }

    object = (unsigned char *)malloc(object_size);
    if (!object) {
        LOG("sha256: 内存不足 (%s)", path);
        goto done;
    }

    if (BCryptCreateHash(alg, &hash, object, object_size, NULL, 0, 0) != 0) {
        LOG("sha256: BCryptCreateHash 失败 (%s)", path);
        goto done;
    }

    for (;;) {
        DWORD read = 0;
        if (!ReadFile(file, chunk, sizeof(chunk), &read, NULL)) {
            LOG("sha256: 读取失败 %s (%lu)", path, GetLastError());
            goto done;
        }
        if (read == 0) break;
        if (BCryptHashData(hash, chunk, read, 0) != 0) {
            LOG("sha256: BCryptHashData 失败 (%s)", path);
            goto done;
        }
    }

    if (BCryptFinishHash(hash, digest, sizeof(digest), 0) != 0) {
        LOG("sha256: BCryptFinishHash 失败 (%s)", path);
        goto done;
    }

    for (int i = 0; i < 32; i++) {
        out_hex[i * 2] = hex[(digest[i] >> 4) & 0xF];
        out_hex[i * 2 + 1] = hex[digest[i] & 0xF];
    }
    out_hex[64] = 0;
    ok = 1;

done:
    if (hash) BCryptDestroyHash(hash);
    if (object) free(object);
    if (alg) BCryptCloseAlgorithmProvider(alg, 0);
    CloseHandle(file);
    return ok;
}
