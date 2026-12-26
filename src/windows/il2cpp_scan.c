#include "il2cpp_scan.h"
#include "il2cpp_map.h"
#include "il2cpp_slots.h"

#include "../crt.h"
#include "../util/logging.h"
#include "../util/util.h"

#include <windows.h>

/* 移植自 patch.c 的扫描常量：resolver 记录窗口与最大记录数 */
#define RESOLVER_WINDOW 64
#define MAX_API_RESOLVERS 384

/* ------------------------------------------------------------------ */
/* PE 辅助                                                             */
/* ------------------------------------------------------------------ */
static const IMAGE_NT_HEADERS64 *module_headers(HMODULE module) {
    if (!module)
        return NULL;
    const IMAGE_DOS_HEADER *dos = (const IMAGE_DOS_HEADER *)module;
    if (dos->e_magic != IMAGE_DOS_SIGNATURE)
        return NULL;
    const IMAGE_NT_HEADERS64 *nt =
        (const IMAGE_NT_HEADERS64 *)((const unsigned char *)module +
                                     dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE ||
        nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC)
        return NULL;
    return nt;
}

/* 指针是否落在满足特征位的节里：want 必须全部命中，avoid 全部回避。 */
static int pointer_in_section(HMODULE module, const void *pointer, DWORD want,
                              DWORD avoid) {
    const IMAGE_NT_HEADERS64 *nt = module_headers(module);
    if (!nt || !pointer)
        return 0;
    uintptr_t base = (uintptr_t)module;
    uintptr_t address = (uintptr_t)pointer;
    if (address < base || address - base >= nt->OptionalHeader.SizeOfImage)
        return 0;
    uint32_t rva = (uint32_t)(address - base);
    const IMAGE_SECTION_HEADER *section = IMAGE_FIRST_SECTION(nt);
    for (unsigned i = 0; i < nt->FileHeader.NumberOfSections;
         ++i, ++section) {
        uintptr_t size = section->Misc.VirtualSize;
        if (section->SizeOfRawData > size)
            size = section->SizeOfRawData;
        if (rva >= section->VirtualAddress &&
            rva < section->VirtualAddress + size) {
            if ((section->Characteristics & want) != want)
                return 0;
            if (section->Characteristics & avoid)
                return 0;
            return 1;
        }
    }
    return 0;
}

static int pointer_in_executable(HMODULE module, const void *pointer) {
    return pointer_in_section(module, pointer, IMAGE_SCN_MEM_EXECUTE, 0);
}

static int pointer_in_writable_data(HMODULE module, const void *pointer) {
    return pointer_in_section(module, pointer,
                              IMAGE_SCN_MEM_WRITE, IMAGE_SCN_MEM_EXECUTE);
}

static int pointer_in_readable_data(HMODULE module, const void *pointer) {
    return pointer_in_section(module, pointer,
                              IMAGE_SCN_MEM_READ, IMAGE_SCN_MEM_EXECUTE);
}

/* ------------------------------------------------------------------ */
/* 指令识别（移植 patch.c rip_relative_lea / rip_relative_store）       */
/* ------------------------------------------------------------------ */
static int rip_relative_lea(const unsigned char *code,
                            const unsigned char *end,
                            const unsigned char **target) {
    if (!code || code + 7 > end || (code[0] & 0xf8) != 0x48 ||
        code[1] != 0x8d || (code[2] & 0xc7) != 0x05)
        return 0;
    int32_t displacement;
    memcpy(&displacement, code + 3, sizeof(displacement));
    *target = code + 7 + (intptr_t)displacement;
    return 7;
}

static int rip_relative_store(const unsigned char *code,
                              const unsigned char *end,
                              void *volatile **slot) {
    if (!code || code + 7 > end || (code[0] & 0xf8) != 0x48 ||
        code[1] != 0x89 || (code[2] & 0xc7) != 0x05)
        return 0;
    int32_t displacement;
    memcpy(&displacement, code + 3, sizeof(displacement));
    *slot = (void *volatile *)(code + 7 + (intptr_t)displacement);
    return 7;
}

/* ------------------------------------------------------------------ */
/* 导出名读取（移植 patch.c read_export_name，去掉 VirtualQuery ——      */
/* 节边界已经足够）                                                    */
/* ------------------------------------------------------------------ */
static int read_export_name(HMODULE module, const void *pointer,
                            char out[64]) {
    if (!pointer_in_readable_data(module, pointer))
        return 0;
    const IMAGE_NT_HEADERS64 *nt = module_headers(module);
    uintptr_t base = (uintptr_t)module;
    uintptr_t address = (uintptr_t)pointer;
    uint32_t rva = (uint32_t)(address - base);
    uintptr_t end = 0;
    const IMAGE_SECTION_HEADER *section = IMAGE_FIRST_SECTION(nt);
    for (unsigned i = 0; i < nt->FileHeader.NumberOfSections;
         ++i, ++section) {
        uintptr_t size = section->Misc.VirtualSize;
        if (section->SizeOfRawData > size)
            size = section->SizeOfRawData;
        if (rva >= section->VirtualAddress &&
            rva < section->VirtualAddress + size &&
            (section->Characteristics & IMAGE_SCN_MEM_READ) &&
            !(section->Characteristics & IMAGE_SCN_MEM_EXECUTE)) {
            end = base + section->VirtualAddress + size;
            break;
        }
    }
    if (!end)
        return 0;
    const unsigned char *p = (const unsigned char *)pointer;
    for (unsigned i = 0; i < 63 && (uintptr_t)(p + i) < end; ++i) {
        unsigned char c = p[i];
        if (!c) {
            out[i] = 0;
            return i >= 3;
        }
        if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
              (c >= '0' && c <= '9') || c == '_'))
            return 0;
        out[i] = (char)c;
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* resolver 记录（移植 patch.c resolver_record_at / scan_api_resolvers）*/
/* ------------------------------------------------------------------ */
typedef struct {
    uint32_t resolve_rva;
    uint32_t slot_rva;
    char name[64];
} ResolverRecord;

static int resolver_record_at(HMODULE player, HMODULE game,
                              uint32_t resolve_rva, ResolverRecord *out) {
    const IMAGE_NT_HEADERS64 *nt = module_headers(player);
    if (!nt || resolve_rva + 7u < resolve_rva ||
        resolve_rva + 7u > nt->OptionalHeader.SizeOfImage)
        return 0;
    const unsigned char *at =
        (const unsigned char *)player + resolve_rva;
    const unsigned char *image_end =
        (const unsigned char *)player + nt->OptionalHeader.SizeOfImage;
    if (!pointer_in_executable(player, at))
        return 0;
    const unsigned char *name_pointer = NULL;
    char copied[64];
    if (!rip_relative_lea(at, image_end, &name_pointer) ||
        !read_export_name(player, name_pointer, copied))
        return 0;
    void *address = (void *)GetProcAddress(game, copied);
    if (!address || !pointer_in_executable(game, address))
        return 0;
    void *volatile *candidate = NULL;
    unsigned stores = 0;
    const unsigned char *limit =
        at + RESOLVER_WINDOW < image_end ? at + RESOLVER_WINDOW : image_end;
    for (const unsigned char *store = at + 7; store + 7 <= limit; ++store) {
        const unsigned char *next_name = NULL;
        char next_copied[64];
        if (rip_relative_lea(store, limit, &next_name) &&
            read_export_name(player, next_name, next_copied) &&
            GetProcAddress(game, next_copied))
            break; /* 遇到下一条 resolver 记录即停止 */
        void *volatile *slot = NULL;
        if (!rip_relative_store(store, limit, &slot) ||
            !pointer_in_writable_data(player, (const void *)slot))
            continue;
        candidate = slot;
        ++stores;
    }
    if (stores != 1 || !candidate)
        return 0;
    out->resolve_rva = resolve_rva;
    out->slot_rva = (uint32_t)((uintptr_t)candidate - (uintptr_t)player);
    memcpy(out->name, copied, sizeof(out->name));
    return 1;
}

static unsigned scan_api_resolvers(HMODULE player, HMODULE game,
                                   ResolverRecord out[MAX_API_RESOLVERS]) {
    const IMAGE_NT_HEADERS64 *nt = module_headers(player);
    uintptr_t base = (uintptr_t)player;
    unsigned count = 0;
    if (!nt)
        return 0;
    const IMAGE_SECTION_HEADER *section = IMAGE_FIRST_SECTION(nt);
    for (unsigned i = 0; i < nt->FileHeader.NumberOfSections;
         ++i, ++section) {
        if (!(section->Characteristics & IMAGE_SCN_MEM_EXECUTE) ||
            !(section->Characteristics & IMAGE_SCN_MEM_READ))
            continue;
        uintptr_t size = section->Misc.VirtualSize;
        uintptr_t start = base + section->VirtualAddress;
        uintptr_t end = start + size;
        if (end > base + nt->OptionalHeader.SizeOfImage)
            end = base + nt->OptionalHeader.SizeOfImage;
        for (uintptr_t at = start; at + 7 <= end; ++at) {
            const unsigned char *code = (const unsigned char *)at;
            const unsigned char *target = NULL;
            if (!rip_relative_lea(code, (const unsigned char *)end, &target))
                continue;
            ResolverRecord record;
            if (!resolver_record_at(player, game,
                                    (uint32_t)(at - base), &record))
                continue;
            int duplicate = 0;
            for (unsigned r = 0; r < count; ++r)
                if (out[r].resolve_rva == record.resolve_rva ||
                    out[r].slot_rva == record.slot_rva) {
                    duplicate = 1;
                    break;
                }
            if (duplicate || count >= MAX_API_RESOLVERS)
                return 0; /* 重复/超限 → 整体失败 */
            out[count++] = record;
        }
    }
    return count;
}

/* ------------------------------------------------------------------ */
/* 档案匹配（移植 patch.c bind_api_layout 的匹配段）                    */
/* ------------------------------------------------------------------ */
static int match_profile(HMODULE player, HMODULE game,
                         const ResolverRecord *records, unsigned count,
                         const char *std_out[IL2CPP_SLOTS_COUNT],
                         const char *obf_out[IL2CPP_SLOTS_COUNT]) {
    (void)player;
    (void)game;
    if (count < IL2CPP_SLOTS_COUNT ||
        count - IL2CPP_SLOTS_COUNT > IL2CPP_SLOTS_MAX_EXTRA || !count)
        return 0;

    /* 快路径：精确 RVA（同一 UnityPlayer 代码族，slot 拓扑不变） */
    int exact = 1;
    for (unsigned i = 0; i < IL2CPP_SLOTS_COUNT; ++i) {
        unsigned found = 0;
        for (unsigned r = 0; r < count; ++r) {
            if (records[r].slot_rva == il2cpp_slot_profile[i].slot_rva &&
                records[r].resolve_rva == il2cpp_slot_profile[i].resolve_rva) {
                std_out[i] = il2cpp_slot_profile[i].standard;
                obf_out[i] = records[r].name;
                found = 1;
                break;
            }
        }
        if (!found) {
            exact = 0;
            break;
        }
    }
    if (exact)
        return 1;

    /* 兜底：唯一平移双射（slot 组整体平移；允许有界多余记录） */
    int64_t base_slot = (int64_t)il2cpp_slot_profile[0].slot_rva;
    int solutions = 0;
    int64_t solution_delta = 0;
    unsigned mapping[IL2CPP_SLOTS_COUNT];
    for (unsigned cand = 0; cand < count; ++cand) {
        int64_t delta = (int64_t)records[cand].slot_rva - base_slot;
        int complete = 1;
        for (unsigned known = 0; known < IL2CPP_SLOTS_COUNT && complete;
             ++known) {
            int64_t target = (int64_t)il2cpp_slot_profile[known].slot_rva +
                             delta;
            if (target < 0 || target > UINT32_MAX) {
                complete = 0;
                break;
            }
            unsigned found = 0, index = 0;
            for (unsigned r = 0; r < count; ++r)
                if (records[r].slot_rva == (uint32_t)target) {
                    ++found;
                    index = r;
                }
            if (found != 1)
                complete = 0;
            else
                mapping[known] = index;
        }
        if (complete) {
            ++solutions;
            solution_delta = delta;
            for (unsigned k = 0; k < IL2CPP_SLOTS_COUNT; ++k) {
                std_out[k] = il2cpp_slot_profile[k].standard;
                obf_out[k] = records[mapping[k]].name;
            }
        }
    }
    if (solutions != 1)
        return 0;
    LOG("IL2CPP SCAN: slot group translated by %lld bytes",
        (long long)solution_delta);
    return 1;
}

/* ------------------------------------------------------------------ */
/* 档案快速取名：直接用 resolve_rva 解码该处的 lea → 读当前混淆名。      */
/* 供装载器通知回调（锁内）零扫描点火使用。                              */
/* ------------------------------------------------------------------ */
static int scan_name_eq(const char *a, const char *b) {
    if (!a || !b)
        return 0;
    while (*a && *a == *b) {
        a++;
        b++;
    }
    return (*a == *b);
}

int il2cpp_scan_name_for(HMODULE player, const char *standard, char out[64]) {
    if (!player || !standard || !out)
        return 0;
    const IMAGE_NT_HEADERS64 *nt = module_headers(player);
    if (!nt)
        return 0;
    for (unsigned i = 0; i < IL2CPP_SLOTS_COUNT; ++i) {
        if (!scan_name_eq(il2cpp_slot_profile[i].standard, standard))
            continue;
        uint32_t rva = il2cpp_slot_profile[i].resolve_rva;
        if (rva + 7u > nt->OptionalHeader.SizeOfImage)
            return 0;
        const unsigned char *at = (const unsigned char *)player + rva;
        const unsigned char *end =
            (const unsigned char *)player + nt->OptionalHeader.SizeOfImage;
        const unsigned char *name_pointer = NULL;
        if (!rip_relative_lea(at, end, &name_pointer))
            return 0;
        return read_export_name(player, name_pointer, out);
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* 入口：扫描 → 匹配 → 填表 → 写回映射文件                              */
/* ------------------------------------------------------------------ */
bool_t il2cpp_scan_recover(HMODULE player, HMODULE game,
                           const char_t *app_dir) {
    if (!player || !game)
        return FALSE;

    ResolverRecord records[MAX_API_RESOLVERS];
    unsigned count = scan_api_resolvers(player, game, records);
    LOG("IL2CPP SCAN: %u resolver records found in UnityPlayer", count);
    if (count < IL2CPP_SLOTS_COUNT)
        return FALSE;

    const char *std_out[IL2CPP_SLOTS_COUNT];
    const char *obf_out[IL2CPP_SLOTS_COUNT];
    if (!match_profile(player, game, records, count, std_out, obf_out)) {
        LOG("IL2CPP SCAN: slot profile match failed (count=%u)", count);
        return FALSE;
    }

    il2cpp_map_reset();
    for (unsigned i = 0; i < IL2CPP_SLOTS_COUNT; ++i)
        il2cpp_map_set(std_out[i], obf_out[i]);

    LOG("IL2CPP SCAN: recovered %d standard->obfuscated names "
        "(il2cpp_init=%S)", il2cpp_map_count(),
        il2cpp_map_obfuscated("il2cpp_init"));

    if (app_dir)
        il2cpp_map_write_file(app_dir);

    return il2cpp_map_count() > 0 ? TRUE : FALSE;
}
