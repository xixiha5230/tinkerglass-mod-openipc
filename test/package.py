# SPDX-License-Identifier: AGPL-3.0-or-later
"""Reject stray files, mismatched images and release metadata before publication."""

import argparse
import hashlib
import json
import os
import struct
import subprocess
from pathlib import Path
from zipfile import ZipFile

ROOT = Path(__file__).resolve().parents[1]
PREFIX = "mods/openipc/"


def check_console_text(manifest: dict) -> None:
    # Tinkerglass draws a missing glyph as '?'. The console uses the same
    # labels as the desktop app, but help text and file uploads stay on the PC.
    assert manifest["page"]["status"] is True
    strings = [manifest["name"], manifest["home"]["idle"], manifest["home"]["hint"]]
    for field in manifest["config"].values():
        strings.extend([field["label"], *field.get("options", [])])
    fonts = ROOT / "build/deps/tinkerglass/device/lib/ui/font"
    for face in ("body", "strong", "small", "title", "mono"):
        atlas = (fonts / f"{face}.tgf").read_bytes()
        assert atlas[:4] == b"TGF1", face
        count, = struct.unpack_from("<H", atlas, 10)
        supported = {chr(cp) for cp, in struct.iter_unpack("<I16x", atlas[16:16 + 20 * count])}
        for text in strings:
            assert set(text) <= supported, f"{face}.tgf cannot display {text!r}"


def verify(path: Path, debug: bool = False, bench: bool = False) -> None:
    manifest = json.loads((ROOT / "mod.json").read_text())
    if debug or bench:
        suffix = "bench-debug" if bench and debug else "bench" if bench else "debug"
        manifest["version"] += ("." if "+" in manifest["version"] else "+") + suffix
    assert manifest["id"] == "openipc" and manifest["schema"] == 3
    assert manifest["platforms"] == {"zv300": "1.0.900 || 1.0.1500"}
    assert manifest["maturity"] == "alpha" and not manifest["default"]
    assert set(manifest["data"]) == {"ground_key"}
    slot = manifest["data"]["ground_key"]
    assert slot["file"] == "gs.import" and slot["max_kb"] * 1024 == 64
    config = manifest["config"]
    assert set(config) == {"freq_group", "freq_100", "freq_149", "width", "record_osd"}
    assert config["record_osd"]["type"] == "bool" and config["record_osd"]["default"] is True
    assert all(value["live"] for value in config.values())
    assert config["width"]["options"] == ["20 MHz", "40 MHz"]
    assert config["width"]["default"] == "20 MHz"
    assert config["freq_149"]["default"] == "CH161 5805MHz"
    check_console_text(manifest)
    for key, start, end in [("freq_100", 100, 144), ("freq_149", 149, 177)]:
        assert config[key]["options"] == [f"CH{ch} {5000 + 5 * ch}MHz" for ch in range(start, end + 1, 4)]

    images = {"ap.bin", "cp.bin", "l1c.bin", "boot.bin", "rx.bin"}
    assets = images | {"tile.rgba", "LICENSE", "NOTICE"}
    expected = {PREFIX + "assets/" + name for name in assets}
    expected |= {PREFIX + "openipc.so", PREFIX + "bin/viewer"}
    screenshots = {"images/" + name: ROOT / name for name in manifest["images"]}
    assert screenshots, "Missing marketplace cover"
    with ZipFile(path) as archive:
        entries = archive.namelist()
        assert len(entries) == len(set(entries))
        assert set(entries) == {"release.json", *screenshots} | {"files/" + name for name in expected}
        for name, source in screenshots.items():
            assert archive.read(name) == source.read_bytes(), name
        release = json.loads(archive.read("release.json"))
        assert release["schema"] == 1 and release["sdk"] == "1.10.0"
        assert release["manifest"] == manifest, "Unexpected manifest or build mode"
        assert len(release["files"]) == len(expected)
        assert {item["path"] for item in release["files"]} == expected
        for item in release["files"]:
            name = item["path"]
            data = archive.read("files/" + name)
            assert item["sha256"] == hashlib.sha256(data).hexdigest(), name
            assert item["size"] == len(data)
            assert item["mode"] == ("0755" if name.endswith("/bin/viewer") else "0644")
            if Path(name).name in images:
                assert data == (ROOT / "build/radio" / Path(name).name).read_bytes()
            elif name.endswith("tile.rgba"):
                assert data == (ROOT / "assets/tile.rgba").read_bytes()
                assert len(data) == 96012 and data.startswith(b"NC01")
            elif name.endswith("LICENSE"):
                assert data == (ROOT / "LICENSE").read_bytes()
            elif name.endswith("NOTICE"):
                assert data.startswith((ROOT / "NOTICE").read_bytes())
            else:
                assert data.startswith(b"\x7fELF")
                assert (b"/mode/request-" in data) == (bench and name.endswith("openipc.so")), name
                for prop in (b"ro.product.device", b"dji.prop.external_version", b"ro.build.version.incremental"):
                    assert prop in data, (name, prop)
                if name.endswith("/bin/viewer"):
                    for path in (b"/vendor/tg_openipc_viewer", b"/data/tinkerglass/current",
                                 b"/vendor/tinkerglass/current", b"mods/openipc/bin/viewer"):
                        assert path in data, (name, path)
                # Only the standalone viewer supplies the local MDC provider.
                # The menu shares a process with DJI's own media clients.
                assert (b"mdc_service_start\0" in data) == name.endswith("/bin/viewer"), name
                if ndk := os.environ.get("NDK_BIN"):
                    # Check the dynamic exports. A name alone can also be
                    # present as an import or as a string passed to tg_sym.
                    symbols = subprocess.check_output(
                        [Path(ndk) / "llvm-nm", "-D", "--defined-only", "--format=posix", "-"],
                        input=data,
                    )
                    exports = {row.split()[0] for row in symbols.splitlines() if row.split()[1:2] == [b"T"]}
                    if name.endswith("/bin/viewer"):
                        assert b"mdc_service_start" in exports, name
                if name.endswith("openipc.so"):
                    # Each preload exports the same SDK id symbol. A reference to that
                    # symbol in our own instructions may resolve to another preload.
                    if ndk:
                        relocs = subprocess.check_output(
                            [Path(ndk) / "llvm-readelf", "--relocs", "-"], input=data)
                        assert b"tg_mod_id" not in relocs, "Interposable module id reference"
                        assert b"DuStatusMenuUavSwitchSpecialMenuDataSource_At" in exports, name
                        assert not {b"MxBindableMenu_Postreload",
                                    b"MxBindableMenuItemSelectorDataSource_Size",
                                    b"MxBindableMenuItemSelectorDataSource_DisplayNameForIndex"} & exports, name
                        # Analog also exports these hooks. tg_sym_next must receive
                        # our function's address even when Analog is loaded first.
                        for hook in (b"DuStatusMenuStatusMenuDataSource_At",
                                     b"DuStatusMenuUavSwitchDataSource_OnGetToSetUavType",
                                     b"DuStatusMenuUavSwitchDataSource_onCommit",
                                     b"DuQuickBarRecordCaptureItem_configFrameNumber"):
                            assert hook in exports and hook not in relocs, (name, hook)
                    markers = (b"OpenIPC recorder fps id=", b"OpenIPC Find My Drone state=",
                               b"OpenIPC switch prompt target=", b"OpenIPC channel confirmed ch=")
                    assert b"OpenIPC recorder rate check failed" in data, name
                    # Recording uses the frame-rate field on the stock client only.
                    for symbol in (b"DeviceOTG", b"OtgManager"):
                        assert symbol not in data, symbol
                    for symbol in (b"media_recorder_get_param", b"media_recorder_set_param"):
                        assert symbol + b"\0" in data, symbol
                else:
                    markers = (b"session.report", b"wfb.report", b"video.report", b"radio.report",
                               b"recovery.report", b"timing.report", b"queue_p50_us=",
                               b"assembly_p50_us=", b"age_p50_us=", b"OpenIPC LDPC passed=")
                for marker in markers:
                    assert (marker in data) == debug, (name, marker, "unexpected build mode")
                for token in (b"/Users/", b"/home/", b"/private/tmp/", b"--pipe\0", b"--bench\0"):
                    assert token not in data, (name, token)
    print(f"Verified OpenIPC {manifest['version']} for zv300, {len(expected)} device files, "
          f"{len(screenshots)} marketplace screenshots")


if __name__ == "__main__":
    if not __debug__:
        raise RuntimeError("Tests require Python assertions")
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("path", type=Path)
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--debug", action="store_true")
    mode.add_argument("--bench", action="store_true")
    mode.add_argument("--bench-debug", action="store_true")
    mode.add_argument("--release", dest="debug", action="store_false")
    parser.set_defaults(debug=False)
    args = parser.parse_args()
    verify(args.path, args.debug or args.bench_debug, args.bench or args.bench_debug)
