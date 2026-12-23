#include "papagaio.h"
#include <stdbool.h>
#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <limits.h>

/* Keep the core usable in ISO C11 without POSIX feature-test macros. */
static char *pap_strdup(const char *text)
{
    size_t size = strlen(text) + 1;
    char *copy = (char *)malloc(size);
    if (copy) memcpy(copy, text, size);
    return copy;
}

typedef struct { const char *ptr; size_t len; } StrView;
typedef struct { char *data; size_t len; size_t cap; } StrBuf;

typedef enum {
    TOK_LITERAL, TOK_VAR, TOK_BLOCK, TOK_WS,
    TOK_OPTIONS_OBSOLETE, TOK_OPTIONAL_LIT
} PapTokenType;

typedef enum {
    MOD_NONE, MOD_INT, MOD_FLOAT, MOD_NUMBER,
    MOD_UPPER, MOD_LOWER, MOD_CAPITALIZED,
    MOD_WORD, MOD_IDENTIFIER, MOD_HEX, MOD_PATH,
    MOD_BINARY, MOD_PERCENT, MOD_ALIASES,
    MOD_GROUP, MOD_STARTS, MOD_ENDS,
    MOD_PREFIX, MOD_SUFFIX, MOD_INFIX,
    MOD_INCLUDES, MOD_REPEAT, MOD_WHILE, MOD_UNTIL, MOD_BYTE, MOD_CUSTOM
} VarModifier;

/* Forward declaration for recursive sub-patterns */
typedef struct Pattern_s Pattern;

typedef struct {
    PapTokenType type;
    VarModifier modifier;
    StrView     value;
    StrView     var;
    StrView     open;
    StrView     close;

    char       *open_str;
    char       *close_str;
    unsigned    optional    : 1;
    unsigned    ws_consume  : 1; /* trailing sigil: eat whitespace after match */
    int         next_sig;
    unsigned    all_opt     : 1;
    char      **alts;
    int         alt_count;
    char       *literal_str;
    Pattern    *sub_pattern;      /* for optional/starts/ends/etc: recursive sub-pattern */
    Pattern   **alt_patterns;     /* for aliases: one sub-pattern per alternative */
    int         alt_pattern_count;
    char       *custom_mod_name;  /* for MOD_CUSTOM: name of registered modifier */
} PapToken;

typedef struct {
    char sigil[16];
    char open[16];
    char close[16];
    char optional[16]; 
    const char *pattern, *block, *changequote;
} Symbols;

struct Pattern_s { PapToken *t; int count; int cap; Symbols sym; };
typedef struct { StrView name; StrView value; char *owned; } Capture;

typedef struct {
    Capture    *cap;
    int         count;
    int         cap_size;
    int         start;
    int         end;
    const char *src;

    Papagaio *ctx;
} Match;

typedef struct { Pattern pattern; const char *replacement; } Rule;
typedef enum { SCOPE_AUTO, SCOPE_LOCAL, SCOPE_GLOBAL } ScopeMode;
typedef struct { char *m; char *r; ScopeMode scope_mode; bool is_variable; } PatternPair;

/* =========================================================================
 * Command Registration
 * ====================================================================== */

typedef struct {
    PapFinalizer fn;
    void        *userdata;
} RegisteredFinalizer;

typedef struct {
    char        *name;
    PapCommandHandler handler;
    void        *userdata;
    PapCommandMode mode;
} RegisteredCommand;

typedef struct {
    char *name;
    PapModifierHandler handler;
    void *userdata;
} RegisteredModifier;

/* Forward declarations */
typedef struct Scope {
    PatternPair *rules;
    int rule_count, rule_cap;
    struct Scope *parent;
} Scope;

struct Papagaio {
    RegisteredCommand  *commands;
    int                 cmd_count, cmd_cap;

    RegisteredModifier *modifiers;
    int                 mod_count, mod_cap;

    RegisteredFinalizer *finalizers;
    int                  fin_count, fin_cap;

    /* host arguments */
    int    argc;
    char **argv;

    /* preprocessor options */
    int    auto_export;

    /* patterns - persistent within one top-level call */
    Scope *global_scope;
    Scope *current_scope;
    int          depth;
    int          disable_sandbox;
    int          disable_patterns;
    int          list_depth;
    int          normalize_mode;
    int          strict_depth;
    char        *error_msg;

    /* original document for $document$original */
    char        *original_doc;
    size_t       original_len;

};

/* =========================================================================
 * Constants
 * ====================================================================== */

#define PAP_SIGIL    "$"
#define PAP_OPEN     "{"
#define PAP_CLOSE    "}"
#define PAP_PATTERN  "pattern"
#define PAP_BLOCK    "block"
#define PAP_OPTIONAL "optional"
#define PAP_CHANGEQUOTE "changequote"
#define PAP_ESC      '\x01'

/* =========================================================================
 * StrBuf
 * ====================================================================== */

static void sb_init(StrBuf *b)
{
    b->cap = 256; b->len = 0;
    b->data = (char *)malloc(b->cap);
    b->data[0] = '\0';
}
static void sb_grow(StrBuf *b, size_t n)
{
    size_t need = b->len + n + 1;
    if (need <= b->cap) return;
    size_t cap = b->cap;
    while (cap < need) cap <<= 1;
    b->data = (char *)realloc(b->data, cap);
    b->cap  = cap;
}
static void sb_append_n(StrBuf *b, const char *s, size_t n)
{
    if (!n) return;
    sb_grow(b, n);
    memcpy(b->data + b->len, s, n);
    b->len += n;
    b->data[b->len] = '\0';
}
static void sb_append_char(StrBuf *b, char c)
{
    sb_grow(b, 1);
    b->data[b->len++] = c;
    b->data[b->len]   = '\0';
}
static void sb_free(StrBuf *b)
{
    free(b->data); b->data = NULL; b->len = 0; b->cap = 0;
}

/* Record the first error of a top-level processing call. */
static void pap_set_error(Papagaio *ctx, const char *fmt, ...)
{
    if (!ctx || ctx->error_msg) return;
    va_list ap;
    va_start(ap, fmt);
    char buf[256];
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    ctx->error_msg = pap_strdup(buf);
}

/* =========================================================================
 * Utility
 * ====================================================================== */

static Symbols make_symbols(const char *sigil, const char *open, const char *close)
{
    Symbols s;
    memset(&s, 0, sizeof(s));
    if (sigil) { strncpy(s.sigil, sigil, 15); s.sigil[15] = '\0'; }
    if (open)  { strncpy(s.open,  open,  15); s.open[15]  = '\0'; }
    if (close) { strncpy(s.close, close, 15); s.close[15] = '\0'; }
    strcpy(s.optional, "?");
    s.pattern  = PAP_PATTERN;
    s.block    = PAP_BLOCK;
    s.changequote = PAP_CHANGEQUOTE;
    return s;
}

static StrView trim_sv(StrView v)
{
    size_t s = 0, e = v.len;
    while (s < v.len && isspace((unsigned char)v.ptr[s])) s++;
    while (e > s    && isspace((unsigned char)v.ptr[e-1])) e--;
    return (StrView){ v.ptr + s, e - s };
}

static int sv_eq(StrView a, StrView b)
{ return a.len == b.len && memcmp(a.ptr, b.ptr, a.len) == 0; }

static int sv_pfx(const char *s, StrView v)
{
    if (v.len == 0) return 0;
    for (size_t i = 0; i < v.len; i++) {
        if (s[i] == '\0' || s[i] != v.ptr[i]) return 0;
    }
    return 1;
}

static int str_pfx(const char *s, const char *p)
{
    if (!p || *p == '\0') return 0;
    while (*p) {
        if (*s == '\0' || *s != *p) return 0;
        s++; p++;
    }
    return 1;
}

static void skip_ws(const char *s, int *p)
{ while (isspace((unsigned char)s[*p])) (*p)++; }

/* =========================================================================
 * Pattern / Match cleanup
 * ====================================================================== */

static void free_pattern(Pattern *p)
{
    if (!p || !p->t) return;
    for (int i = 0; i < p->count; i++) {
        free(p->t[i].open_str);
        free(p->t[i].close_str);
        free(p->t[i].literal_str);
        free(p->t[i].custom_mod_name);

        if (p->t[i].alts) {
            for (int j = 0; j < p->t[i].alt_count; j++)
                free(p->t[i].alts[j]);
            free(p->t[i].alts);
        }
        if (p->t[i].sub_pattern) {
            free_pattern(p->t[i].sub_pattern);
            free(p->t[i].sub_pattern);
        }
        if (p->t[i].alt_patterns) {
            for (int j = 0; j < p->t[i].alt_pattern_count; j++) {
                if (p->t[i].alt_patterns[j]) {
                    free_pattern(p->t[i].alt_patterns[j]);
                    free(p->t[i].alt_patterns[j]);
                }
            }
            free(p->t[i].alt_patterns);
        }

    }
    free(p->t); p->t = NULL; p->count = 0; p->cap = 0;
}

static void free_match(Match *m)
{
    if (!m) return;
    if (m->cap) {
        for (int i = 0; i < m->count; i++)
            if (m->cap[i].owned) { free(m->cap[i].owned); m->cap[i].owned = NULL; }
        free(m->cap); m->cap = NULL;
    }

    m->count = 0; m->cap_size = 0;
}

static void ensure_cap(Match *m)
{
    if (m->count >= m->cap_size) {
        m->cap_size <<= 1;
        m->cap = (Capture *)realloc(m->cap, sizeof(Capture) * m->cap_size);
    }
}

static void free_pairs(PatternPair *p, int n)
{
    if (!p) return;
    for (int i = 0; i < n; i++) { free(p[i].m); free(p[i].r); }
    free(p);
}



/* =========================================================================
 * Unescape delimiter
 * ====================================================================== */

static int extract_block(const char *src, int pos,
                          StrView o, StrView c, StrView *out);

static char *unescape_delim(StrView v, size_t *out_len)
{
    StrBuf out; sb_init(&out);
    for (size_t i = 0; i < v.len; i++) {
        char c = v.ptr[i];
        if (c == '\\' && i + 1 < v.len) {
            char n = v.ptr[i+1];
            if (n == '{' || n == '}' || n == '[' || n == ']' || n == '(' || n == ')' || n == '\\') {
                sb_append_char(&out, n); i++; continue;
            }
        }
        sb_append_char(&out, c);
    }
    if (out_len) *out_len = out.len;
    return out.data;
}



/* =========================================================================
 * Block extraction
 * ====================================================================== */

static int extract_block(const char *src, int pos,
                          StrView o, StrView c, StrView *out)
{
    if (o.len == c.len && o.len > 0 && memcmp(o.ptr, c.ptr, o.len) == 0) {
        if (!sv_pfx(src + pos, o)) return pos;
        pos += (int)o.len;
        int start = pos;
        while (src[pos]) {
            if (sv_pfx(src + pos, c)) {
                out->ptr = src + start; out->len = (size_t)(pos - start);
                return pos + (int)c.len;
            }
            pos++;
        }
        out->ptr = src + start; out->len = strlen(src + start);
        return (int)strlen(src);
    }
    if (!sv_pfx(src + pos, o)) return pos;
    pos += (int)o.len;
    int start = pos, depth = 1;
    while (src[pos] && depth) {
        if      (sv_pfx(src + pos, o)) { depth++; pos += (int)o.len; }
        else if (sv_pfx(src + pos, c)) {
            if (!--depth) {
                out->ptr = src + start; out->len = (size_t)(pos - start);
                return pos + (int)c.len;
            }
            pos += (int)c.len;
        } else pos++;
    }
    out->ptr = src + start; out->len = strlen(src + start);
    return (int)strlen(src);
}



/* =========================================================================
 * Nested pattern / eval extraction
 * ====================================================================== */

static char *extract_nested(const char *src, const Symbols *sym,
                              PatternPair **out_pairs, int *out_count)
{
    if (out_pairs) *out_pairs = NULL;
    if (out_count) *out_count = 0;
    if (!src || !sym || !sym->pattern) return NULL;

    int collect = out_pairs && out_count;
    PatternPair *pairs = NULL;
    int pc = 0, pcap = 0;

    StrBuf out; sb_init(&out);
    size_t sl = strlen(sym->sigil), pl = strlen(sym->pattern);
    StrView o = { sym->open,  strlen(sym->open)  };
    StrView c = { sym->close, strlen(sym->close) };
    size_t len = strlen(src), i = 0;

    while (i < len) {
        size_t pattern_at = i;
        ScopeMode mode = SCOPE_AUTO;
        if (sl > 0 && i + sl < len && memcmp(src + i, sym->sigil, sl) == 0) {
            size_t qend = i + sl;
            while (qend < len && (isalnum((unsigned char)src[qend]) || src[qend] == '_')) qend++;
            size_t qlen = qend - (i + sl);
            if ((qlen == 6 && memcmp(src + i + sl, "global", 6) == 0) ||
                (qlen == 5 && memcmp(src + i + sl, "local", 5) == 0)) {
                if (qend + sl + pl <= len && memcmp(src + qend, sym->sigil, sl) == 0 &&
                    memcmp(src + qend + sl, sym->pattern, pl) == 0) {
                    mode = qlen == 6 ? SCOPE_GLOBAL : SCOPE_LOCAL;
                    pattern_at = qend;
                }
            }
        }

        if (sl > 0 && pattern_at + sl + pl <= len &&
            memcmp(src + pattern_at,      sym->sigil,   sl) == 0 &&
            memcmp(src + pattern_at + sl, sym->pattern, pl) == 0) {

            size_t j = pattern_at + sl + pl;
            while (j < len && isspace((unsigned char)src[j])) j++;

            if (j < len && sv_pfx(src + j, o)) {
                StrView mp;
                int next = extract_block(src, (int)j, o, c, &mp);
                size_t k = (size_t)next;
                while (k < len && isspace((unsigned char)src[k])) k++;

                if (k < len && sv_pfx(src + k, o)) {
                    StrView rp;
                    int end = extract_block(src, (int)k, o, c, &rp);
                    StrView mt = trim_sv(mp), rt = trim_sv(rp);

                    if (collect) {
                        if (pc >= pcap) {
                            pcap = pcap ? pcap * 2 : 8;
                            pairs = (PatternPair *)realloc(pairs, sizeof(PatternPair) * pcap);
                        }
                        pairs[pc].m = (char *)malloc(mt.len + 1);
                        pairs[pc].r = (char *)malloc(rt.len + 1);
                        if (pairs[pc].m && pairs[pc].r) {
                            memcpy(pairs[pc].m, mt.ptr, mt.len); pairs[pc].m[mt.len] = '\0';
                            memcpy(pairs[pc].r, rt.ptr, rt.len); pairs[pc].r[rt.len] = '\0';
                            pairs[pc].scope_mode = mode;
                            pairs[pc].is_variable = false;
                            pc++;
                        } else { free(pairs[pc].m); free(pairs[pc].r); }
                    }
                    i = (size_t)end; continue;
                }
            }
        }
        sb_append_char(&out, src[i++]);
    }
    if (out_pairs) *out_pairs = pairs;
    if (out_count) *out_count = pc;
    return out.data;
}


/* =========================================================================
 * replace_all
 * ====================================================================== */


/* =========================================================================
 * Forward declarations
 * ====================================================================== */

static void parse_pattern_ex(const char *pat, Pattern *p, const Symbols *sym);
static int  match_pattern(Papagaio *ctx, const char *src, int src_len,
                           Pattern *p, int start, Match *m);
static char *apply_replacement_ex(const char *rep, const Match *m,
                                   const Symbols *sym);
static char *resolve_preprocessor(Papagaio *ctx, const char *src, Symbols *sym);
static char *dispatch_commands(Papagaio *ctx, const char *src, const Symbols *sym);

/* =========================================================================
 * parse_pattern_ex
 * ====================================================================== */

static void parse_pattern_ex(const char *pat, Pattern *p, const Symbols *sym)
{
    int n = (int)strlen(pat);
    p->cap = 16; p->count = 0;
    p->t   = (PapToken *)malloc(sizeof(PapToken) * p->cap);
    p->sym = *sym;

    int sl  = (int)strlen(sym->sigil);
    int ol  = (int)strlen(sym->open);
    int cl  = (int)strlen(sym->close);
    int i   = 0;

    while (i < n) {
        if (p->count == p->cap) {
            p->cap <<= 1;
            p->t = (PapToken *)realloc(p->t, sizeof(PapToken) * p->cap);
        }
        PapToken *t = &p->t[p->count];
        memset(t, 0, sizeof(*t));

        /* whitespace */
        if (isspace((unsigned char)pat[i])) {
            while (i < n && isspace((unsigned char)pat[i])) i++;
            t->type = TOK_WS; p->count++; continue;
        }

        /* sigil-led */
        if (str_pfx(pat + i, sym->sigil)) {
            i += sl;
            int v = i;
            while (i < n && (isalnum((unsigned char)pat[i]) || pat[i] == '_')) i++;
            size_t vlen = (size_t)(i - v);

            if (vlen == 0) {
                t->type  = TOK_LITERAL;
                t->value = (StrView){ sym->sigil, (size_t)sl };
                p->count++; continue;
            }

            t->var = (StrView){ pat + v, vlen };

            /* modifier */
            if (i + sl <= n && memcmp(pat + i, sym->sigil, sl) == 0) {
                i += sl;
                int ms = i;
                while (i < n && (isalnum((unsigned char)pat[i]) || pat[i] == '_')) i++;
                StrView mod = { pat + ms, (size_t)(i - ms) };

                /* Empty modifier name: treat as trailing sigil (ws_consume) */
                if (mod.len == 0) {
                    i -= sl;  /* back up so trailing sigil handler can process it */
                }
                else if (sv_eq(mod, (StrView){"int",         3 })) t->modifier = MOD_INT;
                else if (sv_eq(mod, (StrView){"float",       5 })) t->modifier = MOD_FLOAT;
                else if (sv_eq(mod, (StrView){"number",      6 })) t->modifier = MOD_NUMBER;
                else if (sv_eq(mod, (StrView){"upper",       5 })) t->modifier = MOD_UPPER;
                else if (sv_eq(mod, (StrView){"lower",       5 })) t->modifier = MOD_LOWER;
                else if (sv_eq(mod, (StrView){"capitalized", 11})) t->modifier = MOD_CAPITALIZED;
                else if (sv_eq(mod, (StrView){"word",        4 })) t->modifier = MOD_WORD;
                else if (sv_eq(mod, (StrView){"identifier",  10})) t->modifier = MOD_IDENTIFIER;
                else if (sv_eq(mod, (StrView){"hex",         3 })) t->modifier = MOD_HEX;
                else if (sv_eq(mod, (StrView){"path",        4 })) t->modifier = MOD_PATH;
                else if (sv_eq(mod, (StrView){"binary",      6 })) t->modifier = MOD_BINARY;
                else if (sv_eq(mod, (StrView){"percent",     7 })) t->modifier = MOD_PERCENT;

                else if (sv_eq(mod, (StrView){ sym->block, strlen(sym->block) })) {
                    t->type = TOK_BLOCK;

                    while (i < n && isspace((unsigned char)pat[i])) i++;
                    if (i < n && str_pfx(pat + i, sym->open)) {
                        i += ol; /* skip open delimiter */
                        int o = i;
                        while (i < n && !str_pfx(pat + i, sym->close)) i++;
                        StrView raw_open = { pat + o, (size_t)(i - o) };
                        if (str_pfx(pat + i, sym->close)) i += cl;

                        StrView raw_close = { sym->close, strlen(sym->close) };
                        if (str_pfx(pat + i, sym->open)) {
                            i += ol; int c = i;
                            while (i < n && !str_pfx(pat + i, sym->close)) i++;
                            raw_close = (StrView){ pat + c, (size_t)(i - c) };
                            if (str_pfx(pat + i, sym->close)) i += cl;
                        }

                        StrView ot = trim_sv(raw_open); size_t olen = 0;
                        char *ou = unescape_delim(ot, &olen);
                        if (olen == 0) { free(ou); t->open = (StrView){ sym->open, strlen(sym->open) }; }
                        else { t->open_str = ou; t->open = (StrView){ t->open_str, olen }; }

                        StrView ct2 = trim_sv(raw_close); size_t clen = 0;
                        char *cu = unescape_delim(ct2, &clen);
                        if (clen == 0) { free(cu); t->close = (StrView){ sym->close, strlen(sym->close) }; }
                        else { t->close_str = cu; t->close = (StrView){ t->close_str, clen }; }
                    }
                }
                else if (sv_eq(mod, (StrView){"aliases",     7 })) {
                    t->modifier = MOD_ALIASES;
                    int acap = 4;
                    t->alts = (char **)malloc(sizeof(char *) * acap);
                    t->alt_count = 0;
                    t->alt_patterns = (Pattern **)malloc(sizeof(Pattern *) * acap);
                    t->alt_pattern_count = 0;

                    StrView so = { sym->open,  strlen(sym->open) };
                    StrView sc = { sym->close, strlen(sym->close) };

                    while (i < n) {
                        while (i < n && isspace((unsigned char)pat[i])) i++;
                        if (i < n && sv_pfx(pat + i, so)) {
                            StrView blk;
                            i = (size_t)extract_block(pat, (int)i, so, sc, &blk);
                            if (t->alt_count >= acap) {
                                acap *= 2;
                                t->alts = (char **)realloc(t->alts, sizeof(char *) * acap);
                                t->alt_patterns = (Pattern **)realloc(t->alt_patterns, sizeof(Pattern *) * acap);
                            }
                            char *valt = (char*)malloc(blk.len + 1);
                            memcpy(valt, blk.ptr, blk.len); valt[blk.len] = '\0';
                            t->alts[t->alt_count++] = valt;
                            
                            Pattern *sp = (Pattern *)malloc(sizeof(Pattern));
                            memset(sp, 0, sizeof(Pattern));
                            parse_pattern_ex(valt, sp, sym);
                            t->alt_patterns[t->alt_pattern_count++] = sp;
                        } else break;
                    }
                }
                else if (sv_eq(mod, (StrView){"group",        5 }) ||
                         sv_eq(mod, (StrView){"optional",     8 }) ||
                         sv_eq(mod, (StrView){"starts",       6 }) ||
                         sv_eq(mod, (StrView){"ends",         4 }) ||
                         sv_eq(mod, (StrView){"prefix",       6 }) ||
                         sv_eq(mod, (StrView){"suffix",       6 }) ||
                         sv_eq(mod, (StrView){"infix",        5 }) ||
                         sv_eq(mod, (StrView){"includes",     8 })) {
                    if (sv_eq(mod, (StrView){"group", 5}) || 
                        sv_eq(mod, (StrView){"optional", 8})) {
                        t->modifier = MOD_GROUP;
                    } else if (sv_eq(mod, (StrView){"starts", 6})) {
                        t->modifier = MOD_STARTS;
                    } else if (sv_eq(mod, (StrView){"ends", 4})) {
                        t->modifier = MOD_ENDS;
                    } else if (sv_eq(mod, (StrView){"prefix", 6})) {
                        t->modifier = MOD_PREFIX;
                    } else if (sv_eq(mod, (StrView){"suffix", 6})) {
                        t->modifier = MOD_SUFFIX;
                    } else if (sv_eq(mod, (StrView){"infix", 5})) {
                        t->modifier = MOD_INFIX;
                    } else {
                        t->modifier = MOD_INCLUDES;
                    }

                    while (i < n && isspace((unsigned char)pat[i])) i++;
                    if (i < n && str_pfx(pat + i, sym->open)) {
                        StrView blk;
                        StrView so = { sym->open,  (size_t)ol };
                        StrView sc = { sym->close, (size_t)cl };
                        int next = extract_block(pat, i, so, sc, &blk);
                        StrView phrase = trim_sv(blk);
                        t->literal_str = (char *)malloc(phrase.len + 1);
                        if (t->literal_str) {
                            memcpy(t->literal_str, phrase.ptr, phrase.len);
                            t->literal_str[phrase.len] = '\0';
                            t->value.ptr = t->literal_str;
                            t->value.len = phrase.len;
                        }
                        /* Parse as recursive sub-pattern if it contains sigils */
                        int has_sigil = 0;
                        for (size_t si = 0; si + (size_t)sl <= phrase.len; si++) {
                            if (memcmp(phrase.ptr + si, sym->sigil, sl) == 0) { has_sigil = 1; break; }
                        }
                        if (has_sigil) {
                            char *sub_str = (char *)malloc(phrase.len + 1);
                            memcpy(sub_str, phrase.ptr, phrase.len);
                            sub_str[phrase.len] = '\0';
                            t->sub_pattern = (Pattern *)malloc(sizeof(Pattern));
                            memset(t->sub_pattern, 0, sizeof(Pattern));
                            parse_pattern_ex(sub_str, t->sub_pattern, sym);
                            free(sub_str);
                        }
                        i = next;
                    }
                }
                else {
                    /* unrecognized modifier: treat as custom */
                    t->modifier = MOD_CUSTOM;
                    t->custom_mod_name = (char *)malloc(mod.len + 1);
                    memcpy(t->custom_mod_name, mod.ptr, mod.len);
                    t->custom_mod_name[mod.len] = '\0';
                }
            }

            if (i < n && str_pfx(pat + i, sym->optional)) { t->optional = 1; i += (int)strlen(sym->optional); }
            /* Trailing sigil after var/modifier: next whitespace is consumed (optional) */
            if (i < n && str_pfx(pat + i, sym->sigil)) {
                size_t sl2 = strlen(sym->sigil);
                size_t j2 = i + sl2;
                /* Only treat as ws_consume if NOT followed by alphanum (would start new var) */
                if (j2 >= (size_t)n || (!isalnum((unsigned char)pat[j2]) && pat[j2] != '_')) {
                    t->ws_consume = 1;
                    i += (int)sl2;
                }
            }
            if (t->type != TOK_BLOCK) {
                t->type = TOK_VAR;
            }
            p->count++; continue;
        }

        /* literal */
        int l = i;
        while (i < n && !isspace((unsigned char)pat[i]) && !str_pfx(pat + i, sym->sigil) && !str_pfx(pat + i, sym->optional)) i++;
        t->type  = TOK_LITERAL;
        t->value = (StrView){ pat + l, (size_t)(i - l) };
        p->count++;
        if (i < n && str_pfx(pat + i, sym->optional)) { p->t[p->count-1].optional = 1; i += (int)strlen(sym->optional); }
        /* Trailing sigil on literal: consume whitespace after match */
        if (i < n && str_pfx(pat + i, sym->sigil)) {
            size_t sl2 = strlen(sym->sigil);
            size_t j2 = i + sl2;
            if (j2 >= (size_t)n || (!isalnum((unsigned char)pat[j2]) && pat[j2] != '_')) {
                p->t[p->count-1].ws_consume = 1;
                i += (int)sl2;
            }
        }
    }

    /* next_sig + all_opt */
    for (int a = 0; a < p->count; a++) {
        p->t[a].next_sig = -1;
        for (int b = a + 1; b < p->count; b++)
            if (p->t[b].type != TOK_WS) { p->t[a].next_sig = b; break; }
        int all = 1;
        for (int b = a + 1; b < p->count; b++) {
            if (p->t[b].type == TOK_WS) continue;
            if (!p->t[b].optional) { all = 0; break; }
        }
        p->t[a].all_opt = (unsigned)all;
    }

    /* WS adjacent to optional tokens */
    for (int a = 0; a < p->count; a++) {
        if (p->t[a].type != TOK_WS) continue;
        int ns = p->t[a].next_sig;
        if (ns >= 0 && p->t[ns].optional) { p->t[a].optional = 1; continue; }
        for (int b = a - 1; b >= 0; b--) {
            if (p->t[b].type == TOK_WS) continue;
            if (p->t[b].optional) p->t[a].optional = 1;
            /* WS after a ws_consume token is inherently optional */
            if (p->t[b].ws_consume)  p->t[a].optional = 1;
            break;
        }
    }
}

/* =========================================================================
 * match_pattern
 * ====================================================================== */

/* Character-validity check for typed captures */
#define CHAR_VALID(c, pos, s) ( \
    !(t->modifier == MOD_INT         && !(isdigit((unsigned char)(c)) || ((pos)==(s) && (c)=='-'))) && \
    !(t->modifier == MOD_FLOAT       && !(isdigit((unsigned char)(c)) || (c)=='.' || ((pos)==(s) && (c)=='-'))) && \
    !(t->modifier == MOD_NUMBER      && !(isdigit((unsigned char)(c)) || (c)=='.' || ((pos)==(s) && (c)=='-'))) && \
    !(t->modifier == MOD_UPPER       && !isupper((unsigned char)(c))) && \
    !(t->modifier == MOD_LOWER       && !islower((unsigned char)(c))) && \
    !(t->modifier == MOD_CAPITALIZED && (((pos)==(s)) ? !isupper((unsigned char)(c)) : !islower((unsigned char)(c)))) && \
    !(t->modifier == MOD_WORD        && !isalpha((unsigned char)(c))) && \
    !(t->modifier == MOD_IDENTIFIER  && (!(isalnum((unsigned char)(c)) || (c)=='_') || ((pos)==(s) && isdigit((unsigned char)(c))))) && \
    !(t->modifier == MOD_HEX         && (!isxdigit((unsigned char)(c)) && !((c)=='x' && (pos)>(s) && src[(pos)-1]=='0') && !((c)=='X' && (pos)>(s) && src[(pos)-1]=='0'))) && \
    !(t->modifier == MOD_PATH        && (isspace((unsigned char)(c)) || (c)=='\n')) && \
    !(t->modifier == MOD_BINARY      && ((c)!='0' && (c)!='1' && (c)!='b' && (c)!='B')) && \
    !(t->modifier == MOD_PERCENT     && !(isdigit((unsigned char)(c)) || (c)=='.' || (c)=='%' || ((pos)==(s) && (c)=='-'))))

/* Helper: check if a sub-pattern matches at position `at` within src[0..src_len).
   Returns the end position of the match, or -1 if no match. */
static int sub_pattern_matches_at(Papagaio *ctx, const char *src, int src_len, Pattern *sp, int at)
{
    Match sub_m; sub_m.ctx = ctx;
    if (match_pattern(ctx, src, src_len, sp, at, &sub_m)) {
        int end = sub_m.end;
        free_match(&sub_m);
        return end;
    }
    return -1;
}


static int match_pattern(Papagaio *ctx, const char *src, int src_len,
                          Pattern *p, int start, Match *m)
{
    m->ctx      = ctx;
    m->cap_size = 16; m->count = 0;
    m->cap      = (Capture *)malloc(sizeof(Capture) * m->cap_size);
    m->start    = start; m->src = src;


    int pos = start;

    for (int i = 0; i < p->count; i++) {
        PapToken *t  = &p->t[i];
        PapToken *nx = (t->next_sig >= 0) ? &p->t[t->next_sig] : NULL;

        if (t->type == TOK_WS) {
            if (!isspace((unsigned char)src[pos])) {
                if (!t->all_opt && !t->optional) goto fail;
                continue;
            }
            skip_ws(src, &pos); continue;
        }

        if (t->type == TOK_LITERAL) {
            if (!sv_pfx(src + pos, t->value)) {
                if (t->optional) continue;
                goto fail;
            }
            pos += (int)t->value.len;
            if (t->ws_consume) { while (src[pos] == ' ' || src[pos] == '\t' || src[pos] == '\n' || src[pos] == '\r') pos++; }
            continue;
        }

        if (t->type == TOK_VAR) {
            /* skip horizontal whitespace only — never consume \n, which is a
             * line boundary and must remain in the output stream */
            if (i == 0 || p->t[i-1].type != TOK_WS) {
                while (src[pos] == ' ' || src[pos] == '\t') pos++;
            }
            int s = pos;
            if (t->modifier == MOD_ALIASES) {
                int hit = 0;
                /* Fast path: try flat string match first */
                for (int ai = 0; ai < t->alt_count; ai++) {
                    size_t al = strlen(t->alts[ai]);
                    if ((size_t)(src_len - pos) >= al &&
                        memcmp(src + pos, t->alts[ai], al) == 0) {
                        ensure_cap(m);
                        m->cap[m->count++] = (Capture){ t->var, { src + pos, al }, NULL };
                        pos += (int)al; hit = 1; break;
                    }
                }
                /* Recursive path: try alternatives with sub-patterns */
                if (!hit) {
                    for (int ai = 0; ai < t->alt_pattern_count; ai++) {
                        if (!t->alt_patterns[ai]) continue;
                        Match sub_m; sub_m.ctx = ctx;
                        if (match_pattern(ctx, src, src_len, t->alt_patterns[ai], pos, &sub_m)) {
                            /* Merge sub-captures into parent match */
                            for (int ci = 0; ci < sub_m.count; ci++) {
                                ensure_cap(m);
                                m->cap[m->count++] = sub_m.cap[ci];
                            }
                            /* The variable itself */
                            ensure_cap(m);
                            m->cap[m->count++] = (Capture){ t->var, { src + pos, (size_t)(sub_m.end - pos) }, NULL };
                            pos = sub_m.end;
                            hit = 1;
                            /* Free sub_m but NOT its captures (we moved them) */
                            free(sub_m.cap);
                            break;
                        }
                    }
                }
                if (!hit) {
                    if (!t->optional) goto fail;
                    ensure_cap(m); m->cap[m->count++] = (Capture){ t->var, { "", 0 }, NULL };
                    continue;
                }
                continue;
            }
            if (t->modifier == MOD_GROUP) {
                if (t->sub_pattern) {
                    Match sub_m; memset(&sub_m, 0, sizeof(sub_m));
                    if (!match_pattern(ctx, src, src_len, t->sub_pattern, pos, &sub_m)) {
                        if (!t->optional) goto fail;
                        ensure_cap(m); m->cap[m->count++] = (Capture){ t->var, { "", 0 }, NULL };
                        continue;
                    }
                    for (int ci = 0; ci < sub_m.count; ci++) {
                        ensure_cap(m);
                        m->cap[m->count++] = sub_m.cap[ci];
                    }
                    pos = sub_m.end;
                    free(sub_m.cap);
                } else {
                    if ((size_t)(src_len-pos) >= t->value.len && t->value.len > 0 &&
                        memcmp(src+pos, t->value.ptr, t->value.len) == 0)
                        pos += (int)t->value.len;
                    else if (!t->optional) goto fail;
                }
                ensure_cap(m);
                m->cap[m->count++] = (Capture){ t->var, { src+s, (size_t)(pos-s) }, NULL };
                continue;
            }
            if (t->modifier == MOD_CUSTOM) {
                int s = pos;
                if (nx && (nx->type == TOK_LITERAL || nx->type == TOK_BLOCK)) {
                    while (src[pos]) {
                        if (src[pos] == '\n') break;
                        if (nx->type == TOK_LITERAL && sv_pfx(src+pos, nx->value)) break;
                        if (nx->type == TOK_BLOCK && sv_pfx(src+pos, nx->open)) break;
                        pos++;
                    }
                } else {
                    while (src[pos]) {
                        if (nx && isspace((unsigned char)src[pos])) break;
                        if (nx) {
                            if (nx->type == TOK_LITERAL && sv_pfx(src+pos, nx->value)) break;
                            if (nx->type == TOK_BLOCK && sv_pfx(src+pos, nx->open)) break;
                        } else if (src[pos] == '\n') break;
                        pos++;
                    }
                }
                int end = pos;
                while (end > s && isspace((unsigned char)src[end-1])) end--;
                size_t clen = (size_t)(end - s);
                if (clen == 0) {
                    if (!t->optional) goto fail;
                    ensure_cap(m); m->cap[m->count++] = (Capture){ t->var, { "", 0 }, NULL };
                    pos = s; continue;
                }
                RegisteredModifier *rm = NULL;
                if (ctx && t->custom_mod_name) {
                    for (int mi = 0; mi < ctx->mod_count; mi++) {
                        if (strcmp(ctx->modifiers[mi].name, t->custom_mod_name) == 0) {
                            rm = &ctx->modifiers[mi];
                            break;
                        }
                    }
                }
                if (!rm) {
                    if (!t->optional) goto fail;
                    ensure_cap(m); m->cap[m->count++] = (Capture){ t->var, { "", 0 }, NULL };
                    pos = s; continue;
                }
                char *res = rm->handler(src + s, rm->name, clen, strlen(rm->name), rm->userdata);
                if (!res || !res[0]) {
                    free(res);
                    if (!t->optional) goto fail;
                    ensure_cap(m); m->cap[m->count++] = (Capture){ t->var, { "", 0 }, NULL };
                    pos = s; continue;
                }
                ensure_cap(m);
                m->cap[m->count++] = (Capture){ t->var, { res, strlen(res) }, res };
                pos = end;
                if (t->ws_consume) { while (src[pos] == ' ' || src[pos] == '\t' || src[pos] == '\n' || src[pos] == '\r') pos++; }
                continue;
            }
            if (t->modifier == MOD_STARTS || t->modifier == MOD_PREFIX) {
                if (t->sub_pattern) {
                    Match sub_m; memset(&sub_m, 0, sizeof(sub_m));
                    if (!match_pattern(ctx, src, src_len, t->sub_pattern, pos, &sub_m)) {
                        if (!t->optional) goto fail;
                        ensure_cap(m); m->cap[m->count++] = (Capture){ t->var, { "", 0 }, NULL };
                        continue;
                    }
                    for (int ci = 0; ci < sub_m.count; ci++) {
                        ensure_cap(m);
                        m->cap[m->count++] = sub_m.cap[ci];
                    }
                    free(sub_m.cap);
                } else {
                    if ((size_t)(src_len-pos) < t->value.len ||
                        memcmp(src+pos, t->value.ptr, t->value.len) != 0) {
                        if (!t->optional) goto fail;
                        ensure_cap(m); m->cap[m->count++] = (Capture){ t->var, { "", 0 }, NULL };
                        continue;
                    }
                }
            }

            if (nx && (nx->type == TOK_LITERAL || nx->type == TOK_BLOCK)) {
                while (src[pos]) {
                    if (src[pos] == '\n') break;
                    if (nx->type == TOK_LITERAL && sv_pfx(src+pos, nx->value)) break;
                    if (nx->type == TOK_BLOCK &&
                        sv_pfx(src+pos, nx->open)) break;
                    if (!CHAR_VALID(src[pos], pos, s)) break;
                    pos++;
                    if ((t->modifier == MOD_ENDS || t->modifier == MOD_SUFFIX) && !t->sub_pattern &&
                        t->value.len > 0 && (size_t)(pos-s) >= t->value.len &&
                        memcmp(src+pos-t->value.len, t->value.ptr, t->value.len) == 0) break;
                    if ((t->modifier == MOD_ENDS || t->modifier == MOD_SUFFIX) && t->sub_pattern) {
                        /* Try matching sub-pattern ending at current pos */
                        for (int bp = s; bp < pos; bp++) {
                            int me = sub_pattern_matches_at(ctx, src, src_len, t->sub_pattern, bp);
                            if (me == pos) { goto ends_break_1; }
                        }
                    }
                }
                ends_break_1:

                {
                int end = pos;
                while (end > s && isspace((unsigned char)src[end-1])) end--;
                size_t clen = (size_t)(end - s);

                int failed = 0;
                if (t->modifier == MOD_ENDS || t->modifier == MOD_SUFFIX) {
                    if (t->sub_pattern) {
                        /* Check if sub-pattern matches at any position ending at end */
                        int found_sp = 0;
                        for (int bp = s; bp < end; bp++) {
                            int me = sub_pattern_matches_at(ctx, src, src_len, t->sub_pattern, bp);
                            if (me == end) { found_sp = 1; break; }
                        }
                        if (!found_sp) failed = 1;
                        else if (t->modifier == MOD_SUFFIX) {
                            /* suffix needs more content before the sub-pattern match */
                            int earliest = end;
                            for (int bp = s; bp < end; bp++) {
                                int me = sub_pattern_matches_at(ctx, src, src_len, t->sub_pattern, bp);
                                if (me == end && bp > s) { earliest = bp; break; }
                            }
                            if (earliest <= s) failed = 1;
                        }
                    } else {
                        if (t->value.len > 0 && (clen < t->value.len || memcmp(src+end-t->value.len, t->value.ptr, t->value.len) != 0))
                            failed = 1;
                        else if (t->modifier == MOD_SUFFIX && clen <= t->value.len)
                            failed = 1;
                    }
                } else if (t->modifier == MOD_PREFIX) {
                    if (t->sub_pattern) {
                        int me = sub_pattern_matches_at(ctx, src, src_len, t->sub_pattern, s);
                        if (me < 0 || me >= end) failed = 1;
                    } else {
                        if (clen <= t->value.len) failed = 1;
                    }
                } else if (t->modifier == MOD_INFIX) {
                    int found = 0;
                    if (t->sub_pattern) {
                        for (int bp = s + 1; bp < end; bp++) {
                            int me = sub_pattern_matches_at(ctx, src, src_len, t->sub_pattern, bp);
                            if (me > 0 && me < end && bp > s) { found = 1; break; }
                        }
                    } else {
                        if (clen >= t->value.len + 2 &&
                            memcmp(src + s, t->value.ptr, t->value.len) != 0 &&
                            memcmp(src + end - t->value.len, t->value.ptr, t->value.len) != 0) 
                        {
                            for (size_t j = 1; j <= clen - t->value.len - 1; j++) {
                                if (memcmp(src + s + j, t->value.ptr, t->value.len) == 0) {
                                    found = 1; break;
                                }
                            }
                        }
                    }
                    if (!found) failed = 1;
                } else if (t->modifier == MOD_INCLUDES) {
                    int found = 0;
                    if (t->sub_pattern) {
                        for (int bp = s; bp < end; bp++) {
                            int me = sub_pattern_matches_at(ctx, src, src_len, t->sub_pattern, bp);
                            if (me > 0 && me <= end) { found = 1; break; }
                        }
                    } else {
                        if (clen >= t->value.len) {
                            for (size_t j = 0; j <= clen - t->value.len; j++) {
                                if (memcmp(src + s + j, t->value.ptr, t->value.len) == 0) {
                                    found = 1; break;
                                }
                            }
                        }
                    }
                    if (!found) failed = 1;
                }

                if (failed) {
                    if (!t->optional) goto fail;
                    ensure_cap(m); m->cap[m->count++] = (Capture){ t->var, { "", 0 }, NULL }; 
                    pos = s; continue;
                }
                if (end == s) {
                    if (!t->optional) goto fail;
                    ensure_cap(m); m->cap[m->count++] = (Capture){ t->var, { "", 0 }, NULL }; 
                    pos = s; continue;
                }
                ensure_cap(m);
                m->cap[m->count++] = (Capture){ t->var, { src+s, (size_t)(end-s) }, NULL };
                pos = end;
                if (t->ws_consume) { while (src[pos] == ' ' || src[pos] == '\t' || src[pos] == '\n' || src[pos] == '\r') pos++; }
                continue;
                } /* end scope for nxt+lit/blk/opt branch */
            }

            while (src[pos]) {
                if (nx && isspace((unsigned char)src[pos])) break;
                if (nx) {
                    if (nx->type == TOK_LITERAL && sv_pfx(src+pos, nx->value)) break;
                    if (nx->type == TOK_BLOCK &&
                        sv_pfx(src+pos, nx->open)) break;
                } else if (src[pos] == '\n') break; /* no next: stop only at newline */
                if (!CHAR_VALID(src[pos], pos, s)) break;
                pos++;
                if ((t->modifier == MOD_ENDS || t->modifier == MOD_SUFFIX) && !t->sub_pattern &&
                    t->value.len > 0 && (size_t)(pos-s) >= t->value.len &&
                    memcmp(src+pos-t->value.len, t->value.ptr, t->value.len) == 0) break;
                if ((t->modifier == MOD_ENDS || t->modifier == MOD_SUFFIX) && t->sub_pattern) {
                    for (int bp = s; bp < pos; bp++) {
                        int me = sub_pattern_matches_at(ctx, src, src_len, t->sub_pattern, bp);
                        if (me == pos) { goto ends_break_2; }
                    }
                }
            }
            ends_break_2:

            {
            int end = pos;
            while (end > s && isspace((unsigned char)src[end-1])) end--;
            size_t clen = (size_t)(end - s);

            int failed = 0;
            if (t->modifier == MOD_ENDS || t->modifier == MOD_SUFFIX) {
                if (t->sub_pattern) {
                    int found_sp = 0;
                    for (int bp = s; bp < end; bp++) {
                        int me = sub_pattern_matches_at(ctx, src, src_len, t->sub_pattern, bp);
                        if (me == end) { found_sp = 1; break; }
                    }
                    if (!found_sp) failed = 1;
                    else if (t->modifier == MOD_SUFFIX) {
                        int earliest = end;
                        for (int bp = s; bp < end; bp++) {
                            int me = sub_pattern_matches_at(ctx, src, src_len, t->sub_pattern, bp);
                            if (me == end && bp > s) { earliest = bp; break; }
                        }
                        if (earliest <= s) failed = 1;
                    }
                } else {
                    if (t->value.len > 0 && (clen < t->value.len || memcmp(src+end-t->value.len, t->value.ptr, t->value.len) != 0))
                        failed = 1;
                    else if (t->modifier == MOD_SUFFIX && clen <= t->value.len)
                        failed = 1;
                }
            } else if (t->modifier == MOD_PREFIX) {
                if (t->sub_pattern) {
                    int me = sub_pattern_matches_at(ctx, src, src_len, t->sub_pattern, s);
                    if (me < 0 || me >= end) failed = 1;
                } else {
                    if (clen <= t->value.len) failed = 1;
                }
            } else if (t->modifier == MOD_INFIX) {
                int found = 0;
                if (t->sub_pattern) {
                    for (int bp = s + 1; bp < end; bp++) {
                        int me = sub_pattern_matches_at(ctx, src, src_len, t->sub_pattern, bp);
                        if (me > 0 && me < end && bp > s) { found = 1; break; }
                    }
                } else {
                    if (clen >= t->value.len + 2 &&
                        memcmp(src + s, t->value.ptr, t->value.len) != 0 &&
                        memcmp(src + end - t->value.len, t->value.ptr, t->value.len) != 0) 
                    {
                        for (size_t j = 1; j <= clen - t->value.len - 1; j++) {
                            if (memcmp(src + s + j, t->value.ptr, t->value.len) == 0) {
                                found = 1; break;
                            }
                        }
                    }
                }
                if (!found) failed = 1;
            } else if (t->modifier == MOD_INCLUDES) {
                int found = 0;
                if (t->sub_pattern) {
                    for (int bp = s; bp < end; bp++) {
                        int me = sub_pattern_matches_at(ctx, src, src_len, t->sub_pattern, bp);
                        if (me > 0 && me <= end) { found = 1; break; }
                    }
                } else {
                    if (clen >= t->value.len) {
                        for (size_t j = 0; j <= clen - t->value.len; j++) {
                            if (memcmp(src + s + j, t->value.ptr, t->value.len) == 0) {
                                found = 1; break;
                            }
                        }
                    }
                }
                if (!found) failed = 1;
            }

            if (failed) {
                if (!t->optional) goto fail;
                ensure_cap(m); m->cap[m->count++] = (Capture){ t->var, { "", 0 }, NULL }; 
                pos = s; continue;
            }
            if (pos == s) {
                if (!t->optional) goto fail;
                ensure_cap(m); m->cap[m->count++] = (Capture){ t->var, { "", 0 }, NULL }; 
                pos = s; continue;
            }
            ensure_cap(m);
            m->cap[m->count++] = (Capture){ t->var, { src+s, (size_t)(pos-s) }, NULL };
            if (t->ws_consume) { while (src[pos] == ' ' || src[pos] == '\t' || src[pos] == '\n' || src[pos] == '\r') pos++; }
            continue;
            } /* end scope for no-nxt branch */
        }

        if (t->type == TOK_BLOCK) {
            if (!sv_pfx(src+pos, t->open)) {
                if (!t->optional) goto fail;
                ensure_cap(m); m->cap[m->count++] = (Capture){ t->var, { "", 0 }, NULL }; continue;
            }
            StrView v;
            pos = extract_block(src, pos, t->open, t->close, &v);
            ensure_cap(m);
            m->cap[m->count++] = (Capture){ t->var, v, NULL };
            continue;
        }

    }

    m->end = pos; return 1;

fail:
    free_match(m);
    return 0;
}

#undef CHAR_VALID

/* =========================================================================
 * apply_replacement_ex
 * ====================================================================== */

static char *apply_replacement_ex(const char *rep, const Match *m,
                                   const Symbols *sym)
{
    StrBuf out; sb_init(&out);
    size_t n = strlen(rep), i = 0, sl = strlen(sym->sigil);

    while (i < n) {
        if (str_pfx(rep + i, sym->sigil)) {

            /* Case 2: Braced variable (e.g., ${n}suffix) */
            size_t ol = strlen(sym->open), cl = strlen(sym->close);
            if (ol > 0 && i + sl + ol <= n && str_pfx(rep + i + sl, sym->open)) {
                /* Search for matching close delimiter, respecting nesting */
                size_t ns = i + sl + ol;
                size_t ne = ns;
                int depth = 1;
                while (ne < n && depth > 0) {
                    if (cl > 0 && ne + cl <= n && str_pfx(rep + ne, sym->open) && strcmp(sym->open, sym->close) != 0) {
                        depth++; ne += ol;
                    } else if (cl > 0 && ne + cl <= n && str_pfx(rep + ne, sym->close)) {
                        depth--;
                        if (depth == 0) break;
                        ne += cl;
                    } else {
                        ne++;
                    }
                }
                if (depth == 0 && ne >= ns) {
                    StrView name = { rep + ns, ne - ns };
                    /* Only treat as braced var if name is valid identifier */
                    int valid_name = (name.len > 0);
                    for (size_t vi = 0; vi < name.len && valid_name; vi++) {
                        if (!isalnum((unsigned char)name.ptr[vi]) && name.ptr[vi] != '_') valid_name = 0;
                    }
                    if (valid_name) {
                        int found = 0;
                        for (int k = 0; k < m->count; k++) {
                            if (sv_eq(m->cap[k].name, name)) {
                                sb_append_n(&out, m->cap[k].value.ptr, m->cap[k].value.len);
                                found = 1; break;
                            }
                        }
                        if (!found) {
                            sb_append_n(&out, sym->sigil, sl);
                            sb_append_n(&out, sym->open, ol);
                            sb_append_n(&out, name.ptr, name.len);
                            sb_append_n(&out, sym->close, cl);
                        }
                        i = ne + cl;
                        continue;
                    }
                }
            }

            /* Case 3: Simple variable (e.g., $n) */
            size_t ns = i + sl, ne = ns;
            while (ne < n && (isalnum((unsigned char)rep[ne]) || rep[ne] == '_')) ne++;

            StrView name = { rep + ns, ne - ns };
            int found = 0;
            if (name.len > 0) {
                for (int k = 0; k < m->count; k++) {
                    if (sv_eq(m->cap[k].name, name)) {
                        sb_append_n(&out, m->cap[k].value.ptr, m->cap[k].value.len);
                        found = 1; break;
                    }
                }
            }
            if (!found) { sb_append_n(&out, sym->sigil, sl); sb_append_n(&out, name.ptr, name.len); }
            i = (ne == ns) ? i + sl : ne;
            continue;
        }
        sb_append_char(&out, rep[i++]);
    }
    return out.data;
}

/* =========================================================================
 * List Operation Subsystem
 * ====================================================================== */

/* Lookup the current value of a $NAME variable set via $from / $list$set.
   Returns a newly malloc'd copy, or NULL if not found. Caller must free(). */
static char *pap_var_lookup(Papagaio *ctx, const Symbols *sym,
                             const char *name, size_t nlen)
{
    if (!ctx || !name || nlen == 0) return NULL;
    size_t sl = strlen(sym->sigil);
    size_t ol = strlen(sym->open);
    size_t cl = strlen(sym->close);
    /* Pattern: $$NAME$aliases{NAME}  (same format as $from) */
    size_t pat_len = sl * 3 + nlen * 2 + 7 + ol + cl;
    char *pat = (char *)malloc(pat_len + 1);
    if (!pat) return NULL;
    char *p = pat;
    memcpy(p, sym->sigil, sl); p += sl;
    memcpy(p, sym->sigil, sl); p += sl;
    memcpy(p, name, nlen);     p += nlen;
    memcpy(p, sym->sigil, sl); p += sl;
    memcpy(p, "aliases", 7);   p += 7;
    memcpy(p, sym->open,  ol); p += ol;
    memcpy(p, name, nlen);     p += nlen;
    memcpy(p, sym->close, cl); p += cl;
    *p = '\0';
    char *result = NULL;
    Scope *s = ctx->current_scope;
    while (s) {
        for (int i = 0; i < s->rule_count; i++) {
            if (s->rules[i].m && strcmp(s->rules[i].m, pat) == 0) {
                result = pap_strdup(s->rules[i].r);
                break;
            }
        }
        if (result) break;
        s = s->parent;
    }
    free(pat);
    return result;
}

static char *pap_var_pattern(const Symbols *sym, const char *name, size_t nlen) {
    size_t sl = strlen(sym->sigil), ol = strlen(sym->open), cl = strlen(sym->close);
    size_t len = sl * 3 + nlen * 2 + 7 + ol + cl;
    char *pattern = malloc(len + 1);
    if (!pattern) return NULL;
    char *p = pattern;
    memcpy(p, sym->sigil, sl); p += sl;
    memcpy(p, sym->sigil, sl); p += sl;
    memcpy(p, name, nlen); p += nlen;
    memcpy(p, sym->sigil, sl); p += sl;
    memcpy(p, "aliases", 7); p += 7;
    memcpy(p, sym->open, ol); p += ol;
    memcpy(p, name, nlen); p += nlen;
    memcpy(p, sym->close, cl); p += cl;
    *p = '\0';
    return pattern;
}

static Scope *scope_find_rule(Scope *scope, const char *pattern) {
    if (!scope || !pattern) return NULL;
    for (int i = 0; i < scope->rule_count; i++)
        if (scope->rules[i].m && strcmp(scope->rules[i].m, pattern) == 0) return scope;
    return NULL;
}

static Scope *pap_var_assignment_scope(Papagaio *ctx, const Symbols *sym,
                                       const char *name, size_t nlen,
                                       ScopeMode mode) {
    if (mode == SCOPE_GLOBAL) return ctx->global_scope;
    if (mode == SCOPE_LOCAL) return ctx->current_scope;
    char *pattern = pap_var_pattern(sym, name, nlen);
    if (!pattern) return ctx->current_scope;
    Scope *target = NULL;
    for (Scope *scope = ctx->current_scope; scope && scope != ctx->global_scope; scope = scope->parent) {
        target = scope_find_rule(scope, pattern);
        if (target) break;
    }
    if (!target) target = scope_find_rule(ctx->global_scope, pattern);
    free(pattern);
    return target ? target : ctx->current_scope;
}


static void push_scope(Papagaio *ctx) {
    Scope *s = (Scope *)malloc(sizeof(Scope));
    s->rules = NULL;
    s->rule_count = 0;
    s->rule_cap = 0;
    s->parent = ctx->current_scope;
    ctx->current_scope = s;
}

static void clear_scope(Scope *s) {
    if (s && s->rules) {
        for (int i = 0; i < s->rule_count; i++) {
            free(s->rules[i].m);
            free(s->rules[i].r);
        }
        free(s->rules);
        s->rules = NULL;
        s->rule_count = 0;
        s->rule_cap = 0;
    }
}

static void pop_scope(Papagaio *ctx) {
    if (!ctx->current_scope) return;
    Scope *s = ctx->current_scope;
    clear_scope(s);
    ctx->current_scope = s->parent;
    free(s);
}

/* Create or update a $NAME variable in one specific scope (no upward search). */
static void pap_var_set_scope(Papagaio *ctx, const Symbols *sym, Scope *scope,
                               const char *name, size_t nlen,
                               const char *new_value)
{
    if (!ctx || !scope || !name || nlen == 0 || !new_value) return;
    size_t sl = strlen(sym->sigil);
    size_t ol = strlen(sym->open);
    size_t cl = strlen(sym->close);
    size_t pat_len = sl * 3 + nlen * 2 + 7 + ol + cl;
    char *pat_str = (char *)malloc(pat_len + 1);
    if (!pat_str) return;
    char *p = pat_str;
    memcpy(p, sym->sigil, sl); p += sl;
    memcpy(p, sym->sigil, sl); p += sl;
    memcpy(p, name, nlen);     p += nlen;
    memcpy(p, sym->sigil, sl); p += sl;
    memcpy(p, "aliases", 7);   p += 7;
    memcpy(p, sym->open,  ol); p += ol;
    memcpy(p, name, nlen);     p += nlen;
    memcpy(p, sym->close, cl); p += cl;
    *p = '\0';

    for (int ri = 0; ri < scope->rule_count; ri++) {
        if (scope->rules[ri].m && strcmp(scope->rules[ri].m, pat_str) == 0) {
            free(scope->rules[ri].r);
            scope->rules[ri].r = pap_strdup(new_value);
            free(pat_str);
            return;
        }
    }

    if (scope->rule_count + 1 > scope->rule_cap) {
        scope->rule_cap = scope->rule_cap ? scope->rule_cap * 2 : 8;
        scope->rules = (PatternPair *)realloc(scope->rules,
                      sizeof(PatternPair) * scope->rule_cap);
    }
    scope->rules[scope->rule_count].m = pat_str;
    scope->rules[scope->rule_count].r = pap_strdup(new_value);
    scope->rules[scope->rule_count].scope_mode = SCOPE_AUTO;
    scope->rules[scope->rule_count].is_variable = true;
    scope->rule_count++;
}

static void pap_var_assign(Papagaio *ctx, const Symbols *sym, const char *name,
                           size_t nlen, const char *new_value, ScopeMode mode) {
    Scope *scope = pap_var_assignment_scope(ctx, sym, name, nlen, mode);
    pap_var_set_scope(ctx, sym, scope, name, nlen, new_value);
}

/* Create or update a $NAME variable, searching ctx->current_scope upward.
   Other operators ($list, $compare, $byte, ...) rely on this upward behavior. */
static void pap_var_update(Papagaio *ctx, const Symbols *sym,
                            const char *name, size_t nlen,
                            const char *new_value)
{
    if (!ctx || !name || nlen == 0 || !new_value) return;
    size_t sl = strlen(sym->sigil);
    size_t ol = strlen(sym->open);
    size_t cl = strlen(sym->close);
    size_t pat_len = sl * 3 + nlen * 2 + 7 + ol + cl;
    char *pat_str = (char *)malloc(pat_len + 1);
    if (!pat_str) return;
    char *p = pat_str;
    memcpy(p, sym->sigil, sl); p += sl;
    memcpy(p, sym->sigil, sl); p += sl;
    memcpy(p, name, nlen);     p += nlen;
    memcpy(p, sym->sigil, sl); p += sl;
    memcpy(p, "aliases", 7);   p += 7;
    memcpy(p, sym->open,  ol); p += ol;
    memcpy(p, name, nlen);     p += nlen;
    memcpy(p, sym->close, cl); p += cl;
    *p = '\0';
Scope *found_scope = NULL;
    int found_idx = -1;
    for (Scope *s = ctx->current_scope; s; s = s->parent) {
        for (int ri = 0; ri < s->rule_count; ri++) {
            if (s->rules[ri].m && strcmp(s->rules[ri].m, pat_str) == 0) {
                found_scope = s;
                found_idx = ri;
                break;
            }
        }
        if (found_scope) break;
    }

    if (found_scope) {
        free(found_scope->rules[found_idx].r);
        found_scope->rules[found_idx].r = pap_strdup(new_value);
        free(pat_str);
    } else {
        free(pat_str);
        pap_var_set_scope(ctx, sym, ctx->current_scope, name, nlen, new_value);
    }
}

/* A quoted field can contain the separator. Double the quote to escape it.
   Only a complete quoted field is special; otherwise read ordinary text. */
static const char *pap_list_quoted_end(const char *s, const char *sep, size_t seplen)
{
    char quote = sep[0] == '"' ? '\'' : '"';
    if (*s != quote) return NULL;
    for (const char *p = s + 1; *p; p++) {
        if (*p != quote) continue;
        if (p[1] == quote) { p++; continue; }
        if (!p[1] || strncmp(p + 1, sep, seplen) == 0) return p;
        break;
    }
    return NULL;
}

/* Split str by sep (multi-char). Returns malloc'd array of strdup'd strings.
   Empty string or NULL str → returns NULL with *out_count = 0. */
static char **pap_list_split(const char *str, const char *sep,
                              size_t seplen, int *out_count)
{
    *out_count = 0;
    if (!str || str[0] == '\0') return NULL;
    if (seplen == 0) {
        /* Empty separator: split char by char */
        int n = (int)strlen(str);
        char **arr = (char **)malloc(sizeof(char *) * (size_t)n);
        for (int ci = 0; ci < n; ci++) {
            arr[ci] = (char *)malloc(2);
            arr[ci][0] = str[ci];
            arr[ci][1] = '\0';
        }
        *out_count = n;
        return arr;
    }
    int count = 0, cap = 8;
    char **arr = malloc(sizeof(*arr) * cap);
    for (;;) {
        const char *end = pap_list_quoted_end(str, sep, seplen);
        char *item;
        if (end) {
            item = malloc((size_t)(end - str));
            char *dst = item;
            for (const char *p = str + 1; p < end; p++) {
                *dst++ = *p;
                if (*p == *str) p++;
            }
            *dst = '\0';
            end++;
        } else {
            end = strstr(str, sep);
            if (!end) end = str + strlen(str);
            size_t len = (size_t)(end - str);
            item = malloc(len + 1);
            memcpy(item, str, len);
            item[len] = '\0';
        }
        if (count == cap) {
            cap *= 2;
            arr = realloc(arr, sizeof(*arr) * cap);
        }
        arr[count++] = item;
        if (!*end) break;
        str = end + seplen;
    }
    *out_count = count;
    return arr;
}

/* List-valued results must round-trip. $join instead renders plain text.
   With an empty separator the list is a stream of individual bytes. */
static void pap_list_write(StrBuf *out, char **parts, int count,
                           const char *sep, size_t seplen, int encode)
{
    char quote = sep[0] == '"' ? '\'' : '"';
    for (int i = 0; i < count; i++) {
        if (i) sb_append_n(out, sep, seplen);
        const char *item = parts[i];
        size_t len = strlen(item);
        int quoted = encode && seplen && (item[0] == quote ||
                     (count == 1 && !len) || strstr(item, sep));
        /* A separator may also start inside an item's suffix (e.g. ':' + '::'). */
        if (encode && !quoted && i + 1 < count) {
            for (size_t k = 1; k < seplen && k <= len; k++) {
                if (!memcmp(item + len - k, sep, k) && !memcmp(sep, sep + k, seplen - k)) {
                    quoted = 1;
                    break;
                }
            }
        }
        if (!quoted) {
            sb_append_n(out, item, len);
            continue;
        }
        sb_append_char(out, quote);
        for (; *item; item++) {
            if (*item == quote) sb_append_char(out, quote);
            sb_append_char(out, *item);
        }
        sb_append_char(out, quote);
    }
}

/* Free a split array. */
static void pap_list_free(char **parts, int count)
{
    if (!parts) return;
    for (int i = 0; i < count; i++) free(parts[i]);
    free(parts);
}

/* Resolve an index string (possibly negative) against count.
   Returns -1 when out of range. */
static int pap_list_normalize_idx(const char *idx_str, int count)
{
    if (!idx_str || !idx_str[0] || count == 0) return -1;
    int idx = atoi(idx_str);
    if (idx < 0) idx = count + idx;
    if (idx < 0 || idx >= count) return -1;
    return idx;
}

static char *pap_process_text_impl(Papagaio *ctx, const char *input, size_t len, Symbols sym);

/* Helper: process a StrView as text and return malloc'd result (never NULL). */
static char *pap_process_sv(Papagaio *ctx, const Symbols *sym, StrView sv)
{
    char *tmp = (char *)malloc(sv.len + 1);
    memcpy(tmp, sv.ptr, sv.len); tmp[sv.len] = '\0';
    ctx->disable_patterns++;
    char *out = pap_process_text_impl(ctx, tmp, sv.len, *sym);
    ctx->disable_patterns--;
    free(tmp);
    return out ? out : pap_strdup("");
}

/* Bind data as local variables, never splice it into the body as source.
   Each iteration gets its own bindings even inside a shared priority scope. */
static char *pap_list_eval(Papagaio *ctx, const Symbols *sym, StrView body,
                           const char *item, const char *acc)
{
    push_scope(ctx);
    pap_var_set_scope(ctx, sym, ctx->current_scope, "item", 4, item);
    if (acc) pap_var_set_scope(ctx, sym, ctx->current_scope, "acc", 3, acc);
    ctx->list_depth++;
    char *result = pap_process_sv(ctx, sym, body);
    ctx->list_depth--;
    pop_scope(ctx);
    return result;
}

static int pap_list_arity(Papagaio *ctx, const char *op, int argc, int min, int max)
{
    if (argc >= min && argc <= max) return 1;
    if (ctx->strict_depth) {
        pap_set_error(ctx, "$list: invalid argument count for $%s (got %d)", op, argc);
        return 0;
    }
    return argc >= min; /* Ignore extra blocks outside strict mode. */
}

/* Central dispatcher for $VAR$list{sep}$OP{...} operations.
   raw_blocks contains only the arguments after the operation name.
   Emitting ops write to sb_out (may be NULL for pure-mutating ops).
   Mutating ops update ctx->current_scope->rules via pap_var_update. */
static void pap_list_op(Papagaio *ctx, const Symbols *sym,
                         StrBuf *sb_out,
                         const char *name, size_t nlen,
                         const char *sep_str, size_t seplen,
                         const char *op,   size_t oplen,
                         StrView *raw_blocks, int block_count)
{
    /* --- Look up current variable value --- */
    char *var_val = pap_var_lookup(ctx, sym, name, nlen);
    if (!var_val) var_val = pap_strdup("");

    /* --- Split into parts --- */
    int count = 0;
    char **parts = pap_list_split(var_val, sep_str, seplen, &count);
    free(var_val);

    int mutated = 0;

#define OP_IS(s, min, max) (oplen == sizeof(s)-1 && memcmp(op, s, sizeof(s)-1) == 0 && \
                            pap_list_arity(ctx, s, block_count, min, max))

    if (OP_IS("head", 0, 0)) {
        if (count) sb_append_n(sb_out, parts[0], strlen(parts[0]));
    }
    else if (OP_IS("tail", 0, 0)) {
        if (count > 1) pap_list_write(sb_out, parts + 1, count - 1, sep_str, seplen, 1);
    }
    else if (OP_IS("is_empty", 0, 0)) {
        if (!count) sb_append_char(sb_out, '1');
    }
    else if (OP_IS("append", 1, 1)) {
        char *other = pap_process_sv(ctx, sym, raw_blocks[0]);
        int extra = 0;
        char **more = pap_list_split(other, sep_str, seplen, &extra);
        free(other);
        if (extra) {
            parts = realloc(parts, sizeof(*parts) * ((size_t)count + extra));
            memcpy(parts + count, more, sizeof(*parts) * extra);
            count += extra;
            free(more);
        }
        pap_list_write(sb_out, parts, count, sep_str, seplen, 1);
    }
    else if (OP_IS("map", 1, 1) || OP_IS("filter", 1, 1)) {
        int filter = oplen == sizeof("filter") - 1;
        int kept = 0;
        for (int i = 0; i < count; i++) {
            if (ctx->error_msg) { free(parts[i]); continue; }
            char *value = pap_list_eval(ctx, sym, raw_blocks[0], parts[i], NULL);
            if (!filter) {
                free(parts[i]);
                parts[kept++] = value;
            } else {
                if (*value) parts[kept++] = parts[i];
                else free(parts[i]);
                free(value);
            }
        }
        count = kept;
        pap_list_write(sb_out, parts, count, sep_str, seplen, 1);
    }
    else if (OP_IS("fold", 2, 2)) {
        char *acc = pap_process_sv(ctx, sym, raw_blocks[0]);
        for (int i = 0; i < count && !ctx->error_msg; i++) {
            char *next = pap_list_eval(ctx, sym, raw_blocks[1], parts[i], acc);
            free(acc);
            acc = next;
        }
        sb_append_n(sb_out, acc, strlen(acc));
        free(acc);
    }
    /* get: emit element at index */
    else if (OP_IS("get", 1, 1)) {
        if (block_count >= 1 && sb_out) {
            char *idx_str = pap_process_sv(ctx, sym, raw_blocks[0]);
            int idx = pap_list_normalize_idx(idx_str, count);
            if (idx >= 0) sb_append_n(sb_out, parts[idx], strlen(parts[idx]));
            free(idx_str);
        }
    }
    /* count: emit number of elements */
    else if (OP_IS("count", 0, 0)) {
        if (sb_out) {
            char nbuf[32];
            snprintf(nbuf, sizeof(nbuf), "%d", count);
            sb_append_n(sb_out, nbuf, strlen(nbuf));
        }
    }
    /* set: replace element at index */
    else if (OP_IS("set", 2, 2)) {
        if (block_count >= 2) {
            char *idx_str = pap_process_sv(ctx, sym, raw_blocks[0]);
            int idx = pap_list_normalize_idx(idx_str, count);
            free(idx_str);
            if (idx >= 0) {
                char *content = pap_process_sv(ctx, sym, raw_blocks[1]);
                free(parts[idx]);
                parts[idx] = content;
                mutated = 1;
            }
        }
    }
    /* push: append to end */
    else if (OP_IS("push", 1, 4)) {
        for (int i = 0; i < block_count; i++) {
            char *content = pap_process_sv(ctx, sym, raw_blocks[i]);
            parts = (char **)realloc(parts, sizeof(char *) * (size_t)(count + 1));
            parts[count++] = content;
            mutated = 1;
        }
    }
    /* pop: remove and emit last element */
    else if (OP_IS("pop", 0, 0)) {
        if (count > 0) {
            if (sb_out) sb_append_n(sb_out, parts[count-1], strlen(parts[count-1]));
            free(parts[count-1]);
            count--;
            mutated = 1;
        }
    }
    /* shift: remove and emit first element */
    else if (OP_IS("shift", 0, 0)) {
        if (count > 0) {
            if (sb_out) sb_append_n(sb_out, parts[0], strlen(parts[0]));
            free(parts[0]);
            if (count > 1) {
                memmove(parts, parts + 1, sizeof(char *) * (size_t)(count - 1));
            }
            count--;
            mutated = 1;
        }
    }
    /* unshift: prepend to front */
    else if (OP_IS("unshift", 1, 4)) {
        for (int i = block_count - 1; i >= 0; i--) {
            char *content = pap_process_sv(ctx, sym, raw_blocks[i]);
            parts = (char **)realloc(parts, sizeof(char *) * (size_t)(count + 1));
            memmove(parts + 1, parts, sizeof(char *) * (size_t)count);
            parts[0] = content;
            count++;
            mutated = 1;
        }
    }
    /* insert: insert before index */
    else if (OP_IS("insert", 2, 2)) {
        if (block_count >= 2) {
            char *idx_str = pap_process_sv(ctx, sym, raw_blocks[0]);
            int raw_idx = atoi(idx_str); free(idx_str);
            if (raw_idx < 0) raw_idx = count + raw_idx;
            if (raw_idx < 0) raw_idx = 0;
            if (raw_idx > count) raw_idx = count;
            char *content = pap_process_sv(ctx, sym, raw_blocks[1]);
            parts = (char **)realloc(parts, sizeof(char *) * (size_t)(count + 1));
            memmove(parts + raw_idx + 1, parts + raw_idx,
                    sizeof(char *) * (size_t)(count - raw_idx));
            parts[raw_idx] = content;
            count++;
            mutated = 1;
        }
    }
    /* remove: delete element at index */
    else if (OP_IS("remove", 1, 1)) {
        if (block_count >= 1 && count > 0) {
            char *idx_str = pap_process_sv(ctx, sym, raw_blocks[0]);
            int idx = pap_list_normalize_idx(idx_str, count);
            free(idx_str);
            if (idx >= 0) {
                free(parts[idx]);
                if (idx < count - 1) {
                    memmove(parts + idx, parts + idx + 1,
                            sizeof(char *) * (size_t)(count - idx - 1));
                }
                count--;
                mutated = 1;
            }
        }
    }
    /* swap: exchange two elements */
    else if (OP_IS("swap", 2, 2)) {
        if (block_count >= 2 && count > 1) {
            char *ia_str = pap_process_sv(ctx, sym, raw_blocks[0]);
            char *ib_str = pap_process_sv(ctx, sym, raw_blocks[1]);
            int ia = pap_list_normalize_idx(ia_str, count);
            int ib = pap_list_normalize_idx(ib_str, count);
            free(ia_str); free(ib_str);
            if (ia >= 0 && ib >= 0 && ia != ib) {
                char *tmp = parts[ia]; parts[ia] = parts[ib]; parts[ib] = tmp;
                mutated = 1;
            }
        }
    }
    /* reverse: invert element order */
    else if (OP_IS("reverse", 0, 0)) {
        if (count > 1) {
            for (int lo = 0, hi = count - 1; lo < hi; lo++, hi--) {
                char *tmp = parts[lo]; parts[lo] = parts[hi]; parts[hi] = tmp;
            }
            mutated = 1;
        }
    }
    /* join: emit list with a different separator (non-mutating) */
    else if (OP_IS("join", 1, 1)) {
        if (block_count >= 1 && sb_out) {
            char *new_sep = pap_process_sv(ctx, sym, raw_blocks[0]);
            pap_list_write(sb_out, parts, count, new_sep, strlen(new_sep), 0);
            free(new_sep);
        }
    }
    /* find: find pattern in list elements and emit WHOLE element */
    else if (OP_IS("find", 1, 1)) {
        if (block_count >= 1 && sb_out) {
            char *pat_str = pap_process_sv(ctx, sym, raw_blocks[0]);
            Pattern p; memset(&p, 0, sizeof(p)); parse_pattern_ex(pat_str, &p, sym);
            for (int i = 0; i < count; i++) {
                Match m; memset(&m, 0, sizeof(m)); m.ctx = ctx;
                for (int s = 0; parts[i][s]; s++) {
                    if (match_pattern(ctx, parts[i], (int)strlen(parts[i]), &p, s, &m)) {
                        sb_append_n(sb_out, parts[i], strlen(parts[i]));
                        free_match(&m);
                        free_pattern(&p); free(pat_str);
                        goto done;
                    }
                }
            }
            free_pattern(&p); free(pat_str);
        }
    }
    /* contains: find pattern and emit start index WITHIN the element */
    else if (OP_IS("contains", 1, 1)) {
        if (block_count >= 1 && sb_out) {
            char *pat_str = pap_process_sv(ctx, sym, raw_blocks[0]);
            Pattern p; memset(&p, 0, sizeof(p)); parse_pattern_ex(pat_str, &p, sym);
            for (int i = 0; i < count; i++) {
                Match m; memset(&m, 0, sizeof(m)); m.ctx = ctx;
                for (int s = 0; parts[i][s]; s++) {
                    if (match_pattern(ctx, parts[i], (int)strlen(parts[i]), &p, s, &m)) {
                        char nbuf[32]; snprintf(nbuf, sizeof(nbuf), "%d", m.start);
                        sb_append_n(sb_out, nbuf, strlen(nbuf));
                        free_match(&m);
                        free_pattern(&p); free(pat_str);
                        goto done;
                    }
                }
            }
            free_pattern(&p); free(pat_str);
        }
    }
    /* replace: find pattern in elements, replace it, emit old match, update var */
    else if (OP_IS("replace", 2, 2)) {
        if (block_count >= 2) {
            char *pat_str = pap_process_sv(ctx, sym, raw_blocks[0]);
            char *rep_str = pap_process_sv(ctx, sym, raw_blocks[1]);
            Pattern p; memset(&p, 0, sizeof(p)); parse_pattern_ex(pat_str, &p, sym);
            for (int i = 0; i < count; i++) {
                Match m; memset(&m, 0, sizeof(m)); m.ctx = ctx;
                for (int s = 0; parts[i][s]; s++) {
                    if (match_pattern(ctx, parts[i], (int)strlen(parts[i]), &p, s, &m)) {
                        if (sb_out) sb_append_n(sb_out, parts[i] + m.start, (size_t)(m.end - m.start));
                        char *r = apply_replacement_ex(rep_str, &m, sym);
                        size_t rl = strlen(r);
                        size_t cl = strlen(parts[i]);
                        size_t new_len = (size_t)m.start + rl + (cl - (size_t)m.end);
                        char *new_parts_i = (char *)malloc(new_len + 1);
                        memcpy(new_parts_i, parts[i], (size_t)m.start);
                        memcpy(new_parts_i + m.start, r, rl);
                        strcpy(new_parts_i + m.start + rl, parts[i] + m.end);
                        free(parts[i]); parts[i] = new_parts_i;
                        mutated = 1;
                        free(r); free_match(&m);
                        free_pattern(&p); free(pat_str); free(rep_str);
                        goto done;
                    }
                }
            }
            free_pattern(&p); free(pat_str); free(rep_str);
        }
    }

    /* slice: returns sub-list from start to end */
    else if (OP_IS("slice", 1, 2)) {
        if (block_count >= 1 && sb_out) {
            char *s1 = pap_process_sv(ctx, sym, raw_blocks[0]);
            int start = atoi(s1); free(s1);
            int end = count;
            if (block_count >= 2) {
                char *s2 = pap_process_sv(ctx, sym, raw_blocks[1]);
                end = atoi(s2); free(s2);
            }
            if (start < 0) start = count + start;
            if (end < 0) end = count + end;
            if (start < 0) start = 0;
            if (end > count) end = count;
            if (start < end) {
                pap_list_write(sb_out, parts + start, end - start, sep_str, seplen, 1);
            }
        }
    } else if (ctx->strict_depth) {
        pap_set_error(ctx, "$list: unknown operation $%.*s", (int)oplen, op);
    }
#undef OP_IS

done:
    /* Persist mutation back to variable */
    if (mutated) {
        StrBuf new_val; sb_init(&new_val);
        pap_list_write(&new_val, parts, count, sep_str, seplen, 1);
        pap_var_update(ctx, sym, name, nlen, new_val.data);
        sb_free(&new_val);
    }

    pap_list_free(parts, count);
}

/* =========================================================================
 * Internal process loop
 * ====================================================================== */

static Papagaio *g_lazy_ctx = NULL;
static void pap_close_lazy_ctx(void) { if (g_lazy_ctx) { papagaio_close(g_lazy_ctx); g_lazy_ctx = NULL; } }

static Papagaio *pap_get_lazy_ctx(void)
{
    if (!g_lazy_ctx) {
        g_lazy_ctx = papagaio_open();
        if (g_lazy_ctx) atexit(pap_close_lazy_ctx);
    }
    return g_lazy_ctx;
}

static char *pap_process_impl(const char *input,
                               const char *sigil, const char *open,
                               const char *close, va_list ap)
{
    Symbols sym = make_symbols(sigil, open, close);
    int rc = 0, rcap = 8;
    Rule *rules = (Rule *)malloc(sizeof(Rule) * rcap);

    while (1) {
        const char *pat = va_arg(ap, const char *); if (!pat) break;
        const char *rep = va_arg(ap, const char *);
        if (rc >= rcap) { rcap <<= 1; rules = (Rule *)realloc(rules, sizeof(Rule) * rcap); }
        parse_pattern_ex(pat, &rules[rc].pattern, &sym);
        rules[rc].replacement = rep; rc++;
    }

    StrBuf out; sb_init(&out);
    Papagaio *ctx = pap_get_lazy_ctx();
    char *prepared = pap_strdup(input);
    char *preprocessed = resolve_preprocessor(ctx, prepared, &sym); free(prepared);
    char *dispatched = dispatch_commands(ctx, preprocessed, &sym); free(preprocessed);

    const char *work = dispatched;
    int len = (int)strlen(work), pos = 0;

    while (pos < len) {
        int matched = 0;
        for (int i = 0; i < rc; i++) {
            Match m; m.ctx = ctx;
            if (match_pattern(ctx, work, len, &rules[i].pattern, pos, &m)) {
                char *r = apply_replacement_ex(rules[i].replacement, &m, &sym);
                sb_append_n(&out, r, (int)strlen(r)); free(r);
                pos = m.end; free_match(&m); matched = 1; break;
            }
        }
        if (!matched) sb_append_char(&out, work[pos++]);
    }

    free(dispatched);
    for (int i = 0; i < rc; i++) free_pattern(&rules[i].pattern);
    free(rules);

    char *result = (char *)malloc(out.len + 1);
    memcpy(result, out.data, out.len + 1);
    sb_free(&out);
    return result;
}

int papagaio_has_modifier(Papagaio *ctx, const char *name)
{
    if (!ctx || !name) return 0;
    for (int i = 0; i < ctx->mod_count; i++) {
        if (strcmp(ctx->modifiers[i].name, name) == 0) return 1;
    }
    return 0;
}

void papagaio_clear_modifiers(Papagaio *ctx)
{
    if (!ctx) return;
    for (int i = 0; i < ctx->mod_count; i++) {
        if (ctx->modifiers[i].name) {
            free(ctx->modifiers[i].name);
            ctx->modifiers[i].name = NULL;
        }
    }
    ctx->mod_count = 0;
}

int papagaio_register_command(Papagaio *ctx, const char *name, PapCommandHandler handler, void *ud)
{
    return papagaio_register_command_ex(ctx, name, handler, ud, PAP_COMMAND_RAW);
}

int papagaio_register_command_ex(Papagaio *ctx, const char *name, PapCommandHandler handler, void *ud, PapCommandMode mode)
{
    if (!ctx) return -1;
    if (!name || !handler) return -1;
    if (ctx->cmd_count >= ctx->cmd_cap) {
        ctx->cmd_cap = ctx->cmd_cap ? ctx->cmd_cap << 1 : 8;
        ctx->commands = (RegisteredCommand *)realloc(ctx->commands, sizeof(RegisteredCommand) * ctx->cmd_cap);
    }
    ctx->commands[ctx->cmd_count].name = pap_strdup(name);
    ctx->commands[ctx->cmd_count].handler = handler;
    ctx->commands[ctx->cmd_count].userdata = ud;
    ctx->commands[ctx->cmd_count].mode = mode;
    ctx->cmd_count++;
    return 0;
}

void papagaio_command_error(Papagaio *ctx, const char *name, const char *message)
{
    pap_set_error(ctx, "$%s: %s", name, message);
}


void papagaio_clear_commands(Papagaio *ctx)
{
    if (!ctx) return;
    for (int i = 0; i < ctx->cmd_count; i++) {
        if (ctx->commands[i].name) {
            free(ctx->commands[i].name);
            ctx->commands[i].name = NULL;
        }
    }
    ctx->cmd_count = 0;
}

int papagaio_register_modifier(Papagaio *ctx, const char *name, PapModifierHandler handler, void *ud)
{
    if (!ctx || !name || !handler) return -1;
    if (ctx->mod_count >= ctx->mod_cap) {
        ctx->mod_cap = ctx->mod_cap ? ctx->mod_cap << 1 : 8;
        ctx->modifiers = (RegisteredModifier *)realloc(ctx->modifiers, sizeof(RegisteredModifier) * ctx->mod_cap);
    }
    ctx->modifiers[ctx->mod_count].name = pap_strdup(name);
    ctx->modifiers[ctx->mod_count].handler = handler;
    ctx->modifiers[ctx->mod_count].userdata = ud;
    ctx->mod_count++;
    return 0;
}

void papagaio_add_finalizer(Papagaio *ctx, PapFinalizer fn, void *userdata) {
    if (!ctx || !fn) return;
    if (ctx->fin_count >= ctx->fin_cap) {
        ctx->fin_cap = ctx->fin_cap ? ctx->fin_cap * 2 : 4;
        ctx->finalizers = realloc(ctx->finalizers, ctx->fin_cap * sizeof(RegisteredFinalizer));
    }
    RegisteredFinalizer f;
    f.fn = fn;
    f.userdata = userdata;
    ctx->finalizers[ctx->fin_count++] = f;
}

/* =========================================================================
 * Public C API
 * ====================================================================== */

Papagaio *papagaio_open(void)
{
    Papagaio *ctx = (Papagaio *)malloc(sizeof(Papagaio));
    if (!ctx) return NULL;

    ctx->commands   = NULL; ctx->cmd_count = 0; ctx->cmd_cap = 0;
    ctx->modifiers  = NULL; ctx->mod_count = 0; ctx->mod_cap = 0;
    ctx->finalizers = NULL; ctx->fin_count = 0; ctx->fin_cap = 0;
    ctx->argc       = 0;    ctx->argv      = NULL;
    ctx->auto_export = 1;
    ctx->global_scope = (Scope *)malloc(sizeof(Scope));
    ctx->global_scope->rules = NULL;
    ctx->global_scope->rule_count = 0;
    ctx->global_scope->rule_cap = 0;
    ctx->global_scope->parent = NULL;
    ctx->current_scope = ctx->global_scope;
    ctx->depth = 0;
    ctx->disable_sandbox = 0;
    ctx->disable_patterns = 0;
    ctx->list_depth = 0;
    ctx->normalize_mode = 0;
    ctx->strict_depth = 0;
    ctx->error_msg = NULL;
    ctx->original_doc = NULL; ctx->original_len = 0;
    return ctx;
}

void papagaio_close(Papagaio *ctx)
{
    if (!ctx) return;
    for (int i = 0; i < ctx->fin_count; i++) {
        if (ctx->finalizers[i].fn)
            ctx->finalizers[i].fn(ctx->finalizers[i].userdata);
    }
    if (ctx->commands) {
        for (int i = 0; i < ctx->cmd_count; i++) {
            free((void*)ctx->commands[i].name);
        }
        free(ctx->commands);
    }
    if (ctx->modifiers) {
        for (int i = 0; i < ctx->mod_count; i++) {
            free((void*)ctx->modifiers[i].name);
        }
        free(ctx->modifiers);
    }
    free(ctx->finalizers);
    while (ctx->current_scope) {
        Scope *parent = ctx->current_scope->parent;
        clear_scope(ctx->current_scope);
        free(ctx->current_scope);
        ctx->current_scope = parent;
    }
    if (ctx->original_doc) free(ctx->original_doc);
    if (ctx->error_msg) free(ctx->error_msg);
    free(ctx);
}

void papagaio_set_args(Papagaio *ctx, int argc, char **argv)
{
    if (!ctx) return;
    ctx->argc = argc;
    ctx->argv = argv;
}

void papagaio_get_args(Papagaio *ctx, int *argc, char ***argv)
{
    if (!ctx) { if (argc) *argc = 0; if (argv) *argv = NULL; return; }
    if (argc) *argc = ctx->argc;
    if (argv) *argv = ctx->argv;
}

static int command_index(Papagaio *ctx, const char *name, size_t len)
{
    for (int i = 0; i < ctx->cmd_count; i++) {
        const char *key = ctx->commands[i].name;
        if (strlen(key) == len && !memcmp(key, name, len)) return i;
    }
    return -1;
}

int papagaio_has_command(Papagaio *ctx, const char *name)
{
    return ctx && name && command_index(ctx, name, strlen(name)) >= 0;
}

char *papagaio_process(const char *input, ...)
{
    va_list args; va_start(args, input);
    char *r = pap_process_impl(input, PAP_SIGIL, PAP_OPEN, PAP_CLOSE, args);
    va_end(args); return r;
}

char *papagaio_process_ex(const char *input, const char *sigil,
                          const char *open, const char *close, ...)
{
    va_list args; va_start(args, close);
    char *r = pap_process_impl(input, sigil, open, close, args);
    va_end(args); return r;
}

char *papagaio_process_pairs(Papagaio *ctx, const char *input,
                             const char **patterns, const char **repls,
                             int pair_count)
{
    (void)ctx;
    Symbols sym  = make_symbols(PAP_SIGIL, PAP_OPEN, PAP_CLOSE);
    Rule *rules  = (Rule *)malloc(sizeof(Rule) * (pair_count ? pair_count : 1));
    if (!rules) return NULL;

    for (int i = 0; i < pair_count; i++) {
        parse_pattern_ex(patterns[i], &rules[i].pattern, &sym);
        rules[i].replacement = repls[i];
    }

    StrBuf out; sb_init(&out);
    int len = (int)strlen(input), pos = 0;

    while (pos < len) {
        int matched = 0;
        for (int i = 0; i < pair_count; i++) {
            Match m; m.ctx = ctx;
            if (match_pattern(ctx, input, len, &rules[i].pattern, pos, &m)) {
                char *r = apply_replacement_ex(rules[i].replacement, &m, &sym);
                sb_append_n(&out, r, strlen(r)); free(r);
                pos = m.end; free_match(&m); matched = 1; break;
            }
        }
        if (!matched) sb_append_char(&out, input[pos++]);
    }

    for (int i = 0; i < pair_count; i++) free_pattern(&rules[i].pattern);
    free(rules);

    char *result = (char *)malloc(out.len + 1);
    if (!result) { sb_free(&out); return NULL; }
    memcpy(result, out.data, out.len + 1);
    sb_free(&out); return result;
}

static char *resolve_preprocessor(Papagaio *ctx, const char *src, Symbols *sym)
{
    StrBuf out; sb_init(&out);
    size_t i = 0, len = strlen(src);
    ScopeMode pending_scope = SCOPE_AUTO;

    while (i < len) {
        if (src[i] == '$') { /* FIXED SIGIL for preprocessor */
            size_t j = i + 1;
            size_t ks = j;
            while (j < len && (isalnum((unsigned char)src[j]) || src[j] == '_')) j++;
            size_t klen = j - ks;

            if ((klen == 6 && memcmp(src + ks, "global", 6) == 0) ||
                (klen == 5 && memcmp(src + ks, "local", 5) == 0)) {
                size_t next = j;
                if (next < len && str_pfx(src + next, sym->sigil)) {
                    size_t name_start = next + strlen(sym->sigil);
                    size_t name_end = name_start;
                    while (name_end < len && (isalnum((unsigned char)src[name_end]) || src[name_end] == '_')) name_end++;
                    if (name_end > name_start && name_end + strlen(sym->sigil) < len &&
                        str_pfx(src + name_end, sym->sigil)) {
                        size_t op_start = name_end + strlen(sym->sigil);
                        if (op_start + 4 <= len && memcmp(src + op_start, "from", 4) == 0) {
                            size_t block_start = op_start + 4;
                            while (block_start < len && isspace((unsigned char)src[block_start])) block_start++;
                            if (block_start < len && str_pfx(src + block_start, sym->open)) {
                                pending_scope = klen == 6 ? SCOPE_GLOBAL : SCOPE_LOCAL;
                                i = j;
                                continue;
                            }
                        }
                    }
                    size_t pattern_start = next + strlen(sym->sigil);
                    if (pattern_start + 7 <= len && memcmp(src + pattern_start, "pattern", 7) == 0) {
                        sb_append_n(&out, src + i, j - i);
                        i = j;
                        continue;
                    }
                }
            }

            if (klen == 7 && memcmp(src + ks, "pattern", 7) == 0) {
                /* Preprocess match block, skip/copy raw replacement block */
                size_t j_pat = j;
                while (j_pat < len && isspace((unsigned char)src[j_pat])) j_pat++;
                StrView so = { sym->open, strlen(sym->open) };
                StrView sc = { sym->close, strlen(sym->close) };
                if (j_pat < len && str_pfx(src + j_pat, sym->open)) {
                    StrView match_blk;
                    int next1 = extract_block(src, (int)j_pat, so, sc, &match_blk);
                    size_t k_pat = (size_t)next1;
                    while (k_pat < len && isspace((unsigned char)src[k_pat])) k_pat++;
                    if (k_pat < len && str_pfx(src + k_pat, sym->open)) {
                        StrView repl_blk;
                        int next2 = extract_block(src, (int)k_pat, so, sc, &repl_blk);
                        
                        /* Preprocess the match block recursively (preprocessor only, no rules) */
                        char *match_str = (char *)malloc(match_blk.len + 1);
                        memcpy(match_str, match_blk.ptr, match_blk.len);
                        match_str[match_blk.len] = '\0';
                        char *proc_match = resolve_preprocessor(ctx, match_str, sym);
                        free(match_str);
                        
                        /* Output: sigil + "pattern" + whitespace + open + proc_match + close + anything between blocks + second block raw */
                        sb_append_n(&out, src + i, j_pat - i);
                        sb_append_n(&out, sym->open, strlen(sym->open));
                        sb_append_n(&out, proc_match, strlen(proc_match));
                        sb_append_n(&out, sym->close, strlen(sym->close));
                        free(proc_match);
                        
                        sb_append_n(&out, src + next1, (size_t)next2 - (size_t)next1);
                        i = (size_t)next2;
                        continue;
                    }
                }
            }

            /* Handle ${value}$then/$else/$compare -- braced expression as flow input */
            if (klen == 0 && j < len && str_pfx(src + j, sym->open)) {
                StrView so_b = { sym->open,  strlen(sym->open)  };
                StrView sc_b = { sym->close, strlen(sym->close) };
                StrView blk_b;
                size_t jb = (size_t)extract_block(src, (int)j, so_b, sc_b, &blk_b);
                /* Check if followed by a flow op */
                if (jb < len && src[jb] == '$') {
                    size_t nj = jb + 1, njs = nj;
                    while (nj < len && (isalnum((unsigned char)src[nj]) || src[nj] == '_')) nj++;
                    size_t nfl = nj - njs;
                    if ((nfl == 7 && memcmp(src + njs, "compare",  7) == 0) ||
                        (nfl == 4 && memcmp(src + njs, "then",     4) == 0) ||
                        (nfl == 4 && memcmp(src + njs, "else",     4) == 0) ||
                        (nfl == 6 && memcmp(src + njs, "repeat",   6) == 0) ||
                        (nfl == 5 && memcmp(src + njs, "while",    5) == 0) ||
                        (nfl == 5 && memcmp(src + njs, "until",    5) == 0) ||
                        (nfl == 4 && memcmp(src + njs, "byte",     4) == 0) ||
                        (nfl == 4 && memcmp(src + njs, "find",     4) == 0) ||
                        (nfl == 8 && memcmp(src + njs, "includes", 8) == 0) ||
                        (nfl == 7 && memcmp(src + njs, "replace",  7) == 0)) {
                        /* Process block content as initial value */
                        char *cur_val = pap_process_sv(ctx, sym, blk_b);
                        size_t cp = jb;
                        StrView so_f = { sym->open,  strlen(sym->open)  };
                        StrView sc_f = { sym->close, strlen(sym->close) };
                        while (cp < len && src[cp] == '$') {
                            size_t j2 = cp + 1, ops = j2;
                            while (j2 < len && (isalnum((unsigned char)src[j2]) || src[j2] == '_')) j2++;
                            size_t opl = j2 - ops;
                            int is_cmp      = (opl == 7 && memcmp(src + ops, "compare",  7) == 0);
                            int is_then     = (opl == 4 && memcmp(src + ops, "then",     4) == 0);
                            int is_else     = (opl == 4 && memcmp(src + ops, "else",     4) == 0);
                            int is_repeat   = (opl == 6 && memcmp(src + ops, "repeat",   6) == 0);
                            int is_while    = (opl == 5 && memcmp(src + ops, "while",    5) == 0);
                            int is_until    = (opl == 5 && memcmp(src + ops, "until",    5) == 0);
                            int is_byte     = (opl == 4 && memcmp(src + ops, "byte",     4) == 0);
                            int is_find     = (opl == 4 && memcmp(src + ops, "find",     4) == 0);
                            int is_includes = (opl == 8 && memcmp(src + ops, "includes", 8) == 0);
                            int is_replace  = (opl == 7 && memcmp(src + ops, "replace",  7) == 0);
                            
                            if (!is_cmp && !is_then && !is_else && !is_repeat && !is_while && 
                                !is_until && !is_byte && !is_find && !is_includes && !is_replace) break;

                            size_t j3 = j2;
                            while (j3 < len && isspace((unsigned char)src[j3])) j3++;
                            if (j3 >= len || !str_pfx(src + j3, sym->open)) break;
                            StrView blk; j3 = (size_t)extract_block(src, (int)j3, so_f, sc_f, &blk);
                            char *arg = NULL;
                            if (is_cmp || is_byte || (is_then && *cur_val) || (is_else && !*cur_val))
                                arg = pap_process_sv(ctx, sym, blk);

                            if (is_cmp) {
                                if (strcmp(cur_val, arg) != 0) { free(cur_val); cur_val = pap_strdup(""); }
                            } else if (is_then) {
                                if (cur_val[0] != '\0') { free(cur_val); cur_val = arg; arg = NULL; }
                                else { free(cur_val); cur_val = pap_strdup(""); }
                            } else if (is_else) {
                                if (cur_val[0] == '\0') { free(cur_val); cur_val = arg; arg = NULL; }
                            } else if (is_byte) {
                                int code = atoi(arg);
                                char b[2] = {(char)code, '\0'};
                                free(cur_val); cur_val = pap_strdup(b);
                            } else if (is_find) {
                                char *pat_str = pap_process_sv(ctx, sym, blk);
                                Pattern p; memset(&p, 0, sizeof(p)); parse_pattern_ex(pat_str, &p, sym);
                                Match m; memset(&m, 0, sizeof(m)); m.ctx = ctx;
                                char *match_res = pap_strdup("");
                                for (int s = 0; cur_val[s]; s++) {
                                    if (match_pattern(ctx, cur_val, (int)strlen(cur_val), &p, s, &m)) {
                                        free(match_res);
                                        match_res = (char*)malloc((size_t)(m.end - m.start + 1));
                                        memcpy(match_res, cur_val + m.start, (size_t)(m.end - m.start));
                                        match_res[m.end - m.start] = '\0';
                                        free_match(&m);
                                        break;
                                    }
                                }
                                free(cur_val); cur_val = match_res;
                                free_pattern(&p); free(pat_str);
                            } else if (is_includes) {
                                char *pat_str = pap_process_sv(ctx, sym, blk);
                                Pattern p; memset(&p, 0, sizeof(p)); parse_pattern_ex(pat_str, &p, sym);
                                Match m; memset(&m, 0, sizeof(m)); m.ctx = ctx;
                                char *idx_res = pap_strdup("");
                                for (int s = 0; cur_val[s]; s++) {
                                    if (match_pattern(ctx, cur_val, (int)strlen(cur_val), &p, s, &m)) {
                                        free(idx_res);
                                        char nbuf[32]; snprintf(nbuf, sizeof(nbuf), "%d", m.start);
                                        idx_res = pap_strdup(nbuf);
                                        free_match(&m);
                                        break;
                                    }
                                }
                                free(cur_val); cur_val = idx_res;
                                free_pattern(&p); free(pat_str);
                            } else if (is_replace) {
                                char *pat_str = pap_process_sv(ctx, sym, blk);
                                while (j3 < len && isspace((unsigned char)src[j3])) j3++;
                                if (j3 < len && str_pfx(src + j3, sym->open)) {
                                    StrView rep_blk;
                                    j3 = (size_t)extract_block(src, (int)j3, so_f, sc_f, &rep_blk);
                                    char *rep_str = pap_process_sv(ctx, sym, rep_blk);
                                    Pattern p; memset(&p, 0, sizeof(p)); parse_pattern_ex(pat_str, &p, sym);
                                    Match m; memset(&m, 0, sizeof(m)); m.ctx = ctx;
                                    int replaced = 0;
                                    for (int s = 0; cur_val[s]; s++) {
                                        if (match_pattern(ctx, cur_val, (int)strlen(cur_val), &p, s, &m)) {
                                            char *old_match = (char*)malloc((size_t)(m.end - m.start + 1));
                                            memcpy(old_match, cur_val + m.start, (size_t)(m.end - m.start));
                                            old_match[m.end - m.start] = '\0';
                                            char *r = apply_replacement_ex(rep_str, &m, sym);
                                            size_t rl = strlen(r), cl = strlen(cur_val);
                                            size_t new_len = (size_t)m.start + rl + (cl - (size_t)m.end);
                                            char *new_val = (char *)malloc(new_len + 1);
                                            memcpy(new_val, cur_val, (size_t)m.start);
                                            memcpy(new_val + m.start, r, rl);
                                            strcpy(new_val + m.start + rl, cur_val + m.end);
                                            
                                            /* Persistent update if applicable */
                                            if (klen > 0) pap_var_update(ctx, sym, src + ks, klen, new_val);
                                            
                                            free(cur_val); cur_val = old_match;
                                            free(new_val); free(r); free_match(&m);
                                            replaced = 1; break;
                                        }
                                    }
                                    if (!replaced) {
                                        free(cur_val); cur_val = pap_strdup("");
                                    }
                                    free_pattern(&p); free(rep_str);
                                }
                                free(pat_str);
                            } else if (is_repeat) {
                                char *times_str = pap_process_sv(ctx, sym, blk);
                                int times = atoi(times_str); free(times_str);
                                while (j3 < len && isspace((unsigned char)src[j3])) j3++;
                                if (j3 < len && str_pfx(src + j3, sym->open)) {
                                    StrView code_blk;
                                    j3 = (size_t)extract_block(src, (int)j3, so_f, sc_f, &code_blk);
                                    for (int t = 0; t < times; t++) {
                                        char *tmp = pap_process_sv(ctx, sym, code_blk);
                                        free(tmp);
                                    }
                                }
                                free(cur_val); cur_val = pap_strdup("");
                            } else if (is_while || is_until) {
                                StrView pat_blk = blk;
                                char *pat_str = pap_process_sv(ctx, sym, pat_blk);
                                Pattern pat; parse_pattern_ex(pat_str, &pat, sym);
                                free(pat_str);
                                
                                while (j3 < len && isspace((unsigned char)src[j3])) j3++;
                                if (j3 < len && str_pfx(src + j3, sym->open)) {
                                    StrView code_blk;
                                    j3 = (size_t)extract_block(src, (int)j3, so_f, sc_f, &code_blk);
                                    StrBuf comb; sb_init(&comb);
                                    char *last_res = pap_strdup("");
                                    while (!ctx->error_msg) {
                                        char *iter = pap_process_sv(ctx, sym, code_blk);
                                        Match m; m.ctx = ctx;
                                        int matches = match_pattern(ctx, iter, (int)strlen(iter), &pat, 0, &m);
                                        if (matches) free_match(&m);
                                        
                                        if (is_while) {
                                            if (!matches) { free(iter); break; }
                                            free(last_res); last_res = iter;
                                        } else { /* until */
                                            sb_append_n(&comb, iter, strlen(iter));
                                            if (matches) { free(iter); break; }
                                            free(iter);
                                        }
                                    }
                                    free(cur_val);
                                    if (is_while) { cur_val = last_res; sb_free(&comb); }
                                    else { cur_val = pap_strdup(comb.data); sb_free(&comb); free(last_res); }
                                }
                                free_pattern(&pat);
                            }
                            if (arg) free(arg);
                            cp = j3;
                        }
                        sb_append_n(&out, cur_val, strlen(cur_val));
                        free(cur_val);
                        i = cp;
                        goto next_char;
                    }
                }
            }

            if (klen > 0) {
                /* $strict{...} logic: enable strict error handling only inside the block */
                if (klen == 6 && memcmp(src + ks, "strict", 6) == 0) {
                    size_t sj = j;
                    while (j < len && isspace((unsigned char)src[j])) j++;
                    if (j < len && str_pfx(src + j, sym->open)) {
                        StrView blk;
                        j = (size_t)extract_block(src, (int)j, (StrView){sym->open, strlen(sym->open)}, (StrView){sym->close, strlen(sym->close)}, &blk);
                        char *arg = (char*)malloc(blk.len + 1);
                        if (arg) {
                            memcpy(arg, blk.ptr, blk.len); arg[blk.len] = '\0';
                            int old_strict = ctx->strict_depth;
                            ctx->strict_depth++;
                            char *res = pap_process_text_impl(ctx, arg, blk.len, *sym);
                            ctx->strict_depth = old_strict;
                            if (res && !ctx->error_msg) sb_append_n(&out, res, strlen(res));
                            free(res);
                            free(arg);
                        }
                        i = j; continue;
                    }
                    j = sj;
                }

                /* 1. Dynamic Symbol Operators */
                if (klen == 5 && memcmp(src + ks, "sigil", 5) == 0) {
                    sb_append_n(&out, sym->sigil, strlen(sym->sigil));
                    if (j < len && src[j] == '$') { j++; while (j < len && isspace((unsigned char)src[j])) j++; }
                    i = j; continue;
                }
                if (klen == 4 && memcmp(src + ks, "open", 4) == 0) {
                    sb_append_n(&out, sym->open, strlen(sym->open));
                    if (j < len && src[j] == '$') { j++; while (j < len && isspace((unsigned char)src[j])) j++; }
                    i = j; continue;
                }
                if (klen == 5 && memcmp(src + ks, "close", 5) == 0) {
                    sb_append_n(&out, sym->close, strlen(sym->close));
                    if (j < len && src[j] == '$') { j++; while (j < len && isspace((unsigned char)src[j])) j++; }
                    i = j; continue;
                }
                if (klen == 6 && memcmp(src + ks, "marker", 6) == 0) {
                    sb_append_n(&out, sym->optional, strlen(sym->optional));
                    if (j < len && src[j] == '$') { j++; while (j < len && isspace((unsigned char)src[j])) j++; }
                    i = j; continue;
                }

                /* 2. Whitespace and Special Characters */
                if (klen == 5 && memcmp(src + ks, "space", 5) == 0) {
                    sb_append_char(&out, ' ');
                    if (j < len && src[j] == '$') { j++; while (j < len && isspace((unsigned char)src[j])) j++; }
                    i = j; continue;
                }
                if (klen == 7 && memcmp(src + ks, "newline", 7) == 0) {
                    sb_append_char(&out, '\n');
                    if (j < len && src[j] == '$') { j++; while (j < len && isspace((unsigned char)src[j])) j++; }
                    i = j; continue;
                }
                if (klen == 3 && memcmp(src + ks, "tab", 3) == 0) {
                    sb_append_char(&out, '\t');
                    if (j < len && src[j] == '$') { j++; while (j < len && isspace((unsigned char)src[j])) j++; }
                    i = j; continue;
                }
                if (klen == 5 && memcmp(src + ks, "ascii", 5) == 0) {
                    if (j < len && src[j] == '$') {
                        size_t ns = j + 1, ne = ns;
                        while (ne < len && isdigit((unsigned char)src[ne])) ne++;
                        if (ne > ns) {
                            int code = atoi(src + ns);
                            sb_append_char(&out, (char)code);
                            i = ne; continue;
                        }
                    } else {
                        while(j < len && isspace((unsigned char)src[j])) j++;
                        if (j < len && str_pfx(src + j, sym->open)) {
                            StrView blk;
                            int next = extract_block(src, (int)j, (StrView){sym->open, strlen(sym->open)}, (StrView){sym->close, strlen(sym->close)}, &blk);
                            char *arg = pap_process_sv(ctx, sym, blk);
                            int code = atoi(arg);
                            free(arg);
                            sb_append_char(&out, (char)code);
                            i = (size_t)next; continue;
                        }
                    }
                }

                /* Check for $NAME$from{...} assignment syntax */
                if (j < len && src[j] == '$') {
                    size_t j2 = j + 1;
                    if (j2 + 4 <= len && memcmp(src + j2, "from", 4) == 0) {
                        size_t ks_name = ks;
                        size_t name_len = j - ks;
                        size_t j_next = j2 + 4;
                        while(j_next < len && isspace((unsigned char)src[j_next])) j_next++;
                        
                        StrView so = { sym->open, strlen(sym->open) };
                        StrView sc = { sym->close, strlen(sym->close) };
                        if (j_next < len && str_pfx(src + j_next, sym->open)) {
                            StrView val_blk;
                            j_next = (size_t)extract_block(src, (int)j_next, so, sc, &val_blk);
                            char *processed_val = pap_process_text_impl(ctx, val_blk.ptr, val_blk.len, *sym);
                            ScopeMode assign_scope = pending_scope;
                            pending_scope = SCOPE_AUTO;
                            if (processed_val) {
                                char var_name[256];
                                size_t len_to_copy = name_len < 255 ? name_len : 255;
                                strncpy(var_name, src + ks_name, len_to_copy);
                                var_name[len_to_copy] = '\0';
                                
                                pap_var_assign(ctx, sym, var_name, len_to_copy, processed_val, assign_scope);
                                free(processed_val);
                            }
                            i = j_next; continue;
                        }
                    }
                }


                /* Check for $NAME$list{sep}$OP{...} list operations */
                char *list_value = NULL;
                if (j < len && src[j] == '$') {
                    size_t j2 = j + 1;
                    size_t ms = j2;
                    while (j2 < len && (isalnum((unsigned char)src[j2]) || src[j2] == '_')) j2++;
                    size_t mlen = j2 - ms;

                    if (mlen == 4 && memcmp(src + ms, "list", 4) == 0) {
                        /* Extract separator block */
                        size_t j3 = j2;
                        StrView so = { sym->open,  strlen(sym->open)  };
                        StrView sc = { sym->close, strlen(sym->close) };
                        while (j3 < len && isspace((unsigned char)src[j3])) j3++;
                        if (j3 < len && str_pfx(src + j3, sym->open)) {
                            StrView sep_blk;
                            j3 = (size_t)extract_block(src, (int)j3, so, sc, &sep_blk);
                            char *sep_str = pap_process_sv(ctx, sym, sep_blk);
                            
                            /* Look for next $command */
                            while (j3 < len && isspace((unsigned char)src[j3])) j3++;
                            if (j3 < len && src[j3] == '$') {
                                size_t ops = j3 + 1;
                                size_t j4 = ops;
                                while (j4 < len && (isalnum((unsigned char)src[j4]) || src[j4] == '_')) j4++;
                                size_t oplen = j4 - ops;
                                
                                /* Extract up to 4 argument blocks {a1}{a2}{a3}{a4} */
                                StrView blocks[4];
                                int bcount = 0;
                                size_t jb = j4;
                                while (bcount < 4) {
                                    size_t jb_saved = jb;
                                    while (jb < len && isspace((unsigned char)src[jb])) jb++;
                                    if (jb >= len || !str_pfx(src + jb, sym->open)) {
                                        jb = jb_saved; break;
                                    }
                                    jb = (size_t)extract_block(src, (int)jb, so, sc, &blocks[bcount++]);
                                }
                                
                                StrBuf result; sb_init(&result);
                                pap_list_op(ctx, sym, &result, src + ks, klen, sep_str, strlen(sep_str), src + ops, oplen, blocks, bcount);
                                list_value = result.data;
                                j = jb;
                            }
                            free(sep_str);
                        }
                    }
                }

                /* Evaluate a value command early only if it feeds a flow chain.
                   Otherwise preserve the host's command dispatch order. */
                int cmd_index = command_index(ctx, src + ks, klen);
                if (!list_value && cmd_index >= 0 && ctx->commands[cmd_index].mode == PAP_COMMAND_VALUE &&
                    !strcmp(sym->sigil, "$")) {
                    size_t end = j;
                    StrView so = {sym->open, strlen(sym->open)}, sc = {sym->close, strlen(sym->close)};
                    for (;;) {
                        size_t start = end;
                        while (start < len && isspace((unsigned char)src[start])) start++;
                        if (start >= len || !sv_pfx(src + start, so)) break;
                        StrView block;
                        end = (size_t)extract_block(src, (int)start, so, sc, &block);
                    }
                    size_t op = end;
                    if (str_pfx(src + end, "$then") || str_pfx(src + end, "$else")) op += 5;
                    else if (str_pfx(src + end, "$compare")) op += 8;
                    while (op < len && isspace((unsigned char)src[op])) op++;
                    if (op > end && sv_pfx(src + op, so)) {
                        list_value = pap_process_sv(ctx, sym, (StrView){src + i, end - i});
                        j = end;
                    }
                }

                /* ---- Flow control: $compare{}, $then{}, $else{} ----
                 * Three entry points:
                 *   A) $NAME$compare/then/else{...}  -- NAME is a known variable
                 *   B) standalone $then{...} / $else{...} / $compare{...} -- input = ""
                 *   C) $NAME$list{sep}$OP... -- input = emitted list result
                 *
                 * Semantics:
                 *   compare{B}: cur==B  → keep cur; cur!=B → cur=""
                 *   then{Y}   : cur!="" → cur=process(Y); cur=="" → cur=""
                 *   else{Y}   : cur=="" → cur=process(Y); cur!="" → pass cur through
                 *
                 * Multiple ops chain: $A$compare{B}$then{C}$else{D}
                 */
                {
                    int cur_is_then     = (klen == 4 && memcmp(src + ks, "then",     4) == 0);
                    int cur_is_else     = (klen == 4 && memcmp(src + ks, "else",     4) == 0);
                    int cur_is_compare  = (klen == 7 && memcmp(src + ks, "compare",  7) == 0);
                    int cur_is_repeat   = (klen == 6 && memcmp(src + ks, "repeat",   6) == 0);
                    int cur_is_while    = (klen == 5 && memcmp(src + ks, "while",    5) == 0);
                    int cur_is_until    = (klen == 5 && memcmp(src + ks, "until",    5) == 0);
                    int cur_is_byte     = (klen == 4 && memcmp(src + ks, "byte",     4) == 0);
                    int cur_is_find     = (klen == 4 && memcmp(src + ks, "find",     4) == 0);
                    int cur_is_contains = (klen == 8 && memcmp(src + ks, "contains", 8) == 0);
                    int cur_is_replace  = (klen == 7 && memcmp(src + ks, "replace",  7) == 0);
                    int cur_is_slice    = (klen == 5 && memcmp(src + ks, "slice",    5) == 0);
                    int cur_is_flow     = cur_is_then || cur_is_else || cur_is_compare ||
                                          cur_is_repeat || cur_is_while || cur_is_until || 
                                          cur_is_byte || cur_is_find || cur_is_contains || 
                                          cur_is_replace || cur_is_slice;

                    /* Check if current NAME is followed by a flow op */
                    int next_is_flow = 0;
                    if (!list_value && !cur_is_flow && j < len && src[j] == '$') {
                        size_t nj = j + 1, njs = nj;
                        while (nj < len && (isalnum((unsigned char)src[nj]) || src[nj] == '_')) nj++;
                        size_t nfl = nj - njs;
                        int is_flow = 0;
                        int is_conflicting = 0;
                        if ((nfl == 7 && memcmp(src + njs, "compare",  7) == 0) ||
                            (nfl == 4 && memcmp(src + njs, "then",     4) == 0) ||
                            (nfl == 4 && memcmp(src + njs, "else",     4) == 0) ||
                            (nfl == 6 && memcmp(src + njs, "repeat",   6) == 0) ||
                            (nfl == 5 && memcmp(src + njs, "while",    5) == 0) ||
                            (nfl == 5 && memcmp(src + njs, "until",    5) == 0) ||
                            (nfl == 4 && memcmp(src + njs, "byte",     4) == 0)) {
                            is_flow = 1;
                        } else if ((nfl == 4 && memcmp(src + njs, "find",     4) == 0) ||
                                   (nfl == 8 && memcmp(src + njs, "contains", 8) == 0) ||
                                   (nfl == 7 && memcmp(src + njs, "replace",  7) == 0) ||
                                   (nfl == 5 && memcmp(src + njs, "slice",    5) == 0)) {
                            is_flow = 1; is_conflicting = 1;
                        }
                        
                        if (is_flow) {
                            if (is_conflicting) {
                                char *v = pap_var_lookup(ctx, sym, src + ks, klen);
                                if (v) { next_is_flow = 1; free(v); }
                            } else {
                                next_is_flow = 1;
                            }
                        }
                    }

                    if (list_value || cur_is_flow || next_is_flow) {
                        StrView so_f = { sym->open,  strlen(sym->open)  };
                        StrView sc_f = { sym->close, strlen(sym->close) };

                        /* Determine initial value and where the chain starts */
                        char *cur_val;
                        size_t cp; /* position in src where we scan flow ops */

                        int persist = !list_value && !cur_is_flow;
                        if (list_value) {
                            cur_val = list_value;
                            cp = j;
                        } else if (cur_is_flow) {
                            cur_val = pap_strdup("");
                            cp = i; /* Start from the current $ to pick up the first op */
                        } else {
                            cur_val = pap_var_lookup(ctx, sym, src + ks, klen);
                            if (!cur_val) cur_val = pap_strdup("");
                            cp = j; /* Start from the $ after the name */
                        }



                        while (cp < len && src[cp] == '$') {
                            size_t j2 = cp + 1, ops = j2;
                            while (j2 < len && (isalnum((unsigned char)src[j2]) || src[j2] == '_')) j2++;
                            size_t opl = j2 - ops;

                            int is_cmp      = (opl == 7 && memcmp(src + ops, "compare",  7) == 0);
                            int is_then     = (opl == 4 && memcmp(src + ops, "then",     4) == 0);
                            int is_else     = (opl == 4 && memcmp(src + ops, "else",     4) == 0);
                            int is_repeat   = (opl == 6 && memcmp(src + ops, "repeat",   6) == 0);
                            int is_while    = (opl == 5 && memcmp(src + ops, "while",    5) == 0);
                            int is_until    = (opl == 5 && memcmp(src + ops, "until",    5) == 0);
                            int is_byte     = (opl == 4 && memcmp(src + ops, "byte",     4) == 0);
                            int is_find     = (opl == 4 && memcmp(src + ops, "find",     4) == 0);
                            int is_contains = (opl == 8 && memcmp(src + ops, "contains", 8) == 0);
                            int is_replace  = (opl == 7 && memcmp(src + ops, "replace",  7) == 0);
                            int is_slice    = (opl == 5 && memcmp(src + ops, "slice",    5) == 0);
                            
                            if (!is_cmp && !is_then && !is_else && !is_repeat && !is_while && 
                                !is_until && !is_byte && !is_find && !is_contains && !is_replace && !is_slice) break;

                            /* Consume optional whitespace, then expect a block */
                            size_t j3 = j2;
                            while (j3 < len && isspace((unsigned char)src[j3])) j3++;
                            if (j3 >= len || !str_pfx(src + j3, sym->open)) break;

                            StrView blk;
                            j3 = (size_t)extract_block(src, (int)j3, so_f, sc_f, &blk);
                            char *arg = NULL;
                            if (is_cmp || is_byte || (is_then && *cur_val) || (is_else && !*cur_val))
                                arg = pap_process_sv(ctx, sym, blk);

                            if (is_cmp) {
                                if (strcmp(cur_val, arg) != 0) { free(cur_val); cur_val = pap_strdup(""); }
                            } else if (is_then) {
                                if (cur_val[0] != '\0') { free(cur_val); cur_val = arg; arg = NULL; }
                                else { free(cur_val); cur_val = pap_strdup(""); }
                            } else if (is_else) {
                                if (cur_val[0] == '\0') { free(cur_val); cur_val = arg; arg = NULL; }
                            } else if (is_byte) {
                                int code = atoi(arg);
                                size_t cl = strlen(cur_val);
                                char *nv = (char*)realloc(cur_val, cl + 2);
                                if (nv) { 
                                    cur_val = nv; cur_val[cl] = (char)code; cur_val[cl+1] = '\0'; 
                                    /* Persist back to variable if we have a name */
                                    if (persist) {
                                        pap_var_update(ctx, sym, src + ks, klen, cur_val);
                                    }
                                }
                            } else if (is_find) {
                                char *pat_str = pap_process_sv(ctx, sym, blk);
                                Pattern p; memset(&p, 0, sizeof(p)); parse_pattern_ex(pat_str, &p, sym);
                                Match m; memset(&m, 0, sizeof(m)); m.ctx = ctx;
                                char *match_res = pap_strdup("");
                                for (int s = 0; cur_val[s]; s++) {
                                    if (match_pattern(ctx, cur_val, (int)strlen(cur_val), &p, s, &m)) {
                                        free(match_res);
                                        match_res = (char*)malloc((size_t)(m.end - m.start + 1));
                                        memcpy(match_res, cur_val + m.start, (size_t)(m.end - m.start));
                                        match_res[m.end - m.start] = '\0';
                                        free_match(&m);
                                        break;
                                    }
                                }
                                free(cur_val); cur_val = match_res;
                                free_pattern(&p); free(pat_str);
                            } else if (is_slice) {
                                char *s1 = pap_process_sv(ctx, sym, blk);
                                int start = atoi(s1); free(s1);
                                int end = (int)strlen(cur_val);

                                /* Look for second block {end} */
                                size_t j2_sl = j3;
                                while (j2_sl < len && isspace((unsigned char)src[j2_sl])) j2_sl++;
                                if (j2_sl < len && str_pfx(src + j2_sl, sym->open)) {
                                    StrView blk2;
                                    j3 = (size_t)extract_block(src, (int)j2_sl, so_f, sc_f, &blk2);
                                    char *s2 = pap_process_sv(ctx, sym, blk2);
                                    end = atoi(s2); free(s2);
                                }

                                int len_cv = (int)strlen(cur_val);
                                if (start < 0) start = len_cv + start;
                                if (end < 0) end = len_cv + end;
                                if (start < 0) start = 0;
                                if (end > len_cv) end = len_cv;
                                char *slice_res = pap_strdup("");
                                if (start < end) {
                                    slice_res = (char*)malloc((size_t)(end - start + 1));
                                    memcpy(slice_res, cur_val + start, (size_t)(end - start));
                                    slice_res[end - start] = '\0';
                                }
                                free(cur_val); cur_val = slice_res;
                            } else if (is_contains) {
                                char *pat_str = pap_process_sv(ctx, sym, blk);
                                Pattern p; memset(&p, 0, sizeof(p)); parse_pattern_ex(pat_str, &p, sym);
                                Match m; memset(&m, 0, sizeof(m)); m.ctx = ctx;
                                char *idx_res = pap_strdup("");
                                for (int s = 0; cur_val[s]; s++) {
                                    if (match_pattern(ctx, cur_val, (int)strlen(cur_val), &p, s, &m)) {
                                        free(idx_res);
                                        char nbuf[32]; snprintf(nbuf, sizeof(nbuf), "%d", m.start);
                                        idx_res = pap_strdup(nbuf);
                                        free_match(&m);
                                        break;
                                    }
                                }
                                free(cur_val); cur_val = idx_res;
                                free_pattern(&p); free(pat_str);
                            } else if (is_replace) {
                                char *pat_str = pap_process_sv(ctx, sym, blk);
                                while (j3 < len && isspace((unsigned char)src[j3])) j3++;
                                if (j3 < len && str_pfx(src + j3, sym->open)) {
                                    StrView rep_blk;
                                    j3 = (size_t)extract_block(src, (int)j3, so_f, sc_f, &rep_blk);
                                    char *rep_str = pap_process_sv(ctx, sym, rep_blk);
                                    Pattern p; memset(&p, 0, sizeof(p)); parse_pattern_ex(pat_str, &p, sym);
                                    Match m; memset(&m, 0, sizeof(m)); m.ctx = ctx;
                                    int replaced = 0;
                                    for (int s = 0; cur_val[s]; s++) {
                                        if (match_pattern(ctx, cur_val, (int)strlen(cur_val), &p, s, &m)) {
                                            char *old_match = (char*)malloc((size_t)(m.end - m.start + 1));
                                            memcpy(old_match, cur_val + m.start, (size_t)(m.end - m.start));
                                            old_match[m.end - m.start] = '\0';
                                            char *r = apply_replacement_ex(rep_str, &m, sym);
                                            size_t rl = strlen(r), cl = strlen(cur_val);
                                            size_t new_len = (size_t)m.start + rl + (cl - (size_t)m.end);
                                            char *new_val = (char *)malloc(new_len + 1);
                                            memcpy(new_val, cur_val, (size_t)m.start);
                                            memcpy(new_val + m.start, r, rl);
                                            strcpy(new_val + m.start + rl, cur_val + m.end);
                                            
                                            /* Persistent update if applicable */
                                            if (persist) pap_var_update(ctx, sym, src + ks, klen, new_val);
                                            
                                            free(cur_val); cur_val = old_match;
                                            free(new_val); free(r); free_match(&m);
                                            replaced = 1; break;
                                        }
                                    }
                                    if (!replaced) {
                                        free(cur_val); cur_val = pap_strdup("");
                                    }
                                    free_pattern(&p); free(rep_str);
                                }
                                free(pat_str);
                            } else if (is_repeat) {
                                char *times_str = pap_process_sv(ctx, sym, blk);
                                int times = atoi(times_str); free(times_str);
                                while (j3 < len && isspace((unsigned char)src[j3])) j3++;
                                if (j3 < len && str_pfx(src + j3, sym->open)) {
                                    StrView code_blk;
                                    j3 = (size_t)extract_block(src, (int)j3, so_f, sc_f, &code_blk);
                                    for (int t = 0; t < times; t++) {
                                        char *tmp = pap_process_sv(ctx, sym, code_blk);
                                        free(tmp);
                                    }
                                }
                                free(cur_val); cur_val = pap_strdup("");
                            } else if (is_while) {
                                StrView pat_blk = blk;
                                char *pat_str = pap_process_sv(ctx, sym, pat_blk);
                                Pattern pat; parse_pattern_ex(pat_str, &pat, sym);
                                
                                while (j3 < len && isspace((unsigned char)src[j3])) j3++;
                                if (j3 < len && str_pfx(src + j3, sym->open)) {
                                    StrView code_blk;
                                    j3 = (size_t)extract_block(src, (int)j3, so_f, sc_f, &code_blk);
                                    char *last_res = pap_strdup("");
                                    while (!ctx->error_msg) {
                                        char *iter = pap_process_sv(ctx, sym, code_blk);
                                        Match m; m.ctx = ctx;
                                        int matches = match_pattern(ctx, iter, (int)strlen(iter), &pat, 0, &m);
                                        if (matches) free_match(&m);
                                        
                                        if (!matches) { free(iter); break; }
                                        free(last_res); last_res = iter;
                                    }
                                    free(cur_val);
                                    cur_val = last_res;
                                }
                                free_pattern(&pat);
                                free(pat_str);
                            } else if (is_until) {
                                StrView pat_blk = blk;
                                char *pat_str = pap_process_sv(ctx, sym, pat_blk);
                                Pattern pat; parse_pattern_ex(pat_str, &pat, sym);
                                
                                while (j3 < len && isspace((unsigned char)src[j3])) j3++;
                                if (j3 < len && str_pfx(src + j3, sym->open)) {
                                    StrView code_blk;
                                    j3 = (size_t)extract_block(src, (int)j3, so_f, sc_f, &code_blk);
                                    char *last_res = pap_strdup("");
                                    while (!ctx->error_msg) {
                                        char *iter = pap_process_sv(ctx, sym, code_blk);
                                        Match m; m.ctx = ctx;
                                        int matches = match_pattern(ctx, iter, (int)strlen(iter), &pat, 0, &m);
                                        if (matches) free_match(&m);
                                        
                                        if (matches) { 
                                            free(last_res); last_res = iter;
                                            break; 
                                        }
                                        free(last_res); last_res = iter;
                                    }
                                    free(cur_val);
                                    cur_val = last_res;
                                }
                                free_pattern(&pat);
                                free(pat_str);
                            }
                             if (arg) free(arg);
                            cp = j3;
                        }

                        sb_append_n(&out, cur_val, strlen(cur_val));
                        free(cur_val);
                        if (cp == i) sb_append_char(&out, src[cp++]);
                        i = cp;
                        goto next_char;
                    }
                }

                int is_sym = (klen == 13 && memcmp(src + ks, "changesymbols", 13) == 0);
                
                if (is_sym) {
                    size_t saved_j = j;
                    while (j < len && isspace((unsigned char)src[j])) j++;
                    if (j < len && src[j] == '{') {
                        StrView b1, b2, b3, b4;
                        if (is_sym) {
                            int next1 = extract_block(src, (int)j, (StrView){"{",1}, (StrView){"}",1}, &b1);
                            size_t j2 = (size_t)next1; while (j2 < len && isspace((unsigned char)src[j2])) j2++;
                            if (j2 < len && src[j2] == '{') {
                                int next2 = extract_block(src, (int)j2, (StrView){"{",1}, (StrView){"}",1}, &b2);
                                size_t j3 = (size_t)next2; while (j3 < len && isspace((unsigned char)src[j3])) j3++;
                                if (j3 < len && src[j3] == '{') {
                                    int next3 = extract_block(src, (int)j3, (StrView){"{",1}, (StrView){"}",1}, &b3);
                                    size_t j4 = (size_t)next3; while (j4 < len && isspace((unsigned char)src[j4])) j4++;
                                    if (j4 < len && src[j4] == '{') {
                                        int next4 = extract_block(src, (int)j4, (StrView){"{",1}, (StrView){"}",1}, &b4);
                                        StrView t1 = trim_sv(b1), t2 = trim_sv(b2), t3 = trim_sv(b3), t4 = trim_sv(b4);
                                        
                                        if (t1.len > 0 && t1.len < 16) {
                                            memcpy(sym->sigil, t1.ptr, t1.len); sym->sigil[t1.len] = '\0';
                                        }
                                        if (t2.len > 0 && t2.len < 16 && t3.len > 0 && t3.len < 16) {
                                            memcpy(sym->open,  t2.ptr, t2.len); sym->open[t2.len]  = '\0';
                                            memcpy(sym->close, t3.ptr, t3.len); sym->close[t3.len] = '\0';
                                        }
                                        if (t4.len > 0 && t4.len < 16) {
                                            memcpy(sym->optional, t4.ptr, t4.len);
                                            sym->optional[t4.len] = '\0';
                                        }
                                        i = (size_t)next4; continue;
                                    }
                                }
                            }
                        }
                    }
                    j = saved_j; /* restore if blocks didn't match perfectly */
                }

                if (klen == 4 && memcmp(src + ks, "args", 4) == 0 && j < len && src[j] == '$') {
                    j++; /* skip the second $ in $args$ */
                    size_t start = j;
                    while (j < len && (isalnum((unsigned char)src[j]) || src[j] == '_')) j++;
                    size_t vlen = j - start;
                    if (vlen > 0) {
                        int resolved = 0;
                        if (isdigit((unsigned char)src[start])) {
                            /* $args$0 = argv[1] (script name), $args$1 = argv[2], etc. */
                            int idx = atoi(src + start);
                            if (ctx && idx >= 0 && (idx + 1) < ctx->argc) {
                                sb_append_n(&out, ctx->argv[idx + 1], strlen(ctx->argv[idx + 1]));
                                resolved = 1;
                            }
                        } else if (vlen == 5 && memcmp(src + start, "count", 5) == 0) {
                            /* $args$count = total number of args (not counting argv[0], the binary) */
                            char nbuf[32];
                            int count = ctx ? (ctx->argc > 1 ? ctx->argc - 1 : 0) : 0;
                            snprintf(nbuf, sizeof(nbuf), "%d", count);
                            sb_append_n(&out, nbuf, strlen(nbuf));
                            resolved = 1;
                        } else if (vlen == 3 && memcmp(src + start, "all", 3) == 0) {
                            /* $args$all = all args from index 2 onwards (skip binary and script) */
                            if (ctx) {
                                for (int k = 2; k < ctx->argc; k++) {
                                    sb_append_n(&out, ctx->argv[k], strlen(ctx->argv[k]));
                                    if (k + 1 < ctx->argc) sb_append_char(&out, ' ');
                                }
                                resolved = 1;
                            }
                        } else {
                            /* Named variable: scan argv for NAME=VALUE */
                            if (ctx && ctx->argv) {
                                for (int k = ctx->argc - 1; k >= 0; k--) {
                                    const char *arg = ctx->argv[k];
                                    if (strncmp(arg, src + start, vlen) == 0 && arg[vlen] == '=') {
                                        /* Append the value part, but stop at any control char */
                                        const char *val = arg + vlen + 1;
                                        sb_append_n(&out, val, strlen(val));
                                        resolved = 1;
                                        break;
                                    }
                                }
                            }
                        }
                        if (resolved) { i = j; continue; }
                        /* Not resolved: emit literally so it remains visible */
                        sb_append_n(&out, src + i, j - i);
                        i = j; goto next_char;
                    }
                }

                /* Bare $args (without second $) = alias for $args$all */
                if (klen == 4 && memcmp(src + ks, "args", 4) == 0 &&
                    (j >= len || src[j] != '$')) {
                    if (ctx && ctx->argc > 2) {
                        for (int k = 2; k < ctx->argc; k++) {
                            sb_append_n(&out, ctx->argv[k], strlen(ctx->argv[k]));
                            if (k + 1 < ctx->argc) sb_append_char(&out, ' ');
                        }
                    }
                    i = j; goto next_char;
                }

                /* Resolve complete identifiers in a list body before adjacent
                   values run together. In $acc$a, $a must not match $acc. */
                if (ctx->list_depth && strcmp(sym->sigil, "$") == 0) {
                    char *value = pap_var_lookup(ctx, sym, src + ks, klen);
                    if (value) {
                        sb_append_n(&out, value, strlen(value));
                        free(value);
                        i = j;
                        continue;
                    }
                }

                /* Direct Variable Support: $NAME aliasing $args$NAME
                   Only resolve if it's not a known command or preprocessor directive */
                int is_cmd = cmd_index >= 0 || (klen == 8 && memcmp(src + ks, "document", 8) == 0);

                if (!is_cmd && ctx && ctx->argv) {
                    for (int k = ctx->argc - 1; k >= 0; k--) {
                        const char *arg = ctx->argv[k];
                        if (strncmp(arg, src + ks, klen) == 0 && arg[klen] == '=') {
                            /* Sanitized direct-variable expansion: skip control chars */
                            const char *val = arg + klen + 1;
                            sb_append_n(&out, val, strlen(val));
                            i = j; goto next_char;
                        }
                    }
                }
            }
        }
        sb_append_char(&out, src[i++]);
    next_char:;
    }
    return out.data;
}

static char *dispatch_nested(Papagaio *ctx, const char *src, const Symbols *sym, int depth)
{
    if (!ctx || !src) return src ? pap_strdup(src) : NULL;
    if (depth > 64) {
        pap_set_error(ctx, "command nesting exceeds 64 levels");
        return pap_strdup("");
    }
    StrBuf out; sb_init(&out);
    size_t i = 0, len = strlen(src);
    size_t sl = strlen(sym->sigil);
    char sigil = sym->sigil[0];
    StrView so = { sym->open,  strlen(sym->open)  };
    StrView sc = { sym->close, strlen(sym->close) };

    while (i < len && !ctx->error_msg) {
        if (src[i] == sigil && str_pfx(src + i, sym->sigil)) {
            size_t j = i + sl;
            size_t ks = j;
            while (j < len && (isalnum((unsigned char)src[j]) || src[j] == '_')) j++;
            size_t klen = j - ks;

            if (klen > 0) {
                int found = command_index(ctx, src + ks, klen);
                if (depth && (found < 0 || ctx->commands[found].mode != PAP_COMMAND_VALUE)) {
                    sb_append_n(&out, src + i, j - i);
                    i = j;
                    continue;
                }

                if (found >= 0) {
                    char *vargv[32]; size_t vargl[32]; int vargc = 0;
                    while (vargc < 32 && !ctx->error_msg) {
                        size_t sj = j;
                        while(j < len && isspace((unsigned char)src[j])) j++;
                        if (j < len && sv_pfx(src + j, so)) {
                            StrView blk; j = (size_t)extract_block(src, (int)j, so, sc, &blk);
                            char *arg = (char*)malloc(blk.len + 1);
                            if (!arg) { pap_set_error(ctx, "command argument allocation failed"); break; }
                            memcpy(arg, blk.ptr, blk.len); arg[blk.len] = '\0';
                            if (ctx->commands[found].mode == PAP_COMMAND_VALUE && strchr(arg, sigil)) {
                                char *nested = dispatch_nested(ctx, arg, sym, depth + 1);
                                free(arg);
                                arg = nested;
                                if (!arg) { pap_set_error(ctx, "command evaluation failed"); break; }
                            }
                            vargv[vargc] = arg; vargl[vargc] = strlen(arg); vargc++;
                        } else { j = sj; break; }
                    }
                    RegisteredCommand *cmd = &ctx->commands[found];
                    char *res = ctx->error_msg ? NULL : cmd->handler(ctx, cmd->name, vargc, (const char **)vargv, vargl, cmd->userdata);
                    if (res) { sb_append_n(&out, res, strlen(res)); free(res); }
                    for (int ci = 0; ci < vargc; ci++) if (vargv[ci]) free(vargv[ci]);
                    i = j; continue;
                }
                
                /* $once{...} logic */
                if (klen == 4 && memcmp(src + ks, "once", 4) == 0) {
                    size_t sj = j;
                    while(j < len && isspace((unsigned char)src[j])) j++;
                    if (j < len && sv_pfx(src + j, so)) {
                        StrView blk; j = (size_t)extract_block(src, (int)j, so, sc, &blk);
                        char *arg = (char*)malloc(blk.len + 1);
                        if (arg) {
                            memcpy(arg, blk.ptr, blk.len); arg[blk.len] = '\0';
                            ctx->disable_patterns++;
                            char *res = papagaio_process_text(ctx, arg, blk.len);
                            ctx->disable_patterns--;
                            if (res) { sb_append_n(&out, res, strlen(res)); free(res); }
                            free(arg);
                        }
                        i = j; continue;
                    }
                    j = sj;
                }

                /* $normalize logic */
                if (klen == 9 && memcmp(src + ks, "normalize", 9) == 0) {
                    size_t sj = j;
                    while(j < len && isspace((unsigned char)src[j])) j++;
                    if (j < len && sv_pfx(src + j, so)) {
                        StrView blk; j = (size_t)extract_block(src, (int)j, so, sc, &blk);
                        char *arg = (char*)malloc(blk.len + 1);
                        if (arg) {
                            memcpy(arg, blk.ptr, blk.len); arg[blk.len] = '\0';
                            int old_norm = ctx->normalize_mode;
                            ctx->normalize_mode = 1;
                            char *res = papagaio_process_text(ctx, arg, blk.len);
                            ctx->normalize_mode = old_norm;
                            if (res) { sb_append_n(&out, res, strlen(res)); free(res); }
                            free(arg);
                        }
                        i = j; continue;
                    }
                    j = sj;
                }

                /* $document logic */
                if (klen == 8 && memcmp(src + ks, "document", 8) == 0) {
                    if (j < len && src[j] == '$') {
                        j++;
                        size_t s2 = j;
                        while (j < len && (isalnum((unsigned char)src[j]) || src[j] == '_')) j++;
                        size_t vlen = j - s2;
                        if (vlen == 8 && memcmp(src + s2, "original", 8) == 0) {
                            if (ctx && ctx->original_doc) sb_append_n(&out, ctx->original_doc, strlen(ctx->original_doc));
                        } else if (vlen == 7 && memcmp(src + s2, "current", 7) == 0) {
                            sb_append_n(&out, src, strlen(src));
                        } else {
                            sb_append_n(&out, src, strlen(src));
                        }
                    } else {
                        sb_append_n(&out, src, strlen(src));
                    }
                    i = j; continue;
                }
            }
        }
        sb_append_char(&out, src[i++]);
    }
    
    char *result = pap_strdup(out.data);
    sb_free(&out);

    if (depth) return result;
    /* Pass 2: Automatic Export Attributes for papagaio_ functions */
    /* We look for "papagaio_" and if it looks like a definition at the start of a word, 
       we prepend visibility attribute. */
    if (ctx && ctx->auto_export) {
        StrBuf out2; sb_init(&out2);
        size_t rl = strlen(result);
        for (size_t k = 0; k < rl; k++) {
            if (k + 9 < rl && memcmp(result + k, "papagaio_", 9) == 0) {
                /* Check context: preceded by whitespace/type and followed by '(' later?
                   A simple heuristic: if it's at start of line or preceded by ' ' or '*' or '}' */
                int is_def = (k == 0 || result[k-1] == ' ' || result[k-1] == '\t' || result[k-1] == '\n' || result[k-1] == '*' || result[k-1] == '}');
                if (is_def) {
                    /* Check if it's a function call or definition. 
                       We search forward for '(' before ';' or '='. */
                    int looks_like_func = 0;
                    for (size_t m = k + 9; m < rl && m < k + 128; m++) {
                        if (result[m] == '(') { looks_like_func = 1; break; }
                        if (result[m] == ';' || result[m] == '=' || result[m] == '{') break;
                    }
                    if (looks_like_func) {
                        sb_append_n(&out2, "__attribute__((visibility(\"default\"))) ", 39);
                    }
                }
            }
            sb_append_char(&out2, result[k]);
        }
        free(result);
        result = pap_strdup(out2.data);
        sb_free(&out2);
    }

    return result;
}

typedef struct {
    int priority;
    size_t start;
    size_t end;
    char *content;
    char *result;
    int is_priority_block;
    int original_index;
} PChunk;

static int compare_pchunks_priority(const void *a, const void *b) {
    const PChunk *ca = (const PChunk *)a;
    const PChunk *cb = (const PChunk *)b;
    if (ca->priority < cb->priority) return -1;
    if (ca->priority > cb->priority) return 1;
    return ca->original_index - cb->original_index;
}

static int compare_pchunks_original(const void *a, const void *b) {
    const PChunk *ca = (const PChunk *)a;
    const PChunk *cb = (const PChunk *)b;
    return (int)ca->original_index - (int)cb->original_index;
}

static char *handle_priorities(Papagaio *ctx, const char *src, size_t len, const Symbols *sym) {
    size_t i = 0;
    size_t last_pos = 0;
    size_t sl = strlen(sym->sigil);
    
    PChunk *chunks = NULL;
    int chunk_count = 0;
    int chunk_cap = 0;
    int found_any = 0;

    while (i < len) {
        int is_prio = (i + sl + 8 + sl < len && 
                       memcmp(src + i, sym->sigil, sl) == 0 &&
                       memcmp(src + i + sl, "priority", 8) == 0 &&
                       memcmp(src + i + sl + 8, sym->sigil, sl) == 0);
        int is_never = (i + sl + 5 < len && 
                        memcmp(src + i, sym->sigil, sl) == 0 &&
                        memcmp(src + i + sl, "never", 5) == 0);

        if (is_prio || is_never) {
            size_t ps = i;
            size_t j = i + sl + (is_prio ? 8 + sl : 5);
            int prio = 0;
            int valid_syntax = 0;
            
            if (is_prio) {
                if (j + 3 <= len && memcmp(src + j, "max", 3) == 0) {
                    prio = INT_MIN + 1;
                    j += 3;
                    valid_syntax = 1;
                } else if (j + 3 <= len && memcmp(src + j, "min", 3) == 0) {
                    prio = INT_MAX - 1;
                    j += 3;
                    valid_syntax = 1;
                } else {
                    int sign = 1;
                    if (j < len && src[j] == '-') {
                        sign = -1;
                        j++;
                    }
                    while (j < len && isdigit((unsigned char)src[j])) {
                        prio = prio * 10 + (src[j] - '0');
                        j++;
                        valid_syntax = 1;
                    }
                    prio *= sign;
                }
            } else {
                valid_syntax = 1; // never doesn't require arguments
                prio = INT_MAX - 1; // normal priority
            }

            if (valid_syntax) {
                while (j < len && isspace((unsigned char)src[j])) j++;
                if (j < len && str_pfx(src + j, sym->open)) {
                    found_any = 1;
                    
                    /* Add non-priority chunk before this */
                    if (ps > last_pos) {
                        if (chunk_count >= chunk_cap) {
                            chunk_cap = chunk_cap ? chunk_cap * 2 : 8;
                            chunks = (PChunk *)realloc(chunks, sizeof(PChunk) * chunk_cap);
                        }
                        chunks[chunk_count].priority = INT_MAX - 1;
                        chunks[chunk_count].start = last_pos;
                        chunks[chunk_count].end = ps;
                        chunks[chunk_count].content = NULL;
                        chunks[chunk_count].result = NULL;
                        chunks[chunk_count].is_priority_block = 0;
                        chunks[chunk_count].original_index = chunk_count;
                        chunk_count++;
                    }

                    StrView v;
                    StrView so = { sym->open, strlen(sym->open) };
                    StrView sc = { sym->close, strlen(sym->close) };
                    int next = extract_block(src, (int)j, so, sc, &v);
                    
                    if (chunk_count >= chunk_cap) {
                        chunk_cap = chunk_cap ? chunk_cap * 2 : 8;
                        chunks = (PChunk *)realloc(chunks, sizeof(PChunk) * chunk_cap);
                    }
                    chunks[chunk_count].priority = prio;
                    chunks[chunk_count].start = ps;
                    chunks[chunk_count].end = (size_t)next;
                    chunks[chunk_count].content = (char *)malloc(v.len + 1);
                    memcpy(chunks[chunk_count].content, v.ptr, v.len);
                    chunks[chunk_count].content[v.len] = '\0';
                    chunks[chunk_count].result = NULL;
                    chunks[chunk_count].is_priority_block = is_prio ? 1 : 2;
                    chunks[chunk_count].original_index = chunk_count;
                    chunk_count++;
                    
                    i = (size_t)next;
                    last_pos = i;
                    continue;
                }
            }
        }
        i++;
    }

    if (!found_any) {
        if (chunks) free(chunks);
        return NULL;
    }

    /* Add trailing chunk */
    if (last_pos < len) {
        if (chunk_count >= chunk_cap) {
            chunk_cap = chunk_cap ? chunk_cap * 2 : 8;
            chunks = (PChunk *)realloc(chunks, sizeof(PChunk) * chunk_cap);
        }
        chunks[chunk_count].priority = INT_MAX - 1;
        chunks[chunk_count].start = last_pos;
        chunks[chunk_count].end = len;
        chunks[chunk_count].content = NULL;
        chunks[chunk_count].result = NULL;
        chunks[chunk_count].is_priority_block = 0;
        chunks[chunk_count].original_index = chunk_count;
        chunk_count++;
    }

    /* Sort by priority */
    qsort(chunks, chunk_count, sizeof(PChunk), compare_pchunks_priority);

    /* Process in priority order */
    ctx->disable_sandbox++;
    for (int j = 0; j < chunk_count; j++) {
        if (chunks[j].is_priority_block == 1) { // priority
            chunks[j].result = papagaio_process_text(ctx, chunks[j].content, strlen(chunks[j].content));
        } else if (chunks[j].is_priority_block == 2) { // never
            chunks[j].result = pap_strdup(chunks[j].content ? chunks[j].content : "");
        } else { // normal text
            const char *chunk_text = src + chunks[j].start;
            size_t chunk_len = chunks[j].end - chunks[j].start;
            chunks[j].result = papagaio_process_text(ctx, chunk_text, chunk_len);
        }
    }
    ctx->disable_sandbox--;

    /* Sort back to original order for reassembly */
    qsort(chunks, chunk_count, sizeof(PChunk), compare_pchunks_original);

    StrBuf out; sb_init(&out);
    for (int j = 0; j < chunk_count; j++) {
        if (chunks[j].result) {
            sb_append_n(&out, chunks[j].result, strlen(chunks[j].result));
            free(chunks[j].result);
        }
        if (chunks[j].content) free(chunks[j].content);
    }
    free(chunks);
    
    char *final_res = pap_strdup(out.data);
    sb_free(&out);
    return final_res;
}

char *papagaio_process_text(Papagaio *ctx, const char *input, size_t len)
{
    Symbols sym = make_symbols(PAP_SIGIL, PAP_OPEN, PAP_CLOSE);
    return pap_process_text_impl(ctx, input, len, sym);
}

static char *dispatch_commands(Papagaio *ctx, const char *src, const Symbols *sym)
{
    return dispatch_nested(ctx, src, sym, 0);
}

/* Load leading host declarations before evaluating assignments, lists or flow.
   Never scan inside another block. Dynamic arguments keep normal dispatch. */
static void run_setup(Papagaio *ctx, char *src)
{
    char *read = src, *write = src;
    while (!ctx->error_msg) {
        while (isspace((unsigned char)*read)) *write++ = *read++;
        if (*read != '$') break;
        char *name = read + 1, *open = name;
        while (isalnum((unsigned char)*open) || *open == '_') open++;
        int idx = command_index(ctx, name, (size_t)(open - name));
        if (idx < 0 || ctx->commands[idx].mode != PAP_COMMAND_SETUP) break;
        while (isspace((unsigned char)*open)) open++;
        if (*open != '{') break;
        char *arg = open + 1;
        size_t size = strcspn(arg, "${}");
        if (arg[size] != '}') break;
        arg[size] = '\0';
        const char *args[] = {arg};
        RegisteredCommand *cmd = &ctx->commands[idx];
        free(cmd->handler(ctx, cmd->name, 1, args, &size, cmd->userdata));
        read = arg + size + 1;
    }
    if (write != read) memmove(write, read, strlen(read) + 1);
}

static char *pap_process_text_impl(Papagaio *ctx, const char *input, size_t len, Symbols sym)
{
    if (!ctx || !input) return NULL;

    ctx->depth++;
    if (ctx->depth == 1) {
        if (ctx->error_msg) { free(ctx->error_msg); ctx->error_msg = NULL; }
        clear_scope(ctx->current_scope);
        if (ctx->original_doc) free(ctx->original_doc);
        ctx->original_doc = (char*)malloc(len + 1);
        if (ctx->original_doc) {
            memcpy(ctx->original_doc, input, len);
            ctx->original_doc[len] = '\0';
            ctx->original_len = len;
        } else {
            ctx->original_len = 0;
        }
    } else if (!ctx->disable_sandbox) {
        push_scope(ctx);
    }

    char *buf = (char *)malloc(len + 1);
    if (!buf) {
        if (ctx->depth > 1 && !ctx->disable_sandbox) pop_scope(ctx);
        ctx->depth--;
        return NULL;
    }
    memcpy(buf, input, len); buf[len] = '\0';

    if (ctx->depth == 1) {
        run_setup(ctx, buf);
        len = strlen(buf);
    }

    /* 0. Handle Priorities */
    char *prio_res = handle_priorities(ctx, buf, len, &sym);
    if (prio_res) {
        free(buf);
        if (ctx->depth > 1 && !ctx->disable_sandbox) pop_scope(ctx);
        ctx->depth--;
        if (ctx->depth == 0 && ctx->error_msg) { free(prio_res); return NULL; }
        return prio_res;
    }

    char *preprocessed = resolve_preprocessor(ctx, buf, &sym); free(buf);
    if (!preprocessed) {
        if (ctx->depth > 1 && !ctx->disable_sandbox) pop_scope(ctx);
        ctx->depth--;
        return NULL;
    }
    
    /* A. Resolve Patterns - Now adds to persistent ctx->current_scope->rules */
    PatternPair *new_pairs = NULL; int new_pc = 0;
    char *text_no_patterns = extract_nested(preprocessed, &sym, &new_pairs, &new_pc);
    free(preprocessed);
    if (!text_no_patterns) {
        free_pairs(new_pairs, new_pc);
        if (ctx->depth > 1 && !ctx->disable_sandbox) pop_scope(ctx);
        ctx->depth--;
        return NULL;
    }

    for (int i = 0; i < new_pc; i++) {
        PatternPair pair = new_pairs[i];
        Scope *target = ctx->current_scope;
        if (pair.scope_mode == SCOPE_GLOBAL) {
            target = ctx->global_scope;
        } else if (pair.scope_mode == SCOPE_AUTO) {
            Scope *local_target = NULL;
            for (Scope *scope = ctx->current_scope; scope && scope != ctx->global_scope; scope = scope->parent) {
                local_target = scope_find_rule(scope, pair.m);
                if (local_target) break;
            }
            if (local_target) target = local_target;
            else if (scope_find_rule(ctx->global_scope, pair.m)) target = ctx->global_scope;
        }

        int existing = -1;
        for (int ri = 0; ri < target->rule_count; ri++) {
            if (target->rules[ri].m && strcmp(target->rules[ri].m, pair.m) == 0) {
                existing = ri;
                break;
            }
        }
        if (existing >= 0) {
            free(target->rules[existing].r);
            target->rules[existing].r = pair.r;
            free(pair.m);
        } else {
            if (target->rule_count >= target->rule_cap) {
                target->rule_cap = target->rule_cap ? target->rule_cap * 2 : 8;
                target->rules = (PatternPair *)realloc(target->rules, sizeof(PatternPair) * target->rule_cap);
            }
            target->rules[target->rule_count++] = pair;
        }
    }
    free(new_pairs);
    
    char *cur = text_no_patterns;
    // Collect all scopes from global to current
    int scope_count = 0;
    for (Scope *s = ctx->current_scope; s; s = s->parent) scope_count++;
    Scope **scopes = (Scope **)malloc(sizeof(Scope*) * scope_count);
    int s_idx = scope_count - 1;
    for (Scope *s = ctx->current_scope; s; s = s->parent) scopes[s_idx--] = s;

    // Apply ALL rules from all scopes (Global -> Local)
    for (int si = 0; si < scope_count; si++) {
        Scope *s = scopes[si];
        
        for (int i = 0; i < s->rule_count; i++) {
            /* List bodies have already expanded variable references as data. */
            if (ctx->list_depth && s->rules[i].is_variable && strcmp(sym.sigil, "$") == 0) continue;
            int is_aliases_rule = s->rules[i].is_variable || (s->rules[i].m &&
                                   s->rules[i].m[0] == '$' &&
                                   s->rules[i].m[1] == '$' &&
                                   strstr(s->rules[i].m, "$aliases{") != NULL);

            /* If patterns are disabled, we ONLY allow aliases/variable rules */
            if (ctx->disable_patterns && !is_aliases_rule) continue;

            /* Lexical shadowing: a closer definition of the same rule wins. */
            int shadowed = 0;
            for (int sj = si + 1; sj < scope_count && !shadowed; sj++) {
                for (int rj = 0; rj < scopes[sj]->rule_count; rj++) {
                    if (scopes[sj]->rules[rj].m &&
                        strcmp(scopes[sj]->rules[rj].m, s->rules[i].m) == 0) {
                        shadowed = 1;
                        break;
                    }
                }
            }
            if (shadowed) continue;

            StrBuf out; sb_init(&out);
            size_t clen = strlen(cur), pos = 0;
            Pattern pat;
            parse_pattern_ex(s->rules[i].m, &pat, &sym);
            
            while (pos < clen) {
                Match m; m.ctx = ctx;
                if (match_pattern(ctx, cur, (int)clen, &pat, (int)pos, &m)) {
                    /* A short variable such as $a must not rewrite $add{...},
                       including calls registered later by $import. */
                    if (s->rules[i].is_variable && (isalnum((unsigned char)cur[m.end]) || cur[m.end] == '_')) {
                        size_t end = (size_t)m.end;
                        while (isalnum((unsigned char)cur[end]) || cur[end] == '_') end++;
                        size_t block = end;
                        while (isspace((unsigned char)cur[block])) block++;
                        size_t name = pos + strlen(sym.sigil);
                        if (str_pfx(cur + block, sym.open) || command_index(ctx, cur + name, end - name) >= 0) {
                            sb_append_n(&out, cur + pos, end - pos);
                            pos = end;
                            free_match(&m);
                            continue;
                        }
                    }
                    char *r = apply_replacement_ex(s->rules[i].r, &m, &sym);
                    if (is_aliases_rule) {
                        sb_append_n(&out, r, strlen(r));
                    } else {
                        char *evaluated_r;
                        if (ctx->normalize_mode) {
                            ctx->disable_patterns++;
                            evaluated_r = papagaio_process_text(ctx, r, strlen(r));
                            ctx->disable_patterns--;
                        } else {
                            evaluated_r = pap_strdup(r);
                        }
                        sb_append_n(&out, evaluated_r, strlen(evaluated_r));
                        free(evaluated_r);
                    }
                    free(r);
                    pos = (size_t)m.end;
                    free_match(&m);
                } else {
                    sb_append_char(&out, cur[pos++]);
                }
            }
            free_pattern(&pat);
            char *next_cur = pap_strdup(out.data);
            sb_free(&out);
            free(cur);
            cur = next_cur;
        }
    }
    free(scopes);

    char *final = dispatch_commands(ctx, cur, &sym);
    free(cur);
    
    if (ctx->depth > 1 && !ctx->disable_sandbox) {
        pop_scope(ctx);
    }
    ctx->depth--;
    if (ctx->depth == 0 && ctx->error_msg) {
        free(final);
        return NULL;
    }
    return final;
}

const char *papagaio_last_error(Papagaio *ctx)
{
    return ctx ? ctx->error_msg : NULL;
}
