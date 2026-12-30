/*
 * Optimization of the syntax tree: calculate the expressions that have
 * only constants, and remove the code that can never run.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ir.h"

int const_value(const Node *n, long long *value)
{
    unsigned char b[4] = { 0 };
    unsigned long long low, high;
    char hex[40];
    const char *end, *text = n->text;
    int type = n->type ? ir_type(n->type) : 0, align;
    long long v;
    unsigned u;
    double d;
    float f;

    if (type <= 0)
        return 0;
    switch (n->kind) {
    case N_CONST:
        v = n->value;
        break;
    case N_INT:
        low = int_value(n, &high);
        if (type < T_F32) {
            ir_fold(O_TRUNC, type, T_I64, (long long)low, 0, &v);
            break;
        }
        /* The C library rounds a hexadecimal number to the float type. */
        sprintf(hex, "0x%llx%016llx", high, low);
        text = hex;
        /* fall through */
    case N_FLOAT:
        /* One conversion from the text to the type, so that the value has
         * the correct rounding. */
        if (type == T_F32) {
            f = strtof(text, NULL);
            memcpy(&u, &f, sizeof u);
            v = u;
        } else {
            d = strtod(text, NULL);
            memcpy(&v, &d, sizeof v);
        }
        break;
    case N_CHAR:
        /* A char holds the UTF-8 bytes of the character. */
        decode_char(n->text + 1, &end, b);
        v = b[0] | b[1] << 8 | b[2] << 16 | (long long)b[3] << 24;
        ir_fold(O_TRUNC, type, T_I64, v, 0, &v);
        break;
    case N_BOOL:
        v = n->text[0] == 't';
        break;
    case N_NULL:
        v = 0;
        break;
    case N_UNARY:
        if (n->text[0] != 's' && n->text[0] != 'a')     /* sizeof, alignof */
            return 0;
        v = size_of(n->child->type, &align);
        if (n->text[0] == 'a')
            v = align;
        break;
    default:
        return 0;
    }
    *value = v;
    return 1;
}

static void set_const(Node *n, long long v)
{
    n->kind = N_CONST;
    n->value = v;
    n->child = n->last = NULL;
}

/* Put the contents of "with" in the place of n. */
static void replace(Node *n, const Node *with)
{
    Node *next = n->next;

    *n = *with;
    n->next = next;
}

/* The same steps as the loop that the lowering makes for "$". */
static int fold_power(const Type *t, long long base, long long exp,
                      long long *out)
{
    int type = ir_type(t), negative = t->is_signed && exp < 0;
    long long result = 1;
    unsigned long long e;

    e = (unsigned long long)exp;
    ir_fold(O_ZEXT, T_I64, type, (long long)(negative ? 0 - e : e), 0, &exp);
    for (e = (unsigned long long)exp; e; e >>= 1) {
        if (e & 1)
            ir_fold(O_MUL, type, type, result, base, &result);
        ir_fold(O_MUL, type, type, base, base, &base);
    }
    *out = result;
    return !negative || ir_fold(O_SDIV, type, type, 1, result, out);
}

static void fold(Node *n)
{
    Node *a = n->child, *b = a ? a->next : NULL;
    int type = n->type ? ir_type(n->type) : 0, from, op, swap, ok = 0;
    long long x, y, v;

    if (n->kind == N_UNARY && const_value(n, &v)) {
        ok = 1;
    } else if (n->kind == N_UNARY && strchr("-~!", n->text[0]) &&
               const_value(a, &x)) {
        v = !x;
        ok = n->text[0] == '!' ||
             ir_fold(n->text[0] == '-' ? O_NEG : O_NOT, type, type, x, 0, &v);
    } else if (n->kind == N_CAST && type > 0 && const_value(a, &v)) {
        op = ir_cast_op(a->type, n->type);
        ok = op < 0 || ir_fold(op, type, ir_type(a->type), v, 0, &v);
    } else if (n->kind == N_BINARY && n->len == 2 && n->text[1] == n->text[0] &&
               (n->text[0] == '&' || n->text[0] == '|')) {
        /* "&&" and "||" with a constant on the left: the result is the
         * left operand or the right operand. */
        if (const_value(a, &x)) {
            if ((n->text[0] == '&') == (x != 0))
                replace(n, b);
            else
                set_const(n, x);
        }
    } else if (n->kind == N_BINARY && const_value(a, &x) &&
               const_value(b, &y)) {
        from = ir_type(a->type);
        op = ir_binop(n->text, n->len, a->type, &swap);
        if (op < 0)
            ok = a->type->kind == TY_INT && fold_power(a->type, x, y, &v);
        else
            ok = ir_fold(op, type, from, swap ? y : x, swap ? x : y, &v);
    }
    if (ok)
        set_const(n, v);
}

static int ends_block(const Node *n)
{
    return n->kind == N_RETURN || n->kind == N_BREAK || n->kind == N_CONTINUE;
}

void optimize(Node *n)
{
    Node *c;
    long long v;

    for (c = n->child; c; c = c->next)
        optimize(c);
    fold(n);

    switch (n->kind) {
    case N_IF:
        /* Keep only the part that runs. Without an "else", it is "none". */
        if (const_value(n->child, &v))
            replace(n, v ? n->child->next : n->child->next->next);
        break;
    case N_WHILE:
        if (const_value(n->child, &v)) {
            n->kind = v ? N_LOOP : N_NONE;
            n->child = n->last = v ? n->last : NULL;
        }
        break;
    case N_BLOCK:
        for (c = n->child; c && !ends_block(c); c = c->next)
            ;
        /* The statements after c never run. */
        if (c) {
            c->next = NULL;
            n->last = c;
        }
        break;
    default:
        break;
    }
}
