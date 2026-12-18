/* openHorizon - drives through the PC BIOS (INT 13h): hard disks, USB
   drives (through the BIOS's USB support) and the boot CD.  Calls the BIOS
   in real mode through the trampoline in bios16.asm. */
#include "kernel.h"

extern const u8 bios16_blob[], bios16_blob_end[];
extern u8 g_bios_pic1, g_bios_pic2;          /* PIC masks the BIOS had at boot (arch.c) */

#define TRAMPOLINE 0x3000
#define REGBLOCK   0x2F00
#define DAP_ADDR   0x2E80
#define PARAM_ADDR 0x2D00
#define XFER_SEG   0x1000                    /* 64 KB transfer buffer at 0x10000 */
#define XFER_BUF   ((u8 *)0x10000)

static bool tramp_ready;

static void pic_setup(u8 base1, u8 base2, u8 mask1, u8 mask2) {
    outb(0x20, 0x11); io_wait(); outb(0xA0, 0x11); io_wait();
    outb(0x21, base1); io_wait(); outb(0xA1, base2); io_wait();
    outb(0x21, 0x04); io_wait(); outb(0xA1, 0x02); io_wait();
    outb(0x21, 0x01); io_wait(); outb(0xA1, 0x01); io_wait();
    outb(0x21, mask1); outb(0xA1, mask2);
}

bool bios_int(int n, struct biosregs *r) {
    if (!tramp_ready) {
        memcpy((void *)TRAMPOLINE, bios16_blob, bios16_blob_end - bios16_blob);
        tramp_ready = true;
    }
    u32 fl; __asm__ volatile("pushfl; popl %0; cli" : "=r"(fl));
    u8 m1 = inb(0x21), m2 = inb(0xA1);
    pic_setup(0x08, 0x70, g_bios_pic1, g_bios_pic2);     /* the BIOS's own layout */
    outb(0x43, 0x36); outb(0x40, 0); outb(0x40, 0);       /* timer back to 18.2 Hz */
    r->intno = (u8)n;
    memcpy((void *)REGBLOCK, r, sizeof *r);
    ((void (*)(void))TRAMPOLINE)();
    memcpy(r, (void *)REGBLOCK, sizeof *r);
    pic_setup(0x20, 0x28, m1, m2);
    u32 div = 1193182 / 100;
    outb(0x43, 0x36); outb(0x40, div & 0xFF); outb(0x40, div >> 8);
    if (fl & 0x200) sti();
    return !(r->eflags & 1);
}

static void probe_drive(u8 drv, bool want_cd) {
    struct biosregs r;
    memset(&r, 0, sizeof r);
    r.eax = 0x4100; r.ebx = 0x55AA; r.edx = drv;
    if (!bios_int(0x13, &r) || (r.ebx & 0xFFFF) != 0xAA55 || !(r.ecx & 1)) return;
    u8 *p = (u8 *)PARAM_ADDR;
    memset(p, 0, 0x4A);
    *(u16 *)p = 0x4A;
    memset(&r, 0, sizeof r);
    r.eax = 0x4800; r.edx = drv; r.esi = PARAM_ADDR; r.ds = 0;
    if (!bios_int(0x13, &r)) return;
    struct disk *d = disk_new();
    if (!d) return;
    d->bios = drv;
    d->sector = *(u16 *)(p + 0x18);
    d->sectors = *(u64 *)(p + 0x10);
    if (!d->sector) d->sector = want_cd ? 2048 : 512;
    d->cd = want_cd || d->sector == 2048;
    if (*(u16 *)(p + 0x1E) == 0xBEDD) {
        memcpy(d->iface, p + 0x28, 8); d->iface[8] = 0;
        for (int i = 7; i >= 0 && d->iface[i] == ' '; i--) d->iface[i] = 0;
        if (!memcmp(d->iface, "USB", 3)) d->usb = true;
    }
}

void disk_detect(void) {
    u8 hd = *(volatile u8 *)0x475;                            /* hard disks the BIOS found */
    for (int i = 0; i < hd && i < 8; i++) probe_drive(0x80 + i, false);
    u8 boot = (u8)g_boot->boot_drive;
    if (boot >= 0x80 + hd) probe_drive(boot, true);           /* the CD we booted from */
}

bool disk_raw_io(struct disk *d, bool write, u64 lba, u32 count, void *buf) {
    u8 *b = buf;
    u32 per = MIN(65536 / d->sector, 127u);                   /* sectors per BIOS call (64 KB) */
    while (count) {
        u32 n = MIN(count, per);
        if (write) memcpy(XFER_BUF, b, n * d->sector);
        bool ok = false;
        for (int tries = 0; tries < 3 && !ok; tries++) {
            u8 *dap = (u8 *)DAP_ADDR;
            memset(dap, 0, 16);
            dap[0] = 16; *(u16 *)(dap + 2) = (u16)n;
            *(u16 *)(dap + 4) = 0; *(u16 *)(dap + 6) = XFER_SEG;
            *(u64 *)(dap + 8) = lba;
            struct biosregs r; memset(&r, 0, sizeof r);
            r.eax = write ? 0x4300 : 0x4200; r.edx = d->bios; r.esi = DAP_ADDR; r.ds = 0;
            ok = bios_int(0x13, &r);
            if (!ok) { memset(&r, 0, sizeof r); r.edx = d->bios; bios_int(0x13, &r); }   /* reset, retry */
        }
        if (!ok) return false;
        if (!write) memcpy(b, XFER_BUF, n * d->sector);
        b += n * d->sector; lba += n; count -= n;
    }
    return true;
}
