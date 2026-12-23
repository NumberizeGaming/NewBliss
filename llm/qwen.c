/* qwen.c - runs small language models from a GGUF file: Qwen2, Qwen2.5, Qwen3,
   Llama-style models (SmolLM2, Llama 3) and Gemma 3.

   Plain C with no C library, so it runs inside an operating system kernel
   (NewBliss) as well as in a HorizonOS app (QwenRunner). Before including
   this file, define:
       QW_ALLOC(n)   n bytes of zeroed memory, or 0
       QW_FREE(p)
   The GGUF file stays where it is in memory: the weights are used in place.
   Weight types: F32, F16, Q8_0, Q4_0, Q4_1, Q5_0, Q5_1, Q4_K, Q5_K and Q6_K
   (so Q4_K_M, Q5_K_M and Q6_K files work).

   How to chat:
       qw_load(&m, file, size, context, err, sizeof err);
       qw_chat_reset(&m, system_prompt);
       qw_chat_user(&m, "Hello!");
       loop: r = qw_chat_work(&m, text, sizeof text);
             QW_TEXT: show text (UTF-8)    QW_DONE: the reply is finished
             QW_FULL: the conversation is too long; qw_chat_reset and start over
   qw_chat_work does a small slice of work each call (one layer of the
   network), so a program can keep its screen responsive between calls. */

#pragma GCC diagnostic ignored "-Wunused-function"

typedef unsigned char qu8;
typedef signed char qi8;
typedef unsigned short qu16;
typedef unsigned int qu32;
typedef int qi32;
typedef unsigned long long qu64;

enum { GT_F32 = 0, GT_F16 = 1, GT_Q4_0 = 2, GT_Q4_1 = 3, GT_Q5_0 = 6, GT_Q5_1 = 7, GT_Q8_0 = 8,
       GT_Q4_K = 12, GT_Q5_K = 13, GT_Q6_K = 14 };
enum { QW_IDLE, QW_BUSY, QW_TEXT, QW_DONE, QW_FULL };

typedef struct { const qu8 *p; int type, ne0, ne1; } qw_tensor;

struct qw_layer { qw_tensor an, wq, wk, wv, wo, bq, bk, bv, qn, kn, fn, wg, wu, wd, pan, pfn; };

enum { QW_QWEN2 = 2, QW_QWEN3 = 3, QW_LLAMA = 4, QW_GEMMA3 = 5 };
enum { QW_CHATML, QW_LLAMA3, QW_GEMMA };                /* how a conversation is written */

#define QW_QUEUE 2048
#define QW_RECENT 64

struct qw {
    /* the model */
    int arch;                               /* QW_QWEN2 ... QW_GEMMA3 */
    int tmpl, spm, bos, window;
    const qu8 *score_p, *type_p;            /* SentencePiece: a score and a kind per token */
    float rope_local, *invl;                /* Gemma 3: the sliding-window layers */
    char sys_first[240];                    /* Gemma has no system turn: it goes in the first message */
    int n_layer, dim, ffn, n_head, n_kv, hd, qdim, kvdim, vocab, ctx, train_ctx;
    float eps, rope_base;
    char name[64];
    qu32 n_params_m;                        /* millions of weights */
    qw_tensor embd, onorm, out;
    struct qw_layer *L;
    float *f16;                             /* half -> float table */
    /* the tokenizer */
    const qu8 **ts; qu32 *tl;               /* token strings */
    const qu8 **ms; qu32 *ml; int n_merge;  /* merges, "a b" */
    qi32 *vh; qu32 vh_mask;                 /* string -> token id + 1 */
    qi32 *mh; qu32 mh_mask;                 /* merge -> rank + 1 */
    qu16 b2u[256]; qu8 u2b[324];            /* GPT-2 byte <-> character map */
    int im_start, im_end, eot, nl, head_start, head_end;
    /* the state while running */
    float *x, *xb, *xb2, *hb, *hb2, *q, *kc, *vc, *att, *logits, *invf, *cosv, *sinv;
    qi8 *qx; float *qd, *qsum;              /* the quantized input: values, scales, sum per block */
    int pos, layer, want_logits, cur;
    /* the chat */
    int queue[QW_QUEUE]; int qn, qi;
    int inflight, have_logits, pending_end, n_gen, max_gen;
    int recent[QW_RECENT]; int n_recent;
    float temp, top_p, rep_pen;
    qu32 rng;
    int *cand;                              /* sampling scratch */
};

/* ---------------------------------------------------------------- maths */

static float qw_sqrtf(float x) {
    if (x <= 0) return 0;
    union { float f; qu32 u; } v; v.f = x;
    v.u = (v.u >> 1) + 0x1FBD1DF5;
    float y = v.f;
    y = 0.5f * (y + x / y); y = 0.5f * (y + x / y); y = 0.5f * (y + x / y);
    return y;
}

static float qw_expf(float x) {
    if (x < -87.0f) return 0;
    if (x > 88.0f) x = 88.0f;
    float t = x * 1.4426950408889634f;
    int i = (int)t; if ((float)i > t) i--;                  /* floor */
    float y = (t - (float)i) * 0.6931471805599453f;
    float p = 1 + y * (1 + y * (0.5f + y * (1.0f / 6 + y * (1.0f / 24 + y * (1.0f / 120 + y * (1.0f / 720))))));
    union { float f; qu32 u; } v; v.u = (qu32)(i + 127) << 23;
    return p * v.f;
}

static double qw_dexp(double x) {
    int k = (int)(x / 0.6931471805599453 + (x >= 0 ? 0.5 : -0.5));
    double r = x - k * 0.6931471805599453, s = 1, t = 1;
    for (int i = 1; i < 22; i++) { t *= r / i; s += t; }
    while (k > 0) { s *= 2; k--; }
    while (k < 0) { s *= 0.5; k++; }
    return s;
}

static double qw_dlog(double x) {
    int e = 0;
    while (x > 1.5) { x *= 0.5; e++; }
    while (x < 0.75) { x *= 2; e--; }
    double z = (x - 1) / (x + 1), z2 = z * z, s = 0, t = z;
    for (int i = 1; i < 61; i += 2) { s += t / i; t *= z2; }
    return 2 * s + e * 0.6931471805599453;
}

static void qw_sincos(double a, float *s, float *c) {
    const double tp = 6.283185307179586, hp = 1.5707963267948966;
    int k = (int)(a / tp); a -= k * tp;
    if (a > 3.141592653589793) a -= tp;
    if (a < -3.141592653589793) a += tp;
    int q = (int)((a >= 0 ? a + hp / 2 : a - hp / 2) / hp);
    double r = a - q * hp, r2 = r * r;
    double sr = r * (1 - r2 / 6 * (1 - r2 / 20 * (1 - r2 / 42 * (1 - r2 / 72 * (1 - r2 / 110)))));
    double cr = 1 - r2 / 2 * (1 - r2 / 12 * (1 - r2 / 30 * (1 - r2 / 56 * (1 - r2 / 90))));
    q &= 3;
    if (q == 0) { *s = (float)sr;  *c = (float)cr; }
    else if (q == 1) { *s = (float)cr;  *c = (float)-sr; }
    else if (q == 2) { *s = (float)-sr; *c = (float)-cr; }
    else { *s = (float)-cr; *c = (float)sr; }
}

/* ---------------------------------------------------------------- small helpers */

static int qw_strlen(const char *s) { int n = 0; while (s[n]) n++; return n; }
static int qw_eq(const qu8 *a, qu32 al, const char *b) {
    qu32 bl = (qu32)qw_strlen(b);
    if (al != bl) return 0;
    for (qu32 i = 0; i < al; i++) if (a[i] != (qu8)b[i]) return 0;
    return 1;
}
static int qw_ends(const qu8 *a, qu32 al, const char *b) {
    qu32 bl = (qu32)qw_strlen(b);
    if (al < bl) return 0;
    return qw_eq(a + al - bl, bl, b);
}
static void qw_copy(char *d, int size, const char *s) {
    int i = 0;
    for (; s[i] && i < size - 1; i++) d[i] = s[i];
    d[i] = 0;
}
static void qw_fmt_err(char *err, int size, const char *a, const qu8 *b, qu32 bl) {
    int n = 0;
    for (; *a && n < size - 1; a++) err[n++] = *a;
    for (qu32 i = 0; i < bl && n < size - 1; i++) err[n++] = (char)b[i];
    err[n] = 0;
}
static qu32 qw_hash(const qu8 *s, qu32 n, qu32 h) {
    for (qu32 i = 0; i < n; i++) { h ^= s[i]; h *= 16777619u; }
    return h;
}

/* ---------------------------------------------------------------- GGUF */

struct qw_rd { const qu8 *p, *end; int bad; };
static qu32 qw_r32(struct qw_rd *r) {
    if (r->end - r->p < 4) { r->bad = 1; r->p = r->end; return 0; }
    qu32 v = r->p[0] | r->p[1] << 8 | r->p[2] << 16 | (qu32)r->p[3] << 24;
    r->p += 4;
    return v;
}
static qu64 qw_r64(struct qw_rd *r) { qu64 lo = qw_r32(r); qu64 hi = qw_r32(r); return lo | hi << 32; }
static void qw_rstr(struct qw_rd *r, const qu8 **s, qu32 *len) {
    qu64 n = qw_r64(r);
    if (n > (qu64)(r->end - r->p)) { r->bad = 1; r->p = r->end; *s = r->p; *len = 0; return; }
    *s = r->p; *len = (qu32)n; r->p += (qu32)n;
}
static int qw_tsize(int t) {
    switch (t) { case 0: case 1: case 7: return 1; case 2: case 3: return 2; case 4: case 5: case 6: return 4;
                 case 10: case 11: case 12: return 8; }
    return 0;
}
static void qw_skip(struct qw_rd *r, int t) {
    if (t == 8) { const qu8 *s; qu32 l; qw_rstr(r, &s, &l); return; }
    if (t == 9) {
        int et = (int)qw_r32(r); qu64 n = qw_r64(r);
        if (et == 8) { for (qu64 i = 0; i < n && !r->bad; i++) { const qu8 *s; qu32 l; qw_rstr(r, &s, &l); } return; }
        qu64 bytes = n * (qu64)qw_tsize(et);
        if (!qw_tsize(et) || bytes > (qu64)(r->end - r->p)) { r->bad = 1; r->p = r->end; return; }
        r->p += (qu32)bytes;
        return;
    }
    int sz = qw_tsize(t);
    if (!sz || r->end - r->p < sz) { r->bad = 1; r->p = r->end; return; }
    r->p += sz;
}
static double qw_rnum(struct qw_rd *r, int t) {
    union { qu32 u; float f; } c32; union { qu64 u; double d; } c64;
    switch (t) {
    case 0: case 7: if (r->p < r->end) return *r->p++; break;
    case 1: if (r->p < r->end) return (qi8)*r->p++; break;
    case 2: if (r->end - r->p >= 2) { qu32 v = r->p[0] | r->p[1] << 8; r->p += 2; return v; } break;
    case 3: if (r->end - r->p >= 2) { qu32 v = r->p[0] | r->p[1] << 8; r->p += 2; return (short)v; } break;
    case 4: return qw_r32(r);
    case 5: return (qi32)qw_r32(r);
    case 6: c32.u = qw_r32(r); return c32.f;
    case 10: c64.u = qw_r64(r); return (double)(qu32)c64.u;
    case 11: c64.u = qw_r64(r); return (double)(qi32)c64.u;
    case 12: c64.u = qw_r64(r); return c64.d;
    }
    r->bad = 1;
    return 0;
}

/* a quantized type: how many weights a block holds and how many bytes it takes */
static int qw_block(int type, int *weights, int *bytes) {
    int w = 32, b;
    switch (type) {
    case GT_Q4_0: b = 18; break;
    case GT_Q4_1: b = 20; break;
    case GT_Q5_0: b = 22; break;
    case GT_Q5_1: b = 24; break;
    case GT_Q8_0: b = 34; break;
    case GT_Q4_K: w = 256; b = 144; break;
    case GT_Q5_K: w = 256; b = 176; break;
    case GT_Q6_K: w = 256; b = 210; break;
    default: return 0;
    }
    *weights = w; *bytes = b;
    return 1;
}

static qu32 qw_tbytes(int type, int ne0, int ne1) {
    qu32 row;
    int w, b;
    if (type == GT_F32) row = (qu32)ne0 * 4;
    else if (type == GT_F16) row = (qu32)ne0 * 2;
    else if (qw_block(type, &w, &b)) row = (qu32)ne0 / (qu32)w * (qu32)b;
    else return 0;
    return row * (qu32)ne1;
}

static const char *qw_type_name(int t) {
    switch (t) {
    case GT_F32: return "F32"; case GT_F16: return "F16"; case GT_Q4_0: return "Q4_0"; case GT_Q4_1: return "Q4_1";
    case GT_Q5_0: return "Q5_0"; case GT_Q5_1: return "Q5_1"; case GT_Q8_0: return "Q8_0"; case GT_Q4_K: return "Q4_K";
    case GT_Q5_K: return "Q5_K"; case GT_Q6_K: return "Q6_K";
    }
    return "?";
}

/* ---------------------------------------------------------------- tokenizer */

static int qw_vocab_id(const struct qw *m, const qu8 *s, qu32 n) {
    qu32 h = qw_hash(s, n, 2166136261u) & m->vh_mask;
    while (m->vh[h]) {
        int id = m->vh[h] - 1;
        if (m->tl[id] == n) {
            qu32 i = 0;
            while (i < n && m->ts[id][i] == s[i]) i++;
            if (i == n) return id;
        }
        h = (h + 1) & m->vh_mask;
    }
    return -1;
}

static int qw_merge_rank(const struct qw *m, const qu8 *a, qu32 al, const qu8 *b, qu32 bl) {
    qu8 sp = ' ';
    qu32 h = qw_hash(b, bl, qw_hash(&sp, 1, qw_hash(a, al, 2166136261u))) & m->mh_mask;
    while (m->mh[h]) {
        int r = m->mh[h] - 1;
        if (m->ml[r] == al + 1 + bl) {
            const qu8 *s = m->ms[r];
            qu32 i = 0;
            while (i < al && s[i] == a[i]) i++;
            if (i == al && s[al] == ' ') {
                qu32 j = 0;
                while (j < bl && s[al + 1 + j] == b[j]) j++;
                if (j == bl) return r;
            }
        }
        h = (h + 1) & m->mh_mask;
    }
    return -1;
}

static int qw_is_letter(qu8 c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c >= 0x80; }
static int qw_is_digit(qu8 c) { return c >= '0' && c <= '9'; }
static int qw_is_space(qu8 c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v'; }
static int qw_is_nl(qu8 c) { return c == '\n' || c == '\r'; }
static qu8 qw_lower(qu8 c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }

/* The pre-tokenizer: where the next piece of text ends. A hand-written
   version of Qwen's split pattern (letters, single digits, punctuation runs,
   newlines and spaces). Bytes from 0x80 up count as letters. */
static int qw_piece(const qu8 *s, int n, int i) {
    if (s[i] == '\'' && i + 1 < n) {
        qu8 a = qw_lower(s[i + 1]), b = i + 2 < n ? qw_lower(s[i + 2]) : 0;
        if ((a == 'r' && b == 'e') || (a == 'v' && b == 'e') || (a == 'l' && b == 'l')) return i + 3;
        if (a == 's' || a == 't' || a == 'm' || a == 'd') return i + 2;
    }
    if (qw_is_letter(s[i])) { int j = i; while (j < n && qw_is_letter(s[j])) j++; return j; }
    if (!qw_is_nl(s[i]) && !qw_is_digit(s[i]) && i + 1 < n && qw_is_letter(s[i + 1])) {
        int j = i + 1; while (j < n && qw_is_letter(s[j])) j++; return j;
    }
    if (qw_is_digit(s[i])) return i + 1;
    {
        int j = i;
        if (s[j] == ' ') j++;
        int k = j;
        while (k < n && !qw_is_space(s[k]) && !qw_is_letter(s[k]) && !qw_is_digit(s[k])) k++;
        if (k > j) { while (k < n && qw_is_nl(s[k])) k++; return k; }
    }
    if (qw_is_space(s[i])) {
        int j = i; while (j < n && qw_is_space(s[j])) j++;
        int last_nl = -1;
        for (int k = i; k < j; k++) if (qw_is_nl(s[k])) last_nl = k;
        if (last_nl >= 0) return last_nl + 1;
        if (j == n) return j;
        if (j - i >= 2) return j - 1;
        return j;
    }
    return i + 1;
}

static int qw_put_char(qu8 *d, qu32 cp) {
    if (cp < 0x80) { d[0] = (qu8)cp; return 1; }
    d[0] = (qu8)(0xC0 | cp >> 6); d[1] = (qu8)(0x80 | (cp & 63)); return 2;
}

static int qw_bpe(const struct qw *m, const qu8 *text, int n, int *out, int max) {
    qu8 buf[512]; int st[256], ln[256], ns = 0, bl = 0;
    for (int i = 0; i < n && ns < 256; i++) {
        st[ns] = bl; ln[ns] = qw_put_char(buf + bl, m->b2u[text[i]]); bl += ln[ns]; ns++;
    }
    while (ns > 1) {
        int best = -1, br = 0x7FFFFFFF;
        for (int k = 0; k < ns - 1; k++) {
            int r = qw_merge_rank(m, buf + st[k], ln[k], buf + st[k + 1], ln[k + 1]);
            if (r >= 0 && r < br) { br = r; best = k; }
        }
        if (best < 0) break;
        ln[best] += ln[best + 1];
        for (int k = best + 1; k < ns - 1; k++) { st[k] = st[k + 1]; ln[k] = ln[k + 1]; }
        ns--;
    }
    int c = 0;
    for (int k = 0; k < ns && c < max; k++) {
        int id = qw_vocab_id(m, buf + st[k], ln[k]);
        if (id >= 0) { out[c++] = id; continue; }
        for (int b = st[k]; b < st[k] + ln[k] && c < max; ) {       /* unknown: one character at a time */
            int l = buf[b] >= 0xC0 ? 2 : 1;
            id = qw_vocab_id(m, buf + b, l);
            if (id >= 0) out[c++] = id;
            b += l;
        }
    }
    return c;
}

static float qw_score(const struct qw *m, int id) {
    union { qu32 u; float f; } c; const qu8 *p = m->score_p + 4 * (qu32)id;
    c.u = p[0] | p[1] << 8 | p[2] << 16 | (qu32)p[3] << 24;
    return c.f;
}
static int qw_kind(const struct qw *m, int id) { return m->type_p ? m->type_p[4 * (qu32)id] : 1; }   /* 3: control, 6: byte */

/* SentencePiece, as llama.cpp does it: start from single characters and keep
   joining the neighbours that make the highest-scoring token. */
static int qw_spm_piece(const struct qw *m, const qu8 *s, int n, int *out, int max) {
    int st[512], ln[512], ns = 0;
    for (int i = 0; i < n && ns < 512; ) {
        int l = s[i] >= 0xF0 ? 4 : s[i] >= 0xE0 ? 3 : s[i] >= 0xC0 ? 2 : 1;
        if (i + l > n) l = n - i;
        st[ns] = i; ln[ns] = l; ns++; i += l;
    }
    while (ns > 1) {
        int best = -1; float bs = -1e30f;
        for (int k = 0; k < ns - 1; k++) {
            int id = qw_vocab_id(m, s + st[k], (qu32)(ln[k] + ln[k + 1]));
            if (id >= 0 && qw_kind(m, id) != 3 && qw_score(m, id) > bs) { bs = qw_score(m, id); best = k; }
        }
        if (best < 0) break;
        ln[best] += ln[best + 1];
        for (int k = best + 1; k < ns - 1; k++) { st[k] = st[k + 1]; ln[k] = ln[k + 1]; }
        ns--;
    }
    int c = 0;
    for (int k = 0; k < ns && c < max; k++) {
        int id = qw_vocab_id(m, s + st[k], (qu32)ln[k]);
        if (id >= 0) { out[c++] = id; continue; }
        for (int b = st[k]; b < st[k] + ln[k] && c < max; b++) {       /* unknown: byte by byte */
            qu8 t[6] = { '<', '0', 'x', "0123456789ABCDEF"[s[b] >> 4], "0123456789ABCDEF"[s[b] & 15], '>' };
            id = qw_vocab_id(m, t, 6);
            if (id >= 0) out[c++] = id;
        }
    }
    return c;
}
static int qw_spm(const struct qw *m, const char *text, int *out, int max) {
    qu8 buf[640]; int n = 0, c = 0;
    for (const qu8 *p = (const qu8 *)text; ; p++) {
        /* encode what has been gathered before a new word, a newline, or when full */
        if (n && (!*p || *p == ' ' || *p == '\n' || buf[n - 1] == '\n' || (n > 600 && (*p & 0xC0) != 0x80))) {
            c += qw_spm_piece(m, buf, n, out + c, max - c); n = 0;
        }
        if (!*p || c >= max) break;
        if (*p == ' ') { buf[n++] = 0xE2; buf[n++] = 0x96; buf[n++] = 0x81; }   /* U+2581 */
        else buf[n++] = *p;
    }
    return c;
}

/* text (UTF-8) -> token ids; returns how many */
int qw_encode(const struct qw *m, const char *text, int *out, int max) {
    const qu8 *s = (const qu8 *)text;
    if (m->spm) return qw_spm(m, text, out, max);
    int n = qw_strlen(text), i = 0, c = 0;
    while (i < n && c < max) {
        int j = qw_piece(s, n, i);
        while (j - i > 200) { c += qw_bpe(m, s + i, 200, out + c, max - c); i += 200; }
        c += qw_bpe(m, s + i, j - i, out + c, max - c);
        i = j;
    }
    return c;
}

/* token id -> its bytes (UTF-8, maybe part of a character); control tokens give "" */
int qw_decode(const struct qw *m, int tok, char *out, int size) {
    int n = 0;
    if (tok < 0 || tok >= m->vocab || tok == m->im_start || tok == m->im_end || tok == m->eot) { out[0] = 0; return 0; }
    const qu8 *s = m->ts[tok]; qu32 l = m->tl[tok];
    if (tok == m->bos || tok == m->head_start || tok == m->head_end) { out[0] = 0; return 0; }
    if (m->spm) {
        int kind = qw_kind(m, tok);
        if (kind == 3) { out[0] = 0; return 0; }
        if (l == 6 && s[0] == '<' && s[1] == '0' && s[2] == 'x' && s[5] == '>') {
            int hi = s[3] <= '9' ? s[3] - '0' : s[3] - 'A' + 10, lo = s[4] <= '9' ? s[4] - '0' : s[4] - 'A' + 10;
            if (size > 1) out[n++] = (char)(hi << 4 | lo);
        } else for (qu32 i = 0; i < l && n < size - 1; ) {
            if (i + 2 < l && s[i] == 0xE2 && s[i + 1] == 0x96 && s[i + 2] == 0x81) { out[n++] = ' '; i += 3; }
            else out[n++] = (char)s[i++];
        }
        out[n] = 0;
        return n;
    }
    for (qu32 i = 0; i < l && n < size - 1; ) {
        qu32 cp; int k;
        if (s[i] < 0x80) { cp = s[i]; k = 1; }
        else if ((s[i] & 0xE0) == 0xC0 && i + 1 < l) { cp = (s[i] & 31) << 6 | (s[i + 1] & 63); k = 2; }
        else { cp = 0xFFFF; k = 1; while (i + k < l && (s[i + k] & 0xC0) == 0x80) k++; }
        if (cp < 324) out[n++] = (char)m->u2b[cp];
        else for (int j = 0; j < k && n < size - 1; j++) out[n++] = (char)s[i + j];
        i += k;
    }
    out[n] = 0;
    return n;
}

/* ---------------------------------------------------------------- loading */

static int qw_tensor_set(qw_tensor *t, const qu8 *data, int type, int ne0, int ne1) {
    t->p = data; t->type = type; t->ne0 = ne0; t->ne1 = ne1;
    return 1;
}

static int qw_need(qw_tensor *t, int ne0, int ne1, const char *what, char *err, int es) {
    if (!t->p) { qw_fmt_err(err, es, "This model has no ", (const qu8 *)what, (qu32)qw_strlen(what)); return 0; }
    if (t->ne0 != ne0 || t->ne1 != ne1) { qw_fmt_err(err, es, "This model has an odd shape: ", (const qu8 *)what, (qu32)qw_strlen(what)); return 0; }
    int w = 0, b = 0;
    if (t->type != GT_F32 && t->type != GT_F16 && !qw_block(t->type, &w, &b)) {
        qw_copy(err, es, "This model uses a weight type that can't be read yet. Try a Q4_K_M, Q8_0 or Q4_0 file.");
        return 0;
    }
    if (w && ne0 % w) { qw_copy(err, es, "A quantized row has an odd length"); return 0; }
    return 1;
}

void qw_free(struct qw *m) {
    void *p[] = { m->L, m->f16, m->ts, m->tl, m->ms, m->ml, m->vh, m->mh, m->x, m->xb, m->xb2, m->invl, m->hb, m->hb2, m->q,
                  m->kc, m->vc, m->att, m->logits, m->invf, m->cosv, m->sinv, m->qx, m->qd, m->qsum, m->cand };
    for (unsigned i = 0; i < sizeof p / sizeof p[0]; i++) if (p[i]) QW_FREE(p[i]);
    qu8 *b = (qu8 *)m;
    for (unsigned i = 0; i < sizeof *m; i++) b[i] = 0;
}

static void *qw_alloc(qu32 n, int *fail) { void *p = QW_ALLOC(n ? n : 1); if (!p) *fail = 1; return p; }

/* Reads the model. ctx: the longest conversation in tokens (memory: about
   ctx * layers * kv size * 8 bytes). Returns 1, or 0 with a reason in err. */
int qw_load(struct qw *m, const void *file, qu32 size, int ctx, char *err, int es) {
    struct qw_rd r = { (const qu8 *)file, (const qu8 *)file + size, 0 };
    qu8 *zb = (qu8 *)m;
    for (unsigned i = 0; i < sizeof *m; i++) zb[i] = 0;
    if (size < 32 || qw_r32(&r) != 0x46554747) { qw_copy(err, es, "This isn't a GGUF model file"); return 0; }
    qu32 ver = qw_r32(&r);
    if (ver < 2 || ver > 3) { qw_copy(err, es, "This GGUF version isn't supported"); return 0; }
    qu64 n_t = qw_r64(&r), n_kv = qw_r64(&r);
    if (n_t > 100000 || n_kv > 100000) { qw_copy(err, es, "This GGUF file looks damaged"); return 0; }
    qu32 align = 32;
    const qu8 *tok_arr = 0, *merge_arr = 0; qu32 n_tok = 0, n_merge = 0, n_score = 0;
    int bos_id = -1;
    m->eps = 1e-6f; m->rope_base = 10000; m->eot = m->im_start = m->im_end = m->bos = m->head_start = m->head_end = -1;
    m->rope_local = 10000;
    int key_len = 0;
    for (qu64 k = 0; k < n_kv && !r.bad; k++) {
        const qu8 *key; qu32 kl; qw_rstr(&r, &key, &kl);
        int t = (int)qw_r32(&r);
        if (qw_eq(key, kl, "general.architecture") && t == 8) {
            const qu8 *s; qu32 l; qw_rstr(&r, &s, &l);
            if (qw_eq(s, l, "qwen2")) m->arch = QW_QWEN2;
            else if (qw_eq(s, l, "qwen3")) m->arch = QW_QWEN3;
            else if (qw_eq(s, l, "llama")) m->arch = QW_LLAMA;
            else if (qw_eq(s, l, "gemma3")) m->arch = QW_GEMMA3;
            else { qw_fmt_err(err, es, "This kind of model isn't supported (Qwen, Llama, SmolLM2 and Gemma 3 are). It is ", s, l); return 0; }
            continue;
        }
        if (qw_eq(key, kl, "general.name") && t == 8) {
            const qu8 *s; qu32 l; qw_rstr(&r, &s, &l);
            qu32 i = 0; for (; i < l && i < sizeof m->name - 1; i++) m->name[i] = (char)s[i];
            m->name[i] = 0;
            continue;
        }
        if (qw_eq(key, kl, "general.alignment")) { align = (qu32)qw_rnum(&r, t); continue; }
        if (qw_eq(key, kl, "tokenizer.ggml.tokens") && t == 9) {
            int et = (int)qw_r32(&r); n_tok = (qu32)qw_r64(&r);
            if (et != 8) { r.bad = 1; break; }
            tok_arr = r.p;
            for (qu32 i = 0; i < n_tok && !r.bad; i++) { const qu8 *s; qu32 l; qw_rstr(&r, &s, &l); }
            continue;
        }
        if (qw_eq(key, kl, "tokenizer.ggml.model") && t == 8) {
            const qu8 *s; qu32 l; qw_rstr(&r, &s, &l);
            if (qw_eq(s, l, "llama") || qw_eq(s, l, "gemma4")) m->spm = 1;
            continue;
        }
        if ((qw_eq(key, kl, "tokenizer.ggml.scores") || qw_eq(key, kl, "tokenizer.ggml.token_type")) && t == 9) {
            int et = (int)qw_r32(&r); qu64 cnt = qw_r64(&r);
            if ((et != 6 && et != 5) || cnt * 4 > (qu64)(r.end - r.p)) { r.bad = 1; break; }
            if (et == 6) { m->score_p = r.p; n_score = (qu32)cnt; } else m->type_p = r.p;
            r.p += (qu32)cnt * 4;
            continue;
        }
        if (qw_eq(key, kl, "tokenizer.ggml.merges") && t == 9) {
            int et = (int)qw_r32(&r); n_merge = (qu32)qw_r64(&r);
            if (et != 8) { r.bad = 1; break; }
            merge_arr = r.p;
            for (qu32 i = 0; i < n_merge && !r.bad; i++) { const qu8 *s; qu32 l; qw_rstr(&r, &s, &l); }
            continue;
        }
        if (t <= 12 && t != 8 && t != 9) {
            double v = qw_rnum(&r, t);
            if (qw_ends(key, kl, ".block_count")) m->n_layer = (int)v;
            else if (qw_ends(key, kl, ".embedding_length")) m->dim = (int)v;
            else if (qw_ends(key, kl, ".feed_forward_length")) m->ffn = (int)v;
            else if (qw_ends(key, kl, ".attention.head_count")) m->n_head = (int)v;
            else if (qw_ends(key, kl, ".attention.head_count_kv")) m->n_kv = (int)v;
            else if (qw_ends(key, kl, ".attention.key_length")) key_len = (int)v;
            else if (qw_ends(key, kl, ".rope.local.freq_base")) m->rope_local = (float)v;
            else if (qw_ends(key, kl, ".rope.freq_base")) m->rope_base = (float)v;
            else if (qw_ends(key, kl, ".attention.sliding_window")) m->window = (int)v;
            else if (qw_eq(key, kl, "tokenizer.ggml.bos_token_id")) bos_id = (int)v;
            else if (qw_ends(key, kl, ".attention.layer_norm_rms_epsilon")) m->eps = (float)v;
            else if (qw_ends(key, kl, ".context_length")) m->train_ctx = (int)v;
            continue;
        }
        qw_skip(&r, t);
    }
    if (r.bad) { qw_copy(err, es, "This GGUF file looks damaged (cut short?)"); return 0; }
    if (!m->arch) { qw_copy(err, es, "This GGUF file doesn't say what kind of model it is"); return 0; }
    if (!m->n_layer || !m->dim || !m->n_head || !m->ffn || m->n_layer > 256) { qw_copy(err, es, "This model is missing its sizes"); return 0; }
    if (!m->n_kv) m->n_kv = m->n_head;
    m->hd = key_len ? key_len : m->dim / m->n_head;
    if (m->hd > 512 || m->hd % 2 || m->n_head % m->n_kv) { qw_copy(err, es, "This model has an odd attention shape"); return 0; }
    m->qdim = m->n_head * m->hd; m->kvdim = m->n_kv * m->hd;
    if (!tok_arr || !n_tok) { qw_copy(err, es, "This model has no tokenizer"); return 0; }
    if (m->spm) { if (!m->score_p || n_score != n_tok) { qw_copy(err, es, "This model's tokenizer has no scores"); return 0; } }
    else if (!merge_arr) { qw_copy(err, es, "This model's tokenizer has no merges"); return 0; }
    if (!merge_arr) n_merge = 0;

    int fail = 0;
    m->L = qw_alloc(sizeof(struct qw_layer) * (qu32)m->n_layer, &fail);
    if (fail) { qw_copy(err, es, "Not enough memory"); return 0; }

    /* tensor list */
    const qu8 *base = (const qu8 *)file;
    struct ti { const qu8 *name; qu32 nl; int type, ne0, ne1; qu64 off; };
    for (int pass = 0; pass < 1; pass++) {
        struct qw_rd r2 = r;
        const qu8 *info = r2.p;
        (void)info;
        /* first find where the data starts */
        for (qu64 i = 0; i < n_t && !r2.bad; i++) {
            const qu8 *s; qu32 l; qw_rstr(&r2, &s, &l);
            qu32 nd = qw_r32(&r2);
            if (nd > 4) { r2.bad = 1; break; }
            for (qu32 d = 0; d < nd; d++) qw_r64(&r2);
            qw_r32(&r2); qw_r64(&r2);
        }
        if (r2.bad) { qw_copy(err, es, "This GGUF file's tensor list is damaged"); return 0; }
        if (!align || (align & (align - 1))) align = 32;
        qu32 data_off = ((qu32)(r2.p - base) + align - 1) & ~(align - 1);
        for (qu64 i = 0; i < n_t; i++) {
            struct ti t;
            qw_rstr(&r, &t.name, &t.nl);
            qu32 nd = qw_r32(&r);
            qu64 ne[4] = { 1, 1, 1, 1 };
            for (qu32 d = 0; d < nd; d++) ne[d] = qw_r64(&r);
            t.type = (int)qw_r32(&r); t.off = qw_r64(&r);
            if (ne[2] != 1 || ne[3] != 1 || ne[0] > 0x7FFFFFFF || ne[1] > 0x7FFFFFFF) continue;
            t.ne0 = (int)ne[0]; t.ne1 = (int)ne[1];
            qu32 bytes = qw_tbytes(t.type, t.ne0, t.ne1);
            if (t.off > size || (qu64)data_off + t.off + bytes > size) { qw_fmt_err(err, es, "This GGUF file is cut short at ", t.name, t.nl); return 0; }
            const qu8 *p = base + data_off + (qu32)t.off;
            if (qw_eq(t.name, t.nl, "token_embd.weight")) qw_tensor_set(&m->embd, p, t.type, t.ne0, t.ne1);
            else if (qw_eq(t.name, t.nl, "output_norm.weight")) qw_tensor_set(&m->onorm, p, t.type, t.ne0, t.ne1);
            else if (qw_eq(t.name, t.nl, "output.weight")) qw_tensor_set(&m->out, p, t.type, t.ne0, t.ne1);
            else if (t.nl > 4 && t.name[0] == 'b' && t.name[1] == 'l' && t.name[2] == 'k' && t.name[3] == '.') {
                qu32 j = 4; int li = 0;
                while (j < t.nl && t.name[j] >= '0' && t.name[j] <= '9') li = li * 10 + (t.name[j++] - '0');
                if (j >= t.nl || t.name[j] != '.' || li >= m->n_layer) continue;
                const qu8 *rest = t.name + j + 1; qu32 rl = t.nl - j - 1;
                struct qw_layer *L = &m->L[li];
                qw_tensor *dst = 0;
                if (qw_eq(rest, rl, "attn_norm.weight")) dst = &L->an;
                else if (qw_eq(rest, rl, "attn_q.weight")) dst = &L->wq;
                else if (qw_eq(rest, rl, "attn_k.weight")) dst = &L->wk;
                else if (qw_eq(rest, rl, "attn_v.weight")) dst = &L->wv;
                else if (qw_eq(rest, rl, "attn_output.weight")) dst = &L->wo;
                else if (qw_eq(rest, rl, "attn_q.bias")) dst = &L->bq;
                else if (qw_eq(rest, rl, "attn_k.bias")) dst = &L->bk;
                else if (qw_eq(rest, rl, "attn_v.bias")) dst = &L->bv;
                else if (qw_eq(rest, rl, "attn_q_norm.weight")) dst = &L->qn;
                else if (qw_eq(rest, rl, "attn_k_norm.weight")) dst = &L->kn;
                else if (qw_eq(rest, rl, "ffn_norm.weight")) dst = &L->fn;
                else if (qw_eq(rest, rl, "post_attention_norm.weight")) dst = &L->pan;
                else if (qw_eq(rest, rl, "post_ffw_norm.weight")) dst = &L->pfn;
                else if (qw_eq(rest, rl, "ffn_gate.weight")) dst = &L->wg;
                else if (qw_eq(rest, rl, "ffn_up.weight")) dst = &L->wu;
                else if (qw_eq(rest, rl, "ffn_down.weight")) dst = &L->wd;
                if (dst) qw_tensor_set(dst, p, t.type, t.ne0, t.ne1);
            }
            m->n_params_m += (qu32)(((qu64)t.ne0 * (qu64)t.ne1) >> 10);
        }
    }
    m->n_params_m = m->n_params_m / 1000 * 1024 / 1000;       /* units of 1024 -> about, in millions */
    m->vocab = m->embd.ne1;
    if (!qw_need(&m->embd, m->dim, m->embd.ne1, "token_embd", err, es)) return 0;
    if (!qw_need(&m->onorm, m->dim, 1, "output_norm", err, es)) return 0;
    if (!m->out.p) m->out = m->embd;                          /* tied: the output uses the embedding table */
    if (!qw_need(&m->out, m->dim, m->vocab, "output", err, es)) return 0;
    for (int l = 0; l < m->n_layer; l++) {
        struct qw_layer *L = &m->L[l];
        if (!qw_need(&L->an, m->dim, 1, "attn_norm", err, es) || !qw_need(&L->wq, m->dim, m->qdim, "attn_q", err, es) ||
            !qw_need(&L->wk, m->dim, m->kvdim, "attn_k", err, es) || !qw_need(&L->wv, m->dim, m->kvdim, "attn_v", err, es) ||
            !qw_need(&L->wo, m->qdim, m->dim, "attn_output", err, es) || !qw_need(&L->fn, m->dim, 1, "ffn_norm", err, es) ||
            !qw_need(&L->wg, m->dim, m->ffn, "ffn_gate", err, es) || !qw_need(&L->wu, m->dim, m->ffn, "ffn_up", err, es) ||
            !qw_need(&L->wd, m->ffn, m->dim, "ffn_down", err, es)) return 0;
        if (L->bq.p && !qw_need(&L->bq, m->qdim, 1, "attn_q.bias", err, es)) return 0;
        if (L->bk.p && !qw_need(&L->bk, m->kvdim, 1, "attn_k.bias", err, es)) return 0;
        if (L->bv.p && !qw_need(&L->bv, m->kvdim, 1, "attn_v.bias", err, es)) return 0;
        if (L->qn.p && !qw_need(&L->qn, m->hd, 1, "attn_q_norm", err, es)) return 0;
        if (L->kn.p && !qw_need(&L->kn, m->hd, 1, "attn_k_norm", err, es)) return 0;
        if (m->arch == QW_GEMMA3 && (!qw_need(&L->pan, m->dim, 1, "post_attention_norm", err, es) ||
                !qw_need(&L->pfn, m->dim, 1, "post_ffw_norm", err, es) || L->pan.type != GT_F32 || L->pfn.type != GT_F32)) {
            if (!err[0]) qw_copy(err, es, "Norm weights must be F32");
            return 0;
        }
        if (L->an.type != GT_F32 || L->fn.type != GT_F32 || (L->bq.p && L->bq.type != GT_F32)) { qw_copy(err, es, "Norm weights must be F32"); return 0; }
    }
    if (m->onorm.type != GT_F32) { qw_copy(err, es, "Norm weights must be F32"); return 0; }

    /* the tokenizer */
    if (n_tok != (qu32)m->vocab) { qw_copy(err, es, "The tokenizer and the model disagree on the vocabulary"); return 0; }
    m->ts = qw_alloc(sizeof(qu8 *) * n_tok, &fail); m->tl = qw_alloc(4 * n_tok, &fail);
    m->ms = qw_alloc(sizeof(qu8 *) * n_merge, &fail); m->ml = qw_alloc(4 * n_merge, &fail);
    m->vh_mask = 1; while (m->vh_mask < n_tok * 2) m->vh_mask <<= 1;
    m->mh_mask = 1; while (m->mh_mask < n_merge * 2) m->mh_mask <<= 1;
    m->vh = qw_alloc(4 * m->vh_mask, &fail); m->mh = qw_alloc(4 * m->mh_mask, &fail);
    m->vh_mask--; m->mh_mask--;
    if (fail) { qw_copy(err, es, "Not enough memory for the tokenizer"); return 0; }
    struct qw_rd tr = { tok_arr, (const qu8 *)file + size, 0 };
    for (qu32 i = 0; i < n_tok; i++) {
        qw_rstr(&tr, &m->ts[i], &m->tl[i]);
        qu32 h = qw_hash(m->ts[i], m->tl[i], 2166136261u) & m->vh_mask;
        while (m->vh[h]) h = (h + 1) & m->vh_mask;
        m->vh[h] = (qi32)i + 1;
    }
    struct qw_rd mr = { merge_arr ? merge_arr : (const qu8 *)file, (const qu8 *)file + size, 0 };
    m->n_merge = (int)n_merge;
    for (qu32 i = 0; i < n_merge; i++) {
        qw_rstr(&mr, &m->ms[i], &m->ml[i]);
        qu32 h = qw_hash(m->ms[i], m->ml[i], 2166136261u) & m->mh_mask;
        while (m->mh[h]) h = (h + 1) & m->mh_mask;
        m->mh[h] = (qi32)i + 1;
    }
    {
        int n = 0;
        for (int b = 0; b < 256; b++) {
            int keep = (b >= 33 && b <= 126) || (b >= 161 && b <= 172) || (b >= 174 && b <= 255);
            m->b2u[b] = (qu16)(keep ? b : 256 + n++);
        }
        for (int b = 0; b < 256; b++) m->u2b[m->b2u[b]] = (qu8)b;
    }
#define QW_ID(str) qw_vocab_id(m, (const qu8 *)(str), (qu32)qw_strlen(str))
    if (m->spm) m->nl = QW_ID("\n");
    else { qu8 nlc[2]; int l = qw_put_char(nlc, m->b2u['\n']); m->nl = qw_vocab_id(m, nlc, (qu32)l); }
    if (m->arch == QW_GEMMA3) {
        m->tmpl = QW_GEMMA; m->bos = bos_id >= 0 ? bos_id : QW_ID("<bos>");
        m->im_start = QW_ID("<start_of_turn>"); m->im_end = QW_ID("<end_of_turn>"); m->eot = QW_ID("<eos>");
        if (!m->window) m->window = 512;
    } else if (QW_ID("<|im_start|>") >= 0) {
        m->tmpl = QW_CHATML;
        m->im_start = QW_ID("<|im_start|>"); m->im_end = QW_ID("<|im_end|>"); m->eot = QW_ID("<|endoftext|>");
    } else if (QW_ID("<|start_header_id|>") >= 0) {
        m->tmpl = QW_LLAMA3; m->bos = QW_ID("<|begin_of_text|>");
        m->head_start = QW_ID("<|start_header_id|>"); m->head_end = QW_ID("<|end_header_id|>");
        m->im_start = m->head_start; m->im_end = QW_ID("<|eot_id|>"); m->eot = QW_ID("<|end_of_text|>");
        if (m->head_end < 0) m->im_end = -1;
    }
    if (m->im_start < 0 || m->im_end < 0 || m->nl < 0) { qw_copy(err, es, "This model's way of chatting isn't supported yet (ChatML, Llama 3 and Gemma are)"); return 0; }
#undef QW_ID

    /* the working memory */
    if (ctx < 64) ctx = 64;
    if (m->train_ctx && ctx > m->train_ctx) ctx = m->train_ctx;
    m->ctx = ctx;
    int big = m->dim; if (m->qdim > big) big = m->qdim; if (m->ffn > big) big = m->ffn;
    m->f16 = qw_alloc(65536 * 4, &fail);
    m->x = qw_alloc(4 * (qu32)m->dim, &fail); m->xb = qw_alloc(4 * (qu32)big, &fail); m->xb2 = qw_alloc(4 * (qu32)m->dim, &fail);
    m->hb = qw_alloc(4 * (qu32)m->ffn, &fail); m->invl = qw_alloc(4 * (qu32)m->hd, &fail); m->hb2 = qw_alloc(4 * (qu32)m->ffn, &fail);
    m->q = qw_alloc(4 * (qu32)m->qdim, &fail);
    m->att = qw_alloc(4 * (qu32)ctx, &fail);
    m->logits = qw_alloc(4 * (qu32)m->vocab, &fail);
    m->cand = qw_alloc(4 * 1024, &fail);
    m->invf = qw_alloc(4 * (qu32)m->hd, &fail); m->cosv = qw_alloc(4 * (qu32)m->hd, &fail); m->sinv = qw_alloc(4 * (qu32)m->hd, &fail);
    m->qx = qw_alloc((qu32)big + 64, &fail); m->qd = qw_alloc(4 * ((qu32)big / 32 + 2), &fail);
    m->qsum = qw_alloc(4 * ((qu32)big / 32 + 2), &fail);
    if (fail) { qw_copy(err, es, "Not enough memory"); return 0; }
    qu32 kv = 4u * (qu32)m->n_layer * (qu32)ctx * (qu32)m->kvdim;
    m->kc = QW_ALLOC(kv); m->vc = m->kc ? QW_ALLOC(kv) : 0;
    if (!m->kc || !m->vc) { qw_copy(err, es, "Not enough memory for the conversation (try a shorter one)"); return 0; }
    for (qu32 h = 0; h < 65536; h++) {
        qu32 s = (h & 0x8000) << 16, e = (h >> 10) & 31, f = h & 1023, bits;
        if (e == 0) {
            if (!f) bits = s;
            else { e = 113; while (!(f & 1024)) { f <<= 1; e--; } f &= 1023; bits = s | e << 23 | f << 13; }
        } else if (e == 31) bits = s | 0x7F800000 | f << 13;
        else bits = s | (e + 112) << 23 | f << 13;
        union { qu32 u; float f; } c; c.u = bits; m->f16[h] = c.f;
    }
    double lb = qw_dlog(m->rope_base);
    for (int i = 0; i < m->hd / 2; i++) m->invf[i] = (float)qw_dexp(-lb * (2.0 * i / m->hd));
    lb = qw_dlog(m->rope_local);
    for (int i = 0; i < m->hd / 2; i++) m->invl[i] = (float)qw_dexp(-lb * (2.0 * i / m->hd));
    m->temp = 0.7f; m->top_p = 0.8f; m->rep_pen = 1.05f; m->max_gen = 1024;
    m->rng = 0x9E3779B9u;
    return 1;
}

/* ---------------------------------------------------------------- the network */

static float qw_h2f(const struct qw *m, const qu8 *p) { return m->f16[p[0] | p[1] << 8]; }

static int qw_quantized(const qw_tensor *w) { int a, b; return qw_block(w->type, &a, &b); }

static void qw_quant(struct qw *m, const float *x, int n) {
    for (int b = 0; b < n / 32; b++) {
        float amax = 0;
        for (int i = 0; i < 32; i++) { float a = x[b * 32 + i]; if (a < 0) a = -a; if (a > amax) amax = a; }
        float d = amax / 127.0f, id = d ? 1.0f / d : 0;
        m->qd[b] = d;
        int sum = 0;
        for (int i = 0; i < 32; i++) {
            float v = x[b * 32 + i] * id;
            qi8 q = (qi8)(int)(v >= 0 ? v + 0.5f : v - 0.5f);
            m->qx[b * 32 + i] = q;
            sum += q;
        }
        m->qsum[b] = (float)sum;
    }
}

/* bit i of b -> bit 4 of byte i */
static qu64 qw_bits5(qu32 b) {
    qu64 x = b * 0x0101010101010101ull & 0x8040201008040201ull;
    return ((x + 0x7F7F7F7F7F7F7F7Full) >> 7 & 0x0101010101010101ull) << 4;
}

/* The other quantized types, 32 weights at a time (group g of a row, laid out
   as in llama.cpp): weight i = scale[i / 16] * q[i] + *off. */
static void qw_group(const struct qw *m, int type, const qu8 *row, int g, qi8 *q, float *scale, float *off) {
    if (type == GT_Q4_1 || type == GT_Q5_0 || type == GT_Q5_1) {
        const qu8 *p = row + (qu32)g * (type == GT_Q4_1 ? 20u : type == GT_Q5_0 ? 22u : 24u);
        float d = qw_h2f(m, p);
        float min = type == GT_Q5_0 ? 0 : qw_h2f(m, p + 2);
        const qu8 *a = p + (type == GT_Q5_0 ? 2 : 4);
        qu64 lo, hi = 0;                                   /* 16 bytes of nibbles, eight at a time */
        qu32 high = 0;
        if (type != GT_Q4_1) { high = a[0] | a[1] << 8 | a[2] << 16 | (qu32)a[3] << 24; a += 4; }
        for (int half = 0; half < 2; half++) {
            __builtin_memcpy(&lo, a + half * 8, 8);
            hi = lo >> 4 & 0x0F0F0F0F0F0F0F0Full; lo &= 0x0F0F0F0F0F0F0F0Full;
            lo |= qw_bits5(high >> (half * 8) & 255); hi |= qw_bits5(high >> (16 + half * 8) & 255);
            __builtin_memcpy(q + half * 8, &lo, 8); __builtin_memcpy(q + 16 + half * 8, &hi, 8);
        }
        if (type == GT_Q5_0) min = -16.0f * d;              /* Q5_0 counts from -16 */
        scale[0] = scale[1] = d; *off = min;
    } else if (type == GT_Q4_K || type == GT_Q5_K) {
        const qu8 *p = row + (qu32)(g / 8) * (type == GT_Q4_K ? 144u : 176u);
        const qu8 *sc = p + 4, *qh = p + 16, *a = p + (type == GT_Q4_K ? 16 : 48) + (g % 8 / 2) * 32;
        int k = g % 8, shift = (k & 1) * 4, s, mn;               /* k: which scale and minimum */
        if (k < 4) { s = sc[k] & 63; mn = sc[k + 4] & 63; }
        else { s = (sc[k + 4] & 15) | ((sc[k - 4] >> 6) << 4); mn = (sc[k + 4] >> 4) | ((sc[k] >> 6) << 4); }
        if (type == GT_Q4_K) for (int l = 0; l < 32; l++) q[l] = (qi8)(a[l] >> shift & 15);
        else for (int l = 0; l < 32; l++) q[l] = (qi8)((a[l] >> shift & 15) | ((qh[l] >> k & 1) << 4));
        scale[0] = scale[1] = qw_h2f(m, p) * (float)s;
        *off = -qw_h2f(m, p + 2) * (float)mn;
    } else {                                                        /* Q6_K */
        const qu8 *p = row + (qu32)(g / 8) * 210u;
        int n = g % 8 / 4, part = g % 4;
        const qu8 *a = p + n * 64 + (part & 1) * 32, *qh = p + 128 + n * 32;
        const qi8 *sc = (const qi8 *)(p + 192) + n * 8 + part * 2;
        float d = qw_h2f(m, p + 208);
        for (int l = 0; l < 32; l++)
            q[l] = (qi8)((int)((a[l] >> ((part >> 1) * 4) & 15) | ((qh[l] >> (part * 2) & 3) << 4)) - 32);
        scale[0] = d * (float)sc[0]; scale[1] = d * (float)sc[1]; *off = 0;
    }
}

/* y = W x. For quantized W, x must already be in qx/qd (qw_quant). */
static void qw_mv(struct qw *m, const qw_tensor *w, const float *x, float *y) {
    int n = w->ne0, rows = w->ne1;
    if (w->type == GT_Q8_0) {
        int nb = n / 32;
        const qu8 *p = w->p;
        for (int r = 0; r < rows; r++) {
            float s = 0;
            for (int b = 0; b < nb; b++, p += 34) {
                const qi8 *a = (const qi8 *)(p + 2), *c = m->qx + b * 32;
                int is = 0;
                for (int j = 0; j < 32; j++) is += a[j] * c[j];
                s += qw_h2f(m, p) * m->qd[b] * (float)is;
            }
            y[r] = s;
        }
    } else if (w->type == GT_Q4_0) {
        int nb = n / 32;
        const qu8 *p = w->p;
        for (int r = 0; r < rows; r++) {
            float s = 0;
            for (int b = 0; b < nb; b++, p += 18) {
                const qu8 *a = p + 2; const qi8 *c = m->qx + b * 32;
                int is = 0;
                for (int j = 0; j < 16; j++) is += ((a[j] & 15) - 8) * c[j] + ((a[j] >> 4) - 8) * c[j + 16];
                s += qw_h2f(m, p) * m->qd[b] * (float)is;
            }
            y[r] = s;
        }
    } else if (qw_quantized(w)) {
        int bw = 32, bs = 0, nb = n / 32;
        qw_block(w->type, &bw, &bs);
        qu32 stride = (qu32)(n / bw) * (qu32)bs;
        const qu8 *row = w->p;
        for (int r = 0; r < rows; r++, row += stride) {
            float s = 0;
            for (int b = 0; b < nb; b++) {
                qi8 q[32]; float sc[2], off;
                qw_group(m, w->type, row, b, q, sc, &off);
                const qi8 *c = m->qx + b * 32;
                int i0 = 0, i1 = 0;
                for (int j = 0; j < 16; j++) i0 += q[j] * c[j];
                for (int j = 16; j < 32; j++) i1 += q[j] * c[j];
                s += m->qd[b] * (sc[0] * (float)i0 + sc[1] * (float)i1 + off * m->qsum[b]);
            }
            y[r] = s;
        }
    } else if (w->type == GT_F16) {
        const qu8 *p = w->p;
        for (int r = 0; r < rows; r++) {
            float s = 0;
            for (int j = 0; j < n; j++, p += 2) s += qw_h2f(m, p) * x[j];
            y[r] = s;
        }
    } else {
        const float *p = (const float *)w->p;
        for (int r = 0; r < rows; r++) {
            float s = 0;
            for (int j = 0; j < n; j++) s += p[j] * x[j];
            p += n;
            y[r] = s;
        }
    }
}

static void qw_row(const struct qw *m, const qw_tensor *w, int r, float *out) {
    int n = w->ne0;
    if (w->type == GT_Q8_0) {
        const qu8 *p = w->p + (qu32)r * (qu32)(n / 32) * 34;
        for (int b = 0; b < n / 32; b++, p += 34) { float d = qw_h2f(m, p); for (int j = 0; j < 32; j++) out[b * 32 + j] = d * (qi8)p[2 + j]; }
    } else if (w->type == GT_Q4_0) {
        const qu8 *p = w->p + (qu32)r * (qu32)(n / 32) * 18;
        for (int b = 0; b < n / 32; b++, p += 18) {
            float d = qw_h2f(m, p);
            for (int j = 0; j < 16; j++) { out[b * 32 + j] = d * ((p[2 + j] & 15) - 8); out[b * 32 + j + 16] = d * ((p[2 + j] >> 4) - 8); }
        }
    } else if (qw_quantized(w)) {
        int bw = 32, bs = 0;
        qw_block(w->type, &bw, &bs);
        const qu8 *row = w->p + (qu32)r * (qu32)(n / bw) * (qu32)bs;
        for (int b = 0; b < n / 32; b++) {
            qi8 q[32]; float sc[2], off;
            qw_group(m, w->type, row, b, q, sc, &off);
            for (int j = 0; j < 32; j++) out[b * 32 + j] = sc[j / 16] * q[j] + off;
        }
    } else if (w->type == GT_F16) {
        const qu8 *p = w->p + (qu32)r * (qu32)n * 2;
        for (int j = 0; j < n; j++) out[j] = qw_h2f(m, p + 2 * j);
    } else {
        const float *p = (const float *)w->p + (qu32)r * (qu32)n;
        for (int j = 0; j < n; j++) out[j] = p[j];
    }
}


static void qw_rmsnorm(float *o, const float *x, const float *w, int n, float eps) {
    float ss = 0;
    for (int i = 0; i < n; i++) ss += x[i] * x[i];
    float s = 1.0f / qw_sqrtf(ss / n + eps);
    for (int i = 0; i < n; i++) o[i] = x[i] * s * w[i];
}

static void qw_add_bias(float *y, const qw_tensor *b, int n) {
    if (!b->p) return;
    const float *p = (const float *)b->p;
    for (int i = 0; i < n; i++) y[i] += p[i];
}

static void qw_rope(const struct qw *m, float *v, int heads) {
    int h2 = m->hd / 2;
    /* Llama files rotate neighbouring pairs; Qwen and Gemma rotate the two halves */
    int step = m->arch == QW_LLAMA ? 2 : 1, gap = m->arch == QW_LLAMA ? 1 : h2;
    for (int h = 0; h < heads; h++) {
        float *p = v + h * m->hd;
        for (int i = 0; i < h2; i++) {
            float a = p[i * step], b = p[i * step + gap], c = m->cosv[i], s = m->sinv[i];
            p[i * step] = a * c - b * s;
            p[i * step + gap] = a * s + b * c;
        }
    }
}
static void qw_angles(struct qw *m, const float *invf) {
    for (int i = 0; i < m->hd / 2; i++) qw_sincos((double)m->pos * invf[i], &m->sinv[i], &m->cosv[i]);
}

/* start the network on one token at position m->pos */
void qw_feed(struct qw *m, int tok, int want_logits) {
    if (tok < 0 || tok >= m->vocab) tok = m->nl;
    qw_row(m, &m->embd, tok, m->x);
    m->layer = 0; m->want_logits = want_logits; m->cur = tok;
    if (m->arch == QW_GEMMA3) {                              /* Gemma scales its embeddings up */
        float k = qw_sqrtf((float)m->dim);
        for (int i = 0; i < m->dim; i++) m->x[i] *= k;
    } else qw_angles(m, m->invf);
}

/* one layer (or the final output); returns 1 when the token is done */
int qw_step(struct qw *m) {
    int l = m->layer;
    if (l == m->n_layer) {
        if (m->want_logits) {
            qw_rmsnorm(m->xb, m->x, (const float *)m->onorm.p, m->dim, m->eps);
            if (qw_quantized(&m->out)) qw_quant(m, m->xb, m->dim);
            qw_mv(m, &m->out, m->xb, m->logits);
        }
        m->pos++;
        return 1;
    }
    struct qw_layer *L = &m->L[l];
    int dim = m->dim, kvd = m->kvdim, hd = m->hd;
    float *kc = m->kc + ((qu32)l * (qu32)m->ctx + (qu32)m->pos) * (qu32)kvd;
    float *vc = m->vc + ((qu32)l * (qu32)m->ctx + (qu32)m->pos) * (qu32)kvd;

    qw_rmsnorm(m->xb, m->x, (const float *)L->an.p, dim, m->eps);
    qw_quant(m, m->xb, dim);
    qw_mv(m, &L->wq, m->xb, m->q); qw_add_bias(m->q, &L->bq, m->qdim);
    qw_mv(m, &L->wk, m->xb, kc);   qw_add_bias(kc, &L->bk, kvd);
    qw_mv(m, &L->wv, m->xb, vc);   qw_add_bias(vc, &L->bv, kvd);
    if (L->qn.p) for (int h = 0; h < m->n_head; h++) qw_rmsnorm(m->q + h * hd, m->q + h * hd, (const float *)L->qn.p, hd, m->eps);
    if (L->kn.p) for (int h = 0; h < m->n_kv; h++) qw_rmsnorm(kc + h * hd, kc + h * hd, (const float *)L->kn.p, hd, m->eps);
    int first = 0;                                           /* the oldest token this layer looks at */
    if (m->arch == QW_GEMMA3) {                              /* every sixth layer sees everything */
        int local = l % 6 != 5;
        qw_angles(m, local ? m->invl : m->invf);
        if (local && m->pos >= m->window) first = m->pos - m->window + 1;
    }
    qw_rope(m, m->q, m->n_head);
    qw_rope(m, kc, m->n_kv);

    float scale = 1.0f / qw_sqrtf((float)hd);
    int group = m->n_head / m->n_kv;
    const float *kbase = m->kc + (qu32)l * (qu32)m->ctx * (qu32)kvd;
    const float *vbase = m->vc + (qu32)l * (qu32)m->ctx * (qu32)kvd;
    for (int h = 0; h < m->n_head; h++) {
        const float *qh = m->q + h * hd;
        int kvh = h / group;
        float mx = -1e30f;
        for (int t = first; t <= m->pos; t++) {
            const float *k = kbase + (qu32)t * (qu32)kvd + kvh * hd;
            float s = 0;
            for (int i = 0; i < hd; i++) s += qh[i] * k[i];
            s *= scale;
            m->att[t] = s;
            if (s > mx) mx = s;
        }
        float sum = 0;
        for (int t = first; t <= m->pos; t++) { m->att[t] = qw_expf(m->att[t] - mx); sum += m->att[t]; }
        float inv = 1.0f / sum;
        float *o = m->xb + h * hd;
        for (int i = 0; i < hd; i++) o[i] = 0;
        for (int t = first; t <= m->pos; t++) {
            const float *v = vbase + (qu32)t * (qu32)kvd + kvh * hd;
            float a = m->att[t] * inv;
            for (int i = 0; i < hd; i++) o[i] += a * v[i];
        }
    }
    if (qw_quantized(&L->wo)) qw_quant(m, m->xb, m->qdim);
    qw_mv(m, &L->wo, m->xb, m->xb2);
    if (L->pan.p) qw_rmsnorm(m->xb2, m->xb2, (const float *)L->pan.p, dim, m->eps);
    for (int i = 0; i < dim; i++) m->x[i] += m->xb2[i];

    qw_rmsnorm(m->xb, m->x, (const float *)L->fn.p, dim, m->eps);
    qw_quant(m, m->xb, dim);
    qw_mv(m, &L->wg, m->xb, m->hb);
    qw_mv(m, &L->wu, m->xb, m->hb2);
    int gelu = m->arch == QW_GEMMA3;                         /* Gemma: GELU; the others: SiLU */
    for (int i = 0; i < m->ffn; i++) {
        float g = m->hb[i], z = gelu ? 1.5957691f * (g + 0.044715f * g * g * g) : g;
        m->hb[i] = g / (1.0f + qw_expf(-z)) * m->hb2[i];
    }
    if (qw_quantized(&L->wd)) qw_quant(m, m->hb, m->ffn);
    qw_mv(m, &L->wd, m->hb, m->xb2);
    if (L->pfn.p) qw_rmsnorm(m->xb2, m->xb2, (const float *)L->pfn.p, dim, m->eps);
    for (int i = 0; i < dim; i++) m->x[i] += m->xb2[i];
    m->layer++;
    return 0;
}

/* ---------------------------------------------------------------- sampling */

static qu32 qw_rand(struct qw *m) { qu32 x = m->rng; x ^= x << 13; x ^= x >> 17; x ^= x << 5; return m->rng = x; }
static float qw_randf(struct qw *m) { return (qw_rand(m) >> 8) * (1.0f / 16777216.0f); }

void qw_seed(struct qw *m, qu32 seed) { m->rng = seed ? seed : 0x9E3779B9u; for (int i = 0; i < 8; i++) qw_rand(m); }

int qw_sample(struct qw *m) {
    float *lg = m->logits;
    int n = m->vocab;
    for (int i = 0; i < m->n_recent; i++) {
        int t = m->recent[i];
        int seen = 0;
        for (int j = 0; j < i; j++) if (m->recent[j] == t) seen = 1;
        if (seen) continue;
        lg[t] = lg[t] > 0 ? lg[t] / m->rep_pen : lg[t] * m->rep_pen;
    }
    int best = 0;
    for (int i = 1; i < n; i++) if (lg[i] > lg[best]) best = i;
    if (m->temp <= 0.01f) return best;
    float mx = lg[best], it = 1.0f / m->temp;
    /* candidates: anything within reach of the best (exp(-12) is tiny) */
    int nc = 0;
    float cut = mx - 12.0f * m->temp;
    for (int i = 0; i < n && nc < 1024; i++) if (lg[i] >= cut) m->cand[nc++] = i;
    for (int i = 1; i < nc; i++) {                                  /* by logit, highest first */
        int c = m->cand[i], j = i - 1;
        while (j >= 0 && lg[m->cand[j]] < lg[c]) { m->cand[j + 1] = m->cand[j]; j--; }
        m->cand[j + 1] = c;
    }
    float total = 0;
    for (int i = 0; i < nc; i++) total += qw_expf((lg[m->cand[i]] - mx) * it);
    float acc = 0; int keep = nc;
    for (int i = 0; i < nc; i++) {
        acc += qw_expf((lg[m->cand[i]] - mx) * it);
        if (acc >= m->top_p * total) { keep = i + 1; break; }
    }
    float r = qw_randf(m) * acc, s = 0;
    for (int i = 0; i < keep; i++) {
        s += qw_expf((lg[m->cand[i]] - mx) * it);
        if (s >= r) return m->cand[i];
    }
    return m->cand[keep - 1];
}

/* ---------------------------------------------------------------- the chat */

static void qw_q(struct qw *m, int t) { if (m->qn < QW_QUEUE) m->queue[m->qn++] = t; }
static void qw_qtext(struct qw *m, const char *s) { m->qn += qw_encode(m, s, m->queue + m->qn, QW_QUEUE - m->qn); }

static int qw_has(const char *name, const char *word) {        /* word in name, ignoring case */
    for (; *name; name++) {
        int i = 0;
        while (word[i] && qw_lower((qu8)name[i]) == (qu8)word[i]) i++;
        if (!word[i]) return 1;
    }
    return 0;
}
/* what to call the model, and what to tell it about itself */
const char *qw_family(const struct qw *m) {
    if (m->arch == QW_GEMMA3) return "gemma";
    if (m->arch == QW_QWEN2 || m->arch == QW_QWEN3) return "qwen";
    return qw_has(m->name, "smollm") ? "smollm" : "llama";
}
const char *qw_system(const struct qw *m) {
    if (m->arch == QW_GEMMA3) return "";
    if (m->arch == QW_QWEN2 || m->arch == QW_QWEN3) return "You are Qwen, created by Alibaba Cloud. You are a helpful assistant.";
    if (qw_has(m->name, "smollm")) return "You are a helpful AI assistant named SmolLM, trained by Hugging Face";
    return "You are a helpful assistant.";
}

/* the start and the end of one message */
static void qw_open(struct qw *m, const char *role) {
    if (m->tmpl == QW_LLAMA3) { qw_q(m, m->head_start); qw_qtext(m, role); qw_q(m, m->head_end); qw_q(m, m->nl); qw_q(m, m->nl); return; }
    qw_q(m, m->im_start);
    qw_qtext(m, m->tmpl == QW_GEMMA && role[0] == 'a' ? "model" : role);
    qw_q(m, m->nl);
}
static void qw_close(struct qw *m) { qw_q(m, m->im_end); if (m->tmpl != QW_LLAMA3) qw_q(m, m->nl); }

/* forget the conversation and start a new one */
void qw_chat_reset(struct qw *m, const char *system) {
    m->pos = 0; m->qn = m->qi = 0; m->inflight = m->have_logits = m->pending_end = 0; m->n_recent = 0;
    m->sys_first[0] = 0;
    if (m->bos >= 0) qw_q(m, m->bos);
    if (system && system[0]) {
        if (m->tmpl == QW_GEMMA) qw_copy(m->sys_first, sizeof m->sys_first, system);
        else { qw_open(m, "system"); qw_qtext(m, system); qw_close(m); }
    }
}

/* the user says something; the reply follows from qw_chat_work */
void qw_chat_user(struct qw *m, const char *text) {
    if (m->qi >= m->qn) m->qn = m->qi = 0;
    if (m->pending_end) { qw_close(m); m->pending_end = 0; }
    qw_open(m, "user");
    if (m->sys_first[0]) { qw_qtext(m, m->sys_first); qw_qtext(m, "\n\n"); m->sys_first[0] = 0; }
    qw_qtext(m, text); qw_close(m);
    qw_open(m, "assistant");
    m->n_gen = 0; m->have_logits = 0;
}

/* stop the reply early */
void qw_chat_stop(struct qw *m) {
    if (m->inflight) { while (!qw_step(m)) { } m->inflight = 0; }
    m->qi = m->qn; m->have_logits = 0; m->pending_end = 1;
}

/* tokens still to read before the reply starts */
int qw_chat_pending(const struct qw *m) { return m->qn - m->qi; }

int qw_chat_work(struct qw *m, char *out, int size) {
    out[0] = 0;
    if (m->inflight) {
        if (qw_step(m)) { m->inflight = 0; if (m->qi >= m->qn && m->want_logits) m->have_logits = 1; }
        return QW_BUSY;
    }
    if (m->qi < m->qn) {
        if (m->pos >= m->ctx) return QW_FULL;
        int t = m->queue[m->qi++];
        qw_feed(m, t, m->qi == m->qn);
        m->inflight = 1;
        return QW_BUSY;
    }
    if (m->have_logits) {
        m->have_logits = 0;
        int t = qw_sample(m);
        if (t == m->im_end || t == m->eot || m->n_gen >= m->max_gen) { m->pending_end = 1; return QW_DONE; }
        qw_decode(m, t, out, size);
        m->n_gen++;
        if (m->n_recent < QW_RECENT) m->recent[m->n_recent++] = t;
        else { for (int i = 1; i < QW_RECENT; i++) m->recent[i - 1] = m->recent[i]; m->recent[QW_RECENT - 1] = t; }
        if (m->pos >= m->ctx) { m->pending_end = 1; return out[0] ? QW_TEXT : QW_FULL; }
        qw_feed(m, t, 1);
        m->inflight = 1;
        return QW_TEXT;
    }
    return QW_IDLE;
}

/* ---------------------------------------------------------------- text for simple screens */

/* UTF-8 -> plain ASCII for screens with only an ASCII font: curly quotes,
   dashes and the like become their plain forms, other characters "?".
   Keeps a partial character between calls in *state. */
struct qw_ascii { qu32 cp; int left; };
int qw_to_ascii(struct qw_ascii *st, const char *in, char *out, int size) {
    int n = 0;
    for (const qu8 *p = (const qu8 *)in; *p && n < size - 4; p++) {
        qu8 c = *p;
        if (st->left) {
            if ((c & 0xC0) == 0x80) { st->cp = st->cp << 6 | (c & 63); if (--st->left) continue; }
            else { st->left = 0; out[n++] = '?'; }
            if (!st->left) {
                qu32 cp = st->cp; const char *r = "?";
                if (cp == 0x2018 || cp == 0x2019 || cp == 0x2032) r = "'";
                else if (cp == 0x201C || cp == 0x201D) r = "\"";
                else if (cp == 0x2013 || cp == 0x2014 || cp == 0x2212) r = "-";
                else if (cp == 0x2026) r = "...";
                else if (cp == 0xA0 || cp == 0x2009 || cp == 0x202F) r = " ";
                else if (cp == 0x2022 || cp == 0xB7) r = "*";
                else if (cp == 0xD7) r = "x";
                else if (cp == 0xB0) r = " degrees";
                else if (cp == 0x2192) r = "->";
                else if (cp >= 0xC0 && cp <= 0xC5) r = "A"; else if (cp >= 0xE0 && cp <= 0xE5) r = "a";
                else if (cp >= 0xC8 && cp <= 0xCB) r = "E"; else if (cp >= 0xE8 && cp <= 0xEB) r = "e";
                else if (cp >= 0xCC && cp <= 0xCF) r = "I"; else if (cp >= 0xEC && cp <= 0xEF) r = "i";
                else if (cp >= 0xD2 && cp <= 0xD6) r = "O"; else if (cp >= 0xF2 && cp <= 0xF6) r = "o";
                else if (cp >= 0xD9 && cp <= 0xDC) r = "U"; else if (cp >= 0xF9 && cp <= 0xFC) r = "u";
                else if (cp == 0xC7) r = "C"; else if (cp == 0xE7) r = "c"; else if (cp == 0xD1) r = "N"; else if (cp == 0xF1) r = "n";
                else if (cp == 0xDF) r = "ss";
                else if (cp >= 0x1F000) r = "";                       /* emoji: left out */
                else if (cp == 0xFE0F || cp == 0x200D) r = "";
                while (*r && n < size - 1) out[n++] = *r++;
            }
            continue;
        }
        if (c < 0x80) { if (c == '\t') c = ' '; if (c >= 32 || c == '\n') out[n++] = (char)c; }
        else if ((c & 0xE0) == 0xC0) { st->cp = c & 31; st->left = 1; }
        else if ((c & 0xF0) == 0xE0) { st->cp = c & 15; st->left = 2; }
        else if ((c & 0xF8) == 0xF0) { st->cp = c & 7; st->left = 3; }
        else out[n++] = '?';
    }
    out[n] = 0;
    return n;
}
