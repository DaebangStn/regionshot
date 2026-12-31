CFLAGS ?= -O2 -Wall -Wextra
# zlib is linked in, so the capture program needs only libGL and the X libraries at run time, the editor only GTK 3
ZLIB = -l:libz.a
PREFIX ?= $(HOME)/.local

all: regionshot regionshot-edit

regionshot: regionshot.c shared.h
	$(CC) $(CFLAGS) $< -o $@ -lX11 -lXrandr -lXcomposite -lGL $(ZLIB) -lm

regionshot-edit: edit.c shared.h
	$(CC) $(CFLAGS) $< -o $@ $$(pkg-config --cflags --libs gtk+-3.0 x11) $(ZLIB) -lm

# A private D-Bus session too: the editor must not reach the one already open on the real screen
test: all
	$(MAKE) -j4 --output-sync=target test-capture test-edit test-tray test-pick
test-capture test-edit test-tray test-pick:
	dbus-run-session --config-file=test-dbus.conf -- python3 $(subst -,_,$(subst capture,regionshot,$@)).py

install: all
	install -Dm755 -t $(PREFIX)/bin regionshot regionshot-edit
	sed 's#@BIN@#$(PREFIX)/bin#' regionshot-edit.desktop.in > regionshot-edit.desktop
	install -Dm644 -t $(PREFIX)/share/applications regionshot-edit.desktop

.PHONY: all test test-capture test-edit test-tray test-pick install
