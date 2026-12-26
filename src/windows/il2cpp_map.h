#ifndef IL2CPP_MAP_H
#define IL2CPP_MAP_H

#include "../util/util.h"

/*
 * Obfuscation-recovery map.
 *
 * For obfuscated IL2CPP games (e.g. Limbus Company) the il2cpp export names are
 * mangled. The map holds standard -> obfuscated name pairs in the form:
 *
 *     il2cpp_init=<obfuscated>
 *     il2cpp_runtime_invoke=<obfuscated>
 *     ...
 *
 * The pairs are recovered at RUNTIME by il2cpp_scan_recover() (a scan of the
 * UnityPlayer export-resolver topology), NOT read from a static file. After
 * the analysis the map is written back to `il2cpp_mappings.txt` for the
 * managed Il2CppExportResolver; that file is an output, never an input.
 */

/* Empties the map. */
void il2cpp_map_reset(void);

/* Adds one standard=obfuscated pair. Returns 1 on success. */
int il2cpp_map_set(const char *standard, const char *obfuscated);

/* Returns the obfuscated (real) export name for a standard il2cpp function
 * name such as "il2cpp_init", or NULL if not present. */
const char *il2cpp_map_obfuscated(const char *standard);

/* Number of entries (for diagnostics). */
int il2cpp_map_count(void);

/* Entry accessors for diagnostics/tests (NULL when out of range). */
const char *il2cpp_map_standard_at(int index);
const char *il2cpp_map_obfuscated_at(int index);

/* Last error string (for diagnostics, wide string). */
const char_t *il2cpp_map_last_error(void);

/* Writes the current map to <dir>\il2cpp_mappings.txt. Returns 1 on success. */
int il2cpp_map_write_file(const char_t *dir);

#endif
