"""How long the user waits for what: bench.py <folder with regionshot and regionshot-edit> [rounds]

On the real display, from the programs' own trace lines (REGIONSHOT_TRACE). Run it by `make bench`: the build there has
another name, so it runs beside the installed one, and another selection than the clipboard. Mouse events are sent to
its window only; the mouse itself is not touched. The captures go into a temporary folder that is deleted."""
import collections
import glob
import os
import shutil
import signal
import statistics
import subprocess
import sys
import tempfile
import time

from Xlib import X, display
from Xlib.protocol import event

NAME = "regionshot-bench"
WHERE, ROUNDS = sys.argv[1], int(sys.argv[2]) if len(sys.argv) > 2 else 3


def now():
    return time.clock_gettime(time.CLOCK_MONOTONIC) * 1e3


class Bench:
    def __init__(self):
        self.tmp = tempfile.mkdtemp(prefix="regionshot-bench-")
        self.shots = self.tmp + "/shots"
        os.mkdir(self.shots)
        self.env = dict(os.environ, REGIONSHOT_DIR=self.shots, XDG_CONFIG_HOME=self.tmp + "/config", REGIONSHOT_TRACE="1")
        self.log = open(self.tmp + "/log", "w")
        self.d = display.Display()
        self.root = self.d.screen().root
        self.times = collections.defaultdict(list)

    def atom(self, name):
        return self.d.intern_atom(name)

    def traced(self, since):
        lines = (l.rstrip("\n").split(" ", 2) for l in open(self.tmp + "/log") if l.startswith("trace "))
        return [(float(t), what) for _, t, what in lines if float(t) >= since]

    def until(self, found, seconds=4):
        end = time.time() + seconds
        while time.time() < end:
            if result := found():
                return result
            time.sleep(0.004)
        raise SystemExit("timed out; the log:\n" + open(self.tmp + "/log").read()[-2000:])

    def overlay(self):
        for w in reversed(self.root.query_tree().children):
            try:
                if w.get_wm_name() == NAME:
                    return w
            except Exception:  # closed meanwhile
                pass

    def drag(self, points):
        w = self.overlay()

        def send(kind, at, button=0):
            w.send_event(kind(time=X.CurrentTime, root=self.root, window=w, child=X.NONE, root_x=at[0], root_y=at[1],
                              event_x=at[0], event_y=at[1], state=0, detail=button, same_screen=1))
            self.d.sync()
        send(event.ButtonPress, points[0], 1)
        for at in points[1:]:
            send(event.MotionNotify, at)
        send(event.ButtonRelease, points[-1], 1)

    def close_editor(self, title):
        for i in self.root.get_full_property(self.atom("_NET_CLIENT_LIST"), 0).value:
            w = self.d.create_resource_object("window", i)
            try:
                if w.get_wm_name() == title:
                    w.send_event(event.ClientMessage(window=w, client_type=self.atom("WM_PROTOCOLS"),
                                                     data=(32, [self.atom("WM_DELETE_WINDOW"), 0, 0, 0, 0])))
                    self.d.sync()
            except Exception:
                pass

    def capture(self, mode, points, close):
        files = lambda: set(glob.glob(self.shots + "/*.png"))
        before, start = files(), now()
        has = lambda what: next((t for t, w in self.traced(start) if w == what), None)
        subprocess.run([WHERE + "/regionshot", mode], env=self.env, check=True)
        if points:
            self.until(lambda: has("overlay ready"))
            time.sleep(0.12)
            self.drag(points)
        new = self.until(lambda: files() - before).pop()
        self.until(lambda: has("file") and has("drawn " + new))
        begin = has("picked") if points else start
        label = "release" if points else "key"
        if points:
            self.times[mode, "key -> overlay can be used"].append(has("overlay ready") - start)
        self.times[mode, label + " -> clipboard"].append(has("clipboard") - begin)
        self.times[mode, label + " -> picture in the editor" + ("" if close else ", already open")].append(has("drawn " + new) - begin)
        time.sleep(0.2)
        if close:
            self.close_editor(os.path.basename(new))
            time.sleep(0.2)

    def run(self):
        active = self.root.get_full_property(self.atom("_NET_ACTIVE_WINDOW"), 0)
        resident = subprocess.Popen([WHERE + "/regionshot", "--resident"], env=self.env, stderr=self.log, start_new_session=True)
        try:
            time.sleep(1.5)
            x = 0 if self.root.query_pointer().root_x < 3840 else 3840
            for n in range(2 * ROUNDS):
                close = n < ROUNDS
                self.capture("area", [(x + 600, 500), (x + 1100, 800), (x + 1599, 1099)], close)
                self.capture("screen", [(x + 1500, 900)], close)
                self.capture("all", [], close)
        finally:
            subprocess.run([WHERE + "/regionshot", "--quit"], env=self.env)
            time.sleep(0.1)
            try:
                os.killpg(resident.pid, signal.SIGTERM)
            except ProcessLookupError:
                pass
            if active and active.value:
                subprocess.run(["xdotool", "windowactivate", str(active.value[0])])
            if keep := os.environ.get("KEEP_LOG"):
                shutil.copy(self.tmp + "/log", keep)
            shutil.rmtree(self.tmp)
        for (mode, what), t in sorted(self.times.items()):
            print(f"{mode:7} {what:46} median {statistics.median(t):6.1f} ms  ({min(t):.1f} .. {max(t):.1f})")


Bench().run()
