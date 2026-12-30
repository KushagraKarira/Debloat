# Android Debloater Makefile
#
# Targets:
#   make           - Build `debloater` (GUI + headless CLI)
#   make test      - Build and run headless GLib unit tests
#   make validate  - Validate packages.ini syntax and @shared deduplication
#   make install   - Install binary, packages.ini, .desktop, icon, and metainfo
#   make uninstall - Remove installed files
#   make tarball   - Package a portable release tarball for the current arch
#   make clean     - Remove build artifacts

APP_VERSION ?= 2.0.0
APP_ID      ?= com.KushagraKarira.Debloat
PREFIX      ?= /usr/local
BINDIR      ?= $(PREFIX)/bin
DATADIR     ?= $(PREFIX)/share
CC          ?= gcc
PYTHON      ?= python3

CFLAGS      ?= -O2 -Wall -Wextra -Wformat-security
DEFS        := -DAPP_VERSION=\"$(APP_VERSION)\"

GTK_CFLAGS  := $(shell pkg-config --cflags gtk4 libadwaita-1)
GTK_LIBS    := $(shell pkg-config --libs gtk4 libadwaita-1)
GIO_CFLAGS  := $(shell pkg-config --cflags gio-2.0 glib-2.0)
GIO_LIBS    := $(shell pkg-config --libs gio-2.0 glib-2.0)

CORE_SRCS   := src/adb.c src/packages.c src/undo.c src/qr.c
APP_SRCS    := src/main.c src/cli.c src/ui.c src/experimental.c $(CORE_SRCS) resources.c
TEST_SRCS   := tests/test_core.c $(CORE_SRCS)

TARGET      := debloater
TEST_BIN    := test_core
ARCH        := $(shell uname -m)

.PHONY: all test validate install uninstall tarball clean

all: $(TARGET)

resources.c: resources.xml packages.ini
	glib-compile-resources --target=resources.c --generate-source resources.xml

$(TARGET): $(APP_SRCS) src/types.h src/adb.h src/packages.h src/undo.h src/qr.h src/cli.h src/ui.h src/experimental.h
	$(CC) $(CFLAGS) $(DEFS) -o $(TARGET) $(APP_SRCS) $(GTK_CFLAGS) $(GTK_LIBS)

$(TEST_BIN): $(TEST_SRCS) src/types.h src/adb.h src/packages.h src/undo.h src/qr.h
	$(CC) $(CFLAGS) $(DEFS) -o $(TEST_BIN) $(TEST_SRCS) $(GIO_CFLAGS) $(GIO_LIBS)

test: $(TEST_BIN)
	./$(TEST_BIN)

validate:
	$(PYTHON) scripts/validate_packages.py

install: $(TARGET)
	install -Dm755 $(TARGET) $(DESTDIR)$(BINDIR)/$(TARGET)
	install -Dm644 packages.ini $(DESTDIR)$(DATADIR)/debloater/packages.ini
	install -Dm644 data/$(APP_ID).desktop $(DESTDIR)$(DATADIR)/applications/$(APP_ID).desktop
	install -Dm644 data/$(APP_ID).metainfo.xml $(DESTDIR)$(DATADIR)/metainfo/$(APP_ID).metainfo.xml
	install -Dm644 ProjectLogo.svg $(DESTDIR)$(DATADIR)/icons/hicolor/scalable/apps/$(APP_ID).svg

uninstall:
	rm -f $(DESTDIR)$(BINDIR)/$(TARGET)
	rm -f $(DESTDIR)$(DATADIR)/debloater/packages.ini
	rm -f $(DESTDIR)$(DATADIR)/applications/$(APP_ID).desktop
	rm -f $(DESTDIR)$(DATADIR)/metainfo/$(APP_ID).metainfo.xml
	rm -f $(DESTDIR)$(DATADIR)/icons/hicolor/scalable/apps/$(APP_ID).svg

tarball: $(TARGET)
	./packaging/build-tarball.sh "$(APP_VERSION)" "$(ARCH)"

clean:
	rm -f $(TARGET) $(TEST_BIN) resources.c debloater-*.tar.gz
