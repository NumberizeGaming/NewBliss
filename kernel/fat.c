/* openHorizon - FAT12/16/32 (read and write, long file names) and ISO 9660
   (read only) file systems, plugged into the file tree from fs.c.

   Folders on a drive are read the first time they are opened; files are read
   when opened. Every change (save, new file or folder, rename, delete) is
   written to the drive straight away. */
#include "kernel.h"

enum { VOL_FAT = 1, VOL_ISO };
#define EOC 0x0FFFFFFF
#define CACHE_N 16

struct fatcache { u32 sec; bool used, dirty; u8 data[512]; };

static u32 now_dos(void) {
    struct rtc_time t; rtc_read(&t);
    u32 date = ((u32)(t.year - 1980) << 9) | (t.month << 5) | t.day;
    u32 time = (t.hour << 11) | (t.min << 5) | (t.sec / 2);
    return date << 16 | time;
}

/* ------------------------------------------------------------------ */
/* FAT table access through a small write-back sector cache             */
static struct fatcache *cache_get(struct fsvol *v, u32 sec) {
    struct fatcache *c = v->cache;
    for (int i = 0; i < CACHE_N; i++) if (c[i].used && c[i].sec == sec) return &c[i];
    int victim = v->cache_next++ % CACHE_N;
    struct fatcache *e = &c[victim];
    if (e->used && e->dirty)
        for (u32 f = 0; f < v->nfats; f++) disk_write(v->disk, v->lba0 + v->rsvd + f * v->fatsz + e->sec, 1, e->data);
    e->used = false; e->dirty = false;
    if (!disk_read(v->disk, v->lba0 + v->rsvd + sec, 1, e->data)) return NULL;
    e->sec = sec; e->used = true;
    return e;
}
static void fat_flush(struct fsvol *v) {
    struct fatcache *c = v->cache;
    for (int i = 0; i < CACHE_N; i++)
        if (c[i].used && c[i].dirty) {
            for (u32 f = 0; f < v->nfats; f++) disk_write(v->disk, v->lba0 + v->rsvd + f * v->fatsz + c[i].sec, 1, c[i].data);
            c[i].dirty = false;
        }
}
static int fat_byte(struct fsvol *v, u32 off) {
    struct fatcache *e = cache_get(v, off / 512);
    return e ? e->data[off % 512] : -1;
}
static void fat_set_byte(struct fsvol *v, u32 off, u8 val) {
    struct fatcache *e = cache_get(v, off / 512);
    if (e) { e->data[off % 512] = val; e->dirty = true; }
}

static u32 fat_get(struct fsvol *v, u32 c) {
    u32 val;
    if (v->fatbits == 12) {
        u32 off = c + c / 2;
        val = (u32)fat_byte(v, off) | (u32)fat_byte(v, off + 1) << 8;
        val = (c & 1) ? val >> 4 : val & 0xFFF;
        if (val >= 0xFF8) return EOC;
        if (val == 0xFF7) return 0x0FFFFFF7;
    } else if (v->fatbits == 16) {
        u32 off = c * 2;
        val = (u32)fat_byte(v, off) | (u32)fat_byte(v, off + 1) << 8;
        if (val >= 0xFFF8) return EOC;
        if (val == 0xFFF7) return 0x0FFFFFF7;
    } else {
        u32 off = c * 4;
        val = (u32)fat_byte(v, off) | (u32)fat_byte(v, off + 1) << 8 | (u32)fat_byte(v, off + 2) << 16 | (u32)fat_byte(v, off + 3) << 24;
        val &= 0x0FFFFFFF;
        if (val >= 0x0FFFFFF8) return EOC;
    }
    return val;
}
static void fat_set(struct fsvol *v, u32 c, u32 val) {
    if (v->fatbits == 12) {
        val &= 0xFFF;
        u32 off = c + c / 2;
        u32 cur = (u32)fat_byte(v, off) | (u32)fat_byte(v, off + 1) << 8;
        cur = (c & 1) ? (cur & 0x000F) | (val << 4) : (cur & 0xF000) | val;
        fat_set_byte(v, off, cur & 0xFF); fat_set_byte(v, off + 1, cur >> 8);
    } else if (v->fatbits == 16) {
        val &= 0xFFFF;
        fat_set_byte(v, c * 2, val & 0xFF); fat_set_byte(v, c * 2 + 1, val >> 8);
    } else {
        u32 off = c * 4;
        u32 keep = (u32)fat_byte(v, off + 3) & 0xF0;
        fat_set_byte(v, off, val & 0xFF); fat_set_byte(v, off + 1, (val >> 8) & 0xFF);
        fat_set_byte(v, off + 2, (val >> 16) & 0xFF); fat_set_byte(v, off + 3, ((val >> 24) & 0x0F) | keep);
    }
}

static u32 alloc_cluster(struct fsvol *v, u32 prev) {
    u32 n = v->clusters + 2;
    u32 start = v->next_free >= 2 && v->next_free < n ? v->next_free : 2;
    for (u32 i = 0; i < v->clusters; i++) {
        u32 c = start + i; if (c >= n) c -= v->clusters;
        if (fat_get(v, c) == 0) {
            fat_set(v, c, EOC);
            if (prev) fat_set(v, prev, c);
            v->next_free = c + 1;
            v->free_clusters_known = false;
            return c;
        }
    }
    return 0;
}
static void free_chain(struct fsvol *v, u32 c) {
    for (int guard = 0; c >= 2 && c < v->clusters + 2 && guard < 0x1000000; guard++) {
        u32 nx = fat_get(v, c);
        fat_set(v, c, 0);
        if (nx == EOC || nx < 2) break;
        c = nx;
    }
}

static u64 clus_lba(struct fsvol *v, u32 c) { return v->lba0 + v->datalba + (u64)(c - 2) * v->spc; }
static u32 clus_bytes(struct fsvol *v) { return v->spc * v->bps; }

/* read a whole cluster chain (up to max bytes); returns bytes read */
static u32 read_chain(struct fsvol *v, u32 c, u8 *buf, u32 max) {
    u32 cb = clus_bytes(v), got = 0;
    u8 *tmp = NULL;
    while (c >= 2 && c < v->clusters + 2 && got < max) {
        /* gather a run of consecutive clusters for one bigger read */
        u32 run = 1, last = c, nx;
        while ((nx = fat_get(v, last)) == last + 1 && (got + (run + 1) * cb) <= max && run < 64) { run++; last = nx; }
        u32 bytes = run * cb;
        if (got + bytes <= max) { if (!disk_read(v->disk, clus_lba(v, c), run * v->spc, buf + got)) break; got += bytes; }
        else {
            if (!tmp) tmp = kmalloc(cb);
            if (!tmp || !disk_read(v->disk, clus_lba(v, c), v->spc, tmp)) break;
            memcpy(buf + got, tmp, max - got); got = max; break;
        }
        c = fat_get(v, last);
        if (c == EOC) break;
    }
    kfree(tmp);
    return got;
}
static u32 chain_len(struct fsvol *v, u32 c) {
    u32 n = 0;
    while (c >= 2 && c < v->clusters + 2 && n < 0x1000000) { n++; c = fat_get(v, c); if (c == EOC) break; }
    return n;
}

/* ------------------------------------------------------------------ */
/* directories: read and written as a whole                             */
static u8 *dir_read(struct fsvol *v, u32 clus, u32 *len) {
    if (clus == 0 && v->fatbits != 32) {                  /* FAT12/16 fixed root */
        u32 bytes = v->rootsecs * v->bps;
        u8 *b = kmalloc(bytes);
        if (!b || !disk_read(v->disk, v->lba0 + v->rootlba, v->rootsecs, b)) { kfree(b); return NULL; }
        *len = bytes; return b;
    }
    if (clus == 0) clus = v->rootclus;
    u32 bytes = chain_len(v, clus) * clus_bytes(v);
    u8 *b = kmalloc(bytes ? bytes : 1);
    if (!b) return NULL;
    *len = read_chain(v, clus, b, bytes);
    return b;
}
static bool dir_write(struct fsvol *v, u32 clus, const u8 *buf, u32 len) {
    if (clus == 0 && v->fatbits != 32) return disk_write(v->disk, v->lba0 + v->rootlba, v->rootsecs, buf);
    if (clus == 0) clus = v->rootclus;
    u32 cb = clus_bytes(v), off = 0, c = clus, prev = 0;
    while (off < len) {
        if (c < 2 || c == EOC) {                           /* grow the folder */
            c = alloc_cluster(v, prev);
            if (!c) return false;
        }
        if (!disk_write(v->disk, clus_lba(v, c), v->spc, buf + off)) return false;
        off += cb; prev = c;
        u32 nx = fat_get(v, c);
        c = nx == EOC ? 0 : nx;
    }
    fat_flush(v);
    return true;
}

static u8 lfn_sum(const u8 *sn) { u8 s = 0; for (int i = 0; i < 11; i++) s = (u8)(((s & 1) << 7) + (s >> 1) + sn[i]); return s; }

static void short_to_name(const u8 *e, char *out) {
    int p = 0;
    for (int i = 0; i < 8 && e[i] != ' '; i++) out[p++] = (e[12] & 0x08) ? tolower(e[i]) : e[i];
    if (e[8] != ' ') { out[p++] = '.'; for (int i = 8; i < 11 && e[i] != ' '; i++) out[p++] = (e[12] & 0x10) ? tolower(e[i]) : e[i]; }
    out[p] = 0;
    if ((u8)out[0] == 0x05) out[0] = (char)0xE5;
}

static struct fnode *add_child(struct fnode *d, const char *name, bool dir) {
    struct fnode *n = kzalloc(sizeof *n);
    if (!n) return NULL;
    strlcpy(n->name, name, sizeof n->name);
    n->dir = dir; n->parent = d; n->vol = d->vol;
    struct fnode **pp = &d->child;
    while (*pp && ((*pp)->dir > dir || ((*pp)->dir == dir && strcasecmp((*pp)->name, name) < 0))) pp = &(*pp)->next;
    n->next = *pp; *pp = n;
    return n;
}

static bool fat_load_dir(struct fnode *d) {
    struct fsvol *v = d->vol;
    u32 len;
    u8 *b = dir_read(v, d->clus, &len);
    if (!b) return false;
    char lfn[260]; int lfn_n = 0; u8 lfn_ck = 0; bool lfn_ok = false;
    for (u32 i = 0; i * 32 < len; i++) {
        u8 *e = b + i * 32;
        if (e[0] == 0) break;
        if (e[0] == 0xE5) { lfn_ok = false; lfn_n = 0; continue; }
        if (e[11] == 0x0F) {
            int ord = e[0] & 0x3F;
            if (e[0] & 0x40) { memset(lfn, 0, sizeof lfn); lfn_n = 0; lfn_ok = true; lfn_ck = e[13]; }
            if (ord < 1 || ord > 20 || e[13] != lfn_ck) { lfn_ok = false; continue; }
            static const u8 pos[13] = { 1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30 };
            for (int k = 0; k < 13; k++) {
                u16 ch = e[pos[k]] | e[pos[k] + 1] << 8;
                int at = (ord - 1) * 13 + k;
                if (at < 259 && ch != 0xFFFF && ch) lfn[at] = ch < 0x80 ? (char)ch : '_';
            }
            lfn_n++;
            continue;
        }
        if (e[11] & 0x08) { lfn_ok = false; lfn_n = 0; continue; }        /* volume label */
        char name[260];
        bool use_lfn = lfn_ok && lfn_n && lfn_sum(e) == lfn_ck && lfn[0];
        if (use_lfn) strlcpy(name, lfn, sizeof name); else short_to_name(e, name);
        int lc = use_lfn ? lfn_n : 0;
        lfn_ok = false; lfn_n = 0;
        if (!strcmp(name, ".") || !strcmp(name, "..")) continue;
        bool isdir = e[11] & 0x10;
        struct fnode *c = add_child(d, name, isdir);
        if (!c) break;
        c->clus = (u32)(*(u16 *)(e + 20)) << 16 | *(u16 *)(e + 26);
        if (v->fatbits != 32) c->clus &= 0xFFFF;
        c->size = isdir ? 0 : *(u32 *)(e + 28);
        c->disk_size = c->size;
        c->dir_index = i; c->lfn_count = (u8)lc;
        c->mtime = *(u32 *)(e + 22);
        c->attr = e[11];
    }
    kfree(b);
    return true;
}

static bool fat_load_file(struct fnode *f) {
    struct fsvol *v = f->vol;
    u32 sz = f->disk_size;
    u8 *buf = kmalloc(sz + 64);
    if (!buf) return false;
    u32 got = sz ? read_chain(v, f->clus, buf, sz) : 0;
    if (got < sz) { kfree(buf); return false; }
    kfree(f->data);
    f->data = buf; f->size = sz; f->cap = sz + 64;
    return true;
}

/* rewrite this node's directory entry (size, first cluster, time) */
static bool update_entry(struct fnode *f) {
    struct fsvol *v = f->vol;
    struct fnode *d = f->parent;
    u32 len;
    u8 *b = dir_read(v, d->clus, &len);
    if (!b) return false;
    if ((f->dir_index + 1) * 32 > len) { kfree(b); return false; }
    u8 *e = b + f->dir_index * 32;
    *(u16 *)(e + 20) = (u16)(f->clus >> 16);
    *(u16 *)(e + 26) = (u16)(f->clus & 0xFFFF);
    *(u32 *)(e + 28) = f->dir ? 0 : f->size;
    *(u32 *)(e + 22) = f->mtime;
    *(u16 *)(e + 18) = (u16)(f->mtime >> 16);                /* access date */
    bool ok = dir_write(v, d->clus, b, len);
    kfree(b);
    return ok;
}

static bool fat_write_file(struct fnode *f) {
    struct fsvol *v = f->vol;
    u32 cb = clus_bytes(v);
    u32 need = (f->size + cb - 1) / cb;
    /* reuse the existing chain, then grow or shrink it */
    u32 have = f->clus >= 2 ? chain_len(v, f->clus) : 0;
    if (!need) { if (f->clus >= 2) free_chain(v, f->clus); f->clus = 0; }
    else {
        if (!have) { f->clus = alloc_cluster(v, 0); have = f->clus ? 1 : 0; if (!have) return false; }
        u32 c = f->clus, idx = 1;
        while (idx < need) {
            u32 nx = fat_get(v, c);
            if (nx == EOC || nx < 2) { nx = alloc_cluster(v, c); if (!nx) { fat_flush(v); return false; } }
            c = nx; idx++;
        }
        u32 rest = fat_get(v, c);
        if (rest != EOC && rest >= 2) { free_chain(v, rest); fat_set(v, c, EOC); }
        /* write the data, a cluster run at a time */
        u8 *tmp = kmalloc(cb);
        if (!tmp) return false;
        c = f->clus;
        for (u32 i = 0; i < need; i++) {
            u32 off = i * cb, n = MIN(cb, f->size - off);
            const u8 *src = f->data + off;
            if (n < cb) { memset(tmp, 0, cb); memcpy(tmp, src, n); src = tmp; }
            if (!disk_write(v->disk, clus_lba(v, c), v->spc, src)) { kfree(tmp); fat_flush(v); return false; }
            c = fat_get(v, c);
        }
        kfree(tmp);
    }
    fat_flush(v);
    f->mtime = now_dos();
    f->disk_size = f->size;
    return update_entry(f);
}

/* make an 8.3 name; returns true if the long name is needed as well */
static bool make_short(struct fnode *d, const u8 *dirbuf, u32 len, const char *name, u8 *sn, u8 *caseflags) {
    memset(sn, ' ', 11); *caseflags = 0;
    const char *dot = strrchr(name, '.');
    int blen = dot && dot != name ? (int)(dot - name) : (int)strlen(name);
    int elen = dot && dot != name ? (int)strlen(dot + 1) : 0;
    bool fits = blen >= 1 && blen <= 8 && elen <= 3;
    bool lower_b = false, upper_b = false, lower_e = false, upper_e = false;
    for (int i = 0; name[i]; i++) {
        char ch = name[i];
        bool inext = dot && dot != name && name + i > dot;
        if (name + i == dot) continue;
        if (!(isalnum(ch) || strchr("!#$%&'()-@^_`{}~", ch))) fits = false;
        if (ch >= 'a' && ch <= 'z') { if (inext) lower_e = true; else lower_b = true; }
        if (ch >= 'A' && ch <= 'Z') { if (inext) upper_e = true; else upper_b = true; }
    }
    if ((lower_b && upper_b) || (lower_e && upper_e)) fits = false;
    int k = 0;
    for (int i = 0; i < blen && k < 8; i++) { char ch = toupper(name[i]); if (isalnum(ch) || strchr("!#$%&'()-@^_`{}~", ch)) sn[k++] = ch; else if (ch != ' ' && ch != '.') sn[k++] = '_'; }
    if (!k) sn[k++] = '_';
    for (int i = 0, j = 8; i < elen && j < 11; i++) { char ch = toupper(dot[1 + i]); if (isalnum(ch) || strchr("!#$%&'()-@^_`{}~", ch)) sn[j++] = ch; else if (ch != ' ') sn[j++] = '_'; }
    if (fits) { if (lower_b) *caseflags |= 0x08; if (lower_e) *caseflags |= 0x10; return false; }
    /* long name: BASIS~N, unique in this folder */
    int bl = 0; while (bl < 8 && sn[bl] != ' ') bl++;
    for (int n = 1; n < 1000000; n++) {
        char tail[8]; snprintf(tail, sizeof tail, "~%d", n);
        int tl = strlen(tail), keep = MIN(bl, 8 - tl);
        u8 cand[11]; memcpy(cand, sn, 11);
        for (int i = keep; i < 8; i++) cand[i] = ' ';
        memcpy(cand + keep, tail, tl);
        bool clash = false;
        for (u32 i = 0; i * 32 < len; i++) { const u8 *e = dirbuf + i * 32; if (!e[0]) break; if (e[0] != 0xE5 && e[11] != 0x0F && !memcmp(e, cand, 11)) { clash = true; break; } }
        if (!clash) { memcpy(sn, cand, 11); break; }
    }
    (void)d;
    return true;
}

/* place a (long name +) short entry into folder d; returns entry index or -1 */
static int place_entry(struct fnode *d, const char *name, u8 attr, u32 clus, u32 size, u32 mtime, int *lfn_out) {
    struct fsvol *v = d->vol;
    u32 len;
    u8 *b = dir_read(v, d->clus, &len);
    if (!b) return -1;
    u8 sn[11], cf;
    bool need_lfn = make_short(d, b, len, name, sn, &cf);
    int nl = need_lfn ? ((int)strlen(name) + 12) / 13 : 0;
    int need = nl + 1;
    /* find a run of free entries */
    int run = 0, at = -1;
    u32 total = len / 32;
    for (u32 i = 0; i < total; i++) {
        u8 *e = b + i * 32;
        if (e[0] == 0 || e[0] == 0xE5) { if (++run == need) { at = (int)i - need + 1; break; } }
        else run = 0;
    }
    if (at < 0) {
        if (d->clus == 0 && v->fatbits != 32) { kfree(b); return -1; }        /* fixed root is full */
        u32 grow = clus_bytes(v);
        u8 *nb = kzalloc(len + grow);
        if (!nb) { kfree(b); return -1; }
        memcpy(nb, b, len); kfree(b); b = nb;
        /* first free entry at the end of the used ones */
        u32 i = 0; while (i < total && b[i * 32]) i++;
        at = (int)i; total = (len + grow) / 32; len += grow;
    }
    u8 ck = lfn_sum(sn);
    static const u8 pos[13] = { 1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30 };
    int nlen = strlen(name);
    for (int k = 0; k < nl; k++) {
        int ord = nl - k;                                    /* entries are stored last part first */
        u8 *e = b + (at + k) * 32;
        memset(e, 0, 32);
        e[0] = (u8)(ord | (k == 0 ? 0x40 : 0)); e[11] = 0x0F; e[13] = ck;
        for (int c = 0; c < 13; c++) {
            int ci = (ord - 1) * 13 + c;
            u16 ch = ci < nlen ? (u8)name[ci] : ci == nlen ? 0 : 0xFFFF;
            e[pos[c]] = ch & 0xFF; e[pos[c] + 1] = ch >> 8;
        }
    }
    u8 *e = b + (at + nl) * 32;
    memset(e, 0, 32);
    memcpy(e, sn, 11);
    e[11] = attr; e[12] = cf;
    *(u32 *)(e + 14) = mtime; *(u32 *)(e + 22) = mtime; *(u16 *)(e + 18) = (u16)(mtime >> 16);
    *(u16 *)(e + 20) = (u16)(clus >> 16); *(u16 *)(e + 26) = (u16)(clus & 0xFFFF);
    *(u32 *)(e + 28) = size;
    bool ok = dir_write(v, d->clus, b, len);
    kfree(b);
    if (!ok) return -1;
    *lfn_out = nl;
    return at + nl;
}

static bool remove_entry(struct fnode *f) {
    struct fsvol *v = f->vol;
    u32 len;
    u8 *b = dir_read(v, f->parent->clus, &len);
    if (!b) return false;
    for (int k = (int)f->dir_index - f->lfn_count; k <= (int)f->dir_index; k++)
        if (k >= 0 && (u32)(k + 1) * 32 <= len) b[k * 32] = 0xE5;
    bool ok = dir_write(v, f->parent->clus, b, len);
    kfree(b);
    return ok;
}

static struct fnode *fat_create(struct fnode *d, const char *name, bool dir) {
    struct fsvol *v = d->vol;
    u32 clus = 0, t = now_dos();
    if (dir) {
        clus = alloc_cluster(v, 0);
        if (!clus) return NULL;
        u32 cb = clus_bytes(v);
        u8 *z = kzalloc(cb);
        if (!z) return NULL;
        memcpy(z, ".          ", 11); z[11] = 0x10;
        *(u16 *)(z + 20) = (u16)(clus >> 16); *(u16 *)(z + 26) = (u16)clus;
        *(u32 *)(z + 22) = t;
        u32 pc = (d == v->root) ? 0 : d->clus;
        memcpy(z + 32, "..         ", 11); z[43] = 0x10;
        *(u16 *)(z + 52) = (u16)(pc >> 16); *(u16 *)(z + 58) = (u16)pc;
        *(u32 *)(z + 54) = t;
        disk_write(v->disk, clus_lba(v, clus), v->spc, z);
        kfree(z);
        fat_flush(v);
    }
    int lfn;
    int idx = place_entry(d, name, dir ? 0x10 : 0x20, clus, 0, t, &lfn);
    if (idx < 0) { if (clus) { free_chain(v, clus); fat_flush(v); } return NULL; }
    struct fnode *n = add_child(d, name, dir);
    if (!n) return NULL;
    n->clus = clus; n->dir_index = idx; n->lfn_count = (u8)lfn; n->mtime = t; n->loaded = true;
    n->attr = dir ? 0x10 : 0x20;
    return n;
}

static bool fat_delete(struct fnode *f) {
    struct fsvol *v = f->vol;
    if (f->dir) {
        fs_load(f);
        while (f->child) { struct fnode *c = f->child; if (!fat_delete(c)) return false; }
    }
    if (!remove_entry(f)) return false;
    if (f->clus >= 2) free_chain(v, f->clus);
    fat_flush(v);
    /* unlink from the tree */
    struct fnode **pp = &f->parent->child;
    while (*pp && *pp != f) pp = &(*pp)->next;
    if (*pp) *pp = f->next;
    kfree(f->data); kfree(f);
    return true;
}

static bool fat_rename(struct fnode *f, const char *name) {
    if (!remove_entry(f)) return false;
    int lfn;
    int idx = place_entry(f->parent, name, f->attr ? f->attr : (f->dir ? 0x10 : 0x20), f->clus, f->dir ? 0 : f->disk_size, f->mtime ? f->mtime : now_dos(), &lfn);
    if (idx < 0) return false;
    f->dir_index = idx; f->lfn_count = (u8)lfn;
    return true;
}

bool fat_probe(const u8 *bs) {
    if (bs[510] != 0x55 || bs[511] != 0xAA) return false;
    if (bs[0] != 0xEB && bs[0] != 0xE9) return false;
    u16 bps = *(const u16 *)(bs + 11);
    u8 spc = bs[13];
    if (bps != 512 || !spc || (spc & (spc - 1)) || !bs[16] || !*(const u16 *)(bs + 14)) return false;
    return !memcmp(bs + 54, "FAT", 3) || !memcmp(bs + 82, "FAT", 3) || (*(const u16 *)(bs + 22) == 0 && *(const u32 *)(bs + 36));
}

struct fsvol *fat_mount(struct disk *d, u64 lba) {
    u8 bs[512];
    if (d->sector != 512 || !disk_read(d, lba, 1, bs) || !fat_probe(bs)) return NULL;
    struct fsvol *v = kzalloc(sizeof *v);
    if (!v) return NULL;
    v->kind = VOL_FAT; v->disk = d; v->lba0 = lba;
    v->bps = 512; v->spc = bs[13]; v->rsvd = *(u16 *)(bs + 14); v->nfats = bs[16];
    v->rootent = *(u16 *)(bs + 17);
    u32 tot = *(u16 *)(bs + 19) ? *(u16 *)(bs + 19) : *(u32 *)(bs + 32);
    v->fatsz = *(u16 *)(bs + 22) ? *(u16 *)(bs + 22) : *(u32 *)(bs + 36);
    v->rootsecs = (v->rootent * 32 + 511) / 512;
    v->rootlba = v->rsvd + v->nfats * v->fatsz;
    v->datalba = v->rootlba + v->rootsecs;
    if (tot <= v->datalba) { kfree(v); return NULL; }
    v->clusters = (tot - v->datalba) / v->spc;
    v->fatbits = v->clusters < 4085 ? 12 : v->clusters < 65525 ? 16 : 32;
    const u8 *lab;
    if (v->fatbits == 32) {
        v->rootclus = *(u32 *)(bs + 44);
        v->fsinfo = *(u16 *)(bs + 48);
        lab = bs + 71;
        u8 fi[512];
        if (v->fsinfo && v->fsinfo < v->rsvd && disk_read(d, lba + v->fsinfo, 1, fi) && *(u32 *)fi == 0x41615252)
            v->next_free = *(u32 *)(fi + 492);
    } else lab = bs + 43;
    snprintf(v->typename, sizeof v->typename, "FAT%d", v->fatbits);
    /* the volume label, if any (boot sector copy) */
    char l[12]; memcpy(l, lab, 11); l[11] = 0;
    for (int i = 10; i >= 0 && l[i] == ' '; i--) l[i] = 0;
    if (strcmp(l, "NO NAME") && l[0] && bs[(v->fatbits == 32 ? 66 : 38)] == 0x29) strlcpy(v->label, l, sizeof v->label);
    v->cache = kzalloc(sizeof(struct fatcache) * CACHE_N);
    if (!v->cache) { kfree(v); return NULL; }
    if (v->fatbits == 32 && v->fsinfo) {
        /* the stored free-cluster hint goes stale once we write: mark it unknown */
        u8 fi[512];
        if (disk_read(d, lba + v->fsinfo, 1, fi) && *(u32 *)fi == 0x41615252 && *(u32 *)(fi + 488) != 0xFFFFFFFF) {
            *(u32 *)(fi + 488) = 0xFFFFFFFF;
            disk_write(d, lba + v->fsinfo, 1, fi);
        }
    }
    return v;
}

/* ------------------------------------------------------------------ */
/* ISO 9660 (CDs), read only                                           */
static bool iso_load_dir(struct fnode *d) {
    struct fsvol *v = d->vol;
    u32 size = d->disk_size, secs = (size + 2047) / 2048;
    u8 *b = kmalloc(secs * 2048);
    if (!b || !disk_read(v->disk, d->clus, secs, b)) { kfree(b); return false; }
    for (u32 off = 0; off < size;) {
        u8 *r = b + off;
        if (!r[0]) { off = (off / 2048 + 1) * 2048; continue; }     /* records don't cross sectors */
        u8 nl = r[32];
        if (!(nl == 1 && (r[33] == 0 || r[33] == 1))) {
            char name[128]; int n = MIN(nl, 120);
            memcpy(name, r + 33, n); name[n] = 0;
            char *semi = strchr(name, ';'); if (semi) *semi = 0;
            int L = strlen(name); if (L && name[L - 1] == '.') name[L - 1] = 0;
            bool isdir = r[25] & 2;
            struct fnode *c = add_child(d, name, isdir);
            if (c) { c->clus = *(u32 *)(r + 2); c->disk_size = *(u32 *)(r + 10); c->size = isdir ? 0 : c->disk_size; }
        }
        off += r[0];
    }
    kfree(b);
    return true;
}
static bool iso_load_file(struct fnode *f) {
    struct fsvol *v = f->vol;
    u32 secs = (f->disk_size + 2047) / 2048;
    u8 *b = kmalloc(secs * 2048 + 64);
    if (!b || (secs && !disk_read(v->disk, f->clus, secs, b))) { kfree(b); return false; }
    kfree(f->data);
    f->data = b; f->size = f->disk_size; f->cap = secs * 2048 + 64;
    return true;
}
struct fsvol *iso_mount(struct disk *d) {
    u8 *pvd = kmalloc(2048);
    if (!pvd) return NULL;
    if (!disk_read(d, 16, 1, pvd) || pvd[0] != 1 || memcmp(pvd + 1, "CD001", 5)) { kfree(pvd); return NULL; }
    struct fsvol *v = kzalloc(sizeof *v);
    if (!v) { kfree(pvd); return NULL; }
    v->kind = VOL_ISO; v->disk = d; v->readonly = true;
    strlcpy(v->typename, "ISO 9660", sizeof v->typename);
    char l[33]; memcpy(l, pvd + 40, 32); l[32] = 0;
    for (int i = 31; i >= 0 && l[i] == ' '; i--) l[i] = 0;
    strlcpy(v->label, l, sizeof v->label);
    v->rootclus = *(u32 *)(pvd + 156 + 2);
    v->rootsize = *(u32 *)(pvd + 156 + 10);
    v->clusters = *(u32 *)(pvd + 80);                   /* volume size in 2 KB blocks */
    d->sectors = v->clusters;
    kfree(pvd);
    return v;
}

/* ------------------------------------------------------------------ */
/* hooks called by fs.c                                                */
void vol_attach(struct fsvol *v, struct fnode *parent, const char *name) {
    struct fnode *r = fs_create_in(parent, name, true);
    if (!r) return;
    r->vol = v; v->root = r; r->is_mount = true;
    r->clus = v->kind == VOL_ISO ? v->rootclus : 0;
    r->disk_size = v->rootsize;
}

bool vol_load(struct fnode *n) {
    bool ok;
    if (n->vol->kind == VOL_ISO) ok = n->dir ? iso_load_dir(n) : iso_load_file(n);
    else ok = n->dir ? fat_load_dir(n) : fat_load_file(n);
    if (ok) n->loaded = true;
    return ok;
}
bool vol_write(struct fnode *f) { return !f->vol->readonly && f->vol->kind == VOL_FAT && fat_write_file(f); }
struct fnode *vol_create(struct fnode *d, const char *name, bool dir) {
    if (d->vol->readonly || d->vol->kind != VOL_FAT) return NULL;
    return fat_create(d, name, dir);
}
bool vol_delete(struct fnode *f) {
    if (f->vol->readonly || f->vol->kind != VOL_FAT || f->is_mount) return false;
    return fat_delete(f);
}
bool vol_rename(struct fnode *f, const char *name) {
    if (f->vol->readonly || f->vol->kind != VOL_FAT || f->is_mount) return false;
    return fat_rename(f, name);
}
bool vol_readonly(struct fnode *f) { return f->vol && f->vol->readonly; }

/* free space in bytes (counts the FAT once per mount, then estimates) */
u64 vol_free_bytes(struct fsvol *v) {
    if (v->kind != VOL_FAT) return 0;
    if (!v->free_clusters_known) {
        u32 n = 0;
        for (u32 c = 2; c < v->clusters + 2; c++) if (fat_get(v, c) == 0) n++;
        v->free_clusters = n; v->free_clusters_known = true;
    }
    return (u64)v->free_clusters * clus_bytes(v);
}
u64 vol_total_bytes(struct fsvol *v) {
    if (v->kind == VOL_ISO) return (u64)v->clusters * 2048;
    return (u64)v->clusters * clus_bytes(v);
}
