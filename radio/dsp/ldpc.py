# SPDX-License-Identifier: GPL-3.0-or-later
"""N3 IEEE 802.11 rate-1/2 LDPC-1944 CEVA-XC task emitter.

This module is deliberately independent of G3 OpenOFDM: it implements the
validated N3 layered normalized min-sum algorithm with 16-wide int32 vector
instructions and scalar circular-buffer moves.
"""

from __future__ import annotations

import re
from pathlib import Path

import ceva_asm as ca

N3_CONST_DMEM = 0x00014000
N3_CONST_LTF_MASK = N3_CONST_DMEM + 0x000
N3_CONST_ONE16 = N3_CONST_DMEM + 0x100
N3_CONST_BASE = N3_CONST_DMEM + 0x200
N3_CONST_VEC127 = N3_CONST_DMEM + 0x800
N3_CONST_VEC_NEG127 = N3_CONST_DMEM + 0x840
N3_CONST_VEC31 = N3_CONST_DMEM + 0x880
N3_CONST_VEC_NEG31 = N3_CONST_DMEM + 0x8C0
N3_CONST_VEC13 = N3_CONST_DMEM + 0x900
N3_CONST_VEC8 = N3_CONST_DMEM + 0x940
N3_CONST_VEC0 = N3_CONST_DMEM + 0x980
N3_CONST_VEC_NEG1 = N3_CONST_DMEM + 0x9C0
N3_CONST_COLID_BASE = N3_CONST_DMEM + 0xC00

N3_LDPC_WORK = 0x00034000
N3_LDPC_HEADER = N3_LDPC_WORK + 0x000
N3_LDPC_LQ = N3_LDPC_WORK + 0x100
N3_LDPC_LR = N3_LDPC_WORK + 0x2500
N3_LDPC_QBUF = N3_LDPC_WORK + 0x1D500
N3_LDPC_LRBUF = N3_LDPC_WORK + 0x1F900
N3_LDPC_CHECK = N3_LDPC_WORK + 0x21D00
N3_LDPC_ALIGNED = N3_LDPC_WORK + 0x24100
N3_LDPC_MIN1 = N3_LDPC_WORK + 0x24280
N3_LDPC_MIN2 = N3_LDPC_WORK + 0x24400
N3_LDPC_MINIDX = N3_LDPC_WORK + 0x24580
N3_LDPC_SIGNS = N3_LDPC_WORK + 0x24700
N3_LDPC_SYNDROME = N3_LDPC_WORK + 0x24880
N3_LDPC_WORK_END = N3_LDPC_WORK + 0x24A00

BLOCK_WORDS = 96
BLOCK_BYTES = BLOCK_WORDS * 4
QC_Z = 81


def load_base_matrix_1944(ldpc_c: Path) -> list[list[int]]:
    return load_base_matrix(ldpc_c, 1944)


def load_base_matrix(ldpc_c: Path, length: int) -> list[list[int]]:
    if length not in (648, 1296, 1944):
        raise ValueError(f"unsupported LDPC length {length}")
    text = ldpc_c.read_text()
    match = re.search(
        f"k_base_{length}_12" + r"\[12\]\[24\]\s*=\s*\{(.*?)\n\};",
        text,
        re.S,
    )
    if not match:
        raise ValueError(f"cannot locate k_base_{length}_12 in n3_phy_ldpc.c")
    rows = re.findall(r"\{([^{}]+)\}", match.group(1))
    if len(rows) != 12:
        raise ValueError(f"expected 12 LDPC base rows, got {len(rows)}")
    matrix: list[list[int]] = []
    for row in rows:
        values = [int(value.strip()) for value in row.split(",") if value.strip()]
        if len(values) != 24:
            raise ValueError(f"expected 24 base columns, got {len(values)}")
        if any(not -1 <= shift < length // 24 for shift in values):
            raise ValueError(f"invalid cyclic shift for LDPC {length}")
        matrix.append(values)
    return matrix


def _nop_after_vb(asm: ca.CevaAsm, n: int = 4) -> None:
    asm.nop(n)


def emit_ldpc_subroutines(asm: ca.CevaAsm) -> None:
    # copy_words(r0=src, r1=dst, a0=count)
    asm.label("sub_n3_copy_words")
    asm.nop(4)
    asm.sub_imm(0, 1, 0)
    asm.nop(7)
    asm.mov_lci0(0)
    asm.nop(3)
    asm.bkrep("sub_n3_copy_words_end")
    asm.ldw(0, 1, post_inc=True)
    asm.nop(4)
    asm.label("sub_n3_copy_words_end")
    asm.stw(1, 1, post_inc=True)
    asm.nop(2)
    asm.ret()
    asm.nop(2)

    # copy_pair_words(r0/r2=srcA/srcB, r1/r3=dstA/dstB, a0=count)
    asm.label("sub_n3_copy_pair_words")
    asm.nop(4)
    asm.sub_imm(0, 1, 0)
    asm.nop(7)
    asm.mov_lci0(0)
    asm.nop(3)
    asm.bkrep("sub_n3_copy_pair_words_end")
    asm.pkt(
        ca.enc_ldw(0, 1, post_inc=True, unit=0),
        ca.enc_ldw(2, 2, post_inc=True, unit=1),
    )
    asm.nop(4)
    # Keep the two accumulator stores in separate packets.  The clean-room
    # simulator accepts a 4-cell LS0.store || LS1.store packet, but the G3
    # hardware-verified paths only pair stores with loads or ALU work.
    asm.stw_2cell(1, 1, post_inc=True, unit=0)
    asm.label("sub_n3_copy_pair_words_end")
    asm.stw_2cell(2, 3, post_inc=True, unit=1)
    asm.nop(2)
    asm.ret()
    asm.nop(2)

    # zero_blocks(r0=start, a0=count_64B)
    asm.label("sub_n3_zero_blocks")
    asm.mov32_r(N3_CONST_VEC0, "r7")
    asm.nop(2)
    asm.vlddw(7, "vi0", mode="none")
    asm.nop(2)
    asm.sub_imm(0, 1, 0)
    asm.nop(7)
    asm.mov_lci0(0)
    asm.nop(3)
    asm.bkrep("sub_n3_zero_blocks_end")
    asm.nop(1)
    asm.label("sub_n3_zero_blocks_end")
    asm.vstdw("vi0", 0, mode="s0")
    asm.nop(2)
    asm.ret()
    asm.nop(2)

    # expand one [96B int8] column into [96 int32] LQ values.
    # r0=input_col, r1=lq_col; processes 21 words = 84 values.
    asm.label("sub_n3_expand_col84")
    asm.mov32_d(-21, 15)
    asm.nop(5)
    asm.label("n3_expand_loop")
    asm.ldw(0, 1, post_inc=True)
    asm.nop(5)
    asm.mov_a_to_a(2, 1)
    asm.mov_a_to_a(3, 1)
    asm.mov_a_to_a(4, 1)
    asm.mov_a_to_a(5, 1)
    asm.nop(5)
    asm.shift(2, 24, 2, logical=True)
    asm.shift(3, 16, 3, logical=True)
    asm.shift(4, 8, 4, logical=True)
    asm.nop(5)
    asm.shift(2, -24, 2)
    asm.shift(3, -24, 3)
    asm.shift(4, -24, 4)
    asm.shift(5, -24, 5)
    asm.nop(5)
    asm.stw(2, 1, post_inc=True)
    asm.stw(3, 1, post_inc=True)
    asm.stw(4, 1, post_inc=True)
    asm.stw(5, 1, post_inc=True)
    asm.add_imm(15, 1, 15)
    asm.nop(5)
    asm.cmp_eq_zero(15, pr=0)
    asm.nop(2)
    asm.br("n3_expand_done", cc="pr0")
    asm.nop(2)
    asm.br("n3_expand_loop")
    asm.nop(2)
    asm.label("n3_expand_done")
    asm.nop(2)
    asm.ret()
    asm.nop(2)

    # init_min(r2=min1, r3=min2, r4=minidx, r5=signs)
    asm.label("sub_n3_ldpc_init_min")
    asm.mov32_r(N3_CONST_VEC127, "r7")
    asm.nop(2)
    asm.vlddw(7, "vi0", mode="none")
    asm.mov32_r(N3_CONST_VEC_NEG1, "r7")
    asm.nop(2)
    asm.vlddw(7, "vi1", mode="none")
    asm.nop(2)
    asm.vsub32("vi0", "vi0", "vi2")
    asm.nop(4)
    for _ in range(6):
        asm.vstdw("vi0", 2, mode="s0")
        asm.vstdw("vi0", 3, mode="s0")
        asm.vstdw("vi1", 4, mode="s0")
        asm.vstdw("vi2", 5, mode="s0")
        asm.nop(2)
    asm.ret()
    asm.nop(2)

    # scan_edge(r0=qbuf, r1=lrbuf, r2=min1, r3=min2, r4=minidx,
    #           r5=signs, r6=colid_vec)
    asm.label("sub_n3_ldpc_scan_edge")
    asm.mov32_d(5, 0)
    asm.nop(6)
    asm.mov_lci0(0)
    asm.nop(3)
    asm.bkrep("sub_n3_ldpc_scan_edge_end")
    asm.vlddw(0, "vi0", mode="none")
    asm.vlddw(1, "vi1", mode="s0")
    asm.vlddw(2, "vi3", mode="none")
    asm.vlddw(3, "vi4", mode="none")
    asm.vlddw(4, "vi5", mode="none")
    asm.vlddw(5, "vi6", mode="none")
    asm.nop(2)
    asm.vsub32("vi0", "vi1", "vi0")
    _nop_after_vb(asm, 4)
    asm.vshiftw("vi0", 0, "vi1")  # q sign mask
    _nop_after_vb(asm, 4)
    asm.vxor("vi0", "vi1", "vi2")
    _nop_after_vb(asm, 3)
    asm.vsub32("vi2", "vi1", "vi2")  # |q|
    _nop_after_vb(asm, 4)
    asm.vsub32("vi2", "vi3", "vi7")
    _nop_after_vb(asm, 4)
    asm.vshiftw("vi7", 0, "vi8")
    _nop_after_vb(asm, 4)
    asm.vand("vi8", "vi7", "vi7")
    _nop_after_vb(asm, 4)
    asm.vadd32("vi3", "vi7", "vi9")  # new min1
    _nop_after_vb(asm, 4)
    asm.vsub32("vi4", "vi2", "vi10")
    _nop_after_vb(asm, 4)
    asm.vshiftw("vi10", 0, "vi11")
    _nop_after_vb(asm, 4)
    asm.vand("vi11", "vi10", "vi10")
    _nop_after_vb(asm, 4)
    asm.vadd32("vi2", "vi10", "vo0")  # min(min2, |q|)
    _nop_after_vb(asm, 4)
    asm.vxor("vi3", "vo0", "vi7")
    _nop_after_vb(asm, 3)
    asm.vand("vi8", "vi7", "vi7")
    _nop_after_vb(asm, 4)
    asm.vxor("vo0", "vi7", "vo1")  # new min2
    _nop_after_vb(asm, 4)
    asm.vlddw(6, "vi11", mode="none")
    asm.nop(2)
    asm.vxor("vi11", "vi5", "vi7")
    _nop_after_vb(asm, 3)
    asm.vand("vi8", "vi7", "vi7")
    _nop_after_vb(asm, 4)
    asm.vxor("vi5", "vi7", "vo3")  # new minidx
    _nop_after_vb(asm, 4)
    asm.vxor("vi1", "vi6", "vi6")  # sign parity
    _nop_after_vb(asm, 3)
    asm.vstdw("vi0", 0, mode="s0")
    asm.vstdw("vi9", 2, mode="s0")
    asm.vstdw("vo1", 3, mode="s0")
    asm.vstdw("vo3", 4, mode="s0")
    asm.label("sub_n3_ldpc_scan_edge_end")
    asm.vstdw("vi6", 5, mode="s0")
    asm.nop(2)
    asm.ret()
    asm.nop(2)

    # check_edge(r0=qbuf, r1=min1, r2=min2, r3=minidx, r4=signs,
    #            r5=colid_vec, r6=checkbuf)
    asm.label("sub_n3_ldpc_check_edge")
    asm.mov32_r(N3_CONST_VEC0, "r7")
    asm.nop(2)
    asm.vlddw(7, "vo1", mode="s0")  # zero
    asm.mov32_r(N3_CONST_VEC_NEG1, "r7")
    asm.nop(2)
    asm.vlddw(7, "vo2", mode="s0")  # all ones
    asm.mov32_r(N3_CONST_VEC8, "r7")
    asm.nop(2)
    asm.vlddw(7, "vo3", mode="s0")  # +8 rounding
    asm.nop(2)
    asm.mov32_r(N3_CONST_VEC31, "r7")
    asm.nop(2)
    asm.vlddw(7, "vo0", mode="s0")  # +31 clamp
    asm.mov32_d(5, 0)
    asm.nop(6)
    asm.mov_lci0(0)
    asm.nop(3)
    asm.bkrep("sub_n3_ldpc_check_edge_end")
    asm.vlddw(0, "vi0", mode="s0")
    asm.vlddw(1, "vi1", mode="s0")
    asm.vlddw(2, "vi2", mode="s0")
    asm.vlddw(3, "vi3", mode="s0")
    asm.vlddw(4, "vi4", mode="s0")
    asm.vlddw(5, "vi10", mode="none")
    asm.nop(2)
    asm.vshiftw("vi0", 0, "vi5")  # q sign
    _nop_after_vb(asm, 4)
    # Equal index mask.
    asm.vsub32("vi3", "vi10", "vi6")
    _nop_after_vb(asm, 4)
    asm.vsub32("vo1", "vi6", "vi7")
    _nop_after_vb(asm, 4)
    asm.vxor("vi6", "vi7", "vi8")
    _nop_after_vb(asm, 3)
    asm.vand("vi6", "vi7", "vi9")
    _nop_after_vb(asm, 4)
    asm.vxor("vi9", "vi8", "vi8")
    _nop_after_vb(asm, 3)
    asm.vshiftw("vi8", 0, "vi8")
    _nop_after_vb(asm, 4)
    asm.vxor("vo2", "vi8", "vi8")  # eqmask
    _nop_after_vb(asm, 3)
    # min1/min2 select.
    asm.vxor("vi2", "vi1", "vi11")
    _nop_after_vb(asm, 3)
    asm.vand("vi8", "vi11", "vi11")
    _nop_after_vb(asm, 4)
    asm.vxor("vi1", "vi11", "vi11")  # magnitude
    _nop_after_vb(asm, 4)
    asm.vxor("vi5", "vi4", "vi4")  # sign parity
    _nop_after_vb(asm, 3)
    # *13/16 with +8 rounding.
    asm.vshift("vi11", 3, "vi1", logical=True)  # x2 (vc3=+1)
    _nop_after_vb(asm, 4)
    asm.vshift("vi1", 3, "vi2", logical=True)  # x4
    _nop_after_vb(asm, 4)
    asm.vshift("vi2", 3, "vi3", logical=True)  # x8
    _nop_after_vb(asm, 4)
    asm.vadd32("vi3", "vi2", "vi6")
    _nop_after_vb(asm, 4)
    asm.vadd32("vi6", "vi11", "vi6")
    _nop_after_vb(asm, 4)
    asm.vadd32("vi6", "vo3", "vi6")
    _nop_after_vb(asm, 4)
    asm.vshift("vi6", 1, "vi6", logical=True)  # >>4
    _nop_after_vb(asm, 4)
    # min(mag, 31)
    asm.vsub32("vi6", "vo0", "vi7")
    _nop_after_vb(asm, 4)
    asm.vshiftw("vi7", 0, "vi8")
    _nop_after_vb(asm, 4)
    asm.vand("vi8", "vi7", "vi7")
    _nop_after_vb(asm, 4)
    asm.vadd32("vo0", "vi7", "vi6")
    _nop_after_vb(asm, 4)
    # Apply check-node sign.
    asm.vxor("vi6", "vi4", "vi7")
    _nop_after_vb(asm, 3)
    asm.vsub32("vi7", "vi4", "vi6")
    _nop_after_vb(asm, 4)
    asm.label("sub_n3_ldpc_check_edge_end")
    asm.vstdw("vi6", 6, mode="s0")
    asm.nop(2)
    asm.ret()
    asm.nop(2)

    # apply_edge(r0=aligned_check, r1=lq_dst, r2=lr_dst, r3=lr_old, r4=lq_old)
    asm.label("sub_n3_ldpc_apply_edge")
    asm.mov32_r(N3_CONST_VEC127, "r7")
    asm.nop(2)
    asm.vlddw(7, "vo0", mode="s0")
    asm.mov32_r(N3_CONST_VEC_NEG127, "r7")
    asm.nop(2)
    asm.vlddw(7, "vo1", mode="s0")
    asm.mov32_d(5, 0)
    asm.nop(6)
    asm.mov_lci0(0)
    asm.nop(3)
    asm.bkrep("sub_n3_ldpc_apply_edge_end")
    asm.vlddw(0, "vi0", mode="s0")
    asm.vlddw(4, "vi1", mode="s0")
    asm.vlddw(3, "vi3", mode="s0")
    asm.nop(2)
    asm.vsub32("vi1", "vi3", "vi2")
    _nop_after_vb(asm, 4)
    asm.vadd32("vi2", "vi0", "vi2")
    _nop_after_vb(asm, 4)
    # min(x, 127)
    asm.vsub32("vi2", "vo0", "vi3")
    _nop_after_vb(asm, 4)
    asm.vshiftw("vi3", 0, "vi4")
    _nop_after_vb(asm, 4)
    asm.vand("vi4", "vi3", "vi3")
    _nop_after_vb(asm, 4)
    asm.vadd32("vo0", "vi3", "vi2")
    _nop_after_vb(asm, 4)
    # max(x, -127)
    asm.vsub32("vi2", "vo1", "vi3")
    _nop_after_vb(asm, 4)
    asm.vshiftw("vi3", 0, "vi4")
    _nop_after_vb(asm, 4)
    asm.vxor("vi2", "vo1", "vi5")
    _nop_after_vb(asm, 3)
    asm.vand("vi4", "vi5", "vi5")
    _nop_after_vb(asm, 4)
    asm.vxor("vi2", "vi5", "vi2")
    _nop_after_vb(asm, 3)
    asm.vstdw("vi2", 1, mode="s0")
    asm.label("sub_n3_ldpc_apply_edge_end")
    asm.vstdw("vi0", 2, mode="s0")
    asm.nop(2)
    asm.ret()
    asm.nop(2)


def _emit_pipelined_row(
    asm: ca.CevaAsm, sources: list[int], vectors: int, last_reg: int | None = None
) -> None:
    """Use one pointer per edge of the 1296/1944 rate-1/2 QC rows."""
    assert 7 <= len(sources) <= 8 and vectors in (4, 6)
    for ptr, addr in enumerate(sources):
        if last_reg is not None and ptr == len(sources) - 1:
            asm.mov_r_r(ptr, last_reg)
        else:
            asm.mov32_r(addr, ptr)
    # The first column seeds vi0..5. Keeping this XOR operand below vi8
    # avoids a 0x3808 extension that would change the LS0 lane offset.
    # Alternate the two input registers so each XOR reads the previous
    # packet's load, including at a column
    # boundary. Keep the existing full-width lane and tail reduction.
    previous = None
    for ptr in range(1, len(sources)):
        for i in range(vectors):
            reg = 12 + (i & 1)
            ops = [ca.enc_vlddw(ptr, reg, mode="s0")]
            if ptr == 1:
                ops.append(ca.enc_vlddw(0, i, mode="s0", unit=1))
            if previous is not None:
                ops.append(previous)
            asm.pkt(*ops)
            previous = ca.enc_vb_alu("vxor", reg, i, i)
    assert previous is not None
    asm.emit(previous)


def emit_syndrome_check(
    asm: ca.CevaAsm,
    matrix: list[list[int]],
    *,
    lq: int,
    stride: int,
    scratch: int,
    prefix: str,
    duplicated: bool,
    z: int = QC_Z,
    parity_reg: int | None = None,
) -> None:
    """Check all 12 x z parity equations without folding rows by XOR.

    Two groups of six registers hold the row and the running totals.
    The sign of the XOR is the parity bit. Accumulate 0/-1 for each
    row so failures cannot cancel.
    Only the valid lanes of the final partial vector enter the decision.
    """
    full, tail = divmod(z, 16)
    assert z in (27, 54, 81) and tail
    vectors = full + 1
    total, current = (6, 0)
    asm.vmovi(-31, 2)
    for reg in range(total, total + vectors):
        asm.vxor(reg, reg, reg)
    for row in matrix:
        sources = []
        for col, shift in enumerate(row):
            if shift < 0:
                continue
            source = lq + col * stride
            source += shift * 4
            assert duplicated
            sources.append(source)
            continue
        if parity_reg is not None:
            assert row[-1] in (-1, 0)
        _emit_pipelined_row(asm, sources, vectors, parity_reg if row[-1] == 0 else None)
        for reg in range(current, current + vectors):
            asm.vshift(reg, 2, reg)
        for reg in range(vectors):
            asm.vadd32(total + reg, current + reg, total + reg)
    for reg in range(vectors):
        asm.vand(total + reg, total + reg, reg)
    asm.vmovi(3, 2)
    if full == 5:
        asm.vadd32(0, 1, 0)
        asm.vadd32(2, 3, 2)
        asm.mov32_r(scratch, "r0")
        asm.vadd32(0, 4, 0)
        asm.mov32_r(scratch, "r1")
        asm.mov32_d(0, 6)
        asm.vadd32(0, 2, 0)
    else:
        asm.mov32_r(scratch, "r0")
        asm.mov32_r(scratch, "r1")
        asm.mov32_d(0, 6)
        asm.nop(3)
        for reg in range(1, full):
            asm.vadd32(0, reg, 0)
            asm.nop(2)
    asm.vstdw(0, 0, mode="s0")
    asm.vstdw(full, 0, mode="s0")
    asm.nop(2)
    for _ in range(16 + tail):
        asm.ldw(1, 1, post_inc=True)
        asm.nop(5)
        asm.bor(1, 6)
    asm.nop(5)
    asm.cmp_eq_zero(6, pr=0)
    asm.nop(2)
    asm.br(f"{prefix}_syndrome_ok", cc="pr0")
    asm.nop(2)
    asm.br(f"{prefix}_syndrome_bad")
    asm.nop(2)
    asm.label(f"{prefix}_syndrome_ok")
