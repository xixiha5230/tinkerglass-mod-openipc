# SPDX-License-Identifier: GPL-3.0-or-later
"""Prepare the LDPC inputs and emit the on-DSP self-test descrambler and FCS check."""

from __future__ import annotations

import ceva_asm as ca

from . import layout, ldpc_fast, window


def emit_prepare_columns(asm: ca.CevaAsm, z: int) -> None:
    """Load a5 LLRs from r0 into the two cyclic LQ copies at r1 and r2.

    Leave r0 at the first unconsumed LLR. r3 points at a +31 (shortened
    systematic bit) or zero (punctured parity bit) vector. Preserve a6..15.
    """
    p = f"sub_n3_phy_feed_{z}"
    vectors = (z + 15) // 16
    asm.label(p)
    asm.mov32_r(64, "s0")
    asm.mov32_r((z % 16) * 4, "s1")
    asm.mov32_r(ldpc_fast.EXT_BYTES - (vectors - 1) * 64, "s2")
    asm.mov32_d(0, 0)
    asm.mov32_d(z, 1)
    asm.nop(5)

    # Every supported half contains at least one full column.
    asm.label(p + "_count")
    asm.sub(5, 1, 2)
    asm.nop(5)
    window._branch_negative(asm, 2, p + "_copy")
    asm.mov_a_to_a(5, 2)
    asm.add_imm(0, 1, 0)
    asm.nop(5)
    asm.br(p + "_count")
    asm.nop(2)

    asm.label(p + "_copy")
    asm.mov32_d(12, 3)
    asm.sub_imm(0, 1, 4)
    asm.nop(5)
    asm.sub(3, 0, 3)
    asm.nop(3)
    asm.mov_lci0(4)
    asm.nop(3)
    asm.bkrep(p + "_full")
    for i in range(vectors):
        asm.vlddw(0, i, mode="s1" if i == vectors - 1 else "s0")
    for dest in (1, 2):
        for i in range(vectors):
            if dest == 2 and i == vectors - 1:
                asm.label(p + "_full")
            asm.vstdw(i, dest, mode="s2" if i == vectors - 1 else "s0")
    asm.nop(2)
    window._branch_zero(asm, 3, p + "_done")

    # Clear the partial column and every absent column including the
    # duplicate. Only replace real received bits in the first one.
    asm.adds_r(1, 0, 4)
    asm.vlddw(3, 0)
    asm.sub_imm(3, 1, 3)
    asm.nop(7)
    asm.mov_lci0(3)
    asm.nop(3)
    asm.bkrep(p + "_padding")
    for i in range(ldpc_fast.EXT_BYTES // 64):
        if i == ldpc_fast.EXT_BYTES // 64 - 1:
            asm.label(p + "_padding")
        asm.vstdw(0, 4, mode="s0")
    asm.nop(2)
    asm.shift(5, -4, 0, logical=True)
    asm.mov32_d(15, 1)
    asm.nop(5)
    asm.band(1, 5)
    window._branch_zero(asm, 0, p + "_tail")
    asm.sub_imm(0, 1, 0)
    asm.nop(7)
    asm.mov_lci0(0)
    asm.nop(3)
    asm.bkrep(p + "_vectors")
    asm.vlddw(0, 1, mode="s0")
    asm.nop(3)
    asm.vstdw(1, 1, mode="s0")
    asm.label(p + "_vectors")
    asm.vstdw(1, 2, mode="s0")
    asm.nop(2)
    asm.label(p + "_tail")
    window._branch_zero(asm, 5, p + "_done")
    asm.sub_imm(5, 1, 5)
    asm.nop(7)
    asm.mov_lci0(5)
    asm.nop(3)
    asm.bkrep(p + "_end")
    asm.ldw(0, 1, post_inc=True)
    asm.nop(5)
    asm.stw(1, 1, post_inc=True)
    asm.label(p + "_end")
    asm.stw(1, 2, post_inc=True)
    asm.nop(2)
    asm.label(p + "_done")
    asm.ret()
    asm.nop(2)


def emit_feed_word(asm: ca.CevaAsm, z: int) -> None:
    """Feed one rate-1/2 codeword, keeping all cursors private to OP34."""
    p = f"n3phy_feed_{z}"
    asm.label(p)
    layout.emit_load_state(asm, layout.ST_CW, 3)
    layout.emit_load_state(asm, layout.ST_INFO, 5)
    layout.emit_load_state(asm, layout.ST_FOLLOW, 6)
    layout.emit_load_state(asm, layout.ST_SHR_EXTRA, 1)
    layout.emit_load_state(asm, layout.ST_OTHER_EXTRA, 2)
    layout.emit_load_state(asm, layout.ST_REPEATED, 4)
    # Each remainder applies to the first r words. a5 = information bits,
    # a6 = received parity plus appended systematic repetitions.
    asm.sub(3, 1, 1)
    asm.sub(3, 2, 2)
    asm.nop(5)
    asm.shift(1, -31, 1)
    asm.shift(2, -31, 2)
    asm.nop(5)
    asm.add(5, 1, 5)
    window._branch_zero(asm, 4, p + "_puncture")
    asm.sub(6, 2, 6)
    asm.br(p + "_counts")
    asm.nop(2)
    asm.label(p + "_puncture")
    asm.add(6, 2, 6)
    asm.label(p + "_counts")
    asm.nop(5)
    layout.emit_load_state(asm, layout.ST_LLR_PTR, 10)
    layout.emit_load_state(asm, layout.ST_DECODE_PTR, 9)
    asm.shift(5, 2, 1, logical=True)
    asm.shift(6, 2, 2, logical=True)
    asm.nop(5)
    asm.add(9, 1, 3)
    asm.add(10, 1, 8)
    asm.nop(5)
    asm.add(8, 2, 4)
    layout.emit_store_state(asm, layout.ST_DECODE_PTR, 3)
    layout.emit_store_state(asm, layout.ST_LLR_PTR, 4)

    # a7 = number of parity bits. When the codeword is repeated, add
    # the extra observations to its prefix before populating either copy.
    asm.mov32_d(12 * z, 7)
    asm.nop(5)
    asm.sub(7, 6, 0)
    asm.nop(5)
    window._branch_negative(asm, 0, p + "_repeat")
    asm.mov_a_to_a(7, 6)
    asm.br(p + "_load")
    asm.nop(2)
    asm.label(p + "_repeat")
    asm.mov32_d(12 * z * 4, 1)
    asm.sub(6, 7, 0)
    asm.nop(5)
    asm.add(8, 1, 1)
    asm.sub_imm(0, 1, 0)
    asm.mov_d_to_r(0, 10)
    asm.mov_d_to_r(2, 10)
    asm.nop(5)
    asm.mov_d_to_r(1, 1)
    asm.mov_lci0(0)
    asm.nop(3)
    asm.bkrep(p + "_repeat_end")
    asm.ldw(0, 1, post_inc=True)
    asm.ldw(1, 2, post_inc=True)
    asm.nop(5)
    asm.add(1, 2, 1)
    asm.nop(5)
    asm.label(p + "_repeat_end")
    asm.stw(1, 2, post_inc=True)
    asm.nop(2)

    asm.label(p + "_load")
    asm.mov_d_to_r(0, 10)
    for info in (True, False):
        dest = ldpc_fast.N3F_LQ + (0 if info else 12 * ldpc_fast.EXT_BYTES)
        asm.mov32_r(dest, "r1")
        asm.mov32_r(dest + z * 4, "r2")
        asm.mov32_r(ldpc_fast.base.N3_CONST_VEC31 if info else ldpc_fast.base.N3_CONST_VEC0, "r3")
        if not info:
            asm.mov_a_to_a(5, 7)
        asm.nop(5)
        asm.call_label(f"sub_n3_phy_feed_{z}")
        asm.nop(2)

    asm.mov32_r(layout.RPC_MBOX_A0_ADDR, "r4")
    asm.mov32_d(ldpc_fast.N3F_LQ, 0)
    asm.mov32_d(0, 2)
    asm.mov32_d(30, 3)
    asm.nop(5)
    for reg in (0, 9, 2, 3):
        asm.stw(reg, 4, post_inc=True)
    asm.nop(2)
    asm.br(f"sub_n3_phy_ldpc_{z}_entry")
    asm.nop(2)


def emit_descramble_init(asm: ca.CevaAsm) -> None:
    """Recover the seven-bit scrambler seed from the SERVICE bits."""
    asm.label("sub_n3_phy_descramble_init")
    for reg in range(3, 10):
        asm.ldw(0, reg, post_inc=True)
    asm.nop(5)
    # x0=b2^b6, x1=b1^b5, x2=b0^b4, x3=x0^b3, x4=x1^b2,
    # x5=x2^b1, x6=x3^b0.
    asm.mov_a_to_a(10, 5)
    asm.mov_a_to_a(11, 4)
    asm.mov_a_to_a(12, 3)
    asm.nop(5)
    asm.bxor(9, 10)
    asm.bxor(8, 11)
    asm.bxor(7, 12)
    asm.nop(5)
    asm.mov_a_to_a(13, 10)
    asm.mov_a_to_a(14, 11)
    asm.mov_a_to_a(15, 12)
    asm.nop(5)
    asm.bxor(6, 13)
    asm.bxor(5, 14)
    asm.bxor(4, 15)
    asm.nop(5)
    asm.mov_a_to_a(0, 13)
    asm.nop(5)
    asm.bxor(3, 0)
    asm.nop(5)

    # Pack x0..x6 into a1.
    asm.mov_a_to_a(1, 10)
    asm.nop(5)
    asm.shift(11, 1, 2, logical=True)
    asm.shift(12, 2, 3, logical=True)
    asm.shift(13, 3, 4, logical=True)
    asm.shift(14, 4, 5, logical=True)
    asm.shift(15, 5, 6, logical=True)
    asm.shift(0, 6, 7, logical=True)
    asm.nop(5)
    asm.bor(2, 1)
    asm.bor(4, 3)
    asm.bor(6, 5)
    asm.nop(5)
    asm.bor(3, 1)
    asm.bor(7, 5)
    asm.nop(5)
    asm.bor(5, 1)
    asm.nop(5)
    layout.emit_store_state(asm, layout.ST_DESC, 1)
    asm.ret()
    asm.nop(2)


def _emit_four_words(asm: ca.CevaAsm) -> None:
    """Pack 128 binary decisions into four words, one transpose per column pair."""
    asm.bkrep("n3phy_word_pack_end")
    # Each 32-bit descrambling mask is followed by the address of the next
    # table row. Walk the four entries while reducing the decision vectors.
    asm.ld2dw(2, 4, mode="none")
    # Load each low/high pair into registers i and i+4, expanding each
    # decision to a 32-bit mask while loading the following vector.
    order = (0, 4, 1, 5, 2, 6, 3, 7)
    asm.vlddw(0, order[0], mode="s0")
    for previous, current in zip(order, order[1:]):
        asm.pkt(ca.enc_vlddw(0, current, mode="s0"), ca.enc_vb_alu("vsub32", 8, previous, previous))
    asm.vsub32(8, order[-1], order[-1])
    asm.mov_d_to_r(2, 5)
    for i in range(8):
        asm.vand(i, 9 if i < 4 else 10, i)
        if i == 3:
            asm.ld2dw(2, 6, mode="none")
    for i in range(4):
        asm.vxor(i, i + 4, i)
    asm.mov_d_to_r(2, 7)
    asm.nop(1)

    # Output lanes 0..3 and 8..11 contain one bit from each of the four
    # words. Combine the columns, then fold the two vector units together.
    pairs = ((4, 5), (6, 7), (11, 12), (13, 14))
    for i, (lo, hi) in enumerate(pairs):
        asm.vtransdw(0, 1, 2, 3, i * 2, lo, hi)
    asm.ld2dw(2, 8, mode="none")
    for lo, hi in pairs:
        asm.vxor(lo, hi, lo)
    asm.vxor(4, 6, 4)
    asm.vxor(11, 13, 11)
    asm.mov_d_to_r(2, 9)
    asm.nop(1)
    asm.vxor(4, 11, 4)
    asm.nop(1)
    asm.ld2dw(2, 10, mode="none")
    asm.vstdw(4, 3)
    asm.nop(3)
    asm.vlddw(4, 5)
    asm.vxor(4, 5, 4)
    asm.mov_d_to_r(2, 11)
    asm.nop(1)
    asm.vstdw(4, 3)
    asm.nop(3)
    asm.ld2dw(3, 12, mode="none")
    asm.ld2dw(5, 14, mode="none")
    asm.nop(3)
    for i in range(4):
        asm.bxor(4 + 2 * i, 12 + i)
    asm.nop(1)
    for i in range(4):
        if i == 3:
            asm.label("n3phy_word_pack_end")
        asm.stw(12 + i, 1, post_inc=True)
    asm.nop(2)
    asm.ret()
    asm.nop(2)


def emit_word_pack(asm: ca.CevaAsm) -> None:
    """Pack hard decisions and advance the descrambler by one or four words."""
    asm.label("sub_n3_phy_descramble_pack")
    layout.emit_load_state(asm, layout.ST_DESC, 2)
    asm.mov32_d(layout.N3_PHY_DESC_TABLE, 0)
    asm.mov32_d(0x7F, 7)
    asm.shift(2, 2, 2, logical=True)
    asm.nop(4)
    asm.add(0, 2, 2)
    asm.nop(3)
    asm.mov_d_to_r(2, 2)
    asm.nop(2)
    # Advance past 16 SERVICE bits before the first 32-bit mask.
    asm.ldw(2, 2, post_inc=False)
    asm.mov32_r(layout.N3_PHY_PACK_WEIGHTS, "r0")
    asm.mov32_r(64, "s0")
    asm.mov32_d(layout.N3_PHY_WORD_DESC, 0)
    asm.vxor(8, 8, 8)
    asm.band(7, 2)
    asm.vlddw(0, 9, mode="s0")
    asm.vlddw(0, 10)
    start = layout.RESIDENT_DECODED
    asm.mov32_r(start + 16 * 4, "r0")
    asm.mov32_r(layout.N3_PHY_RESULT_DMEM + layout.N3_PHY_RESULT_MPDU_OFS, "r1")
    asm.shift(2, 3, 2, logical=True)
    # Reuse the first 96 bytes of the now idle Alamouti scratch.
    offsets = (0, 32, 8)
    for reg, offset in enumerate(offsets, start=3):
        asm.mov32_r(layout.N3_PHY_RECOVER_DMEM + offset, f"r{reg}")
    asm.nop(1)
    asm.add(0, 2, 2)
    layout.emit_load_state(asm, layout.ST_PACK_COUNT, 4)
    asm.mov_d_to_r(2, 2)
    asm.neg(4, 4)
    asm.nop(7)
    asm.mov_lci0(4)
    asm.nop(3)
    _emit_four_words(asm)
    return


def _emit_crc_byte(asm: ca.CevaAsm, byte_acc: int) -> None:
    """Update CRC32 in a2 with one byte in byte_acc."""
    asm.nop(5)
    asm.bxor(byte_acc, 2)
    asm.nop(5)
    asm.mov_a_to_a(5, 2)
    asm.mov32_d(0xFF, 4)
    asm.nop(5)
    asm.band(4, 5)
    asm.shift(2, -8, 6, logical=True)
    asm.nop(5)
    asm.shift(5, 2, 5, logical=True)
    asm.nop(5)
    asm.mov32_d(layout.N3_PHY_CRC_TABLE, 4)
    asm.nop(4)
    asm.add(4, 5, 5)
    asm.nop(5)
    asm.mov_d_to_r(4, 5)
    asm.nop(5)
    asm.ldw(4, 2, post_inc=False)
    asm.nop(5)
    asm.bxor(6, 2)
    asm.nop(5)


def _emit_crc_words(asm: ca.CevaAsm) -> None:
    """Slicing by four. a4 starts at minus the number of payload words."""
    asm.neg(4, 4)
    asm.mov32_d(0x3FC, 9)
    for i in range(4):
        base = layout.N3_PHY_CRC_SLICES + 1024 * i if i < 3 else layout.N3_PHY_CRC_TABLE
        asm.mov32_d(base, 10 + i)
    asm.sub_imm(4, 1, 4)
    asm.nop(7)
    asm.mov_lci0(4)
    asm.nop(3)
    asm.bkrep("n3phy_crc_word_end")
    asm.ldw(0, 1, post_inc=True)
    asm.nop(4)
    asm.bxor(1, 2)
    asm.nop(4)
    for i in range(4):
        asm.shift(2, 2 - 8 * i, 3 + i, logical=True)
    asm.nop(1)
    for i in range(4):
        asm.band(9, 3 + i)
    asm.nop(1)
    for i in range(4):
        asm.add(10 + i, 3 + i, 3 + i)
    for i in range(4):
        asm.mov_d_to_r(i + 1, 3 + i)
    for i in range(4):
        asm.ldw(i + 1, 2 + i, post_inc=False)
    asm.nop(2)
    asm.bxor(3, 2)
    asm.nop(1)
    asm.bxor(5, 4)
    asm.nop(4)
    asm.label("n3phy_crc_word_end")
    asm.bxor(4, 2)
    asm.nop(4)


def emit_crc32_leaf(asm: ca.CevaAsm) -> None:
    """Return calculated FCS in a0 and unaligned supplied FCS in a3."""
    asm.label("sub_n3_phy_crc32")
    layout.emit_load_state(asm, layout.ST_CRC_COUNT, 4)
    asm.mov32_d(0xFFFFFFFF, 2)
    asm.nop(4)

    def next_byte(index: int) -> None:
        if index:
            asm.shift(1, -8 * index, 3, logical=True)
        else:
            asm.mov_a_to_a(3, 1)
        asm.mov32_d(0xFF, 4)
        asm.nop(5)
        asm.band(4, 3)
        _emit_crc_byte(asm, 3)

    _emit_crc_words(asm)

    # A nonzero byte remainder places the supplied FCS across two words.
    # Merge only the FCS bytes, ignoring the padding of the final store.
    asm.ldw(0, 1, post_inc=True)
    layout.emit_load_state(asm, layout.ST_LENGTH, 7)
    asm.mov32_d(3, 4)
    asm.nop(5)
    asm.band(4, 7)
    asm.mov_a_to_a(3, 1)
    asm.nop(5)
    window._branch_zero(asm, 7, "n3phy_crc_done")
    asm.ldw(0, 8, post_inc=False)
    next_byte(0)
    asm.cmp_eq_imm4(7, 1, pr=0)
    asm.nop(2)
    asm.br("n3phy_crc_tail1", cc="pr0")
    asm.nop(2)
    next_byte(1)
    asm.cmp_eq_imm4(7, 2, pr=0)
    asm.nop(2)
    asm.br("n3phy_crc_tail2", cc="pr0")
    asm.nop(2)
    next_byte(2)
    asm.shift(1, -24, 3, logical=True)
    asm.shift(8, 8, 8, logical=True)
    asm.br("n3phy_crc_merge")
    asm.nop(2)
    asm.label("n3phy_crc_tail1")
    asm.shift(1, -8, 3, logical=True)
    asm.shift(8, 24, 8, logical=True)
    asm.br("n3phy_crc_merge")
    asm.nop(2)
    asm.label("n3phy_crc_tail2")
    asm.shift(1, -16, 3, logical=True)
    asm.shift(8, 16, 8, logical=True)
    asm.label("n3phy_crc_merge")
    asm.nop(5)
    asm.bor(8, 3)
    asm.label("n3phy_crc_done")
    asm.mov32_d(0xFFFFFFFF, 4)
    asm.nop(5)
    asm.bxor(4, 2)
    asm.nop(5)
    asm.mov_a_to_a(0, 2)
    asm.nop(5)
    asm.ret()
    asm.nop(2)
