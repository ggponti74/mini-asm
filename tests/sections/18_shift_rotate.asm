; ---- 39: 68K shift and rotate matrix ----------------------------
        moveq   #39, d3
        ; Register forms: byte/word writes preserve upper bits, long forms
        ; operate on all 32 bits, and both immediate and register counts work.
        move.l  #$12345681, d0
        lsl.b   #1, d0
        cmp.l   #$12345602, d0
        bne     fail
        move.l  #$12345681, d0
        lsr.b   #1, d0
        cmp.l   #$12345640, d0
        bne     fail
        move.l  #$12345681, d0
        asr.b   #1, d0
        cmp.l   #$123456C0, d0
        bne     fail
        move.l  #$12345641, d0
        asl.b   #2, d0
        cmp.l   #$12345604, d0
        bne     fail
        move.l  #$12345681, d0
        rol.b   #1, d0
        cmp.l   #$12345603, d0
        bne     fail
        move.l  #$12345681, d0
        ror.b   #1, d0
        cmp.l   #$123456C0, d0
        bne     fail

        move.l  #$12348001, d0
        lsl.w   #1, d0
        cmp.l   #$12340002, d0
        bne     fail
        move.l  #$12348001, d0
        lsr.w   #1, d0
        cmp.l   #$12344000, d0
        bne     fail
        move.l  #$12348001, d0
        asr.w   #1, d0
        cmp.l   #$1234C000, d0
        bne     fail
        move.l  #$12344001, d0
        asl.w   #2, d0
        cmp.l   #$12340004, d0
        bne     fail
        move.l  #$12348001, d0
        rol.w   #1, d0
        cmp.l   #$12340003, d0
        bne     fail
        move.l  #$12348001, d0
        ror.w   #1, d0
        cmp.l   #$1234C000, d0
        bne     fail

        move.l  #$80000001, d0
        lsl.l   #1, d0
        cmp.l   #$00000002, d0
        bne     fail
        move.l  #$80000001, d0
        lsr.l   #1, d0
        cmp.l   #$40000000, d0
        bne     fail
        move.l  #$80000001, d0
        asr.l   #1, d0
        cmp.l   #$C0000000, d0
        bne     fail
        move.l  #$40000001, d0
        asl.l   #2, d0
        cmp.l   #$00000004, d0
        bne     fail
        move.l  #$80000001, d0
        rol.l   #1, d0
        cmp.l   #$00000003, d0
        bne     fail
        move.l  #$80000001, d0
        ror.l   #1, d0
        cmp.l   #$C0000000, d0
        bne     fail

        ; Register counts, including zero and the 64-count modulo boundary.
        moveq   #3, d1
        move.l  #$12345601, d0
        lsl.b   d1, d0
        cmp.l   #$12345608, d0
        bne     fail
        moveq   #0, d1
        move.l  #$12345681, d0
        lsr.b   d1, d0
        cmp.l   #$12345681, d0
        bne     fail
        moveq   #64, d1
        move.l  #$12345681, d0
        rol.b   d1, d0
        cmp.l   #$12345681, d0
        bne     fail
        moveq   #5, d1
        move.l  #$12348000, d0
        asr.w   d1, d0
        cmp.l   #$1234FC00, d0
        bne     fail
        moveq   #4, d1
        move.l  #$80000001, d0
        ror.l   d1, d0
        cmp.l   #$18000000, d0
        bne     fail
        moveq   #7, d1
        move.l  #$00000001, d0
        asl.l   d1, d0
        cmp.l   #$00000080, d0
        bne     fail

        ; A count of eight and a count of 32 exercise byte/long boundaries.
        moveq   #8, d1
        move.l  #$12345601, d0
        lsl.b   d1, d0
        cmp.l   #$12345600, d0
        bne     fail
        moveq   #32, d1
        move.l  #$80000001, d0
        lsr.l   d1, d0
        cmp.l   #$00000000, d0
        bne     fail

        ; Memory forms are word-sized and shift exactly one bit.
        lea     buf, a0
        move.w  #$4001, (a0)
        lsl.w   (a0)
        move.w  (a0), d0
        cmp.w   #$8002, d0
        bne     fail
        lea     buf, a0
        move.w  #$8001, (a0)
        lsr.w   (a0)+
        lea     buf, a1
        addq.l  #2, a1
        cmpa.l  a1, a0
        bne     fail
        lea     buf, a1
        move.w  (a1), d0
        cmp.w   #$4000, d0
        bne     fail
        lea     buf, a0
        move.w  #$8001, 2(a0)
        addq.l  #4, a0
        asr.w   -(a0)
        move.w  (a0), d0
        cmp.w   #$C000, d0
        bne     fail
        lea     buf, a0
        move.w  #$4001, 4(a0)
        asl.w   4(a0)
        move.w  4(a0), d0
        cmp.w   #$8002, d0
        bne     fail
        lea     buf, a0
        move.w  #$8001, (a0)
        rol.w   (a0)
        move.w  (a0), d0
        cmp.w   #$0003, d0
        bne     fail
        lea     buf, a0
        move.w  #$8001, 2(a0)
        ror.w   2(a0)
        move.w  2(a0), d0
        cmp.w   #$C000, d0
        bne     fail

        ; Invalid memory sizes and counts are rejected consistently.
