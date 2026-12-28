/*
 * Android Debloater - Shared Data Types and Constants
 *
 * This header defines the core structs, enums, and configuration constants
 * shared across the ADB, package database, undo persistence, CLI, and GUI
 * modules. Keeping UI-agnostic types here lets core logic and unit tests
 * compile without GTK4 or Libadwaita headers.
 */

#ifndef DEBLOAT_TYPES_H
#define DEBLOAT_TYPES_H

#include <glib.h>

#ifndef APP_VERSION
#define APP_VERSION "2.0.0"
#endif

#define APP_ID "com.KushagraKarira.Debloat"

/* Special virtual category ID representing all known packages across every section. */
#define ALL_BLOAT_CATEGORY_ID "__ALL_BLOAT__"

/* Default raw URL used for optional startup / manual packages.ini updates. */
#ifndef PACKAGES_UPDATE_URL
#define PACKAGES_UPDATE_URL "https://raw.githubusercontent.com/KushagraKarira/Debloat/master/packages.ini"
#endif

/* GResource path where the fallback packages.ini is embedded inside the binary. */
#define EMBEDDED_PACKAGES_RESOURCE "/com/KushagraKarira/debloater/packages.ini"

/**
 * RiskLevel:
 * @RISK_SAFE: Safe to remove or disable for most users.
 * @RISK_CAUTION: Core/system-adjacent component; review before removing.
 */
typedef enum {
    RISK_SAFE = 0,
    RISK_CAUTION = 1
} RiskLevel;

/**
 * DebloatMode:
 * @DEBLOAT_MODE_AUTO: Try uninstall for user 0 first, falling back to disable-user
 *                     (packages tagged `disable-only` skip straight to disable-user).
 * @DEBLOAT_MODE_DISABLE_ONLY: Always run `pm disable-user --user 0`.
 */
typedef enum {
    DEBLOAT_MODE_AUTO = 0,
    DEBLOAT_MODE_DISABLE_ONLY = 1
} DebloatMode;

/**
 * PackageEntry:
 * Immutable metadata record parsed from packages.ini (with `@shared` resolved).
 */
typedef struct {
    gchar *package_name;   /* Android package ID, e.g. "com.miui.msa.global" */
    gchar *display_name;   /* Human-readable title */
    gchar *description;    /* Optional short explanation (may be NULL) */
    gchar *flags;          /* Optional comma-separated tags (may be NULL) */
    gchar *category;       /* Source OEM/category section name */
    RiskLevel risk;        /* RISK_SAFE or RISK_CAUTION */
    gboolean disable_only; /* TRUE if flags contains "disable-only" */
} PackageEntry;

/**
 * UndoEntry:
 * Represents a single restored/removable history record persisted per device.
 */
typedef struct {
    gchar *package_name;
    gchar *display_name;
    gchar *action_taken;   /* "uninstalled" or "disabled" */
} UndoEntry;

/**
 * AdbResult:
 * Output from an `adb` subprocess execution using portable GLib status fields
 * (works identically on Linux, Windows, and macOS without <sys/wait.h>).
 */
typedef struct {
    gboolean if_exited;
    gint exit_code;
    gboolean if_signaled;
    gint term_sig;
    gchar *stdout_str;
    gchar *stderr_str;
} AdbResult;

static inline gboolean adb_result_ok(const AdbResult *res) {
    return res && res->if_exited && res->exit_code == 0;
}

/**
 * AdbDeviceInfo:
 * Parsed device row from `adb devices`.
 */
typedef struct {
    gchar *serial;         /* USB serial or IP:port for wireless devices */
    gchar *state;          /* "device", "unauthorized", "offline", etc. */
    gchar *label;          /* Friendly label (model + Android version when queried) */
} AdbDeviceInfo;

/**
 * AppOptions:
 * Startup options forwarded from CLI argument parsing to GUI mode.
 */
typedef struct {
    gchar *packages_override; /* Optional explicit path to packages.ini */
    gboolean no_update;       /* Skip background packages.ini auto-fetch */
} AppOptions;

#endif /* DEBLOAT_TYPES_H */
