# regionshot

Press the key, the screen freezes, drag a region: the image is on the clipboard and in `~/Pictures/YYYYMMDD-HHMMSS.png`.
The capture then opens in the editor. Esc or right click cancels. X11 only. Original pixels, with the screen's DPI (`Xft.dpi`) written into the PNG.

- Editor (`regionshot-edit [file]`): select V, pen P, marker M, line L, arrow A, rectangle R, ellipse E, text T, mosaic B,
  crop C; Shift keeps lines at 45° and boxes square; Ctrl+wheel zooms, Ctrl+0 fits. Ctrl+C copies, Ctrl+S writes
  `<name>-edit.png`; the capture itself is never changed. Past captures are in the strip on the right.
- Tray icon: click for the menu (capture, open the editor, quit), double click opens the editor, middle click captures.
  Closing the editor's window hides it; marks stay until the program quits.
- `regionshot --resident --no-edit` captures without the editor and its tray icon.
- Run time: the capture program needs only libX11 and libGL, the editor GTK 3 (zlib is linked in).
  Build: `libx11-dev libgl-dev zlib1g-dev libgtk-3-dev`.
- `make install` puts it in `~/.local/bin`; bind a key to `regionshot`, autostart `regionshot --resident`.
- `make test` runs on a private virtual display (Xvfb, xdotool, xrdb, python3 with PIL and python-xlib) and a private D-Bus.
- Why it is fast: see the comment at the top of `regionshot.c`.
