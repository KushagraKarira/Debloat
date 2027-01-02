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
#include <string.h>
#include <sys/wait.h>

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

void adb_mdns_service_free(AdbMdnsService *svc) {
    if (!svc) return;
    g_free(svc->instance);
    g_free(svc->service_type);
    g_free(svc->address);
    g_free(svc);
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
        AdbResult *result = g_new0(AdbResult, 1);
        result->exit_status = g_subprocess_get_status(proc);
        result->stdout_str = stdout_buf ? stdout_buf : g_strdup("");
        result->stderr_str = stderr_buf ? stderr_buf : g_strdup("");
        g_task_return_pointer(ctx->task, result, (GDestroyNotify)adb_result_free);
    }

    g_object_unref(ctx->task);
    g_object_unref(proc);
    g_free(ctx);
}

void adb_run_async(const gchar *const *argv, GAsyncReadyCallback callback, gpointer user_data) {
    GTask *task = g_task_new(NULL, NULL, callback, user_data);
    GError *error = NULL;
    GSubprocess *proc = g_subprocess_newv(
        argv,
        G_SUBPROCESS_FLAGS_STDOUT_PIPE | G_SUBPROCESS_FLAGS_STDERR_PIPE,
        &error
    );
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
    gint *out_exit_status,
    gchar **out_stdout,
    gchar **out_stderr,
    GError **error
) {
    (void)source_object;
    AdbResult *result = g_task_propagate_pointer(G_TASK(res), error);
    if (!result) return FALSE;

    if (out_exit_status) *out_exit_status = result->exit_status;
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
    GSubprocess *proc = g_subprocess_newv(
        argv,
        G_SUBPROCESS_FLAGS_STDOUT_PIPE | G_SUBPROCESS_FLAGS_STDERR_PIPE,
        error
    );
    if (!proc) return NULL;

    gchar *stdout_buf = NULL;
    gchar *stderr_buf = NULL;
    if (!g_subprocess_communicate_utf8(proc, NULL, NULL, &stdout_buf, &stderr_buf, error)) {
        g_free(stdout_buf);
        g_free(stderr_buf);
        g_object_unref(proc);
        return NULL;
    }

    AdbResult *result = g_new0(AdbResult, 1);
    result->exit_status = g_subprocess_get_status(proc);
    result->stdout_str = stdout_buf ? stdout_buf : g_strdup("");
    result->stderr_str = stderr_buf ? stderr_buf : g_strdup("");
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

gchar *adb_extract_host(const gchar *host_port) {
    if (!host_port) return NULL;
    gchar *s = g_strstrip(g_strdup(host_port));
    if (*s == '\0') {
        g_free(s);
        return NULL;
    }

    if (s[0] == '[') {
        const gchar *close = strchr(s, ']');
        if (!close || close == s + 1) {
            g_free(s);
            return NULL;
        }
        gchar *host = g_strndup(s, (gsize)(close - s + 1));
        g_free(s);
        return host;
    }

    const gchar *first_colon = strchr(s, ':');
    const gchar *last_colon = strrchr(s, ':');
    if (first_colon && first_colon != last_colon) {
        /* Bare IPv6 address (multiple colons, no brackets). Wrap in brackets. */
        gchar *host = g_strdup_printf("[%s]", s);
        g_free(s);
        return host;
    }
    if (first_colon) {
        if (first_colon == s) {
            g_free(s);
            return NULL;
        }
        gchar *host = g_strndup(s, (gsize)(first_colon - s));
        g_free(s);
        return host;
    }

    return s;
}

GPtrArray *adb_parse_mdns_services_output(const gchar *stdout_str, const gchar *service_type) {
    GPtrArray *services = g_ptr_array_new_with_free_func((GDestroyNotify)adb_mdns_service_free);
    if (!stdout_str || *stdout_str == '\0') return services;

    gchar *want_type = NULL;
    if (service_type && *service_type) {
        want_type = g_strdup(service_type);
        gsize wlen = strlen(want_type);
        if (wlen > 0 && want_type[wlen - 1] == '.') want_type[wlen - 1] = '\0';
    }

    gchar **lines = g_strsplit(stdout_str, "\n", -1);
    for (int i = 0; lines[i] != NULL; i++) {
        gchar *line = g_strstrip(lines[i]);
        if (*line == '\0') continue;
        if (g_str_has_prefix(line, "List of discovered")) continue;
        if (g_str_has_prefix(line, "* daemon")) continue;

        /* Split into 3 whitespace-separated fields: instance, service_type, address. */
        const gchar *p = line;
        const gchar *tok_start[3];
        gsize tok_len[3];
        gint count = 0;
        while (*p && count < 3) {
            while (*p && g_ascii_isspace((guchar)*p)) p++;
            if (!*p) break;
            tok_start[count] = p;
            while (*p && !g_ascii_isspace((guchar)*p)) p++;
            tok_len[count] = (gsize)(p - tok_start[count]);
            count++;
        }
        if (count < 3) continue;

        gchar *type = g_strndup(tok_start[1], tok_len[1]);
        gsize tlen = strlen(type);
        if (tlen > 0 && type[tlen - 1] == '.') type[tlen - 1] = '\0';

        if (!want_type || g_strcmp0(type, want_type) == 0) {
            AdbMdnsService *svc = g_new0(AdbMdnsService, 1);
            svc->instance = g_strndup(tok_start[0], tok_len[0]);
            svc->service_type = type;
            svc->address = g_strndup(tok_start[2], tok_len[2]);
            g_ptr_array_add(services, svc);
        } else {
            g_free(type);
        }
    }
    g_strfreev(lines);
    g_free(want_type);
    return services;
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
    if (strstr(lower, "motorola") || g_str_has_prefix(lower, "moto")) return "Motorola";
    if (strstr(lower, "lenovo")) return "Lenovo";
    if (strstr(lower, "nokia") || strstr(lower, "hmd")) return "Nokia";
    if (strstr(lower, "tcl") || strstr(lower, "alcatel")) return "TCL";
    if (strstr(lower, "zte") || strstr(lower, "nubia") || strstr(lower, "redmagic")) return "ZTE";
    if (strstr(lower, "google")) return "Google";
    if (strstr(lower, "honor")) return "Honor";
    if (strstr(lower, "huawei")) return "Huawei";
    if (strstr(lower, "nothing") || g_strcmp0(lower, "cmf") == 0 || g_str_has_prefix(lower, "cmf ")) return "Nothing";
    if (strstr(lower, "tecno") || strstr(lower, "infinix") || strstr(lower, "itel") || strstr(lower, "transsion")) {
        return "Transsion";
    }
    if (strstr(lower, "asus")) return "Asus";
    if (strstr(lower, "amazon")) return "Amazon";
    if (g_strcmp0(lower, "lg") == 0 || strstr(lower, "lge") || g_str_has_prefix(lower, "lg-") || g_str_has_prefix(lower, "lg ")) {
        return "LG";
    }
    if (strstr(lower, "meizu")) return "Meizu";
    if (strstr(lower, "onyx") || strstr(lower, "boox")) return "Onyx";
    if (strstr(lower, "bigme")) return "Bigme";
    if (strstr(lower, "blackview")) return "Blackview";
    if (strstr(lower, "unihertz") || strstr(lower, "agui")) return "Unihertz";
    if (strstr(lower, "fairphone")) return "Fairphone";
    if (strstr(lower, "wiko")) return "Wiko";
    if (strstr(lower, "nvidia") || strstr(lower, "shield")) return "AndroidTV";
    if (strstr(lower, "jio") || strstr(lower, "reliance")) return "Jio";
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

gboolean adb_output_is_restore_ok(gint exit_status, const gchar *stdout_str, const gchar *stderr_str) {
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
                   (WIFEXITED(exit_status) && WEXITSTATUS(exit_status) == 0 && stderr_empty));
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

void adb_mdns_check_async(GAsyncReadyCallback callback, gpointer user_data) {
    const gchar *argv[] = {"adb", "mdns", "check", NULL};
    adb_run_async(argv, callback, user_data);
}

void adb_mdns_services_async(GAsyncReadyCallback callback, gpointer user_data) {
    const gchar *argv[] = {"adb", "mdns", "services", NULL};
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
    if (!WIFEXITED(res->exit_status) || WEXITSTATUS(res->exit_status) != 0) {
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
