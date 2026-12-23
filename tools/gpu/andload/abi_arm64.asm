    AREA |.text|, CODE, READONLY, ALIGN=4

    EXPORT andl_setjmp
andl_setjmp PROC
    stp x19, x20, [x0, #0]
    stp x21, x22, [x0, #16]
    stp x23, x24, [x0, #32]
    stp x25, x26, [x0, #48]
    stp x27, x28, [x0, #64]
    stp x29, x30, [x0, #80]
    mov x9, sp
    str x9, [x0, #96]
    stp d8, d9, [x0, #104]
    stp d10, d11, [x0, #120]
    stp d12, d13, [x0, #136]
    stp d14, d15, [x0, #152]
    mov w0, #0
    ret
    ENDP

    EXPORT andl_longjmp
andl_longjmp PROC
    ldp x19, x20, [x0, #0]
    ldp x21, x22, [x0, #16]
    ldp x23, x24, [x0, #32]
    ldp x25, x26, [x0, #48]
    ldp x27, x28, [x0, #64]
    ldp x29, x30, [x0, #80]
    ldr x9, [x0, #96]
    mov sp, x9
    ldp d8, d9, [x0, #104]
    ldp d10, d11, [x0, #120]
    ldp d12, d13, [x0, #136]
    ldp d14, d15, [x0, #152]
    cmp w1, #0
    csinc w0, w1, wzr, ne
    ret
    ENDP

    EXPORT andl_get_tpidr
andl_get_tpidr PROC
    mrs x0, tpidr_el0
    ret
    ENDP

    EXPORT andl_set_tpidr
andl_set_tpidr PROC
    msr tpidr_el0, x0
    ret
    ENDP

    EXPORT andl_get_fpcr
andl_get_fpcr PROC
    mrs x0, fpcr
    ret
    ENDP

    EXPORT andl_set_fpcr
andl_set_fpcr PROC
    msr fpcr, x0
    ret
    ENDP

    EXPORT andl_tlsdesc_resolve
andl_tlsdesc_resolve PROC
    ldr x0, [x0, #8]
    ret
    ENDP

    EXPORT andl_unimpl
    IMPORT andl_unimpl_c
andl_unimpl PROC
    mov x0, x17
    b andl_unimpl_c
    ENDP

    MACRO
    VATHUNK $name, $impl, $n
    EXPORT $name
    IMPORT $impl
$name PROC
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    sub sp, sp, #224
    stp x0, x1, [sp, #0]
    stp x2, x3, [sp, #16]
    stp x4, x5, [sp, #32]
    stp x6, x7, [sp, #48]
    stp q0, q1, [sp, #64]
    stp q2, q3, [sp, #96]
    stp q4, q5, [sp, #128]
    stp q6, q7, [sp, #160]
    add x9, x29, #16
    str x9, [sp, #192]
    add x9, sp, #64
    str x9, [sp, #200]
    add x9, sp, #192
    str x9, [sp, #208]
    mov w9, #(($n * 8) - 64)
    str w9, [sp, #216]
    mov w9, #-128
    str w9, [sp, #220]
    add x$n, sp, #192
    bl $impl
    mov sp, x29
    ldp x29, x30, [sp], #16
    ret
    ENDP
    MEND

    VATHUNK andl_printf, shim_vprintf, 1
    VATHUNK andl_fprintf, shim_vfprintf, 2
    VATHUNK andl_sprintf, shim_vsprintf, 2
    VATHUNK andl_snprintf, shim_vsnprintf, 3
    VATHUNK andl_android_log_print, shim_vlog, 3
    VATHUNK andl_open, shim_vopen, 2
    VATHUNK andl_open_2, shim_vopen, 2
    VATHUNK andl_fcntl, shim_vfcntl, 2
    VATHUNK andl_ioctl, shim_vioctl, 2
    VATHUNK andl_mtklog, shim_vmtklog, 2

    END
