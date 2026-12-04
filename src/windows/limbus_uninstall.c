/*
 * limbus_uninstall.c — "卸载框架并清除所有数据".
 *
 * What is deleted, and why the split:
 *
 *   immediately   LimbusPrivate\ (settings, logs, state, server packages, runtime, static data,
 *                 the account database), BepInEx\ (core, patchers, plugins - the mods the
 *                 launcher synced live there), doorstop_config.ini, framework-manifest.json,
 *                 THIRD-PARTY-NOTICES.md. None of it is mapped into this process yet: the page
 *                 runs before CoreCLR/BepInEx is loaded.
 *
 *   after exit    winhttp.dll (this DLL), baselib.dll and dotnet\ (the CoreCLR the host runs
 *                 from) cannot be deleted while the game process is alive. They are removed by
 *                 a cmd helper that waits until winhttp.dll can be deleted - i.e. until this
 *                 process is gone - then cleans up the rest. No reboot, no admin rights.
 *
 * Deliberately kept: the game itself, Steam's files (StreamingAssets, Unity cache) and the
 * client's local saves under %USERPROFILE%\AppData\LocalLow\ProjectMoon\LimbusCompany - those
 * belong to the game and are shared with the official account.
 *
 * The process exits after uninstalling so the game never starts in a half-removed state.
 *
 * Freestanding build: no CRT, only the shims in ../crt.h + Win32.
 */
#include "limbus_uninstall.h"

#include "../crt.h"
#include "../util/logging.h"
#include "../util/util.h"

#include <windows.h>

#define UNINSTALL_TITLE TEXT("\u5378\u8F7D\u6846\u67B6")

/* ------------------------------------------------------------------ */
/* helpers                                                             */
/* ------------------------------------------------------------------ */

static void game_dir(wchar_t *out) {
    wchar_t *app = program_path();
    wchar_t *dir = get_folder_name(app);
    out[0] = 0;
    if (dir) strcpy(out, dir);
    free(app);
    free(dir);
}

/* Recursively deletes a directory tree. Read-only attributes (the SDK leaves some behind) are
 * cleared first, and RemoveDirectoryW is the last step so a partial failure leaves a usable
 * directory rather than a broken one. */
static void delete_tree(const wchar_t *path) {
    wchar_t pattern[MAX_PATH];
    wsprintfW(pattern, TEXT("%s\\*"), path);

    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(pattern, &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (lstrcmpW(fd.cFileName, TEXT(".")) == 0 || lstrcmpW(fd.cFileName, TEXT("..")) == 0)
                continue;

            wchar_t child[MAX_PATH];
            wsprintfW(child, TEXT("%s\\%s"), path, fd.cFileName);
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                delete_tree(child);
            } else {
                if (fd.dwFileAttributes & FILE_ATTRIBUTE_READONLY)
                    SetFileAttributesW(child, FILE_ATTRIBUTE_NORMAL);
                DeleteFileW(child);
            }
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }

    RemoveDirectoryW(path);
}

/* Same contract as the page's stop_stale_server: kill whatever the last session left running,
 * otherwise the server keeps its package directory open and the delete below fails. */
static void stop_stale_server(const wchar_t *dir) {
    wchar_t path[MAX_PATH];
    wsprintfW(path, TEXT("%s\\LimbusPrivate\\state\\server.pid"), dir);

    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return;

    char pidText[32] = {0};
    DWORD read = 0;
    ReadFile(h, pidText, sizeof(pidText) - 1, &read, NULL);
    CloseHandle(h);
    if (read == 0) return;

    int pid = 0;
    for (DWORD i = 0; i < read && pidText[i] >= '0' && pidText[i] <= '9'; i++)
        pid = pid * 10 + (pidText[i] - '0');
    if (pid <= 0) return;

    HANDLE process = OpenProcess(PROCESS_TERMINATE, FALSE, (DWORD)pid);
    if (process) {
        TerminateProcess(process, 0);
        CloseHandle(process);
    }
}

/* Writes the cleanup script next to the temp files and starts it detached. The script waits
 * until winhttp.dll can be deleted, which is exactly "the game process is gone". */
static int spawn_cleanup(const wchar_t *dir) {
    wchar_t temp[MAX_PATH];
    DWORD n = GetTempPathW(MAX_PATH, temp);
    if (n == 0 || n >= MAX_PATH) return 0;

    wchar_t bat[MAX_PATH];
    wsprintfW(bat, TEXT("%slp_uninstall_%lx.bat"), temp, GetCurrentProcessId());

    wchar_t *script = (wchar_t *)malloc(sizeof(wchar_t) * 4096);
    if (!script) return 0;

    /* %% is one literal percent for wsprintfW; the matching batch syntax is %n%. */
    wsprintfW(script,
              TEXT("@echo off\r\n"
                   "set n=0\r\n"
                   ":wait\r\n"
                   "del /f /q \"%s\\winhttp.dll\" >nul 2>&1\r\n"
                   "if not exist \"%s\\winhttp.dll\" goto unlocked\r\n"
                   "set /a n+=1\r\n"
                   "if %%n%% GEQ 900 exit\r\n"
                   "ping -n 2 127.0.0.1 >nul\r\n"
                   "goto wait\r\n"
                   ":unlocked\r\n"
                   "del /f /q \"%s\\winhttp.dll_\" >nul 2>&1\r\n"
                   "del /f /q \"%s\\baselib.dll\" >nul 2>&1\r\n"
                   "del /f /q \"%s\\framework-manifest.json\" >nul 2>&1\r\n"
                   "rmdir /s /q \"%s\\dotnet\" >nul 2>&1\r\n"
                   "del /f /q \"%%~f0\" >nul 2>&1\r\n"),
              dir, dir, dir, dir, dir, dir);

    int ok = 0;
    HANDLE out = CreateFileW(bat, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (out != INVALID_HANDLE_VALUE) {
        /* cmd.exe reads the script in the OEM code page, which is also what converts here */
        int bytes = WideCharToMultiByte(CP_OEMCP, 0, script, -1, NULL, 0, NULL, NULL);
        if (bytes > 0) {
            char *ansi = (char *)malloc((size_t)bytes);
            if (ansi) {
                WideCharToMultiByte(CP_OEMCP, 0, script, -1, ansi, bytes, NULL, NULL);
                DWORD written = 0;
                ok = WriteFile(out, ansi, (DWORD)(bytes - 1), &written, NULL) != 0;
                free(ansi);
            }
        }
        CloseHandle(out);
    }
    free(script);
    if (!ok) return 0;

    wchar_t cmd[MAX_PATH * 2];
    wsprintfW(cmd, TEXT("cmd.exe /d /s /c \"\"%s\"\""), bat);

    STARTUPINFOW si;
    memset(&si, 0, sizeof(si));
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;

    PROCESS_INFORMATION pi;
    memset(&pi, 0, sizeof(pi));

    ok = CreateProcessW(NULL, cmd, NULL, NULL, FALSE,
                        CREATE_NO_WINDOW | CREATE_NEW_PROCESS_GROUP,
                        NULL, NULL, &si, &pi) != 0;
    if (ok) {
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }

    return ok;
}

/* ------------------------------------------------------------------ */
/* entry                                                               */
/* ------------------------------------------------------------------ */

void limbus_uninstall_run(HWND owner) {
    wchar_t dir[MAX_PATH];
    game_dir(dir);
    if (!*dir) return;

    if (MessageBoxW(owner,
                    TEXT("\u5378\u8F7D\u6846\u67B6\u5E76\u6E05\u9664\u6240\u6709\u6570\u636E\uFF1F\r\n"
                         "\r\n"
                         "\u4F1A\u5220\u9664\uFF1A\r\n"
                         "  \u00B7 LimbusPrivate\\\uFF08\u8BBE\u7F6E\u3001\u670D\u52A1\u7AEF\u3001"
                         "\u9759\u6001\u6570\u636E\u3001\u8D26\u53F7\u5B58\u6863\uFF09\r\n"
                         "  \u00B7 BepInEx\\\uFF08\u5305\u542B\u4F60\u81EA\u5DF1\u653E\u7684\u6A21\u7EC4\uFF09\r\n"
                         "  \u00B7 dotnet\\\u3001winhttp.dll\u3001doorstop_config.ini\r\n"
                         "\r\n"
                         "\u4E0D\u4F1A\u5220\uFF1A\u6E38\u620F\u672C\u4F53\u3001Steam \u6587\u4EF6\u3001"
                         "\u5BA2\u6237\u7AEF\u672C\u5730\u5B58\u6863\u3002\r\n"
                         "\r\n"
                         "\u786E\u8BA4\u540E\u6E38\u620F\u4F1A\u7ACB\u5373\u5173\u95ED\u3002"),
                    UNINSTALL_TITLE, MB_ICONWARNING | MB_YESNO | MB_DEFBUTTON2) != IDYES) {
        return;
    }

    /* the log file lives inside LimbusPrivate\ and would otherwise stay locked */
    free_logger();

    stop_stale_server(dir);

    wchar_t path[MAX_PATH];
    wsprintfW(path, TEXT("%s\\LimbusPrivate"), dir);
    delete_tree(path);

    wsprintfW(path, TEXT("%s\\BepInEx"), dir);
    delete_tree(path);

    wsprintfW(path, TEXT("%s\\doorstop_config.ini"), dir);
    DeleteFileW(path);

    wsprintfW(path, TEXT("%s\\framework-manifest.json"), dir);
    DeleteFileW(path);

    wsprintfW(path, TEXT("%s\\THIRD-PARTY-NOTICES.md"), dir);
    DeleteFileW(path);

    /* winhttp.dll / baselib.dll / dotnet\ are still mapped into this process */
    int helper = spawn_cleanup(dir);

    MessageBoxW(NULL,
                helper ? TEXT("\u5DF2\u5220\u9664\u6846\u67B6\u4E0E\u6570\u636E\u3002\r\n"
                              "\u5269\u4E0B\u88AB\u6E38\u620F\u5360\u7528\u7684\u6587\u4EF6"
                              "\uFF08winhttp.dll \u7B49\uFF09\u4F1A\u5728\u6E38\u620F\u9000\u51FA"
                              "\u540E\u81EA\u52A8\u6E05\u7406\u3002")
                        : TEXT("\u5DF2\u5220\u9664\u6846\u67B6\u4E0E\u6570\u636E\u3002\r\n"
                               "\u4F46\u6E05\u7406\u811A\u672C\u6CA1\u80FD\u542F\u52A8\uFF1A"
                               "\u8BF7\u624B\u52A8\u5220\u9664 winhttp.dll\u3001baselib.dll "
                               "\u548C dotnet\\ \u76EE\u5F55\u3002"),
                UNINSTALL_TITLE, MB_ICONINFORMATION | MB_OK);

    ExitProcess(0);
}
