/*
 * Android Debloater - Per-Device Undo History Persistence
 *
 * Contributor guide:
 * - Each device gets its own INI file keyed by URI-escaped serial number so
 *   IP:port wireless devices (e.g. "192.168.1.10:5555") map to safe filenames.
 * - Both CLI and GUI call undo_add_entry / undo_remove_entry so restoring an
 *   app removed via terminal works seamlessly in the GUI (and vice versa).
 */

#include "undo.h"

void undo_entry_free(UndoEntry *entry) {
    if (!entry) return;
    g_free(entry->package_name);
    g_free(entry->display_name);
    g_free(entry->action_taken);
    g_free(entry);
}

gchar *undo_get_file_path(const gchar *device_id) {
    if (!device_id || *device_id == '\0') return NULL;
    gchar *safe_id = g_uri_escape_string(device_id, NULL, TRUE);
    gchar *dir_path = g_build_filename(g_get_user_data_dir(), "android-debloater", NULL);
    g_mkdir_with_parents(dir_path, 0700);
    gchar *filename = g_strdup_printf("undo_%s.ini", safe_id);
    gchar *full_path = g_build_filename(dir_path, filename, NULL);
    g_free(safe_id);
    g_free(dir_path);
    g_free(filename);
    return full_path;
}

GPtrArray *undo_load_for_device(const gchar *device_id) {
    GPtrArray *entries = g_ptr_array_new_with_free_func((GDestroyNotify)undo_entry_free);
    if (!device_id || *device_id == '\0') return entries;

    gchar *path = undo_get_file_path(device_id);
    if (!path || !g_file_test(path, G_FILE_TEST_EXISTS)) {
        g_free(path);
        return entries;
    }

    GKeyFile *kf = g_key_file_new();
    if (g_key_file_load_from_file(kf, path, G_KEY_FILE_NONE, NULL)) {
        gsize len = 0;
        gchar **groups = g_key_file_get_groups(kf, &len);
        for (gsize i = 0; i < len; i++) {
            gchar *pkg = g_key_file_get_string(kf, groups[i], "package_name", NULL);
            gchar *disp = g_key_file_get_string(kf, groups[i], "display_name", NULL);
            gchar *act = g_key_file_get_string(kf, groups[i], "action_taken", NULL);
            if (pkg && *pkg != '\0') {
                UndoEntry *entry = g_new0(UndoEntry, 1);
                entry->package_name = pkg;
                entry->display_name = disp ? disp : g_strdup(pkg);
                entry->action_taken = act ? act : g_strdup("uninstalled");
                g_ptr_array_add(entries, entry);
            } else {
                g_free(pkg);
                g_free(disp);
                g_free(act);
            }
        }
        g_strfreev(groups);
    }

    g_key_file_free(kf);
    g_free(path);
    return entries;
}

gboolean undo_save_for_device(const gchar *device_id, GPtrArray *entries, GError **error) {
    if (!device_id || *device_id == '\0') return FALSE;
    gchar *path = undo_get_file_path(device_id);
    if (!path) return FALSE;

    GKeyFile *kf = g_key_file_new();
    if (entries) {
        for (guint i = 0; i < entries->len; i++) {
            UndoEntry *entry = (UndoEntry *)g_ptr_array_index(entries, i);
            gchar *group = g_strdup_printf("item_%u", i);
            g_key_file_set_string(kf, group, "display_name", entry->display_name ? entry->display_name : "");
            g_key_file_set_string(kf, group, "package_name", entry->package_name ? entry->package_name : "");
            g_key_file_set_string(kf, group, "action_taken", entry->action_taken ? entry->action_taken : "uninstalled");
            g_free(group);
        }
    }

    gboolean ok = g_key_file_save_to_file(kf, path, error);
    g_key_file_free(kf);
    g_free(path);
    return ok;
}

gboolean undo_add_entry(
    const gchar *device_id,
    const gchar *package_name,
    const gchar *display_name,
    const gchar *action_taken
) {
    if (!device_id || !package_name) return FALSE;
    GPtrArray *entries = undo_load_for_device(device_id);

    for (guint i = 0; i < entries->len; i++) {
        UndoEntry *e = (UndoEntry *)g_ptr_array_index(entries, i);
        if (g_strcmp0(e->package_name, package_name) == 0) {
            g_free(e->action_taken);
            e->action_taken = g_strdup(action_taken ? action_taken : "uninstalled");
            gboolean ok = undo_save_for_device(device_id, entries, NULL);
            g_ptr_array_free(entries, TRUE);
            return ok;
        }
    }

    UndoEntry *e = g_new0(UndoEntry, 1);
    e->package_name = g_strdup(package_name);
    e->display_name = g_strdup(display_name ? display_name : package_name);
    e->action_taken = g_strdup(action_taken ? action_taken : "uninstalled");
    g_ptr_array_add(entries, e);

    gboolean ok = undo_save_for_device(device_id, entries, NULL);
    g_ptr_array_free(entries, TRUE);
    return ok;
}

gboolean undo_remove_entry(const gchar *device_id, const gchar *package_name) {
    if (!device_id || !package_name) return FALSE;
    GPtrArray *entries = undo_load_for_device(device_id);
    gboolean changed = FALSE;

    for (guint i = 0; i < entries->len; i++) {
        UndoEntry *e = (UndoEntry *)g_ptr_array_index(entries, i);
        if (g_strcmp0(e->package_name, package_name) == 0) {
            g_ptr_array_remove_index(entries, i);
            changed = TRUE;
            break;
        }
    }

    gboolean ok = TRUE;
    if (changed) {
        ok = undo_save_for_device(device_id, entries, NULL);
    }
    g_ptr_array_free(entries, TRUE);
    return ok;
}
