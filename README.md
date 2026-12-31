# regionshot

Press the key, the screen freezes, pick what to capture: it is on the clipboard and in
`~/Pictures/YYYYMMDD-HHMMSS.png`, and opens in the editor. X11 only. Original pixels, with the screen's DPI
(`Xft.dpi`) written into the PNG.

| | on the bar | command |
|---|---|---|
| a region: drag (a click takes the window under the mouse) | 1 | `regionshot` |
| a window: click it, or its thumbnail in the strip above the bar; the one under the mouse is shown whole, also where others cover it | 2 | `regionshot window` |
| one monitor: click it | 3 | `regionshot screen` |
| all monitors, at once | 4 | `regionshot all` |

Esc or right click cancels.

- Editor (`regionshot-edit [file]`): select V, pen P, marker M, line L, arrow A, rectangle R, ellipse E, text T, mosaic B,
  crop C, fill F; what was just drawn can be dragged and resized right away; the select tool drags any item, resizes it by
  its eight handles, Tab goes from one item to the next and the arrow keys move it (Shift: by 10); Shift keeps lines at 45° and boxes square; Ctrl+wheel zooms, Ctrl+0 fits. Ctrl+C copies, Ctrl+S writes
  `<name>-edit.png`; the capture itself is never changed. Past captures are in the strip on the
  right, with their names; a right click on one copies its path; Ctrl+W takes the open one off it (the file stays; opening the file puts it back). Ctrl+Q closes the window.
- Tray icon: click for the menu (the four captures, open the editor, quit), double click opens the editor, middle click captures.
  Closing the editor's window hides it; marks stay until the program quits.
- `regionshot --resident --no-edit` captures without the editor and its tray icon.
- Run time: the capture program needs only libGL, libX11, libXrandr and libXcomposite, the editor GTK 3
  (zlib is linked in). Build: `libx11-dev libxrandr-dev libxcomposite-dev libgl-dev zlib1g-dev libgtk-3-dev`.
- `make install` puts it in `~/.local/bin`; bind a key to `regionshot`, autostart `regionshot --resident`.
- `make test` runs on a private virtual display (Xvfb, xdotool, xrdb, python3 with PIL and python-xlib) and a private D-Bus.
- Why it is fast: see the comment at the top of `regionshot.c`.
