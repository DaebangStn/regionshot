CFLAGS ?= -O2 -Wall -Wextra
# zlib is linked in, so only libX11 and libGL are needed at run time
LDLIBS = -lX11 -lGL -l:libz.a
PREFIX ?= $(HOME)/.local

regionshot: regionshot.c
	$(CC) $(CFLAGS) $< -o $@ $(LDLIBS)

test: regionshot
	python3 test_regionshot.py

install: regionshot
	install -Dm755 regionshot $(PREFIX)/bin/regionshot

.PHONY: test install
