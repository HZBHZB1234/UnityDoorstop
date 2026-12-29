#include "entrypoint.h"
#include "../bootstrap.h"
#include "../config/config.h"
#include "../crt.h"
#include "../util/logging.h"
#include "../util/paths.h"
#include "hook.h"
#include "il2cpp_map.h"
#include "il2cpp_scan.h"
#include "minhook/MinHook.h"
#include "proxy/proxy.h"

/**
 * @brief Ensures current working directory is the game folder
 *
 * In some cases (e.g. custom launchers), the CWD (current working directory)
 * is not the same as Unity default. This can break invokable DLLs and even
 * Unity itself. This fix ensures current working directory is the same as
 * application directory and fixes it if not.
 *
 * @return bool_t Whether CWD was changed to match program directory.
 */
bool_t fix_cwd() {
    char_t *app_path = program_path();
    char_t *app_dir = get_folder_name(app_path);
    bool_t fixed_cwd = FALSE;
    char_t *working_dir = get_working_dir();

    if (strcmpi(app_dir, working_dir) != 0) {
        fixed_cwd = TRUE;
        SetCurrentDirectory(app_dir);
    }

    free(app_path);
    free(app_dir);
    free(working_dir);
    return fixed_cwd;
}

#define LOG_FILE_CMD_START L" -logFile \""
#define LOG_FILE_CMD_START_LEN STR_LEN(LOG_FILE_CMD_START)
#define LOG_FILE_CMD_EXTRA 1024

#define LOG_FILE_CMD_END L"\\output_log.txt\""
#define LOG_FILE_CMD_END_LEN STR_LEN(LOG_FILE_CMD_END)

char_t *default_boot_config_path = NULL;

char_t *new_cmdline_args = NULL;
char *new_cmdline_args_narrow = NULL;

LPWSTR WINAPI get_command_line_hook() {
    if (new_cmdline_args)
        return new_cmdline_args;
    return GetCommandLineW();
}

LPSTR WINAPI get_command_line_hook_narrow() {
    if (new_cmdline_args_narrow)
        return new_cmdline_args_narrow;
    return GetCommandLineA();
}

HANDLE stdout_handle;
bool_t WINAPI close_handle_hook(void *handle) {
    if (stdout_handle && handle == stdout_handle)
        return TRUE;
    return CloseHandle(handle);
}

HANDLE WINAPI create_file_hook(LPCWSTR lpFileName, DWORD dwDesiredAccess,
                               DWORD dwShareMode,
                               LPSECURITY_ATTRIBUTES lpSecurityAttributes,
                               DWORD dwCreationDisposition,
                               DWORD dwFlagsAndAttributes,
                               HANDLE hTemplateFile) {
    LPCWSTR actual_file_name = lpFileName;

    char_t *normalised_path = calloc(strlen(lpFileName) + 1, sizeof(char_t));
    memset(normalised_path, 0, (strlen(lpFileName) + 1) * sizeof(char_t));
    strcpy(normalised_path, lpFileName);
    for (size_t i = 0; i < strlen(normalised_path); i++) {
        if (normalised_path[i] == L'/') {
            normalised_path[i] = L'\\';
        }
    }

    if (strcmpi(normalised_path, default_boot_config_path) == 0) {
        actual_file_name = config.boot_config_override;
        LOG("Overriding boot.config to %s", actual_file_name);
    }

    free(normalised_path);

    return CreateFileW(actual_file_name, dwDesiredAccess, dwShareMode,
                       lpSecurityAttributes, dwCreationDisposition,
                       dwFlagsAndAttributes, hTemplateFile);
}

HANDLE WINAPI create_file_hook_narrow(
    void *lpFileName, DWORD dwDesiredAccess, DWORD dwShareMode,
    LPSECURITY_ATTRIBUTES lpSecurityAttributes, DWORD dwCreationDisposition,
    DWORD dwFlagsAndAttributes, HANDLE hTemplateFile) {
    void *actual_file_name = lpFileName;
    char *narrowed_boot_config_override = NULL;

    char_t *widened_filename = widen(lpFileName);
    char_t *normalised_path =
        calloc(strlen(widened_filename) + 1, sizeof(char_t));
    memset(normalised_path, 0, (strlen(widened_filename) + 1) * sizeof(char_t));
    strcpy(normalised_path, widened_filename);
    free(widened_filename);

    for (size_t i = 0; i < strlen(normalised_path); i++) {
        if (normalised_path[i] == L'/') {
            normalised_path[i] = L'\\';
        }
    }

    if (strcmpi(normalised_path, default_boot_config_path) == 0) {
        narrowed_boot_config_override = narrow(config.boot_config_override);
        actual_file_name = narrowed_boot_config_override;
        LOG("Overriding boot.config to %s", actual_file_name);
    }

    free(normalised_path);

    HANDLE result = CreateFileA(actual_file_name, dwDesiredAccess, dwShareMode,
                                lpSecurityAttributes, dwCreationDisposition,
                                dwFlagsAndAttributes, hTemplateFile);

    if (narrowed_boot_config_override)
        free(narrowed_boot_config_override);

    return result;
}

void capture_mono_path(void *handle) {
    char_t *result;
    get_module_path(handle, &result, NULL, 0);
    setenv(TEXT("DOORSTOP_MONO_LIB_PATH"), result, TRUE);
}

bool_t initialized = FALSE;
void *WINAPI get_proc_address_detour(void *module, char *name) {
    // If the lpProcName pointer contains an ordinal rather than a string,
    // high-word value of the pointer is zero (see PR #66)
#define REDIRECT_INIT(init_name, init_func, target, extra_init)                \
    if (HIWORD(name) && lstrcmpA(name, init_name) == 0) {                      \
        if (!initialized) {                                                    \
            initialized = TRUE;                                                \
            LOG("Got %S at %p", init_name, module);                            \
            extra_init;                                                        \
            init_func(module);                                                 \
            LOG("Loaded all runtime functions\n")                              \
        }                                                                      \
        return (void *)(target);                                               \
    }

    REDIRECT_INIT("il2cpp_init", load_il2cpp_funcs, init_il2cpp, {});
    REDIRECT_INIT("mono_jit_init_version", load_mono_funcs, init_mono,
                  capture_mono_path(module));
    REDIRECT_INIT("mono_image_open_from_data_with_name", load_mono_funcs,
                  hook_mono_image_open_from_data_with_name,
                  capture_mono_path(module));
    REDIRECT_INIT("mono_jit_parse_options", load_mono_funcs,
                  hook_mono_jit_parse_options, capture_mono_path(module));
    REDIRECT_INIT("mono_debug_init", load_mono_funcs, hook_mono_debug_init,
                  capture_mono_path(module));

    return (void *)GetProcAddress(module, name);
#undef REDIRECT_INIT
}

/* ------------------------------------------------------------------ */
/* Obfuscated IL2CPP support (migrated from Zylarnex)                  */
/*                                                                    */
/* GameAssembly's export table only has per-build OBFUSCATED il2cpp_*   */
/* names. The engine and managed code resolve STANDARD names. We bridge */
/* both sides at runtime:                                              */
/*   - scan UnityPlayer's export-resolver topology to recover the       */
/*     standard -> obfuscated map (never read a static map as input)    */
/*   - translate kernelbase!GetProcAddress for GameAssembly lookups     */
/*   - gate the obfuscated il2cpp_init export so CoreCLR starts at the  */
/*     right time, without the loader-lock race the old polling-only   */
/*     approach had.                                                   */
/* ------------------------------------------------------------------ */

typedef FARPROC(WINAPI *gpa_t)(HMODULE, LPCSTR);
/*
 * CoreCLR imports GetProcAddress from KERNEL32.dll, whose export is a stub
 * that jumps to KERNELBASE. Hooking only kernelbase misses every P/Invoke
 * import (NativeLibrary.GetExport calls the kernel32 stub), so both targets
 * must be covered. Each hook has its own trampoline; the detours dispatch to
 * the matching original.
 */
static gpa_t g_orig_getproc_k32 = NULL;
static gpa_t g_orig_getproc_kb = NULL;
static HMODULE g_ga = NULL;
static volatile LONG g_getproc_hooked = 0;
static int g_il2cpp_hooked = 0;

static bool_t ensure_minhook(void) {
    static int initialized = 0;
    if (initialized)
        return TRUE;
    MH_STATUS status = MH_Initialize();
    if (status != MH_OK && status != MH_ERROR_ALREADY_INITIALIZED) {
        LOG("MinHook: MH_Initialize failed: %d", (int)status);
        return FALSE;
    }
    initialized = 1;
    return TRUE;
}

/* Install an inline hook; on MH_ERROR_ALREADY_CREATED MinHook does NOT fill
 * the trampoline, so only write it back when we actually got one. */
static bool_t install_inline_hook(void *target, void *detour,
                                  void **trampoline) {
    void *orig = NULL;
    if (!target || !detour || !ensure_minhook())
        return FALSE;
    MH_STATUS status = MH_CreateHook(target, detour, &orig);
    if (status == MH_ERROR_ALREADY_CREATED) {
        LOG("MinHook: hook already created for %p (existing trampoline %p)",
            target, trampoline ? *trampoline : NULL);
        return (trampoline && *trampoline) ? TRUE : FALSE;
    }
    if (status != MH_OK) {
        LOG("MinHook: MH_CreateHook(%p -> %p) failed: %d", target, detour,
            (int)status);
        return FALSE;
    }
    if (trampoline)
        *trampoline = orig;
    status = MH_EnableHook(target);
    if (status != MH_OK && status != MH_ERROR_ENABLED) {
        LOG("MinHook: MH_EnableHook(%p) failed: %d", target, (int)status);
        return FALSE;
    }
    LOG("MinHook: inline hook installed %p -> %p (trampoline %p)", target,
        detour, orig);
    return TRUE;
}

static FARPROC translate_getproc(gpa_t orig, HMODULE hModule,
                                 LPCSTR lpProcName) {
    /* Never jump through a NULL trampoline: returning NULL is at worst an
     * EntryPointNotFoundException, which is diagnosable; jumping NULL is not. */
    if (!orig) {
        static int warned = 0;
        if (!warned) {
            warned = 1;
            LOG("GetProcAddress hook: trampoline missing -> returning NULL");
        }
        return NULL;
    }
    if (g_ga && hModule == g_ga && lpProcName) {
        if (((ULONG_PTR)lpProcName & 0xFFFF0000) != 0) {
            const char *obf = il2cpp_map_obfuscated((const char *)lpProcName);
            if (obf) {
                static volatile LONG mapped = 0;
                if (InterlockedIncrement(&mapped) <= 8)
                    LOG("GPA map %S -> %S (module %p)", lpProcName, obf,
                        (void *)hModule);
                return orig(hModule, obf);
            }
        }
    }
    return orig(hModule, lpProcName);
}

static FARPROC WINAPI getproc_translate_detour_k32(HMODULE hModule,
                                                    LPCSTR lpProcName) {
    return translate_getproc(g_orig_getproc_k32, hModule, lpProcName);
}

static FARPROC WINAPI getproc_translate_detour_kb(HMODULE hModule,
                                                   LPCSTR lpProcName) {
    return translate_getproc(g_orig_getproc_kb, hModule, lpProcName);
}

static bool_t attach_getproc_hook(const char *label, void *target, void *detour,
                                  gpa_t *original) {
    if (!target || !detour || !ensure_minhook())
        return FALSE;
    void *tramp = NULL;
    MH_STATUS status = MH_CreateHook(target, detour, &tramp);
    if (status == MH_ERROR_ALREADY_CREATED) {
        LOG("GetProcAddress hook already present on %s (%p, tramp %p)", label,
            target, *original);
        return *original ? TRUE : FALSE;
    }
    if (status != MH_OK || !tramp) {
        LOG("GetProcAddress hook create failed on %s (%p): %d", label, target,
            (int)status);
        return FALSE;
    }
    /* Publish the trampoline BEFORE enabling the hook. */
    *original = (gpa_t)tramp;
    status = MH_EnableHook(target);
    if (status != MH_OK && status != MH_ERROR_ENABLED) {
        LOG("GetProcAddress hook enable failed on %s (%p): %d", label, target,
            (int)status);
        return FALSE;
    }
    LOG("GetProcAddress->il2cpp hook installed on %s (%p -> %p, tramp %p)",
        label, target, detour, tramp);
    return TRUE;
}

static volatile LONG g_getproc_lock = 0;

static bool_t install_getproc_hook(void) {
    if (g_getproc_hooked)
        return TRUE;

    if (InterlockedCompareExchange(&g_getproc_lock, 1, 0) != 0) {
        for (int spin = 0; spin < 3000 && !g_getproc_hooked; spin++)
            Sleep(1);
        return g_getproc_hooked ? TRUE : FALSE;
    }

    bool_t ok = g_getproc_hooked ? TRUE : FALSE;

    /* Only intercept when a mapping exists; unobfuscated games stay a no-op. */
    if (!ok && il2cpp_map_count() > 0) {
        HMODULE k32 = GetModuleHandleA("kernel32.dll");
        HMODULE kb = GetModuleHandleA("kernelbase.dll");
        void *t32 = k32 ? (void *)GetProcAddress(k32, "GetProcAddress") : NULL;
        void *tkb = kb ? (void *)GetProcAddress(kb, "GetProcAddress") : NULL;
        bool_t hooked = FALSE;

        /* CoreCLR's NativeLibrary.GetExport calls the kernel32 export stub. */
        if (t32 && attach_getproc_hook("kernel32", t32,
                                       (void *)getproc_translate_detour_k32,
                                       &g_orig_getproc_k32))
            hooked = TRUE;
        /* Other callers resolve kernelbase directly (API set / forwarded). */
        if (tkb && tkb != t32 &&
            attach_getproc_hook("kernelbase", tkb,
                                (void *)getproc_translate_detour_kb,
                                &g_orig_getproc_kb))
            hooked = TRUE;

        if (hooked) {
            g_getproc_hooked = 1;
            ok = TRUE;
        }
    }

    InterlockedExchange(&g_getproc_lock, 0);
    return ok;
}

/* ------------------------------------------------------------------ */
/* IL2CPP init gate (race-free trigger)                                */
/*                                                                    */
/* The engine calls il2cpp_init right after GameAssembly is mapped. A   */
/* loader-notification callback patches the obfuscated export while the */
/* loader still holds the lock; the gate then runs the real init and,   */
/* only when the start page chose official/private, starts CoreCLR.     */
/* Vanilla must not scan/write anything or load CoreCLR.                */
/* ------------------------------------------------------------------ */

static char_t g_app_dir[2048];

#define GATE_COUNT 2
#define GATE_SAVE_BYTES 16

typedef struct {
    void *target;
    unsigned char saved[GATE_SAVE_BYTES];
    int armed;
} InitGate;

static InitGate g_gates[GATE_COUNT];

static void write_gate_jmp(unsigned char *at, void *target) {
    at[0] = 0x48;
    at[1] = 0xB8;
    memcpy(at + 2, &target, 8);
    at[10] = 0xFF;
    at[11] = 0xE0;
}

static int release_gate(int index) {
    InitGate *gate = &g_gates[index];
    if (!gate->armed || !gate->target)
        return 0;
    DWORD old;
    if (!VirtualProtect(gate->target, GATE_SAVE_BYTES, PAGE_EXECUTE_READWRITE,
                        &old))
        return 0;
    memcpy(gate->target, gate->saved, GATE_SAVE_BYTES);
    VirtualProtect(gate->target, GATE_SAVE_BYTES, old, &old);
    FlushInstructionCache(GetCurrentProcess(), gate->target, GATE_SAVE_BYTES);
    gate->armed = 0;
    return 1;
}

static volatile LONG g_prepare_lock = 0;
static volatile LONG g_prepare_done = 0;

static bool_t prepare_il2cpp_support(void) {
    if (InterlockedCompareExchange(&g_prepare_lock, 1, 0) != 0) {
        for (int spin = 0; spin < 5000 && !g_prepare_done; spin++)
            Sleep(1);
        return il2cpp_map_count() > 0 ? TRUE : FALSE;
    }

    HMODULE ga = GetModuleHandleA("GameAssembly");
    HMODULE player = GetModuleHandleA("UnityPlayer");
    if (ga)
        g_ga = ga;
    if (ga && player && il2cpp_map_count() == 0) {
        if (il2cpp_scan_recover(player, ga,
                                g_app_dir[0] ? g_app_dir : NULL)) {
            LOG("SELF-RECOVER: %d il2cpp names recovered from UnityPlayer scan",
                il2cpp_map_count());
        } else {
            LOG("SELF-RECOVER: failed (player=%p ga=%p)", (void *)player,
                (void *)ga);
        }
    }
    install_getproc_hook();
    if (ga && il2cpp_map_count() > 0)
        load_il2cpp_funcs(ga);

    bool_t ready = il2cpp_map_count() > 0 ? TRUE : FALSE;
    g_prepare_done = 1;
    InterlockedExchange(&g_prepare_lock, 0);
    return ready;
}

/* Gate bodies: release -> run the real init -> ask the page -> only then
 * recover/translate and bootstrap CoreCLR.  The page decision happens after
 * the real init, exactly like the unobfuscated init_il2cpp path, so external
 * plugins attaching while the page waits already see an initialised domain. */
static int gate_il2cpp_init(const char *domain_name) {
    void *target = g_gates[0].target;
    int result = 0;
    release_gate(0);
    if (target)
        result = ((int (*)(const char *))target)(domain_name);
    int inject = portablelethe_choose_launch_mode();
    LOG("GATE fired (il2cpp_init, result=%d); inject=%d", result, inject);
    if (inject) {
        prepare_il2cpp_support();
        il2cpp_doorstop_bootstrap();
    }
    return result;
}

static int gate_il2cpp_init_utf16(const uint16_t *domain_name) {
    void *target = g_gates[1].target;
    int result = 0;
    release_gate(1);
    if (target)
        result = ((int (*)(const uint16_t *))target)(domain_name);
    int inject = portablelethe_choose_launch_mode();
    LOG("GATE fired (il2cpp_init_utf16, result=%d); inject=%d", result, inject);
    if (inject) {
        prepare_il2cpp_support();
        il2cpp_doorstop_bootstrap();
    }
    return result;
}

static int arm_gate(int index, HMODULE ga, HMODULE player,
                    const char *standard, void *gate) {
    if (g_gates[index].armed)
        return 1;
    char obf[64];
    if (!il2cpp_scan_name_for(player, standard, obf)) {
        LOG("GATE: profile lookup failed for %S", standard);
        return 0;
    }
    void *target = (void *)GetProcAddress(ga, obf);
    if (!target) {
        LOG("GATE: GetProcAddress(%S) failed", obf);
        return 0;
    }
    memcpy(g_gates[index].saved, target, GATE_SAVE_BYTES);
    g_gates[index].target = target;

    DWORD old;
    if (!VirtualProtect(target, 12, PAGE_EXECUTE_READWRITE, &old)) {
        LOG("GATE: VirtualProtect failed for %S", obf);
        return 0;
    }
    write_gate_jmp((unsigned char *)target, gate);
    VirtualProtect(target, 12, old, &old);
    FlushInstructionCache(GetCurrentProcess(), target, 12);
    g_gates[index].armed = 1;
    LOG("GATE armed: %S=%S at %p -> %p", standard, obf, target, gate);
    return 1;
}

static void arm_init_gates(HMODULE ga) {
    HMODULE player = GetModuleHandleA("UnityPlayer");
    if (!ga || !player)
        return;
    /* Unobfuscated builds expose the standard names; the upstream IAT path
     * already handles them, so do not rewrite an unrelated export. */
    if (GetProcAddress(ga, "il2cpp_init")) {
        static int logged_standard = 0;
        if (!logged_standard) {
            logged_standard = 1;
            LOG("standard il2cpp_init export present; obfuscated gate disabled");
        }
        return;
    }
    g_ga = ga;
    arm_gate(0, ga, player, "il2cpp_init", (void *)gate_il2cpp_init);
    arm_gate(1, ga, player, "il2cpp_init_utf16",
             (void *)gate_il2cpp_init_utf16);
}

/* The polling fallback only arms the gates. The full scan / map file / hook
 * installation is deferred until the gate fires and the page chose a
 * BepInEx launch, so vanilla really does not touch anything. */
static bool_t install_obfuscated_il2cpp_hook(void) {
    if (g_il2cpp_hooked)
        return TRUE;
    HMODULE ga = GetModuleHandleA("GameAssembly");
    if (!ga)
        return FALSE;

    static int logged = 0;
    if (!logged) {
        logged = 1;
        LOG("obf support attempt: ga=%p", (void *)ga);
    }

    arm_init_gates(ga);
    if (!g_gates[0].armed && !g_gates[1].armed)
        return FALSE;

    g_il2cpp_hooked = 1;
    LOG("obf support armed: gates=%d/%d (scan deferred until launch mode is chosen)",
        g_gates[0].armed, g_gates[1].armed);
    return TRUE;
}

static DWORD WINAPI obfuscated_hook_thread(LPVOID lp) {
    (void)lp;
    for (int i = 0; i < 12000; i++) { /* up to ~120s */
        if (install_obfuscated_il2cpp_hook()) {
            setenv(TEXT("DOORSTOP_DISABLE"), TEXT("TRUE"), TRUE);
            LOG("Obfuscated il2cpp gate armed; DOORSTOP_DISABLE set");
            return 0;
        }
        Sleep(10);
    }
    LOG("Could not arm obfuscated il2cpp gate (GameAssembly missing)");
    return 0;
}

/* ------------------------------------------------------------------ */
/* Loader notification for GameAssembly                                 */
/*--------------------------------------------------------------------*/
typedef struct _USTR {
    USHORT Length;
    USHORT MaximumLength;
    PWSTR Buffer;
} USTR, *PUSTR;

typedef struct _LDR_DLL_LOADED_NOTIFICATION_DATA {
    ULONG Flags;
    PUSTR FullDllName;
    PUSTR BaseDllName;
    PVOID DllBase;
    ULONG SizeOfImage;
} LDR_DLL_LOADED_NOTIFICATION_DATA, *PLDR_DLL_LOADED_NOTIFICATION_DATA;

typedef union _LDR_DLL_NOTIFICATION_DATA {
    ULONG Flags;
    LDR_DLL_LOADED_NOTIFICATION_DATA Loaded;
} LDR_DLL_NOTIFICATION_DATA, *PLDR_DLL_NOTIFICATION_DATA;

typedef VOID(NTAPI *PLDR_DLL_NOTIFICATION_FUNCTION)(
    ULONG, PLDR_DLL_NOTIFICATION_DATA, PVOID);
typedef LONG(NTAPI *pLdrRegisterDllNotification)(
    ULONG, PLDR_DLL_NOTIFICATION_FUNCTION, PVOID, PVOID *);

#define LDR_DLL_NOTIFICATION_REASON_LOADED 1

static int wide_ieq(const wchar_t *a, const wchar_t *b) {
    while (*a && *b) {
        wchar_t ca = (*a >= L'A' && *a <= L'Z') ? (wchar_t)(*a + 32) : *a;
        wchar_t cb = (*b >= L'A' && *b <= L'Z') ? (wchar_t)(*b + 32) : *b;
        if (ca != cb)
            return 0;
        a++;
        b++;
    }
    return (*a == *b);
}

static int base_name_is_gameassembly(PUSTR bn) {
    if (!bn || !bn->Buffer)
        return 0;
    static const wchar_t suffix[] = L"GameAssembly.dll";
    int sl = 0;
    while (suffix[sl])
        sl++;
    int namelen = bn->Length / sizeof(wchar_t);
    if (namelen < sl)
        return 0;
    return wide_ieq(bn->Buffer + namelen - sl, suffix);
}

static VOID NTAPI gameassembly_load_notify(ULONG reason,
                                           PLDR_DLL_NOTIFICATION_DATA data,
                                           PVOID context) {
    (void)context;
    if (reason == LDR_DLL_NOTIFICATION_REASON_LOADED && data &&
        data->Loaded.BaseDllName) {
        if (base_name_is_gameassembly(data->Loaded.BaseDllName)) {
            LOG("Ldr notify: GameAssembly mapped at %p", data->Loaded.DllBase);
            g_ga = (HMODULE)data->Loaded.DllBase;
            /* Loader-lock safe: only a zero-scan profile lookup + 12-byte
             * entry patch. Full scan and MinHook happen later, outside. */
            arm_init_gates(g_ga);
        }
    }
}

static void install_ldr_notification(void) {
    HMODULE ntdll = GetModuleHandleA("ntdll.dll");
    if (!ntdll)
        return;
    pLdrRegisterDllNotification LdrRegister =
        (pLdrRegisterDllNotification)GetProcAddress(
            ntdll, "LdrRegisterDllNotification");
    if (!LdrRegister)
        return;
    PVOID cookie = NULL;
    LdrRegister(0, gameassembly_load_notify, NULL, &cookie);
    LOG("LdrRegisterDllNotification registered");
}

void redirect_output_log(DoorstopPaths const *paths) {

    if (!config.redirect_output_log)
        return;

    char_t *cmd = GetCommandLine();
    size_t app_dir_len = strlen(paths->app_dir);
    size_t cmd_len = strlen(cmd);
    size_t new_cmd_len = cmd_len + LOG_FILE_CMD_START_LEN + app_dir_len +
                         LOG_FILE_CMD_END_LEN + LOG_FILE_CMD_EXTRA;
    new_cmdline_args = calloc(new_cmd_len, sizeof(char_t));

    char_t *s = strcpy(new_cmdline_args, cmd);
    s = strcpy(s + cmd_len, LOG_FILE_CMD_START);
    s = strcpy(s + LOG_FILE_CMD_START_LEN - 1, paths->app_dir);
    s = strcpy(s + app_dir_len, LOG_FILE_CMD_END);

    new_cmdline_args_narrow = narrow(new_cmdline_args);

    LOG("Redirected output log");
    LOG("CMD line: %s", new_cmdline_args);
}

void inject(DoorstopPaths const *paths) {

    if (!config.enabled) {
        LOG("Doorstop disabled!");
        free_logger();
        return;
    }

    LOG("Doorstop enabled!");

    /* Output directory for the runtime-recovered il2cpp_mappings.txt (game
     * root, next to GameAssembly.dll, where the managed resolver reads it). */
    if (paths->app_dir) {
        size_t al = 0;
        while (paths->app_dir[al])
            al++;
        if (al < sizeof(g_app_dir) / sizeof(g_app_dir[0]) - 1) {
            memcpy(g_app_dir, paths->app_dir, al * sizeof(char_t));
            g_app_dir[al] = 0;
        }
    }

    /* Early no-op unless a map exists; the gate path installs it for real once
     * the page selected a BepInEx launch. */
    install_getproc_hook();

    HMODULE target_module = GetModuleHandle(TEXT("UnityPlayer"));
    HMODULE app_module = GetModuleHandle(NULL);

    if (!target_module) {
        LOG("No UnityPlayer module found! Using executable as the hook "
            "target.\n");
        target_module = app_module;
    }

    LOG("Installing IAT hooks");
    bool_t ok = TRUE;

#define HOOK_SYS(mod, from, to) ok &= iat_hook(mod, "kernel32.dll", &from, &to)

    HOOK_SYS(target_module, GetProcAddress, get_proc_address_detour);
    HOOK_SYS(target_module, CloseHandle, close_handle_hook);
    if (config.boot_config_override) {
        if (file_exists(config.boot_config_override)) {
            default_boot_config_path = calloc(MAX_PATH, sizeof(char_t));
            memset(default_boot_config_path, 0, MAX_PATH * sizeof(char_t));
            strcat(default_boot_config_path, get_working_dir());
            strcat(default_boot_config_path, TEXT("\\"));
            strcat(default_boot_config_path,
                   get_file_name(program_path(), FALSE));
            strcat(default_boot_config_path, TEXT("_Data\\boot.config"));

            HOOK_SYS(target_module, CreateFileW, create_file_hook);
            HOOK_SYS(target_module, CreateFileA, create_file_hook_narrow);
        } else {
            LOG("The boot.config file won't be overriden because the provided "
                "one does not exist: %s",
                config.boot_config_override);
        }
    }

    HOOK_SYS(app_module, GetCommandLineW, get_command_line_hook);
    HOOK_SYS(app_module, GetCommandLineA, get_command_line_hook_narrow);

    // New Unity with separate UnityPlyer.dll
    if (target_module != app_module) {
        HOOK_SYS(target_module, GetCommandLineW, get_command_line_hook);
        HOOK_SYS(target_module, GetCommandLineA, get_command_line_hook_narrow);
    }

#undef HOOK_SYS

    if (!ok) {
        /* On obfuscated builds GetProcAddress is forwarded kernel32 ->
         * kernelbase, so the standard IAT hook may legitimately fail; the
         * EAT/init gate below is the primary trigger. */
        LOG("Some IAT hooks failed (non-fatal for obfuscated IL2CPP path)");
    } else {
        LOG("Hooks installed, marking DOORSTOP_DISABLE = TRUE");
        setenv(TEXT("DOORSTOP_DISABLE"), TEXT("TRUE"), TRUE);
    }

    /* Primary obfuscated trigger: patch the export the instant GameAssembly
     * is mapped (race-free). Polling fallback covers a missed notification. */
    install_ldr_notification();
    HANDLE h = CreateThread(NULL, 0, obfuscated_hook_thread, NULL, 0, NULL);
    if (h)
        CloseHandle(h);
}

BOOL WINAPI DllEntry(HINSTANCE hInstDll, DWORD reasonForDllLoad,
                     LPVOID reserved) {
    if (reasonForDllLoad == DLL_PROCESS_DETACH)
        SetEnvironmentVariableW(L"DOORSTOP_DISABLE", NULL);
    if (reasonForDllLoad != DLL_PROCESS_ATTACH)
        return TRUE;

    init_crt();
    bool_t fixed_cwd = fix_cwd();
    init_logger();
    DoorstopPaths *paths = paths_init(hInstDll, fixed_cwd);

    stdout_handle = GetStdHandle(STD_OUTPUT_HANDLE);

// TODO: Some MinGW distributons don't seem to have GetFinalPathNameByHandle
// properly defined
#if VERBOSE && !defined(__MINGW32__)
    LOG("Standard output handle at %p", stdout_handle);
    char_t handle_path[MAX_PATH] = TEXT("\0");
    GetFinalPathNameByHandle(stdout_handle, handle_path, MAX_PATH, 0);
    LOG("Standard output handle path: %s", handle_path);
#endif

    load_proxy(paths->doorstop_filename);
    LOG("Proxy loaded");

    load_config();
    LOG("Config loaded");
    if (config.ignore_disabled_env) {
        SetEnvironmentVariableW(L"DOORSTOP_INITIALIZED", NULL);
        SetEnvironmentVariableW(L"DOORSTOP_DISABLE", NULL);
        LOG("Cleared inherited DOORSTOP_INITIALIZED / DOORSTOP_DISABLE");
    }

    redirect_output_log(paths);

    if (!file_exists(config.target_assembly)) {
        LOG("Could not find target assembly!");
        config.enabled = FALSE;
    }

    inject(paths);

    paths_free(paths);

    return TRUE;
}
