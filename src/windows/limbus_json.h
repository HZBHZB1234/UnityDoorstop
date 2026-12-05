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

int limbus_json_get_int(const wchar_t *key, int def);
int limbus_json_get_bool(const wchar_t *key, int def);
/* Reads a string value; falls back to `def` when the key is missing or not a string. */
void limbus_json_get_str(const wchar_t *key, wchar_t *out, int cap, const wchar_t *def);

void limbus_json_set_int(const wchar_t *key, int value);
void limbus_json_set_bool(const wchar_t *key, int value);
void limbus_json_set_str(const wchar_t *key, const wchar_t *value);

#endif
