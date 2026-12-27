/*
 * Android Debloater - Experimental ADB Tweaks Tab
 *
 * Houses rootless power-user ADB tweaks, privacy/network toggles, hidden
 * system menus, maintenance actions, screenshot capture, and reboot controls.
 * Kept isolated from src/ui.c so contributors can add new tweaks cleanly.
 */

#ifndef DEBLOAT_EXPERIMENTAL_H
#define DEBLOAT_EXPERIMENTAL_H

#include <adwaita.h>
#include <gtk/gtk.h>

typedef struct _ExperimentalView ExperimentalView;

/**
 * Callback used to display brief toast notifications in the parent window.
 */
typedef void (*ExperimentalToastFn)(gpointer user_data, const gchar *message);

ExperimentalView *experimental_new(
    GtkWindow *parent_window,
    ExperimentalToastFn toast_cb,
    gpointer toast_user_data
);

GtkWidget *experimental_get_widget(ExperimentalView *view);
void experimental_set_device(ExperimentalView *view, const gchar *device_id);
void experimental_free(ExperimentalView *view);

#endif /* DEBLOAT_EXPERIMENTAL_H */
