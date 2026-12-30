/*
 * Optimization of the SSA form:
 *   - calculate the operations that have only constants
 *   - remove the operations that do not change a value, such as "x + 0"
 *   - replace a branch on a constant with a jump
 *   - remove the blocks that nothing reaches
 *   - remove the phis that have only one source value
 *   - remove the values that the program does not use
 */
#include "ir.h"

static int changed;

static void replace(Val *v, Val *with)
{
    v->fwd = with;
    ir_unlink(v);
    changed = 1;
}

/* Remove "from" from the predecessors of "to", and its value in each phi. */
static void drop_edge(const Block *from, Block *to)
{
    Val *phi;
    int i, j;

    for (i = 0; i < to->npreds && to->preds[i] != from; i++)
        ;
    if (i == to->npreds)
        return;
    to->npreds--;
    for (j = i; j < to->npreds; j++)
        to->preds[j] = to->preds[j + 1];
    for (phi = to->first; phi && phi->op == O_PHI; phi = phi->next)
        for (phi->nargs--, j = i; j < phi->nargs; j++)
            phi->args[j] = phi->args[j + 1];
}

static int is_const(const Val *v)
{
    return v && v->op == O_CONST;
}

static int same(const Val *a, const Val *b)
{
    return a == b || (is_const(a) && is_const(b) && a->type == b->type &&
                      a->imm == b->imm);
}

/* "x + 0", "x * 1" and the other integer operations that give x. */
static int is_identity(const Val *v)
{
    if (v->type >= T_F32 || !is_const(v->b))
        return 0;
    switch (v->op) {
    case O_ADD:
    case O_SUB:
    case O_OR:
    case O_XOR:
    case O_SHL:
    case O_SHR:
    case O_SAR:
        return v->b->imm == 0;
    case O_MUL:
    case O_SDIV:
    case O_UDIV:
        return v->b->imm == 1;
    default:
        return 0;
    }
}

static void simplify(Fn *f)
{
    Block *b;
    Val *v, *next, *one, *a;
    long long x;
    int i;

    for (b = f->entry; b; b = b->next)
        for (v = b->first; v; v = next) {
            next = v->next;
            if (v->op >= O_ADD && v->op <= O_FTOF && is_const(v->a) &&
                (!v->b || is_const(v->b))) {
                if (ir_fold(v->op, v->type, v->a->type, v->a->imm,
                            v->b ? v->b->imm : 0, &x))
                    replace(v, ir_leaf(O_CONST, v->type, x, NULL));
            } else if (is_identity(v)) {
                replace(v, v->a);
            } else if (v->op == O_BR && is_const(v->a)) {
                drop_edge(b, v->a->imm ? v->f : v->t);
                v->op = O_JMP;
                if (!v->a->imm)
                    v->t = v->f;
                v->a = NULL;
                v->f = NULL;
                changed = 1;
            } else if (v->op == O_PHI) {
                for (one = NULL, i = 0; i < v->nargs; i++) {
                    a = ir_real(v->args[i]);
                    if (a == v || (one && same(a, one)))
                        continue;
                    if (one)
                        break;
                    one = a;
                }
                if (one && i == v->nargs)
                    replace(v, one);
            }
        }
}

static void mark(Block *b)
{
    if (b->live)
        return;
    b->live = 1;
    if (b->last && b->last->t)
        mark(b->last->t);
    if (b->last && b->last->f)
        mark(b->last->f);
}

static void remove_dead_blocks(Fn *f)
{
    Block *b, **link;

    for (b = f->entry; b; b = b->next)
        b->live = 0;
    mark(f->entry);
    for (link = &f->entry; (b = *link) != NULL; ) {
        if (b->live) {
            link = &b->next;
            continue;
        }
        if (b->last && b->last->t)
            drop_edge(b, b->last->t);
        if (b->last && b->last->f)
            drop_edge(b, b->last->f);
        *link = b->next;
        changed = 1;
    }
}

/* shortcut: recursion on the operands. Use a work list if a very long
 * chain of operations fills the stack of the compiler. */
static void use(Val *v)
{
    int i;

    if (!v || v->live || v->op <= O_REG)
        return;
    v->live = 1;
    use(v->a);
    use(v->b);
    for (i = 0; i < v->nargs; i++)
        use(v->args[i]);
}

static int has_effect(const Val *v)
{
    return v->op == O_STORE || v->op == O_COPY || v->op == O_ZERO ||
           v->op == O_CALL || v->op == O_SYSCALL || v->op >= O_JMP ||
           (v->op == O_LOAD && v->imm);
}

static void remove_dead_values(Fn *f)
{
    Block *b;
    Val *v, *next;

    for (b = f->entry; b; b = b->next)
        for (v = b->first; v; v = v->next)
            if (has_effect(v))
                use(v);
    for (b = f->entry; b; b = b->next)
        for (v = b->first; v; v = next) {
            next = v->next;
            if (!v->live)
                ir_unlink(v);
            v->live = 0;
        }
}

void ir_optimize(void)
{
    Fn *f;

    for (f = ir_fns; f; f = f->next) {
        /* One change can make the next one possible. */
        do {
            changed = 0;
            ir_resolve(f);
            simplify(f);
            remove_dead_blocks(f);
        } while (changed);
        remove_dead_values(f);
    }
}
