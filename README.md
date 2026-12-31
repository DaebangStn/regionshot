# regionshot

Press the key, the screen freezes, pick what to capture: it is on the clipboard and in the folder for pictures as
`YYYYMMDD-HHMMSS.png`, and opens in the editor. Original pixels, with the screen's DPI (`Xft.dpi`) written into the PNG.

X11 only: a Wayland session does not let a program see the screen this way. The interface is in Korean.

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

## Install

    sudo apt install make gcc pkg-config libx11-dev libxrender-dev libxrandr-dev libxcomposite-dev libgl-dev zlib1g-dev libgtk-3-dev librsvg2-common
    make install

puts both programs in `~/.local/bin`; `make install PREFIX=/usr/local` elsewhere, `make uninstall` takes them away, `make deb`
makes a package in `build/`. Then, in the desktop's settings, bind a key to `regionshot` and add
`regionshot --resident` to the programs started at login. Without the latter the first capture starts it, 0.3 s later.

| where | what |
|---|---|
| `$REGIONSHOT_DIR` | the folder for captures, instead of the desktop's folder for pictures |
| `~/.config/regionshot/` | what each tool draws with, and which captures were taken off the strip |

At run time the capture program needs only libGL and the X libraries, the editor GTK 3 with its SVG
icons (`librsvg2-common`, `adwaita-icon-theme`); zlib is linked in.

## Work on it

- `make test` runs every test on private virtual displays and a private D-Bus: `xvfb xdotool x11-xserver-utils dbus procps
  python3-pil python3-xlib python3-gi yaru-theme-gtk fonts-noto-cjk`. `make test SAN=1 O=build/san` does so with the
  address and undefined behaviour sanitizers.
- `make bench` measures on the real screen how long the user waits for what, with a build of another name that leaves the
  installed one and the clipboard alone.
- A release: `VERSION` in the `Makefile`, `CHANGELOG.md`, `make test`, a tag `v<version>`, and `make deb dist` for its files.

## How it works

Two programs that talk over local sockets and shared memory (`src/ipc.h`):

- `regionshot`: the command, and the resident process it pokes, which keeps the GL context and the clipboard
  (`src/regionshot.c`). `pick` is the overlay, `bar` the bars on it, `target` the windows and monitors, `screen` freezes
  the screen and reads pixels back, `x11` draws inside the X server, `clipboard` and `file` are where a capture goes.
- `regionshot-edit`: the editor and the tray icon (`src/edit.c`). `window` puts it together: `actions` is what buttons and
  keys do, `options` the pill with colour and size, `list` the strip, `canvas` the image, on which `mouse`, `handles` and
  `typing` work. `doc` is an open capture with its undo, `item` one mark, `style` what each tool draws with, `shrink`
  makes images smaller, `tray` is the icon.

Between captures no image is kept in memory, neither by the resident process nor on the graphics card; while the editor's
window is open it holds the one capture it shows. The target is under 100 ms for everything the user waits for; it is not
worth memory or load to go further.

## License

MIT, see `LICENSE`.
