/*
 * Android Debloater - ADB Subprocess & Device Helpers
 *
 * Provides both synchronous (CLI) and asynchronous (GUI) wrappers around the
 * `adb` command using GSubprocess, plus pure parsing helpers that can be unit
 * tested without a connected Android device.
 */

#ifndef DEBLOAT_ADB_H
#define DEBLOAT_ADB_H

#include <gio/gio.h>
#include "types.h"

/* Result & device memory helpers */
void adb_result_free(AdbResult *res);
void adb_device_info_free(AdbDeviceInfo *info);

/* Async runner used by the GTK4/Libadwaita GUI */
void adb_run_async(const gchar *const *argv, GAsyncReadyCallback callback, gpointer user_data);
gboolean adb_parse_async_result(
    GObject *source_object,
    GAsyncResult *res,
    gint *out_exit_status,
    gchar **out_stdout,
    gchar **out_stderr,
    GError **error
);

/* Sync runner used by headless CLI mode */
AdbResult *adb_run_sync(const gchar *const *argv, GError **error);

/* Wireless ADB mDNS discovered service entry */
typedef struct {
    gchar *instance;      /* e.g. "studio-a1b2c3d4" or "adb-R5CT1234-XyZ" */
    gchar *service_type;  /* e.g. "_adb-tls-pairing._tcp" */
    gchar *address;       /* e.g. "192.168.1.10:37123" */
} AdbMdnsService;

void adb_mdns_service_free(AdbMdnsService *svc);

/* Pure parsing & OEM matching helpers (unit-tested) */
GPtrArray *adb_parse_devices_output(const gchar *stdout_str);
GHashTable *adb_parse_installed_packages_output(const gchar *stdout_str);
GPtrArray *adb_parse_mdns_services_output(const gchar *stdout_str, const gchar *service_type);
gchar *adb_extract_host(const gchar *host_port);
const gchar *adb_match_manufacturer(const gchar *manufacturer, const gchar *brand);

/* Output interpretation helpers */
gboolean adb_output_is_uninstall_ok(const gchar *stdout_str);
gboolean adb_output_is_disable_ok(const gchar *stdout_str);
gboolean adb_output_is_restore_ok(gint exit_status, const gchar *stdout_str, const gchar *stderr_str);

/* Wireless ADB helpers (Android 11+ pairing, mDNS discovery, and connect) */
void adb_pair_async(const gchar *host_port, const gchar *code, GAsyncReadyCallback callback, gpointer user_data);
void adb_connect_async(const gchar *host_port, GAsyncReadyCallback callback, gpointer user_data);
void adb_mdns_check_async(GAsyncReadyCallback callback, gpointer user_data);
void adb_mdns_services_async(GAsyncReadyCallback callback, gpointer user_data);
AdbResult *adb_pair_sync(const gchar *host_port, const gchar *code, GError **error);
AdbResult *adb_connect_sync(const gchar *host_port, GError **error);

/* Sync high-level device operations for CLI mode */
gchar *adb_get_prop_sync(const gchar *device_id, const gchar *prop_name);
GPtrArray *adb_list_devices_sync(GError **error);
GHashTable *adb_list_installed_packages_sync(const gchar *device_id, GError **error);

#endif /* DEBLOAT_ADB_H */
