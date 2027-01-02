# SPDX-License-Identifier: MIT
"""Bounded DDMA polling for the resident OpenOFDM-based receiver."""

import ceva_asm as ca

# The M7 owns the 64-byte USB header immediately before this payload.
# Both receivers share the same staging area (see ap_rx.h).
USB_PAYLOAD = 0x7330B040
DDMA_WRITE = 0x40000000


def emit_sub_ddma(
    asm: ca.CevaAsm, is_out: bool, label: str, *, max_polls: int = 0, split: bool = False
) -> None:
    """
    Leaf 128-bit hardware DDMA subroutine.
      - IN  (`is_out=False`): a0 = ext_shareram, a1 = dmem, a2 = nbytes
      - OUT (`is_out=True`) : a0 = dmem, a1 = ext_shareram, a2 = nbytes
    Uses CPM 0x1C (EXT), 0x20 (INT), 0x24 (CTL = 0x1C000000 IN / 0x5C000000 OUT | nbytes).
    With a poll budget the caller must reject a3 == 0 before using the buffer.
    Never issue another transfer after a timeout. The engine may still be busy.
    Split mode emits two leaves. The caller must finish the outstanding read
    via <label>_poll before reusing the block or submitting another transfer.
    """
    asm.label(label)
    ext_a = 1 if is_out else 0
    int_a = 0 if is_out else 1
    ctl = 0x1C000000 | (DDMA_WRITE if is_out else 0)

    asm.mov_d_to_r(9, ext_a)  # g1 = ext_addr
    asm.mov12_r(0x01C, "r1")  # CPM 0x1C = DDMA_EXT
    asm.nop(2)
    asm.cpm_out("g1", 1)

    asm.mov_d_to_r(9, int_a)  # g1 = int_dmem_addr
    asm.mov12_r(0x020, "r1")  # CPM 0x20 = DDMA_INT
    asm.nop(2)
    asm.cpm_out("g1", 1)

    asm.mov32_d(ctl, 3)
    asm.nop(4)
    asm.bor(2, 3)  # a3 = ctl | nbytes
    asm.nop(4)
    asm.mov_d_to_r(9, 3)  # g1 = ctl | nbytes
    asm.mov12_r(0x024, "r1")  # CPM 0x24 = DDMA_CTL
    asm.nop(2)
    asm.cpm_out("g1", 1)
    if split:
        assert not is_out and max_polls
        asm.nop(12)
        asm.ret()
        asm.nop(2)
        asm.label(f"{label}_poll")
        asm.mov12_r(0x024, "r1")
    if max_polls:
        assert 1 < max_polls < 2**31
        asm.mov32_d(max_polls, 3)
    asm.nop(12 - bool(max_polls))  # wait for DDMA engine to assert busy bit 29

    wlbl = f"{label}_wait"
    asm.label(wlbl)
    asm.cpm_in(1, "g1")  # SC.in{dw,cpm} (r1), g1 (0xB3B8 0xA121)
    if max_polls:
        asm.sub_imm(3, 1, 3)
        asm.nop(5)
        asm.cmp_eq_zero(3, pr=0)
        asm.tsts_bit(1, 29, "prs0")
        asm.nop(1)
        asm.br_abs(f"{label}_return", cc="pr0")
        asm.nop(2)
    else:
        asm.nop(6)  # silicon: SC.in{dw,cpm} latency = 7 packets
        asm.tsts_bit(1, 29, "prs0")
    asm.nop(1)
    asm.br_abs(wlbl, cc="prs0")
    asm.nop(2)
    if max_polls:
        asm.label(f"{label}_return")
    asm.ret()
    asm.nop(2)
