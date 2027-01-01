#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
"""Sample N3 display counters over an existing ADB connection. No button presses or device writes."""

import argparse
import json
import math
import os
from pathlib import Path
import re
import subprocess
import time


STATE_ONLY = """cd /data/tinkerglass/run/openipc || exit 1
od -An -v -tu4 viewer.state || exit 1
getprop init.svc.dji_media_server
"""

# viewer.state is the 32-byte ABI in include/session.h. Read it on both sides
# of the display counters. Serialize the proc reads with diagnostic_lock()
# in display_guard.h and avoid contending for the viewer's first frame.
SAMPLE = """cd /data/tinkerglass/run/openipc || exit 1
date +%s%3N
state=$(od -An -v -tu4 viewer.state) || exit 1
echo "$state"
set -- $state
test "$#" = 8 || exit 1
if test "$1" = 1 && test "$7" = 0; then
    echo "plane 4 - video: skipped"
    echo "plane 5 - gfx0: skipped"
else
    {
        flock 0 || exit 1
        busybox awk '
            FILENAME ~ /status/ && /plane [45] -/ { print }
            FILENAME ~ /plane/ && /plane 4 - video:/ { video=1 }
            video && /frame (cnt|total drop):/ { print }
            video && /plane 5 -/ { exit }
        ' /proc/display/status /proc/display/plane || exit 1
    } < .
fi
echo end
od -An -v -tu4 viewer.state || exit 1
date +%s%3N
for kind in session wfb video radio recovery timing; do
    if test -f "$kind.report" && IFS= read -r line < "$kind.report"; then
        echo "$kind $line"
    fi
done
"""

FIELDS = {
    "session": "rc radio",
    "radio": "ch width ms found omitted gaps ldpc_fail invalid sent full queue_full peak max_age_us rc final warm",
    "recovery": "ch width resume_ms final_to_data_ms kind",
    "wfb": "fragments missing repaired unrepaired rtp lost gaps",
    "video": "rc sent au trimmed frames dropped clean hevc_bytes resets catchup hold_us input cancel",
    "timing": ("samples queue_p50_us queue_p95_us pacing_p50_us pacing_p95_us "
               "submit_p50_us submit_p95_us submit_max_us gaps_gt25ms"),
}
OPTIONAL_FIELDS = {
    "wfb": ("assembly_p50_us", "assembly_p95_us"),
    "radio": ("age_p50_us", "age_p95_us"),
}
VIDEO_REASONS = frozenset((
    "none selection diagnostic-busy diagnostic-open sample format submit cancel idle final-owner "
    "decoder display-ports record-components spare-port record-channel record-ports record-tunnels "
    "initial-idle execute"
).split())


def viewer_state(words):
    en, ui, ch, pid, lo, hi, ready, phase = map(int, words)
    return dict(en=en, ui=ui, ch=ch, pid=pid, token=hi << 32 | lo, ready=ready, phase=phase)


def parse_state(text):
    *words, service = text.split()
    return dict(**viewer_state(words), media_running=service == "running")


def parse(text):
    """Keep measurements and known exit reasons. Drop shell output, paths and media."""
    header, planes = text.split("plane 4 - video:", 1)
    planes, tail = planes.split("\nend\n", 1)
    start, *before = header.split()
    start = int(start)
    sample = viewer_state(before)
    state = tail.split(None, 9)
    end = int(state[8])
    if before != state[:8]:
        return {"error": "transition"}

    def number(pattern):
        match = re.search(pattern, planes)
        return int(match[1]) if match else None

    if "plane 4 -" in planes or planes.count("plane 5 -") != 1:
        raise ValueError("ambiguous display ownership")
    sample.update(ms=(start + end) // 2, sample_ms=end - start,
                  plane=number(r"^[ \t]*order +0, used by pid (\d+)"),
                  gfx=number(r"plane 5 - +gfx0: order +2, used by pid (\d+)"),
                  frames=number(r"frame cnt: (\d+)"), drop=number(r"total drop: (\d+)"),
                  repeat=number(r"total repeat: (\d+)"))
    reports = {}
    for row in state[9].splitlines() if len(state) > 9 else ():
        kind, _, raw = row.partition(" ")
        if kind not in FIELDS:
            continue
        values = dict(pair.split("=", 1) for pair in raw.split() if "=" in pair)
        fields = ["viewer", *FIELDS[kind].split()]
        if all(re.fullmatch(r"-?\d+", values.get(key, "")) for key in fields):
            reports[kind] = {key: int(values[key]) for key in fields}
            for key in OPTIONAL_FIELDS.get(kind, ()):
                if re.fullmatch(r"\d+", values.get(key, "")):
                    reports[kind][key] = int(values[key])
            if kind == "video":
                # An OMX callback can arrive while tearing down a cancelled
                # stream even though the viewer and supervisor both exit 0.
                for key in ("error", "blocked"):
                    if re.fullmatch("[0-9a-fA-F]{1,8}", values.get(key, "")):
                        reports[kind][key] = int(values[key], 16)
                if values.get("reason") in VIDEO_REASONS:
                    reports[kind]["reason"] = values["reason"]
    sample["reports"] = reports
    return sample


def active(s):
    return (s.get("en") == 1 and s.get("ready") == 1 and s.get("phase") == 5
            and s.get("pid", 0) > 0 and s["pid"] == s.get("plane") and s.get("ui", 0) > 0
            and s["ui"] == s.get("gfx") and s.get("token", 0) > 0 and s.get("frames") is not None)


def identity(s):
    return (s["ui"], s["pid"], s["token"], s["ch"])


def delta(first, last):
    if first is None or last is None:
        return None
    # Driver counters are unsigned 32-bit. A reset is not a wrap.
    if last >= first:
        return last - first
    if first >= 0xffff0000 and last <= 0xffff:
        return (last - first) & 0xffffffff
    return None


def window(samples):
    a, b = samples[0], samples[-1]
    elapsed = b["mono"] - a["mono"]
    counts = {}
    for field in ("frames", "drop", "repeat"):
        values = [delta(x.get(field), y.get(field)) for x, y in zip(samples, samples[1:])]
        counts[field] = sum(values) if values and None not in values else None
    return dict(start_s=a["dt"], end_s=b["dt"], pid=a["pid"], channel=a["ch"],
                samples=len(samples), seconds=round(elapsed, 3), **counts,
                counter_fps=round(counts["frames"] / elapsed, 3) if elapsed > 0 else None,
                stalled_intervals=sum(x["frames"] == y["frames"] for x, y in zip(samples, samples[1:])))


def other_display(samples, max_step):
    """Summarize a different VIDEO0 owner during handoff without guessing the content."""
    start = prev = changed = None
    longest = 0
    for s in [*samples, {}]:
        other = (s.get("en") == 0 and s.get("plane") and s["plane"] != s.get("pid")
                 and s.get("ui") and s["ui"] == s.get("gfx") and s.get("frames") is not None)
        if prev and (not other or prev["plane"] != s["plane"] or identity(prev) != identity(s)
                     or not 0 < s["mono"] - prev["mono"] <= max_step or s["frames"] < prev["frames"]):
            # A last frame held on screen after playback is not an internal pause.
            yield dict(start_s=start["dt"], end_s=prev["dt"], owner=prev["plane"],
                       first=start["frames"], last=prev["frames"], last_change_s=changed["dt"],
                       longest_internal_hold_s=round(longest, 3))
            prev = None
        if other:
            if not prev:
                start = changed = s
                longest = 0
            elif prev["frames"] != s["frames"]:
                longest = max(longest, prev["mono"] - changed["mono"])
                changed = s
            prev = s


def summarize(samples, max_step):
    """Never join different viewers, a playback, a reset or a missing sample."""
    states = [s for s in samples if "media_running" in s]
    if states:
        if any("media_running" not in s and "error" not in s for s in samples):
            raise ValueError("mixed capture modes")
        return dict(samples=len(samples), invalid_samples=len(samples) - len(states),
                    state_only=True, seconds=round(states[-1]["mono"] - states[0]["mono"], 3),
                    sessions=len({identity(s) for s in states if s["en"] and s["pid"]}),
                    not_ready_samples=sum(not s["en"] or not s["ready"] or s["phase"] != 5 for s in states),
                    media_unavailable_samples=sum(not s["media_running"] for s in states))
    spans, current, reports, gaps = [], [], [], []
    previous, seen = {}, {}
    last_live = None
    unready = 0
    failed = transitions = 0
    for i, s in enumerate(samples):
        if "error" in s:
            if s["error"] == "transition":
                transitions += 1
            else:
                failed += 1
        elif s.get("en") and s.get("pid") and s.get("token"):
            seen.setdefault(s["pid"], set()).add(identity(s))
        # All report files survive selection changes, including a tuning
        # interval in which the decoder never opened. Discard the baseline.
        for kind, values in s.get("reports", {}).items():
            if kind in previous and values == previous[kind]:
                continue
            previous[kind] = values
            owners = seen.get(values["viewer"], set())
            if i and not s.get("baseline") and len(owners) == 1:
                owner = next(iter(owners))
                if values.get("ch", owner[3]) == owner[3]:
                    item = {"at_s": s["dt"], "report": kind, **values}
                    if kind == "wfb" and values["fragments"] > 0:
                        item["missing_pct"] = round(100 * values["missing"] / values["fragments"], 5)
                    reports.append(item)
        live = active(s)
        if current:
            last = current[-1]
            if (not live or identity(last) != identity(s)
                    or not 0 < s["mono"] - last["mono"] <= max_step
                    or delta(last["frames"], s["frames"]) is None):
                spans.append(window(current))
                current = []
        if live:
            if not current and last_live is not None:
                gaps.append(dict(from_s=last_live["dt"], to_s=s["dt"],
                                 same_viewer=identity(last_live) == identity(s),
                                 not_ready_samples=unready,
                                 between_live_s=round(s["mono"] - last_live["mono"], 3)))
            current.append(s)
            last_live = s
            unready = 0
        elif (last_live is not None and s.get("en") == 1 and s.get("ready") == 0
              and identity(last_live) == identity(s)):
            unready += 1
    if current:
        spans.append(window(current))
    return dict(samples=len(samples), invalid_samples=failed, transition_samples=transitions,
                windows=spans, breaks=gaps, other_display=list(other_display(samples, max_step)),
                reports=reports)


def capture(args):
    if not args.serial:
        raise SystemExit("Select a connected N3 with --serial or ANDROID_SERIAL")
    devices = subprocess.check_output(["adb", "devices", "-l"], text=True, timeout=8).splitlines()
    targets = [line.split() for line in devices if line.split()[:1] == [args.serial]]
    if len(targets) != 1 or targets[0][1:2] != ["device"] or "device:e3t_zv300" not in targets[0]:
        raise SystemExit("Expected one selected, connected Goggles N3 (e3t_zv300)")
    # Pin this transport for the run. Never reconnect to a new device.
    transport = next((x.split(":")[1] for x in targets[0] if x.startswith("transport_id:")), "")
    if not transport.isdigit():
        raise SystemExit("This ADB build did not supply a transport ID")
    command, decode = (STATE_ONLY, parse_state) if args.state_only else (SAMPLE, parse)
    signal = "media_running" if args.state_only else "plane"
    previous = {}
    last_state, bad, baseline = None, 0, True
    with args.out.open("x") as stream:
        start = time.monotonic()
        tick = 0
        while True:
            before = time.monotonic()
            try:
                proc = subprocess.run(["adb", "-t", transport, "shell", command], timeout=5, text=True,
                                      stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, check=True)
                sample = decode(proc.stdout)
            except (subprocess.SubprocessError, ValueError, IndexError) as exc:
                sample = {"error": type(exc).__name__}
            after = time.monotonic()
            midpoint = (before + after) / 2
            sample.update(mono=round(midpoint, 5), dt=round(midpoint - start, 5),
                          rt=round(1000 * (after - before)))
            if "reports" in sample:
                sample["baseline"] = baseline
                baseline = False
                fresh = {k: v for k, v in sample["reports"].items() if v != previous.get(k)}
                previous.update(fresh)
                sample["reports"] = fresh
            stream.write(json.dumps(sample, separators=(",", ":")) + "\n")
            stream.flush()
            state = tuple(sample.get(k) for k in ("ch", "pid", "ready", signal, "error"))
            if state != last_state:
                print(f"{sample['dt']:.2f}s channel/viewer/ready/{signal}/error {state}", flush=True)
                last_state = state
            bad = bad + 1 if "error" in sample and sample["error"] != "transition" else 0
            if bad >= 3:
                raise SystemExit("Three failed samples. Check the selected N3 and running viewer.")
            if after - start >= args.seconds:
                break
            tick = max(tick + 1, math.floor((after - start) / args.interval) + 1)
            time.sleep(max(0, start + min(args.seconds, tick * args.interval) - after))


def main():
    cli = argparse.ArgumentParser(description=__doc__)
    sub = cli.add_subparsers(dest="command", required=True)
    record = sub.add_parser("capture", help="record numeric samples to a new JSON Lines file")
    record.add_argument("--serial", default=os.environ.get("ANDROID_SERIAL"))
    record.add_argument("--seconds", type=int, required=True)
    record.add_argument("--interval", type=float, default=2.0, help="seconds between samples")
    record.add_argument("--state-only", action="store_true",
                        help="read only viewer.state and media service status, skipping display diagnostics")
    record.add_argument("out", type=Path)
    report = sub.add_parser("summary", help="summarize an existing capture offline")
    report.add_argument("--max-step", type=float, default=3.0, help="split windows after this many seconds")
    report.add_argument("path", type=Path)
    args = cli.parse_args()
    if args.command == "capture":
        if args.seconds <= 0 or not math.isfinite(args.interval) or args.interval < 0.5:
            cli.error("use a positive duration and an interval of at least 0.5 seconds")
        capture(args)
    else:
        if not math.isfinite(args.max_step) or args.max_step <= 0:
            cli.error("max-step must be positive")
        samples = [json.loads(line) for line in args.path.read_text().splitlines() if line.strip()]
        print(json.dumps(summarize(samples, args.max_step), indent=2))


if __name__ == "__main__":
    main()
