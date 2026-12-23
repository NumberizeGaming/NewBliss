/* openHorizon - shared kernel declarations */
#ifndef KERNEL_H
#define KERNEL_H

typedef unsigned char      u8;
typedef unsigned short     u16;
typedef unsigned int       u32;
typedef unsigned long long u64;
typedef signed char        i8;
typedef short              i16;
typedef short              s16;
typedef int                i32;
typedef long long          i64;
typedef long long          s64;
typedef __SIZE_TYPE__      size_t;
typedef unsigned long      uptr;      /* pointer-sized integer */
typedef __builtin_va_list  va_list;
#define va_start(v, l) __builtin_va_start(v, l)
#define va_end(v)      __builtin_va_end(v)
#define va_arg(v, t)   __builtin_va_arg(v, t)
#define NULL ((void *)0)
#define bool  _Bool
#define true  1
#define false 0
#define MIN(a, b) ((a) < (b) ? (a) : (b))
#define MAX(a, b) ((a) > (b) ? (a) : (b))
#define ABS(a) ((a) < 0 ? -(a) : (a))
#define CLAMP(v, lo, hi) ((v) < (lo) ? (lo) : (v) > (hi) ? (hi) : (v))
#define ARRAY_LEN(a) (sizeof(a) / sizeof((a)[0]))

#define OS_NAME    "NewBliss"
#define OS_VERSION "1.1"
#define OS_BASE    "openHorizon 1.0"

/* ---- port I/O ---- */
static inline void outb(u16 p, u8 v)  { __asm__ volatile("outb %0, %1" :: "a"(v), "Nd"(p)); }
static inline void outw(u16 p, u16 v) { __asm__ volatile("outw %0, %1" :: "a"(v), "Nd"(p)); }
static inline void outl(u16 p, u32 v) { __asm__ volatile("outl %0, %1" :: "a"(v), "Nd"(p)); }
static inline u8  inb(u16 p) { u8 v;  __asm__ volatile("inb %1, %0" : "=a"(v) : "Nd"(p)); return v; }
static inline u16 inw(u16 p) { u16 v; __asm__ volatile("inw %1, %0" : "=a"(v) : "Nd"(p)); return v; }
static inline u32 inl(u16 p) { u32 v; __asm__ volatile("inl %1, %0" : "=a"(v) : "Nd"(p)); return v; }
static inline void io_wait(void) { outb(0x80, 0); }
static inline void cli(void) { __asm__ volatile("cli"); }
static inline void sti(void) { __asm__ volatile("sti"); }
static inline void hlt(void) { __asm__ volatile("hlt"); }
static inline u64 rdtsc(void) { u32 lo, hi; __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi)); return ((u64)hi << 32) | lo; }

/* ---- boot information from the loader (boot/boot.asm) ---- */
struct bootinfo {
    u32 magic; uptr fb; u32 width, height, pitch, bpp, mem_top; uptr font; u32 kernel_size, boot_drive;
    u32 e820_count, e820;
    u32 text_row;                       /* the screen row the loader stopped on */
};
extern struct bootinfo *g_boot;

/* ---- lib.c ---- */
void *memcpy(void *d, const void *s, size_t n);
void *memmove(void *d, const void *s, size_t n);
void *memset(void *d, int c, size_t n);
int   memcmp(const void *a, const void *b, size_t n);
size_t strlen(const char *s);
int   strcmp(const char *a, const char *b);
int   strncmp(const char *a, const char *b, size_t n);
int   strcasecmp(const char *a, const char *b);
int   strncasecmp(const char *a, const char *b, size_t n);
char *strcpy(char *d, const char *s);
void  strlcpy(char *d, const char *s, size_t n);
void  strlcat(char *d, const char *s, size_t n);
char *strchr(const char *s, int c);
char *strrchr(const char *s, int c);
char *strstr(const char *h, const char *n);
char *strcasestr(const char *h, const char *n);
char *strdup(const char *s);
int   tolower(int c);
int   toupper(int c);
int   isdigit(int c);
int   isspace(int c);
int   isalpha(int c);
int   isalnum(int c);
int   atoi(const char *s);
int   vsnprintf(char *buf, int size, const char *fmt, va_list ap);
int   snprintf(char *buf, int size, const char *fmt, ...);
void  heap_init(uptr start, uptr end);
void *kmalloc(size_t n);
void *kzalloc(size_t n);
void *krealloc(void *p, size_t n);
void  kfree(void *p);
u32   heap_used(void);
u32   heap_total(void);

/* ---- arch.c ---- */
extern volatile u32 g_ticks;            /* 100 Hz */
void  arch_init(void);
void  irq_set_handler(int irq, void (*fn)(void));
u32   time_ms(void);
void  sleep_ms(u32 ms);
struct rtc_time { int year, month, day, hour, min, sec, wday; };
void  rtc_read(struct rtc_time *t);
void  sys_reboot(void);
void  sys_shutdown(void);
void  panic(const char *fmt, ...);
u32   pci_read(u32 bus, u32 dev, u32 fn, u32 reg);
void  pci_write(u32 bus, u32 dev, u32 fn, u32 reg, u32 val);
void  cpu_info(char *vendor, char *brand);
u32   cpu_mhz(void);
void  serial_puts(const char *s);
void  slog(const char *fmt, ...);             /* to the serial log (COM1) */

/* ---- input.c: the PS/2 keyboard ---- */
enum { EV_NONE, EV_KEY };
enum {
    KEY_ESC = 27, KEY_BACKSPACE = 8, KEY_TAB = 9, KEY_ENTER = 10,
    KEY_UP = 0x100, KEY_DOWN, KEY_LEFT, KEY_RIGHT, KEY_HOME, KEY_END,
    KEY_PGUP, KEY_PGDN, KEY_DELETE, KEY_INSERT, KEY_F1, KEY_F2, KEY_F3,
    KEY_F4, KEY_F5, KEY_F6, KEY_F7, KEY_F8, KEY_F9, KEY_F10, KEY_F11, KEY_F12, KEY_PRINT
};
#define MOD_SHIFT 1
#define MOD_CTRL  2
#define MOD_ALT   4
#define MOD_WIN   8                      /* the Windows / Super key */
struct event { int type; int key, mods; int dx, dy, wheel; u8 buttons; };
void input_init(void);
bool input_poll(struct event *e);
bool esc_pressed(void);

/* ---- fs.c: the file tree (the RAM disk, with drives under /Drives) ---- */
struct fsvol;
struct fnode {
    char name[128];
    bool dir;
    u8 *data;
    u32 size, cap;
    struct fnode *parent, *child, *next;
    /* files and folders on a drive (NULL vol: RAM disk) */
    struct fsvol *vol;
    u32 clus, disk_size, dir_index, mtime;
    u8 lfn_count, attr;
    bool loaded, is_mount;
};
void fs_init(void);
struct fnode *fs_root(void);
struct fnode *fs_lookup(const char *path);
struct fnode *fs_lookup_from(struct fnode *cwd, const char *path);
struct fnode *fs_create(const char *path, bool dir);
struct fnode *fs_create_in(struct fnode *dirn, const char *name, bool dir);
bool fs_write(struct fnode *f, const void *data, u32 len);
bool fs_append(struct fnode *f, const void *data, u32 len);
bool fs_delete(struct fnode *f);
void fs_path(struct fnode *f, char *out, int size);
int  fs_count(struct fnode *dirn);
u32  fs_total_bytes(void);
u32  fs_total_files(void);
const char *fs_ext(const char *name);
bool fs_load(struct fnode *n);              /* read a drive folder/file the first time it is used */
bool fs_rename(struct fnode *f, const char *name);
bool fs_readonly(struct fnode *f);
struct fnode *fs_copy_tree(struct fnode *src, struct fnode *dstdir, const char *name);
bool fs_alive(struct fnode *n);
struct fnode *fs_drives_dir(void);
void size_str(u64 n, char *out);            /* "12.3 KB" */

/* ---- disk.c / biosdisk.c / fat.c ---- */
#define MAX_DISKS 16
struct disk { u8 bios; bool cd, usb; u32 sector; u64 sectors; char name[32]; char iface[9]; int volumes, errors; char dev[24];
              bool present;                 /* in the list (false: a free slot) */
              u8 *ram;                      /* read-only copy in memory, if any */
              u32 sig;
              char model[32];
              struct fsvol *vols[8]; };
struct biosregs { u32 eax, ebx, ecx, edx, esi, edi, ebp; u16 ds, es; u32 eflags; u8 intno; } __attribute__((packed));
bool bios_int(int n, struct biosregs *r);   /* a BIOS call from protected mode (bios16.asm) */
void disk_init(void);
void disk_detect(void);                     /* find drives (disk_new for each) */
bool disk_raw_io(struct disk *d, bool write, u64 lba, u32 count, void *buf);
struct disk *disk_new(void);
int  disk_count(void);
struct disk *disk_get(int i);
bool disk_read(struct disk *d, u64 lba, u32 count, void *buf);
bool disk_write(struct disk *d, u64 lba, u32 count, const void *buf);
struct fsvol {
    int kind; struct disk *disk; u64 lba0;
    int fatbits; u32 bps, spc, rsvd, nfats, fatsz, rootent, rootlba, rootsecs, datalba, clusters, rootclus, rootsize, fsinfo, next_free;
    u32 free_clusters; bool free_clusters_known;
    bool readonly; char label[16]; char typename[12];
    struct fnode *root;
    void *cache; u32 cache_next;
};
bool fat_probe(const u8 *bootsector);
struct fsvol *fat_mount(struct disk *d, u64 lba);
struct fsvol *iso_mount(struct disk *d);
void vol_attach(struct fsvol *v, struct fnode *parent, const char *name);
bool vol_load(struct fnode *n);
bool vol_write(struct fnode *f);
struct fnode *vol_create(struct fnode *d, const char *name, bool dir);
bool vol_delete(struct fnode *f);
bool vol_rename(struct fnode *f, const char *name);
bool vol_readonly(struct fnode *f);
u64  vol_free_bytes(struct fsvol *v);
u64  vol_total_bytes(struct fsvol *v);

#endif
