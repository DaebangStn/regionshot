# regionshot

Fast screen capture for X11, with a small editor.

Press a key, the screen freezes, pick what to capture. The picture is on the clipboard, in your pictures folder and open
in the editor, normally in under 100 ms.

![The editor: a capture with a rectangle, an arrow and a text drawn on it; earlier captures on the right](docs/editor.png)

- Captures a region, a window (even one behind others), one monitor, or all of them
- Original pixels, with the screen's DPI written into the PNG
- Draw, write, pixelate, crop; everything drawn can be moved, resized and undone
- Few dependencies: the X libraries and libGL to capture, GTK 3 for the editor

It needs an X11 session (not Wayland), and its interface is in Korean.

## Install

On Ubuntu 24.04, get the `.deb` from the [latest release](https://github.com/DaebangStn/regionshot/releases/latest), then:

```sh
sudo apt install ./regionshot_1.0.0_amd64.deb
```

Or build it, which installs into `~/.local`:

```sh
sudo apt install make gcc pkg-config libx11-dev libxrender-dev libxrandr-dev \
  libxcomposite-dev libgl-dev zlib1g-dev libgtk-3-dev librsvg2-common
make install
```

Then, in your desktop's settings:

1. Bind a key, such as Print, to `regionshot`.
2. Add `regionshot --resident` to the programs started at login.

Without the second step, the first capture starts it.

## Capture

| Command | On the bar | Captures |
|---|:---:|---|
| `regionshot` | 1 | the region you drag, or the window you click |
| `regionshot window` | 2 | the window you click, or pick from the thumbnails |
| `regionshot screen` | 3 | the monitor you click |
| `regionshot all` | 4 | every monitor, at once |

Esc or a right click cancels.

## Edit

The editor opens after each capture, from the tray icon, or with `regionshot-edit [file]`.

| Key | Tool | Key | Tool |
|:---:|---|:---:|---|
| V | select | R | rectangle |
| P | pen | E | ellipse |
| M | marker | T | text |
| L | line | B | mosaic |
| A | arrow | C | crop |

| Key | Does |
|---|---|
| F | fill rectangles and ellipses |
| Shift while drawing | lines at 45°, square boxes |
| Tab, arrow keys | next item, move it (with Shift, by 10) |
| Ctrl+Z, Ctrl+Shift+Z | undo, redo |
| Ctrl+C, Ctrl+S | copy, save as `<name>-edit.png` |
| Ctrl+wheel, Ctrl+0, Ctrl+1 | zoom, fit, real size |
| Ctrl+W | take the capture off the list; its file stays |
| Ctrl+Q | hide the window; marks stay until the program quits |

Earlier captures are on the right. Right-click one to copy its path.

## Settings

- Captures go to your pictures folder; set `REGIONSHOT_DIR` for another.
- `regionshot --resident --no-edit` runs without the editor and the tray icon.
- Tool colours and sizes are remembered in `~/.config/regionshot/`.

## More

[How it works, tests and releases](docs/development.md) · [Changes](CHANGELOG.md) · [MIT license](LICENSE)
