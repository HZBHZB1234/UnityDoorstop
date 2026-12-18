/*
 * limbus_i18n.c — string tables and language resolution for the native UI.
 *
 * See limbus_i18n.h for the resolution order. Two languages are built in; anything
 * else is an override file in <game>\PortableLethe\i18n\<tag>.json, so a translation
 * never needs a rebuild of the DLL.
 *
 * Freestanding build: no CRT, only the shims in ../crt.h + Win32 + vendored yyjson.
 */
#include "vendor/yyjson/yyjson.h" /* first: it must see the plain C names, not our macros */

#include "limbus_i18n.h"

#include "limbus_json.h"

#include "../crt.h"
#include "../util/logging.h"
#include "../util/util.h"
#include "limbus_str.h"

#include <windows.h>

#define EXT_MAX 8
#define TAG_CAP 32
#define NAME_CAP 48
#define FONT_CAP 64
#define ARENA_CAP 12288 /* wchar_t units for override strings of one language */
#define JSON_CAP 65536

/* ---- the table ---------------------------------------------------------------
 * One row per string: the enum id, the key used by override files, and both
 * built-in translations. Keep this list and limbus_i18n.h in sync. */
typedef struct {
    unsigned id;
    const char *key;
    const wchar_t *zh;
    const wchar_t *en;
} limb_row;

static const limb_row ROWS[] = {
    {LIMB_S_PAGE_TITLE, "PAGE_TITLE", L"选择本次启动模式", L"Choose how to start"},
    {LIMB_S_PAGE_SUBTITLE, "PAGE_SUBTITLE", L"PortableLethe", L"PortableLethe"},
    {LIMB_S_PAGE_BTN_VANILLA, "PAGE_BTN_VANILLA", L"原版进入", L"Play vanilla"},
    {LIMB_S_PAGE_BTN_PRIVATE, "PAGE_BTN_PRIVATE", L"私服模式", L"Private server"},
    {LIMB_S_PAGE_BTN_OFFICIAL, "PAGE_BTN_OFFICIAL", L"官服 + 模组", L"Official + mods"},
    {LIMB_S_PAGE_DESC_VANILLA, "PAGE_DESC_VANILLA",
     L"不加载任何框架，直接进入官方原版。",
     L"Launch the official client with no framework loaded."},
    {LIMB_S_PAGE_DESC_PRIVATE, "PAGE_DESC_PRIVATE",
     L"启动本地服务端与存档，离线也能游玩。",
     L"Start the local server and saves. Works offline."},
    {LIMB_S_PAGE_DESC_OFFICIAL, "PAGE_DESC_OFFICIAL",
     L"只加载 PortableLethe\\official 中的模组。",
     L"Load only the mods in PortableLethe\\official."},
    {LIMB_S_PAGE_HINT_OFFICIAL, "PAGE_HINT_OFFICIAL",
     L"官服 + 模组：只加载 PortableLethe\\official\\ 里的模组，不启动私服",
     L"Official + mods loads only the mods in PortableLethe\\official\\ and starts no server"},
    {LIMB_S_PAGE_BTN_SETTINGS, "PAGE_BTN_SETTINGS", L"设置", L"Settings"},

    {LIMB_S_SET_TITLE, "SET_TITLE", L"设置", L"Settings"},
    {LIMB_S_SET_NAV_GENERAL, "SET_NAV_GENERAL", L"通用", L"General"},
    {LIMB_S_SET_NAV_NETWORK, "SET_NAV_NETWORK", L"网络资源", L"Network"},
    {LIMB_S_SET_NAV_MODS, "SET_NAV_MODS", L"模组", L"Mods"},
    {LIMB_S_SET_NAV_ABOUT, "SET_NAV_ABOUT", L"关于", L"About"},
    {LIMB_S_SET_MAINTENANCE, "SET_MAINTENANCE", L"维护", L"Maintenance"},
    {LIMB_S_SET_SERVER_PORT, "SET_SERVER_PORT", L"服务端端口", L"Server port"},
    {LIMB_S_SET_ACCEL, "SET_ACCEL", L"加速模式", L"Acceleration"},
    {LIMB_S_SET_MODS, "SET_MODS", L"模组地址", L"Mod base URL"},
    {LIMB_S_SET_MANIFEST, "SET_MANIFEST", L"服务端清单", L"Server manifest"},
    {LIMB_S_SET_ASSET, "SET_ASSET", L"缺少资源时", L"Missing assets"},
    {LIMB_S_SET_NET, "SET_NET", L"其它外网请求", L"Other hosts"},
    {LIMB_S_SET_CATALOG, "SET_CATALOG", L"资源清单来源", L"Catalog source"},
    {LIMB_S_SET_MODPOLICY, "SET_MODPOLICY", L"模组更新策略", L"Mod update policy"},
    {LIMB_S_SET_SERVER_AUTO, "SET_SERVER_AUTO", L"服务端自动更新", L"Server auto-update"},
    {LIMB_S_SET_FW_AUTO, "SET_FW_AUTO", L"启动器自动检查更新", L"Launcher auto-check"},
    {LIMB_S_SET_FW_VERSION, "SET_FW_VERSION", L"启动器版本", L"Launcher version"},
    {LIMB_S_SET_LANGUAGE, "SET_LANGUAGE", L"语言 / Language", L"Language"},
    {LIMB_S_SET_TOPMOST, "SET_TOPMOST", L"窗口置顶", L"Always on top"},
    {LIMB_S_SET_CHECK_NOW, "SET_CHECK_NOW", L"检查更新", L"Check for updates"},
    {LIMB_S_SET_GITHUB, "SET_GITHUB", L"GitHub 仓库", L"GitHub repository"},

    {LIMB_S_SET_HINT_SAVE, "SET_HINT_SAVE",
     L"修改后点「保存」生效；下次启动生效", L"Changes apply after Save; the next launch picks them up"},
    {LIMB_S_SET_HINT_SERVER, "SET_HINT_SERVER",
     L"服务端自动更新：只在清单版本更高时更新，不会降级",
     L"Server auto-update: only a strictly newer manifest is applied, never a downgrade"},
    /* kept short: the hint row is single-line and 512 px wide */
    {LIMB_S_SET_HINT_FW, "SET_HINT_FW", L"启动器自动检查：关掉后仍可在这里手动检查",
     L"Launcher auto-check: off still allows checking here"},
    {LIMB_S_BTN_SAVE, "BTN_SAVE", L"保存", L"Save"},
    {LIMB_S_BTN_CANCEL, "BTN_CANCEL", L"取消", L"Cancel"},
    {LIMB_S_BTN_MODPOLICY, "BTN_MODPOLICY", L"配置各模组…", L"Configure mods…"},
    {LIMB_S_BTN_UNINSTALL, "BTN_UNINSTALL", L"卸载框架并清除数据…", L"Uninstall framework…"},
    {LIMB_S_BTN_GITHUB, "BTN_GITHUB", L"打开 GitHub 仓库", L"Open GitHub repository"},

    {LIMB_S_ACCEL_AUTO, "ACCEL_AUTO", L"自动（按归属）", L"Auto (by region)"},
    {LIMB_S_ACCEL_PROXY, "ACCEL_PROXY", L"强制加速", L"Always accelerate"},
    {LIMB_S_ACCEL_DIRECT, "ACCEL_DIRECT", L"直连", L"Direct"},
    {LIMB_S_ASSET_LOCAL, "ASSET_LOCAL", L"仅本地（缺失即报错）", L"Local only (error if missing)"},
    {LIMB_S_ASSET_CDN, "ASSET_CDN", L"回源官方 CDN", L"Fetch from the official CDN"},
    {LIMB_S_CATALOG_LOCAL, "CATALOG_LOCAL", L"客户端缓存优先（推荐）", L"Client cache first (recommended)"},
    {LIMB_S_CATALOG_CDN, "CATALOG_CDN", L"官方 CDN（与官服一致，推荐）", L"Official CDN (recommended)"},
    {LIMB_S_CATALOG_BUNDLED, "CATALOG_BUNDLED", L"随游戏内置（旧清单，会误报更新）",
     L"Bundled install copy (stale, avoid)"},
    {LIMB_S_NET_ALLOW, "NET_ALLOW", L"放行", L"Allow"},
    {LIMB_S_NET_BLOCK, "NET_BLOCK", L"阻断", L"Block"},
    {LIMB_S_TOGGLE_ON, "TOGGLE_ON", L"开", L"On"},
    {LIMB_S_TOGGLE_OFF, "TOGGLE_OFF", L"关", L"Off"},

    {LIMB_S_MP_TITLE, "MP_TITLE", L"模组更新策略", L"Mod update policy"},
    {LIMB_S_MP_HINT, "MP_HINT",
     L"自动：每次启动检查并下载更新\r\n"
     L"保持持有：保留当前文件，不再检查；缺失时补一次\r\n"
     L"不追踪：框架完全不碰这个文件",
     L"Auto: check and download on every launch\r\n"
     L"Hold: keep the current file; fetched once only if missing\r\n"
     L"Untracked: the framework never touches this file"},
    {LIMB_S_MP_NOTE, "MP_NOTE", L"Lethe.dll 是必需模组，只能选「自动」或「保持持有」",
     L"Lethe.dll is required; only Auto or Hold are available for it"},
    {LIMB_S_POLICY_AUTO, "POLICY_AUTO", L"自动", L"Auto"},
    {LIMB_S_POLICY_HOLD, "POLICY_HOLD", L"保持持有", L"Hold"},
    {LIMB_S_POLICY_UNTRACKED, "POLICY_UNTRACKED", L"不追踪", L"Untracked"},

    {LIMB_S_UNINSTALL_TITLE, "UNINSTALL_TITLE", L"卸载框架", L"Uninstall framework"},
    {LIMB_S_UNINSTALL_CONFIRM, "UNINSTALL_CONFIRM",
     L"卸载框架并清除所有数据？\r\n"
     L"\r\n"
     L"会删除：\r\n"
     L"  · PortableLethe\\（设置、服务端、静态数据、账号存档）\r\n"
     L"  · PortableLethe\\official\\（你自己放的官服模组）\r\n"
     L"  · BepInEx\\（包含你自己放的模组）\r\n"
     L"  · dotnet\\、winhttp.dll、doorstop_config.ini\r\n"
     L"\r\n"
     L"不会删：游戏本体、Steam 文件、客户端本地存档。\r\n"
     L"\r\n"
     L"确认后游戏会立即关闭。",
     L"Uninstall the framework and delete all of its data?\r\n"
     L"\r\n"
     L"Will be deleted:\r\n"
     L"  · PortableLethe\\ (settings, server, static data, account database)\r\n"
     L"  · PortableLethe\\official\\ (official-client mods you added)\r\n"
     L"  · BepInEx\\ (including mods you added yourself)\r\n"
     L"  · dotnet\\, winhttp.dll, doorstop_config.ini\r\n"
     L"\r\n"
     L"Will be kept: the game itself, Steam files, the client's local saves.\r\n"
     L"\r\n"
     L"The game closes as soon as you confirm."},
    {LIMB_S_UNINSTALL_DONE, "UNINSTALL_DONE",
     L"已删除框架与数据。\r\n"
     L"剩下被游戏占用的文件（winhttp.dll 等）会在游戏退出后自动清理。",
     L"Framework and data removed.\r\n"
     L"The files the game still holds (winhttp.dll etc.) are cleaned up after it exits."},
    {LIMB_S_UNINSTALL_DONE_LATE, "UNINSTALL_DONE_LATE",
     L"已删除框架与数据。\r\n"
     L"但清理脚本没能启动：请手动删除 winhttp.dll、baselib.dll 和 dotnet\\ 目录。",
     L"Framework and data removed.\r\n"
     L"But the cleanup helper could not start: delete winhttp.dll, baselib.dll and the "
     L"dotnet\\ folder manually."},

    {LIMB_S_UPD_TITLE, "UPD_TITLE", L"启动器更新", L"Launcher update"},
    {LIMB_S_UPD_CHECKING, "UPD_CHECKING", L"正在检查启动器更新…", L"Checking for launcher updates…"},
    {LIMB_S_UPD_LATEST, "UPD_LATEST", L"已是最新版本 v%s", L"You are up to date (v%s)"},
    {LIMB_S_UPD_AVAILABLE, "UPD_AVAILABLE", L"发现新版本 v%s（当前 v%s）",
     L"Version %s is available (you have %s)"},
    {LIMB_S_UPD_DOWNLOADING, "UPD_DOWNLOADING", L"正在下载 %d%%", L"Downloading %d%%"},
    {LIMB_S_UPD_BYTES, "UPD_BYTES", L"%d.%d / %d.%d MB", L"%d.%d / %d.%d MB"},
    {LIMB_S_UPD_EXTRACTING, "UPD_EXTRACTING", L"正在解压 %d/%d", L"Extracting %d/%d"},
    {LIMB_S_UPD_VERIFYING, "UPD_VERIFYING", L"正在校验文件 %d/%d", L"Verifying %d/%d"},
    {LIMB_S_UPD_STAGED, "UPD_STAGED", L"已下载 v%s，退出游戏后自动应用",
     L"v%s downloaded; it will be applied when the game exits"},
    {LIMB_S_UPD_SIZE, "UPD_SIZE", L"大小 %d.%d MB", L"Size %d.%d MB"},
    {LIMB_S_UPD_CURRENT, "UPD_CURRENT", L"当前版本 v%s", L"Installed version: v%s"},
    {LIMB_S_UPD_ERR_NET, "UPD_ERR_NET", L"无法连接更新服务器（网络不可达或被拦截）",
     L"Cannot reach the update server (offline or blocked)"},
    {LIMB_S_UPD_ERR_HTTP, "UPD_ERR_HTTP", L"更新服务器返回 HTTP %d",
     L"The update server answered HTTP %d"},
    {LIMB_S_UPD_ERR_MANIFEST, "UPD_ERR_MANIFEST", L"更新清单无效，或版本号无法比较",
     L"The update manifest is invalid (or its version cannot be compared)"},
    {LIMB_S_UPD_ERR_SHA, "UPD_ERR_SHA", L"下载的文件校验失败，已丢弃",
     L"The downloaded file failed verification and was discarded"},
    {LIMB_S_UPD_ERR_ZIP, "UPD_ERR_ZIP", L"解压失败：%s", L"Extraction failed: %s"},
    {LIMB_S_UPD_ERR_DISK, "UPD_ERR_DISK", L"写入磁盘失败（空间或权限）",
     L"Could not write to disk (space or permissions)"},
    {LIMB_S_UPD_ERR_APPLY, "UPD_ERR_APPLY", L"上次更新未能应用：%s",
     L"The previous update could not be applied: %s"},
    {LIMB_S_UPD_ERR_UNKNOWN, "UPD_ERR_UNKNOWN", L"未知错误", L"Unknown error"},
    {LIMB_S_UPD_BTN_UPDATE, "UPD_BTN_UPDATE", L"立即更新", L"Update now"},
    {LIMB_S_UPD_BTN_LATER, "UPD_BTN_LATER", L"稍后", L"Later"},
    {LIMB_S_UPD_BTN_IGNORE, "UPD_BTN_IGNORE", L"忽略此版本", L"Skip this version"},
    {LIMB_S_UPD_BTN_RESTART, "UPD_BTN_RESTART", L"重启并完成更新", L"Restart and finish"},
    {LIMB_S_UPD_BTN_RETRY, "UPD_BTN_RETRY", L"重试", L"Retry"},
    {LIMB_S_UPD_BTN_CLOSE, "UPD_BTN_CLOSE", L"关闭", L"Close"},
    {LIMB_S_UPD_BTN_NOTES, "UPD_BTN_NOTES", L"更新说明", L"Release notes"},
    {LIMB_S_UPD_BTN_MANUAL, "UPD_BTN_MANUAL", L"手动下载", L"Download manually"},
    {LIMB_S_UPD_BTN_CANCEL, "UPD_BTN_CANCEL", L"取消", L"Cancel"},

    {LIMB_S_LANG_AUTO_FORMAT, "LANG_AUTO_FORMAT", L"跟随系统（%s）", L"System (%s)"},
    {LIMB_S_LANG_NAME_ZH_HANS, "LANG_NAME_ZH_HANS", L"简体中文", L"简体中文"},
    {LIMB_S_LANG_NAME_EN_US, "LANG_NAME_EN_US", L"English", L"English"},

    /* save dashboard: the settings button, then the window it opens. The host reports reason
     * CODES (state\dashboard-host.txt) and these rows are what turns them into text, which is
     * why the host never writes a sentence. */
    {LIMB_S_SET_BTN_DASHBOARD, "SET_BTN_DASHBOARD", L"存档面板", L"Save dashboard"},
    {LIMB_S_DASH_TITLE, "DASH_TITLE", L"存档面板", L"Save dashboard"},
    {LIMB_S_DASH_STAGE_RUNTIME, "DASH_STAGE_RUNTIME", L"正在准备 .NET 运行时…",
     L"Preparing the .NET runtime…"},
    {LIMB_S_DASH_STAGE_SERVER, "DASH_STAGE_SERVER", L"正在启动本机服务端…",
     L"Starting the local server…"},
    {LIMB_S_DASH_STAGE_STATIC_DATA, "DASH_STAGE_STATIC_DATA",
     L"正在解包静态数据（约 1 分钟，请勿关闭）",
     L"Unpacking static data (about a minute - please don't close)"},
    {LIMB_S_DASH_READY, "DASH_READY", L"服务端已就绪", L"The server is ready"},
    {LIMB_S_DASH_STOPPED, "DASH_STOPPED", L"服务端已停止", L"The server has stopped"},
    {LIMB_S_DASH_BTN_OPEN, "DASH_BTN_OPEN", L"在浏览器打开", L"Open in browser"},
    {LIMB_S_DASH_BTN_STOP, "DASH_BTN_STOP", L"停止并关闭", L"Stop and close"},
    {LIMB_S_DASH_ELAPSED, "DASH_ELAPSED", L"已等待 %d 秒", L"Waiting %d s"},
    {LIMB_S_DASH_HINT, "DASH_HINT",
     L"关闭此窗口会停止服务端。编辑后回游戏输一次兑换码即可刷新；游戏运行中请按 Ctrl+9 打开面板。",
     L"Closing this window stops the server. After editing, enter any coupon code in game to "
     L"reload; while the game runs, press Ctrl+9 instead."},
    {LIMB_S_DASH_ERR_NO_RUNTIME, "DASH_ERR_NO_RUNTIME",
     L"没有可用的 .NET 运行时：先以「私服模式」完整启动一次游戏",
     L"No .NET runtime yet: start the game in private-server mode once"},
    {LIMB_S_DASH_ERR_NO_SERVER, "DASH_ERR_NO_SERVER",
     L"没有可用的服务端包：先以「私服模式」完整启动一次游戏，或检查网络后重试",
     L"No server package yet: start the game in private-server mode once, or fix the network and retry"},
    {LIMB_S_DASH_ERR_NO_HEALTH, "DASH_ERR_NO_HEALTH",
     L"服务端没能就绪，详见 PortableLethe\\logs\\server.log",
     L"The server did not become ready; see PortableLethe\\logs\\server.log"},
    {LIMB_S_DASH_ERR_DUPLICATE, "DASH_ERR_DUPLICATE", L"已经有一个面板窗口在运行",
     L"A dashboard window is already running"},
    {LIMB_S_DASH_ERR_SKIP_SERVER, "DASH_ERR_SKIP_SERVER",
     L"launcher.json 关掉了服务端启动（SkipServerStart）",
     L"launcher.json disables the server (SkipServerStart)"},
    {LIMB_S_DASH_ERR_SERVER_EXITED, "DASH_ERR_SERVER_EXITED",
     L"服务端意外退出，详见 PortableLethe\\logs\\server.log",
     L"The server exited unexpectedly; see PortableLethe\\logs\\server.log"},
    {LIMB_S_DASH_ERR_NO_HOST, "DASH_ERR_NO_HOST",
     L"缺少面板宿主文件（PortableLethe\\host），请重新安装框架",
     L"The panel host is missing (PortableLethe\\host); reinstall the framework"},
    {LIMB_S_DASH_ERR_LAUNCH, "DASH_ERR_LAUNCH", L"无法启动面板宿主进程",
     L"Could not start the panel host process"},
    {LIMB_S_DASH_ERR_HOST_EXITED, "DASH_ERR_HOST_EXITED", L"面板宿主进程已退出",
     L"The panel host process has exited"},
    {LIMB_S_DASH_ERR_EXCEPTION, "DASH_ERR_EXCEPTION",
     L"启动失败，详见 PortableLethe\\logs\\dashboard-host.log",
     L"Startup failed; see PortableLethe\\logs\\dashboard-host.log"},
    {LIMB_S_DASH_ERR_UNKNOWN, "DASH_ERR_UNKNOWN", L"启动失败（原因未知）",
     L"Startup failed (unknown reason)"},
};

#define ROW_COUNT ((int)(sizeof(ROWS) / sizeof(ROWS[0])))

/* ---- state ---- */
static const wchar_t *g_zh[LIMB_S_COUNT] = {0};
static const wchar_t *g_en[LIMB_S_COUNT] = {0};
static const wchar_t *g_out[LIMB_S_COUNT] = {0}; /* active language + overrides */

static wchar_t g_tag[TAG_CAP];     /* resolved language */
static wchar_t g_setting[TAG_CAP]; /* what launcher.json says ("auto" or a tag) */
static int g_index;                /* index in the language list */
static wchar_t g_font[FONT_CAP];

static wchar_t g_arena[ARENA_CAP];
static int g_arena_used;

static wchar_t g_ext_tags[EXT_MAX][TAG_CAP];
static wchar_t g_ext_names[EXT_MAX][NAME_CAP];
static int g_ext_count;

/* the built-in tags are the only ones available without an override file */

/* ------------------------------------------------------------------ */
/* helpers                                                             */
/* ------------------------------------------------------------------ */

static wchar_t *arena_put(const wchar_t *src) {
    if (!src) return NULL;
    int len = lstrlenW(src);
    if (g_arena_used + len + 1 >= (int)(sizeof(g_arena) / sizeof(g_arena[0]))) return NULL;

    wchar_t *dst = &g_arena[g_arena_used];
    for (int i = 0; i <= len; i++)
        dst[i] = src[i];
    g_arena_used += len + 1;
    return dst;
}

/* Reads the "Language" key out of launcher.json. Does not touch the global limbus_json
 * document: the page may initialize i18n before the settings dialog loads it. */
static void read_language_setting(wchar_t *out, int cap) {
    lstrcpynW(out, TEXT("auto"), cap);

    int len = 0;
    char *text = limbus_read_text(TEXT("PortableLethe\\launcher.json"), JSON_CAP, &len);
    if (!text) return;

    yyjson_doc *doc = yyjson_read_opts(text, (size_t)len,
                                       YYJSON_READ_ALLOW_COMMENTS | YYJSON_READ_ALLOW_TRAILING_COMMAS | YYJSON_READ_ALLOW_BOM | YYJSON_READ_ALLOW_BOM,
                                       NULL, NULL);
    free(text);
    if (!doc) return;

    yyjson_val *root = yyjson_doc_get_root(doc);
    if (root && yyjson_is_obj(root)) {
        yyjson_val *v = yyjson_obj_get(root, "Language");
        if (v && yyjson_is_str(v)) {
            const char *s = yyjson_get_str(v);
            if (s && s[0] && MultiByteToWideChar(CP_UTF8, 0, s, -1, out, cap) <= 0)
                lstrcpynW(out, TEXT("auto"), cap);
        }
    }
    yyjson_doc_free(doc);
}

/* Reads one string member of an override file; returns 1 when it was set. */
static int json_str_val(yyjson_val *root, const char *key, wchar_t *out, int cap) {
    if (!root || !yyjson_is_obj(root)) return 0;
    yyjson_val *v = yyjson_obj_get(root, key);
    if (!v || !yyjson_is_str(v)) return 0;
    const char *s = yyjson_get_str(v);
    if (!s) return 0;
    if (MultiByteToWideChar(CP_UTF8, 0, s, -1, out, cap) <= 0) return 0;
    return 1;
}

static char *read_override_json(const wchar_t *tag, int *len_out) {
    wchar_t rel[MAX_PATH];
    StringCchPrintfW(rel, STR_LEN(rel), TEXT("PortableLethe\\i18n\\%s.json"), tag);
    return limbus_read_text(rel, JSON_CAP, len_out);
}

/* "_name" from an override file, else the tag itself. */
static void external_name(const wchar_t *tag, wchar_t *out, int cap) {
    int len = 0;
    char *text = read_override_json(tag, &len);
    if (text) {
        yyjson_doc *doc = yyjson_read_opts(text, (size_t)len,
                                           YYJSON_READ_ALLOW_COMMENTS
                                               | YYJSON_READ_ALLOW_TRAILING_COMMAS,
                                           NULL, NULL);
        free(text);
        if (doc) {
            int ok = json_str_val(yyjson_doc_get_root(doc), "_name", out, cap);
            yyjson_doc_free(doc);
            if (ok) return;
        }
    }
    lstrcpynW(out, tag, cap);
}

static void discover_external(void) {
    g_ext_count = 0;

    wchar_t pattern[MAX_PATH];
    limbus_game_dir(pattern, MAX_PATH);
    lstrcatW(pattern, TEXT("\\PortableLethe\\i18n\\*.json"));

    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(pattern, &fd);
    if (h == INVALID_HANDLE_VALUE) return;

    do {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;

        wchar_t tag[TAG_CAP];
        lstrcpynW(tag, fd.cFileName, TAG_CAP);
        int n = lstrlenW(tag);
        if (n > 5 && lstrcmpiW(tag + n - 5, TEXT(".json")) == 0) tag[n - 5] = 0;
        if (!tag[0]) continue;
        /* built-ins are listed first; a same-named file is an override, not a new entry */
        if (lstrcmpiW(tag, TEXT("zh-Hans")) == 0 || lstrcmpiW(tag, TEXT("en-US")) == 0) continue;
        if (g_ext_count >= EXT_MAX) break;

        lstrcpynW(g_ext_tags[g_ext_count], tag, TAG_CAP);
        external_name(tag, g_ext_names[g_ext_count], NAME_CAP);
        g_ext_count++;
    } while (FindNextFileW(h, &fd));

    FindClose(h);
}

static int is_builtin(const wchar_t *tag) {
    return lstrcmpiW(tag, TEXT("zh-Hans")) == 0 || lstrcmpiW(tag, TEXT("en-US")) == 0;
}

/* Case-insensitive prefix/contains over ASCII tags, without pulling in the CRT. */
static wchar_t up(wchar_t c) { return (c >= L'a' && c <= L'z') ? (wchar_t)(c - L'a' + L'A') : c; }

static int ci_prefix(const wchar_t *text, const wchar_t *prefix) {
    for (int i = 0; prefix[i]; i++)
        if (!text[i] || up(text[i]) != up(prefix[i])) return 0;
    return 1;
}

static int ci_has(const wchar_t *text, const wchar_t *needle) {
    for (int i = 0; text[i]; i++) {
        int j = 0;
        while (needle[j] && up(text[i + j]) == up(needle[j])) j++;
        if (!needle[j]) return 1;
    }
    return 0;
}

/* The tag the OS UI language maps to, before falling back.
 *
 * The locale name (GetUserDefaultLocaleName, Vista+) is what the user actually picked and the
 * only place the SCRIPT is visible: a LANGID of LANG_CHINESE cannot tell zh-TW from zh-CN, which
 * is why every Chinese user used to land on the simplified table and a `i18n\zh-Hant.json`
 * override could never match. The exact name is kept otherwise (en-GB, fr-FR, ...), so a shipped
 * override for any language is reachable; an unresolvable tag falls back in limb_i18n_init. */
static void system_tag(wchar_t *tag, int cap) {
    wchar_t name[LOCALE_NAME_MAX_LENGTH];

    if (GetUserDefaultLocaleName(name, LOCALE_NAME_MAX_LENGTH) > 0 && name[0]) {
        if (ci_prefix(name, TEXT("zh"))) {
            const int traditional = ci_has(name, TEXT("TW")) || ci_has(name, TEXT("HK"))
                                    || ci_has(name, TEXT("MO")) || ci_has(name, TEXT("Hant"));
            lstrcpynW(tag, traditional ? TEXT("zh-Hant") : TEXT("zh-Hans"), cap);
            return;
        }

        if (ci_prefix(name, TEXT("ja"))) { lstrcpynW(tag, TEXT("ja-JP"), cap); return; }
        if (ci_prefix(name, TEXT("ko"))) { lstrcpynW(tag, TEXT("ko-KR"), cap); return; }

        lstrcpynW(tag, name, cap);
        return;
    }

    /* No locale name (pre-Vista or a locked-down profile): the LANGID only has the language. */
    LANGID lang = GetUserDefaultUILanguage();
    if (lang == 0) lang = GetSystemDefaultUILanguage();

    switch (PRIMARYLANGID(lang)) {
    case LANG_CHINESE:
        lstrcpynW(tag, TEXT("zh-Hans"), cap);
        return;
    case LANG_JAPANESE:
        lstrcpynW(tag, TEXT("ja-JP"), cap);
        return;
    case LANG_KOREAN:
        lstrcpynW(tag, TEXT("ko-KR"), cap);
        return;
    default:
        lstrcpynW(tag, TEXT("en-US"), cap);
        return;
    }
}

static int external_index(const wchar_t *tag) {
    for (int i = 0; i < g_ext_count; i++)
        if (lstrcmpiW(g_ext_tags[i], tag) == 0) return i;
    return -1;
}

/* Applies <game>\PortableLethe\i18n\<tag>.json over the selected built-in table. */
static void load_override(const wchar_t *tag) {
    int len = 0;
    char *text = read_override_json(tag, &len);
    if (!text) return;

    yyjson_doc *doc = yyjson_read_opts(text, (size_t)len,
                                       YYJSON_READ_ALLOW_COMMENTS | YYJSON_READ_ALLOW_TRAILING_COMMAS | YYJSON_READ_ALLOW_BOM | YYJSON_READ_ALLOW_BOM,
                                       NULL, NULL);
    free(text);
    if (!doc) {
        LOG("i18n: %s 覆盖文件无法解析，忽略", tag);
        return;
    }

    yyjson_val *root = yyjson_doc_get_root(doc);
    wchar_t tmp[1024];
    int applied = 0;
    for (int i = 0; i < ROW_COUNT; i++) {
        if (!json_str_val(root, ROWS[i].key, tmp, 1024)) continue;
        const wchar_t *copy = arena_put(tmp);
        if (!copy) break;
        g_out[ROWS[i].id] = copy;
        applied++;
    }
    /* "_font" may switch the UI font face (a CJK font is needed for zh) */
    json_str_val(root, "_font", g_font, FONT_CAP);
    yyjson_doc_free(doc);
    LOG("i18n: %s 覆盖文件生效（%d 条）", tag, applied);
}

/* ------------------------------------------------------------------ */
/* public                                                              */
/* ------------------------------------------------------------------ */

void limb_i18n_init(void) {
    /* built-in tables */
    memset(g_zh, 0, sizeof(g_zh));
    memset(g_en, 0, sizeof(g_en));
    for (int i = 0; i < ROW_COUNT; i++) {
        g_zh[ROWS[i].id] = ROWS[i].zh;
        g_en[ROWS[i].id] = ROWS[i].en;
    }

    discover_external();

    read_language_setting(g_setting, TAG_CAP);

    /* resolve */
    if (!g_setting[0] || lstrcmpiW(g_setting, TEXT("auto")) == 0) {
        system_tag(g_tag, TAG_CAP);
        /* a shipped external table for the system language wins over the fallback */
        if (!is_builtin(g_tag) && external_index(g_tag) < 0) {
            /* the traditional table is not shipped built in: a zh-TW/HK user keeps Chinese
             * instead of dropping to English, and keeps the override when one exists */
            if (ci_prefix(g_tag, TEXT("zh"))) lstrcpynW(g_tag, TEXT("zh-Hans"), TAG_CAP);
            else lstrcpynW(g_tag, TEXT("en-US"), TAG_CAP);
        }
    } else {
        lstrcpynW(g_tag, g_setting, TAG_CAP);
        if (!is_builtin(g_tag) && external_index(g_tag) < 0) {
            LOG("i18n: 未知语言 \"%s\"，回退 en-US", g_tag);
            lstrcpynW(g_tag, TEXT("en-US"), TAG_CAP);
        }
    }

    /* active table */
    const wchar_t *const *src = (lstrcmpiW(g_tag, TEXT("zh-Hans")) == 0) ? g_zh : g_en;
    for (int i = 0; i < LIMB_S_COUNT; i++)
        g_out[i] = src[i];

    /* defaults the override may replace */
    lstrcpynW(g_font, TEXT("Microsoft YaHei UI"), FONT_CAP);
    g_arena_used = 0;
    load_override(g_tag);

    /* index of the configured value in the cycle list */
    g_index = 0;
    if (lstrcmpiW(g_setting, TEXT("auto")) != 0) {
        g_index = limb_i18n_language_count() - 1; /* resolved below */
        for (int i = 0; i < limb_i18n_language_count(); i++) {
            if (lstrcmpiW(limb_i18n_language_tag(i), g_setting) == 0) {
                g_index = i;
                break;
            }
        }
    }

    for (int i = 0; i < LIMB_S_COUNT; i++) {
        if (!g_out[i]) {
            LOG("i18n: 字符串 %d 未翻译（构建问题）", i);
            g_out[i] = TEXT("");
        }
    }

    LOG("i18n: 设置=%s 生效=%s", g_setting, g_tag);
}

const wchar_t *limb_str(int id) {
    if (id < 0 || id >= LIMB_S_COUNT) return TEXT("");
    return g_out[id] ? g_out[id] : TEXT("");
}

const wchar_t *limb_i18n_tag(void) { return g_tag; }

const wchar_t *limb_i18n_font(void) { return g_font[0] ? g_font : TEXT("Microsoft YaHei UI"); }

int limb_i18n_language_count(void) { return 3 + g_ext_count; }

/* index 0 = auto, 1 = zh-Hans, 2 = en-US, 3.. = external tags */
const wchar_t *limb_i18n_language_tag(int index) {
    if (index <= 0) return TEXT("auto");
    if (index == 1) return TEXT("zh-Hans");
    if (index == 2) return TEXT("en-US");
    int ext = index - 3;
    if (ext >= 0 && ext < g_ext_count) return g_ext_tags[ext];
    return TEXT("auto");
}

const wchar_t *limb_i18n_language_name(int index) {
    static wchar_t buf[NAME_CAP * 2];

    if (index <= 0) {
        const wchar_t *name = limb_i18n_tag();
        if (lstrcmpiW(name, TEXT("zh-Hans")) == 0) name = limb_str(LIMB_S_LANG_NAME_ZH_HANS);
        else if (lstrcmpiW(name, TEXT("en-US")) == 0) name = limb_str(LIMB_S_LANG_NAME_EN_US);
        else {
            int ext = external_index(name);
            if (ext >= 0) name = g_ext_names[ext];
        }
        StringCchPrintfW(buf, STR_LEN(buf), limb_str(LIMB_S_LANG_AUTO_FORMAT), name);
        return buf;
    }
    if (index == 1) return limb_str(LIMB_S_LANG_NAME_ZH_HANS);
    if (index == 2) return limb_str(LIMB_S_LANG_NAME_EN_US);

    int ext = index - 3;
    if (ext >= 0 && ext < g_ext_count) return g_ext_names[ext];
    return limb_i18n_language_tag(index);
}

int limb_i18n_language_index(void) { return g_index; }
