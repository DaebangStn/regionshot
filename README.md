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

## The editor

`regionshot-edit [file]`, or simply after each capture.

- Tools: select V, pen P, marker M, line L, arrow A, rectangle R, ellipse E, text T, mosaic B, crop C; fill F.
  Shift keeps lines at 45° and boxes square.
- What was just drawn can be dragged and resized right away. The select tool drags any item and resizes it by its eight
  handles; Tab goes from one item to the next; the arrow keys move it (Shift: by 10).
- Ctrl+wheel zooms, Ctrl+0 fits, Ctrl+1 is the real size.
- Ctrl+C copies, Ctrl+S writes `<name>-edit.png`; the capture itself is never changed.
- Past captures are in the strip on the right, with their names. A right click on one copies its path. Ctrl+W takes the
  open one off the strip: the file stays, and opening it puts it back.
- Ctrl+Q or the close button hides the window; marks stay until the program quits.
- Tray icon: click for the menu (the four captures, open the editor, quit), double click opens the editor, middle click
  captures. `regionshot --resident --no-edit` does without the editor and its icon.

## Build

`make install` puts both programs in `~/.local/bin`. Bind a key to `regionshot`, autostart `regionshot --resident`.

- Needs `libx11-dev libxrender-dev libxrandr-dev libxcomposite-dev libgl-dev zlib1g-dev libgtk-3-dev`. At run time the
  capture program needs only libGL and those X libraries, the editor GTK 3; zlib is linked in.
- `make test` runs every test on private virtual displays (Xvfb, xdotool, xrdb, python3 with PIL and python-xlib) and a
  private D-Bus. `make test SAN=1 O=build/san` does so with the address and undefined behaviour sanitizers.
- `make bench` measures on the real screen how long the user waits for what, with a build of another name that leaves the
  installed one and the clipboard alone.

## How it works

Two programs that talk over local sockets and shared memory (`src/ipc.h`):

- `regionshot`: the command, and the resident process it pokes, which keeps the GL context and the clipboard
  (`src/regionshot.c`). `pick` is the overlay, `bar` the bars on it, `target` the windows and monitors, `screen` freezes
  the screen and reads pixels back, `x11` draws inside the X server, `clipboard` and `file` are where a capture goes.
- `regionshot-edit`: the editor and the tray icon (`src/edit.c`). `window` with `icons` and `style`, `canvas` with
  `typing`, `list` is the strip, `doc` an open capture with its undo, `item` one mark, `shrink` makes images smaller,
  `tray` the icon.

Between captures no image is kept in memory, neither by the resident process nor on the graphics card; while the editor's
window is open it holds the one capture it shows. The target is under 100 ms for everything the user waits for; it is not
worth memory or load to go further.
