# SPDX-License-Identifier: GPL-3.0-or-later
"""Four-vector FFT64 for the resident N3 receiver.

Keep the six radix-2 butterflies, twiddle quantization and rounding order of
the general four-step FFT. Only the lane layout changes. The 4 x 16 array
has no inactive lanes. Scratch is a single 256-byte transpose tile.
"""

from __future__ import annotations

import struct

import ceva_asm as ca
import dsp_kernels as kern

TABLE = kern.CLEAN_DMEM_TBL_BASE
TILE = kern.CLEAN_FFT_SCRATCH_A


def build_table() -> bytes:
    """Two broadcast W4, four W64 rows and three packed final-stage vectors."""
    pack = kern._pack_tw
    words = [pack(k, 4, True) for k in range(2) for _ in range(16)]
    words.extend(pack(r * c, 64) for r in range(4) for c in range(16))
    for size, first in ((8, 0), (16, 0), (16, 4)):
        words.extend(pack(g, size, size == 16) for g in range(first, first + 4) for _ in range(4))
    return struct.pack("<144I", *words)


def _fft4(asm: ca.CevaAsm) -> None:
    """First two DIT stages on v0..3. v8 and v9 hold Q14 W4."""
    asm.vaddsub16(0, 2, 4, 5)
    asm.vaddsub16(1, 3, 6, 7)
    asm.nop(2)
    asm.pkt(ca.enc_va_vmpyxp_conj(6, 8, 6), ca.enc_vb_vshiftw(4, 0, 4))
    asm.pkt(ca.enc_va_vmpyxp_conj(7, 9, 7), ca.enc_vb_vshiftw(5, 0, 5))
    asm.nop(3)
    asm.vaddsub16(4, 6, 0, 2)
    asm.vaddsub16(5, 7, 1, 3)
    asm.nop(2)


def _collect(asm: ca.CevaAsm, rows: tuple[int, ...], dest: tuple[int, ...]) -> None:
    """Form four vectors from paired half vectors, crossing the two VUs."""
    asm.mov32_r(TILE, "r1")
    asm.mov32_r(TILE, "r2")
    asm.mov32_r(TILE + 64, "r3")
    for i in range(4):
        asm.vtransdw(*rows, 2 * i, 8 + (i & 2), 9 + (i & 2), i & 1)
    asm.nop(2)
    for reg in range(8, 12):
        asm.vstdw(reg, 1, mode="s0")
    asm.nop(3)
    # Each strip contains two 8-word halves. Select offsets 0,32,128,160.
    for i, reg in enumerate(dest):
        mode = "s2" if i == 1 else "s1"
        asm.pkt(ca.enc_vlddw(2, reg, unit=0, vu=0, mode=mode), ca.enc_vlddw(3, reg, unit=1, vu=1, mode=mode))


def emit_call(asm: ca.CevaAsm, input_acc: int, output_addr: int) -> None:
    asm.mov_d_to_r(0, input_acc)
    asm.mov32_r(output_addr, "r4")
    asm.call_label("sub_q3_fft64")
    asm.nop(2)


def emit(asm: ca.CevaAsm) -> None:
    """r0 points to 64 complex int16 samples and r4 to 64 FFT bins."""
    asm.label("sub_q3_fft64")
    asm.vlbf(1, "vps0")
    asm.vlbf(3, "vmsn0")
    asm.vmovi(-1, 0)
    asm.mov32_r(TABLE, "r5")
    asm.mov32_r(64, "s0")
    asm.mov32_r(32, "s1")
    asm.mov32_r(96, "s2")
    for i, w in enumerate((8, 9)):
        asm.pkt(ca.enc_vlddw(5, w, mode="s0"), ca.enc_vlddw(0, i, mode="s0", unit=1))
    asm.vlddw(0, 2, mode="s0")
    asm.vlddw(0, 3, mode="s0")
    _fft4(asm)
    asm.mov32_r(TABLE, "r6")
    for i in range(4):
        asm.vlddw(5, 8 + i, mode="s0")
    for i in range(4):
        asm.vmpyxp_conj(i, i + 8, i)
    asm.nop(1)

    # Input c = p + 4g. For each g, lanes contain p = 0,2,1,3 and r = 0..3.
    _collect(asm, (0, 1, 2, 3), (0, 2, 1, 3))
    asm.vlddw(6, 8, mode="s0")
    asm.vlddw(6, 9, mode="s0")
    _fft4(asm)

    # First exchange frequency g with r inside each VU. The second transpose
    # puts the four g bins in order with the four original r bins adjacent.
    for i in range(4):
        asm.vtransdw(0, 2, 1, 3, 2 * i, 4 + 2 * (i & 1), 5 + 2 * (i & 1), i >> 1)
    _collect(asm, (4, 5, 6, 7), (0, 1, 2, 3))
    # Rows now hold p = 0,1,2,3. Finish the 16-point pass with W8 and W16.
    for reg in (8, 9, 10):
        asm.vlddw(5, reg, mode="s0")
    asm.vmpyxp_conj(2, 8, 2)
    asm.vmpyxp_conj(3, 8, 3)
    asm.nop(3)
    asm.vaddsub16(0, 2, 4, 5)
    asm.vaddsub16(1, 3, 6, 7)
    asm.nop(2)
    asm.pkt(ca.enc_va_vmpyxp_conj(6, 9, 6), ca.enc_vb_vshiftw(4, 0, 4))
    asm.pkt(ca.enc_va_vmpyxp_conj(7, 10, 7), ca.enc_vb_vshiftw(5, 0, 5))
    asm.nop(3)
    asm.vaddsub16(4, 6, 0, 2)
    asm.vaddsub16(5, 7, 1, 3)
    asm.nop(2)
    for i in range(4):
        asm.vstdw(i, 4, mode="s0")
    asm.ret()
    asm.nop(2)
