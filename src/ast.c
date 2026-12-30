#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "nemo.h"

static const char *const kind_names[N_COUNT] = {
#define X(name, text) text,
    NODE_KINDS(X)
#undef X
};

/* shortcut: memory is never freed, add an arena when the compiler does more
 * than one file for each process. */
void *xalloc(size_t size)
{
    void *p = calloc(1, size);

    if (!p) {
        fputs("nemo: out of memory\n", stderr);
        exit(1);
    }
    return p;
}

void *xgrow(void *array, int count, size_t size)
{
    array = realloc(array, (size_t)(count + 1) * size);
    if (!array) {
        fputs("nemo: out of memory\n", stderr);
        exit(1);
    }
    return array;
}

Node *node(int kind, const char *text, int len)
{
    Node *n = xalloc(sizeof *n);

    n->kind = kind;
    n->text = text;
    n->len = len;
    return n;
}

Node *add(Node *list, Node *item)
{
    if (list->last)
        list->last->next = item;
    else
        list->child = item;
    list->last = item;
    return list;
}

Node *push_front(Node *list, Node *item)
{
    item->next = list->child;
    list->child = item;
    if (!list->last)
        list->last = item;
    return list;
}

Node *mk(Node *n, int kind, ...)
{
    va_list ap;
    Node *child;

    n->kind = kind;
    va_start(ap, kind);
    while ((child = va_arg(ap, Node *)) != END)
        add(n, child);
    va_end(ap);
    return n;
}

Node *at(Node *n, const Node *tok)
{
    n->text = tok->text;
    n->len = tok->len;
    return n;
}

Node *var_name(const Node *n)
{
    Node *name = n->child->next;

    while (name->kind == N_DECL_PTR)
        name = name->child;
    return name;
}

static void print_const(const Node *n)
{
    const Type *t = n->type;
    long long v = n->value;
    unsigned u = (unsigned)v;
    double d;
    float f;

    if (t->kind == TY_FLOAT && t->size == 4) {
        memcpy(&f, &u, sizeof f);
        printf(" %g", f);
    } else if (t->kind == TY_FLOAT) {
        memcpy(&d, &v, sizeof d);
        printf(" %g", d);
    } else if (t->kind == TY_INT && t->is_signed) {
        printf(" %lld", v);
    } else {
        printf(" %llu", (unsigned long long)v &
               (t->kind == TY_INT || t->kind == TY_CHAR || t->kind == TY_BOOL
                ? (1ull << (t->size * 8 - 1) << 1) - 1 : ~0ull));
    }
}

void dump(const Node *n, int depth)
{
    const char *name = kind_names[n->kind];
    const Node *c;

    printf("%*s%s", depth * 2, "", name + (*name == '='));
    if (*name == '=')
        printf(" %.*s", n->len, n->text);
    if (n->kind == N_CONST)
        print_const(n);
    if (n->type)
        printf(" : %s", type_name(n->type));
    putchar('\n');
    for (c = n->child; c; c = c->next)
        dump(c, depth + 1);
}
