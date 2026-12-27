/*
 * Android Debloater - Per-Device Undo History Persistence
 *
 * Stores removed/disabled packages under:
 *   ~/.local/share/android-debloater/undo_<escaped-serial>.ini
 * Shared between both the GTK4 GUI and headless CLI mode.
 */

#ifndef DEBLOAT_UNDO_H
#define DEBLOAT_UNDO_H

#include "types.h"

void undo_entry_free(UndoEntry *entry);
gchar *undo_get_file_path(const gchar *device_id);

GPtrArray *undo_load_for_device(const gchar *device_id);
gboolean undo_save_for_device(const gchar *device_id, GPtrArray *entries, GError **error);

gboolean undo_add_entry(
    const gchar *device_id,
    const gchar *package_name,
    const gchar *display_name,
    const gchar *action_taken
);
gboolean undo_remove_entry(const gchar *device_id, const gchar *package_name);

#endif /* DEBLOAT_UNDO_H */
