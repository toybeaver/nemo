#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "nemo.gen.h"

void error_at(const Lexer *lx, const char *at, const char *fmt, ...)
{
    int line = 1, col = 1;
    const char *p;
    va_list ap;

    for (p = lx->src; p < at; p++, col++)
        if (*p == '\n')
            line++, col = 0;
    fprintf(stderr, "%s:%d:%d: error: ", lx->file, line, col);
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
}

static int is_word(char c)
{
    return isalnum((unsigned char)c) || c == '_';
}

/*
 * Find a keyword or an operator by its name in the grammar. If len is not
 * zero, the name must be the len characters at s. If len is zero, the
 * longest name that starts at s wins. Return 0 if there is no token.
 */
static int find_token(const char *s, size_t len)
{
    size_t best_len = 0;
    int t, best = 0;

    /* shortcut: linear search for each token, use a hash table if the
     * lexer becomes slow. */
    for (t = NEMO_TOK_STRING + 1; t < NEMO_TOK_COUNT; t++) {
        const char *name = nemo_token_name(t);
        size_t n = strlen(name);

        if ((len ? n == len : n > best_len) && !strncmp(s, name, n)) {
            best = t;
            best_len = n;
        }
    }
    return best;
}

/*
 * Return the end of the character or escape at p, or NULL if it is bad.
 * For an escape, *cp gets the code point.
 */
static const char *scan_char(const char *p, unsigned long *cp)
{
    static const char names[] = "nrt\\'\"0e", values[] = "\n\r\t\\'\"\0\033";
    unsigned char c = (unsigned char)*p;
    const char *s;
    int n;

    if (c != '\\') {
        /* One UTF-8 sequence. */
        n = c == 0 ? 0 : c < 0x80 ? 1 : c < 0xC0 ? 0 : c < 0xE0 ? 2 :
            c < 0xF0 ? 3 : 4;
        for (c = 1; c < n; c++)
            if (((unsigned char)p[c] & 0xC0) != 0x80)
                return NULL;
        return n ? p + n : NULL;
    }
    p++;
    s = *p ? strchr(names, *p) : NULL;
    if (s) {
        *cp = (unsigned char)values[s - names];
        return p + 1;
    }
    n = *p == 'u' ? 4 : *p == 'U' ? 8 : -1;
    for (*cp = 0, p++; n > 0 && isxdigit((unsigned char)*p); n--, p++)
        *cp = *cp * 16 + (unsigned long)(isdigit((unsigned char)*p)
                                         ? *p - '0' : (*p | 32) - 'a' + 10);
    /* A surrogate or a value above U+10FFFF is not a character. */
    return n || *cp > 0x10FFFF || (*cp >= 0xD800 && *cp < 0xE000) ? NULL : p;
}

int decode_char(const char *p, const char **end, unsigned char *out)
{
    static const unsigned char lead[] = { 0, 0xC0, 0xE0, 0xF0 };
    unsigned long cp = 0;
    int n = 0, shift;

    *end = scan_char(p, &cp);
    if (*p != '\\') {
        n = (int)(*end - p);
        memcpy(out, p, (size_t)n);
    } else if (cp < 0x80) {
        out[n++] = (unsigned char)cp;
    } else {
        shift = cp < 0x800 ? 6 : cp < 0x10000 ? 12 : 18;
        out[n++] = (unsigned char)(lead[shift / 6] | cp >> shift);
        while ((shift -= 6) >= 0)
            out[n++] = (unsigned char)(0x80 | (cp >> shift & 0x3F));
    }
    return n;
}

static int fail(Lexer *lx, const char *at, const char *msg)
{
    error_at(lx, at, "%s", msg);
    return -1;
}

int lex(void *lexer, Node **value)
{
    Lexer *lx = lexer;
    const char *p = lx->p, *s;
    unsigned long cp;
    int tok = NEMO_TOK_INT;

    for (;;) {
        if (isspace((unsigned char)*p)) {
            p++;
        } else if (p[0] == '#' && p[1] == '#') {
            for (s = p, p += 2; *p && !(p[0] == '#' && p[1] == '#'); p++)
                if (*p == '\\' && p[1])
                    p++;
            if (!*p)
                return fail(lx, s, "the comment has no closing ##");
            p += 2;
        } else if (*p == '#') {
            while (*p && *p != '\n')
                p++;
        } else {
            break;
        }
    }

    s = p;
    if (!*p) {
        tok = NEMO_TOK_EOF;
    } else if (isdigit((unsigned char)*p)) {
        if (p[0] == '0' && (p[1] == 'x' || p[1] == 'b')) {
            for (p += 2; s[1] == 'x' ? isxdigit((unsigned char)*p)
                                     : *p == '0' || *p == '1'; p++)
                ;
            if (p == s + 2)
                return fail(lx, s, "the number has no digits");
        } else {
            while (isdigit((unsigned char)*p))
                p++;
            /* After a ".", digits are a tuple index and never a float. */
            if (!lx->after_dot && p[0] == '.' &&
                isdigit((unsigned char)p[1])) {
                for (p++; isdigit((unsigned char)*p); p++)
                    ;
                tok = NEMO_TOK_FLOAT;
            }
        }
        if (is_word(*p))
            return fail(lx, s, "the number is not valid");
    } else if (is_word(*p)) {
        while (is_word(*p))
            p++;
        tok = find_token(s, (size_t)(p - s));
        if (!tok)
            tok = NEMO_TOK_IDENT;
    } else if (*p == '\'') {
        p = p[1] == '\'' ? NULL : scan_char(p + 1, &cp);
        if (!p || *p++ != '\'')
            return fail(lx, s, "the character literal is not valid");
        tok = NEMO_TOK_CHAR;
    } else if (*p == '"') {
        for (p++; *p != '"'; ) {
            const char *end = scan_char(p, &cp);

            if (!*p)
                return fail(lx, s, "the string has no closing quote");
            if (!end)
                return fail(lx, p, "the string has a bad escape or a bad "
                            "UTF-8 character");
            p = end;
        }
        p++;
        tok = NEMO_TOK_STRING;
    } else {
        tok = find_token(p, 0);
        if (!tok)
            return fail(lx, p, "unexpected character");
        p += strlen(nemo_token_name(tok));
    }

    lx->after_dot = tok == NEMO_TOK_DOT;
    lx->tok = s;
    lx->p = p;
    *value = node(tok >= NEMO_TOK_IDENT && tok <= NEMO_TOK_STRING
                  ? N_IDENT + tok - NEMO_TOK_IDENT : N_TOKEN,
                  s, (int)(p - s));
    return tok;
}
