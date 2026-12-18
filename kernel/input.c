/* openHorizon - PS/2 keyboard */
#include "kernel.h"

#define QSIZE 256
static struct event queue[QSIZE];
static volatile u32 q_head, q_tail;
static int mods;
static bool caps, e0;

static void push(struct event *e) {
    u32 n = (q_head + 1) % QSIZE;
    if (n == q_tail) return;            /* full: drop */
    queue[q_head] = *e;
    q_head = n;
}

bool input_poll(struct event *e) {
    cli();
    if (q_tail == q_head) { sti(); return false; }
    *e = queue[q_tail];
    q_tail = (q_tail + 1) % QSIZE;
    sti();
    return true;
}

/* scancode set 1 -> ASCII */
static const char km_normal[128] = {
    0, 27, '1','2','3','4','5','6','7','8','9','0','-','=', 8, 9,
    'q','w','e','r','t','y','u','i','o','p','[',']', 10, 0, 'a','s',
    'd','f','g','h','j','k','l',';','\'','`', 0, '\\','z','x','c','v',
    'b','n','m',',','.','/', 0, '*', 0, ' ', 0
};
static const char km_shift[128] = {
    0, 27, '!','@','#','$','%','^','&','*','(',')','_','+', 8, 9,
    'Q','W','E','R','T','Y','U','I','O','P','{','}', 10, 0, 'A','S',
    'D','F','G','H','J','K','L',':','"','~', 0, '|','Z','X','C','V',
    'B','N','M','<','>','?', 0, '*', 0, ' ', 0
};

static void key_irq(void) {
    u8 sc = inb(0x60);
    if (sc == 0xE0) { e0 = true; return; }
    bool up = sc & 0x80;
    u8 code = sc & 0x7F;
    bool ext = e0; e0 = false;
    if (code == 0x2A || code == 0x36) { if (up) mods &= ~MOD_SHIFT; else mods |= MOD_SHIFT; return; }
    if (code == 0x1D) { if (up) mods &= ~MOD_CTRL; else mods |= MOD_CTRL; return; }
    if (code == 0x38) { if (up) mods &= ~MOD_ALT; else mods |= MOD_ALT; return; }
    if (ext && (code == 0x5B || code == 0x5C)) { if (up) mods &= ~MOD_WIN; else mods |= MOD_WIN; return; }
    if (up) return;
    if (code == 0x3A) { caps = !caps; return; }
    int key = 0;
    if (ext || code == 0x47 || code == 0x48 || code == 0x49 || code == 0x4B || code == 0x4D ||
        code == 0x4F || code == 0x50 || code == 0x51 || code == 0x52 || code == 0x53) {
        switch (code) {
        case 0x48: key = KEY_UP; break;     case 0x50: key = KEY_DOWN; break;
        case 0x4B: key = KEY_LEFT; break;   case 0x4D: key = KEY_RIGHT; break;
        case 0x47: key = KEY_HOME; break;   case 0x4F: key = KEY_END; break;
        case 0x49: key = KEY_PGUP; break;   case 0x51: key = KEY_PGDN; break;
        case 0x53: key = KEY_DELETE; break; case 0x52: key = KEY_INSERT; break;
        case 0x1C: key = KEY_ENTER; break;  case 0x35: key = '/'; break;
        case 0x37: key = KEY_PRINT; break;
        default: return;
        }
    } else if (code >= 0x3B && code <= 0x44) key = KEY_F1 + (code - 0x3B);
    else if (code == 0x57) key = KEY_F11;
    else if (code == 0x58) key = KEY_F12;
    else {
        bool sh = mods & MOD_SHIFT;
        char c = sh ? km_shift[code] : km_normal[code];
        if (caps && isalpha(c)) c = sh ? tolower(c) : toupper(c);
        key = (u8)c;
        if (!key) return;
    }
    struct event e = { EV_KEY, key, mods, 0, 0, 0, 0 };
    push(&e);
}

static void wait_write(void) { for (int i = 0; i < 100000 && (inb(0x64) & 2); i++) {} }
static void wait_read(void)  { for (int i = 0; i < 100000 && !(inb(0x64) & 1); i++) {} }

void input_init(void) {
    while (inb(0x64) & 1) inb(0x60);            /* flush */
    wait_write(); outb(0x64, 0x20); wait_read();
    u8 st = inb(0x60);
    st |= 0x01;                                 /* keyboard interrupt (IRQ 1) on */
    st &= ~0x02;                                /* no mouse interrupt */
    st |= 0x40;                                 /* scancode translation (set 1) */
    wait_write(); outb(0x64, 0x60); wait_write(); outb(0x60, st);
    while (inb(0x64) & 1) inb(0x60);
    irq_set_handler(1, key_irq);
}

bool esc_pressed(void) {
    bool esc = false;
    /* look through the queue for Esc, leaving the other keys */
    cli();
    for (u32 i = q_tail; i != q_head; i = (i + 1) % QSIZE)
        if (queue[i].type == EV_KEY && queue[i].key == KEY_ESC) { queue[i].type = EV_NONE; esc = true; }
    sti();
    return esc;
}
