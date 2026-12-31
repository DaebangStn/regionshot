"""What the tests share: a private display, waiting, and reading the clipboard as another program would."""
import os
import subprocess
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BIN = os.environ.get("REGIONSHOT_BIN") or os.path.join(ROOT, "build", "regionshot")
# So that the editor behaves the same on every desktop, and leaves the user's settings alone
PLAIN_GTK = dict(GTK_IM_MODULE="gtk-im-context-simple", GSETTINGS_BACKEND="memory", NO_AT_BRIDGE="1")


def start_xvfb(width, height, *more):
    """A virtual display of its own: (its process, its name)."""
    # With numbers of our own: servers that look for a free one by themselves take no lock, and can delete each other's socket
    for number in range(100, 200):
        read, write = os.pipe()
        server = subprocess.Popen(["Xvfb", f":{number}", "-displayfd", str(write), "-screen", "0", f"{width}x{height}x24",
                                   "-noreset", *more], pass_fds=[write], stderr=subprocess.DEVNULL)
        os.close(write)
        ready = os.read(read, 16)  # nothing: it has ended, as the number is taken
        os.close(read)
        if ready:
            return server, f":{number}"
        server.wait()
    raise AssertionError("Xvfb does not start")


def wait(cond, what, seconds=15):
    end = time.time() + seconds
    while time.time() < end:
        if result := cond():
            return result
        time.sleep(0.02)
    raise AssertionError(f"timed out: {what}")


def visible(name, env):
    """The windows on the screen whose title matches."""
    return subprocess.run(["xdotool", "search", "--onlyvisible", "--name", name], env=env, capture_output=True).stdout.split()


def overlay_shown(env):
    return visible("^regionshot$", env)


def set_dpi(dpi, env):
    subprocess.run(["xrdb", "-merge"], input=b"Xft.dpi: %d\n" % dpi, env=env, check=True)


def paste(env, target="image/png"):
    return subprocess.run(["python3", "-c", PASTE, target], env=env, check=True, capture_output=True, timeout=10).stdout


# A plain ICCCM reader (python-xlib), so the INCR path is exercised without a clipboard tool.
PASTE = r"""
import sys
from Xlib import X, display, Xatom
d = display.Display(); s = d.screen(); w = s.root.create_window(0, 0, 1, 1, 0, s.root_depth, event_mask=X.PropertyChangeMask)
A = d.intern_atom; P = A('PASTE')
w.convert_selection(A('CLIPBOARD'), A(sys.argv[1]), P, X.CurrentTime); d.flush()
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
