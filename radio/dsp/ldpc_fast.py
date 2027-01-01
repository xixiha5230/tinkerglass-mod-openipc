# SPDX-License-Identifier: GPL-3.0-or-later
"""Vectorized N3 LDPC-1944 handler using extended cyclic-shift buffers.

The baseline OP28 kernel rotates each QC column with scalar load/store loops.
This variant stores each 81-lane variable column twice at offset 81 lanes.
Columns stay in the most recent row's order until their final update.
Check messages always stay in their own row order; they never need rotating.
"""

from __future__ import annotations

import ceva_asm as ca

from . import ldpc as base

QC_Z = base.QC_Z
QC_VECS = 6
EXT_WORDS = 192
EXT_BYTES = EXT_WORDS * 4
COPY1_BYTES = QC_Z * 4

# In Q3 the decoder inputs are clipped to 24, repeated at most once,
# or 31 for shortened bits. Each variable has at most 12 checks.
# Even allowing +/-127 injected inputs, |posterior| <= 127 + 12*31.
# Removing the previous message leaves at most eleven incident checks.
# Keep all evidence in signed halfwords and saturate only the check
# messages. Neither the 13*x+8 scale nor a difference can overflow.
PACKED_INFINITY = 512
PACKED_INFINITY_ADDR = base.N3_CONST_DMEM + 0xA00
assert 127 + 12 * 31 < PACKED_INFINITY
assert 13 * PACKED_INFINITY + 8 < (1 << 15)

N3F_WORK = 0x00030000
N3F_HEADER = N3F_WORK + 0x000
N3F_MIN1 = N3F_WORK + 0x100
N3F_MIN2 = N3F_WORK + 0x280
N3F_MINIDX = N3F_WORK + 0x400
N3F_SIGNS = N3F_WORK + 0x580
N3F_SYNDROME = N3F_WORK + 0x700
N3F_CHECK = N3F_WORK + 0x900
N3F_LQ = N3F_WORK + 0x1000
N3F_LR = N3F_WORK + 0x5800
N3F_ACTIVE_EDGES = 86
N3F_Q = N3F_LR + N3F_ACTIVE_EDGES * base.BLOCK_BYTES
N3F_WORK_END = N3F_Q + 24 * base.BLOCK_BYTES


def _set_reg(asm: ca.CevaAsm, addr: int, reg: str) -> None:
    asm.mov32_r(addr, reg)
    asm.nop(3)


def _set_regs(asm: ca.CevaAsm, pairs: list[tuple[int, str]], *, settle: bool = True) -> None:
    for addr, reg in pairs:
        asm.mov32_r(addr, reg)
    if settle:
        asm.nop(3)


def _row_step(group: int) -> str:
    # Two 64-byte increments followed by s3 (-128). The next edge
    # reuses the four row pointers. LR advances by exactly three vectors.
    return "s3" if group == 2 else "s0"


def _emit_parallel_inputs(asm: ca.CevaAsm) -> None:
    """Load LQ and LR while positioning the previous group's halfwords."""
    groups = range(3)
    for i in groups:
        loads = [ca.enc_vlddw(0, i, mode="s2"), ca.enc_vlddw(1, i + 6, mode="s0", unit=1)]
        if i:
            loads.append(ca.enc_vb_vshift(i + 2, 2, i + 2, logical=True))
        asm.pkt(*loads)
        asm.pkt(ca.enc_vlddw(0, i + 3, mode="s3"), ca.enc_vb_vshift(i, 2, i, logical=True))
    asm.vshift(5, 2, 5, logical=True)
    for i in groups:
        asm.vshift(i, 1, i, logical=True)


def _emit_packed_first(asm: ca.CevaAsm, *, pipeline: bool = False) -> None:
    """Seed a layered row directly from its first incident column.

    Each edge stores three groups of 32 signed halfwords.
    The second minimum starts strictly above any possible magnitude.
    """
    groups = (0, 1, 2)
    asm.vlddw(6, 12, mode="s0")
    _emit_parallel_inputs(asm)
    for i in groups:
        asm.pkt(ca.enc_vstdw(14, 3, mode=_row_step(i)), ca.enc_vb_alu("vxor", i, i + 3, i))
    for i in groups:
        # The third subtract and store cannot share a 38xx extension.
        if pipeline and i < 2:
            asm.pkt(ca.enc_vstdw(12, 4, mode=_row_step(i)), ca.enc_vb_alu("vsub16", i, i + 6, i))
        else:
            asm.vstdw(12, 4, mode=_row_step(i))
            asm.vsub16(i, i + 6, i)
    for i in groups:
        asm.pkt(ca.enc_vstdw(i, 7, mode="s0"), ca.enc_vb_vshiftw(i, 0, i + 3))
    for i in groups:
        asm.vxor(i, i + 3, i)
    for i in groups:
        asm.pkt(ca.enc_vstdw(i + 3, 5, mode=_row_step(i)), ca.enc_vb_alu("vsub16", i, i + 3, i))
    for i in groups:
        asm.vstdw(i, 2, mode=_row_step(i))


def _emit_packed_scale(asm: ca.CevaAsm) -> None:
    """Scale both minima in six parallel groups before the check updates."""
    _set_regs(
        asm,
        [
            (N3F_MIN1, "r0"),
            (N3F_MIN2, "r1"),
            (N3F_MIN1, "r2"),
            (N3F_MIN2, "r3"),
            (base.N3_CONST_VEC8, "r4"),
            (base.N3_CONST_VEC31, "r5"),
            (base.N3_CONST_VEC_NEG1, "r6"),
        ],
    )
    asm.vmovi(-4, 1)
    asm.vmovi(1, 2)
    asm.vmovi(2, 3)
    asm.vlddw(4, 12, mode="s0")
    asm.vlddw(5, 13, mode="s0")
    for i in range(3):
        asm.pkt(ca.enc_vlddw(0, i, mode="s0"), ca.enc_vlddw(1, i + 3, mode="s0", unit=1))
    # ((3 * x) * 4 + x + 8) >> 4, clipped at 31.
    for i in range(6):
        asm.vshiftw(i, 2, i + 6, logical=True)
    for i in range(6):
        asm.vadd16(i, i + 6, i + 6)
    for i in range(6):
        asm.vshiftw(i + 6, 3, i + 6, logical=True)
    for i in range(6):
        asm.vadd16(i, 12, i)
    for i in range(6):
        asm.vadd16(i, i + 6, i)
    for i in range(6):
        asm.vshiftw(i, 1, i, logical=True)
    for i in range(6):
        asm.vsub16(i, 13, i)
    for i in range(6):
        asm.vshiftw(i, 0, i + 6)
    for i in range(6):
        asm.vand(i, i + 6, i)
    for i in range(3):
        asm.vadd16(i, 13, i + 6)
    for i in range(3):
        asm.vsub16(i + 3, i, i + 3)
    for i in range(3):
        asm.vstdw(i + 6, 2, mode="s0")
        asm.vstdw(i + 3, 3, mode="s0")
    asm.vmovi(-16, 1)
    asm.vmovi(16, 2)
    asm.vlddw(6, 15, mode="s0")


def _emit_parallel_scan(asm: ca.CevaAsm) -> None:
    """Scan all 96 halfword lanes together. Preserve vo2 for the next row.

    Four groups of three registers carry x, the two running minima and
    correction terms. vo0, vo1 and vo3 supply temporary sign masks. All
    four row pointers advance in lockstep and rewind after three accesses.
    """
    groups = range(3)
    masks = (12, 13, 15)

    def row(ptr: int, reg: int, i: int) -> list[int]:
        return ca.enc_vlddw(ptr, reg, mode=_row_step(i), unit=1)

    _emit_parallel_inputs(asm)
    for i in groups:
        asm.vxor(i, i + 3, i)
    for i in groups:
        asm.pkt(row(2, i + 9, i), ca.enc_vb_alu("vsub16", i, i + 6, i))
    for i in groups:
        asm.pkt(ca.enc_vstdw(i, 7, mode="s0"), ca.enc_vb_vshiftw(i, 0, i + 3))
    for i in groups:
        asm.pkt(row(5, i + 6, i), ca.enc_vb_alu("vxor", i, i + 3, i))
    for i in groups:
        asm.vxor(i + 6, i + 3, i + 6)
    for i in groups:
        asm.pkt(ca.enc_vstdw(i + 6, 5, mode=_row_step(i)), ca.enc_vb_alu("vsub16", i, i + 3, i))

    # x = abs(LQ - LR). Compute min(m2, x) and d = min(x - m1, 0).
    for i in groups:
        asm.pkt(row(3, i + 3, i), ca.enc_vb_alu("vsub16", i, i + 9, i + 6))
    for i in groups:
        asm.vsub16(i + 3, i, i + 3)
    for i in groups:
        asm.vshiftw(i + 3, 0, masks[i])
    for i in groups:
        asm.vand(i + 3, masks[i], i + 3)
    for i in groups:
        asm.vadd16(i + 3, i, i + 3)
    for i in groups:
        asm.pkt(row(4, i, i), ca.enc_vb_vshiftw(i + 6, 0, masks[i]))
    for i in groups:
        asm.vand(i + 6, masks[i], i + 6)
    for i in groups:
        asm.vadd16(i + 9, i + 6, i + 9)
    for i in groups:
        if i == 2:
            asm.vstdw(i + 9, 2, mode=_row_step(i))
            asm.vsub16(i + 3, i + 6, i + 3)
        else:
            asm.pkt(ca.enc_vstdw(i + 9, 2, mode=_row_step(i)), ca.enc_vb_alu("vsub16", i + 3, i + 6, i + 3))

    # m1 += d, m2 = min(m2, x) - d. Ties keep the earlier column ID.
    asm.vlddw(6, 6, mode="s0")
    for i in groups:
        asm.pkt(ca.enc_vstdw(i + 3, 3, mode=_row_step(i)), ca.enc_vb_alu("vxor", i, 6, i + 3))
    for i in groups:
        asm.vand(i + 3, masks[i], i + 3)
    for i in groups:
        asm.vxor(i + 3, i, i)
    for i in groups:
        asm.vstdw(i, 4, mode=_row_step(i))


def _emit_packed_check(asm: ca.CevaAsm) -> None:
    """Update all 3 x 32 posterior metrics, hiding dependencies across groups."""
    # Four registers per group hold the chosen magnitude, correction / sign,
    # LQ-LR, and temporary sign mask. vo0, vo2, vo3 hold col, infinity and -1.
    # Launch one operation per group before reusing the first group's value.
    groups = (0, 4, 8)

    def load(ptr: int, reg: int) -> list[int]:
        step = _row_step(reg // 4) if ptr else "s0"
        return ca.enc_vlddw(ptr, reg, mode=step, unit=1)

    # For a matched index (index XOR col) - 1 is negative. The sentinel
    # index -1 occurs only when the scaled delta is zero.
    asm.pkt(ca.enc_vlddw(5, 12, mode="s0", unit=0), load(3, 0))
    for r in groups:
        nxt = load(3, r + 4) if r < 8 else load(2, 1)
        asm.pkt(nxt, ca.enc_vb_alu("vxor", r, 12, r))
    for r in groups:
        nxt = load(2, r + 5) if r < 8 else load(0, 2)
        asm.pkt(nxt, ca.enc_vb_alu("vadd16", r, 15, r))
    for r in groups:
        nxt = load(0, r + 6) if r < 8 else load(1, 3)
        asm.pkt(nxt, ca.enc_vb_vshiftw(r, 0, r))
    for r in groups:
        if r < 8:
            asm.pkt(load(1, r + 7), ca.enc_vb_alu("vand", r, r + 1, r))
        else:
            asm.vand(r, r + 1, r)
    for r in groups:
        asm.vadd16(r, r + 3, r)
    for r in groups:
        asm.pkt(load(4, r + 1), ca.enc_vb_vshiftw(r + 2, 0, r + 3))
    for r in groups:
        asm.vxor(r + 3, r + 1, r + 3)
    for r in groups:
        asm.vxor(r, r + 3, r)
    for r in groups:
        asm.vsub16(r, r + 3, r)
    for r in groups:
        if r == 8:
            asm.vstdw(r, 7, mode="s0")
            asm.vadd16(r + 2, r, r + 2)
            continue
        asm.pkt(
            ca.enc_vstdw(r, 7, mode="s0"),
            ca.enc_vb_alu("vadd16", r + 2, r, r + 2),
        )

    # The second cyclic copy starts at Z, which can be less than 96.
    # Keep both outputs live and finish the first copy before the second
    # overwrites its padding. g6 is prepared by the per-edge caller.
    asm.mov_r_r(0, 14)
    # Sign-extend both packed halfwords to full words.
    for r in groups:
        asm.vshift(r + 2, 2, r, logical=True)
    # While each 32-lane group expands its high and low halfwords,
    # retire both halves of the preceding group to the first copy.
    asm.vshift(2, 1, 1)
    asm.vshift(0, 1, 0)
    for r in (4, 8):
        asm.pkt(ca.enc_vstdw(r - 4, 6, mode="s2"), ca.enc_vb_vshift(r + 2, 1, r + 1))
        asm.pkt(ca.enc_vstdw(r - 3, 6, mode="s3"), ca.enc_vb_vshift(r, 1, r))
    asm.vstdw(8, 6, mode="s2")
    asm.vstdw(9, 6, mode="s3")
    for r in groups:
        asm.vstdw(r, 0, mode="s2")
        asm.vstdw(r + 1, 0, mode="s3")
    return


def emit_fast_ldpc_subroutines(asm: ca.CevaAsm, *, parallel_scan: bool = False) -> None:
    """Emit either OP30's 16 x i32 or the Q3 profile's 32 x i16 arithmetic.

    The Q3 variant folds lanes [0,48) and [48,96) into halfwords on entry
    to each edge. It expands them before updating the cyclic column so even
    an odd QC shift always uses word-aligned vector loads. |LQ| <= 127,
    |LR| <= 31, |q| <= 158, and 13 * 127 + 8 fits signed 16-bit arithmetic.
    """
    # Zero eight 64-byte blocks per SQ.bkrep iteration.
    asm.label("sub_n3f_zero_blocks8")
    asm.mov32_r(base.N3_CONST_VEC0, "r7")
    asm.nop(2)
    asm.vlddw(7, "vi0", mode="none")
    asm.sub_imm(0, 1, 0)
    asm.nop(7)
    asm.mov_lci0(0)
    asm.nop(3)
    asm.bkrep("sub_n3f_zero_blocks8_end")
    for _ in range(7):
        asm.vstdw("vi0", 0, mode="s0")
    asm.label("sub_n3f_zero_blocks8_end")
    asm.vstdw("vi0", 0, mode="s0")
    asm.nop(2)
    asm.ret()
    asm.nop(2)

    # Copy 1 starts at lane 81. The three pad bytes in the final input
    # dword must never overwrite its first three metrics.
    # r0=input_col, r1=lq_copy0, r2=lq_copy1.
    asm.label("sub_n3f_expand_col81")
    for word in range(21):
        asm.ldw(0, 1, post_inc=True)
        asm.nop(4)
        asm.shift(1, 24, 2, logical=True)
        asm.shift(1, 16, 3, logical=True)
        asm.shift(1, 8, 4, logical=True)
        asm.shift(1, -24, 1)
        asm.nop(1)
        asm.shift(2, -24, 2)
        asm.shift(3, -24, 3)
        asm.shift(4, -24, 4)
        asm.nop(2)
        asm.stw(2, 1, post_inc=True)
        asm.stw(2, 2, post_inc=True)
        if word == 20:
            break
        asm.stw(3, 1, post_inc=True)
        asm.stw(3, 2, post_inc=True)
        asm.stw(4, 1, post_inc=True)
        asm.stw(4, 2, post_inc=True)
        asm.stw(1, 1, post_inc=True)
        asm.stw(1, 2, post_inc=True)
    asm.nop(2)
    asm.ret()
    asm.nop(2)
    asm.label("sub_n3f_first_edge")
    _emit_packed_first(asm, pipeline=parallel_scan)
    asm.ret()
    asm.nop(2)

    # scan_edge(r0=lq+relative_shift, r1=lr, r2=min1, r3=min2,
    #           r4=minidx, r5=signs, r6=colid_vec, r7=q_cache)
    asm.label("sub_n3f_scan_edge")
    _emit_parallel_scan(asm)
    asm.ret()
    asm.nop(2)

    # Scale each row's two minima once, not once per incident edge.
    # Output arrays hold s(min1) and s(min2) - s(min1).
    asm.label("sub_n3f_scale_row")
    _emit_packed_scale(asm)
    asm.ret()
    asm.nop(2)

    # check_edge(r0=q_cache, r1=s1, r2=s2-s1, r3=minidx, r4=signs,
    #            r5=colid_vec, r6=new_lq, r7=lr). vo2=127, vo1=-127.
    asm.label("sub_n3f_check_edge")
    _emit_packed_check(asm)
    asm.ret()
    asm.nop(2)

    # r0 is a contiguous rotated view. Write all of copy 0 before
    # copy 1 so the last vector's 15 padding lanes cannot corrupt it.
    asm.label("sub_n3f_restore_col")
    for i in range(6):
        asm.vlddw(0, f"vi{i}", mode="s0")
    for dst in (1, 2):
        for i in range(6):
            asm.vstdw(f"vi{i}", dst, mode="s0")
    asm.ret()
    asm.nop(2)


def _emit_initial_parity(asm: ca.CevaAsm, matrix: list[list[int]], p: str) -> None:
    """Try the channel signs before initializing the layered min-sum pass.

    For Z=81 the final check row has a single unshifted edge into the
    final parity column. When that is the only punctured column, each
    missing sign follows directly from that row. Keep the received prefix
    and both cyclic soft copies intact. A different check row also uses
    this column. The entire vector still has to satisfy every check.
    """
    z = QC_Z
    assert [row[-1] for row in matrix] == [-1] * 10 + [0, 0]
    assert N3F_CHECK + 2 * EXT_BYTES <= N3F_LQ
    assert (z + 96) * 4 <= EXT_BYTES
    # a7 is the received parity count from OP34, after combining repeats.
    asm.mov32_d(11 * z, 0)
    asm.mov32_d(12 * z, 1)
    asm.nop(5)
    asm.sub(7, 0, 0)
    asm.sub(1, 7, 1)
    asm.nop(5)
    for i in (0, 1):
        asm.mov_d_to_r(8, i)
        asm.nop(4)
        asm.tsts_bit(0, 31)
        asm.nop(2)
        asm.br(p + "_soft_init", cc="prs0")
        asm.nop(2)
    asm.shift(0, 2, 0, logical=True)
    asm.mov32_d(N3F_CHECK, 1)
    asm.mov32_d(N3F_CHECK + EXT_BYTES, 2)
    asm.nop(5)
    asm.add(1, 0, 1)
    asm.add(2, 0, 2)
    sources = [
        N3F_LQ + col * EXT_BYTES + shift * 4 for col, shift in enumerate(matrix[-1][:-1]) if shift >= 0
    ]
    base._emit_pipelined_row(asm, sources, QC_VECS)
    # The first scratch column holds predictions, the second receives
    # the original column and then just its punctured suffix. Words
    # beyond lane 80 are padding and cannot enter the syndrome sum.
    _set_regs(asm, [(N3F_CHECK, "r0"), (N3F_LQ + 23 * EXT_BYTES, "r1"), (N3F_CHECK + EXT_BYTES, "r2")])
    for i in range(QC_VECS):
        asm.vlddw(1, i + 6, mode="s0")
        asm.vstdw(i, 0, mode="s0")
    asm.mov_d_to_r(3, 1)
    asm.mov_d_to_r(4, 2)
    for i in range(QC_VECS):
        asm.vstdw(i + 6, 2, mode="s0")
    for i in range(QC_VECS):
        asm.vlddw(3, i, mode="s0")
    for i in range(QC_VECS):
        asm.vstdw(i, 4, mode="s0")
    asm.mov32_r(N3F_CHECK + EXT_BYTES, "g5")
    asm.br(p + "_check_signs")
    asm.nop(2)


def emit_fast_ldpc_body(
    asm: ca.CevaAsm,
    matrix: list[list[int]],
    *,
    label_prefix: str = "n3f",
    done_label: str = "cmd_done",
    resident_lq: bool = False,
    retry_label: str | None = None,
    z: int = QC_Z,
    packed: bool = False,
    pipelined: bool = False,
    word_index: int | None = None,
) -> None:
    """OP30 expands packed input. OP34 supplies both copies of each LQ."""
    assert z == QC_Z or (resident_lq and z == 54)
    assert not packed or resident_lq
    initial_parity = word_index is not None
    copy_bytes = z * 4
    p = label_prefix
    edges = [
        (row, col) for row, checks in enumerate(matrix) for col, shift in enumerate(checks) if shift >= 0
    ]
    assert len(edges) == N3F_ACTIVE_EDGES
    lr_stride = 3 * 64
    lr = {edge: N3F_LR + i * lr_stride for i, edge in enumerate(edges)}
    last_row = {col: row for row, col in edges}
    stored_shift = [0] * 24
    asm.mov32_r(0x00000108, "r4")
    asm.nop(2)
    asm.ldw(4, 0, post_inc=True)
    asm.ldw(4, 1, post_inc=True)
    asm.ldw(4, 2, post_inc=True)
    asm.ldw(4, 3, post_inc=False)
    asm.nop(5)
    asm.mov32_r(0x40, "s0")
    asm.vmovi(-15, 0)
    asm.vmovi(-4, 1)
    asm.vmovi(3, 2)
    asm.vmovi(2, 3)
    asm.nop(5)

    asm.mov32_d(30, 4)
    asm.cmp_eq_zero(3, pr=0)
    asm.nop(2)
    asm.br(f"{p}_have_max", cc="pr0")
    asm.nop(2)
    asm.mov_a_to_a(4, 3)
    asm.nop(5)
    asm.label(f"{p}_have_max")

    if initial_parity:
        # A word that needed a soft iteration is evidence of a noisy
        # frame. Only try again on a new MPDU. Save the old iteration
        # count before clearing the new header.
        _set_regs(asm, [(N3F_HEADER + 4, "r0"), (word_index, "r1")])
        asm.ldw(0, 10)
        asm.ldw(1, 11)
    _set_reg(asm, N3F_HEADER, "r5")
    asm.mov32_d(0, 6)
    asm.nop(4)
    asm.stw(4, 5, post_inc=True)
    asm.stw(6, 5, post_inc=True)
    asm.stw(0, 5, post_inc=True)
    asm.stw(1, 5, post_inc=True)
    asm.stw(6, 5, post_inc=False)

    if initial_parity:
        assert resident_lq and packed and pipelined and z == QC_Z
        asm.cmp_eq_zero(10, pr=0)
        asm.cmp_eq_zero(11, pr=1)
        asm.nop(2)
        asm.br(p + "_initial", cc="pr0")
        asm.nop(2)
        asm.br(p + "_initial", cc="pr1")
        asm.nop(2)
        asm.br(p + "_soft_init")
        asm.nop(2)
        asm.label(p + "_initial")
        _emit_initial_parity(asm, matrix, p)
        asm.label(p + "_soft_init")

    # Only active edges need persistent check messages. Minima and Q are
    # rebuilt on every row, and OP34 has already written the input lanes.
    clear_start = N3F_LR if resident_lq else N3F_LQ
    clear_end = N3F_LR + len(edges) * lr_stride
    assert clear_end <= N3F_Q
    clear_blocks = (clear_end - clear_start) // 64
    _set_reg(asm, clear_start, "r0")
    # The resident layout has exactly 258 vectors. A single six-store
    # repeat clears the entire LR table without a second short repeat
    # or touching the packed snapshot bank immediately above it.
    assert resident_lq and clear_blocks == 43 * 6
    assert clear_start + clear_blocks * 64 == clear_end
    asm.mov32_d(clear_blocks // 6 - 1, 0)
    asm.vxor(0, 0, 0)
    asm.nop(7)
    asm.mov_lci0(0)
    asm.nop(3)
    asm.bkrep(p + "_clear_lr_end")
    for i in range(6):
        if i == 5:
            asm.label(p + "_clear_lr_end")
        asm.vstdw(0, 0, mode="s0")
    asm.nop(2)

    for col in range(0 if resident_lq else 24):
        _set_reg(asm, N3F_HEADER + 8, "r7")
        asm.ldw(7, 6, post_inc=False)
        asm.nop(5)
        if col:
            asm.mov32_d(col * 96, 7)
            asm.nop(5)
            asm.add(6, 7, 6)
            asm.nop(4)
        asm.mov_d_to_r(0, 6)
        _set_reg(asm, N3F_LQ + col * EXT_BYTES, "r1")
        _set_reg(asm, N3F_LQ + col * EXT_BYTES + copy_bytes, "r2")
        asm.nop(2)
        asm.call_label("sub_n3f_expand_col81")
        asm.nop(2)

    _set_reg(asm, N3F_HEADER, "r7")
    asm.ldw(7, 0, post_inc=False)
    asm.nop(5)
    asm.add_imm(0, 1, 0)
    asm.nop(5)
    asm.cmp_eq_zero(0, pr=0)
    asm.nop(2)
    asm.br(f"{p}_expand_only", cc="pr0")
    asm.nop(2)

    asm.label(f"{p}_iter_start")
    # Reload on every continuation. Other RPCs may have used s2/s3.
    asm.mov32_r(48 * 4, "s2")
    asm.mov32_r((16 - 48) * 4 & 0xFFFFFFFF, "s3")
    asm.vmovi(-16, 1)
    asm.vmovi(16, 2)
    _set_reg(asm, N3F_HEADER + 4, "r7")
    asm.ldw(7, 0, post_inc=False)
    asm.nop(5)
    asm.add_imm(0, 1, 0)
    asm.nop(4)
    asm.stw(0, 7, post_inc=False)

    _set_reg(asm, PACKED_INFINITY_ADDR, "r7")
    asm.vlddw(7, "vo2", mode="s0")
    for row, base_row in enumerate(matrix):
        first = packed

        for col, shift in enumerate(base_row):
            if shift < 0:
                continue
            relative = (shift - stored_shift[col]) % z
            lq_ptr = N3F_LQ + col * EXT_BYTES + relative * 4
            lr_ptr = lr[row, col]
            # The call and its delay slots cover the pointer load latency.
            # LR is contiguous in row order, and the four row pointers rewind.
            args = [(lq_ptr, "r0")]
            if first or not packed:
                args.extend(
                    [
                        (lr_ptr, "r1"),
                        (N3F_MIN1, "r2"),
                        (N3F_MIN2, "r3"),
                        (N3F_MINIDX, "r4"),
                        (N3F_SIGNS, "r5"),
                    ]
                )
            args.extend(
                [
                    (base.N3_CONST_COLID_BASE + col * 64, "r6"),
                    (N3F_Q + col * base.BLOCK_BYTES, "r7"),
                ]
            )
            _set_regs(asm, args, settle=not packed)
            asm.call_label("sub_n3f_first_edge" if first else "sub_n3f_scan_edge")
            first = False
            asm.nop(2)

        asm.call_label("sub_n3f_scale_row")
        asm.nop(2)
        reload_row = True
        for col, shift in enumerate(base_row):
            if shift < 0:
                continue
            lq_base = N3F_LQ + col * EXT_BYTES
            # The generator knows the cyclic order at each edge. Only
            # the final nonzero shift needs an inverse copy before parity.
            restore = last_row[col] == row and shift != 0
            dst = N3F_CHECK if restore else lq_base
            stored_shift[col] = 0 if restore else shift
            asm.mov32_r(dst + copy_bytes, "g6")
            args = [(N3F_Q + col * base.BLOCK_BYTES, "r0")]
            if reload_row or not packed:
                args.extend(
                    [
                        (N3F_MIN1, "r1"),
                        (N3F_MIN2, "r2"),
                        (N3F_MINIDX, "r3"),
                        (N3F_SIGNS, "r4"),
                    ]
                )
            args.extend([(base.N3_CONST_COLID_BASE + col * 64, "r5"), (dst, "r6")])
            if reload_row or not packed:
                args.append((lr[row, col], "r7"))
            _set_regs(asm, args, settle=not packed)
            reload_row = restore  # inverse copy below consumes r1 and r2
            asm.call_label("sub_n3f_check_edge")
            asm.nop(2)
            if restore:
                _set_regs(
                    asm,
                    [
                        (dst + (z - shift) * 4, "r0"),
                        (lq_base, "r1"),
                        (lq_base + copy_bytes, "r2"),
                    ],
                )
                asm.call_label("sub_n3f_restore_col")
                asm.nop(2)

    assert not any(stored_shift)
    if initial_parity:
        asm.mov32_r(N3F_LQ + 23 * EXT_BYTES, "g5")
        asm.label(p + "_check_signs")
    base.emit_syndrome_check(
        asm,
        matrix,
        lq=N3F_LQ,
        stride=EXT_BYTES,
        scratch=N3F_SYNDROME,
        prefix=p,
        duplicated=True,
        z=z,
        parity_reg=13 if initial_parity else None,
    )

    _set_reg(asm, N3F_HEADER + 16, "r7")
    asm.nop(2)
    asm.mov32_d(1, 0)
    asm.nop(4)
    asm.stw(0, 7, post_inc=False)
    asm.br(f"{p}_output")
    asm.nop(2)

    asm.label(f"{p}_syndrome_bad")
    if initial_parity:
        # A failed initial check spends no iteration and cannot change
        # the soft evidence used by the ordinary layered decoder.
        _set_reg(asm, N3F_HEADER + 4, "r7")
        asm.ldw(7, 0)
        asm.nop(5)
        asm.cmp_eq_zero(0, pr=0)
        asm.nop(2)
        asm.br(p + "_soft_init", cc="pr0")
        asm.nop(2)
    _set_reg(asm, N3F_HEADER, "r7")
    asm.nop(2)
    asm.ldw(7, 0, post_inc=False)
    asm.nop(5)
    asm.sub_imm(0, 1, 0)
    asm.nop(4)
    asm.stw(0, 7, post_inc=False)
    asm.cmp_eq_zero(0, pr=0)
    asm.nop(2)
    asm.br(f"{p}_output", cc="pr0")
    asm.nop(2)
    # An iteration boundary has no live vector lanes. A cooperative caller
    # may return to the dispatcher here and reload the vector configuration
    # before entering iter_start again. LQ, LR and the budget stay in DMEM.
    asm.br(retry_label or f"{p}_iter_start")
    asm.nop(2)

    asm.label(f"{p}_output")
    _set_reg(asm, N3F_HEADER + 12, "r7")
    asm.ldw(7, 1, post_inc=False)
    asm.nop(5)
    asm.mov_d_to_r(1, 1)
    asm.mov32_r(base.N3_CONST_VEC0, "r7")
    asm.nop(2)
    asm.vlddw(7, "vo1", mode="s0")
    for col in range(12):
        _set_reg(asm, N3F_LQ + col * EXT_BYTES, "r0")
        if resident_lq:
            # The final vector ends exactly at the information boundary.
            # Overlap the previous store rather than padding the compact
            # stream or reading shortened bits from the following column.
            full, tail = divmod(z, 16)
            asm.mov32_r(tail * 4, "s1")
            asm.nop(3)
            for lane in range(full + 1):
                mode = "s1" if lane == full - 1 else "s0"
                asm.vlddw(0, lane, mode=mode)
            for lane in range(full + 1):
                asm.vshiftw(lane, 0, lane)
            for lane in range(full + 1):
                asm.vsub32("vo1", lane, lane)
            for lane in range(full + 1):
                mode = "s1" if lane == full - 1 else "s0"
                asm.vstdw(lane, 1, mode=mode)
            continue
        asm.mov32_d(4, 0)
        asm.nop(6)
        asm.mov_lci0(0)
        asm.nop(3)
        end_label = f"{p}_out_c{col}_vec_end"
        asm.bkrep(end_label)
        asm.vlddw(0, "vi0", mode="s0")
        asm.vshiftw("vi0", 0, "vi1")
        asm.nop(2)
        asm.vsub32("vo1", "vi1", "vi2")
        asm.label(end_label)
        asm.vstdw("vi2", 1, mode="s0")
        asm.nop(2)
        asm.ldw(0, 3, post_inc=False)
        asm.nop(5)
        asm.shift(3, -31, 3)
        asm.nop(4)
        asm.neg(3, 3)
        asm.nop(4)
        asm.stw(3, 1, post_inc=True)

    _set_reg(asm, N3F_HEADER + 16, "r7")
    asm.nop(2)
    asm.ldw(7, 0, post_inc=False)
    asm.nop(5)
    asm.br(done_label)
    asm.nop(2)

    asm.label(f"{p}_expand_only")
    asm.mov32_d(0, 0)
    asm.br(done_label)
    asm.nop(2)
