/*
 * clipstar - A better GNOME clipboard manager
 *
 * Copyright (C) 2026 Ronan Neto <ronannetox@gmail.com>
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program. If not, see <https://www.gnu.org/licenses/>.
 *
 * main.c
 *
 */

#include "common.h"
#include "clipstar.h"
#include "clipstar-daemon.h"
#include "clipstar-launcher.h"

#include <stdio.h>
#include <string.h>


static void print_version(void) {
    printf("clipstar %s\n", CLIPSTAR_VERSION);
}

static void print_usage(void) {
    printf(
        "Usage: clipstar [OPTION]\n"
        "\n"
        "clipstar is a fast ncurses frontend and daemon for clipboard history.\n"
        "\n"
        "Options:\n"
        "  --daemon     Start the clipboard watcher daemon in background\n"
        "  --launcher   Launch the TUI inside x-terminal-emulator (single-instance)\n"
        "  --help       Show this help and exit\n"
        "  --version    Show version and exit\n"
        "\n"
        "Without arguments, clipstar opens the interactive TUI (Text User Interface).\n"
        "\n"
        "Recommended systemd --user setup for the daemon:\n"
        "  ExecStart=$HOME/.local/bin/clipstar --daemon\n"
        "  Restart=on-failure\n"
    );
}

int main(int argc, char *argv[]) {
    if (argc > 1) {
        if (strcmp(argv[1], "--help") == 0 || strcmp(argv[1], "-h") == 0) {
            print_usage();
            return 0;
        }
        
        if (strcmp(argv[1], "--version") == 0 || strcmp(argv[1], "-v") == 0) {
            print_version();
            return 0;
        }
        
        if (strcmp(argv[1], "--daemon") == 0) {
            return run_daemon();
        }

        if (strcmp(argv[1], "--launcher") == 0) {
            return run_launcher(argv[0]);
        }

        fprintf(stderr, "clipstar: invalid argument: %s\n", argv[1]);
        fprintf(stderr, "Try 'clipstar --help' for more information.\n");
        return 1;
    }

    return run_tui(argc, argv);
}
