/*
 * limbus_zip.c — zip extraction for the framework self-update (miniz wrapper).
 *
 * Freestanding build: no CRT, only the shims in wincrt.c + Win32. The archive is read
 * into memory (the framework pack is ~40 MB) because the freestanding build has no
 * FILE*; miniz is compiled without its stdio layer for the same reason.
 *
 * NOTE: miniz.h pulls in <stdio.h>, so this TU must not include ../crt.h — that header
 * redeclares fopen/fread/fclose with the doorstop shim signatures. malloc/free come
 * from the shim objects at link time and are declared by miniz's <stdlib.h> include.
 */
#include "vendor/miniz/miniz.h" /* first: it must see the plain C names, not our macros */

#include "limbus_zip.h"

#include "../util/logging.h"
#include "../util/util.h"
#include "limbus_str.h"

#include <windows.h>

#define LP_PATH 1024

/* UTF-8 error text for the callers that log it; the messages land in logs only. */
static void err_text(char *err, int cap, const wchar_t *text) {
    if (!err || cap <= 0) return;
    int n = WideCharToMultiByte(CP_UTF8, 0, text, -1, err, cap, NULL, NULL);
    if (n <= 0) err[0] = 0;
}

static unsigned char *read_all(const wchar_t *path, unsigned int *size_out) {
    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return NULL;

    LARGE_INTEGER size;
    size.QuadPart = 0;
    if (!GetFileSizeEx(h, &size) || size.QuadPart <= 0 || size.QuadPart > 0x40000000LL) {
        CloseHandle(h);
        return NULL;
    }

    unsigned char *buf = (unsigned char *)malloc((size_t)size.QuadPart);
    if (!buf) {
        CloseHandle(h);
        return NULL;
    }

    DWORD total = 0;
    while (total < (DWORD)size.QuadPart) {
        DWORD read = 0;
        if (!ReadFile(h, buf + total, (DWORD)size.QuadPart - total, &read, NULL) || read == 0) {
            free(buf);
            CloseHandle(h);
            return NULL;
        }
        total += read;
    }
    CloseHandle(h);
    *size_out = total;
    return buf;
}

/* Creates <dir> and every parent, one component at a time. */
static void ensure_dir_tree(const wchar_t *path) {
    wchar_t buf[LP_PATH];
    lstrcpynW(buf, path, LP_PATH);

    for (int i = 1; buf[i]; i++) {
        if (buf[i] != L'\\') continue;
        buf[i] = 0;
        CreateDirectoryW(buf, NULL);
        buf[i] = L'\\';
    }
    CreateDirectoryW(buf, NULL);
}

/* Rejects anything that could escape dest_dir, then converts '/' to '\'. */
static int sanitize_name(const char *raw, wchar_t *out, int cap) {
    if (!raw || !raw[0]) return 0;
    if (raw[0] == '/' || raw[0] == '\\') return 0;
    if (raw[0] && raw[1] == ':') return 0; /* drive letter */

    int len = 0;
    /* reject ".." as a whole path element */
    for (int i = 0; raw[i]; i++) {
        len = i;
        if (raw[i] != '.') continue;
        if (raw[i + 1] != '.') continue;
        int before_ok = (i == 0) || raw[i - 1] == '/' || raw[i - 1] == '\\';
        int after_ok = (raw[i + 2] == 0) || raw[i + 2] == '/' || raw[i + 2] == '\\';
        if (before_ok && after_ok) return 0;
    }
    (void)len;
    if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, raw, -1, out, cap) <= 0) {
        if (MultiByteToWideChar(CP_ACP, 0, raw, -1, out, cap) <= 0) return 0;
    }
    for (int i = 0; out[i]; i++)
        if (out[i] == L'/') out[i] = L'\\';

    /* trailing separator (directory entry) is dropped by the caller via stat */
    return 1;
}

typedef struct {
    HANDLE h;
    int ok;
} sink;

static size_t write_chunk(void *opaque, mz_uint64 ofs, const void *buf, size_t n) {
    (void)ofs;
    sink *s = (sink *)opaque;
    if (!s->ok) return 0;
    DWORD written = 0;
    if (!WriteFile(s->h, buf, (DWORD)n, &written, NULL) || written != (DWORD)n) {
        s->ok = 0;
        return 0;
    }
    return n;
}

int limb_zip_extract(const wchar_t *zip_path, const wchar_t *dest_dir, limb_zip_progress cb,
                     void *user, char *err, int err_cap) {
    if (err && err_cap > 0) err[0] = 0;

    unsigned int size = 0;
    unsigned char *data = read_all(zip_path, &size);
    if (!data) {
        err_text(err, err_cap, TEXT("无法读取下载的压缩包"));
        LOG("zip: 无法读取 %s", zip_path);
        return 0;
    }

    mz_zip_archive zip;
    memset(&zip, 0, sizeof(zip));
    if (!mz_zip_reader_init_mem(&zip, data, size, 0)) {
        err_text(err, err_cap, TEXT("压缩包格式无法识别"));
        LOG("zip: mz_zip_reader_init_mem 失败（%s）", zip_path);
        free(data);
        return 0;
    }

    ensure_dir_tree(dest_dir);

    mz_uint count = mz_zip_reader_get_num_files(&zip);
    wchar_t target[LP_PATH];
    for (mz_uint i = 0; i < count; i++) {
        mz_zip_archive_file_stat st;
        if (!mz_zip_reader_file_stat(&zip, i, &st)) {
            err_text(err, err_cap, TEXT("压缩包目录项损坏"));
            mz_zip_reader_end(&zip);
            free(data);
            return 0;
        }

        wchar_t rel[LP_PATH];
        if (!sanitize_name(st.m_filename, rel, LP_PATH)) {
            LOG("zip: 跳过不安全的条目 %s", st.m_filename);
            continue;
        }

        if (cb && !cb(rel, (int)i, (int)count, user)) {
            mz_zip_reader_end(&zip);
            free(data);
            return -2;
        }

        StringCchPrintfW(target, STR_LEN(target), TEXT("%s\\%s"), dest_dir, rel);

        if (mz_zip_reader_is_file_a_directory(&zip, i) || st.m_is_directory) {
            ensure_dir_tree(target);
            continue;
        }

        /* parent chain (entry names are relative, so the last separator is the file) */
        wchar_t dir[LP_PATH];
        lstrcpynW(dir, target, LP_PATH);
        for (int k = lstrlenW(dir) - 1; k > 0; k--) {
            if (dir[k] != L'\\') continue;
            dir[k] = 0;
            ensure_dir_tree(dir);
            break;
        }

        HANDLE h = CreateFileW(target, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                               FILE_ATTRIBUTE_NORMAL, NULL);
        if (h == INVALID_HANDLE_VALUE) {
            err_text(err, err_cap, TEXT("无法写入解压出的文件"));
            LOG("zip: 无法创建 %s (%lu)", target, GetLastError());
            mz_zip_reader_end(&zip);
            free(data);
            return 0;
        }

        sink s;
        s.h = h;
        s.ok = 1;
        mz_bool ok = mz_zip_reader_extract_to_callback(&zip, i, write_chunk, &s, 0);
        CloseHandle(h);
        if (!ok || !s.ok) {
            err_text(err, err_cap, TEXT("解压失败（条目数据损坏）"));
            LOG("zip: 解压失败 %s", target);
            mz_zip_reader_end(&zip);
            free(data);
            return 0;
        }
    }

    mz_zip_reader_end(&zip);
    free(data);
    LOG("zip: 解压完成 %s -> %s（%u 项）", zip_path, dest_dir, (unsigned)count);
    return 1;
}
