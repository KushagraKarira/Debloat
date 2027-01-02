/*
 * Android Debloater - Package Database Loader & Updater
 *
 * Contributor guide:
 * - To add or update Android packages, edit `packages.ini` at the repo root.
 *   If a package belongs to multiple OEMs, place its single canonical line
 *   in `[Shared]` and write `pkg.name = @shared` in each OEM section.
 * - Run `make validate` (scripts/validate_packages.py) to check formatting.
 * - Auto-fetch saves updates to ~/.local/share/android-debloater/packages.ini
 *   only after verifying valid INI syntax and at least one known section,
 *   so captive portals or broken networks never corrupt the user's cache.
 */

#include "packages.h"
#include <string.h>

void package_entry_free(PackageEntry *entry) {
    if (!entry) return;
    g_free(entry->package_name);
    g_free(entry->display_name);
    g_free(entry->description);
    g_free(entry->flags);
    g_free(entry->category);
    g_free(entry);
}

gchar *packages_user_cache_path(void) {
    return g_build_filename(g_get_user_data_dir(), "android-debloater", "packages.ini", NULL);
}

gchar *packages_resolve_ini_path(const gchar *explicit_override) {
    if (explicit_override && g_file_test(explicit_override, G_FILE_TEST_IS_REGULAR)) {
        return g_strdup(explicit_override);
    }

    const gchar *env_path = g_getenv("DEBLOATER_PACKAGES_INI");
    if (env_path && g_file_test(env_path, G_FILE_TEST_IS_REGULAR)) {
        return g_strdup(env_path);
    }

    /* Prefer user-updated cache over stale bundled files if present */
    gchar *user_cfg = packages_user_cache_path();
    if (g_file_test(user_cfg, G_FILE_TEST_IS_REGULAR)) {
        return user_cfg;
    }
    g_free(user_cfg);

    if (g_file_test("packages.ini", G_FILE_TEST_IS_REGULAR)) {
        return g_strdup("packages.ini");
    }

    gchar *exe_path = g_file_read_link("/proc/self/exe", NULL);
    if (exe_path) {
        gchar *exe_dir = g_path_get_dirname(exe_path);
        gchar *candidate = g_build_filename(exe_dir, "packages.ini", NULL);
        if (g_file_test(candidate, G_FILE_TEST_IS_REGULAR)) {
            g_free(exe_dir);
            g_free(exe_path);
            return candidate;
        }
        g_free(candidate);

        candidate = g_build_filename(exe_dir, "..", "share", "debloater", "packages.ini", NULL);
        g_free(exe_dir);
        g_free(exe_path);
        if (g_file_test(candidate, G_FILE_TEST_IS_REGULAR)) {
            return candidate;
        }
        g_free(candidate);
    }

    const gchar *appdir = g_getenv("APPDIR");
    if (appdir) {
        const gchar *appdir_rel[] = {"usr/share/debloater/packages.ini", "packages.ini", NULL};
        for (int i = 0; appdir_rel[i] != NULL; i++) {
            gchar *candidate = g_build_filename(appdir, appdir_rel[i], NULL);
            if (g_file_test(candidate, G_FILE_TEST_IS_REGULAR)) {
                return candidate;
            }
            g_free(candidate);
        }
    }

    const gchar *const *sys_dirs = g_get_system_data_dirs();
    if (sys_dirs) {
        for (int i = 0; sys_dirs[i] != NULL; i++) {
            gchar *candidate = g_build_filename(sys_dirs[i], "debloater", "packages.ini", NULL);
            if (g_file_test(candidate, G_FILE_TEST_IS_REGULAR)) {
                return candidate;
            }
            g_free(candidate);
        }
    }

    return NULL;
}

GKeyFile *packages_load_default(const gchar *explicit_override, gchar **out_source) {
    GKeyFile *kf = g_key_file_new();
    GError *error = NULL;
    gchar *path = packages_resolve_ini_path(explicit_override);

    if (path) {
        if (g_key_file_load_from_file(kf, path, G_KEY_FILE_NONE, &error)) {
            if (out_source) *out_source = path;
            else g_free(path);
            return kf;
        }
        g_warning("Failed to load %s: %s", path, error ? error->message : "unknown error");
        g_clear_error(&error);
        g_free(path);
    }

    GBytes *embedded = g_resources_lookup_data(EMBEDDED_PACKAGES_RESOURCE, G_RESOURCE_LOOKUP_FLAGS_NONE, &error);
    if (embedded) {
        if (g_key_file_load_from_bytes(kf, embedded, G_KEY_FILE_NONE, &error)) {
            g_bytes_unref(embedded);
            if (out_source) *out_source = g_strdup("embedded");
            return kf;
        }
        g_warning("Failed to parse embedded packages.ini: %s", error ? error->message : "unknown error");
        g_clear_error(&error);
        g_bytes_unref(embedded);
    } else {
        g_warning("Could not locate external or embedded packages.ini: %s", error ? error->message : "not found");
        g_clear_error(&error);
    }

    g_key_file_free(kf);
    return NULL;
}

gboolean packages_validate_ini_data(const gchar *data, gsize len, GKeyFile **out_kf, GError **error) {
    if (!data || len < 64) {
        g_set_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA, "Downloaded packages.ini is empty or too short");
        return FALSE;
    }

    GKeyFile *kf = g_key_file_new();
    if (!g_key_file_load_from_data(kf, data, len, G_KEY_FILE_NONE, error)) {
        g_key_file_free(kf);
        return FALSE;
    }

    gsize n_groups = 0;
    gchar **groups = g_key_file_get_groups(kf, &n_groups);
    gboolean valid = (n_groups >= 5 && g_key_file_has_group(kf, "Samsung") && g_key_file_has_group(kf, "Google"));
    g_strfreev(groups);

    if (!valid) {
        g_key_file_free(kf);
        g_set_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA, "Downloaded data does not look like a valid packages.ini");
        return FALSE;
    }

    if (out_kf) *out_kf = kf;
    else g_key_file_free(kf);
    return TRUE;
}

gboolean packages_save_user_cache(const gchar *data, gsize len, GError **error) {
    gchar *path = packages_user_cache_path();
    gchar *dir = g_path_get_dirname(path);
    g_mkdir_with_parents(dir, 0700);
    g_free(dir);
    gboolean ok = g_file_set_contents(path, data, (gssize)len, error);
    g_free(path);
    return ok;
}

gboolean packages_has_flag(const gchar *flags, const gchar *target_flag) {
    if (!flags || !target_flag || *flags == '\0' || *target_flag == '\0') return FALSE;
    gchar **tokens = g_strsplit(flags, ",", -1);
    gboolean found = FALSE;
    for (int i = 0; tokens[i] != NULL; i++) {
        gchar *tok = g_strstrip(tokens[i]);
        if (g_ascii_strcasecmp(tok, target_flag) == 0) {
            found = TRUE;
            break;
        }
    }
    g_strfreev(tokens);
    return found;
}

PackageEntry *packages_parse_entry(GKeyFile *kf, const gchar *category, const gchar *pkg_name) {
    if (!kf || !category || !pkg_name) return NULL;
    gchar *raw_val = g_key_file_get_string(kf, category, pkg_name, NULL);
    if (!raw_val) return NULL;

    /* Resolve canonical `@shared` references from the [Shared] section. */
    g_strstrip(raw_val);
    if (g_strcmp0(raw_val, "@shared") == 0) {
        g_free(raw_val);
        raw_val = g_key_file_get_string(kf, "Shared", pkg_name, NULL);
        if (!raw_val) return NULL;
        g_strstrip(raw_val);
    }

    gchar **parts = g_strsplit(raw_val, "|", 4);
    guint n_parts = g_strv_length(parts);

    const gchar *disp = (n_parts > 0 && parts[0] && *parts[0]) ? g_strstrip(parts[0]) : pkg_name;
    RiskLevel risk = RISK_SAFE;
    if (n_parts > 1 && parts[1]) {
        gchar *risk_str = g_strstrip(parts[1]);
        if (g_ascii_strcasecmp(risk_str, "caution") == 0) {
            risk = RISK_CAUTION;
        }
    }

    gchar *desc = (n_parts > 2 && parts[2]) ? g_strdup(g_strstrip(parts[2])) : NULL;
    if (desc && *desc == '\0') g_clear_pointer(&desc, g_free);

    gchar *flags = (n_parts > 3 && parts[3]) ? g_strdup(g_strstrip(parts[3])) : NULL;
    if (flags && *flags == '\0') g_clear_pointer(&flags, g_free);

    PackageEntry *entry = g_new0(PackageEntry, 1);
    entry->package_name = g_strdup(pkg_name);
    entry->display_name = g_strdup(disp);
    entry->description = desc;
    entry->flags = flags;
    entry->category = g_strdup(category);
    entry->risk = risk;
    entry->disable_only = packages_has_flag(flags, "disable-only");

    g_strfreev(parts);
    g_free(raw_val);
    return entry;
}

GPtrArray *packages_get_categories(GKeyFile *kf) {
    GPtrArray *cats = g_ptr_array_new_with_free_func(g_free);
    if (!kf) return cats;

    gsize n_groups = 0;
    gchar **groups = g_key_file_get_groups(kf, &n_groups);
    for (gsize i = 0; i < n_groups; i++) {
        if (g_strcmp0(groups[i], "Shared") == 0) continue;
        g_ptr_array_add(cats, g_strdup(groups[i]));
    }
    g_strfreev(groups);
    return cats;
}

GPtrArray *packages_get_for_category(GKeyFile *kf, const gchar *category_id) {
    GPtrArray *list = g_ptr_array_new_with_free_func((GDestroyNotify)package_entry_free);
    if (!kf || !category_id) return list;

    if (g_strcmp0(category_id, ALL_BLOAT_CATEGORY_ID) == 0) {
        GHashTable *seen = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
        gsize n_groups = 0;
        gchar **groups = g_key_file_get_groups(kf, &n_groups);
        for (gsize g = 0; g < n_groups; g++) {
            gsize n_keys = 0;
            gchar **keys = g_key_file_get_keys(kf, groups[g], &n_keys, NULL);
            if (!keys) continue;
            for (gsize k = 0; k < n_keys; k++) {
                if (g_hash_table_contains(seen, keys[k])) continue;
                PackageEntry *entry = packages_parse_entry(kf, groups[g], keys[k]);
                if (entry) {
                    g_hash_table_add(seen, g_strdup(keys[k]));
                    g_ptr_array_add(list, entry);
                }
            }
            g_strfreev(keys);
        }
        g_strfreev(groups);
        g_hash_table_destroy(seen);
        return list;
    }

    if (!g_key_file_has_group(kf, category_id)) return list;

    gsize n_keys = 0;
    gchar **keys = g_key_file_get_keys(kf, category_id, &n_keys, NULL);
    if (!keys) return list;

    for (gsize k = 0; k < n_keys; k++) {
        PackageEntry *entry = packages_parse_entry(kf, category_id, keys[k]);
        if (entry) g_ptr_array_add(list, entry);
    }
    g_strfreev(keys);
    return list;
}

guint packages_count_unique(GKeyFile *kf) {
    if (!kf) return 0;
    GHashTable *seen = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
    gsize n_groups = 0;
    gchar **groups = g_key_file_get_groups(kf, &n_groups);
    for (gsize g = 0; g < n_groups; g++) {
        gsize n_keys = 0;
        gchar **keys = g_key_file_get_keys(kf, groups[g], &n_keys, NULL);
        if (!keys) continue;
        for (gsize k = 0; k < n_keys; k++) {
            g_hash_table_add(seen, g_strdup(keys[k]));
        }
        g_strfreev(keys);
    }
    g_strfreev(groups);
    guint count = g_hash_table_size(seen);
    g_hash_table_destroy(seen);
    return count;
}

const gchar *packages_category_subtitle(const gchar *category_id) {
    if (!category_id) return "";
    if (g_strcmp0(category_id, ALL_BLOAT_CATEGORY_ID) == 0) return "Scan every known package";
    if (g_strcmp0(category_id, "Amazon") == 0) return "Fire Tablets / Fire OS";
    if (g_strcmp0(category_id, "AndroidTV") == 0) return "Google TV / Shield / Smart TVs";
    if (g_strcmp0(category_id, "Asus") == 0) return "Zenfone / ROG / ZenPad";
    if (g_strcmp0(category_id, "Bigme") == 0) return "Bigme E-Ink Devices";
    if (g_strcmp0(category_id, "Blackview") == 0) return "Blackview / Rugged Tabs";
    if (g_strcmp0(category_id, "Fairphone") == 0) return "Fairphone Devices";
    if (g_strcmp0(category_id, "Google") == 0) return "Pixel / Tablet / AOSP";
    if (g_strcmp0(category_id, "Honor") == 0) return "MagicOS / Pad";
    if (g_strcmp0(category_id, "Huawei") == 0) return "EMUI / MatePad";
    if (g_strcmp0(category_id, "Jio") == 0) return "JioPhone / Jio STB";
    if (g_strcmp0(category_id, "Lenovo") == 0) return "Tablets / ZUI / Phones";
    if (g_strcmp0(category_id, "LG") == 0) return "LG Phones / G Pad";
    if (g_strcmp0(category_id, "Meizu") == 0) return "Flyme Devices";
    if (g_strcmp0(category_id, "Motorola") == 0) return "Moto Phones / Tab";
    if (g_strcmp0(category_id, "Nokia") == 0) return "HMD Phones / T-Series";
    if (g_strcmp0(category_id, "Nothing") == 0) return "Nothing OS / CMF";
    if (g_strcmp0(category_id, "OnePlus") == 0) return "OxygenOS / Pad";
    if (g_strcmp0(category_id, "Onyx") == 0) return "ONYX BOOX E-Ink";
    if (g_strcmp0(category_id, "Oppo") == 0) return "ColorOS / Pad";
    if (g_strcmp0(category_id, "RealMe") == 0) return "realme UI / Pad";
    if (g_strcmp0(category_id, "Samsung") == 0) return "Galaxy Phones / Tabs";
    if (g_strcmp0(category_id, "Sony") == 0) return "Xperia Phones / Tablets";
    if (g_strcmp0(category_id, "TCL") == 0) return "Alcatel / TCL TAB";
    if (g_strcmp0(category_id, "Transsion") == 0) return "Tecno / Infinix / itel";
    if (g_strcmp0(category_id, "Unihertz") == 0) return "Unihertz Devices";
    if (g_strcmp0(category_id, "Vivo") == 0) return "Funtouch / iQOO / Pad";
    if (g_strcmp0(category_id, "Wiko") == 0) return "Wiko Devices";
    if (g_strcmp0(category_id, "Xiaomi") == 0) return "Mi / Redmi / POCO / Pad";
    if (g_strcmp0(category_id, "ZTE") == 0) return "Nubia / RedMagic / Axon";
    if (g_strcmp0(category_id, "Carriers") == 0) return "Carrier Bloatware";
    if (g_strcmp0(category_id, "Chipsets") == 0) return "Qualcomm / MTK / Unisoc";
    if (g_strcmp0(category_id, "ThirdParty") == 0) return "Meta / MS / Preloads";
    return "Custom Category";
}

static gboolean fetch_via_tool_sync(const gchar *const *argv, gchar **out_data, gsize *out_len, GError **error) {
    GSubprocess *proc = g_subprocess_newv(
        argv,
        G_SUBPROCESS_FLAGS_STDOUT_PIPE | G_SUBPROCESS_FLAGS_STDERR_PIPE,
        error
    );
    if (!proc) return FALSE;

    gchar *stdout_buf = NULL;
    gchar *stderr_buf = NULL;
    gboolean comm_ok = g_subprocess_communicate_utf8(proc, NULL, NULL, &stdout_buf, &stderr_buf, error);
    gboolean exit_ok = comm_ok && g_subprocess_get_successful(proc);
    g_object_unref(proc);

    if (!exit_ok) {
        if (error && *error == NULL) {
            g_set_error(
                error, G_IO_ERROR, G_IO_ERROR_FAILED,
                "Download failed: %s",
                (stderr_buf && *g_strstrip(stderr_buf)) ? stderr_buf : "non-zero exit"
            );
        }
        g_free(stdout_buf);
        g_free(stderr_buf);
        return FALSE;
    }

    g_free(stderr_buf);
    *out_data = stdout_buf;
    *out_len = stdout_buf ? strlen(stdout_buf) : 0;
    return TRUE;
}

gboolean packages_fetch_latest_sync(GKeyFile **out_kf, guint *out_count, GError **error) {
    gchar *data = NULL;
    gsize len = 0;
    GError *err = NULL;

    const gchar *curl_argv[] = {"curl", "-fsSL", "--max-time", "8", PACKAGES_UPDATE_URL, NULL};
    if (!fetch_via_tool_sync(curl_argv, &data, &len, &err)) {
        g_clear_error(&err);
        const gchar *wget_argv[] = {"wget", "-qO-", "--timeout=8", PACKAGES_UPDATE_URL, NULL};
        if (!fetch_via_tool_sync(wget_argv, &data, &len, error)) {
            return FALSE;
        }
    }

    GKeyFile *kf = NULL;
    if (!packages_validate_ini_data(data, len, &kf, error)) {
        g_free(data);
        return FALSE;
    }

    if (!packages_save_user_cache(data, len, error)) {
        g_key_file_free(kf);
        g_free(data);
        return FALSE;
    }
    g_free(data);

    if (out_count) *out_count = packages_count_unique(kf);
    if (out_kf) *out_kf = kf;
    else g_key_file_free(kf);
    return TRUE;
}

typedef struct {
    GKeyFile *kf;
    guint count;
} FetchResult;

static void fetch_result_free(FetchResult *fr) {
    if (!fr) return;
    if (fr->kf) g_key_file_free(fr->kf);
    g_free(fr);
}

static void fetch_thread_func(GTask *task, gpointer source_obj, gpointer task_data, GCancellable *cancellable) {
    (void)source_obj;
    (void)task_data;
    (void)cancellable;
    GError *error = NULL;
    GKeyFile *kf = NULL;
    guint count = 0;

    if (!packages_fetch_latest_sync(&kf, &count, &error)) {
        g_task_return_error(task, error);
        return;
    }

    FetchResult *fr = g_new0(FetchResult, 1);
    fr->kf = kf;
    fr->count = count;
    g_task_return_pointer(task, fr, (GDestroyNotify)fetch_result_free);
}

void packages_fetch_latest_async(GAsyncReadyCallback callback, gpointer user_data) {
    GTask *task = g_task_new(NULL, NULL, callback, user_data);
    g_task_run_in_thread(task, fetch_thread_func);
    g_object_unref(task);
}

GKeyFile *packages_fetch_latest_finish(GAsyncResult *res, guint *out_count, GError **error) {
    FetchResult *fr = g_task_propagate_pointer(G_TASK(res), error);
    if (!fr) return NULL;
    GKeyFile *kf = fr->kf;
    fr->kf = NULL;
    if (out_count) *out_count = fr->count;
    fetch_result_free(fr);
    return kf;
}
