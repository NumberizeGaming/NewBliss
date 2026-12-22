; =====================================================================
;  iso.asm - builds the NewBliss CD image: ISO 9660 with an El Torito
;            "no emulation" boot entry pointing at the boot loader + kernel.
;
;  nasm -f bin -i build/ boot/iso.asm -o openHorizon.iso
;  (build.ps1 does this; build/openhorizon.bin must exist)
; =====================================================================

SECTOR          equ 2048
LBA_PVD         equ 16
LBA_BOOTREC     equ 17
LBA_TERM        equ 18
LBA_CATALOG     equ 19
LBA_PATH_L      equ 20
LBA_PATH_M      equ 21
LBA_ROOT        equ 22
LBA_README      equ 23
LBA_KERNEL      equ 24          ; must match -DBOOT_LBA used for boot.asm
MIN_SECTORS     equ 512         ; pad the image to 1 MiB

%macro both16 1
        dw      %1
        db      ((%1) >> 8) & 0xFF, (%1) & 0xFF
%endmacro
%macro both32 1
        dd      %1
        db      ((%1) >> 24) & 0xFF, ((%1) >> 16) & 0xFF, ((%1) >> 8) & 0xFF, (%1) & 0xFF
%endmacro
%macro be32 1
        db      ((%1) >> 24) & 0xFF, ((%1) >> 16) & 0xFF, ((%1) >> 8) & 0xFF, (%1) & 0xFF
%endmacro
%macro astr 2                   ; space-padded a-string
        db      %1
        times   (%2) - %strlen(%1) db ' '
%endmacro
%macro sector 1                 ; pad up to the start of LBA %1
        times   (%1) * SECTOR - ($ - $$) db 0
%endmacro
%macro dirdate 0                ; 2026-12-13 12:00:00 GMT
        db      126, 12, 13, 12, 0, 0, 0
%endmacro
%macro dirent 4                 ; lba, size, flags, "NAME;1"
%%s:    db      %%e - %%s
        db      0
        both32  %1
        both32  %2
        dirdate
        db      %3, 0, 0
        both16  1
        db      %strlen(%4)
        db      %4
  %if (%strlen(%4) % 2) == 0
        db      0
  %endif
%%e:
%endmacro
%macro dirent_self 3            ; lba, size, id byte (0 = ".", 1 = "..")
        db      34, 0
        both32  %1
        both32  %2
        dirdate
        db      2, 0, 0
        both16  1
        db      1, %3
%endmacro

; the models' file names on the CD: -DMODEL_NAME=QWEN2 makes QWEN2.GGUF
%ifndef MODEL_NAME
  %define MODEL_NAME MODEL
%endif
%ifndef MODEL2_NAME
  %define MODEL2_NAME MODEL2
%endif
%defstr MODEL_STR MODEL_NAME
%defstr MODEL2_STR MODEL2_NAME
%strcat MODEL_FILE MODEL_STR, ".GGUF;1"
%strcat MODEL2_FILE MODEL2_STR, ".GGUF;1"

iso_start:
; ---------------------------------------------------------------------
        sector  LBA_PVD                 ; system area (16 empty sectors)
pvd:    db      1, "CD001", 1, 0
        astr    "", 32                  ; system id
        astr    "NEWBLISS", 32          ; volume id
        times 8 db 0
        both32  TOTAL_SECTORS
        times 32 db 0
        both16  1                       ; volume set size
        both16  1                       ; volume sequence number
        both16  SECTOR                  ; logical block size
        both32  10                      ; path table size
        dd      LBA_PATH_L
        dd      0
        be32    LBA_PATH_M
        be32    0
        dirent_self LBA_ROOT, SECTOR, 0 ; root directory record
        astr    "NEWBLISS", 128         ; volume set id
        astr    "NEWBLISS, AN OPENHORIZON DISTRO", 128; publisher
        astr    "NEWBLISS BUILD", 128   ; data preparer
        astr    "OPENHORIZON ISO BUILDER (NASM)", 128
        astr    "", 37
        astr    "", 37
        astr    "", 37
        db      "2026121312000000", 0   ; creation
        db      "2026121312000000", 0   ; modification
        db      "0000000000000000", 0   ; expiration
        db      "0000000000000000", 0   ; effective
        db      1, 0

; ---------------------------------------------------------------------
        sector  LBA_BOOTREC             ; El Torito boot record
        db      0, "CD001", 1
        db      "EL TORITO SPECIFICATION"
        times 32 - 23 db 0
        times 32 db 0
        dd      LBA_CATALOG

        sector  LBA_TERM                ; volume descriptor set terminator
        db      255, "CD001", 1

; ---------------------------------------------------------------------
        sector  LBA_CATALOG             ; boot catalog
        db      1, 0                    ; validation entry, platform x86
        dw      0
        times 24 db 0
        dw      0x55AA                  ; checksum (makes the 16 words sum to 0)
        db      0x55, 0xAA
        db      0x88, 0                 ; bootable, no emulation
        dw      0                       ; load segment (0 = 07C0h)
        db      0, 0
        dw      4                       ; load 4 x 512 bytes (stage 1)
        dd      LBA_KERNEL
        times 20 db 0

; ---------------------------------------------------------------------
        sector  LBA_PATH_L              ; little-endian path table
        db      1, 0
        dd      LBA_ROOT
        dw      1
        db      0, 0
        sector  LBA_PATH_M              ; big-endian path table
        db      1, 0
        be32    LBA_ROOT
        db      0, 1
        db      0, 0

; ---------------------------------------------------------------------
        sector  LBA_ROOT                ; root directory
        dirent_self LBA_ROOT, SECTOR, 0
        dirent_self LBA_ROOT, SECTOR, 1
        dirent  LBA_KERNEL, KERNEL_SIZE, 0, "KERNEL.BIN;1"
        dirent  LBA_README, README_SIZE, 0, "README.TXT;1"
%ifdef MODEL_SIZE
        dirent  MODEL_LBA, MODEL_SIZE, 0, MODEL_FILE    ; the language model, appended by build.ps1
%endif
%ifdef MODEL2_SIZE
        dirent  MODEL2_LBA, MODEL2_SIZE, 0, MODEL2_FILE ; a second one, straight after it
%endif

; ---------------------------------------------------------------------
        sector  LBA_README
readme: db      "NewBliss 1.0", 13, 10
        db      "============", 13, 10, 13, 10
        db      "An operating system for running LLMs: the first openHorizon distro.", 13, 10
        db      "It boots straight into a chat with the first .GGUF language model here.", 13, 10
        db      "If there are two, type /models 2 in the chat to switch.", 13, 10, 13, 10
        db      "NewBliss runs Qwen (by the Qwen team, Alibaba Cloud) and SmolLM2 (by", 13, 10
        db      "Hugging Face). Both have the Apache 2.0 licence.", 13, 10, 13, 10
        db      "Boot this ISO on a PC or in VirtualBox, VMware or QEMU (legacy BIOS,", 13, 10
        db      "not UEFI) with at least 1.5 GB of RAM and an SSE2 processor.", 13, 10
README_SIZE     equ $ - readme

; ---------------------------------------------------------------------
        sector  LBA_KERNEL
kernel: incbin  "openhorizon.bin"
KERNEL_SIZE     equ $ - kernel
        times   (SECTOR - (($ - $$) % SECTOR)) % SECTOR db 0
%assign dummy 0
        times   (MIN_SECTORS * SECTOR - ($ - $$)) * (MIN_SECTORS * SECTOR > ($ - $$)) db 0
iso_end:
%ifdef MODEL2_SIZE
TOTAL_SECTORS   equ MODEL2_LBA + (MODEL2_SIZE + SECTOR - 1) / SECTOR
%elifdef MODEL_SIZE
TOTAL_SECTORS   equ (iso_end - iso_start) / SECTOR + (MODEL_SIZE + SECTOR - 1) / SECTOR
%else
TOTAL_SECTORS   equ (iso_end - iso_start) / SECTOR
%endif
