"""The tray icon against a stand-in for the desktop's tray, on a private virtual display and D-Bus."""
import os, shutil, subprocess, tempfile, threading, time

from gi.repository import Gio, GLib
from PIL import Image
from Xlib import Xatom, display

from test_regionshot import BIN, wait

WATCHER = """<node><interface name="org.kde.StatusNotifierWatcher">
<method name="RegisterStatusNotifierItem"><arg type="s" direction="in"/></method></interface></node>"""


def main():
    tmp = tempfile.mkdtemp(prefix="regionshot-tray-test-")
    rd, wr = os.pipe()
    xvfb = subprocess.Popen(["Xvfb", "-displayfd", str(wr), "-screen", "0", "1600x1000x24", "-noreset"], pass_fds=[wr], stderr=subprocess.DEVNULL)
    env = dict(os.environ, DISPLAY=":" + os.read(rd, 16).decode().strip(), REGIONSHOT_DIR=tmp, XDG_CONFIG_HOME=tmp + "/config",
               GTK_IM_MODULE="gtk-im-context-simple", GSETTINGS_BACKEND="memory", NO_AT_BRIDGE="1")
    shown = lambda name: subprocess.run(["xdotool", "search", "--onlyvisible", "--name", name], env=env, capture_output=True).stdout.split()
    app = None; own = tmp + "/bin/regionshot"  # a copy, to be replaced while it runs
    def install():
        os.makedirs(tmp + "/bin", exist_ok=True)
        subprocess.run(["install", "-m755", BIN, BIN + "-edit", tmp + "/bin"], check=True)
    try:
        install()
        Image.new("RGB", (300, 200), "white").save(tmp + "/20260102-030405.png")
        log = open(tmp + "/log", "w+"); app = subprocess.Popen([own, "--resident"], env=env, stderr=log)
        time.sleep(1)  # the tray comes up after the program, as at login
        items = []
        bus = Gio.bus_get_sync(Gio.BusType.SESSION)
        threading.Thread(target=GLib.MainLoop().run, daemon=True).start()

        def register(_c, sender, _p, _i, _m, args, inv):
            items.append((sender, args[0])); inv.return_value(None)

        bus.register_object("/StatusNotifierWatcher", Gio.DBusNodeInfo.new_for_xml(WATCHER).interfaces[0], register, None, None)
        Gio.bus_own_name_on_connection(bus, "org.kde.StatusNotifierWatcher", 0, None, None)
        name, path = wait(lambda: items, "tray icon")[0]
        call = lambda p, i, m, a: bus.call_sync(name, p, i, m, a, None, 0, 5000, None).unpack()
        props = call(path, "org.freedesktop.DBus.Properties", "GetAll", GLib.Variant("(s)", ("org.kde.StatusNotifierItem",)))[0]
        assert props["Status"] == "Active" and props["IconName"] and not shown("20260102"), props
        menu, iface = props["Menu"], "com.canonical.dbusmenu"
        _, (_, root, kids) = call(menu, iface, "GetLayout", GLib.Variant("(iias)", (0, -1, [])))
        ids = {k[1].get("label", "-"): k[0] for k in kids}
        assert root["children-display"] == "submenu" and list(ids) == ["영역 캡처", "창 캡처", "화면 하나 캡처", "전체 화면 캡처", "-", "편집 창 열기", "종료"], ids
        assert len(call(menu, iface, "GetGroupProperties", GLib.Variant("(aias)", (list(ids.values()), [])))[0]) == 7
        click = lambda label: call(menu, iface, "Event", GLib.Variant("(isvu)", (ids[label], "clicked", GLib.Variant("i", 0), 0)))
        print("starts with a tray icon and no window; menu:", ", ".join(ids))

        Image.new("RGB", (300, 200), "white").save(tmp + "/20260101-030405.png"); time.sleep(0.3)  # a new file before any window
        click("편집 창 열기"); win = wait(lambda: shown("20260102"), "window")[0]
        subprocess.run(["xdotool", "windowfocus", win, "sleep", "0.2", "key", "ctrl+q"], env=env, check=True)
        wait(lambda: not shown("20260102"), "window hidden")
        call(path, "org.kde.StatusNotifierItem", "Activate", GLib.Variant("(ii)", (0, 0))); wait(lambda: shown("20260102"), "window by double click")
        for start in (lambda: click("영역 캡처"), lambda: click("창 캡처"), lambda: click("화면 하나 캡처"), lambda: call(path, "org.kde.StatusNotifierItem", "SecondaryActivate", GLib.Variant("(ii)", (0, 0)))):
            start(); wait(lambda: shown("^regionshot$"), "overlay"); time.sleep(0.2)
            subprocess.run(["xdotool", "key", "Escape"], env=env, check=True); wait(lambda: not shown("^regionshot$"), "overlay gone")
        print("open, close to the tray, open again, capture from the menu and by middle click")

        # each kind of capture brings the hidden editor back with the new picture, also after a new version was installed
        d = display.Display(env["DISPLAY"]); root = d.screen().root; A = d.intern_atom
        w = root.create_window(1100, 100, 400, 300, 0, d.screen().root_depth, background_pixel=0x00AA00); w.map()
        root.change_property(A("_NET_CLIENT_LIST_STACKING"), Xatom.WINDOW, 32, [w.id]); d.sync()
        install()
        assert os.readlink(f"/proc/{app.pid}/exe").endswith(" (deleted)")
        x = lambda *a: subprocess.run(["xdotool", *map(str, a)], env=env, check=True)
        shots = lambda: {f for f in os.listdir(tmp) if f.endswith(".png")}
        for label, size, actions in (("영역 캡처", (201, 101), ("mousemove", 100, 100, "mousedown", 1, "mousemove", 300, 200, "mouseup", 1)),
                                     ("창 캡처", (400, 300), ("mousemove", 1200, 200, "click", 1)),
                                     ("화면 하나 캡처", (1600, 1000), ("mousemove", 1200, 700, "click", 1)), ("전체 화면 캡처", (1600, 1000), ())):
            win = wait(lambda: shown("^2026.*png$"), "editor before")[0].decode()
            x("windowfocus", win, "sleep", 0.2, "key", "ctrl+q"); wait(lambda: not shown("^2026.*png$"), "editor hidden")
            old = shots(); click(label)
            if actions:
                wait(lambda: shown("^regionshot$"), "overlay"); time.sleep(0.2); x(*actions)
            new = wait(lambda: shots() - old, "file of " + label).pop()
            wait(lambda: shown(f"^{new}$"), "editor after " + label)
            assert Image.open(f"{tmp}/{new}").size == size, (label, Image.open(f"{tmp}/{new}").size)
        print("each kind of capture opens in the editor, also after an update under the running program")
        click("종료")
        assert app.wait(5) == 0
        wait(lambda: not bus.call_sync("org.freedesktop.DBus", "/", "org.freedesktop.DBus", "NameHasOwner", GLib.Variant("(s)", (name,)), None, 0, 1000, None)[0], "editor gone")
        log.seek(0); err = log.read()
        assert "CRITICAL" not in err and "WARNING" not in err, err
        print("quit ends both programs")
    finally:
        if app and app.poll() is None:
            app.kill()
        xvfb.terminate(); xvfb.wait()
        shutil.rmtree(tmp)


if __name__ == "__main__":
    main()
