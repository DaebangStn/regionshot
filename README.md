# regionshot

Press the key, the screen freezes, drag a region: the image is on the clipboard and in `~/Pictures/YYYYMMDD-HHMMSS.png`.
Esc or right click cancels. X11 only. Original pixels, with the screen's DPI (`Xft.dpi`) written into the PNG.

- Run time needs only libX11 and libGL (zlib is linked in). Build: `libx11-dev libgl-dev zlib1g-dev`.
- `make install` puts it in `~/.local/bin`; bind a key to `regionshot`, autostart `regionshot --resident`.
- `make test` runs on a private virtual display (Xvfb, xdotool, xrdb, python3 with PIL and python-xlib).
- Why it is fast: see the comment at the top of `regionshot.c`.
