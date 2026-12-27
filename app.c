#include <gtk/gtk.h>
#include <adwaita.h>
#include <glib/glist.h>
#include <gio/gio.h>
#include <sys/wait.h>

#ifndef APP_VERSION
#define APP_VERSION "1.0.0"
#endif

// --- STRUCTS AND DATA MANAGEMENT ---

typedef enum {
    RISK_SAFE = 0,
    RISK_CAUTION = 1
} RiskLevel;

typedef struct {
    gchar *package_name;
    gchar *display_name;
    gchar *description;
    gchar *flags;
    RiskLevel risk;
    gboolean is_selected;
    gboolean is_installed_on_device;
    gchar *action_taken; // "uninstalled" or "disabled" when in Undo list
    GtkWidget *check_button;
    GtkWidget *install_badge;
    GtkWidget *main_list_row;
    GtkWidget *uninstalled_list_row;
} AppItem;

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
    GtkWidget *status_label;
    GtkWidget *search_entry;
    GtkWidget *installed_only_toggle;
    GtkWidget *select_all_button;
    GtkWidget *deselect_all_button;

    // ADB Device selection
    GtkWidget *device_dropdown;
    GtkWidget *refresh_button;
    GtkStringList *device_model;
    GtkWidget *device_status_label;

    // State variables
    gchar *selected_device_id;
    gchar *selected_manufacturer_id;
    GKeyFile *packages_key_file;
    GList *app_list;
    GHashTable *installed_packages_set; // gchar* package_name -> GINT_TO_POINTER(1)
    guint device_generation;
    guint undo_generation;

    // "Undo" page state
    GList *uninstalled_app_list;
    GtkWidget *uninstalled_list_box;

    // "Debug" page widgets
    GtkWidget *debug_command_entry;
    GtkWidget *debug_run_button;
    GtkTextBuffer *debug_output_buffer;

    // Async batch debloat state
    gboolean is_debloating;
    GList *pending_debloat_queue;
    gint debloat_total;
    gint debloat_done;
    gint debloat_success;
    gint debloat_failed;
    GString *debloat_error_log;
} AppState;

static AppState *app_state = NULL;

// --- FUNCTION PROTOTYPES ---
static void update_app_list(AppState *state);
static void update_action_bar_visibility(AppState *state);
static void populate_adb_devices_async(AppState *state);
static void on_adb_device_selected(GtkDropDown *dropdown, GParamSpec *pspec, AppState *state);
static void on_reinstall_clicked(GtkButton *button, AppItem *item);
static void add_row_to_uninstalled_list(AppState *state, AppItem *item);
static void on_about_clicked(GtkButton *button, GtkWindow *parent);
static void show_welcome_dialog(GtkWindow *parent);
static void on_run_debug_command_clicked(GtkButton *button, AppState *state);
static void on_refresh_devices_clicked(GtkButton *button, AppState *state);
static void detect_and_select_manufacturer_async(AppState *state);
static void query_installed_packages_async(AppState *state);
static void save_undo_state_for_device(AppState *state);
static void load_undo_state_for_device(AppState *state);
static void refresh_app_install_badges(AppState *state);
static void on_search_changed(GtkSearchEntry *entry, AppState *state);
static void start_next_debloat_item(AppState *state);
static void show_toast(AppState *state, const gchar *message);

// --- PACKAGE DATA LOADER (packages.ini) ---

static gchar *resolve_packages_ini_path(void) {
    const gchar *env_path = g_getenv("DEBLOATER_PACKAGES_INI");
    if (env_path && g_file_test(env_path, G_FILE_TEST_IS_REGULAR)) {
        return g_strdup(env_path);
    }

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
        const gchar *appdir_rel[] = { "usr/share/debloater/packages.ini", "packages.ini", NULL };
        for (int i = 0; appdir_rel[i] != NULL; i++) {
            gchar *candidate = g_build_filename(appdir, appdir_rel[i], NULL);
            if (g_file_test(candidate, G_FILE_TEST_IS_REGULAR)) {
                return candidate;
            }
            g_free(candidate);
        }
    }

    gchar *user_cfg = g_build_filename(g_get_user_data_dir(), "android-debloater", "packages.ini", NULL);
    if (g_file_test(user_cfg, G_FILE_TEST_IS_REGULAR)) {
        return user_cfg;
    }
    g_free(user_cfg);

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

static void load_packages_ini(AppState *state) {
    GKeyFile *kf = g_key_file_new();
    GError *error = NULL;
    gchar *path = resolve_packages_ini_path();

    if (path) {
        if (g_key_file_load_from_file(kf, path, G_KEY_FILE_NONE, &error)) {
            state->packages_key_file = kf;
            g_free(path);
            return;
        }
        g_warning("Failed to load %s: %s", path, error ? error->message : "unknown error");
        g_clear_error(&error);
        g_free(path);
    }

    GBytes *embedded = g_resources_lookup_data("/com/KushagraKarira/debloater/packages.ini", G_RESOURCE_LOOKUP_FLAGS_NONE, &error);
    if (embedded) {
        if (g_key_file_load_from_bytes(kf, embedded, G_KEY_FILE_NONE, &error)) {
            state->packages_key_file = kf;
            g_bytes_unref(embedded);
            return;
        }
        g_warning("Failed to parse embedded packages.ini: %s", error ? error->message : "unknown error");
        g_clear_error(&error);
        g_bytes_unref(embedded);
    } else {
        g_warning("Could not locate external or embedded packages.ini: %s", error ? error->message : "not found");
        g_clear_error(&error);
    }

    g_key_file_free(kf);
}

// --- HELPER FUNCTIONS ---

static void app_item_free(AppItem *item) {
    if (!item) return;
    g_free(item->package_name);
    g_free(item->display_name);
    g_free(item->description);
    g_free(item->flags);
    g_free(item->action_taken);
    g_free(item);
}

static gchar *get_device_undo_file_path(const gchar *device_id) {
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

static void save_undo_state_for_device(AppState *state) {
    if (!state->selected_device_id) return;
    gchar *path = get_device_undo_file_path(state->selected_device_id);
    if (!path) return;

    GKeyFile *kf = g_key_file_new();
    gint idx = 0;
    for (GList *l = state->uninstalled_app_list; l != NULL; l = l->next) {
        AppItem *item = (AppItem *)l->data;
        gchar *group = g_strdup_printf("item_%d", idx++);
        g_key_file_set_string(kf, group, "display_name", item->display_name ? item->display_name : "");
        g_key_file_set_string(kf, group, "package_name", item->package_name ? item->package_name : "");
        g_key_file_set_string(kf, group, "action_taken", item->action_taken ? item->action_taken : "uninstalled");
        g_free(group);
    }

    GError *error = NULL;
    if (!g_key_file_save_to_file(kf, path, &error)) {
        g_warning("Failed to save undo state: %s", error->message);
        g_error_free(error);
    }
    g_key_file_free(kf);
    g_free(path);
}

static void clear_uninstalled_list_ui_and_data(AppState *state) {
    state->undo_generation++;
    GtkListBoxRow *row;
    while ((row = gtk_list_box_get_row_at_index(GTK_LIST_BOX(state->uninstalled_list_box), 0))) {
        gtk_list_box_remove(GTK_LIST_BOX(state->uninstalled_list_box), GTK_WIDGET(row));
    }
    g_list_free_full(state->uninstalled_app_list, (GDestroyNotify)app_item_free);
    state->uninstalled_app_list = NULL;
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

static void set_debloat_controls_sensitive(AppState *state, gboolean sensitive) {
    if (state->device_dropdown) gtk_widget_set_sensitive(state->device_dropdown, sensitive);
    if (state->refresh_button) gtk_widget_set_sensitive(state->refresh_button, sensitive);
    if (state->device_list_box) gtk_widget_set_sensitive(state->device_list_box, sensitive);
    if (state->app_list_box) gtk_widget_set_sensitive(state->app_list_box, sensitive);
    if (state->search_entry) gtk_widget_set_sensitive(state->search_entry, sensitive);
    if (state->installed_only_toggle) gtk_widget_set_sensitive(state->installed_only_toggle, sensitive);
    if (state->select_all_button) gtk_widget_set_sensitive(state->select_all_button, sensitive);
    if (state->deselect_all_button) gtk_widget_set_sensitive(state->deselect_all_button, sensitive);
}

static void load_undo_state_for_device(AppState *state) {
    clear_uninstalled_list_ui_and_data(state);
    if (!state->selected_device_id) return;

    gchar *path = get_device_undo_file_path(state->selected_device_id);
    if (!path || !g_file_test(path, G_FILE_TEST_EXISTS)) {
        g_free(path);
        return;
    }

    GKeyFile *kf = g_key_file_new();
    GError *error = NULL;
    if (g_key_file_load_from_file(kf, path, G_KEY_FILE_NONE, &error)) {
        gsize len = 0;
        gchar **groups = g_key_file_get_groups(kf, &len);
        for (gsize i = 0; i < len; i++) {
            gchar *pkg = g_key_file_get_string(kf, groups[i], "package_name", NULL);
            gchar *disp = g_key_file_get_string(kf, groups[i], "display_name", NULL);
            gchar *act = g_key_file_get_string(kf, groups[i], "action_taken", NULL);
            if (pkg && *pkg != '\0') {
                AppItem *item = g_new0(AppItem, 1);
                item->package_name = pkg;
                item->display_name = disp ? disp : g_strdup(pkg);
                item->action_taken = act ? act : g_strdup("uninstalled");
                state->uninstalled_app_list = g_list_append(state->uninstalled_app_list, item);
                add_row_to_uninstalled_list(state, item);
            } else {
                g_free(pkg);
                g_free(disp);
                g_free(act);
            }
        }
        g_strfreev(groups);
    } else if (error) {
        g_error_free(error);
    }

    g_key_file_free(kf);
    g_free(path);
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
        AppItem *item = (AppItem *)l->data;
        if (is_item_selected_and_visible(item)) {
            selected_count++;
        }
    }

    if (selected_count > 0 && state->selected_device_id != NULL) {
        gtk_action_bar_set_revealed(GTK_ACTION_BAR(state->action_bar), TRUE);
        gchar *label_text = g_strdup_printf(
            "%d app(s) selected on %s",
            selected_count,
            state->selected_device_id
        );
        gtk_label_set_text(GTK_LABEL(state->status_label), label_text);
        g_free(label_text);
        gtk_widget_set_sensitive(state->debloat_button, TRUE);
    } else if (state->selected_device_id == NULL) {
        gtk_action_bar_set_revealed(GTK_ACTION_BAR(state->action_bar), FALSE);
    } else {
        gtk_action_bar_set_revealed(GTK_ACTION_BAR(state->action_bar), TRUE);
        gtk_label_set_text(GTK_LABEL(state->status_label), "Select apps from the list to remove.");
        gtk_widget_set_sensitive(state->debloat_button, FALSE);
    }
}

// --- ASYNC ADB RUNNER HELPER ---

typedef struct {
    gint exit_status; // Raw wait status from g_subprocess_get_status()
    gchar *stdout_str;
    gchar *stderr_str;
} AdbResult;

static void adb_result_free(AdbResult *res) {
    if (!res) return;
    g_free(res->stdout_str);
    g_free(res->stderr_str);
    g_free(res);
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

static void run_adb_async(
    const gchar *const *argv,
    GAsyncReadyCallback callback,
    gpointer user_data
) {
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

static gboolean parse_adb_result(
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

    if (out_exit_status) {
        *out_exit_status = result->exit_status;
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

// --- CALLBACKS ---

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
        "To use this tool, you must enable USB Debugging (ADB) on your device.\n\n"
        "1. Go to Settings > About Phone.\n"
        "2. Tap on Build Number 7 times until you see 'You are now a developer!'.\n"
        "3. Go back to Settings > System > Developer options.\n"
        "4. Find and turn on USB debugging.\n"
        "5. Connect your phone to your computer via USB.\n"
        "6. Allow 'USB debugging?' when prompted on your phone.";

    GtkWidget *label = gtk_label_new(instructions);
    gtk_label_set_wrap(GTK_LABEL(label), TRUE);
    gtk_label_set_xalign(GTK_LABEL(label), 0.0);
    gtk_box_append(GTK_BOX(box), label);

    adw_alert_dialog_set_extra_child(ADW_ALERT_DIALOG(dialog), box);
    adw_alert_dialog_choose(ADW_ALERT_DIALOG(dialog), GTK_WIDGET(parent), NULL, NULL, NULL);
}

static void on_about_clicked(GtkButton *button, GtkWindow *parent) {
    (void)button;
    AdwDialog *dialog = adw_about_dialog_new();
    adw_about_dialog_set_application_name(ADW_ABOUT_DIALOG(dialog), "Android Debloater");
    adw_about_dialog_set_version(ADW_ABOUT_DIALOG(dialog), APP_VERSION " (Libadwaita)");
    adw_about_dialog_set_developer_name(ADW_ABOUT_DIALOG(dialog), "Kushagra Karira");
    adw_about_dialog_set_copyright(ADW_ABOUT_DIALOG(dialog), "GPL-3.0 2019-2026 Kushagra Karira");
    adw_about_dialog_set_license_type(ADW_ABOUT_DIALOG(dialog), GTK_LICENSE_GPL_3_0);
    adw_about_dialog_set_comments(ADW_ABOUT_DIALOG(dialog), "A GTK4/Libadwaita application for debloating Android devices using ADB.");
    adw_about_dialog_set_website(ADW_ABOUT_DIALOG(dialog), "https://kushagrakarira.com");
    adw_about_dialog_set_issue_url(ADW_ABOUT_DIALOG(dialog), "https://github.com/KushagraKarira/Debloat/issues");
    adw_about_dialog_add_link(ADW_ABOUT_DIALOG(dialog), "Project Link", "https://github.com/KushagraKarira/Debloat");
    adw_dialog_present(dialog, GTK_WIDGET(parent));
}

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

static void on_search_changed(GtkSearchEntry *entry, AppState *state) {
    const gchar *search_text = entry ? gtk_editable_get_text(GTK_EDITABLE(entry)) : "";
    gchar *lower_search = search_text ? g_utf8_strdown(search_text, -1) : g_strdup("");
    gboolean installed_only = state->installed_only_toggle &&
                              gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(state->installed_only_toggle)) &&
                              state->installed_packages_set != NULL;

    for (GList *l = state->app_list; l != NULL; l = l->next) {
        AppItem *item = (AppItem *)l->data;
        gboolean visible = TRUE;

        if (installed_only && !item->is_installed_on_device) {
            visible = FALSE;
        }

        if (visible && strlen(lower_search) > 0) {
            gchar *lower_display = g_utf8_strdown(item->display_name, -1);
            gchar *lower_pkg = g_utf8_strdown(item->package_name, -1);
            gchar *lower_desc = item->description ? g_utf8_strdown(item->description, -1) : NULL;
            gchar *lower_flags = item->flags ? g_utf8_strdown(item->flags, -1) : NULL;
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

static void on_device_selected(GtkListBox *list_box, GtkListBoxRow *row, AppState *state) {
    (void)list_box;
    if (!row) return;

    const gchar *manufacturer_id = (const gchar *)g_object_get_data(G_OBJECT(row), "device-id");
    if (!manufacturer_id) return;

    if (state->split_view) {
        adw_navigation_split_view_set_show_content(ADW_NAVIGATION_SPLIT_VIEW(state->split_view), TRUE);
    }

    if (g_strcmp0(state->selected_manufacturer_id, manufacturer_id) == 0) {
        return;
    }

    g_free(state->selected_manufacturer_id);
    state->selected_manufacturer_id = g_strdup(manufacturer_id);

    if (state->content_page) {
        adw_navigation_page_set_title(state->content_page, manufacturer_id);
    }
    if (state->content_title_label) {
        gtk_label_set_text(GTK_LABEL(state->content_title_label), manufacturer_id);
    }

    gtk_action_bar_set_revealed(GTK_ACTION_BAR(state->action_bar), FALSE);
    update_app_list(state);
}

typedef struct {
    AppState *state;
    guint generation;
} DeviceReqCtx;

static void on_manufacturer_detected_done(GObject *source, GAsyncResult *res, gpointer user_data) {
    DeviceReqCtx *req = (DeviceReqCtx *)user_data;
    AppState *state = req->state;
    guint req_gen = req->generation;
    g_free(req);

    gchar *stdout_str = NULL;
    gchar *stderr_str = NULL;
    GError *error = NULL;

    if (parse_adb_result(source, res, NULL, &stdout_str, &stderr_str, &error) && stdout_str &&
        req_gen == state->device_generation) {
        gchar *mfg = g_strstrip(g_ascii_strdown(stdout_str, -1));
        const gchar *matched_id = NULL;

        if (strstr(mfg, "samsung")) matched_id = "Samsung";
        else if (strstr(mfg, "xiaomi") || strstr(mfg, "redmi") || strstr(mfg, "poco")) matched_id = "Xiaomi";
        else if (strstr(mfg, "oneplus")) matched_id = "OnePlus";
        else if (strstr(mfg, "oppo")) matched_id = "Oppo";
        else if (strstr(mfg, "realme")) matched_id = "RealMe";
        else if (strstr(mfg, "vivo") || strstr(mfg, "iqoo")) matched_id = "Vivo";
        else if (strstr(mfg, "sony")) matched_id = "Sony";
        else if (strstr(mfg, "motorola")) matched_id = "Motorola";
        else if (strstr(mfg, "lenovo")) matched_id = "Lenovo";
        else if (strstr(mfg, "nokia") || strstr(mfg, "hmd")) matched_id = "Nokia";
        else if (strstr(mfg, "tcl") || strstr(mfg, "alcatel")) matched_id = "TCL";
        else if (strstr(mfg, "zte") || strstr(mfg, "nubia")) matched_id = "ZTE";
        else if (strstr(mfg, "google")) matched_id = "Google";
        else if (strstr(mfg, "honor")) matched_id = "Honor";
        else if (strstr(mfg, "huawei")) matched_id = "Huawei";
        else if (strstr(mfg, "nothing")) matched_id = "Nothing";
        else if (strstr(mfg, "tecno") || strstr(mfg, "infinix") || strstr(mfg, "itel") || strstr(mfg, "transsion")) matched_id = "Transsion";
        else if (strstr(mfg, "asus")) matched_id = "Asus";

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
        g_free(mfg);
    }

    if (error) g_error_free(error);
    g_free(stdout_str);
    g_free(stderr_str);
}

static void detect_and_select_manufacturer_async(AppState *state) {
    if (!state->selected_device_id) return;
    DeviceReqCtx *req = g_new0(DeviceReqCtx, 1);
    req->state = state;
    req->generation = state->device_generation;
    const gchar *argv[] = {
        "adb", "-s", state->selected_device_id, "shell", "getprop", "ro.product.manufacturer", NULL
    };
    run_adb_async(argv, on_manufacturer_detected_done, req);
}

static void refresh_app_install_badges(AppState *state) {
    for (GList *l = state->app_list; l != NULL; l = l->next) {
        AppItem *item = (AppItem *)l->data;
        if (state->installed_packages_set) {
            item->is_installed_on_device = g_hash_table_contains(
                state->installed_packages_set, item->package_name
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
            if (item->install_badge) {
                gtk_widget_set_visible(item->install_badge, FALSE);
            }
        }
    }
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

    if (parse_adb_result(source, res, NULL, &stdout_str, &stderr_str, &error) && stdout_str &&
        req_gen == state->device_generation) {
        if (state->installed_packages_set) {
            g_hash_table_destroy(state->installed_packages_set);
        }
        state->installed_packages_set = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);

        gchar **lines = g_strsplit(stdout_str, "\n", -1);
        for (int i = 0; lines[i] != NULL; i++) {
            gchar *line = g_strstrip(lines[i]);
            if (g_str_has_prefix(line, "package:")) {
                const gchar *pkg = line + strlen("package:");
                if (*pkg != '\0') {
                    g_hash_table_add(state->installed_packages_set, g_strdup(pkg));
                }
            }
        }
        g_strfreev(lines);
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
    const gchar *argv[] = {
        "adb", "-s", state->selected_device_id, "shell", "pm", "list", "packages", "--user", "0", NULL
    };
    run_adb_async(argv, on_installed_packages_queried, req);
}

static void on_adb_devices_populated(GObject *source, GAsyncResult *res, gpointer user_data) {
    AppState *state = (AppState *)user_data;
    gchar *stdout_str = NULL;
    gchar *stderr_str = NULL;
    gint exit_status = 0;
    GError *error = NULL;
    gint devices_found = 0;
    gint unauthorized_found = 0;
    gint offline_found = 0;

    if (!parse_adb_result(source, res, &exit_status, &stdout_str, &stderr_str, &error)) {
        if (error && g_error_matches(error, G_SPAWN_ERROR, G_SPAWN_ERROR_NOENT)) {
            gtk_label_set_text(GTK_LABEL(state->device_status_label), "Error: 'adb' command not found in PATH.");
        } else {
            gchar *err_msg = g_strdup_printf(
                "Error running adb: %s",
                (error && error->message) ? error->message : "unknown error"
            );
            gtk_label_set_text(GTK_LABEL(state->device_status_label), err_msg);
            g_free(err_msg);
        }
        if (error) g_error_free(error);
        g_free(stdout_str);
        g_free(stderr_str);
        return;
    }

    if (!WIFEXITED(exit_status) || WEXITSTATUS(exit_status) != 0) {
        const gchar *err_detail = stderr_str ? g_strstrip(stderr_str) : "";
        gchar *err_msg = g_strdup_printf(
            "ADB failed%s%s",
            *err_detail ? ": " : ".",
            *err_detail ? err_detail : ""
        );
        gtk_label_set_text(GTK_LABEL(state->device_status_label), err_msg);
        g_free(err_msg);
        g_free(stdout_str);
        g_free(stderr_str);
        return;
    }

    if (stdout_str) {
        gchar **lines = g_strsplit(stdout_str, "\n", -1);
        for (int i = 1; lines[i] != NULL; i++) {
            gchar **parts = g_strsplit(lines[i], "\t", 2);
            if (g_strv_length(parts) == 2) {
                gchar *device_id = g_strstrip(parts[0]);
                gchar *device_state = g_strstrip(parts[1]);

                if (g_strcmp0(device_state, "device") == 0) {
                    gtk_string_list_append(state->device_model, device_id);
                    devices_found++;
                } else if (g_strcmp0(device_state, "unauthorized") == 0) {
                    unauthorized_found++;
                } else if (g_strcmp0(device_state, "offline") == 0) {
                    offline_found++;
                }
            }
            g_strfreev(parts);
        }
        g_strfreev(lines);
    }

    gchar *status_msg;
    if (devices_found > 0) {
        status_msg = g_strdup_printf("Found %d authorized device(s). Select one to begin.", devices_found);
    } else if (unauthorized_found > 0) {
        status_msg = g_strdup_printf("Found %d unauthorized device(s). Allow USB Debugging on phone.", unauthorized_found);
    } else if (offline_found > 0) {
        status_msg = g_strdup_printf("Found %d offline device(s). Reconnect USB cable and refresh.", offline_found);
    } else {
        status_msg = g_strdup("No devices found. Connect via USB and refresh.");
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
    if (n_items > 1) {
        gtk_string_list_splice(state->device_model, 1, n_items - 1, NULL);
    }

    gtk_drop_down_set_selected(GTK_DROP_DOWN(state->device_dropdown), 0);
    g_free(state->selected_device_id);
    state->selected_device_id = NULL;

    if (state->installed_packages_set) {
        g_hash_table_destroy(state->installed_packages_set);
        state->installed_packages_set = NULL;
    }
    refresh_app_install_badges(state);
    clear_uninstalled_list_ui_and_data(state);

    const gchar *argv[] = {"adb", "devices", NULL};
    run_adb_async(argv, on_adb_devices_populated, state);
}

static void on_adb_device_selected(GtkDropDown *dropdown, GParamSpec *pspec, AppState *state) {
    (void)pspec;
    guint pos = gtk_drop_down_get_selected(dropdown);

    state->device_generation++;
    g_free(state->selected_device_id);
    state->selected_device_id = NULL;

    if (pos > 0) {
        const gchar *device_id = gtk_string_list_get_string(state->device_model, pos);
        state->selected_device_id = g_strdup(device_id);
        gtk_label_set_text(GTK_LABEL(state->device_status_label), "");
        detect_and_select_manufacturer_async(state);
        query_installed_packages_async(state);
        load_undo_state_for_device(state);
    } else {
        gtk_label_set_text(GTK_LABEL(state->device_status_label), "No device selected.");
        if (state->installed_packages_set) {
            g_hash_table_destroy(state->installed_packages_set);
            state->installed_packages_set = NULL;
        }
        refresh_app_install_badges(state);
        clear_uninstalled_list_ui_and_data(state);
    }

    update_action_bar_visibility(state);
}

static void on_refresh_devices_clicked(GtkButton *button, AppState *state) {
    (void)button;
    populate_adb_devices_async(state);
}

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
    gboolean ok = FALSE;

    gboolean ran = parse_adb_result(source, res, &exit_status, &stdout_str, &stderr_str, &error);

    if (ctx->undo_generation != ctx->state->undo_generation) {
        if (error) g_error_free(error);
        g_free(stdout_str);
        g_free(stderr_str);
        g_free(ctx);
        return;
    }

    if (ran && stdout_str) {
        gchar *s = g_strstrip(stdout_str);
        gboolean looks_failed = (strstr(s, "doesn't exist") != NULL) ||
                                (g_ascii_strncasecmp(s, "Failure", 7) == 0) ||
                                (g_ascii_strncasecmp(s, "Error", 5) == 0);
        if (!looks_failed &&
            (g_str_has_prefix(s, "Package") ||
             g_str_has_prefix(s, "Enabled") ||
             strstr(s, "installed for user") != NULL ||
             (WIFEXITED(exit_status) && WEXITSTATUS(exit_status) == 0 &&
              (!stderr_str || *g_strstrip(stderr_str) == '\0')))) {
            ok = TRUE;
        }
    }

    if (ok) {
        gchar *msg = g_strdup_printf("Restored %s", ctx->item->display_name);
        gtk_list_box_remove(GTK_LIST_BOX(ctx->state->uninstalled_list_box), ctx->item->uninstalled_list_row);
        ctx->state->uninstalled_app_list = g_list_remove(ctx->state->uninstalled_app_list, ctx->item);
        save_undo_state_for_device(ctx->state);
        query_installed_packages_async(ctx->state);
        app_item_free(ctx->item);
        show_toast(ctx->state, msg);
        g_free(msg);
    } else {
        gtk_widget_set_sensitive(GTK_WIDGET(ctx->button), TRUE);
        const gchar *reason = "unknown error";
        if (error && error->message && *error->message) {
            reason = error->message;
        } else if (stderr_str && *g_strstrip(stderr_str)) {
            reason = stderr_str;
        } else if (stdout_str && *g_strstrip(stdout_str)) {
            reason = stdout_str;
        }
        gchar *msg = g_strdup_printf("Failed to restore %s: %s", ctx->item->package_name, reason);
        show_toast(ctx->state, msg);
        g_free(msg);
    }

    if (error) g_error_free(error);
    g_free(stdout_str);
    g_free(stderr_str);
    g_free(ctx);
}

static void on_reinstall_clicked(GtkButton *button, AppItem *item) {
    if (!app_state || !app_state->selected_device_id) return;
    gtk_widget_set_sensitive(GTK_WIDGET(button), FALSE);

    ReinstallCtx *ctx = g_new0(ReinstallCtx, 1);
    ctx->button = button;
    ctx->item = item;
    ctx->state = app_state;
    ctx->undo_generation = app_state->undo_generation;

    if (g_strcmp0(item->action_taken, "disabled") == 0) {
        const gchar *argv[] = {
            "adb", "-s", app_state->selected_device_id,
            "shell", "pm", "enable", "--user", "0", item->package_name, NULL
        };
        run_adb_async(argv, on_restore_enable_done, ctx);
    } else {
        const gchar *argv[] = {
            "adb", "-s", app_state->selected_device_id,
            "shell", "cmd", "package", "install-existing", "--user", "0", item->package_name, NULL
        };
        run_adb_async(argv, on_restore_enable_done, ctx);
    }
}

static void add_row_to_uninstalled_list(AppState *state, AppItem *item) {
    GtkWidget *row = adw_action_row_new();
    adw_preferences_row_set_use_markup(ADW_PREFERENCES_ROW(row), FALSE);
    adw_preferences_row_set_title(ADW_PREFERENCES_ROW(row), item->display_name);

    gchar *sub = g_strdup_printf("%s  •  %s",
        item->package_name,
        g_strcmp0(item->action_taken, "disabled") == 0 ? "Disabled" : "Uninstalled"
    );
    adw_action_row_set_subtitle(ADW_ACTION_ROW(row), sub);
    adw_action_row_set_subtitle_lines(ADW_ACTION_ROW(row), 1);
    g_free(sub);

    GtkWidget *icon = gtk_image_new_from_icon_name("package-x-generic-symbolic");
    adw_action_row_add_prefix(ADW_ACTION_ROW(row), icon);

    GtkWidget *reinstall_button = gtk_button_new_with_label("Restore");
    gtk_widget_set_valign(reinstall_button, GTK_ALIGN_CENTER);
    gtk_widget_add_css_class(reinstall_button, "suggested-action");
    g_signal_connect(reinstall_button, "clicked", G_CALLBACK(on_reinstall_clicked), item);
    adw_action_row_add_suffix(ADW_ACTION_ROW(row), reinstall_button);

    item->uninstalled_list_row = row;
    gtk_list_box_append(GTK_LIST_BOX(state->uninstalled_list_box), row);
}

typedef struct {
    AppState *state;
    AppItem *item;
} DebloatStepCtx;

static void finish_debloat_item_success(AppState *state, AppItem *item, const gchar *mode) {
    state->debloat_success++;
    state->app_list = g_list_remove(state->app_list, item);
    gtk_list_box_remove(GTK_LIST_BOX(state->app_list_box), item->main_list_row);

    item->is_selected = FALSE;
    item->action_taken = g_strdup(mode);
    state->uninstalled_app_list = g_list_append(state->uninstalled_app_list, item);
    add_row_to_uninstalled_list(state, item);
    save_undo_state_for_device(state);

    if (state->installed_packages_set) {
        g_hash_table_remove(state->installed_packages_set, item->package_name);
    }
}

static void record_debloat_failure(AppState *state, const gchar *pkg, const gchar *reason) {
    if (!state->debloat_error_log) {
        state->debloat_error_log = g_string_new("");
    }
    g_string_append_printf(
        state->debloat_error_log,
        "• %s: %s\n",
        pkg,
        (reason && *reason) ? reason : "unknown error"
    );
}

static void on_disable_fallback_done(GObject *source, GAsyncResult *res, gpointer user_data) {
    DebloatStepCtx *ctx = (DebloatStepCtx *)user_data;
    AppState *state = ctx->state;
    AppItem *item = ctx->item;
    gchar *stdout_str = NULL;
    gchar *stderr_str = NULL;
    GError *error = NULL;
    gboolean disabled_ok = FALSE;

    if (parse_adb_result(source, res, NULL, &stdout_str, &stderr_str, &error) && stdout_str) {
        gchar *s = g_ascii_strdown(g_strstrip(stdout_str), -1);
        if (strstr(s, "disabled") != NULL) {
            disabled_ok = TRUE;
        }
        g_free(s);
    }

    if (disabled_ok) {
        finish_debloat_item_success(state, item, "disabled");
    } else {
        state->debloat_failed++;
        const gchar *reason = "uninstall and disable both failed";
        if (error && error->message && *error->message) {
            reason = error->message;
        } else if (stderr_str && *g_strstrip(stderr_str)) {
            reason = stderr_str;
        } else if (stdout_str && *g_strstrip(stdout_str)) {
            reason = stdout_str;
        }
        record_debloat_failure(state, item->package_name, reason);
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
    gboolean uninstalled_ok = FALSE;

    if (parse_adb_result(source, res, NULL, &stdout_str, &stderr_str, &error) && stdout_str) {
        gchar *s = g_strstrip(stdout_str);
        if (g_str_has_prefix(s, "Success")) {
            uninstalled_ok = TRUE;
        }
    }

    if (error) {
        record_debloat_failure(state, item->package_name, error->message);
        g_error_free(error);
        g_free(stdout_str);
        g_free(stderr_str);
        state->debloat_failed++;
        state->debloat_done++;
        g_free(ctx);
        start_next_debloat_item(state);
        return;
    }

    g_free(stdout_str);
    g_free(stderr_str);

    if (uninstalled_ok) {
        finish_debloat_item_success(state, item, "uninstalled");
        state->debloat_done++;
        g_free(ctx);
        start_next_debloat_item(state);
    } else {
        // Fallback to pm disable-user --user 0
        const gchar *argv[] = {
            "adb", "-s", state->selected_device_id,
            "shell", "pm", "disable-user", "--user", "0", item->package_name, NULL
        };
        run_adb_async(argv, on_disable_fallback_done, ctx);
    }
}

static void start_next_debloat_item(AppState *state) {
    if (!state->pending_debloat_queue || !state->selected_device_id) {
        g_list_free(state->pending_debloat_queue);
        state->pending_debloat_queue = NULL;
        state->is_debloating = FALSE;

        gchar *done_msg = g_strdup_printf(
            "Done: %d removed/disabled, %d failed.",
            state->debloat_success,
            state->debloat_failed
        );
        gtk_label_set_text(GTK_LABEL(state->status_label), done_msg);
        show_toast(state, done_msg);

        if (state->debloat_failed > 0 && state->debloat_error_log && state->debloat_error_log->len > 0) {
            AdwDialog *err_dialog = adw_alert_dialog_new(done_msg, state->debloat_error_log->str);
            adw_alert_dialog_add_response(ADW_ALERT_DIALOG(err_dialog), "ok", "Close");
            adw_alert_dialog_set_default_response(ADW_ALERT_DIALOG(err_dialog), "ok");
            adw_alert_dialog_choose(ADW_ALERT_DIALOG(err_dialog), GTK_WIDGET(state->window), NULL, NULL, NULL);
        }

        g_free(done_msg);
        update_action_bar_visibility(state);
        return;
    }

    AppItem *item = (AppItem *)state->pending_debloat_queue->data;
    GList *next = state->pending_debloat_queue->next;
    g_list_free_1(state->pending_debloat_queue);
    state->pending_debloat_queue = next;

    gchar *prog = g_strdup_printf(
        "Removing %d/%d: %s...",
        state->debloat_done + 1,
        state->debloat_total,
        item->display_name
    );
    gtk_label_set_text(GTK_LABEL(state->status_label), prog);
    g_free(prog);

    DebloatStepCtx *ctx = g_new0(DebloatStepCtx, 1);
    ctx->state = state;
    ctx->item = item;

    const gchar *argv[] = {
        "adb", "-s", state->selected_device_id,
        "shell", "pm", "uninstall", "--user", "0", item->package_name, NULL
    };
    run_adb_async(argv, on_uninstall_step_done, ctx);
}

static void begin_confirmed_debloat(AppState *state) {
    if (state->is_debloating || !state->selected_device_id) return;

    GList *queue = NULL;
    for (GList *l = state->app_list; l != NULL; l = l->next) {
        AppItem *item = (AppItem *)l->data;
        if (is_item_selected_and_visible(item)) {
            queue = g_list_append(queue, item);
        }
    }

    if (!queue) return;

    if (!state->debloat_error_log) {
        state->debloat_error_log = g_string_new("");
    } else {
        g_string_truncate(state->debloat_error_log, 0);
    }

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
    AdwAlertDialog *dialog = ADW_ALERT_DIALOG(source);
    AppState *state = (AppState *)user_data;
    const gchar *resp = adw_alert_dialog_choose_finish(dialog, res);
    if (g_strcmp0(resp, "confirm") == 0) {
        begin_confirmed_debloat(state);
    }
}

static void on_debloat_clicked(GtkButton *button, AppState *state) {
    (void)button;
    if (state->is_debloating || !state->selected_device_id) return;

    gint count = 0;
    gint caution_count = 0;
    for (GList *l = state->app_list; l != NULL; l = l->next) {
        AppItem *item = (AppItem *)l->data;
        if (is_item_selected_and_visible(item)) {
            count++;
            if (item->risk == RISK_CAUTION) caution_count++;
        }
    }
    if (count == 0) return;

    gchar *body = caution_count > 0
        ? g_strdup_printf(
            "Remove %d selected package(s) on '%s' for user 0?\n\n"
            "Warning: %d package(s) are marked 'Caution' (launcher, provisioning, or hub components). "
            "Protected packages will fall back to 'pm disable-user --user 0'.",
            count, state->selected_device_id, caution_count
          )
        : g_strdup_printf(
            "Remove %d selected package(s) on '%s' for user 0?\n\n"
            "Protected packages will fall back to 'pm disable-user --user 0', and you can restore them from the Undo tab.",
            count, state->selected_device_id
          );

    AdwDialog *dialog = adw_alert_dialog_new("Confirm Debloat?", body);
    g_free(body);

    adw_alert_dialog_add_response(ADW_ALERT_DIALOG(dialog), "cancel", "Cancel");
    adw_alert_dialog_add_response(ADW_ALERT_DIALOG(dialog), "confirm", "Remove");
    adw_alert_dialog_set_response_appearance(ADW_ALERT_DIALOG(dialog), "confirm", ADW_RESPONSE_DESTRUCTIVE);
    adw_alert_dialog_set_default_response(ADW_ALERT_DIALOG(dialog), "cancel");
    adw_alert_dialog_set_close_response(ADW_ALERT_DIALOG(dialog), "cancel");

    adw_alert_dialog_choose(ADW_ALERT_DIALOG(dialog), GTK_WIDGET(state->window), NULL, on_debloat_confirm_response, state);
}

static void on_debug_command_done(GObject *source, GAsyncResult *res, gpointer user_data) {
    AppState *state = (AppState *)user_data;
    gchar *stdout_str = NULL;
    gchar *stderr_str = NULL;
    gint exit_status = 0;
    GError *error = NULL;

    GtkTextIter iter;
    gtk_text_buffer_get_end_iter(state->debug_output_buffer, &iter);

    if (!parse_adb_result(source, res, &exit_status, &stdout_str, &stderr_str, &error)) {
        gchar *err_msg = g_strdup_printf("--- EXECUTION FAILED ---\n%s\n", error ? error->message : "Unknown error");
        gtk_text_buffer_insert(state->debug_output_buffer, &iter, err_msg, -1);
        g_free(err_msg);
        if (error) g_error_free(error);
    } else {
        if (stdout_str && *stdout_str != '\0') {
            gtk_text_buffer_insert(state->debug_output_buffer, &iter, "--- STDOUT ---\n", -1);
            gtk_text_buffer_insert(state->debug_output_buffer, &iter, stdout_str, -1);
            gtk_text_buffer_insert(state->debug_output_buffer, &iter, "\n", -1);
        }
        if (stderr_str && *stderr_str != '\0') {
            gtk_text_buffer_insert(state->debug_output_buffer, &iter, "--- STDERR ---\n", -1);
            gtk_text_buffer_insert(state->debug_output_buffer, &iter, stderr_str, -1);
            gtk_text_buffer_insert(state->debug_output_buffer, &iter, "\n", -1);
        }
        if ((!stdout_str || *stdout_str == '\0') && (!stderr_str || *stderr_str == '\0')) {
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
    if (state->debug_run_button) {
        gtk_widget_set_sensitive(state->debug_run_button, TRUE);
    }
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

    gchar **cmd_args = g_new(gchar*, 5 + user_cmd_len);
    cmd_args[0] = g_strdup("adb");
    cmd_args[1] = g_strdup("-s");
    cmd_args[2] = g_strdup(state->selected_device_id);
    cmd_args[3] = g_strdup("shell");
    for (int i = 0; i < user_cmd_len; i++) {
        cmd_args[4 + i] = g_strdup(user_cmd_parts[i]);
    }
    cmd_args[4 + user_cmd_len] = NULL;

    gtk_text_buffer_set_text(state->debug_output_buffer, "", -1);
    GtkTextIter iter;
    gtk_text_buffer_get_end_iter(state->debug_output_buffer, &iter);

    gchar *full_cmd_display = g_strjoinv(" ", cmd_args);
    gtk_text_buffer_insert(state->debug_output_buffer, &iter, "Running command:\n", -1);
    gtk_text_buffer_insert(state->debug_output_buffer, &iter, full_cmd_display, -1);
    gtk_text_buffer_insert(state->debug_output_buffer, &iter, "\n\n", -1);
    g_free(full_cmd_display);

    if (state->debug_run_button) {
        gtk_widget_set_sensitive(state->debug_run_button, FALSE);
    }

    run_adb_async((const gchar *const *)cmd_args, on_debug_command_done, state);

    g_strfreev(cmd_args);
    g_strfreev(user_cmd_parts);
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

static void on_welcome_action(GSimpleAction *action, GVariant *parameter, gpointer user_data) {
    (void)action;
    (void)parameter;
    AppState *state = (AppState *)user_data;
    show_welcome_dialog(GTK_WINDOW(state->window));
}

static void on_about_action(GSimpleAction *action, GVariant *parameter, gpointer user_data) {
    (void)action;
    (void)parameter;
    AppState *state = (AppState *)user_data;
    on_about_clicked(NULL, GTK_WINDOW(state->window));
}

static void on_stack_page_changed(AdwViewStack *stack, GParamSpec *pspec, AppState *state) {
    (void)pspec;
    const gchar *visible_name = adw_view_stack_get_visible_child_name(stack);
    gboolean on_debloat = (g_strcmp0(visible_name, "debloat") == 0);
    if (state->search_entry) {
        gtk_search_entry_set_key_capture_widget(
            GTK_SEARCH_ENTRY(state->search_entry),
            on_debloat ? GTK_WIDGET(state->window) : NULL
        );
    }
}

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

// --- LIST POPULATION FUNCTIONS ---

static void update_device_list(AppState *state) {
    GtkListBoxRow *row;
    while ((row = gtk_list_box_get_row_at_index(GTK_LIST_BOX(state->device_list_box), 0))) {
        gtk_list_box_remove(GTK_LIST_BOX(state->device_list_box), GTK_WIDGET(row));
    }

    const gchar *mock_devices[] = {
        "Samsung", "Xiaomi", "OnePlus",
        "Oppo", "RealMe", "Vivo",
        "Google", "Huawei", "Honor",
        "Nothing", "Transsion", "Asus",
        "Sony", "Motorola", "Lenovo",
        "Nokia", "TCL", "ZTE",
        "Jio", "Carriers", "ThirdParty", NULL
    };

    const gchar *mock_subtitles[] = {
        "Galaxy Devices", "Mi / Redmi / POCO", "OxygenOS",
        "ColorOS", "ColorOS / realme UI", "Funtouch / iQOO",
        "Pixel / AOSP", "EMUI Devices", "MagicOS",
        "Nothing OS", "Tecno / Infinix / itel", "Zenfone / ROG",
        "Xperia Devices", "Moto Devices", "Tablets / Phones",
        "HMD Devices", "Alcatel / TCL", "Nubia / Axon",
        "STB / Phone", "Carrier Bloatware", "Meta / MS / Opera", NULL
    };

    const gchar *mock_ids[] = {
        "Samsung", "Xiaomi", "OnePlus", "Oppo", "RealMe", "Vivo",
        "Google", "Huawei", "Honor", "Nothing",
        "Transsion", "Asus", "Sony", "Motorola", "Lenovo",
        "Nokia", "TCL", "ZTE", "Jio", "Carriers", "ThirdParty", NULL
    };

    GtkListBoxRow *initial_row = NULL;

    for (int i = 0; mock_devices[i] != NULL; i++) {
        GtkWidget *row_widget = gtk_list_box_row_new();
        GtkWidget *hbox = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
        gtk_widget_set_margin_start(hbox, 8);
        gtk_widget_set_margin_end(hbox, 8);
        gtk_widget_set_margin_top(hbox, 6);
        gtk_widget_set_margin_bottom(hbox, 6);

        GtkWidget *icon = gtk_image_new_from_icon_name("phone-symbolic");
        gtk_widget_set_opacity(icon, 0.85);
        gtk_box_append(GTK_BOX(hbox), icon);

        GtkWidget *vbox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 1);
        GtkWidget *title = gtk_label_new(mock_devices[i]);
        gtk_label_set_xalign(GTK_LABEL(title), 0.0);
        GtkWidget *subtitle = gtk_label_new(mock_subtitles[i]);
        gtk_label_set_xalign(GTK_LABEL(subtitle), 0.0);
        gtk_widget_add_css_class(subtitle, "caption");
        gtk_widget_add_css_class(subtitle, "dim-label");
        gtk_box_append(GTK_BOX(vbox), title);
        gtk_box_append(GTK_BOX(vbox), subtitle);
        gtk_box_append(GTK_BOX(hbox), vbox);

        gtk_list_box_row_set_child(GTK_LIST_BOX_ROW(row_widget), hbox);
        g_object_set_data_full(G_OBJECT(row_widget), "device-id", g_strdup(mock_ids[i]), g_free);
        gtk_list_box_append(GTK_LIST_BOX(state->device_list_box), row_widget);

        if (g_strcmp0(mock_ids[i], state->selected_manufacturer_id) == 0) {
            initial_row = GTK_LIST_BOX_ROW(row_widget);
        }
    }

    if (initial_row) {
        gtk_list_box_select_row(GTK_LIST_BOX(state->device_list_box), initial_row);
        g_free(state->selected_manufacturer_id);
        state->selected_manufacturer_id = NULL;
        on_device_selected(GTK_LIST_BOX(state->device_list_box), initial_row, state);
    }
}

static void update_app_list(AppState *state) {
    GtkListBoxRow *row;
    while ((row = gtk_list_box_get_row_at_index(GTK_LIST_BOX(state->app_list_box), 0))) {
        gtk_list_box_remove(GTK_LIST_BOX(state->app_list_box), GTK_WIDGET(row));
    }

    g_list_free_full(state->app_list, (GDestroyNotify)app_item_free);
    state->app_list = NULL;

    const gchar *category_id = state->selected_manufacturer_id;
    if (!category_id || !state->packages_key_file ||
        !g_key_file_has_group(state->packages_key_file, category_id)) {
        gtk_label_set_text(
            GTK_LABEL(state->device_status_label),
            state->packages_key_file
                ? "Select a manufacturer to view packages."
                : "Error: Could not load packages.ini."
        );
        return;
    }

    gsize num_keys = 0;
    gchar **keys = g_key_file_get_keys(state->packages_key_file, category_id, &num_keys, NULL);
    if (!keys) {
        gtk_label_set_text(GTK_LABEL(state->device_status_label), "Select a manufacturer to view packages.");
        return;
    }

    for (gsize i = 0; i < num_keys; i++) {
        gchar *raw_val = g_key_file_get_string(state->packages_key_file, category_id, keys[i], NULL);
        if (!raw_val) continue;

        gchar **parts = g_strsplit(raw_val, "|", 4);
        guint n_parts = g_strv_length(parts);
        const gchar *display_name = (n_parts > 0 && parts[0] && *parts[0]) ? g_strstrip(parts[0]) : keys[i];
        RiskLevel risk = RISK_SAFE;
        if (n_parts > 1 && parts[1]) {
            gchar *risk_str = g_strstrip(parts[1]);
            if (g_ascii_strcasecmp(risk_str, "caution") == 0) {
                risk = RISK_CAUTION;
            }
        }
        gchar *desc = (n_parts > 2 && parts[2]) ? g_strdup(g_strstrip(parts[2])) : NULL;
        if (desc && *desc == '\0') {
            g_free(desc);
            desc = NULL;
        }
        gchar *flags = (n_parts > 3 && parts[3]) ? g_strdup(g_strstrip(parts[3])) : NULL;
        if (flags && *flags == '\0') {
            g_free(flags);
            flags = NULL;
        }

        AppItem *item = g_new0(AppItem, 1);
        item->display_name = g_strdup(display_name);
        item->package_name = g_strdup(keys[i]);
        item->description = desc;
        item->flags = flags;
        item->risk = risk;
        item->is_selected = FALSE;

        g_strfreev(parts);
        g_free(raw_val);

        GtkWidget *row_widget = adw_action_row_new();
        adw_preferences_row_set_use_markup(ADW_PREFERENCES_ROW(row_widget), FALSE);
        adw_preferences_row_set_title(ADW_PREFERENCES_ROW(row_widget), item->display_name);
        if (item->description) {
            gchar *sub = g_strdup_printf("%s — %s", item->package_name, item->description);
            adw_action_row_set_subtitle(ADW_ACTION_ROW(row_widget), sub);
            adw_action_row_set_subtitle_lines(ADW_ACTION_ROW(row_widget), 2);
            g_free(sub);
        } else {
            adw_action_row_set_subtitle(ADW_ACTION_ROW(row_widget), item->package_name);
            adw_action_row_set_subtitle_lines(ADW_ACTION_ROW(row_widget), 1);
        }

        if (item->description || item->flags) {
            GString *tip = g_string_new(item->package_name);
            if (item->description) {
                g_string_append_printf(tip, "\n%s", item->description);
            }
            if (item->flags) {
                g_string_append_printf(tip, "\nTags: %s", item->flags);
            }
            gtk_widget_set_tooltip_text(row_widget, tip->str);
            g_string_free(tip, TRUE);
        }

        GtkWidget *check = gtk_check_button_new();
        gtk_widget_set_valign(check, GTK_ALIGN_CENTER);
        item->check_button = check;
        adw_action_row_add_prefix(ADW_ACTION_ROW(row_widget), check);
        adw_action_row_set_activatable_widget(ADW_ACTION_ROW(row_widget), check);

        if (item->flags) {
            gchar **flag_tokens = g_strsplit(item->flags, ",", -1);
            int shown = 0;
            for (int f = 0; flag_tokens[f] != NULL && shown < 2; f++) {
                gchar *ft = g_strstrip(flag_tokens[f]);
                if (*ft == '\0') continue;
                GtkWidget *flag_badge = gtk_label_new(ft);
                gtk_widget_set_valign(flag_badge, GTK_ALIGN_CENTER);
                gtk_widget_add_css_class(flag_badge, "badge-pill");
                gboolean is_hot = (g_ascii_strcasecmp(ft, "ads") == 0 ||
                                   g_ascii_strcasecmp(ft, "telemetry") == 0);
                gtk_widget_add_css_class(flag_badge, is_hot ? "badge-ads" : "badge-flag");
                adw_action_row_add_suffix(ADW_ACTION_ROW(row_widget), flag_badge);
                shown++;
            }
            g_strfreev(flag_tokens);
        }

        item->install_badge = gtk_label_new("");
        gtk_widget_set_valign(item->install_badge, GTK_ALIGN_CENTER);
        gtk_widget_add_css_class(item->install_badge, "badge-pill");
        gtk_widget_set_visible(item->install_badge, FALSE);
        adw_action_row_add_suffix(ADW_ACTION_ROW(row_widget), item->install_badge);

        GtkWidget *risk_label = gtk_label_new(item->risk == RISK_CAUTION ? "Caution" : "Safe");
        gtk_widget_set_valign(risk_label, GTK_ALIGN_CENTER);
        gtk_widget_add_css_class(risk_label, "badge-pill");
        gtk_widget_add_css_class(risk_label, item->risk == RISK_CAUTION ? "badge-caution" : "badge-safe");
        adw_action_row_add_suffix(ADW_ACTION_ROW(row_widget), risk_label);

        gtk_list_box_append(GTK_LIST_BOX(state->app_list_box), row_widget);

        item->main_list_row = row_widget;
        g_signal_connect(check, "toggled", G_CALLBACK(on_app_toggled), item);

        state->app_list = g_list_append(state->app_list, item);
    }

    g_strfreev(keys);

    refresh_app_install_badges(state);
    update_action_bar_visibility(state);
}

// --- UI SETUP ---

static void activate(GtkApplication *app, AppState *state) {
    state->selected_device_id = NULL;
    state->selected_manufacturer_id = g_strdup("Samsung");
    state->packages_key_file = NULL;
    state->app_list = NULL;
    state->uninstalled_app_list = NULL;
    state->installed_packages_set = NULL;

    load_app_css();

    state->window = ADW_APPLICATION_WINDOW(adw_application_window_new(GTK_APPLICATION(app)));
    gtk_window_set_title(GTK_WINDOW(state->window), "Android Debloater");
    gtk_window_set_default_size(GTK_WINDOW(state->window), 1060, 700);
    gtk_widget_set_size_request(GTK_WIDGET(state->window), 360, 480);

    // Window actions for the primary menu
    GSimpleAction *welcome_action = g_simple_action_new("welcome", NULL);
    g_signal_connect(welcome_action, "activate", G_CALLBACK(on_welcome_action), state);
    g_action_map_add_action(G_ACTION_MAP(state->window), G_ACTION(welcome_action));
    g_object_unref(welcome_action);

    GSimpleAction *about_action = g_simple_action_new("about", NULL);
    g_signal_connect(about_action, "activate", G_CALLBACK(on_about_action), state);
    g_action_map_add_action(G_ACTION_MAP(state->window), G_ACTION(about_action));
    g_object_unref(about_action);

    // Root AdwToolbarView
    GtkWidget *root_toolbar_view = adw_toolbar_view_new();
    adw_application_window_set_content(state->window, root_toolbar_view);

    GtkWidget *header_bar = adw_header_bar_new();
    adw_toolbar_view_add_top_bar(ADW_TOOLBAR_VIEW(root_toolbar_view), header_bar);

    GtkWidget *view_stack = adw_view_stack_new();
    gtk_widget_set_vexpand(view_stack, TRUE);

    // Adaptive header title: AdwViewSwitcher on wide screens, AdwWindowTitle on narrow
    GtkWidget *header_title_stack = gtk_stack_new();
    GtkWidget *view_switcher = adw_view_switcher_new();
    adw_view_switcher_set_stack(ADW_VIEW_SWITCHER(view_switcher), ADW_VIEW_STACK(view_stack));
    adw_view_switcher_set_policy(ADW_VIEW_SWITCHER(view_switcher), ADW_VIEW_SWITCHER_POLICY_WIDE);
    gtk_stack_add_named(GTK_STACK(header_title_stack), view_switcher, "switcher");

    GtkWidget *compact_title = adw_window_title_new("Android Debloater", "");
    gtk_stack_add_named(GTK_STACK(header_title_stack), compact_title, "title");
    gtk_stack_set_visible_child_name(GTK_STACK(header_title_stack), "switcher");
    adw_header_bar_set_title_widget(ADW_HEADER_BAR(header_bar), header_title_stack);

    // Primary menu button (GNOME HIG)
    GMenu *primary_menu = g_menu_new();
    g_menu_append(primary_menu, "Setup Guide", "win.welcome");
    g_menu_append(primary_menu, "About Android Debloater", "win.about");

    GtkWidget *menu_button = gtk_menu_button_new();
    gtk_menu_button_set_icon_name(GTK_MENU_BUTTON(menu_button), "open-menu-symbolic");
    gtk_menu_button_set_menu_model(GTK_MENU_BUTTON(menu_button), G_MENU_MODEL(primary_menu));
    gtk_widget_set_tooltip_text(menu_button, "Main Menu");
    adw_header_bar_pack_end(ADW_HEADER_BAR(header_bar), menu_button);
    g_object_unref(primary_menu);

    // Bottom AdwViewSwitcherBar (revealed automatically at narrow breakpoint)
    state->view_switcher_bar = adw_view_switcher_bar_new();
    adw_view_switcher_bar_set_stack(ADW_VIEW_SWITCHER_BAR(state->view_switcher_bar), ADW_VIEW_STACK(view_stack));
    adw_view_switcher_bar_set_reveal(ADW_VIEW_SWITCHER_BAR(state->view_switcher_bar), FALSE);
    adw_toolbar_view_add_bottom_bar(ADW_TOOLBAR_VIEW(root_toolbar_view), state->view_switcher_bar);

    // Toast overlay wrapping the AdwViewStack
    state->toast_overlay = adw_toast_overlay_new();
    gtk_widget_set_vexpand(state->toast_overlay, TRUE);
    adw_toast_overlay_set_child(ADW_TOAST_OVERLAY(state->toast_overlay), view_stack);
    adw_toolbar_view_set_content(ADW_TOOLBAR_VIEW(root_toolbar_view), state->toast_overlay);
    g_signal_connect(view_stack, "notify::visible-child-name", G_CALLBACK(on_stack_page_changed), state);

    // --- PAGE 1: DEBLOAT (AdwNavigationSplitView) ---
    state->split_view = adw_navigation_split_view_new();
    adw_navigation_split_view_set_min_sidebar_width(ADW_NAVIGATION_SPLIT_VIEW(state->split_view), 240);
    adw_navigation_split_view_set_max_sidebar_width(ADW_NAVIGATION_SPLIT_VIEW(state->split_view), 320);
    adw_navigation_split_view_set_sidebar_width_fraction(ADW_NAVIGATION_SPLIT_VIEW(state->split_view), 0.27);
    adw_view_stack_add_titled_with_icon(
        ADW_VIEW_STACK(view_stack), state->split_view, "debloat", "Debloat", "view-list-symbolic"
    );

    // Sidebar page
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

    GtkWidget *device_header = gtk_label_new("Manufacturers");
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

    AdwNavigationPage *sidebar_page = adw_navigation_page_new(sidebar_box, "Devices");
    adw_navigation_split_view_set_sidebar(ADW_NAVIGATION_SPLIT_VIEW(state->split_view), sidebar_page);

    // Content page (uses AdwToolbarView with bottom GtkActionBar)
    GtkWidget *content_toolbar_view = adw_toolbar_view_new();

    GtkWidget *content_top_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
    gtk_widget_set_margin_start(content_top_box, 18);
    gtk_widget_set_margin_end(content_top_box, 18);
    gtk_widget_set_margin_top(content_top_box, 14);
    gtk_widget_set_margin_bottom(content_top_box, 8);

    GtkWidget *top_clamp = adw_clamp_new();
    adw_clamp_set_maximum_size(ADW_CLAMP(top_clamp), 960);
    adw_clamp_set_tightening_threshold(ADW_CLAMP(top_clamp), 640);
    adw_clamp_set_child(ADW_CLAMP(top_clamp), content_top_box);

    GtkWidget *content_title_hbox = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_box_append(GTK_BOX(content_top_box), content_title_hbox);

    GtkWidget *back_button = gtk_button_new_from_icon_name("go-previous-symbolic");
    gtk_widget_set_tooltip_text(back_button, "Back to Devices & Manufacturers");
    gtk_widget_add_css_class(back_button, "flat");
    gtk_widget_set_visible(back_button, FALSE);
    g_signal_connect(back_button, "clicked", G_CALLBACK(on_sidebar_back_clicked), state);
    gtk_box_append(GTK_BOX(content_title_hbox), back_button);

    state->content_title_label = gtk_label_new("Samsung");
    gtk_widget_add_css_class(state->content_title_label, "title-2");
    gtk_label_set_xalign(GTK_LABEL(state->content_title_label), 0.0);
    gtk_box_append(GTK_BOX(content_title_hbox), state->content_title_label);

    GtkWidget *controls_hbox = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_box_append(GTK_BOX(content_top_box), controls_hbox);

    state->search_entry = gtk_search_entry_new();
    gtk_search_entry_set_placeholder_text(GTK_SEARCH_ENTRY(state->search_entry), "Filter by name, package, or tag (e.g. ads)...");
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

    adw_toolbar_view_add_top_bar(ADW_TOOLBAR_VIEW(content_toolbar_view), top_clamp);

    state->app_list_box = gtk_list_box_new();
    gtk_widget_add_css_class(state->app_list_box, "boxed-list");
    gtk_list_box_set_selection_mode(GTK_LIST_BOX(state->app_list_box), GTK_SELECTION_NONE);

    GtkWidget *empty_apps_page = adw_status_page_new();
    adw_status_page_set_icon_name(ADW_STATUS_PAGE(empty_apps_page), "edit-find-symbolic");
    adw_status_page_set_title(ADW_STATUS_PAGE(empty_apps_page), "No Matching Packages");
    adw_status_page_set_description(
        ADW_STATUS_PAGE(empty_apps_page),
        "Try clearing the search filter or disabling Installed Only."
    );
    gtk_list_box_set_placeholder(GTK_LIST_BOX(state->app_list_box), empty_apps_page);

    GtkWidget *list_wrap = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_set_margin_start(list_wrap, 18);
    gtk_widget_set_margin_end(list_wrap, 18);
    gtk_widget_set_margin_top(list_wrap, 4);
    gtk_widget_set_margin_bottom(list_wrap, 18);
    gtk_box_append(GTK_BOX(list_wrap), state->app_list_box);

    GtkWidget *list_clamp = adw_clamp_new();
    adw_clamp_set_maximum_size(ADW_CLAMP(list_clamp), 960);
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

    state->status_label = gtk_label_new("Select a device and then select apps to debloat.");
    gtk_action_bar_pack_start(GTK_ACTION_BAR(state->action_bar), state->status_label);

    state->debloat_button = gtk_button_new_with_label("Remove Selected");
    gtk_widget_set_tooltip_text(state->debloat_button, "Uninstall or disable selected apps on connected device");
    gtk_widget_add_css_class(state->debloat_button, "destructive-action");
    gtk_widget_add_css_class(state->debloat_button, "pill");
    gtk_action_bar_pack_end(GTK_ACTION_BAR(state->action_bar), state->debloat_button);
    g_signal_connect(state->debloat_button, "clicked", G_CALLBACK(on_debloat_clicked), state);

    state->content_page = adw_navigation_page_new(content_toolbar_view, "Samsung");
    adw_navigation_split_view_set_content(ADW_NAVIGATION_SPLIT_VIEW(state->split_view), state->content_page);

    // Responsive breakpoint for narrow windows (GNOME HIG)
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

    // --- PAGE 2: UNDO (AdwClamp + AdwPreferencesGroup + AdwStatusPage) ---
    GtkWidget *undo_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 18);
    gtk_widget_set_margin_start(undo_box, 18);
    gtk_widget_set_margin_end(undo_box, 18);
    gtk_widget_set_margin_top(undo_box, 24);
    gtk_widget_set_margin_bottom(undo_box, 24);

    GtkWidget *undo_group = adw_preferences_group_new();
    adw_preferences_group_set_title(ADW_PREFERENCES_GROUP(undo_group), "Removed or Disabled Packages");
    adw_preferences_group_set_description(
        ADW_PREFERENCES_GROUP(undo_group),
        "History is saved per connected device so you can restore packages anytime."
    );
    gtk_box_append(GTK_BOX(undo_box), undo_group);

    state->uninstalled_list_box = gtk_list_box_new();
    gtk_widget_add_css_class(state->uninstalled_list_box, "boxed-list");
    gtk_list_box_set_selection_mode(GTK_LIST_BOX(state->uninstalled_list_box), GTK_SELECTION_NONE);

    GtkWidget *empty_undo_page = adw_status_page_new();
    adw_status_page_set_icon_name(ADW_STATUS_PAGE(empty_undo_page), "edit-undo-symbolic");
    adw_status_page_set_title(ADW_STATUS_PAGE(empty_undo_page), "No Removed Packages");
    adw_status_page_set_description(
        ADW_STATUS_PAGE(empty_undo_page),
        "Apps you uninstall or disable on the selected device will appear here."
    );
    gtk_list_box_set_placeholder(GTK_LIST_BOX(state->uninstalled_list_box), empty_undo_page);
    adw_preferences_group_add(ADW_PREFERENCES_GROUP(undo_group), state->uninstalled_list_box);

    GtkWidget *undo_clamp = adw_clamp_new();
    adw_clamp_set_maximum_size(ADW_CLAMP(undo_clamp), 820);
    adw_clamp_set_tightening_threshold(ADW_CLAMP(undo_clamp), 560);
    adw_clamp_set_child(ADW_CLAMP(undo_clamp), undo_box);

    GtkWidget *undo_scrolled = gtk_scrolled_window_new();
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(undo_scrolled), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(undo_scrolled), undo_clamp);
    adw_view_stack_add_titled_with_icon(
        ADW_VIEW_STACK(view_stack), undo_scrolled, "undo", "Undo", "edit-undo-symbolic"
    );

    // --- PAGE 3: DEBUG (AdwClamp + AdwEntryRow + card output) ---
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
    adw_view_stack_add_titled_with_icon(
        ADW_VIEW_STACK(view_stack), debug_page_scrolled, "debug", "Debug", "utilities-terminal-symbolic"
    );

    load_packages_ini(state);
    update_device_list(state);
    populate_adb_devices_async(state);

    gtk_window_present(GTK_WINDOW(state->window));
    show_welcome_dialog(GTK_WINDOW(state->window));
}

static void on_shutdown(GtkApplication *app, gpointer user_data) {
    (void)app;
    (void)user_data;
    if (!app_state) return;

    g_free(app_state->selected_device_id);
    g_free(app_state->selected_manufacturer_id);
    g_list_free(app_state->pending_debloat_queue);

    if (app_state->debloat_error_log) {
        g_string_free(app_state->debloat_error_log, TRUE);
    }
    if (app_state->packages_key_file) {
        g_key_file_free(app_state->packages_key_file);
    }
    if (app_state->installed_packages_set) {
        g_hash_table_destroy(app_state->installed_packages_set);
    }
    if (app_state->device_model) {
        g_object_unref(app_state->device_model);
    }
    g_list_free_full(app_state->uninstalled_app_list, (GDestroyNotify)app_item_free);
    g_list_free_full(app_state->app_list, (GDestroyNotify)app_item_free);
    g_free(app_state);
    app_state = NULL;
}

int main(int argc, char **argv) {
    AdwApplication *app;
    int status;

    app_state = g_new0(AppState, 1);
    app = adw_application_new("com.KushagraKarira.Debloat", G_APPLICATION_DEFAULT_FLAGS);

    g_signal_connect(app, "activate", G_CALLBACK(activate), app_state);
    g_signal_connect(app, "shutdown", G_CALLBACK(on_shutdown), NULL);

    status = g_application_run(G_APPLICATION(app), argc, argv);
    g_object_unref(app);

    return status;
}