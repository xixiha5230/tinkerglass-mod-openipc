# SPDX-License-Identifier: AGPL-3.0-or-later
"""Compile the N3 receive images and bind their hashes to the radio worker."""

import hashlib
import shutil
import struct
import subprocess
import sys
import zlib
from pathlib import Path

RADIO = Path(__file__).resolve().parent
ROOT = RADIO.parent
OUT = ROOT / "build/radio"
OFDM = ROOT / "build/deps/openofdm"
SDK = ROOT / "build/deps/tinkerglass"

# These are the actual uncompressed images consumed by the N3. Different
# zlib builds may compress the same instructions differently.
DIGESTS = {
    "ap": "e8679a44ce7423ef3220d9e18e4b1bc8cc9a3b4d1764bbf42d4510753357c6a1",
    "cp": "abb252d041efd8a488909feaaf4aa11072aba2da7cba5404bed337938f3c904a",
    "l1c": "373792fd9d95bd6a1536726f6630ff9aacab44c2dbdd92b498c7d2ebb969027d",
    "boot": "f0a096f618ad936ab3af99859f8ffb4c662766d9b93707ff7525c4d1b156a528",
    "ht20": "f845f8be4b6f64d7a6b37b70eac68ec25f1eae75cc3d7a71682593a05f7b64ed",
    "ht40": "0481257d609f6c612e35cbdf35e91928b361a1b73cbe2eac4645b4f22fdb9966",
}


def check(name: str, image: bytes) -> None:
    digest = hashlib.sha256(image).hexdigest()
    if digest != DIGESTS[name]:
        raise ValueError(f"Unexpected {name} image ({digest}). Check the toolchain and source revision.")


def patch_sources() -> None:
    """Patch copies only. Compiler include paths resolve other files to upstream."""
    for file in (
        "fw/ant4/hook/ap_ofdm.c",
        "fw/ant4u/hook/l1c_ofdm.c",
        "fw/ant4u/hook/l1c/rxdfe.c",
        "view/s2_radio.c",
    ):
        (OUT / file).parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(OFDM / file, OUT / file)
    subprocess.run(["git", "apply", "--directory=build/radio", "radio/openofdm.patch"], cwd=ROOT, check=True)


def compile_image(
    name: str, source: Path, include: Path, options: list[str], limit: int, base: int = 0
) -> None:
    elf, image = OUT / f"{name}.elf", OUT / f"{name}.bin"
    subprocess.run(
        [
            "arm-none-eabi-gcc",
            "-mcpu=cortex-m7",
            "-mthumb",
            "-ffreestanding",
            "-fno-builtin",
            "-nostdlib",
            "-std=gnu11",
            "-ffunction-sections",
            "-fdata-sections",
            "-Wl,--gc-sections",
            "-I",
            RADIO,
            "-I",
            include,
            "-I",
            RADIO / "phy",
            *options,
            "-T",
            include / f"{name}_ofdm.ld",
            source,
            "-o",
            elf,
        ],
        check=True,
    )
    subprocess.run(["arm-none-eabi-objcopy", "-O", "binary", elf, image], check=True)
    data = image.read_bytes()
    stack, entry = struct.unpack_from("<II", data)
    if not (
        256 <= len(data) <= limit
        and len(data) % 4 == 0
        and 0x20000000 < stack <= 0x20070000
        and entry & 1
        and base <= entry < base + len(data)
    ):
        raise ValueError(f"Invalid {name} size or reset vector")
    check(name, data)


def controllers() -> None:
    version = subprocess.check_output(["arm-none-eabi-gcc", "-dumpfullversion"], text=True).strip()
    if version != "14.2.1":
        raise RuntimeError(f"Expected Arm GNU Toolchain 14.2.Rel1, found GCC {version}")
    hook = OFDM / "fw/ant4/hook"
    l1c = OFDM / "fw/ant4u/hook"
    hard = ["-O3", "-mfpu=fpv5-sp-d16", "-mfloat-abi=hard", "-ffp-contract=off"]
    compile_image(
        "ap",
        OUT / "fw/ant4/hook/ap_ofdm.c",
        hook,
        [*hard, "-fomit-frame-pointer", "-DS2_AP_NO_FOLLOW=1", "-DS2_AP_LEVEL=1", "-DS2_AP_RELOCK=1"],
        196608,
        0x400,
    )
    compile_image("cp", hook / "cp_ofdm.c", hook, hard, 98304)
    compile_image(
        "l1c",
        OUT / "fw/ant4u/hook/l1c_ofdm.c",
        l1c,
        ["-I", str(l1c / "l1c"), "-Os", "-DS2_BOARD_N3", "-mfloat-abi=soft"],
        65536,
    )


def receiver() -> None:
    # OpenOFDM ships the assembler as Python modules, not an installed package.
    sys.path.insert(0, str(OFDM / "fw/ant4/dsp"))
    from dsp.assemble import assemble

    boot, ht20 = assemble(wide=False)
    second_boot, ht40 = assemble(wide=True)
    if second_boot != boot or len(ht20) != len(ht40) or len(ht20) != 0x3F000:
        raise ValueError("Receiver layout mismatch")
    check("boot", boot)
    check("ht20", ht20)
    check("ht40", ht40)
    a, b = zlib.compress(ht20, 9), zlib.compress(ht40, 9)
    bundle = struct.pack("<4sII", b"OIR1", len(a), len(b)) + a + b
    if len(bundle) >= 0x40000:
        raise ValueError("Receiver images exceed the N3 staging limit")
    (OUT / "boot.bin").write_bytes(boot)
    (OUT / "rx.bin").write_bytes(bundle)


def contracts() -> None:
    # The SDK's checked-in defaults target Goggles 3. Generate both N3 headers.
    js = """
import fs from 'node:fs';
import {genHeader, genModHeader} from './host/cli/src/gen.ts';
const [contract, dir] = process.argv.slice(-2);
fs.writeFileSync(dir + '/tg_contract.h', genHeader('zv300'));
fs.writeFileSync(dir + '/tg_open_ofdm_contract.h', genModHeader(
    'open_ofdm', JSON.parse(fs.readFileSync(contract, 'utf8')), 'zv300'));
"""
    subprocess.run(
        ["node", "--import", "tsx", "--input-type=module", "-e", js, OFDM / "contract.json", OUT],
        cwd=SDK,
        check=True,
    )
    if "#define TG_TUNE_LAYOUT 2" not in (OUT / "tg_open_ofdm_contract.h").read_text():
        raise ValueError("Missing N3 tuning contract")


def main() -> None:
    if not __debug__:
        raise RuntimeError("Enable Python assertions for the DSP layout and timing checks")
    OUT.mkdir(parents=True, exist_ok=True)
    patch_sources()
    contracts()
    controllers()
    receiver()
    with (OUT / "image_pins.h").open("w") as pins:
        for name in ("ap", "cp", "l1c", "boot", "rx"):
            image = (OUT / f"{name}.bin").read_bytes()
            sha = hashlib.sha256(image).hexdigest()
            print(f'{{"{name}.bin", {len(image)}, "{sha}"}},', file=pins)
            print(f"{name}.bin  {len(image):6d} bytes  {sha}")


if __name__ == "__main__":
    main()
