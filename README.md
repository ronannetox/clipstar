<div align="center">

![clipstar](./data/clipstar.svg)

# clipstar

**A fast, keyboard-driven clipboard history manager for X11 and Wayland through XWayland.**

`clipstar` is distributed as one executable with three operating modes: a lightweight background daemon (`--daemon`) that watches the clipboard, an ncurses TUI that lets you browse, search, edit, share, and restore previous clipboard items, and a built-in single-instance launcher (`--launcher`) for desktop entries and keyboard shortcuts.

**Documented version: 1.0.1051**

</div>

---

## Table of Contents

1. [Features](#features)
2. [Architecture](#architecture)
3. [Interface Concepts](#interface-concepts)
4. [Viewing and Editing TEXT Items](#viewing-and-editing-text-items)
5. [Sharing Links and Generating QR Codes](#sharing-links-and-generating-qr-codes)
6. [How the Fuzzy Search Works](#how-the-fuzzy-search-works)
7. [Keyboard Reference](#keyboard-reference)
8. [Dependencies](#dependencies)
9. [Building from Source](#building-from-source)
10. [Installation](#installation)
11. [Editor Configuration](#editor-configuration)
12. [File Locations](#file-locations)
13. [Systemd Integration](#systemd-integration)
14. [Tunables](#tunables)
15. [Limitations and Security](#limitations-and-security)
16. [License](#license)

---

## Features

- **Persistent clipboard history** — entries survive reboots in a local SQLite database under the XDG data directory.
- **Accurate active-clipboard indicator** — the red `◉` marker identifies the item actually active in the system clipboard. It is cleared when the daemon rejects or ignores a new clipboard payload instead of incorrectly marking the newest database row.
- **Multiple content types** — text, URLs, images, files, folders, grouped file/folder payloads, and grouped URL payloads are stored independently with colour-coded badges.
- **TEXT viewing and external editing** — `Space` opens a temporary file. When `VISUAL` or `EDITOR` is configured, clipstar waits for the editor and updates the same database item after the user saves. Without those variables, the item is opened through `xdg-open` in view-only mode.
- **FILE/FOLDER MULTI dialog** — inspect, open, select, copy, or remove individual paths from a grouped clipboard item.
- **URL MULTI dialog** — inspect, open, copy, remove, shorten, or generate a QR code for an individual URL inside a grouped URL item.
- **Missing-path protection** — missing files and folders are labelled `MISSING` and blocked from copy/open operations.
- **Background sharing with `Ctrl-G`** — create a seven-day dpaste link for text content or shorten URL-only content through is.gd.
- **SVG QR generation with `Ctrl-R`** — generate a crisp square QR code locally with libqrencode and copy it to the clipboard as an SVG image.
- **Generated-link expiration tracking** — expiring paste links show a live countdown and are removed automatically from clipstar when they expire, including when pinned.
- **Contextual help** — `Ctrl-?` opens a help window specific to Normal, Search, URL MULTI, or FILE/FOLDER MULTI mode.
- **Resize-safe modal windows** — MULTI and Help windows are recreated and recentered after terminal resize, maximize, restore, mouse resizing, or GNOME tiling shortcuts while preserving cursor and viewport state.
- **Fuzzy search** — instant scored search across preview, MIME type, and ID with UTF-8-aware query editing and inline match highlighting.
- **Multi-selection** — select contiguous ranges or manual groups and copy compatible items together.
- **Mouse support** — click to focus, double-click to copy, `Ctrl`+click to toggle selection, and use the wheel to navigate.
- **Stable pinning** — keep up to five pinned items in insertion order. Pinned clips cannot be deleted directly, cleared in bulk, or edited by deleting members from a pinned MULTI item.
- **Pinned-member protection inside MULTI** — an individual URL, file, or folder that also exists as a pinned clip cannot be removed from another MULTI item. A selection containing a protected member is rejected as a whole.
- **Duplicate suppression and active-item guards** — repeated copies, externally opened paths, generated links, URL MULTI results, and edited active TEXT items are guarded against accidental duplicate history rows.
- **Automatic pruning** — the daemon keeps the newest 5,000 unpinned clips; pinned clips are excluded from ordinary pruning.
- **INCR protocol support** — handles large X11 clipboard transfers beyond the normal property size.
- **XFixes event mode** — when compiled with XFixes, the daemon reacts to clipboard owner changes without polling.
- **SQLite WAL mode** — daemon writes and TUI reads can proceed concurrently.
- **No GTK/Qt dependency** — the interface is ncurses-based and desktop integration uses small command-line helpers.

---

## Architecture

```text
                              X11 / XWayland CLIPBOARD
                                         │
                                         ▼
┌─────────────────────────────────────────────────────────────────────┐
│                         clipstar --daemon                           │
│                                                                     │
│  • Watches clipboard ownership and requests supported targets       │
│  • Normalizes text, URLs, images, files, folders, and MULTI items   │
│  • Deduplicates, tracks active_clip_id, prunes, and expires links   │
│  • Runs background sharing and QR jobs                              │
└───────────────┬───────────────────────────────┬─────────────────────┘
                │                               │
                │ SQLite WAL                    │ Unix socket, mode 0600
                ▼                               ▼
     ~/.local/share/clipstar/        /run/user/$UID/clipstar-share.sock
              clipstar.db                         ▲
                ▲                                 │ Ctrl-G / Ctrl-R
                │                                 │
┌───────────────┴─────────────────────────────────┴───────────────────┐
│                         clipstar TUI                                │
│                                                                     │
│  • Browses, searches, selects, pins, opens, edits, and deletes      │
│  • Writes restored content through wl-copy or xclip                 │
│  • Opens desktop items through xdg-open                             │
│  • Opens TEXT through VISUAL / EDITOR when configured               │
└─────────────────────────────────────────────────────────────────────┘
```

Most shared state is stored in SQLite. The TUI also uses a private Unix-domain socket for asynchronous `Ctrl-G` and `Ctrl-R` requests. The daemon acknowledges the request quickly, performs the work in a background worker, copies the result to the system clipboard, and stores completion state in SQLite.

If the TUI is still open, the result is shown in its status bar. If the TUI has closed, the daemon can use `notify-send` to display the completion message.

---

## Interface Concepts

### Active clipboard marker (`◉`)

The red `◉` marker identifies the row that currently matches the system clipboard. It is based on the daemon-maintained `active_clip_id` value, not simply on row order.

The marker is cleared when the clipboard changes to content clipstar intentionally ignores, including whitespace-only text, unsupported targets, and cut file operations.

### Type badges

| Badge | Meaning |
|---|---|
| `TEXT` | Plain UTF-8 text |
| `URL` | One HTTP or HTTPS URL |
| `IMAGE` | Stored image blob |
| `FILE` | One copied file |
| `FOLDER` | One copied directory |
| `MULTI` | A grouped FILE/FOLDER payload or a grouped URL payload |
| `MISSING` | A referenced path no longer exists |

A URL group uses the internal MIME type `application/x-clipstar-multi-url`. It still appears with the `MULTI` badge, but `Space` opens the dedicated URL MULTI dialog.

For FILE/FOLDER MULTI items, the main list shows `MISSING` only when every contained path is missing. If at least one path remains valid, the row stays usable and the dialog marks missing members individually.

### Cursor, footer, and status messages

- The focused row uses a light-gray background with black bold text.
- The footer keeps its shortcut hints visible on a light-gray background.
- Temporary status messages are placed in a black segment on the right instead of replacing the shortcuts.
- Selection counts, list positions, and expiration countdowns share the right-side status area.
- The ID/type/MIME detail display waits 250 ms for navigation to settle, reducing visual noise while scrolling quickly.
- Expiration text from the previous item disappears immediately when navigation begins and returns only after the new expiring item becomes stable.
- Shortcut text scrolls as a marquee only when the terminal is too narrow to display it completely.

### Contextual Help

Press `Ctrl-?` — commonly `Ctrl+Shift+/` — to open the shortcut reference for the current context:

- Normal Mode
- Search Mode
- URL MULTI
- FILE/FOLDER MULTI

The Help window supports scrolling and terminal resizing. When Help is opened above a MULTI dialog, resize events are returned to the MULTI owner so the base list, MULTI dialog, and Help window are rebuilt in the correct order without leaving stale geometry.

### Pinning and protected deletion

Up to five clips may be pinned. Pinned order reflects the order in which clips were pinned and does not change when a pinned clip becomes active again.

Protection rules:

- A pinned row cannot be deleted directly.
- `Shift+Delete` removes only unpinned history.
- A pinned MULTI clip cannot be modified by deleting members; unpin it first.
- A URL, FILE, or FOLDER that exists as an individually pinned clip cannot be removed from another MULTI item.
- If any selected MULTI member is protected, the whole deletion is refused before the confirmation dialog.

---

## Viewing and Editing TEXT Items

Press `Space` on a `TEXT` row. clipstar writes the current content to a private temporary `.txt` file and chooses the opener in this order:

```text
VISUAL → EDITOR → xdg-open
```

### With `VISUAL` or `EDITOR`

clipstar suspends ncurses, starts the configured editor, waits for it to finish, reads the temporary file again, and compares it with the original text.

The database item is changed only when the user saves different content. The update preserves:

- the same clip ID;
- the original timestamp and list position;
- the pinned state and pinned position;
- the `TEXT` type;
- the current cursor target.

If the edited row was the active clipboard item, clipstar also refreshes the system clipboard with the saved text without creating a duplicate history row. If an edit made from Search Mode no longer matches the query, the item is updated but may disappear from the filtered result list.

Whitespace-only or empty saved content is rejected and the original item is kept. Edited text is limited to 8 MiB.

Graphical editors must remain attached until editing is complete. Use their wait option when available:

```bash
export VISUAL="gnome-text-editor --wait"
export VISUAL="code --wait"
export VISUAL="emacsclient -c -a emacs"
```

Terminal editor examples:

```bash
export EDITOR="nano"
export EDITOR="vim"
export EDITOR="emacs"
```

### Without `VISUAL` and `EDITOR`

clipstar opens the temporary file through `xdg-open` and displays:

```text
Opened in view-only mode; set VISUAL or EDITOR to enable editing.
```

Because `xdg-open` may return before a graphical application closes, changes made in this fallback are intentionally not monitored or written back to the database.

---

## Sharing Links and Generating QR Codes

Sharing requests are sent to the running daemon through `/run/user/$UID/clipstar-share.sock`. The socket is created with mode `0600`.

### Generate a link with `Ctrl-G`

| Focus or selection | Result |
|---|---|
| One `TEXT` item | Uploads the text to dpaste and copies a seven-day paste link |
| One `URL` item | Shortens it through is.gd |
| Several URL items | Shortens each URL and copies the results as newline-separated URLs |
| One URL MULTI item | Shortens every URL contained in the group |
| Mixed `TEXT` and URL content | Combines the content and creates one dpaste link |
| Focused URL inside URL MULTI | Shortens only that URL |
| IMAGE or FILE/FOLDER content | Rejected as unsupported |

When a generated result contains several URLs, clipstar stores it as a URL MULTI item after the daemon observes the clipboard change.

The shortener uses `is.gd` as primary (with automatic fallback to `v.gd` and `da.gd` on transient errors or rate limits), rejects already-shortened links before sending a request, restricts shortening strictly to `http://` and `https://` URL items, and maps common invalid-URL, already-shortened, rate-limit, and service-outage responses to readable status messages. Paste creation uses `dpaste.com` as primary with automatic fallback to `dpaste.org`.

### Generate an SVG QR code with `Ctrl-R`

From the main list, `Ctrl-R` accepts one or more individual `TEXT` and `URL` clips. Multiple selected items are combined in display order with blank lines between them.

A URL MULTI item is deliberately not encoded as one QR code from the main list. Open it with `Space`, choose one URL, and press `Ctrl-R` inside the dialog.

QR output characteristics:

- generated locally by the daemon with libqrencode;
- SVG with square black modules and a white background;
- MIME type `image/svg+xml`;
- copied directly to the system clipboard as an `IMAGE` item;
- error correction attempted in the order H, Q, M, then L when capacity requires it.

### Background completion

The TUI only queues the job. Closing the TUI does not cancel a link or QR request. Completion appears in the TUI status bar when it is open; otherwise `notify-send` is used when available.

### Expiring generated links

Paste links request a seven-day expiry from dpaste. clipstar records the expiration timestamp, displays a live countdown in the footer, and periodically removes expired generated clips from the local database. Expiration cleanup also applies to pinned generated clips.

URL-shortener results do not receive clipstar expiration metadata.

> **Privacy notice:** `Ctrl-G` deliberately sends selected content to third-party services. Text/paste content is sent to dpaste.com and URLs are sent to is.gd. `Ctrl-R` is generated locally and does not require either service.

---

## How the Fuzzy Search Works

Press `/` to enter Search Mode. The title bar becomes a live search field. While the query is empty, list navigation and actions are blocked so commands cannot accidentally operate on the full history.

Search runs in memory across three fields:

| Field | Weight |
|---|---|
| Preview text | ×2 |
| MIME type | ×1 |
| Item ID | ×1 |

### Scoring algorithm

1. **Exact substring bonus (+2000)** — contiguous query matches receive a large bonus.
2. **Length bonus (+10 × query length)** — longer queries are rewarded.
3. **Consecutive character bonus (+100 per adjacent pair)** — tighter matches rank higher.
4. **Word-boundary bonus (+500 per character)** — matches after spaces, `/`, `-`, `_`, or `.` are strongly preferred.
5. **Span penalty (−1 per extra character between matches)** — scattered matches rank lower.
6. **Full contiguous block bonus (+1000)** — an uninterrupted match receives an additional bonus.

Results are sorted by score and then by timestamp. Candidates with no ordered subsequence match are hidden.

### Case folding and highlighting

Matching is case-insensitive and UTF-8 aware. The built-in case-folding helper covers Basic Latin, Latin-1 Supplement, and Latin Extended-A. Matched byte ranges are rendered in bold and underline.

### FTS5 trigram index

The database maintains a `clips_fts` FTS5 trigram table through insert, delete, and update triggers. The interactive fuzzy scorer still runs on the loaded preview data for immediate feedback. Raw FILE/FOLDER payload internals are excluded from the searchable body.

### Search behaviour

- `Esc` clears Search Mode and restores the previous focused ID and viewport when possible.
- Pin and delete rules are evaluated globally, not only against filtered results.
- `Space` can open or edit the focused search result.
- Editing a TEXT result can remove it from the current results when the saved text no longer matches.

---

## Keyboard Reference

### Normal Mode

| Key | Action |
|---|---|
| `↑` / `↓` | Move cursor up or down |
| `Ctrl+P` / `Ctrl+N` | Alternative previous/next navigation |
| `PgUp` / `PgDn` | Move one page |
| `Home` / `End` | Jump to first or last item |
| `Shift+↑` / `Shift+↓` | Extend or toggle a range selection |
| `Shift+PgUp` / `Shift+PgDn` | Extend selection by one page |
| `Shift+Home` / `Shift+End` | Extend selection to first or last item |
| `Enter` | Copy focused item or compatible selected items, then exit |
| `Space` | Open focused item; view/edit `TEXT`; open a MULTI dialog |
| `Ctrl+O` | Pin or unpin focused item, maximum five |
| `Ctrl+G` | Create a paste or shorten URL content |
| `Ctrl+R` | Generate an SVG QR code from TEXT/URL content |
| `/` | Enter Search Mode |
| `Delete` | Delete focused item or selected items after confirmation |
| `Shift+Delete` | Delete all unpinned history after confirmation |
| `r` / `F5` | Reload history from the database |
| `a` / `A` | Open the About window (main window only) |
| `Ctrl+?` | Open contextual Help |
| `Esc` | Clear selection; otherwise quit |
| `q` / `Q` | Quit |

### Search Mode

#### Result navigation and actions

| Key | Action |
|---|---|
| `↑` / `↓`, `Ctrl+P` / `Ctrl+N` | Move through results |
| `PgUp` / `PgDn` | Move one result page |
| `Home` / `End` | First or last result |
| Shift navigation | Extend result selection |
| `Enter` | Copy focused result or compatible selection and exit |
| `Space` | Open result, edit `TEXT`, or open MULTI |
| `Delete` | Delete focused result or selected results |
| `Ctrl+O` | Pin or unpin result |
| `Ctrl+G` | Create a paste or shorten URL content |
| `Ctrl+R` | Generate an SVG QR code |
| `Ctrl+?` | Open Search Help |
| `Esc` | Clear selection first; otherwise leave Search Mode |

#### Query editing

| Key | Alternate | Action |
|---|---|---|
| `←` / `→` | `Ctrl+B` / `Ctrl+F` | Move one Unicode character |
| `Home` / `End` | `Ctrl+A` / `Ctrl+E` | Beginning or end of query |
| `Alt+B` / `Alt+F` |  | Move one word |
| `Backspace` | `Ctrl+H` | Delete previous character |
| `Delete` | `Ctrl+D` | Delete next character |
| `Ctrl+W` | `Alt+Backspace` | Kill previous word |
| `Alt+D` |  | Kill next word |
| `Ctrl+K` |  | Kill from cursor to end |
| `Ctrl+U` |  | Kill from beginning to cursor |
| `Ctrl+Y` |  | Yank the killed text |
| `Ctrl+T` |  | Transpose adjacent characters |

### URL MULTI Dialog

| Key | Action |
|---|---|
| `↑` / `↓`, `Ctrl+P` / `Ctrl+N` | Move through URLs |
| `PgUp` / `PgDn`, `Home` / `End` | Page or boundary navigation |
| Shift navigation | Extend local selection |
| `Ctrl`+click | Toggle one URL |
| `Space` | Open focused URL in the default browser |
| `Enter` | Copy focused URL or selected URLs as a new clipboard item |
| `Delete` | Remove focused/selected URLs when not protected by pinning |
| `/` | Enter fuzzy Search Mode with `url:` pre-filled by default |
| `Ctrl+G` | Shorten only the URL under the cursor |
| `Ctrl+R` | Generate a QR code for only the URL under the cursor |
| `Ctrl+?` | Open URL MULTI Help |
| `Esc` | Clear local selection; otherwise close the dialog |

When `Ctrl-G` or `Ctrl-R` is pressed, any local selection is cleared because the operation intentionally targets only the URL under the cursor.

### FILE/FOLDER MULTI Dialog

| Key | Action |
|---|---|
| `↑` / `↓`, `Ctrl+P` / `Ctrl+N` | Move through paths |
| `PgUp` / `PgDn`, `Home` / `End` | Page or boundary navigation |
| Shift navigation | Extend local selection |
| `Ctrl`+click | Toggle one path |
| `Space` | Open focused path through `xdg-open` |
| `Enter` | Copy focused path or selected valid paths as a new clipboard item |
| `Delete` | Remove focused/selected paths when not protected by pinning |
| `/` | Enter fuzzy Search Mode |
| `Ctrl+?` | Open FILE/FOLDER MULTI Help |
| `Esc` | Clear local selection; otherwise close the dialog |

### Contextual Help

| Key | Action |
|---|---|
| `↑` / `↓` | Scroll one line |
| `PgUp` / `PgDn` | Scroll one page |
| `Ctrl+?` / `Esc` | Close Help and return to the caller |

### Mouse

| Action | Effect |
|---|---|
| Left click | Focus the clicked row and clear an ordinary range selection |
| Double left click | Copy the item and exit; inside MULTI, activate the item |
| `Ctrl`+click | Toggle manual selection |
| Scroll wheel | Navigate the active list or dialog |

### Copy, open, and delete rules

- `Space` always operates on the focused row. Existing selection is cleared first.
- `Enter` uses the selection when one exists; otherwise it uses the focused row.
- TEXT and URL selections are copied as newline-separated plain text.
- Compatible FILE/FOLDER selections are copied as a file clipboard payload.
- IMAGE multi-copy and unsupported mixed selections are rejected.
- Missing paths are never copied or opened.
- Deleting members updates the original MULTI row in place. More than one remaining member stays `MULTI`; one remaining member becomes `URL`, `FILE`, or `FOLDER`; zero members deletes the row.
- If the edited MULTI row is active, the system clipboard is synchronized with the updated payload.
- Temporary messages disappear when the user performs a new action, while shortcut hints remain visible.

---

## Dependencies

### Runtime

| Component | Purpose | Requirement |
|---|---|---|
| `libncursesw` | Terminal interface | Always |
| `libsqlite3` | History and application state | Always |
| `libX11` | Clipboard watcher | Always for the daemon |
| `libXfixes` | Event-driven clipboard ownership notifications | Built in by the provided Makefile |
| `libcurl` | dpaste and is.gd requests | Required for `Ctrl-G` |
| `libqrencode` | SVG QR matrix generation | Required for `Ctrl-R` |
| `xdg-open` | Opens URLs, images, paths, and view-only TEXT fallback | Required for open actions |
| `wl-copy` | Writes clipboard content in Wayland sessions | Required on Wayland |
| `xclip` | Writes clipboard content in X11 sessions | Required on X11 |
| `notify-send` | Completion notification when the TUI is closed, and launcher alerts | Optional but recommended |
| `x-terminal-emulator` | Terminal emulator used by `clipstar --launcher` | Required for `--launcher` |
| Editor from `VISUAL` / `EDITOR` | Monitored TEXT editing | Optional |

Network access to `https://dpaste.com/` and `https://is.gd/` is required only when `Ctrl-G` is used.

### Build-time packages

**Debian / Ubuntu:**

```bash
sudo apt install build-essential pkg-config \
    libncurses-dev libsqlite3-dev \
    libx11-dev libxfixes-dev \
    libcurl4-openssl-dev libqrencode-dev \
    xdg-utils wl-clipboard xclip libnotify-bin
```

**Fedora / RHEL:**

```bash
sudo dnf install gcc make pkg-config \
    ncurses-devel sqlite-devel \
    libX11-devel libXfixes-devel \
    libcurl-devel qrencode-devel \
    xdg-utils wl-clipboard xclip libnotify
```

**Arch Linux:**

```bash
sudo pacman -S base-devel ncurses sqlite libx11 libxfixes \
    curl qrencode xdg-utils wl-clipboard xclip libnotify
```

---

## Building from Source

The current source tree builds one binary containing the TUI, daemon, and launcher modes.

```bash
git clone https://github.com/ronannetox/clipstar.git
cd clipstar
make
```

The resulting executable is:

```text
build/clipstar
```

Useful targets:

```bash
make              # build TUI + daemon + launcher (build/clipstar)
make gui          # build optional GTK4 / libadwaita GUI (build/clipstar-gtk)
make run          # build and open the TUI
make run-gui      # build and open clipstar-gtk in --standalone mode
make install      # install clipstar under ~/.local by default
make install-gui  # install clipstar-gtk, desktop entry, and systemd unit
make clean        # remove build/
make uninstall
make uninstall-gui
```

### Optional GTK4 / libadwaita GUI (`clipstar-gtk`)

`clipstar-gtk` is an optional graphical frontend built separately via `make gui` (requires `gtk4` and `libadwaita-1` development packages), sharing the exact same SQLite database, fuzzy search engine, copy/open rules, and daemon IPC as the TUI.

- **Resident mode (default)**: hides the pre-warmed window on copy or close and reopens instantly on subsequent invocations (`clipstar-gtk`). Start hidden at login with `clipstar-gtk --background` (or `systemctl --user enable --now clipstar-gtk.service`), and stop with `clipstar-gtk --quit`.
- **Standalone mode**: run `clipstar-gtk --standalone` for a one-shot window that exits on copy or close.
- **Features**: virtualized `GtkListView`, asynchronous image thumbnails, native `TEXT` editor dialog with external `VISUAL`/`EDITOR` launch (`Ctrl+E`), `URL MULTI` and `FILE/FOLDER MULTI` dialogs with `/` fuzzy search (`url:` pre-filled for URL MULTI), contextual Help (`Ctrl+?`), and `AdwAboutDialog` (`a` in main window normal mode).

Manual equivalent:

```bash
cc -O2 -Wall -Wextra -g -std=c11 \
    -D_POSIX_C_SOURCE=200809L -D_XOPEN_SOURCE=600 -DHAVE_XFIXES \
    src/main.c src/common.c src/clipstar.c src/clipstar-ui.c \
    src/clipstar-actions.c src/clipstar-share.c \
    src/clipstar-daemon.c src/clipstar-launcher.c \
    -o clipstar \
    $(pkg-config --cflags --libs \
        ncursesw sqlite3 x11 xfixes libcurl libqrencode) \
    -lpthread
```

---

## Installation

The provided Makefile installs locally under `~/.local` unless `PREFIX` is overridden.

```bash
make
make install
```

It installs:

- `~/.local/bin/clipstar`
- `~/.config/systemd/user/clipstar.service`
- `~/.local/share/applications/clipstar.desktop`
- `~/.local/share/icons/hicolor/scalable/apps/clipstar.svg`
- `~/.local/share/man/man1/clipstar.1`
- `~/.local/share/licenses/clipstar/LICENSE`

Enable the daemon:

```bash
systemctl --user daemon-reload
systemctl --user enable --now clipstar.service
```

Launch the TUI:

```bash
clipstar
```

Launch the TUI inside `x-terminal-emulator` with single-instance notification handling (used by the desktop entry and recommended for global shortcuts):

```bash
clipstar --launcher
```

The same executable starts the daemon with:

```bash
clipstar --daemon
```

Ensure `~/.local/bin` is in `PATH`:

```bash
export PATH="$HOME/.local/bin:$PATH"
```

---

## Editor Configuration

### Shell-launched TUI

Add one or both variables to the shell profile used to open clipstar:

```bash
export VISUAL="emacsclient -c -a emacs"
export EDITOR="emacs"
```

`VISUAL` has priority over `EDITOR`.

### GNOME custom keyboard shortcuts

Use the built-in launcher as your GNOME custom shortcut command:

```bash
~/.local/bin/clipstar --launcher
```

`clipstar --launcher` checks whether a TUI instance is already running (notifying via `notify-send` if so), inherits your environment variables, and opens the TUI inside `x-terminal-emulator`.

Because a GNOME shortcut may not inherit variables from `.bashrc` or `.zshrc`, you can either set `VISUAL` / `EDITOR` directly in the shortcut command:

```bash
env VISUAL='emacsclient -c -a emacs' EDITOR='emacs' ~/.local/bin/clipstar --launcher
```

Or configure session-wide variables in `~/.config/environment.d/90-editor.conf`:

```ini
VISUAL="emacsclient -c -a emacs"
EDITOR=emacs
```

Log out and back in after changing session environment files. Desktop launch inheritance varies, so passing `env VISUAL=... EDITOR=...` to `clipstar --launcher` remains the deterministic option.

---

## File Locations

| File | Default path | Description |
|---|---|---|
| Binary | `~/.local/bin/clipstar` | TUI and daemon executable |
| Database | `$XDG_DATA_HOME/clipstar/clipstar.db` | History and application state |
| Database fallback | `~/.local/share/clipstar/clipstar.db` | Used when `XDG_DATA_HOME` is unset |
| TUI lock | `/run/user/$UID/clipstar.lock` | Prevents multiple TUI instances |
| Daemon lock | `/run/user/$UID/clipstar-daemon.lock` | Prevents multiple daemon instances |
| Sharing socket | `/run/user/$UID/clipstar-share.sock` | Private asynchronous job socket, mode `0600` |
| TEXT edit temporary file | `$XDG_RUNTIME_DIR/clipstar-text-ID-XXXXXX.txt` | Private temporary text passed to an editor |
| User service | `~/.config/systemd/user/clipstar.service` | Starts `clipstar --daemon` |
| Desktop entry | `~/.local/share/applications/clipstar.desktop` | Application launcher |
| Man page | `~/.local/share/man/man1/clipstar.1` | `man clipstar` documentation |

If `XDG_RUNTIME_DIR` is unavailable, temporary files and runtime locks fall back to an appropriate user runtime directory or `/tmp` according to the relevant helper.

---

## Systemd Integration

The daemon is intended to run as a user service:

```ini
[Unit]
Description=clipstar clipboard daemon
After=graphical-session.target

[Service]
ExecStart=%h/.local/bin/clipstar --daemon
Restart=on-failure
RestartSec=3

[Install]
WantedBy=graphical-session.target
```

Useful commands:

```bash
systemctl --user status clipstar.service
systemctl --user restart clipstar.service
journalctl --user -u clipstar.service -f
systemctl --user disable --now clipstar.service
```

Restart the daemon after updating the binary so the TUI and background service use the same Unix-socket protocol version.

The daemon requires an X11 display. On GNOME Wayland it watches the XWayland clipboard and therefore still requires `DISPLAY` and a running XWayland server.

---

## Tunables

Important compile-time constants include:

### Shared

| Constant | Default | Description |
|---|---:|---|
| `CLIPSTAR_VERSION` | `1.0.1051` | Program and IPC version label |
| `CS_MAX_HISTORY` | `5000` | Maximum ordinary unpinned history and selection capacity |
| `CS_PREVIEW_LEN` | `4096` | Maximum preview bytes |
| `CS_SHARE_PROTOCOL_VERSION` | `5` | TUI/daemon socket protocol |

### TUI

| Constant | Default | Description |
|---|---:|---|
| `CS_SEARCH_MAX` | `256` | Maximum query buffer size |
| `CS_REFRESH_MS` | `100 ms` | Database/status polling interval |
| `CS_DETAIL_STABILIZE_MS` | `250 ms` | Delay before ID/type/MIME and new expiry detail settles |
| `CS_MARQUEE_START_PAUSE_MS` | `1500 ms` | Initial pause before long footer hints scroll |
| `CS_MARQUEE_STEP_MS` | `180 ms` | Footer marquee step interval |

### Daemon

| Constant | Default | Description |
|---|---:|---|
| `CS_MAX_TEXT_LEN` | `8 MiB` | Maximum stored text payload |
| `CS_MAX_IMG_LEN` | `32 MiB` | Maximum stored image payload |
| `CS_POLL_MS` | `250 ms` | Polling fallback when XFixes is unavailable |
| `CS_EXPIRY_CLEANUP_INTERVAL_SEC` | `5 s` | Generated-link cleanup interval |
| `CS_SHARE_CONNECT_TIMEOUT_MS` | `3500 ms` | Sharing connection timeout |
| `CS_SHARE_TIMEOUT_MS` | `10000 ms` | Total sharing request timeout |
| `CS_SHARE_COMBINED_MAX` | `32 MiB` | Maximum combined content for a background share/QR job |

---

## Limitations and Security

- **X11/XWayland watcher** — native Wayland clipboard monitoring without XWayland is not implemented.
- **One X display** — the daemon connects to the display selected by `DISPLAY`.
- **Single TUI and daemon instance per user** — advisory lock files reject duplicates.
- **External helpers** — open/copy actions depend on `xdg-open`, `wl-copy`, or `xclip` being available in `PATH`.
- **Graphical editor wait semantics** — monitored TEXT editing requires an editor command that does not return before the user finishes. Configure `--wait` or an equivalent option.
- **View-only fallback** — when neither `VISUAL` nor `EDITOR` is available, `xdg-open` is intentionally not monitored and cannot update the history item.
- **Third-party sharing** — `Ctrl-G` sends selected content to dpaste.com or is.gd. Do not share secrets unless you intend to transmit them to those services.
- **No database encryption** — text and image history are stored as plaintext/raw blobs. Full-disk encryption is strongly recommended.
- **Remote expiration is service-controlled** — clipstar requests seven-day dpaste expiry and removes the local generated clip at its recorded expiry, but the remote service ultimately controls remote storage.
- **Compatible selections only** — TEXT/URL and FILE/FOLDER groups follow separate copy rules; IMAGE multi-copy and unsupported mixed groups are rejected.

---

## License

clipstar is licensed under the GNU General Public License version 3 or later.

See [LICENSE](LICENSE) for details.
