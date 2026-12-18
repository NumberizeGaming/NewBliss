; =====================================================================
;  NewBliss (an openHorizon distro) - CD boot loader
;
;  Loaded by the BIOS (El Torito, no emulation) at 0000:7C00. It:
;    1. loads the rest of itself, then the kernel to 1 MB (via unreal mode),
;       with a progress bar, and checks the copy against -DKERNEL_SUM
;    2. enables A20, reads the memory map, copies the BIOS 8x16 font
;    3. stays in 80x25 text mode, switches to 32-bit protected mode
;       and jumps to the kernel
;
;  Build: nasm -f bin -DBOOT_LBA=24 -DKERNEL_SECTORS=n -DKERNEL_SUM=x boot.asm
; =====================================================================
bits 16
org 0x7C00

SECTOR          equ 2048
LOADER_SECTORS  equ 3               ; the startup screen needs the room
BOOTINFO        equ 0x0800
E820_BUF        equ 0x0500          ; up to 32 entries x 24 bytes
FONT_BUF        equ 0x1000          ; 256 x 16 bytes
LOAD_SEG        equ 0x1000          ; 64 KB bounce buffer at 0x10000
KERNEL_PHYS     equ 0x100000
CHUNK           equ 16              ; CD sectors per read (32 KB)

%ifndef KERNEL_SECTORS
  %error "KERNEL_SECTORS must be defined"
%endif

start:
        jmp     0x0000:stage1
stage1:
        cli
        xor     ax, ax
        mov     ds, ax
        mov     es, ax
        mov     ss, ax
        mov     sp, 0x7C00
        sti
        cld
        mov     [boot_drive], dl
        mov     word [dap_count], 1
        mov     word [dap_off], 0x7C00 + SECTOR
        mov     word [dap_seg], 0
        mov     dword [dap_lba], BOOT_LBA + 1
        mov     cx, LOADER_SECTORS - 1
.l:     jcxz    .done
        call    read_sectors
        add     word [dap_off], SECTOR
        inc     dword [dap_lba]
        dec     cx
        jmp     .l
.done:  jmp     stage2

; read [dap_count] sectors as described by the DAP (3 tries)
read_sectors:
        pusha
        mov     di, 3
.try:   mov     si, dap
        mov     ah, 0x42
        mov     dl, [boot_drive]
        int     0x13
        jnc     .ok
        xor     ah, ah
        mov     dl, [boot_drive]
        int     0x13
        dec     di
        jnz     .try
        mov     si, msg_disk
        jmp     fatal
.ok:    popa
        ret

fatal:                                  ; SI = message
        call    print
.h:     cli
        hlt
        jmp     .h

print:
        pusha
.l:     lodsb
        test    al, al
        jz      .d
        mov     ah, 0x0E
        mov     bx, 0x0007
        int     0x10
        jmp     .l
.d:     popa
        ret

boot_drive:     db 0
dap:            db 0x10, 0
dap_count:      dw 1
dap_off:        dw 0
dap_seg:        dw 0
dap_lba:        dd 0, 0
msg_disk:       db 13, 10, "NewBliss: CD read error.", 0

        times SECTOR - ($ - $$) db 0

; =====================================================================
stage2:
        mov     ax, 0x0003                      ; clear the screen, 80x25 colour text
        int     0x10
        mov     ax, 0x1003                      ; bright backgrounds instead of blinking
        xor     bx, bx
        int     0x10
        mov     ah, 0x01                        ; hide the cursor
        mov     cx, 0x2000
        int     0x10
        call    tm_title
        mov     dx, 0x0200                      ; row 2
        call    tm_goto
        call    tm_ok
        mov     si, msg_from
        call    tm_puts
        mov     al, [boot_drive]
        call    tm_hex8
        mov     si, msg_from2
        call    tm_puts
        call    enable_a20
        call    tm_ok
        mov     si, msg_a20
        call    tm_puts
        call    tm_busy
        mov     si, msg_copy
        call    tm_puts
        mov     ah, 0x03                        ; remember where the bar goes
        xor     bh, bh
        int     0x10
        mov     [bar_pos], dx
        call    tm_bar
        call    enter_unreal

        ; ---- kernel -> 1 MB ----
        mov     dword [dap_lba], BOOT_LBA + LOADER_SECTORS
        mov     dword [dest], KERNEL_PHYS
        mov     word [left], KERNEL_SECTORS
.chunk: mov     cx, [left]
        test    cx, cx
        jz      .loaded
        cmp     cx, CHUNK
        jbe     .n
        mov     cx, CHUNK
.n:     mov     [dap_count], cx
        mov     word [dap_off], 0
        mov     word [dap_seg], LOAD_SEG
        call    read_sectors
        call    enter_unreal            ; the BIOS may have reloaded FS
        movzx   ecx, cx
        shl     ecx, 9                  ; dwords = sectors * 2048 / 4
        mov     esi, LOAD_SEG * 16
        mov     edi, [dest]
.cp:    mov     eax, [fs:esi]
        mov     [fs:edi], eax
        add     [ksum], eax
        add     esi, 4
        add     edi, 4
        dec     ecx
        jnz     .cp
        mov     [dest], edi
        mov     cx, [dap_count]
        sub     [left], cx
        movzx   ecx, cx
        add     [dap_lba], ecx
        call    tm_bar
        jmp     .chunk
.loaded:
        mov     dx, [bar_pos]                   ; "[ .... ] Copying" -> "[  OK  ] Copied"
        xor     dl, dl
        call    tm_goto
        call    tm_ok
        mov     si, msg_copied
        call    tm_puts
        call    tm_bar
        mov     dx, [bar_pos]
        inc     dh
        xor     dl, dl
        call    tm_goto
  %ifdef KERNEL_SUM
        mov     eax, [ksum]
        cmp     eax, KERNEL_SUM
        jne     .badsum
        call    tm_ok
        mov     si, msg_sum
        call    tm_puts
        mov     eax, [ksum]
        call    tm_hex32
        mov     si, msg_sum2
        call    tm_puts
        jmp     .sumok
.badsum:
        mov     byte [tm_attr], 0x0C
        mov     si, msg_fail
        call    tm_puts
        mov     byte [tm_attr], 0x07
        mov     si, msg_bad
        call    tm_puts
        mov     eax, [ksum]
        call    tm_hex32
        mov     si, msg_bad2
        call    tm_puts
        xor     ah, ah
        int     0x16
.sumok:
  %endif

        ; ---- memory map ----
        call    detect_memory
        cmp     dword [BOOTINFO + 24], 0x01000000       ; NewBliss needs 16 MB to start
        jae     .mem_ok
        mov     si, msg_lowmem
        jmp     fatal
.mem_ok:

        ; ---- BIOS 8x16 font ----
        push    ds
        push    es
        push    bp
        mov     ax, 0x1130
        mov     bh, 6
        int     0x10                    ; ES:BP -> font
        push    es
        pop     ds
        mov     si, bp
        xor     ax, ax
        mov     es, ax
        mov     di, FONT_BUF
        mov     cx, 2048
        rep     movsw
        pop     bp
        pop     es
        pop     ds

        ; ---- text mode: tell the kernel where the screen is ----
        call    tm_ok
        mov     si, msg_mem
        call    tm_puts
        mov     eax, [BOOTINFO + 24]
        shr     eax, 20
        call    tm_dec
        mov     si, msg_mem2
        call    tm_puts
        mov     eax, [e820_count]
        call    tm_dec
        mov     si, msg_mem3
        call    tm_puts
        call    tm_ok
        mov     si, msg_pm
        call    tm_puts
        mov     dword [BOOTINFO + 0], 'HZOS'
        mov     dword [BOOTINFO + 4], 0xB8000
        mov     dword [BOOTINFO + 8], 80
        mov     dword [BOOTINFO + 12], 25
        mov     dword [BOOTINFO + 16], 160
        mov     dword [BOOTINFO + 20], 0
        mov     ah, 0x03                        ; the kernel carries on from this row
        xor     bh, bh
        int     0x10
        movzx   eax, dh
        mov     [BOOTINFO + 48], eax
        mov     dword [BOOTINFO + 28], FONT_BUF
        mov     dword [BOOTINFO + 32], KERNEL_SECTORS * SECTOR
        movzx   eax, byte [boot_drive]
        mov     [BOOTINFO + 36], eax
        mov     eax, [e820_count]
        mov     [BOOTINFO + 40], eax
        mov     dword [BOOTINFO + 44], E820_BUF

        ; ---- protected mode ----
        cli
        lgdt    [gdt_desc]
        mov     eax, cr0
        or      al, 1
        mov     cr0, eax
        jmp     0x08:pm32

; ---------------------------------------------------------------------
detect_memory:                          ; -> BOOTINFO+24 = end of RAM above 1 MB
        mov     dword [e820_count], 0
        xor     ebx, ebx
        mov     di, E820_BUF
.l:     mov     eax, 0xE820
        mov     ecx, 24
        mov     edx, 0x534D4150         ; 'SMAP'
        mov     dword [di + 20], 1
        int     0x15
        jc      .end
        cmp     eax, 0x534D4150
        jne     .end
        inc     dword [e820_count]
        add     di, 24
        cmp     dword [e820_count], 32
        jae     .end
        test    ebx, ebx
        jnz     .l
.end:   ; find the usable block that contains 1 MB
        mov     cx, [e820_count]
        mov     si, E820_BUF
.f:     jcxz    .e801
        cmp     dword [si + 16], 1      ; usable
        jne     .nx
        cmp     dword [si + 4], 0       ; base below 4 GB
        jne     .nx
        mov     eax, [si]
        cmp     eax, KERNEL_PHYS
        ja      .nx
        mov     edx, eax
        add     edx, [si + 8]
        jc      .cap
        cmp     dword [si + 12], 0
        jne     .cap
        cmp     edx, KERNEL_PHYS
        jbe     .nx
        mov     [BOOTINFO + 24], edx
        ret
.cap:   mov     dword [BOOTINFO + 24], 0xFFFFF000
        ret
.nx:    add     si, 24
        dec     cx
        jmp     .f
.e801:  xor     cx, cx                  ; fallback: E801 (assumes contiguous RAM)
        xor     dx, dx
        mov     ax, 0xE801
        int     0x15
        jc      .min
        test    ax, ax
        jnz     .u
        mov     ax, cx
        mov     bx, dx
.u:     movzx   eax, ax
        shl     eax, 10
        movzx   ebx, bx
        shl     ebx, 16
        add     eax, ebx
        add     eax, 0x100000
        mov     [BOOTINFO + 24], eax
        ret
.min:   mov     dword [BOOTINFO + 24], 0x01000000
        ret

; ---------------------------------------------------------------------
enable_a20:
        call    a20_on
        jne     .r
        mov     ax, 0x2401
        int     0x15
        call    a20_on
        jne     .r
        in      al, 0x92
        or      al, 2
        and     al, 0xFE
        out     0x92, al
        call    a20_on
        jne     .r
        call    .wait
        mov     al, 0xD1
        out     0x64, al
        call    .wait
        mov     al, 0xDF
        out     0x60, al
        call    .wait
.r:     ret
.wait:  mov     cx, 0xFFFF
.w:     in      al, 0x64
        test    al, 2
        jz      .wd
        loop    .w
.wd:    ret

a20_on:                                 ; ZF=0 if A20 is on
        push    es
        push    ax
        mov     ax, 0xFFFF
        mov     es, ax
        mov     al, [0x0500]
        push    ax
        mov     byte [0x0500], 0x00
        mov     byte [es:0x0510], 0xFF
        cmp     byte [0x0500], 0xFF
        pop     ax
        mov     [0x0500], al
        pop     ax
        pop     es
        ret

enter_unreal:
        cli
        push    ds
        push    es
        lgdt    [gdt_desc]
        mov     eax, cr0
        or      al, 1
        mov     cr0, eax
        jmp     short .pm
.pm:    mov     bx, 0x10
        mov     fs, bx
        and     al, 0xFE
        mov     cr0, eax
        jmp     short .rm
.rm:    xor     bx, bx
        mov     fs, bx
        pop     es
        pop     ds
        sti
        ret

; ---------------------------------------------------------------------
;  Text-mode startup screen helpers (BIOS INT 10h, page 0)
tm_goto:                                ; DH = row, DL = column
        pusha
        mov     ah, 0x02
        xor     bh, bh
        int     0x10
        popa
        ret

tm_putc:                                ; AL = character (10 = new line), colour [tm_attr]
        pusha
        cmp     al, 10
        je      .nl
        mov     ah, 0x09
        xor     bh, bh
        mov     bl, [tm_attr]
        mov     cx, 1
        int     0x10
        mov     ah, 0x03
        xor     bh, bh
        int     0x10
        inc     dl
        cmp     dl, 80
        jb      .set
.nl:    mov     ah, 0x03
        xor     bh, bh
        int     0x10
        xor     dl, dl
        inc     dh
        cmp     dh, 25
        jb      .set
        mov     ax, 0x0601                      ; scroll rows 2..24 up one
        mov     bh, 0x07
        mov     cx, 0x0200
        mov     dx, 0x184F
        int     0x10
        mov     dx, 0x1800
.set:   call    tm_goto
        popa
        ret

tm_puts:                                ; SI = string
        pusha
.l:     lodsb
        test    al, al
        jz      .d
        call    tm_putc
        jmp     .l
.d:     popa
        ret

tm_tag:                                 ; SI = tag text, AL = colour
        mov     [tm_attr], al
        call    tm_puts
        mov     byte [tm_attr], 0x07
        ret
tm_ok:  pusha
        mov     si, msg_ok
        mov     al, 0x0A
        call    tm_tag
        popa
        ret
tm_busy:
        pusha
        mov     si, msg_busy
        mov     al, 0x0B
        call    tm_tag
        popa
        ret

tm_title:                               ; white-on-blue bar on row 0
        pusha
        xor     dx, dx
        call    tm_goto
        mov     ax, 0x0920
        mov     bx, 0x001F
        mov     cx, 80
        int     0x10
        mov     dx, 0x0001
        call    tm_goto
        mov     si, msg_title
        mov     al, 0x1F
        call    tm_tag
        mov     dx, 0x0042
        call    tm_goto
        mov     si, msg_title2
        mov     al, 0x1B
        call    tm_tag
        popa
        ret

tm_hex8:                                ; AL
        pusha
        mov     cx, 2
        mov     bl, al
.l:     rol     bl, 4
        mov     al, bl
        and     al, 15
        add     al, '0'
        cmp     al, '9'
        jbe     .p
        add     al, 7
.p:     call    tm_putc
        loop    .l
        popa
        ret
tm_hex32:                               ; EAX
        pushad
        mov     cx, 4
.l:     rol     eax, 8
        call    tm_hex8
        loop    .l
        popad
        ret
tm_dec:                                 ; EAX unsigned
        pushad
        mov     ebx, 10
        xor     cx, cx
.d:     xor     edx, edx
        div     ebx
        push    dx
        inc     cx
        test    eax, eax
        jnz     .d
.p:     pop     ax
        add     al, '0'
        call    tm_putc
        loop    .p
        popad
        ret

BAR_CELLS       equ 14                  ; so the line with "1308 of 1308 KB" fits in 80 columns
tm_bar:                                 ; [#####.....]  done KB of total KB
        pushad
        mov     ah, 0x03
        xor     bh, bh
        int     0x10
        push    dx
        mov     dx, [bar_pos]
        call    tm_goto
        mov     al, '['
        call    tm_putc
        mov     ax, KERNEL_SECTORS
        sub     ax, [left]
        mov     [done_s], ax
        mov     cx, BAR_CELLS
        mul     cx
        mov     cx, KERNEL_SECTORS
        div     cx
        mov     bx, ax                          ; filled cells
        xor     cx, cx
.c:     cmp     cx, BAR_CELLS
        jae     .e
        mov     byte [tm_attr], 0x0A
        mov     al, 0xDB
        cmp     cx, bx
        jb      .put
        mov     byte [tm_attr], 0x08
        mov     al, 0xB0
.put:   call    tm_putc
        inc     cx
        jmp     .c
.e:     mov     byte [tm_attr], 0x07
        mov     al, ']'
        call    tm_putc
        mov     al, ' '
        call    tm_putc
        movzx   eax, word [done_s]
        shl     eax, 1
        call    tm_dec
        mov     si, msg_of
        call    tm_puts
        mov     eax, KERNEL_SECTORS * 2
        call    tm_dec
        mov     si, msg_kb
        call    tm_puts
        pop     dx
        call    tm_goto
        popad
        ret

tm_attr:        db 0x07
bar_pos:        dw 0
done_s:         dw 0
msg_title:      db "NewBliss 1.0", 0
msg_title2:     db "starting up", 0
msg_ok:         db "[  OK  ] ", 0
msg_busy:       db "[ .... ] ", 0
msg_fail:       db "[ FAIL ] ", 0
msg_from:       db "Started from BIOS drive ", 0
msg_from2:      db "h (the CD, or the USB stick holding it)", 10, 0
msg_a20:        db "A20 gate on: memory above 1 MB can be used", 10, 0
msg_copy:       db "Copying NewBliss into memory       ", 0
msg_copied:     db "Copied NewBliss to 1 MB            ", 0
msg_of:         db " of ", 0
msg_kb:         db " KB", 0
msg_sum:        db "Checked the copy: checksum ", 0
msg_sum2:       db " is right", 10, 0
msg_bad:        db "The copy is damaged (checksum ", 0
msg_bad2:       db "). Write the ISO again.", 10
                db "         Press a key to try starting anyway.", 10, 0
msg_mem:        db "Memory: ", 0
msg_mem2:       db " MB from 1 MB up, ", 0
msg_mem3:       db " areas in the BIOS memory map", 10, 0
msg_pm:         db "Switching to 32-bit protected mode", 10, 0

; ---------------------------------------------------------------------
bits 32
pm32:
        mov     ax, 0x10
        mov     ds, ax
        mov     es, ax
        mov     fs, ax
        mov     gs, ax
        mov     ss, ax
        mov     esp, 0x7C00
        push    dword BOOTINFO
        call    KERNEL_PHYS
.h:     cli
        hlt
        jmp     .h

; ---------------------------------------------------------------------
align 8
gdt:            dq 0
                dq 0x00CF9A000000FFFF   ; 0x08: 32-bit code, 4 GB
                dq 0x00CF92000000FFFF   ; 0x10: 32-bit data, 4 GB
gdt_end:
gdt_desc:       dw gdt_end - gdt - 1
                dd gdt

dest:           dd 0
ksum:           dd 0
e820_count:     dd 0
left:           dw 0
msg_lowmem:     db 13, 10, "NewBliss needs at least 16 MB of RAM (1 GB to chat).", 0


        times LOADER_SECTORS * SECTOR - ($ - $$) db 0
