"""Drives the editor with a real mouse and keyboard on a private virtual display at 200 % scaling."""
import os
import shutil
import subprocess
import sys
import tempfile
import time

from PIL import Image, ImageGrab

from common import BIN, PLAIN_GTK, paste, set_dpi, start_xvfb, visible as windows, wait

W, H = 1000, 600
CORNER = (255, 0, 254)
RED, YELLOW = (255, 69, 58), (255, 214, 10)


def near(a, b, tol=6):
    return all(abs(x - y) <= tol for x, y in zip(a[:3], b))


def main():
    keep = sys.argv[1] if len(sys.argv) > 1 else None  # a folder for screenshots of the window
    tmp = tempfile.mkdtemp(prefix="regionshot-edit-test-")
    xvfb, disp = start_xvfb(2800, 1700)
    env = dict(os.environ, DISPLAY=disp, REGIONSHOT_DIR=tmp, GDK_SCALE="2", GDK_DPI_SCALE="0.5",
               XDG_CONFIG_HOME=tmp + "/config", GTK_THEME="Yaru:dark", GTK_USE_PORTAL="0", GIO_USE_VFS="local", **PLAIN_GTK)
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
        set_dpi(192, env)
        procs.append(subprocess.Popen([BIN, "--resident", "--no-edit"], env=env, stderr=subprocess.DEVNULL))
        ed = subprocess.Popen([BIN + "-edit", src], env=env, stderr=subprocess.PIPE)
        procs.append(ed)
        visible = lambda: windows("20260102", env)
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

        def saved(path):  # each save replaces the file: wait for the new one
            old = os.stat(path).st_ino if os.path.exists(path) else None
            key("ctrl+s")
            wait(lambda: os.path.exists(path) and os.stat(path).st_ino != old, "saved")
            return Image.open(path).convert("RGB")

        def result():
            return saved(tmp + "/20260102-030405-edit.png")

        key("r"); drag((50, 50), (250, 150))
        key("e"); drag((300, 50), (500, 150))
        key("l"); drag((50, 200), (250, 210), mods=["shift"])  # Shift: exactly horizontal
        key("a"); drag((300, 200), (500, 200))
        key("p"); drag((50, 300), (150, 340), (250, 300))
        s = screen()  # a line around the image, outside it
        assert all(near(s.getpixel((cx + x, cy + y)), (0x7c, 0x7c, 0x82)) for x, y in ((300, -1), (-1, 300), (300, H), (W, 300))), "the image's edge"
        assert s.getpixel((cx + 300, cy)) == (255, 255, 255) and not near(s.getpixel((cx + 300, cy - 4)), (0x7c, 0x7c, 0x82)), "a thin one, outside"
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
        data = paste(env)
        assert data == open(tmp + "/20260102-030405-edit.png", "rb").read(), "clipboard"
        key("c"); drag((40, 40), (540, 440))
        assert result().size == (500, 400), "crop"
        key("ctrl+z"); assert result().size == (W, H), "undo crop"
        print("copy, crop")

        # keys while the mouse holds something, a text that has lost the keys, and F where nothing can be filled
        key("v")
        for hold in ("r", "t", "Tab", "Delete"):
            run("xdotool", *at(70, 100), "mousedown", "1", *at(75, 105), "key", hold, *at(70, 100), "mouseup", "1"); time.sleep(0.15)
            run("xdotool", *at(70, 100), "mousedown", "1", "key", hold, "mouseup", "1"); time.sleep(0.15)
            assert ed.poll() is None, f"{hold} during a drag"
        assert near(result().getpixel((70, 130)), RED), "still there"
        n = result().tobytes(); click(320, 420, "--repeat", "2", "--delay", "60"); key("ctrl+Tab", "Delete"); key("Escape")
        assert ed.poll() is None and result().tobytes() != n, "delete a text that was being typed"
        key("ctrl+z"); assert result().tobytes() == n
        fill = lambda: "fill=true" in open(tmp + "/config/regionshot/edit.ini").read()
        key("r", "v", "f", "ctrl+q"); assert not fill(), "F with the select tool"
        subprocess.run([BIN + "-edit", src], env=env, check=True, timeout=10); wait(visible, "window"); time.sleep(0.4)
        run("xdotool", "windowfocus", win); time.sleep(0.2)
        print("keys during a drag; a text that lost the keys")

        # a second picture, all white: grab with the tool that drew, fill, and text that stays put
        plain = tmp + "/20260103-000000.png"
        Image.new("RGB", (W, H), "white").save(plain)
        subprocess.run([BIN + "-edit", plain], env=env, check=True, timeout=10); time.sleep(0.6)
        run("xdotool", "windowfocus", win)

        def result2():
            return saved(tmp + "/20260103-000000-edit.png")

        def letter():  # screen box of the leftmost red letter right of x = 550
            time.sleep(0.2)
            red = Image.eval(screen().crop((cx + 550, cy + 5, cx + W, cy + H)).split()[1], lambda g: 255 * (g < 120))
            cols = [x for x in range(red.width) if red.crop((x, 0, x + 1, red.height)).getbbox()]
            end = next((c for c, d in zip(cols, cols[1:]) if d > c + 1), cols[-1])
            box = red.crop((0, 0, end + 1, red.height)).getbbox()
            return box[0], box[1], box[3]

        key("r"); drag((50, 50), (250, 150)); drag((50, 100), (80, 120))  # same tool: the second drag moves
        r = result2()
        assert near(r.getpixel((80, 110)), RED) and near(r.getpixel((50, 60)), (255,) * 3), "move with the drawing tool"
        assert near(r.getpixel((180, 120)), (255,) * 3); key("f")
        assert near(result2().getpixel((180, 120)), RED), "fill the selected rectangle"
        key("e"); drag((100, 80), (260, 160)); assert near(result2().getpixel((180, 82)), RED), "draw over another item"
        key("f"); drag((300, 60), (460, 160)); assert near(result2().getpixel((380, 110)), (255,) * 3), "fill off again"
        key("v"); drag((380, 110), (400, 310)); assert near(result2().getpixel((400, 260)), RED), "the inside of an outline moves it"
        print("grab with any tool, fill")

        key("t"); click(600, 300); run("xdotool", *at(900, 550))
        run("xdotool", "type", "Hi"); first = letter()
        run("xdotool", "type", "--delay", "60", " 한글"); assert letter() == first, "Hangul in the line moves the text"
        key("Escape"); assert letter() == first, "finishing moves the text"
        r = result2(); box = Image.eval(r.crop((550, 0, W, H)).split()[1], lambda g: 255 * (g < 120)).getbbox()
        assert abs(box[0] - first[0]) <= 1, "saved where it was typed"
        key("v"); click(610, 325)
        s = screen().crop((cx + 550, cy + 200, cx + W, cy + H)); blue = [(x, y) for x in range(0, s.width) for y in range(0, s.height) if near(s.getpixel((x, y)), (54, 133, 227), 12)]
        hx, hy = max(x for x, _ in blue) + 550 - 9, max(y for _, y in blue) + 200 - 9  # the round handle at the lower right
        drag((hx, hy), (600 + (hx - 600) * 2, 300 + (hy - 300) * 2))
        big = letter()
        assert big[2] - big[1] > 1.8 * (first[2] - first[1]), ("scaled", first, big)
        assert abs(big[0] - 50 - 2 * (first[0] - 50)) <= 3 and abs(big[1] - 295 - 2 * (first[1] - 295)) <= 3, ("top left kept", first, big)
        drag((620, 340), (600, 240)); assert abs(letter()[1] - (big[1] - 100)) <= 1, "move text"
        print("text stays put while typing, on finishing and when scaled")

        # strokes resize too, sides move alone, Tab goes from item to item, arrow keys nudge, the item under the mouse is outlined
        red = lambda im, x, y: near(im.getpixel((x, y)), RED)
        blue = lambda box: sum(near(p, (54, 133, 227), 12) for p in screen().crop((cx + box[0], cy + box[1], cx + box[2], cy + box[3])).getdata())
        key("p"); drag((100, 470), (300, 470), (300, 580), (100, 580)); r = result2()
        assert red(r, 200, 470) and red(r, 300, 525) and red(r, 200, 580), "pen"
        key("v"); click(200, 470); drag((300, 525), (400, 525)); r = result2()
        assert red(r, 400, 525) and red(r, 250, 470) and not red(r, 300, 525), "a stroke's right side"
        if keep: screen().save(keep + "/handles.png")
        drag((400, 580), (400, 540)); r = result2()
        assert red(r, 200, 540) and red(r, 200, 470) and red(r, 400, 500) and not red(r, 200, 580), "a stroke's corner"
        key("r"); drag((560, 470), (760, 580)); drag((660, 470), (660, 440)); r = result2()  # the rectangle just drawn, by its top
        assert red(r, 600, 440) and red(r, 560, 500) and red(r, 760, 500) and red(r, 600, 580) and not red(r, 700, 470), "a rectangle's top alone"
        key("Escape", "shift+Tab", "shift+Right", "shift+Right", "Down"); r = result2()  # the last one drawn
        assert red(r, 580, 500) and red(r, 780, 500) and not red(r, 560, 500) and red(r, 700, 581 + 2), "Tab and the arrow keys"
        key("shift+Tab", "shift+Up"); assert red(result2(), 200, 460), "the one before it"
        key("ctrl+z", "ctrl+z"); r = result2(); assert red(r, 200, 470) and red(r, 560, 500), "each item's nudges undo at once"
        key("Escape"); assert not blue((80, 440, 430, 560)), "nothing outlined"
        run("xdotool", *at(200, 540)); time.sleep(0.2); assert blue((80, 440, 430, 560)) > 400, "the item under the mouse is outlined"
        if keep: screen().save(keep + "/hover.png")
        run("xdotool", *at(500, 20)); time.sleep(0.2); assert not blue((80, 440, 430, 560)), "and no longer"
        print("resize strokes and single sides, Tab, arrow keys, outline under the mouse")

        # the strip: a right click copies the file's path and opens nothing
        geo = dict(l.split("=") for l in run("xdotool", "getwindowgeometry", "--shell", win).split())
        right, top = int(geo["X"]) + int(geo["WIDTH"]), int(geo["Y"]) + 96
        before, paths = run("xdotool", "getwindowname", win), []
        for y in range(top + 40, int(geo["Y"]) + int(geo["HEIGHT"]) - 10, 70):
            run("xdotool", "mousemove", str(right - 130), str(y), "click", "3"); time.sleep(0.12)
            p = paste(env, "UTF8_STRING").decode()
            if p not in paths: paths.append(p)
            if y == top + 40 and keep: screen().save(keep + "/strip-names.png")
        assert paths == [tmp + "/" + n for n in ("20260103-000000.png", "20260103-000000-edit.png", "20260102-030405.png", "20260102-030405-edit.png", "20260101-000000.png")][:len(paths)] and len(paths) >= 3, paths
        assert run("xdotool", "getwindowname", win) == before, "a right click opens nothing"
        print("a right click in the strip copies the path;", len(paths), "files")

        # the picture in the strip follows the file, also of an edited copy that is opened and saved over
        copy = "20260103-000000-edit.png"
        subprocess.run([BIN + "-edit", tmp + "/" + copy], env=env, check=True, timeout=10); time.sleep(0.6)
        cell = lambda: screen().crop((right - 250, top - 40, right - 10, top + 360))
        old = cell()
        key("r"); drag((5, 5), (990, 590)); key("f"); saved(tmp + "/" + copy)
        wait(lambda: sum(a != b for a, b in zip(cell().getdata(), old.getdata())) > 5000, "a new small picture", 5)
        # looked at again, its marks are part of the picture: a marker saved once more does not get darker
        key("Escape", "m"); drag((100, 300), (900, 300)); yellow = saved(tmp + "/" + copy).getpixel((500, 300))
        for name in (plain, tmp + "/" + copy):
            subprocess.run([BIN + "-edit", name], env=env, check=True, timeout=10); time.sleep(0.4)
        assert saved(tmp + "/" + copy).getpixel((500, 300)) == yellow, "marks are drawn twice"
        key("r", "f", "v"); subprocess.run([BIN + "-edit", plain], env=env, check=True, timeout=10); time.sleep(0.5)
        print("the strip shows what is in the file now")

        # Ctrl+W: off the list, on to the next; the file and the marks stay
        title = lambda: run("xdotool", "getwindowname", win).strip()
        names = lambda: set(open(tmp + "/config/regionshot/hidden").read().split())
        assert title() == "20260103-000000.png", title()
        order = ["20260103-000000.png", "20260103-000000-edit.png", "20260102-030405.png", "20260102-030405-edit.png", "20260101-000000.png"]
        for k, gone in enumerate(order):  # newest first, a capture before its edited copy
            key("ctrl+w")
            assert title() == (order + ["regionshot"])[k + 1], (gone, title())
            assert names() == set(order[:k + 1]), names()
        key("ctrl+s", "ctrl+c", "ctrl+z", "r", "ctrl+w")  # an empty window takes keys and clicks
        drag((100, 100), (200, 200)); assert title() == "regionshot" and ed.poll() is None
        assert len(names()) == 5 and all(os.path.exists(tmp + "/" + n) for n in names()), names()
        subprocess.run([BIN + "-edit", plain], env=env, check=True, timeout=10); time.sleep(0.5)
        assert title() == "20260103-000000.png" and "20260103-000000.png" not in names(), "opening it puts it back"
        key("ctrl+z"); assert ed.poll() is None
        subprocess.run([BIN + "-edit", src], env=env, check=True, timeout=10); time.sleep(0.5)
        print("Ctrl+W takes captures off the list only")

        subprocess.run([BIN + "-edit", tmp + "/20260101-000000.png"], env=env, check=True, timeout=10); time.sleep(0.5)
        assert "20260101" in run("xdotool", "getwindowname", win), "a second start must reuse the window"
        subprocess.run([BIN + "-edit", src], env=env, check=True, timeout=10); time.sleep(0.5)
        assert near(result().getpixel((70, 130)), RED), "marks survive looking at another capture"
        key("ctrl+q")
        assert not visible() and ed.poll() is None, "closing hides the window"
        subprocess.run([BIN + "-edit"], env=env, check=True, timeout=10); wait(visible, "window again"); time.sleep(0.4)
        run("xdotool", "windowfocus", win); time.sleep(0.2)
        assert near(result().getpixel((70, 130)), RED), "marks survive closing the window"
        key("ctrl+c"); time.sleep(0.5)  # takes the clipboard back from the path copied above
        key("ctrl+q")
        data = paste(env)
        assert data[:4] == b"\x89PNG", "the clipboard outlives the window"
        print("one window; marks outlive switching and closing; the clipboard outlives the window")
        procs[0].kill(); procs[0].wait()  # without the capture process the editor holds the clipboard itself
        subprocess.run([BIN + "-edit"], env=env, check=True, timeout=10); wait(visible, "window"); time.sleep(0.4)
        run("xdotool", "windowfocus", win); time.sleep(0.2); key("ctrl+c"); time.sleep(0.3)
        assert paste(env)[:4] == b"\x89PNG", "copy without the capture process"
        print("copy without the capture process")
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
