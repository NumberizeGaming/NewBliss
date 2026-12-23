/* NewBliss - the chat: finds the language model, loads it into memory and
   talks with it. The model runs in llm/qwen.c.
   On x86 it is compiled with SSE2 (see build.ps1); on the Raspberry Pi with NEON. */
#include <oh.h>

#define QW_ALLOC(n) kzalloc(n)
#define QW_FREE(p) kfree(p)
#include "qwen.c"

#define C_DIM   A(DGRAY, BLACK)
#define C_ERR   A(LRED, BLACK)
#define C_CMD   A(LCYAN, BLACK)
#define C_YOU   A(G5, BLACK)
#define C_QWEN  A(G0, BLACK)
#define C_REPLY A(GRAY, BLACK)
static int g_indent = 6;                    /* the width of "qwen> " */
#define INDENT g_indent
#define MAXM 16

static struct qw g_m;
static bool g_loaded;
static u8 *g_file; static bool g_owned;
static char g_path[256];

/* ---------------------------------------------------------------- finding models */

static bool is_gguf(const char *n) { int l = strlen(n); return l > 5 && !strcasecmp(n + l - 5, ".gguf"); }

static void scan(struct fnode *d, struct fnode **out, int *n, int depth) {
    if (!fs_load(d)) return;
    for (struct fnode *c = d->child; c && *n < MAXM; c = c->next) {
        if (!c->dir && is_gguf(c->name)) out[(*n)++] = c;
        else if (c->dir && depth == 0 && !strcasecmp(c->name, "models")) scan(c, out, n, 1);
    }
}

/* the boot CD's models first, then other drives', then the RAM disk's */
static int find_models(struct fnode **out) {
    int n = 0;
    drives_refresh();
    struct fnode *dd = fs_drives_dir();
    for (int pass = 0; pass < 2; pass++)
        for (struct fnode *v = dd ? dd->child : NULL; v; v = v->next) {
            if (!v->dir || !v->vol) continue;
            bool boot = v->vol->disk && v->vol->disk->bios == (u8)g_boot->boot_drive;
            if (boot == (pass == 0)) scan(v, out, &n, 0);
        }
    scan(fs_root(), out, &n, 0);
    return n;
}

static void where(struct fnode *f, char *out, int size) {
    char p[256]; fs_path(f, p, sizeof p);
    struct fnode *r = f;
    while (r && !r->is_mount) r = r->parent;
    char L = r ? drive_letter(r) : 'R';
    const char *rest = p;
    if (r) { char rp[256]; fs_path(r, rp, sizeof rp); rest = p + strlen(rp); }
    snprintf(out, size, "%c:%s", L ? L : '?', rest);
    for (char *q = out; *q; q++) if (*q == '/') *q = '\\';
}

/* ---------------------------------------------------------------- loading */

static void unload(void) {
    if (g_loaded) qw_free(&g_m);
    g_loaded = false;
    if (g_owned) kfree(g_file);
    g_file = NULL; g_owned = false;
}

static void bar(u32 done, u32 total, u32 t0) {
    int w = 30, fill = total ? (int)(done * (u32)w / total) : w;
    u32 ms = time_ms() - t0, mb = done / 512;               /* 2 KB sectors -> MB */
    u8 old = g_attr;
    con_write("\r  [");
    for (int i = 0; i < w; i++) { g_attr = A(g_grad[i * 6 / w], BLACK); con_putc(i < fill ? (char)0xDB : (char)0xFA); }
    g_attr = old;
    con_printf("] %3u%%  %u of %u MB", total ? done * 100 / total : 100, mb, total / 512);
    if (ms > 500) con_cprintf(C_DIM, "  %u MB/s ", mb * 1000 / ms);
}

#ifdef POCKET
static u32 prog_t0, prog_last;
static void load_progress(u32 done, u32 total) {          /* reading 650 MB from the SD card takes a while */
    u32 now = time_ms();
    if (now - prog_last < 250 && done < total) return;
    prog_last = now;
    bar(done / 2048, total / 2048, prog_t0);
    key_peek(NULL);                                         /* lets the screen redraw */
}
#endif

static bool load(struct fnode *f) {
    unload();
    char wh[256], sz[24];
    where(f, wh, sizeof wh);
    u32 size = f->vol ? f->disk_size : f->size;
    size_str(size, sz);
    con_printf("Loading the language model: ");
    con_cprintf(A(WHITE, BLACK), "%s", wh);
    con_cprintf(C_DIM, " (%s)\n", sz);
    u32 free = heap_total() - heap_used();
    if (size + (64u << 20) > free) {
        con_cprintf(C_ERR, "There isn't enough memory for it: it needs about %u MB and %u MB are free.\n", (size >> 20) + 64, free >> 20);
        con_cprintf(C_DIM, "Give this PC (or virtual machine) more memory: 1.5 GB is plenty for the 0.5B model.\n");
        return false;
    }
    if (f->vol && !strcmp(f->vol->typename, "ISO 9660")) {
        u32 secs = (size + 2047) / 2048, t0 = time_ms();
        u8 *b = kmalloc((size_t)secs * 2048 + 64);
        if (!b) { con_cprintf(C_ERR, "Not enough memory.\n"); return false; }
        bar(0, secs, t0);
        for (u32 s = 0; s < secs; ) {
            u32 n = MIN(256u, secs - s);
            if (!disk_read(f->vol->disk, f->clus + s, n, b + (size_t)s * 2048)) {
                kfree(b); con_cprintf(C_ERR, "\nThe CD couldn't be read at sector %u.\n", f->clus + s); return false;
            }
            s += n;
            if (s % 2048 == 0 || s == secs) bar(s, secs, t0);
            int k = key_peek(NULL);
            if (k == KEY_ESC) { kfree(b); con_cprintf(C_DIM, "\nStopped.\n"); return false; }
        }
        con_putc('\n');
        g_file = b; g_owned = true;
    } else {
#ifdef POCKET
        prog_t0 = time_ms(); prog_last = 0;
        g_load_progress = load_progress;
        bool read_ok = fs_load(f);
        g_load_progress = NULL;
        con_putc('\n');
        if (!read_ok || !f->data) {
#else
        con_cprintf(C_DIM, "  Reading it...\n");
        if (!fs_load(f) || !f->data) {
#endif
            con_cprintf(C_ERR, "It couldn't be read.\n"); return false; }
        g_file = f->data; g_owned = false; size = f->size;
    }
    char err[200];
    static const int tries[] = { 4096, 1024, 256 };
    bool ok = false;
    for (int i = 0; i < 3 && !ok; i++) {
        ok = qw_load(&g_m, g_file, size, tries[i], err, sizeof err);
        if (!ok) qw_free(&g_m);
        if (!ok && !strstr(err, "memory")) break;
    }
    if (!ok) { con_cprintf(C_ERR, "%s\n", err); unload(); return false; }
    g_loaded = true;
    strlcpy(g_path, wh, sizeof g_path);
    qw_seed(&g_m, (u32)rdtsc());
    qw_chat_reset(&g_m, qw_system(&g_m));
    con_tag(TAG_OK);
    con_printf("%s: %u million weights (%s), remembers %d tokens\n", g_m.name, g_m.n_params_m,
               qw_type_name(g_m.L[0].wq.type), g_m.ctx);
    return true;
}

static bool load_first(void) {
    struct fnode *ms[MAXM];
    int n = find_models(ms);
    if (!n) {
        con_cprintf(C_ERR, "No language model found.\n");
        con_cprintf(C_DIM, "Put a Qwen, SmolLM2, Llama or Gemma 3 .gguf file (Q8_0 or Q4_0) on a drive, or in a folder called Models,\n"
                           "then type chat. Try qwen2.5-0.5b-instruct-q8_0.gguf from huggingface.co/Qwen.\n");
        return false;
    }
    return load(ms[0]);
}

/* ---------------------------------------------------------------- writing replies */

static char wbuf[96];
static int wlen, wcol;

static void w_newline(void) { con_putc('\n'); for (int i = 0; i < INDENT; i++) con_putc(' '); wcol = INDENT; }
static void w_flush(void) {
    if (!wlen) return;
    if (wcol + wlen > 79 && wcol > INDENT) w_newline();
    for (int i = 0; i < wlen; i++) { con_putc(wbuf[i]); if (++wcol >= 80) wcol = 0; }
    wlen = 0;
}
static void w_char(char c) {
    if (c == '\n') { w_flush(); w_newline(); return; }
    if (c == ' ') { w_flush(); if (wcol < 79 && wcol > INDENT) { con_putc(' '); wcol++; } return; }
    if (wlen >= (int)sizeof wbuf) w_flush();
    wbuf[wlen++] = c;
}

static void reply(const char *text) {
    qw_chat_user(&g_m, text);
    con_cprintf(C_QWEN, "%s> ", qw_family(&g_m));
    u8 old = g_attr; g_attr = C_REPLY;
    g_indent = strlen(qw_family(&g_m)) + 2;
    wlen = 0; wcol = INDENT;
    struct qw_ascii conv = { 0, 0 };
    char out[128], txt[256];
    static const char spin[] = "|/-\\";
    int spun = 0, got = 0, lines_blank = 0;
    u32 t_first = 0, t_spin = 0, t_start = time_ms();
    bool stopped = false, full = false;
    for (;;) {
        int mods = 0, k = key_peek(&mods);
        if (k == KEY_ESC || ((mods & MOD_CTRL) && (k == 'c' || k == 'C'))) { qw_chat_stop(&g_m); stopped = true; break; }
        int r = qw_chat_work(&g_m, out, sizeof out);
        if (r == QW_BUSY) {
            if (!got && time_ms() - t_spin > 120) {
                t_spin = time_ms();
                con_putc(spin[spun++ % 4]); con_putc('\b');
            }
            continue;
        }
        if (r == QW_TEXT) {
            if (!got) { con_putc(' '); con_putc('\b'); t_first = time_ms(); }
            got++;
            qw_to_ascii(&conv, out, txt, sizeof txt);
            for (char *p = txt; *p; p++) {
                if (got == 1 && wcol == INDENT && !wlen && (*p == '\n' || *p == ' ')) continue;   /* no blank start */
                if (*p == '\n') { if (++lines_blank > 2) continue; } else lines_blank = 0;
                w_char(*p);
            }
            continue;
        }
        if (r == QW_FULL) { full = true; break; }
        break;                                                  /* QW_DONE or QW_IDLE */
    }
    w_flush();
    g_attr = old;
    if (!got) con_putc(' ');
    con_putc('\n');
    u32 now = time_ms();
    if (stopped) con_cprintf(C_DIM, "      (stopped)\n");
    if (full) {
        con_cprintf(C_DIM, "      (This chat is as long as the model can remember. Starting a new one.)\n");
        qw_chat_reset(&g_m, qw_system(&g_m));
    }
    if (got > 1 && now > t_first) {
        u32 tps10 = (u32)(got - 1) * 10000 / (now - t_first);
        con_cprintf(C_DIM, "      %d tokens, %u.%u tokens/s, %u s\n", got, tps10 / 10, tps10 % 10, (now - t_start) / 1000);
    }
    con_putc('\n');
}

/* ---------------------------------------------------------------- the chat */

static void chat_help(void) {
    con_cprintf(C_CMD, "  /new      "); con_write("Forget this chat and start a new one\n");
    con_cprintf(C_CMD, "  /temp N   "); con_write("How adventurous the replies are: 0 (always the same) to 1.5\n");
    con_cprintf(C_CMD, "  /info     "); con_write("The model, and how much of the chat it remembers\n");
    con_cprintf(C_CMD, "  /models   "); con_write("The models on this PC; /models 2 switches to the second\n");
    con_cprintf(C_CMD, "  /clear    "); con_write("Clear the screen\n");
    con_cprintf(C_CMD, "  /exit     "); con_write("Back to the command line (type chat to come back)\n");
    con_cprintf(C_DIM, "  Esc stops a reply. PgUp scrolls back. Small models make mistakes.\n");
}

static int parse_temp(const char *s) {            /* "0.7" -> 70 */
    int whole = 0, frac = 0, fd = 0;
    while (*s == ' ') s++;
    if (!isdigit(*s) && *s != '.') return -1;
    while (isdigit(*s)) whole = whole * 10 + (*s++ - '0');
    if (*s == '.') { s++; while (isdigit(*s) && fd < 2) { frac = frac * 10 + (*s++ - '0'); fd++; } }
    if (fd == 1) frac *= 10;
    return whole * 100 + frac;
}

void bliss_models(const char *args) {
    struct fnode *ms[MAXM];
    int n = find_models(ms);
    if (!n) { con_cprintf(C_DIM, "No .gguf models on this PC's drives.\n"); return; }
    int pick = atoi(args);
    if (pick >= 1 && pick <= n) { load(ms[pick - 1]); return; }
    for (int i = 0; i < n; i++) {
        char wh[256], sz[24]; where(ms[i], wh, sizeof wh);
        size_str(ms[i]->vol ? ms[i]->disk_size : ms[i]->size, sz);
        con_printf("  %d  %s", i + 1, wh);
        con_cprintf(C_DIM, "  %s%s\n", sz, g_loaded && !strcmp(wh, g_path) ? "  (in use)" : "");
    }
    if (n > 1) con_cprintf(C_DIM, "Load another with /models <number> in the chat, or models <number> here.\n");
}

static void chat(void) {
    con_cprintf(C_DIM, "Type a message and press Enter. Esc stops a reply. /help shows the commands.\n\n");
    char line[240], prompt[16];
    snprintf(prompt, sizeof prompt, "\x01%cyou>\x01%c ", C_YOU, A(WHITE, BLACK));
    for (;;) {
        g_complete = NULL;
        con_readline(prompt, line, sizeof line);
        char *s = line; while (*s == ' ') s++;
        int l = strlen(s); while (l && s[l - 1] == ' ') s[--l] = 0;
        if (!*s) continue;
        if (*s == '/') {
            char *a = s + 1; while (*a && *a != ' ') a++;
            if (*a) *a++ = 0;
            while (*a == ' ') a++;
            const char *c = s + 1;
            if (!strcasecmp(c, "exit") || !strcasecmp(c, "quit") || !strcasecmp(c, "bye")) { con_cprintf(C_DIM, "Type chat to come back.\n"); return; }
            else if (!strcasecmp(c, "new") || !strcasecmp(c, "reset")) { qw_chat_reset(&g_m, qw_system(&g_m)); con_cprintf(C_DIM, "A new chat: the last one is forgotten.\n\n"); }
            else if (!strcasecmp(c, "clear") || !strcasecmp(c, "cls")) con_clear();
            else if (!strcasecmp(c, "temp")) {
                int t = parse_temp(a);
                if (t < 0 || t > 150) con_cprintf(C_DIM, "Now %d.%02d. Give a number from 0 to 1.5, like /temp 0.7\n", (int)(g_m.temp * 100 + 0.5f) / 100, (int)(g_m.temp * 100 + 0.5f) % 100);
                else { g_m.temp = t / 100.0f; con_cprintf(C_DIM, "Temperature %d.%02d%s\n", t / 100, t % 100, t == 0 ? ": the same reply every time" : ""); }
            }
            else if (!strcasecmp(c, "info")) {
                con_printf("Model:    %s (%s)\n", g_m.name, g_path);
                con_printf("Size:     %u million weights, %s, %d layers, %d heads\n", g_m.n_params_m, qw_type_name(g_m.L[0].wq.type), g_m.n_layer, g_m.n_head);
                con_printf("Memory:   this chat uses %d of the %d tokens the model can remember\n", g_m.pos, g_m.ctx);
                con_printf("Free RAM: %u MB\n", (heap_total() - heap_used()) >> 20);
            }
            else if (!strcasecmp(c, "models")) { bliss_models(a); if (!g_loaded) return; }
            else if (!strcasecmp(c, "help") || !strcmp(c, "?")) chat_help();
            else con_cprintf(C_ERR, "There's no /%s. Type /help to see the commands.\n", c);
            continue;
        }
        reply(s);
    }
}

void bliss_chat(const char *args) {
    (void)args;
    if (!g_loaded && !load_first()) return;
    con_putc('\n');
    chat();
}

void bliss_info(char *out, int size) {
    if (g_loaded) snprintf(out, size, "%s, %s", g_m.name, qw_type_name(g_m.L[0].wq.type));
    else strlcpy(out, "none loaded (type chat)", size);
}

void bliss_start(void) {
    con_putc('\n');
    if (!load_first()) return;
    con_putc('\n');
    chat();
}
