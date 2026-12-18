/* openHorizon - small C library: memory, strings, formatting, heap */
#include "kernel.h"

void *memcpy(void *d, const void *s, size_t n) {
    u8 *dp = d; const u8 *sp = s;
    if (((uptr)dp & 3) == 0 && ((uptr)sp & 3) == 0) {
        u32 words = n >> 2;
#if defined(__i386__) || defined(__x86_64__)
        __asm__ volatile("rep movsl" : "+D"(dp), "+S"(sp), "+c"(words) :: "memory");
#else
        u32 *dw = (u32 *)dp; const u32 *sw = (const u32 *)sp;
        while (words--) *dw++ = *sw++;
        dp = (u8 *)dw; sp = (const u8 *)sw;
#endif
        n &= 3;
    }
    while (n--) *dp++ = *sp++;
    return d;
}

void *memmove(void *d, const void *s, size_t n) {
    u8 *dp = d; const u8 *sp = s;
    if (dp == sp || n == 0) return d;
    if (dp < sp || dp >= sp + n) return memcpy(d, s, n);
    dp += n; sp += n;
    while (n--) *--dp = *--sp;
    return d;
}

void *memset(void *d, int c, size_t n) {
    u8 *p = d;
    if (((uptr)p & 3) == 0 && n >= 16) {
        u32 v = (u8)c; v |= v << 8; v |= v << 16;
        u32 words = n >> 2;
#if defined(__i386__) || defined(__x86_64__)
        __asm__ volatile("rep stosl" : "+D"(p), "+c"(words) : "a"(v) : "memory");
#else
        u32 *w = (u32 *)p;
        while (words--) *w++ = v;
        p = (u8 *)w;
#endif
        n &= 3;
    }
    while (n--) *p++ = (u8)c;
    return d;
}

int memcmp(const void *a, const void *b, size_t n) {
    const u8 *x = a, *y = b;
    for (; n; n--, x++, y++) if (*x != *y) return *x - *y;
    return 0;
}

size_t strlen(const char *s) { size_t n = 0; while (s[n]) n++; return n; }
int strcmp(const char *a, const char *b) { while (*a && *a == *b) a++, b++; return (u8)*a - (u8)*b; }
int strncmp(const char *a, const char *b, size_t n) {
    for (; n; n--, a++, b++) { if (*a != *b) return (u8)*a - (u8)*b; if (!*a) return 0; }
    return 0;
}
int tolower(int c) { return (c >= 'A' && c <= 'Z') ? c + 32 : c; }
int toupper(int c) { return (c >= 'a' && c <= 'z') ? c - 32 : c; }
int isdigit(int c) { return c >= '0' && c <= '9'; }
int isspace(int c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v'; }
int isalpha(int c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
int isalnum(int c) { return isalpha(c) || isdigit(c); }
int strcasecmp(const char *a, const char *b) {
    while (*a && tolower(*a) == tolower(*b)) a++, b++;
    return tolower((u8)*a) - tolower((u8)*b);
}
int strncasecmp(const char *a, const char *b, size_t n) {
    for (; n; n--, a++, b++) {
        int x = tolower((u8)*a), y = tolower((u8)*b);
        if (x != y) return x - y;
        if (!x) return 0;
    }
    return 0;
}
char *strcpy(char *d, const char *s) { char *r = d; while ((*d++ = *s++)) {} return r; }
void strlcpy(char *d, const char *s, size_t n) {
    if (!n) return;
    size_t i = 0;
    for (; i + 1 < n && s[i]; i++) d[i] = s[i];
    d[i] = 0;
}
void strlcat(char *d, const char *s, size_t n) {
    size_t l = strlen(d);
    if (l < n) strlcpy(d + l, s, n - l);
}
char *strchr(const char *s, int c) { for (;; s++) { if (*s == (char)c) return (char *)s; if (!*s) return NULL; } }
char *strrchr(const char *s, int c) { const char *r = NULL; for (;; s++) { if (*s == (char)c) r = s; if (!*s) return (char *)r; } }
char *strstr(const char *h, const char *n) {
    size_t l = strlen(n);
    for (; *h; h++) if (!strncmp(h, n, l)) return (char *)h;
    return l ? NULL : (char *)h;
}
char *strcasestr(const char *h, const char *n) {
    size_t l = strlen(n);
    for (; *h; h++) if (!strncasecmp(h, n, l)) return (char *)h;
    return l ? NULL : (char *)h;
}
char *strdup(const char *s) { size_t l = strlen(s) + 1; char *p = kmalloc(l); if (p) memcpy(p, s, l); return p; }
int atoi(const char *s) {
    int neg = 0, v = 0;
    while (isspace(*s)) s++;
    if (*s == '-') neg = 1, s++; else if (*s == '+') s++;
    while (isdigit(*s)) v = v * 10 + (*s++ - '0');
    return neg ? -v : v;
}

/* ---- formatting: %d %i %u %x %X %s %c %p %% with width, '0' and '-' flags ---- */
static void out_c(char *b, int size, int *pos, char c) { if (*pos < size - 1) b[*pos] = c; (*pos)++; }

int vsnprintf(char *buf, int size, const char *f, va_list ap) {
    int pos = 0;
    for (; *f; f++) {
        if (*f != '%') { out_c(buf, size, &pos, *f); continue; }
        f++;
        int left = 0, zero = 0, width = 0;
        for (;; f++) { if (*f == '-') left = 1; else if (*f == '0') zero = 1; else break; }
        while (isdigit(*f)) width = width * 10 + (*f++ - '0');
        if (*f == 'l') f++;
        char tmp[24]; const char *s = tmp; int len = 0;
        switch (*f) {
        case 'd': case 'i': {
            int v = va_arg(ap, int); u32 u = v < 0 ? -(u32)v : (u32)v;
            char *p = tmp + 23; *p = 0;
            do { *--p = '0' + u % 10; u /= 10; } while (u);
            if (v < 0) *--p = '-';
            s = p; len = tmp + 23 - p; break;
        }
        case 'u': case 'x': case 'X': case 'p': {
            u32 u = va_arg(ap, u32), base = (*f == 'u') ? 10 : 16;
            const char *dig = (*f == 'X') ? "0123456789ABCDEF" : "0123456789abcdef";
            char *p = tmp + 23; *p = 0;
            do { *--p = dig[u % base]; u /= base; } while (u);
            s = p; len = tmp + 23 - p; break;
        }
        case 's': s = va_arg(ap, const char *); if (!s) s = "(null)"; len = strlen(s); break;
        case 'c': tmp[0] = (char)va_arg(ap, int); tmp[1] = 0; len = 1; break;
        case '%': tmp[0] = '%'; tmp[1] = 0; len = 1; break;
        default: tmp[0] = '?'; tmp[1] = 0; len = 1; break;
        }
        int pad = width > len ? width - len : 0;
        if (!left) while (pad-- > 0) out_c(buf, size, &pos, zero ? '0' : ' ');
        if (zero && !left && s[0] == '-' ) { /* keep it simple: sign after zeros is rare */ }
        for (int i = 0; i < len; i++) out_c(buf, size, &pos, s[i]);
        if (left) while (pad-- > 0) out_c(buf, size, &pos, ' ');
    }
    if (size > 0) buf[pos < size ? pos : size - 1] = 0;
    return pos;
}

int snprintf(char *buf, int size, const char *fmt, ...) {
    va_list ap; va_start(ap, fmt);
    int r = vsnprintf(buf, size, fmt, ap);
    va_end(ap);
    return r;
}

/* ---- heap: first-fit free list with coalescing ---- */
struct block { u32 size; u32 free; struct block *next, *prev; };
#define HDR ((u32)sizeof(struct block))
static struct block *heap_head;
static u32 g_heap_total, g_heap_used;

void heap_init(uptr start, uptr end) {
    start = (start + 15) & ~(uptr)15;
    heap_head = (struct block *)start;
    heap_head->size = end - start - HDR;
    heap_head->free = 1;
    heap_head->next = heap_head->prev = NULL;
    g_heap_total = end - start;
    g_heap_used = 0;
}

void *kmalloc(size_t n) {
    if (!n) n = 1;
    n = (n + 15) & ~15u;
    for (struct block *b = heap_head; b; b = b->next) {
        if (!b->free || b->size < n) continue;
        if (b->size >= n + HDR + 32) {
            struct block *nb = (struct block *)((u8 *)b + HDR + n);
            nb->size = b->size - n - HDR;
            nb->free = 1;
            nb->next = b->next; nb->prev = b;
            if (b->next) b->next->prev = nb;
            b->next = nb;
            b->size = n;
        }
        b->free = 0;
        g_heap_used += b->size + HDR;
        return (u8 *)b + HDR;
    }
    return NULL;
}

void *kzalloc(size_t n) { void *p = kmalloc(n); if (p) memset(p, 0, n); return p; }

void kfree(void *p) {
    if (!p) return;
    struct block *b = (struct block *)((u8 *)p - HDR);
    if (b->free) return;
    b->free = 1;
    g_heap_used -= b->size + HDR;
    if (b->next && b->next->free) {
        b->size += b->next->size + HDR;
        b->next = b->next->next;
        if (b->next) b->next->prev = b;
    }
    if (b->prev && b->prev->free) {
        b->prev->size += b->size + HDR;
        b->prev->next = b->next;
        if (b->next) b->next->prev = b->prev;
    }
}

void *krealloc(void *p, size_t n) {
    if (!p) return kmalloc(n);
    struct block *b = (struct block *)((u8 *)p - HDR);
    if (b->size >= n) return p;
    void *q = kmalloc(n);
    if (!q) return NULL;
    memcpy(q, p, b->size);
    kfree(p);
    return q;
}

u32 heap_used(void) { return g_heap_used; }
u32 heap_total(void) { return g_heap_total; }

/* ---- 64-bit division helpers normally supplied by compiler-rt ---- */
static u64 udivmod64(u64 n, u64 d, u64 *rem) {
    if (d == 0) { if (rem) *rem = 0; return 0; }
    if ((d >> 32) == 0 && (n >> 32) == 0) {
        u32 q = (u32)n / (u32)d;
        if (rem) *rem = (u32)n % (u32)d;
        return q;
    }
    u64 q = 0, r = 0;
    for (int i = 63; i >= 0; i--) {
        r = (r << 1) | ((n >> i) & 1);
        if (r >= d) { r -= d; q |= (u64)1 << i; }
    }
    if (rem) *rem = r;
    return q;
}
u64 __udivdi3(u64 n, u64 d) { return udivmod64(n, d, NULL); }
u64 __umoddi3(u64 n, u64 d) { u64 r; udivmod64(n, d, &r); return r; }
i64 __divdi3(i64 n, i64 d) {
    bool neg = (n < 0) != (d < 0);
    u64 q = udivmod64(n < 0 ? -(u64)n : (u64)n, d < 0 ? -(u64)d : (u64)d, NULL);
    return neg ? -(i64)q : (i64)q;
}
i64 __moddi3(i64 n, i64 d) {
    u64 r;
    udivmod64(n < 0 ? -(u64)n : (u64)n, d < 0 ? -(u64)d : (u64)d, &r);
    return n < 0 ? -(i64)r : (i64)r;
}
/* a size for people: "512 bytes", "12.3 KB", "4.0 MB", "1.2 GB" */
void size_str(u64 n, char *out) {
    if (n < 1024) snprintf(out, 24, "%u bytes", (u32)n);
    else if (n < 1024 * 1024) snprintf(out, 24, "%u.%u KB", (u32)(n / 1024), (u32)((n % 1024) * 10 / 1024));
    else if (n < 1024ull * 1024 * 1024) snprintf(out, 24, "%u.%u MB", (u32)(n >> 20), (u32)(((n >> 10) % 1024) * 10 / 1024));
    else snprintf(out, 24, "%u.%u GB", (u32)(n >> 30), (u32)(((n >> 20) % 1024) * 10 / 1024));
}