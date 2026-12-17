; ---- 41: MOVEP spaced-byte word/long transfers ----------------------
        moveq   #41, d3
MPOFF   equ     2

        ; Memory to Dn: .w replaces only the low word.
        lea     buf, a0
        move.b  #$12, 0(a0)
        move.b  #$34, 2(a0)
        move.l  #$ABCD5678, d0
        movep.w 0(a0), d0
        cmp.l   #$ABCD1234, d0
        bne     fail

        ; Memory to Dn: .l assembles four bytes at even offsets.
        lea     buf, a0
        move.b  #$11, 0(a0)
        move.b  #$22, 2(a0)
        move.b  #$33, 4(a0)
        move.b  #$44, 6(a0)
        movep.l 0(a0), d1
        cmp.l   #$11223344, d1
        bne     fail

        ; Dn to memory: .w writes only the low word, most-significant byte first.
        lea     buf, a0
        move.b  #$55, 1(a0)
        move.b  #$66, 3(a0)
        move.l  #$1234ABCD, d0
        movep.w d0, 0(a0)
        move.b  0(a0), d1
        cmp.b   #$AB, d1
        bne     fail
        move.b  2(a0), d1
        cmp.b   #$CD, d1
        bne     fail
        move.b  1(a0), d1
        cmp.b   #$55, d1
        bne     fail
        move.b  3(a0), d1
        cmp.b   #$66, d1
        bne     fail

        ; Dn to memory: .l writes four spaced bytes; read them back.
        lea     buf2, a3
        move.l  #$89ABCDEF, d2
        movep.l d2, MPOFF(a3)
        movep.l MPOFF(a3), d1
        cmp.l   #$89ABCDEF, d1
        bne     fail
        move.b  MPOFF(a3), d1
        cmp.b   #$89, d1
        bne     fail
        move.b  4(a3), d1
        cmp.b   #$AB, d1
        bne     fail
        move.b  6(a3), d1
        cmp.b   #$CD, d1
        bne     fail
        move.b  8(a3), d1
        cmp.b   #$EF, d1
        bne     fail

        ; MOVEP must leave condition codes unchanged in both directions.
        moveq   #0, d2
        cmp.l   #0, d2
        movep.w 0(a0), d1
        bne     fail
        move.l  #$12345678, d2
        cmp.l   #$12345678, d2
        movep.l d2, 0(a0)
        bne     fail

        ; d16(An) is used as an address only; An itself is unchanged.
        lea     buf, a0
        movep.w d2, 4(a0)
        lea     buf, a1
        cmpa.l  a1, a0
        bne     fail
