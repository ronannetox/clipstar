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
# Usage:
#   make           — builds build/clipstar
#   make run       — builds and runs build/clipstar
#   make clean     — removes build directory
#   make install   — installs the binary to ~/.local/bin
#   make uninstall — to uninstall clipstar

CC        := cc
BUILD_DIR := build
SRC_DIR   := src

APP       := clipstar

SRCS      := $(SRC_DIR)/main.c \
             $(SRC_DIR)/common.c \
             $(SRC_DIR)/clipstar-core.c \
             $(SRC_DIR)/clipstar.c \
             $(SRC_DIR)/clipstar-ui.c \
             $(SRC_DIR)/clipstar-actions.c \
             $(SRC_DIR)/clipstar-share.c \
             $(SRC_DIR)/clipstar-daemon.c \
             $(SRC_DIR)/clipstar-launcher.c

OBJS      := $(patsubst $(SRC_DIR)/%.c, $(BUILD_DIR)/%.o, $(SRCS))

BIN       := $(BUILD_DIR)/$(APP)

PREFIX ?= $(HOME)/.local
BIN_DIR = $(PREFIX)/bin
APP_DIR = $(PREFIX)/share/applications
ICON_DIR = $(PREFIX)/share/icons/hicolor/scalable/apps
LICENSE_DIR = $(PREFIX)/share/licenses/clipstar
MAN_DIR = $(PREFIX)/share/man/man1
SYSTEMD_USER_DIR = $(HOME)/.config/systemd/user

DEFINES := -D_POSIX_C_SOURCE=200809L -D_XOPEN_SOURCE=600 -DHAVE_XFIXES

PKG_CFLAGS := $(shell pkg-config --cflags ncursesw sqlite3 x11 xfixes libcurl libqrencode 2>/dev/null)
PKG_LIBS   := $(shell pkg-config --libs ncursesw sqlite3 x11 xfixes libcurl libqrencode 2>/dev/null)

CFLAGS := -O2 -Wall -Wextra -g -std=c11 $(DEFINES) $(PKG_CFLAGS)

ifeq ($(PKG_LIBS),)
    LDLIBS := -lncursesw -lsqlite3 -lX11 -lXfixes -lcurl -lqrencode -lpthread
else
    LDLIBS := $(PKG_LIBS) -lpthread
endif

.PHONY: all run clean install uninstall

all: $(BIN)

$(BUILD_DIR):
	mkdir -p $@

$(BUILD_DIR)/%.o: $(SRC_DIR)/%.c | $(BUILD_DIR)
	$(CC) $(CFLAGS) -c $< -o $@

# Header dependencies for incremental rebuilds
$(BUILD_DIR)/main.o: $(SRC_DIR)/common.h $(SRC_DIR)/clipstar.h $(SRC_DIR)/clipstar-daemon.h $(SRC_DIR)/clipstar-launcher.h
$(BUILD_DIR)/common.o: $(SRC_DIR)/common.h
$(BUILD_DIR)/clipstar-core.o: $(SRC_DIR)/clipstar-core.h $(SRC_DIR)/common.h
$(BUILD_DIR)/clipstar.o $(BUILD_DIR)/clipstar-ui.o $(BUILD_DIR)/clipstar-actions.o $(BUILD_DIR)/clipstar-share.o: \
    $(SRC_DIR)/clipstar.h $(SRC_DIR)/clipstar-core.h $(SRC_DIR)/clipstar-internal.h $(SRC_DIR)/common.h
$(BUILD_DIR)/clipstar-daemon.o: $(SRC_DIR)/clipstar-daemon.h $(SRC_DIR)/common.h
$(BUILD_DIR)/clipstar-launcher.o: $(SRC_DIR)/clipstar-launcher.h $(SRC_DIR)/common.h

$(BIN): $(OBJS)
	$(CC) $(OBJS) -o $@ $(LDLIBS)
	@echo "  → $@ built successfully"

run: $(BIN)
	./$(BIN)

install: $(BIN)
	install -Dm755 $(BIN) $(BIN_DIR)/$(APP)
	install -Dm644 ./data/clipstar.service $(SYSTEMD_USER_DIR)/clipstar.service
	install -Dm644 ./data/clipstar.desktop $(APP_DIR)/clipstar.desktop
	install -Dm644 ./data/clipstar.svg $(ICON_DIR)/clipstar.svg
	install -Dm644 ./data/clipstar.1 $(MAN_DIR)/clipstar.1
	install -Dm644 ./LICENSE $(LICENSE_DIR)/LICENSE
	@echo "  → installed to $(PREFIX)"
	@echo "  → enable daemon with: systemctl --user enable --now clipstar.service"

uninstall:
	rm -f $(BIN_DIR)/$(APP)
	rm -f $(SYSTEMD_USER_DIR)/clipstar.service
	rm -f $(APP_DIR)/clipstar.desktop
	rm -f $(ICON_DIR)/clipstar.svg
	rm -f $(MAN_DIR)/clipstar.1
	rm -f $(LICENSE_DIR)/LICENSE
	@echo "  → uninstalled clipstar (the database was not removed; please look for it in .local/share/clipstar/)"

clean:
	rm -rf $(BUILD_DIR)
