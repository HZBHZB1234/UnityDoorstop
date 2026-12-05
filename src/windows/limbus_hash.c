/*
 * limbus_hash.c — SHA-256 for the framework self-update, via Windows CNG.
 *
 * The hash itself is bcrypt.dll's (an OS component, so nothing is shipped or
 * redistributed): BCRYPT_SHA256_ALGORITHM over a stream of chunks, plus a file
 * helper built on top of it.
 *
 * Freestanding build: no CRT, only the shims in ../crt.h + Win32.
 */
#include "limbus_hash.h"

#include "../crt.h"
#include "../util/logging.h"

#include <windows.h>
#include <bcrypt.h>

#define CHUNK_SIZE 65536

/* NTSTATUS is 0 on success and negative on failure; only the sign matters here. */
static int failed_nt(long status) { return status < 0; }

int limb_sha256_init(limb_sha256_ctx *ctx) {
    DWORD object_size = 0, got = 0;

    ctx->alg = NULL;
    ctx->hash = NULL;
    ctx->object = NULL;
    ctx->failed = 1;

    if (failed_nt(BCryptOpenAlgorithmProvider((BCRYPT_ALG_HANDLE *)&ctx->alg,
                                              BCRYPT_SHA256_ALGORITHM, NULL, 0))
        || ctx->alg == NULL) {
        LOG("sha256: BCryptOpenAlgorithmProvider 失败");
        return 0;
    }

    if (failed_nt(BCryptGetProperty((BCRYPT_ALG_HANDLE)ctx->alg, BCRYPT_OBJECT_LENGTH,
                                    (PUCHAR)&object_size, sizeof(object_size), &got, 0))
        || object_size == 0) {
        LOG("sha256: 无法获取 CNG 对象大小");
        BCryptCloseAlgorithmProvider((BCRYPT_ALG_HANDLE)ctx->alg, 0);
        ctx->alg = NULL;
        return 0;
    }

    ctx->object = (unsigned char *)malloc(object_size);
    if (!ctx->object) {
        LOG("sha256: 内存不足");
        BCryptCloseAlgorithmProvider((BCRYPT_ALG_HANDLE)ctx->alg, 0);
        ctx->alg = NULL;
        return 0;
    }

    if (failed_nt(BCryptCreateHash((BCRYPT_ALG_HANDLE)ctx->alg, (BCRYPT_HASH_HANDLE *)&ctx->hash,
                                   ctx->object, object_size, NULL, 0, 0))
        || ctx->hash == NULL) {
        LOG("sha256: BCryptCreateHash 失败");
        free(ctx->object);
        ctx->object = NULL;
        BCryptCloseAlgorithmProvider((BCRYPT_ALG_HANDLE)ctx->alg, 0);
        ctx->alg = NULL;
        return 0;
    }

    ctx->failed = 0;
    return 1;
}

void limb_sha256_update(limb_sha256_ctx *ctx, const void *data, unsigned int len) {
    if (!ctx || !ctx->hash || ctx->failed || len == 0) return;
    if (failed_nt(BCryptHashData((BCRYPT_HASH_HANDLE)ctx->hash, (PUCHAR)data, len, 0)))
        ctx->failed = 1;
}

void limb_sha256_final(limb_sha256_ctx *ctx, unsigned char digest[32]) {
    int ok = ctx && ctx->hash && !ctx->failed;

    if (ok && failed_nt(BCryptFinishHash((BCRYPT_HASH_HANDLE)ctx->hash, digest, 32, 0)))
        ok = 0;

    if (!ok) {
        for (int i = 0; i < 32; i++) digest[i] = 0;
    }

    if (ctx) {
        if (ctx->hash) BCryptDestroyHash((BCRYPT_HASH_HANDLE)ctx->hash);
        if (ctx->object) free(ctx->object);
        if (ctx->alg) BCryptCloseAlgorithmProvider((BCRYPT_ALG_HANDLE)ctx->alg, 0);
        ctx->hash = NULL;
        ctx->object = NULL;
        ctx->alg = NULL;
        ctx->failed = 0;
    }
}

void limb_sha256_hex(const unsigned char digest[32], char out[65]) {
    static const char hex[] = "0123456789abcdef";
    for (int i = 0; i < 32; i++) {
        out[i * 2] = hex[(digest[i] >> 4) & 0xF];
        out[i * 2 + 1] = hex[digest[i] & 0xF];
    }
    out[64] = 0;
}

int limb_sha256_file(const wchar_t *path, char out_hex[65]) {
    static unsigned char chunk[CHUNK_SIZE];
    HANDLE file;
    limb_sha256_ctx ctx;
    unsigned char digest[32];
    int ok = 0;

    file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                       OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE) {
        LOG("sha256: 无法打开 %s (%lu)", path, GetLastError());
        return 0;
    }

    if (!limb_sha256_init(&ctx)) {
        CloseHandle(file);
        return 0;
    }

    for (;;) {
        DWORD read = 0;
        if (!ReadFile(file, chunk, sizeof(chunk), &read, NULL)) {
            LOG("sha256: 读取失败 %s (%lu)", path, GetLastError());
            limb_sha256_final(&ctx, digest); /* releases the handle */
            CloseHandle(file);
            return 0;
        }
        if (read == 0) break;
        limb_sha256_update(&ctx, chunk, read);
        if (ctx.failed) {
            LOG("sha256: BCryptHashData 失败 (%s)", path);
            limb_sha256_final(&ctx, digest);
            CloseHandle(file);
            return 0;
        }
    }

    limb_sha256_final(&ctx, digest);
    CloseHandle(file);

    /* a failed stream leaves an all-zero digest, which no manifest carries */
    for (int i = 0; i < 32; i++) {
        if (digest[i] != 0) { ok = 1; break; }
    }

    if (!ok) LOG("sha256: BCryptFinishHash 失败 (%s)", path);
    if (ok) limb_sha256_hex(digest, out_hex);
    return ok;
}
