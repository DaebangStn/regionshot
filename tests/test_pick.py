"""Picking windows and monitors, on a private virtual display that keeps window contents as a compositor does."""
import glob
import os
import shutil
import subprocess
import sys
import tempfile
import time

from PIL import Image, ImageGrab
from Xlib import X, Xatom, display
from Xlib.ext import composite

from common import BIN, overlay_shown, start_xvfb, wait

W, H = 1600, 900


def main():
    keep = sys.argv[1] if len(sys.argv) > 1 else None
    tmp = tempfile.mkdtemp(prefix="regionshot-pick-test-")
    xvfb, disp = start_xvfb(W, H)
    env = dict(os.environ, DISPLAY=disp, REGIONSHOT_DIR=tmp)
    app = None
    try:
        d = display.Display(disp); s = d.screen(); root = s.root; A = d.intern_atom
        root.change_attributes(background_pixel=0x202020); root.clear_area(0, 0, 0, 0)
        root.composite_redirect_subwindows(composite.RedirectAutomatic)
        me = root.create_window(0, 0, 1, 1, 0, s.root_depth); me.set_selection_owner(A("_NET_WM_CM_S0"), X.CurrentTime)

        def window(x, y, w, h, color, **props):
            v = root.create_window(x, y, w, h, 0, s.root_depth, background_pixel=color, event_mask=X.ExposureMask)
            for k, val in props.items():
                v.change_property(A(k), Xatom.CARDINAL if "EXTENTS" in k or "DESKTOP" in k else Xatom.ATOM, 32, val)
            v.map(); return v

        # stacked bottom to top; "shadow" keeps 20 px of its own around itself; "gone" is on another workspace
        argb = next(v for dep in s.allowed_depths if dep.depth == 32 for v in dep.visuals if v.visual_class == X.TrueColor).visual_id
        under = root.create_window(150, 150, 250, 150, 0, 32, visual=argb, colormap=root.create_colormap(argb, X.AllocNone),
                                   background_pixel=0x80400040, border_pixel=0)  # half see-through, wholly behind the next
        under.map()
        low = window(100, 100, 500, 400, 0x00AA00)
        high = window(400, 300, 500, 400, 0x0000CC)
        shadow = window(1000, 100, 440, 340, 0xCC0000, _GTK_FRAME_EXTENTS=[20, 20, 20, 20])
        gone = window(1000, 500, 300, 200, 0xFFFFFF, _NET_WM_DESKTOP=[1])
        root.change_property(A("_NET_CURRENT_DESKTOP"), Xatom.CARDINAL, 32, [0])
        root.change_property(A("_NET_CLIENT_LIST_STACKING"), Xatom.WINDOW, 32, [w.id for w in (under, low, high, shadow, gone)])
        # two monitors side by side
        subprocess.run(["xrandr", "--setmonitor", "L", "1000/250x900/225+0+0", "screen"], env=env, check=True)
        subprocess.run(["xrandr", "--setmonitor", "R", "600/150x900/225+1000+0", "none"], env=env, check=True)
        d.sync()
        app = subprocess.Popen([BIN, "--resident", "--no-edit"], env=env, stderr=subprocess.PIPE); time.sleep(1)
        x = lambda *a: subprocess.run(["xdotool", *map(str, a)], env=env, check=True)
        overlay = lambda: overlay_shown(env)
        shots = lambda: set(glob.glob(tmp + "/*.png"))

        def shoot(mode, *actions):
            old = shots()
            x("mousemove", 1500, 850)
            subprocess.run([BIN] + ([mode] if mode else []), env=env, check=True)
            if actions:
                wait(overlay, "overlay"); time.sleep(0.25)
                for a in actions:
                    x(*a); time.sleep(0.12)
            path = wait(lambda: shots() - old, f"file of {mode} {actions}").pop()
            wait(lambda: not overlay(), "overlay gone"); time.sleep(0.1)
            return Image.open(path).convert("RGB")

        one = lambda im, size, color: im.size == size and im.getcolors() == [(size[0] * size[1], color)]
        assert one(shoot("window", ("mousemove", 700, 600), ("click", 1)), (500, 400), (0, 0, 0xCC)), "top window"
        assert one(shoot("window", ("mousemove", 150, 150), ("click", 1)), (500, 400), (0, 0xAA, 0)), "covered window, whole"
        assert one(shoot("window", ("mousemove", 1200, 300), ("click", 1)), (400, 300), (0xCC, 0, 0)), "without its shadow"
        print("windows: on top, covered by another, with a shadow of its own")
        ref = ImageGrab.grab(xdisplay=disp).convert("RGB")
        assert shoot("screen", ("mousemove", 1100, 700), ("click", 1)).tobytes() == ref.crop((1000, 0, W, H)).tobytes(), "right monitor"
        assert shoot("screen", ("mousemove", 50, 700), ("click", 1)).tobytes() == ref.crop((0, 0, 1000, H)).tobytes(), "left monitor"
        assert shoot("all").tobytes() == ref.tobytes(), "all monitors"
        print("monitors: each, and all at once")

        # area mode: a click takes the window under the mouse, a drag what is on the screen
        assert one(shoot(None, ("mousemove", 150, 150), ("click", 1)), (500, 400), (0, 0xAA, 0)), "a click takes the covered window whole"
        r = shoot(None, ("mousemove", 390, 290), ("mousedown", 1), ("mousemove", 409, 309), ("mouseup", 1))
        assert r.size == (20, 20) and r.getpixel((0, 0)) == (0, 0xAA, 0) and r.getpixel((19, 19)) == (0, 0, 0xCC), "a drag takes the screen"

        # the strip: four windows, topmost first, on the right monitor above the bar
        cw = (600 - 48 - 24 + 10) // 4 - 10; left = 1000 + (600 - (4 * (cw + 10) - 10 + 24)) // 2 + 12
        cell = lambda i: (left + i * (cw + 10) + cw // 2, H - 48 - 56 - 12 - 129 // 2)
        assert one(shoot("window", ("mousemove", *cell(3)), ("click", 1)), (250, 150), (0x40, 85, 0x40)), "a window nothing is seen of, blended with the screen"
        assert one(shoot("window", ("mousemove", *cell(2)), ("click", 1)), (500, 400), (0, 0xAA, 0)), "the third"
        subprocess.run([BIN, "window"], env=env, check=True); wait(overlay, "overlay"); x("mousemove", *cell(3)); time.sleep(0.4)
        see = ImageGrab.grab(xdisplay=disp).convert("RGB")
        assert see.getpixel((300, 250)) == (0x40, 85, 0x40), ("preview over the windows that cover it", see.getpixel((300, 250)))
        assert see.getpixel((151, 151)) == (0x0a, 0x84, 0xff) and see.getpixel(cell(2)) == (0, 0xAA, 0), "its edge, and a thumbnail"
        if keep: see.save(keep + "/strip.png")
        x("key", "Escape"); wait(lambda: not overlay(), "overlay gone")

        # a window that closes meanwhile
        for mode in ("window", None):
            brief = window(120, 420, 100, 60, 0xFFFFFF); root.change_property(A("_NET_CLIENT_LIST_STACKING"), Xatom.WINDOW, 32, [w.id for w in (brief, low, high)]); d.sync()
            old = shots(); subprocess.run([BIN] + ([mode] if mode else []), env=env, check=True); wait(overlay, "overlay"); time.sleep(0.3)
            brief.destroy(); d.sync(); low.unmap(); d.sync(); x("mousemove", 150, 150, "click", 1)
            wait(lambda: shots() - old, "a window closed meanwhile"); assert app.poll() is None
            low.map(); low.configure(sibling=high, stack_mode=X.Below); d.sync()
        root.change_property(A("_NET_CLIENT_LIST_STACKING"), Xatom.WINDOW, 32, [w.id for w in (under, low, high, shadow, gone)]); d.sync()
        print("a click in area mode; the strip and the preview; a window that closes meanwhile")

        # wholly off the screen: from the strip it is had whole where a compositor has it, and else a click does nothing
        far = window(5000, 100, 300, 200, 0x123456); d.sync()
        root.change_property(A("_NET_CLIENT_LIST_STACKING"), Xatom.WINDOW, 32, [low.id, far.id]); d.sync()
        two = (600 - 48 - 24 + 10) // 2 - 10; two = min(two, 168)
        first = 1000 + (600 - (2 * (two + 10) - 10 + 24)) // 2 + 12 + two // 2
        assert one(shoot("window", ("mousemove", first, cell(0)[1]), ("click", 1)), (300, 200), (0x12, 0x34, 0x56)), "off the screen"
        me.destroy(); d.sync()  # no compositor any more
        old = shots(); subprocess.run([BIN, "window"], env=env, check=True); wait(overlay, "overlay"); time.sleep(0.2)
        x("mousemove", first, cell(0)[1], "click", 1); time.sleep(0.3)
        assert app.poll() is None and overlay() and shots() == old, "nothing to be had: keep waiting"
        x("key", "Escape"); wait(lambda: not overlay(), "overlay gone")
        me = root.create_window(0, 0, 1, 1, 0, s.root_depth); me.set_selection_owner(A("_NET_WM_CM_S0"), X.CurrentTime)
        root.change_property(A("_NET_CLIENT_LIST_STACKING"), Xatom.WINDOW, 32, [w.id for w in (under, low, high, shadow, gone)]); d.sync()
        print("a window wholly off the screen")

        # the bar: the mouse is on the right monitor, so it is at that one's foot (at 96 dpi)
        bx = lambda i: 1000 + (600 - 188) // 2 + 6 + 44 * i + 22
        by = H - 48 - 28
        assert one(shoot(None, ("mousemove", bx(1), by), ("click", 1), ("mousemove", 700, 600), ("click", 1)), (500, 400), (0, 0, 0xCC)), "window by the bar"
        assert shoot(None, ("mousemove", bx(3), by), ("click", 1)).size == (W, H), "all by the bar"
        assert one(shoot("screen", ("key", 2), ("mousemove", 700, 600), ("click", 1)), (500, 400), (0, 0, 0xCC)), "window by the key 2"
        r = shoot("window", ("key", 1), ("mousemove", 20, 20), ("mousedown", 1), ("mousemove", 60, 50), ("mouseup", 1))
        assert r.size == (41, 31), "back to an area by the key 1"
        n = len(shots())
        subprocess.run([BIN, "window"], env=env, check=True); wait(overlay, "overlay"); time.sleep(0.2)
        x("mousemove", 1150, 600, "click", 1); time.sleep(0.2)  # the window of the other workspace is not there
        assert len(shots()) == n and overlay(), "nothing under the mouse: keep waiting"
        x("mousemove", 150, 150); time.sleep(0.2)
        if keep:
            ImageGrab.grab(xdisplay=disp).save(keep + "/pick.png")
        x("key", "Escape"); wait(lambda: not overlay(), "overlay gone")
        print("the bar and the keys 1-4")
    finally:
        if app:
            app.kill(); err = app.stderr.read().decode()
            print("\n".join(l for l in err.splitlines() if "X error" in l))
        xvfb.terminate(); xvfb.wait()
        shutil.rmtree(tmp)


if __name__ == "__main__":
    main()
