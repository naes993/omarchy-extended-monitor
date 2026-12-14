"""Exercise the native signaling and service lifecycle without touching either desktop."""
import importlib.util
import io
import json
import os
import tempfile
import unittest
from pathlib import Path
from unittest.mock import Mock, patch

SOURCE = Path(__file__).resolve().parents[1] / "native" / "launch.py"
spec = importlib.util.spec_from_file_location("native_launcher", SOURCE)
launch = importlib.util.module_from_spec(spec)
spec.loader.exec_module(launch)
DISPLAY = dict(isVirtual=True, id="virtual", width=2560, height=1440, pixelWidth=5120, pixelHeight=2880)


class NativeTest(unittest.TestCase):
    def setUp(self):
        runtime = tempfile.TemporaryDirectory()
        self.addCleanup(runtime.cleanup)
        self.enterContext(patch.dict(os.environ, {
            "XDG_RUNTIME_DIR": runtime.name, "HYPRLAND_INSTANCE_SIGNATURE": "test-instance"}))
        self.enterContext(patch.object(launch.monitor, "mac", self.host))
        self.viewer = launch.Viewer()
        self.calls = []
        self.initial = dict(displays=[], connections=0, screenRecording=True)
        self.streams = 0

    def host(self, path, body=None, method=None):
        if path == "status":
            return self.initial
        self.calls.append((path, body, method))
        if path == "displays":
            self.initial["displays"] = [DISPLAY]
            return DISPLAY.copy()
        if path == "offer":
            self.streams += 1
            self.initial["connections"] += 1
            return dict(sessionID=f"mine-{self.streams}", sdp="sdp")
        if path.startswith("sessions/"):
            if method == "DELETE":
                self.initial["connections"] -= 1
            return {}
        if path == "displays/virtual" and method == "DELETE":
            self.initial["displays"] = []
            return {}
        raise AssertionError(path)

    @property
    def paths(self):
        return [c[0] for c in self.calls]

    def test_host_origin(self):
        good = "https://mac.example.ts.net:7443"
        self.assertEqual(launch.monitor.origin(good + "/"), good)
        for bad in ("http://mac.example.ts.net", good + "/api", good + "?token=test",
                    "https://user@mac.example.ts.net", "https://mac.example.ts.net.example.org"):
            with self.assertRaises(ValueError):
                launch.monitor.origin(bad)

    def test_open_again_recovers_only_this_viewer(self):
        viewer = dict(pid=228, address="0xabc", mapped=True, workspace={"id": 6},
                      **{"class": "local.omarchy.ExtendedMonitor"})
        for mode in (0, 1, 2):
            windows = [dict(viewer, fullscreen=mode, fullscreenClient=mode),
                       dict(viewer, pid=999, address="0xdef", fullscreen=0),
                       dict(viewer, **{"class": "org.example.Editor", "address": "0x321"})]
            with patch.object(launch, "hyprctl", side_effect=[json.dumps(windows), "ok", "ok"]) as ctl:
                launch.focus_viewer({228})
                calls = [call.args[1] for call in ctl.call_args_list if call.args[0] == "dispatch"]
                self.assertTrue(all("address:0xabc" in arg for arg in calls))
                self.assertIn("hl.dsp.focus", calls[0])
                self.assertEqual(len(calls), 1 if mode == 2 else 2)
                if mode != 2:
                    self.assertIn('mode="fullscreen"', calls[1])
                    self.assertIn('action="set"', calls[1])
        self.assertEqual(self.calls, [])

    def test_relaunch_moves_the_existing_monitor_to_workspace_six(self):
        viewer = {"pid": 228, "address": "0xabc", "mapped": True, "workspace": {"id": 1},
                  "class": "local.omarchy.ExtendedMonitor", "fullscreen": 2, "fullscreenClient": 2}
        with patch.object(launch, "hyprctl", side_effect=[json.dumps([viewer]), "ok", "ok", "ok"]) as ctl:
            launch.focus_viewer({228})
            actions = [c.args[1] for c in ctl.call_args_list if c.args[0] == "dispatch"]
            self.assertIn('hl.dsp.window.move({workspace="6",follow=true,', actions[0])
            self.assertTrue(all('window="address:0xabc"' in a for a in actions))
        self.assertEqual(self.calls, [])

    def test_launch_rule_is_limited_to_native_viewer(self):
        with patch.object(launch, "hyprctl", return_value="ok") as ctl:
            launch.prepare_workspace()
            command, rule = ctl.call_args.args
        self.assertEqual(command, "eval")
        self.assertIn('class="^local[.]omarchy[.]ExtendedMonitor$"', rule)
        self.assertIn('workspace="6"', rule)

    def test_launcher_can_reopen_without_restarting_the_stream(self):
        desktop = (SOURCE.parent / "extended-monitor.desktop").read_text()
        service = (SOURCE.parent / "extended-monitor.service").read_text()
        self.assertIn("Exec=systemctl --user reload-or-restart extended-monitor.service", desktop)
        self.assertIn("ExecReload=/usr/bin/python3", service)
        self.assertIn("--fullscreen $MAINPID", service)

    def test_default_is_confirmed_4k_and_switch_does_not_resize(self):
        self.assertEqual(launch.DEFAULT_PROFILE, "3")
        display = self.viewer.acquire_display()
        for profile in ("3", "2", "1"):
            self.assertEqual(self.viewer.command(display, ["offer", profile, "0"], b"sdp"), b"sdp")
            self.viewer.command(display, ["ready"], b"")
        offers = [c[1] for c in self.calls if c[0] == "offer"]
        self.assertEqual([(o["maxWidth"], o["maxHeight"], o["codec"], o.get("hevcLevel")) for o in offers],
                         [(3840, 2160, "H265", 153), (3072, 1728, "H264", None), (2560, 1440, "H264", None)])
        self.assertTrue(all(o["displayID"] == "virtual" and o["fps"] == 60
                            and not o["showCursor"] and not o["audio"] for o in offers))
        self.assertEqual(self.paths.count("displays"), 1)
        self.viewer.release_display()
        self.assertEqual(self.paths, ["displays", "offer", "sessions/mine-1", "offer",
                                     "sessions/mine-2", "offer", "sessions/mine-3", "displays/virtual"])
        self.viewer.release_display()
        self.assertEqual(self.paths.count("displays/virtual"), 1)

    def test_protocol_and_fallback_need_no_new_connection(self):
        display = self.viewer.acquire_display()
        child = self.viewer.child = Mock()
        child.pid = 228
        child.stdout = io.BytesIO(b"offer 3 1 3\nsdpready 0\ncursor 0 0\ncursor 1 0\n")
        child.stdin = io.BytesIO()
        child.wait.return_value = 0
        with patch.object(launch, "focus_viewer") as focus:
            self.assertEqual(self.viewer.receive_loop(display), 0)
        focus.assert_called_once_with({228})
        self.assertEqual(child.stdin.getvalue(), b"3\nsdp2\nOK2\nOK2\nOK")
        self.assertTrue(self.calls[1][1]["showCursor"])
        self.assertEqual(self.calls[2:], [("sessions/mine-1/stream", {"showCursor": False}, None),
                                          ("sessions/mine-1/stream", {"showCursor": True}, None)])
        self.assertEqual(self.streams, 1)

    def test_foreign_or_busy_display_is_never_taken(self):
        self.initial.update(displays=[DISPLAY])
        with self.assertRaises(RuntimeError):
            self.viewer.acquire_display()
        launch.runtime("resume").touch()
        self.initial.update(connections=1)
        with self.assertRaises(RuntimeError):
            self.viewer.acquire_display()
        self.initial.update(connections=0, displays=[dict(DISPLAY, width=1920)])
        with self.assertRaises(RuntimeError):
            self.viewer.acquire_display()
        self.viewer.release_display()
        self.assertEqual(self.calls, [])

    def test_handoff_is_single_use_and_reversible_until_ready(self):
        self.initial.update(displays=[DISPLAY])
        marker = launch.runtime("resume")
        marker.touch()
        display = self.viewer.acquire_display()
        self.assertFalse(marker.exists())
        self.viewer.command(display, ["offer", "3", "0"], b"sdp")
        self.viewer.release_display()
        self.assertNotIn("displays/virtual", self.paths)
        marker.touch()
        display = self.viewer.acquire_display()
        self.viewer.command(display, ["offer", "3", "0"], b"sdp")
        self.viewer.command(display, ["ready"], b"")
        self.viewer.release_display()
        self.assertEqual(self.paths.count("displays/virtual"), 1)

    def test_never_detach_if_another_viewer_joins(self):
        display = self.viewer.acquire_display()
        self.viewer.command(display, ["offer", "3", "0"], b"sdp")
        self.initial["connections"] += 1
        self.viewer.release_display()
        self.assertEqual(self.initial["connections"], 1)
        self.assertNotIn("displays/virtual", self.paths)

    def test_replaced_display_remains(self):
        self.viewer.acquire_display()
        self.initial.update(displays=[dict(DISPLAY, pixelWidth=3200)])
        self.viewer.release_display()
        self.assertNotIn("displays/virtual", self.paths)

    def test_read_errors_do_not_create_displays(self):
        self.initial.update(screenRecording=False)
        with self.assertRaises(RuntimeError):
            self.viewer.acquire_display()
        child = self.viewer.child = Mock()
        for invalid in (b"offer 3 0 1200000\n", b"offer 3 0 5\nsdp", b"ready 0\n", b"x"*129):
            child.stdout = io.BytesIO(invalid)
            with self.assertRaises(ValueError):
                self.viewer.receive_loop("virtual")
        self.assertFalse(self.calls)

    def test_scanout_restored_on_same_compositor_only(self):
        value = [0]
        def fake(*args):
            if args[0] == "getoption":
                return f"int: {value[0]}\nset: true\n"
            value[0] = int(args[1].split("direct_scanout=")[1][0])
            return "ok"
        with patch.object(launch, "hyprctl", fake):
            launch.enable_scanout()
            self.assertEqual(value[0], 1)
            launch.restore_scanout()
            self.assertEqual(value[0], 0)
            launch.enable_scanout()
            os.environ["HYPRLAND_INSTANCE_SIGNATURE"] = "different-instance"
            launch.restore_scanout()
            self.assertEqual(value[0], 1)
            launch.enable_scanout()
            self.assertFalse(launch.runtime("scanout").exists())
            value[0] = 0
            launch.enable_scanout()
            value[0] = 2
            launch.restore_scanout()
            self.assertEqual(value[0], 2)


if __name__ == "__main__":
    unittest.main()
