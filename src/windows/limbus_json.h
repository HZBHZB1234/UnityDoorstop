/*
 * limbus_json.h — launcher.json access for the native dialogs.
 *
 * Thin wrapper over the vendored yyjson: the file is parsed once, individual keys
 * are read and written on the in-memory document, and a save rewrites the whole
 * file. That keeps every unknown key (including ModPolicy.* written here and any
 * future key the managed core adds) intact and in order, without the text surgery
 * the previous implementation did — which produced invalid JSON whenever a key had
 * to be appended to a pretty-printed file.
 */
#ifndef LIMBUS_JSON_H
#define LIMBUS_JSON_H

#include <wchar.h>

/* Loads <game>\PortableLethe\launcher.json.
 * Returns 1 when a file was parsed, 0 when the in-memory document had to be seeded
 * with defaults (missing file, or a broken file that was backed up first). */
int limbus_json_load(void);

/* Serializes the document, re-parses the result to prove it is valid, and only then
 * replaces the file. Never writes invalid JSON and never writes over a file it could
 * not read (that path goes through the .bad backup in limbus_json_load). */
void limbus_json_save(void);

/* Frees the in-memory document; call once the dialogs are done. */
void limbus_json_free(void);

/* ---- small file helpers shared by the other native dialogs -------------------
 * Both are relative to the game directory (the folder holding winhttp.dll); the
 * framework directory is <game>\PortableLethe. */

/* Copies the game directory (no trailing separator) into `out`. */
void limbus_game_dir(wchar_t *out, int cap);

/* Reads <game>\<relpath> into a malloc'd, NUL-terminated UTF-8 buffer. UTF-16LE input
 * (old builds, or a Notepad "Unicode" save) is converted. Returns NULL on failure;
 * free() the result. `out_len` may be NULL. */
char *limbus_read_text(const wchar_t *relpath, int max_bytes, int *out_len);

/* Writes UTF-8 bytes to <game>\<relpath> atomically: temp file next to it, then a
 * replace move, so a crashed write can never leave a half-written state file.
 * Returns 1 on success. */
int limbus_write_text(const wchar_t *relpath, const char *data, int len);

/* Deletes <game>\<relpath>. Returns 1 when the file no longer exists. */
int limbus_delete_file(const wchar_t *relpath);

/* Reads "WindowTopMost" (whether the launcher windows stay on top) for the window-creation
 * sites. Deliberately NOT limbus_json_load()+get_bool: that rewrites the shared document, and
 * a dialog that is already up would then save a document it never filled, dropping every key
 * it does not own. This parses a private copy and frees it again. Default 0 (off). */
int limbus_json_read_topmost(void);

int limbus_json_get_int(const wchar_t *key, int def);
int limbus_json_get_bool(const wchar_t *key, int def);
/* Reads a string value; falls back to `def` when the key is missing or not a string. */
void limbus_json_get_str(const wchar_t *key, wchar_t *out, int cap, const wchar_t *def);

void limbus_json_set_int(const wchar_t *key, int value);
void limbus_json_set_bool(const wchar_t *key, int value);
void limbus_json_set_str(const wchar_t *key, const wchar_t *value);

#endif
