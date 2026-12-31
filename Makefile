# make              both programs
# make test         every test, on private displays and a private D-Bus
# make bench        how long the user waits for what, on the real display (takes ~20 s; the mouse is not touched)
# make install      into ~/.local; PREFIX= and DESTDIR= as usual. make uninstall takes it away again
# make deb          a package for Debian and Ubuntu; make dist: the source of the last commit. Both in build/
# SAN=1 O=build/san with the address and undefined behaviour sanitizers
VERSION = 1.0.0

CFLAGS ?= -O3 -g
WARN = -std=gnu11 -Wall -Wextra -Wshadow -Wstrict-prototypes -Wmissing-prototypes -Wvla -Wno-unused-parameter
PREFIX ?= $(HOME)/.local
O ?= build
ifdef SAN
CFLAGS += -fsanitize=address,undefined -fno-omit-frame-pointer
# GTK keeps things until the end; and freed memory is held back, but not so much that the endurance test takes it for a leak
export ASAN_OPTIONS = detect_leaks=0:quarantine_size_mb=8
export UBSAN_OPTIONS = halt_on_error=1:print_stacktrace=1
endif

# zlib is linked in, so at run time the capture program needs only libGL and the X libraries, the editor only GTK 3
LIBS = -l:libz.a -lm
CAPTURE_LIBS = -lX11 -lXrender -lXrandr -lXcomposite -lGL
GTK_CFLAGS := $(shell pkg-config --cflags gtk+-3.0 x11)
GTK_LIBS := $(shell pkg-config --libs gtk+-3.0 x11)

SHARED = base ipc png dpi folder
CAPTURE = regionshot pick bar target screen x11 clipboard file
EDITOR = edit window theme actions options canvas mouse handles typing list doc item shrink style icons tray

all: $(O)/regionshot $(O)/regionshot-edit

$(O)/regionshot: $(patsubst %,$(O)/%.o,$(CAPTURE) $(SHARED))
	$(CC) $(CFLAGS) $(LDFLAGS) $^ -o $@ $(CAPTURE_LIBS) $(LIBS)
$(O)/regionshot-edit: $(patsubst %,$(O)/%.o,$(EDITOR) $(SHARED))
	$(CC) $(CFLAGS) $(LDFLAGS) $^ -o $@ $(GTK_LIBS) $(LIBS)
$(patsubst %,$(O)/%.o,$(EDITOR)): WARN += $(GTK_CFLAGS)
$(O)/%.o: src/%.c Makefile | $(O)
	$(CC) $(WARN) $(CFLAGS) $(CPPFLAGS) -DVERSION='"$(VERSION)"' -MMD -MP -c $< -o $@
$(O):
	mkdir -p $@
-include $(wildcard $(O)/*.d)

# A private D-Bus session too: the editor must not reach the one already open on the real screen
TESTS = unit capture nogl pick edit tray unsaved soak
PRIVATE_BUS = dbus-run-session --config-file=tests/dbus.conf --
test: all $(O)/unit
	$(MAKE) -j$(words $(TESTS)) --output-sync=target $(addprefix test-,$(TESTS))
test-unit: $(O)/unit
	$<
test-nogl:
	REGIONSHOT_BIN=$(abspath $(O))/regionshot $(PRIVATE_BUS) python3 tests/test_capture.py -extension GLX
test-%:
	REGIONSHOT_BIN=$(abspath $(O))/regionshot $(PRIVATE_BUS) python3 tests/test_$*.py
$(O)/unit: tests/unit.c $(patsubst %,$(O)/%.o,base ipc png shrink)
	$(CC) $(WARN) $(CFLAGS) -Isrc $^ -o $@ $(LIBS)

# Under another name, so that it runs beside the installed one and leaves the clipboard alone
bench:
	$(MAKE) O=build/bench CPPFLAGS='-DAPP_NAME=\"regionshot-bench\" -DCLIPBOARD_NAME=\"REGIONSHOT_BENCH\"'
	$(PRIVATE_BUS) python3 tests/bench.py $(abspath build/bench)

install: all
	install -Dm755 -t $(DESTDIR)$(PREFIX)/bin $(O)/regionshot $(O)/regionshot-edit
	sed 's#@BIN@#$(PREFIX)/bin#' regionshot-edit.desktop.in > $(O)/regionshot-edit.desktop
	install -Dm644 -t $(DESTDIR)$(PREFIX)/share/applications $(O)/regionshot-edit.desktop

uninstall:
	rm -f $(DESTDIR)$(PREFIX)/bin/regionshot $(DESTDIR)$(PREFIX)/bin/regionshot-edit
	rm -f $(DESTDIR)$(PREFIX)/share/applications/regionshot-edit.desktop

# What it depends on is read from the programs themselves
DEB = $(O)/deb
deb: all
	rm -rf $(DEB)
	$(MAKE) install PREFIX=/usr DESTDIR=$(DEB)/root
	strip $(DEB)/root/usr/bin/*
	install -Dm644 -t $(DEB)/root/usr/share/doc/regionshot README.md CHANGELOG.md
	install -Dm644 LICENSE $(DEB)/root/usr/share/doc/regionshot/copyright
	install -d $(DEB)/debian $(DEB)/root/DEBIAN
	touch $(DEB)/debian/control
	sed -e 's/@VERSION@/$(VERSION)/' -e "s/@ARCH@/$$(dpkg --print-architecture)/" \
	    -e "s/@DEPENDS@/$$(cd $(DEB) && dpkg-shlibdeps -O root/usr/bin/* | sed 's/^shlibs:Depends=//')/" \
	    debian-control.in > $(DEB)/root/DEBIAN/control
	dpkg-deb --build --root-owner-group $(DEB)/root $(O)

dist:
	mkdir -p $(O)
	git archive --prefix=regionshot-$(VERSION)/ -o $(O)/regionshot-$(VERSION).tar.gz HEAD

clean:
	rm -rf build

.PHONY: all test test-unit test-nogl bench install uninstall deb dist clean
