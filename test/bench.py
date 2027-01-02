# SPDX-License-Identifier: AGPL-3.0-or-later
"""Only synthetic inputs. No device needed."""
import json
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from scripts import bench, mode


def fixture(t, **changes):
    row = dict(en=1, ready=1, phase=5, pid=32, plane=32, ui=7, gfx=7, token=123, ch=161,
               mono=t, dt=t, frames=50 + t * 60, drop=t, repeat=t * 2)
    row.update(changes)
    return row


RAW = """1790012345040
     1 7 161 32
     123 1 1 5
   plane 4 - video: order 0, used by pid 32
   plane 5 -  gfx0: order 2, used by pid 7
   frame cnt: 13195, in queue: 0, out queue: 1
   frame total drop: 59, repeat: 0, total repeat: 366
end
     1 7 161 32
     123 1 1 5
1790012345130
video viewer=32 rc=0
wfb viewer=32 fragments=120 missing=3 repaired=1 unrepaired=0 rtp=80 lost=0 gaps=0 extra=ignored
recovery viewer=32 ch=161 width=20 resume_ms=43 final_to_data_ms=67 kind=1
"""


class Bench(unittest.TestCase):
    def test_numbers_only_and_transition(self):
        s = bench.parse(RAW)
        self.assertTrue(bench.active(s))
        self.assertEqual(s["token"], (1 << 32) + 123)
        self.assertEqual((s["frames"], s["drop"], s["repeat"]), (13195, 59, 366))
        self.assertNotIn("video", s["reports"])
        self.assertNotIn("extra", s["reports"]["wfb"])
        self.assertEqual(bench.parse(RAW.replace("1 7 161", "1 7 149", 1)), {"error": "transition"})
        self.assertFalse(bench.active(bench.parse(RAW.replace("order 0", "order 1"))))
        self.assertFalse(bench.active(bench.parse(RAW.replace("order 2", "order 3"))))
        self.assertFalse(bench.parse(RAW.split("video viewer")[0])["reports"])
        with self.assertRaises(ValueError):
            bench.parse(RAW.replace("plane 5 -", "plane 4 -"))

    def test_debug_timing(self):
        line = ("timing viewer=32 samples=120 queue_p50_us=33249 queue_p95_us=40249 "
                "pacing_p50_us=16749 pacing_p95_us=17749 submit_p50_us=51499 "
                "submit_p95_us=63249 submit_max_us=89000 gaps_gt25ms=1 unknown=ignored\n")
        raw = RAW.replace("extra=ignored", "assembly_p50_us=8249 assembly_p95_us=bad")
        raw += ("radio viewer=32 ch=161 width=20 ms=2000 found=34 omitted=0 gaps=0 ldpc_fail=0 "
                "invalid=0 sent=34 full=0 queue_full=0 peak=2 max_age_us=700 rc=0 final=0 warm=1 "
                "age_p50_us=499 age_p95_us=700\n")
        reports = bench.parse(raw + line)["reports"]
        self.assertEqual(reports["wfb"]["assembly_p50_us"], 8249)
        self.assertNotIn("assembly_p95_us", reports["wfb"])
        self.assertEqual(reports["radio"]["age_p95_us"], 700)
        self.assertEqual(reports["timing"]["submit_p50_us"], 51499)
        self.assertNotIn("unknown", reports["timing"])
        self.assertNotIn("timing", bench.parse(raw + line.replace("120", "?"))["reports"])

    def test_video_exit_diagnostics(self):
        line = ("video viewer=32 rc=0 au=701 sent=671 trimmed=30 frames=660 dropped=13 "
                "error=8000101c input=-8 cancel=1 reason=selection clean=1 fallback=none "
                "blocked=0 fault=0/0 hevc_bytes=6312024 resets=0 catchup=2 hold_us=16425\n")
        video = bench.parse(RAW + line)["reports"]["video"]
        self.assertEqual((video["error"], video["blocked"]), (0x8000101c, 0))
        self.assertEqual((video["input"], video["cancel"], video["reason"]), (-8, 1, "selection"))
        sample = bench.parse(RAW + line.replace("selection", "sample"))["reports"]["video"]
        self.assertEqual(sample["reason"], "sample")
        self.assertNotIn("reason", bench.parse(RAW + line.replace("selection", "private"))["reports"]["video"])

    def test_state_only(self):
        self.assertNotIn("/proc/display", bench.STATE_ONLY)
        s = bench.parse_state("1 7 161 32\n123 1 1 5\nrunning\n")
        self.assertEqual(bench.identity(s), bench.identity(bench.parse(RAW)))
        self.assertFalse(bench.active(s))
        self.assertTrue(s["media_running"])
        rows = [dict(s, mono=0), dict(s, mono=5, ready=0), {"error": "TimeoutExpired"},
                dict(s, mono=15, token=22, media_running=False)]
        report = bench.summarize(rows, 3)
        self.assertTrue(report["state_only"])
        self.assertEqual((report["sessions"], report["seconds"], report["invalid_samples"]), (2, 15, 1))
        self.assertEqual((report["media_unavailable_samples"], report["not_ready_samples"]), (1, 1))
        self.assertNotIn("windows", report)
        with self.assertRaises(ValueError):
            bench.summarize(rows + [fixture(17)], 3)

    def test_window_counts_and_wrap(self):
        rows = [fixture(t, frames=(0xfffffff0 + 60 * t) & 0xffffffff) for t in range(3)]
        w, = bench.summarize(rows, 2)["windows"]
        self.assertEqual((w["counter_fps"], w["frames"], w["drop"], w["repeat"]), (60, 120, 2, 4))
        self.assertIsNone(bench.delta(500, 20))
        w, = bench.summarize([fixture(0), fixture(1, frames=50, drop=None)], 2)["windows"]
        self.assertEqual(w["stalled_intervals"], 1)
        self.assertIsNone(w["drop"])

    def test_gap_and_owner(self):
        for change in (dict(en=0), dict(plane=500), dict(gfx=0), dict(ready=0), dict(frames=None)):
            rows = [fixture(0), fixture(1, **change), fixture(2), fixture(3)]
            r = bench.summarize(rows, 2)
            self.assertEqual([w["counter_fps"] for w in r["windows"]], [None, 60])
            self.assertTrue(r["breaks"][0]["same_viewer"])
            self.assertEqual(r["breaks"][0]["between_live_s"], 2)
            self.assertEqual(r["breaks"][0]["not_ready_samples"], int("ready" in change))
        rows = [fixture(0), fixture(2, ready=0, pid=57), fixture(4)]
        self.assertEqual(bench.summarize(rows, 3)["breaks"][0]["not_ready_samples"], 0)
        self.assertEqual(len(bench.summarize([fixture(0), fixture(8)], 3)["windows"]), 2)
        self.assertEqual(len(bench.summarize([fixture(1), fixture(2, frames=3)], 3)["windows"]), 2)
        moved = bench.summarize([fixture(0), fixture(1, token=321)], 3)
        self.assertFalse(moved["breaks"][0]["same_viewer"])

    def test_other_owner_and_final_frame(self):
        rows = [fixture(t, en=0, ready=0, plane=88, frames=n)
                for t, n in enumerate([5, 55, 55, 55, 105, 105, 105, 105, 105])]
        result = bench.summarize(rows, 2)
        self.assertEqual(result["windows"], [])
        clip, = result["other_display"]
        self.assertEqual((clip["owner"], clip["first"], clip["last"]), (88, 5, 105))
        self.assertEqual((clip["last_change_s"], clip["longest_internal_hold_s"]), (4, 2))
        rows[2]["plane"] = 89
        self.assertEqual(len(bench.summarize(rows, 2)["other_display"]), 3)

    def test_report_attribution(self):
        fresh = bench.parse(RAW)["reports"]
        old = {"wfb": dict(fresh["wfb"], missing=12)}
        self.assertFalse(bench.summarize([fixture(0, reports=old), fixture(1, reports=old)], 2)["reports"])
        rows = [fixture(0, reports=old), fixture(1, en=0, reports=fresh)]
        summary = bench.summarize(rows, 2)
        self.assertEqual(summary["reports"][0]["missing_pct"], 2.5)
        self.assertEqual(summary["reports"][1]["report"], "recovery")
        self.assertEqual(summary["reports"][1]["kind"], 1)
        for row in (fixture(0, pid=40), {"error": "transition"}):
            self.assertFalse(bench.summarize([row, rows[1]], 2)["reports"])
        self.assertFalse(bench.summarize([fixture(0), fixture(1, token=987), rows[1]], 2)["reports"])

    @mock.patch.object(bench.subprocess, "run")
    @mock.patch.object(bench.subprocess, "check_output")
    def test_other_device_refused(self, devices, run):
        target = "abc device device:e3t_zv300 transport_id:7\n"
        for listing in ("abc device device:other transport_id:5\n", target + target,
                        "abc offline device:e3t_zv300 transport_id:7\n",
                        "abc device device:e3t_zv300\n", ""):
            devices.return_value = "List of devices attached\n" + listing
            with self.assertRaises(SystemExit):
                bench.capture(mock.Mock(serial="abc"))
        run.assert_not_called()

    @mock.patch.object(bench.time, "sleep")
    @mock.patch.object(bench.time, "monotonic", side_effect=[100, 100, 100.2, 101, 101.2])
    @mock.patch.object(bench.subprocess, "run")
    @mock.patch.object(bench.subprocess, "check_output")
    def test_transport_and_baseline(self, devices, run, clock, sleep):
        devices.return_value = ("List of devices attached\nother device device:other transport_id:1\n"
                                "selected device device:e3t_zv300 transport_id:7\n")
        run.return_value.stdout = RAW
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "record.ndjson"
            args = mock.Mock(serial="selected", seconds=1, interval=1, out=path, state_only=False)
            with mock.patch("builtins.print"):
                bench.capture(args)
            with self.assertRaises(FileExistsError):
                bench.capture(args)
            data = path.read_text()
        self.assertEqual(run.call_count, 2)
        for call in run.call_args_list:
            self.assertEqual(call.args[0], ["adb", "-t", "7", "shell", bench.SAMPLE])
        self.assertNotIn("selected", data)
        a, b = map(json.loads, data.splitlines())
        self.assertTrue(a["baseline"] and a["reports"])
        self.assertFalse(b["baseline"] or b["reports"])
        self.assertFalse(bench.summarize([a, b], 2)["reports"])


class Mode(unittest.TestCase):
    def test_explicit_requests_and_status_only_rechecks(self):
        for action, states in (("openipc", ("starting", "waiting")),
                               ("openipc", ("live",)),
                               ("dji", ("returning", "stopping", "restoring", "dji"))):
            with mock.patch.object(mode, "request", side_effect=[("42", s) for s in states]) as send, \
                    mock.patch.object(mode.time, "sleep"):
                self.assertEqual(mode.select("selected", action), states[-1])
                self.assertEqual(send.call_args_list, [mock.call("selected", action)] +
                                 [mock.call("selected", "status", "42")] * (len(states) - 1))

    def test_rejection_never_resends_or_falls_back_to_keys(self):
        for state in ("busy", "recording", "playback", "expired", "unavailable", "need-key"):
            with mock.patch.object(mode, "request", return_value=("42", state)) as send:
                with self.assertRaises(SystemExit):
                    mode.select("selected", "dji")
                send.assert_called_once_with("selected", "dji")
        with mock.patch.object(mode.subprocess, "run") as run:
            for args in (("", "status"), ("selected", "toggle"), ("selected", "dji", "1;2")):
                with self.assertRaises(ValueError):
                    mode.request(*args)
            run.assert_not_called()
            run.return_value = mock.Mock(returncode=0, stdout="43 live\n")
            with self.assertRaises(SystemExit):
                mode.request("selected", "status", "42")
            self.assertEqual(run.call_args.args[0][:4], ["adb", "-s", "selected", "shell"])
            run.return_value = mock.Mock(returncode=41)
            with self.assertRaisesRegex(SystemExit, "--bench"):
                mode.select("selected", "openipc")


if __name__ == "__main__":
    unittest.main()
