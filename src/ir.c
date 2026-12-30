/*
 * The SSA form: the data structure, the functions that build it, the
 * arithmetic on constants, and the text output.
 *
 * The SSA variables use the algorithm of Braun and others, "Simple and
 * Efficient Construction of Static Single Assignment Form" (2013). It
 * makes the phi values while the lowering makes the blocks.
 */
#include <stdlib.h>
#include <string.h>

#include "ir.h"

Fn *ir_fns, *ir_fn;
Block *ir_cur;
Data *ir_data;

static Fn **fn_end = &ir_fns;
static Data **data_end = &ir_data;

static const char *const op_names[] = {
#define X(name, text) text,
    OPS(X)
#undef X
};

static Val *read_in(int var, Block *b);

int ir_size(int type)
{
    static const int sizes[] = { 0, 1, 2, 4, 8, 4, 8 };

    return sizes[type];
}

void ir_add_data(const char *name, const unsigned char *bytes, long size,
                 int align)
{
    Data *d = xalloc(sizeof *d);

    d->name = name;
    d->bytes = bytes;
    d->size = size;
    d->align = align;
    *data_end = d;
    data_end = &d->next;
}

/* ---- Blocks and operations ------------------------------------------- */

Val *ir_leaf(int op, int type, long long imm, const char *name)
{
    Val *v = xalloc(sizeof *v);

    v->op = op;
    v->type = type;
    v->imm = imm;
    v->name = name;
    return v;
}

Block *ir_block(void)
{
    return xalloc(sizeof(Block));
}

/* The blocks of a function are in the order of their first ir_enter(). */
void ir_enter(Block *b)
{
    if (!b->linked) {
        b->linked = 1;
        b->id = ir_fn->nblocks++;
        if (ir_fn->last)
            ir_fn->last->next = b;
        else
            ir_fn->entry = b;
        ir_fn->last = b;
    }
    ir_cur = b;
}

void ir_begin(const char *name, int ret)
{
    Block *b = ir_block();

    ir_fn = xalloc(sizeof *ir_fn);
    ir_fn->name = name;
    ir_fn->ret = ret;
    *fn_end = ir_fn;
    fn_end = &ir_fn->next;
    b->sealed = 1;
    ir_enter(b);
}

int ir_done(void)
{
    return ir_cur->last && ir_cur->last->op >= O_JMP;
}

void ir_unlink(Val *v)
{
    Block *b = v->block;

    if (v->prev)
        v->prev->next = v->next;
    else
        b->first = v->next;
    if (v->next)
        v->next->prev = v->prev;
    else
        b->last = v->prev;
}

/* Code after a "return" or a jump goes to a block that nothing reaches. */
static void open_block(void)
{
    Block *dead;

    if (ir_done()) {
        dead = ir_block();
        dead->sealed = 1;
        ir_enter(dead);
    }
}

Val *ir_emit(int op, int type, Val *a, Val *b)
{
    Val *v = ir_leaf(op, type, 0, NULL);

    open_block();
    v->a = a;
    v->b = b;
    v->block = ir_cur;
    v->prev = ir_cur->last;
    if (ir_cur->last)
        ir_cur->last->next = v;
    else
        ir_cur->first = v;
    ir_cur->last = v;
    return v;
}

Val *ir_param(int type)
{
    Val *v = ir_emit(O_PARAM, type, NULL, NULL);

    v->imm = ir_fn->nparams;
    ir_fn->params = xgrow(ir_fn->params, ir_fn->nparams, sizeof(int));
    ir_fn->params[ir_fn->nparams++] = type;
    return v;
}

Val *ir_slot(long size, int align)
{
    int n = ir_fn->nslots++;

    ir_fn->slot_size = xgrow(ir_fn->slot_size, n, sizeof(long));
    ir_fn->slot_align = xgrow(ir_fn->slot_align, n, sizeof(int));
    ir_fn->slot_size[n] = size;
    ir_fn->slot_align[n] = align;
    return ir_leaf(O_SLOT, T_I64, n, NULL);
}

static void edge(Block *from, Block *to)
{
    to->preds = xgrow(to->preds, to->npreds, sizeof *to->preds);
    to->preds[to->npreds++] = from;
}

void ir_jmp(Block *t)
{
    Val *v = ir_emit(O_JMP, T_VOID, NULL, NULL);

    v->t = t;
    edge(v->block, t);
}

void ir_br(Val *cond, Block *t, Block *f)
{
    Val *v = ir_emit(O_BR, T_VOID, cond, NULL);

    v->t = t;
    v->f = f;
    edge(v->block, t);
    edge(v->block, f);
}

/* ---- SSA variables --------------------------------------------------- */

Val *ir_real(Val *v)
{
    while (v && v->fwd)
        v = v->fwd;
    return v;
}

int ir_var(int type)
{
    ir_fn->vars = xgrow(ir_fn->vars, ir_fn->nvars, sizeof(int));
    ir_fn->vars[ir_fn->nvars] = type;
    return ir_fn->nvars++;
}

static void write_in(int var, Block *b, Val *v)
{
    while (b->ndefs <= var) {
        b->defs = xgrow(b->defs, b->ndefs, sizeof *b->defs);
        b->defs[b->ndefs++] = NULL;
    }
    b->defs[var] = v;
}

static Val *new_phi(int var, Block *b)
{
    Val *v = ir_leaf(O_PHI, ir_fn->vars[var], var, NULL);

    v->block = b;
    v->next = b->first;
    if (b->first)
        b->first->prev = v;
    else
        b->last = v;
    b->first = v;
    return v;
}

/* Read the variable at the end of each predecessor of the phi. */
static Val *fill_phi(Val *phi)
{
    Block *b = phi->block;
    Val *same = NULL, *a;
    int i;

    phi->nargs = b->npreds;
    phi->args = xalloc((size_t)(b->npreds + 1) * sizeof *phi->args);
    for (i = 0; i < b->npreds; i++)
        phi->args[i] = read_in((int)phi->imm, b->preds[i]);

    /* A phi that has only one source value is that value. */
    for (i = 0; i < phi->nargs; i++) {
        a = ir_real(phi->args[i]);
        if (a == same || a == phi)
            continue;
        if (same)
            return phi;
        same = a;
    }
    if (!same)      /* nothing reaches the block */
        same = ir_leaf(O_CONST, phi->type, 0, NULL);
    phi->fwd = same;
    ir_unlink(phi);
    return same;
}

static Val *read_in(int var, Block *b)
{
    Val *v = var < b->ndefs ? b->defs[var] : NULL;

    if (v)
        return ir_real(v);
    if (!b->sealed) {
        v = new_phi(var, b);        /* ir_seal() gives it the sources */
    } else if (b->npreds == 1) {
        v = read_in(var, b->preds[0]);
    } else if (b->npreds == 0) {
        v = ir_leaf(O_CONST, ir_fn->vars[var], 0, NULL);
    } else {
        v = new_phi(var, b);
        write_in(var, b, v);        /* stops the recursion in a loop */
        v = fill_phi(v);
    }
    write_in(var, b, v);
    return v;
}

void ir_write(int var, Val *v)
{
    open_block();
    write_in(var, ir_cur, v);
}

Val *ir_read(int var)
{
    return read_in(var, ir_cur);
}

void ir_seal(Block *b)
{
    Val *v, *next;

    b->sealed = 1;
    for (v = b->first; v && v->op == O_PHI; v = next) {
        next = v->next;
        if (!v->args)
            fill_phi(v);
    }
}

void ir_resolve(Fn *f)
{
    Block *b;
    Val *v;
    int i;

    for (b = f->entry; b; b = b->next)
        for (v = b->first; v; v = v->next) {
            v->a = ir_real(v->a);
            v->b = ir_real(v->b);
            for (i = 0; i < v->nargs; i++)
                v->args[i] = ir_real(v->args[i]);
        }
}

void ir_end(void)
{
    ir_resolve(ir_fn);
}

/* ---- Arithmetic on constants ----------------------------------------- */

/* The low bits of v for the type, with the sign bit in all higher bits. */
static long long norm(int type, long long v)
{
    int bits = ir_size(type) * 8;
    unsigned long long low = (1ull << (bits - 1) << 1) - 1, u;

    u = (unsigned long long)v & low;
    if (u >> (bits - 1))
        u |= ~low;
    return (long long)u;
}

static double to_float(int type, long long bits)
{
    unsigned u = (unsigned)bits;
    double d;
    float f;

    if (type == T_F64) {
        memcpy(&d, &bits, sizeof d);
        return d;
    }
    memcpy(&f, &u, sizeof f);
    return f;
}

static long long from_float(int type, double d)
{
    long long bits;
    float f = (float)d;
    unsigned u;

    if (type == T_F64) {
        memcpy(&bits, &d, sizeof d);
        return bits;
    }
    memcpy(&u, &f, sizeof f);
    return u;
}

static int fold_float(int op, int type, int from, long long a, long long b,
                      long long *out)
{
    double x = to_float(from, a), y = to_float(from, b);

    switch (op) {
    case O_ADD: x += y; break;
    case O_SUB: x -= y; break;
    case O_MUL: x *= y; break;
    case O_SDIV: x /= y; break;
    case O_NEG: x = -x; break;
    case O_FTOF: break;
    case O_EQ: *out = x == y; return 1;
    case O_NE: *out = x != y; return 1;
    case O_SLT: *out = x < y; return 1;
    case O_SLE: *out = x <= y; return 1;
    case O_FTOSI:
    case O_FTOUI:
        /* Out of this range, the result comes from the processor. */
        if (!(x > -9e18 && x < 9e18))
            return 0;
        *out = norm(type, (long long)x);
        return 1;
    default:
        return 0;
    }
    *out = from_float(type, x);
    return 1;
}

int ir_fold(int op, int type, int from, long long a, long long b,
            long long *out)
{
    int bits = ir_size(from) * 8;
    unsigned long long mask = (1ull << (bits - 1) << 1) - 1;
    unsigned long long ua = (unsigned long long)a, ub = (unsigned long long)b;
    unsigned long long za = ua & mask, zb = ub & mask, r;   /* unsigned */

    if (from >= T_F32)
        return fold_float(op, type, from, a, b, out);
    switch (op) {
    case O_ADD: r = ua + ub; break;
    case O_SUB: r = ua - ub; break;
    case O_MUL: r = ua * ub; break;
    case O_SDIV:
    case O_SREM:
        /* These two cases stop the program at run time. */
        if (!b || (b == -1 && ua == 1ull << 63))
            return 0;
        r = (unsigned long long)(op == O_SDIV ? a / b : a % b);
        break;
    case O_UDIV:
    case O_UREM:
        if (!zb)
            return 0;
        r = op == O_UDIV ? za / zb : za % zb;
        break;
    case O_AND: r = ua & ub; break;
    case O_OR: r = ua | ub; break;
    case O_XOR: r = ua ^ ub; break;
    case O_SHL:
    case O_SHR:
    case O_SAR:
        /* A larger shift gives the result of the processor. */
        if (zb >= (unsigned)bits)
            return 0;
        r = op == O_SHL ? ua << zb : op == O_SHR ? za >> zb :
            a >= 0 ? ua >> zb : ~(~ua >> zb);
        break;
    case O_NEG: r = 0 - ua; break;
    case O_NOT: r = ~ua; break;
    case O_EQ: r = a == b; break;
    case O_NE: r = a != b; break;
    case O_SLT: r = a < b; break;
    case O_SLE: r = a <= b; break;
    case O_ULT: r = za < zb; break;
    case O_ULE: r = za <= zb; break;
    case O_SEXT:
    case O_TRUNC:
        r = ua;
        break;
    case O_ZEXT:
        r = za;
        break;
    case O_SITOF:
        *out = type == T_F32 ? from_float(type, (float)a)
                             : from_float(type, (double)a);
        return 1;
    case O_UITOF:
        *out = type == T_F32 ? from_float(type, (float)za)
                             : from_float(type, (double)za);
        return 1;
    default:
        return 0;
    }
    *out = norm(type, (long long)r);
    return 1;
}

/* ---- Text output ----------------------------------------------------- */

static void print_val(FILE *f, const Val *v)
{
    switch (v->op) {
    case O_CONST:
        if (v->type >= T_F32)
            fprintf(f, "%g", to_float(v->type, v->imm));
        else
            fprintf(f, "%lld", v->imm);
        break;
    case O_SLOT:
        fprintf(f, "$%lld", v->imm);
        break;
    case O_GLOBAL:
        fprintf(f, "@%s", v->name);
        break;
    case O_REG:
        fprintf(f, "reg:%s", x86_reg_name((int)v->imm));
        break;
    default:
        fprintf(f, "%%%d", v->id);
    }
}

static void print_op(FILE *f, const Val *v)
{
    static const char *const types[] = {
        "", " i8", " i16", " i32", " i64", " f32", " f64"
    };
    const char *sep = " ";
    int i;

    fputs("    ", f);
    if (v->type) {
        print_val(f, v);
        fputs(" = ", f);
    }
    fprintf(f, "%s%s", op_names[v->op],
            types[v->op == O_STORE ? v->b->type : v->type]);
    if (v->a) {
        fputs(sep, f);
        print_val(f, v->a);
        sep = ", ";
    }
    if (v->b) {
        fputs(sep, f);
        print_val(f, v->b);
        sep = ", ";
    }
    for (i = 0; i < v->nargs; i++, sep = ", ") {
        fputs(i || v->op == O_PHI ? sep : "(", f);
        if (v->op == O_PHI)
            fprintf(f, "b%d: ", v->block->preds[i]->id);
        print_val(f, v->args[i]);
    }
    if (v->op == O_CALL)
        fputs(v->nargs ? ")" : "()", f);
    if (v->op == O_PARAM || v->op == O_COPY || v->op == O_ZERO)
        fprintf(f, "%s%lld", sep, v->imm);
    if (v->op == O_LOAD && v->imm)
        fputs(", volatile", f);
    if (v->t)
        fprintf(f, "%sb%d", sep, v->t->id);
    if (v->f)
        fprintf(f, ", b%d", v->f->id);
    fputc('\n', f);
}

void ir_print(FILE *f)
{
    static const char *const types[] = {
        "", "i8", "i16", "i32", "i64", "f32", "f64"
    };
    Fn *fn;
    Block *b;
    Val *v;
    int i, id;

    for (fn = ir_fns; fn; fn = fn->next) {
        for (id = 0, b = fn->entry; b; b = b->next)
            for (v = b->first; v; v = v->next)
                v->id = v->type ? id++ : 0;
        fprintf(f, "fun %s(", fn->name);
        for (i = 0; i < fn->nparams; i++)
            fprintf(f, "%s%s", i ? ", " : "", types[fn->params[i]]);
        fprintf(f, ") %s%s{\n", types[fn->ret], fn->ret ? " " : "");
        for (b = fn->entry; b; b = b->next) {
            fprintf(f, "b%d:\n", b->id);
            for (v = b->first; v; v = v->next)
                print_op(f, v);
        }
        fputs("}\n", f);
    }
}
