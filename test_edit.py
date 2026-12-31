"""Drives the editor with a real mouse and keyboard on a private virtual display at 200 % scaling."""
import os, shutil, subprocess, sys, tempfile, time

from PIL import Image, ImageGrab

from test_regionshot import BIN, PASTE, wait

W, H = 1000, 600
CORNER = (255, 0, 254)
RED, YELLOW = (255, 69, 58), (255, 214, 10)


def near(a, b, tol=6):
    return all(abs(x - y) <= tol for x, y in zip(a[:3], b))


def main():
    keep = sys.argv[1] if len(sys.argv) > 1 else None  # a folder for screenshots of the window
    tmp = tempfile.mkdtemp(prefix="regionshot-edit-test-")
    rd, wr = os.pipe()
    xvfb = subprocess.Popen(["Xvfb", "-displayfd", str(wr), "-screen", "0", "2800x1700x24", "-noreset"], pass_fds=[wr], stderr=subprocess.DEVNULL)
    disp = ":" + os.read(rd, 16).decode().strip()
    env = dict(os.environ, DISPLAY=disp, REGIONSHOT_DIR=tmp, GDK_SCALE="2", GDK_DPI_SCALE="0.5", GTK_IM_MODULE="gtk-im-context-simple",
               XDG_CONFIG_HOME=tmp + "/config", GTK_THEME="Yaru:dark", NO_AT_BRIDGE="1", GTK_USE_PORTAL="0", GIO_USE_VFS="local", GSETTINGS_BACKEND="memory")
    run = lambda *a: subprocess.run(a, env=env, check=True, capture_output=True).stdout.decode()
    key = lambda *k: (run("xdotool", "key", "--delay", "30", *k), time.sleep(0.15))
    screen = lambda: ImageGrab.grab(xdisplay=disp).convert("RGB")
    procs = []
    try:
        src = tmp + "/20260102-030405.png"
        img = Image.new("RGB", (W, H), "white")
        # alternating black and grey columns on the right: something for the mosaic to average
        img.paste(Image.frombytes("L", (300, H), bytes([200, 0] * 150) * H), (700, 0))
        img.putpixel((0, 0), CORNER)
        img.save(src)
        original = open(src, "rb").read()
        img.resize((400, 240)).save(tmp + "/20260101-000000.png")
        img.save(tmp + "/unrelated.png")
        subprocess.run(["xrdb", "-merge"], input=b"Xft.dpi: 192\n", env=env, check=True)
        procs.append(subprocess.Popen([BIN, "--resident", "--no-edit"], env=env, stderr=subprocess.DEVNULL))
        ed = subprocess.Popen([BIN + "-edit", src], env=env, stderr=subprocess.PIPE)
        procs.append(ed)
        visible = lambda: subprocess.run(["xdotool", "search", "--onlyvisible", "--name", "20260102"], env=env, capture_output=True).stdout.split()
        win = wait(visible, "window")[0].decode()
        run("xdotool", "windowfocus", win)
        time.sleep(1)

        def corner():
            s = screen(); k = -1
            while (k := s.tobytes().find(bytes(CORNER), k + 1)) >= 0:
                if k % 3 == 0:
                    return k // 3 % s.width, k // 3 // s.width
            raise AssertionError("the image is not on the screen at 100 %")

        cx, cy = corner()

        def at(x, y):
            return ["mousemove", str(cx + x), str(cy + y)]

        def drag(*pts, mods=()):
            cmd = ["xdotool"] + [w for m in mods for w in ("keydown", m)] + at(*pts[0]) + ["mousedown", "1"]
            for a, b in zip(pts, pts[1:]):
                for k in range(1, 6):
                    cmd += at(round(a[0] + (b[0] - a[0]) * k / 5), round(a[1] + (b[1] - a[1]) * k / 5)) + ["sleep", "0.01"]
            run(*cmd, "mouseup", "1", *[w for m in mods for w in ("keyup", m)]); time.sleep(0.15)

        def click(x, y, *more):
            run("xdotool", *at(x, y), "click", *more, "1"); time.sleep(0.2)

        def result():
            key("ctrl+s")
            return Image.open(tmp + "/20260102-030405-edit.png").convert("RGB")

        key("r"); drag((50, 50), (250, 150))
        key("e"); drag((300, 50), (500, 150))
        key("l"); drag((50, 200), (250, 210), mods=["shift"])  # Shift: exactly horizontal
        key("a"); drag((300, 200), (500, 200))
        key("p"); drag((50, 300), (150, 340), (250, 300))
        key("m"); drag((300, 300), (500, 300))
        key("b"); drag((720, 100), (900, 200))
        key("t"); click(300, 400)
        run("xdotool", "type", "--delay", "40", "Test vr"); time.sleep(0.2)  # tool letters must stay text
        r = result()
        if keep:
            screen().save(keep + "/editor-test.png")
        assert near(r.getpixel((50, 100)), RED) and near(r.getpixel((150, 100)), (255,) * 3), "rectangle outline"
        assert near(r.getpixel((400, 50)), RED) and near(r.getpixel((400, 100)), (255,) * 3), "ellipse outline"
        assert near(r.getpixel((240, 200)), RED), "Shift line is level"
        assert near(r.getpixel((480, 200)), RED) and near(r.getpixel((480, 206)), RED) and not near(r.getpixel((350, 206)), RED), "arrow head"
        assert near(r.getpixel((50, 300)), RED), "pen"
        assert near(r.getpixel((400, 300)), tuple(round(255 * .6 + c * .4) for c in YELLOW)), "marker lets the image through"
        assert near(r.getpixel((800, 150)), (100, 100, 100)) and near(r.getpixel((801, 150)), (100, 100, 100)), "mosaic"
        assert any(near(r.getpixel((x, y)), RED) for x in range(300, 480) for y in range(400, 450)), "text"
        assert r.getpixel((600, 500)) == (255, 255, 255) and r.getpixel((0, 0)) == CORNER, "untouched pixels"
        assert open(src, "rb").read() == original, "the capture itself changed"
        print("every tool draws; the capture itself is untouched")

        key("v"); drag((50, 100), (70, 130))
        r = result()
        assert near(r.getpixel((70, 130)), RED) and near(r.getpixel((50, 100)), (255,) * 3), "move"
        drag((270, 180), (290, 195))
        assert near(result().getpixel((290, 150)), RED), "resize by a corner"
        key("Delete"); assert near(result().getpixel((290, 150)), (255,) * 3), "delete"
        key("ctrl+z", "ctrl+z", "ctrl+z"); assert near(result().getpixel((50, 100)), RED), "undo x3"
        key("ctrl+shift+z"); assert near(result().getpixel((70, 130)), RED), "redo"
        print("move, resize, delete, undo, redo")

        key("ctrl+c")
        data = subprocess.run(["python3", "-c", PASTE], env=env, check=True, capture_output=True, timeout=10).stdout
        assert data == open(tmp + "/20260102-030405-edit.png", "rb").read(), "clipboard"
        key("c"); drag((40, 40), (540, 440))
        assert result().size == (500, 400), "crop"
        key("ctrl+z"); assert result().size == (W, H), "undo crop"
        print("copy, crop")

        subprocess.run([BIN + "-edit", tmp + "/20260101-000000.png"], env=env, check=True, timeout=10); time.sleep(0.5)
        assert "20260101" in run("xdotool", "getwindowname", win), "a second start must reuse the window"
        subprocess.run([BIN + "-edit", src], env=env, check=True, timeout=10); time.sleep(0.5)
        assert near(result().getpixel((70, 130)), RED), "marks survive looking at another capture"
        key("ctrl+w")
        assert not visible() and ed.poll() is None, "closing hides the window"
        subprocess.run([BIN + "-edit"], env=env, check=True, timeout=10); wait(visible, "window again"); time.sleep(0.4)
        run("xdotool", "windowfocus", win); time.sleep(0.2)
        assert near(result().getpixel((70, 130)), RED), "marks survive closing the window"
        key("ctrl+w")
        data = subprocess.run(["python3", "-c", PASTE], env=env, check=True, capture_output=True, timeout=10).stdout
        assert data[:4] == b"\x89PNG", "the clipboard outlives the window"
        print("one window; marks outlive switching and closing; the clipboard outlives the window")
        ed.terminate(); ed.wait(5)
        err = ed.stderr.read().decode()
        assert "CRITICAL" not in err and "WARNING" not in err, err
    except BaseException:
        if keep:
            screen().save(keep + "/editor-failed.png")
        raise
    finally:
        for p in procs:
            if p.poll() is None:
                p.kill()
        xvfb.terminate(); xvfb.wait()
        shutil.rmtree(tmp)


if __name__ == "__main__":
    main()
