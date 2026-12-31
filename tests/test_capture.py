"""End-to-end test on a private virtual display: never touches the real screen, mouse or clipboard."""
import glob, io, os, subprocess, tempfile, time

from PIL import Image


BIN = os.environ.get("REGIONSHOT_BIN") or os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "build", "regionshot")
W, H = 2400, 1300


def wait(cond, what, seconds=15):
    end = time.time() + seconds
    while time.time() < end:
        r = cond()
        if r:
            return r
        time.sleep(0.02)
    raise AssertionError(f"timed out: {what}")


def overlay_shown(env):
    return subprocess.run(["xdotool", "search", "--name", "^regionshot$"], env=env, capture_output=True).stdout


def main():
    tmp = tempfile.mkdtemp(prefix="regionshot-test-")
    rd, wr = os.pipe()
    xvfb = subprocess.Popen(["Xvfb", "-displayfd", str(wr), "-screen", "0", f"{W}x{H}x24", "-noreset"],
                            pass_fds=[wr], stderr=subprocess.DEVNULL)
    env = dict(os.environ, DISPLAY=":" + os.read(rd, 16).decode().strip(), REGIONSHOT_DIR=tmp)
    run = lambda *a, **k: subprocess.run(a, env=env, check=True, capture_output=True, **k).stdout
    shots = lambda: set(glob.glob(tmp + "/2*.png"))
    overlay = lambda: overlay_shown(env)
    app = None
    try:
        # Noise: every pixel differs, so a shifted, skewed or recoloured crop cannot pass; it also forces INCR.
        ref = Image.frombytes("RGB", (W, H), os.urandom(W * H * 3))
        ref.save(tmp + "/ref.png", compress_level=1)
        subprocess.run(["xrdb", "-merge"], input=b"Xft.dpi: 192\n", env=env, check=True)
        app = subprocess.Popen([BIN, "--resident", "--no-edit"], env=env, stderr=subprocess.PIPE)
        time.sleep(1.5)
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
            data = run("python3", "-c", PASTE)
            assert data == open(path, "rb").read(), "clipboard differs from the file"
            return len(data)

        print("small, odd width :", check(drag(101, 53, 437, 90), (101, 53, 438, 91)), "bytes")
        print("dragged up-left  :", check(drag(1500, 900, 301, 200), (301, 200, 1501, 901)), "bytes")
        print("whole screen     :", check(drag(0, 0, W - 1, H - 1), (0, 0, W, H)), "bytes (INCR)")

        subprocess.run(["xrdb", "-merge"], input=b"Xft.dpi: 96\n", env=env, check=True)
        check(drag(101, 53, 437, 90), (101, 53, 438, 91), dpi=96)
        print("another monitor  : its scale is used at once")

        n = len(shots())
        for cancel in (["key", "Escape"], ["click", "3"]):
            run(BIN); wait(overlay, "overlay up"); time.sleep(0.2)
            run("xdotool", *cancel)
            wait(lambda: not overlay(), f"cancel by {cancel}")
        assert len(shots()) == n
        print("Esc / right click: cancelled, nothing saved")

        run(BIN, "--quit")
        assert app.wait(5) == 0
        ed_env = dict(env, GTK_IM_MODULE="gtk-im-context-simple", XDG_CONFIG_HOME=tmp, GSETTINGS_BACKEND="memory", NO_AT_BRIDGE="1")
        subprocess.run([BIN], env=ed_env, check=True, stderr=subprocess.DEVNULL, timeout=5)  # starts its own resident
        wait(overlay, "overlay after a cold start"); time.sleep(0.2)
        name = os.path.basename(drag(200, 200, 900, 700, poke=False))
        wait(lambda: subprocess.run(["xdotool", "search", "--onlyvisible", "--name", name], env=env, capture_output=True).stdout, "editor window")
        run(BIN, "--quit")
        print("cold start       : ok, the capture opens in the editor")
    finally:
        if app and app.poll() is None:
            app.kill()
        if app:
            print(app.stderr.read().decode(), end="")
        xvfb.terminate(); xvfb.wait()
        subprocess.run(["rm", "-r", tmp])


PAINT = r"""
import sys
from PIL import Image
from Xlib import display
d = display.Display(); s = d.screen(); im = Image.open(sys.argv[1]).convert("RGB")
p = s.root.create_pixmap(im.width, im.height, s.root_depth)
p.put_pil_image(p.create_gc(), 0, 0, im)
s.root.change_attributes(background_pixmap=p); s.root.clear_area(0, 0, 0, 0); d.sync()
"""

# A plain ICCCM reader (python-xlib), so the INCR path is exercised without a clipboard tool.
PASTE = r"""
import sys
from Xlib import X, display, Xatom
d = display.Display(); s = d.screen(); w = s.root.create_window(0, 0, 1, 1, 0, s.root_depth, event_mask=X.PropertyChangeMask)
A = d.intern_atom; P = A('PASTE')
w.convert_selection(A('CLIPBOARD'), A('image/png'), P, X.CurrentTime); d.flush()
while True:
    e = d.next_event()
    if e.type == X.SelectionNotify: break
assert e.property == P, 'refused'
p = w.get_full_property(P, X.AnyPropertyType); out = b''
if p.property_type == A('INCR'):
    w.delete_property(P); d.flush()
    while True:
        e = d.next_event()
        if e.type == X.PropertyNotify and e.state == X.PropertyNewValue and e.atom == P:
            c = w.get_full_property(P, X.AnyPropertyType); w.delete_property(P); d.flush()
            if not c or not len(c.value): break
            out += bytes(c.value)
else: out = bytes(p.value)
sys.stdout.buffer.write(out)
"""

if __name__ == "__main__":
    main()
