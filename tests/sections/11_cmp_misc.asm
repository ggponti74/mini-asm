        ; ---- 11: CMPA / CMPI / MOVEA / NOP ----------------------
        moveq   #11, d3
        nop
        lea     buf, a0
        lea     buf, a1
        cmpa.l  a0, a1
        bne     fail
        move.l  #5, a0
        cmpa.l  #5, a0
        bne     fail
        cmpi.w  #7, d3              ; d3 = 11 here, so NOT equal
        beq     fail

        ; ---- 12: EXG / PEA / LINK / UNLK -------------------------
        move.l  #$11223344, d0
        move.l  #$55667788, d1
        exg     d0, d1
        cmp.l   #$55667788, d0
        bne     fail
        cmp.l   #$11223344, d1
        bne     fail

        lea     buf, a2
        lea     buf2, a3
        exg     a2, a3
        lea     buf2, a0
        cmpa.l  a0, a2
        bne     fail
        lea     buf, a0
        cmpa.l  a0, a3
        bne     fail

        lea     buf, a0
        lea     buf2, a7
        pea     (a0)
        lea     buf2, a1
        subq.l  #4, a1
        cmpa.l  a1, a7
        bne     fail
        move.l  (a7), d1
        move.l  #buf, d2
        cmp.l   d2, d1
        bne     fail

        lea     buf2, a7
        move.l  #$12345678, a6
        link    a6, #-4
        lea     buf2, a0
        subq.l  #4, a0
        cmpa.l  a0, a6
        bne     fail
        move.l  (a6), d1
        move.l  #$12345678, d2
        cmp.l   d2, d1
        bne     fail
        lea     buf2, a0
        subq.l  #8, a0
        cmpa.l  a0, a7
        bne     fail
        unlk    a6
        lea     buf2, a0
        cmpa.l  a0, a7
        bne     fail
        cmpa.l  d2, a6
        bne     fail

        ; Mixed data/address EXG form (the third 68000 EXG encoding).
        move.l  #$13579BDF, d2
        move.l  #$2468ACE0, a4
        exg     d2, a4
        cmp.l   #$2468ACE0, d2
        bne     fail
        cmpa.l  #$13579BDF, a4
        bne     fail

        ; PEA with a displacement effective address.
        lea     buf, a0
        lea     buf2, a7
        pea     4(a0)
        lea     buf2, a1
        subq.l  #4, a1
        cmpa.l  a1, a7
        bne     fail
        move.l  (a7), d1
        lea     buf, a2
        addq.l  #4, a2
        cmp.l   a2, d1
        bne     fail
