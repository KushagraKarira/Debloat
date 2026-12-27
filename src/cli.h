/*
 * Android Debloater - Headless Terminal (CLI) Mode
 *
 * Parses command-line arguments using GOptionContext before GTK4 initializes.
 * If any terminal action flag is passed (--list, --devices, --remove, etc.),
 * executes headlessly and returns TRUE with the process exit code. Otherwise
 * populates `out_opts` (for --packages / --no-update) and returns FALSE so
 * main() launches the GTK4/Libadwaita GUI.
 */

#ifndef DEBLOAT_CLI_H
#define DEBLOAT_CLI_H

#include "types.h"

gboolean cli_try_run(int argc, char **argv, AppOptions *out_opts, int *out_exit_code);

#endif /* DEBLOAT_CLI_H */
