/*
 * Android Debloater - Headless Terminal (CLI) Mode
 *
 * Contributor guide:
 * - Add new flags to `entries[]` inside cli_try_run().
 * - Keep CLI code strictly free of GTK/Libadwaita symbols so it runs cleanly
 *   on servers, SSH sessions, and containers without a graphical display.
 * - Return exit code 0 on success, 1 on runtime/ADB error, 2 on invalid input.
 */

#include "cli.h"
#include "adb.h"
#include "packages.h"
#include "undo.h"
#include <stdio.h>
#include <string.h>
#include <sys/wait.h>

static void print_json_escaped(const gchar *str) {
    putchar('"');
    if (str) {
        for (const gchar *p = str; *p != '\0'; p++) {
            switch (*p) {
                case '"':  fputs("\\\"", stdout); break;
                case '\\': fputs("\\\\", stdout); break;
                case '\b': fputs("\\b", stdout);  break;
                case '\f': fputs("\\f", stdout);  break;
                case '\n': fputs("\\n", stdout);  break;
                case '\r': fputs("\\r", stdout);  break;
                case '\t': fputs("\\t", stdout);  break;
                default:
                    if ((guchar)*p < 0x20) printf("\\u%04x", (guchar)*p);
                    else putchar(*p);
                    break;
            }
        }
    }
    putchar('"');
}

/* Resolve either an explicit --device serial or the sole connected authorized device. */
static gchar *resolve_target_device(const gchar *explicit_serial, GError **error) {
    if (explicit_serial && *explicit_serial) {
        return g_strdup(explicit_serial);
    }

    GPtrArray *devices = adb_list_devices_sync(error);
    if (!devices) return NULL;

    gchar *picked = NULL;
    guint auth_count = 0;
    for (guint i = 0; i < devices->len; i++) {
        AdbDeviceInfo *info = (AdbDeviceInfo *)g_ptr_array_index(devices, i);
        if (g_strcmp0(info->state, "device") == 0) {
            auth_count++;
            if (!picked) picked = g_strdup(info->serial);
        }
    }
    g_ptr_array_free(devices, TRUE);

    if (auth_count == 0) {
        g_set_error(error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND, "No authorized ADB devices found.");
        g_free(picked);
        return NULL;
    }
    if (auth_count > 1) {
        g_set_error(
            error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
            "Multiple authorized devices connected (%u). Specify one with --device <serial>.",
            auth_count
        );
        g_free(picked);
        return NULL;
    }
    return picked;
}

/* Look up a PackageEntry anywhere in packages.ini so CLI respects disable-only & display names. */
static PackageEntry *find_package_in_db(GKeyFile *kf, const gchar *pkg_name) {
    if (!kf || !pkg_name) return NULL;
    if (g_key_file_has_group(kf, "Shared") && g_key_file_has_key(kf, "Shared", pkg_name, NULL)) {
        return packages_parse_entry(kf, "Shared", pkg_name);
    }
    gsize n_groups = 0;
    gchar **groups = g_key_file_get_groups(kf, &n_groups);
    PackageEntry *found = NULL;
    for (gsize i = 0; i < n_groups; i++) {
        if (g_key_file_has_key(kf, groups[i], pkg_name, NULL)) {
            found = packages_parse_entry(kf, groups[i], pkg_name);
            break;
        }
    }
    g_strfreev(groups);
    return found;
}

static gboolean confirm_prompt(const gchar *msg) {
    printf("%s [y/N]: ", msg);
    fflush(stdout);
    char buf[32] = {0};
    if (!fgets(buf, sizeof(buf), stdin)) return FALSE;
    return (buf[0] == 'y' || buf[0] == 'Y');
}

static int cmd_devices(gboolean json) {
    GError *error = NULL;
    GPtrArray *devices = adb_list_devices_sync(&error);
    if (!devices) {
        fprintf(stderr, "Error: %s\n", error ? error->message : "failed to list devices");
        g_clear_error(&error);
        return 1;
    }

    if (json) {
        puts("[");
        for (guint i = 0; i < devices->len; i++) {
            AdbDeviceInfo *d = (AdbDeviceInfo *)g_ptr_array_index(devices, i);
            gchar *model = (g_strcmp0(d->state, "device") == 0) ? adb_get_prop_sync(d->serial, "ro.product.model") : NULL;
            gchar *ver = (g_strcmp0(d->state, "device") == 0) ? adb_get_prop_sync(d->serial, "ro.build.version.release") : NULL;
            fputs("  {\"serial\": ", stdout);
            print_json_escaped(d->serial);
            fputs(", \"state\": ", stdout);
            print_json_escaped(d->state);
            fputs(", \"model\": ", stdout);
            print_json_escaped(model ? model : "");
            fputs(", \"android\": ", stdout);
            print_json_escaped(ver ? ver : "");
            printf("}%s\n", (i + 1 < devices->len) ? "," : "");
            g_free(model);
            g_free(ver);
        }
        puts("]");
    } else if (devices->len == 0) {
        puts("No ADB devices connected.");
    } else {
        for (guint i = 0; i < devices->len; i++) {
            AdbDeviceInfo *d = (AdbDeviceInfo *)g_ptr_array_index(devices, i);
            if (g_strcmp0(d->state, "device") == 0) {
                gchar *model = adb_get_prop_sync(d->serial, "ro.product.model");
                gchar *ver = adb_get_prop_sync(d->serial, "ro.build.version.release");
                printf("%-24s  %-12s  %s%s%s\n",
                    d->serial, d->state,
                    model ? model : "Unknown model",
                    ver ? " · Android " : "",
                    ver ? ver : "");
                g_free(model);
                g_free(ver);
            } else {
                printf("%-24s  %s\n", d->serial, d->state);
            }
        }
    }

    g_ptr_array_free(devices, TRUE);
    return 0;
}

static int cmd_categories(GKeyFile *kf, gboolean json) {
    GPtrArray *cats = packages_get_categories(kf);
    if (json) {
        puts("[");
        for (guint i = 0; i < cats->len; i++) {
            const gchar *cat = (const gchar *)g_ptr_array_index(cats, i);
            GPtrArray *pkgs = packages_get_for_category(kf, cat);
            fputs("  {\"category\": ", stdout);
            print_json_escaped(cat);
            printf(", \"count\": %u}%s\n", pkgs->len, (i + 1 < cats->len) ? "," : "");
            g_ptr_array_free(pkgs, TRUE);
        }
        puts("]");
    } else {
        for (guint i = 0; i < cats->len; i++) {
            const gchar *cat = (const gchar *)g_ptr_array_index(cats, i);
            GPtrArray *pkgs = packages_get_for_category(kf, cat);
            printf("%-14s  %3u packages  (%s)\n", cat, pkgs->len, packages_category_subtitle(cat));
            g_ptr_array_free(pkgs, TRUE);
        }
        printf("\nTotal unique packages: %u\n", packages_count_unique(kf));
    }
    g_ptr_array_free(cats, TRUE);
    return 0;
}

static int cmd_list(
    GKeyFile *kf,
    const gchar *category,
    const gchar *tag,
    const gchar *risk_filter,
    gboolean installed_only,
    const gchar *explicit_serial,
    gboolean json
) {
    GHashTable *installed = NULL;
    gchar *serial = NULL;
    if (installed_only) {
        GError *error = NULL;
        serial = resolve_target_device(explicit_serial, &error);
        if (!serial) {
            fprintf(stderr, "Error: %s\n", error ? error->message : "no device");
            g_clear_error(&error);
            return 2;
        }
        installed = adb_list_installed_packages_sync(serial, &error);
        if (!installed) {
            fprintf(stderr, "Error: %s\n", error ? error->message : "failed to query packages");
            g_clear_error(&error);
            g_free(serial);
            return 1;
        }
    }

    const gchar *target_cat = (category && *category && g_ascii_strcasecmp(category, "all") != 0)
                              ? category : ALL_BLOAT_CATEGORY_ID;
    GPtrArray *pkgs = packages_get_for_category(kf, target_cat);

    GPtrArray *filtered = g_ptr_array_new();
    for (guint i = 0; i < pkgs->len; i++) {
        PackageEntry *e = (PackageEntry *)g_ptr_array_index(pkgs, i);
        if (installed && !g_hash_table_contains(installed, e->package_name)) continue;
        if (tag && *tag && !packages_has_flag(e->flags, tag)) continue;
        if (risk_filter && *risk_filter) {
            gboolean want_caution = (g_ascii_strcasecmp(risk_filter, "caution") == 0);
            if (want_caution && e->risk != RISK_CAUTION) continue;
            if (!want_caution && e->risk != RISK_SAFE) continue;
        }
        g_ptr_array_add(filtered, e);
    }

    if (json) {
        puts("[");
        for (guint i = 0; i < filtered->len; i++) {
            PackageEntry *e = (PackageEntry *)g_ptr_array_index(filtered, i);
            fputs("  {\"package\": ", stdout);
            print_json_escaped(e->package_name);
            fputs(", \"name\": ", stdout);
            print_json_escaped(e->display_name);
            fputs(", \"category\": ", stdout);
            print_json_escaped(e->category);
            fputs(", \"risk\": ", stdout);
            print_json_escaped(e->risk == RISK_CAUTION ? "caution" : "safe");
            fputs(", \"disable_only\": ", stdout);
            fputs(e->disable_only ? "true" : "false", stdout);
            fputs(", \"description\": ", stdout);
            print_json_escaped(e->description ? e->description : "");
            fputs(", \"flags\": ", stdout);
            print_json_escaped(e->flags ? e->flags : "");
            printf("}%s\n", (i + 1 < filtered->len) ? "," : "");
        }
        puts("]");
    } else {
        for (guint i = 0; i < filtered->len; i++) {
            PackageEntry *e = (PackageEntry *)g_ptr_array_index(filtered, i);
            printf("%-46s  %-7s  %-10s  [%s]%s%s\n",
                e->package_name,
                e->risk == RISK_CAUTION ? "caution" : "safe",
                e->category ? e->category : "",
                e->flags ? e->flags : "",
                e->disable_only ? " (disable-only)" : "",
                "");
        }
        if (filtered->len == 0) {
            puts("No matching packages found.");
        }
    }

    g_ptr_array_free(filtered, TRUE);
    g_ptr_array_free(pkgs, TRUE);
    if (installed) g_hash_table_destroy(installed);
    g_free(serial);
    return 0;
}

static int cmd_modify_packages(
    GKeyFile *kf,
    const gchar *explicit_serial,
    gchar **pkgs,
    gboolean force_disable,
    gboolean restore_mode,
    gboolean dry_run,
    gboolean assume_yes
) {
    GError *error = NULL;
    gchar *serial = NULL;
    if (!dry_run) {
        serial = resolve_target_device(explicit_serial, &error);
        if (!serial) {
            fprintf(stderr, "Error: %s\n", error ? error->message : "no device");
            g_clear_error(&error);
            return 2;
        }
    } else {
        serial = g_strdup(explicit_serial ? explicit_serial : "<serial>");
    }

    /* Expand comma-separated package names (supports both --remove a,b and --remove a --remove b) */
    GPtrArray *list = g_ptr_array_new_with_free_func(g_free);
    for (int i = 0; pkgs && pkgs[i] != NULL; i++) {
        gchar **split = g_strsplit(pkgs[i], ",", -1);
        for (int j = 0; split[j] != NULL; j++) {
            gchar *t = g_strstrip(split[j]);
            if (*t != '\0') g_ptr_array_add(list, g_strdup(t));
        }
        g_strfreev(split);
    }

    if (list->len == 0) {
        fprintf(stderr, "Error: no package names provided.\n");
        g_ptr_array_free(list, TRUE);
        g_free(serial);
        return 2;
    }

    if (!dry_run && !assume_yes) {
        gchar *prompt = g_strdup_printf(
            "%s %u package(s) on %s?",
            restore_mode ? "Restore" : (force_disable ? "Disable" : "Remove/disable"),
            list->len,
            serial
        );
        gboolean ok = confirm_prompt(prompt);
        g_free(prompt);
        if (!ok) {
            puts("Aborted.");
            g_ptr_array_free(list, TRUE);
            g_free(serial);
            return 0;
        }
    }

    int failures = 0;
    for (guint i = 0; i < list->len; i++) {
        const gchar *pkg = (const gchar *)g_ptr_array_index(list, i);
        PackageEntry *meta = find_package_in_db(kf, pkg);
        const gchar *disp = meta ? meta->display_name : pkg;
        gboolean use_disable = force_disable || (meta && meta->disable_only);

        if (restore_mode) {
            /* Check undo history to prefer enable vs install-existing */
            GPtrArray *history = dry_run ? NULL : undo_load_for_device(serial);
            gboolean was_disabled = FALSE;
            if (history) {
                for (guint h = 0; h < history->len; h++) {
                    UndoEntry *u = (UndoEntry *)g_ptr_array_index(history, h);
                    if (g_strcmp0(u->package_name, pkg) == 0 && g_strcmp0(u->action_taken, "disabled") == 0) {
                        was_disabled = TRUE;
                        break;
                    }
                }
                g_ptr_array_free(history, TRUE);
            }

            if (dry_run) {
                printf("[dry-run] adb -s %s shell cmd package install-existing --user 0 %s\n", serial, pkg);
                package_entry_free(meta);
                continue;
            }

            const gchar *enable_argv[] = {"adb", "-s", serial, "shell", "pm", "enable", "--user", "0", pkg, NULL};
            const gchar *install_argv[] = {"adb", "-s", serial, "shell", "cmd", "package", "install-existing", "--user", "0", pkg, NULL};
            AdbResult *res = adb_run_sync(was_disabled ? enable_argv : install_argv, &error);
            gboolean ok = res && adb_output_is_restore_ok(res->exit_status, res->stdout_str, res->stderr_str);
            if (!ok) {
                adb_result_free(res);
                g_clear_error(&error);
                res = adb_run_sync(was_disabled ? install_argv : enable_argv, &error);
                ok = res && adb_output_is_restore_ok(res->exit_status, res->stdout_str, res->stderr_str);
            }
            if (ok) {
                printf("Restored: %s (%s)\n", disp, pkg);
                undo_remove_entry(serial, pkg);
            } else {
                fprintf(stderr, "Failed to restore %s: %s\n", pkg,
                    error ? error->message : ((res && res->stderr_str && *res->stderr_str) ? g_strstrip(res->stderr_str) : "unknown error"));
                failures++;
            }
            adb_result_free(res);
            g_clear_error(&error);
        } else if (use_disable) {
            if (dry_run) {
                printf("[dry-run] adb -s %s shell pm disable-user --user 0 %s%s\n",
                    serial, pkg, (meta && meta->disable_only && !force_disable) ? "  # disable-only flag" : "");
                package_entry_free(meta);
                continue;
            }
            const gchar *argv[] = {"adb", "-s", serial, "shell", "pm", "disable-user", "--user", "0", pkg, NULL};
            AdbResult *res = adb_run_sync(argv, &error);
            if (res && adb_output_is_disable_ok(res->stdout_str)) {
                printf("Disabled: %s (%s)\n", disp, pkg);
                undo_add_entry(serial, pkg, disp, "disabled");
            } else {
                fprintf(stderr, "Failed to disable %s: %s\n", pkg,
                    error ? error->message : ((res && res->stderr_str && *res->stderr_str) ? g_strstrip(res->stderr_str) : "unknown error"));
                failures++;
            }
            adb_result_free(res);
            g_clear_error(&error);
        } else {
            if (dry_run) {
                printf("[dry-run] adb -s %s shell pm uninstall --user 0 %s  (fallback: pm disable-user --user 0)\n", serial, pkg);
                package_entry_free(meta);
                continue;
            }
            const gchar *un_argv[] = {"adb", "-s", serial, "shell", "pm", "uninstall", "--user", "0", pkg, NULL};
            AdbResult *res = adb_run_sync(un_argv, &error);
            if (res && adb_output_is_uninstall_ok(res->stdout_str)) {
                printf("Uninstalled: %s (%s)\n", disp, pkg);
                undo_add_entry(serial, pkg, disp, "uninstalled");
                adb_result_free(res);
            } else {
                adb_result_free(res);
                g_clear_error(&error);
                const gchar *dis_argv[] = {"adb", "-s", serial, "shell", "pm", "disable-user", "--user", "0", pkg, NULL};
                res = adb_run_sync(dis_argv, &error);
                if (res && adb_output_is_disable_ok(res->stdout_str)) {
                    printf("Disabled (uninstall fallback): %s (%s)\n", disp, pkg);
                    undo_add_entry(serial, pkg, disp, "disabled");
                } else {
                    fprintf(stderr, "Failed to remove/disable %s: %s\n", pkg,
                        error ? error->message : ((res && res->stderr_str && *res->stderr_str) ? g_strstrip(res->stderr_str) : "unknown error"));
                    failures++;
                }
                adb_result_free(res);
                g_clear_error(&error);
            }
        }
        package_entry_free(meta);
    }

    g_ptr_array_free(list, TRUE);
    g_free(serial);
    return failures > 0 ? 1 : 0;
}

gboolean cli_try_run(int argc, char **argv, AppOptions *out_opts, int *out_exit_code) {
    gboolean show_version = FALSE;
    gboolean list_devices = FALSE;
    gboolean list_categories = FALSE;
    gboolean list_pkgs = FALSE;
    gboolean installed_only = FALSE;
    gboolean json_out = FALSE;
    gboolean disable_only_flag = FALSE;
    gboolean dry_run = FALSE;
    gboolean assume_yes = FALSE;
    gboolean update_db = FALSE;
    gboolean no_update = FALSE;

    gchar *category = NULL;
    gchar *tag = NULL;
    gchar *risk = NULL;
    gchar *device_serial = NULL;
    gchar *pair_arg = NULL;
    gchar *connect_arg = NULL;
    gchar *packages_path = NULL;
    gchar **remove_pkgs = NULL;
    gchar **disable_pkgs = NULL;
    gchar **restore_pkgs = NULL;

    GOptionEntry entries[] = {
        { "version",      'V', 0, G_OPTION_ARG_NONE,         &show_version,      "Print version and exit", NULL },
        { "devices",        0, 0, G_OPTION_ARG_NONE,         &list_devices,      "List connected ADB devices", NULL },
        { "categories",     0, 0, G_OPTION_ARG_NONE,         &list_categories,   "List package categories and counts", NULL },
        { "list",           0, 0, G_OPTION_ARG_NONE,         &list_pkgs,         "List known bloatware packages", NULL },
        { "category",     'c', 0, G_OPTION_ARG_STRING,       &category,          "Filter --list by category (default: all)", "NAME" },
        { "tag",          't', 0, G_OPTION_ARG_STRING,       &tag,               "Filter --list by tag (e.g. ads, telemetry)", "TAG" },
        { "risk",           0, 0, G_OPTION_ARG_STRING,       &risk,              "Filter --list by risk (safe or caution)", "LEVEL" },
        { "installed",    'i', 0, G_OPTION_ARG_NONE,         &installed_only,    "Only list packages installed on device", NULL },
        { "json",           0, 0, G_OPTION_ARG_NONE,         &json_out,          "Output machine-readable JSON", NULL },
        { "device",       's', 0, G_OPTION_ARG_STRING,       &device_serial,     "Target ADB device serial", "SERIAL" },
        { "remove",       'r', 0, G_OPTION_ARG_STRING_ARRAY, &remove_pkgs,       "Uninstall/disable package(s) for user 0", "PKG" },
        { "disable",      'd', 0, G_OPTION_ARG_STRING_ARRAY, &disable_pkgs,      "Disable package(s) only (never uninstall)", "PKG" },
        { "restore",        0, 0, G_OPTION_ARG_STRING_ARRAY, &restore_pkgs,      "Restore uninstalled/disabled package(s)", "PKG" },
        { "disable-only",   0, 0, G_OPTION_ARG_NONE,         &disable_only_flag, "Force pm disable-user with --remove", NULL },
        { "dry-run",        0, 0, G_OPTION_ARG_NONE,         &dry_run,           "Print adb commands without executing", NULL },
        { "yes",          'y', 0, G_OPTION_ARG_NONE,         &assume_yes,        "Skip confirmation prompt", NULL },
        { "pair",           0, 0, G_OPTION_ARG_STRING,       &pair_arg,          "Wireless ADB pair (IP:PORT:CODE)", "SPEC" },
        { "connect",        0, 0, G_OPTION_ARG_STRING,       &connect_arg,       "Wireless ADB connect (IP:PORT)", "ADDR" },
        { "update-db",      0, 0, G_OPTION_ARG_NONE,         &update_db,         "Fetch latest packages.ini from GitHub", NULL },
        { "no-update",      0, 0, G_OPTION_ARG_NONE,         &no_update,         "Disable auto-fetching packages.ini in GUI", NULL },
        { "packages",     'p', 0, G_OPTION_ARG_FILENAME,     &packages_path,     "Override path to packages.ini", "PATH" },
        { NULL, 0, 0, 0, NULL, NULL, NULL }
    };

    GOptionContext *ctx = g_option_context_new("- Linux Android Debloater (GUI when run without action flags)");
    g_option_context_add_main_entries(ctx, entries, NULL);
    GError *error = NULL;
    if (!g_option_context_parse(ctx, &argc, &argv, &error)) {
        fprintf(stderr, "Error: %s\n", error->message);
        g_error_free(error);
        g_option_context_free(ctx);
        *out_exit_code = 2;
        return TRUE;
    }
    g_option_context_free(ctx);

    /* Forward GUI-compatible options */
    if (out_opts) {
        out_opts->packages_override = g_strdup(packages_path);
        out_opts->no_update = no_update;
    }

    gboolean any_cli = show_version || list_devices || list_categories || list_pkgs ||
                       remove_pkgs || disable_pkgs || restore_pkgs ||
                       pair_arg || connect_arg || update_db;

    int rc = 0;
    if (!any_cli) {
        goto cleanup_and_launch_gui;
    }

    if (show_version) {
        printf("Android Debloater %s (%s)\n", APP_VERSION, APP_ID);
        goto done;
    }

    if (update_db) {
        guint count = 0;
        if (!packages_fetch_latest_sync(NULL, &count, &error)) {
            fprintf(stderr, "Error updating packages.ini: %s\n", error ? error->message : "unknown error");
            g_clear_error(&error);
            rc = 1;
            goto done;
        }
        printf("Updated packages.ini (%u unique packages) at %s\n", count, packages_user_cache_path());
    }

    if (pair_arg) {
        gchar **parts = g_strsplit(pair_arg, ":", 3);
        if (g_strv_length(parts) != 3) {
            fprintf(stderr, "Error: --pair expects IP:PORT:CODE (e.g. 192.168.1.10:37123:482910)\n");
            g_strfreev(parts);
            rc = 2;
            goto done;
        }
        gchar *addr = g_strdup_printf("%s:%s", parts[0], parts[1]);
        AdbResult *res = adb_pair_sync(addr, parts[2], &error);
        if (res && WIFEXITED(res->exit_status) && WEXITSTATUS(res->exit_status) == 0) {
            printf("%s\n", g_strstrip(res->stdout_str));
        } else {
            fprintf(stderr, "Pairing failed: %s\n",
                error ? error->message : ((res && res->stderr_str && *res->stderr_str) ? g_strstrip(res->stderr_str) : "unknown error"));
            rc = 1;
        }
        adb_result_free(res);
        g_clear_error(&error);
        g_free(addr);
        g_strfreev(parts);
        if (rc != 0) goto done;
    }

    if (connect_arg) {
        AdbResult *res = adb_connect_sync(connect_arg, &error);
        if (res && WIFEXITED(res->exit_status) && WEXITSTATUS(res->exit_status) == 0) {
            printf("%s\n", g_strstrip(res->stdout_str));
        } else {
            fprintf(stderr, "Connect failed: %s\n",
                error ? error->message : ((res && res->stderr_str && *res->stderr_str) ? g_strstrip(res->stderr_str) : "unknown error"));
            rc = 1;
        }
        adb_result_free(res);
        g_clear_error(&error);
        if (rc != 0) goto done;
    }

    if (list_devices) {
        rc = cmd_devices(json_out);
        if (rc != 0) goto done;
    }

    if (list_categories || list_pkgs || remove_pkgs || disable_pkgs || restore_pkgs) {
        GKeyFile *kf = packages_load_default(packages_path, NULL);
        if (!kf) {
            fprintf(stderr, "Error: could not load packages.ini.\n");
            rc = 1;
            goto done;
        }

        if (list_categories) rc = cmd_categories(kf, json_out);
        if (rc == 0 && list_pkgs) {
            rc = cmd_list(kf, category, tag, risk, installed_only, device_serial, json_out);
        }
        if (rc == 0 && remove_pkgs) {
            rc = cmd_modify_packages(kf, device_serial, remove_pkgs, disable_only_flag, FALSE, dry_run, assume_yes);
        }
        if (rc == 0 && disable_pkgs) {
            rc = cmd_modify_packages(kf, device_serial, disable_pkgs, TRUE, FALSE, dry_run, assume_yes);
        }
        if (rc == 0 && restore_pkgs) {
            rc = cmd_modify_packages(kf, device_serial, restore_pkgs, FALSE, TRUE, dry_run, assume_yes);
        }
        g_key_file_free(kf);
    }

done:
    *out_exit_code = rc;
    g_free(category);
    g_free(tag);
    g_free(risk);
    g_free(device_serial);
    g_free(pair_arg);
    g_free(connect_arg);
    g_free(packages_path);
    g_strfreev(remove_pkgs);
    g_strfreev(disable_pkgs);
    g_strfreev(restore_pkgs);
    return TRUE;

cleanup_and_launch_gui:
    g_free(category);
    g_free(tag);
    g_free(risk);
    g_free(device_serial);
    g_free(pair_arg);
    g_free(connect_arg);
    g_free(packages_path);
    g_strfreev(remove_pkgs);
    g_strfreev(disable_pkgs);
    g_strfreev(restore_pkgs);
    return FALSE;
}
