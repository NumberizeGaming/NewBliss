/* openHorizon - the console, the shell and startup. */
#ifndef OH_H
#define OH_H
#include "kernel.h"

/* VGA text colours: attribute = background << 4 | foreground */
enum { BLACK, BLUE, GREEN, CYAN, RED, MAGENTA, BROWN, GRAY, DGRAY, LBLUE, LGREEN, LCYAN, LRED, LMAGENTA, YELLOW, WHITE };
#define A(fg, bg) ((u8)((bg) << 4 | (fg)))

/* ---- console.c: 80x25 VGA text with scrollback, the keyboard, a line editor ---- */
extern u8 g_attr;                         /* colour for new text */
void con_init(int start_row);
void con_putc(char c);
void con_write(const char *s);
void con_printf(const char *fmt, ...);
void con_cprintf(u8 attr, const char *fmt, ...);   /* in a colour, then back */
void con_clear(void);
void con_newline_if_needed(void);
void con_tag(int kind);                   /* [  OK  ] [  --  ] */
enum { TAG_OK, TAG_DASH };
typedef void (*complete_fn)(char *buf, int *len, int size);
extern complete_fn g_complete;            /* Tab in con_readline */
int  key_get(int *mods);                  /* waits for a key */
int  key_peek(int *mods);                 /* 0 if no key */
int  con_readline(const char *prompt, char *buf, int size);
bool con_ask(const char *question);       /* y / n */

/* ---- shell.c ---- */
void shell_run(void);
char drive_letter(struct fnode *volroot);
void drives_refresh(void);

/* ---- startup.c ---- */
extern u32 g_boot_ms;
extern bool g_sse2;                       /* the processor has SSE2 (and it is switched on) */

/* ---- look.c: NewBliss's colours and logo ---- */
enum { G0 = BLUE, G1 = CYAN, G2 = MAGENTA, G3 = LMAGENTA, G4 = BROWN, G5 = RED };   /* purple .. pink */
extern const u8 g_grad[6];
void look_init(void);
void look_logo(int indent, const char *const side[4], const u8 side_attr[4]);
void look_gradient_text(const char *s);

/* ---- bliss.c: the language model and the chat (compiled with SSE2: call only if g_sse2) ---- */
void bliss_start(void);                   /* at startup: load the model and start chatting */
void bliss_chat(const char *args);        /* the chat command */
void bliss_models(const char *args);      /* the models command */
void bliss_info(char *out, int size);     /* which model is loaded, for sysinfo */                     /* how long startup took */

#endif
