"""A capture whose file cannot be written stays in the editor, with its marks, until it is saved somewhere."""
import os
import shutil
import signal
import subprocess
import tempfile
import time

from PIL import Image

from common import BIN, PLAIN_GTK, paste, start_xvfb, visible, wait


def main():
    tmp = tempfile.mkdtemp(prefix="regionshot-unsaved-test-")
    folder = tmp + "/shots"
    os.mkdir(folder)
    xvfb, disp = start_xvfb(1600, 1000)
    env = dict(os.environ, DISPLAY=disp, REGIONSHOT_DIR=folder, XDG_CONFIG_HOME=tmp + "/config", **PLAIN_GTK)
    x = lambda *a: subprocess.run(["xdotool", *map(str, a)], env=env, check=True)
    editor = lambda: [int(p) for p in subprocess.run(["pgrep", "-P", str(app.pid), "-f", "regionshot-edit"], capture_output=True).stdout.split()]
    app = subprocess.Popen([BIN, "--resident"], env=env, stderr=subprocess.DEVNULL)

    def title():
        found = visible("png$", env)
        return found and subprocess.run(["xdotool", "getwindowname", found[0]], env=env, capture_output=True, text=True).stdout.strip()

    def capture():
        old = title()
        time.sleep(1.1)  # the names tell seconds
        subprocess.run([BIN, "all"], env=env, check=True)
        name = wait(lambda: title() != old and title(), "the capture in the editor")
        time.sleep(0.6)
        x("windowfocus", visible("png$", env)[0].decode())
        time.sleep(0.2)
        return name

    def key(*keys):
        x("key", "--delay", 30, *keys)
        time.sleep(0.3)

    try:
        time.sleep(1.5)
        os.chmod(folder, 0o555)
        if os.access(folder, os.W_OK):
            print("unsaved: skipped, this user can write anywhere")
            return
        first = capture()
        assert not os.listdir(folder) and paste(env)[:4] == b"\x89PNG", "the clipboard has it all the same"
        key("r")
        x("mousemove", 300, 300, "mousedown", 1, "mousemove", 400, 400, "mousemove", 500, 420, "mouseup", 1)
        second = capture()
        assert first != second
        key("ctrl+w")
        assert title() == second, "it must not be thrown away"
        key("ctrl+q")
        assert not title()
        subprocess.run([BIN + "-edit"], env=env, check=True, timeout=10)
        wait(lambda: title() == second, "it is there again with the window")

        geometry = subprocess.run(["xdotool", "getwindowgeometry", "--shell", visible("png$", env)[0]], env=env, capture_output=True, text=True)
        g = {k: int(v) for k, v in (line.split("=") for line in geometry.stdout.split())}
        time.sleep(0.4)
        for y in range(g["Y"] + 80, g["Y"] + g["HEIGHT"] - 20, 40):  # the first one is in the strip, under the second
            x("mousemove", g["X"] + g["WIDTH"] - 90, y, "click", 1)
            time.sleep(0.15)
            if title() == first:
                break
        assert title() == first, "a capture without a file is in the strip"
        os.chmod(folder, 0o755)
        x("windowfocus", visible("png$", env)[0].decode())
        key("ctrl+s")
        path = wait(lambda: [f for f in os.listdir(folder) if f == first.replace(".png", "-edit.png")], "saved")[0]
        colours = {c for _, c in Image.open(f"{folder}/{path}").convert("RGB").getcolors(1 << 24)}
        assert (255, 69, 58) in colours, "with its marks"
        print("unsaved captures stay, with their marks, until they are saved")

        os.chmod(folder, 0o555)
        for pid in editor():
            os.kill(pid, signal.SIGKILL)
        wait(lambda: not visible("png$", env), "no editor")
        assert capture() not in (first, second)
        print("and are shown even if the editor was not running")
    finally:
        os.chmod(folder, 0o755)
        subprocess.run([BIN, "--quit"], env=env)
        for pid in editor():
            os.kill(pid, signal.SIGKILL)
        app.wait(5)
        xvfb.terminate()
        xvfb.wait()
        shutil.rmtree(tmp)


if __name__ == "__main__":
    main()
