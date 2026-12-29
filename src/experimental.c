/*
 * Android Debloater - Experimental ADB Tweaks Tab
 *
 * Contributor guide:
 * - Every action runs asynchronously via adb_run_async() with explicit argv
 *   arrays so the UI never freezes and no shell injection is possible from
 *   user inputs like custom DPI, hostnames, or package names.
 * - Use `updating_ui` whenever applying device-queried values back to
 *   AdwSwitchRow/AdwComboRow widgets so `notify::active` handlers do not
 *   echo writes back to the phone.
 * - Guard async read callbacks with `device_generation` so switching devices
 *   mid-query never displays stale state from the previous phone.
 * - Destructive/reboot/display-scaling actions always confirm first via
 *   AdwAlertDialog.
 */

#include "experimental.h"
#include "adb.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>

struct _ExperimentalView {
    GtkWindow *parent_window;
    ExperimentalToastFn toast_cb;
    gpointer toast_user_data;

    GtkWidget *root_scrolled;
    GtkWidget *content_box;
    GtkWidget *status_banner;
    GtkTextBuffer *output_buffer;

    gchar *device_id;
    guint device_generation;
    gboolean updating_ui;

    /* Display & animations */
    GtkWidget *anim_combo;
    GtkWidget *dark_combo;
    GtkWidget *show_touches_row;
    GtkWidget *pointer_loc_row;
    GtkWidget *dpi_entry;
    GtkWidget *refresh_entry;
    GtkWidget *icon_blacklist_entry;

    /* Privacy & network */
    GtkWidget *dns_combo;
    GtkWidget *dns_custom_entry;
    GtkWidget *wifi_scan_row;
    GtkWidget *ble_scan_row;
    GtkWidget *mobile_always_row;
    GtkWidget *captive_portal_row;
    GtkWidget *adb_verify_row;

    /* Power-user unlocks */
    GtkWidget *stay_awake_row;
    GtkWidget *grant_pkg_entry;

    /* Samsung / One UI */
    GtkWidget *sam_low_heat_row;
    GtkWidget *sam_call_extra_vol_row;
    GtkWidget *sam_call_noise_red_row;
    GtkWidget *sam_call_answer_vib_row;
    GtkWidget *sam_call_end_vib_row;
    GtkWidget *sam_swipe_call_row;

    /* Widgets disabled when no device is connected */
    GPtrArray *device_groups;
};

static void emit_toast(ExperimentalView *view, const gchar *message) {
    if (view && view->toast_cb && message) {
        view->toast_cb(view->toast_user_data, message);
    }
}

static void log_output(ExperimentalView *view, const gchar *title, const gchar *text) {
    if (!view || !view->output_buffer) return;
    GtkTextIter iter;
    gtk_text_buffer_set_text(view->output_buffer, "", -1);
    gtk_text_buffer_get_end_iter(view->output_buffer, &iter);
    if (title && *title) {
        gtk_text_buffer_insert(view->output_buffer, &iter, title, -1);
        gtk_text_buffer_insert(view->output_buffer, &iter, "\n", -1);
    }
    if (text && *text) {
        gtk_text_buffer_insert(view->output_buffer, &iter, text, -1);
        if (text[strlen(text) - 1] != '\n') {
            gtk_text_buffer_insert(view->output_buffer, &iter, "\n", -1);
        }
    }
}

static void set_groups_sensitive(ExperimentalView *view, gboolean sensitive) {
    if (!view || !view->device_groups) return;
    for (guint i = 0; i < view->device_groups->len; i++) {
        gtk_widget_set_sensitive(GTK_WIDGET(g_ptr_array_index(view->device_groups, i)), sensitive);
    }
}

static gboolean ensure_device(ExperimentalView *view) {
    if (!view || !view->device_id || *view->device_id == '\0') {
        emit_toast(view, "Select a connected device on the Debloat tab first.");
        return FALSE;
    }
    return TRUE;
}

/* --- GENERIC ASYNC COMMAND RUNNER --- */

typedef struct {
    ExperimentalView *view;
    gchar *label;
    guint generation;
} CmdCtx;

static void on_cmd_done(GObject *source, GAsyncResult *res, gpointer user_data) {
    CmdCtx *ctx = (CmdCtx *)user_data;
    ExperimentalView *view = ctx->view;
    gchar *stdout_str = NULL;
    gchar *stderr_str = NULL;
    gint exit_status = 0;
    GError *error = NULL;

    gboolean ran = adb_parse_async_result(source, res, &exit_status, &stdout_str, &stderr_str, &error);
    if (ctx->generation == view->device_generation) {
        GString *buf = g_string_new("");
        if (!ran) {
            g_string_append_printf(buf, "Execution failed: %s\n", error ? error->message : "unknown error");
            emit_toast(view, error ? error->message : "Command failed");
        } else {
            if (stdout_str && *g_strstrip(stdout_str)) {
                g_string_append_printf(buf, "%s\n", stdout_str);
            }
            if (stderr_str && *g_strstrip(stderr_str)) {
                g_string_append_printf(buf, "STDERR: %s\n", stderr_str);
            }
            if (WIFEXITED(exit_status)) {
                gint code = WEXITSTATUS(exit_status);
                g_string_append_printf(buf, "Exit code: %d\n", code);
                gchar *msg = g_strdup_printf("%s: %s", ctx->label, code == 0 ? "done" : "failed");
                emit_toast(view, msg);
                g_free(msg);
            }
        }
        log_output(view, ctx->label, buf->str);
        g_string_free(buf, TRUE);
    }

    if (error) g_error_free(error);
    g_free(stdout_str);
    g_free(stderr_str);
    g_free(ctx->label);
    g_free(ctx);
}

static void run_device_cmd(ExperimentalView *view, const gchar *label, const gchar *const *argv) {
    if (!ensure_device(view)) return;
    log_output(view, label, "Running...");
    CmdCtx *ctx = g_new0(CmdCtx, 1);
    ctx->view = view;
    ctx->label = g_strdup(label);
    ctx->generation = view->device_generation;
    adb_run_async(argv, on_cmd_done, ctx);
}

static void run_shell_cmd(ExperimentalView *view, const gchar *label, const gchar *shell_cmd) {
    if (!ensure_device(view)) return;
    const gchar *argv[] = {"adb", "-s", view->device_id, "shell", shell_cmd, NULL};
    run_device_cmd(view, label, argv);
}

static void run_setting_put(
    ExperimentalView *view,
    const gchar *label,
    const gchar *ns,
    const gchar *key,
    const gchar *val
) {
    if (!ensure_device(view)) return;
    const gchar *argv[] = {"adb", "-s", view->device_id, "shell", "settings", "put", ns, key, val, NULL};
    run_device_cmd(view, label, argv);
}

static void run_setting_delete(
    ExperimentalView *view,
    const gchar *label,
    const gchar *ns,
    const gchar *key
) {
    if (!ensure_device(view)) return;
    const gchar *argv[] = {"adb", "-s", view->device_id, "shell", "settings", "delete", ns, key, NULL};
    run_device_cmd(view, label, argv);
}

/* --- CONFIRMATION DIALOG HELPER --- */

typedef struct {
    ExperimentalView *view;
    gchar *label;
    gchar *shell_cmd;
    gboolean use_reboot_arg;
    gchar *reboot_target; /* NULL for normal, "recovery", "bootloader" */
} ConfirmCmdCtx;

static void confirm_cmd_ctx_free(ConfirmCmdCtx *ctx) {
    if (!ctx) return;
    g_free(ctx->label);
    g_free(ctx->shell_cmd);
    g_free(ctx->reboot_target);
    g_free(ctx);
}

static void on_confirm_cmd_response(GObject *source, GAsyncResult *res, gpointer user_data) {
    ConfirmCmdCtx *ctx = (ConfirmCmdCtx *)user_data;
    if (g_strcmp0(adw_alert_dialog_choose_finish(ADW_ALERT_DIALOG(source), res), "confirm") == 0) {
        if (ctx->use_reboot_arg) {
            if (ctx->reboot_target && *ctx->reboot_target) {
                const gchar *argv[] = {"adb", "-s", ctx->view->device_id, "reboot", ctx->reboot_target, NULL};
                run_device_cmd(ctx->view, ctx->label, argv);
            } else {
                const gchar *argv[] = {"adb", "-s", ctx->view->device_id, "reboot", NULL};
                run_device_cmd(ctx->view, ctx->label, argv);
            }
        } else if (ctx->shell_cmd) {
            run_shell_cmd(ctx->view, ctx->label, ctx->shell_cmd);
        }
    }
    confirm_cmd_ctx_free(ctx);
}

static void ask_confirm_shell(
    ExperimentalView *view,
    const gchar *title,
    const gchar *body,
    const gchar *confirm_label,
    const gchar *action_label,
    const gchar *shell_cmd,
    gboolean destructive
) {
    if (!ensure_device(view)) return;
    ConfirmCmdCtx *ctx = g_new0(ConfirmCmdCtx, 1);
    ctx->view = view;
    ctx->label = g_strdup(action_label);
    ctx->shell_cmd = g_strdup(shell_cmd);

    AdwDialog *dialog = adw_alert_dialog_new(title, body);
    adw_alert_dialog_add_response(ADW_ALERT_DIALOG(dialog), "cancel", "Cancel");
    adw_alert_dialog_add_response(ADW_ALERT_DIALOG(dialog), "confirm", confirm_label);
    if (destructive) {
        adw_alert_dialog_set_response_appearance(ADW_ALERT_DIALOG(dialog), "confirm", ADW_RESPONSE_DESTRUCTIVE);
    } else {
        adw_alert_dialog_set_response_appearance(ADW_ALERT_DIALOG(dialog), "confirm", ADW_RESPONSE_SUGGESTED);
    }
    adw_alert_dialog_set_default_response(ADW_ALERT_DIALOG(dialog), "cancel");
    adw_alert_dialog_choose(ADW_ALERT_DIALOG(dialog), GTK_WIDGET(view->parent_window), NULL, on_confirm_cmd_response, ctx);
}

static void ask_confirm_reboot(
    ExperimentalView *view,
    const gchar *title,
    const gchar *body,
    const gchar *target
) {
    if (!ensure_device(view)) return;
    ConfirmCmdCtx *ctx = g_new0(ConfirmCmdCtx, 1);
    ctx->view = view;
    ctx->label = g_strdup(title);
    ctx->use_reboot_arg = TRUE;
    ctx->reboot_target = target ? g_strdup(target) : NULL;

    AdwDialog *dialog = adw_alert_dialog_new(title, body);
    adw_alert_dialog_add_response(ADW_ALERT_DIALOG(dialog), "cancel", "Cancel");
    adw_alert_dialog_add_response(ADW_ALERT_DIALOG(dialog), "confirm", "Reboot");
    adw_alert_dialog_set_response_appearance(ADW_ALERT_DIALOG(dialog), "confirm", ADW_RESPONSE_DESTRUCTIVE);
    adw_alert_dialog_set_default_response(ADW_ALERT_DIALOG(dialog), "cancel");
    adw_alert_dialog_choose(ADW_ALERT_DIALOG(dialog), GTK_WIDGET(view->parent_window), NULL, on_confirm_cmd_response, ctx);
}

/* --- INPUT VALIDATION HELPERS --- */

static gboolean is_valid_digits_range(const gchar *s, int min_v, int max_v) {
    if (!s || *s == '\0') return FALSE;
    for (const gchar *p = s; *p; p++) {
        if (!isdigit((unsigned char)*p)) return FALSE;
    }
    long v = strtol(s, NULL, 10);
    return (v >= min_v && v <= max_v);
}

static gboolean is_valid_token_chars(const gchar *s, const gchar *extra) {
    if (!s || *s == '\0') return FALSE;
    for (const gchar *p = s; *p; p++) {
        if (!isalnum((unsigned char)*p) && !strchr(extra, *p)) return FALSE;
    }
    return TRUE;
}

/* --- SWITCH ROW BINDING --- */

typedef struct {
    ExperimentalView *view;
    const gchar *ns;
    const gchar *key;
    const gchar *label;
    const gchar *on_val;
    const gchar *off_val;
} SwitchSettingDef;

static void on_setting_switch_toggled(GObject *obj, GParamSpec *pspec, gpointer user_data) {
    (void)pspec;
    SwitchSettingDef *def = (SwitchSettingDef *)user_data;
    if (def->view->updating_ui) return;
    gboolean active = adw_switch_row_get_active(ADW_SWITCH_ROW(obj));
    run_setting_put(def->view, def->label, def->ns, def->key, active ? def->on_val : def->off_val);
}

static GtkWidget *add_setting_switch_row(
    ExperimentalView *view,
    AdwPreferencesGroup *group,
    const gchar *title,
    const gchar *subtitle,
    const gchar *ns,
    const gchar *key,
    const gchar *on_val,
    const gchar *off_val
) {
    GtkWidget *row = adw_switch_row_new();
    adw_preferences_row_set_use_markup(ADW_PREFERENCES_ROW(row), FALSE);
    adw_preferences_row_set_title(ADW_PREFERENCES_ROW(row), title);
    adw_action_row_set_subtitle(ADW_ACTION_ROW(row), subtitle);

    SwitchSettingDef *def = g_new0(SwitchSettingDef, 1);
    def->view = view;
    def->ns = ns;
    def->key = key;
    def->label = title;
    def->on_val = on_val ? on_val : "1";
    def->off_val = off_val ? off_val : "0";
    g_signal_connect_data(row, "notify::active", G_CALLBACK(on_setting_switch_toggled), def, (GClosureNotify)g_free, 0);

    adw_preferences_group_add(group, row);
    return row;
}

/* --- ACTION HANDLERS --- */

static void on_apply_anim_clicked(GtkButton *btn, ExperimentalView *view) {
    (void)btn;
    static const gchar *scales[] = {"0.0", "0.5", "1.0", "1.5", "2.0"};
    guint sel = adw_combo_row_get_selected(ADW_COMBO_ROW(view->anim_combo));
    if (sel >= G_N_ELEMENTS(scales)) return;
    gchar *cmd = g_strdup_printf(
        "settings put global window_animation_scale %s && "
        "settings put global transition_animation_scale %s && "
        "settings put global animator_duration_scale %s",
        scales[sel], scales[sel], scales[sel]
    );
    run_shell_cmd(view, "Animation scale", cmd);
    g_free(cmd);
}

static void on_apply_dark_clicked(GtkButton *btn, ExperimentalView *view) {
    (void)btn;
    static const gchar *modes[] = {"auto", "no", "yes"};
    guint sel = adw_combo_row_get_selected(ADW_COMBO_ROW(view->dark_combo));
    if (sel >= G_N_ELEMENTS(modes)) return;
    if (!ensure_device(view)) return;
    const gchar *argv[] = {"adb", "-s", view->device_id, "shell", "cmd", "uimode", "night", modes[sel], NULL};
    run_device_cmd(view, "Dark mode", argv);
}

static void on_apply_dpi_clicked(GtkButton *btn, ExperimentalView *view) {
    (void)btn;
    if (!ensure_device(view)) return;
    const gchar *raw = gtk_editable_get_text(GTK_EDITABLE(view->dpi_entry));
    if (!is_valid_digits_range(raw, 120, 800)) {
        emit_toast(view, "Enter a safe DPI value between 120 and 800.");
        return;
    }
    gchar *body = g_strdup_printf("Override display density to %s dpi?\n\nYou can revert anytime with Reset DPI or 'adb shell wm density reset'.", raw);
    gchar *cmd = g_strdup_printf("wm density %s", raw);
    ask_confirm_shell(view, "Apply Custom DPI?", body, "Apply DPI", "Custom DPI", cmd, TRUE);
    g_free(body);
    g_free(cmd);
}

static void on_reset_dpi_clicked(GtkButton *btn, ExperimentalView *view) {
    (void)btn;
    run_shell_cmd(view, "Reset DPI", "wm density reset");
}

static void on_apply_refresh_clicked(GtkButton *btn, ExperimentalView *view) {
    (void)btn;
    if (!ensure_device(view)) return;
    const gchar *raw = gtk_editable_get_text(GTK_EDITABLE(view->refresh_entry));
    if (!is_valid_digits_range(raw, 30, 240)) {
        emit_toast(view, "Enter a refresh rate between 30 and 240 Hz.");
        return;
    }
    gchar *cmd = g_strdup_printf(
        "settings put system peak_refresh_rate %s && settings put system min_refresh_rate %s",
        raw, raw
    );
    run_shell_cmd(view, "Refresh rate override", cmd);
    g_free(cmd);
}

static void on_reset_refresh_clicked(GtkButton *btn, ExperimentalView *view) {
    (void)btn;
    run_shell_cmd(view, "Reset refresh rate", "settings delete system peak_refresh_rate; settings delete system min_refresh_rate");
}

static void on_apply_blacklist_clicked(GtkButton *btn, ExperimentalView *view) {
    (void)btn;
    if (!ensure_device(view)) return;
    const gchar *raw = gtk_editable_get_text(GTK_EDITABLE(view->icon_blacklist_entry));
    if (!raw || *raw == '\0') {
        run_setting_delete(view, "Clear icon blacklist", "secure", "icon_blacklist");
        return;
    }
    if (!is_valid_token_chars(raw, "_,")) {
        emit_toast(view, "Use comma-separated icon names (e.g. alarm_clock,nfc,rotate).");
        return;
    }
    run_setting_put(view, "Status bar icon blacklist", "secure", "icon_blacklist", raw);
}

static void on_reset_blacklist_clicked(GtkButton *btn, ExperimentalView *view) {
    (void)btn;
    run_setting_delete(view, "Reset status bar icons", "secure", "icon_blacklist");
}

static void on_freeform_on_clicked(GtkButton *btn, ExperimentalView *view) {
    (void)btn;
    run_shell_cmd(
        view, "Enable freeform & desktop mode",
        "settings put global enable_freeform_support 1 && "
        "settings put global force_desktop_mode_on_external_displays 1 && "
        "settings put global force_resizable_activities 1"
    );
}

static void on_freeform_off_clicked(GtkButton *btn, ExperimentalView *view) {
    (void)btn;
    run_shell_cmd(
        view, "Reset freeform & desktop mode",
        "settings put global enable_freeform_support 0 && "
        "settings put global force_desktop_mode_on_external_displays 0 && "
        "settings put global force_resizable_activities 0"
    );
}

static void on_demo_on_clicked(GtkButton *btn, ExperimentalView *view) {
    (void)btn;
    run_shell_cmd(
        view, "Enable Demo Mode",
        "settings put global sysui_demo_allowed 1 && "
        "am broadcast -a com.android.systemui.demo -e command enter && "
        "am broadcast -a com.android.systemui.demo -e command clock -e hhmm 1200 && "
        "am broadcast -a com.android.systemui.demo -e command battery -e level 100 -e plugged false && "
        "am broadcast -a com.android.systemui.demo -e command network -e wifi show -e level 4 && "
        "am broadcast -a com.android.systemui.demo -e command notifications -e visible false"
    );
}

static void on_demo_off_clicked(GtkButton *btn, ExperimentalView *view) {
    (void)btn;
    run_shell_cmd(view, "Exit Demo Mode", "am broadcast -a com.android.systemui.demo -e command exit");
}

static void on_apply_dns_clicked(GtkButton *btn, ExperimentalView *view) {
    (void)btn;
    if (!ensure_device(view)) return;
    guint sel = adw_combo_row_get_selected(ADW_COMBO_ROW(view->dns_combo));
    if (sel == 0) {
        run_setting_put(view, "Private DNS: Off", "global", "private_dns_mode", "off");
        return;
    }
    if (sel == 1) {
        run_setting_put(view, "Private DNS: Automatic", "global", "private_dns_mode", "opportunistic");
        return;
    }
    const gchar *host = NULL;
    if (sel == 2) host = "dns.adguard-dns.com";
    else if (sel == 3) host = "dns.quad9.net";
    else if (sel == 4) host = "one.one.one.one";
    else host = gtk_editable_get_text(GTK_EDITABLE(view->dns_custom_entry));

    if (!host || !is_valid_token_chars(host, ".-")) {
        emit_toast(view, "Enter a valid Private DNS hostname (e.g. abc123.dns.nextdns.io).");
        return;
    }
    gchar *cmd = g_strdup_printf(
        "settings put global private_dns_mode hostname && settings put global private_dns_specifier %s",
        host
    );
    gchar *label = g_strdup_printf("Private DNS (%s)", host);
    run_shell_cmd(view, label, cmd);
    g_free(label);
    g_free(cmd);
}

static void on_phantom_disable_clicked(GtkButton *btn, ExperimentalView *view) {
    (void)btn;
    run_shell_cmd(
        view, "Disable Phantom Process Killer",
        "device_config put activity_manager max_phantom_processes 2147483647 && "
        "settings put global settings_enable_monitor_phantom_procs false"
    );
}

static void on_phantom_restore_clicked(GtkButton *btn, ExperimentalView *view) {
    (void)btn;
    run_shell_cmd(
        view, "Restore Phantom Process Killer",
        "device_config delete activity_manager max_phantom_processes; "
        "settings put global settings_enable_monitor_phantom_procs true"
    );
}

static void on_game_temp_disable_clicked(GtkButton *btn, ExperimentalView *view) {
    (void)btn;
    ask_confirm_shell(
        view,
        "Disable Game Auto Temperature Control?",
        "Sets secure setting 'game_auto_temperature_control' to 0, reducing Samsung GOS thermal throttling during games.\n\nYour device may run warmer and drain battery faster. Use Restore anytime to re-enable it.",
        "Disable",
        "Disable Game Auto Temperature Control",
        "settings put secure game_auto_temperature_control 0",
        TRUE
    );
}

static void on_game_temp_restore_clicked(GtkButton *btn, ExperimentalView *view) {
    (void)btn;
    run_setting_put(view, "Restore Game Auto Temperature Control", "secure", "game_auto_temperature_control", "1");
}

static void on_grant_secure_clicked(GtkButton *btn, ExperimentalView *view) {
    (void)btn;
    if (!ensure_device(view)) return;
    const gchar *pkg = gtk_editable_get_text(GTK_EDITABLE(view->grant_pkg_entry));
    if (!pkg || !is_valid_token_chars(pkg, "._-")) {
        emit_toast(view, "Enter a valid Android package name.");
        return;
    }
    const gchar *argv[] = {"adb", "-s", view->device_id, "shell", "pm", "grant", pkg, "android.permission.WRITE_SECURE_SETTINGS", NULL};
    gchar *label = g_strdup_printf("Grant WRITE_SECURE_SETTINGS to %s", pkg);
    run_device_cmd(view, label, argv);
    g_free(label);
}

static void on_preset_grant_clicked(GtkButton *btn, ExperimentalView *view) {
    if (!ensure_device(view)) return;
    const gchar *pkg = (const gchar *)g_object_get_data(G_OBJECT(btn), "preset-pkg");
    if (!pkg) return;
    gtk_editable_set_text(GTK_EDITABLE(view->grant_pkg_entry), pkg);
    const gchar *argv[] = {"adb", "-s", view->device_id, "shell", "pm", "grant", pkg, "android.permission.WRITE_SECURE_SETTINGS", NULL};
    gchar *label = g_strdup_printf("Grant WRITE_SECURE_SETTINGS to %s", pkg);
    run_device_cmd(view, label, argv);
    g_free(label);
}

static void on_tcpip_clicked(GtkButton *btn, ExperimentalView *view) {
    (void)btn;
    if (!ensure_device(view)) return;
    const gchar *argv[] = {"adb", "-s", view->device_id, "tcpip", "5555", NULL};
    run_device_cmd(view, "Enable ADB TCP/IP (port 5555)", argv);
}

static void on_launch_menu_clicked(GtkButton *btn, ExperimentalView *view) {
    const gchar *cmd = (const gchar *)g_object_get_data(G_OBJECT(btn), "menu-cmd");
    const gchar *title = (const gchar *)g_object_get_data(G_OBJECT(btn), "menu-title");
    if (!cmd) return;
    run_shell_cmd(view, title ? title : "Open menu", cmd);
}

static void on_dexopt_clicked(GtkButton *btn, ExperimentalView *view) {
    (void)btn;
    ask_confirm_shell(
        view,
        "Optimize All Apps (ART)?",
        "Runs 'cmd package bg-dexopt-job' on the device. This may take a few minutes and briefly warm up the phone, improving launch speed after updates.",
        "Optimize",
        "ART app optimization",
        "cmd package bg-dexopt-job",
        FALSE
    );
}

static void on_trim_cache_clicked(GtkButton *btn, ExperimentalView *view) {
    (void)btn;
    run_shell_cmd(view, "Trim app caches", "pm trim-caches 999G");
}

static void on_doze_enter_clicked(GtkButton *btn, ExperimentalView *view) {
    (void)btn;
    run_shell_cmd(view, "Force Doze mode", "dumpsys deviceidle force-idle");
}

static void on_doze_exit_clicked(GtkButton *btn, ExperimentalView *view) {
    (void)btn;
    run_shell_cmd(view, "Exit Doze mode", "dumpsys deviceidle unforce");
}

static void on_battery_info_clicked(GtkButton *btn, ExperimentalView *view) {
    (void)btn;
    run_shell_cmd(
        view,
        "Battery health & device info",
        "echo '--- Battery ---'; dumpsys battery; "
        "echo '--- Security Patch ---'; getprop ro.build.version.security_patch; "
        "echo '--- Uptime ---'; uptime"
    );
}

static void on_screenshot_pull_done(GObject *source, GAsyncResult *res, gpointer user_data) {
    CmdCtx *ctx = (CmdCtx *)user_data;
    gchar *stdout_str = NULL, *stderr_str = NULL;
    gint exit_status = 0;
    GError *error = NULL;
    gboolean ran = adb_parse_async_result(source, res, &exit_status, &stdout_str, &stderr_str, &error);

    if (ctx->generation == ctx->view->device_generation) {
        if (ran && WIFEXITED(exit_status) && WEXITSTATUS(exit_status) == 0) {
            gchar *msg = g_strdup_printf("Saved screenshot to %s", ctx->label);
            log_output(ctx->view, "Screenshot saved", msg);
            emit_toast(ctx->view, msg);
            g_free(msg);
        } else {
            const gchar *err = error ? error->message : (stderr_str ? stderr_str : "pull failed");
            log_output(ctx->view, "Screenshot failed", err);
            emit_toast(ctx->view, "Screenshot failed");
        }
    }
    if (ctx->view->device_id) {
        const gchar *rm_argv[] = {"adb", "-s", ctx->view->device_id, "shell", "rm", "-f", "/sdcard/debloater_shot.png", NULL};
        adb_run_async(rm_argv, NULL, NULL);
    }

    if (error) g_error_free(error);
    g_free(stdout_str);
    g_free(stderr_str);
    g_free(ctx->label);
    g_free(ctx);
}

static void on_screenshot_cap_done(GObject *source, GAsyncResult *res, gpointer user_data) {
    CmdCtx *ctx = (CmdCtx *)user_data;
    gchar *stdout_str = NULL, *stderr_str = NULL;
    gint exit_status = 0;
    GError *error = NULL;
    gboolean ran = adb_parse_async_result(source, res, &exit_status, &stdout_str, &stderr_str, &error);

    if (!ran || !WIFEXITED(exit_status) || WEXITSTATUS(exit_status) != 0 || !ctx->view->device_id) {
        if (ctx->generation == ctx->view->device_generation) {
            log_output(ctx->view, "Screenshot failed", error ? error->message : (stderr_str ? stderr_str : "screencap failed"));
            emit_toast(ctx->view, "Screenshot failed");
        }
        if (error) g_error_free(error);
        g_free(stdout_str);
        g_free(stderr_str);
        g_free(ctx->label);
        g_free(ctx);
        return;
    }

    if (error) g_error_free(error);
    g_free(stdout_str);
    g_free(stderr_str);

    const gchar *pull_argv[] = {"adb", "-s", ctx->view->device_id, "pull", "/sdcard/debloater_shot.png", ctx->label, NULL};
    adb_run_async(pull_argv, on_screenshot_pull_done, ctx);
}

static void on_screenshot_clicked(GtkButton *btn, ExperimentalView *view) {
    (void)btn;
    if (!ensure_device(view)) return;

    const gchar *pics = g_get_user_special_dir(G_USER_DIRECTORY_PICTURES);
    gchar *dir = pics ? g_strdup(pics) : g_build_filename(g_get_home_dir(), "Pictures", NULL);
    g_mkdir_with_parents(dir, 0755);

    time_t now = time(NULL);
    struct tm *tm_info = localtime(&now);
    gchar stamp[32];
    strftime(stamp, sizeof(stamp), "%Y%m%d_%H%M%S", tm_info);
    gchar *out_path = g_strdup_printf("%s/debloater_%s.png", dir, stamp);
    g_free(dir);

    log_output(view, "Taking screenshot", out_path);
    CmdCtx *ctx = g_new0(CmdCtx, 1);
    ctx->view = view;
    ctx->label = out_path;
    ctx->generation = view->device_generation;

    const gchar *cap_argv[] = {"adb", "-s", view->device_id, "shell", "screencap", "-p", "/sdcard/debloater_shot.png", NULL};
    adb_run_async(cap_argv, on_screenshot_cap_done, ctx);
}

static void on_reboot_normal_clicked(GtkButton *btn, ExperimentalView *view) {
    (void)btn;
    ask_confirm_reboot(view, "Reboot Device?", "Restart the connected Android device normally?", NULL);
}

static void on_reboot_recovery_clicked(GtkButton *btn, ExperimentalView *view) {
    (void)btn;
    ask_confirm_reboot(view, "Reboot to Recovery?", "Restart the connected device into Recovery Mode?", "recovery");
}

static void on_reboot_bootloader_clicked(GtkButton *btn, ExperimentalView *view) {
    (void)btn;
    ask_confirm_reboot(view, "Reboot to Bootloader?", "Restart the connected device into Bootloader / Fastboot Mode?", "bootloader");
}

static void on_reset_tweaks_clicked(GtkButton *btn, ExperimentalView *view) {
    (void)btn;
    ask_confirm_shell(
        view,
        "Reset Common Tweaks?",
        "Restores animation scales to 1.0x, resets DPI and refresh rate overrides, turns off Show Touches/Pointer Location, exits Demo Mode, and re-enables Phantom Process monitoring and captive portal checks.",
        "Reset Tweaks",
        "Reset common tweaks",
        "settings put global window_animation_scale 1.0; "
        "settings put global transition_animation_scale 1.0; "
        "settings put global animator_duration_scale 1.0; "
        "wm density reset; "
        "settings delete system peak_refresh_rate; "
        "settings delete system min_refresh_rate; "
        "settings delete secure icon_blacklist; "
        "settings put system show_touches 0; "
        "settings put system pointer_location 0; "
        "settings put global captive_portal_detection_enabled 1; "
        "settings put global settings_enable_monitor_phantom_procs true; "
        "device_config delete activity_manager max_phantom_processes; "
        "am broadcast -a com.android.systemui.demo -e command exit",
        TRUE
    );
}

/* --- DEVICE STATE SYNCHRONIZATION --- */

static gboolean val_is_one(const gchar *val) {
    return val && g_strcmp0(val, "1") == 0;
}

static void on_device_state_read(GObject *source, GAsyncResult *res, gpointer user_data) {
    CmdCtx *ctx = (CmdCtx *)user_data;
    ExperimentalView *view = ctx->view;
    guint gen = ctx->generation;
    g_free(ctx->label);
    g_free(ctx);

    gchar *stdout_str = NULL, *stderr_str = NULL;
    GError *error = NULL;
    if (!adb_parse_async_result(source, res, NULL, &stdout_str, &stderr_str, &error) ||
        !stdout_str || gen != view->device_generation) {
        if (error) g_error_free(error);
        g_free(stdout_str);
        g_free(stderr_str);
        return;
    }

    gchar **lines = g_strsplit(stdout_str, "\n", -1);
    guint n = g_strv_length(lines);
    for (guint i = 0; i < n; i++) g_strstrip(lines[i]);

    view->updating_ui = TRUE;

    if (n > 0) {
        static const gchar *scales[] = {"0", "0.5", "1", "1.5", "2"};
        double sc = g_ascii_strtod(lines[0], NULL);
        guint idx = 2; /* default 1.0x */
        for (guint s = 0; s < G_N_ELEMENTS(scales); s++) {
            double target = g_ascii_strtod(scales[s], NULL);
            if (sc >= target - 0.05 && sc <= target + 0.05) {
                idx = s;
                break;
            }
        }
        adw_combo_row_set_selected(ADW_COMBO_ROW(view->anim_combo), idx);
    }
    if (n > 1) adw_switch_row_set_active(ADW_SWITCH_ROW(view->show_touches_row), val_is_one(lines[1]));
    if (n > 2) adw_switch_row_set_active(ADW_SWITCH_ROW(view->pointer_loc_row), val_is_one(lines[2]));
    if (n > 3) adw_switch_row_set_active(ADW_SWITCH_ROW(view->wifi_scan_row), val_is_one(lines[3]));
    if (n > 4) adw_switch_row_set_active(ADW_SWITCH_ROW(view->ble_scan_row), val_is_one(lines[4]));
    if (n > 5) adw_switch_row_set_active(ADW_SWITCH_ROW(view->mobile_always_row), val_is_one(lines[5]));
    if (n > 6) adw_switch_row_set_active(ADW_SWITCH_ROW(view->captive_portal_row), val_is_one(lines[6]));
    if (n > 7) adw_switch_row_set_active(ADW_SWITCH_ROW(view->adb_verify_row), val_is_one(lines[7]));
    if (n > 8) adw_switch_row_set_active(ADW_SWITCH_ROW(view->stay_awake_row), g_strcmp0(lines[8], "0") != 0 && g_strcmp0(lines[8], "null") != 0);
    if (n > 9) {
        if (g_strcmp0(lines[9], "off") == 0) adw_combo_row_set_selected(ADW_COMBO_ROW(view->dns_combo), 0);
        else if (g_strcmp0(lines[9], "opportunistic") == 0) adw_combo_row_set_selected(ADW_COMBO_ROW(view->dns_combo), 1);
        else if (g_strcmp0(lines[9], "hostname") == 0 && n > 10) {
            if (g_strcmp0(lines[10], "dns.adguard-dns.com") == 0) adw_combo_row_set_selected(ADW_COMBO_ROW(view->dns_combo), 2);
            else if (g_strcmp0(lines[10], "dns.quad9.net") == 0) adw_combo_row_set_selected(ADW_COMBO_ROW(view->dns_combo), 3);
            else if (g_strcmp0(lines[10], "one.one.one.one") == 0) adw_combo_row_set_selected(ADW_COMBO_ROW(view->dns_combo), 4);
            else {
                adw_combo_row_set_selected(ADW_COMBO_ROW(view->dns_combo), 5);
                if (g_strcmp0(lines[10], "null") != 0) {
                    gtk_editable_set_text(GTK_EDITABLE(view->dns_custom_entry), lines[10]);
                }
            }
        }
    }
    if (n > 11) adw_switch_row_set_active(ADW_SWITCH_ROW(view->sam_low_heat_row), val_is_one(lines[11]));
    if (n > 12) adw_switch_row_set_active(ADW_SWITCH_ROW(view->sam_call_extra_vol_row), val_is_one(lines[12]));
    if (n > 13) adw_switch_row_set_active(ADW_SWITCH_ROW(view->sam_call_noise_red_row), val_is_one(lines[13]));
    if (n > 14) adw_switch_row_set_active(ADW_SWITCH_ROW(view->sam_call_answer_vib_row), val_is_one(lines[14]));
    if (n > 15) adw_switch_row_set_active(ADW_SWITCH_ROW(view->sam_call_end_vib_row), val_is_one(lines[15]));
    if (n > 16) adw_switch_row_set_active(ADW_SWITCH_ROW(view->sam_swipe_call_row), val_is_one(lines[16]));

    view->updating_ui = FALSE;
    g_strfreev(lines);
    if (error) g_error_free(error);
    g_free(stdout_str);
    g_free(stderr_str);
}

void experimental_set_device(ExperimentalView *view, const gchar *device_id) {
    if (!view) return;
    view->device_generation++;
    g_clear_pointer(&view->device_id, g_free);

    if (!device_id || *device_id == '\0') {
        set_groups_sensitive(view, FALSE);
        adw_banner_set_title(ADW_BANNER(view->status_banner), "Connect and select a device on the Debloat tab to use Experimental tweaks.");
        adw_banner_set_revealed(ADW_BANNER(view->status_banner), TRUE);
        return;
    }

    view->device_id = g_strdup(device_id);
    set_groups_sensitive(view, TRUE);
    adw_banner_set_title(ADW_BANNER(view->status_banner), "Experimental tweaks modify Android settings directly. Changes persist across reboots unless reset.");
    adw_banner_set_revealed(ADW_BANNER(view->status_banner), TRUE);

    CmdCtx *ctx = g_new0(CmdCtx, 1);
    ctx->view = view;
    ctx->label = g_strdup("sync");
    ctx->generation = view->device_generation;

    const gchar *argv[] = {
        "adb", "-s", view->device_id, "shell",
        "settings get global window_animation_scale; "
        "settings get system show_touches; "
        "settings get system pointer_location; "
        "settings get global wifi_scan_always_enabled; "
        "settings get global ble_scan_always_enabled; "
        "settings get global mobile_data_always_on; "
        "settings get global captive_portal_detection_enabled; "
        "settings get global verifier_verify_adb_installs; "
        "settings get global stay_on_while_plugged_in; "
        "settings get global private_dns_mode; "
        "settings get global private_dns_specifier; "
        "settings get global sem_low_heat_mode; "
        "settings get system call_extra_volume; "
        "settings get system call_noise_reduction; "
        "settings get system call_answer_vib; "
        "settings get system call_end_vib; "
        "settings get global swipe_to_call_message",
        NULL
    };
    adb_run_async(argv, on_device_state_read, ctx);
}

/* --- WIDGET BUILDERS --- */

static AdwPreferencesGroup *make_group(ExperimentalView *view, const gchar *title, const gchar *desc) {
    GtkWidget *group = adw_preferences_group_new();
    adw_preferences_group_set_title(ADW_PREFERENCES_GROUP(group), title);
    if (desc) adw_preferences_group_set_description(ADW_PREFERENCES_GROUP(group), desc);
    gtk_widget_set_sensitive(group, FALSE);
    g_ptr_array_add(view->device_groups, group);
    gtk_box_append(GTK_BOX(view->content_box), group);
    return ADW_PREFERENCES_GROUP(group);
}

static void add_menu_row(
    ExperimentalView *view,
    AdwPreferencesGroup *group,
    const gchar *title,
    const gchar *subtitle,
    const gchar *shell_cmd
) {
    GtkWidget *row = adw_action_row_new();
    adw_preferences_row_set_use_markup(ADW_PREFERENCES_ROW(row), FALSE);
    adw_preferences_row_set_title(ADW_PREFERENCES_ROW(row), title);
    adw_action_row_set_subtitle(ADW_ACTION_ROW(row), subtitle);

    GtkWidget *btn = gtk_button_new_with_label("Open");
    gtk_widget_set_valign(btn, GTK_ALIGN_CENTER);
    g_object_set_data(G_OBJECT(btn), "menu-cmd", (gpointer)shell_cmd);
    g_object_set_data(G_OBJECT(btn), "menu-title", (gpointer)title);
    g_signal_connect(btn, "clicked", G_CALLBACK(on_launch_menu_clicked), view);
    adw_action_row_add_suffix(ADW_ACTION_ROW(row), btn);
    adw_action_row_set_activatable_widget(ADW_ACTION_ROW(row), btn);
    adw_preferences_group_add(group, row);
}

ExperimentalView *experimental_new(
    GtkWindow *parent_window,
    ExperimentalToastFn toast_cb,
    gpointer toast_user_data
) {
    ExperimentalView *view = g_new0(ExperimentalView, 1);
    view->parent_window = parent_window;
    view->toast_cb = toast_cb;
    view->toast_user_data = toast_user_data;
    view->device_groups = g_ptr_array_new();

    GtkWidget *outer_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);

    view->status_banner = adw_banner_new("Connect and select a device on the Debloat tab to use Experimental tweaks.");
    adw_banner_set_revealed(ADW_BANNER(view->status_banner), TRUE);
    gtk_box_append(GTK_BOX(outer_box), view->status_banner);

    view->content_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 20);
    gtk_widget_set_margin_start(view->content_box, 18);
    gtk_widget_set_margin_end(view->content_box, 18);
    gtk_widget_set_margin_top(view->content_box, 20);
    gtk_widget_set_margin_bottom(view->content_box, 24);

    /* 1. Display & Animations */
    AdwPreferencesGroup *disp = make_group(
        view, "Display & Animations",
        "Safe UI feel tweaks — applied immediately without root."
    );

    const char *anim_items[] = {"0.0× (Off)", "0.5× (Snappy)", "1.0× (Default)", "1.5×", "2.0×", NULL};
    view->anim_combo = adw_combo_row_new();
    adw_preferences_row_set_title(ADW_PREFERENCES_ROW(view->anim_combo), "Animation Scale");
    adw_action_row_set_subtitle(ADW_ACTION_ROW(view->anim_combo), "Applies to window, transition, and animator scales");
    adw_combo_row_set_model(ADW_COMBO_ROW(view->anim_combo), G_LIST_MODEL(gtk_string_list_new(anim_items)));
    adw_combo_row_set_selected(ADW_COMBO_ROW(view->anim_combo), 2);
    GtkWidget *anim_btn = gtk_button_new_with_label("Apply");
    gtk_widget_set_valign(anim_btn, GTK_ALIGN_CENTER);
    g_signal_connect(anim_btn, "clicked", G_CALLBACK(on_apply_anim_clicked), view);
    adw_action_row_add_suffix(ADW_ACTION_ROW(view->anim_combo), anim_btn);
    adw_preferences_group_add(disp, view->anim_combo);

    const char *dark_items[] = {"Auto", "Light", "Dark", NULL};
    view->dark_combo = adw_combo_row_new();
    adw_preferences_row_set_title(ADW_PREFERENCES_ROW(view->dark_combo), "System Theme (Night Mode)");
    adw_combo_row_set_model(ADW_COMBO_ROW(view->dark_combo), G_LIST_MODEL(gtk_string_list_new(dark_items)));
    GtkWidget *dark_btn = gtk_button_new_with_label("Apply");
    gtk_widget_set_valign(dark_btn, GTK_ALIGN_CENTER);
    g_signal_connect(dark_btn, "clicked", G_CALLBACK(on_apply_dark_clicked), view);
    adw_action_row_add_suffix(ADW_ACTION_ROW(view->dark_combo), dark_btn);
    adw_preferences_group_add(disp, view->dark_combo);

    view->show_touches_row = add_setting_switch_row(view, disp, "Show Touches", "Display visual tap indicators on screen", "system", "show_touches", "1", "0");
    view->pointer_loc_row = add_setting_switch_row(view, disp, "Pointer Location", "Overlay touch coordinates and trails", "system", "pointer_location", "1", "0");

    view->dpi_entry = adw_entry_row_new();
    adw_preferences_row_set_title(ADW_PREFERENCES_ROW(view->dpi_entry), "Custom DPI (e.g. 411)");
    GtkWidget *dpi_reset = gtk_button_new_with_label("Reset");
    gtk_widget_set_valign(dpi_reset, GTK_ALIGN_CENTER);
    gtk_widget_add_css_class(dpi_reset, "flat");
    g_signal_connect(dpi_reset, "clicked", G_CALLBACK(on_reset_dpi_clicked), view);
    GtkWidget *dpi_apply = gtk_button_new_with_label("Apply");
    gtk_widget_set_valign(dpi_apply, GTK_ALIGN_CENTER);
    g_signal_connect(dpi_apply, "clicked", G_CALLBACK(on_apply_dpi_clicked), view);
    adw_entry_row_add_suffix(ADW_ENTRY_ROW(view->dpi_entry), dpi_reset);
    adw_entry_row_add_suffix(ADW_ENTRY_ROW(view->dpi_entry), dpi_apply);
    adw_preferences_group_add(disp, view->dpi_entry);

    view->refresh_entry = adw_entry_row_new();
    adw_preferences_row_set_title(ADW_PREFERENCES_ROW(view->refresh_entry), "Peak / Min Refresh Rate Hz (e.g. 120, OEM-dependent)");
    GtkWidget *rr_reset = gtk_button_new_with_label("Reset");
    gtk_widget_set_valign(rr_reset, GTK_ALIGN_CENTER);
    gtk_widget_add_css_class(rr_reset, "flat");
    g_signal_connect(rr_reset, "clicked", G_CALLBACK(on_reset_refresh_clicked), view);
    GtkWidget *rr_apply = gtk_button_new_with_label("Apply");
    gtk_widget_set_valign(rr_apply, GTK_ALIGN_CENTER);
    g_signal_connect(rr_apply, "clicked", G_CALLBACK(on_apply_refresh_clicked), view);
    adw_entry_row_add_suffix(ADW_ENTRY_ROW(view->refresh_entry), rr_reset);
    adw_entry_row_add_suffix(ADW_ENTRY_ROW(view->refresh_entry), rr_apply);
    adw_preferences_group_add(disp, view->refresh_entry);

    view->icon_blacklist_entry = adw_entry_row_new();
    adw_preferences_row_set_title(ADW_PREFERENCES_ROW(view->icon_blacklist_entry), "Hide Status Bar Icons (e.g. alarm_clock,nfc,rotate)");
    GtkWidget *bl_reset = gtk_button_new_with_label("Reset");
    gtk_widget_set_valign(bl_reset, GTK_ALIGN_CENTER);
    gtk_widget_add_css_class(bl_reset, "flat");
    g_signal_connect(bl_reset, "clicked", G_CALLBACK(on_reset_blacklist_clicked), view);
    GtkWidget *bl_apply = gtk_button_new_with_label("Apply");
    gtk_widget_set_valign(bl_apply, GTK_ALIGN_CENTER);
    g_signal_connect(bl_apply, "clicked", G_CALLBACK(on_apply_blacklist_clicked), view);
    adw_entry_row_add_suffix(ADW_ENTRY_ROW(view->icon_blacklist_entry), bl_reset);
    adw_entry_row_add_suffix(ADW_ENTRY_ROW(view->icon_blacklist_entry), bl_apply);
    adw_preferences_group_add(disp, view->icon_blacklist_entry);

    GtkWidget *ff_row = adw_action_row_new();
    adw_preferences_row_set_use_markup(ADW_PREFERENCES_ROW(ff_row), FALSE);
    adw_preferences_row_set_title(ADW_PREFERENCES_ROW(ff_row), "Freeform Windows & Desktop Mode");
    adw_action_row_set_subtitle(ADW_ACTION_ROW(ff_row), "Enables resizable freeform apps and external display desktop mode (reboot required)");
    GtkWidget *ff_off = gtk_button_new_with_label("Disable");
    gtk_widget_set_valign(ff_off, GTK_ALIGN_CENTER);
    gtk_widget_add_css_class(ff_off, "flat");
    g_signal_connect(ff_off, "clicked", G_CALLBACK(on_freeform_off_clicked), view);
    GtkWidget *ff_on = gtk_button_new_with_label("Enable");
    gtk_widget_set_valign(ff_on, GTK_ALIGN_CENTER);
    g_signal_connect(ff_on, "clicked", G_CALLBACK(on_freeform_on_clicked), view);
    adw_action_row_add_suffix(ADW_ACTION_ROW(ff_row), ff_off);
    adw_action_row_add_suffix(ADW_ACTION_ROW(ff_row), ff_on);
    adw_preferences_group_add(disp, ff_row);

    GtkWidget *demo_row = adw_action_row_new();
    adw_preferences_row_set_use_markup(ADW_PREFERENCES_ROW(demo_row), FALSE);
    adw_preferences_row_set_title(ADW_PREFERENCES_ROW(demo_row), "Screenshot Demo Mode");
    adw_action_row_set_subtitle(ADW_ACTION_ROW(demo_row), "Clean status bar (12:00, full signal, 100% battery, no icons)");
    GtkWidget *demo_off = gtk_button_new_with_label("Exit");
    gtk_widget_set_valign(demo_off, GTK_ALIGN_CENTER);
    gtk_widget_add_css_class(demo_off, "flat");
    g_signal_connect(demo_off, "clicked", G_CALLBACK(on_demo_off_clicked), view);
    GtkWidget *demo_on = gtk_button_new_with_label("Enter");
    gtk_widget_set_valign(demo_on, GTK_ALIGN_CENTER);
    g_signal_connect(demo_on, "clicked", G_CALLBACK(on_demo_on_clicked), view);
    adw_action_row_add_suffix(ADW_ACTION_ROW(demo_row), demo_off);
    adw_action_row_add_suffix(ADW_ACTION_ROW(demo_row), demo_on);
    adw_preferences_group_add(disp, demo_row);

    /* 2. Privacy, Ads & Network */
    AdwPreferencesGroup *priv = make_group(
        view, "Privacy, Ads & Network",
        "Block ads system-wide with Private DNS and reduce background radio scanning."
    );

    const char *dns_items[] = {"Off", "Automatic", "AdGuard DNS (Ad-blocking)", "Quad9", "Cloudflare", "Custom Hostname", NULL};
    view->dns_combo = adw_combo_row_new();
    adw_preferences_row_set_title(ADW_PREFERENCES_ROW(view->dns_combo), "Private DNS");
    adw_action_row_set_subtitle(ADW_ACTION_ROW(view->dns_combo), "DNS-over-TLS ad/tracker blocking without VPN battery drain");
    adw_combo_row_set_model(ADW_COMBO_ROW(view->dns_combo), G_LIST_MODEL(gtk_string_list_new(dns_items)));
    GtkWidget *dns_btn = gtk_button_new_with_label("Apply");
    gtk_widget_set_valign(dns_btn, GTK_ALIGN_CENTER);
    gtk_widget_add_css_class(dns_btn, "suggested-action");
    g_signal_connect(dns_btn, "clicked", G_CALLBACK(on_apply_dns_clicked), view);
    adw_action_row_add_suffix(ADW_ACTION_ROW(view->dns_combo), dns_btn);
    adw_preferences_group_add(priv, view->dns_combo);

    view->dns_custom_entry = adw_entry_row_new();
    adw_preferences_row_set_title(ADW_PREFERENCES_ROW(view->dns_custom_entry), "Custom Private DNS Hostname (for NextDNS etc.)");
    adw_preferences_group_add(priv, view->dns_custom_entry);

    view->wifi_scan_row = add_setting_switch_row(view, priv, "Wi-Fi Background Scanning", "Allow apps to scan Wi-Fi even when Wi-Fi is off", "global", "wifi_scan_always_enabled", "1", "0");
    view->ble_scan_row = add_setting_switch_row(view, priv, "Bluetooth Background Scanning", "Allow apps to scan BLE beacons when Bluetooth is off", "global", "ble_scan_always_enabled", "1", "0");
    view->mobile_always_row = add_setting_switch_row(view, priv, "Mobile Data Always Active", "Keep cellular radio powered while connected to Wi-Fi", "global", "mobile_data_always_on", "1", "0");
    view->captive_portal_row = add_setting_switch_row(view, priv, "Captive Portal Detection", "Disable to silence 'Connected, no internet' prompts", "global", "captive_portal_detection_enabled", "1", "0");
    view->adb_verify_row = add_setting_switch_row(view, priv, "Verify ADB Installs", "Check sideloaded APKs installed via ADB", "global", "verifier_verify_adb_installs", "1", "0");

    /* 3. Power-User Unlocks */
    AdwPreferencesGroup *unlock = make_group(
        view, "Power-User Unlocks",
        "Common Android 11+ unlocks and one-click WRITE_SECURE_SETTINGS grants."
    );

    GtkWidget *phantom_row = adw_action_row_new();
    adw_preferences_row_set_use_markup(ADW_PREFERENCES_ROW(phantom_row), FALSE);
    adw_preferences_row_set_title(ADW_PREFERENCES_ROW(phantom_row), "Phantom Process Killer (Android 12+)");
    adw_action_row_set_subtitle(ADW_ACTION_ROW(phantom_row), "Stops Android from killing Termux/Linux child processes");
    GtkWidget *ph_restore = gtk_button_new_with_label("Restore");
    gtk_widget_set_valign(ph_restore, GTK_ALIGN_CENTER);
    gtk_widget_add_css_class(ph_restore, "flat");
    g_signal_connect(ph_restore, "clicked", G_CALLBACK(on_phantom_restore_clicked), view);
    GtkWidget *ph_disable = gtk_button_new_with_label("Disable");
    gtk_widget_set_valign(ph_disable, GTK_ALIGN_CENTER);
    g_signal_connect(ph_disable, "clicked", G_CALLBACK(on_phantom_disable_clicked), view);
    adw_action_row_add_suffix(ADW_ACTION_ROW(phantom_row), ph_restore);
    adw_action_row_add_suffix(ADW_ACTION_ROW(phantom_row), ph_disable);
    adw_preferences_group_add(unlock, phantom_row);

    view->stay_awake_row = add_setting_switch_row(view, unlock, "Stay Awake While Charging", "Keep screen on when plugged into AC or USB", "global", "stay_on_while_plugged_in", "3", "0");

    view->grant_pkg_entry = adw_entry_row_new();
    adw_preferences_row_set_title(ADW_PREFERENCES_ROW(view->grant_pkg_entry), "Grant WRITE_SECURE_SETTINGS to Package");
    GtkWidget *grant_btn = gtk_button_new_with_label("Grant");
    gtk_widget_set_valign(grant_btn, GTK_ALIGN_CENTER);
    gtk_widget_add_css_class(grant_btn, "suggested-action");
    g_signal_connect(grant_btn, "clicked", G_CALLBACK(on_grant_secure_clicked), view);
    adw_entry_row_add_suffix(ADW_ENTRY_ROW(view->grant_pkg_entry), grant_btn);
    adw_preferences_group_add(unlock, view->grant_pkg_entry);

    GtkWidget *presets_row = adw_action_row_new();
    adw_preferences_row_set_use_markup(ADW_PREFERENCES_ROW(presets_row), FALSE);
    adw_preferences_row_set_title(ADW_PREFERENCES_ROW(presets_row), "Quick Grant Presets");
    adw_action_row_set_subtitle(ADW_ACTION_ROW(presets_row), "One-click WRITE_SECURE_SETTINGS grant for popular tools");
    GtkWidget *presets_box = adw_wrap_box_new();
    adw_wrap_box_set_child_spacing(ADW_WRAP_BOX(presets_box), 4);
    adw_wrap_box_set_line_spacing(ADW_WRAP_BOX(presets_box), 4);
    gtk_widget_set_valign(presets_box, GTK_ALIGN_CENTER);
    static const struct { const gchar *label; const gchar *pkg; } grant_presets[] = {
        { "Tasker", "net.dinglisch.android.taskerm" },
        { "MacroDroid", "com.arlosoft.macrodroid" },
        { "SystemUI Tuner", "com.zacharee1.systemuituner" },
        { "Key Mapper", "io.github.sds100.keymapper" },
        { "Hail", "com.aistra.hail" },
    };
    for (gsize i = 0; i < G_N_ELEMENTS(grant_presets); i++) {
        GtkWidget *pb = gtk_button_new_with_label(grant_presets[i].label);
        gtk_widget_add_css_class(pb, "filter-chip");
        g_object_set_data(G_OBJECT(pb), "preset-pkg", (gpointer)grant_presets[i].pkg);
        g_signal_connect(pb, "clicked", G_CALLBACK(on_preset_grant_clicked), view);
        adw_wrap_box_append(ADW_WRAP_BOX(presets_box), pb);
    }
    adw_action_row_add_suffix(ADW_ACTION_ROW(presets_row), presets_box);
    adw_preferences_group_add(unlock, presets_row);

    GtkWidget *tcp_row = adw_action_row_new();
    adw_preferences_row_set_use_markup(ADW_PREFERENCES_ROW(tcp_row), FALSE);
    adw_preferences_row_set_title(ADW_PREFERENCES_ROW(tcp_row), "Enable Legacy Wireless ADB (TCP/IP 5555)");
    adw_action_row_set_subtitle(ADW_ACTION_ROW(tcp_row), "For Android 10 and older before unplugging USB");
    GtkWidget *tcp_btn = gtk_button_new_with_label("Enable 5555");
    gtk_widget_set_valign(tcp_btn, GTK_ALIGN_CENTER);
    g_signal_connect(tcp_btn, "clicked", G_CALLBACK(on_tcpip_clicked), view);
    adw_action_row_add_suffix(ADW_ACTION_ROW(tcp_row), tcp_btn);
    adw_preferences_group_add(unlock, tcp_row);

    /* 4. Hidden Menus & Activities */
    AdwPreferencesGroup *menus = make_group(
        view, "Hidden Menus & Activities",
        "Launch built-in Android menus (availability varies by OEM and Android version)."
    );
    add_menu_row(view, menus, "Radio / Testing Info (*#*#4636#*#*)", "View signal bands, IMS/VoLTE, and preferred network type", "am start -n com.android.phone/.settings.RadioInfo");
    add_menu_row(view, menus, "Notification History", "Browse recently dismissed notifications", "am start -a android.settings.NOTIFICATION_HISTORY");
    add_menu_row(view, menus, "System UI Tuner", "Hidden stock Android status bar settings", "am start -n com.android.systemui/.tuner.TunerActivity");
    add_menu_row(view, menus, "Developer Options", "Jump directly to Developer options on device", "am start -a android.settings.APPLICATION_DEVELOPMENT_SETTINGS");
    add_menu_row(view, menus, "Battery Saver Settings", "Open battery saver scheduling and preferences", "am start -a android.settings.BATTERY_SAVER_SETTINGS");
    add_menu_row(view, menus, "Usage Access Settings", "Inspect which apps can read app usage stats", "am start -a android.settings.USAGE_ACCESS_SETTINGS");
    add_menu_row(view, menus, "All Apps Settings", "Open system app manager", "am start -a android.settings.APPLICATION_SETTINGS");

    /* 5. Samsung / One UI */
    AdwPreferencesGroup *samsung = make_group(
        view, "Samsung / One UI",
        "One UI hidden menus, thermal helpers, and call/contacts tweaks (Samsung devices only; varies by One UI version)."
    );
    /* Single-quote the component so Android's /system/bin/sh preserves '$DexModeActivity'. */
    add_menu_row(view, samsung, "Samsung DeX (Hidden Menu)", "Open One UI DeX settings on unsupported Galaxy devices to connect wirelessly (Miracast)", "am start -n 'com.android.settings/com.android.settings.Settings$DexModeActivity'");

    view->sam_low_heat_row = add_setting_switch_row(view, samsung, "Low Heat Mode", "Enable Samsung's low-heat thermal management mode (sem_low_heat_mode)", "global", "sem_low_heat_mode", "1", "0");

    GtkWidget *gos_row = adw_action_row_new();
    adw_preferences_row_set_use_markup(ADW_PREFERENCES_ROW(gos_row), FALSE);
    adw_preferences_row_set_title(ADW_PREFERENCES_ROW(gos_row), "Game Auto Temperature Control (GOS)");
    adw_action_row_set_subtitle(ADW_ACTION_ROW(gos_row), "Reduce thermal throttling in games (may run warmer; confirm before disabling)");
    GtkWidget *gos_restore = gtk_button_new_with_label("Restore");
    gtk_widget_set_valign(gos_restore, GTK_ALIGN_CENTER);
    gtk_widget_add_css_class(gos_restore, "flat");
    g_signal_connect(gos_restore, "clicked", G_CALLBACK(on_game_temp_restore_clicked), view);
    GtkWidget *gos_disable = gtk_button_new_with_label("Disable");
    gtk_widget_set_valign(gos_disable, GTK_ALIGN_CENTER);
    g_signal_connect(gos_disable, "clicked", G_CALLBACK(on_game_temp_disable_clicked), view);
    adw_action_row_add_suffix(ADW_ACTION_ROW(gos_row), gos_restore);
    adw_action_row_add_suffix(ADW_ACTION_ROW(gos_row), gos_disable);
    adw_preferences_group_add(samsung, gos_row);

    view->sam_call_extra_vol_row = add_setting_switch_row(view, samsung, "Extra Call Volume", "Enable boosted earpiece/speaker volume during calls", "system", "call_extra_volume", "1", "0");
    view->sam_call_noise_red_row = add_setting_switch_row(view, samsung, "Call Noise Reduction", "Suppress background noise during voice calls", "system", "call_noise_reduction", "1", "0");
    view->sam_call_answer_vib_row = add_setting_switch_row(view, samsung, "Vibrate on Call Answer", "Vibrate when an outgoing call is answered", "system", "call_answer_vib", "1", "0");
    view->sam_call_end_vib_row = add_setting_switch_row(view, samsung, "Vibrate on Call End", "Vibrate when a call disconnects", "system", "call_end_vib", "1", "0");
    view->sam_swipe_call_row = add_setting_switch_row(view, samsung, "Swipe to Call or Message", "Swipe right/left on a contact in Samsung Contacts/Phone", "global", "swipe_to_call_message", "1", "0");

    /* 6. Battery, Speed & Maintenance */
    AdwPreferencesGroup *maint = make_group(
        view, "Battery, Speed & Maintenance",
        "One-click diagnostics, cache cleanup, and post-OTA optimization."
    );

    GtkWidget *dex_row = adw_action_row_new();
    adw_preferences_row_set_use_markup(ADW_PREFERENCES_ROW(dex_row), FALSE);
    adw_preferences_row_set_title(ADW_PREFERENCES_ROW(dex_row), "Optimize All Apps (ART dexopt)");
    adw_action_row_set_subtitle(ADW_ACTION_ROW(dex_row), "Runs background dexopt job to speed up app launches");
    GtkWidget *dex_btn = gtk_button_new_with_label("Optimize");
    gtk_widget_set_valign(dex_btn, GTK_ALIGN_CENTER);
    g_signal_connect(dex_btn, "clicked", G_CALLBACK(on_dexopt_clicked), view);
    adw_action_row_add_suffix(ADW_ACTION_ROW(dex_row), dex_btn);
    adw_preferences_group_add(maint, dex_row);

    GtkWidget *trim_row = adw_action_row_new();
    adw_preferences_row_set_use_markup(ADW_PREFERENCES_ROW(trim_row), FALSE);
    adw_preferences_row_set_title(ADW_PREFERENCES_ROW(trim_row), "Trim All App Caches");
    adw_action_row_set_subtitle(ADW_ACTION_ROW(trim_row), "Attempts to reclaim cached storage (restricted on some ROMs)");
    GtkWidget *trim_btn = gtk_button_new_with_label("Trim");
    gtk_widget_set_valign(trim_btn, GTK_ALIGN_CENTER);
    g_signal_connect(trim_btn, "clicked", G_CALLBACK(on_trim_cache_clicked), view);
    adw_action_row_add_suffix(ADW_ACTION_ROW(trim_row), trim_btn);
    adw_preferences_group_add(maint, trim_row);

    GtkWidget *doze_row = adw_action_row_new();
    adw_preferences_row_set_use_markup(ADW_PREFERENCES_ROW(doze_row), FALSE);
    adw_preferences_row_set_title(ADW_PREFERENCES_ROW(doze_row), "Force Doze Mode");
    adw_action_row_set_subtitle(ADW_ACTION_ROW(doze_row), "Manually trigger or exit Android deep idle mode");
    GtkWidget *doze_out = gtk_button_new_with_label("Exit");
    gtk_widget_set_valign(doze_out, GTK_ALIGN_CENTER);
    gtk_widget_add_css_class(doze_out, "flat");
    g_signal_connect(doze_out, "clicked", G_CALLBACK(on_doze_exit_clicked), view);
    GtkWidget *doze_in = gtk_button_new_with_label("Enter");
    gtk_widget_set_valign(doze_in, GTK_ALIGN_CENTER);
    g_signal_connect(doze_in, "clicked", G_CALLBACK(on_doze_enter_clicked), view);
    adw_action_row_add_suffix(ADW_ACTION_ROW(doze_row), doze_out);
    adw_action_row_add_suffix(ADW_ACTION_ROW(doze_row), doze_in);
    adw_preferences_group_add(maint, doze_row);

    GtkWidget *batt_row = adw_action_row_new();
    adw_preferences_row_set_use_markup(ADW_PREFERENCES_ROW(batt_row), FALSE);
    adw_preferences_row_set_title(ADW_PREFERENCES_ROW(batt_row), "Battery Health & Device Info");
    adw_action_row_set_subtitle(ADW_ACTION_ROW(batt_row), "Dump temperature, voltage, charge status, security patch, and uptime");
    GtkWidget *batt_btn = gtk_button_new_with_label("Inspect");
    gtk_widget_set_valign(batt_btn, GTK_ALIGN_CENTER);
    g_signal_connect(batt_btn, "clicked", G_CALLBACK(on_battery_info_clicked), view);
    adw_action_row_add_suffix(ADW_ACTION_ROW(batt_row), batt_btn);
    adw_preferences_group_add(maint, batt_row);

    GtkWidget *shot_row = adw_action_row_new();
    adw_preferences_row_set_use_markup(ADW_PREFERENCES_ROW(shot_row), FALSE);
    adw_preferences_row_set_title(ADW_PREFERENCES_ROW(shot_row), "Take Screenshot");
    adw_action_row_set_subtitle(ADW_ACTION_ROW(shot_row), "Captures screen and saves PNG to ~/Pictures");
    GtkWidget *shot_btn = gtk_button_new_with_label("Capture");
    gtk_widget_set_valign(shot_btn, GTK_ALIGN_CENTER);
    g_signal_connect(shot_btn, "clicked", G_CALLBACK(on_screenshot_clicked), view);
    adw_action_row_add_suffix(ADW_ACTION_ROW(shot_row), shot_btn);
    adw_preferences_group_add(maint, shot_row);

    /* 7. Reboot & Reset */
    AdwPreferencesGroup *reboot = make_group(
        view, "Reboot & Safety Reset",
        "All reboot and reset actions ask for confirmation first."
    );

    GtkWidget *rb_row = adw_action_row_new();
    adw_preferences_row_set_use_markup(ADW_PREFERENCES_ROW(rb_row), FALSE);
    adw_preferences_row_set_title(ADW_PREFERENCES_ROW(rb_row), "Reboot Device");
    adw_action_row_set_subtitle(ADW_ACTION_ROW(rb_row), "Restart normally, into Recovery, or into Bootloader/Fastboot");
    GtkWidget *rb_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_widget_set_valign(rb_box, GTK_ALIGN_CENTER);
    GtkWidget *rb_norm = gtk_button_new_with_label("Normal");
    GtkWidget *rb_rec = gtk_button_new_with_label("Recovery");
    GtkWidget *rb_bl = gtk_button_new_with_label("Bootloader");
    gtk_widget_add_css_class(rb_rec, "destructive-action");
    gtk_widget_add_css_class(rb_bl, "destructive-action");
    g_signal_connect(rb_norm, "clicked", G_CALLBACK(on_reboot_normal_clicked), view);
    g_signal_connect(rb_rec, "clicked", G_CALLBACK(on_reboot_recovery_clicked), view);
    g_signal_connect(rb_bl, "clicked", G_CALLBACK(on_reboot_bootloader_clicked), view);
    gtk_box_append(GTK_BOX(rb_box), rb_norm);
    gtk_box_append(GTK_BOX(rb_box), rb_rec);
    gtk_box_append(GTK_BOX(rb_box), rb_bl);
    adw_action_row_add_suffix(ADW_ACTION_ROW(rb_row), rb_box);
    adw_preferences_group_add(reboot, rb_row);

    GtkWidget *reset_row = adw_action_row_new();
    adw_preferences_row_set_use_markup(ADW_PREFERENCES_ROW(reset_row), FALSE);
    adw_preferences_row_set_title(ADW_PREFERENCES_ROW(reset_row), "Reset Common Tweaks");
    adw_action_row_set_subtitle(ADW_ACTION_ROW(reset_row), "Revert animation scales, DPI, refresh rate, icon blacklist, touches, Demo Mode, and Phantom Process settings");
    GtkWidget *reset_btn = gtk_button_new_with_label("Reset All");
    gtk_widget_set_valign(reset_btn, GTK_ALIGN_CENTER);
    gtk_widget_add_css_class(reset_btn, "destructive-action");
    g_signal_connect(reset_btn, "clicked", G_CALLBACK(on_reset_tweaks_clicked), view);
    adw_action_row_add_suffix(ADW_ACTION_ROW(reset_row), reset_btn);
    adw_preferences_group_add(reboot, reset_row);

    /* Output card */
    GtkWidget *out_header = gtk_label_new("Last Action Output");
    gtk_widget_add_css_class(out_header, "heading");
    gtk_label_set_xalign(GTK_LABEL(out_header), 0.0);
    gtk_box_append(GTK_BOX(view->content_box), out_header);

    GtkWidget *out_scrolled = gtk_scrolled_window_new();
    gtk_widget_set_size_request(out_scrolled, -1, 180);
    gtk_widget_add_css_class(out_scrolled, "card");
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(out_scrolled), GTK_POLICY_AUTOMATIC, GTK_POLICY_AUTOMATIC);
    GtkWidget *out_view = gtk_text_view_new();
    gtk_widget_add_css_class(out_view, "monospace");
    gtk_widget_add_css_class(out_view, "debug-output");
    gtk_text_view_set_editable(GTK_TEXT_VIEW(out_view), FALSE);
    gtk_text_view_set_cursor_visible(GTK_TEXT_VIEW(out_view), FALSE);
    gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(out_view), GTK_WRAP_WORD_CHAR);
    view->output_buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(out_view));
    gtk_text_buffer_set_text(view->output_buffer, "Select a device and apply any tweak above to inspect output here.", -1);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(out_scrolled), out_view);
    gtk_box_append(GTK_BOX(view->content_box), out_scrolled);

    GtkWidget *clamp = adw_clamp_new();
    adw_clamp_set_maximum_size(ADW_CLAMP(clamp), 860);
    adw_clamp_set_tightening_threshold(ADW_CLAMP(clamp), 600);
    adw_clamp_set_child(ADW_CLAMP(clamp), view->content_box);
    gtk_box_append(GTK_BOX(outer_box), clamp);

    view->root_scrolled = gtk_scrolled_window_new();
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(view->root_scrolled), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(view->root_scrolled), outer_box);

    return view;
}

GtkWidget *experimental_get_widget(ExperimentalView *view) {
    return view ? view->root_scrolled : NULL;
}

void experimental_free(ExperimentalView *view) {
    if (!view) return;
    g_free(view->device_id);
    if (view->device_groups) g_ptr_array_free(view->device_groups, TRUE);
    g_free(view);
}
