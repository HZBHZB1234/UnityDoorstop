#ifndef IL2CPP_SCAN_H
#define IL2CPP_SCAN_H

#include <stdint.h>
#include "../util/util.h"
#include <windows.h>

/*
 * 自解析混淆导出（Self-recovery of obfuscated IL2CPP exports）
 *
 * 本游戏（Limbus Company）的 GameAssembly 导出名逐构建随机旋转，但
 * UnityPlayer.dll 内含一组稳定的 export-name resolver 记录：
 *
 *     lea r?, [rip+disp32]      ; 48 8D 05 disp32 —— 加载当前构建的混淆导出名
 *     call GetProcAddress(GameAssembly, name)
 *     mov [rip+disp32], rax     ; 48 89 05 disp32 —— 把解析结果写入可写数据槽
 *
 * 每条记录给出 { resolve_rva, slot_rva, 混淆名 }。slot 的语义身份
 * （哪个 slot 是 il2cpp_method_get_name）由引擎代码决定，跨构建恒定；
 * 内嵌档案 il2cpp_slots.h（由 Lethe 参考对离线生成，并经 Unity PDB 交叉验证）
 * 记录 标准名 -> { resolve_rva, slot_rva }。
 *
 * 运行时扫描当前 UnityPlayer + GameAssembly：
 *   1. 收集全部 resolver 记录（每条混淆名必须真实存在于 GameAssembly 导出表）
 *   2. 与档案做 slot 拓扑匹配（同 .text 族 → 精确 RVA；否则唯一平移双射）
 *   3. 恢复当前构建 234 条 standard -> obfuscated 映射，填入 il2cpp_map
 *   4. 分析完成后写回 <app_dir>/il2cpp_mappings.txt 供托管侧 ExportResolver 使用
 *
 * 全程不读取 il2cpp_mappings.txt —— 静态映射文件只是自解析的输出物。
 */

/* 扫描 UnityPlayer 并恢复映射。player=UnityPlayer, game=GameAssembly,
 * app_dir 用于写回 il2cpp_mappings.txt。成功返回 TRUE。 */
bool_t il2cpp_scan_recover(HMODULE player, HMODULE game, const char_t *app_dir);

/* 用内嵌档案的 resolve_rva 直接读出某标准名的「当前混淆导出名」——
 * 不扫描（微秒级），供装载器通知回调在锁内快速点火使用。
 * 成功返回 1 并把名字写入 out[64]。 */
int il2cpp_scan_name_for(HMODULE player, const char *standard, char out[64]);

#endif
