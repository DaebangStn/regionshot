"""The programs run for weeks: many captures in a row must not leave memory, files or anything on the X server behind."""
import os
import re
import shutil
import subprocess
import tempfile
import time

from common import BIN, PLAIN_GTK, start_xvfb, visible, wait

W, H, WARM_UP, CAPTURES = 2400, 1300, 8, 30
MOST_GROWTH_MB = 25  # one leaked capture or layer is 12 MB, so 30 leaked ones are 360


def memory(pid):
    return int(re.search(r"^Pss:\s+(\d+)", open(f"/proc/{pid}/smaps_rollup").read(), re.M)[1]) / 1024


def main():
    tmp = tempfile.mkdtemp(prefix="regionshot-soak-test-")
    xvfb, disp = start_xvfb(W, H)
    env = dict(os.environ, DISPLAY=disp, REGIONSHOT_DIR=tmp, XDG_CONFIG_HOME=tmp + "/config", **PLAIN_GTK)
    app = None
    try:
        app = subprocess.Popen([BIN, "--resident"], env=env, stderr=subprocess.DEVNULL)
        time.sleep(1.5)
        shots = lambda: {f for f in os.listdir(tmp) if f.endswith(".png")}

        def capture(k):
            old = shots()
            subprocess.run([BIN, "all" if k % 2 else "area"], env=env, check=True)
            if k % 2 == 0:
                wait(lambda: visible("^regionshot$", env), "overlay")
                time.sleep(0.05)
                subprocess.run("xdotool mousemove 10 10 mousedown 1 mousemove 2300 1200 mouseup 1".split(), env=env, check=True)
            name = wait(lambda: shots() - old, "file").pop()
            wait(lambda: visible(f"^{name}$", env), "editor")

        def state():
            time.sleep(1)
            editor = int(subprocess.run(["pgrep", "-P", str(app.pid), "-f", "regionshot-edit"], capture_output=True).stdout)
            pids = {"capture": app.pid, "editor": editor, "X server": xvfb.pid}
            return {k: (memory(p), len(os.listdir(f"/proc/{p}/fd"))) for k, p in pids.items()}

        for k in range(WARM_UP):
            capture(k)
        before = state()
        for k in range(CAPTURES):
            capture(k)
        after = state()
        for name, (mb, files) in after.items():
            print(f"{name:9}: {before[name][0]:4.0f} -> {mb:4.0f} MB, {before[name][1]} -> {files} open files after {CAPTURES} more captures")
        for name, (mb, files) in after.items():
            assert mb - before[name][0] < MOST_GROWTH_MB and files <= before[name][1] + 2, f"{name} grows"
    finally:
        if app and app.poll() is None:
            subprocess.run([BIN, "--quit"], env=env)
            app.wait(5)
        xvfb.terminate()
        xvfb.wait()
        shutil.rmtree(tmp)


if __name__ == "__main__":
    main()
