# Makefile — clipstar
#
# Build dependencies:
#   ncurses   (libncurses-dev / ncurses-devel)
#   sqlite3   (libsqlite3-dev / sqlite-devel)
#   X11/Xlib   (libx11-dev / libX11-devel)
#   libcurl     (libcurl4-openssl-dev / libcurl-devel)
#   libqrencode (libqrencode-dev / qrencode-devel)
#
# Runtime dependencies (for ENTER → copy to clipboard):
#   Wayland: wl-copy   (wl-clipboard package)
#   X11:     xclip
#   Desktop notifications: notify-send (libnotify-bin / libnotify)
#
# Optional GTK4 / libadwaita GUI dependencies (for make gui):
#   gtk4          (libgtk-4-dev / gtk4-devel)
#   libadwaita-1  (libadwaita-1-dev / libadwaita-devel)
#
# Usage:
#   make               — builds build/clipstar (TUI + daemon + launcher)
#   make gui           — builds build/clipstar-gtk (GTK4 / libadwaita GUI)
#   make run           — builds and runs build/clipstar
#   make run-gui       — builds and runs build/clipstar-gtk --standalone
#   make clean         — removes build directory
#   make install       — installs clipstar to ~/.local/bin
#   make install-gui   — installs clipstar-gtk, desktop entry, and systemd unit
#   make uninstall     — uninstalls clipstar
#   make uninstall-gui — uninstalls clipstar-gtk

CC        := cc
BUILD_DIR := build
SRC_DIR   := src

APP       := clipstar
GUI_APP   := clipstar-gtk
GUI_DIR   := $(SRC_DIR)/gui
GUI_BUILD := $(BUILD_DIR)/gui

SRCS      := $(SRC_DIR)/main.c \
             $(SRC_DIR)/common.c \
             $(SRC_DIR)/clipstar-core.c \
             $(SRC_DIR)/clipstar-ops.c \
             $(SRC_DIR)/clipstar-ipc.c \
             $(SRC_DIR)/clipstar.c \
             $(SRC_DIR)/clipstar-ui.c \
             $(SRC_DIR)/clipstar-actions.c \
             $(SRC_DIR)/clipstar-share.c \
             $(SRC_DIR)/clipstar-daemon.c \
             $(SRC_DIR)/clipstar-launcher.c

OBJS      := $(patsubst $(SRC_DIR)/%.c, $(BUILD_DIR)/%.o, $(SRCS))

GUI_SHARED_OBJS := $(BUILD_DIR)/common.o \
                   $(BUILD_DIR)/clipstar-core.o \
                   $(BUILD_DIR)/clipstar-ops.o \
                   $(BUILD_DIR)/clipstar-ipc.o

GUI_SRCS  := $(GUI_DIR)/clipstar-gtk-main.c \
             $(GUI_DIR)/clipstar-gtk-model.c \
             $(GUI_DIR)/clipstar-gtk-thumbs.c \
             $(GUI_DIR)/clipstar-gtk-window.c \
             $(GUI_DIR)/clipstar-gtk-dialogs.c

GUI_OBJS  := $(patsubst $(GUI_DIR)/%.c, $(GUI_BUILD)/%.o, $(GUI_SRCS))

BIN       := $(BUILD_DIR)/$(APP)
GUI_BIN   := $(BUILD_DIR)/$(GUI_APP)

PREFIX ?= $(HOME)/.local
BIN_DIR = $(PREFIX)/bin
APP_DIR = $(PREFIX)/share/applications
ICON_DIR = $(PREFIX)/share/icons/hicolor/scalable/apps
LICENSE_DIR = $(PREFIX)/share/licenses/clipstar
MAN_DIR = $(PREFIX)/share/man/man1
SYSTEMD_USER_DIR = $(HOME)/.config/systemd/user

DEFINES := -D_POSIX_C_SOURCE=200809L -D_XOPEN_SOURCE=600 -DHAVE_XFIXES

PKG_CFLAGS     := $(shell pkg-config --cflags ncursesw sqlite3 x11 xfixes libcurl libqrencode 2>/dev/null)
PKG_LIBS       := $(shell pkg-config --libs ncursesw sqlite3 x11 xfixes libcurl libqrencode 2>/dev/null)
GUI_PKG_CFLAGS := $(shell pkg-config --cflags gtk4 libadwaita-1 sqlite3 2>/dev/null)
GUI_PKG_LIBS   := $(shell pkg-config --libs gtk4 libadwaita-1 sqlite3 2>/dev/null)

CFLAGS     := -O2 -Wall -Wextra -g -std=c11 $(DEFINES) $(PKG_CFLAGS)
GUI_CFLAGS := -O2 -Wall -Wextra -g -std=c11 $(DEFINES) $(GUI_PKG_CFLAGS)

ifeq ($(PKG_LIBS),)
    LDLIBS := -lncursesw -lsqlite3 -lX11 -lXfixes -lcurl -lqrencode -lpthread
else
    LDLIBS := $(PKG_LIBS) -lpthread
endif

GUI_LDLIBS := $(GUI_PKG_LIBS) -lpthread

.PHONY: all gui run run-gui clean install install-gui uninstall uninstall-gui

all: $(BIN)

gui: $(GUI_BIN)

$(BUILD_DIR):
	mkdir -p $@

$(GUI_BUILD): | $(BUILD_DIR)
	mkdir -p $@

$(BUILD_DIR)/%.o: $(SRC_DIR)/%.c | $(BUILD_DIR)
	$(CC) $(CFLAGS) -c $< -o $@

$(GUI_BUILD)/%.o: $(GUI_DIR)/%.c | $(GUI_BUILD)
	$(CC) $(GUI_CFLAGS) -c $< -o $@

# Header dependencies for incremental rebuilds
$(BUILD_DIR)/main.o: $(SRC_DIR)/common.h $(SRC_DIR)/clipstar.h $(SRC_DIR)/clipstar-daemon.h $(SRC_DIR)/clipstar-launcher.h
$(BUILD_DIR)/common.o: $(SRC_DIR)/common.h
$(BUILD_DIR)/clipstar-core.o: $(SRC_DIR)/clipstar-core.h $(SRC_DIR)/common.h
$(BUILD_DIR)/clipstar-ops.o: $(SRC_DIR)/clipstar-ops.h $(SRC_DIR)/clipstar-core.h $(SRC_DIR)/common.h
$(BUILD_DIR)/clipstar-ipc.o: $(SRC_DIR)/clipstar-ipc.h $(SRC_DIR)/clipstar-core.h $(SRC_DIR)/common.h
$(BUILD_DIR)/clipstar.o $(BUILD_DIR)/clipstar-ui.o $(BUILD_DIR)/clipstar-actions.o $(BUILD_DIR)/clipstar-share.o: \
    $(SRC_DIR)/clipstar.h $(SRC_DIR)/clipstar-core.h $(SRC_DIR)/clipstar-ops.h $(SRC_DIR)/clipstar-ipc.h $(SRC_DIR)/clipstar-internal.h $(SRC_DIR)/common.h
$(BUILD_DIR)/clipstar-daemon.o: $(SRC_DIR)/clipstar-daemon.h $(SRC_DIR)/common.h
$(BUILD_DIR)/clipstar-launcher.o: $(SRC_DIR)/clipstar-launcher.h $(SRC_DIR)/common.h
$(GUI_OBJS): $(GUI_DIR)/clipstar-gtk-internal.h $(SRC_DIR)/clipstar-core.h $(SRC_DIR)/clipstar-ops.h $(SRC_DIR)/clipstar-ipc.h $(SRC_DIR)/common.h

$(BIN): $(OBJS)
	$(CC) $(OBJS) -o $@ $(LDLIBS)
	@echo "  → $@ built successfully"

$(GUI_BIN): $(GUI_SHARED_OBJS) $(GUI_OBJS)
	@if [ -z "$(GUI_PKG_LIBS)" ]; then \
		echo "Error: gtk4 and libadwaita-1 development packages are required for 'make gui'." >&2; \
		exit 1; \
	fi
	$(CC) $(GUI_SHARED_OBJS) $(GUI_OBJS) -o $@ $(GUI_LDLIBS)
	@echo "  → $@ built successfully"

run: $(BIN)
	./$(BIN)

run-gui: $(GUI_BIN)
	./$(GUI_BIN) --standalone

install: $(BIN)
	install -Dm755 $(BIN) $(BIN_DIR)/$(APP)
	install -Dm644 ./data/clipstar.service $(SYSTEMD_USER_DIR)/clipstar.service
	install -Dm644 ./data/clipstar.desktop $(APP_DIR)/clipstar.desktop
	install -Dm644 ./data/clipstar.svg $(ICON_DIR)/clipstar.svg
	install -Dm644 ./data/clipstar.1 $(MAN_DIR)/clipstar.1
	install -Dm644 ./LICENSE $(LICENSE_DIR)/LICENSE
	@echo "  → installed to $(PREFIX)"
	@echo "  → enable daemon with: systemctl --user enable --now clipstar.service"

install-gui: $(GUI_BIN)
	install -Dm755 $(GUI_BIN) $(BIN_DIR)/$(GUI_APP)
	install -Dm644 ./data/clipstar-gtk.desktop $(APP_DIR)/clipstar-gtk.desktop
	install -Dm644 ./data/clipstar-gtk.service $(SYSTEMD_USER_DIR)/clipstar-gtk.service
	install -Dm644 ./data/clipstar.svg $(ICON_DIR)/clipstar.svg
	@echo "  → installed $(GUI_APP) to $(PREFIX)"
	@echo "  → optional resident autostart: systemctl --user enable --now clipstar-gtk.service"

uninstall:
	rm -f $(BIN_DIR)/$(APP)
	rm -f $(SYSTEMD_USER_DIR)/clipstar.service
	rm -f $(APP_DIR)/clipstar.desktop
	rm -f $(ICON_DIR)/clipstar.svg
	rm -f $(MAN_DIR)/clipstar.1
	rm -f $(LICENSE_DIR)/LICENSE
	@echo "  → uninstalled clipstar (the database was not removed; please look for it in .local/share/clipstar/)"

uninstall-gui:
	rm -f $(BIN_DIR)/$(GUI_APP)
	rm -f $(APP_DIR)/clipstar-gtk.desktop
	rm -f $(SYSTEMD_USER_DIR)/clipstar-gtk.service
	@echo "  → uninstalled $(GUI_APP)"

clean:
	rm -rf $(BUILD_DIR)
