/*
 * Android Debloater - Cross-Platform OS Helpers
 *
 * Isolates Linux, Windows (MinGW/MSYS2), and macOS differences in one place
 * so the rest of the codebase stays strictly portable GLib/GTK4/Libadwaita.
 */

#ifndef DEBLOAT_PLATFORM_H
#define DEBLOAT_PLATFORM_H

#include <glib.h>

/**
 * Returns the directory containing the running executable (caller frees with g_free),
 * or NULL if it cannot be determined.
 */
gchar *platform_get_executable_dir(void);

/**
 * Returns the resolved path to the `adb` binary (owned internally, do NOT free).
 * Checks next to the executable first (sidecar adb / adb.exe), then PATH, then
 * common Homebrew/system locations on macOS and Linux.
 */
const gchar *platform_resolve_adb(void);

#endif /* DEBLOAT_PLATFORM_H */
