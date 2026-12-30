/*
 * Semantic analysis: find the declaration of each name and the type of each
 * expression, and reject a program that breaks a rule of the language.
 * The first error stops the compiler.
 */
#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "nemo.h"

typedef struct Scope {
    Sym *syms;
    struct Scope *up;
} Scope;

static const Lexer *lx;
static Scope *scope;
static Type *fun_ret;
static int loop_depth;
static Node *initial;           /* the global that gets its initial value */

static Type t_void = { TY_VOID, 0, 0, 0, 0, 0, 0, 0, 0 };
static Type t_bool = { TY_BOOL, 1, 0, 0, 0, 0, 0, 0, 0 };
static Type t_char = { TY_CHAR, 4, 0, 0, 0, 0, 0, 0, 0 };
static Type t_uint8 = { TY_INT, 1, 0, 0, 0, 0, 0, 0, 0 };
static Type t_int32 = { TY_INT, 4, 1, 0, 0, 0, 0, 0, 0 };
static Type t_int64 = { TY_INT, 8, 1, 0, 0, 0, 0, 0, 0 };
static Type t_int128 = { TY_INT, 16, 1, 0, 0, 0, 0, 0, 0 };
static Type t_isize = { TY_INT, 8, 1, 0, 0, 0, 0, 0, 0 };
static Type t_usize = { TY_INT, 8, 0, 0, 0, 0, 0, 0, 0 };
static Type t_float64 = { TY_FLOAT, 8, 0, 0, 0, 0, 0, 0, 0 };
static Type t_str = { TY_SLICE, 0, 0, 0, 0, &t_uint8, 0, 0, 0 };
static Type t_null = { TY_NULL, 0, 0, 0, 0, 0, 0, 0, 0 };
static Type t_int_lit = { TY_INT_LIT, 0, 0, 0, 0, 0, 0, 0, 0 };
static Type t_float_lit = { TY_FLOAT_LIT, 0, 0, 0, 0, 0, 0, 0, 0 };

static Type *expr(Node *n, Type *want);
static Type *type_of(Node *n);
static void complete(Type *t);
static void block(Node *n);
static void stmts(Node *list);

/* ---- Utilities ------------------------------------------------------- */

static void fail(const Node *n, const char *fmt, ...)
{
    char msg[512];
    va_list ap;

    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    error_at(lx, n->text, "%s", msg);
    exit(1);
}

static int is(const Node *n, const char *s)
{
    return (int)strlen(s) == n->len && !strncmp(n->text, s, (size_t)n->len);
}

static int same_name(const Node *a, const Node *b)
{
    return a->len == b->len && !memcmp(a->text, b->text, (size_t)a->len);
}

static Node *kid(const Node *n, int i)
{
    Node *c = n->child;

    while (i--)
        c = c->next;
    return c;
}

/* ---- Types ----------------------------------------------------------- */

static Type *new_type(int kind, Type *elem)
{
    Type *t = xalloc(sizeof *t);

    t->kind = kind;
    t->elem = elem;
    return t;
}

static void add_item(Type *t, Type *item)
{
    Type **items = xalloc((size_t)(t->nitems + 1) * sizeof *items);

    if (t->nitems)
        memcpy(items, t->items, (size_t)t->nitems * sizeof *items);
    free(t->items);
    t->items = items;
    t->items[t->nitems++] = item;
}

static int is_lit(const Type *t)
{
    return t->kind >= TY_NULL;
}

static int is_integer(const Type *t)
{
    return t->kind == TY_INT || t->kind == TY_INT_LIT;
}

static int is_number(const Type *t)
{
    return is_integer(t) || t->kind == TY_FLOAT || t->kind == TY_FLOAT_LIT;
}

static int is_record(const Type *t)
{
    return t->kind == TY_STRUCT || t->kind == TY_UNION;
}

static int same(const Type *a, const Type *b)
{
    int i;

    if (a == b)
        return 1;
    if (a->kind != b->kind || a->size != b->size ||
        a->is_signed != b->is_signed || a->len != b->len ||
        (is_record(a) && a->decl != b->decl) ||
        a->nitems != b->nitems ||
        (a->elem && !same(a->elem, b->elem)))
        return 0;
    for (i = 0; i < a->nitems; i++)
        if (!same(a->items[i], b->items[i]))
            return 0;
    return 1;
}

static void append(char *buf, const char *fmt, ...)
{
    size_t used = strlen(buf);
    va_list ap;

    va_start(ap, fmt);
    vsnprintf(buf + used, 256 - used, fmt, ap);
    va_end(ap);
}

static void format_type(char *buf, const Type *t)
{
    static const char *const simple[] = {
        "no value", "bool", "char", 0, 0, 0, 0, 0, 0, 0, 0, 0,
        "null", "an integer", "a float"
    };
    int i;

    switch (t->kind) {
    case TY_INT:
        if (t == &t_usize || t == &t_isize)
            append(buf, t->is_signed ? "isize" : "usize");
        else
            append(buf, "%sint%d", t->is_signed ? "" : "u", t->size * 8);
        break;
    case TY_FLOAT:
        append(buf, "float%d", t->size * 8);
        break;
    case TY_PTR:
        /* "*T[N]" is an array of pointers, so a pointer to an array gets
         * parentheses, which the type notation does not have. */
        append(buf, t->elem->kind == TY_ARRAY ? "*(" : "*");
        format_type(buf, t->elem);
        append(buf, t->elem->kind == TY_ARRAY ? ")" : "");
        break;
    case TY_SLICE:
        append(buf, "&");
        format_type(buf, t->elem);
        append(buf, "[]");
        break;
    case TY_ARRAY:
        format_type(buf, t->elem);
        append(buf, "[%ld]", t->len);
        break;
    case TY_TUPLE:
    case TY_FUN:
        append(buf, t->kind == TY_FUN ? "fun(" : "(");
        for (i = 0; i < t->nitems; i++) {
            append(buf, i ? ", " : "");
            format_type(buf, t->items[i]);
        }
        append(buf, ")");
        if (t->kind == TY_FUN) {
            append(buf, "[");
            if (t->elem->kind != TY_VOID)
                format_type(buf, t->elem);
            append(buf, "]");
        }
        break;
    case TY_STRUCT:
    case TY_UNION:
        append(buf, "%.*s", t->decl->len, t->decl->text);
        break;
    default:
        append(buf, "%s", simple[t->kind]);
    }
}

/* The result stays valid until the second call after this one. */
const char *type_name(const Type *t)
{
    static char bufs[2][256];
    static int next;
    char *buf = bufs[next ^= 1];

    buf[0] = '\0';
    format_type(buf, t);
    return buf;
}

/* Add one member to a layout that follows the rules of C. Return its offset. */
static long place(long *size, int *align, Type *member, int is_union)
{
    int a;
    long s = size_of(member, &a), offset = is_union ? 0 : (*size + a - 1) / a * a;

    if (a > *align)
        *align = a;
    if (offset + s > *size)
        *size = offset + s;
    return offset;
}

long tuple_offset(Type *t, int index)
{
    long size = 0, offset = 0;
    int a = 1, i;

    for (i = 0; i <= index; i++)
        offset = place(&size, &a, t->items[i], 0);
    return offset;
}

long size_of(Type *t, int *align)
{
    long size = 0;
    int a = 1, i;
    Node *f;

    switch (t->kind) {
    case TY_BOOL:
    case TY_CHAR:
    case TY_INT:
    case TY_FLOAT:
        size = a = t->size;
        break;
    case TY_PTR:
    case TY_FUN:
        size = a = 8;
        break;
    case TY_SLICE:
        size = 16;
        a = 8;
        break;
    case TY_ARRAY:
        size = size_of(t->elem, &a);
        /* The comparison also prevents an overflow of the multiplication. */
        size = t->len && size > MAX_SIZE / t->len ? MAX_SIZE + 1 : size * t->len;
        break;
    case TY_TUPLE:
        for (i = 0; i < t->nitems; i++)
            place(&size, &a, t->items[i], 0);
        break;
    case TY_STRUCT:
    case TY_UNION:
        complete(t);
        for (f = t->decl->child->child; f; f = f->next)
            f->value = place(&size, &a, f->type, t->kind == TY_UNION);
        break;
    default:
        break;
    }
    if (size > MAX_SIZE)
        fail(t->decl, "the type %s is too large", type_name(t));
    if (align)
        *align = a;
    return (size + a - 1) / a * a;
}

/* ---- Scopes ---------------------------------------------------------- */

static void push_scope(void)
{
    Scope *s = xalloc(sizeof *s);

    s->up = scope;
    scope = s;
}

static Sym *lookup(const Node *name)
{
    const Scope *sc;
    Sym *s;

    for (sc = scope; sc; sc = sc->up)
        for (s = sc->syms; s; s = s->next)
            if (same_name(s->node, name))
                return s;
    return NULL;
}

static Sym *declare(Node *n, int kind, Type *type)
{
    const Scope *sc;
    Sym *s;

    for (s = scope->syms; s; s = s->next)
        if (same_name(s->node, n))
            fail(n, "'%.*s' is already declared in this scope", n->len,
                 n->text);
    /* The first scope has the functions that the compiler supplies. */
    for (sc = scope; sc->up; sc = sc->up)
        ;
    for (s = sc->syms; s; s = s->next)
        if (same_name(s->node, n))
            fail(n, "'%.*s' is a function of the compiler", n->len, n->text);
    s = xalloc(sizeof *s);
    s->node = n;
    s->kind = kind;
    s->type = type;
    s->reg = -1;
    s->next = scope->syms;
    scope->syms = s;
    n->sym = s;
    return s;
}

/* ---- Type notation --------------------------------------------------- */

static Type *prim_type(const Node *n)
{
    static const int sizes[] = { 8, 16, 32, 64, 128 };
    char name[16];
    Type *t;
    int i, k;

    if (is(n, "bool"))
        return &t_bool;
    if (is(n, "char"))
        return &t_char;
    if (is(n, "str"))
        return &t_str;
    if (is(n, "usize"))
        return &t_usize;
    if (is(n, "isize"))
        return &t_isize;
    for (k = 0; k < 3; k++) {
        for (i = 0; i < 5; i++) {
            sprintf(name, "%s%d", k == 0 ? "uint" : k == 1 ? "int" : "float",
                    sizes[i]);
            if (is(n, name) && (k < 2 || i == 2 || i == 3)) {
                t = new_type(k == 2 ? TY_FLOAT : TY_INT, NULL);
                t->size = sizes[i] / 8;
                t->is_signed = k == 1;
                return t;
            }
        }
    }
    return NULL;
}

/* The type that a "struct", "union" or "type" declaration gives a name. */
static Type *sym_type(Sym *s, const Node *use)
{
    if (s->type)
        return s->type;
    if (s->state)
        fail(use, "type '%.*s' refers to itself", s->node->len,
             s->node->text);
    s->state = 1;
    s->type = type_of(s->node->child);
    return s->type;
}

unsigned long long int_value(const Node *n, unsigned long long *high)
{
    unsigned base = n->len > 2 && n->text[1] == 'x' ? 16 :
                    n->len > 2 && n->text[1] == 'b' ? 2 : 10;
    unsigned long long part[4] = { 0 }, carry;      /* 32 bits in each */
    int i, k;

    for (i = base == 10 ? 0 : 2; i < n->len; i++) {
        carry = isdigit((unsigned char)n->text[i])
                ? (unsigned long long)(n->text[i] - '0')
                : (unsigned long long)(tolower((unsigned char)n->text[i]) -
                                       'a' + 10);
        for (k = 0; k < 4; k++) {
            carry += part[k] * base;
            part[k] = carry & 0xffffffff;
            carry >>= 32;
        }
        if (carry)
            fail(n, "the number is too large");
    }
    if (high)
        *high = part[3] << 32 | part[2];
    else if (part[3] | part[2])
        fail(n, "the number is too large");
    return part[1] << 32 | part[0];
}

/* Make a function type from a list of parameters or of types. */
static Type *fun_type(const Node *list, Node *ret)
{
    Type *t = new_type(TY_FUN, ret->kind == N_NONE ? &t_void : type_of(ret));
    Node *c;

    for (c = list->child; c; c = c->next) {
        Type *p = type_of(c->kind == N_PARAM ? c->child : c);

        size_of(p, NULL);
        if (c->kind == N_PARAM)
            c->type = p;
        add_item(t, p);
    }
    return t;
}

static Type *type_of(Node *n)
{
    unsigned long long high;
    Type *t;
    Node *c;
    Sym *s;

    switch (n->kind) {
    case N_TYPE_NAME:
        t = prim_type(n);
        if (t)
            return t;
        s = lookup(n);
        if (!s || s->kind != SYM_TYPE)
            fail(n, "'%.*s' is not a type", n->len, n->text);
        return sym_type(s, n);
    case N_TYPE_PTR:
        return new_type(TY_PTR, type_of(n->child));
    case N_TYPE_SLICE:
        return new_type(TY_SLICE, type_of(n->child));
    case N_TYPE_ARRAY:
        t = new_type(TY_ARRAY, type_of(n->child));
        t->decl = n;
        t->len = (long)int_value(kid(n, 1), &high);
        if (high || t->len < 0)
            fail(kid(n, 1), "the array is too large");
        return t;
    case N_TYPE_TUPLE:
        t = new_type(TY_TUPLE, NULL);
        t->decl = n;
        for (c = n->child; c; c = c->next)
            add_item(t, type_of(c));
        return t;
    default:
        return fun_type(n->child, kid(n, 1));
    }
}

/* Find the types of the fields of a struct or union. */
static void complete(Type *t)
{
    Node *f, *g;

    if (t->state == 2)
        return;
    if (t->state == 1)
        fail(t->decl, "'%.*s' contains itself. Use a pointer",
             t->decl->len, t->decl->text);
    t->state = 1;
    for (f = t->decl->child->child; f; f = f->next) {
        for (g = t->decl->child->child; g != f; g = g->next)
            if (same_name(f, g))
                fail(f, "field '%.*s' is declared two times", f->len,
                     f->text);
        f->type = type_of(f->child);
        size_of(f->type, NULL);
    }
    t->state = 2;
    size_of(t, NULL);       /* gives each field its offset */
}

Node *find_field(Type *t, const Node *name)
{
    Node *f;

    complete(t);
    for (f = t->decl->child->child; f; f = f->next)
        if (same_name(f, name))
            return f;
    return NULL;
}

/* ---- Literals -------------------------------------------------------- */

/* Does the literal n, or its negative value, fit the integer type t? */
static int fits(const Node *n, const Type *t, int negative)
{
    unsigned long long high, low = int_value(n, &high), v;
    int bits = t->size * 8, need = high ? 64 : 0;

    for (v = high ? high : low; v; v >>= 1)
        need++;
    if (!t->is_signed)
        return need <= (negative ? 0 : bits);
    /* The lowest value of a signed type has only its top bit set. */
    if (negative && need == bits)
        return !(bits > 64 ? low | (high & (high - 1)) : low & (low - 1));
    return need < bits;
}

/* Stop if the literal n, or its negative value, does not fit its type. */
static void check_literal(const Node *n, int negative)
{
    const Type *t = n->type;
    long long v;
    int ok = 1;

    if (t->kind == TY_INT)
        ok = fits(n, t, negative);
    else if (t->kind == TY_FLOAT && const_value(n, &v))     /* infinity */
        ok = v != (t->size == 4 ? 0x7f800000LL : 0x7ff0000000000000LL);
    if (!ok)
        fail(n, "%s%.*s does not fit the type %s", negative ? "-" : "",
             n->len, n->text, type_name(t));
}

/* Do all the integer literals of the expression n fit the type t? */
static int all_fit(const Node *n, const Type *t)
{
    const Node *c;

    if (n->kind == N_INT)
        return fits(n, t, 0);
    if (n->kind == N_UNARY && n->text[0] == '-' && n->child->kind == N_INT)
        return fits(n->child, t, 1);
    for (c = n->child; c; c = c->next)
        if (c->type && is_lit(c->type) && !all_fit(c, t))
            return 0;
    return 1;
}

/* Give the type t to a literal, or to an expression made of literals. */
static void adapt(Node *n, Type *t)
{
    int from = n->type->kind, to = t->kind;
    Node *c;

    if (!(from == TY_INT_LIT ? to == TY_INT || to == TY_FLOAT :
          from == TY_FLOAT_LIT ? to == TY_FLOAT :
          to == TY_PTR || to == TY_SLICE || to == TY_FUN))
        fail(n, "expected %s, found %s", type_name(t), type_name(n->type));
    n->type = t;
    if (n->kind == N_INT || n->kind == N_FLOAT) {
        check_literal(n, 0);
    } else if (n->kind == N_UNARY && n->text[0] == '-' &&
               n->child->kind == N_INT) {
        n->child->type = t;
        check_literal(n->child, 1);
    } else {
        for (c = n->child; c; c = c->next)
            if (c->type && is_lit(c->type))
                adapt(c, t);
    }
}

/* Give a literal its default type. An integer gets the first of int32,
 * int64 and int128 that can hold it. */
static Type *concrete(Node *n)
{
    if (n->type->kind == TY_INT_LIT)
        adapt(n, all_fit(n, &t_int32) ? &t_int32 :
                 all_fit(n, &t_int64) ? &t_int64 : &t_int128);
    else if (n->type->kind == TY_FLOAT_LIT)
        adapt(n, &t_float64);
    else if (n->type->kind == TY_NULL)
        fail(n, "the type of 'null' is not known here");
    else if (n->type->kind == TY_VOID)
        fail(n, "the expression has no value");
    return n->type;
}

static Type *value(Node *n)
{
    expr(n, NULL);
    return concrete(n);
}

/* Check that n has the type want. Literals take that type. */
static Type *expect(Node *n, Type *want)
{
    Type *t = expr(n, want);

    if (is_lit(t))
        adapt(n, want);
    else if (!same(t, want))
        fail(n, "expected %s, found %s", type_name(want), type_name(t));
    return want;
}

/* An integer of any integer type. A literal becomes a usize. */
static void expect_integer(Node *n)
{
    Type *t = expr(n, NULL);

    if (t->kind == TY_INT_LIT)
        adapt(n, &t_usize);
    else if (t->kind != TY_INT)
        fail(n, "expected an integer, found %s", type_name(t));
}

/* ---- Expressions ----------------------------------------------------- */

/*
 * Operator classes: 'l' logic, 'e' equality, 'c' comparison, 'a' arithmetic
 * for all numbers, 'i' arithmetic for integers only.
 */
static int op_class(const char *s, int len)
{
    if (len == 2 && (s[0] == '&' || s[0] == '|') && s[1] == s[0])
        return 'l';
    if (len == 2 && s[1] == '=')
        return s[0] == '=' || s[0] == '!' ? 'e' : 'c';
    if (len == 1 && (s[0] == '<' || s[0] == '>'))
        return 'c';
    return strchr("+-*/$", s[0]) ? 'a' : 'i';
}

static void check_op(const Node *n, int class, const Type *t)
{
    if (class == 'l' ? t->kind == TY_BOOL :
        class == 'e' ? (t->kind >= TY_BOOL && t->kind <= TY_FUN) || is_lit(t) :
        class == 'i' ? is_integer(t) : is_number(t))
        return;
    fail(n, "operator '%.*s' does not work on %s",
         n->len - (n->kind == N_ASSIGN), n->text, type_name(t));
}

static Type *binary(Node *n)
{
    Node *a = n->child, *b = a->next;
    Type *l = expr(a, NULL), *r = expr(b, NULL), *t = l;
    int class = op_class(n->text, n->len);

    if (is_lit(l) && is_lit(r)) {
        if ((l->kind == TY_NULL) != (r->kind == TY_NULL))
            fail(n, "the operands have different types: %s and %s",
                 type_name(l), type_name(r));
        t = l->kind == TY_FLOAT_LIT ? l : r;
    } else if (is_lit(l)) {
        adapt(a, t = r);
    } else if (is_lit(r)) {
        adapt(b, l);
    } else if (!same(l, r)) {
        fail(n, "the operands have different types: %s and %s",
             type_name(l), type_name(r));
    }
    check_op(n, class, t);
    if (class == 'a' || class == 'i')
        return t;
    if (is_lit(t)) {
        concrete(a);
        concrete(b);
    }
    return &t_bool;
}

/* Is n a place in memory that a program can assign to? */
static int is_lvalue(const Node *n)
{
    const Type *t;

    switch (n->kind) {
    case N_IDENT:
        return n->sym->kind == SYM_VAR;
    case N_UNARY:
        return n->text[0] == '*';
    case N_INDEX:
        return n->child->type->kind == TY_SLICE || is_lvalue(n->child);
    case N_MEMBER:
        /* The only member of an array or a slice is its length. */
        t = n->child->type;
        if (t->kind == TY_PTR)
            return t->elem->kind != TY_SLICE && t->elem->kind != TY_ARRAY;
        return t->kind != TY_SLICE && t->kind != TY_ARRAY &&
               is_lvalue(n->child);
    default:
        return 0;
    }
}

/* "x.name", "x.0" and "x.&name". */
static Type *member(Node *n)
{
    Node *base = n->child, *f;
    Type *t = value(base), *e = t->kind == TY_PTR ? t->elem : NULL;
    int addr = n->kind == N_MEMBER_ADDR;

    /* A dot reads through one pointer to a type that has members. */
    if (e && (is_record(e) || e->kind == TY_TUPLE || e->kind == TY_ARRAY ||
              e->kind == TY_SLICE))
        t = e;
    else if (addr && !is_lvalue(base))
        fail(n, "cannot take the address of a field of this expression");

    if (!addr && isdigit((unsigned char)n->text[0])) {
        long i = t->kind == TY_TUPLE ? (long)int_value(n, NULL) : -1;

        if (i >= 0 && i < t->nitems)
            return t->items[i];
    } else if (!addr && is(n, "len") &&
               (t->kind == TY_ARRAY || t->kind == TY_SLICE)) {
        return &t_usize;
    } else if (is_record(t) && (f = find_field(t, n)) != NULL) {
        return addr ? new_type(TY_PTR, f->type) : f->type;
    }
    fail(n, "%s has no member '%.*s'", type_name(t), n->len, n->text);
    return NULL;
}

static Type *unary(Node *n)
{
    Node *c = n->child;
    Type *t;
    Sym *s;

    switch (n->text[0]) {
    case '-':
    case '~':
        t = expr(c, NULL);
        if (n->text[0] == '~' ? !is_integer(t) :
            !is_number(t) || (t->kind == TY_INT && !t->is_signed))
            fail(n, "operator '%c' does not work on %s", n->text[0],
                 type_name(t));
        return t;
    case '!':
        return expect(c, &t_bool);
    case '*':
        t = value(c);
        if (t->kind != TY_PTR)
            fail(n, "cannot read through %s, which is not a pointer",
                 type_name(t));
        return t->elem;
    case '&':
        if (c->kind == N_SLICE) {
            t = value(c->child);
            if (t->kind != TY_ARRAY && t->kind != TY_SLICE)
                fail(c, "cannot make a slice of %s", type_name(t));
            if (t->kind == TY_ARRAY && !is_lvalue(c->child))
                fail(c, "cannot make a slice of a temporary array");
            for (c = kid(c, 1); c; c = c->next)
                if (c->kind != N_NONE)
                    expect_integer(c);
            n->child->type = t = new_type(TY_SLICE, t->elem);
            return t;
        }
        t = value(c);
        if (!is_lvalue(c))
            fail(n, "cannot take the address of this expression");
        if (c->kind == N_IDENT)
            c->sym->addressed = 1;
        return new_type(TY_PTR, t);
    default:    /* sizeof, alignof */
        s = c->kind == N_IDENT ? lookup(c) : NULL;
        c->type = c->kind == N_TYPE_NAME ? type_of(c) :
                  s && s->kind == SYM_TYPE ? sym_type(s, c) : value(c);
        size_of(c->type, NULL);
        return &t_usize;
    }
}

static int can_cast(const Type *from, const Type *to)
{
    int f = from->kind, t = to->kind;

    return same(from, to) ||
           ((f == TY_INT || f == TY_FLOAT) && (t == TY_INT || t == TY_FLOAT)) ||
           (f == TY_CHAR && t == TY_INT) || (f == TY_INT && t == TY_CHAR) ||
           (f == TY_INT && t == TY_PTR) || (f == TY_PTR && t == TY_INT) ||
           (f == TY_PTR && t == TY_PTR) || (f == TY_SLICE && t == TY_SLICE);
}

static Type *cast(Node *n)
{
    Node *c = n->child;
    Type *to = type_of(c->next), *from = expr(c, NULL);

    if (from->kind == TY_INT_LIT && to->kind == TY_PTR)
        adapt(c, &t_usize);
    else if ((from->kind == TY_INT_LIT && to->kind == TY_INT) ||
             (is_number(from) && is_lit(from) && to->kind == TY_FLOAT))
        adapt(c, to);
    from = concrete(c);
    if (!can_cast(from, to))
        fail(n, "cannot cast %s to %s", type_name(from), type_name(to));
    return to;
}

static Type *call(Node *n)
{
    Node *callee = n->child, *arg = callee->next->child;
    Type *f = value(callee);
    int i, count = 0;

    if (f->kind != TY_FUN)
        fail(n, "cannot call %s, which is not a function", type_name(f));
    if (initial)
        fail(n, "the initial value of a global variable cannot call a "
             "function");
    for (i = 0; arg; arg = arg->next, i++, count++)
        if (i < f->nitems)
            expect(arg, f->items[i]);
    if (count != f->nitems)
        fail(n, "the function needs %d argument%s, but the call has %d",
             f->nitems, f->nitems == 1 ? "" : "s", count);
    return f->elem;
}

static Type *array_lit(Node *n, Type *want)
{
    Type *elem = want && want->kind == TY_ARRAY ? want->elem : NULL, *t;
    long count = 0;
    int fills = !n->child;      /* "[]" is the same as "[...]" */
    Node *c;

    for (c = n->child; c; c = c->next) {
        if (c->kind == N_FILL) {
            if (fills++)
                fail(c, "an array literal can have only one '...'");
        } else if (c->kind == N_SPREAD) {
            t = value(c->child);
            if (t->kind != TY_ARRAY || (elem && !same(t->elem, elem)))
                fail(c, "'...' needs an array with the same element type, "
                     "found %s", type_name(t));
            elem = t->elem;
            count += t->len;
        } else {
            if (elem)
                expect(c, elem);
            else
                elem = value(c);
            count++;
        }
    }
    if (!want || want->kind != TY_ARRAY) {
        if (fills)
            fail(n, "this array literal needs a known array type");
        t = new_type(TY_ARRAY, elem);
        t->decl = n;
        t->len = count;
        return t;
    }
    if (fills ? count > want->len : count != want->len)
        fail(n, "the array literal has %ld elements, but the type %s has %ld",
             count, type_name(want), want->len);
    return want;
}

static Type *struct_lit(Node *n, Type *want)
{
    Node *init, *other, *f;

    if (!want || !is_record(want))
        fail(n, "a struct literal needs a known struct or union type");
    for (init = n->child; init; init = init->next) {
        f = find_field(want, init);
        if (!f)
            fail(init, "%s has no field '%.*s'", type_name(want), init->len,
                 init->text);
        for (other = n->child; other != init; other = other->next)
            if (same_name(other, init))
                fail(init, "field '%.*s' has two values", init->len,
                     init->text);
        expect(init->child, f->type);
    }
    if (want->kind == TY_UNION && n->child && n->child->next)
        fail(n->child->next, "a union literal can set only one field");
    return want;
}

static Type *expr_type(Node *n, Type *want)
{
    Type *t;
    Node *c;
    Sym *s;
    int i;

    switch (n->kind) {
    case N_IDENT:
        s = lookup(n);
        if (!s)
            fail(n, "'%.*s' is not declared", n->len, n->text);
        if (s->kind == SYM_TYPE)
            fail(n, "'%.*s' is a type and not a value", n->len, n->text);
        /* An initial value can use only the global variables above it. */
        if (initial && s->kind == SYM_VAR && s->node->text >= initial->text)
            fail(n, "the initial value cannot use '%.*s', which has no value "
                 "yet", n->len, n->text);
        n->sym = s;
        return s->type;
    case N_INT:
        return &t_int_lit;
    case N_FLOAT:
        return &t_float_lit;
    case N_CHAR:
        return &t_char;
    case N_STRING:
        return &t_str;
    case N_BOOL:
        return &t_bool;
    case N_NULL:
        return &t_null;
    case N_BINARY:
        return binary(n);
    case N_UNARY:
        return unary(n);
    case N_MEMBER:
    case N_MEMBER_ADDR:
        return member(n);
    case N_CAST:
        return cast(n);
    case N_CALL:
        return call(n);
    case N_INDEX:
        t = value(n->child);
        if (t->kind != TY_ARRAY && t->kind != TY_SLICE)
            fail(n, "cannot index %s", type_name(t));
        expect_integer(kid(n, 1));
        return t->elem;
    case N_SLICE:
        fail(n, "a range in brackets needs '&' before the expression");
        return NULL;
    case N_TUPLE:
        t = new_type(TY_TUPLE, NULL);
        t->decl = n;
        for (c = n->child, i = 0; c; c = c->next, i++)
            add_item(t, want && want->kind == TY_TUPLE && i < want->nitems
                        ? expect(c, want->items[i]) : value(c));
        return t;
    case N_ARRAY:
        return array_lit(n, want);
    default:
        return struct_lit(n, want);
    }
}

static Type *expr(Node *n, Type *want)
{
    return n->type = expr_type(n, want);
}

/* ---- Statements and declarations ------------------------------------- */

static void var_decl(Node *n, int global)
{
    Node *mods = n->child, *name = mods->next, *type = name->next;
    Node *init = type->next, *m, *o, *reg = NULL;
    int stars = 0, depth = 0, is_volatile = 0, is_const = 0, reg_id = -1;
    int reg_bytes = 0;
    Type *t, *p;
    Sym *s;

    for (; name->kind == N_DECL_PTR; name = name->child)
        stars++;
    if (type->kind == N_NONE) {
        if (global)
            fail(name, "a global variable needs a type");
        t = value(init);
        for (p = t; p->kind == TY_PTR; p = p->elem)
            depth++;
        if (depth != stars)
            fail(name, "the value has the type %s, so the name needs %d '*'",
                 type_name(t), depth);
    } else {
        if (type->kind == N_TYPE_PTR)
            fail(type, "write the '*' before the name of the variable");
        t = type_of(type);
        while (stars--)
            t = new_type(TY_PTR, t);
        size_of(t, NULL);
        /* check() looks at the value of a global variable later. */
        if (init->kind != N_NONE && !global)
            expect(init, t);
    }

    for (m = mods->child; m; m = m->next) {
        for (o = mods->child; o != m; o = o->next)
            if (same_name(o, m))
                fail(m, "modifier '%.*s' is given two times", m->len,
                     m->text);
        if (is(m, "volatile"))
            is_volatile = 1;
        else if (is(m, "reg"))
            reg = m->child;
        else if (!global)
            fail(m, "'const' is valid only for a global variable");
        else
            is_const = 1;
    }
    if (reg && !is_volatile)
        fail(reg, "'reg' needs 'volatile'");
    if (reg && global)
        fail(reg, "'reg' is valid only for a variable in a function");
    if (reg && (reg_id = x86_reg(reg->text, reg->len, &reg_bytes)) < 0)
        fail(reg, "'%.*s' is not a register of x86-64", reg->len, reg->text);
    if (reg && (reg_id % 16 == X86_RSP || reg_id % 16 == X86_RBP))
        fail(reg, "the compiler uses register '%.*s' for the stack", reg->len,
             reg->text);
    /* shortcut: no float registers, add xmm0 to xmm15 when a program needs
     * them. */
    if (reg && (t->kind < TY_BOOL || t->kind > TY_FUN || t->kind == TY_FLOAT ||
                t->kind == TY_SLICE || size_of(t, NULL) != reg_bytes))
        fail(reg, "register '%.*s' has %d bytes and cannot hold %s", reg->len,
             reg->text, reg_bytes, type_name(t));

    name->type = t;
    s = declare(name, SYM_VAR, t);
    s->is_const = is_const;
    s->is_volatile = is_volatile;
    s->reg = reg_id;
}

static void assign(Node *n)
{
    Node *target = n->child, *r;
    Type *t = value(target);

    if (!is_lvalue(target))
        fail(target, "cannot assign to this expression");
    for (r = target; r->kind == N_INDEX || r->kind == N_MEMBER; r = r->child)
        if (r->child->type->kind == TY_PTR || r->child->type->kind == TY_SLICE)
            break;
    if (r->kind == N_IDENT && r->sym->is_const)
        fail(target, "cannot change '%.*s', which is a constant", r->len,
             r->text);
    expect(target->next, t);
    if (n->len > 1)
        check_op(n, op_class(n->text, n->len - 1), t);
}

/* Does the statement always end with a "return"? A loop never does: a
 * function with a result needs a "return" after it. */
static int returns(const Node *n)
{
    const Node *c;

    switch (n->kind) {
    case N_RETURN:
        return 1;
    case N_BLOCK:
        for (c = n->child; c; c = c->next)
            if (returns(c))
                return 1;
        return 0;
    case N_IF:
        return returns(kid(n, 1)) && returns(kid(n, 2));
    default:
        return 0;
    }
}

static void loop_body(Node *body)
{
    loop_depth++;
    block(body);
    loop_depth--;
}

static void fun_body(Node *n)
{
    Scope *saved = scope;
    Node *p, *body = kid(n, 2);

    fun_ret = n->sym->type->elem;
    push_scope();
    for (p = n->child->child; p; p = p->next)
        declare(p, SYM_VAR, p->type);
    stmts(body);        /* the parameters and the body share one scope */
    if (fun_ret->kind != TY_VOID && !returns(body))
        fail(n, "function '%.*s' does not return a value on all paths",
             n->len, n->text);
    scope = saved;
}

/* Declare the name of a function or of a type. */
static void declare_name(Node *c)
{
    Type *t;

    if (c->kind == N_FUN) {
        declare(c, SYM_FUN, NULL);
    } else if (c->kind == N_TYPEDEF) {
        declare(c, SYM_TYPE, NULL);
    } else if (c->kind == N_STRUCT || c->kind == N_UNION) {
        t = new_type(c->kind == N_STRUCT ? TY_STRUCT : TY_UNION, NULL);
        t->decl = c;
        declare(c, SYM_TYPE, t);
    }
}

/* Find the type of a function or of a type that has its name. */
static void declare_type(Node *c)
{
    if (c->kind == N_FUN) {
        c->sym->type = fun_type(c->child, kid(c, 1));
    } else if (c->kind == N_TYPEDEF) {
        sym_type(c->sym, c);
    } else if (c->kind == N_STRUCT || c->kind == N_UNION) {
        complete(c->sym->type);
    }
}

static void stmt(Node *n)
{
    Scope *saved = scope;
    Node *c = n->child;
    Type *t;

    switch (n->kind) {
    case N_VAR:
        var_decl(n, 0);
        break;
    case N_SYSCALL:
        break;
    case N_IF:
        expect(c, &t_bool);
        block(c->next);
        if (kid(n, 2)->kind == N_IF)
            stmt(kid(n, 2));
        else if (kid(n, 2)->kind == N_BLOCK)
            block(kid(n, 2));
        break;
    case N_WHILE:
        expect(c, &t_bool);
        loop_body(c->next);
        break;
    case N_LOOP:
        loop_body(c);
        break;
    case N_FOR_RANGE:
        expect(kid(n, 1), &t_isize);
        expect(kid(n, 2), &t_isize);
        push_scope();
        declare(c, SYM_VAR, c->type = &t_isize);
        loop_body(kid(n, 3));
        break;
    case N_FOR_EACH:
        c = kid(n, 2);
        if (c->kind != N_UNARY || c->child->kind != N_SLICE)
            fail(c, "a 'for' over elements needs the slice form '&x[..]'");
        t = value(c);
        push_scope();
        c = n->child;
        /* The variable is a pointer to the element. */
        declare(c, SYM_VAR, c->type = new_type(TY_PTR, t->elem));
        if (c->next->kind != N_NONE)
            declare(c->next, SYM_VAR, c->next->type = &t_usize);
        loop_body(kid(n, 3));
        break;
    case N_BREAK:
    case N_CONTINUE:
        if (!loop_depth)
            fail(n, "'%.*s' is valid only in a loop", n->len, n->text);
        break;
    case N_RETURN:
        if (c && fun_ret->kind == TY_VOID)
            fail(c, "the function returns no value");
        if (!c && fun_ret->kind != TY_VOID)
            fail(n, "the function must return %s", type_name(fun_ret));
        if (c)
            expect(c, fun_ret);
        break;
    case N_ASSIGN:
        assign(n);
        break;
    default:
        if (expr(n, NULL)->kind != TY_VOID)
            concrete(n);
    }
    scope = saved;      /* leave the scope of a loop variable */
}

static void stmts(Node *list)
{
    Node *c;

    for (c = list->child; c; c = c->next)
        stmt(c);
}

static void block(Node *n)
{
    Scope *saved = scope;

    push_scope();
    stmts(n);
    scope = saved;
}

void check(const Lexer *lexer, Node *root)
{
    static Node builtin = { N_IDENT, "ptr_to_slice", 12, 0, 0, 0, 0, 0, 0 };
    static Node main_name = { N_IDENT, "main", 4, 0, 0, 0, 0, 0, 0 };
    Type *t = new_type(TY_FUN, &t_str);
    Node *c;
    Sym *s;

    lx = lexer;
    push_scope();
    add_item(t, new_type(TY_PTR, &t_uint8));
    add_item(t, &t_usize);
    declare(&builtin, SYM_FUN, t)->builtin = 1;

    /* A global name is valid before and after its declaration, so all
     * the names come first, then the types, then the code. Only an
     * initial value cannot use the global variables below it, and it
     * cannot call a function. */
    push_scope();
    for (c = root->child; c; c = c->next)
        declare_name(c);
    for (c = root->child; c; c = c->next)
        declare_type(c);
    for (c = root->child; c; c = c->next)
        if (c->kind == N_VAR)
            var_decl(c, 1);
    for (c = root->child; c; c = c->next)
        if (c->kind == N_VAR && c->last->kind != N_NONE) {
            initial = var_name(c);
            expect(c->last, initial->type);
        }
    initial = NULL;
    for (c = root->child; c; c = c->next)
        if (c->kind == N_FUN)
            fun_body(c);

    s = lookup(&main_name);
    if (!s || s->kind != SYM_FUN) {
        fprintf(stderr, "%s: error: the program has no 'main' function\n",
                lx->file);
        exit(1);
    }
    t = s->type;
    if (t->elem->kind != TY_VOID || t->nitems > 1 ||
        (t->nitems == 1 && !same(t->items[0], new_type(TY_SLICE, &t_str))))
        fail(s->node, "'main' must be 'fun main()' or "
             "'fun main(args: &str[])'");
}
