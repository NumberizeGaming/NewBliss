; openHorizon - 32-bit kernel entry point and interrupt stubs
bits 32

section .text.entry
global _start
extern kmain
extern _bss_start
extern _bss_end
extern isr_dispatch

_start:
        cli
        mov     ebx, [esp + 4]          ; boot info pointer pushed by the loader
        mov     edi, _bss_start         ; clear BSS
        mov     ecx, _bss_end
        sub     ecx, edi
        xor     eax, eax
        cld
        rep     stosb
        mov     esp, stack_top
        fninit                          ; x87 FPU on (no SSE: built for i686)
        mov     eax, cr0
        and     eax, ~(1 << 2)          ; EM = 0
        or      eax, (1 << 1) | (1 << 5); MP, NE
        mov     cr0, eax
        push    ebx
        call    kmain
.h:     cli
        hlt
        jmp     .h

section .text
; ---- interrupt stubs: build a uniform frame and call isr_dispatch(frame) ----
%macro ISR_NOERR 1
global isr%1
isr%1:
        push    dword 0
        push    dword %1
        jmp     isr_common
%endmacro
%macro ISR_ERR 1
global isr%1
isr%1:
        push    dword %1
        jmp     isr_common
%endmacro

%assign i 0
%rep 48
  %if i == 8 || (i >= 10 && i <= 14) || i == 17
    ISR_ERR i
  %else
    ISR_NOERR i
  %endif
  %assign i i + 1
%endrep

isr_common:
        pushad
        push    ds
        push    es
        mov     ax, 0x10
        mov     ds, ax
        mov     es, ax
        cld
        push    esp
        call    isr_dispatch
        add     esp, 4
        pop     es
        pop     ds
        popad
        add     esp, 8
        iretd

section .data
global isr_table
isr_table:
%assign i 0
%rep 48
        dd      isr %+ i
  %assign i i + 1
%endrep

section .rodata
global bios16_blob, bios16_blob_end
bios16_blob:
        incbin  "bios16.bin"                    ; real-mode BIOS call trampoline
bios16_blob_end:

section .bss
align 16
stack_bottom:
        resb    256 * 1024
stack_top:
