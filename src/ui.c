/*
 * Android Debloater - GTK4 / Libadwaita Desktop UI
 *
 * Contributor guide:
 * - All UI code lives in this module. ADB subprocess logic is in src/adb.c,
 *   package DB loading/auto-fetch is in src/packages.c, and undo history is
 *   in src/undo.c.
 * - Uses modern GNOME HIG / Libadwaita 1.7+ components (AdwToolbarView,
 *   AdwWrapBox, AdwViewStack, AdwNavigationSplitView, AdwBreakpoint,
 *   AdwActionRow, AdwPreferencesGroup, AdwClamp, AdwStatusPage, AdwEntryRow,
 *   AdwToastOverlay).
 * - Always guard async callbacks against `device_generation` / `undo_generation`
 *   so switching devices or refreshing mid-request never touches freed rows.
 * - Always call adw_preferences_row_set_use_markup(..., FALSE) when inserting
 *   package titles containing '&' (e.g. "AT&T", "Movies & TV").
 */

#include "ui.h"
#include "adb.h"
#include "experimental.h"
#include "packages.h"
#include "qr.h"
#include "undo.h"

#include <adwaita.h>
#include <fcntl.h>
#include <gtk/gtk.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

typedef struct {
    PackageEntry *entry;   /* Owned metadata (resolved from packages.ini) */
    gboolean is_selected;
    gboolean is_installed_on_device;
    gchar *action_taken;   /* "uninstalled" or "disabled" when in Undo list */
    GtkWidget *check_button;
    GtkWidget *install_badge;
    GtkWidget *main_list_row;
    GtkWidget *uninstalled_list_row;
} AppItem;

typedef struct {
    gchar *category_id;
    GtkWidget *count_label;
} CategoryRowRef;

typedef struct {
    AdwApplicationWindow *window;
    GtkWidget *toast_overlay;
    GtkWidget *split_view;
    AdwNavigationPage *content_page;
    GtkWidget *content_title_label;
    GtkWidget *view_switcher_bar;
    GtkWidget *device_list_box;
    GtkWidget *app_list_box;
    GtkWidget *action_bar;
    GtkWidget *debloat_button;
    GtkWidget *mode_dropdown;
    GtkWidget *status_label;
    GtkWidget *search_entry;
    GtkWidget *installed_only_toggle;
    GtkWidget *select_all_button;
    GtkWidget *deselect_all_button;
    GtkWidget *restore_all_button;

    /* Filter chips */
    GPtrArray *filter_chip_buttons; /* GtkToggleButton* */
    gchar *active_filter_chip;      /* "all", "safe", "ads", "telemetry", ... */
    gboolean updating_chips;

    /* ADB device selection */
    GtkWidget *device_dropdown;
    GtkWidget *refresh_button;
    GtkWidget *wireless_button;
    GtkStringList *device_model;
    GtkWidget *device_status_label;

    /* Core state */
    gchar *packages_override;
    gboolean no_update;
    gchar *selected_device_id;
    gchar *selected_manufacturer_id;
    GKeyFile *packages_key_file;
    GList *app_list;                   /* AppItem* */
    GPtrArray *category_rows;          /* CategoryRowRef* */
    GHashTable *installed_packages_set;/* gchar* -> NULL */
    guint device_generation;
    guint undo_generation;
    DebloatMode debloat_mode;

    /* Undo page state */
    GList *uninstalled_app_list;       /* AppItem* */
    GtkWidget *uninstalled_list_box;

    /* Experimental tab */
    ExperimentalView *experimental_view;

    /* Debug page widgets */
    GtkWidget *debug_command_entry;
    GtkWidget *debug_run_button;
    GtkTextBuffer *debug_output_buffer;

    /* Async batch debloat state */
    gboolean is_debloating;
    GList *pending_debloat_queue;
    gint debloat_total;
    gint debloat_done;
    gint debloat_success;
    gint debloat_failed;
    GString *debloat_error_log;

    /* Wireless dialog transient status label */
    GtkWidget *wireless_status_label;
} AppState;

static AppState *app_state = NULL;

/* Forward declarations */
static void update_device_list(AppState *state);
static void update_app_list(AppState *state);
static void update_action_bar_visibility(AppState *state);
static void update_sidebar_counts(AppState *state);
static void populate_adb_devices_async(AppState *state);
static void detect_device_info_async(AppState *state);
static void query_installed_packages_async(AppState *state);
static void load_undo_state_for_device(AppState *state);
static void on_search_changed(GtkSearchEntry *entry, AppState *state);
static void start_next_debloat_item(AppState *state);
static void show_toast(AppState *state, const gchar *message);
static void refresh_app_install_badges(AppState *state);
static void add_row_to_uninstalled_list(AppState *state, AppItem *item);
static void trigger_package_update_async(AppState *state, gboolean user_initiated);

/* --- HELPERS --- */

static void app_item_free(AppItem *item) {
    if (!item) return;
    package_entry_free(item->entry);
    g_free(item->action_taken);
    g_free(item);
}

static void category_row_ref_free(CategoryRowRef *ref) {
    if (!ref) return;
    g_free(ref->category_id);
    g_free(ref);
}

static void show_toast(AppState *state, const gchar *message) {
    if (!state || !state->toast_overlay || !message) return;
    AdwToast *toast = adw_toast_new(message);
    adw_toast_overlay_add_toast(ADW_TOAST_OVERLAY(state->toast_overlay), toast);
}

static gboolean is_item_selected_and_visible(const AppItem *item) {
    return item && item->is_selected && item->main_list_row != NULL &&
           gtk_widget_get_visible(item->main_list_row);
}

static gboolean item_matches_filter_chip(const AppItem *item, const gchar *chip) {
    if (!chip || g_strcmp0(chip, "all") == 0) return TRUE;
    if (!item || !item->entry) return FALSE;
    if (g_strcmp0(chip, "safe") == 0) {
        return item->entry->risk == RISK_SAFE;
    }
    return packages_has_flag(item->entry->flags, chip);
}

static void set_debloat_controls_sensitive(AppState *state, gboolean sensitive) {
    if (state->device_dropdown) gtk_widget_set_sensitive(state->device_dropdown, sensitive);
    if (state->refresh_button) gtk_widget_set_sensitive(state->refresh_button, sensitive);
    if (state->wireless_button) gtk_widget_set_sensitive(state->wireless_button, sensitive);
    if (state->device_list_box) gtk_widget_set_sensitive(state->device_list_box, sensitive);
    if (state->app_list_box) gtk_widget_set_sensitive(state->app_list_box, sensitive);
    if (state->search_entry) gtk_widget_set_sensitive(state->search_entry, sensitive);
    if (state->installed_only_toggle) gtk_widget_set_sensitive(state->installed_only_toggle, sensitive);
    if (state->select_all_button) gtk_widget_set_sensitive(state->select_all_button, sensitive);
    if (state->deselect_all_button) gtk_widget_set_sensitive(state->deselect_all_button, sensitive);
    if (state->mode_dropdown) gtk_widget_set_sensitive(state->mode_dropdown, sensitive);
    if (state->filter_chip_buttons) {
        for (guint i = 0; i < state->filter_chip_buttons->len; i++) {
            gtk_widget_set_sensitive(GTK_WIDGET(g_ptr_array_index(state->filter_chip_buttons, i)), sensitive);
        }
    }
}

static void update_undo_restore_all_visibility(AppState *state) {
    if (!state->restore_all_button) return;
    gboolean has_items = (state->uninstalled_app_list != NULL && state->selected_device_id != NULL);
    gtk_widget_set_sensitive(state->restore_all_button, has_items);
}

static void save_undo_state_for_device(AppState *state) {
    if (!state->selected_device_id) return;
    GPtrArray *arr = g_ptr_array_new();
    for (GList *l = state->uninstalled_app_list; l != NULL; l = l->next) {
        AppItem *item = (AppItem *)l->data;
        UndoEntry *u = g_new0(UndoEntry, 1);
        u->package_name = g_strdup(item->entry ? item->entry->package_name : "");
        u->display_name = g_strdup(item->entry ? item->entry->display_name : "");
        u->action_taken = g_strdup(item->action_taken ? item->action_taken : "uninstalled");
        g_ptr_array_add(arr, u);
    }
    undo_save_for_device(state->selected_device_id, arr, NULL);
    for (guint i = 0; i < arr->len; i++) {
        undo_entry_free((UndoEntry *)g_ptr_array_index(arr, i));
    }
    g_ptr_array_free(arr, TRUE);
    update_undo_restore_all_visibility(state);
}

static void clear_uninstalled_list_ui_and_data(AppState *state) {
    state->undo_generation++;
    GtkListBoxRow *row;
    while ((row = gtk_list_box_get_row_at_index(GTK_LIST_BOX(state->uninstalled_list_box), 0))) {
        gtk_list_box_remove(GTK_LIST_BOX(state->uninstalled_list_box), GTK_WIDGET(row));
    }
    g_list_free_full(state->uninstalled_app_list, (GDestroyNotify)app_item_free);
    state->uninstalled_app_list = NULL;
    update_undo_restore_all_visibility(state);
}

static void load_undo_state_for_device(AppState *state) {
    clear_uninstalled_list_ui_and_data(state);
    if (!state->selected_device_id) return;

    GPtrArray *entries = undo_load_for_device(state->selected_device_id);
    for (guint i = 0; i < entries->len; i++) {
        UndoEntry *u = (UndoEntry *)g_ptr_array_index(entries, i);
        AppItem *item = g_new0(AppItem, 1);
        item->entry = g_new0(PackageEntry, 1);
        item->entry->package_name = g_strdup(u->package_name);
        item->entry->display_name = g_strdup(u->display_name);
        item->action_taken = g_strdup(u->action_taken);
        state->uninstalled_app_list = g_list_append(state->uninstalled_app_list, item);
        add_row_to_uninstalled_list(state, item);
    }
    g_ptr_array_free(entries, TRUE);
    update_undo_restore_all_visibility(state);
}

static void update_action_bar_visibility(AppState *state) {
    if (state->is_debloating) {
        gtk_action_bar_set_revealed(GTK_ACTION_BAR(state->action_bar), TRUE);
        gtk_widget_set_sensitive(state->debloat_button, FALSE);
        set_debloat_controls_sensitive(state, FALSE);
        return;
    }

    set_debloat_controls_sensitive(state, TRUE);

    gint selected_count = 0;
    for (GList *l = state->app_list; l != NULL; l = l->next) {
        if (is_item_selected_and_visible((AppItem *)l->data)) {
            selected_count++;
        }
    }

    if (selected_count > 0 && state->selected_device_id != NULL) {
        gtk_action_bar_set_revealed(GTK_ACTION_BAR(state->action_bar), TRUE);
        gchar *label_text = g_strdup_printf("%d selected on %s", selected_count, state->selected_device_id);
        gtk_label_set_text(GTK_LABEL(state->status_label), label_text);
        g_free(label_text);
        gtk_widget_set_sensitive(state->debloat_button, TRUE);
    } else if (state->selected_device_id == NULL) {
        gtk_action_bar_set_revealed(GTK_ACTION_BAR(state->action_bar), FALSE);
    } else {
        gtk_action_bar_set_revealed(GTK_ACTION_BAR(state->action_bar), TRUE);
        gtk_label_set_text(GTK_LABEL(state->status_label), "Select apps from the list to remove or disable.");
        gtk_widget_set_sensitive(state->debloat_button, FALSE);
    }
}

/* --- DIALOGS --- */

static void show_welcome_dialog(GtkWindow *parent) {
    AdwDialog *dialog = adw_alert_dialog_new("Welcome to Android Debloater!", NULL);
    adw_alert_dialog_add_response(ADW_ALERT_DIALOG(dialog), "ok", "Got it!");
    adw_alert_dialog_set_default_response(ADW_ALERT_DIALOG(dialog), "ok");

    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
    gtk_widget_set_margin_start(box, 12);
    gtk_widget_set_margin_end(box, 12);
    gtk_widget_set_margin_top(box, 12);
    gtk_widget_set_margin_bottom(box, 12);

    const gchar *instructions =
        "To use this tool, enable USB Debugging (or Wireless Debugging on Android 11+).\n\n"
        "1. Open Settings > About Phone.\n"
        "2. Tap Build Number 7 times to enable Developer options.\n"
        "3. Open Settings > System > Developer options.\n"
        "4. Turn on USB debugging (or Wireless debugging).\n"
        "5. Connect via USB (or click the wireless icon to pair/connect).\n"
        "6. Approve the debugging prompt on your phone.";

    GtkWidget *label = gtk_label_new(instructions);
    gtk_label_set_wrap(GTK_LABEL(label), TRUE);
    gtk_label_set_xalign(GTK_LABEL(label), 0.0);
    gtk_box_append(GTK_BOX(box), label);

    adw_alert_dialog_set_extra_child(ADW_ALERT_DIALOG(dialog), box);
    adw_alert_dialog_choose(ADW_ALERT_DIALOG(dialog), GTK_WIDGET(parent), NULL, NULL, NULL);
}

static void show_about_dialog(GtkWindow *parent) {
    AdwDialog *dialog = adw_about_dialog_new();
    adw_about_dialog_set_application_name(ADW_ABOUT_DIALOG(dialog), "Android Debloater");
    adw_about_dialog_set_version(ADW_ABOUT_DIALOG(dialog), APP_VERSION " (Libadwaita)");
    adw_about_dialog_set_developer_name(ADW_ABOUT_DIALOG(dialog), "Kushagra Karira");
    adw_about_dialog_set_copyright(ADW_ABOUT_DIALOG(dialog), "GPL-3.0 2019-2026 Kushagra Karira");
    adw_about_dialog_set_license_type(ADW_ABOUT_DIALOG(dialog), GTK_LICENSE_GPL_3_0);
    adw_about_dialog_set_comments(ADW_ABOUT_DIALOG(dialog), "A GTK4/Libadwaita & CLI tool for debloating Android devices using ADB.");
    adw_about_dialog_set_website(ADW_ABOUT_DIALOG(dialog), "https://kushagrakarira.com");
    adw_about_dialog_set_issue_url(ADW_ABOUT_DIALOG(dialog), "https://github.com/KushagraKarira/Debloat/issues");
    adw_about_dialog_add_link(ADW_ABOUT_DIALOG(dialog), "Project Link", "https://github.com/KushagraKarira/Debloat");
    adw_dialog_present(dialog, GTK_WIDGET(parent));
}

/* --- WIRELESS ADB DIALOG --- */

typedef enum {
    QR_STATE_IDLE = 0,
    QR_STATE_CHECKING_MDNS,
    QR_STATE_WAITING_PAIR,
    QR_STATE_PAIRING,
    QR_STATE_WAITING_CONNECT,
    QR_STATE_CONNECTING,
    QR_STATE_ERROR,
} WirelessQrState;

typedef struct {
    volatile gint refs;
    gboolean closed;
    AppState *state;
    GtkWidget *pair_stack;
    GtkWidget *pair_addr;
    GtkWidget *pair_code;
    GtkWidget *connect_addr;
    GtkWidget *status_label;
    GtkWidget *pair_button;
    GtkWidget *connect_button;
    GtkWidget *qr_area;
    GtkWidget *qr_status_label;
    GtkWidget *qr_regen_button;

    /* QR pairing state */
    QrCode qr;
    gboolean qr_valid;
    gchar *qr_service;
    gchar *qr_password;
    gchar *last_host;
    WirelessQrState qr_state;
    guint poll_timer_id;
    guint mdns_gen;
    guint pair_poll_ticks;
    guint connect_poll_ticks;
    gboolean mdns_in_flight;
} WirelessDialogCtx;

static WirelessDialogCtx *wireless_ctx_ref(WirelessDialogCtx *ctx) {
    g_atomic_int_inc(&ctx->refs);
    return ctx;
}

static void wireless_ctx_unref(WirelessDialogCtx *ctx) {
    if (g_atomic_int_dec_and_test(&ctx->refs)) {
        g_free(ctx->qr_service);
        g_free(ctx->qr_password);
        g_free(ctx->last_host);
        g_free(ctx);
    }
}

static void wireless_stop_mdns_poll(WirelessDialogCtx *ctx) {
    ctx->mdns_gen++;
    if (ctx->poll_timer_id != 0) {
        guint id = ctx->poll_timer_id;
        ctx->poll_timer_id = 0;
        g_source_remove(id);
    }
}

static void wireless_set_qr_status(WirelessDialogCtx *ctx, const gchar *text) {
    if (!ctx->closed && ctx->qr_status_label) {
        gtk_label_set_text(GTK_LABEL(ctx->qr_status_label), text);
    }
}

static void wireless_set_status(WirelessDialogCtx *ctx, const gchar *text) {
    if (!ctx->closed && ctx->status_label) {
        gtk_label_set_text(GTK_LABEL(ctx->status_label), text);
    }
}

/* Prefills connect_addr with "<host>:" and moves focus to the port position,
 * unless the user already typed a port for that exact same host. */
static void wireless_prefill_connect_host(WirelessDialogCtx *ctx, const gchar *addr, gboolean grab_focus) {
    gchar *host = adb_extract_host(addr);
    if (!host) return;

    g_free(ctx->last_host);
    ctx->last_host = g_strdup(host);

    if (!ctx->closed && ctx->connect_addr) {
        gchar *cur = g_strstrip(g_strdup(gtk_editable_get_text(GTK_EDITABLE(ctx->connect_addr))));
        gchar *cur_host = adb_extract_host(cur);
        gsize cur_len = strlen(cur);
        gsize host_len = strlen(host);
        gboolean same_host_with_port =
            (cur_host && g_strcmp0(cur_host, host) == 0 &&
             cur_len > host_len + 1 && cur[host_len] == ':');

        if (!same_host_with_port) {
            gchar *prefill = g_strdup_printf("%s:", host);
            gtk_editable_set_text(GTK_EDITABLE(ctx->connect_addr), prefill);
            g_free(prefill);
        }
        if (grab_focus) {
            gtk_widget_grab_focus(ctx->connect_addr);
            gtk_editable_set_position(GTK_EDITABLE(ctx->connect_addr), -1);
        }
        g_free(cur_host);
        g_free(cur);
    }
    g_free(host);
}

static void wireless_random_bytes(uint8_t *buf, size_t len) {
    int fd = open("/dev/urandom", O_RDONLY);
    if (fd >= 0) {
        size_t got = 0;
        while (got < len) {
            ssize_t r = read(fd, buf + got, len - got);
            if (r <= 0) break;
            got += (size_t)r;
        }
        close(fd);
        if (got == len) return;
    }
    for (size_t i = 0; i < len; i++) {
        buf[i] = (uint8_t)(g_random_int() & 0xFF);
    }
}

static void wireless_generate_qr(WirelessDialogCtx *ctx) {
    static const char ALNUM[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789";
    uint8_t svc_bytes[4];
    wireless_random_bytes(svc_bytes, sizeof(svc_bytes));

    g_free(ctx->qr_service);
    ctx->qr_service = g_strdup_printf(
        "studio-%02x%02x%02x%02x",
        svc_bytes[0], svc_bytes[1], svc_bytes[2], svc_bytes[3]
    );

    char pass[13];
    size_t pos = 0;
    while (pos < 12) {
        uint8_t b = 0;
        wireless_random_bytes(&b, 1);
        /* Rejection-sample to avoid modulo bias (62 * 4 = 248). */
        if (b < 248) pass[pos++] = ALNUM[b % 62];
    }
    pass[12] = '\0';

    g_free(ctx->qr_password);
    ctx->qr_password = g_strdup(pass);

    gchar *payload = g_strdup_printf("WIFI:T:ADB;S:%s;P:%s;;", ctx->qr_service, ctx->qr_password);
    ctx->qr_valid = qr_encode((const uint8_t *)payload, strlen(payload), &ctx->qr);
    g_free(payload);

    if (!ctx->closed && ctx->qr_area) {
        gtk_widget_queue_draw(ctx->qr_area);
    }
}

static void draw_qr_code(GtkDrawingArea *area, cairo_t *cr, int width, int height, gpointer user_data) {
    (void)area;
    WirelessDialogCtx *ctx = (WirelessDialogCtx *)user_data;

    /* Always paint a solid white background so cameras scan reliably in dark themes. */
    cairo_set_source_rgb(cr, 1.0, 1.0, 1.0);
    cairo_paint(cr);

    if (!ctx || !ctx->qr_valid || ctx->qr.size <= 0) return;

    const int quiet = 4;
    const int total = ctx->qr.size + quiet * 2;
    const int min_dim = (width < height) ? width : height;
    const int mod_px = (min_dim / total) > 0 ? (min_dim / total) : 1;
    const int draw_size = total * mod_px;
    const int ox = (width - draw_size) / 2;
    const int oy = (height - draw_size) / 2;

    cairo_set_source_rgb(cr, 0.0, 0.0, 0.0);
    for (int y = 0; y < ctx->qr.size; y++) {
        for (int x = 0; x < ctx->qr.size; x++) {
            if (qr_get_module(&ctx->qr, x, y)) {
                cairo_rectangle(
                    cr,
                    ox + (x + quiet) * mod_px,
                    oy + (y + quiet) * mod_px,
                    mod_px,
                    mod_px
                );
            }
        }
    }
    cairo_fill(cr);
}

static gboolean on_wireless_mdns_poll_tick(gpointer user_data);
static void wireless_start_mdns_poll(WirelessDialogCtx *ctx, WirelessQrState state);

static void on_wireless_dialog_closed(AdwDialog *dialog, gpointer user_data) {
    (void)dialog;
    WirelessDialogCtx *ctx = (WirelessDialogCtx *)user_data;
    ctx->closed = TRUE;
    wireless_stop_mdns_poll(ctx);
    ctx->pair_stack = NULL;
    ctx->pair_addr = NULL;
    ctx->pair_code = NULL;
    ctx->connect_addr = NULL;
    ctx->status_label = NULL;
    ctx->pair_button = NULL;
    ctx->connect_button = NULL;
    ctx->qr_area = NULL;
    ctx->qr_status_label = NULL;
    ctx->qr_regen_button = NULL;
    wireless_ctx_unref(ctx);
}

typedef struct {
    WirelessDialogCtx *ctx;
    gchar *addr;
    guint gen;
    gboolean from_qr;
} WirelessOpCtx;

static void wireless_op_ctx_free(WirelessOpCtx *op) {
    if (!op) return;
    g_free(op->addr);
    wireless_ctx_unref(op->ctx);
    g_free(op);
}

static void on_wireless_connect_done(GObject *source, GAsyncResult *res, gpointer user_data) {
    WirelessOpCtx *op = (WirelessOpCtx *)user_data;
    WirelessDialogCtx *ctx = op->ctx;
    gchar *stdout_str = NULL;
    gchar *stderr_str = NULL;
    gint exit_status = 0;
    GError *error = NULL;

    gboolean ran = adb_parse_async_result(source, res, &exit_status, &stdout_str, &stderr_str, &error);
    if (ran && WIFEXITED(exit_status) && WEXITSTATUS(exit_status) == 0 &&
        (!stdout_str || strstr(stdout_str, "failed") == NULL)) {
        gchar *msg = g_strdup_printf("%s", g_strstrip(stdout_str ? stdout_str : "Connected"));
        wireless_set_status(ctx, msg);
        if (op->from_qr) {
            ctx->qr_state = QR_STATE_IDLE;
            wireless_set_qr_status(ctx, "Paired and connected! You can close this dialog.");
        }
        show_toast(ctx->state, msg);
        g_free(msg);
        populate_adb_devices_async(ctx->state);
    } else {
        const gchar *err = error ? error->message :
                           ((stderr_str && *g_strstrip(stderr_str)) ? stderr_str :
                            (stdout_str && *g_strstrip(stdout_str) ? stdout_str : "connect failed"));
        gchar *msg = g_strdup_printf("Connect failed: %s", err);
        wireless_set_status(ctx, msg);
        if (op->from_qr) {
            ctx->qr_state = QR_STATE_ERROR;
            wireless_set_qr_status(ctx, "Paired, but auto-connect failed. Verify the port below and press Connect.");
        }
        g_free(msg);
    }
    if (!ctx->closed && ctx->connect_button) {
        gtk_widget_set_sensitive(ctx->connect_button, TRUE);
    }

    if (error) g_error_free(error);
    g_free(stdout_str);
    g_free(stderr_str);
    wireless_op_ctx_free(op);
}

static void on_wireless_pair_done(GObject *source, GAsyncResult *res, gpointer user_data) {
    WirelessOpCtx *op = (WirelessOpCtx *)user_data;
    WirelessDialogCtx *ctx = op->ctx;
    gchar *stdout_str = NULL;
    gchar *stderr_str = NULL;
    gint exit_status = 0;
    GError *error = NULL;

    gboolean ran = adb_parse_async_result(source, res, &exit_status, &stdout_str, &stderr_str, &error);
    if (ran && WIFEXITED(exit_status) && WEXITSTATUS(exit_status) == 0) {
        gchar *msg = g_strdup_printf("Paired: %s", g_strstrip(stdout_str ? stdout_str : "Success"));
        if (!ctx->closed) {
            wireless_prefill_connect_host(ctx, op->addr, !op->from_qr);
            if (op->from_qr) {
                wireless_set_status(ctx, msg);
                wireless_set_qr_status(ctx, "Paired! Looking for wireless connect port...");
                ctx->connect_poll_ticks = 0;
                wireless_start_mdns_poll(ctx, QR_STATE_WAITING_CONNECT);
            } else {
                gchar *hint = g_strdup_printf("%s — enter the connect port below and press Enter.", msg);
                wireless_set_status(ctx, hint);
                g_free(hint);
            }
        }
        g_free(msg);
    } else {
        const gchar *err = error ? error->message :
                           ((stderr_str && *g_strstrip(stderr_str)) ? stderr_str :
                            (stdout_str && *g_strstrip(stdout_str) ? stdout_str : "pairing failed"));
        gchar *msg = g_strdup_printf("Pair failed: %s", err);
        wireless_set_status(ctx, msg);
        if (op->from_qr) {
            ctx->qr_state = QR_STATE_ERROR;
            wireless_set_qr_status(ctx, "QR pairing failed. Tap New QR to try again.");
        }
        g_free(msg);
    }
    if (!ctx->closed && ctx->pair_button && !op->from_qr) {
        gtk_widget_set_sensitive(ctx->pair_button, TRUE);
    }

    if (error) g_error_free(error);
    g_free(stdout_str);
    g_free(stderr_str);
    wireless_op_ctx_free(op);
}

static gboolean mdns_instance_matches(const gchar *instance, const gchar *expected) {
    if (!instance || !expected || *expected == '\0') return FALSE;
    if (g_strcmp0(instance, expected) == 0) return TRUE;
    gsize elen = strlen(expected);
    return (g_str_has_prefix(instance, expected) && instance[elen] == '.');
}

static void on_wireless_mdns_services_done(GObject *source, GAsyncResult *res, gpointer user_data) {
    WirelessOpCtx *op = (WirelessOpCtx *)user_data;
    WirelessDialogCtx *ctx = op->ctx;
    ctx->mdns_in_flight = FALSE;

    gchar *stdout_str = NULL;
    gchar *stderr_str = NULL;
    gint exit_status = 0;
    GError *error = NULL;
    gboolean ran = adb_parse_async_result(source, res, &exit_status, &stdout_str, &stderr_str, &error);

    if (!ctx->closed && op->gen == ctx->mdns_gen && ran &&
        WIFEXITED(exit_status) && WEXITSTATUS(exit_status) == 0 && stdout_str) {
        if (ctx->qr_state == QR_STATE_WAITING_PAIR && ctx->qr_service && ctx->qr_password) {
            GPtrArray *svcs = adb_parse_mdns_services_output(stdout_str, "_adb-tls-pairing._tcp");
            gchar *best_addr = NULL;
            for (guint i = 0; i < svcs->len; i++) {
                AdbMdnsService *s = g_ptr_array_index(svcs, i);
                if (!mdns_instance_matches(s->instance, ctx->qr_service)) continue;
                /* Prefer IPv4 (non-bracketed) over IPv6 link-local when both are advertised. */
                if (!best_addr || (best_addr[0] == '[' && s->address[0] != '[')) {
                    g_free(best_addr);
                    best_addr = g_strdup(s->address);
                }
            }
            g_ptr_array_free(svcs, TRUE);

            if (best_addr) {
                wireless_stop_mdns_poll(ctx);
                ctx->qr_state = QR_STATE_PAIRING;
                gchar *msg = g_strdup_printf("Found %s — pairing...", best_addr);
                wireless_set_qr_status(ctx, msg);
                wireless_set_status(ctx, msg);
                g_free(msg);

                WirelessOpCtx *pair_op = g_new0(WirelessOpCtx, 1);
                pair_op->ctx = wireless_ctx_ref(ctx);
                pair_op->addr = best_addr;
                pair_op->from_qr = TRUE;
                adb_pair_async(pair_op->addr, ctx->qr_password, on_wireless_pair_done, pair_op);
            }
        } else if (ctx->qr_state == QR_STATE_WAITING_CONNECT && ctx->last_host) {
            GPtrArray *svcs = adb_parse_mdns_services_output(stdout_str, "_adb-tls-connect._tcp");
            gchar *best_addr = NULL;
            for (guint i = 0; i < svcs->len; i++) {
                AdbMdnsService *s = g_ptr_array_index(svcs, i);
                gchar *h = adb_extract_host(s->address);
                if (h && g_strcmp0(h, ctx->last_host) == 0) {
                    if (!best_addr || (best_addr[0] == '[' && s->address[0] != '[')) {
                        g_free(best_addr);
                        best_addr = g_strdup(s->address);
                    }
                }
                g_free(h);
            }
            g_ptr_array_free(svcs, TRUE);

            if (best_addr) {
                wireless_stop_mdns_poll(ctx);
                ctx->qr_state = QR_STATE_CONNECTING;
                if (ctx->connect_addr) {
                    gtk_editable_set_text(GTK_EDITABLE(ctx->connect_addr), best_addr);
                }
                if (ctx->connect_button) {
                    gtk_widget_set_sensitive(ctx->connect_button, FALSE);
                }
                gchar *msg = g_strdup_printf("Connecting to %s...", best_addr);
                wireless_set_qr_status(ctx, msg);
                wireless_set_status(ctx, msg);
                g_free(msg);

                WirelessOpCtx *conn_op = g_new0(WirelessOpCtx, 1);
                conn_op->ctx = wireless_ctx_ref(ctx);
                conn_op->addr = best_addr;
                conn_op->from_qr = TRUE;
                adb_connect_async(conn_op->addr, on_wireless_connect_done, conn_op);
            }
        }
    }

    if (error) g_error_free(error);
    g_free(stdout_str);
    g_free(stderr_str);
    wireless_op_ctx_free(op);
}

static gboolean on_wireless_mdns_poll_tick(gpointer user_data) {
    WirelessDialogCtx *ctx = (WirelessDialogCtx *)user_data;
    if (ctx->closed) {
        ctx->poll_timer_id = 0;
        return G_SOURCE_REMOVE;
    }
    if (ctx->qr_state != QR_STATE_WAITING_PAIR && ctx->qr_state != QR_STATE_WAITING_CONNECT) {
        ctx->poll_timer_id = 0;
        return G_SOURCE_REMOVE;
    }

    if (ctx->qr_state == QR_STATE_WAITING_PAIR) {
        ctx->pair_poll_ticks++;
        if (ctx->pair_poll_ticks > 40) {
            /* ~60s timeout: stop polling and show actionable troubleshooting hints. */
            ctx->mdns_gen++;
            ctx->poll_timer_id = 0;
            ctx->qr_state = QR_STATE_ERROR;
            wireless_set_qr_status(
                ctx,
                "Timed out waiting for phone pairing broadcast. Check same Wi-Fi, "
                "UDP 5353 firewall, or router multicast/AP isolation — tap New QR "
                "or use the Code tab."
            );
            return G_SOURCE_REMOVE;
        }
    } else if (ctx->qr_state == QR_STATE_WAITING_CONNECT) {
        ctx->connect_poll_ticks++;
        if (ctx->connect_poll_ticks > 10) {
            /* ~15s timeout: leave "<host>:" prefilled so user only types the port. */
            ctx->poll_timer_id = 0;
            ctx->qr_state = QR_STATE_IDLE;
            gchar *msg = g_strdup_printf(
                "Paired! Type the connect port after %s: below and press Enter.",
                ctx->last_host ? ctx->last_host : "<ip>"
            );
            wireless_set_qr_status(ctx, msg);
            wireless_set_status(ctx, msg);
            g_free(msg);
            if (ctx->connect_addr) {
                gtk_widget_grab_focus(ctx->connect_addr);
                gtk_editable_set_position(GTK_EDITABLE(ctx->connect_addr), -1);
            }
            return G_SOURCE_REMOVE;
        }
    }

    if (!ctx->mdns_in_flight) {
        ctx->mdns_in_flight = TRUE;
        WirelessOpCtx *op = g_new0(WirelessOpCtx, 1);
        op->ctx = wireless_ctx_ref(ctx);
        op->gen = ctx->mdns_gen;
        adb_mdns_services_async(on_wireless_mdns_services_done, op);
    }
    return G_SOURCE_CONTINUE;
}

static void wireless_start_mdns_poll(WirelessDialogCtx *ctx, WirelessQrState state) {
    wireless_stop_mdns_poll(ctx);
    ctx->qr_state = state;
    if (state == QR_STATE_WAITING_PAIR) {
        ctx->pair_poll_ticks = 0;
    } else if (state == QR_STATE_WAITING_CONNECT) {
        ctx->connect_poll_ticks = 0;
    }
    /* Trigger an immediate check before starting the periodic timer. */
    if (!ctx->mdns_in_flight) {
        ctx->mdns_in_flight = TRUE;
        WirelessOpCtx *op = g_new0(WirelessOpCtx, 1);
        op->ctx = wireless_ctx_ref(ctx);
        op->gen = ctx->mdns_gen;
        adb_mdns_services_async(on_wireless_mdns_services_done, op);
    }
    ctx->poll_timer_id = g_timeout_add_full(
        G_PRIORITY_DEFAULT, 1500,
        on_wireless_mdns_poll_tick,
        wireless_ctx_ref(ctx),
        (GDestroyNotify)wireless_ctx_unref
    );
}

static void on_wireless_mdns_check_done(GObject *source, GAsyncResult *res, gpointer user_data) {
    WirelessOpCtx *op = (WirelessOpCtx *)user_data;
    WirelessDialogCtx *ctx = op->ctx;
    gchar *stdout_str = NULL;
    gchar *stderr_str = NULL;
    gint exit_status = 0;
    GError *error = NULL;
    gboolean ran = adb_parse_async_result(source, res, &exit_status, &stdout_str, &stderr_str, &error);

    if (!ctx->closed && op->gen == ctx->mdns_gen && ctx->qr_state == QR_STATE_CHECKING_MDNS) {
        gboolean has_daemon = FALSE;
        if (stdout_str) {
            gchar *lower = g_ascii_strdown(stdout_str, -1);
            has_daemon = (strstr(lower, "mdns daemon version") != NULL) &&
                         (strstr(lower, "unavailable") == NULL) &&
                         (strstr(lower, "error") == NULL);
            g_free(lower);
        }
        gboolean ok = ran && WIFEXITED(exit_status) && WEXITSTATUS(exit_status) == 0 && has_daemon;
        if (!ok) {
            ctx->qr_state = QR_STATE_ERROR;
            const gchar *trimmed = stdout_str ? g_strstrip(stdout_str) : "";
            if (*trimmed == '\0') {
                wireless_set_qr_status(
                    ctx,
                    "ADB mDNS is not running (some distro adb builds omit it). "
                    "Install Google platform-tools or use the Code tab instead."
                );
            } else {
                wireless_set_qr_status(
                    ctx,
                    "ADB mDNS is unavailable on this system. "
                    "Install Google platform-tools or use the Code tab instead."
                );
            }
        } else {
            gchar *msg = g_strdup_printf(
                "Waiting for scan (%s) on Wireless debugging > Pair device with QR code...",
                ctx->qr_service ? ctx->qr_service : "QR"
            );
            wireless_set_qr_status(ctx, msg);
            g_free(msg);
            wireless_start_mdns_poll(ctx, QR_STATE_WAITING_PAIR);
        }
    }

    if (error) g_error_free(error);
    g_free(stdout_str);
    g_free(stderr_str);
    wireless_op_ctx_free(op);
}

static void wireless_begin_qr_pairing(WirelessDialogCtx *ctx, gboolean regenerate) {
    if (ctx->closed) return;
    wireless_stop_mdns_poll(ctx);
    if (regenerate || !ctx->qr_valid) {
        wireless_generate_qr(ctx);
    }
    if (!ctx->qr_valid) {
        ctx->qr_state = QR_STATE_ERROR;
        wireless_set_qr_status(ctx, "Failed to generate QR code. Use Pairing Code instead.");
        return;
    }
    ctx->qr_state = QR_STATE_CHECKING_MDNS;
    wireless_set_qr_status(ctx, "Checking ADB mDNS discovery...");

    WirelessOpCtx *op = g_new0(WirelessOpCtx, 1);
    op->ctx = wireless_ctx_ref(ctx);
    op->gen = ctx->mdns_gen;
    adb_mdns_check_async(on_wireless_mdns_check_done, op);
}

static void on_wireless_qr_regen_clicked(GtkButton *button, gpointer user_data) {
    (void)button;
    WirelessDialogCtx *ctx = (WirelessDialogCtx *)user_data;
    wireless_begin_qr_pairing(ctx, TRUE);
}

static void on_wireless_stack_page_changed(GObject *obj, GParamSpec *pspec, gpointer user_data) {
    (void)pspec;
    WirelessDialogCtx *ctx = (WirelessDialogCtx *)user_data;
    if (ctx->closed) return;
    const gchar *page = gtk_stack_get_visible_child_name(GTK_STACK(obj));
    if (g_strcmp0(page, "qr") == 0) {
        if (ctx->qr_state == QR_STATE_IDLE || ctx->qr_state == QR_STATE_ERROR) {
            wireless_begin_qr_pairing(ctx, FALSE);
        }
    } else {
        if (ctx->qr_state == QR_STATE_CHECKING_MDNS ||
            ctx->qr_state == QR_STATE_WAITING_PAIR ||
            ctx->qr_state == QR_STATE_WAITING_CONNECT) {
            wireless_stop_mdns_poll(ctx);
            ctx->qr_state = QR_STATE_IDLE;
        }
    }
}

static void wireless_trigger_pair(WirelessDialogCtx *ctx) {
    if (ctx->closed) return;
    gchar *addr = g_strstrip(g_strdup(gtk_editable_get_text(GTK_EDITABLE(ctx->pair_addr))));
    gchar *code = g_strstrip(g_strdup(gtk_editable_get_text(GTK_EDITABLE(ctx->pair_code))));
    if (*addr == '\0' || *code == '\0') {
        wireless_set_status(ctx, "Enter both pairing IP:Port and 6-digit code.");
        g_free(addr);
        g_free(code);
        return;
    }
    gtk_widget_set_sensitive(ctx->pair_button, FALSE);
    wireless_set_status(ctx, "Pairing...");

    WirelessOpCtx *op = g_new0(WirelessOpCtx, 1);
    op->ctx = wireless_ctx_ref(ctx);
    op->addr = addr;
    op->from_qr = FALSE;
    adb_pair_async(op->addr, code, on_wireless_pair_done, op);
    g_free(code);
}

static void on_wireless_pair_clicked(GtkButton *button, gpointer user_data) {
    (void)button;
    wireless_trigger_pair((WirelessDialogCtx *)user_data);
}

static void on_wireless_pair_entry_activated(AdwEntryRow *entry, gpointer user_data) {
    (void)entry;
    wireless_trigger_pair((WirelessDialogCtx *)user_data);
}

static void wireless_trigger_connect(WirelessDialogCtx *ctx) {
    if (ctx->closed) return;
    gchar *addr = g_strstrip(g_strdup(gtk_editable_get_text(GTK_EDITABLE(ctx->connect_addr))));
    if (*addr == '\0') {
        wireless_set_status(ctx, "Enter the device IP:Port shown under Wireless debugging.");
        g_free(addr);
        return;
    }
    gsize len = strlen(addr);
    if (addr[len - 1] == ':') {
        gchar *msg = g_strdup_printf("Enter the connect port after %s", addr);
        wireless_set_status(ctx, msg);
        g_free(msg);
        gtk_widget_grab_focus(ctx->connect_addr);
        gtk_editable_set_position(GTK_EDITABLE(ctx->connect_addr), -1);
        g_free(addr);
        return;
    }

    gtk_widget_set_sensitive(ctx->connect_button, FALSE);
    wireless_set_status(ctx, "Connecting...");

    WirelessOpCtx *op = g_new0(WirelessOpCtx, 1);
    op->ctx = wireless_ctx_ref(ctx);
    op->addr = addr;
    op->from_qr = FALSE;
    adb_connect_async(op->addr, on_wireless_connect_done, op);
}

static void on_wireless_connect_clicked(GtkButton *button, gpointer user_data) {
    (void)button;
    wireless_trigger_connect((WirelessDialogCtx *)user_data);
}

static void on_wireless_connect_entry_activated(AdwEntryRow *entry, gpointer user_data) {
    (void)entry;
    wireless_trigger_connect((WirelessDialogCtx *)user_data);
}

static void show_wireless_adb_dialog(AppState *state) {
    AdwDialog *dialog = adw_dialog_new();
    adw_dialog_set_title(dialog, "Wireless ADB");
    adw_dialog_set_content_width(dialog, 460);

    GtkWidget *toolbar = adw_toolbar_view_new();
    GtkWidget *hb = adw_header_bar_new();
    adw_toolbar_view_add_top_bar(ADW_TOOLBAR_VIEW(toolbar), hb);

    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 16);
    gtk_widget_set_margin_start(box, 18);
    gtk_widget_set_margin_end(box, 18);
    gtk_widget_set_margin_top(box, 16);
    gtk_widget_set_margin_bottom(box, 18);

    WirelessDialogCtx *ctx = g_new0(WirelessDialogCtx, 1);
    ctx->refs = 1;
    ctx->state = state;
    g_signal_connect(dialog, "closed", G_CALLBACK(on_wireless_dialog_closed), ctx);

    /* 1. Pair Device (Code or QR) */
    GtkWidget *pair_group = adw_preferences_group_new();
    adw_preferences_group_set_title(ADW_PREFERENCES_GROUP(pair_group), "1. Pair Device (First Time, Android 11+)");
    adw_preferences_group_set_description(
        ADW_PREFERENCES_GROUP(pair_group),
        "Open Developer options > Wireless debugging to pair with a code or QR."
    );

    ctx->pair_stack = gtk_stack_new();
    gtk_stack_set_vhomogeneous(GTK_STACK(ctx->pair_stack), FALSE);
    gtk_stack_set_transition_type(GTK_STACK(ctx->pair_stack), GTK_STACK_TRANSITION_TYPE_CROSSFADE);

    GtkWidget *switcher = gtk_stack_switcher_new();
    gtk_stack_switcher_set_stack(GTK_STACK_SWITCHER(switcher), GTK_STACK(ctx->pair_stack));
    gtk_widget_set_valign(switcher, GTK_ALIGN_CENTER);
    adw_preferences_group_set_header_suffix(ADW_PREFERENCES_GROUP(pair_group), switcher);

    /* Code pairing page */
    GtkWidget *code_list = gtk_list_box_new();
    gtk_list_box_set_selection_mode(GTK_LIST_BOX(code_list), GTK_SELECTION_NONE);
    gtk_widget_add_css_class(code_list, "boxed-list");

    ctx->pair_addr = adw_entry_row_new();
    adw_preferences_row_set_title(ADW_PREFERENCES_ROW(ctx->pair_addr), "Pairing IP:Port (e.g. 192.168.1.10:37123)");
    gtk_list_box_append(GTK_LIST_BOX(code_list), ctx->pair_addr);

    ctx->pair_code = adw_entry_row_new();
    adw_preferences_row_set_title(ADW_PREFERENCES_ROW(ctx->pair_code), "6-Digit Pairing Code");
    ctx->pair_button = gtk_button_new_with_label("Pair");
    gtk_widget_set_valign(ctx->pair_button, GTK_ALIGN_CENTER);
    g_signal_connect(ctx->pair_button, "clicked", G_CALLBACK(on_wireless_pair_clicked), ctx);
    g_signal_connect(ctx->pair_code, "entry-activated", G_CALLBACK(on_wireless_pair_entry_activated), ctx);
    adw_entry_row_add_suffix(ADW_ENTRY_ROW(ctx->pair_code), ctx->pair_button);
    gtk_list_box_append(GTK_LIST_BOX(code_list), ctx->pair_code);
    gtk_stack_add_titled(GTK_STACK(ctx->pair_stack), code_list, "code", "Code");

    /* QR pairing page */
    GtkWidget *qr_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
    gtk_widget_set_halign(qr_box, GTK_ALIGN_CENTER);
    gtk_widget_set_margin_top(qr_box, 4);
    gtk_widget_set_margin_bottom(qr_box, 4);

    GtkWidget *qr_frame = gtk_frame_new(NULL);
    gtk_widget_set_halign(qr_frame, GTK_ALIGN_CENTER);
    ctx->qr_area = gtk_drawing_area_new();
    gtk_widget_set_size_request(ctx->qr_area, 220, 220);
    gtk_drawing_area_set_draw_func(
        GTK_DRAWING_AREA(ctx->qr_area),
        draw_qr_code,
        wireless_ctx_ref(ctx),
        (GDestroyNotify)wireless_ctx_unref
    );
    gtk_frame_set_child(GTK_FRAME(qr_frame), ctx->qr_area);
    gtk_box_append(GTK_BOX(qr_box), qr_frame);

    ctx->qr_status_label = gtk_label_new("Checking ADB mDNS discovery...");
    gtk_label_set_wrap(GTK_LABEL(ctx->qr_status_label), TRUE);
    gtk_label_set_justify(GTK_LABEL(ctx->qr_status_label), GTK_JUSTIFY_CENTER);
    gtk_widget_add_css_class(ctx->qr_status_label, "caption");
    gtk_widget_add_css_class(ctx->qr_status_label, "dim-label");
    gtk_box_append(GTK_BOX(qr_box), ctx->qr_status_label);

    ctx->qr_regen_button = gtk_button_new_with_label("New QR");
    gtk_widget_set_halign(ctx->qr_regen_button, GTK_ALIGN_CENTER);
    g_signal_connect(ctx->qr_regen_button, "clicked", G_CALLBACK(on_wireless_qr_regen_clicked), ctx);
    gtk_box_append(GTK_BOX(qr_box), ctx->qr_regen_button);

    gtk_stack_add_titled(GTK_STACK(ctx->pair_stack), qr_box, "qr", "QR Code");
    g_signal_connect(ctx->pair_stack, "notify::visible-child-name", G_CALLBACK(on_wireless_stack_page_changed), ctx);

    adw_preferences_group_add(ADW_PREFERENCES_GROUP(pair_group), ctx->pair_stack);
    gtk_box_append(GTK_BOX(box), pair_group);

    /* 2. Connect Device */
    GtkWidget *conn_group = adw_preferences_group_new();
    adw_preferences_group_set_title(ADW_PREFERENCES_GROUP(conn_group), "2. Connect Device");
    adw_preferences_group_set_description(
        ADW_PREFERENCES_GROUP(conn_group),
        "After pairing, the IP is reused here — just enter the connect port."
    );
    ctx->connect_addr = adw_entry_row_new();
    adw_preferences_row_set_title(ADW_PREFERENCES_ROW(ctx->connect_addr), "Device IP:Port (e.g. 192.168.1.10:41235)");
    ctx->connect_button = gtk_button_new_with_label("Connect");
    gtk_widget_set_valign(ctx->connect_button, GTK_ALIGN_CENTER);
    gtk_widget_add_css_class(ctx->connect_button, "suggested-action");
    g_signal_connect(ctx->connect_button, "clicked", G_CALLBACK(on_wireless_connect_clicked), ctx);
    g_signal_connect(ctx->connect_addr, "entry-activated", G_CALLBACK(on_wireless_connect_entry_activated), ctx);
    adw_entry_row_add_suffix(ADW_ENTRY_ROW(ctx->connect_addr), ctx->connect_button);
    adw_preferences_group_add(ADW_PREFERENCES_GROUP(conn_group), ctx->connect_addr);
    gtk_box_append(GTK_BOX(box), conn_group);

    ctx->status_label = gtk_label_new("Enter details above or switch to QR Code to pair over Wi-Fi.");
    gtk_label_set_wrap(GTK_LABEL(ctx->status_label), TRUE);
    gtk_label_set_xalign(GTK_LABEL(ctx->status_label), 0.0);
    gtk_widget_add_css_class(ctx->status_label, "caption");
    gtk_widget_add_css_class(ctx->status_label, "dim-label");
    gtk_box_append(GTK_BOX(box), ctx->status_label);

    GtkWidget *scrolled = gtk_scrolled_window_new();
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scrolled), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_scrolled_window_set_propagate_natural_height(GTK_SCROLLED_WINDOW(scrolled), TRUE);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scrolled), box);

    adw_toolbar_view_set_content(ADW_TOOLBAR_VIEW(toolbar), scrolled);
    adw_dialog_set_child(dialog, toolbar);
    adw_dialog_present(dialog, GTK_WIDGET(state->window));
}

/* --- PACKAGE AUTO-FETCH --- */

typedef struct {
    AppState *state;
    gboolean user_initiated;
} UpdateFetchCtx;

static void on_packages_fetch_done(GObject *source, GAsyncResult *res, gpointer user_data) {
    (void)source;
    UpdateFetchCtx *ctx = (UpdateFetchCtx *)user_data;
    AppState *state = ctx->state;
    gboolean user_initiated = ctx->user_initiated;
    g_free(ctx);

    guint count = 0;
    GError *error = NULL;
    GKeyFile *new_kf = packages_fetch_latest_finish(res, &count, &error);

    if (new_kf) {
        if (!state->is_debloating) {
            if (state->packages_key_file) g_key_file_free(state->packages_key_file);
            state->packages_key_file = new_kf;
            update_device_list(state);
            update_app_list(state);
            gchar *msg = g_strdup_printf("Package list updated (%u packages)", count);
            show_toast(state, msg);
            g_free(msg);
        } else {
            g_key_file_free(new_kf);
        }
    } else if (user_initiated) {
        gchar *msg = g_strdup_printf(
            "Update failed: %s",
            (error && error->message) ? error->message : "network unavailable"
        );
        show_toast(state, msg);
        g_free(msg);
    }

    if (error) g_error_free(error);
}

static void trigger_package_update_async(AppState *state, gboolean user_initiated) {
    if (user_initiated) {
        show_toast(state, "Checking for latest package definitions...");
    }
    UpdateFetchCtx *ctx = g_new0(UpdateFetchCtx, 1);
    ctx->state = state;
    ctx->user_initiated = user_initiated;
    packages_fetch_latest_async(on_packages_fetch_done, ctx);
}

/* --- FILTERING & SELECTION --- */

static void on_app_toggled(GtkCheckButton *check_button, AppItem *item) {
    item->is_selected = gtk_check_button_get_active(check_button);
    update_action_bar_visibility(app_state);
}

static void on_select_all_clicked(GtkButton *button, AppState *state) {
    (void)button;
    for (GList *l = state->app_list; l != NULL; l = l->next) {
        AppItem *item = (AppItem *)l->data;
        if (gtk_widget_get_visible(item->main_list_row)) {
            item->is_selected = TRUE;
            if (item->check_button) {
                gtk_check_button_set_active(GTK_CHECK_BUTTON(item->check_button), TRUE);
            }
        }
    }
    update_action_bar_visibility(state);
}

static void on_deselect_all_clicked(GtkButton *button, AppState *state) {
    (void)button;
    for (GList *l = state->app_list; l != NULL; l = l->next) {
        AppItem *item = (AppItem *)l->data;
        item->is_selected = FALSE;
        if (item->check_button) {
            gtk_check_button_set_active(GTK_CHECK_BUTTON(item->check_button), FALSE);
        }
    }
    update_action_bar_visibility(state);
}

static void on_installed_only_toggled(GtkToggleButton *toggle, AppState *state) {
    (void)toggle;
    on_search_changed(GTK_SEARCH_ENTRY(state->search_entry), state);
}

static void on_filter_chip_toggled(GtkToggleButton *button, AppState *state) {
    if (state->updating_chips) return;
    state->updating_chips = TRUE;

    const gchar *tag = (const gchar *)g_object_get_data(G_OBJECT(button), "filter-tag");
    if (!gtk_toggle_button_get_active(button)) {
        /* Clicking active chip falls back to "all" */
        g_free(state->active_filter_chip);
        state->active_filter_chip = g_strdup("all");
        if (state->filter_chip_buttons && state->filter_chip_buttons->len > 0) {
            gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(g_ptr_array_index(state->filter_chip_buttons, 0)), TRUE);
        }
    } else {
        g_free(state->active_filter_chip);
        state->active_filter_chip = g_strdup(tag ? tag : "all");
        for (guint i = 0; i < state->filter_chip_buttons->len; i++) {
            GtkToggleButton *other = GTK_TOGGLE_BUTTON(g_ptr_array_index(state->filter_chip_buttons, i));
            if (other != button) gtk_toggle_button_set_active(other, FALSE);
        }
    }

    state->updating_chips = FALSE;
    on_search_changed(GTK_SEARCH_ENTRY(state->search_entry), state);
}

static void on_mode_changed(GtkDropDown *dropdown, GParamSpec *pspec, AppState *state) {
    (void)pspec;
    guint pos = gtk_drop_down_get_selected(dropdown);
    state->debloat_mode = (pos == 1) ? DEBLOAT_MODE_DISABLE_ONLY : DEBLOAT_MODE_AUTO;
}

static void on_search_changed(GtkSearchEntry *entry, AppState *state) {
    const gchar *search_text = entry ? gtk_editable_get_text(GTK_EDITABLE(entry)) : "";
    gchar *lower_search = search_text ? g_utf8_strdown(search_text, -1) : g_strdup("");
    gboolean installed_only = state->installed_only_toggle &&
                              gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(state->installed_only_toggle)) &&
                              state->installed_packages_set != NULL;

    for (GList *l = state->app_list; l != NULL; l = l->next) {
        AppItem *item = (AppItem *)l->data;
        gboolean visible = TRUE;

        if (installed_only && !item->is_installed_on_device) visible = FALSE;
        if (visible && !item_matches_filter_chip(item, state->active_filter_chip)) visible = FALSE;

        if (visible && *lower_search != '\0' && item->entry) {
            gchar *lower_display = g_utf8_strdown(item->entry->display_name, -1);
            gchar *lower_pkg = g_utf8_strdown(item->entry->package_name, -1);
            gchar *lower_desc = item->entry->description ? g_utf8_strdown(item->entry->description, -1) : NULL;
            gchar *lower_flags = item->entry->flags ? g_utf8_strdown(item->entry->flags, -1) : NULL;
            visible = (strstr(lower_display, lower_search) != NULL) ||
                      (strstr(lower_pkg, lower_search) != NULL) ||
                      (lower_desc && strstr(lower_desc, lower_search) != NULL) ||
                      (lower_flags && strstr(lower_flags, lower_search) != NULL);
            g_free(lower_display);
            g_free(lower_pkg);
            g_free(lower_desc);
            g_free(lower_flags);
        }

        gtk_widget_set_visible(item->main_list_row, visible);
    }

    g_free(lower_search);
    update_action_bar_visibility(state);
}

/* --- SIDEBAR & DEVICE DISCOVERY --- */

static const gchar *display_title_for_category(const gchar *cat_id) {
    if (g_strcmp0(cat_id, ALL_BLOAT_CATEGORY_ID) == 0) return "All Bloat";
    return cat_id ? cat_id : "Packages";
}

static void on_device_selected(GtkListBox *list_box, GtkListBoxRow *row, AppState *state) {
    (void)list_box;
    if (!row) return;

    const gchar *cat_id = (const gchar *)g_object_get_data(G_OBJECT(row), "device-id");
    if (!cat_id) return;

    if (state->split_view) {
        adw_navigation_split_view_set_show_content(ADW_NAVIGATION_SPLIT_VIEW(state->split_view), TRUE);
    }
    if (g_strcmp0(state->selected_manufacturer_id, cat_id) == 0) return;

    g_free(state->selected_manufacturer_id);
    state->selected_manufacturer_id = g_strdup(cat_id);

    const gchar *title = display_title_for_category(cat_id);
    if (state->content_page) adw_navigation_page_set_title(state->content_page, title);
    if (state->content_title_label) gtk_label_set_text(GTK_LABEL(state->content_title_label), title);

    gtk_action_bar_set_revealed(GTK_ACTION_BAR(state->action_bar), FALSE);
    update_app_list(state);
}

typedef struct {
    AppState *state;
    guint generation;
} DeviceReqCtx;

static void on_device_info_detected_done(GObject *source, GAsyncResult *res, gpointer user_data) {
    DeviceReqCtx *req = (DeviceReqCtx *)user_data;
    AppState *state = req->state;
    guint req_gen = req->generation;
    g_free(req);

    gchar *stdout_str = NULL;
    gchar *stderr_str = NULL;
    GError *error = NULL;

    if (adb_parse_async_result(source, res, NULL, &stdout_str, &stderr_str, &error) &&
        stdout_str && req_gen == state->device_generation) {
        gchar **lines = g_strsplit(stdout_str, "\n", 4);
        guint n = g_strv_length(lines);
        const gchar *mfg   = (n > 0) ? g_strstrip(lines[0]) : "";
        const gchar *brand = (n > 1) ? g_strstrip(lines[1]) : "";
        const gchar *model = (n > 2) ? g_strstrip(lines[2]) : "";
        const gchar *ver   = (n > 3) ? g_strstrip(lines[3]) : "";

        if (*model || *ver) {
            gchar *label = (*model && *ver)
                ? g_strdup_printf("%s · Android %s", model, ver)
                : g_strdup(*model ? model : ver);
            gtk_label_set_text(GTK_LABEL(state->device_status_label), label);
            g_free(label);
        }

        const gchar *matched_id = adb_match_manufacturer(mfg, brand);
        if (matched_id) {
            GtkListBoxRow *row = NULL;
            int idx = 0;
            while ((row = gtk_list_box_get_row_at_index(GTK_LIST_BOX(state->device_list_box), idx++))) {
                const gchar *row_id = (const gchar *)g_object_get_data(G_OBJECT(row), "device-id");
                if (row_id && g_strcmp0(row_id, matched_id) == 0) {
                    gtk_list_box_select_row(GTK_LIST_BOX(state->device_list_box), row);
                    on_device_selected(GTK_LIST_BOX(state->device_list_box), row, state);
                    break;
                }
            }
        }
        g_strfreev(lines);
    }

    if (error) g_error_free(error);
    g_free(stdout_str);
    g_free(stderr_str);
}

static void detect_device_info_async(AppState *state) {
    if (!state->selected_device_id) return;
    DeviceReqCtx *req = g_new0(DeviceReqCtx, 1);
    req->state = state;
    req->generation = state->device_generation;
    const gchar *argv[] = {
        "adb", "-s", state->selected_device_id, "shell",
        "getprop ro.product.manufacturer; getprop ro.product.brand; getprop ro.product.model; getprop ro.build.version.release",
        NULL
    };
    adb_run_async(argv, on_device_info_detected_done, req);
}

static void update_sidebar_counts(AppState *state) {
    if (!state->category_rows || !state->packages_key_file) return;
    for (guint i = 0; i < state->category_rows->len; i++) {
        CategoryRowRef *ref = (CategoryRowRef *)g_ptr_array_index(state->category_rows, i);
        GPtrArray *pkgs = packages_get_for_category(state->packages_key_file, ref->category_id);
        guint total = pkgs->len;
        if (state->installed_packages_set) {
            guint inst = 0;
            for (guint p = 0; p < pkgs->len; p++) {
                PackageEntry *e = (PackageEntry *)g_ptr_array_index(pkgs, p);
                if (g_hash_table_contains(state->installed_packages_set, e->package_name)) inst++;
            }
            gchar *txt = g_strdup_printf("%u/%u", inst, total);
            gtk_label_set_text(GTK_LABEL(ref->count_label), txt);
            g_free(txt);
        } else {
            gchar *txt = g_strdup_printf("%u", total);
            gtk_label_set_text(GTK_LABEL(ref->count_label), txt);
            g_free(txt);
        }
        g_ptr_array_free(pkgs, TRUE);
    }
}

static void refresh_app_install_badges(AppState *state) {
    for (GList *l = state->app_list; l != NULL; l = l->next) {
        AppItem *item = (AppItem *)l->data;
        if (state->installed_packages_set && item->entry) {
            item->is_installed_on_device = g_hash_table_contains(
                state->installed_packages_set, item->entry->package_name
            );
            if (item->install_badge) {
                gtk_label_set_text(
                    GTK_LABEL(item->install_badge),
                    item->is_installed_on_device ? "Installed" : "Not found"
                );
                gtk_widget_remove_css_class(item->install_badge, "badge-installed");
                gtk_widget_remove_css_class(item->install_badge, "badge-missing");
                gtk_widget_add_css_class(
                    item->install_badge,
                    item->is_installed_on_device ? "badge-installed" : "badge-missing"
                );
                gtk_widget_set_visible(item->install_badge, TRUE);
            }
        } else {
            item->is_installed_on_device = FALSE;
            if (item->install_badge) gtk_widget_set_visible(item->install_badge, FALSE);
        }
    }
    update_sidebar_counts(state);
    on_search_changed(GTK_SEARCH_ENTRY(state->search_entry), state);
}

static void on_installed_packages_queried(GObject *source, GAsyncResult *res, gpointer user_data) {
    DeviceReqCtx *req = (DeviceReqCtx *)user_data;
    AppState *state = req->state;
    guint req_gen = req->generation;
    g_free(req);

    gchar *stdout_str = NULL;
    gchar *stderr_str = NULL;
    GError *error = NULL;

    if (adb_parse_async_result(source, res, NULL, &stdout_str, &stderr_str, &error) &&
        stdout_str && req_gen == state->device_generation) {
        if (state->installed_packages_set) g_hash_table_destroy(state->installed_packages_set);
        state->installed_packages_set = adb_parse_installed_packages_output(stdout_str);
        refresh_app_install_badges(state);
    }

    if (error) g_error_free(error);
    g_free(stdout_str);
    g_free(stderr_str);
}

static void query_installed_packages_async(AppState *state) {
    if (!state->selected_device_id) {
        if (state->installed_packages_set) {
            g_hash_table_destroy(state->installed_packages_set);
            state->installed_packages_set = NULL;
        }
        refresh_app_install_badges(state);
        return;
    }

    DeviceReqCtx *req = g_new0(DeviceReqCtx, 1);
    req->state = state;
    req->generation = state->device_generation;
    const gchar *argv[] = {"adb", "-s", state->selected_device_id, "shell", "pm", "list", "packages", "--user", "0", NULL};
    adb_run_async(argv, on_installed_packages_queried, req);
}

static void on_adb_devices_populated(GObject *source, GAsyncResult *res, gpointer user_data) {
    AppState *state = (AppState *)user_data;
    gchar *stdout_str = NULL;
    gchar *stderr_str = NULL;
    gint exit_status = 0;
    GError *error = NULL;

    if (!adb_parse_async_result(source, res, &exit_status, &stdout_str, &stderr_str, &error)) {
        if (error && g_error_matches(error, G_SPAWN_ERROR, G_SPAWN_ERROR_NOENT)) {
            gtk_label_set_text(GTK_LABEL(state->device_status_label), "Error: 'adb' command not found in PATH.");
        } else {
            gchar *msg = g_strdup_printf("Error running adb: %s", (error && error->message) ? error->message : "unknown");
            gtk_label_set_text(GTK_LABEL(state->device_status_label), msg);
            g_free(msg);
        }
        if (error) g_error_free(error);
        g_free(stdout_str);
        g_free(stderr_str);
        return;
    }

    if (!WIFEXITED(exit_status) || WEXITSTATUS(exit_status) != 0) {
        const gchar *err_detail = stderr_str ? g_strstrip(stderr_str) : "";
        gchar *msg = g_strdup_printf("ADB failed%s%s", *err_detail ? ": " : ".", *err_detail ? err_detail : "");
        gtk_label_set_text(GTK_LABEL(state->device_status_label), msg);
        g_free(msg);
        g_free(stdout_str);
        g_free(stderr_str);
        return;
    }

    GPtrArray *devices = adb_parse_devices_output(stdout_str);
    gint found = 0, unauth = 0, offline = 0;
    for (guint i = 0; i < devices->len; i++) {
        AdbDeviceInfo *d = (AdbDeviceInfo *)g_ptr_array_index(devices, i);
        if (g_strcmp0(d->state, "device") == 0) {
            gtk_string_list_append(state->device_model, d->serial);
            found++;
        } else if (g_strcmp0(d->state, "unauthorized") == 0) {
            unauth++;
        } else if (g_strcmp0(d->state, "offline") == 0) {
            offline++;
        }
    }
    g_ptr_array_free(devices, TRUE);

    gchar *status_msg;
    if (found > 0) {
        status_msg = g_strdup_printf("Found %d device(s). Select one to begin.", found);
    } else if (unauth > 0) {
        status_msg = g_strdup_printf("Found %d unauthorized device(s). Allow debugging on phone.", unauth);
    } else if (offline > 0) {
        status_msg = g_strdup_printf("Found %d offline device(s). Reconnect and refresh.", offline);
    } else {
        status_msg = g_strdup("No devices found. Connect via USB or Wireless ADB.");
    }
    gtk_label_set_text(GTK_LABEL(state->device_status_label), status_msg);
    g_free(status_msg);

    g_free(stdout_str);
    g_free(stderr_str);
    update_action_bar_visibility(state);
}

static void populate_adb_devices_async(AppState *state) {
    state->device_generation++;
    gtk_label_set_text(GTK_LABEL(state->device_status_label), "Refreshing device list...");

    guint n_items = g_list_model_get_n_items(G_LIST_MODEL(state->device_model));
    if (n_items > 1) gtk_string_list_splice(state->device_model, 1, n_items - 1, NULL);

    gtk_drop_down_set_selected(GTK_DROP_DOWN(state->device_dropdown), 0);
    g_clear_pointer(&state->selected_device_id, g_free);

    if (state->installed_packages_set) {
        g_hash_table_destroy(state->installed_packages_set);
        state->installed_packages_set = NULL;
    }
    refresh_app_install_badges(state);
    clear_uninstalled_list_ui_and_data(state);

    const gchar *argv[] = {"adb", "devices", NULL};
    adb_run_async(argv, on_adb_devices_populated, state);
}

static void on_adb_device_selected(GtkDropDown *dropdown, GParamSpec *pspec, AppState *state) {
    (void)pspec;
    guint pos = gtk_drop_down_get_selected(dropdown);
    state->device_generation++;
    g_clear_pointer(&state->selected_device_id, g_free);

    if (pos > 0) {
        const gchar *device_id = gtk_string_list_get_string(state->device_model, pos);
        state->selected_device_id = g_strdup(device_id);
        gtk_label_set_text(GTK_LABEL(state->device_status_label), "Detecting device info...");
        detect_device_info_async(state);
        query_installed_packages_async(state);
        load_undo_state_for_device(state);
        experimental_set_device(state->experimental_view, state->selected_device_id);
    } else {
        gtk_label_set_text(GTK_LABEL(state->device_status_label), "No device selected.");
        if (state->installed_packages_set) {
            g_hash_table_destroy(state->installed_packages_set);
            state->installed_packages_set = NULL;
        }
        refresh_app_install_badges(state);
        clear_uninstalled_list_ui_and_data(state);
        experimental_set_device(state->experimental_view, NULL);
    }
    update_action_bar_visibility(state);
}

/* --- RESTORE & RESTORE ALL --- */

typedef struct {
    GtkButton *button;
    AppItem *item;
    AppState *state;
    guint undo_generation;
} ReinstallCtx;

static void on_restore_enable_done(GObject *source, GAsyncResult *res, gpointer user_data) {
    ReinstallCtx *ctx = (ReinstallCtx *)user_data;
    gchar *stdout_str = NULL;
    gchar *stderr_str = NULL;
    gint exit_status = 0;
    GError *error = NULL;

    gboolean ran = adb_parse_async_result(source, res, &exit_status, &stdout_str, &stderr_str, &error);
    if (ctx->undo_generation != ctx->state->undo_generation) {
        if (error) g_error_free(error);
        g_free(stdout_str);
        g_free(stderr_str);
        g_free(ctx);
        return;
    }

    if (ran && adb_output_is_restore_ok(exit_status, stdout_str, stderr_str)) {
        gchar *msg = g_strdup_printf("Restored %s", ctx->item->entry->display_name);
        gtk_list_box_remove(GTK_LIST_BOX(ctx->state->uninstalled_list_box), ctx->item->uninstalled_list_row);
        ctx->state->uninstalled_app_list = g_list_remove(ctx->state->uninstalled_app_list, ctx->item);
        save_undo_state_for_device(ctx->state);
        query_installed_packages_async(ctx->state);
        app_item_free(ctx->item);
        show_toast(ctx->state, msg);
        g_free(msg);
    } else {
        if (ctx->button) gtk_widget_set_sensitive(GTK_WIDGET(ctx->button), TRUE);
        const gchar *reason = error ? error->message :
                              ((stderr_str && *g_strstrip(stderr_str)) ? stderr_str :
                               (stdout_str && *g_strstrip(stdout_str) ? stdout_str : "unknown error"));
        gchar *msg = g_strdup_printf("Failed to restore %s: %s", ctx->item->entry->package_name, reason);
        show_toast(ctx->state, msg);
        g_free(msg);
    }

    if (error) g_error_free(error);
    g_free(stdout_str);
    g_free(stderr_str);
    g_free(ctx);
}

static void on_reinstall_clicked(GtkButton *button, AppItem *item) {
    if (!app_state || !app_state->selected_device_id || !item || !item->entry) return;
    if (button) gtk_widget_set_sensitive(GTK_WIDGET(button), FALSE);

    ReinstallCtx *ctx = g_new0(ReinstallCtx, 1);
    ctx->button = button;
    ctx->item = item;
    ctx->state = app_state;
    ctx->undo_generation = app_state->undo_generation;

    if (g_strcmp0(item->action_taken, "disabled") == 0) {
        const gchar *argv[] = {"adb", "-s", app_state->selected_device_id, "shell", "pm", "enable", "--user", "0", item->entry->package_name, NULL};
        adb_run_async(argv, on_restore_enable_done, ctx);
    } else {
        const gchar *argv[] = {"adb", "-s", app_state->selected_device_id, "shell", "cmd", "package", "install-existing", "--user", "0", item->entry->package_name, NULL};
        adb_run_async(argv, on_restore_enable_done, ctx);
    }
}

static void on_restore_all_response(GObject *source, GAsyncResult *res, gpointer user_data) {
    AdwAlertDialog *dialog = ADW_ALERT_DIALOG(source);
    AppState *state = (AppState *)user_data;
    if (g_strcmp0(adw_alert_dialog_choose_finish(dialog, res), "confirm") != 0) return;

    GList *copy = g_list_copy(state->uninstalled_app_list);
    for (GList *l = copy; l != NULL; l = l->next) {
        on_reinstall_clicked(NULL, (AppItem *)l->data);
    }
    g_list_free(copy);
}

static void on_restore_all_clicked(GtkButton *button, AppState *state) {
    (void)button;
    if (!state->selected_device_id || !state->uninstalled_app_list) return;
    guint n = g_list_length(state->uninstalled_app_list);
    gchar *body = g_strdup_printf("Restore all %u previously removed or disabled package(s) on %s?", n, state->selected_device_id);
    AdwDialog *dialog = adw_alert_dialog_new("Restore All Packages?", body);
    g_free(body);
    adw_alert_dialog_add_response(ADW_ALERT_DIALOG(dialog), "cancel", "Cancel");
    adw_alert_dialog_add_response(ADW_ALERT_DIALOG(dialog), "confirm", "Restore All");
    adw_alert_dialog_set_response_appearance(ADW_ALERT_DIALOG(dialog), "confirm", ADW_RESPONSE_SUGGESTED);
    adw_alert_dialog_set_default_response(ADW_ALERT_DIALOG(dialog), "cancel");
    adw_alert_dialog_choose(ADW_ALERT_DIALOG(dialog), GTK_WIDGET(state->window), NULL, on_restore_all_response, state);
}

static void add_row_to_uninstalled_list(AppState *state, AppItem *item) {
    GtkWidget *row = adw_action_row_new();
    adw_preferences_row_set_use_markup(ADW_PREFERENCES_ROW(row), FALSE);
    adw_preferences_row_set_title(ADW_PREFERENCES_ROW(row), item->entry->display_name);

    gchar *sub = g_strdup_printf("%s  •  %s",
        item->entry->package_name,
        g_strcmp0(item->action_taken, "disabled") == 0 ? "Disabled" : "Uninstalled");
    adw_action_row_set_subtitle(ADW_ACTION_ROW(row), sub);
    adw_action_row_set_subtitle_lines(ADW_ACTION_ROW(row), 1);
    g_free(sub);

    GtkWidget *icon = gtk_image_new_from_icon_name("package-x-generic-symbolic");
    adw_action_row_add_prefix(ADW_ACTION_ROW(row), icon);

    GtkWidget *btn = gtk_button_new_with_label("Restore");
    gtk_widget_set_valign(btn, GTK_ALIGN_CENTER);
    gtk_widget_add_css_class(btn, "suggested-action");
    g_signal_connect(btn, "clicked", G_CALLBACK(on_reinstall_clicked), item);
    adw_action_row_add_suffix(ADW_ACTION_ROW(row), btn);

    item->uninstalled_list_row = row;
    gtk_list_box_append(GTK_LIST_BOX(state->uninstalled_list_box), row);
}

/* --- ASYNC BATCH DEBLOAT (RESPECTING disable-only) --- */

typedef struct {
    AppState *state;
    AppItem *item;
} DebloatStepCtx;

static void record_debloat_failure(AppState *state, const gchar *pkg, const gchar *reason) {
    if (!state->debloat_error_log) state->debloat_error_log = g_string_new("");
    g_string_append_printf(state->debloat_error_log, "• %s: %s\n", pkg, (reason && *reason) ? reason : "unknown error");
}

static void finish_debloat_item_success(AppState *state, AppItem *item, const gchar *mode) {
    state->debloat_success++;
    state->app_list = g_list_remove(state->app_list, item);
    gtk_list_box_remove(GTK_LIST_BOX(state->app_list_box), item->main_list_row);

    item->is_selected = FALSE;
    g_free(item->action_taken);
    item->action_taken = g_strdup(mode);
    state->uninstalled_app_list = g_list_append(state->uninstalled_app_list, item);
    add_row_to_uninstalled_list(state, item);
    save_undo_state_for_device(state);

    if (state->installed_packages_set && item->entry) {
        g_hash_table_remove(state->installed_packages_set, item->entry->package_name);
    }
}

static void on_disable_step_done(GObject *source, GAsyncResult *res, gpointer user_data) {
    DebloatStepCtx *ctx = (DebloatStepCtx *)user_data;
    AppState *state = ctx->state;
    AppItem *item = ctx->item;
    gchar *stdout_str = NULL;
    gchar *stderr_str = NULL;
    GError *error = NULL;

    if (adb_parse_async_result(source, res, NULL, &stdout_str, &stderr_str, &error) &&
        adb_output_is_disable_ok(stdout_str)) {
        finish_debloat_item_success(state, item, "disabled");
    } else {
        state->debloat_failed++;
        const gchar *reason = error ? error->message :
                              ((stderr_str && *g_strstrip(stderr_str)) ? stderr_str :
                               (stdout_str && *g_strstrip(stdout_str) ? stdout_str : "disable failed"));
        record_debloat_failure(state, item->entry->package_name, reason);
    }

    if (error) g_error_free(error);
    g_free(stdout_str);
    g_free(stderr_str);
    g_free(ctx);

    state->debloat_done++;
    start_next_debloat_item(state);
}

static void on_uninstall_step_done(GObject *source, GAsyncResult *res, gpointer user_data) {
    DebloatStepCtx *ctx = (DebloatStepCtx *)user_data;
    AppState *state = ctx->state;
    AppItem *item = ctx->item;
    gchar *stdout_str = NULL;
    gchar *stderr_str = NULL;
    GError *error = NULL;

    gboolean ran = adb_parse_async_result(source, res, NULL, &stdout_str, &stderr_str, &error);
    if (!ran) {
        record_debloat_failure(state, item->entry->package_name, error ? error->message : "spawn failed");
        if (error) g_error_free(error);
        g_free(stdout_str);
        g_free(stderr_str);
        state->debloat_failed++;
        state->debloat_done++;
        g_free(ctx);
        start_next_debloat_item(state);
        return;
    }

    if (adb_output_is_uninstall_ok(stdout_str)) {
        g_free(stdout_str);
        g_free(stderr_str);
        finish_debloat_item_success(state, item, "uninstalled");
        state->debloat_done++;
        g_free(ctx);
        start_next_debloat_item(state);
    } else {
        g_free(stdout_str);
        g_free(stderr_str);
        const gchar *argv[] = {"adb", "-s", state->selected_device_id, "shell", "pm", "disable-user", "--user", "0", item->entry->package_name, NULL};
        adb_run_async(argv, on_disable_step_done, ctx);
    }
}

static void start_next_debloat_item(AppState *state) {
    if (!state->pending_debloat_queue || !state->selected_device_id) {
        g_list_free(state->pending_debloat_queue);
        state->pending_debloat_queue = NULL;
        state->is_debloating = FALSE;

        gchar *done_msg = g_strdup_printf("Done: %d removed/disabled, %d failed.", state->debloat_success, state->debloat_failed);
        gtk_label_set_text(GTK_LABEL(state->status_label), done_msg);
        show_toast(state, done_msg);

        if (state->debloat_failed > 0 && state->debloat_error_log && state->debloat_error_log->len > 0) {
            AdwDialog *err_dialog = adw_alert_dialog_new(done_msg, state->debloat_error_log->str);
            adw_alert_dialog_add_response(ADW_ALERT_DIALOG(err_dialog), "ok", "Close");
            adw_alert_dialog_set_default_response(ADW_ALERT_DIALOG(err_dialog), "ok");
            adw_alert_dialog_choose(ADW_ALERT_DIALOG(err_dialog), GTK_WIDGET(state->window), NULL, NULL, NULL);
        }

        g_free(done_msg);
        update_sidebar_counts(state);
        update_action_bar_visibility(state);
        return;
    }

    AppItem *item = (AppItem *)state->pending_debloat_queue->data;
    GList *next = state->pending_debloat_queue->next;
    g_list_free_1(state->pending_debloat_queue);
    state->pending_debloat_queue = next;

    gboolean skip_to_disable = (state->debloat_mode == DEBLOAT_MODE_DISABLE_ONLY) || item->entry->disable_only;
    gchar *prog = g_strdup_printf(
        "%s %d/%d: %s...",
        skip_to_disable ? "Disabling" : "Removing",
        state->debloat_done + 1,
        state->debloat_total,
        item->entry->display_name
    );
    gtk_label_set_text(GTK_LABEL(state->status_label), prog);
    g_free(prog);

    DebloatStepCtx *ctx = g_new0(DebloatStepCtx, 1);
    ctx->state = state;
    ctx->item = item;

    if (skip_to_disable) {
        const gchar *argv[] = {"adb", "-s", state->selected_device_id, "shell", "pm", "disable-user", "--user", "0", item->entry->package_name, NULL};
        adb_run_async(argv, on_disable_step_done, ctx);
    } else {
        const gchar *argv[] = {"adb", "-s", state->selected_device_id, "shell", "pm", "uninstall", "--user", "0", item->entry->package_name, NULL};
        adb_run_async(argv, on_uninstall_step_done, ctx);
    }
}

static void begin_confirmed_debloat(AppState *state) {
    if (state->is_debloating || !state->selected_device_id) return;

    GList *queue = NULL;
    for (GList *l = state->app_list; l != NULL; l = l->next) {
        AppItem *item = (AppItem *)l->data;
        if (is_item_selected_and_visible(item)) queue = g_list_append(queue, item);
    }
    if (!queue) return;

    if (!state->debloat_error_log) state->debloat_error_log = g_string_new("");
    else g_string_truncate(state->debloat_error_log, 0);

    state->is_debloating = TRUE;
    state->pending_debloat_queue = queue;
    state->debloat_total = (gint)g_list_length(queue);
    state->debloat_done = 0;
    state->debloat_success = 0;
    state->debloat_failed = 0;

    gtk_action_bar_set_revealed(GTK_ACTION_BAR(state->action_bar), TRUE);
    gtk_widget_set_sensitive(state->debloat_button, FALSE);
    set_debloat_controls_sensitive(state, FALSE);
    start_next_debloat_item(state);
}

static void on_debloat_confirm_response(GObject *source, GAsyncResult *res, gpointer user_data) {
    if (g_strcmp0(adw_alert_dialog_choose_finish(ADW_ALERT_DIALOG(source), res), "confirm") == 0) {
        begin_confirmed_debloat((AppState *)user_data);
    }
}

static void on_debloat_clicked(GtkButton *button, AppState *state) {
    (void)button;
    if (state->is_debloating || !state->selected_device_id) return;

    gint count = 0, caution_count = 0, disable_only_count = 0;
    for (GList *l = state->app_list; l != NULL; l = l->next) {
        AppItem *item = (AppItem *)l->data;
        if (is_item_selected_and_visible(item)) {
            count++;
            if (item->entry->risk == RISK_CAUTION) caution_count++;
            if (state->debloat_mode == DEBLOAT_MODE_DISABLE_ONLY || item->entry->disable_only) {
                disable_only_count++;
            }
        }
    }
    if (count == 0) return;

    GString *body = g_string_new("");
    g_string_append_printf(body, "Apply action to %d selected package(s) on '%s' for user 0?", count, state->selected_device_id);
    if (disable_only_count > 0) {
        g_string_append_printf(body, "\n\n%d package(s) will be disabled directly (via mode or 'disable-only' flag).", disable_only_count);
    }
    if (caution_count > 0) {
        g_string_append_printf(body, "\n\nWarning: %d package(s) are marked 'Caution'. Review them carefully before proceeding.", caution_count);
    }
    g_string_append(body, "\n\nEverything can be restored from the Undo tab.");

    AdwDialog *dialog = adw_alert_dialog_new(
        state->debloat_mode == DEBLOAT_MODE_DISABLE_ONLY ? "Disable Selected?" : "Confirm Debloat?",
        body->str
    );
    g_string_free(body, TRUE);

    adw_alert_dialog_add_response(ADW_ALERT_DIALOG(dialog), "cancel", "Cancel");
    adw_alert_dialog_add_response(ADW_ALERT_DIALOG(dialog), "confirm",
        state->debloat_mode == DEBLOAT_MODE_DISABLE_ONLY ? "Disable" : "Remove");
    adw_alert_dialog_set_response_appearance(ADW_ALERT_DIALOG(dialog), "confirm", ADW_RESPONSE_DESTRUCTIVE);
    adw_alert_dialog_set_default_response(ADW_ALERT_DIALOG(dialog), "cancel");
    adw_alert_dialog_set_close_response(ADW_ALERT_DIALOG(dialog), "cancel");
    adw_alert_dialog_choose(ADW_ALERT_DIALOG(dialog), GTK_WIDGET(state->window), NULL, on_debloat_confirm_response, state);
}

/* --- DEBUG TAB --- */

static void on_debug_command_done(GObject *source, GAsyncResult *res, gpointer user_data) {
    AppState *state = (AppState *)user_data;
    gchar *stdout_str = NULL;
    gchar *stderr_str = NULL;
    gint exit_status = 0;
    GError *error = NULL;

    GtkTextIter iter;
    gtk_text_buffer_get_end_iter(state->debug_output_buffer, &iter);

    if (!adb_parse_async_result(source, res, &exit_status, &stdout_str, &stderr_str, &error)) {
        gchar *err_msg = g_strdup_printf("--- EXECUTION FAILED ---\n%s\n", error ? error->message : "Unknown error");
        gtk_text_buffer_insert(state->debug_output_buffer, &iter, err_msg, -1);
        g_free(err_msg);
        if (error) g_error_free(error);
    } else {
        if (stdout_str && *stdout_str) {
            gtk_text_buffer_insert(state->debug_output_buffer, &iter, "--- STDOUT ---\n", -1);
            gtk_text_buffer_insert(state->debug_output_buffer, &iter, stdout_str, -1);
            gtk_text_buffer_insert(state->debug_output_buffer, &iter, "\n", -1);
        }
        if (stderr_str && *stderr_str) {
            gtk_text_buffer_insert(state->debug_output_buffer, &iter, "--- STDERR ---\n", -1);
            gtk_text_buffer_insert(state->debug_output_buffer, &iter, stderr_str, -1);
            gtk_text_buffer_insert(state->debug_output_buffer, &iter, "\n", -1);
        }
        if ((!stdout_str || !*stdout_str) && (!stderr_str || !*stderr_str)) {
            gtk_text_buffer_insert(state->debug_output_buffer, &iter, "--- COMMAND RAN WITH NO OUTPUT ---\n", -1);
        }
        if (WIFEXITED(exit_status)) {
            gchar *exit_msg = g_strdup_printf("\n--- Exit Code: %d ---\n", WEXITSTATUS(exit_status));
            gtk_text_buffer_insert(state->debug_output_buffer, &iter, exit_msg, -1);
            g_free(exit_msg);
        } else if (WIFSIGNALED(exit_status)) {
            gchar *exit_msg = g_strdup_printf("\n--- Terminated by Signal: %d ---\n", WTERMSIG(exit_status));
            gtk_text_buffer_insert(state->debug_output_buffer, &iter, exit_msg, -1);
            g_free(exit_msg);
        }
    }

    g_free(stdout_str);
    g_free(stderr_str);
    if (state->debug_run_button) gtk_widget_set_sensitive(state->debug_run_button, TRUE);
}

static void on_run_debug_command_clicked(GtkButton *button, AppState *state) {
    (void)button;
    if (!state->selected_device_id) {
        gtk_text_buffer_set_text(state->debug_output_buffer, "Error: Select a connected device on the 'Debloat' tab first.", -1);
        return;
    }

    const gchar *command_str = gtk_editable_get_text(GTK_EDITABLE(state->debug_command_entry));
    if (!command_str || *command_str == '\0') {
        gtk_text_buffer_set_text(state->debug_output_buffer, "Error: No command entered.", -1);
        return;
    }

    gint user_cmd_len = 0;
    gchar **user_cmd_parts = NULL;
    GError *parse_error = NULL;
    if (!g_shell_parse_argv(command_str, &user_cmd_len, &user_cmd_parts, &parse_error)) {
        gchar *err_msg = g_strdup_printf("Error parsing command string: %s", parse_error->message);
        gtk_text_buffer_set_text(state->debug_output_buffer, err_msg, -1);
        g_free(err_msg);
        g_error_free(parse_error);
        return;
    }

    gchar **cmd_args = g_new(gchar *, 5 + user_cmd_len);
    cmd_args[0] = g_strdup("adb");
    cmd_args[1] = g_strdup("-s");
    cmd_args[2] = g_strdup(state->selected_device_id);
    cmd_args[3] = g_strdup("shell");
    for (int i = 0; i < user_cmd_len; i++) cmd_args[4 + i] = g_strdup(user_cmd_parts[i]);
    cmd_args[4 + user_cmd_len] = NULL;

    gtk_text_buffer_set_text(state->debug_output_buffer, "", -1);
    GtkTextIter iter;
    gtk_text_buffer_get_end_iter(state->debug_output_buffer, &iter);
    gchar *full_cmd = g_strjoinv(" ", cmd_args);
    gtk_text_buffer_insert(state->debug_output_buffer, &iter, "Running command:\n", -1);
    gtk_text_buffer_insert(state->debug_output_buffer, &iter, full_cmd, -1);
    gtk_text_buffer_insert(state->debug_output_buffer, &iter, "\n\n", -1);
    g_free(full_cmd);

    if (state->debug_run_button) gtk_widget_set_sensitive(state->debug_run_button, FALSE);
    adb_run_async((const gchar *const *)cmd_args, on_debug_command_done, state);
    g_strfreev(cmd_args);
    g_strfreev(user_cmd_parts);
}

/* --- CALLBACKS & CSS --- */

static void on_refresh_devices_clicked(GtkButton *button, AppState *state) {
    (void)button;
    populate_adb_devices_async(state);
}

static void on_wireless_clicked(GtkButton *button, AppState *state) {
    (void)button;
    show_wireless_adb_dialog(state);
}

static void on_sidebar_back_clicked(GtkButton *button, AppState *state) {
    (void)button;
    if (state->split_view) {
        adw_navigation_split_view_set_show_content(ADW_NAVIGATION_SPLIT_VIEW(state->split_view), FALSE);
    }
}

static void on_debug_entry_activated(AdwEntryRow *entry, AppState *state) {
    (void)entry;
    on_run_debug_command_clicked(NULL, state);
}

static void on_stack_page_changed(AdwViewStack *stack, GParamSpec *pspec, AppState *state) {
    (void)pspec;
    gboolean on_debloat = (g_strcmp0(adw_view_stack_get_visible_child_name(stack), "debloat") == 0);
    if (state->search_entry) {
        gtk_search_entry_set_key_capture_widget(
            GTK_SEARCH_ENTRY(state->search_entry),
            on_debloat ? GTK_WIDGET(state->window) : NULL
        );
    }
}

static void on_wireless_action(GSimpleAction *a, GVariant *p, gpointer data) { (void)a; (void)p; show_wireless_adb_dialog((AppState *)data); }
static void on_update_db_action(GSimpleAction *a, GVariant *p, gpointer data) { (void)a; (void)p; trigger_package_update_async((AppState *)data, TRUE); }
static void on_welcome_action(GSimpleAction *a, GVariant *p, gpointer data) { (void)a; (void)p; show_welcome_dialog(GTK_WINDOW(((AppState *)data)->window)); }
static void on_about_action(GSimpleAction *a, GVariant *p, gpointer data) { (void)a; (void)p; show_about_dialog(GTK_WINDOW(((AppState *)data)->window)); }

static void load_app_css(void) {
    static const gchar *css =
        ".badge-pill {\n"
        "  border-radius: 999px;\n"
        "  padding: 2px 9px;\n"
        "  font-weight: 600;\n"
        "  font-size: 0.78em;\n"
        "}\n"
        ".badge-safe {\n"
        "  background-color: alpha(@success_color, 0.16);\n"
        "  color: @success_color;\n"
        "}\n"
        ".badge-caution {\n"
        "  background-color: alpha(@warning_color, 0.18);\n"
        "  color: @warning_color;\n"
        "}\n"
        ".badge-installed {\n"
        "  background-color: alpha(@accent_color, 0.15);\n"
        "  color: @accent_color;\n"
        "}\n"
        ".badge-missing {\n"
        "  background-color: alpha(@window_fg_color, 0.08);\n"
        "  color: alpha(@window_fg_color, 0.6);\n"
        "}\n"
        ".badge-flag {\n"
        "  background-color: alpha(@window_fg_color, 0.08);\n"
        "  color: alpha(@window_fg_color, 0.78);\n"
        "}\n"
        ".badge-ads {\n"
        "  background-color: alpha(@error_color, 0.14);\n"
        "  color: @error_color;\n"
        "}\n"
        ".filter-chip {\n"
        "  border-radius: 999px;\n"
        "  padding: 2px 12px;\n"
        "  min-height: 28px;\n"
        "  font-size: 0.85em;\n"
        "}\n"
        ".count-badge {\n"
        "  font-variant-numeric: tabular-nums;\n"
        "  padding: 1px 7px;\n"
        "  border-radius: 999px;\n"
        "  background-color: alpha(@window_fg_color, 0.08);\n"
        "  font-size: 0.78em;\n"
        "}\n"
        ".debug-output {\n"
        "  padding: 12px;\n"
        "}\n";

    GtkCssProvider *provider = gtk_css_provider_new();
    gtk_css_provider_load_from_string(provider, css);
    GdkDisplay *display = gdk_display_get_default();
    if (display) {
        gtk_style_context_add_provider_for_display(
            display,
            GTK_STYLE_PROVIDER(provider),
            GTK_STYLE_PROVIDER_PRIORITY_APPLICATION
        );
    }
    g_object_unref(provider);
}

/* --- LIST BUILDERS --- */

static GtkWidget *create_sidebar_row(AppState *state, const gchar *cat_id, const gchar *title_text, const gchar *icon_name) {
    GtkWidget *row_widget = gtk_list_box_row_new();
    GtkWidget *hbox = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    gtk_widget_set_margin_start(hbox, 8);
    gtk_widget_set_margin_end(hbox, 8);
    gtk_widget_set_margin_top(hbox, 6);
    gtk_widget_set_margin_bottom(hbox, 6);

    GtkWidget *icon = gtk_image_new_from_icon_name(icon_name);
    gtk_widget_set_opacity(icon, 0.85);
    gtk_box_append(GTK_BOX(hbox), icon);

    GtkWidget *vbox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 1);
    gtk_widget_set_hexpand(vbox, TRUE);
    GtkWidget *title = gtk_label_new(title_text);
    gtk_label_set_xalign(GTK_LABEL(title), 0.0);
    GtkWidget *subtitle = gtk_label_new(packages_category_subtitle(cat_id));
    gtk_label_set_xalign(GTK_LABEL(subtitle), 0.0);
    gtk_widget_add_css_class(subtitle, "caption");
    gtk_widget_add_css_class(subtitle, "dim-label");
    gtk_box_append(GTK_BOX(vbox), title);
    gtk_box_append(GTK_BOX(vbox), subtitle);
    gtk_box_append(GTK_BOX(hbox), vbox);

    GtkWidget *count_lbl = gtk_label_new("0");
    gtk_widget_set_valign(count_lbl, GTK_ALIGN_CENTER);
    gtk_widget_add_css_class(count_lbl, "count-badge");
    gtk_box_append(GTK_BOX(hbox), count_lbl);

    CategoryRowRef *ref = g_new0(CategoryRowRef, 1);
    ref->category_id = g_strdup(cat_id);
    ref->count_label = count_lbl;
    g_ptr_array_add(state->category_rows, ref);

    gtk_list_box_row_set_child(GTK_LIST_BOX_ROW(row_widget), hbox);
    g_object_set_data_full(G_OBJECT(row_widget), "device-id", g_strdup(cat_id), g_free);
    gtk_list_box_append(GTK_LIST_BOX(state->device_list_box), row_widget);
    return row_widget;
}

static void update_device_list(AppState *state) {
    GtkListBoxRow *row;
    while ((row = gtk_list_box_get_row_at_index(GTK_LIST_BOX(state->device_list_box), 0))) {
        gtk_list_box_remove(GTK_LIST_BOX(state->device_list_box), GTK_WIDGET(row));
    }

    if (state->category_rows) g_ptr_array_set_size(state->category_rows, 0);
    else state->category_rows = g_ptr_array_new_with_free_func((GDestroyNotify)category_row_ref_free);

    GtkWidget *initial_row = create_sidebar_row(state, ALL_BLOAT_CATEGORY_ID, "All Bloat", "view-grid-symbolic");

    GPtrArray *cats = packages_get_categories(state->packages_key_file);
    for (guint i = 0; i < cats->len; i++) {
        const gchar *cat_id = (const gchar *)g_ptr_array_index(cats, i);
        GtkWidget *w = create_sidebar_row(state, cat_id, cat_id, "phone-symbolic");
        if (g_strcmp0(cat_id, state->selected_manufacturer_id) == 0) {
            initial_row = w;
        }
    }
    g_ptr_array_free(cats, TRUE);

    update_sidebar_counts(state);

    if (initial_row) {
        gtk_list_box_select_row(GTK_LIST_BOX(state->device_list_box), GTK_LIST_BOX_ROW(initial_row));
        const gchar *picked_id = (const gchar *)g_object_get_data(G_OBJECT(initial_row), "device-id");
        g_free(state->selected_manufacturer_id);
        state->selected_manufacturer_id = g_strdup(picked_id);
        const gchar *title = display_title_for_category(picked_id);
        if (state->content_page) adw_navigation_page_set_title(state->content_page, title);
        if (state->content_title_label) gtk_label_set_text(GTK_LABEL(state->content_title_label), title);
    }
}

static void update_app_list(AppState *state) {
    GtkListBoxRow *row;
    while ((row = gtk_list_box_get_row_at_index(GTK_LIST_BOX(state->app_list_box), 0))) {
        gtk_list_box_remove(GTK_LIST_BOX(state->app_list_box), GTK_WIDGET(row));
    }
    g_list_free_full(state->app_list, (GDestroyNotify)app_item_free);
    state->app_list = NULL;

    if (!state->packages_key_file || !state->selected_manufacturer_id) {
        gtk_label_set_text(
            GTK_LABEL(state->device_status_label),
            state->packages_key_file ? "Select a category to view packages." : "Error: Could not load packages.ini."
        );
        return;
    }

    GPtrArray *entries = packages_get_for_category(state->packages_key_file, state->selected_manufacturer_id);
    gboolean is_all_view = (g_strcmp0(state->selected_manufacturer_id, ALL_BLOAT_CATEGORY_ID) == 0);

    for (guint i = 0; i < entries->len; i++) {
        PackageEntry *entry = (PackageEntry *)g_ptr_array_index(entries, i);
        entries->pdata[i] = NULL; /* Transfer ownership to AppItem */

        AppItem *item = g_new0(AppItem, 1);
        item->entry = entry;

        GtkWidget *row_widget = adw_action_row_new();
        adw_preferences_row_set_use_markup(ADW_PREFERENCES_ROW(row_widget), FALSE);
        adw_preferences_row_set_title(ADW_PREFERENCES_ROW(row_widget), entry->display_name);

        if (entry->description) {
            gchar *sub = is_all_view
                ? g_strdup_printf("[%s] %s — %s", entry->category, entry->package_name, entry->description)
                : g_strdup_printf("%s — %s", entry->package_name, entry->description);
            adw_action_row_set_subtitle(ADW_ACTION_ROW(row_widget), sub);
            adw_action_row_set_subtitle_lines(ADW_ACTION_ROW(row_widget), 2);
            g_free(sub);
        } else {
            adw_action_row_set_subtitle(ADW_ACTION_ROW(row_widget), entry->package_name);
            adw_action_row_set_subtitle_lines(ADW_ACTION_ROW(row_widget), 1);
        }

        GString *tip = g_string_new(entry->package_name);
        if (entry->category) g_string_append_printf(tip, "  (%s)", entry->category);
        if (entry->description) g_string_append_printf(tip, "\n%s", entry->description);
        if (entry->flags) g_string_append_printf(tip, "\nTags: %s", entry->flags);
        if (entry->disable_only) g_string_append(tip, "\nNote: Uses disable-user --user 0 automatically.");
        gtk_widget_set_tooltip_text(row_widget, tip->str);
        g_string_free(tip, TRUE);

        GtkWidget *check = gtk_check_button_new();
        gtk_widget_set_valign(check, GTK_ALIGN_CENTER);
        item->check_button = check;
        adw_action_row_add_prefix(ADW_ACTION_ROW(row_widget), check);
        adw_action_row_set_activatable_widget(ADW_ACTION_ROW(row_widget), check);

        if (entry->flags) {
            gchar **flag_tokens = g_strsplit(entry->flags, ",", -1);
            int shown = 0;
            for (int f = 0; flag_tokens[f] != NULL && shown < 2; f++) {
                gchar *ft = g_strstrip(flag_tokens[f]);
                if (*ft == '\0') continue;
                GtkWidget *badge = gtk_label_new(ft);
                gtk_widget_set_valign(badge, GTK_ALIGN_CENTER);
                gtk_widget_add_css_class(badge, "badge-pill");
                gboolean is_hot = (g_ascii_strcasecmp(ft, "ads") == 0 ||
                                   g_ascii_strcasecmp(ft, "telemetry") == 0);
                gtk_widget_add_css_class(badge, is_hot ? "badge-ads" : "badge-flag");
                adw_action_row_add_suffix(ADW_ACTION_ROW(row_widget), badge);
                shown++;
            }
            g_strfreev(flag_tokens);
        }

        item->install_badge = gtk_label_new("");
        gtk_widget_set_valign(item->install_badge, GTK_ALIGN_CENTER);
        gtk_widget_add_css_class(item->install_badge, "badge-pill");
        gtk_widget_set_visible(item->install_badge, FALSE);
        adw_action_row_add_suffix(ADW_ACTION_ROW(row_widget), item->install_badge);

        GtkWidget *risk_label = gtk_label_new(entry->risk == RISK_CAUTION ? "Caution" : "Safe");
        gtk_widget_set_valign(risk_label, GTK_ALIGN_CENTER);
        gtk_widget_add_css_class(risk_label, "badge-pill");
        gtk_widget_add_css_class(risk_label, entry->risk == RISK_CAUTION ? "badge-caution" : "badge-safe");
        adw_action_row_add_suffix(ADW_ACTION_ROW(row_widget), risk_label);

        gtk_list_box_append(GTK_LIST_BOX(state->app_list_box), row_widget);
        item->main_list_row = row_widget;
        g_signal_connect(check, "toggled", G_CALLBACK(on_app_toggled), item);
        state->app_list = g_list_append(state->app_list, item);
    }

    g_ptr_array_free(entries, TRUE);
    refresh_app_install_badges(state);
    update_action_bar_visibility(state);
}

/* --- APPLICATION LIFECYCLE --- */

static void on_experimental_toast(gpointer user_data, const gchar *message) {
    show_toast((AppState *)user_data, message);
}

static void activate(GtkApplication *app, AppState *state) {
    state->selected_device_id = NULL;
    state->selected_manufacturer_id = g_strdup(ALL_BLOAT_CATEGORY_ID);
    state->active_filter_chip = g_strdup("all");
    state->debloat_mode = DEBLOAT_MODE_AUTO;
    state->filter_chip_buttons = g_ptr_array_new();
    state->category_rows = g_ptr_array_new_with_free_func((GDestroyNotify)category_row_ref_free);

    load_app_css();

    state->window = ADW_APPLICATION_WINDOW(adw_application_window_new(GTK_APPLICATION(app)));
    gtk_window_set_title(GTK_WINDOW(state->window), "Android Debloater");
    gtk_window_set_default_size(GTK_WINDOW(state->window), 1100, 720);
    gtk_widget_set_size_request(GTK_WIDGET(state->window), 360, 480);

    const GActionEntry win_actions[] = {
        { "wireless",  on_wireless_action,  NULL, NULL, NULL, {0} },
        { "update-db", on_update_db_action, NULL, NULL, NULL, {0} },
        { "welcome",   on_welcome_action,   NULL, NULL, NULL, {0} },
        { "about",     on_about_action,     NULL, NULL, NULL, {0} },
    };
    g_action_map_add_action_entries(G_ACTION_MAP(state->window), win_actions, G_N_ELEMENTS(win_actions), state);

    GtkWidget *root_toolbar_view = adw_toolbar_view_new();
    adw_application_window_set_content(state->window, root_toolbar_view);

    GtkWidget *header_bar = adw_header_bar_new();
    adw_toolbar_view_add_top_bar(ADW_TOOLBAR_VIEW(root_toolbar_view), header_bar);

    GtkWidget *view_stack = adw_view_stack_new();
    gtk_widget_set_vexpand(view_stack, TRUE);

    GtkWidget *header_title_stack = gtk_stack_new();
    GtkWidget *view_switcher = adw_view_switcher_new();
    adw_view_switcher_set_stack(ADW_VIEW_SWITCHER(view_switcher), ADW_VIEW_STACK(view_stack));
    adw_view_switcher_set_policy(ADW_VIEW_SWITCHER(view_switcher), ADW_VIEW_SWITCHER_POLICY_WIDE);
    gtk_stack_add_named(GTK_STACK(header_title_stack), view_switcher, "switcher");
    gtk_stack_add_named(GTK_STACK(header_title_stack), adw_window_title_new("Android Debloater", ""), "title");
    gtk_stack_set_visible_child_name(GTK_STACK(header_title_stack), "switcher");
    adw_header_bar_set_title_widget(ADW_HEADER_BAR(header_bar), header_title_stack);

    GMenu *primary_menu = g_menu_new();
    g_menu_append(primary_menu, "Wireless ADB...", "win.wireless");
    g_menu_append(primary_menu, "Update Package List", "win.update-db");
    g_menu_append(primary_menu, "Setup Guide", "win.welcome");
    g_menu_append(primary_menu, "About Android Debloater", "win.about");

    GtkWidget *menu_button = gtk_menu_button_new();
    gtk_menu_button_set_icon_name(GTK_MENU_BUTTON(menu_button), "open-menu-symbolic");
    gtk_menu_button_set_menu_model(GTK_MENU_BUTTON(menu_button), G_MENU_MODEL(primary_menu));
    gtk_widget_set_tooltip_text(menu_button, "Main Menu");
    adw_header_bar_pack_end(ADW_HEADER_BAR(header_bar), menu_button);
    g_object_unref(primary_menu);

    state->view_switcher_bar = adw_view_switcher_bar_new();
    adw_view_switcher_bar_set_stack(ADW_VIEW_SWITCHER_BAR(state->view_switcher_bar), ADW_VIEW_STACK(view_stack));
    adw_view_switcher_bar_set_reveal(ADW_VIEW_SWITCHER_BAR(state->view_switcher_bar), FALSE);
    adw_toolbar_view_add_bottom_bar(ADW_TOOLBAR_VIEW(root_toolbar_view), state->view_switcher_bar);

    state->toast_overlay = adw_toast_overlay_new();
    gtk_widget_set_vexpand(state->toast_overlay, TRUE);
    adw_toast_overlay_set_child(ADW_TOAST_OVERLAY(state->toast_overlay), view_stack);
    adw_toolbar_view_set_content(ADW_TOOLBAR_VIEW(root_toolbar_view), state->toast_overlay);
    g_signal_connect(view_stack, "notify::visible-child-name", G_CALLBACK(on_stack_page_changed), state);

    /* --- PAGE 1: DEBLOAT --- */
    state->split_view = adw_navigation_split_view_new();
    adw_navigation_split_view_set_min_sidebar_width(ADW_NAVIGATION_SPLIT_VIEW(state->split_view), 255);
    adw_navigation_split_view_set_max_sidebar_width(ADW_NAVIGATION_SPLIT_VIEW(state->split_view), 340);
    adw_navigation_split_view_set_sidebar_width_fraction(ADW_NAVIGATION_SPLIT_VIEW(state->split_view), 0.27);
    adw_view_stack_add_titled_with_icon(
        ADW_VIEW_STACK(view_stack), state->split_view, "debloat", "Debloat", "view-list-symbolic"
    );

    GtkWidget *sidebar_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    gtk_widget_set_margin_start(sidebar_box, 12);
    gtk_widget_set_margin_end(sidebar_box, 12);
    gtk_widget_set_margin_top(sidebar_box, 12);
    gtk_widget_set_margin_bottom(sidebar_box, 12);

    GtkWidget *adb_header = gtk_label_new("Connected Device");
    gtk_widget_add_css_class(adb_header, "heading");
    gtk_label_set_xalign(GTK_LABEL(adb_header), 0.0);
    gtk_widget_set_margin_start(adb_header, 4);
    gtk_box_append(GTK_BOX(sidebar_box), adb_header);

    GtkWidget *adb_hbox = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_box_append(GTK_BOX(sidebar_box), adb_hbox);

    state->device_model = gtk_string_list_new(NULL);
    gtk_string_list_append(state->device_model, "Select device...");
    state->device_dropdown = gtk_drop_down_new(G_LIST_MODEL(state->device_model), NULL);
    gtk_widget_set_hexpand(state->device_dropdown, TRUE);
    g_signal_connect(state->device_dropdown, "notify::selected", G_CALLBACK(on_adb_device_selected), state);
    gtk_box_append(GTK_BOX(adb_hbox), state->device_dropdown);

    state->wireless_button = gtk_button_new_from_icon_name("network-wireless-symbolic");
    gtk_widget_set_tooltip_text(state->wireless_button, "Wireless ADB (Pair / Connect)");
    g_signal_connect(state->wireless_button, "clicked", G_CALLBACK(on_wireless_clicked), state);
    gtk_box_append(GTK_BOX(adb_hbox), state->wireless_button);

    state->refresh_button = gtk_button_new_from_icon_name("view-refresh-symbolic");
    gtk_widget_set_tooltip_text(state->refresh_button, "Refresh ADB Device List");
    g_signal_connect(state->refresh_button, "clicked", G_CALLBACK(on_refresh_devices_clicked), state);
    gtk_box_append(GTK_BOX(adb_hbox), state->refresh_button);

    state->device_status_label = gtk_label_new("Connect a device to begin.");
    gtk_label_set_xalign(GTK_LABEL(state->device_status_label), 0.0);
    gtk_label_set_wrap(GTK_LABEL(state->device_status_label), TRUE);
    gtk_widget_set_margin_start(state->device_status_label, 4);
    gtk_widget_add_css_class(state->device_status_label, "caption");
    gtk_widget_add_css_class(state->device_status_label, "dim-label");
    gtk_box_append(GTK_BOX(sidebar_box), state->device_status_label);

    GtkWidget *device_header = gtk_label_new("Categories");
    gtk_widget_add_css_class(device_header, "heading");
    gtk_label_set_xalign(GTK_LABEL(device_header), 0.0);
    gtk_widget_set_margin_start(device_header, 4);
    gtk_widget_set_margin_top(device_header, 12);
    gtk_box_append(GTK_BOX(sidebar_box), device_header);

    state->device_list_box = gtk_list_box_new();
    gtk_widget_add_css_class(state->device_list_box, "navigation-sidebar");
    gtk_list_box_set_selection_mode(GTK_LIST_BOX(state->device_list_box), GTK_SELECTION_SINGLE);
    g_signal_connect(state->device_list_box, "row-selected", G_CALLBACK(on_device_selected), state);

    GtkWidget *device_scrolled = gtk_scrolled_window_new();
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(device_scrolled), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(device_scrolled), state->device_list_box);
    gtk_widget_set_vexpand(device_scrolled, TRUE);
    gtk_box_append(GTK_BOX(sidebar_box), device_scrolled);

    adw_navigation_split_view_set_sidebar(
        ADW_NAVIGATION_SPLIT_VIEW(state->split_view),
        adw_navigation_page_new(sidebar_box, "Devices")
    );

    /* Content pane */
    GtkWidget *content_toolbar_view = adw_toolbar_view_new();
    GtkWidget *content_top_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
    gtk_widget_set_margin_start(content_top_box, 18);
    gtk_widget_set_margin_end(content_top_box, 18);
    gtk_widget_set_margin_top(content_top_box, 14);
    gtk_widget_set_margin_bottom(content_top_box, 8);

    GtkWidget *title_hbox = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_box_append(GTK_BOX(content_top_box), title_hbox);

    GtkWidget *back_button = gtk_button_new_from_icon_name("go-previous-symbolic");
    gtk_widget_set_tooltip_text(back_button, "Back to Categories");
    gtk_widget_add_css_class(back_button, "flat");
    gtk_widget_set_visible(back_button, FALSE);
    g_signal_connect(back_button, "clicked", G_CALLBACK(on_sidebar_back_clicked), state);
    gtk_box_append(GTK_BOX(title_hbox), back_button);

    state->content_title_label = gtk_label_new("All Bloat");
    gtk_widget_add_css_class(state->content_title_label, "title-2");
    gtk_label_set_xalign(GTK_LABEL(state->content_title_label), 0.0);
    gtk_box_append(GTK_BOX(title_hbox), state->content_title_label);

    GtkWidget *controls_hbox = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_box_append(GTK_BOX(content_top_box), controls_hbox);

    state->search_entry = gtk_search_entry_new();
    gtk_search_entry_set_placeholder_text(GTK_SEARCH_ENTRY(state->search_entry), "Filter by name, package, or tag...");
    gtk_search_entry_set_key_capture_widget(GTK_SEARCH_ENTRY(state->search_entry), GTK_WIDGET(state->window));
    gtk_widget_set_hexpand(state->search_entry, TRUE);
    g_signal_connect(state->search_entry, "search-changed", G_CALLBACK(on_search_changed), state);
    gtk_box_append(GTK_BOX(controls_hbox), state->search_entry);

    state->installed_only_toggle = gtk_toggle_button_new_with_label("Installed Only");
    gtk_widget_set_tooltip_text(state->installed_only_toggle, "Show only packages installed on the selected device");
    g_signal_connect(state->installed_only_toggle, "toggled", G_CALLBACK(on_installed_only_toggled), state);
    gtk_box_append(GTK_BOX(controls_hbox), state->installed_only_toggle);

    state->select_all_button = gtk_button_new_with_label("Select All");
    g_signal_connect(state->select_all_button, "clicked", G_CALLBACK(on_select_all_clicked), state);
    gtk_box_append(GTK_BOX(controls_hbox), state->select_all_button);

    state->deselect_all_button = gtk_button_new_with_label("Clear");
    gtk_widget_add_css_class(state->deselect_all_button, "flat");
    g_signal_connect(state->deselect_all_button, "clicked", G_CALLBACK(on_deselect_all_clicked), state);
    gtk_box_append(GTK_BOX(controls_hbox), state->deselect_all_button);

    /* Scrollable filter chips bar */
    static const struct { const gchar *label; const gchar *tag; } chips[] = {
        { "All", "all" },
        { "Safe", "safe" },
        { "Ads", "ads" },
        { "Telemetry", "telemetry" },
        { "Store", "store" },
        { "Carrier", "carrier" },
        { "AI", "ai" },
        { "Cloud", "cloud" },
        { "Gaming", "gaming" },
        { "Social", "social" },
        { "Legacy", "legacy" },
    };
    GtkWidget *chips_box = adw_wrap_box_new();
    adw_wrap_box_set_child_spacing(ADW_WRAP_BOX(chips_box), 6);
    adw_wrap_box_set_line_spacing(ADW_WRAP_BOX(chips_box), 6);
    for (gsize c = 0; c < G_N_ELEMENTS(chips); c++) {
        GtkWidget *chip = gtk_toggle_button_new_with_label(chips[c].label);
        gtk_widget_add_css_class(chip, "filter-chip");
        g_object_set_data(G_OBJECT(chip), "filter-tag", (gpointer)chips[c].tag);
        if (c == 0) gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(chip), TRUE);
        g_signal_connect(chip, "toggled", G_CALLBACK(on_filter_chip_toggled), state);
        g_ptr_array_add(state->filter_chip_buttons, chip);
        adw_wrap_box_append(ADW_WRAP_BOX(chips_box), chip);
    }
    gtk_box_append(GTK_BOX(content_top_box), chips_box);

    GtkWidget *top_clamp = adw_clamp_new();
    adw_clamp_set_maximum_size(ADW_CLAMP(top_clamp), 980);
    adw_clamp_set_tightening_threshold(ADW_CLAMP(top_clamp), 640);
    adw_clamp_set_child(ADW_CLAMP(top_clamp), content_top_box);
    adw_toolbar_view_add_top_bar(ADW_TOOLBAR_VIEW(content_toolbar_view), top_clamp);

    state->app_list_box = gtk_list_box_new();
    gtk_widget_add_css_class(state->app_list_box, "boxed-list");
    gtk_list_box_set_selection_mode(GTK_LIST_BOX(state->app_list_box), GTK_SELECTION_NONE);

    GtkWidget *empty_apps = adw_status_page_new();
    adw_status_page_set_icon_name(ADW_STATUS_PAGE(empty_apps), "edit-find-symbolic");
    adw_status_page_set_title(ADW_STATUS_PAGE(empty_apps), "No Matching Packages");
    adw_status_page_set_description(ADW_STATUS_PAGE(empty_apps), "Try selecting the 'All' chip, clearing search, or turning off Installed Only.");
    gtk_list_box_set_placeholder(GTK_LIST_BOX(state->app_list_box), empty_apps);

    GtkWidget *list_wrap = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_set_margin_start(list_wrap, 18);
    gtk_widget_set_margin_end(list_wrap, 18);
    gtk_widget_set_margin_top(list_wrap, 4);
    gtk_widget_set_margin_bottom(list_wrap, 18);
    gtk_box_append(GTK_BOX(list_wrap), state->app_list_box);

    GtkWidget *list_clamp = adw_clamp_new();
    adw_clamp_set_maximum_size(ADW_CLAMP(list_clamp), 980);
    adw_clamp_set_tightening_threshold(ADW_CLAMP(list_clamp), 640);
    adw_clamp_set_child(ADW_CLAMP(list_clamp), list_wrap);

    GtkWidget *app_scrolled = gtk_scrolled_window_new();
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(app_scrolled), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(app_scrolled), list_clamp);
    gtk_widget_set_vexpand(app_scrolled, TRUE);
    adw_toolbar_view_set_content(ADW_TOOLBAR_VIEW(content_toolbar_view), app_scrolled);

    state->action_bar = gtk_action_bar_new();
    gtk_action_bar_set_revealed(GTK_ACTION_BAR(state->action_bar), FALSE);
    adw_toolbar_view_add_bottom_bar(ADW_TOOLBAR_VIEW(content_toolbar_view), state->action_bar);

    state->status_label = gtk_label_new("Select apps to remove or disable.");
    gtk_action_bar_pack_start(GTK_ACTION_BAR(state->action_bar), state->status_label);

    const char *mode_labels[] = { "Auto (Uninstall)", "Disable Only", NULL };
    state->mode_dropdown = gtk_drop_down_new_from_strings(mode_labels);
    gtk_widget_set_tooltip_text(state->mode_dropdown, "Auto skips straight to Disable for 'disable-only' packages");
    g_signal_connect(state->mode_dropdown, "notify::selected", G_CALLBACK(on_mode_changed), state);
    gtk_action_bar_pack_end(GTK_ACTION_BAR(state->action_bar), state->mode_dropdown);

    state->debloat_button = gtk_button_new_with_label("Apply");
    gtk_widget_add_css_class(state->debloat_button, "destructive-action");
    gtk_widget_add_css_class(state->debloat_button, "pill");
    gtk_action_bar_pack_end(GTK_ACTION_BAR(state->action_bar), state->debloat_button);
    g_signal_connect(state->debloat_button, "clicked", G_CALLBACK(on_debloat_clicked), state);

    state->content_page = adw_navigation_page_new(content_toolbar_view, "All Bloat");
    adw_navigation_split_view_set_content(ADW_NAVIGATION_SPLIT_VIEW(state->split_view), state->content_page);

    /* Responsive breakpoint */
    AdwBreakpoint *bp = adw_breakpoint_new(
        adw_breakpoint_condition_new_length(ADW_BREAKPOINT_CONDITION_MAX_WIDTH, 720, ADW_LENGTH_UNIT_SP)
    );
    GValue val_true = G_VALUE_INIT;
    g_value_init(&val_true, G_TYPE_BOOLEAN);
    g_value_set_boolean(&val_true, TRUE);
    adw_breakpoint_add_setter(bp, G_OBJECT(state->split_view), "collapsed", &val_true);
    adw_breakpoint_add_setter(bp, G_OBJECT(state->view_switcher_bar), "reveal", &val_true);
    adw_breakpoint_add_setter(bp, G_OBJECT(back_button), "visible", &val_true);
    g_value_unset(&val_true);

    GValue val_title = G_VALUE_INIT;
    g_value_init(&val_title, G_TYPE_STRING);
    g_value_set_string(&val_title, "title");
    adw_breakpoint_add_setter(bp, G_OBJECT(header_title_stack), "visible-child-name", &val_title);
    g_value_unset(&val_title);
    adw_application_window_add_breakpoint(state->window, bp);

    /* --- PAGE 2: UNDO --- */
    GtkWidget *undo_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 18);
    gtk_widget_set_margin_start(undo_box, 18);
    gtk_widget_set_margin_end(undo_box, 18);
    gtk_widget_set_margin_top(undo_box, 24);
    gtk_widget_set_margin_bottom(undo_box, 24);

    GtkWidget *undo_group = adw_preferences_group_new();
    adw_preferences_group_set_title(ADW_PREFERENCES_GROUP(undo_group), "Removed or Disabled Packages");
    adw_preferences_group_set_description(
        ADW_PREFERENCES_GROUP(undo_group),
        "Shared between GUI and CLI — restore individual apps or everything at once."
    );
    state->restore_all_button = gtk_button_new_with_label("Restore All");
    gtk_widget_set_valign(state->restore_all_button, GTK_ALIGN_CENTER);
    gtk_widget_add_css_class(state->restore_all_button, "suggested-action");
    gtk_widget_set_sensitive(state->restore_all_button, FALSE);
    g_signal_connect(state->restore_all_button, "clicked", G_CALLBACK(on_restore_all_clicked), state);
    adw_preferences_group_set_header_suffix(ADW_PREFERENCES_GROUP(undo_group), state->restore_all_button);
    gtk_box_append(GTK_BOX(undo_box), undo_group);

    state->uninstalled_list_box = gtk_list_box_new();
    gtk_widget_add_css_class(state->uninstalled_list_box, "boxed-list");
    gtk_list_box_set_selection_mode(GTK_LIST_BOX(state->uninstalled_list_box), GTK_SELECTION_NONE);

    GtkWidget *empty_undo = adw_status_page_new();
    adw_status_page_set_icon_name(ADW_STATUS_PAGE(empty_undo), "edit-undo-symbolic");
    adw_status_page_set_title(ADW_STATUS_PAGE(empty_undo), "No Removed Packages");
    adw_status_page_set_description(ADW_STATUS_PAGE(empty_undo), "Apps you remove or disable on the selected device will appear here.");
    gtk_list_box_set_placeholder(GTK_LIST_BOX(state->uninstalled_list_box), empty_undo);
    adw_preferences_group_add(ADW_PREFERENCES_GROUP(undo_group), state->uninstalled_list_box);

    GtkWidget *undo_clamp = adw_clamp_new();
    adw_clamp_set_maximum_size(ADW_CLAMP(undo_clamp), 820);
    adw_clamp_set_tightening_threshold(ADW_CLAMP(undo_clamp), 560);
    adw_clamp_set_child(ADW_CLAMP(undo_clamp), undo_box);

    GtkWidget *undo_scrolled = gtk_scrolled_window_new();
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(undo_scrolled), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(undo_scrolled), undo_clamp);
    adw_view_stack_add_titled_with_icon(ADW_VIEW_STACK(view_stack), undo_scrolled, "undo", "Undo", "edit-undo-symbolic");

    /* --- PAGE 3: DEBUG --- */
    GtkWidget *debug_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 18);
    gtk_widget_set_margin_start(debug_box, 18);
    gtk_widget_set_margin_end(debug_box, 18);
    gtk_widget_set_margin_top(debug_box, 24);
    gtk_widget_set_margin_bottom(debug_box, 24);

    GtkWidget *debug_group = adw_preferences_group_new();
    adw_preferences_group_set_title(ADW_PREFERENCES_GROUP(debug_group), "ADB Shell Command");
    adw_preferences_group_set_description(
        ADW_PREFERENCES_GROUP(debug_group),
        "Enter a shell command (e.g. pm list packages -e). Prefix 'adb -s <serial> shell' is added automatically."
    );
    gtk_box_append(GTK_BOX(debug_box), debug_group);

    state->debug_command_entry = adw_entry_row_new();
    adw_preferences_row_set_title(ADW_PREFERENCES_ROW(state->debug_command_entry), "Command");
    g_signal_connect(state->debug_command_entry, "entry-activated", G_CALLBACK(on_debug_entry_activated), state);

    state->debug_run_button = gtk_button_new_with_label("Execute");
    gtk_widget_set_valign(state->debug_run_button, GTK_ALIGN_CENTER);
    gtk_widget_add_css_class(state->debug_run_button, "suggested-action");
    g_signal_connect(state->debug_run_button, "clicked", G_CALLBACK(on_run_debug_command_clicked), state);
    adw_entry_row_add_suffix(ADW_ENTRY_ROW(state->debug_command_entry), state->debug_run_button);
    adw_preferences_group_add(ADW_PREFERENCES_GROUP(debug_group), state->debug_command_entry);

    GtkWidget *output_header = gtk_label_new("Command Output");
    gtk_widget_add_css_class(output_header, "heading");
    gtk_label_set_xalign(GTK_LABEL(output_header), 0.0);
    gtk_box_append(GTK_BOX(debug_box), output_header);

    GtkWidget *debug_scrolled = gtk_scrolled_window_new();
    gtk_widget_set_vexpand(debug_scrolled, TRUE);
    gtk_widget_set_size_request(debug_scrolled, -1, 320);
    gtk_widget_add_css_class(debug_scrolled, "card");
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(debug_scrolled), GTK_POLICY_AUTOMATIC, GTK_POLICY_AUTOMATIC);
    gtk_box_append(GTK_BOX(debug_box), debug_scrolled);

    GtkWidget *debug_output_view = gtk_text_view_new();
    gtk_widget_add_css_class(debug_output_view, "monospace");
    gtk_widget_add_css_class(debug_output_view, "debug-output");
    gtk_text_view_set_editable(GTK_TEXT_VIEW(debug_output_view), FALSE);
    gtk_text_view_set_cursor_visible(GTK_TEXT_VIEW(debug_output_view), FALSE);
    gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(debug_output_view), GTK_WRAP_WORD_CHAR);
    state->debug_output_buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(debug_output_view));
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(debug_scrolled), debug_output_view);

    GtkWidget *debug_clamp = adw_clamp_new();
    adw_clamp_set_maximum_size(ADW_CLAMP(debug_clamp), 860);
    adw_clamp_set_tightening_threshold(ADW_CLAMP(debug_clamp), 600);
    adw_clamp_set_child(ADW_CLAMP(debug_clamp), debug_box);

    GtkWidget *debug_page_scrolled = gtk_scrolled_window_new();
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(debug_page_scrolled), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(debug_page_scrolled), debug_clamp);
    adw_view_stack_add_titled_with_icon(ADW_VIEW_STACK(view_stack), debug_page_scrolled, "debug", "Debug", "utilities-terminal-symbolic");

    /* --- PAGE 4: EXPERIMENTAL --- */
    state->experimental_view = experimental_new(GTK_WINDOW(state->window), on_experimental_toast, state);
    adw_view_stack_add_titled_with_icon(
        ADW_VIEW_STACK(view_stack),
        experimental_get_widget(state->experimental_view),
        "experimental",
        "Experimental",
        "applications-science-symbolic"
    );

    /* Load local/embedded packages, populate UI, discover ADB devices, and autofetch updates */
    state->packages_key_file = packages_load_default(state->packages_override, NULL);
    update_device_list(state);
    update_app_list(state);
    populate_adb_devices_async(state);

    gtk_window_present(GTK_WINDOW(state->window));
    if (!state->no_update && !state->packages_override) {
        trigger_package_update_async(state, FALSE);
    }
}

static void on_shutdown(GtkApplication *app, gpointer user_data) {
    (void)app;
    (void)user_data;
    if (!app_state) return;

    experimental_free(app_state->experimental_view);
    app_state->experimental_view = NULL;

    g_free(app_state->packages_override);
    g_free(app_state->selected_device_id);
    g_free(app_state->selected_manufacturer_id);
    g_free(app_state->active_filter_chip);
    g_list_free(app_state->pending_debloat_queue);

    if (app_state->debloat_error_log) g_string_free(app_state->debloat_error_log, TRUE);
    if (app_state->packages_key_file) g_key_file_free(app_state->packages_key_file);
    if (app_state->installed_packages_set) g_hash_table_destroy(app_state->installed_packages_set);
    if (app_state->device_model) g_object_unref(app_state->device_model);
    if (app_state->filter_chip_buttons) g_ptr_array_free(app_state->filter_chip_buttons, TRUE);
    if (app_state->category_rows) g_ptr_array_free(app_state->category_rows, TRUE);

    g_list_free_full(app_state->uninstalled_app_list, (GDestroyNotify)app_item_free);
    g_list_free_full(app_state->app_list, (GDestroyNotify)app_item_free);
    g_free(app_state);
    app_state = NULL;
}

int ui_run(int argc, char **argv, const AppOptions *opts) {
    app_state = g_new0(AppState, 1);
    if (opts) {
        app_state->packages_override = g_strdup(opts->packages_override);
        app_state->no_update = opts->no_update;
    }

    AdwApplication *app = adw_application_new(APP_ID, G_APPLICATION_DEFAULT_FLAGS);
    g_signal_connect(app, "activate", G_CALLBACK(activate), app_state);
    g_signal_connect(app, "shutdown", G_CALLBACK(on_shutdown), NULL);

    /* Pass only argv[0] so GTK doesn't complain about already-parsed CLI options (--no-update, --packages) */
    char *gtk_argv[] = { argv[0], NULL };
    (void)argc;
    int status = g_application_run(G_APPLICATION(app), 1, gtk_argv);
    g_object_unref(app);
    return status;
}
