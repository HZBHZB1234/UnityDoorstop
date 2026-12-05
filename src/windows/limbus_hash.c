/*
 * limbus_hash.c — SHA-256 (FIPS 180-4) for the framework self-update.
 *
 * Freestanding build: no CRT, only the shims in ../crt.h + Win32.
 */
#include "limbus_hash.h"

#include "../crt.h"
#include "../util/logging.h"

#include <windows.h>

#define ROTR(x, n) (((x) >> (n)) | ((x) << (32 - (n))))

static const unsigned int K[64] = {
    0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u,
    0xab1c5ed5u, 0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu,
    0x9bdc06a7u, 0xc19bf174u, 0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu,
    0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau, 0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u,
    0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u, 0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu,
    0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u, 0xa2bfe8a1u, 0xa81a664bu,
    0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u, 0x19a4c116u,
    0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
    0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u,
    0xc67178f2u,
};

static void transform(unsigned int state[8], const unsigned char block[64]) {
    unsigned int w[64];
    for (int i = 0; i < 16; i++) {
        w[i] = ((unsigned int)block[i * 4] << 24) | ((unsigned int)block[i * 4 + 1] << 16)
               | ((unsigned int)block[i * 4 + 2] << 8) | (unsigned int)block[i * 4 + 3];
    }
    for (int i = 16; i < 64; i++) {
        unsigned int s0 = ROTR(w[i - 15], 7) ^ ROTR(w[i - 15], 18) ^ (w[i - 15] >> 3);
        unsigned int s1 = ROTR(w[i - 2], 17) ^ ROTR(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }

    unsigned int a = state[0], b = state[1], c = state[2], d = state[3];
    unsigned int e = state[4], f = state[5], g = state[6], h = state[7];

    for (int i = 0; i < 64; i++) {
        unsigned int s1 = ROTR(e, 6) ^ ROTR(e, 11) ^ ROTR(e, 25);
        unsigned int ch = (e & f) ^ ((~e) & g);
        unsigned int t1 = h + s1 + ch + K[i] + w[i];
        unsigned int s0 = ROTR(a, 2) ^ ROTR(a, 13) ^ ROTR(a, 22);
        unsigned int maj = (a & b) ^ (a & c) ^ (b & c);
        unsigned int t2 = s0 + maj;

        h = g;
        g = f;
        f = e;
        e = d + t1;
        d = c;
        c = b;
        b = a;
        a = t1 + t2;
    }

    state[0] += a;
    state[1] += b;
    state[2] += c;
    state[3] += d;
    state[4] += e;
    state[5] += f;
    state[6] += g;
    state[7] += h;
}

void limb_sha256_init(limb_sha256_ctx *ctx) {
    ctx->state[0] = 0x6a09e667u;
    ctx->state[1] = 0xbb67ae85u;
    ctx->state[2] = 0x3c6ef372u;
    ctx->state[3] = 0xa54ff53au;
    ctx->state[4] = 0x510e527fu;
    ctx->state[5] = 0x9b05688cu;
    ctx->state[6] = 0x1f83d9abu;
    ctx->state[7] = 0x5be0cd19u;
    ctx->bits = 0;
    ctx->buffer_len = 0;
}

void limb_sha256_update(limb_sha256_ctx *ctx, const void *data, unsigned int len) {
    const unsigned char *p = (const unsigned char *)data;

    ctx->bits += (unsigned long long)len * 8;

    while (len > 0) {
        unsigned int space = 64 - ctx->buffer_len;
        unsigned int take = len < space ? len : space;
        for (unsigned int i = 0; i < take; i++)
            ctx->buffer[ctx->buffer_len + i] = p[i];
        ctx->buffer_len += take;
        p += take;
        len -= take;
        if (ctx->buffer_len == 64) {
            transform(ctx->state, ctx->buffer);
            ctx->buffer_len = 0;
        }
    }
}

void limb_sha256_final(limb_sha256_ctx *ctx, unsigned char digest[32]) {
    /* the message length in bits, captured before the padding is fed through update() */
    unsigned long long bits = ctx->bits;

    unsigned char pad = 0x80;
    limb_sha256_update(ctx, &pad, 1);

    unsigned char zero = 0;
    while (ctx->buffer_len != 56)
        limb_sha256_update(ctx, &zero, 1);

    unsigned char len_be[8];
    for (int i = 0; i < 8; i++)
        len_be[i] = (unsigned char)(bits >> ((7 - i) * 8));
    limb_sha256_update(ctx, len_be, 8);

    for (int i = 0; i < 8; i++) {
        digest[i * 4] = (unsigned char)(ctx->state[i] >> 24);
        digest[i * 4 + 1] = (unsigned char)(ctx->state[i] >> 16);
        digest[i * 4 + 2] = (unsigned char)(ctx->state[i] >> 8);
        digest[i * 4 + 3] = (unsigned char)ctx->state[i];
    }
}

void limb_sha256_hex(const unsigned char digest[32], char out[65]) {
    static const char *hex = "0123456789abcdef";
    for (int i = 0; i < 32; i++) {
        out[i * 2] = hex[(digest[i] >> 4) & 0xF];
        out[i * 2 + 1] = hex[digest[i] & 0xF];
    }
    out[64] = 0;
}

int limb_sha256_file(const wchar_t *path, char out_hex[65]) {
    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        LOG("sha256: 无法打开 %s (%lu)", path, GetLastError());
        return 0;
    }

    limb_sha256_ctx ctx;
    limb_sha256_init(&ctx);

    static unsigned char chunk[65536];
    DWORD read = 0;
    for (;;) {
        if (!ReadFile(h, chunk, sizeof(chunk), &read, NULL)) {
            CloseHandle(h);
            LOG("sha256: 读取失败 %s (%lu)", path, GetLastError());
            return 0;
        }
        if (read == 0) break;
        limb_sha256_update(&ctx, chunk, (unsigned int)read);
    }
    CloseHandle(h);

    unsigned char digest[32];
    limb_sha256_final(&ctx, digest);
    limb_sha256_hex(digest, out_hex);
    return 1;
}
