; ---- 40: unary and bit-manipulation instruction matrix ----------------
        moveq   #40, d3

        ; NOT preserves the unaffected upper bits for byte/word sizes.
        move.l  #$12345600, d0
        not.b   d0
        cmp.l   #$123456FF, d0
        bne     fail
        move.l  #$12340000, d0
        not.w   d0
        cmp.l   #$1234FFFF, d0
        bne     fail
        move.l  #$12345678, d0
        not.l   d0
        cmp.l   #$EDCBA987, d0
        bne     fail

        ; NEG is sized, including the signed minimum word boundary.
        move.l  #$12345601, d0
        neg.b   d0
        cmp.l   #$123456FF, d0
        bne     fail
        move.l  #$12348001, d0
        neg.w   d0
        cmp.l   #$12347FFF, d0
        bne     fail
        move.l  #1, d0
        neg.l   d0
        cmp.l   #$FFFFFFFF, d0
        bne     fail
        move.l  #$12345678, d0
        swap    d0
        cmp.l   #$56781234, d0
        bne     fail
        swap    d0
        cmp.l   #$12345678, d0
        bne     fail

        ; EXT.W sign-extends the low byte into the low word only.
        move.l  #$12340080, d0
        ext.w   d0
        cmp.l   #$1234FF80, d0
        bne     fail
        ; EXT.L sign-extends the low word into the full long.
        move.l  #$12348001, d0
        ext.l   d0
        cmp.l   #$FFFF8001, d0
        bne     fail

        ; Register bit operations use modulo-32 bit numbers and long size.
        move.l  #$00000002, d0
        btst    #1, d0
        beq     fail
        btst    #0, d0
        bne     fail
        moveq   #33, d1
        btst    d1, d0
        beq     fail                    ; 33 selects bit 1
        bset    #7, d0
        cmp.l   #$00000082, d0
        bne     fail
        bclr    #1, d0
        cmp.l   #$00000080, d0
        bne     fail
        bchg    #7, d0
        cmp.l   #0, d0
        bne     fail
        moveq   #31, d1
        bset    d1, d0
        cmp.l   #$80000000, d0
        bne     fail
        btst    d1, d0
        beq     fail

        ; BTST changes Z only; BSET/BCLR/BCHG also leave the tested
        ; destination value untouched/updated as appropriate.
        move.l  #$00000001, d0
        btst    #0, d0
        beq     fail
        move.l  #$00000001, d0
        btst    #1, d0
        bne     fail
        bset    #1, d0
        bne     fail
        cmp.l   #3, d0
        bne     fail

        ; Memory bit operations are byte-sized and use modulo-8 bit numbers.
        lea     buf, a0
        move.b  #$02, (a0)
        btst    #1, (a0)
        beq     fail
        btst    #0, (a0)
        bne     fail
        btst    #9, (a0)                ; 9 selects bit 1
        beq     fail
        bset    #7, (a0)
        move.b  (a0), d0
        cmp.b   #$82, d0
        bne     fail
        bclr    #1, (a0)
        move.b  (a0), d0
        cmp.b   #$80, d0
        bne     fail
        bchg    #7, (a0)
        move.b  (a0), d0
        cmp.b   #0, d0
        bne     fail

        ; Register-supplied bit numbers work for memory operands too.
        moveq   #10, d1
        lea     buf, a0
        move.b  #$04, (a0)
        btst    d1, (a0)                ; 10 selects bit 2
        beq     fail
        bclr    d1, (a0)
        move.b  (a0), d0
        cmp.b   #0, d0
        bne     fail
        bset    #3, (a0)+
        lea     buf, a1
        addq.l  #1, a1
        cmpa.l  a1, a0
        bne     fail
        move.b  -1(a1), d0
        cmp.b   #$08, d0
        bne     fail
        bchg    #3, -1(a1)
        move.b  -1(a1), d0
        cmp.b   #0, d0
        bne     fail
