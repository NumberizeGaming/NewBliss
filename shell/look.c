/* NewBliss - its colours and its logo.
   The 16 text colours are set to NewBliss's own: a night-purple background
   and six steps from purple to pink (G0..G5) for the logo. The logo is drawn
   with half-block characters, so each of its "pixels" is a square 8x8. */
#include <oh.h>

/* VGA text colour c shows the DAC colour dac_index[c] */
static const u8 dac_index[16] = { 0, 1, 2, 3, 4, 5, 20, 7, 56, 57, 58, 59, 60, 61, 62, 63 };
static const u8 pal[16][3] = {
    { 10, 6, 22 },     /* BLACK: the night-purple background */
    { 118, 62, 232 },  /* BLUE = G0, purple (also the top bar) */
    { 60, 180, 110 },  /* GREEN */
    { 146, 66, 228 },  /* CYAN = G1 */
    { 248, 100, 150 }, /* RED = G5, pink */
    { 174, 72, 218 },  /* MAGENTA = G2 */
    { 228, 88, 176 },  /* BROWN = G4 */
    { 218, 210, 236 }, /* GRAY: ordinary text, a light lavender */
    { 120, 106, 152 }, /* DGRAY: dim text */
    { 178, 152, 255 }, /* LBLUE: folders and the prompt */
    { 100, 230, 140 }, /* LGREEN: OK */
    { 130, 220, 255 }, /* LCYAN: commands */
    { 255, 96, 120 },  /* LRED: errors */
    { 204, 80, 202 },  /* LMAGENTA = G3 */
    { 255, 206, 120 }, /* YELLOW */
    { 255, 255, 255 }, /* WHITE */
};
const u8 g_grad[6] = { G0, G1, G2, G3, G4, G5 };

#ifdef POCKET
u32 look_rgb(int i) { return ((u32)pal[i][0] << 16) | ((u32)pal[i][1] << 8) | pal[i][2]; }   /* the Pi draws the screen itself */
void look_init(void) {}
#else
void look_init(void) {
    inb(0x3DA);                                     /* the attribute controller: back to index mode */
    for (int i = 0; i < 16; i++) {
        outb(0x3C8, dac_index[i]);
        for (int k = 0; k < 3; k++) outb(0x3C9, pal[i][k] >> 2);
    }
}
#endif

/* the letters, 10 pixel rows each ('#' on); strokes are two pixels thick */
struct glyph { int w; const char *r[10]; };
static const struct glyph letters[] = {
    { 8, { "##....##", "###...##", "####..##", "##.##.##", "##..####", "##...###", "##....##", "##....##", "##....##", ".........." } },   /* N */
    { 7, { ".......", ".......", ".......", ".#####.", "##...##", "#######", "##.....", "##...##", ".#####.", "......." } },          /* e */
    { 10, { "..........", "..........", "..........", "##......##", "##......##", "##..##..##", "##..##..##", ".##.##.##.", "..##..##..", ".........." } }, /* w */
    { 8, { "######..", "##...##.", "##...##.", "##...##.", "######..", "##....##", "##....##", "##....##", "#######.", "........" } },   /* B */
    { 3, { "##.", "##.", "##.", "##.", "##.", "##.", "##.", "##.", ".##", "..." } },                                         /* l */
    { 2, { "##", "..", "..", "##", "##", "##", "##", "##", "##", ".." } },                                                    /* i */
    { 7, { ".......", ".......", ".......", ".######", "##.....", ".#####.", ".....##", ".....##", "######.", "......." } },          /* s */
    { 7, { ".......", ".......", ".......", ".######", "##.....", ".#####.", ".....##", ".....##", "######.", "......." } },          /* s */
};
#define NLET (int)ARRAY_LEN(letters)

static int logo_width(void) { int w = 0; for (int i = 0; i < NLET; i++) w += letters[i].w + (i ? 1 : 0); return w; }

static bool pixel(int x, int y) {
    for (int i = 0; i < NLET; i++) {
        if (x < letters[i].w) return letters[i].r[y][x] == '#';
        x -= letters[i].w + 1;
        if (x < 0) return false;
    }
    return false;
}

/* the logo, 5 text rows, centred; then the lines[] (up to 4, may be NULL), centred under it */
void look_logo(int indent, const char *const side[4], const u8 side_attr[4]) {
    int w = logo_width();
    u8 old = g_attr;
    (void)indent;
    int left = (80 - w) / 2;
    con_newline_if_needed();
    for (int row = 0; row < 5; row++) {
        g_attr = A(GRAY, BLACK);
        for (int i = 0; i < left; i++) con_putc(' ');
        for (int x = 0; x < w; x++) {
            bool t = pixel(x, row * 2), b = pixel(x, row * 2 + 1);
            g_attr = A(g_grad[x * 6 / w], BLACK);
            con_putc(t && b ? (char)0xDB : t ? (char)0xDF : b ? (char)0xDC : ' ');
        }
        con_putc('\n');
    }
    for (int i = 0; side && i < 4; i++) {
        if (!side[i]) continue;
        int n = strlen(side[i]);
        g_attr = A(GRAY, BLACK);
        for (int k = 0; k < (80 - n) / 2; k++) con_putc(' ');
        if (i == 0) look_gradient_text(side[i]);
        else { g_attr = side_attr ? side_attr[i] : A(GRAY, BLACK); con_write(side[i]); }
        con_putc('\n');
    }
    g_attr = old;
}

/* a line in the purple-to-pink colours, one step per character group */
void look_gradient_text(const char *s) {
    int n = strlen(s);
    u8 old = g_attr;
    for (int i = 0; i < n; i++) { g_attr = A(g_grad[i * 6 / (n ? n : 1)], BLACK); con_putc(s[i]); }
    g_attr = old;
}
