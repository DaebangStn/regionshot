# make            both programs
# make test       every test, on a private display and D-Bus
# make bench      how long the user waits for what, on the real display (takes ~20 s; the mouse is not touched)
# make SAN=1      with the address and undefined behaviour sanitizers (make clean first)
CFLAGS ?= -O3 -g
WARN = -std=gnu11 -Wall -Wextra -Wshadow -Wstrict-prototypes -Wmissing-prototypes -Wvla
PREFIX ?= $(HOME)/.local
O ?= build
ifdef SAN
CFLAGS += -fsanitize=address,undefined -fno-omit-frame-pointer
endif

# zlib is linked in, so at run time the capture program needs only libGL and the X libraries, the editor only GTK 3
LIBS = -l:libz.a -lm
CAPTURE_LIBS = -lX11 -lXrender -lXrandr -lXcomposite -lGL
GTK_CFLAGS := $(shell pkg-config --cflags gtk+-3.0 x11)
GTK_LIBS := $(shell pkg-config --libs gtk+-3.0 x11)

SHARED = base ipc png dpi
CAPTURE = regionshot pick bar target screen x11 clipboard file
EDITOR = edit window canvas typing list doc item shrink style icons tray

all: $(O)/regionshot $(O)/regionshot-edit

$(O)/regionshot: $(patsubst %,$(O)/%.o,$(CAPTURE) $(SHARED))
	$(CC) $(CFLAGS) $(LDFLAGS) $^ -o $@ $(CAPTURE_LIBS) $(LIBS)
$(O)/regionshot-edit: $(patsubst %,$(O)/%.o,$(EDITOR) $(SHARED))
	$(CC) $(CFLAGS) $(LDFLAGS) $^ -o $@ $(GTK_LIBS) $(LIBS)
$(patsubst %,$(O)/%.o,$(EDITOR)): WARN += $(GTK_CFLAGS)
$(O)/%.o: src/%.c Makefile | $(O)
	$(CC) $(WARN) $(CFLAGS) $(CPPFLAGS) -MMD -MP -c $< -o $@
$(O):
	mkdir -p $@
-include $(wildcard $(O)/*.d)

# A private D-Bus session too: the editor must not reach the one already open on the real screen
TESTS = unit capture pick edit tray
PRIVATE_BUS = dbus-run-session --config-file=tests/dbus.conf --
test: all $(O)/unit
	$(MAKE) -j$(words $(TESTS)) --output-sync=target $(addprefix test-,$(TESTS))
test-unit: $(O)/unit
	$<
test-%:
	REGIONSHOT_BIN=$(abspath $(O))/regionshot $(PRIVATE_BUS) python3 tests/test_$*.py
$(O)/unit: tests/unit.c $(patsubst %,$(O)/%.o,base ipc png shrink)
	$(CC) $(WARN) $(CFLAGS) -Isrc $^ -o $@ $(LIBS)

# Under another name, so that it runs beside the installed one and leaves the clipboard alone
bench:
	$(MAKE) O=build/bench CPPFLAGS='-DAPP_NAME=\"regionshot-bench\" -DCLIPBOARD_NAME=\"REGIONSHOT_BENCH\"'
	$(PRIVATE_BUS) python3 tests/bench.py $(abspath build/bench)

install: all
	install -Dm755 -t $(PREFIX)/bin $(O)/regionshot $(O)/regionshot-edit
	sed 's#@BIN@#$(PREFIX)/bin#' regionshot-edit.desktop.in > $(O)/regionshot-edit.desktop
	install -Dm644 -t $(PREFIX)/share/applications $(O)/regionshot-edit.desktop

clean:
	rm -rf build

.PHONY: all test test-unit bench install clean
