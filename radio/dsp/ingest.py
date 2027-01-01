# SPDX-License-Identifier: GPL-3.0-or-later
"""Clean-room N3 CEVA-XC Q3 ingest kernel.

The RXDFE dump ring stores the active complex int16 word at byte offset zero
of every eight-byte sample.  This kernel uses hardware DDMA to pull one
contiguous block into local DMEM, de-interleaves the active words, performs
the exact saturating Q3 quantizer in vector lanes, and emits one Q3 code byte
per sample in a 32-bit local-DMEM lane.  Keeping the code unpacked avoids a
scalar serial bit packer on the real-time path; the on-chip PHY consumes these
lanes directly.  Canonical 3 B/4-sample serialization remains a boundary-only
operation when data has to leave the DSP.

OP31 arguments:
  a0 = external RXDFE source address (8 B/sample)
  a1 = local DMEM destination for one 32-bit Q3 code per sample
  a2 = sample count (positive multiple of 16, at most 4096)
  a3 = local DMEM result record
  a4 = 0 for direct input. Resident CP may select the 30.72 MS/s FIR
       with STEP (1) or GAP (3), a2 then counts exactly 2000 output samples.

Result record:
  +0x00  samples processed
  +0x04  "S2Q3" completion magic

The handler uses fixed local DMEM scratch windows:
  0x00020000 raw 8 B/sample block       (up to 32 KiB)
  0x00028000 compact 4 B/sample block   (up to 16 KiB) or OP33 local words
Both end at or below 0x2c000, the start of the OP33 join scratch.
"""

from __future__ import annotations

from typing import NamedTuple

import ceva_asm as ca

RPC_MBOX_A0_ADDR = 0x00000108
RPC_MBOX_A1_ADDR = 0x0000010C
RPC_MBOX_A2_ADDR = 0x00000110
RPC_MBOX_A3_ADDR = 0x00000114
RPC_MBOX_A4_ADDR = 0x00000118

OP_N3_Q3_INGEST = 31
N3_Q3_RAW_DMEM = 0x00020000
N3_Q3_COMPACT_DMEM = 0x00028000
N3_Q3_RESULT_MAGIC = 0x33513253  # little-endian "S2Q3"
N3_Q3_MAX_SAMPLES = 4096
N3_Q3_INPUT_ADDR_DMEM = 0x0006F880
N3_Q3_END_PTR = N3_Q3_INPUT_ADDR_DMEM + 4
N3_Q3_EXTRA_BYTES = N3_Q3_END_PTR + 4
N3_Q3_DETAIL_MASK = 0xFFC0FFC0
N3_Q3_DETAIL_BIT = 19
N3_Q3_DETAIL_FLAG = 1 << N3_Q3_DETAIL_BIT
assert not (N3_Q3_DETAIL_MASK & (N3_Q3_DETAIL_FLAG | 63))
assert N3_Q3_COMPACT_DMEM + 4 * N3_Q3_MAX_SAMPLES <= 0x2C000
N3_Q3_RING_BASE = 0x73280000
N3_Q3_RING_BYTES = 0x8A000


class CaptureRing(NamedTuple):
    base: int
    tiles: int

    @property
    def length(self) -> int:
        return self.tiles * 24576

    @property
    def end(self) -> int:
        return self.base + self.length


# Both profiles consume the same 23-tile capture ring.
RING = CaptureRing(N3_Q3_RING_BASE, 23)
assert RING.length == N3_Q3_RING_BYTES


def _emit_reload_a0_a4(asm: ca.CevaAsm) -> None:
    asm.mov32_r(RPC_MBOX_A0_ADDR, "r4")
    asm.nop(2)
    asm.ldw(4, 0, post_inc=True)
    asm.ldw(4, 1, post_inc=True)
    asm.ldw(4, 2, post_inc=True)
    asm.ldw(4, 3, post_inc=True)
    asm.ldw(4, 4, post_inc=False)
    asm.nop(4)


def _set_vconst(asm: ca.CevaAsm, value: int, vreg: str | int) -> None:
    asm.mov32_d(value, 0)
    asm.nop(4)
    asm.vmova_a0_vc0()
    asm.nop(2)
    asm.vfill(0, vreg)


def _emit_tile_quantize(asm: ca.CevaAsm, contiguous: int) -> None:
    """Quantize the 125 vectors of a fixed tile, three vectors in flight."""
    asm.label("sub_n3_rate_quantize")
    asm.mov32_r(contiguous, "r0")
    asm.mov32_r(contiguous, "r4")
    asm.mov_d_to_r(1, 10)
    asm.mov32_r(N3_Q3_COMPACT_DMEM, "r3")
    for i, c in enumerate(
        (0x00010001, 0x00040004, 0x00030003, 7, 0x38, N3_Q3_DETAIL_MASK, N3_Q3_DETAIL_FLAG)
    ):
        _set_vconst(asm, c, i + 9)
    asm.mov32_d(41, 4)
    asm.mov32_r(64, "s0")
    asm.mov32_r(0, "s3")
    asm.vmovi(-7, 0)
    asm.vmovi(-1, 1)
    asm.vmovi(-13, 2)
    asm.vmovi(-15, 3)
    asm.nop(2)
    asm.mov_lci0(4)
    asm.nop(3)
    # The first triple advances only twice. Vector 2 is read and written
    # again by the second triple. 2 + 41*3 advances end exactly at 125.
    modes = ("s0", "s0", "s3")
    asm.bkrep("n3_rate_clip_end")
    groups = range(3)
    for i in groups:
        asm.vlddw(0, i, mode=modes[i])
    for i in groups:
        asm.vshiftw(i, 0, i)
    for i in groups:
        asm.vadd16(i, 9, i)
    for i in groups:
        asm.vshiftw(i, 1, i)
    # Positive and negative corrections are disjoint. Reuse two
    # registers for the difference and its sign in each group.
    for high in (True, False):
        for i in groups:
            if high:
                asm.vsub16(11, i, i + 3)
            else:
                asm.vadd16(i, 10, i + 3)
        for i in groups:
            asm.vshiftw(i + 3, 3, i + 6)
        for i in groups:
            asm.vand(i + 3, i + 6, i + 3)
        for i in groups:
            if high:
                asm.vadd16(i, i + 3, i)
            else:
                asm.vsub16(i, i + 3, i)
    for i in groups:
        asm.pkt(ca.enc_vlddw(4, i + 6, mode=modes[i]), ca.enc_vb_vshift(i, 2, i + 3, logical=True))
    for i in groups:
        asm.vand(i, 12, i)
    for i in groups:
        asm.vand(i + 3, 13, i + 3)
    for i in groups:
        asm.vand(i + 6, 14, i + 6)
    for i in groups:
        asm.vadd32(i, i + 3, i)
    for i in groups:
        asm.vxor(i + 6, 15, i + 6)
    for i in groups:
        asm.pkt(ca.enc_vstdw(i, 1, mode=modes[i]), ca.enc_vb_alu("vxor", i + 6, i, i + 6))
    for i in groups:
        asm.vstdw(i + 6, 3, mode=modes[i])
    asm.label("n3_rate_clip_end")
    asm.mov32_r(64, "s3")
    asm.nop(3)
    asm.label("sub_n3_rate_count")
    _emit_quantized_count(asm)


def _emit_fused_quantize(asm: ca.CevaAsm) -> None:
    """Gather and quantize 16 active words from interleaved DMA."""
    entry = "sub_n3_q3_fused"
    asm.label(entry)
    asm.mov32_r(N3_Q3_RAW_DMEM, "r0")
    asm.mov32_r(N3_Q3_RAW_DMEM + 64, "r2")
    asm.mov_d_to_r(1, 10)
    _set_vconst(asm, 0x00010001, "vi8")
    _set_vconst(asm, 0x00040004, "vi9")
    _set_vconst(asm, 0x00030003, "vi10")
    _set_vconst(asm, 7, "vi11")
    _set_vconst(asm, 0x38, "vo0")
    # Retain the ten high bits of each signed input in a private parallel
    # word. Bits 0..5 contain the unchanged Q3 code, and 16..18 must stay
    # zero because the joined scan sign-extends both low triples at once.
    asm.mov32_r(N3_Q3_COMPACT_DMEM, "r3")
    _set_vconst(asm, N3_Q3_DETAIL_MASK, "vo1")
    _set_vconst(asm, N3_Q3_DETAIL_FLAG, "vo2")
    asm.mov32_r(64, "s0")
    asm.mov32_r(8, "s1")
    asm.mov32_r(96, "s2")
    asm.vmovi(-7, 0)
    asm.vmovi(-1, 1)
    asm.vmovi(-13, 2)
    asm.vmovi(-15, 3)
    # Keep the vector count independent of the sequencer's previous loop.
    # g6 starts at -count/16 and reaches zero after the last 64-byte store.
    asm.mov32_d(0, 4)
    asm.shift(2, -4, 2, logical=True)
    asm.nop(5)
    asm.sub(4, 2, 4)
    asm.nop(5)
    asm.mov_d_to_r(14, 4)
    asm.nop(3)
    asm.label(entry + "_next")
    # Each half reads five views at byte offsets 0,8,16,24,32 within
    # its own 64 bytes. Column 0 of the first four views yields samples
    # 0..3 and column 6 of the last four yields 4..7. Discard columns
    # 1 and 7 (the inactive words). The last load ends at the tile edge.
    for reg in range(5):
        mode = "s2" if reg == 4 else "s1"
        asm.pkt(
            ca.enc_vlddw(0, reg, mode=mode, unit=0, vu=0),
            ca.enc_vlddw(2, reg, mode=mode, unit=1, vu=1),
        )
    asm.adds_r(14, 1, 14)
    asm.vtransdw(0, 1, 2, 3, 0, 5, 6, 0)
    asm.vtransdw(1, 2, 3, 4, 6, 5, 6, 1)
    asm.nop(2)
    # s = ((x >> 7) + 1) >> 1, avoiding signed overflow at +32767.
    asm.vshiftw(5, 0, 0)
    asm.vand(5, 13, 6)
    asm.nop(1)
    asm.vadd16(0, 8, 0)
    asm.vxor(6, 14, 6)
    asm.nop(1)
    asm.vshiftw(0, 1, 0)
    asm.nop(2)
    # Clip via s + min(0, 3-s) - min(0, s+4).
    asm.vsub16(10, 0, 1)
    asm.vadd16(0, 9, 2)
    asm.nop(1)
    asm.vshiftw(1, 3, 3)
    asm.vshiftw(2, 3, 4)
    asm.nop(1)
    asm.vand(1, 3, 1)
    asm.vand(2, 4, 2)
    asm.nop(2)
    asm.vsub16(1, 2, 1)
    asm.nop(2)
    asm.vadd16(0, 1, 0)
    asm.nop(2)
    asm.vshift(0, 2, 1, logical=True)
    asm.vand(0, 11, 0)
    asm.nop(1)
    asm.vand(1, 12, 1)
    asm.nop(2)
    # The masked fields are disjoint. As in the full profile, form their
    # sum. Do not rely on a same-cycle forwarding path to the store.
    asm.vadd32(0, 1, 0)
    asm.nop(3)
    asm.pkt(ca.enc_vstdw(0, 1, mode="s0"), ca.enc_vb_alu("vxor", 0, 6, 6))
    asm.tsts_bit(6, 31)
    asm.nop(2)
    asm.vstdw(6, 3, mode="s0")
    asm.br(entry + "_next", cc="prs0")
    asm.nop(2)

    _emit_quantized_count(asm)


def _emit_quantized_count(asm: ca.CevaAsm) -> None:
    # Report the number of words actually traversed, not the saved request.
    # A short store loop must be visible to CP even if the old last word
    # happens to be a legal Q3 code. r1 is the post-incremented destination.
    asm.mov32_r(N3_Q3_END_PTR, "r0")
    asm.nop(3)
    asm.stw_r(1, 0)
    asm.nop(4)
    asm.ldw(0, 4)
    asm.nop(5)
    asm.sub(4, 10, 4)
    asm.nop(5)
    asm.shift(4, -2, 4, logical=True)
    asm.nop(5)
    asm.mov_d_to_r(6, 4)
    asm.nop(2)
    asm.ret()
    asm.nop(2)


def emit_q3_ingest_handler(
    asm: ca.CevaAsm, *, dma_timeout: str | None = None, diversity: bool = False
) -> None:
    """Emit the fused OP31 ingest stage for the resident receiver."""
    from . import rate

    assert dma_timeout and diversity
    rate.emit_mrc(asm)
    _emit_tile_quantize(asm, rate.CONTIG)
    _emit_fused_quantize(asm)

    asm.label("do_n3_q3_ingest")
    _emit_reload_a0_a4(asm)
    # OP33 uses the source address to discard history across DMA gaps.
    asm.mov32_r(N3_Q3_INPUT_ADDR_DMEM, "r0")
    asm.nop(3)
    asm.stw(0, 0, post_inc=False)

    # Preserve output pointer, count, and result pointer across leaf calls.
    asm.mov_d_to_r(6, 2)
    asm.mov_d_to_r(5, 3)
    asm.nop(2)
    rate.emit_dispatch(asm, dma_timeout=dma_timeout)

    # DDMA the contiguous 8B/sample block into local DMEM.
    asm.mov_a_to_a(10, 1)
    asm.mov_a_to_a(5, 2)
    asm.mov32_d(N3_Q3_RAW_DMEM, 1)
    asm.shift(2, 3, 2, logical=True)
    asm.nop(4)
    asm.call_label("sub_ddma_in")
    asm.nop(2)
    asm.mov_a_to_a(2, 5)
    asm.nop(5)
    asm.call_label("sub_n3_q3_fused")
    asm.nop(2)
    asm.label("n3_q3_publish_ingest")
    asm.mov_r_r(2, 5)
    asm.nop(3)
    asm.stw_r(6, 2, post_inc=True)
    asm.mov32_d(N3_Q3_RESULT_MAGIC, 0)
    asm.nop(4)
    asm.stw(0, 2, post_inc=False)

    asm.mov32_d(0, 0)
    asm.br("cmd_done")
    asm.nop(2)
