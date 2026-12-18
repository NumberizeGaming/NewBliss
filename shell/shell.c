/* openHorizon - the shell.

   Drives have letters: R: is the RAM disk (the file tree, "/"), and every
   volume under /Drives gets the next free letter from C: up. Paths use
   \ or /.  To add a command, write a cmd_ function and add it to cmds[]. */
#include "oh.h"

static char cwd[256] = "/";                 /* full path of the current folder */
static struct fnode *letters[26];           /* volume roots by letter; R: is the RAM disk */

#define C_ERR  A(LRED, BLACK)
#define C_OK   A(LGREEN, BLACK)
#define C_DIM  A(DGRAY, BLACK)
#define C_HEAD A(G5, BLACK)
#define C_DIR  A(LBLUE, BLACK)
#define C_CMD  A(LCYAN, BLACK)

/* ---------------------------------------------------------------- drive letters and paths */
static bool in_drives(struct fnode *v) {
    struct fnode *dr = fs_drives_dir();
    for (struct fnode *c = dr ? dr->child : NULL; c; c = c->next) if (c == v) return true;
    return false;
}
void drives_refresh(void) {
    for (int i = 2; i < 26; i++) if (letters[i] && !in_drives(letters[i])) letters[i] = NULL;
    struct fnode *dr = fs_drives_dir();
    for (struct fnode *v = dr ? dr->child : NULL; v; v = v->next) {
        if (!v->vol || drive_letter(v)) continue;
        for (int i = 2; i < 26; i++) if (i != 'R' - 'A' && !letters[i]) { letters[i] = v; break; }
    }
    if (!fs_lookup(cwd)) strcpy(cwd, "/");
}
char drive_letter(struct fnode *root) {
    for (int i = 2; i < 26; i++) if (letters[i] == root) return (char)('A' + i);
    return 0;
}
/* the volume root a full path is on, or NULL for the RAM disk */
static struct fnode *vol_of(const char *hp, int *rootlen) {
    for (int i = 2; i < 26; i++) {
        if (!letters[i]) continue;
        char p[200]; fs_path(letters[i], p, sizeof p);
        int n = strlen(p);
        if (!strncasecmp(hp, p, n) && (hp[n] == 0 || hp[n] == '/')) { if (rootlen) *rootlen = n; return letters[i]; }
    }
    if (rootlen) *rootlen = 0;
    return NULL;
}
/* "/Drives/Disk 1 (FAT32)/docs" -> "C:\docs" */
static void dos_path(const char *hp, char *out, int size) {
    int rl; struct fnode *v = vol_of(hp, &rl);
    snprintf(out, size, "%c:\\", v ? drive_letter(v) : 'R');
    const char *rest = hp + rl;
    while (*rest == '/') rest++;
    int n = strlen(out);
    for (; *rest && n < size - 1; rest++) out[n++] = *rest == '/' ? '\\' : *rest;
    out[n] = 0;
}
/* "C:\docs\..\x.txt", "\docs", "a/b" -> a full path, kept inside its drive */
static bool abs_path(const char *in, char *out, int size) {
    char p[256]; int n = 0;
    if (in[0] == '"') in++;
    for (; *in && *in != '"' && n < 255; in++) p[n++] = *in == '\\' ? '/' : *in;
    p[n] = 0;
    char base[256]; const char *rest;
    if (p[0] && p[1] == ':') {
        int L = toupper(p[0]) - 'A';
        if (L < 0 || L >= 26) return false;
        if (L == 'R' - 'A') strcpy(base, "/");
        else if (letters[L]) fs_path(letters[L], base, sizeof base);
        else return false;
        rest = p + 2;
    } else if (p[0] == '/') {                             /* the root of the current drive */
        int rl; struct fnode *v = vol_of(cwd, &rl);
        if (v) fs_path(v, base, sizeof base); else strcpy(base, "/");
        rest = p;
    } else { strlcpy(base, cwd, sizeof base); rest = p; }
    /* .. can't leave the drive's root */
    int keep; vol_of(base, &keep);
    static char segs[32][128]; int ns = 0;
    char root[200]; memcpy(root, base, keep); root[keep] = 0;
    for (int pass = 0; pass < 2; pass++) {
        const char *s = pass ? rest : base + keep;
        while (*s) {
            while (*s == '/') s++;
            if (!*s) break;
            const char *e = s; while (*e && *e != '/') e++;
            int l = e - s;
            if (l == 1 && s[0] == '.') {}
            else if (l == 2 && s[0] == '.' && s[1] == '.') { if (ns) ns--; }
            else if (ns < 32) { memcpy(segs[ns], s, MIN(l, 127)); segs[ns][MIN(l, 127)] = 0; ns++; }
            s = e;
        }
    }
    strlcpy(out, keep ? root : "", size);
    for (int i = 0; i < ns; i++) { strlcat(out, "/", size); strlcat(out, segs[i], size); }
    if (!out[0]) strlcpy(out, "/", size);
    return true;
}
static struct fnode *resolve(const char *path) {
    char hp[256];
    return abs_path(path, hp, sizeof hp) ? fs_lookup(hp) : NULL;
}
static void dos(struct fnode *n, char *out, int size) { char hp[256]; fs_path(n, hp, sizeof hp); dos_path(hp, out, size); }

/* ---------------------------------------------------------------- arguments */
static const char *next_arg(const char *a, char *out, int size) {
    while (*a == ' ') a++;
    int i = 0;
    if (*a == '"') { a++; while (*a && *a != '"' && i < size - 1) out[i++] = *a++; if (*a == '"') a++; }
    else while (*a && *a != ' ' && i < size - 1) out[i++] = *a++;
    out[i] = 0;
    while (*a == ' ') a++;
    return a;
}
static struct fnode *need(const char *a, const char *cmd) {
    struct fnode *f = a[0] ? resolve(a) : NULL;
    if (!f) con_cprintf(C_ERR, "%s: can't find %s\n", cmd, a[0] ? a : "that (give a name)");
    return f;
}

/* ---------------------------------------------------------------- commands */
struct cmd { const char *name; void (*fn)(const char *); const char *help; };
static const struct cmd cmds[];
static int ncmds(void);

static void banner(void) {
    con_cprintf(C_HEAD, "\n  %s %s", OS_NAME, OS_VERSION);
    con_write("  -  an openHorizon distro for running LLMs\n\n  Type ");
    con_cprintf(C_CMD, "chat");
    con_write(" to talk with the language model, or ");
    con_cprintf(C_CMD, "help");
    con_write(" to see all the commands.\n\n");
}

static void cmd_help(const char *a) {
    (void)a;
    for (int i = 0; i < ncmds(); i++)
        if (cmds[i].help) { con_cprintf(C_CMD, "  %-9s", cmds[i].name); con_printf("%s\n", cmds[i].help); }
    con_cprintf(C_DIM, "C: switches to drive C. Up/Down recall commands.\n");
}
static void cmd_clear(const char *a) { (void)a; con_clear(); }
static void cmd_echo(const char *a) { con_printf("%s\n", a); }
static void cmd_ver(const char *a) {
    (void)a;
    con_cprintf(C_HEAD, "%s %s\n", OS_NAME, OS_VERSION);
    con_write("An operating system for running LLMs: the first openHorizon distro.\n");
    con_write("Based on " OS_BASE ", the open-source base of HorizonOS (32-bit, written in C).\n");
    con_cprintf(C_DIM, "MIT licence. The language model has its own licence (see README.TXT on the CD).\n");
}
static void cmd_time(const char *a) { (void)a; struct rtc_time r; rtc_read(&r); con_printf("%02d:%02d:%02d\n", r.hour, r.min, r.sec); }
static void cmd_date(const char *a) {
    (void)a; struct rtc_time r; rtc_read(&r);
    static const char *days[] = { "Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday" };
    static const char *months[] = { "January", "February", "March", "April", "May", "June", "July", "August", "September", "October", "November", "December" };
    con_printf("%s, %s %d, %d\n", days[r.wday % 7], months[(r.month + 11) % 12], r.day, r.year);
}
static void cmd_mem(const char *a) {
    (void)a;
    u32 heap = heap_used();
    con_printf("Installed (up to 4 GB)  %8u MB\n", (g_boot->mem_top + 512 * 1024) / (1024 * 1024));
    con_printf("In use                  %8u KB  (RAM disk R: %u KB)\n", heap / 1024, fs_total_bytes() / 1024);
    con_cprintf(C_OK, "Free                    %8u KB\n", (heap_total() - heap) / 1024);
}

/* ---- files ---- */
static void cmd_drive(char letter) {
    int L = toupper(letter) - 'A';
    if (L == 'R' - 'A') { strcpy(cwd, "/"); return; }
    if (L < 0 || L >= 26 || !letters[L]) { con_cprintf(C_ERR, "There is no drive %c: (type drives to see them)\n", toupper(letter)); return; }
    fs_path(letters[L], cwd, sizeof cwd);
}
static void cmd_drives(const char *a) {
    (void)a;
    con_cprintf(C_DIR, "  R:"); con_printf("  RAM disk                      %u files  (gone when you restart)\n", fs_total_files());
    for (int i = 2; i < 26; i++) {
        struct fnode *v = letters[i];
        if (!v || !v->vol) continue;
        char f[24], t[24]; size_str(vol_total_bytes(v->vol), t); size_str(vol_free_bytes(v->vol), f);
        con_cprintf(C_DIR, "  %c:", 'A' + i);
        con_printf("  %-30s", v->name);
        if (v->vol->readonly) con_printf("%s, read-only\n", t); else con_printf("%s free of %s\n", f, t);
    }
}
static void cmd_dir(const char *a) {
    char arg[200]; next_arg(a, arg, sizeof arg);
    struct fnode *d = arg[0] ? resolve(arg) : fs_lookup(cwd);
    if (!d) { con_cprintf(C_ERR, "dir: can't find %s\n", arg); return; }
    if (!fs_load(d)) { con_cprintf(C_ERR, "dir: the drive couldn't be read\n"); return; }
    char p[256]; dos(d, p, sizeof p);
    if (!d->dir) { con_printf("%s  %u bytes\n", p, d->size); return; }
    con_cprintf(C_DIM, " Folder of %s\n\n", p);
    int nf = 0, nd = 0;
    for (struct fnode *c = d->child; c; c = c->next) {
        if (c->dir) { con_cprintf(C_DIR, "  <DIR>        %s\n", c->name); nd++; }
        else { con_printf("  %11u  %s\n", c->size, c->name); nf++; }
    }
    con_cprintf(C_DIM, "  %d file%s, %d folder%s\n", nf, nf == 1 ? "" : "s", nd, nd == 1 ? "" : "s");
}
static void cmd_cd(const char *a) {
    char arg[200]; next_arg(a, arg, sizeof arg);
    if (!arg[0]) { char p[256]; dos_path(cwd, p, sizeof p); con_printf("%s\n", p); return; }
    struct fnode *d = resolve(arg);
    if (!d || !d->dir) { con_cprintf(C_ERR, "cd: there is no folder %s\n", arg); return; }
    fs_path(d, cwd, sizeof cwd);
}
static void cmd_type(const char *a) {
    char arg[200]; next_arg(a, arg, sizeof arg);
    struct fnode *f = need(arg, "type");
    if (!f) return;
    if (f->dir) { con_cprintf(C_ERR, "type: %s is a folder\n", arg); return; }
    if (!fs_load(f)) { con_cprintf(C_ERR, "type: the drive couldn't be read\n"); return; }
    for (u32 i = 0; i < f->size; i++) {
        char ch = (char)f->data[i];
        if (ch == '\r') continue;
        con_putc(ch && (ch >= 32 || ch == '\n' || ch == '\t') ? ch : '.');
    }
    con_newline_if_needed();
}
static void cmd_write(const char *a) {
    char name[200]; const char *text = next_arg(a, name, sizeof name);
    if (!name[0]) { con_cprintf(C_ERR, "usage: write <file> <text>\n"); return; }
    char hp[256];
    if (!abs_path(name, hp, sizeof hp)) { con_cprintf(C_ERR, "write: no such drive\n"); return; }
    struct fnode *f = fs_lookup(hp);
    if (!f) f = fs_create(hp, false);
    if (!f || f->dir) { con_cprintf(C_ERR, "write: can't write %s\n", name); return; }
    if (!fs_write(f, text, strlen(text)) || !fs_append(f, "\r\n", 2)) { con_cprintf(C_ERR, "write: the drive is read-only or full\n"); return; }
    con_cprintf(C_OK, "Wrote %s (%u bytes)\n", name, f->size);
}
static void cmd_mkdir(const char *a) {
    char name[200]; next_arg(a, name, sizeof name);
    char hp[256];
    if (!name[0] || !abs_path(name, hp, sizeof hp)) { con_cprintf(C_ERR, "usage: mkdir <folder>\n"); return; }
    if (fs_lookup(hp)) { con_cprintf(C_ERR, "mkdir: %s already exists\n", name); return; }
    if (!fs_create(hp, true)) con_cprintf(C_ERR, "mkdir: can't make %s (read-only drive?)\n", name);
}
static void cmd_del(const char *a) {
    char name[200]; next_arg(a, name, sizeof name);
    struct fnode *f = need(name, "del");
    if (!f) return;
    if (f == fs_root() || f->is_mount || f == fs_drives_dir() || drive_letter(f)) { con_cprintf(C_ERR, "del: %s can't be deleted\n", name); return; }
    if (fs_readonly(f)) { con_cprintf(C_ERR, "del: that drive is read-only\n"); return; }
    if (f->dir && f->child) { char q[300]; snprintf(q, sizeof q, "%s is a folder with %d things in it. Delete it all?", name, fs_count(f)); if (!con_ask(q)) return; }
    char p[256]; dos(f, p, sizeof p);
    if (!fs_delete(f)) { con_cprintf(C_ERR, "del: couldn't delete %s\n", p); return; }
    con_cprintf(C_OK, "Deleted %s\n", p);
    if (!fs_lookup(cwd)) strcpy(cwd, "/");
}
static void cmd_copy(const char *a) {
    char src[200], dst[200]; a = next_arg(a, src, sizeof src); next_arg(a, dst, sizeof dst);
    struct fnode *f = src[0] ? resolve(src) : NULL;
    if (!f || !dst[0]) { con_cprintf(C_ERR, "usage: copy <file> <folder or new name>   e.g. copy notes.txt C:\n"); return; }
    if (f->dir) { con_cprintf(C_ERR, "copy: %s is a folder (use move for folders)\n", src); return; }
    if (!fs_load(f)) { con_cprintf(C_ERR, "copy: the drive couldn't be read\n"); return; }
    struct fnode *d = resolve(dst), *n;
    if (d && d->dir) n = fs_create_in(d, f->name, false);
    else { char hp[256]; if (!abs_path(dst, hp, sizeof hp)) { con_cprintf(C_ERR, "copy: no such drive\n"); return; } n = fs_create(hp, false); }
    if (!n || n == f || !fs_write(n, f->data, f->size)) { con_cprintf(C_ERR, "copy: couldn't copy (read-only or full drive?)\n"); return; }
    char p[256]; dos(n, p, sizeof p);
    con_cprintf(C_OK, "Copied %u bytes to %s\n", f->size, p);
}
static void cmd_move(const char *a) {
    char src[200], dst[200]; a = next_arg(a, src, sizeof src); next_arg(a, dst, sizeof dst);
    struct fnode *f = src[0] ? resolve(src) : NULL;
    if (!f || !dst[0]) { con_cprintf(C_ERR, "usage: move <file or folder> <folder or new name>\n"); return; }
    if (f == fs_root() || f->is_mount || f == fs_drives_dir() || drive_letter(f)) { con_cprintf(C_ERR, "move: %s can't be moved\n", src); return; }
    struct fnode *d = resolve(dst), *tdir; const char *name; char hp[256];
    if (d && d->dir) { tdir = d; name = f->name; }
    else {
        if (!abs_path(dst, hp, sizeof hp)) { con_cprintf(C_ERR, "move: no such drive\n"); return; }
        char *sl = strrchr(hp, '/'); name = sl + 1;
        if (sl == hp) tdir = fs_root(); else { *sl = 0; tdir = fs_lookup(hp); }
        if (!tdir || !tdir->dir || !*name) { con_cprintf(C_ERR, "move: there is no such folder\n"); return; }
    }
    for (struct fnode *p = tdir; p; p = p->parent) if (p == f) { con_cprintf(C_ERR, "move: a folder can't go inside itself\n"); return; }
    if (tdir == f->parent) {
        if (!fs_rename(f, name)) con_cprintf(C_ERR, "move: can't rename (the name is taken, or the drive is read-only)\n");
        else con_cprintf(C_OK, "Renamed to %s\n", name);
        return;
    }
    if (fs_lookup_from(tdir, name)) { con_cprintf(C_ERR, "move: %s is already there\n", name); return; }
    if (fs_readonly(f)) { con_cprintf(C_ERR, "move: that drive is read-only; use copy\n"); return; }
    if (!fs_copy_tree(f, tdir, name)) { con_cprintf(C_ERR, "move: the copy failed (read-only or full drive?)\n"); return; }
    fs_delete(f);
    char p[256]; dos(tdir, p, sizeof p);
    con_cprintf(C_OK, "Moved to %s\n", p);
    if (!fs_lookup(cwd)) strcpy(cwd, "/");
}

/* ---- power ---- */
static void cmd_chat(const char *a) {
    if (!g_sse2) { con_cprintf(C_ERR, "The chat needs a processor with SSE2 (a Pentium 4 or newer).\n"); return; }
    bliss_chat(a);
}
static void cmd_models(const char *a) {
    if (!g_sse2) { con_cprintf(C_ERR, "The chat needs a processor with SSE2 (a Pentium 4 or newer).\n"); return; }
    bliss_models(a);
}
static void cmd_logo(const char *a) {
    (void)a;
    static const char *const side[4] = { OS_NAME " " OS_VERSION, "an operating system for running LLMs", NULL, NULL };
    static const u8 sa[4] = { A(WHITE, BLACK), A(GRAY, BLACK), 0, 0 };
    look_logo(2, side, sa);
}
static void cmd_sysinfo(const char *a) {
    (void)a;
    char v[16], b[52], model[96];
    cpu_info(v, b);
    if (g_sse2) bliss_info(model, sizeof model); else strlcpy(model, "can't run here (no SSE2)", sizeof model);
    static const char *const side[4] = { OS_NAME " " OS_VERSION, "based on " OS_BASE, NULL, NULL };
    static const u8 sa[4] = { A(WHITE, BLACK), A(DGRAY, BLACK), 0, 0 };
    look_logo(2, side, sa);
    u32 s = g_ticks / 100;
    con_putc('\n');
    con_cprintf(A(G0, BLACK), "  CPU     "); con_printf("%s, about %u MHz%s\n", b[0] ? b : v, cpu_mhz(), g_sse2 ? ", SSE2" : "");
    con_cprintf(A(G1, BLACK), "  Memory  "); con_printf("%u MB, %u MB free\n", g_boot->mem_top >> 20, (heap_total() - heap_used()) >> 20);
    con_cprintf(A(G2, BLACK), "  Model   "); con_printf("%s\n", model);
    con_cprintf(A(G3, BLACK), "  Drives  "); con_printf("%d\n", disk_count());
    con_cprintf(A(G4, BLACK), "  Uptime  "); con_printf("%u min %u s\n", s / 60, s % 60);
    con_cprintf(A(G5, BLACK), "  Started "); con_printf("in %u ms\n", g_boot_ms);
}
static void cmd_reboot(const char *a) { (void)a; con_cprintf(C_DIM, "Restarting...\n"); sys_reboot(); }
static void cmd_shutdown(const char *a) { (void)a; con_cprintf(C_DIM, "Turning off...\n"); sys_shutdown(); }

/* Commands with help text are listed by help; the others are other names for them. */
static const struct cmd cmds[] = {
    {"chat", cmd_chat, "Talk with the language model (/exit comes back here)"},
    {"models", cmd_models, "The language models on this PC: models 2 loads the second"},
    {"help", cmd_help, "Show the commands"},
    {"sysinfo", cmd_sysinfo, "This computer at a glance, with the logo"}, {"neofetch", cmd_sysinfo, NULL},
    {"logo", cmd_logo, "The NewBliss logo"},
    {"cls", cmd_clear, "Clear the screen"}, {"clear", cmd_clear, NULL},
    {"echo", cmd_echo, "Print text: echo <text>"},
    {"ver", cmd_ver, "Which NewBliss this is"},
    {"date", cmd_date, "Today's date"},
    {"time", cmd_time, "The time"},
    {"mem", cmd_mem, "Memory in use and free"},
    {"drives", cmd_drives, "Drives with letters and free space (C: switches)"},
    {"dir", cmd_dir, "List a folder: dir [folder]"}, {"ls", cmd_dir, NULL},
    {"cd", cmd_cd, "Go into a folder: cd docs  cd ..  cd \\  cd C:\\docs"},
    {"type", cmd_type, "Show a text file: type notes.txt"}, {"cat", cmd_type, NULL},
    {"write", cmd_write, "Make a file: write <file> <text>"},
    {"mkdir", cmd_mkdir, "Make a folder: mkdir <name>"}, {"md", cmd_mkdir, NULL},
    {"del", cmd_del, "Delete a file or folder: del <name>"}, {"rm", cmd_del, NULL},
    {"copy", cmd_copy, "Copy a file: copy notes.txt C:"}, {"cp", cmd_copy, NULL},
    {"move", cmd_move, "Move or rename: move a.txt b.txt"}, {"mv", cmd_move, NULL}, {"ren", cmd_move, NULL},
    {"reboot", cmd_reboot, "Restart the computer"},
    {"shutdown", cmd_shutdown, "Turn the computer off"},
};
static int ncmds(void) { return (int)ARRAY_LEN(cmds); }

/* ---------------------------------------------------------------- Tab completion */
static void complete(char *buf, int *len, int size) {
    int start = 0; for (int i = *len - 1; i >= 0; i--) if (buf[i] == ' ') { start = i + 1; break; }
    const char *word = buf + start;
    bool quoted = false;
    if (*word == '"') { quoted = true; word++; }
    static char cands[64][64]; int nc = 0;
    char dirpart[200] = "", prefix[100];
    if (start == 0) {                                   /* the first word: a command */
        strlcpy(prefix, word, sizeof prefix);
        for (int i = 0; i < ncmds() && nc < 64; i++) if (!strncasecmp(cmds[i].name, prefix, strlen(prefix))) strlcpy(cands[nc++], cmds[i].name, 64);
    } else {                                            /* a file or folder name */
        const char *sl = NULL; for (const char *p = word; *p; p++) if (*p == '\\' || *p == '/' || *p == ':') sl = p;
        if (sl) { int n = MIN((int)(sl - word + 1), 199); memcpy(dirpart, word, n); dirpart[n] = 0; }
        strlcpy(prefix, sl ? sl + 1 : word, sizeof prefix);
        struct fnode *d = dirpart[0] ? resolve(dirpart) : fs_lookup(cwd);
        if (d && d->dir && fs_load(d))
            for (struct fnode *c = d->child; c && nc < 64; c = c->next)
                if (!strncasecmp(c->name, prefix, strlen(prefix))) { strlcpy(cands[nc], c->name, 62); if (c->dir) strlcat(cands[nc], "\\", 64); nc++; }
    }
    if (!nc) return;
    char common[64]; strlcpy(common, cands[0], sizeof common);       /* the longest common start */
    for (int i = 1; i < nc; i++) { int k = 0; while (common[k] && tolower(common[k]) == tolower(cands[i][k])) k++; common[k] = 0; }
    char out[300];
    bool space = strchr(common, ' ') != NULL || quoted;
    bool folder = common[0] && common[strlen(common) - 1] == '\\';
    snprintf(out, sizeof out, "%s%s%s%s", space ? "\"" : "", dirpart, common, space && nc == 1 && !folder ? "\"" : "");
    if (nc == 1 && !space && !folder) strlcat(out, " ", sizeof out);
    buf[start] = 0;
    strlcat(buf, out, size);
    *len = strlen(buf);
}

/* ---------------------------------------------------------------- the loop */
static void run(char *line) {
    while (*line == ' ') line++;
    int l = strlen(line);
    while (l && line[l - 1] == ' ') line[--l] = 0;
    if (!*line) return;
    if (l == 2 && line[1] == ':' && isalpha(line[0])) { cmd_drive(line[0]); return; }
    char name[32]; int i = 0;
    while (line[i] && line[i] != ' ' && i < 31) { name[i] = (char)tolower(line[i]); i++; }
    name[i] = 0;
    const char *args = line + i;
    while (*args == ' ') args++;
    if (!strcmp(name, "cd..")) { cmd_cd(".."); return; }
    if (!strcmp(name, "cd\\")) { cmd_cd("\\"); return; }
    for (int k = 0; k < ncmds(); k++)
        if (!strcmp(cmds[k].name, name)) { cmds[k].fn(args); return; }
    con_cprintf(C_ERR, "There is no command called '%s'. Type help to see them.\n", name);
}

void shell_run(void) {
    banner();
    g_complete = complete;
    char line[256];
    for (;;) {
        drives_refresh();
        char p[256], prompt[300];
        dos_path(cwd, p, sizeof p);
        snprintf(prompt, sizeof prompt, "\x01%c%s\x01\x07> ", A(LBLUE, BLACK), p);
        con_readline(prompt, line, sizeof line);
        run(line);
        con_newline_if_needed();
    }
}
