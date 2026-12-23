    .text
    .global _selector
_selector:
    adr     x9, _selector
    ldr     x10, lit_sel_off
    sub     x9, x9, x10

    ldr     x11, lit_pmsg_base
    mov     x12, #(0x10000 - 16)
    adr     x13, magic
10: ldrb    w14, [x11]
    ldrb    w15, [x13]
    cmp     w14, w15
    b.ne    12f
    mov     x16, #1
11: ldrb    w14, [x11, x16]
    ldrb    w15, [x13, x16]
    cmp     w14, w15
    b.ne    12f
    add     x16, x16, #1
    cmp     x16, #16
    b.lt    11b
    mov     x16, #0
13: strb    wzr, [x11, x16]
    add     x16, x16, #1
    cmp     x16, #16
    b.lt    13b
    dsb     sy
    b       boot_uefi
12: add     x11, x11, #1
    subs    x12, x12, #1
    b.ne    10b

    ldr     x11, lit_kp_base

    mov     w16, #3
1:
    ldrh    w12, [x11, #0x04]
    ldrh    w13, [x11, #0x08]
    mov     w14, #0xFFFF
    cmp     w13, w14
    b.ne    boot_android
    tbnz    w12, #0, boot_android
    mov     x15, #0x20000
2:  subs    x15, x15, #1
    b.ne    2b
    subs    w16, w16, #1
    b.ne    1b

boot_uefi:
    ldr     x10, lit_fd_off
    add     x4, x9, x10
    ldr     x5, lit_fd_base
    ldr     x6, lit_fd_size
3:  ldp     x7, x8, [x4], #16
    stp     x7, x8, [x5], #16
    subs    x6, x6, #16
    b.ne    3b
    dsb     sy
    ic      iallu
    dsb     sy
    isb
    ldr     x5, lit_fd_base
    br      x5

boot_android:
    ldr     x10, lit_kentry
    add     x9, x9, x10
    br      x9

    .balign 8
lit_sel_off:  .quad 0x53454C5F4F464600
lit_kentry:   .quad 0x4B454E5452590000
lit_fd_off:   .quad 0x46445F4F46460000
lit_fd_base:  .quad 0x46445F4241534500
lit_fd_size:  .quad 0x46445F53495A4500
lit_kp_base:  .quad 0x1C00E000
lit_pmsg_base:.quad 0x48160000
magic:        .ascii "MWBOOT:UEFI:ONCE"
    .global _selector_end
_selector_end:
