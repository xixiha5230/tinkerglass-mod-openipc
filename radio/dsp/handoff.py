# SPDX-License-Identifier: GPL-3.0-or-later
"""OP34 to A55 export. Never publish a demapped packet as a valid MPDU."""

from __future__ import annotations

import ceva_asm as ca

from . import ingest, layout, scan
from . import resident as rx
from .dma import DDMA_WRITE, USB_PAYLOAD

# 4 identified the retired local-DMEM handoff. Only status 6 transfers
# ownership of the externally staged HT20 soft decisions to the M7.
DEMAPPED = 4
STAGED = 6
VECTORS = (layout.N3_PHY_SOFT_LANES + 127) // 128
# Reused only after DDMA finishes. The M7 can still be sending the
# preceding packet while OP34 packs into this private buffer.
PRIVATE = 0x30000
MAX_SYMBOLS = layout.N3_PHY_SOFT_LANES // 104
assert MAX_SYMBOLS == 196 and VECTORS == 160 and PRIVATE + VECTORS * 64 <= rx.LOW
assert layout.N3_PHY_SOFT_END + 7 * 64 <= layout.N3_PHY_STATE_DMEM
assert USB_PAYLOAD == ingest.N3_Q3_RING_BASE + 0x8B000 + 64
assert USB_PAYLOAD - 64 >= ingest.N3_Q3_RING_BASE + ingest.N3_Q3_RING_BYTES + 4096
assert USB_PAYLOAD + VECTORS * 64 <= 0x73310000 and USB_PAYLOAD % 64 == 0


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
    status = DEMAPPED if getattr(a, "q3_wide", False) else STAGED
    layout.emit_store_result_const(a, layout.RS_STATUS, status)
    rx._go(a, "n3phy_publish")
    a.label("soft_self_test")


def commit(a: ca.CevaAsm) -> None:
    """At rx_commit the input DDMA and the prior USB transfer are complete."""
    # Reuse the split DDMA routine with a fixed external address, private
    # source and byte count. It ORs a2 into the control word, so setting
    # the direction here saves a second copy of the routine in HT20 PMEM.
    # The M7 validates the symbol count before sending the used prefix.
    a.mov32_d(USB_PAYLOAD, 0)
    a.mov32_d(PRIVATE, 1)
    a.mov32_d(DDMA_WRITE | (VECTORS * 64), 2)
    a.nop(5)
    a.call_label("sub_ddma_in")
    a.nop(2)
    a.call_label("sub_ddma_in_poll")
    a.nop(2)
    rx._zero(a, 3, "rx_no_dma")


def verify(words: list[int], labels: dict[str, int]) -> None:
    """Verify DDMA destination, length, and publication ordering."""
    import ceva_sim

    sim = ceva_sim.CevaSim(words, base_addr=0x2C0, strict_timing=True)
    sim.modg = 0x1B
    sim.sc[31] = 0x7EFFC
    sim.write_u32(rx.P + layout.RS_STATUS, STAGED)
    sim.write_u32(rx.PENDING, 2)
    sim.write_u32(rx.ACK, 1)
    sim.write_u32(rx.DONE, 1)
    sim.run(labels["rx_publish"], stop_at={labels["rx_schedule"]}, max_packets=1000)
    assert not sim.hazards and sim.pkt < 1000
    assert sim.cpm[0x1C] == USB_PAYLOAD and sim.cpm[0x20] == PRIVATE
    assert sim.cpm[0x24] == 0x5C000000 | (64 * VECTORS)
    assert sim.read_u32(rx.OUTBOX + layout.RS_STATUS) == STAGED
    assert sim.read_u32(rx.DONE) == 2 and sim.read_u32(rx.PENDING) == 0

    # The previous payload stays leased to USB until ACK. Leave the
    # next transfer busy through the poll limit and check that the DSP
    # exits without publishing the unfinished result.
    sim.cpm.clear()
    sim.write_u32(rx.PENDING, 3)
    sim.write_u32(rx.TX_READY, 1)
    sim.run(labels["rx_publish"], stop_at={labels["rx_idle"]}, max_packets=sim.pkt + 1500)
    assert 0x24 not in sim.cpm and sim.read_u32(rx.DONE) == 2
    sim.write_u32(rx.ACK, 2)
    poll = labels["sub_ddma_in_poll"]
    sim.run(labels["rx_publish"], stop_at={poll}, max_packets=sim.pkt + 1000)
    sim.cpm[0x24] |= 1 << 29
    sim.run(poll, stop_at={labels["rx_exit"]}, max_packets=sim.pkt + 24 * rx.MAX_DMA_POLLS)
    assert not sim.hazards and sim.read_u32(rx.STATE) == rx.NO_DMA
    assert sim.read_u32(rx.DONE) == 2
