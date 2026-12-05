/*
 * limbus_http.c — HTTPS through WinINet, loaded from System32 at runtime.
 *
 * Freestanding build: no CRT, only the shims in ../crt.h, Win32 and wininet.dll's
 * exports (resolved with GetProcAddress; the proxy DLL gains no import entry, and
 * a wininet.dll dropped into the game folder can never be picked up).
 */
#include "limbus_http.h"

#include "../crt.h"
#include "../util/logging.h"
#include "../util/util.h"
#include "limbus_str.h"

#include <windows.h>
#include <wininet.h>

/* LOAD_LIBRARY_SEARCH_SYSTEM32 is Win8+, but the numeric value is stable and the
 * fallback below covers old systems anyway. */
#ifndef LOAD_LIBRARY_SEARCH_SYSTEM32
#define LOAD_LIBRARY_SEARCH_SYSTEM32 0x00000800
#endif

#define CONNECT_TIMEOUT_MS 8000
#define IO_TIMEOUT_MS 20000
#define CHUNK 65536

typedef struct {
    HINSTANCE mod;
    HINTERNET session;
    HINTERNET (WINAPI *pOpen)(LPCWSTR, DWORD, LPCWSTR, LPCWSTR, DWORD);
    HINTERNET (WINAPI *pOpenUrl)(HINTERNET, LPCWSTR, LPCWSTR, DWORD, DWORD_PTR, DWORD);
    BOOL (WINAPI *pRead)(HINTERNET, LPVOID, DWORD, LPDWORD);
    BOOL (WINAPI *pQuery)(HINTERNET, DWORD, LPVOID, LPDWORD, LPDWORD);
    BOOL (WINAPI *pClose)(HINTERNET);
    BOOL (WINAPI *pSetOption)(HINTERNET, DWORD, LPVOID, DWORD);
} http_api;

static http_api g_api;
static wchar_t g_agent[64] = L"PortableLethe";

static int load_proc(const char *name, void **fn) {
    *fn = (void *)GetProcAddress(g_api.mod, name);
    return *fn != NULL;
}

int limb_http_init(const wchar_t *user_agent) {
    if (g_api.session) return 1;
    if (user_agent && user_agent[0]) lstrcpynW(g_agent, user_agent, 64);

    if (!g_api.mod) {
        g_api.mod = LoadLibraryExW(L"wininet.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!g_api.mod) {
            /* very old systems: pin the fully qualified system path instead */
            wchar_t path[MAX_PATH];
            UINT n = GetSystemDirectoryW(path, MAX_PATH - 16);
            if (n == 0 || n >= MAX_PATH - 16) {
                LOG("http: 无法定位系统目录");
                return 0;
            }
            lstrcatW(path, TEXT("\\wininet.dll"));
            g_api.mod = LoadLibraryW(path);
            if (!g_api.mod) {
                LOG("http: 无法加载 wininet.dll (%lu)", GetLastError());
                return 0;
            }
        }

        if (!load_proc("InternetOpenW", (void **)&g_api.pOpen)
            || !load_proc("InternetOpenUrlW", (void **)&g_api.pOpenUrl)
            || !load_proc("InternetReadFile", (void **)&g_api.pRead)
            || !load_proc("HttpQueryInfoW", (void **)&g_api.pQuery)
            || !load_proc("InternetCloseHandle", (void **)&g_api.pClose)
            || !load_proc("InternetSetOptionW", (void **)&g_api.pSetOption)) {
            LOG("http: wininet.dll 缺少需要的导出");
            FreeLibrary(g_api.mod);
            g_api.mod = NULL;
            return 0;
        }
    }

    /* PRECONFIG: honour the user's own proxy settings, like any normal client */
    g_api.session = g_api.pOpen(g_agent, INTERNET_OPEN_TYPE_PRECONFIG, NULL, NULL, 0);
    if (!g_api.session) {
        LOG("http: InternetOpen 失败 (%lu)", GetLastError());
        return 0;
    }

    DWORD ms = CONNECT_TIMEOUT_MS;
    g_api.pSetOption(g_api.session, INTERNET_OPTION_CONNECT_TIMEOUT, &ms, sizeof(ms));
    ms = IO_TIMEOUT_MS;
    g_api.pSetOption(g_api.session, INTERNET_OPTION_RECEIVE_TIMEOUT, &ms, sizeof(ms));
    g_api.pSetOption(g_api.session, INTERNET_OPTION_SEND_TIMEOUT, &ms, sizeof(ms));
    return 1;
}

void limb_http_free(void) {
    if (g_api.session && g_api.pClose) {
        g_api.pClose(g_api.session);
        g_api.session = NULL;
    }
}

static void set_err(wchar_t *err, int cap, const wchar_t *text, unsigned long code) {
    if (!err || cap <= 0) return;
    StringCchPrintfW(err, (size_t)cap, TEXT("%s (%lu)"), text, code);
}

static HINTERNET open_url(const wchar_t *url, int *status, wchar_t *err, int err_cap) {
    if (!g_api.session && !limb_http_init(NULL)) {
        set_err(err, err_cap, TEXT("网络组件不可用"), 0);
        return NULL;
    }

    HINTERNET h = g_api.pOpenUrl(g_api.session, url, NULL, 0,
                                 INTERNET_FLAG_RELOAD | INTERNET_FLAG_NO_CACHE_WRITE
                                     | INTERNET_FLAG_NO_UI | INTERNET_FLAG_KEEP_CONNECTION,
                                 0);
    if (!h) {
        DWORD code = GetLastError();
        set_err(err, err_cap, TEXT("无法连接更新服务器"), code);
        LOG("http: 打开 %s 失败 (%lu)", url, code);
        return NULL;
    }

    DWORD http_status = 0;
    DWORD len = sizeof(http_status);
    if (g_api.pQuery(h, HTTP_QUERY_STATUS_CODE | HTTP_QUERY_FLAG_NUMBER, &http_status, &len, NULL))
        *status = (int)http_status;
    else
        *status = 0;

    return h;
}

static long long content_length(HINTERNET h) {
    wchar_t text[32];
    DWORD len = sizeof(text) - sizeof(wchar_t);
    if (!g_api.pQuery(h, HTTP_QUERY_CONTENT_LENGTH, text, &len, NULL)) return -1;
    text[len / sizeof(wchar_t)] = 0;

    long long value = 0;
    for (int i = 0; text[i] >= L'0' && text[i] <= L'9'; i++)
        value = value * 10 + (text[i] - L'0');
    return value > 0 ? value : -1;
}

int limb_http_get(const wchar_t *url, char *out, int cap, int *out_len, int *status, wchar_t *err,
                  int err_cap) {
    if (out_len) *out_len = 0;
    if (status) *status = 0;
    if (!out || cap <= 1) return LIMB_HTTP_FAIL;

    HINTERNET h = open_url(url, status, err, err_cap);
    if (!h) return LIMB_HTTP_FAIL;

    if (status && (*status < 200 || *status >= 300)) {
        set_err(err, err_cap, TEXT("更新服务器返回 HTTP"), (unsigned long)*status);
        g_api.pClose(h);
        return LIMB_HTTP_FAIL;
    }

    int total = 0;
    for (;;) {
        DWORD read = 0;
        if (!g_api.pRead(h, out + total, (DWORD)(cap - 1 - total), &read)) {
            set_err(err, err_cap, TEXT("读取响应失败"), GetLastError());
            g_api.pClose(h);
            return LIMB_HTTP_FAIL;
        }
        if (read == 0) break;
        total += (int)read;
        if (total >= cap - 1) break; /* manifest-sized documents only */
    }
    out[total] = 0;
    if (out_len) *out_len = total;

    g_api.pClose(h);
    return LIMB_HTTP_OK;
}

int limb_http_download(const wchar_t *url, const wchar_t *path, limb_http_progress cb, void *user,
                       int *status, long long *total_out, wchar_t *err, int err_cap) {
    if (status) *status = 0;
    if (total_out) *total_out = -1;

    HINTERNET h = open_url(url, status, err, err_cap);
    if (!h) return LIMB_HTTP_FAIL;

    if (status && (*status < 200 || *status >= 300)) {
        set_err(err, err_cap, TEXT("更新服务器返回 HTTP"), (unsigned long)*status);
        g_api.pClose(h);
        return LIMB_HTTP_FAIL;
    }

    long long total = content_length(h);
    if (total_out) *total_out = total;

    HANDLE file = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL,
                              NULL);
    if (file == INVALID_HANDLE_VALUE) {
        set_err(err, err_cap, TEXT("无法创建下载文件"), GetLastError());
        g_api.pClose(h);
        return LIMB_HTTP_FAIL;
    }

    static char buffer[CHUNK];
    long long got = 0;
    int result = LIMB_HTTP_OK;
    for (;;) {
        DWORD read = 0;
        if (!g_api.pRead(h, buffer, CHUNK, &read)) {
            set_err(err, err_cap, TEXT("下载中断"), GetLastError());
            result = LIMB_HTTP_FAIL;
            break;
        }
        if (read == 0) break;

        DWORD written = 0;
        if (!WriteFile(file, buffer, read, &written, NULL) || written != read) {
            set_err(err, err_cap, TEXT("写入下载文件失败"), GetLastError());
            result = LIMB_HTTP_FAIL;
            break;
        }
        got += read;

        if (cb && !cb(got, total, user)) {
            result = LIMB_HTTP_CANCEL;
            break;
        }
    }

    CloseHandle(file);
    g_api.pClose(h);

    if (result == LIMB_HTTP_OK && got == 0) {
        set_err(err, err_cap, TEXT("下载内容为空"), 0);
        return LIMB_HTTP_FAIL;
    }
    if (result != LIMB_HTTP_OK) DeleteFileW(path);
    return result;
}
