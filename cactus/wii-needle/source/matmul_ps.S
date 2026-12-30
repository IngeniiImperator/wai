// Broadway (Gekko/750CL) paired-single kernels for WNL1 int8 & int4 (group_size=32).
// Includes HID2 (LSQE|PSE) + GQR7 (signed int8, scale=0) + isync barriers on every entry,
// volatile-only FPR usage (f0-f13), and strict EABI 16-byte stack frame alignment.

    .text
    .align 2

// void matmul_q8_ps(float *xout, const float *x, const int8_t *w, const float *ws, int n, int d)
    .globl matmul_q8_ps
    .type matmul_q8_ps, @function
matmul_q8_ps:
    cmpwi   8, 0
    blelr
    cmpwi   7, 32
    bltlr
    mfspr   0, 920
    oris    0, 0, 0xA000
    mtspr   920, 0
    isync
    lis     0, 0x0006
    ori     0, 0, 0x0006
    mtspr   919, 0
    isync
    stwu    1, -16(1)
    li      0, 0
    stw     0, 8(1)
    stw     0, 12(1)
    psq_l   13, 8(1), 0, 0
    srwi    9, 7, 5
.Lq8row:
    mr      10, 4
    mtctr   9
    ps_mr   12, 13
.Lq8grp:
    psq_l   0, 0(5), 0, 7
    psq_l   1, 0(10), 0, 0
    ps_mul  8, 0, 1
    psq_l   2, 2(5), 0, 7
    psq_l   3, 8(10), 0, 0
    ps_mul  9, 2, 3
    psq_l   4, 4(5), 0, 7
    psq_l   5, 16(10), 0, 0
    ps_mul  10, 4, 5
    psq_l   6, 6(5), 0, 7
    psq_l   7, 24(10), 0, 0
    ps_mul  11, 6, 7
    psq_l   0, 8(5), 0, 7
    psq_l   1, 32(10), 0, 0
    ps_madd 8, 0, 1, 8
    psq_l   2, 10(5), 0, 7
    psq_l   3, 40(10), 0, 0
    ps_madd 9, 2, 3, 9
    psq_l   4, 12(5), 0, 7
    psq_l   5, 48(10), 0, 0
    ps_madd 10, 4, 5, 10
    psq_l   6, 14(5), 0, 7
    psq_l   7, 56(10), 0, 0
    ps_madd 11, 6, 7, 11
    psq_l   0, 16(5), 0, 7
    psq_l   1, 64(10), 0, 0
    ps_madd 8, 0, 1, 8
    psq_l   2, 18(5), 0, 7
    psq_l   3, 72(10), 0, 0
    ps_madd 9, 2, 3, 9
    psq_l   4, 20(5), 0, 7
    psq_l   5, 80(10), 0, 0
    ps_madd 10, 4, 5, 10
    psq_l   6, 22(5), 0, 7
    psq_l   7, 88(10), 0, 0
    ps_madd 11, 6, 7, 11
    psq_l   0, 24(5), 0, 7
    psq_l   1, 96(10), 0, 0
    ps_madd 8, 0, 1, 8
    psq_l   2, 26(5), 0, 7
    psq_l   3, 104(10), 0, 0
    ps_madd 9, 2, 3, 9
    psq_l   4, 28(5), 0, 7
    psq_l   5, 112(10), 0, 0
    ps_madd 10, 4, 5, 10
    psq_l   6, 30(5), 0, 7
    psq_l   7, 120(10), 0, 0
    ps_madd 11, 6, 7, 11
    lfs     0, 0(6)
    ps_add  8, 8, 9
    ps_add  10, 10, 11
    addi    5, 5, 32
    addi    10, 10, 128
    ps_add  8, 8, 10
    addi    6, 6, 4
    ps_madds0 12, 8, 0, 12
    bdnz    .Lq8grp
    ps_sum0 12, 12, 12, 12
    stfs    12, 0(3)
    addi    3, 3, 4
    addic.  8, 8, -1
    bne     .Lq8row
    addi    1, 1, 16
    blr
    .size matmul_q8_ps, .-matmul_q8_ps

// void matmul_q8_ps_x4(float *xout, const float *x, const int8_t *w, const float *ws, int n, int d, int gs)
    .align 2
    .globl matmul_q8_ps_x4
    .type matmul_q8_ps_x4, @function
matmul_q8_ps_x4:
    srawi.  8, 8, 2
    blelr
    cmpwi   9, 4
    bltlr
    cmpw    7, 9
    bltlr
    mfspr   0, 920
    oris    0, 0, 0xA000
    mtspr   920, 0
    isync
    lis     0, 0x0006
    ori     0, 0, 0x0006
    mtspr   919, 0
    isync
    stwu    1, -48(1)
    stmw    26, 16(1)
    li      0, 0
    stw     0, 8(1)
    stw     0, 12(1)
    divwu   30, 7, 9
    srwi    9, 9, 2
    slwi    29, 30, 2
    slwi    28, 29, 1
    add     27, 28, 29
    addi    4, 4, -8
    addi    5, 5, -2
.Lq8x4row:
    mr      31, 4
    add     10, 5, 7
    add     11, 10, 7
    add     12, 11, 7
    mr      26, 30
    psq_l   6, 8(1), 0, 0
    ps_mr   7, 6
    ps_mr   12, 6
    ps_mr   13, 6
.Lq8x4grp:
    psq_l   8, 8(1), 0, 0
    mtctr   9
    ps_mr   9, 8
    ps_mr   10, 8
    ps_mr   11, 8
.Lq8x4in:
    psq_lu  0, 8(31), 0, 0
    psq_lu  1, 2(5), 0, 7
    psq_lu  2, 2(10), 0, 7
    ps_madd 8, 0, 1, 8
    psq_lu  3, 2(11), 0, 7
    ps_madd 9, 0, 2, 9
    psq_lu  4, 2(12), 0, 7
    ps_madd 10, 0, 3, 10
    psq_lu  5, 8(31), 0, 0
    ps_madd 11, 0, 4, 11
    psq_lu  1, 2(5), 0, 7
    psq_lu  2, 2(10), 0, 7
    ps_madd 8, 5, 1, 8
    psq_lu  3, 2(11), 0, 7
    ps_madd 9, 5, 2, 9
    psq_lu  4, 2(12), 0, 7
    ps_madd 10, 5, 3, 10
    ps_madd 11, 5, 4, 11
    bdnz    .Lq8x4in
    lfs     1, 0(6)
    lfsx    2, 6, 29
    lfsx    3, 6, 28
    lfsx    4, 6, 27
    ps_madds0 6, 8, 1, 6
    ps_madds0 7, 9, 2, 7
    ps_madds0 12, 10, 3, 12
    ps_madds0 13, 11, 4, 13
    addi    6, 6, 4
    addic.  26, 26, -1
    bne     .Lq8x4grp
    ps_sum0 6, 6, 6, 6
    ps_sum0 7, 7, 7, 7
    ps_sum0 12, 12, 12, 12
    ps_sum0 13, 13, 13, 13
    stfs    6, 0(3)
    stfs    7, 4(3)
    stfs    12, 8(3)
    stfs    13, 12(3)
    addi    3, 3, 16
    mr      5, 12
    add     6, 6, 27
    addic.  8, 8, -1
    bne     .Lq8x4row
    lmw     26, 16(1)
    addi    1, 1, 48
    blr
    .size matmul_q8_ps_x4, .-matmul_q8_ps_x4

// void matmul_q4_ps(float *xout, const float *x, const uint8_t *w, const float *ws, int n, int d)
// Packed int4 (hi = w[2i], lo = w[2i+1]), group_size = 32, SWAR sign-ext to L1 stack + GQR7.
    .align 2
    .globl matmul_q4_ps
    .type matmul_q4_ps, @function
matmul_q4_ps:
    cmpwi   8, 0
    blelr
    cmpwi   7, 32
    bltlr
    mfspr   0, 920
    oris    0, 0, 0xA000
    mtspr   920, 0
    isync
    lis     0, 0x0006
    ori     0, 0, 0x0006
    mtspr   919, 0
    isync
    stwu    1, -64(1)
    stmw    23, 28(1)
    li      0, 0
    stw     0, 16(1)
    stw     0, 20(1)
    psq_l   13, 16(1), 0, 0   // zero constant
    srwi    30, 7, 5          // groups per row (n / 32)
    lis     24, 0x0F0F
    ori     24, 24, 0x0F0F
    lis     23, 0x0808
    ori     23, 23, 0x0808
    addi    4, 4, -8          // pre-biased x base
    li      29, 4             // 4 x 8-col steps per 32-element group
.Lq4row:
    mr      31, 4
    mr      28, 30
    ps_mr   12, 13            // row accumulator = 0
.Lq4grp:
    mtctr   29
    ps_mr   8, 13
.Lq4in:
    lwz     0, 0(5)
    addi    5, 5, 4
    srwi    25, 0, 4
    and     25, 25, 24        // E = [w0, w2, w4, w6]
    and     0, 0, 24          // O = [w1, w3, w5, w7]
    and     26, 25, 23
    and     27, 0, 23
    mulli   26, 26, 0x1E
    mulli   27, 27, 0x1E
    or      25, 25, 26
    or      0, 0, 27
    stw     25, 8(1)
    stw     0, 12(1)
    // Pass A: cols 0..3
    psq_lu  0, 8(31), 0, 0    // (x0, x1)
    psq_lu  1, 8(31), 0, 0    // (x2, x3)
    ps_merge00 4, 0, 1        // (x0, x2)
    ps_merge11 5, 0, 1        // (x1, x3)
    psq_l   2, 8(1), 0, 7     // (w0, w2)
    psq_l   3, 12(1), 0, 7    // (w1, w3)
    ps_madd 8, 2, 4, 8
    ps_madd 8, 3, 5, 8
    // Pass B: cols 4..7
    psq_lu  0, 8(31), 0, 0    // (x4, x5)
    psq_lu  1, 8(31), 0, 0    // (x6, x7)
    ps_merge00 4, 0, 1        // (x4, x6)
    ps_merge11 5, 0, 1        // (x5, x7)
    psq_l   2, 10(1), 0, 7    // (w4, w6)
    psq_l   3, 14(1), 0, 7    // (w5, w7)
    ps_madd 8, 2, 4, 8
    ps_madd 8, 3, 5, 8
    bdnz    .Lq4in
    lfs     0, 0(6)
    addi    6, 6, 4
    ps_madds0 12, 8, 0, 12
    addic.  28, 28, -1
    bne     .Lq4grp
    ps_sum0 12, 12, 12, 12
    stfs    12, 0(3)
    addi    3, 3, 4
    addic.  8, 8, -1
    bne     .Lq4row
    lmw     23, 28(1)
    addi    1, 1, 64
    blr
    .size matmul_q4_ps, .-matmul_q4_ps

// void matmul_q4_ps_x4(float *xout, const float *x, const uint8_t *w, const float *ws, int n, int d, int gs)
// 4 rows at a time for packed int4 weights (d multiple of 4, gs multiple of 8).
    .align 2
    .globl matmul_q4_ps_x4
    .type matmul_q4_ps_x4, @function
matmul_q4_ps_x4:
    srawi.  8, 8, 2
    blelr
    cmpwi   9, 8
    bltlr
    cmpw    7, 9
    bltlr
    mfspr   0, 920
    oris    0, 0, 0xA000
    mtspr   920, 0
    isync
    lis     0, 0x0006
    ori     0, 0, 0x0006
    mtspr   919, 0
    isync
    stwu    1, -96(1)
    stmw    20, 48(1)
    li      0, 0
    stw     0, 40(1)
    stw     0, 44(1)
    divwu   30, 7, 9          // groups per row
    srwi    9, 9, 3           // 8-col steps per group
    srwi    25, 7, 1          // n / 2 bytes per row
    slwi    29, 30, 2         // scale bytes per row
    slwi    28, 29, 1
    add     27, 28, 29        // 3 * scale bytes per row
    lis     24, 0x0F0F
    ori     24, 24, 0x0F0F
    lis     23, 0x0808
    ori     23, 23, 0x0808
    addi    4, 4, -8
.Lq4x4row:
    mr      31, 4
    add     10, 5, 25
    add     11, 10, 25
    add     12, 11, 25
    mr      26, 30
    psq_l   6, 40(1), 0, 0
    ps_mr   7, 6
    ps_mr   12, 6
    ps_mr   13, 6
.Lq4x4grp:
    psq_l   8, 40(1), 0, 0
    mtctr   9
    ps_mr   9, 8
    ps_mr   10, 8
    ps_mr   11, 8
.Lq4x4in:
    // Row 0 unpack 8 weights -> 8(1), 12(1)
    lwz     0, 0(5)
    addi    5, 5, 4
    srwi    20, 0, 4
    and     20, 20, 24
    and     0, 0, 24
    and     21, 20, 23
    and     22, 0, 23
    mulli   21, 21, 0x1E
    mulli   22, 22, 0x1E
    or      20, 20, 21
    or      0, 0, 22
    stw     20, 8(1)
    stw     0, 12(1)
    // Row 1 unpack 8 weights -> 16(1), 20(1)
    lwz     0, 0(10)
    addi    10, 10, 4
    srwi    20, 0, 4
    and     20, 20, 24
    and     0, 0, 24
    and     21, 20, 23
    and     22, 0, 23
    mulli   21, 21, 0x1E
    mulli   22, 22, 0x1E
    or      20, 20, 21
    or      0, 0, 22
    stw     20, 16(1)
    stw     0, 20(1)
    // Row 2 unpack 8 weights -> 24(1), 28(1)
    lwz     0, 0(11)
    addi    11, 11, 4
    srwi    20, 0, 4
    and     20, 20, 24
    and     0, 0, 24
    and     21, 20, 23
    and     22, 0, 23
    mulli   21, 21, 0x1E
    mulli   22, 22, 0x1E
    or      20, 20, 21
    or      0, 0, 22
    stw     20, 24(1)
    stw     0, 28(1)
    // Row 3 unpack 8 weights -> 32(1), 36(1)
    lwz     0, 0(12)
    addi    12, 12, 4
    srwi    20, 0, 4
    and     20, 20, 24
    and     0, 0, 24
    and     21, 20, 23
    and     22, 0, 23
    mulli   21, 21, 0x1E
    mulli   22, 22, 0x1E
    or      20, 20, 21
    or      0, 0, 22
    stw     20, 32(1)
    stw     0, 36(1)

    // Pass A: x0..x3
    psq_lu  0, 8(31), 0, 0
    psq_lu  1, 8(31), 0, 0
    ps_merge00 4, 0, 1        // (x0, x2)
    ps_merge11 5, 0, 1        // (x1, x3)
    psq_l   0, 8(1), 0, 7
    psq_l   1, 12(1), 0, 7
    ps_madd 8, 0, 4, 8
    ps_madd 8, 1, 5, 8
    psq_l   2, 16(1), 0, 7
    psq_l   3, 20(1), 0, 7
    ps_madd 9, 2, 4, 9
    ps_madd 9, 3, 5, 9
    psq_l   0, 24(1), 0, 7
    psq_l   1, 28(1), 0, 7
    ps_madd 10, 0, 4, 10
    ps_madd 10, 1, 5, 10
    psq_l   2, 32(1), 0, 7
    psq_l   3, 36(1), 0, 7
    ps_madd 11, 2, 4, 11
    ps_madd 11, 3, 5, 11

    // Pass B: x4..x7
    psq_lu  0, 8(31), 0, 0
    psq_lu  1, 8(31), 0, 0
    ps_merge00 4, 0, 1        // (x4, x6)
    ps_merge11 5, 0, 1        // (x5, x7)
    psq_l   0, 10(1), 0, 7
    psq_l   1, 14(1), 0, 7
    ps_madd 8, 0, 4, 8
    ps_madd 8, 1, 5, 8
    psq_l   2, 18(1), 0, 7
    psq_l   3, 22(1), 0, 7
    ps_madd 9, 2, 4, 9
    ps_madd 9, 3, 5, 9
    psq_l   0, 26(1), 0, 7
    psq_l   1, 30(1), 0, 7
    ps_madd 10, 0, 4, 10
    ps_madd 10, 1, 5, 10
    psq_l   2, 34(1), 0, 7
    psq_l   3, 38(1), 0, 7
    ps_madd 11, 2, 4, 11
    ps_madd 11, 3, 5, 11
    bdnz    .Lq4x4in

    lfs     1, 0(6)
    lfsx    2, 6, 29
    lfsx    3, 6, 28
    lfsx    4, 6, 27
    ps_madds0 6, 8, 1, 6
    ps_madds0 7, 9, 2, 7
    ps_madds0 12, 10, 3, 12
    ps_madds0 13, 11, 4, 13
    addi    6, 6, 4
    addic.  26, 26, -1
    bne     .Lq4x4grp

    ps_sum0 6, 6, 6, 6
    ps_sum0 7, 7, 7, 7
    ps_sum0 12, 12, 12, 12
    ps_sum0 13, 13, 13, 13
    stfs    6, 0(3)
    stfs    7, 4(3)
    stfs    12, 8(3)
    stfs    13, 12(3)
    addi    3, 3, 16
    mr      5, 12
    add     6, 6, 27
    addic.  8, 8, -1
    bne     .Lq4x4row
    lmw     20, 48(1)
    addi    1, 1, 96
    blr
    .size matmul_q4_ps_x4, .-matmul_q4_ps_x4

// void att_dot_ps(float *out, const float *q, const float *k, int stride_bytes, int hs, int count)
    .align 2
    .globl att_dot_ps
    .type att_dot_ps, @function
att_dot_ps:
    cmpwi   8, 0
    blelr
    cmpwi   7, 2
    bltlr
    stwu    1, -16(1)
    li      0, 0
    stw     0, 8(1)
    stw     0, 12(1)
    mfspr   0, 920
    oris    0, 0, 0xA000
    mtspr   920, 0
    isync
    psq_l   13, 8(1), 0, 0
    srwi    7, 7, 1
    addi    4, 4, -8
    addi    5, 5, -8
    addi    3, 3, -4
.Ldot2:
    cmpwi   8, 2
    blt     .Ldot1
    mr      9, 4
    mr      10, 5
    add     11, 5, 6
    mtctr   7
    ps_mr   8, 13
    ps_mr   9, 13
.Ldot2in:
    psq_lu  0, 8(9), 0, 0
    psq_lu  1, 8(10), 0, 0
    psq_lu  2, 8(11), 0, 0
    ps_madd 8, 0, 1, 8
    ps_madd 9, 0, 2, 9
    bdnz    .Ldot2in
    ps_sum0 8, 8, 8, 8
    ps_sum0 9, 9, 9, 9
    stfsu   8, 4(3)
    stfsu   9, 4(3)
    add     5, 5, 6
    add     5, 5, 6
    addi    8, 8, -2
    b       .Ldot2
.Ldot1:
    cmpwi   8, 1
    blt     .Ldotend
    mtctr   7
    ps_mr   8, 13
.Ldot1in:
    psq_lu  0, 8(4), 0, 0
    psq_lu  1, 8(5), 0, 0
    ps_madd 8, 0, 1, 8
    bdnz    .Ldot1in
    ps_sum0 8, 8, 8, 8
    stfsu   8, 4(3)
.Ldotend:
    addi    1, 1, 16
    blr
    .size att_dot_ps, .-att_dot_ps

// void att_mix_ps(float *out, const float *a, const float *v, int stride_bytes, int hs, int count)
    .align 2
    .globl att_mix_ps
    .type att_mix_ps, @function
att_mix_ps:
    cmpwi   8, 0
    blelr
    cmpwi   7, 2
    bltlr
    mfspr   0, 920
    oris    0, 0, 0xA000
    mtspr   920, 0
    isync
    srwi    7, 7, 1
    addi    3, 3, -8
    addi    5, 5, -8
.Lmix2:
    cmpwi   8, 2
    blt     .Lmix1
    lfs     4, 0(4)
    lfs     5, 4(4)
    addi    4, 4, 8
    mr      9, 3
    mr      10, 5
    add     11, 5, 6
    mtctr   7
.Lmix2in:
    psq_l   0, 8(9), 0, 0
    psq_lu  1, 8(10), 0, 0
    psq_lu  2, 8(11), 0, 0
    ps_madds0 0, 1, 4, 0
    ps_madds0 0, 2, 5, 0
    psq_stu 0, 8(9), 0, 0
    bdnz    .Lmix2in
    add     5, 5, 6
    add     5, 5, 6
    addi    8, 8, -2
    b       .Lmix2
.Lmix1:
    cmpwi   8, 1
    bltlr
    lfs     4, 0(4)
    mtctr   7
.Lmix1in:
    psq_l   0, 8(3), 0, 0
    psq_lu  1, 8(5), 0, 0
    ps_madds0 0, 1, 4, 0
    psq_stu 0, 8(3), 0, 0
    bdnz    .Lmix1in
    blr
    .size att_mix_ps, .-att_mix_ps
