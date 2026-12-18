; =====================================================================
;  openHorizon - BIOS call trampoline
;
;  Copied to 0x3000 at startup. The kernel calls it (32-bit, cdecl, no
;  arguments) after putting registers in the block at 0x2F00. It drops to
;  real mode, runs "int n" with those registers, stores the results back
;  and returns to 32-bit protected mode. The caller (bios.c) handles the
;  interrupt controller and timer around the call, with interrupts off.
;
;  Register block (struct biosregs):
;    +0 eax  +4 ebx  +8 ecx  +12 edx  +16 esi  +20 edi  +24 ebp
;    +28 ds (word)  +30 es (word)  +32 eflags  +36 interrupt number (byte)
; =====================================================================
REGS    equ 0x2F00
RM_SP   equ 0x2EF0

bits 32
org 0x3000

entry:
        pushad
        mov     [saved_esp], esp
        sidt    [saved_idt]
        mov     al, [REGS + 36]
        mov     [int_insn + 1], al      ; patch the interrupt number
        lgdt    [gdt_desc]
        jmp     0x18:pm16

bits 16
pm16:   mov     ax, 0x20                ; 16-bit data, 64 KB limit
        mov     ds, ax
        mov     es, ax
        mov     fs, ax
        mov     gs, ax
        mov     ss, ax
        mov     eax, cr0
        and     eax, ~1
        mov     cr0, eax
        jmp     0x0000:rm

rm:     xor     ax, ax
        mov     ds, ax
        mov     es, ax
        mov     fs, ax
        mov     gs, ax
        mov     ss, ax
        mov     sp, RM_SP
        lidt    [rm_idt]
        push    word [REGS + 28]        ; ds for the call
        push    word [REGS + 30]        ; es for the call
        mov     eax, [REGS + 0]
        mov     ebx, [REGS + 4]
        mov     ecx, [REGS + 8]
        mov     edx, [REGS + 12]
        mov     esi, [REGS + 16]
        mov     edi, [REGS + 20]
        mov     ebp, [REGS + 24]
        pop     es
        pop     ds
        sti
int_insn:
        int     0x13
        cli
        pushfd
        push    ds
        push    es
        push    eax
        xor     ax, ax
        mov     ds, ax
        pop     eax
        mov     [REGS + 0], eax
        mov     [REGS + 4], ebx
        mov     [REGS + 8], ecx
        mov     [REGS + 12], edx
        mov     [REGS + 16], esi
        mov     [REGS + 20], edi
        mov     [REGS + 24], ebp
        pop     ax
        mov     [REGS + 30], ax         ; es
        pop     ax
        mov     [REGS + 28], ax         ; ds
        pop     eax
        mov     [REGS + 32], eax        ; flags (carry = error)

        lgdt    [gdt_desc]
        mov     eax, cr0
        or      eax, 1
        mov     cr0, eax
        jmp     dword 0x08:pm32

bits 32
pm32:   mov     ax, 0x10
        mov     ds, ax
        mov     es, ax
        mov     fs, ax
        mov     gs, ax
        mov     ss, ax
        mov     esp, [saved_esp]
        lidt    [saved_idt]
        popad
        ret

align 8
gdt:    dq 0
        dq 0x00CF9A000000FFFF           ; 0x08: 32-bit code, 4 GB
        dq 0x00CF92000000FFFF           ; 0x10: 32-bit data, 4 GB
        dq 0x00009A000000FFFF           ; 0x18: 16-bit code, 64 KB
        dq 0x000092000000FFFF           ; 0x20: 16-bit data, 64 KB
gdt_end:
gdt_desc:
        dw gdt_end - gdt - 1
        dd gdt
rm_idt: dw 0x3FF
        dd 0
saved_idt:
        dw 0
        dd 0
saved_esp:
        dd 0
