# SPDX-License-Identifier: GPL-3.0-or-later
"""OP34 to A55 export. Never publish a demapped packet as a valid MPDU."""

from __future__ import annotations

import ceva_asm as ca

from . import ingest, layout, scan
from . import resident as rx

DEMAPPED = 4
VECTORS = (layout.N3_PHY_SOFT_LANES + 127) // 128
# Reserved only after the last symbol pair. The next packet can reuse this
# region while M7 still holds the preceding packet in the decoded-bit area.
PRIVATE = 0x30000
OUTBOX = 0x60000
assert VECTORS == 160 and PRIVATE + VECTORS * 64 <= rx.LOW
assert layout.N3_PHY_SOFT_END + 7 * 64 <= OUTBOX
assert OUTBOX + VECTORS * 64 <= layout.N3_PHY_STATE_DMEM


def pack(a: ca.CevaAsm) -> None:
    # The cold self-test must still check the complete local LDPC and FCS.
    rx._load(a, scan.RPC_MBOX_CMD_ADDR, 4)
    rx._zero(a, 4, "soft_self_test")
    rx._load(a, layout.N3_PHY_STATE_DMEM + layout.ST_SOFT_POS, 4)
    a.mov_d_to_r(0, 4)
    a.mov32_r(64, "s0")
    a.mov32_d(layout.N3_PHY_SOFT_DMEM + 4, 5)
    ingest._set_vconst(a, 0, 14)
    a.sub(4, 5, 4)
    # 208 metrics per pair, so the last group needs 0..7 zero vectors.
    for _ in range(7):
        a.vstdw(14, 0, mode="s0")
    a.shift(4, -9, 4, logical=True)
    a.mov32_r(layout.N3_PHY_SOFT_DMEM, "r0")
    a.mov32_r(PRIVATE, "r1")
    ingest._set_vconst(a, 2, 12)
    ingest._set_vconst(a, 15, 13)
    a.vmovi(-31, 0)
    a.vmovi(-2, 1)
    a.vmovi(4, 2)
    a.mov_lci0(4)
    a.nop(3)
    a.bkrep("soft_pack_end")
    for i in range(8):
        a.vlddw(0, i, mode="s0")
    # Signed round-to-nearest, ties away from zero. The demapper clamps
    # [-24,24] so each result fits in one signed nibble. One vector holds
    # 16 columns of eight LLRs each, in transmission order down the rows.
    for first in (0, 4):
        for i in range(4):
            a.vshift(first + i, 0, 8 + i)
        for i in range(first, first + 4):
            a.vadd32(i, 12, i)
        for i in range(4):
            a.vadd32(first + i, 8 + i, first + i)
        for i in range(first, first + 4):
            a.vshift(i, 1, i)
        for i in range(first, first + 4):
            a.vand(i, 13, i)
    a.vmovi(8, 3)
    for i in (1, 3, 5, 7):
        a.vshift(i, 2, i, logical=True)
    for i in (0, 2, 4, 6):
        a.vxor(i, i + 1, i)
    a.vshift(2, 3, 2, logical=True)
    a.vshift(6, 3, 6, logical=True)
    a.vmovi(16, 3)
    a.vxor(0, 2, 0)
    a.vxor(4, 6, 4)
    a.nop(2)
    a.vshift(4, 3, 4, logical=True)
    a.nop(2)
    a.vxor(0, 4, 0)
    a.nop(2)
    a.label("soft_pack_end")
    a.vstdw(0, 1, mode="s0")
    a.nop(2)
    layout.emit_result_from_state(a, layout.RS_LENGTH, layout.ST_LENGTH)
    layout.emit_result_from_state(a, layout.RS_SYMBOLS, layout.ST_SYMBOL)
    layout.emit_store_result_const(a, layout.RS_STATUS, DEMAPPED)
    rx._go(a, "n3phy_publish")
    a.label("soft_self_test")


def commit(a: ca.CevaAsm) -> None:
    # Called only after the previous ACK, before DONE. The M7 forwards
    # only the validated length and never exposes the unused private tail.
    a.mov32_r(PRIVATE, "r0")
    a.mov32_r(OUTBOX, "r1")
    a.mov32_r(64, "s0")
    a.mov32_d(VECTORS // 8 - 1, 3)
    a.nop(7)
    a.mov_lci0(3)
    a.nop(3)
    a.bkrep("soft_commit_end")
    for i in range(8):
        a.vlddw(0, i, mode="s0")
    for i in range(8):
        if i == 7:
            a.label("soft_commit_end")
        a.vstdw(i, 1, mode="s0")
    a.nop(2)
