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

        ; ---- ADDA / SUBA address arithmetic -----------------------
        ; Word sources are sign-extended; long sources are used in full.
        movea.l #$1000, a2
        adda.w  #$FFFE, a2
        cmpa.l  #$0FFE, a2
        bne     fail

        movea.l #$1000, a2
        adda.l  #$12345678, a2
        cmpa.l  #$12346678, a2
        bne     fail

        movea.l #$1000, a2
        moveq   #$20, d2
        adda.w  d2, a2
        cmpa.l  #$1020, a2
        bne     fail

        movea.l #$1000, a2
        movea.l #$30, a3
        adda.l  a3, a2
        cmpa.l  #$1030, a2
        bne     fail

        lea     buf, a0
        move.l  #$40, (a0)
        movea.l #$1000, a2
        adda.l  (a0), a2
        cmpa.l  #$1040, a2
        bne     fail

        ; ADDA must leave the condition codes unchanged.
        moveq   #0, d2
        cmp.l   #0, d2
        movea.l #$1000, a2
        adda.l  #1, a2
        beq     adda_flags_ok
        bra     fail
adda_flags_ok:

        movea.l #$1000, a2
        suba.w  #$FFFE, a2
        cmpa.l  #$1002, a2
        bne     fail

        movea.l #$2000, a2
        suba.l  #$12345678, a2
        cmpa.l  #$EDCBA988, a2
        bne     fail

        movea.l #$1000, a2
        moveq   #$20, d2
        suba.w  d2, a2
        cmpa.l  #$0FE0, a2
        bne     fail

        movea.l #$1000, a2
        movea.l #$30, a3
        suba.l  a3, a2
        cmpa.l  #$0FD0, a2
        bne     fail

        lea     buf, a0
        move.l  #$40, (a0)
        movea.l #$1000, a2
        suba.l  (a0), a2
        cmpa.l  #$0FC0, a2
        bne     fail

        ; SUBA also preserves the condition codes.
        moveq   #0, d2
        cmp.l   #0, d2
        movea.l #$1000, a2
        suba.l  #1, a2
        beq     suba_flags_ok
        bra     fail
suba_flags_ok:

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

        ; ---- 13: complete Scc condition matrix --------------------
        ; Z=1, C=N=V=0: verify every documented Scc condition and
        ; that the instruction preserves the upper 24 bits of D0.
        move.l  #$12345678, d0
        cmp.l   #$12345678, d0
        st      d0
        cmp.l   #$123456FF, d0
        bne     fail

        move.l  #$12345678, d0
        cmp.l   #$12345678, d0
        sf      d0
        cmp.l   #$12345600, d0
        bne     fail

        move.l  #$12345678, d0
        cmp.l   #$12345678, d0
        shi     d0
        cmp.l   #$12345600, d0
        bne     fail
        move.l  #$12345678, d0
        cmp.l   #$12345678, d0
        sls     d0
        cmp.l   #$123456FF, d0
        bne     fail

        move.l  #$12345678, d0
        cmp.l   #$12345678, d0
        scc     d0
        cmp.l   #$123456FF, d0
        bne     fail
        move.l  #$12345678, d0
        cmp.l   #$12345678, d0
        shs     d0
        cmp.l   #$123456FF, d0
        bne     fail
        move.l  #$12345678, d0
        cmp.l   #$12345678, d0
        scs     d0
        cmp.l   #$12345600, d0
        bne     fail
        move.l  #$12345678, d0
        cmp.l   #$12345678, d0
        slo     d0
        cmp.l   #$12345600, d0
        bne     fail

        move.l  #$12345678, d0
        cmp.l   #$12345678, d0
        sne     d0
        cmp.l   #$12345600, d0
        bne     fail
        move.l  #$12345678, d0
        cmp.l   #$12345678, d0
        seq     d0
        cmp.l   #$123456FF, d0
        bne     fail
        move.l  #$12345678, d0
        cmp.l   #$12345678, d0
        svc     d0
        cmp.l   #$123456FF, d0
        bne     fail
        move.l  #$12345678, d0
        cmp.l   #$12345678, d0
        svs     d0
        cmp.l   #$12345600, d0
        bne     fail
        move.l  #$12345678, d0
        cmp.l   #$12345678, d0
        spl     d0
        cmp.l   #$123456FF, d0
        bne     fail
        move.l  #$12345678, d0
        cmp.l   #$12345678, d0
        smi     d0
        cmp.l   #$12345600, d0
        bne     fail
        move.l  #$12345678, d0
        cmp.l   #$12345678, d0
        sge     d0
        cmp.l   #$123456FF, d0
        bne     fail
        move.l  #$12345678, d0
        cmp.l   #$12345678, d0
        slt     d0
        cmp.l   #$12345600, d0
        bne     fail
        move.l  #$12345678, d0
        cmp.l   #$12345678, d0
        sgt     d0
        cmp.l   #$12345600, d0
        bne     fail
        move.l  #$12345678, d0
        cmp.l   #$12345678, d0
        sle     d0
        cmp.l   #$123456FF, d0
        bne     fail

        ; ---- 14: DBcc condition matrix and branch/decrement paths --
        ; With Z=1, each true condition leaves D0 unchanged; each false
        ; condition decrements its low word from 0 to $FFFF.
        moveq   #0, d1
        cmp.l   #0, d1
        moveq   #0, d0
        dbt     d0, dbcc_t_done
dbcc_t_done:
        cmp.l   #0, d0
        bne     fail

        moveq   #0, d0
        dbf     d0, dbcc_f_done
dbcc_f_done:
        cmp.l   #$0000FFFF, d0
        bne     fail

        moveq   #0, d0
        dbhi    d0, dbcc_hi_done
dbcc_hi_done:
        cmp.l   #$0000FFFF, d0
        bne     fail
        moveq   #0, d0
        dbls    d0, dbcc_ls_done
dbcc_ls_done:
        cmp.l   #0, d0
        bne     fail
        moveq   #0, d0
        dbcc    d0, dbcc_cc_done
dbcc_cc_done:
        cmp.l   #0, d0
        bne     fail
        moveq   #0, d0
        dbhs    d0, dbcc_hs_done
dbcc_hs_done:
        cmp.l   #0, d0
        bne     fail
        moveq   #0, d0
        dbcs    d0, dbcc_cs_done
dbcc_cs_done:
        cmp.l   #$0000FFFF, d0
        bne     fail
        moveq   #0, d0
        dblo    d0, dbcc_lo_done
dbcc_lo_done:
        cmp.l   #$0000FFFF, d0
        bne     fail
        moveq   #0, d0
        dbne    d0, dbcc_ne_done
dbcc_ne_done:
        cmp.l   #$0000FFFF, d0
        bne     fail
        moveq   #0, d0
        dbeq    d0, dbcc_eq_done
dbcc_eq_done:
        cmp.l   #0, d0
        bne     fail
        moveq   #0, d0
        dbvc    d0, dbcc_vc_done
dbcc_vc_done:
        cmp.l   #0, d0
        bne     fail
        moveq   #0, d0
        dbvs    d0, dbcc_vs_done
dbcc_vs_done:
        cmp.l   #$0000FFFF, d0
        bne     fail
        moveq   #0, d0
        dbpl    d0, dbcc_pl_done
dbcc_pl_done:
        cmp.l   #0, d0
        bne     fail
        moveq   #0, d0
        dbmi    d0, dbcc_mi_done
dbcc_mi_done:
        cmp.l   #$0000FFFF, d0
        bne     fail
        moveq   #0, d0
        dbge    d0, dbcc_ge_done
dbcc_ge_done:
        cmp.l   #0, d0
        bne     fail
        moveq   #0, d0
        dblt    d0, dbcc_lt_done
dbcc_lt_done:
        cmp.l   #$0000FFFF, d0
        bne     fail
        moveq   #0, d0
        dbgt    d0, dbcc_gt_done
dbcc_gt_done:
        cmp.l   #$0000FFFF, d0
        bne     fail
        moveq   #0, d0
        dble    d0, dbcc_le_done
dbcc_le_done:
        cmp.l   #0, d0
        bne     fail

        ; Z=0 makes DBEQ false: decrement and branch while the count
        ; remains non-negative.
        moveq   #0, d1
        cmp.l   #1, d1
        moveq   #2, d0
        dbeq    d0, dbcc_taken
        bra     fail
dbcc_taken:
        cmp.l   #1, d0
        bne     fail

        ; ---- 15: Scc memory effective-address forms ----------------
        ; Scc writes one byte, leaves the rest of memory alone, and
        ; preserves the condition codes.
        lea     buf, a0
        move.l  #$11223344, (a0)
        moveq   #0, d1
        cmp.l   #1, d1              ; Z=0
        sne     (a0)
        bne     fail                ; Scc must preserve Z=0
        move.b  (a0), d2
        cmp.b   #$FF, d2
        bne     fail
        move.l  (a0), d2
        cmp.l   #$FF223344, d2
        bne     fail

        lea     buf, a0
        move.l  #$11223344, (a0)
        moveq   #0, d1
        cmp.l   #0, d1              ; Z=1
        sf      (a0)+
        bne     fail                ; Scc must preserve Z=1
        lea     buf, a1
        addq.l  #1, a1
        cmpa.l  a1, a0              ; post-increment by one byte
        bne     fail
        lea     buf, a1
        move.l  (a1), d2
        cmp.l   #$00223344, d2
        bne     fail

        lea     buf, a0
        move.l  #$11223344, (a0)
        addq.l  #1, a0
        moveq   #0, d1
        cmp.l   #1, d1              ; Z=0
        st      -(a0)
        bne     fail
        lea     buf, a1
        cmpa.l  a1, a0              ; pre-decrement by one byte
        bne     fail
        move.l  (a0), d2
        cmp.l   #$FF223344, d2
        bne     fail

        lea     buf, a0
        move.l  #$11223344, (a0)
        moveq   #0, d1
        cmp.l   #0, d1              ; Z=1
        st      2(a0)
        bne     fail
        move.l  (a0), d2
        cmp.l   #$1122FF44, d2
        bne     fail
