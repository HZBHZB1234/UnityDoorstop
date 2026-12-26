/*
 * Offline end-to-end check of the runtime IL2CPP export-name recovery.
 *
 * Loads UnityPlayer.dll and GameAssembly.dll as in-memory images (the same
 * layout the loader produces), then runs the real il2cpp_scan.c + il2cpp_map.c
 * code against the current game build. No game process is started.
 *
 * Build (from the doorstop directory):
 *   gcc -O2 -o tests\il2cpp_scan_recovery.exe tests\il2cpp_scan_recovery.c ^
 *       src\windows\wincrt.c src\windows\logger.c -Isrc -Isrc/windows -Isrc/util ^
 *       -DUNICODE -DVERBOSE -std=gnu11 -nostdlib -lgcc -lkernel32 -luser32 ^
 *       -Wl,-e,main -Wno-error
 *
 * Usage: il2cpp_scan_recovery <UnityPlayer.dll> <GameAssembly.dll> <out_dir>
 */
#include <windows.h>

#include "il2cpp_scan.h"
#include "il2cpp_map.h"
#include "il2cpp_slots.h"

/* GetProcAddress replacement: resolve from the in-memory export table. */
static void *image_getproc(HMODULE module, LPCSTR name) {
    PIMAGE_DOS_HEADER dos = (PIMAGE_DOS_HEADER)module;
    if (!dos || dos->e_magic != IMAGE_DOS_SIGNATURE)
        return NULL;
    PIMAGE_NT_HEADERS nt = (PIMAGE_NT_HEADERS)((BYTE *)module + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE)
        return NULL;
    IMAGE_DATA_DIRECTORY *exp =
        &nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT];
    if (!exp->VirtualAddress)
        return NULL;
    PIMAGE_EXPORT_DIRECTORY dir =
        (PIMAGE_EXPORT_DIRECTORY)((BYTE *)module + exp->VirtualAddress);
    DWORD *names = (DWORD *)((BYTE *)module + dir->AddressOfNames);
    DWORD *funcs = (DWORD *)((BYTE *)module + dir->AddressOfFunctions);
    WORD *ords = (WORD *)((BYTE *)module + dir->AddressOfNameOrdinals);
    for (DWORD i = 0; i < dir->NumberOfNames; i++) {
        const char *n = (const char *)((BYTE *)module + names[i]);
        if (n && lstrcmpA(n, name) == 0)
            return (void *)((BYTE *)module + funcs[ords[i]]);
    }
    return NULL;
}

#define GetProcAddress image_getproc

#include "il2cpp_scan.c"
#include "il2cpp_map.c"

/* -nostdlib test harness: libgcc references atexit for a destructor. */
int atexit(void (*fn)(void)) {
    (void)fn;
    return 0;
}

static HMODULE load_image(const wchar_t *path) {
    HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE)
        return NULL;
    DWORD size = GetFileSize(f, NULL);
    if (size == INVALID_FILE_SIZE || size < 0x1000) {
        CloseHandle(f);
        return NULL;
    }
    BYTE *raw = (BYTE *)malloc(size);
    if (!raw) {
        CloseHandle(f);
        return NULL;
    }
    DWORD got = 0;
    ReadFile(f, raw, size, &got, NULL);
    CloseHandle(f);
    if (got != size) {
        free(raw);
        return NULL;
    }
    PIMAGE_DOS_HEADER dos = (PIMAGE_DOS_HEADER)raw;
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) {
        free(raw);
        return NULL;
    }
    PIMAGE_NT_HEADERS nt = (PIMAGE_NT_HEADERS)(raw + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) {
        free(raw);
        return NULL;
    }
    SIZE_T img_size = nt->OptionalHeader.SizeOfImage;
    BYTE *base = (BYTE *)malloc(img_size);
    if (!base) {
        free(raw);
        return NULL;
    }
    memset(base, 0, img_size);

    DWORD header_end = 0x1000;
    PIMAGE_SECTION_HEADER sec = IMAGE_FIRST_SECTION(nt);
    for (WORD i = 0; i < nt->FileHeader.NumberOfSections; i++, sec++) {
        if (sec->PointerToRawData && sec->PointerToRawData < header_end)
            header_end = sec->PointerToRawData;
    }
    DWORD head = size < header_end ? size : header_end;
    memcpy(base, raw, head);

    sec = IMAGE_FIRST_SECTION(nt);
    for (WORD i = 0; i < nt->FileHeader.NumberOfSections; i++, sec++) {
        if (!sec->PointerToRawData || !sec->SizeOfRawData)
            continue;
        DWORD off = sec->VirtualAddress;
        DWORD n = sec->SizeOfRawData;
        if (off + n > img_size)
            n = img_size - off;
        memcpy(base + off, raw + sec->PointerToRawData, n);
    }
    free(raw);
    return (HMODULE)base;
}

static void out_line(HANDLE h, const char *s) {
    DWORD w = 0;
    WriteFile(h, s, (DWORD)str_len(s), &w, NULL);
    WriteFile(h, "\n", 1, &w, NULL);
}

int main(void) {
    init_crt();
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    char line[512];
    int argc = 0;
    LPWSTR *argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (argc < 4) {
        out_line(out, "usage: il2cpp_scan_recovery <player> <game> <out_dir>");
        return 2;
    }
    HMODULE player = load_image(argv[1]);
    HMODULE game = load_image(argv[2]);
    if (!player || !game) {
        out_line(out, "failed to load images");
        return 3;
    }
    if (!il2cpp_scan_recover(player, game, argv[3])) {
        out_line(out, "recover failed");
        return 1;
    }
    /* Reject duplicate standard names or obfuscated names: either would make
     * one half of the map silently wrong. */
    int dup_std = 0, dup_obf = 0;
    for (int i = 0; i < il2cpp_map_count(); i++)
        for (int j = i + 1; j < il2cpp_map_count(); j++) {
            if (lstrcmpA(il2cpp_map_standard_at(i), il2cpp_map_standard_at(j)) == 0)
                dup_std = 1;
            if (lstrcmpA(il2cpp_map_obfuscated_at(i), il2cpp_map_obfuscated_at(j)) == 0)
                dup_obf = 1;
        }
    wsprintfA(line, "count=%d expected=%d init=%s dup_std=%d dup_obf=%d",
              il2cpp_map_count(), IL2CPP_SLOTS_COUNT,
              il2cpp_map_obfuscated("il2cpp_init"), dup_std, dup_obf);
    out_line(out, line);
    if (il2cpp_map_count() != IL2CPP_SLOTS_COUNT || dup_std || dup_obf)
        return 1;
    return 0;
}
