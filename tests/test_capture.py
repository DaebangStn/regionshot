"""Captures on a private virtual display: never touches the real screen, mouse or clipboard.

Arguments go to Xvfb: "-extension GLX" tests reading the screen without GL."""
import glob
import os
import shutil
import subprocess
import sys
import tempfile
import time

from PIL import Image
from Xlib import X, display

from common import BIN, PLAIN_GTK, overlay_shown, paste, set_dpi, start_xvfb, visible, wait


W, H = 2400, 1300


def main():
    tmp = tempfile.mkdtemp(prefix="regionshot-test-")
    xvfb, disp = start_xvfb(W, H, *sys.argv[1:])
    env = dict(os.environ, DISPLAY=disp, REGIONSHOT_DIR=tmp)
    run = lambda *a, **k: subprocess.run(a, env=env, check=True, capture_output=True, **k).stdout
    shots = lambda: set(glob.glob(tmp + "/2*.png"))
    overlay = lambda: overlay_shown(env)
    app = None
    try:
        # Noise: every pixel differs, so a shifted, skewed or recoloured crop cannot pass; it also forces INCR.
        ref = Image.frombytes("RGB", (W, H), os.urandom(W * H * 3))
        ref.save(tmp + "/ref.png", compress_level=1)
        set_dpi(192, env)
        app = subprocess.Popen([BIN, "--resident", "--no-edit"], env=env, stderr=subprocess.PIPE)
        time.sleep(1.5)
        assert app.poll() is None, app.stderr.read().decode()
        run("python3", "-c", PAINT, tmp + "/ref.png")

        def drag(x0, y0, x1, y1, poke=True):
            old = shots()
            if poke:
                run(BIN)
            wait(overlay, "overlay up")
            run("xdotool", "mousemove", str(x0), str(y0), "mousedown", "1", "mousemove", str((x0 + x1) // 2), str(y1),
                "mousemove", str(x1), str(y1), "mouseup", "1")
            path = wait(lambda: shots() - old, "file saved").pop()
            wait(lambda: not overlay(), "overlay gone")
            time.sleep(0.2)
            return path

        def check(path, box, dpi=192):
            img = Image.open(path); img.load()
            assert img.size == (box[2] - box[0], box[3] - box[1]), (img.size, box)
            assert img.convert("RGB").tobytes() == ref.crop(box).tobytes(), f"pixels differ: {box}"
            assert round(img.info["dpi"][0]) == dpi, img.info
            data = paste(env)
            assert data == open(path, "rb").read(), "clipboard differs from the file"
            return len(data)

        print("small, odd width :", check(drag(101, 53, 437, 90), (101, 53, 438, 91)), "bytes")
        print("dragged up-left  :", check(drag(1500, 900, 301, 200), (301, 200, 1501, 901)), "bytes")
        print("whole screen     :", check(drag(0, 0, W - 1, H - 1), (0, 0, W, H)), "bytes (INCR)")

        set_dpi(96, env)
        check(drag(101, 53, 437, 90), (101, 53, 438, 91), dpi=96)
        print("another monitor  : its scale is used at once")

        # another program copies something while the overlay is up, and the capture still ends on the clipboard
        d = display.Display(disp)
        other = d.screen().root.create_window(0, 0, 1, 1, 0, d.screen().root_depth)
        run(BIN); wait(overlay, "overlay up")
        other.set_selection_owner(d.intern_atom("CLIPBOARD"), X.CurrentTime); d.sync()
        check(drag(101, 53, 437, 90, poke=False), (101, 53, 438, 91), dpi=96)
        print("clipboard        : a capture wins it back from another program")

        n = len(shots())
        for cancel in (["key", "Escape"], ["click", "3"]):
            run(BIN); wait(overlay, "overlay up"); time.sleep(0.2)
            run("xdotool", *cancel)
            wait(lambda: not overlay(), f"cancel by {cancel}")
        assert len(shots()) == n
        print("Esc / right click: cancelled, nothing saved")

        run(BIN, "--quit")
        assert app.wait(5) == 0
        said = app.stderr.read().decode()
        assert ("without GL" in said) == ("GLX" in sys.argv) and "X error" not in said, said
        ed_env = dict(env, XDG_CONFIG_HOME=tmp, **PLAIN_GTK)
        subprocess.run([BIN], env=ed_env, check=True, stderr=subprocess.DEVNULL, timeout=5)  # starts its own resident
        wait(overlay, "overlay after a cold start"); time.sleep(0.2)
        name = os.path.basename(drag(200, 200, 900, 700, poke=False))
        wait(lambda: visible(name, env), "editor window")
        run(BIN, "--quit")
        time.sleep(0.3)

        # without REGIONSHOT_DIR: the desktop's folder for pictures, whatever its name is
        home = tmp + "/home"
        os.makedirs(home + "/.config")
        open(home + "/.config/user-dirs.dirs", "w").write('# a comment\nXDG_MUSIC_DIR="$HOME/Music"\nXDG_PICTURES_DIR="$HOME/사진"\n')
        at_home = {k: v for k, v in env.items() if k not in ("REGIONSHOT_DIR", "XDG_CONFIG_HOME")} | {"HOME": home}
        app.stderr.close()
        app = subprocess.Popen([BIN, "--resident", "--no-edit"], env=at_home, stderr=subprocess.PIPE)
        time.sleep(1)
        subprocess.run([BIN, "all"], env=at_home, check=True)
        wait(lambda: glob.glob(home + "/사진/2*.png"), "a file in the folder for pictures")
        print("folder           : the desktop's own")
        assert subprocess.run([BIN, "--version"], capture_output=True, check=True).stdout.startswith(b"regionshot ")
        assert subprocess.run([BIN, "nonsense"], capture_output=True).returncode == 2
        wayland = subprocess.run([BIN], env=dict(env, WAYLAND_DISPLAY="wayland-0"), capture_output=True)
        assert wayland.returncode == 1 and b"Wayland" in wayland.stderr
        print("cold start       : ok, the capture opens in the editor")
    finally:
        if app and app.poll() is None:
            app.kill()
        xvfb.terminate(); xvfb.wait()
        shutil.rmtree(tmp)


PAINT = r"""
import sys
from PIL import Image
from Xlib import display
d = display.Display(); s = d.screen(); im = Image.open(sys.argv[1]).convert("RGB")
p = s.root.create_pixmap(im.width, im.height, s.root_depth)
p.put_pil_image(p.create_gc(), 0, 0, im)
s.root.change_attributes(background_pixmap=p); s.root.clear_area(0, 0, 0, 0); d.sync()
"""

if __name__ == "__main__":
    main()
