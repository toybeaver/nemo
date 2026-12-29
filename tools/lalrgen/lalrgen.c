/*
 * lalrgen - LALR(1) parser generator for the nemo compiler.
 *
 * Usage: lalrgen -o parser.c -H parser.h [-r report.txt] grammar
 *
 * Grammar file format:
 *
 *     declarations
 *     %%
 *     rules
 *     %%
 *     C code, copied to the end of the generated source file
 *
 * Declarations:
 *
 *     %token NAME ["text"] ...   Declare tokens. The optional string is the
 *                                name that <prefix>_token_name() returns.
 *     %left NAME ...             Declare tokens with a precedence level and
 *     %right NAME ...            an associativity. Each line has a higher
 *     %nonassoc NAME ...         precedence than the lines before it.
 *     %start name                Set the start symbol. The default is the
 *                                left side of the first rule.
 *     %prefix name               Set the prefix of generated names.
 *                                The default is "yy".
 *     %value { type }            Set the C type of semantic values.
 *                                The default is "int".
 *     %header { code }           Code for the top of the generated header.
 *     %{ code %}                 Code for the top of the generated source.
 *
 * Rules:
 *
 *     name : SYMBOL other { action } | SYMBOL %prec TOKEN | ;
 *
 * An action is C code and it must be the last element of an alternative.
 * In an action, $$ is the value of the rule and $1, $2, ... are the values
 * of the symbols. The variable "user" is the pointer given to the parser.
 * Without an action, the value of a rule is the value of its first symbol.
 * The value of an empty rule without an action has all bytes zero.
 *
 * A conflict that precedence does not resolve is an error.
 */
#include <ctype.h>
#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------------------
 * Utilities
 * --------------------------------------------------------------------- */

static const char *g_path = "<input>";

static void die(const char *fmt, ...)
{
    va_list ap;

    fputs("lalrgen: ", stderr);
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
    exit(1);
}

static void die_at(int line, const char *fmt, ...)
{
    va_list ap;

    fprintf(stderr, "%s:%d: error: ", g_path, line);
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
    exit(1);
}

static void *xmalloc(size_t n)
{
    void *p = malloc(n ? n : 1);

    if (!p)
        die("out of memory");
    return p;
}

static void *xcalloc(size_t n, size_t size)
{
    void *p = calloc(n ? n : 1, size);

    if (!p)
        die("out of memory");
    return p;
}

static void *xrealloc(void *p, size_t n)
{
    p = realloc(p, n ? n : 1);
    if (!p)
        die("out of memory");
    return p;
}

static char *xstrndup(const char *s, size_t n)
{
    char *p = xmalloc(n + 1);

    memcpy(p, s, n);
    p[n] = '\0';
    return p;
}

static void append_str(char **dst, const char *s)
{
    size_t a = *dst ? strlen(*dst) : 0, b = strlen(s);

    *dst = xrealloc(*dst, a + b + 2);
    memcpy(*dst + a, s, b);
    (*dst)[a + b] = '\n';
    (*dst)[a + b + 1] = '\0';
}

typedef struct {
    int *v;
    int n, cap;
} IntVec;

static void iv_push(IntVec *a, int x)
{
    if (a->n == a->cap) {
        a->cap = a->cap ? a->cap * 2 : 8;
        a->v = xrealloc(a->v, (size_t)a->cap * sizeof *a->v);
    }
    a->v[a->n++] = x;
}

/* ------------------------------------------------------------------------
 * Grammar
 * --------------------------------------------------------------------- */

enum { SYM_UNKNOWN, SYM_TERM, SYM_NONTERM };
enum { ASSOC_NONE, ASSOC_LEFT, ASSOC_RIGHT, ASSOC_NONASSOC };

typedef struct {
    char *name;
    char *alias;   /* C string literal with quotes, or NULL */
    int kind;
    int prec;      /* 0 = no precedence */
    int assoc;
    int line;      /* line of first use */
    int code;      /* terminals: 0..nterm-1, nonterminals: nterm.. */
    int nullable;
    IntVec rules;  /* rules that have this symbol on the left side */
} Symbol;

typedef struct {
    int lhs;
    int *rhs;
    int len;
    int prec;
    int prec_sym;  /* raw symbol of %prec, or -1 */
    char *action;
    int line;
} Rule;

/* Symbols in order of first use. Index 0 is $end, index 1 is $accept. */
static Symbol **g_raw;
static int g_nraw, g_rawcap;

/* Symbols by code, set by finish_grammar(). */
static Symbol **g_sym;
static int g_nterm, g_nnt;

/* Rule 0 is "$accept: start $end". */
static Rule *g_rule;
static int g_nrule, g_rulecap;

static int g_start = -1;
static char *g_prefix = "yy";
static char *g_upper;
static char *g_value_type = "int";
static char *g_header_code;
static char *g_prologue;
static char *g_epilogue;

static int intern(const char *name, int line)
{
    Symbol *s;
    int i;

    for (i = 0; i < g_nraw; i++)
        if (!strcmp(g_raw[i]->name, name))
            return i;
    if (g_nraw == g_rawcap) {
        g_rawcap = g_rawcap ? g_rawcap * 2 : 64;
        g_raw = xrealloc(g_raw, (size_t)g_rawcap * sizeof *g_raw);
    }
    s = xcalloc(1, sizeof *s);
    s->name = xstrndup(name, strlen(name));
    s->line = line;
    g_raw[g_nraw] = s;
    return g_nraw++;
}

static int add_rule(int lhs, int *rhs, int len, int prec_sym, char *action,
                    int line)
{
    Rule *r;

    if (g_nrule == g_rulecap) {
        g_rulecap = g_rulecap ? g_rulecap * 2 : 64;
        g_rule = xrealloc(g_rule, (size_t)g_rulecap * sizeof *g_rule);
    }
    r = &g_rule[g_nrule];
    r->lhs = lhs;
    r->rhs = rhs;
    r->len = len;
    r->prec = 0;
    r->prec_sym = prec_sym;
    r->action = action;
    r->line = line;
    return g_nrule++;
}

/* ------------------------------------------------------------------------
 * Grammar file lexer
 * --------------------------------------------------------------------- */

enum {
    T_EOF, T_IDENT, T_DIRECTIVE, T_MARK, T_COLON, T_BAR, T_SEMI, T_CODE,
    T_PROLOGUE, T_STRING
};

static char *g_src;
static size_t g_pos;
static int g_line = 1;

static int g_tok;
static char *g_text;
static int g_tokline;

/*
 * If a C string, character constant or comment starts at s[i], return the
 * index after it. If not, return i.
 */
static size_t skip_c_lexeme(const char *s, size_t i, int *line)
{
    if (s[i] == '"' || s[i] == '\'') {
        char quote = s[i++];

        while (s[i] && s[i] != quote) {
            if (s[i] == '\\' && s[i + 1])
                i++;
            if (s[i] == '\n' && line)
                ++*line;
            i++;
        }
        return s[i] ? i + 1 : i;
    }
    if (s[i] == '/' && s[i + 1] == '*') {
        i += 2;
        while (s[i] && !(s[i] == '*' && s[i + 1] == '/')) {
            if (s[i] == '\n' && line)
                ++*line;
            i++;
        }
        return s[i] ? i + 2 : i;
    }
    if (s[i] == '/' && s[i + 1] == '/') {
        while (s[i] && s[i] != '\n')
            i++;
        return i;
    }
    return i;
}

static void skip_space(void)
{
    for (;;) {
        char c = g_src[g_pos];

        if (c == '\n') {
            g_line++;
            g_pos++;
        } else if (c == ' ' || c == '\t' || c == '\r') {
            g_pos++;
        } else if (c == '/' && (g_src[g_pos + 1] == '*' ||
                                g_src[g_pos + 1] == '/')) {
            g_pos = skip_c_lexeme(g_src, g_pos, &g_line);
        } else {
            return;
        }
    }
}

/* Read a code block. g_pos is immediately after the opening brace. */
static char *scan_code(void)
{
    size_t start = g_pos;
    int depth = 1, startline = g_line;

    while (g_src[g_pos]) {
        size_t skip = skip_c_lexeme(g_src, g_pos, &g_line);
        char c;

        if (skip != g_pos) {
            g_pos = skip;
            continue;
        }
        c = g_src[g_pos++];
        if (c == '\n') {
            g_line++;
        } else if (c == '{') {
            depth++;
        } else if (c == '}' && --depth == 0) {
            return xstrndup(g_src + start, g_pos - 1 - start);
        }
    }
    die_at(startline, "the code block has no closing brace");
    return NULL;
}

static int is_ident_char(char c)
{
    return isalnum((unsigned char)c) || c == '_';
}

static void next(void)
{
    size_t start;
    char c;

    skip_space();
    g_tokline = g_line;
    g_text = NULL;
    start = g_pos;
    c = g_src[g_pos];
    if (!c) {
        g_tok = T_EOF;
    } else if (isalpha((unsigned char)c) || c == '_') {
        while (is_ident_char(g_src[g_pos]))
            g_pos++;
        g_text = xstrndup(g_src + start, g_pos - start);
        g_tok = T_IDENT;
    } else if (c == ':') {
        g_pos++;
        g_tok = T_COLON;
    } else if (c == '|') {
        g_pos++;
        g_tok = T_BAR;
    } else if (c == ';') {
        g_pos++;
        g_tok = T_SEMI;
    } else if (c == '{') {
        g_pos++;
        g_text = scan_code();
        g_tok = T_CODE;
    } else if (c == '"') {
        g_pos = skip_c_lexeme(g_src, g_pos, NULL);
        if (g_pos - start < 2 || g_src[g_pos - 1] != '"' ||
            memchr(g_src + start, '\n', g_pos - start))
            die_at(g_line, "the string has no closing quote");
        g_text = xstrndup(g_src + start, g_pos - start);
        g_tok = T_STRING;
    } else if (c == '%' && g_src[g_pos + 1] == '%') {
        g_pos += 2;
        g_tok = T_MARK;
    } else if (c == '%' && g_src[g_pos + 1] == '{') {
        const char *end = strstr(g_src + g_pos, "%}");
        const char *p;

        if (!end)
            die_at(g_line, "the %%{ block has no closing %%}");
        g_text = xstrndup(g_src + g_pos + 2,
                          (size_t)(end - (g_src + g_pos + 2)));
        for (p = g_text; *p; p++)
            if (*p == '\n')
                g_line++;
        g_pos = (size_t)(end - g_src) + 2;
        g_tok = T_PROLOGUE;
    } else if (c == '%' && isalpha((unsigned char)g_src[g_pos + 1])) {
        g_pos++;
        while (is_ident_char(g_src[g_pos]))
            g_pos++;
        g_text = xstrndup(g_src + start + 1, g_pos - start - 1);
        g_tok = T_DIRECTIVE;
    } else {
        die_at(g_line, "unexpected character '%c'", c);
    }
}

/* ------------------------------------------------------------------------
 * Grammar file parser
 * --------------------------------------------------------------------- */

static void expect(int tok, const char *what)
{
    if (g_tok != tok)
        die_at(g_tokline, "expected %s", what);
}

static char *trim(char *s)
{
    size_t n;

    while (isspace((unsigned char)*s))
        s++;
    n = strlen(s);
    while (n > 0 && isspace((unsigned char)s[n - 1]))
        s[--n] = '\0';
    return s;
}

static Symbol *declare_token(int allow_existing)
{
    int raw = intern(g_text, g_tokline);
    Symbol *s = g_raw[raw];

    if (s->kind == SYM_NONTERM)
        die_at(g_tokline, "'%s' is not a valid token name", s->name);
    if (s->kind == SYM_TERM && !allow_existing)
        die_at(g_tokline, "token '%s' is declared two times", s->name);
    s->kind = SYM_TERM;
    next();
    if (g_tok == T_STRING) {
        s->alias = g_text;
        next();
    }
    return s;
}

static void parse_decls(void)
{
    int level = 0;

    for (;;) {
        const char *d = g_text;

        if (g_tok == T_MARK) {
            next();
            return;
        }
        if (g_tok == T_PROLOGUE) {
            append_str(&g_prologue, g_text);
            next();
            continue;
        }
        expect(T_DIRECTIVE, "a declaration or %%");
        next();
        if (!strcmp(d, "token")) {
            expect(T_IDENT, "a token name");
            while (g_tok == T_IDENT)
                declare_token(0);
        } else if (!strcmp(d, "left") || !strcmp(d, "right") ||
                   !strcmp(d, "nonassoc")) {
            int assoc = d[0] == 'l' ? ASSOC_LEFT :
                        d[0] == 'r' ? ASSOC_RIGHT : ASSOC_NONASSOC;

            level++;
            expect(T_IDENT, "a token name");
            while (g_tok == T_IDENT) {
                int line = g_tokline;
                Symbol *s = declare_token(1);

                if (s->prec)
                    die_at(line, "token '%s' already has a precedence",
                           s->name);
                s->prec = level;
                s->assoc = assoc;
            }
        } else if (!strcmp(d, "start")) {
            expect(T_IDENT, "a symbol name");
            g_start = intern(g_text, g_tokline);
            next();
        } else if (!strcmp(d, "prefix")) {
            expect(T_IDENT, "a prefix");
            g_prefix = g_text;
            next();
        } else if (!strcmp(d, "value")) {
            expect(T_CODE, "a type in braces");
            g_value_type = trim(g_text);
            if (!*g_value_type)
                die_at(g_tokline, "the value type is empty");
            next();
        } else if (!strcmp(d, "header")) {
            expect(T_CODE, "code in braces");
            append_str(&g_header_code, g_text);
            next();
        } else {
            die_at(g_tokline, "unknown declaration %%%s", d);
        }
    }
}

static void parse_alternative(int lhs)
{
    IntVec rhs = {0};
    int prec_sym = -1, line = g_tokline;
    char *action = NULL;

    while (g_tok == T_IDENT) {
        iv_push(&rhs, intern(g_text, g_tokline));
        next();
    }
    if (g_tok == T_DIRECTIVE && !strcmp(g_text, "prec")) {
        next();
        expect(T_IDENT, "a token name after %prec");
        prec_sym = intern(g_text, g_tokline);
        next();
    }
    if (g_tok == T_CODE) {
        action = g_text;
        next();
    }
    if (g_tok != T_BAR && g_tok != T_SEMI)
        die_at(g_tokline, action
               ? "an action must be the last element of an alternative"
               : "expected '|' or ';'");
    add_rule(lhs, rhs.v, rhs.n, prec_sym, action, line);
}

static void parse_rules(void)
{
    while (g_tok != T_EOF && g_tok != T_MARK) {
        int lhs;

        expect(T_IDENT, "a rule name");
        lhs = intern(g_text, g_tokline);
        if (g_raw[lhs]->kind == SYM_TERM)
            die_at(g_tokline, "token '%s' cannot have rules",
                   g_raw[lhs]->name);
        g_raw[lhs]->kind = SYM_NONTERM;
        next();
        expect(T_COLON, "':' after the rule name");
        do {
            next();
            parse_alternative(lhs);
        } while (g_tok == T_BAR);
        next();
    }
    if (g_tok == T_MARK)
        g_epilogue = g_src + g_pos;
}

/* Give each symbol its code and change the rules from raw indexes to codes. */
static void finish_grammar(void)
{
    int i, k, nt = 0;

    if (g_nrule == 1)
        die("%s: the grammar has no rules", g_path);
    if (g_start < 0)
        g_start = g_rule[1].lhs;
    for (i = 0; i < g_nraw; i++) {
        Symbol *s = g_raw[i];

        if (s->kind == SYM_UNKNOWN)
            die_at(s->line, "symbol '%s' is not a token and has no rules",
                   s->name);
        if (s->kind == SYM_TERM)
            s->code = g_nterm++;
        else
            g_nnt++;
    }
    if (g_raw[g_start]->kind != SYM_NONTERM)
        die("%s: start symbol '%s' is a token", g_path,
            g_raw[g_start]->name);
    g_sym = xmalloc((size_t)(g_nterm + g_nnt) * sizeof *g_sym);
    for (i = 0; i < g_nraw; i++) {
        Symbol *s = g_raw[i];

        if (s->kind == SYM_NONTERM)
            s->code = g_nterm + nt++;
        g_sym[s->code] = s;
    }

    g_rule[0].rhs = xmalloc(2 * sizeof(int));
    g_rule[0].rhs[0] = g_start;
    g_rule[0].rhs[1] = 0;
    g_rule[0].len = 2;

    for (i = 0; i < g_nrule; i++) {
        Rule *r = &g_rule[i];

        r->lhs = g_raw[r->lhs]->code;
        for (k = 0; k < r->len; k++)
            r->rhs[k] = g_raw[r->rhs[k]]->code;
        iv_push(&g_sym[r->lhs]->rules, i);
        if (r->prec_sym >= 0) {
            Symbol *p = g_raw[r->prec_sym];

            if (p->kind != SYM_TERM || !p->prec)
                die_at(r->line, "%%prec symbol '%s' has no precedence",
                       p->name);
            r->prec = p->prec;
        } else {
            for (k = r->len - 1; k >= 0; k--) {
                if (r->rhs[k] < g_nterm) {
                    r->prec = g_sym[r->rhs[k]]->prec;
                    break;
                }
            }
        }
    }
}

static void mark_reachable(int sym, char *seen)
{
    const IntVec *rs = &g_sym[sym]->rules;
    int i, k;

    seen[sym] = 1;
    for (i = 0; i < rs->n; i++) {
        const Rule *r = &g_rule[rs->v[i]];

        for (k = 0; k < r->len; k++)
            if (!seen[r->rhs[k]])
                mark_reachable(r->rhs[k], seen);
    }
}

/* Find nullable symbols and reject or report symbols that have no use. */
static void check_grammar(void)
{
    char *flag = xcalloc((size_t)(g_nterm + g_nnt), 1);
    int i, k, changed;

    do {
        changed = 0;
        for (i = 0; i < g_nrule; i++) {
            const Rule *r = &g_rule[i];

            if (g_sym[r->lhs]->nullable)
                continue;
            for (k = 0; k < r->len && g_sym[r->rhs[k]]->nullable; k++)
                ;
            if (k == r->len)
                g_sym[r->lhs]->nullable = changed = 1;
        }
    } while (changed);

    /* A symbol is productive if it derives a string of tokens. */
    memset(flag, 1, (size_t)g_nterm);
    do {
        changed = 0;
        for (i = 0; i < g_nrule; i++) {
            const Rule *r = &g_rule[i];

            if (flag[r->lhs])
                continue;
            for (k = 0; k < r->len && flag[r->rhs[k]]; k++)
                ;
            if (k == r->len)
                flag[r->lhs] = (char)(changed = 1);
        }
    } while (changed);
    for (i = g_nterm; i < g_nterm + g_nnt; i++)
        if (!flag[i])
            die_at(g_sym[i]->line,
                   "symbol '%s' cannot derive a string of tokens",
                   g_sym[i]->name);

    memset(flag, 0, (size_t)(g_nterm + g_nnt));
    mark_reachable(g_nterm, flag);
    for (i = g_nterm; i < g_nterm + g_nnt; i++)
        if (!flag[i])
            fprintf(stderr, "%s:%d: warning: symbol '%s' is not used\n",
                    g_path, g_sym[i]->line, g_sym[i]->name);
    free(flag);
}

/* ------------------------------------------------------------------------
 * LR(0) automaton
 *
 * An item is a rule with a dot position. Item numbers are sequential:
 * item_base[rule] + dot.
 * --------------------------------------------------------------------- */

static int *g_item_base;
static int *g_item_rule;
static int *g_item_sym;   /* symbol after the dot, or -1 at the end */
static int g_nitem;
static int g_maxlen;

typedef struct State {
    int id;
    int *kernel;
    int nkernel;
    IntVec tsym;   /* transition symbols, in increasing order */
    IntVec tto;    /* transition target states */
    IntVec tntt;   /* nonterminal transition index, or -1 */
    IntVec red;    /* rules that this state can reduce */
    unsigned *la;  /* one lookahead set for each entry of red */
    struct State *hnext;
} State;

#define HASH_SIZE 4096

static State **g_state;
static int g_nstate, g_statecap;
static State *g_hash[HASH_SIZE];

static void build_items(void)
{
    int i, k;

    g_item_base = xmalloc((size_t)g_nrule * sizeof(int));
    for (i = 0; i < g_nrule; i++) {
        g_item_base[i] = g_nitem;
        g_nitem += g_rule[i].len + 1;
        if (g_rule[i].len > g_maxlen)
            g_maxlen = g_rule[i].len;
    }
    g_item_rule = xmalloc((size_t)g_nitem * sizeof(int));
    g_item_sym = xmalloc((size_t)g_nitem * sizeof(int));
    for (i = 0; i < g_nrule; i++) {
        for (k = 0; k <= g_rule[i].len; k++) {
            g_item_rule[g_item_base[i] + k] = i;
            g_item_sym[g_item_base[i] + k] =
                k < g_rule[i].len ? g_rule[i].rhs[k] : -1;
        }
    }
}

static int get_state(const int *kernel, int n)
{
    unsigned h = 2166136261u;
    State *s;
    int i;

    for (i = 0; i < n; i++)
        h = (h ^ (unsigned)kernel[i]) * 16777619u;
    h %= HASH_SIZE;
    for (s = g_hash[h]; s; s = s->hnext)
        if (s->nkernel == n &&
            !memcmp(s->kernel, kernel, (size_t)n * sizeof *kernel))
            return s->id;

    s = xcalloc(1, sizeof *s);
    s->id = g_nstate;
    s->kernel = xmalloc((size_t)n * sizeof *kernel);
    memcpy(s->kernel, kernel, (size_t)n * sizeof *kernel);
    s->nkernel = n;
    s->hnext = g_hash[h];
    g_hash[h] = s;
    if (g_nstate == g_statecap) {
        g_statecap = g_statecap ? g_statecap * 2 : 256;
        g_state = xrealloc(g_state, (size_t)g_statecap * sizeof *g_state);
    }
    g_state[g_nstate] = s;
    return g_nstate++;
}

/*
 * Write the closure of the kernel of s to out and return the item count.
 * stamp has one entry for each nonterminal. mark must be different for
 * each call that uses the same stamp array, and not zero.
 */
static int closure(const State *s, int *out, int *stamp, int mark)
{
    int n = s->nkernel, i, j;

    memcpy(out, s->kernel, (size_t)n * sizeof *out);
    for (i = 0; i < n; i++) {
        int x = g_item_sym[out[i]];

        if (x >= g_nterm && stamp[x - g_nterm] != mark) {
            const IntVec *rs = &g_sym[x]->rules;

            stamp[x - g_nterm] = mark;
            for (j = 0; j < rs->n; j++)
                out[n++] = g_item_base[rs->v[j]];
        }
    }
    return n;
}

typedef struct {
    int sym, item;
} Pair;

static int pair_cmp(const void *a, const void *b)
{
    const Pair *x = a, *y = b;

    if (x->sym != y->sym)
        return x->sym < y->sym ? -1 : 1;
    return x->item < y->item ? -1 : x->item > y->item;
}

static void build_states(void)
{
    int *items = xmalloc((size_t)g_nitem * sizeof *items);
    int *kernel = xmalloc((size_t)g_nitem * sizeof *kernel);
    int *stamp = xcalloc((size_t)g_nnt, sizeof *stamp);
    Pair *pairs = xmalloc((size_t)g_nitem * sizeof *pairs);
    int i, j, k;

    get_state(&g_item_base[0], 1);
    for (i = 0; i < g_nstate; i++) {
        State *s = g_state[i];
        int n = closure(s, items, stamp, i + 1), np = 0;

        for (j = 0; j < n; j++) {
            int x = g_item_sym[items[j]];

            if (x < 0) {
                iv_push(&s->red, g_item_rule[items[j]]);
            } else {
                pairs[np].sym = x;
                pairs[np].item = items[j] + 1;
                np++;
            }
        }
        qsort(pairs, (size_t)np, sizeof *pairs, pair_cmp);
        for (j = 0; j < np; j = k) {
            for (k = j; k < np && pairs[k].sym == pairs[j].sym; k++)
                kernel[k - j] = pairs[k].item;
            iv_push(&s->tsym, pairs[j].sym);
            iv_push(&s->tto, get_state(kernel, k - j));
            iv_push(&s->tntt, -1);
        }
    }
    free(items);
    free(kernel);
    free(stamp);
    free(pairs);
}

/* Return the index of the transition of state on sym. It must exist. */
static int find_trans(int state, int sym)
{
    const State *s = g_state[state];
    int i;

    for (i = 0; i < s->tsym.n; i++)
        if (s->tsym.v[i] == sym)
            return i;
    die("internal error: state %d has no transition on %s", state,
        g_sym[sym]->name);
    return -1;
}

/* ------------------------------------------------------------------------
 * LALR(1) lookahead sets (DeRemer and Pennello)
 * --------------------------------------------------------------------- */

#define BIT_SET(b, i) ((b)[(i) / 32] |= 1u << ((i) % 32))
#define BIT_TEST(b, i) (((b)[(i) / 32] >> ((i) % 32)) & 1u)

static int g_words;          /* words in one terminal set */
static int g_nntt;           /* nonterminal transitions */
static int *g_ntt_state;
static int *g_ntt_sym;
static int *g_ntt_to;
static unsigned *g_follow;   /* one terminal set for each transition */
static IntVec *g_edge;       /* relation used by digraph() */
static int *g_dg_mark;
static int *g_dg_stack;
static int g_dg_top;

static unsigned *follow_set(int ntt)
{
    return g_follow + (size_t)ntt * (size_t)g_words;
}

static void dg_traverse(int x)
{
    unsigned *fx = follow_set(x);
    int depth, i, j;

    g_dg_stack[g_dg_top++] = x;
    depth = g_dg_top;
    g_dg_mark[x] = depth;
    for (i = 0; i < g_edge[x].n; i++) {
        int y = g_edge[x].v[i];
        const unsigned *fy = follow_set(y);

        if (g_dg_mark[y] == 0)
            dg_traverse(y);
        if (g_dg_mark[y] < g_dg_mark[x])
            g_dg_mark[x] = g_dg_mark[y];
        for (j = 0; j < g_words; j++)
            fx[j] |= fy[j];
    }
    if (g_dg_mark[x] == depth) {
        for (;;) {
            int top = g_dg_stack[--g_dg_top];

            g_dg_mark[top] = INT_MAX;
            if (top == x)
                break;
            memcpy(follow_set(top), fx, (size_t)g_words * sizeof *fx);
        }
    }
}

/*
 * For each node x, add to its set the sets of all nodes that x can get to
 * through g_edge. Then remove all edges.
 */
static void digraph(void)
{
    int i;

    memset(g_dg_mark, 0, (size_t)g_nntt * sizeof *g_dg_mark);
    g_dg_top = 0;
    for (i = 0; i < g_nntt; i++)
        if (g_dg_mark[i] == 0)
            dg_traverse(i);
    for (i = 0; i < g_nntt; i++)
        g_edge[i].n = 0;
}

static void compute_lookaheads(void)
{
    IntVec lookback = {0};   /* triples: state, rule, transition */
    int *path = xmalloc((size_t)(g_maxlen + 1) * sizeof *path);
    int i, j, k;

    for (i = 0; i < g_nstate; i++)
        for (j = 0; j < g_state[i]->tsym.n; j++)
            if (g_state[i]->tsym.v[j] >= g_nterm)
                g_state[i]->tntt.v[j] = g_nntt++;
    g_ntt_state = xmalloc((size_t)g_nntt * sizeof(int));
    g_ntt_sym = xmalloc((size_t)g_nntt * sizeof(int));
    g_ntt_to = xmalloc((size_t)g_nntt * sizeof(int));
    for (i = 0; i < g_nstate; i++) {
        const State *s = g_state[i];

        for (j = 0; j < s->tsym.n; j++) {
            if (s->tntt.v[j] >= 0) {
                g_ntt_state[s->tntt.v[j]] = i;
                g_ntt_sym[s->tntt.v[j]] = s->tsym.v[j];
                g_ntt_to[s->tntt.v[j]] = s->tto.v[j];
            }
        }
    }

    g_words = (g_nterm + 31) / 32;
    g_follow = xcalloc((size_t)g_nntt * (size_t)g_words, sizeof *g_follow);
    g_edge = xcalloc((size_t)g_nntt, sizeof *g_edge);
    g_dg_mark = xmalloc((size_t)g_nntt * sizeof(int));
    g_dg_stack = xmalloc((size_t)g_nntt * sizeof(int));

    /* Direct read sets and the "reads" relation give the read sets. */
    for (i = 0; i < g_nntt; i++) {
        const State *r = g_state[g_ntt_to[i]];

        for (j = 0; j < r->tsym.n; j++) {
            int x = r->tsym.v[j];

            if (x < g_nterm)
                BIT_SET(follow_set(i), x);
            else if (g_sym[x]->nullable)
                iv_push(&g_edge[i], r->tntt.v[j]);
        }
    }
    digraph();

    /* Read sets and the "includes" relation give the follow sets. */
    for (i = 0; i < g_nntt; i++) {
        const IntVec *rs = &g_sym[g_ntt_sym[i]]->rules;

        for (j = 0; j < rs->n; j++) {
            const Rule *r = &g_rule[rs->v[j]];

            path[0] = g_ntt_state[i];
            for (k = 0; k < r->len; k++)
                path[k + 1] = g_state[path[k]]->tto.v[
                    find_trans(path[k], r->rhs[k])];
            iv_push(&lookback, path[r->len]);
            iv_push(&lookback, rs->v[j]);
            iv_push(&lookback, i);
            for (k = r->len - 1; k >= 0; k--) {
                int x = r->rhs[k];

                if (x < g_nterm)
                    break;
                iv_push(&g_edge[g_state[path[k]]->tntt.v[
                            find_trans(path[k], x)]], i);
                if (!g_sym[x]->nullable)
                    break;
            }
        }
    }
    digraph();

    /* The lookahead set of a reduction is the union of its lookbacks. */
    for (i = 0; i < g_nstate; i++)
        g_state[i]->la = xcalloc((size_t)g_state[i]->red.n * (size_t)g_words,
                                 sizeof(unsigned));
    for (i = 0; i < lookback.n; i += 3) {
        State *s = g_state[lookback.v[i]];
        const unsigned *f = follow_set(lookback.v[i + 2]);

        for (j = 0; j < s->red.n; j++) {
            if (s->red.v[j] == lookback.v[i + 1]) {
                for (k = 0; k < g_words; k++)
                    s->la[(size_t)j * (size_t)g_words + (size_t)k] |= f[k];
                break;
            }
        }
    }
    free(path);
    free(lookback.v);
}

/* ------------------------------------------------------------------------
 * Parse tables
 *
 * Action entry: 0 = error, n > 0 = shift and go to state n, n < 0 = reduce
 * rule -n, g_nstate = accept. State 0 is never the target of a shift and
 * rule 0 is never reduced, thus the encoding is not ambiguous.
 * --------------------------------------------------------------------- */

#define ACT_NONASSOC INT_MIN

static int *g_action;   /* g_nstate rows, g_nterm columns */
static int *g_goto;     /* g_nstate rows, g_nnt columns */
static int g_conflicts;

static void print_item(FILE *f, int rule, int dot)
{
    const Rule *r = &g_rule[rule];
    int k;

    fprintf(f, "%s:", g_sym[r->lhs]->name);
    for (k = 0; k < r->len; k++) {
        if (k == dot)
            fputs(" .", f);
        fprintf(f, " %s", g_sym[r->rhs[k]]->name);
    }
    if (dot == r->len)
        fputs(" .", f);
}

static void report_conflict(int state, int term, const char *kind, int rule,
                            int other_rule)
{
    fprintf(stderr, "%s:%d: error: state %d: %s conflict on token %s\n",
            g_path, g_rule[rule].line, state, kind, g_sym[term]->name);
    if (other_rule) {
        fputs("    reduce: ", stderr);
        print_item(stderr, other_rule, -1);
        fputc('\n', stderr);
    } else {
        fprintf(stderr, "    shift:  %s\n", g_sym[term]->name);
    }
    fputs("    reduce: ", stderr);
    print_item(stderr, rule, -1);
    fputc('\n', stderr);
    g_conflicts++;
}

static void build_tables(void)
{
    int i, j, t;

    g_action = xcalloc((size_t)g_nstate * (size_t)g_nterm, sizeof(int));
    g_goto = xcalloc((size_t)g_nstate * (size_t)g_nnt, sizeof(int));
    for (i = 0; i < g_nstate; i++) {
        const State *s = g_state[i];
        int *row = g_action + (size_t)i * (size_t)g_nterm;

        for (j = 0; j < s->tsym.n; j++) {
            int x = s->tsym.v[j];

            if (x >= g_nterm)
                g_goto[(size_t)i * (size_t)g_nnt + (size_t)(x - g_nterm)] =
                    s->tto.v[j];
            else
                row[x] = x == 0 ? g_nstate : s->tto.v[j];
        }
        for (j = 0; j < s->red.n; j++) {
            const unsigned *la = s->la + (size_t)j * (size_t)g_words;
            int rule = s->red.v[j];

            for (t = 0; t < g_nterm; t++) {
                int rp = g_rule[rule].prec, tp = g_sym[t]->prec;

                if (!BIT_TEST(la, t) || row[t] == ACT_NONASSOC)
                    continue;
                if (row[t] == 0) {
                    row[t] = -rule;
                } else if (row[t] < 0) {
                    report_conflict(i, t, "reduce/reduce", rule, -row[t]);
                } else if (!rp || !tp) {
                    report_conflict(i, t, "shift/reduce", rule, 0);
                } else if (rp > tp ||
                           (rp == tp && g_sym[t]->assoc == ASSOC_LEFT)) {
                    row[t] = -rule;
                } else if (rp == tp && g_sym[t]->assoc == ASSOC_NONASSOC) {
                    row[t] = ACT_NONASSOC;
                }
            }
        }
        for (t = 0; t < g_nterm; t++)
            if (row[t] == ACT_NONASSOC)
                row[t] = 0;
    }
}

/* ------------------------------------------------------------------------
 * Report
 * --------------------------------------------------------------------- */

static void write_report(const char *path)
{
    FILE *f = fopen(path, "w");
    int *items = xmalloc((size_t)g_nitem * sizeof *items);
    int *stamp = xcalloc((size_t)g_nnt, sizeof *stamp);
    int i, j, k, t;

    if (!f)
        die("cannot write %s", path);
    fputs("Rules\n\n", f);
    for (i = 0; i < g_nrule; i++) {
        fprintf(f, "%5d  ", i);
        print_item(f, i, -1);
        fputc('\n', f);
    }
    for (i = 0; i < g_nstate; i++) {
        const State *s = g_state[i];
        int n = closure(s, items, stamp, i + 1);

        fprintf(f, "\nState %d\n\n", i);
        for (j = 0; j < n; j++) {
            int rule = g_item_rule[items[j]];

            fputs("    ", f);
            print_item(f, rule, items[j] - g_item_base[rule]);
            if (g_item_sym[items[j]] < 0) {
                const char *sep = "  [";

                for (k = 0; s->red.v[k] != rule; k++)
                    ;
                for (t = 0; t < g_nterm; t++) {
                    if (BIT_TEST(s->la + (size_t)k * (size_t)g_words, t)) {
                        fprintf(f, "%s%s", sep, g_sym[t]->name);
                        sep = ", ";
                    }
                }
                if (sep[0] == ',')
                    fputc(']', f);
            }
            fputc('\n', f);
        }
        if (s->tsym.n)
            fputc('\n', f);
        for (j = 0; j < s->tsym.n; j++) {
            int x = s->tsym.v[j];

            if (x == 0)
                fprintf(f, "    %-20s accept\n", g_sym[x]->name);
            else if (x < g_nterm &&
                     g_action[(size_t)i * (size_t)g_nterm + (size_t)x] !=
                     s->tto.v[j])
                fprintf(f, "    %-20s no shift because of precedence\n",
                        g_sym[x]->name);
            else
                fprintf(f, "    %-20s %s %d\n", g_sym[x]->name,
                        x < g_nterm ? "shift, go to state" : "go to state",
                        s->tto.v[j]);
        }
    }
    if (fclose(f))
        die("cannot write %s", path);
    free(items);
    free(stamp);
}

/* ------------------------------------------------------------------------
 * Output
 *
 * In a template, @p is the prefix, @P is the prefix in upper case, @V is
 * the value type and @A is the accept action.
 * --------------------------------------------------------------------- */

static const char TPL_HEADER[] =
"\n"
"typedef @V @p_value;\n"
"\n"
"/*\n"
" * Return the next token and write its value. Return @P_TOK_EOF at the end\n"
" * of the input. Return a negative number to stop the parser.\n"
" */\n"
"typedef int (*@p_lex_fn)(void *user, @p_value *value);\n"
"\n"
"/* Report a syntax error at token. expected has count tokens. */\n"
"typedef void (*@p_error_fn)(void *user, int token, const int *expected,\n"
"                            int count);\n"
"\n"
"/*\n"
" * Return 0 and write the value of the start symbol, 1 after a syntax\n"
" * error or a lexer stop, or 2 if there is no more memory.\n"
" */\n"
"int @p_parse(@p_lex_fn lex, @p_error_fn error, void *user,\n"
"             @p_value *result);\n"
"\n"
"const char *@p_token_name(int token);\n"
"\n"
"#endif\n";

static const char TPL_ENGINE_A[] =
"const char *@p_token_name(int token)\n"
"{\n"
"    if (token < 0 || token >= @P_TOK_COUNT)\n"
"        return \"invalid token\";\n"
"    return @p_names[token];\n"
"}\n"
"\n"
"int @p_parse(@p_lex_fn lex, @p_error_fn error, void *user,\n"
"             @p_value *result)\n"
"{\n"
"    int cap = 64, top = 0, tok = -1, status = 0;\n"
"    int *ss = malloc((size_t)cap * sizeof *ss);\n"
"    @p_value *vs = malloc((size_t)cap * sizeof *vs);\n"
"    @p_value lval, yyval;\n"
"\n"
"    if (!ss || !vs) {\n"
"        free(ss);\n"
"        free(vs);\n"
"        return 2;\n"
"    }\n"
"    ss[0] = 0;\n"
"    memset(&vs[0], 0, sizeof vs[0]);\n"
"    memset(&lval, 0, sizeof lval);\n"
"    for (;;) {\n"
"        int act;\n"
"\n"
"        if (top + 1 >= cap) {\n"
"            int *nss = realloc(ss, (size_t)cap * 2 * sizeof *ss);\n"
"            @p_value *nvs;\n"
"\n"
"            if (!nss) {\n"
"                status = 2;\n"
"                break;\n"
"            }\n"
"            ss = nss;\n"
"            nvs = realloc(vs, (size_t)cap * 2 * sizeof *vs);\n"
"            if (!nvs) {\n"
"                status = 2;\n"
"                break;\n"
"            }\n"
"            vs = nvs;\n"
"            cap *= 2;\n"
"        }\n"
"        if (tok < 0) {\n"
"            tok = lex(user, &lval);\n"
"            if (tok < 0 || tok >= @P_TOK_COUNT) {\n"
"                status = 1;\n"
"                break;\n"
"            }\n"
"        }\n"
"        act = @p_action[ss[top]][tok];\n"
"        if (act == @A) {\n"
"            *result = vs[top];\n"
"            break;\n"
"        }\n"
"        if (act > 0) {\n"
"            top++;\n"
"            ss[top] = act;\n"
"            vs[top] = lval;\n"
"            tok = -1;\n"
"            continue;\n"
"        }\n"
"        if (act < 0) {\n"
"            int rule = -act, len = @p_rule_len[rule];\n"
"            @p_value *yyv = vs + top - len + 1;\n"
"\n"
"            if (len > 0)\n"
"                yyval = yyv[0];\n"
"            else\n"
"                memset(&yyval, 0, sizeof yyval);\n"
"            switch (rule) {\n";

static const char TPL_ENGINE_B[] =
"            default:\n"
"                break;\n"
"            }\n"
"            top -= len;\n"
"            top++;\n"
"            ss[top] = @p_goto[ss[top - 1]][@p_rule_lhs[rule]];\n"
"            vs[top] = yyval;\n"
"            continue;\n"
"        }\n"
"        if (error) {\n"
"            int expected[@P_TOK_COUNT], count = 0, t;\n"
"\n"
"            for (t = 0; t < @P_TOK_COUNT; t++)\n"
"                if (@p_action[ss[top]][t] != 0)\n"
"                    expected[count++] = t;\n"
"            error(user, tok, expected, count);\n"
"        }\n"
"        status = 1;\n"
"        break;\n"
"    }\n"
"    free(ss);\n"
"    free(vs);\n"
"    return status;\n"
"}\n";

static void emit_tpl(FILE *f, const char *t)
{
    for (; *t; t++) {
        if (*t != '@') {
            fputc(*t, f);
            continue;
        }
        switch (*++t) {
        case 'p': fputs(g_prefix, f); break;
        case 'P': fputs(g_upper, f); break;
        case 'V': fputs(g_value_type, f); break;
        case 'A': fprintf(f, "%d", g_nstate); break;
        default: die("internal error: bad template");
        }
    }
}

static const char *int_type(const int *v, size_t n)
{
    int lo = 0, hi = 0;
    size_t i;

    for (i = 0; i < n; i++) {
        if (v[i] < lo)
            lo = v[i];
        if (v[i] > hi)
            hi = v[i];
    }
    if (lo >= -127 && hi <= 127)
        return "signed char";
    if (lo >= -32767 && hi <= 32767)
        return "short";
    return "int";
}

static void emit_table(FILE *f, const char *name, const int *v, int rows,
                       int cols)
{
    int i, j;

    fprintf(f, "static const %s %s_%s[%d][%d] = {\n",
            int_type(v, (size_t)rows * (size_t)cols), g_prefix, name, rows,
            cols);
    for (i = 0; i < rows; i++) {
        fputs("    {", f);
        for (j = 0; j < cols; j++)
            fprintf(f, "%s%d", j ? "," : "",
                    v[(size_t)i * (size_t)cols + (size_t)j]);
        fputs("},\n", f);
    }
    fputs("};\n\n", f);
}

static void emit_list(FILE *f, const char *name, const int *v, int n)
{
    int i;

    fprintf(f, "static const %s %s_%s[%d] = {", int_type(v, (size_t)n),
            g_prefix, name, n);
    for (i = 0; i < n; i++)
        fprintf(f, "%s%d", i % 16 ? "," : i ? ",\n    " : "\n    ", v[i]);
    fputs("\n};\n\n", f);
}

/* Copy an action and replace $$ and $N. */
static void emit_action(FILE *f, const Rule *r)
{
    const char *s = r->action;
    size_t i = 0;

    while (s[i]) {
        size_t skip = skip_c_lexeme(s, i, NULL);

        if (skip != i) {
            fwrite(s + i, 1, skip - i, f);
            i = skip;
        } else if (s[i] == '$' && s[i + 1] == '$') {
            fputs("yyval", f);
            i += 2;
        } else if (s[i] == '$' && isdigit((unsigned char)s[i + 1])) {
            int n = 0;

            for (i++; isdigit((unsigned char)s[i]); i++)
                if (n <= r->len)
                    n = n * 10 + (s[i] - '0');
            if (n < 1 || n > r->len)
                die_at(r->line, "$%d is not in the rule, which has %d "
                       "symbols", n, r->len);
            fprintf(f, "yyv[%d]", n - 1);
        } else {
            fputc(s[i++], f);
        }
    }
}

static void write_header(const char *path)
{
    FILE *f = fopen(path, "w");
    int i;

    if (!f)
        die("cannot write %s", path);
    fprintf(f, "/* Generated by lalrgen from %s. Do not edit. */\n", g_path);
    fprintf(f, "#ifndef %s_PARSER_GEN_H\n#define %s_PARSER_GEN_H\n\n",
            g_upper, g_upper);
    if (g_header_code)
        fprintf(f, "%s\n", g_header_code);
    fprintf(f, "enum {\n    %s_TOK_EOF = 0,\n", g_upper);
    for (i = 1; i < g_nterm; i++)
        fprintf(f, "    %s_TOK_%s = %d,\n", g_upper, g_sym[i]->name, i);
    fprintf(f, "    %s_TOK_COUNT = %d\n};\n", g_upper, g_nterm);
    emit_tpl(f, TPL_HEADER);
    if (fclose(f))
        die("cannot write %s", path);
}

static void write_source(const char *path, const char *header_path)
{
    FILE *f = fopen(path, "w");
    const char *base = strrchr(header_path, '/');
    int *lhs = xmalloc((size_t)g_nrule * sizeof *lhs);
    int *len = xmalloc((size_t)g_nrule * sizeof *len);
    int i;

    if (!f)
        die("cannot write %s", path);
    fprintf(f, "/* Generated by lalrgen from %s. Do not edit. */\n", g_path);
    fprintf(f, "#include <stdlib.h>\n#include <string.h>\n\n");
    fprintf(f, "#include \"%s\"\n\n", base ? base + 1 : header_path);
    if (g_prologue)
        fprintf(f, "%s\n", g_prologue);

    emit_table(f, "action", g_action, g_nstate, g_nterm);
    emit_table(f, "goto", g_goto, g_nstate, g_nnt);
    for (i = 0; i < g_nrule; i++) {
        lhs[i] = g_rule[i].lhs - g_nterm;
        len[i] = g_rule[i].len;
    }
    emit_list(f, "rule_lhs", lhs, g_nrule);
    emit_list(f, "rule_len", len, g_nrule);

    fprintf(f, "static const char *const %s_names[%d] = {\n", g_prefix,
            g_nterm);
    fputs("    \"end of input\",\n", f);
    for (i = 1; i < g_nterm; i++) {
        if (g_sym[i]->alias)
            fprintf(f, "    %s,\n", g_sym[i]->alias);
        else
            fprintf(f, "    \"%s\",\n", g_sym[i]->name);
    }
    fputs("};\n\n", f);

    emit_tpl(f, TPL_ENGINE_A);
    for (i = 1; i < g_nrule; i++) {
        if (!g_rule[i].action)
            continue;
        fprintf(f, "            case %d: /* ", i);
        print_item(f, i, -1);
        fprintf(f, " (line %d) */\n                {", g_rule[i].line);
        emit_action(f, &g_rule[i]);
        fputs("}\n                break;\n", f);
    }
    emit_tpl(f, TPL_ENGINE_B);
    if (g_epilogue)
        fprintf(f, "\n%s", g_epilogue);
    if (fclose(f))
        die("cannot write %s", path);
    free(lhs);
    free(len);
}

/* ------------------------------------------------------------------------
 * Main
 * --------------------------------------------------------------------- */

static char *read_file(const char *path)
{
    FILE *f = fopen(path, "rb");
    size_t n = 0, cap = 4096, got;
    char *buf = xmalloc(cap);

    if (!f)
        die("cannot read %s", path);
    while ((got = fread(buf + n, 1, cap - n - 1, f)) > 0) {
        n += got;
        if (n + 1 == cap) {
            cap *= 2;
            buf = xrealloc(buf, cap);
        }
    }
    if (ferror(f))
        die("cannot read %s", path);
    fclose(f);
    if (memchr(buf, '\0', n))
        die("%s contains a NUL character", path);
    buf[n] = '\0';
    return buf;
}

int main(int argc, char **argv)
{
    const char *out = NULL, *header = NULL, *report = NULL, *in = NULL;
    size_t k;
    int i;

    for (i = 1; i < argc; i++) {
        const char **opt = !strcmp(argv[i], "-o") ? &out :
                           !strcmp(argv[i], "-H") ? &header :
                           !strcmp(argv[i], "-r") ? &report : NULL;

        if (opt && i + 1 < argc)
            *opt = argv[++i];
        else if (!opt && argv[i][0] != '-' && !in)
            in = argv[i];
        else
            in = out = NULL, i = argc;
    }
    if (!in || !out || !header) {
        fputs("usage: lalrgen -o parser.c -H parser.h [-r report.txt] "
              "grammar\n", stderr);
        return 2;
    }

    g_path = in;
    g_src = read_file(in);
    intern("$end", 0);
    intern("$accept", 0);
    g_raw[0]->kind = SYM_TERM;
    g_raw[1]->kind = SYM_NONTERM;
    add_rule(1, NULL, 0, -1, NULL, 0);
    next();
    parse_decls();
    parse_rules();
    finish_grammar();
    check_grammar();

    g_upper = xstrndup(g_prefix, strlen(g_prefix));
    for (k = 0; g_upper[k]; k++)
        g_upper[k] = (char)toupper((unsigned char)g_upper[k]);

    build_items();
    build_states();
    compute_lookaheads();
    build_tables();
    if (report)
        write_report(report);
    if (g_conflicts)
        die("%s: %d conflict%s", g_path, g_conflicts,
            g_conflicts == 1 ? "" : "s");
    write_header(header);
    write_source(out, header);
    return 0;
}
