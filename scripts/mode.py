#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
"""Request an explicit receiver mode from a local N3 bench build. No simulated keys."""

import argparse
import os
import secrets
import subprocess
import time

# Never start a viewer ourselves or write configs. One private request per action,
# scoped to the current UI. Polling after an acknowledgement only asks for status.
REQUEST = r"""
test "$(getprop ro.product.device)" = e3t_zv300 || exit 40
case "$(getprop dji.prop.external_version):$(getprop ro.build.version.incremental)" in
    01.00.09.00:29024|01.00.0900:29024|01.00.15.00:41539|01.00.1500:41539) ;;
    *) exit 40 ;;
esac
cd /data/tinkerglass/run/openipc/mode 2>/dev/null || exit 41
set -- ready-ui-*
test "$#" = 1 && test -f "$1" || exit 41
owner=$(cat "$1") || exit 41
case "$owner" in ''|*[!0-9]*) exit 41 ;; esac
test -z "$expected" || test "$owner" = "$expected" || exit 42
umask 077
file=request-$owner-$tag
trap 'rm -f ".$file" "$file" reply-"$tag"-*' EXIT
printf '%s' "$action" > ".$file" && mv ".$file" "$file" || exit 43
n=0
while test "$n" -lt 60; do
    set -- reply-"$tag"-"$owner"-*
    if test "$#" = 1 && test -f "$1"; then
        result=$(cat "$1") || exit 43
        if test "$result" = dji; then
            test "$(getprop init.svc.dji_sdrs_agent)" = running &&
                test "$(getprop dji.sdrs_agent_service)" = 1 || result=restoring
        fi
        echo "$owner $result"
        exit 0
    fi
    sleep .05
    n=$((n+1))
done
exit 44
"""
ERRORS = {
    40: "Expected DJI Goggles N3 on 01.00.0900 (29024) or 01.00.1500 (41539).",
    41: "No local mode control. Install a --bench or --bench-debug build first.",
    42: "The UI restarted during the command. Check status.",
    43: "Could not exchange the mode request.",
    44: "No acknowledgement. Check status before retrying.",
}
ACTIONS = ("status", "openipc", "dji")
STATES = {"live", "waiting", "dji", "starting", "returning", "restoring", "stopping", "playback"}


def request(serial, action, owner=""):
    if not serial or action not in ACTIONS or (owner and not (owner.isascii() and owner.isdigit())):
        raise ValueError("Invalid mode request")
    verb = "enter" if action == "openipc" else action
    cmd = f"tag={secrets.token_hex(8)} action={verb} expected={owner}\n" + REQUEST
    try:
        p = subprocess.run(
            ["adb", "-s", serial, "shell", cmd], capture_output=True, text=True, timeout=6, check=False
        )
    except (OSError, subprocess.TimeoutExpired):
        raise SystemExit("ADB unavailable or timed out. Check the connection and query status.") from None
    if p.returncode:
        raise SystemExit(ERRORS.get(p.returncode, "Selected N3 is unavailable. Check the ADB connection."))
    fields = p.stdout.split()
    if len(fields) != 2 or not fields[0].isdigit() or (owner and fields[0] != owner):
        raise SystemExit("Unexpected reply or changed UI. Check status.")
    return fields


def select(serial, action):
    owner, state = request(serial, action)
    if action == "status" and state in STATES:
        return state
    success = {"live", "waiting"} if action == "openipc" else {"dji"}
    pending = {"starting"} if action == "openipc" else {"returning", "stopping", "restoring"}
    deadline = time.monotonic() + 16
    while state in pending and time.monotonic() < deadline:
        time.sleep(0.25)
        _, state = request(serial, "status", owner)
    if state not in success:
        raise SystemExit(f"Mode not confirmed ({state}). Check status.")
    return state


def main():
    arg = argparse.ArgumentParser(description=__doc__)
    arg.add_argument("action", choices=ACTIONS, nargs="?", default="status")
    arg.add_argument("--serial", default=os.environ.get("ANDROID_SERIAL"))
    args = arg.parse_args()
    if not args.serial:
        arg.error("select the N3 with --serial or ANDROID_SERIAL")
    print(select(args.serial, args.action))


if __name__ == "__main__":
    main()
