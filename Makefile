# Android Debloater Makefile (Linux, macOS, and Windows/MSYS2)
#
# Targets:
#   make           - Build `debloater` (plus `debloater-cli.exe` on Windows)
#   make test      - Build and run headless GLib unit tests
#   make validate  - Validate packages.ini syntax and @shared deduplication
#   make install   - Install binary, packages.ini, .desktop, icon, and metainfo (Linux)
#   make uninstall - Remove installed files
#   make tarball   - Package a portable release archive for the current OS/arch
#   make clean     - Remove build artifacts

APP_VERSION ?= 2.0.0
APP_ID      ?= com.KushagraKarira.Debloat
PREFIX      ?= /usr/local
BINDIR      ?= $(PREFIX)/bin
DATADIR     ?= $(PREFIX)/share
ifeq ($(origin CC),default)
CC := gcc
endif
PYTHON      ?= python3

OS_NAME     := $(shell uname -s)
ARCH        := $(shell uname -m)

ifneq (,$(filter MINGW% MSYS% CYGWIN%,$(OS_NAME)))
    IS_WINDOWS := 1
    EXEEXT     := .exe
    GUI_LDFLAGS := -mwindows
else
    IS_WINDOWS := 0
    EXEEXT     :=
    GUI_LDFLAGS :=
endif

CFLAGS      ?= -O2 -Wall -Wextra -Wformat-security
DEFS        := -DAPP_VERSION=\"$(APP_VERSION)\"

GTK_CFLAGS  := $(shell pkg-config --cflags gtk4 libadwaita-1)
GTK_LIBS    := $(shell pkg-config --libs gtk4 libadwaita-1)
GIO_CFLAGS  := $(shell pkg-config --cflags gio-2.0 glib-2.0)
GIO_LIBS    := $(shell pkg-config --libs gio-2.0 glib-2.0)

CORE_SRCS   := src/platform.c src/adb.c src/packages.c src/undo.c
APP_SRCS    := src/main.c src/cli.c src/ui.c src/experimental.c $(CORE_SRCS) resources.c
TEST_SRCS   := tests/test_core.c $(CORE_SRCS)
HEADERS     := src/types.h src/platform.h src/adb.h src/packages.h src/undo.h src/cli.h src/ui.h src/experimental.h

TARGET      := debloater$(EXEEXT)
CLI_TARGET  := debloater-cli.exe
TEST_BIN    := test_core$(EXEEXT)

.PHONY: all test validate install uninstall tarball clean

ifeq ($(IS_WINDOWS),1)
all: $(TARGET) $(CLI_TARGET)
else
all: $(TARGET)
endif

resources.c: resources.xml packages.ini
	glib-compile-resources --target=resources.c --generate-source resources.xml

$(TARGET): $(APP_SRCS) $(HEADERS)
	$(CC) $(CFLAGS) $(DEFS) -o $(TARGET) $(APP_SRCS) $(GTK_CFLAGS) $(GTK_LIBS) $(GUI_LDFLAGS)

$(CLI_TARGET): $(APP_SRCS) $(HEADERS)
	$(CC) $(CFLAGS) $(DEFS) -o $(CLI_TARGET) $(APP_SRCS) $(GTK_CFLAGS) $(GTK_LIBS)

$(TEST_BIN): $(TEST_SRCS) src/types.h src/platform.h src/adb.h src/packages.h src/undo.h
	$(CC) $(CFLAGS) $(DEFS) -o $(TEST_BIN) $(TEST_SRCS) $(GIO_CFLAGS) $(GIO_LIBS)

test: $(TEST_BIN)
	./$(TEST_BIN)

validate:
	$(PYTHON) scripts/validate_packages.py

install: $(TARGET)
	install -Dm755 $(TARGET) $(DESTDIR)$(BINDIR)/$(TARGET)
	install -Dm644 packages.ini $(DESTDIR)$(DATADIR)/debloater/packages.ini
ifeq ($(OS_NAME),Linux)
	install -Dm644 data/$(APP_ID).desktop $(DESTDIR)$(DATADIR)/applications/$(APP_ID).desktop
	install -Dm644 data/$(APP_ID).metainfo.xml $(DESTDIR)$(DATADIR)/metainfo/$(APP_ID).metainfo.xml
	install -Dm644 ProjectLogo.svg $(DESTDIR)$(DATADIR)/icons/hicolor/scalable/apps/$(APP_ID).svg
endif

uninstall:
	rm -f $(DESTDIR)$(BINDIR)/$(TARGET)
	rm -f $(DESTDIR)$(DATADIR)/debloater/packages.ini
	rm -f $(DESTDIR)$(DATADIR)/applications/$(APP_ID).desktop
	rm -f $(DESTDIR)$(DATADIR)/metainfo/$(APP_ID).metainfo.xml
	rm -f $(DESTDIR)$(DATADIR)/icons/hicolor/scalable/apps/$(APP_ID).svg

tarball: all
ifeq ($(IS_WINDOWS),1)
	./packaging/windows/package-windows.sh "$(APP_VERSION)"
else ifeq ($(OS_NAME),Darwin)
	./packaging/macos/build-dmg.sh "$(APP_VERSION)"
else
	./packaging/build-tarball.sh "$(APP_VERSION)" "$(ARCH)"
endif

clean:
	rm -f debloater debloater.exe debloater-cli.exe test_core test_core.exe resources.c
	rm -f debloater-*.tar.gz debloater-*.zip debloater-*.dmg debloater-*-setup.exe
	rm -rf "Android Debloater.app" dist-win dist-mac
