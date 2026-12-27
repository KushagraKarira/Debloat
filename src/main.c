/*
 * Android Debloater - Entry Point
 *
 * Checks for headless CLI flags first (via src/cli.c) so users can run the
 * exact same binary over SSH or in scripts without GTK/display setup.
 * Otherwise launches the GTK4 / Libadwaita desktop GUI (via src/ui.c).
 */

#include "cli.h"
#include "ui.h"

int main(int argc, char **argv) {
    AppOptions opts = {0};
    int exit_code = 0;

    if (cli_try_run(argc, argv, &opts, &exit_code)) {
        g_free(opts.packages_override);
        return exit_code;
    }

    int status = ui_run(argc, argv, &opts);
    g_free(opts.packages_override);
    return status;
}
