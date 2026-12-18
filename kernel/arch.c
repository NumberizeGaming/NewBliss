/* openHorizon - CPU tables, interrupts, timer, RTC, PCI, power */
#include "kernel.h"

struct idt_entry { u16 off_lo, sel; u8 zero, flags; u16 off_hi; } __attribute__((packed));
struct idt_ptr { u16 limit; u32 base; } __attribute__((packed));
struct frame { u32 es, ds, edi, esi, ebp, esp, ebx, edx, ecx, eax, num, err, eip, cs, eflags; };

static struct idt_entry idt[48];
extern u32 isr_table[48];
static void (*irq_handlers[16])(void);
volatile u32 g_ticks;

static const char *exc_names[] = {
    "Divide error", "Debug", "NMI", "Breakpoint", "Overflow", "Bound range", "Invalid opcode",
    "Device not available", "Double fault", "Coprocessor overrun", "Invalid TSS", "Segment not present",
    "Stack fault", "General protection fault", "Page fault", "Reserved", "x87 floating point",
    "Alignment check", "Machine check", "SIMD floating point"
};

/* ---- serial (COM1) for debugging ---- */
static bool serial_ok;
static void serial_init(void) {
    outb(0x3F9, 0); outb(0x3FB, 0x80); outb(0x3F8, 1); outb(0x3F9, 0);
    outb(0x3FB, 0x03); outb(0x3FA, 0xC7); outb(0x3FC, 0x0B);
    serial_ok = inb(0x3FD) != 0xFF;
}
void serial_puts(const char *s) {
    if (!serial_ok) return;
    for (; *s; s++) {
        for (int i = 0; i < 100000 && !(inb(0x3FD) & 0x20); i++) {}
        if (*s == '\n') outb(0x3F8, '\r');
        outb(0x3F8, (u8)*s);
    }
}

/* ---- the text screen, written directly (for panic and power off) ---- */
static void text_screen(u8 attr, const char *lines[], int n) {
    volatile u16 *v = (volatile u16 *)0xB8000;
    for (int i = 0; i < 80 * 25; i++) v[i] = (u16)(' ' | attr << 8);
    for (int l = 0; l < n; l++)
        for (int x = 0; lines[l][x] && x < 76; x++) v[(4 + l * 2) * 80 + 2 + x] = (u16)((u8)lines[l][x] | attr << 8);
    outb(0x3D4, 0x0A); outb(0x3D5, 0x20);       /* hide the cursor */
}

/* ---- panic: a blue text screen ---- */
void panic(const char *fmt, ...) {
    cli();
    char msg[256];
    va_list ap; va_start(ap, fmt); vsnprintf(msg, sizeof msg, fmt, ap); va_end(ap);
    serial_puts("PANIC: "); serial_puts(msg); serial_puts("\n");
    const char *lines[] = { ":(  openHorizon ran into a problem.", msg, "Restart the computer to continue." };
    text_screen(0x1F, lines, 3);
    for (;;) hlt();
}

void isr_dispatch(struct frame *f) {
    if (f->num < 32) {
        panic("%s (exception %u) at EIP=%08x, error %x, EAX=%x EBX=%x ECX=%x EDX=%x",
              f->num < ARRAY_LEN(exc_names) ? exc_names[f->num] : "CPU exception",
              f->num, f->eip, f->err, f->eax, f->ebx, f->ecx, f->edx);
    }
    int irq = f->num - 32;
    if (irq == 0) g_ticks++;
    if (irq >= 0 && irq < 16 && irq_handlers[irq]) irq_handlers[irq]();
    if (irq >= 8) outb(0xA0, 0x20);
    outb(0x20, 0x20);
}

void irq_set_handler(int irq, void (*fn)(void)) {
    irq_handlers[irq] = fn;
    if (irq < 8) outb(0x21, inb(0x21) & ~(1 << irq));
    else { outb(0xA1, inb(0xA1) & ~(1 << (irq - 8))); outb(0x21, inb(0x21) & ~(1 << 2)); }
}

u8 g_bios_pic1 = 0xB8, g_bios_pic2 = 0x8F;      /* the BIOS's interrupt masks, for BIOS calls */
static void pic_init(void) {
    g_bios_pic1 = inb(0x21); g_bios_pic2 = inb(0xA1);
    outb(0x20, 0x11); io_wait(); outb(0xA0, 0x11); io_wait();
    outb(0x21, 0x20); io_wait(); outb(0xA1, 0x28); io_wait();
    outb(0x21, 0x04); io_wait(); outb(0xA1, 0x02); io_wait();
    outb(0x21, 0x01); io_wait(); outb(0xA1, 0x01); io_wait();
    outb(0x21, 0xFF); outb(0xA1, 0xFF);
}

static void pit_init(void) {
    u32 div = 1193182 / 100;
    outb(0x43, 0x36);
    outb(0x40, div & 0xFF);
    outb(0x40, div >> 8);
}

static u32 tsc_per_ms;

void arch_init(void) {
    serial_init();
    for (int i = 0; i < 48; i++) {
        u32 a = isr_table[i];
        idt[i].off_lo = a & 0xFFFF; idt[i].off_hi = a >> 16;
        idt[i].sel = 0x08; idt[i].zero = 0; idt[i].flags = 0x8E;
    }
    struct idt_ptr p = { sizeof idt - 1, (u32)idt };
    __asm__ volatile("lidt %0" :: "m"(p));
    pic_init();
    pit_init();
    irq_set_handler(0, NULL);
    sti();
    /* calibrate the TSC against the PIT for millisecond timing */
    u32 t0 = g_ticks; while (g_ticks == t0) {}
    u64 a = rdtsc(); u32 t1 = g_ticks; while (g_ticks < t1 + 10) {}
    u64 b = rdtsc();
    tsc_per_ms = (u32)((b - a) / 100);
    if (!tsc_per_ms) tsc_per_ms = 1;
}

u32 time_ms(void) { return (u32)(rdtsc() / tsc_per_ms); }
u32 cpu_mhz(void) { return tsc_per_ms / 1000; }
void sleep_ms(u32 ms) { u32 end = g_ticks + (ms + 9) / 10; while ((i32)(g_ticks - end) < 0) hlt(); }

/* ---- CMOS real-time clock ---- */
static u8 cmos(u8 r) { outb(0x70, r); return inb(0x71); }
static int bcd(int v, bool is_bcd) { return is_bcd ? (v & 15) + (v >> 4) * 10 : v; }
void rtc_read(struct rtc_time *t) {
    while (cmos(0x0A) & 0x80) {}
    u8 b = cmos(0x0B); bool isb = !(b & 4);
    t->sec = bcd(cmos(0), isb); t->min = bcd(cmos(2), isb);
    int h = cmos(4); bool pm = h & 0x80; t->hour = bcd(h & 0x7F, isb);
    if (!(b & 2) && pm) t->hour = (t->hour % 12) + 12;
    t->day = bcd(cmos(7), isb); t->month = bcd(cmos(8), isb);
    t->year = 2000 + bcd(cmos(9), isb);
    int y = t->year, m = t->month;           /* weekday, Sakamoto's method */
    static const int k[] = {0, 3, 2, 5, 0, 3, 5, 1, 4, 6, 2, 4};
    if (m < 3) y--;
    t->wday = (y + y / 4 - y / 100 + y / 400 + k[(m - 1) % 12] + t->day) % 7;
}

/* ---- PCI ---- */
u32 pci_read(u32 bus, u32 dev, u32 fn, u32 reg) {
    outl(0xCF8, 0x80000000 | bus << 16 | dev << 11 | fn << 8 | (reg & 0xFC));
    return inl(0xCFC);
}
void pci_write(u32 bus, u32 dev, u32 fn, u32 reg, u32 val) {
    outl(0xCF8, 0x80000000 | bus << 16 | dev << 11 | fn << 8 | (reg & 0xFC));
    outl(0xCFC, val);
}

/* ---- CPU ---- */
static void cpuid(u32 leaf, u32 *a, u32 *b, u32 *c, u32 *d) {
    __asm__ volatile("cpuid" : "=a"(*a), "=b"(*b), "=c"(*c), "=d"(*d) : "a"(leaf), "c"(0));
}
void cpu_info(char *vendor, char *brand) {
    u32 r[4];
    cpuid(0, &r[0], &r[1], &r[2], &r[3]);
    memcpy(vendor, &r[1], 4); memcpy(vendor + 4, &r[3], 4); memcpy(vendor + 8, &r[2], 4); vendor[12] = 0;
    cpuid(0x80000000, &r[0], &r[1], &r[2], &r[3]);
    brand[0] = 0;
    if (r[0] >= 0x80000004) {
        for (u32 i = 0; i < 3; i++) { cpuid(0x80000002 + i, &r[0], &r[1], &r[2], &r[3]); memcpy(brand + i * 16, r, 16); }
        brand[48] = 0;
        char *s = brand; while (*s == ' ') s++;
        memmove(brand, s, strlen(s) + 1);
    }
}

/* ---- power ---- */
void sys_reboot(void) {
    cli();
    outb(0x70, 0x0F); outb(0x71, 0);            /* CMOS shutdown status: normal boot */
    *(volatile u16 *)0x472 = 0;                 /* cold boot */
    outb(0xCF9, 0x02); outb(0xCF9, 0x06);       /* chipset full reset */
    for (volatile int i = 0; i < 1000000; i++) {}
    for (int i = 0; i < 100000 && (inb(0x64) & 2); i++) {}
    outb(0x64, 0xFE);                           /* keyboard controller reset */
    for (volatile int i = 0; i < 1000000; i++) {}
    struct idt_ptr z = { 0, 0 };                /* last resort: triple fault */
    __asm__ volatile("lidt %0; int $3" :: "m"(z));
}

static bool acpi_s5(void) {
    u8 *rsdp = NULL;
    u32 ebda = (u32)(*(u16 *)0x40E) << 4;
    for (u32 a = ebda; ebda && a < ebda + 1024; a += 16) if (!memcmp((void *)a, "RSD PTR ", 8)) { rsdp = (u8 *)a; break; }
    for (u32 a = 0xE0000; !rsdp && a < 0x100000; a += 16) if (!memcmp((void *)a, "RSD PTR ", 8)) rsdp = (u8 *)a;
    if (!rsdp) return false;
    u8 *rsdt = (u8 *)*(u32 *)(rsdp + 16);
    if (!rsdt || memcmp(rsdt, "RSDT", 4)) return false;
    u32 n = (*(u32 *)(rsdt + 4) - 36) / 4;
    u8 *fadt = NULL;
    for (u32 i = 0; i < n; i++) { u8 *t = (u8 *)((u32 *)(rsdt + 36))[i]; if (t && !memcmp(t, "FACP", 4)) { fadt = t; break; } }
    if (!fadt) return false;
    u8 *dsdt = (u8 *)*(u32 *)(fadt + 40);
    u32 smi = *(u32 *)(fadt + 48); u8 en = fadt[52];
    u16 pm1a = (u16)*(u32 *)(fadt + 64), pm1b = (u16)*(u32 *)(fadt + 68);
    if (!dsdt || memcmp(dsdt, "DSDT", 4) || !pm1a) return false;
    u32 len = *(u32 *)(dsdt + 4);
    u8 *p = dsdt + 36, *end = dsdt + len;
    for (; p < end - 8; p++) {
        if (memcmp(p, "_S5_", 4)) continue;
        if (!(p[-1] == 0x08 || (p[-1] == '\\' && p[-2] == 0x08)) || p[4] != 0x12) continue;
        u8 *q = p + 5;
        q += ((*q & 0xC0) >> 6) + 2;            /* PkgLength + NumElements */
        if (*q == 0x0A) q++;
        u16 a = *q++;
        if (*q == 0x0A) q++;
        u16 b = *q;
        if (!(inw(pm1a) & 1) && smi && en) {   /* enable ACPI mode */
            outb((u16)smi, en);
            for (int i = 0; i < 300 && !(inw(pm1a) & 1); i++) sleep_ms(10);
        }
        outw(pm1a, (u16)(a << 10 | 0x2000));
        if (pm1b) outw(pm1b, (u16)(b << 10 | 0x2000));
        sleep_ms(200);
        return false;
    }
    return false;
}

void sys_shutdown(void) {
    acpi_s5();

    outw(0x604, 0x2000);                        /* QEMU */
    outw(0xB004, 0x2000);                       /* Bochs */
    outw(0x4004, 0x3400);                       /* VirtualBox */
    cli();
    const char *lines[] = { "It is now safe to turn off your computer." };
    text_screen(0x06, lines, 1);
    for (;;) hlt();
}
