/* openHorizon - the text console: VGA text mode (80x25) with 1000 lines of
   scrollback (PgUp / PgDn), colours, the keyboard and a line editor with
   history (Up / Down) and Tab completion. */
#include "oh.h"

#define SB    1000                      /* scrollback lines */
#define COLS  80
#define ROWS  25
static volatile u16 *const vga = (volatile u16 *)0xB8000;
static u16 sb[SB][COLS];
static u32 cy, top;                     /* absolute line numbers: the cursor's, the first shown */
static int cx;
static u32 back;                        /* lines scrolled back by the user (PgUp) */
u8 g_attr = 0x07;
complete_fn g_complete;

static u16 blank(void) { return (u16)(' ' | 0x07 << 8); }
static u16 *line(u32 l) { return sb[l % SB]; }
static u32 earliest(void) { return cy >= SB ? cy - SB + 1 : 0; }

static void hw_cursor(void) {
    int pos;
    if (back || cy < top || cy >= top + ROWS) pos = 0xFFFF;              /* off screen */
    else pos = (int)(cy - top) * COLS + MIN(cx, COLS - 1);
    outb(0x3D4, 0x0F); outb(0x3D5, pos & 0xFF);
    outb(0x3D4, 0x0E); outb(0x3D5, pos >> 8);
}
static void redraw(void) {
    for (int r = 0; r < ROWS; r++) {
        u32 l = top - back + r;
        volatile u16 *v = vga + r * COLS;
        if (l > cy) for (int x = 0; x < COLS; x++) v[x] = blank();
        else { u16 *s = line(l); for (int x = 0; x < COLS; x++) v[x] = s[x]; }
    }
    hw_cursor();
}

void con_init(int start_row) {
    /* keep what the loader printed: it becomes the first lines */
    start_row = CLAMP(start_row, 0, ROWS - 1);
    for (int r = 0; r < ROWS; r++) for (int x = 0; x < COLS; x++) sb[r][x] = vga[r * COLS + x];
    cy = (u32)start_row; cx = 0; top = 0;
    for (int x = 0; x < COLS; x++) sb[cy][x] = blank();
    outb(0x3D4, 0x0A); outb(0x3D5, 13);         /* an underline cursor */
    outb(0x3D4, 0x0B); outb(0x3D5, 14);
    hw_cursor();
}

static void newline(void) {
    cx = 0; cy++;
    u16 *s = line(cy);
    for (int x = 0; x < COLS; x++) s[x] = blank();
    if (cy >= top + ROWS) { top = cy - ROWS + 1; if (!back) redraw(); }
    else if (!back) { volatile u16 *v = vga + (cy - top) * COLS; for (int x = 0; x < COLS; x++) v[x] = blank(); }
}
static void put_cell(char ch) {
    if (cx >= COLS) newline();
    u16 cell = (u16)((u8)ch | (g_attr << 8));
    line(cy)[cx] = cell;
    if (!back && cy >= top && cy < top + ROWS) vga[(cy - top) * COLS + cx] = cell;
    cx++;
}
static void raw_putc(char c) {
    if (back) { back = 0; redraw(); }
    if (c == '\n') newline();
    else if (c == '\r') cx = 0;
    else if (c == '\t') { do put_cell(' '); while (cx % 4); }
    else if (c == '\b') { if (cx) cx--; }
    else put_cell(c);
}
void con_putc(char c) { raw_putc(c); hw_cursor(); }
void con_write(const char *s) { while (*s) raw_putc(*s++); hw_cursor(); }
void con_printf(const char *fmt, ...) {
    char buf[1024];
    va_list ap; va_start(ap, fmt); vsnprintf(buf, sizeof buf, fmt, ap); va_end(ap);
    con_write(buf);
}
void con_cprintf(u8 attr, const char *fmt, ...) {
    char buf[1024];
    va_list ap; va_start(ap, fmt); vsnprintf(buf, sizeof buf, fmt, ap); va_end(ap);
    u8 old = g_attr; g_attr = attr; con_write(buf); g_attr = old;
}
void con_clear(void) {
    cy = 0; cx = 0; top = 0; back = 0;
    for (int r = 0; r < ROWS; r++) for (int x = 0; x < COLS; x++) sb[r][x] = blank();
    redraw();
}
void con_newline_if_needed(void) { if (cx) con_putc('\n'); }
void con_tag(int kind) {
    con_write("[");
    if (kind == TAG_OK) con_cprintf(A(LGREEN, BLACK), "  OK  ");
    else con_cprintf(A(DGRAY, BLACK), "  --  ");
    con_write("] ");
}

/* ---------------------------------------------------------------- keyboard */
int key_peek(int *mods) {
    struct event e;
    while (input_poll(&e)) if (e.type == EV_KEY && e.key) { if (mods) *mods = e.mods; return e.key; }
    return 0;
}
int key_get(int *mods) {
    for (;;) { int k = key_peek(mods); if (k) return k; hlt(); }
}

/* ---------------------------------------------------------------- the line editor */
#define HIST 32
static char hist[HIST][256];
static int nhist;

static void scroll_view(int lines) {
    i32 nb = (i32)back + lines;
    i32 max = (i32)(top - earliest());
    back = (u32)CLAMP(nb, 0, max);
    redraw();
}

/* the prompt may change colour with \x01<attr> */
int con_readline(const char *prompt, char *buf, int size) {
    int len = 0, cur = 0, hpos = nhist, shown = 0;
    size = MIN(size, 240);
    buf[0] = 0;
    con_newline_if_needed();
    {   u8 pa = 0x07, old = g_attr;
        for (const char *q = prompt; *q; q++) { if (*q == 1 && q[1]) { pa = (u8)*++q; continue; } g_attr = pa; raw_putc(*q); }
        g_attr = old; hw_cursor(); }
    u32 sl = cy; int sc = cx;                   /* where the input starts */
    for (;;) {
        /* redraw the input from its start */
        if (back) { back = 0; redraw(); }
        cy = sl; cx = sc;
        for (int i = 0; i < len; i++) raw_putc(buf[i]);
        for (int i = len; i < shown; i++) raw_putc(' ');
        shown = len;
        u32 end_line = cy; int end_col = cx;
        int p = sc + cur;
        cy = sl + p / COLS; cx = p % COLS;
        if (cy > end_line) { cy = end_line; cx = end_col; }
        hw_cursor();
        int mods, k = key_get(&mods);
        if (k == KEY_PGUP) {                    /* look back; any other key comes back down */
            scroll_view(ROWS - 2);
            while (back) {
                int k2 = key_get(NULL);
                if (k2 == KEY_PGUP) scroll_view(ROWS - 2);
                else if (k2 == KEY_PGDN) scroll_view(-(ROWS - 2));
                else { scroll_view(-(i32)back); break; }
            }
            continue;
        }
        if (k == KEY_PGDN) continue;
        cy = end_line; cx = end_col;            /* the write head goes back to the end */
        if (k == KEY_ENTER) { con_putc('\n'); break; }
        if ((mods & MOD_CTRL) && (k == 'c' || k == 'C')) { con_cprintf(A(DGRAY, BLACK), "^C"); con_putc('\n'); len = 0; break; }
        switch (k) {
        case KEY_BACKSPACE: if (cur) { memmove(buf + cur - 1, buf + cur, len - cur); cur--; len--; } break;
        case KEY_DELETE: if (cur < len) { memmove(buf + cur, buf + cur + 1, len - cur - 1); len--; } break;
        case KEY_LEFT: if (cur) cur--; break;
        case KEY_RIGHT: if (cur < len) cur++; break;
        case KEY_HOME: cur = 0; break;
        case KEY_END: cur = len; break;
        case KEY_ESC: len = cur = 0; break;
        case KEY_UP: case KEY_DOWN:
            if (!nhist) break;
            hpos = CLAMP(hpos + (k == KEY_UP ? -1 : 1), 0, nhist);
            strlcpy(buf, hpos < nhist ? hist[hpos] : "", size);
            len = cur = strlen(buf);
            break;
        case KEY_TAB:
            if (g_complete) { buf[len] = 0; g_complete(buf, &len, size); cur = len; }
            break;
        default:
            if (k >= 32 && k < 256 && len < size - 1) {
                memmove(buf + cur + 1, buf + cur, len - cur);
                buf[cur++] = (char)k; len++;
            }
        }
        buf[len] = 0;
    }
    buf[len] = 0;
    if (len && (!nhist || strcmp(hist[nhist - 1], buf))) {
        if (nhist == HIST) { memmove(hist[0], hist[1], sizeof hist[0] * (HIST - 1)); nhist--; }
        strlcpy(hist[nhist++], buf, sizeof hist[0]);
    }
    return len;
}

bool con_ask(const char *q) {
    con_cprintf(A(YELLOW, BLACK), "%s (y/n) ", q);
    for (;;) {
        int k = key_get(NULL);
        if (k == 'y' || k == 'Y') { con_write("yes\n"); return true; }
        if (k == 'n' || k == 'N' || k == KEY_ESC) { con_write("no\n"); return false; }
    }
}
