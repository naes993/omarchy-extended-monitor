#!/usr/bin/env python3
"""Own one MacBook display, one TailRemote stream and a local Wayland viewer."""
import argparse
import json
import os
import re
import signal
import subprocess
import sys
from contextlib import suppress
from pathlib import Path


ROOT = Path(__file__).resolve().parent
sys.path.insert(0, str(ROOT))
import monitor

PROFILES = {
    "1": (2560, 1440, "H264"),
    "2": (3072, 1728, "H264"),
    "3": (3840, 2160, "H265"),
}
DEFAULT_PROFILE = "3"
WORKSPACE = 6


def notify(message):
    print(message, file=sys.stderr, flush=True)
    with suppress(OSError, subprocess.TimeoutExpired):
        subprocess.run(["notify-send", "--app-name=Extended Monitor",
                        "Extended Monitor", message], timeout=2, check=False)


def runtime(name):
    return Path(os.environ["XDG_RUNTIME_DIR"]) / ("extended-monitor-" + name)


def hyprctl(*args):
    try:
        result = subprocess.run(["hyprctl", *args], capture_output=True, text=True, timeout=2)
        return result.stdout if result.returncode == 0 else ""
    except (OSError, subprocess.TimeoutExpired):
        return ""


def prepare_workspace():
    # Apply before SDL maps the surface. The named rule targets only this app,
    # so launching from another workspace leaves its other windows in place.
    hyprctl("eval", 'hl.window_rule({name="extended-monitor",'
            'match={class="^local[.]omarchy[.]ExtendedMonitor$"},'
            f'workspace="{WORKSPACE}"}})')


def focus_viewer(child_pids):
    """Place the viewer on first frame and restore it on explicit relaunch."""
    try:
        windows = json.loads(hyprctl("-j", "clients") or "[]")
    except json.JSONDecodeError:
        return False
    if not isinstance(windows, list):
        return False
    for window in windows:
        address = window.get("address", "")
        if (window.get("class") != "local.omarchy.ExtendedMonitor"
                or window.get("pid") not in child_pids or not window.get("mapped")
                or not re.fullmatch(r"0x[0-9a-fA-F]+", address)):
            continue
        target = f'window="address:{address}"'
        moved = window.get("workspace", {}).get("id") != WORKSPACE
        if moved:
            hyprctl("dispatch", f'hl.dsp.window.move({{workspace="{WORKSPACE}",follow=true,'
                    + target + "})")
        hyprctl("dispatch", "hl.dsp.focus({" + target + "})")
        if moved or window["fullscreen"] != 2 or window["fullscreenClient"] != 2:
            hyprctl("dispatch", 'hl.dsp.window.fullscreen({mode="fullscreen",action="set",'
                    + target + "})")
        return True
    # The first launch may still be connecting, before SDL has mapped its window.
    return False


def scanout_setting():
    current = hyprctl("getoption", "render:direct_scanout")
    if current.startswith("int: "):
        with suppress(ValueError):
            return int(current.splitlines()[0].split()[-1])
    return None


def set_scanout(value):
    hyprctl("eval", f"hl.config({{render={{direct_scanout={value}}}}})")


def enable_scanout():
    # Record the compositor instance before changing a runtime setting so
    # systemd's ExecStopPost can also undo this if the launcher is killed.
    instance = os.environ.get("HYPRLAND_INSTANCE_SIGNATURE")
    if instance and scanout_setting() == 0:
        runtime("scanout").write_text(instance)
        set_scanout(1)
        print("Direct scanout setting", scanout_setting())


def restore_scanout():
    marker = runtime("scanout")
    if not marker.is_file():
        return
    if marker.read_text() == os.environ.get("HYPRLAND_INSTANCE_SIGNATURE"):
        current = scanout_setting()
        if current is None:
            return
        if current == 1:
            set_scanout(0)
            if scanout_setting() != 0:
                print("Could not restore direct scanout", file=sys.stderr)
                return
    marker.unlink(missing_ok=True)


def dimensions():
    info = monitor.mac("status")
    displays = [d for d in info["displays"] if d.get("isVirtual")]
    if len(displays) > 1:
        raise RuntimeError("Several virtual displays exist on the Mac. Check TailRemote.")
    return info, displays[0] if displays else None


class Viewer:
    def __init__(self):
        self.child = None
        self.stopping = False
        self.session = None
        self.owns_display = False
        self.resuming = False

    def stop(self, *_):
        self.stopping = True
        self.terminate_child()

    def terminate_child(self):
        if self.child and self.child.poll() is None:
            self.child.terminate()

    def close_session(self):
        if self.session:
            try:
                monitor.mac("sessions/" + self.session, method="DELETE")
            except Exception as exc:
                print("Session cleanup failed", exc, file=sys.stderr)
            self.session = None

    def acquire_display(self):
        info, virtual = dimensions()
        if not info.get("screenRecording"):
            raise RuntimeError("Allow screen recording for TailRemote on the MacBook.")
        resume = runtime("resume")
        if virtual:
            if (not monitor.our_geometry(virtual) or info["connections"]
                    or not resume.is_file()):
                raise RuntimeError("A virtual display is already in use. Close the other viewer first.")
            # A handoff is explicit. Keep windows in place if decoding fails to start.
            resume.unlink()
            self.resuming = True
        else:
            resume.unlink(missing_ok=True)
            virtual = monitor.mac("displays", dict(width=2560, height=1440, hiDPI=True))
            if not monitor.our_geometry(virtual):
                raise RuntimeError("Unexpected display size. Check TailRemote on the MacBook.")
            self.owns_display = True
        return virtual["id"]

    def release_display(self):
        self.close_session()
        if not self.owns_display:
            return
        self.owns_display = False
        try:
            info, virtual = dimensions()
            if monitor.our_geometry(virtual) and not info["connections"]:
                monitor.mac("displays/virtual", method="DELETE")
                print("Removed virtual display")
        except Exception as exc:
            print("Display cleanup failed", exc, file=sys.stderr)
            notify("Check TailRemote on the MacBook and remove the virtual display if needed.")

    def command(self, display_id, fields, payload):
        if len(fields) == 3 and fields[0] == "offer" and fields[2] in ("0", "1"):
            width, height, codec = PROFILES[fields[1]]
            options = dict(sdp=payload.decode(), displayID=display_id, showCursor=fields[2] == "1",
                           maxWidth=width, maxHeight=height, codec=codec, fps=60, audio=False)
            if codec == "H265":
                options["hevcLevel"] = 153
            self.close_session()
            answer = monitor.mac("offer", options)
            self.session = answer["sessionID"]
            print("Stream", width, height, codec)
            return answer["sdp"].encode()
        if fields == ["ready"] and self.session:
            if self.child:
                focus_viewer({self.child.pid})
            if self.resuming:
                self.owns_display = True
                self.resuming = False
                print("Resumed monitor display")
            return b"OK"
        if fields in (["cursor", "0"], ["cursor", "1"]) and self.session:
            monitor.mac("sessions/" + self.session + "/stream", {"showCursor": fields[1] == "1"})
            return b"OK"
        raise ValueError("Invalid native receiver command")

    def receive_loop(self, display_id):
        child = self.child
        for line in iter(lambda: child.stdout.readline(128), b""):
            if self.stopping:
                break
            if not line.endswith(b"\n"):
                raise ValueError("Invalid message header")
            *fields, size = line.decode("ascii").split()
            length = int(size)
            if not 0 <= length <= 131072:
                raise ValueError("Invalid message length")
            payload = child.stdout.read(length)
            if len(payload) != length:
                raise ValueError("Incomplete message")
            reply = self.command(display_id, fields, payload)
            child.stdin.write(str(len(reply)).encode() + b"\n" + reply)
            child.stdin.flush()
        if self.stopping:
            return 0
        return child.wait(timeout=4)

    def run(self, profile, allow_scanout):
        signal.signal(signal.SIGTERM, self.stop)
        signal.signal(signal.SIGINT, self.stop)
        local, remote = monitor.addresses()
        try:
            display_id = self.acquire_display()
            if allow_scanout and not self.stopping:
                enable_scanout()
            if self.stopping:
                return 0
            prepare_workspace()
            self.child = subprocess.Popen([str(ROOT / "receiver"), local, remote, profile],
                                          stdin=subprocess.PIPE, stdout=subprocess.PIPE)
            if self.stopping:
                self.stop()
            result = self.receive_loop(display_id)
            if result and not self.stopping:
                raise RuntimeError("The native viewer stopped. Check the MacBook and its connection.")
            return 0
        finally:
            self.terminate_child()
            if self.child:
                with suppress(BrokenPipeError):
                    self.child.stdin.close()
                try:
                    self.child.wait(3)
                except subprocess.TimeoutExpired:
                    self.child.kill()
                    self.child.wait()
                self.child.stdout.close()
            try:
                restore_scanout()
            finally:
                self.release_display()


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--profile", choices=PROFILES.keys(), default=DEFAULT_PROFILE)
    parser.add_argument("--host", help="TailRemote HTTPS origin on your tailnet")
    parser.add_argument("--check", action="store_true", help="Read host status and exit")
    parser.add_argument("--direct-scanout", action="store_true")
    parser.add_argument("--restore-scanout", action="store_true")
    parser.add_argument("--fullscreen", type=int, metavar="LAUNCHER_PID")
    args = parser.parse_args()
    if args.fullscreen is not None:
        pid = args.fullscreen
        children = Path(f"/proc/{pid}/task/{pid}/children").read_text().split()
        focus_viewer({int(child) for child in children})
        return 0
    if args.restore_scanout:
        restore_scanout()
        return 0
    viewer = Viewer()
    try:
        host = args.host or os.environ.get("EXTENDED_MONITOR_HOST")
        if not host:
            host = (Path.home() / ".config/extended-monitor/host").read_text().strip()
        monitor.HOST = monitor.origin(host)
        if args.check:
            monitor.addresses()
            info, virtual = dimensions()
            print("TailRemote reachable. Screen recording allowed:", bool(info.get("screenRecording")))
            print("Existing virtual display:", bool(virtual))
            return 0 if info.get("screenRecording") else 1
        return viewer.run(args.profile, args.direct_scanout)
    except Exception as exc:
        if viewer.stopping and isinstance(exc, BrokenPipeError):
            return 0
        notify(str(exc))
        return 1


if __name__ == "__main__":
    sys.exit(main())
