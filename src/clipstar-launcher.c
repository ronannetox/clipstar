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
 * clipstar-launcher.c
 *
 */

#include "clipstar-launcher.h"
#include "common.h"

#include <errno.h>
#include <limits.h>
#include <pwd.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#ifndef PATH_MAX
#define PATH_MAX 4096
#endif

extern char **environ;

static void launcher_notify(const char *title, const char *message,
                            const char *urgency, int timeout_ms) {
    char timeout_buf[32];
    snprintf(timeout_buf, sizeof(timeout_buf), "%d", timeout_ms);

    char *const argv[] = {
        (char *)"notify-send",
        (char *)"--app-name=clipstar",
        (char *)"--icon=clipstar",
        (char *)"-u",
        (char *)(urgency ? urgency : "normal"),
        (char *)"-t",
        timeout_buf,
        (char *)"--",
        (char *)(title ? title : "clipstar"),
        (char *)(message ? message : ""),
        NULL,
    };

    int notified = 0;
    pid_t pid = -1;
    int rc = posix_spawnp(&pid, "notify-send", NULL, NULL, argv, environ);
    if (rc == 0) {
        int status = 0;
        while (waitpid(pid, &status, 0) < 0 && errno == EINTR) { }
        if (WIFEXITED(status) && WEXITSTATUS(status) == 0)
            notified = 1;
    }

    if (!notified) {
        fprintf(stderr, "%s: %s\n",
                title ? title : "clipstar",
                message ? message : "");
    }
}

static void resolve_self_exe(const char *argv0, char *buf, size_t buf_size) {
    if (!buf || buf_size == 0) return;

    ssize_t len = readlink("/proc/self/exe", buf, buf_size - 1);
    if (len > 0 && (size_t)len < buf_size) {
        buf[len] = '\0';
        if (access(buf, X_OK) == 0)
            return;
    }

    if (argv0 && argv0[0] && strchr(argv0, '/') != NULL) {
        char resolved[PATH_MAX];
        if (realpath(argv0, resolved) != NULL &&
            strlen(resolved) < buf_size &&
            access(resolved, X_OK) == 0) {
            snprintf(buf, buf_size, "%s", resolved);
            return;
        }
    }

    const char *home = getenv("HOME");
    if (!home || home[0] == '\0') {
        struct passwd *pw = getpwuid(getuid());
        if (pw) home = pw->pw_dir;
    }
    if (home && home[0] != '\0') {
        int n = snprintf(buf, buf_size, "%s/.local/bin/clipstar", home);
        if (n > 0 && (size_t)n < buf_size && access(buf, X_OK) == 0)
            return;
    }

    snprintf(buf, buf_size, "clipstar");
}

int run_launcher(const char *argv0) {
    resolve_lock_dir();

    char tui_lock[320];
    snprintf(tui_lock, sizeof(tui_lock), "%s/clipstar.lock", g_lock_dir);

    if (cs_instance_lock_is_held(tui_lock)) {
        launcher_notify("clipstar",
                        "clipstar is already running.",
                        "normal",
                        3000);
        return 0;
    }

    char exe_path[PATH_MAX];
    resolve_self_exe(argv0, exe_path, sizeof(exe_path));

    char *const term_argv[] = {
        (char *)"x-terminal-emulator",
        (char *)"--title",
        (char *)"clipstar",
        (char *)"-e",
        exe_path,
        NULL,
    };

    execvp("x-terminal-emulator", term_argv);

    int saved_errno = errno;
    char error_msg[256];
    if (saved_errno == ENOENT) {
        snprintf(error_msg, sizeof(error_msg),
                 "Critical error: 'x-terminal-emulator' was not found in system PATH.");
    } else {
        snprintf(error_msg, sizeof(error_msg),
                 "Critical error: failed to launch 'x-terminal-emulator' (%s).",
                 strerror(saved_errno));
    }

    launcher_notify("clipstar — Launch error", error_msg, "critical", 3000);
    return 1;
}
