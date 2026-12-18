/* openHorizon - drives: the drive list, partition tables (MBR and GPT)
   and mounting FAT and CD file systems under /Drives.
   Finding drives and moving sectors is done by biosdisk.c (the PC BIOS). */
#include "kernel.h"

static struct disk disks[MAX_DISKS];
static int ndisks;
static struct fnode *drives_dir;

/* the list skips free slots */
int disk_count(void) { int n = 0; for (int i = 0; i < ndisks; i++) n += disks[i].present; return n; }
struct disk *disk_get(int i) {
    for (int k = 0; k < ndisks; k++) if (disks[k].present && !i--) return &disks[k];
    return NULL;
}
struct fnode *fs_drives_dir(void) { return drives_dir; }

struct disk *disk_new(void) {
    struct disk *d = NULL;
    for (int k = 0; k < ndisks && !d; k++) if (!disks[k].present) d = &disks[k];
    if (!d) { if (ndisks >= MAX_DISKS) return NULL; d = &disks[ndisks++]; }
    memset(d, 0, sizeof *d);
    d->present = true;
    return d;
}

static bool raw_io(struct disk *d, bool write, u64 lba, u32 count, void *buf) {
    if (d->ram) {
        if (write || lba + count > d->sectors) return false;
        memcpy(buf, d->ram + lba * d->sector, count * d->sector);
        return true;
    }

    return disk_raw_io(d, write, lba, count, buf);
}
bool disk_read(struct disk *d, u64 lba, u32 count, void *buf) {
    if (raw_io(d, false, lba, count, buf)) return true;
    d->errors++;
    return false;
}
bool disk_write(struct disk *d, u64 lba, u32 count, const void *buf) {
    if (raw_io(d, true, lba, count, (void *)buf)) return true;
    d->errors++;
    return false;
}

static void try_volume(struct disk *d, u64 lba, int partno) {
    struct fsvol *v = fat_mount(d, lba);
    if (!v) return;
    char name[96];
    int num = (int)(d - disks) + 1;
    const char *kind = d->usb ? "USB drive" : "Disk";
    if (v->label[0]) snprintf(name, sizeof name, "%s %s (%s)", kind, v->label, v->typename);
    else if (partno) snprintf(name, sizeof name, "%s %d-%d (%s)", kind, num, partno, v->typename);
    else snprintf(name, sizeof name, "%s %d (%s)", kind, num, v->typename);
    /* two drives with the same label: add the number */
    if (fs_lookup_from(drives_dir, name)) { char n2[96]; snprintf(n2, sizeof n2, "%s #%d", name, num); strlcpy(name, n2, sizeof name); }
    vol_attach(v, drives_dir, name);
    for (int i = 0; i < 8; i++) if (!d->vols[i]) { d->vols[i] = v; break; }
    d->volumes++;
}

static void scan_partitions(struct disk *d) {
    u8 *s = kmalloc(1024);
    if (!s) return;
    if (!disk_read(d, 0, 1, s)) { kfree(s); return; }
    if (fat_probe(s)) { try_volume(d, 0, 0); kfree(s); return; }   /* "superfloppy": no partition table */
    if (s[510] != 0x55 || s[511] != 0xAA) { kfree(s); return; }
    u8 types[4]; u32 starts[4];
    for (int i = 0; i < 4; i++) { types[i] = s[446 + i * 16 + 4]; starts[i] = *(u32 *)(s + 446 + i * 16 + 8); }
    u8 *bs = s + 512;
    if (types[0] == 0xEE) {                                       /* GPT */
        if (disk_read(d, 1, 1, s) && !memcmp(s, "EFI PART", 8)) {
            u64 elba = *(u64 *)(s + 0x48);
            u32 count = MIN(*(u32 *)(s + 0x50), 128u), esz = *(u32 *)(s + 0x54);
            if (esz >= 128 && esz <= 512) {
                int part = 0;
                for (u32 i = 0; i < count; i++) {
                    u32 off = i * esz;
                    if (!disk_read(d, elba + off / 512, 1, s)) break;
                    u8 *e = s + off % 512;
                    bool used = false; for (int k = 0; k < 16; k++) if (e[k]) used = true;
                    if (!used) continue;
                    part++;
                    u64 first = *(u64 *)(e + 0x20);
                    if (disk_read(d, first, 1, bs) && fat_probe(bs)) try_volume(d, first, part);
                }
            }
        }
    } else {
        for (int i = 0; i < 4; i++) {
            if (!types[i] || !starts[i] || types[i] == 0x05 || types[i] == 0x0F) continue;
            if (disk_read(d, starts[i], 1, bs) && fat_probe(bs)) try_volume(d, starts[i], i + 1);
        }
    }
    kfree(s);
}

static void mount_disk(struct disk *d) {
    int i = (int)(d - disks);
    if (d->cd) strlcpy(d->name, "CD/DVD drive", sizeof d->name);
    else if (d->usb) snprintf(d->name, sizeof d->name, "USB drive %d", i + 1);
    else snprintf(d->name, sizeof d->name, "Hard disk %d", i + 1);
    if (d->cd) {
        struct fsvol *v = iso_mount(d);
        if (v) {
            char nm[64]; snprintf(nm, sizeof nm, "CD (%s)", v->label[0] ? v->label : "disc");
            vol_attach(v, drives_dir, nm);
            d->vols[0] = v;
            d->volumes++;
        }
    } else scan_partitions(d);
}

void disk_init(void) {
    drives_dir = fs_create("/Drives", true);
    disk_detect();
    for (int i = 0; i < ndisks; i++) disks[i].present = true;
    for (int i = 0; i < ndisks; i++) if (disks[i].present) mount_disk(&disks[i]);
}
