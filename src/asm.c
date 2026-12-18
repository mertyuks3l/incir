/* Two-pass RV32IM assembler.
 *
 * Pass 1 walks the source to size every statement and place every label.
 * Text is placed at the image base, so text labels are known in pass 1;
 * data and bss follow the text, so their addresses are fixed once pass 1
 * ends. Pass 2 walks the source again and emits bytes.
 *
 * The only statement whose size depends on a value is `li`: it is one
 * instruction when its value fits in 12 bits (or is a multiple of 4096), two
 * otherwise. Pass 1 records the size it chose, and pass 2 keeps it.
 *
 * Syntax follows the GNU and LLVM assemblers closely enough to assemble what
 * `clang --target=riscv32 -S` writes: %hi/%lo/%pcrel_hi/%pcrel_lo, numeric
 * local labels (1:, 1b, 1f), .section names and the directives compilers
 * emit.
 */
#include "incir.h"

#include <stdlib.h>
#include <string.h>

enum { SEC_TEXT, SEC_DATA, SEC_BSS, SEC_NONE, NSEC };
enum { SYM_LABEL, SYM_EQU };

#define MAX_ERRORS 50

typedef struct sym {
    char *name;
    int kind, sec, global;
    uint32_t off;  /* label: offset in section. equ: location of `.` */
    char *expr;    /* equ: expression text */
    uint32_t line; /* where it was defined */
    int busy;      /* equ being evaluated (cycle check) */
} sym;

typedef struct {
    int num, sec;
    uint32_t off;
} local_label;

typedef struct {
    uint32_t addr, target;
} pcrel;

typedef struct {
    const char *src;
    size_t len;
    int pass;
    uint32_t line;

    int sec;
    uint32_t off[NSEC], align[NSEC], base[NSEC];
    uint8_t *out; /* pass 2: the image bytes */
    uint32_t *line_of_word;

    sym *syms;
    uint32_t nsyms, symcap;
    int32_t *hash; /* indexes into syms, -1 empty */
    uint32_t hashcap;

    local_label *locals;
    uint32_t nlocals, localcap, local_seen;

    uint8_t *li_size;
    uint32_t nli, licap, li_index;
    uint32_t end_bss; /* first address after .bss, known in pass 2 */

    pcrel *pcrels;
    uint32_t npcrel, pcrelcap;

    char *errors;
    size_t errlen, errcap;
    uint32_t nerrors;
    int oom;

    int ended; /* .end seen */
    int quiet; /* evaluating a second time: don't repeat errors */
} asm_t;

/* ------------------------------------------------------------------------ */
/* Small helpers (the core avoids stdio and ctype)                          */
/* ------------------------------------------------------------------------ */

static int is_space(int c) { return c == ' ' || c == '\t' || c == '\r' || c == '\v' || c == '\f'; }
static int is_digit(int c) { return c >= '0' && c <= '9'; }
static int is_alpha(int c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
static int is_ident0(int c) { return is_alpha(c) || c == '_' || c == '.' || c == '$'; }
static int is_ident(int c) { return is_ident0(c) || is_digit(c); }
static int lower(int c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }

static int grow(void **p, uint32_t *cap, uint32_t need, size_t elem) {
    if (need <= *cap) return 0;
    uint32_t n = *cap ? *cap : 16;
    while (n < need) n *= 2;
    void *q = realloc(*p, (size_t)n * elem);
    if (!q) return -1;
    *p = q;
    *cap = n;
    return 0;
}

static char *dup_n(const char *s, size_t n) {
    char *p = malloc(n + 1);
    if (!p) return NULL;
    memcpy(p, s, n);
    p[n] = 0;
    return p;
}

/* A slice of the source. */
typedef struct {
    const char *p;
    size_t n;
} str;

static str trim(str s) {
    while (s.n && is_space(s.p[0])) s.p++, s.n--;
    while (s.n && is_space(s.p[s.n - 1])) s.n--;
    return s;
}

static int str_eq(str s, const char *lit) {
    size_t n = strlen(lit);
    return s.n == n && memcmp(s.p, lit, n) == 0;
}

static int str_ieq(str s, const char *lit) {
    size_t n = strlen(lit);
    if (s.n != n) return 0;
    for (size_t i = 0; i < n; i++)
        if (lower(s.p[i]) != lit[i]) return 0;
    return 1;
}

/* ------------------------------------------------------------------------ */
/* Diagnostics                                                              */
/* ------------------------------------------------------------------------ */

static void err_put(asm_t *a, const char *s, size_t n) {
    if (a->errlen + n + 1 > a->errcap) {
        size_t cap = a->errcap ? a->errcap * 2 : 256;
        while (cap < a->errlen + n + 1) cap *= 2;
        char *p = realloc(a->errors, cap);
        if (!p) {
            a->oom = 1;
            return;
        }
        a->errors = p;
        a->errcap = cap;
    }
    memcpy(a->errors + a->errlen, s, n);
    a->errlen += n;
    a->errors[a->errlen] = 0;
}

static void err_dec(asm_t *a, uint32_t v) {
    char b[12], *e = b + sizeof b;
    do *--e = (char)('0' + v % 10);
    while (v /= 10);
    err_put(a, e, (size_t)(b + sizeof b - e));
}

/* Report "line N: msg 'arg'". `arg` may be an empty slice. */
static void error_at(asm_t *a, const char *msg, str arg) {
    if (a->quiet) return;
    a->nerrors++;
    if (a->nerrors > MAX_ERRORS) return;
    err_put(a, "line ", 5);
    err_dec(a, a->line);
    err_put(a, ": ", 2);
    err_put(a, msg, strlen(msg));
    if (arg.n) {
        err_put(a, " '", 2);
        err_put(a, arg.p, arg.n > 60 ? 60 : arg.n);
        err_put(a, "'", 1);
    }
    err_put(a, "\n", 1);
}

static void error(asm_t *a, const char *msg) { error_at(a, msg, (str){NULL, 0}); }

/* ------------------------------------------------------------------------ */
/* Symbols                                                                  */
/* ------------------------------------------------------------------------ */

static uint32_t hash_str(const char *s, size_t n) {
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < n; i++) h = (h ^ (uint8_t)s[i]) * 16777619u;
    return h;
}

static sym *sym_find(asm_t *a, str name) {
    if (!a->hashcap) return NULL;
    uint32_t m = a->hashcap - 1, i = hash_str(name.p, name.n) & m;
    for (; a->hash[i] >= 0; i = (i + 1) & m) {
        sym *s = &a->syms[a->hash[i]];
        if (strlen(s->name) == name.n && memcmp(s->name, name.p, name.n) == 0) return s;
    }
    return NULL;
}

static int rehash(asm_t *a, uint32_t cap) {
    int32_t *h = malloc((size_t)cap * sizeof *h);
    if (!h) return -1;
    for (uint32_t i = 0; i < cap; i++) h[i] = -1;
    for (uint32_t k = 0; k < a->nsyms; k++) {
        uint32_t i = hash_str(a->syms[k].name, strlen(a->syms[k].name)) & (cap - 1);
        while (h[i] >= 0) i = (i + 1) & (cap - 1);
        h[i] = (int32_t)k;
    }
    free(a->hash);
    a->hash = h;
    a->hashcap = cap;
    return 0;
}

static sym *sym_add(asm_t *a, str name) {
    if (grow((void **)&a->syms, &a->symcap, a->nsyms + 1, sizeof(sym)) < 0 ||
        ((a->nsyms + 1) * 2 > a->hashcap && rehash(a, a->hashcap ? a->hashcap * 2 : 64) < 0)) {
        a->oom = 1;
        return NULL;
    }
    sym *s = &a->syms[a->nsyms];
    memset(s, 0, sizeof *s);
    s->name = dup_n(name.p, name.n);
    if (!s->name) {
        a->oom = 1;
        return NULL;
    }
    uint32_t m = a->hashcap - 1, i = hash_str(name.p, name.n) & m;
    while (a->hash[i] >= 0) i = (i + 1) & m;
    a->hash[i] = (int32_t)a->nsyms++;
    return s;
}

/* ------------------------------------------------------------------------ */
/* Expressions                                                              */
/* ------------------------------------------------------------------------ */

typedef struct {
    asm_t *a;
    const char *p, *end;
    int dot_sec; /* section and offset that `.` means */
    uint32_t dot_off;
    int unresolved; /* refers to something not known yet (pass 1) */
    int bad;        /* syntax error or undefined symbol (reported) */
    int depth;
} expr_t;

static int64_t eval_or(expr_t *e);

static void ex_skip(expr_t *e) {
    while (e->p < e->end && is_space(*e->p)) e->p++;
}

static int ex_peek(expr_t *e) {
    ex_skip(e);
    return e->p < e->end ? *e->p : 0;
}

/* Address of section+offset. In pass 1, data and bss have provisional bases
 * (see eval()). */
static int64_t ex_loc(expr_t *e, int sec, uint32_t off) { return (int64_t)e->a->base[sec] + off; }

static int64_t eval_expr_str(asm_t *a, str s, int dot_sec, uint32_t dot_off, int depth,
                             int *unresolved, int *bad);

static int64_t ex_symbol(expr_t *e, str name) {
    asm_t *a = e->a;
    sym *s = sym_find(a, name);
    if (!s && a->pass == 2) {
        /* What a linker script would define: the end of the program and the
           gp value C compilers expect. */
        if (str_eq(name, "_end") || str_eq(name, "end") || str_eq(name, "__bss_end"))
            return a->end_bss;
        if (str_eq(name, "__bss_start") || str_eq(name, "_edata")) return a->base[SEC_BSS];
        if (str_eq(name, "__global_pointer$")) return (int64_t)a->base[SEC_DATA] + 0x800;
    }
    if (!s) {
        if (a->pass == 1)
            e->unresolved = 1;
        else if (!e->bad) {
            error_at(a, "undefined symbol", name);
            e->bad = 1;
        }
        return 0;
    }
    if (s->kind == SYM_LABEL) return ex_loc(e, s->sec, s->off);
    if (s->busy || e->depth > 32) {
        if (!e->bad) error_at(a, "symbol defined in terms of itself", name);
        e->bad = 1;
        return 0;
    }
    s->busy = 1;
    int unres = 0, bad = 0;
    int64_t v = eval_expr_str(a, (str){s->expr, strlen(s->expr)}, s->sec, s->off, e->depth + 1,
                              &unres, &bad);
    s->busy = 0;
    e->unresolved |= unres;
    e->bad |= bad;
    return v;
}

/* Value of numeric local label `num` in direction 'f' or 'b'. */
static int64_t ex_local(expr_t *e, int num, int dir) {
    asm_t *a = e->a;
    if (dir == 'f') {
        for (uint32_t i = a->local_seen; i < a->nlocals; i++)
            if (a->locals[i].num == num) return ex_loc(e, a->locals[i].sec, a->locals[i].off);
    } else {
        for (uint32_t i = a->local_seen; i-- > 0;)
            if (a->locals[i].num == num) return ex_loc(e, a->locals[i].sec, a->locals[i].off);
    }
    if (a->pass == 1) {
        e->unresolved = 1;
    } else if (!e->bad) {
        error(a, dir == 'f' ? "no following local label for this 'f' reference"
                            : "no preceding local label for this 'b' reference");
        e->bad = 1;
    }
    return 0;
}

static int parse_escape(const char **pp, const char *end, int *out) {
    const char *p = *pp;
    if (p >= end) return -1;
    if (*p != '\\') {
        *out = (uint8_t)*p;
        *pp = p + 1;
        return 0;
    }
    if (++p >= end) return -1;
    int c = *p++;
    switch (c) {
    case 'n': c = '\n'; break;
    case 't': c = '\t'; break;
    case 'r': c = '\r'; break;
    case '0':
    case '1':
    case '2':
    case '3':
    case '4':
    case '5':
    case '6':
    case '7': {
        int v = c - '0';
        for (int k = 0; k < 2 && p < end && *p >= '0' && *p <= '7'; k++) v = v * 8 + (*p++ - '0');
        c = v & 0xFF;
        break;
    }
    case 'x': {
        int v = 0, k = 0;
        for (; p < end; k++, p++) {
            int d = lower(*p);
            if (is_digit(d))
                v = v * 16 + d - '0';
            else if (d >= 'a' && d <= 'f')
                v = v * 16 + d - 'a' + 10;
            else
                break;
        }
        if (!k) return -1;
        c = v & 0xFF;
        break;
    }
    case 'a': c = 7; break;
    case 'b': c = 8; break;
    case 'f': c = 12; break;
    case 'v': c = 11; break;
    case 'e': c = 27; break;
    case '\\':
    case '\'':
    case '"': break;
    default: return -1;
    }
    *out = c;
    *pp = p;
    return 0;
}

static int64_t ex_fail(expr_t *e, const char *msg) {
    if (!e->bad) error_at(e->a, msg, (str){e->p, (size_t)(e->end - e->p)});
    e->bad = 1;
    e->p = e->end;
    return 0;
}

static int64_t eval_primary(expr_t *e) {
    int c = ex_peek(e);
    if (c == '(') {
        e->p++;
        int64_t v = eval_or(e);
        if (ex_peek(e) != ')') return ex_fail(e, "expected ')' in");
        e->p++;
        return v;
    }
    if (c == '\'') {
        const char *p = e->p + 1;
        int ch;
        if (parse_escape(&p, e->end, &ch) < 0 || p >= e->end || *p != '\'')
            return ex_fail(e, "bad character constant");
        e->p = p + 1;
        return ch;
    }
    if (is_digit(c)) {
        const char *p = e->p;
        uint64_t v = 0;
        int baseN = 10, digits = 0;
        if (p + 1 < e->end && p[0] == '0' && lower(p[1]) == 'x')
            baseN = 16, p += 2;
        else if (p + 1 < e->end && p[0] == '0' && lower(p[1]) == 'b' &&
                 (p + 2 < e->end && (p[2] == '0' || p[2] == '1')))
            baseN = 2, p += 2;
        else if (p[0] == '0')
            baseN = 8;
        const char *start = p;
        for (; p < e->end; p++) {
            int d = lower(*p), dv;
            if (is_digit(d))
                dv = d - '0';
            else if (d >= 'a' && d <= 'f')
                dv = d - 'a' + 10;
            else
                break;
            if (dv >= baseN) break;
            v = v * (uint64_t)baseN + (uint64_t)dv;
            digits++;
            if (v > 0xFFFFFFFFFFFFull) return ex_fail(e, "number too large");
        }
        /* Numeric local label reference: 1f, 2b. */
        if (baseN != 16 && p < e->end && (*p == 'f' || *p == 'b') &&
            (p + 1 >= e->end || !is_ident(p[1]))) {
            int num = 0;
            for (const char *q = e->p; q < p && q < e->p + 9; q++) num = num * 10 + (*q - '0');
            int dir = *p;
            e->p = p + 1;
            return ex_local(e, num, dir);
        }
        if (!digits && baseN != 8) return ex_fail(e, "bad number");
        if (p < e->end && is_ident(*p)) return ex_fail(e, "bad number");
        (void)start;
        e->p = p;
        return (int64_t)v;
    }
    if (c == '.' && (e->p + 1 >= e->end || !is_ident(e->p[1]))) {
        e->p++;
        return ex_loc(e, e->dot_sec, e->dot_off);
    }
    if (is_ident0(c)) {
        const char *s = e->p;
        while (e->p < e->end && is_ident(*e->p)) e->p++;
        return ex_symbol(e, (str){s, (size_t)(e->p - s)});
    }
    return ex_fail(e, c ? "unexpected text in expression" : "missing expression");
}

static int64_t eval_unary(expr_t *e) {
    int c = ex_peek(e);
    if (c == '-' || c == '+' || c == '~' || c == '!') {
        e->p++;
        int64_t v = eval_unary(e);
        return c == '-' ? -v : c == '~' ? ~v : c == '!' ? !v : v;
    }
    return eval_primary(e);
}

static int64_t eval_mul(expr_t *e) {
    int64_t v = eval_unary(e);
    for (;;) {
        int c = ex_peek(e);
        if (c != '*' && c != '/' && c != '%') return v;
        e->p++;
        int64_t r = eval_unary(e);
        if (c == '*')
            v *= r;
        else if (r == 0) {
            if (!e->unresolved) return ex_fail(e, "division by zero");
            v = 0;
        } else
            v = c == '/' ? v / r : v % r;
    }
}

static int64_t eval_add(expr_t *e) {
    int64_t v = eval_mul(e);
    for (;;) {
        int c = ex_peek(e);
        if (c != '+' && c != '-') return v;
        e->p++;
        int64_t r = eval_mul(e);
        v = c == '+' ? v + r : v - r;
    }
}

static int64_t eval_shift(expr_t *e) {
    int64_t v = eval_add(e);
    for (;;) {
        ex_skip(e);
        if (e->p + 1 < e->end && e->p[0] == '<' && e->p[1] == '<') {
            e->p += 2;
            int64_t r = eval_add(e);
            v = (r >= 0 && r < 64) ? (int64_t)((uint64_t)v << r) : 0;
        } else if (e->p + 1 < e->end && e->p[0] == '>' && e->p[1] == '>') {
            e->p += 2;
            int64_t r = eval_add(e);
            v = (r >= 0 && r < 64) ? v >> r : (v < 0 ? -1 : 0);
        } else {
            return v;
        }
    }
}

static int64_t eval_and(expr_t *e) {
    int64_t v = eval_shift(e);
    while (ex_peek(e) == '&') e->p++, v &= eval_shift(e);
    return v;
}

static int64_t eval_xor(expr_t *e) {
    int64_t v = eval_and(e);
    while (ex_peek(e) == '^') e->p++, v ^= eval_and(e);
    return v;
}

static int64_t eval_or(expr_t *e) {
    int64_t v = eval_xor(e);
    while (ex_peek(e) == '|') e->p++, v |= eval_xor(e);
    return v;
}

static int64_t eval_expr_str(asm_t *a, str s, int dot_sec, uint32_t dot_off, int depth,
                             int *unresolved, int *bad) {
    expr_t e = {a, s.p, s.p + s.n, dot_sec, dot_off, 0, 0, depth};
    int64_t v = eval_or(&e);
    if (!e.bad && ex_peek(&e)) ex_fail(&e, "unexpected text in expression");
    *unresolved = e.unresolved;
    *bad = e.bad;
    return v;
}

/* Value of an operand that is a plain expression. */
typedef struct {
    int64_t v;
    int unresolved, bad;
} val;

static val eval(asm_t *a, str s) {
    val r;
    s = trim(s);
    if (!s.n) {
        error(a, "missing operand");
        r.v = 0;
        r.unresolved = 0;
        r.bad = 1;
        return r;
    }
    if (a->pass == 2) {
        r.v = eval_expr_str(a, s, a->sec, a->off[a->sec], 0, &r.unresolved, &r.bad);
        return r;
    }
    /* Pass 1 does not know where data and bss will start. Evaluate twice with
     * two different made-up bases: if both give the same value, the
     * expression doesn't depend on them (say, `. - msg` in .data) and is
     * known now. */
    int unres2, bad2;
    a->base[SEC_DATA] = 0x40000000u, a->base[SEC_BSS] = 0x60000000u;
    r.v = eval_expr_str(a, s, a->sec, a->off[a->sec], 0, &r.unresolved, &r.bad);
    a->base[SEC_DATA] = 0x51230000u, a->base[SEC_BSS] = 0x73450000u;
    a->quiet = 1;
    int64_t v2 = eval_expr_str(a, s, a->sec, a->off[a->sec], 0, &unres2, &bad2);
    a->quiet = 0;
    a->base[SEC_DATA] = a->base[SEC_BSS] = 0;
    if (v2 != r.v) r.unresolved = 1;
    return r;
}

/* ------------------------------------------------------------------------ */
/* Operands                                                                 */
/* ------------------------------------------------------------------------ */

static int parse_reg(str s) {
    s = trim(s);
    char b[8];
    if (!s.n || s.n >= sizeof b) return -1;
    for (size_t i = 0; i < s.n; i++) b[i] = (char)lower(s.p[i]);
    b[s.n] = 0;
    if (b[0] == 'x' && s.n >= 2 && s.n <= 3 && is_digit(b[1]) && (s.n == 2 || is_digit(b[2]))) {
        if (s.n == 3 && b[1] == '0') return -1;
        int n = b[1] - '0';
        if (s.n == 3) n = n * 10 + b[2] - '0';
        return n < 32 ? n : -1;
    }
    if (!strcmp(b, "fp")) return 8;
    for (int i = 0; i < 32; i++)
        if (!strcmp(b, rv_reg_names[i])) return i;
    return -1;
}

/* Split "a, b(c), d" at top-level commas. */
static int split_ops(str s, str *ops, int max) {
    s = trim(s);
    if (!s.n) return 0;
    int n = 0, depth = 0, q = 0;
    const char *start = s.p;
    for (size_t i = 0; i < s.n; i++) {
        char c = s.p[i];
        if (q) {
            if (c == '\\')
                i++;
            else if (c == q)
                q = 0;
        } else if (c == '"' || c == '\'')
            q = c;
        else if (c == '(')
            depth++;
        else if (c == ')')
            depth--;
        else if (c == ',' && depth == 0) {
            if (n < max) ops[n] = trim((str){start, (size_t)(s.p + i - start)});
            n++;
            start = s.p + i + 1;
        }
    }
    if (n < max) ops[n] = trim((str){start, (size_t)(s.p + s.n - start)});
    return n + 1;
}

/* Relocation-style modifier on an operand: %hi(x), %lo(x), %pcrel_hi(x),
 * %pcrel_lo(x). */
enum { MOD_NONE, MOD_HI, MOD_LO, MOD_PCREL_HI, MOD_PCREL_LO };

static int parse_mod(asm_t *a, str s, str *inner) {
    s = trim(s);
    if (!s.n || s.p[0] != '%') return MOD_NONE;
    size_t i = 1;
    while (i < s.n && (is_ident(s.p[i]))) i++;
    str name = {s.p + 1, i - 1};
    int m = str_eq(name, "hi")         ? MOD_HI
            : str_eq(name, "lo")       ? MOD_LO
            : str_eq(name, "pcrel_hi") ? MOD_PCREL_HI
            : str_eq(name, "pcrel_lo") ? MOD_PCREL_LO
                                       : -1;
    if (m < 0) {
        error_at(a, "unknown relocation", name);
        return -1;
    }
    str rest = trim((str){s.p + i, s.n - i});
    if (rest.n < 2 || rest.p[0] != '(' || rest.p[rest.n - 1] != ')') {
        error_at(a, "expected '(...)' after", s);
        return -1;
    }
    *inner = (str){rest.p + 1, rest.n - 2};
    return m;
}

static uint32_t hi20(uint32_t v) { return ((v + 0x800u) >> 12) & 0xFFFFFu; }
static int32_t lo12(uint32_t v) { return (int32_t)(v << 20) >> 20; }

static uint32_t cur_addr(asm_t *a) { return a->base[a->sec] + a->off[a->sec]; }

static void add_pcrel(asm_t *a, uint32_t addr, uint32_t target) {
    if (grow((void **)&a->pcrels, &a->pcrelcap, a->npcrel + 1, sizeof(pcrel)) < 0) {
        a->oom = 1;
        return;
    }
    a->pcrels[a->npcrel++] = (pcrel){addr, target};
}

/* A 12-bit signed immediate: plain expression, %lo(x) or %pcrel_lo(label). */
static int32_t imm12(asm_t *a, str s) {
    str inner;
    int m = parse_mod(a, s, &inner);
    if (m < 0) return 0;
    if (m == MOD_HI || m == MOD_PCREL_HI) {
        error_at(a, "this relocation needs lui or auipc", s);
        return 0;
    }
    val v = eval(a, m == MOD_NONE ? s : inner);
    if (v.bad || v.unresolved) return 0;
    if (m == MOD_LO) return lo12((uint32_t)v.v);
    if (m == MOD_PCREL_LO) {
        if (a->pass == 1) return 0; /* the auipc may not be placed yet */
        for (uint32_t i = 0; i < a->npcrel; i++)
            if (a->pcrels[i].addr == (uint32_t)v.v)
                return lo12(a->pcrels[i].target - a->pcrels[i].addr);
        error_at(a, "%pcrel_lo must name the label of an earlier auipc with %pcrel_hi", inner);
        return 0;
    }
    if (v.v < -2048 || v.v > 2047) {
        error_at(a, "immediate out of range -2048..2047", s);
        return 0;
    }
    return (int32_t)v.v;
}

/* A 20-bit upper immediate for lui/auipc. */
static uint32_t imm20(asm_t *a, str s, int is_auipc) {
    str inner;
    int m = parse_mod(a, s, &inner);
    if (m < 0) return 0;
    if (m == MOD_LO || m == MOD_PCREL_LO) {
        error_at(a, "this relocation needs an I- or S-type instruction", s);
        return 0;
    }
    if (m == MOD_PCREL_HI && !is_auipc) {
        error(a, "%pcrel_hi only works with auipc");
        return 0;
    }
    if (m == MOD_HI && is_auipc) {
        error(a, "use %pcrel_hi with auipc");
        return 0;
    }
    val v = eval(a, m == MOD_NONE ? s : inner);
    if (v.bad || v.unresolved) return 0;
    if (m == MOD_HI) return hi20((uint32_t)v.v);
    if (m == MOD_PCREL_HI) {
        uint32_t here = cur_addr(a);
        add_pcrel(a, here, (uint32_t)v.v);
        return hi20((uint32_t)v.v - here);
    }
    if (v.v < 0 || v.v > 0xFFFFF) {
        error_at(a, "immediate out of range 0..0xfffff", s);
        return 0;
    }
    return (uint32_t)v.v;
}

/* Memory operand "imm(reg)", "(reg)" or "%lo(sym)(reg)". Returns 0 if the
 * operand has no "(reg)" suffix (then it is a symbol: the la-style pseudo). */
static int parse_mem(asm_t *a, str s, int32_t *imm, int *base) {
    s = trim(s);
    if (!s.n || s.p[s.n - 1] != ')') return 0;
    size_t depth = 0, i = s.n;
    while (i-- > 0) {
        if (s.p[i] == ')')
            depth++;
        else if (s.p[i] == '(' && --depth == 0)
            break;
    }
    if (i == (size_t)-1) return 0;
    int r = parse_reg((str){s.p + i + 1, s.n - i - 2});
    if (r < 0) return 0;
    *base = r;
    str off = trim((str){s.p, i});
    *imm = off.n ? imm12(a, off) : 0;
    return 1;
}

/* ------------------------------------------------------------------------ */
/* Emitting                                                                 */
/* ------------------------------------------------------------------------ */

static void emit_bytes(asm_t *a, const uint8_t *b, uint32_t n) {
    int sec = a->sec;
    if (sec == SEC_NONE) return;
    if (sec == SEC_BSS) {
        for (uint32_t i = 0; i < n; i++)
            if (b[i]) {
                error(a, "only zeros may go in .bss");
                break;
            }
    } else if (a->pass == 2) {
        uint32_t at = a->base[sec] - a->base[SEC_TEXT] + a->off[sec];
        memcpy(a->out + at, b, n);
    }
    a->off[sec] += n;
}

static void emit_fill(asm_t *a, uint32_t n, uint8_t v) {
    uint8_t chunk[64];
    memset(chunk, v, sizeof chunk);
    while (n) {
        uint32_t k = n < sizeof chunk ? n : (uint32_t)sizeof chunk;
        emit_bytes(a, chunk, k);
        n -= k;
    }
}

static void emit32(asm_t *a, uint32_t w) {
    if (a->sec == SEC_BSS || a->sec == SEC_NONE) {
        error(a, "instructions must go in .text or .data");
        return;
    }
    if (a->off[a->sec] & 3) error(a, "instruction is not 4-byte aligned");
    if (a->pass == 2 && a->sec == SEC_TEXT) a->line_of_word[a->off[SEC_TEXT] / 4] = a->line;
    uint8_t b[4] = {(uint8_t)w, (uint8_t)(w >> 8), (uint8_t)(w >> 16), (uint8_t)(w >> 24)};
    emit_bytes(a, b, 4);
}

static uint32_t enc_r(uint32_t f7, int rs2, int rs1, uint32_t f3, int rd, uint32_t op) {
    return (f7 << 25) | ((uint32_t)rs2 << 20) | ((uint32_t)rs1 << 15) | (f3 << 12) |
           ((uint32_t)rd << 7) | op;
}
static uint32_t enc_i(int32_t imm, int rs1, uint32_t f3, int rd, uint32_t op) {
    return ((uint32_t)imm << 20) | ((uint32_t)rs1 << 15) | (f3 << 12) | ((uint32_t)rd << 7) | op;
}
static uint32_t enc_s(int32_t imm, int rs2, int rs1, uint32_t f3, uint32_t op) {
    uint32_t u = (uint32_t)imm;
    return ((u >> 5 & 0x7F) << 25) | ((uint32_t)rs2 << 20) | ((uint32_t)rs1 << 15) | (f3 << 12) |
           ((u & 0x1F) << 7) | op;
}
static uint32_t enc_b(int32_t imm, int rs2, int rs1, uint32_t f3) {
    uint32_t u = (uint32_t)imm;
    return ((u >> 12 & 1) << 31) | ((u >> 5 & 0x3F) << 25) | ((uint32_t)rs2 << 20) |
           ((uint32_t)rs1 << 15) | (f3 << 12) | ((u >> 1 & 0xF) << 8) | ((u >> 11 & 1) << 7) | 0x63;
}
static uint32_t enc_j(int32_t imm, int rd) {
    uint32_t u = (uint32_t)imm;
    return ((u >> 20 & 1) << 31) | ((u >> 1 & 0x3FF) << 21) | ((u >> 11 & 1) << 20) |
           (u & 0xFF000) | ((uint32_t)rd << 7) | 0x6F;
}

/* PC-relative offset to a label for branches (bits = 13) and jal (21). */
static int32_t pc_offset(asm_t *a, str s, int bits) {
    val v = eval(a, s);
    if (v.bad || v.unresolved || (a->pass == 1 && a->sec != SEC_TEXT)) return 0;
    int64_t off = (int32_t)((uint32_t)v.v - cur_addr(a)); /* addresses wrap at 4 GiB */
    int64_t lim = (int64_t)1 << (bits - 1);
    if (off & 1) {
        error_at(a, "target is not 2-byte aligned", s);
        return 0;
    }
    if (off < -lim || off >= lim) {
        error_at(a,
                 bits == 13 ? "branch target out of range (+-4 KiB)"
                            : "jump target out of range (+-1 MiB)",
                 s);
        return 0;
    }
    return (int32_t)off;
}

/* ------------------------------------------------------------------------ */
/* Instructions                                                             */
/* ------------------------------------------------------------------------ */

enum fmt {
    F_R,     /* rd, rs1, rs2 */
    F_I,     /* rd, rs1, imm */
    F_SH,    /* rd, rs1, shamt */
    F_LOAD,  /* rd, imm(rs1) | rd, symbol */
    F_STORE, /* rs2, imm(rs1) | rs2, symbol, rt */
    F_B,     /* rs1, rs2, label */
    F_U,     /* rd, imm20 */
    F_JAL,
    F_JALR,
    F_FIXED, /* no operands */
    F_CSR,   /* rd, csr, rs1 */
    F_CSRI,  /* rd, csr, uimm */
    F_FENCE,
};

typedef struct {
    const char *name;
    uint8_t fmt;
    uint8_t f3;
    uint8_t f7;
    uint32_t op; /* opcode, or the whole word for F_FIXED */
} insn_def;

static const insn_def insns[] = {
    {"lui", F_U, 0, 0, 0x37},
    {"auipc", F_U, 0, 0, 0x17},
    {"jal", F_JAL, 0, 0, 0x6F},
    {"jalr", F_JALR, 0, 0, 0x67},
    {"beq", F_B, 0, 0, 0x63},
    {"bne", F_B, 1, 0, 0x63},
    {"blt", F_B, 4, 0, 0x63},
    {"bge", F_B, 5, 0, 0x63},
    {"bltu", F_B, 6, 0, 0x63},
    {"bgeu", F_B, 7, 0, 0x63},
    {"lb", F_LOAD, 0, 0, 0x03},
    {"lh", F_LOAD, 1, 0, 0x03},
    {"lw", F_LOAD, 2, 0, 0x03},
    {"lbu", F_LOAD, 4, 0, 0x03},
    {"lhu", F_LOAD, 5, 0, 0x03},
    {"sb", F_STORE, 0, 0, 0x23},
    {"sh", F_STORE, 1, 0, 0x23},
    {"sw", F_STORE, 2, 0, 0x23},
    {"addi", F_I, 0, 0, 0x13},
    {"slti", F_I, 2, 0, 0x13},
    {"sltiu", F_I, 3, 0, 0x13},
    {"xori", F_I, 4, 0, 0x13},
    {"ori", F_I, 6, 0, 0x13},
    {"andi", F_I, 7, 0, 0x13},
    {"slli", F_SH, 1, 0x00, 0x13},
    {"srli", F_SH, 5, 0x00, 0x13},
    {"srai", F_SH, 5, 0x20, 0x13},
    {"add", F_R, 0, 0x00, 0x33},
    {"sub", F_R, 0, 0x20, 0x33},
    {"sll", F_R, 1, 0x00, 0x33},
    {"slt", F_R, 2, 0x00, 0x33},
    {"sltu", F_R, 3, 0x00, 0x33},
    {"xor", F_R, 4, 0x00, 0x33},
    {"srl", F_R, 5, 0x00, 0x33},
    {"sra", F_R, 5, 0x20, 0x33},
    {"or", F_R, 6, 0x00, 0x33},
    {"and", F_R, 7, 0x00, 0x33},
    {"mul", F_R, 0, 0x01, 0x33},
    {"mulh", F_R, 1, 0x01, 0x33},
    {"mulhsu", F_R, 2, 0x01, 0x33},
    {"mulhu", F_R, 3, 0x01, 0x33},
    {"div", F_R, 4, 0x01, 0x33},
    {"divu", F_R, 5, 0x01, 0x33},
    {"rem", F_R, 6, 0x01, 0x33},
    {"remu", F_R, 7, 0x01, 0x33},
    {"fence", F_FENCE, 0, 0, 0x0F},
    {"fence.i", F_FIXED, 0, 0, 0x0000100F},
    {"fence.tso", F_FIXED, 0, 0, 0x8330000F},
    {"ecall", F_FIXED, 0, 0, 0x00000073},
    {"ebreak", F_FIXED, 0, 0, 0x00100073},
    {"mret", F_FIXED, 0, 0, 0x30200073},
    {"wfi", F_FIXED, 0, 0, 0x10500073},
    {"unimp", F_FIXED, 0, 0, 0xC0001073},
    {"csrrw", F_CSR, 1, 0, 0x73},
    {"csrrs", F_CSR, 2, 0, 0x73},
    {"csrrc", F_CSR, 3, 0, 0x73},
    {"csrrwi", F_CSRI, 5, 0, 0x73},
    {"csrrsi", F_CSRI, 6, 0, 0x73},
    {"csrrci", F_CSRI, 7, 0, 0x73},
};

static const struct {
    const char *name;
    uint16_t num;
} csr_names[] = {
    {"mstatus", 0x300},    {"misa", 0x301},       {"mie", 0x304},       {"mtvec", 0x305},
    {"mcounteren", 0x306}, {"mstatush", 0x310},   {"mscratch", 0x340},  {"mepc", 0x341},
    {"mcause", 0x342},     {"mtval", 0x343},      {"mip", 0x344},       {"mcycle", 0xB00},
    {"minstret", 0xB02},   {"mcycleh", 0xB80},    {"minstreth", 0xB82}, {"cycle", 0xC00},
    {"time", 0xC01},       {"instret", 0xC02},    {"cycleh", 0xC80},    {"timeh", 0xC81},
    {"instreth", 0xC82},   {"mvendorid", 0xF11},  {"marchid", 0xF12},   {"mimpid", 0xF13},
    {"mhartid", 0xF14},    {"mconfigptr", 0xF15},
};

static int parse_csr(asm_t *a, str s) {
    s = trim(s);
    for (size_t i = 0; i < sizeof csr_names / sizeof csr_names[0]; i++)
        if (str_ieq(s, csr_names[i].name)) return csr_names[i].num;
    val v = eval(a, s);
    if (v.bad || v.unresolved) return 0;
    if (v.v < 0 || v.v > 0xFFF) {
        error_at(a, "CSR number out of range 0..0xfff", s);
        return 0;
    }
    return (int)v.v;
}

static int want_ops(asm_t *a, int got, int want, str mn) {
    if (got == want) return 1;
    error_at(a, got < want ? "too few operands for" : "too many operands for", mn);
    return 0;
}

static int reg_or_err(asm_t *a, str s) {
    int r = parse_reg(s);
    if (r < 0) error_at(a, "expected a register, got", s.n ? s : (str){"nothing", 7});
    return r < 0 ? 0 : r;
}

static uint32_t uimm(asm_t *a, str s, uint32_t max, const char *msg) {
    val v = eval(a, s);
    if (v.bad || v.unresolved) return 0;
    if (v.v < 0 || v.v > (int64_t)max) {
        error_at(a, msg, s);
        return 0;
    }
    return (uint32_t)v.v;
}

static uint32_t fence_bits(asm_t *a, str s) {
    s = trim(s);
    if (str_eq(s, "0")) return 0;
    uint32_t bits = 0;
    for (size_t i = 0; i < s.n; i++) {
        int c = lower(s.p[i]);
        uint32_t b = c == 'i' ? 8 : c == 'o' ? 4 : c == 'r' ? 2 : c == 'w' ? 1 : 0;
        if (!b || (bits & b)) {
            error_at(a, "bad fence operand", s);
            return 0;
        }
        bits |= b;
    }
    return bits;
}

/* Load a 32-bit constant. Pass 1 decides the size; pass 2 keeps it. */
static void do_li(asm_t *a, int rd, str s) {
    int size;
    val v = eval(a, s);
    /* In RV32, 0xffffffff and -1 are the same register value. */
    if (v.v > 0x7FFFFFFFLL && v.v <= 0xFFFFFFFFLL) v.v -= 0x100000000LL;
    if (a->pass == 1) {
        if (v.unresolved || v.bad)
            size = 8;
        else if ((v.v >= -2048 && v.v <= 2047) || ((v.v & 0xFFF) == 0))
            size = 4;
        else
            size = 8;
        if (grow((void **)&a->li_size, &a->licap, a->nli + 1, 1) < 0) {
            a->oom = 1;
            return;
        }
        a->li_size[a->nli++] = (uint8_t)size;
    } else {
        size = a->li_index < a->nli ? a->li_size[a->li_index] : 8;
        a->li_index++;
    }
    if (!v.bad && !v.unresolved && (v.v < -2147483648LL || v.v > 0xFFFFFFFFLL)) {
        error_at(a, "constant does not fit in 32 bits", s);
        v.v = 0;
    }
    uint32_t u = (uint32_t)v.v;
    if (size == 4) {
        if (v.v >= -2048 && v.v <= 2047)
            emit32(a, enc_i((int32_t)v.v, 0, 0, rd, 0x13));
        else
            emit32(a, (u & 0xFFFFF000u) | ((uint32_t)rd << 7) | 0x37);
    } else {
        /* Like LLVM: an even value that is a small number shifted left becomes
           addi + slli (for example 2048 = 1 << 11), which compresses better. */
        int tz = 0;
        while (u && !((u >> tz) & 1)) tz++;
        int32_t shifted = (int32_t)u >> tz;
        if (u && tz > 0 && (u & 0xFFF) && shifted >= -32 && shifted <= 31) {
            emit32(a, enc_i(shifted, 0, 0, rd, 0x13));
            emit32(a, enc_i(tz, rd, 1, rd, 0x13));
        } else {
            emit32(a, (hi20(u) << 12) | ((uint32_t)rd << 7) | 0x37);
            emit32(a, enc_i(lo12(u), rd, 0, rd, 0x13));
        }
    }
}

/* auipc rd, %pcrel_hi(sym) followed by an instruction using %pcrel_lo. */
static int32_t emit_auipc_pcrel(asm_t *a, int rd, str sym_expr) {
    uint32_t here = cur_addr(a);
    val v = eval(a, sym_expr);
    uint32_t delta = (v.bad || v.unresolved) ? 0 : (uint32_t)v.v - here;
    emit32(a, (hi20(delta) << 12) | ((uint32_t)rd << 7) | 0x17);
    return lo12(delta);
}

static const insn_def *find_insn(str mn) {
    for (size_t i = 0; i < sizeof insns / sizeof insns[0]; i++)
        if (str_ieq(mn, insns[i].name)) return &insns[i];
    return NULL;
}

static void do_real(asm_t *a, const insn_def *d, str mn, str *o, int n) {
    switch (d->fmt) {
    case F_R:
        if (!want_ops(a, n, 3, mn)) return;
        emit32(a, enc_r(d->f7, reg_or_err(a, o[2]), reg_or_err(a, o[1]), d->f3, reg_or_err(a, o[0]),
                        d->op));
        return;
    case F_I:
        if (!want_ops(a, n, 3, mn)) return;
        {
            int rd = reg_or_err(a, o[0]), rs1 = reg_or_err(a, o[1]);
            emit32(a, enc_i(imm12(a, o[2]), rs1, d->f3, rd, d->op));
        }
        return;
    case F_SH:
        if (!want_ops(a, n, 3, mn)) return;
        {
            int rd = reg_or_err(a, o[0]), rs1 = reg_or_err(a, o[1]);
            uint32_t sh = uimm(a, o[2], 31, "shift amount out of range 0..31");
            emit32(a, enc_r(d->f7, (int)sh, rs1, d->f3, rd, d->op));
        }
        return;
    case F_LOAD: {
        if (!want_ops(a, n, 2, mn)) return;
        int rd = reg_or_err(a, o[0]), base;
        int32_t imm;
        if (parse_mem(a, o[1], &imm, &base)) {
            emit32(a, enc_i(imm, base, d->f3, rd, d->op));
        } else { /* lw rd, symbol */
            int32_t lo = emit_auipc_pcrel(a, rd, o[1]);
            emit32(a, enc_i(lo, rd, d->f3, rd, d->op));
        }
        return;
    }
    case F_STORE: {
        if (n == 3) { /* sw rs, symbol, rt */
            int rs = reg_or_err(a, o[0]), rt = reg_or_err(a, o[2]);
            int32_t lo = emit_auipc_pcrel(a, rt, o[1]);
            emit32(a, enc_s(lo, rs, rt, d->f3, d->op));
            return;
        }
        if (!want_ops(a, n, 2, mn)) return;
        int rs2 = reg_or_err(a, o[0]), base;
        int32_t imm;
        if (!parse_mem(a, o[1], &imm, &base)) {
            error_at(a, "expected offset(register) or symbol, temp register, got", o[1]);
            return;
        }
        emit32(a, enc_s(imm, rs2, base, d->f3, d->op));
        return;
    }
    case F_B: {
        if (!want_ops(a, n, 3, mn)) return;
        int rs1 = reg_or_err(a, o[0]), rs2 = reg_or_err(a, o[1]);
        emit32(a, enc_b(pc_offset(a, o[2], 13), rs2, rs1, d->f3));
        return;
    }
    case F_U: {
        if (!want_ops(a, n, 2, mn)) return;
        int rd = reg_or_err(a, o[0]);
        emit32(a, (imm20(a, o[1], d->op == 0x17) << 12) | ((uint32_t)rd << 7) | d->op);
        return;
    }
    case F_JAL:
        if (n == 1)
            emit32(a, enc_j(pc_offset(a, o[0], 21), 1));
        else if (want_ops(a, n, 2, mn)) {
            int rd = reg_or_err(a, o[0]);
            emit32(a, enc_j(pc_offset(a, o[1], 21), rd));
        }
        return;
    case F_JALR: {
        int rd = 1, rs1, base;
        int32_t imm = 0;
        if (n == 1) { /* jalr rs | jalr imm(rs) */
            if (parse_mem(a, o[0], &imm, &base))
                rs1 = base;
            else
                rs1 = reg_or_err(a, o[0]);
        } else if (n == 2) { /* jalr rd, rs | jalr rd, imm(rs) */
            rd = reg_or_err(a, o[0]);
            if (parse_mem(a, o[1], &imm, &base))
                rs1 = base;
            else
                rs1 = reg_or_err(a, o[1]);
        } else if (want_ops(a, n, 3, mn)) { /* jalr rd, rs, imm */
            rd = reg_or_err(a, o[0]);
            rs1 = reg_or_err(a, o[1]);
            imm = imm12(a, o[2]);
        } else {
            return;
        }
        emit32(a, enc_i(imm, rs1, 0, rd, 0x67));
        return;
    }
    case F_FIXED:
        if (want_ops(a, n, 0, mn)) emit32(a, d->op);
        return;
    case F_CSR:
    case F_CSRI: {
        if (!want_ops(a, n, 3, mn)) return;
        int rd = reg_or_err(a, o[0]), c = parse_csr(a, o[1]);
        int src = d->fmt == F_CSR ? reg_or_err(a, o[2])
                                  : (int)uimm(a, o[2], 31, "CSR immediate out of range 0..31");
        emit32(a, ((uint32_t)c << 20) | ((uint32_t)src << 15) | ((uint32_t)d->f3 << 12) |
                      ((uint32_t)rd << 7) | 0x73);
        return;
    }
    case F_FENCE: {
        uint32_t pred = 15, succ = 15;
        if (n == 2) {
            pred = fence_bits(a, o[0]);
            succ = fence_bits(a, o[1]);
        } else if (n != 0) {
            want_ops(a, n, 2, mn);
            return;
        }
        emit32(a, (pred << 24) | (succ << 20) | 0x0F);
        return;
    }
    }
}

/* Pseudo-instructions. Returns 1 if `mn` was one. */
static int do_pseudo(asm_t *a, str mn, str *o, int n) {
#define IS(s) str_ieq(mn, s)
#define NEED(k)                                                                                    \
    do {                                                                                           \
        if (!want_ops(a, n, k, mn)) return 1;                                                      \
    } while (0)
    if (IS("nop")) {
        NEED(0);
        emit32(a, 0x00000013);
    } else if (IS("li")) {
        NEED(2);
        do_li(a, reg_or_err(a, o[0]), o[1]);
    } else if (IS("la") || IS("lla")) {
        NEED(2);
        int rd = reg_or_err(a, o[0]);
        int32_t lo = emit_auipc_pcrel(a, rd, o[1]);
        emit32(a, enc_i(lo, rd, 0, rd, 0x13));
    } else if (IS("mv")) {
        NEED(2);
        emit32(a, enc_i(0, reg_or_err(a, o[1]), 0, reg_or_err(a, o[0]), 0x13));
    } else if (IS("not")) {
        NEED(2);
        emit32(a, enc_i(-1, reg_or_err(a, o[1]), 4, reg_or_err(a, o[0]), 0x13));
    } else if (IS("neg")) {
        NEED(2);
        emit32(a, enc_r(0x20, reg_or_err(a, o[1]), 0, 0, reg_or_err(a, o[0]), 0x33));
    } else if (IS("seqz")) {
        NEED(2);
        emit32(a, enc_i(1, reg_or_err(a, o[1]), 3, reg_or_err(a, o[0]), 0x13));
    } else if (IS("snez")) {
        NEED(2);
        emit32(a, enc_r(0, reg_or_err(a, o[1]), 0, 3, reg_or_err(a, o[0]), 0x33));
    } else if (IS("sltz")) {
        NEED(2);
        emit32(a, enc_r(0, 0, reg_or_err(a, o[1]), 2, reg_or_err(a, o[0]), 0x33));
    } else if (IS("sgtz")) {
        NEED(2);
        emit32(a, enc_r(0, reg_or_err(a, o[1]), 0, 2, reg_or_err(a, o[0]), 0x33));
    } else if (IS("beqz") || IS("bnez") || IS("bltz") || IS("bgez") || IS("blez") || IS("bgtz")) {
        NEED(2);
        int r = reg_or_err(a, o[0]);
        int32_t off = pc_offset(a, o[1], 13);
        if (IS("beqz"))
            emit32(a, enc_b(off, 0, r, 0));
        else if (IS("bnez"))
            emit32(a, enc_b(off, 0, r, 1));
        else if (IS("bltz"))
            emit32(a, enc_b(off, 0, r, 4));
        else if (IS("bgez"))
            emit32(a, enc_b(off, 0, r, 5));
        else if (IS("blez"))
            emit32(a, enc_b(off, r, 0, 5));
        else
            emit32(a, enc_b(off, r, 0, 4));
    } else if (IS("bgt") || IS("ble") || IS("bgtu") || IS("bleu")) {
        NEED(3);
        int rs = reg_or_err(a, o[0]), rt = reg_or_err(a, o[1]);
        int32_t off = pc_offset(a, o[2], 13);
        uint32_t f3 = IS("bgt") ? 4 : IS("ble") ? 5 : IS("bgtu") ? 6 : 7;
        emit32(a, enc_b(off, rs, rt, f3)); /* operands swapped */
    } else if (IS("j") || IS("tail")) {
        NEED(1);
        emit32(a, enc_j(pc_offset(a, o[0], 21), 0));
    } else if (IS("call")) {
        NEED(1);
        emit32(a, enc_j(pc_offset(a, o[0], 21), 1));
    } else if (IS("jr")) {
        NEED(1);
        emit32(a, enc_i(0, reg_or_err(a, o[0]), 0, 0, 0x67));
    } else if (IS("ret")) {
        NEED(0);
        emit32(a, 0x00008067);
    } else if (IS("csrr")) {
        NEED(2);
        int rd = reg_or_err(a, o[0]), c = parse_csr(a, o[1]);
        emit32(a, ((uint32_t)c << 20) | (2u << 12) | ((uint32_t)rd << 7) | 0x73);
    } else if (IS("csrw") || IS("csrs") || IS("csrc")) {
        NEED(2);
        int c = parse_csr(a, o[0]), rs = reg_or_err(a, o[1]);
        uint32_t f3 = IS("csrw") ? 1 : IS("csrs") ? 2 : 3;
        emit32(a, ((uint32_t)c << 20) | ((uint32_t)rs << 15) | (f3 << 12) | 0x73);
    } else if (IS("csrwi") || IS("csrsi") || IS("csrci")) {
        NEED(2);
        int c = parse_csr(a, o[0]);
        uint32_t u = uimm(a, o[1], 31, "CSR immediate out of range 0..31");
        uint32_t f3 = IS("csrwi") ? 5 : IS("csrsi") ? 6 : 7;
        emit32(a, ((uint32_t)c << 20) | (u << 15) | (f3 << 12) | 0x73);
    } else if (IS("rdcycle") || IS("rdtime") || IS("rdinstret") || IS("rdcycleh") ||
               IS("rdtimeh") || IS("rdinstreth")) {
        NEED(1);
        uint32_t c = IS("rdcycle")     ? 0xC00
                     : IS("rdtime")    ? 0xC01
                     : IS("rdinstret") ? 0xC02
                     : IS("rdcycleh")  ? 0xC80
                     : IS("rdtimeh")   ? 0xC81
                                       : 0xC82;
        emit32(a, (c << 20) | (2u << 12) | ((uint32_t)reg_or_err(a, o[0]) << 7) | 0x73);
    } else {
        return 0;
    }
    return 1;
#undef IS
#undef NEED
}

/* ------------------------------------------------------------------------ */
/* Directives                                                               */
/* ------------------------------------------------------------------------ */

static void set_section(asm_t *a, str name) {
    name = trim(name);
    if (name.n >= 2 && name.p[0] == '"' && name.p[name.n - 1] == '"')
        name = (str){name.p + 1, name.n - 2};
#define PREFIX(s) (name.n >= strlen(s) && memcmp(name.p, s, strlen(s)) == 0)
    if (PREFIX(".text"))
        a->sec = SEC_TEXT;
    else if (PREFIX(".data") || PREFIX(".rodata") || PREFIX(".sdata") || PREFIX(".srodata"))
        a->sec = SEC_DATA;
    else if (PREFIX(".bss") || PREFIX(".sbss") || PREFIX(".tbss"))
        a->sec = SEC_BSS;
    else
        a->sec = SEC_NONE; /* debug info, notes, attributes: dropped */
#undef PREFIX
}

static void align_to(asm_t *a, uint32_t align) {
    if (!align || (align & (align - 1))) {
        error(a, "alignment must be a power of two");
        return;
    }
    if (align > 4096) {
        error(a, "alignment above 4096 is not supported");
        return;
    }
    if (align > a->align[a->sec]) a->align[a->sec] = align;
    uint32_t pad = (align - (a->off[a->sec] & (align - 1))) & (align - 1);
    if (a->sec == SEC_TEXT && !(a->off[a->sec] & 3)) {
        for (; pad >= 4; pad -= 4) emit32(a, 0x00000013); /* nops */
    }
    emit_fill(a, pad, 0);
}

static void data_values(asm_t *a, str *o, int n, uint32_t size) {
    for (int i = 0; i < n; i++) {
        val v = eval(a, o[i]);
        if (!v.bad && !v.unresolved && size < 8) {
            int64_t lo = -((int64_t)1 << (size * 8 - 1)), hi = ((int64_t)1 << (size * 8)) - 1;
            if (v.v < lo || v.v > hi) error_at(a, "value does not fit", o[i]);
        }
        uint8_t b[8];
        for (uint32_t k = 0; k < size; k++) b[k] = (uint8_t)((uint64_t)v.v >> (8 * k));
        emit_bytes(a, b, size);
    }
}

static void data_string(asm_t *a, str s, int zero) {
    s = trim(s);
    if (s.n < 2 || s.p[0] != '"' || s.p[s.n - 1] != '"') {
        error_at(a, "expected a string, got", s);
        return;
    }
    const char *p = s.p + 1, *end = s.p + s.n - 1;
    while (p < end) {
        int c;
        if (parse_escape(&p, end, &c) < 0) {
            error_at(a, "bad escape in string", s);
            return;
        }
        uint8_t b = (uint8_t)c;
        emit_bytes(a, &b, 1);
    }
    if (zero) emit_fill(a, 1, 0);
}

static void define_label(asm_t *a, str name);

static void define_equ(asm_t *a, str name, str expr) {
    name = trim(name);
    if (!name.n || !is_ident0(name.p[0])) {
        error_at(a, "bad symbol name", name);
        return;
    }
    for (size_t i = 1; i < name.n; i++)
        if (!is_ident(name.p[i])) {
            error_at(a, "bad symbol name", name);
            return;
        }
    sym *s = sym_find(a, name);
    if (s) {
        if (a->pass == 2 && s->kind == SYM_EQU && s->line == a->line) return;
        error_at(a, "symbol already defined", name);
        return;
    }
    if (a->pass == 2) return; /* pass 1 failed to add it; already reported */
    s = sym_add(a, name);
    if (!s) return;
    s->kind = SYM_EQU;
    s->expr = dup_n(trim(expr).p, trim(expr).n);
    if (!s->expr) a->oom = 1;
    s->sec = a->sec;
    s->off = a->off[a->sec];
    s->line = a->line;
}

static void do_directive(asm_t *a, str mn, str rest) {
    str o[64];
    int n = split_ops(rest, o, 64);
    if (n > 64) {
        error(a, "too many operands (max 64 per line)");
        n = 64;
    }
#define IS(s) str_ieq(mn, s)
    if (IS(".text"))
        a->sec = SEC_TEXT;
    else if (IS(".data") || IS(".rodata"))
        a->sec = SEC_DATA;
    else if (IS(".bss"))
        a->sec = SEC_BSS;
    else if (IS(".section")) {
        if (n < 1)
            error(a, ".section needs a name");
        else
            set_section(a, o[0]);
    } else if (IS(".byte"))
        data_values(a, o, n, 1);
    else if (IS(".half") || IS(".short") || IS(".2byte"))
        data_values(a, o, n, 2);
    else if (IS(".word") || IS(".long") || IS(".4byte"))
        data_values(a, o, n, 4);
    else if (IS(".dword") || IS(".quad") || IS(".8byte"))
        data_values(a, o, n, 8);
    else if (IS(".ascii") || IS(".asciz") || IS(".string")) {
        for (int i = 0; i < n; i++) data_string(a, o[i], !IS(".ascii"));
    } else if (IS(".zero") || IS(".space") || IS(".skip")) {
        if (n < 1 || n > 2) {
            error_at(a, "expected size[, fill] for", mn);
            return;
        }
        val v = eval(a, o[0]);
        uint32_t fill = n == 2 ? uimm(a, o[1], 255, "fill byte out of range") : 0;
        if (v.unresolved)
            error_at(a, "size must be a constant", o[0]);
        else if (v.bad)
            return;
        else if (v.v < 0 || v.v > 64 * 1024 * 1024)
            error_at(a, "bad size", o[0]);
        else
            emit_fill(a, (uint32_t)v.v, (uint8_t)fill);
    } else if (IS(".align") || IS(".p2align") || IS(".balign")) {
        if (n < 1) {
            error_at(a, "missing operand for", mn);
            return;
        }
        val v = eval(a, o[0]);
        if (v.unresolved)
            error_at(a, "alignment must be a constant", o[0]);
        else if (v.bad)
            return;
        else if (IS(".balign"))
            align_to(a, (uint32_t)v.v);
        else if (v.v < 0 || v.v > 12)
            error_at(a, "alignment out of range 0..12", o[0]);
        else
            align_to(a, 1u << v.v);
    } else if (IS(".globl") || IS(".global")) {
        for (int i = 0; i < n; i++) {
            /* Marked global in pass 2, when every label exists. */
            if (a->pass == 2) {
                sym *s = sym_find(a, o[i]);
                if (s) s->global = 1;
            }
        }
    } else if (IS(".comm") || IS(".lcomm")) {
        /* .comm name, size[, align]: a zeroed object in .bss. */
        if (n < 2 || n > 3) {
            error_at(a, "expected name, size[, align] for", mn);
            return;
        }
        val size = eval(a, o[1]);
        val al = n == 3 ? eval(a, o[2]) : (val){0};
        if (size.unresolved || size.bad || size.v < 0 || size.v > 64 * 1024 * 1024) {
            error_at(a, "bad size", o[1]);
            return;
        }
        if (n == 3 && (al.unresolved || al.bad || al.v < 1 || al.v > 4096 || (al.v & (al.v - 1)))) {
            error_at(a, "bad alignment", o[2]);
            return;
        }
        int saved = a->sec;
        a->sec = SEC_BSS;
        align_to(a, n == 3 ? (uint32_t)al.v : (size.v >= 8 ? 8 : size.v >= 4 ? 4 : 1));
        define_label(a, trim(o[0]));
        emit_fill(a, (uint32_t)size.v, 0);
        a->sec = saved;
        if (a->pass == 2 && IS(".comm")) {
            sym *sy = sym_find(a, trim(o[0]));
            if (sy) sy->global = 1;
        }
    } else if (IS(".equ") || IS(".set")) {
        if (n != 2)
            error_at(a, "expected name, value for", mn);
        else
            define_equ(a, o[0], o[1]);
    } else if (IS(".end")) {
        a->ended = 1;
    } else if (IS(".option") || IS(".file") || IS(".ident") || IS(".type") || IS(".size") ||
               IS(".attribute") || IS(".local") || IS(".weak") || IS(".hidden") || IS(".addrsig") ||
               IS(".addrsig_sym") || IS(".loc") || IS(".variant_cc") ||
               (mn.n > 5 && memcmp(mn.p, ".cfi_", 5) == 0)) {
        /* Metadata that does not change the bytes. */
    } else {
        error_at(a, "unknown directive", mn);
    }
#undef IS
}

/* ------------------------------------------------------------------------ */
/* Lines                                                                    */
/* ------------------------------------------------------------------------ */

static void define_label(asm_t *a, str name) {
    if (a->sec == SEC_NONE) return;
    int numeric = 1;
    for (size_t i = 0; i < name.n; i++)
        if (!is_digit(name.p[i])) numeric = 0;
    if (numeric) {
        if (a->pass == 1) {
            if (grow((void **)&a->locals, &a->localcap, a->nlocals + 1, sizeof(local_label)) < 0) {
                a->oom = 1;
                return;
            }
            int num = 0;
            for (size_t i = 0; i < name.n && i < 9; i++) num = num * 10 + (name.p[i] - '0');
            a->locals[a->nlocals++] = (local_label){num, a->sec, a->off[a->sec]};
        }
        a->local_seen++;
        return;
    }
    sym *s = sym_find(a, name);
    if (a->pass == 1) {
        if (s) {
            error_at(a, "label defined twice", name);
            return;
        }
        s = sym_add(a, name);
        if (!s) return;
        s->kind = SYM_LABEL;
        s->sec = a->sec;
        s->off = a->off[a->sec];
        s->line = a->line;
    } else if (s && s->kind == SYM_LABEL && s->line == a->line && s->off != a->off[a->sec]) {
        error_at(a, "internal error: label moved between passes", name);
    }
}

static void statement(asm_t *a, str s) {
    s = trim(s);
    /* Labels: "name:" or "1:" at the start, possibly several. */
    for (;;) {
        size_t i = 0;
        if (i < s.n && (is_ident0(s.p[i]) || is_digit(s.p[i]))) {
            while (i < s.n && is_ident(s.p[i])) i++;
            if (i < s.n && s.p[i] == ':') {
                define_label(a, (str){s.p, i});
                s = trim((str){s.p + i + 1, s.n - i - 1});
                continue;
            }
        }
        break;
    }
    if (!s.n) return;

    size_t i = 0;
    while (i < s.n && !is_space(s.p[i]) && s.p[i] != '=') i++;
    str mn = {s.p, i};
    str rest = trim((str){s.p + i, s.n - i});

    if (rest.n && rest.p[0] == '=' && (rest.n < 2 || rest.p[1] != '=')) {
        define_equ(a, mn, (str){rest.p + 1, rest.n - 1});
        return;
    }
    if (mn.p[0] == '.' && !find_insn(mn)) {
        do_directive(a, mn, rest);
        return;
    }
    str o[8];
    int n = split_ops(rest, o, 8);
    if (n > 8) {
        error_at(a, "too many operands for", mn);
        return;
    }
    const insn_def *d = find_insn(mn);
    if (d)
        do_real(a, d, mn, o, n);
    else if (!do_pseudo(a, mn, o, n))
        error_at(a, "unknown instruction", mn);
}

/* Split a source line into statements: strip comments ('#' or "//", outside
 * quotes) and split at ';'. */
static void line(asm_t *a, str l) {
    const char *start = l.p;
    char q = 0;
    for (size_t i = 0; i < l.n; i++) {
        char c = l.p[i];
        if (q) {
            if (c == '\\')
                i++;
            else if (c == q)
                q = 0;
            continue;
        }
        if (c == '"' || c == '\'') {
            /* '"' is a character constant, not the start of a string. */
            if (c == '\'' && i + 2 < l.n && l.p[i + 2] == '\'') {
                i += 2;
                continue;
            }
            q = c;
        } else if (c == '#' || (c == '/' && i + 1 < l.n && l.p[i + 1] == '/')) {
            statement(a, (str){start, (size_t)(l.p + i - start)});
            return;
        } else if (c == ';') {
            statement(a, (str){start, (size_t)(l.p + i - start)});
            start = l.p + i + 1;
        }
    }
    statement(a, (str){start, (size_t)(l.p + l.n - start)});
}

static void run_pass(asm_t *a, int pass) {
    a->pass = pass;
    a->line = 0;
    a->sec = SEC_TEXT;
    a->ended = 0;
    a->local_seen = 0;
    a->li_index = 0;
    a->npcrel = 0;
    for (int i = 0; i < NSEC; i++) a->off[i] = 0;

    const char *p = a->src, *end = a->src + a->len;
    while (p < end && !a->ended && !a->oom) {
        const char *nl = memchr(p, '\n', (size_t)(end - p));
        const char *le = nl ? nl : end;
        a->line++;
        line(a, (str){p, (size_t)(le - p)});
        p = nl ? nl + 1 : end;
    }

    /* No _start but a main: add a stub that calls main and exits with its
     * return value, so compiler output runs as is. */
    a->line = 0;
    str start_name = {"_start", 6}, main_name = {"main", 4};
    sym *st = sym_find(a, start_name), *mn = sym_find(a, main_name);
    if (mn && mn->kind == SYM_LABEL && (!st || (pass == 2 && st->line == 0))) {
        a->sec = SEC_TEXT;
        align_to(a, 4);
        if (pass == 1) {
            sym *s = sym_add(a, start_name);
            if (s) {
                s->kind = SYM_LABEL;
                s->sec = SEC_TEXT;
                s->off = a->off[SEC_TEXT];
                s->line = 0;
                s->global = 1;
            }
        }
        str o[1] = {{"main", 4}};
        do_pseudo(a, (str){"call", 4}, o, 1);
        emit32(a, enc_i(93, 0, 0, 17, 0x13)); /* li a7, 93 */
        emit32(a, 0x00000073);                /* ecall */
    }
}

static void free_asm(asm_t *a) {
    for (uint32_t i = 0; i < a->nsyms; i++) {
        free(a->syms[i].name);
        free(a->syms[i].expr);
    }
    free(a->syms);
    free(a->hash);
    free(a->locals);
    free(a->li_size);
    free(a->pcrels);
}

static uint32_t align_up(uint32_t v, uint32_t al) { return (v + al - 1) & ~(al - 1); }

int rv_assemble(const char *src, size_t len, uint32_t base, rv_image *img) {
    memset(img, 0, sizeof *img);
    asm_t A, *a = &A;
    memset(a, 0, sizeof A);
    a->src = src;
    a->len = len;
    for (int i = 0; i < NSEC; i++) a->align[i] = 4;
    a->base[SEC_TEXT] = base;

    run_pass(a, 1);

    if (!a->nerrors && !a->oom) {
        uint32_t text = a->off[SEC_TEXT], data = a->off[SEC_DATA], bss = a->off[SEC_BSS];
        uint32_t data_al = a->align[SEC_DATA] < 16 ? 16 : a->align[SEC_DATA];
        uint32_t bss_al = a->align[SEC_BSS] < 16 ? 16 : a->align[SEC_BSS];
        uint64_t data_addr = align_up(base + text, data_al);
        uint64_t bss_addr = (uint64_t)align_up((uint32_t)(data_addr + data), bss_al);
        if ((uint64_t)base + text > 0xFFFFFFFFull || bss_addr + bss > 0x100000000ull) {
            a->line = 0;
            error(a, "program does not fit in the 32-bit address space");
        } else {
            a->base[SEC_DATA] = (uint32_t)data_addr;
            a->base[SEC_BSS] = (uint32_t)bss_addr;
            a->end_bss = (uint32_t)(bss_addr + bss);
            img->size = data ? (uint32_t)(data_addr + data - base) : text;
            img->bytes = calloc(1, img->size ? img->size : 1);
            img->line_of_word = calloc(text / 4 + 1, sizeof(uint32_t));
            if (!img->bytes || !img->line_of_word) a->oom = 1;
            a->out = img->bytes;
            a->line_of_word = img->line_of_word;
            img->base = base;
            img->text_size = text;
            img->data_addr = (uint32_t)data_addr;
            img->bss_addr = (uint32_t)bss_addr;
            img->bss_size = bss;
        }
    }

    if (!a->nerrors && !a->oom) run_pass(a, 2);

    if (a->oom) {
        a->line = 0;
        a->nerrors++;
        err_put(a, "out of memory\n", 14);
    }
    if (a->nerrors > MAX_ERRORS) {
        static const char more[] = "too many errors; stopping\n";
        err_put(a, more, sizeof more - 1);
    }

    if (!a->nerrors) {
        img->syms = calloc(a->nsyms ? a->nsyms : 1, sizeof(rv_symbol));
        if (img->syms) {
            for (uint32_t i = 0; i < a->nsyms; i++) {
                sym *s = &a->syms[i];
                /* Only labels: .equ constants are not addresses. */
                if (s->kind != SYM_LABEL || s->sec == SEC_NONE) continue;
                uint32_t v = a->base[s->sec] + s->off;
                img->syms[img->nsyms].name = s->name;
                img->syms[img->nsyms].value = v;
                img->syms[img->nsyms].global = s->global;
                img->nsyms++;
                s->name = NULL; /* moved */
            }
        }
        uint32_t ev;
        img->entry = rv_image_lookup(img, "_start", &ev) == 0 ? ev : base;
    }
    img->errors = a->errors;
    img->nerrors = a->nerrors;
    free_asm(a);
    if (img->nerrors) {
        free(img->bytes);
        img->bytes = NULL;
        img->size = 0;
    }
    return img->nerrors ? -1 : 0;
}

void rv_image_free(rv_image *img) {
    for (uint32_t i = 0; i < img->nsyms; i++) free(img->syms[i].name);
    free(img->syms);
    free(img->bytes);
    free(img->line_of_word);
    free(img->errors);
    memset(img, 0, sizeof *img);
}

int rv_image_lookup(const rv_image *img, const char *name, uint32_t *value) {
    for (uint32_t i = 0; i < img->nsyms; i++)
        if (!strcmp(img->syms[i].name, name)) {
            *value = img->syms[i].value;
            return 0;
        }
    return -1;
}

/* Prefer a global label, then a non-local one (not .L...). */
const char *rv_image_symbol_at(const rv_image *img, uint32_t addr) {
    const char *best = NULL;
    int rank = -1;
    for (uint32_t i = 0; i < img->nsyms; i++) {
        const rv_symbol *s = &img->syms[i];
        if (s->value != addr) continue;
        int r = s->global ? 2 : (s->name[0] == '.' && s->name[1] == 'L') ? 0 : 1;
        if (r > rank) best = s->name, rank = r;
    }
    return best;
}
