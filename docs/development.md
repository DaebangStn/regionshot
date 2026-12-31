# Development

## How it works

Two programs that talk over local sockets and shared memory (`src/ipc.h`).

`regionshot` is the command, and the resident process it pokes, which keeps the GL context and the clipboard:

| File | Job |
|---|---|
| `regionshot` | the command and the resident process |
| `pick`, `bar`, `target` | the overlay, the bars on it, the windows and monitors to pick |
| `screen`, `x11` | freezes the screen and reads pixels back; draws inside the X server |
| `clipboard`, `file` | where a capture goes |

`regionshot-edit` is the editor and the tray icon:

| File | Job |
|---|---|
| `edit`, `tray` | the program, its icon |
| `window`, `theme` | puts the window together, how it looks |
| `actions`, `options`, `list` | what buttons and keys do, colour and size, the earlier captures |
| `canvas`, `mouse`, `handles`, `typing` | the image and what is done on it |
| `doc`, `item`, `style` | an open capture with its undo, one mark, what each tool draws with |
| `shrink` | makes images smaller |

Between captures no image is kept in memory, neither by the resident process nor on the graphics card. While the editor's
window is open it holds the one capture it shows. The target is under 100 ms for everything the user waits for; it is not
worth memory or load to go further.

## Tests

```sh
sudo apt install xvfb xdotool x11-xserver-utils dbus procps python3-pil python3-xlib python3-gi yaru-theme-gtk fonts-noto-cjk
make test                       # on private virtual displays and a private D-Bus
make test SAN=1 O=build/san     # with the address and undefined behaviour sanitizers
make bench                      # how long the user waits for what, on the real screen
```

`make bench` uses a build of another name, which leaves the installed one and the clipboard alone.

## Releases

1. Set `VERSION` in the `Makefile`, describe it in `CHANGELOG.md`, and run `make test`.
2. Tag it `v<version>`.
3. `make deb dist` makes its files in `build/`.
