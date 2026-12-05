/*
 * limbus_zip.h — zip extraction for the framework self-update.
 *
 * The actual archive reader/inflate is vendored miniz (MIT, see
 * src/windows/vendor/miniz); this is the thin, safety-oriented wrapper: entry names
 * are sanitized before they can touch the file system (no absolute paths, no "..",
 * no drive letters), and the caller still hashes every extracted file against the
 * release manifest before anything is applied.
 */
#ifndef LIMBUS_ZIP_H
#define LIMBUS_ZIP_H

#include <wchar.h>

/* Called once per entry, before it is written. `name` is the sanitized relative path
 * with backslashes. Return 0 to cancel the extraction. */
typedef int (*limb_zip_progress)(const wchar_t *name, int index, int count, void *user);

/* Extracts `zip_path` into `dest_dir` (created if needed).
 * Returns 1 on success, 0 on failure (`err` describes why), -2 when cancelled. */
int limb_zip_extract(const wchar_t *zip_path, const wchar_t *dest_dir, limb_zip_progress cb,
                     void *user, char *err, int err_cap);

#endif
