# SPDX-License-Identifier: GPL-3.0-or-later
"""Resident HT20 snapshots for the two projections of four RX paths.

The existing Q3 acquisition word and detail bit remain in place. Each
halfword also holds signed five-bit U (sum, bits 15:11) and V (difference,
bits 10:6). Correlation and acquisition see U only. The payload sees both.

Only OP34 consumes a private V buffer. The join tail is unused after the
bounded suffix and tile. LDPC work is dead until the last symbol pair has
been processed. At that point the decoder may overwrite V.
"""

from __future__ import annotations

import ceva_asm as ca

from . import demap, fft, ingest, layout, ldpc_fast, phy, rate, scan, window
from . import resident as rx

IQ_V = 0x2FD00
PILOTS_V = layout.N3_PHY_PILOT_EXPECT_DMEM + 64
BANKS = (rx.LOW, rx.HIGH)
MRC_BIT = 20
assert window.JOIN_DMEM + (window.HISTORY + window.N3_Q3_FRAME_MAX_BLOCK) * 4 <= IQ_V
assert IQ_V + 656 * 4 >= ldpc_fast.N3F_WORK
assert IQ_V + rx.BANK * 4 <= rx.LOW
assert demap.MRC_RX1 + 1024 <= rate.MRC_TRANS
assert rate.MRC_TRANS + rate.COLUMNS * 64 <= scan.N3_Q3_SCAN_CORR_DMEM
assert PILOTS_V + 64 <= layout.N3_PHY_RECOVER_DMEM
assert rx.LOW + 2 * rx.BANK <= layout.N3_PHY_SOFT_DMEM
assert rx.HIGH + 2 * rx.BANK <= rx.META


def _repeat(a: ca.CevaAsm, count: int, end: str) -> None:
    assert count > 1
    a.mov32_d(count - 1, 3)
    a.nop(7)
    a.mov_lci0(3)
    a.nop(3)
    a.bkrep(end)


def guard(a: ca.CevaAsm, stage: int) -> None:
    """Check the sequencer before a short loop can corrupt another tile."""
    end = f"mrc_guard_{stage}_end"
    done = f"mrc_guard_{stage}_done"
    a.mov32_d(3, 12)
    a.mov32_d(0, 13)
    a.nop(7)
    a.mov_lci0(12)
    a.nop(3)
    a.bkrep(end)
    a.add_imm(13, 1, 13)
    a.nop(4)
    a.label(end)
    a.nop(3)
    a.sub_imm(13, 4, 13)
    a.nop(5)
    rx._zero(a, 13, done)
    rx._set(a, rx.A4, 0x4D520000 + stage)
    rx._go(a, "rx_bad_kernel")
    a.label(done)


def pack_tile(a: ca.CevaAsm) -> None:
    """Pack two projections without changing the low six Q3 search bits.

    The clamp logic is shared with Q4. Bias by 16 and use a limit of 31
    to compute clip((x + 64) >> 7, -16, 15) without halfword overflow.
    r5 and r6 carry the completion record and actual sample count.
    """
    a.label("mrc_pack_tile")
    a.mov32_r(rate.CONTIG, 0)
    a.mov32_r(rate.MRC_TRANS, 1)
    a.mov32_r(rate.TRANS, 2)
    a.mov32_r(rate.TRANS, 3)
    a.mov32_r(64, "s0")
    for r, value in (
        (8, 0x00210021),
        (9, 0x001F001F),
        (13, 0x00100010),
        (14, 63),
        (12, ingest.N3_Q3_DETAIL_FLAG | (1 << MRC_BIT)),
    ):
        ingest._set_vconst(a, value, r)
    a.vmovi(-6, 0)
    a.vmovi(-1, 1)
    a.vmovi(-15, 2)
    a.vmovi(6, 3)
    # 125 vectors. Re-read the first one for the odd-length prologue.
    # Q3 is preserved verbatim, so the first output is safe to revisit.
    a.mov32_r(0, "s3")
    _repeat(a, 63, "mrc_tile_end")
    for i in range(2):
        mode = "s3" if i == 0 else "s0"
        a.pkt(ca.enc_vlddw(0, i, mode=mode), ca.enc_vlddw(1, i + 2, mode=mode, unit=1))
    a.vlddw(2, 10, mode="s3")
    a.vlddw(2, 11, mode="s0")
    phy.q4_clip(a)
    a.vmovi(11, 1)
    for i in range(4):
        a.vxor(i, 13, i)
    for i in range(4):
        a.vshiftw(i, 1 if i < 2 else 3, i, logical=True)
    a.vmovi(-1, 1)
    for i in range(2):
        a.vand(10 + i, 14, 4 + i)
    for i in range(2):
        a.vxor(i, 2 + i, i)
    for i in range(2):
        a.vxor(4 + i, 12, 4 + i)
    for i in range(2):
        a.vxor(i, 4 + i, i)
    a.nop(2)
    a.vstdw(0, 3, mode="s3")
    a.vstdw(1, 3, mode="s0")
    a.label("mrc_tile_end")
    a.mov32_r(64, "s3")
    a.nop(3)


def _orient(a: ca.CevaAsm, regs) -> None:
    for i in regs:
        a.vxor(i, 11, i)
    for i in regs:
        a.vsub16(i, 11, i)


def unpack(a: ca.CevaAsm, *, header: bool) -> None:
    """Unpack U only for HT-SIG, U and V for the one active OP34 job."""
    end = "mrc_header_end" if header else "mrc_payload_end"
    a.label("mrc_header" if header else "sub_n3_phy_payload")
    phy.q4_output_constants(a)
    a.vmovi(-11, 0)
    a.vmovi(5, 1)
    if not header:
        a.mov32_r(IQ_V, 3)
    scan._begin_unpack(a, end)
    if not header:
        for i in range(4):
            a.vshiftw(i, 1, i + 4, logical=True)
    for i in range(4 if header else 8):
        a.vshiftw(i, 0, i)
    _orient(a, range(4 if header else 8))
    if not header:
        for i in range(4):
            a.vstdw(i + 4, 3, mode="s3" if i == 3 else "s0")
    scan._end_unpack(a, end)


def cache(a: ca.CevaAsm, *, pack: bool, label: str = "mrc_cache_end", samples: int = rx.BANK) -> None:
    """Two queued frames, each with both projections at four bits per axis.

    Use the upper four bits of each signed Q5, midpoint reconstruction and
    the original mirror flag. Pack pairs of vectors into alternate bytes
    of one vector. The final 32 samples are private alignment padding.
    """
    rx._load(a, rx.SLOT_ADDR, 10)
    a.mov_d_to_r(1, 10)
    a.mov32_r(window.N3_Q3_WINDOW_DMEM if pack else layout.N3_PHY_IQ_DMEM, 0)
    a.mov32_r(64, "s0")
    if pack:
        ingest._set_vconst(a, 0xF000F000, 10)
        ingest._set_vconst(a, 0x07800780, 11)
        a.vmovi(1, 0)
        a.vmovi(-8, 1)
        assert 0 < samples <= rx.BANK and samples % 64 == 0
        _repeat(a, samples // 64, label)
        for i in range(4):
            a.vlddw(0, i, mode="s0")
        for i in range(4):
            a.vand(i, 11, i + 4)
        for i in range(4):
            a.vand(i, 10, i)
        for i in range(4):
            a.vshiftw(i + 4, 0, i + 4, logical=True)
        for i in range(4):
            a.vxor(i, i + 4, i)
        for i in (0, 2):
            a.vshiftw(i, 1, i, logical=True)
        a.nop(1)
        for i in (0, 2):
            a.vxor(i, i + 1, i)
        a.nop(2)
        a.vstdw(0, 1, mode="s0")
        a.label(label)
        a.vstdw(2, 1, mode="s0")
    else:
        a.mov32_r(IQ_V, 3)
        phy.q4_output_constants(a)
        ingest._set_vconst(a, 0x00010001, 10)
        a.vmovi(8, 0)
        a.vmovi(4, 1)
        a.vmovi(-12, 2)
        _repeat(a, rx.BANK // 64, "mrc_restore_end")
        for i in (1, 3):
            a.vlddw(1, i, mode="s0")
        for i in (1, 3):
            a.vshiftw(i, 0, i - 1, logical=True)
        a.nop(1)
        for i in range(4):
            a.vshiftw(i, 1, i + 4, logical=True)
        for i in range(8):
            a.vshiftw(i, 2, i)
        for i in range(8):
            a.vadd16(i, i, i)
        for i in range(8):
            a.vadd16(i, 10, i)
        _orient(a, range(8))
        for i in range(4):
            a.vstdw(i, 0, mode="s0")
            if i == 3:
                a.label("mrc_restore_end")
            a.vstdw(i + 4, 3, mode="s0")
    a.nop(3)


def _fft_ltfs(a: ca.CevaAsm, base: int) -> None:
    for at, dest in ((656, layout.N3_PHY_FFT0_DMEM), (736, layout.N3_PHY_FFT1_DMEM)):
        a.mov32_d(base + at * 4, 10)
        a.nop(5)
        fft.emit_call(a, 10, dest)


def start_ltfs(a: ca.CevaAsm) -> None:
    # The split/smoothing path makes leaf calls, so loop over it using
    # one private word instead of nesting a second hardware call.
    rx._set(a, layout.N3_PHY_STATE_DMEM + layout.ST_WORK0, 1)
    _fft_ltfs(a, IQ_V)
    rx._go(a, "mrc_ltf_split")
    a.label("mrc_primary_ltfs")
    _fft_ltfs(a, layout.N3_PHY_IQ_DMEM)
    a.label("mrc_ltf_split")


def finish_ltfs(a: ca.CevaAsm) -> None:
    """Build the four pilot signs by vector sums/differences of the gains."""
    # The pilot columns for phase k are +sum,+diff,-sum,-diff.
    # Stage all four sign combinations in the otherwise idle metric arrays.
    a.mov32_r(64, "s0")
    for r, base in enumerate((layout.N3_PHY_H0_DMEM, layout.N3_PHY_H1_DMEM)):
        a.mov32_r(base, r)
    for i in range(4):
        a.mov32_r(layout.N3_PHY_RECOVER_DMEM + i * 256, i + 2)
    a.vxor(8, 8, 8)
    for i in range(4):
        a.pkt(ca.enc_vlddw(0, i, mode="s0"), ca.enc_vlddw(1, 4 + i, mode="s0", unit=1))
    for i in range(4):
        a.vaddsub16(i, 4 + i, i, 4 + i)
    for i in range(4):
        a.vsub16(8, i, 9 + i)
    for i in range(4):
        a.vstdw(i, 2, mode="s0")
        a.vstdw(4 + i, 3, mode="s0")
        a.vstdw(9 + i, 4, mode="s0")
    for i in range(4):
        a.vsub16(8, 4 + i, 9 + i)
    for i in range(4):
        a.vstdw(9 + i, 5, mode="s0")
    a.mov32_r(layout.N3_PHY_PILOT_EXPECT_DMEM, 7)
    for phase in range(4):
        for i, tone in enumerate(layout.PILOT_BINS):
            base = layout.N3_PHY_RECOVER_DMEM + 256 * ((phase + i) % 4)
            a.mov32_r(base + 4 * tone, i)
        for i in range(4):
            a.ldw(i, i, post_inc=False)
        a.nop(2)
        for i in range(4):
            a.stw(i, 7, post_inc=True)

    flag = layout.N3_PHY_STATE_DMEM + layout.ST_WORK0
    rx._load(a, flag, 4)
    rx._zero(a, 4, "mrc_ltf_done")
    rx._set(a, flag, 0)
    a.mov32_r(layout.N3_PHY_H0_DMEM, 0)
    a.mov32_r(demap.MRC_RX1, 1)
    a.mov32_r(layout.N3_PHY_PILOT_EXPECT_DMEM, 2)
    a.mov32_r(PILOTS_V, 3)
    a.nop(2)
    for i in range(8):
        a.vlddw(0, i, mode="s0")
    a.vlddw(2, 8)
    for i in range(8):
        a.vstdw(i, 1, mode="s0")
    a.vstdw(8, 3)
    rx._go(a, "mrc_primary_ltfs")
    a.label("mrc_ltf_done")


def other_fft(addr: int) -> int:
    assert addr in (layout.N3_PHY_PAIR0_DMEM, layout.N3_PHY_PAIR1_DMEM)
    return demap.MRC_RX1 + addr - layout.N3_PHY_H0_DMEM


def symbol_fft(a: ca.CevaAsm, addr: int) -> None:
    # The FFT leaf preserves a10 (sample pointer).
    a.mov32_d(IQ_V - layout.N3_PHY_IQ_DMEM, 11)
    a.nop(5)
    a.add(10, 11, 10)
    a.nop(5)
    fft.emit_call(a, 10, other_fft(addr))


def pressure(a: ca.CevaAsm) -> None:
    """Limit work on a failing word when a later frame is waiting.

    This runs on a failed syndrome only. Short control words retain their
    original limit. A rejected word follows the normal rejection path.
    """
    layout.emit_load_state(a, layout.ST_Z54, 4)
    rx._zero(a, 4, "mrc_long_retry")
    rx._go(a, "mrc_keep_retry")
    a.label("mrc_long_retry")
    rx._load(a, rx.CACHED, 4)
    rx._load(a, rx.HELD, 5)
    a.bor(4, 5)
    a.nop(5)
    rx._zero(a, 5, "mrc_keep_retry")
    rx._load(a, ldpc_fast.N3F_HEADER + 4, 4)
    a.sub_imm(4, 5, 5)
    a.nop(5)
    rx._negative(a, 5, "mrc_keep_retry")
    layout.emit_load_state(a, layout.ST_CW, 3)
    rx._go(a, "n3phy_ldpc_failed")
    a.label("mrc_keep_retry")
