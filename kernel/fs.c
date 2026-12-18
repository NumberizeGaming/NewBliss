/* openHorizon - the file tree: folders and files in memory (the RAM disk),
   plus drives mounted under /Drives (see fat.c), which are read on first use
   and written through on every change */
#include "kernel.h"

static struct fnode root;

struct fnode *fs_root(void) { return &root; }

const char *fs_ext(const char *name) {
    const char *d = strrchr(name, '.');
    return d ? d + 1 : "";
}

bool fs_load(struct fnode *n) {
    if (!n || !n->vol || n->loaded) return true;
    return vol_load(n);
}
bool fs_readonly(struct fnode *f) { return f && f->vol && vol_readonly(f); }

static struct fnode *find_child(struct fnode *d, const char *name, int len) {
    fs_load(d);
    for (struct fnode *c = d->child; c; c = c->next)
        if ((int)strlen(c->name) == len && !strncasecmp(c->name, name, len)) return c;
    return NULL;
}

struct fnode *fs_lookup_from(struct fnode *cwd, const char *path) {
    struct fnode *n = (path[0] == '/' || !cwd) ? &root : cwd;
    const char *p = path;
    while (*p) {
        while (*p == '/') p++;
        if (!*p) break;
        const char *e = p;
        while (*e && *e != '/') e++;
        int len = e - p;
        if (len == 1 && p[0] == '.') {}
        else if (len == 2 && p[0] == '.' && p[1] == '.') { if (n->parent) n = n->parent; }
        else {
            if (!n->dir) return NULL;
            n = find_child(n, p, len);
            if (!n) return NULL;
        }
        p = e;
    }
    fs_load(n);
    return n;
}
struct fnode *fs_lookup(const char *path) { return fs_lookup_from(&root, path); }

struct fnode *fs_create_in(struct fnode *d, const char *name, bool dir) {
    if (!d || !d->dir || !*name || strchr(name, '/')) return NULL;
    struct fnode *ex = find_child(d, name, strlen(name));
    if (ex) return ex->dir == dir ? ex : NULL;
    if (d->vol) return vol_create(d, name, dir);
    struct fnode *n = kzalloc(sizeof *n);
    if (!n) return NULL;
    strlcpy(n->name, name, sizeof n->name);
    n->dir = dir;
    n->parent = d;
    /* keep folders first, then alphabetical */
    struct fnode **pp = &d->child;
    while (*pp && ((*pp)->dir > dir || ((*pp)->dir == dir && strcasecmp((*pp)->name, name) < 0))) pp = &(*pp)->next;
    n->next = *pp;
    *pp = n;
    return n;
}

struct fnode *fs_create(const char *path, bool dir) {
    char buf[256];
    strlcpy(buf, path, sizeof buf);
    char *slash = strrchr(buf, '/');
    struct fnode *parent = &root;
    const char *name = buf;
    if (slash) { *slash = 0; parent = fs_lookup(buf[0] ? buf : "/"); name = slash + 1; }
    return fs_create_in(parent, name, dir);
}

bool fs_write(struct fnode *f, const void *data, u32 len) {
    if (!f || f->dir || fs_readonly(f)) return false;
    fs_load(f);
    if (len > f->cap) {
        u8 *nd = kmalloc(len + 64);
        if (!nd) return false;
        kfree(f->data);
        f->data = nd; f->cap = len + 64;
    }
    if (len) memmove(f->data, data, len);
    f->size = len;
    if (f->vol) return vol_write(f);
    return true;
}

bool fs_append(struct fnode *f, const void *data, u32 len) {
    if (!f || f->dir || fs_readonly(f)) return false;
    fs_load(f);
    if (f->size + len > f->cap) {
        u32 nc = (f->size + len) * 2 + 64;
        u8 *nd = kmalloc(nc);
        if (!nd) return false;
        if (f->size) memcpy(nd, f->data, f->size);
        kfree(f->data);
        f->data = nd; f->cap = nc;
    }
    memcpy(f->data + f->size, data, len);
    f->size += len;
    if (f->vol) return vol_write(f);
    return true;
}

static void free_tree(struct fnode *n) {
    struct fnode *c = n->child;
    while (c) { struct fnode *nx = c->next; free_tree(c); c = nx; }
    kfree(n->data);
    kfree(n);
}

bool fs_delete(struct fnode *f) {
    if (!f || f == &root || f->is_mount) return false;
    if (f->vol) return vol_delete(f);
    if (f == fs_drives_dir()) return false;
    struct fnode **pp = &f->parent->child;
    while (*pp && *pp != f) pp = &(*pp)->next;
    if (!*pp) return false;
    *pp = f->next;
    free_tree(f);
    return true;
}

void fs_path(struct fnode *f, char *out, int size) {
    if (f == &root || !f) { strlcpy(out, "/", size); return; }
    const char *parts[32]; int n = 0;
    for (struct fnode *p = f; p && p != &root && n < 32; p = p->parent) parts[n++] = p->name;
    out[0] = 0;
    while (n--) { strlcat(out, "/", size); strlcat(out, parts[n], size); }
}

int fs_count(struct fnode *d) { int n = 0; for (struct fnode *c = d->child; c; c = c->next) n++; return n; }

static void totals(struct fnode *n, u32 *bytes, u32 *files) {
    for (struct fnode *c = n->child; c; c = c->next) {
        if (c->vol) continue;                       /* RAM disk only */
        if (c->dir) totals(c, bytes, files);
        else { *bytes += c->size; (*files)++; }
    }
}
u32 fs_total_bytes(void) { u32 b = 0, f = 0; totals(&root, &b, &f); return b; }
u32 fs_total_files(void) { u32 b = 0, f = 0; totals(&root, &b, &f); return f; }

static void put(const char *path, const char *text) {
    struct fnode *f = fs_create(path, false);
    if (f) fs_write(f, text, strlen(text));
}

void fs_init(void) {
    strcpy(root.name, "/");
    root.dir = true;
    fs_create("/Documents", true);
    fs_create("/System", true);
    put("/Documents/readme.txt",
        "Welcome to " OS_NAME " " OS_VERSION "!\r\n\r\n"
        "openHorizon is the open-source base of HorizonOS: a small command-line\r\n"
        "operating system. Type help to see the commands.\r\n\r\n"
        "Files on R: (this RAM disk) are gone when you restart.\r\n"
        "Files on your drives (C:, D: and so on) are kept.\r\n");
    put("/System/version.txt", OS_NAME " " OS_VERSION "\r\nLicence: MIT\r\n");
}
bool fs_rename(struct fnode *f, const char *name) {
    if (!f || !f->parent || !*name || strchr(name, '/') || f->is_mount || f == fs_drives_dir()) return false;
    struct fnode *ex = find_child(f->parent, name, strlen(name));
    if (ex && ex != f) return false;
    if (f->vol && !vol_rename(f, name)) return false;
    /* take it out and put it back in sorted order */
    struct fnode *d = f->parent, **pp = &d->child;
    while (*pp && *pp != f) pp = &(*pp)->next;
    if (*pp) *pp = f->next;
    strlcpy(f->name, name, sizeof f->name);
    pp = &d->child;
    while (*pp && ((*pp)->dir > f->dir || ((*pp)->dir == f->dir && strcasecmp((*pp)->name, name) < 0))) pp = &(*pp)->next;
    f->next = *pp; *pp = f;
    return true;
}

/* copy a file or a whole folder into dstdir under a new name (drives included) */
struct fnode *fs_copy_tree(struct fnode *src, struct fnode *dstdir, const char *name) {
    for (struct fnode *p = dstdir; p; p = p->parent) if (p == src) return NULL;     /* into itself */
    struct fnode *n = fs_create_in(dstdir, name, src->dir);
    if (!n) return NULL;
    fs_load(src);
    if (!src->dir) return fs_write(n, src->data, src->size) ? n : NULL;
    for (struct fnode *c = src->child; c; c = c->next) if (!fs_copy_tree(c, n, c->name)) return NULL;
    return n;
}

/* is this node still in the tree? (cheap: walks up, not down) */
bool fs_alive(struct fnode *n) {
    while (n && n != &root) {
        struct fnode *p = n->parent;
        if (!p) return false;
        struct fnode *c = p->child;
        while (c && c != n) c = c->next;
        if (!c) return false;
        n = p;
    }
    return n == &root;
}

/* the mounted volume a node lives on (NULL for the RAM disk) */
struct fsvol *fs_volume(struct fnode *n) { return n ? n->vol : NULL; }