/*
 * Android Debloater - Cross-Platform OS Helpers
 */

#include "platform.h"

#ifdef G_OS_WIN32
#include <windows.h>
#elif defined(__APPLE__)
#include <mach-o/dyld.h>
#include <stdlib.h>
#endif

gchar *platform_get_executable_dir(void) {
#ifdef G_OS_WIN32
    wchar_t wbuf[MAX_PATH];
    DWORD len = GetModuleFileNameW(NULL, wbuf, MAX_PATH);
    if (len == 0 || len >= MAX_PATH) return NULL;
    gchar *utf8 = g_utf16_to_utf8((const gunichar2 *)wbuf, (glong)len, NULL, NULL, NULL);
    if (!utf8) return NULL;
    gchar *dir = g_path_get_dirname(utf8);
    g_free(utf8);
    return dir;
#elif defined(__APPLE__)
    uint32_t size = 0;
    _NSGetExecutablePath(NULL, &size);
    if (size == 0) return NULL;
    gchar *buf = g_malloc(size + 1);
    if (_NSGetExecutablePath(buf, &size) != 0) {
        g_free(buf);
        return NULL;
    }
    char *resolved = realpath(buf, NULL);
    gchar *dir = g_path_get_dirname(resolved ? resolved : buf);
    free(resolved);
    g_free(buf);
    return dir;
#else
    gchar *exe_path = g_file_read_link("/proc/self/exe", NULL);
    if (!exe_path) return NULL;
    gchar *dir = g_path_get_dirname(exe_path);
    g_free(exe_path);
    return dir;
#endif
}

const gchar *platform_resolve_adb(void) {
    static gsize init_once = 0;
    static gchar *cached_adb = NULL;

    if (g_once_init_enter(&init_once)) {
        gchar *result = NULL;

        /* 1. Sidecar adb right next to our executable (great for portable bundles). */
        gchar *exe_dir = platform_get_executable_dir();
        if (exe_dir) {
#ifdef G_OS_WIN32
            const gchar *adb_names[] = { "adb.exe", "platform-tools\\adb.exe", NULL };
#else
            const gchar *adb_names[] = { "adb", "platform-tools/adb", NULL };
#endif
            for (int i = 0; adb_names[i] != NULL; i++) {
                gchar *cand = g_build_filename(exe_dir, adb_names[i], NULL);
                if (g_file_test(cand, G_FILE_TEST_IS_EXECUTABLE)) {
                    result = cand;
                    break;
                }
                g_free(cand);
            }
            g_free(exe_dir);
        }

        /* 2. Standard PATH lookup. */
        if (!result) {
            result = g_find_program_in_path("adb");
        }

        /* 3. Common locations missed when GUI apps launch from Finder/desktop launchers. */
        if (!result) {
#ifdef __APPLE__
            const gchar *fallbacks[] = {
                "/opt/homebrew/bin/adb",
                "/usr/local/bin/adb",
                NULL
            };
#elif defined(G_OS_WIN32)
            const gchar *fallbacks[] = { NULL };
#else
            const gchar *fallbacks[] = {
                "/usr/bin/adb",
                "/usr/local/bin/adb",
                NULL
            };
#endif
            for (int i = 0; fallbacks[i] != NULL; i++) {
                if (g_file_test(fallbacks[i], G_FILE_TEST_IS_EXECUTABLE)) {
                    result = g_strdup(fallbacks[i]);
                    break;
                }
            }
        }

        cached_adb = result ? result : g_strdup("adb");
        g_once_init_leave(&init_once, 1);
    }

    return cached_adb;
}
