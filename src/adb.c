/*
 * Android Debloater - ADB Subprocess & Device Helpers
 *
 * Contributor guide:
 * - All subprocess calls use explicit argv arrays (never a shell string),
 *   preventing command injection from package names or device serials.
 * - Async calls return an AdbResult through GTask so callers can read stdout,
 *   stderr, and raw wait status (exit_status) cleanly without delimiter hacks.
 * - Pure parsing functions (adb_parse_*) live here so tests/test_core.c can
 *   verify them directly without needing a physical phone.
 */

#include "adb.h"
#include "platform.h"
#include <string.h>

static gchar **resolve_argv_adb(const gchar *const *argv) {
    if (!argv || !argv[0]) return NULL;
    guint n = g_strv_length((gchar **)argv);
    gchar **copy = g_new(gchar *, n + 1);
    if (g_strcmp0(argv[0], "adb") == 0) {
        copy[0] = g_strdup(platform_resolve_adb());
    } else {
        copy[0] = g_strdup(argv[0]);
    }
    for (guint i = 1; i < n; i++) {
        copy[i] = g_strdup(argv[i]);
    }
    copy[n] = NULL;
    return copy;
}

static AdbResult *make_adb_result(GSubprocess *proc, gchar *stdout_buf, gchar *stderr_buf) {
    AdbResult *result = g_new0(AdbResult, 1);
    result->if_exited = g_subprocess_get_if_exited(proc);
    result->exit_code = result->if_exited ? g_subprocess_get_exit_status(proc) : -1;
    result->if_signaled = g_subprocess_get_if_signaled(proc);
    result->term_sig = result->if_signaled ? g_subprocess_get_term_sig(proc) : 0;
    result->stdout_str = stdout_buf ? stdout_buf : g_strdup("");
    result->stderr_str = stderr_buf ? stderr_buf : g_strdup("");
    return result;
}

void adb_result_free(AdbResult *res) {
    if (!res) return;
    g_free(res->stdout_str);
    g_free(res->stderr_str);
    g_free(res);
}

void adb_device_info_free(AdbDeviceInfo *info) {
    if (!info) return;
    g_free(info->serial);
    g_free(info->state);
    g_free(info->label);
    g_free(info);
}

typedef struct {
    GTask *task;
    GSubprocess *proc;
} SubprocessRunCtx;

static void on_subprocess_communicated(GObject *source_object, GAsyncResult *res, gpointer user_data) {
    GSubprocess *proc = G_SUBPROCESS(source_object);
    SubprocessRunCtx *ctx = (SubprocessRunCtx *)user_data;
    gchar *stdout_buf = NULL;
    gchar *stderr_buf = NULL;
    GError *error = NULL;

    g_subprocess_communicate_utf8_finish(proc, res, &stdout_buf, &stderr_buf, &error);
    if (error) {
        g_task_return_error(ctx->task, error);
        g_free(stdout_buf);
        g_free(stderr_buf);
    } else {
        g_task_return_pointer(ctx->task, make_adb_result(proc, stdout_buf, stderr_buf), (GDestroyNotify)adb_result_free);
    }

    g_object_unref(ctx->task);
    g_object_unref(proc);
    g_free(ctx);
}

void adb_run_async(const gchar *const *argv, GAsyncReadyCallback callback, gpointer user_data) {
    GTask *task = g_task_new(NULL, NULL, callback, user_data);
    GError *error = NULL;
    gchar **resolved = resolve_argv_adb(argv);
    GSubprocess *proc = g_subprocess_newv(
        (const gchar *const *)resolved,
        G_SUBPROCESS_FLAGS_STDOUT_PIPE | G_SUBPROCESS_FLAGS_STDERR_PIPE,
        &error
    );
    g_strfreev(resolved);
    if (error) {
        g_task_return_error(task, error);
        g_object_unref(task);
        return;
    }

    SubprocessRunCtx *ctx = g_new0(SubprocessRunCtx, 1);
    ctx->task = task;
    ctx->proc = proc;
    g_subprocess_communicate_utf8_async(proc, NULL, NULL, on_subprocess_communicated, ctx);
}

gboolean adb_parse_async_result(
    GObject *source_object,
    GAsyncResult *res,
    gint *out_exit_code,
    gchar **out_stdout,
    gchar **out_stderr,
    GError **error
) {
    (void)source_object;
    AdbResult *result = g_task_propagate_pointer(G_TASK(res), error);
    if (!result) return FALSE;

    if (out_exit_code) {
        *out_exit_code = result->if_exited ? result->exit_code : -1;
    }
    if (out_stdout) {
        *out_stdout = result->stdout_str;
        result->stdout_str = NULL;
    }
    if (out_stderr) {
        *out_stderr = result->stderr_str;
        result->stderr_str = NULL;
    }
    adb_result_free(result);
    return TRUE;
}

AdbResult *adb_run_sync(const gchar *const *argv, GError **error) {
    gchar **resolved = resolve_argv_adb(argv);
    GSubprocess *proc = g_subprocess_newv(
        (const gchar *const *)resolved,
        G_SUBPROCESS_FLAGS_STDOUT_PIPE | G_SUBPROCESS_FLAGS_STDERR_PIPE,
        error
    );
    g_strfreev(resolved);
    if (!proc) return NULL;

    gchar *stdout_buf = NULL;
    gchar *stderr_buf = NULL;
    if (!g_subprocess_communicate_utf8(proc, NULL, NULL, &stdout_buf, &stderr_buf, error)) {
        g_free(stdout_buf);
        g_free(stderr_buf);
        g_object_unref(proc);
        return NULL;
    }

    AdbResult *result = make_adb_result(proc, stdout_buf, stderr_buf);
    g_object_unref(proc);
    return result;
}

GPtrArray *adb_parse_devices_output(const gchar *stdout_str) {
    GPtrArray *devices = g_ptr_array_new_with_free_func((GDestroyNotify)adb_device_info_free);
    if (!stdout_str || *stdout_str == '\0') return devices;

    gchar **lines = g_strsplit(stdout_str, "\n", -1);
    for (int i = 0; lines[i] != NULL; i++) {
        gchar *line = g_strstrip(lines[i]);
        if (*line == '\0') continue;
        if (g_str_has_prefix(line, "List of devices")) continue;
        if (g_str_has_prefix(line, "* daemon")) continue;

        gchar **parts = g_strsplit(line, "\t", 2);
        if (g_strv_length(parts) == 2) {
            gchar *serial = g_strstrip(parts[0]);
            gchar *state = g_strstrip(parts[1]);
            if (*serial != '\0' && *state != '\0') {
                AdbDeviceInfo *info = g_new0(AdbDeviceInfo, 1);
                info->serial = g_strdup(serial);
                info->state = g_strdup(state);
                info->label = g_strdup(serial);
                g_ptr_array_add(devices, info);
            }
        }
        g_strfreev(parts);
    }
    g_strfreev(lines);
    return devices;
}

GHashTable *adb_parse_installed_packages_output(const gchar *stdout_str) {
    GHashTable *set = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
    if (!stdout_str || *stdout_str == '\0') return set;

    gchar **lines = g_strsplit(stdout_str, "\n", -1);
    for (int i = 0; lines[i] != NULL; i++) {
        gchar *line = g_strstrip(lines[i]);
        if (g_str_has_prefix(line, "package:")) {
            const gchar *pkg = line + strlen("package:");
            if (*pkg != '\0') {
                g_hash_table_add(set, g_strdup(pkg));
            }
        }
    }
    g_strfreev(lines);
    return set;
}

static const gchar *match_oem_token(const gchar *lower) {
    if (!lower || *lower == '\0') return NULL;
    if (strstr(lower, "samsung")) return "Samsung";
    if (strstr(lower, "xiaomi") || strstr(lower, "redmi") || strstr(lower, "poco")) return "Xiaomi";
    if (strstr(lower, "oneplus")) return "OnePlus";
    if (strstr(lower, "realme")) return "RealMe";
    if (strstr(lower, "oppo")) return "Oppo";
    if (strstr(lower, "vivo") || strstr(lower, "iqoo")) return "Vivo";
    if (strstr(lower, "sony")) return "Sony";
    if (strstr(lower, "motorola")) return "Motorola";
    if (strstr(lower, "lenovo")) return "Lenovo";
    if (strstr(lower, "nokia") || strstr(lower, "hmd")) return "Nokia";
    if (strstr(lower, "tcl") || strstr(lower, "alcatel")) return "TCL";
    if (strstr(lower, "zte") || strstr(lower, "nubia")) return "ZTE";
    if (strstr(lower, "google")) return "Google";
    if (strstr(lower, "honor")) return "Honor";
    if (strstr(lower, "huawei")) return "Huawei";
    if (strstr(lower, "nothing")) return "Nothing";
    if (strstr(lower, "tecno") || strstr(lower, "infinix") || strstr(lower, "itel") || strstr(lower, "transsion")) {
        return "Transsion";
    }
    if (strstr(lower, "asus")) return "Asus";
    return NULL;
}

/* Check `brand` first so sub-brands (e.g. POCO, realme, OnePlus, Honor) win over parent OEMs. */
const gchar *adb_match_manufacturer(const gchar *manufacturer, const gchar *brand) {
    const gchar *matched = NULL;
    if (brand && *brand) {
        gchar *lower = g_strstrip(g_ascii_strdown(brand, -1));
        matched = match_oem_token(lower);
        g_free(lower);
        if (matched) return matched;
    }
    if (manufacturer && *manufacturer) {
        gchar *lower = g_strstrip(g_ascii_strdown(manufacturer, -1));
        matched = match_oem_token(lower);
        g_free(lower);
    }
    return matched;
}

gboolean adb_output_is_uninstall_ok(const gchar *stdout_str) {
    if (!stdout_str) return FALSE;
    gchar *copy = g_strdup(stdout_str);
    g_strstrip(copy);
    gboolean ok = g_str_has_prefix(copy, "Success");
    g_free(copy);
    return ok;
}

gboolean adb_output_is_disable_ok(const gchar *stdout_str) {
    if (!stdout_str) return FALSE;
    gchar *lower = g_ascii_strdown(stdout_str, -1);
    gboolean ok = (strstr(lower, "disabled") != NULL);
    g_free(lower);
    return ok;
}

gboolean adb_output_is_restore_ok(gboolean exited_zero, const gchar *stdout_str, const gchar *stderr_str) {
    if (!stdout_str) return FALSE;
    gchar *s = g_strdup(stdout_str);
    g_strstrip(s);

    gboolean looks_failed = (strstr(s, "doesn't exist") != NULL) ||
                            (g_ascii_strncasecmp(s, "Failure", 7) == 0) ||
                            (g_ascii_strncasecmp(s, "Error", 5) == 0);
    gboolean stderr_empty = TRUE;
    if (stderr_str) {
        gchar *e = g_strdup(stderr_str);
        g_strstrip(e);
        stderr_empty = (*e == '\0');
        g_free(e);
    }

    gboolean ok = !looks_failed &&
                  (g_str_has_prefix(s, "Package") ||
                   g_str_has_prefix(s, "Enabled") ||
                   strstr(s, "installed for user") != NULL ||
                   (exited_zero && stderr_empty));
    g_free(s);
    return ok;
}

void adb_pair_async(const gchar *host_port, const gchar *code, GAsyncReadyCallback callback, gpointer user_data) {
    const gchar *argv[] = {"adb", "pair", host_port, code, NULL};
    adb_run_async(argv, callback, user_data);
}

void adb_connect_async(const gchar *host_port, GAsyncReadyCallback callback, gpointer user_data) {
    const gchar *argv[] = {"adb", "connect", host_port, NULL};
    adb_run_async(argv, callback, user_data);
}

AdbResult *adb_pair_sync(const gchar *host_port, const gchar *code, GError **error) {
    const gchar *argv[] = {"adb", "pair", host_port, code, NULL};
    return adb_run_sync(argv, error);
}

AdbResult *adb_connect_sync(const gchar *host_port, GError **error) {
    const gchar *argv[] = {"adb", "connect", host_port, NULL};
    return adb_run_sync(argv, error);
}

gchar *adb_get_prop_sync(const gchar *device_id, const gchar *prop_name) {
    const gchar *argv[] = {"adb", "-s", device_id, "shell", "getprop", prop_name, NULL};
    AdbResult *res = adb_run_sync(argv, NULL);
    if (!res) return NULL;
    gchar *out = g_strdup(g_strstrip(res->stdout_str));
    adb_result_free(res);
    if (*out == '\0') {
        g_free(out);
        return NULL;
    }
    return out;
}

GPtrArray *adb_list_devices_sync(GError **error) {
    const gchar *argv[] = {"adb", "devices", NULL};
    AdbResult *res = adb_run_sync(argv, error);
    if (!res) return NULL;
    if (!adb_result_ok(res)) {
        g_set_error(
            error, G_IO_ERROR, G_IO_ERROR_FAILED,
            "adb devices failed: %s",
            (res->stderr_str && *g_strstrip(res->stderr_str)) ? res->stderr_str : "unknown error"
        );
        adb_result_free(res);
        return NULL;
    }
    GPtrArray *devices = adb_parse_devices_output(res->stdout_str);
    adb_result_free(res);
    return devices;
}

GHashTable *adb_list_installed_packages_sync(const gchar *device_id, GError **error) {
    const gchar *argv[] = {"adb", "-s", device_id, "shell", "pm", "list", "packages", "--user", "0", NULL};
    AdbResult *res = adb_run_sync(argv, error);
    if (!res) return NULL;
    GHashTable *set = adb_parse_installed_packages_output(res->stdout_str);
    adb_result_free(res);
    return set;
}
