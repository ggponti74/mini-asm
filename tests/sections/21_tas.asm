; ---- 42: TAS byte test-and-set --------------------------------------
        moveq   #42, d3

        ; Register form: flags describe the byte before bit 7 is set.
        moveq   #0, d0
        tas.b   d0
        beq     tas_zero_ok
        bra     fail
tas_zero_ok:
        bmi     fail
        bvc     tas_zero_v_ok
        bra     fail
tas_zero_v_ok:
        bcc     tas_zero_c_ok
        bra     fail
tas_zero_c_ok:
        cmp.l   #$00000080, d0
        bne     fail

        ; Clear pre-existing C and V while deriving N/Z from the old byte.
        move.l  #$80000000, d0
        add.l   #-1, d0               ; result $7FFFFFFF, C=1 and V=1
        tas.b   d0                    ; original low byte $FF
        bvs     fail
        bcs     fail
        bpl     fail
        beq     fail
        cmp.l   #$7FFFFFFF, d0
        bne     fail

        ; Nonzero positive input: Z=0, N=0, and the result is $FF.
        moveq   #$7F, d1
        tas     d1
        beq     fail
        bmi     fail
        cmp.l   #$000000FF, d1
        bne     fail

        ; Negative input stays negative; TAS does not clear an existing bit.
        move.l  #$00000080, d2
        tas.b   d2
        bpl     fail
        beq     fail
        cmp.l   #$00000080, d2
        bne     fail

        ; Memory postincrement: update one byte and advance An by one.
        lea     buf, a0
        move.b  #$01, (a0)
        tas.b   (a0)+
        bne     fail
        bmi     fail
        lea     buf+1, a1
        cmpa.l  a1, a0
        bne     fail
        move.b  -1(a1), d0
        cmp.b   #$81, d0
        bne     fail

        ; Displacement form and predecrement both operate on the addressed byte.
        lea     buf2, a2
        move.b  #$22, 3(a2)
        tas     3(a2)
        move.b  3(a2), d0
        cmp.b   #$A2, d0
        bne     fail
        move.b  #$11, 2(a2)
        lea     buf2+3, a3
        tas.b   -(a3)
        move.b  (a3), d0
        cmp.b   #$91, d0
        bne     fail
