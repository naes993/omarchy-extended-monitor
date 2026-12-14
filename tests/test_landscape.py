"""Landscape recovery with a simulated TailRemote host and a second viewer."""
import io
from pathlib import Path
import sys
import unittest
from unittest.mock import Mock, patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "native"))
import launch


def screen(w, h, scale=2, **changes):
    return dict(id="virtual", isVirtual=True, width=w, height=h, pixelWidth=w * scale,
                pixelHeight=h * scale, canRestore=True) | changes


class LandscapeTest(unittest.TestCase):
    def setUp(self):
        self.status = dict(displays=[screen(970, 1408)], connections=2, sessions=[
            dict(id="tablet", connectionState="connected"),
            dict(id="native", connectionState="connected")])
        self.writes = []
        self.enterContext(patch.object(launch.monitor, "mac", self.host))
        self.viewer = launch.Viewer()
        self.viewer.owns_display = True
        self.viewer.session = "native"

    def host(self, path, body=None, method=None):
        if path == "status":
            return self.status
        if path == "displays/virtual/mode":
            self.writes.append(body.copy())
            d = screen(body["width"], body["height"], 2 if body["hiDPI"] else 1)
            self.status["displays"] = [d]
            return d
        if path in ("sessions/native", "sessions/new") and method == "DELETE":
            self.status["sessions"].pop()
            self.status["connections"] -= 1
            return {}
        if path == "offer":
            self.status["sessions"].append(dict(id="new", connectionState="connected"))
            self.status["connections"] += 1
            return dict(sessionID="new", sdp="answer")
        raise AssertionError(path)

    def test_ipad_selects_virtual_display_after_reconnect(self):
        self.status["displays"] = [screen(2560, 1440, canRestore=False)]
        self.viewer.check_landscape()
        # Reconnect replaces the session without a second "ready" message.
        self.viewer.command("virtual", ["offer", "3", "0"], b"sdp")
        self.assertEqual(self.viewer.session, "new")
        self.status["displays"] = [screen(970, 1408)]
        self.viewer.check_landscape()
        self.viewer.check_landscape()
        self.assertEqual(self.writes, [dict(width=2560, height=1440, hiDPI=True)])
        self.assertEqual(self.status["connections"], 2)

    def test_preserves_landscape_size_and_scale(self):
        for w, h, scale in [(1408, 970, 2), (1920, 1080, 1)]:
            with self.subTest(scale=scale):
                self.status["displays"] = [screen(w, h, scale)]
                self.viewer.check_landscape()
                self.assertFalse(self.writes)
                self.status["displays"] = [screen(1024, 1024)]
                self.viewer.check_landscape()
                self.assertEqual(self.writes.pop(), dict(width=w, height=h, hiDPI=scale == 2))
                self.viewer.retry_after = 0

    def test_skip_invalid_physical_and_unrecognized_modes(self):
        for d in [screen(970, 1408, isVirtual=False), screen(970, 1408, id="other"),
                  screen(970, 1408, canRestore=False), screen(970, 1408, pixelWidth=0),
                  screen(0, 0), screen(970, 1408, scale=3)]:
            self.status["displays"] = [d]
            self.viewer.check_landscape()
        self.assertFalse(self.writes)

    def test_only_connected_owner_can_restore(self):
        self.viewer.owns_display = False
        self.viewer.resuming = True
        self.viewer.check_landscape()
        self.viewer.command("virtual", ["ready"], b"")
        self.status["sessions"][1]["connectionState"] = "disconnected"
        self.viewer.check_landscape()
        self.status["sessions"].pop()
        self.viewer.check_landscape()
        self.assertFalse(self.writes)

    def test_stale_status_is_discarded_after_reconnect_or_shutdown(self):
        def reconnect():
            self.viewer.session = "replacement"
            return self.status, self.status["displays"][0]

        with patch.object(launch, "dimensions", side_effect=reconnect):
            self.viewer.check_landscape()
        self.viewer.session = "native"
        self.viewer.finished.set()
        self.viewer.check_landscape()
        self.assertFalse(self.writes)

    def test_repeated_resize_is_rate_limited(self):
        with patch.object(launch.time, "monotonic", return_value=50) as now:
            self.viewer.check_landscape()
            self.status["displays"] = [screen(970, 1408)]
            self.viewer.check_landscape()
            self.assertEqual(len(self.writes), 1)
            now.return_value = 61
            self.viewer.check_landscape()
            self.assertEqual(len(self.writes), 2)

    def test_temporary_host_error_recovers(self):
        with patch.object(self.viewer.finished, "wait", side_effect=[False, False, True]) as wait:
            with patch.object(launch, "dimensions", side_effect=[
                TimeoutError(), (self.status, self.status["displays"][0])
            ]), patch.object(launch.sys, "stderr", io.StringIO()):
                self.viewer.watch_landscape()
        self.assertEqual([c.args[0] for c in wait.call_args_list], [2, 4, 2])
        self.assertEqual(len(self.writes), 1)

    def test_launcher_starts_and_stops_watcher_unless_disabled(self):
        self.enterContext(patch.object(launch.signal, "signal"))
        self.enterContext(patch.object(launch.monitor, "addresses", return_value=("local", "remote")))
        self.enterContext(patch.object(launch, "prepare_workspace"))
        self.enterContext(patch.object(launch, "restore_scanout"))
        for flag in ([], ["--no-landscape-lock"]):
            viewer = launch.Viewer()
            child = Mock(stdout=io.BytesIO(), stdin=io.BytesIO())
            child.wait.return_value = 0
            with (
                patch.object(launch, "Viewer", return_value=viewer),
                patch.object(launch.sys, "argv", ["launch.py", "--host", "https://mac.example.ts.net", *flag]),
                patch.object(viewer, "acquire_display", return_value="virtual"),
                patch.object(launch.subprocess, "Popen", return_value=child),
                patch.object(launch.threading, "Thread") as thread,
            ):
                self.assertEqual(launch.main(), 0)
                self.assertEqual(thread.return_value.start.call_count, 0 if flag else 1)
                self.assertTrue(viewer.finished.is_set())
