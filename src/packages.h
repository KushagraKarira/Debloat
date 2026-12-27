/*
 * Android Debloater - Package Database Loader & Updater
 *
 * Handles:
 *  - Locating packages.ini (env override, local dir, user cache, AppDir, system dirs, GResource)
 *  - Resolving `[Shared]` canonical definitions referenced via `pkg = @shared`
 *  - Parsing the 4-field format: `Display Name|risk|description|flags`
 *  - Tag/flag checks (including `disable-only`)
 *  - Non-blocking background auto-fetch from GitHub via `curl` (fallback `wget`)
 */

#ifndef DEBLOAT_PACKAGES_H
#define DEBLOAT_PACKAGES_H

#include <gio/gio.h>
#include "types.h"

/* Free helpers */
void package_entry_free(PackageEntry *entry);

/* Path & loading helpers */
gchar *packages_user_cache_path(void);
gchar *packages_resolve_ini_path(const gchar *explicit_override);
GKeyFile *packages_load_default(const gchar *explicit_override, gchar **out_source);

/* Validation & persistence */
gboolean packages_validate_ini_data(const gchar *data, gsize len, GKeyFile **out_kf, GError **error);
gboolean packages_save_user_cache(const gchar *data, gsize len, GError **error);

/* Query helpers */
gboolean packages_has_flag(const gchar *flags, const gchar *target_flag);
PackageEntry *packages_parse_entry(GKeyFile *kf, const gchar *category, const gchar *pkg_name);
GPtrArray *packages_get_categories(GKeyFile *kf);
GPtrArray *packages_get_for_category(GKeyFile *kf, const gchar *category_id);
guint packages_count_unique(GKeyFile *kf);
const gchar *packages_category_subtitle(const gchar *category_id);

/* Remote auto-fetch updater (zero extra C deps; uses curl or wget) */
gboolean packages_fetch_latest_sync(GKeyFile **out_kf, guint *out_count, GError **error);
void packages_fetch_latest_async(GAsyncReadyCallback callback, gpointer user_data);
GKeyFile *packages_fetch_latest_finish(GAsyncResult *res, guint *out_count, GError **error);

#endif /* DEBLOAT_PACKAGES_H */
