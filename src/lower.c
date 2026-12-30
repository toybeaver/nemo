/*
 * Lowering: make the SSA form of each function from the syntax tree.
 *
 * A variable is an SSA variable if its type has an SSA type and the
 * program does not use "&" or "volatile" on it. All other variables are
 * in memory: a stack slot, a global symbol, or the copy of a register.
 *
 * A 128-bit integer is in memory too. Its operations work on the two
 * 64-bit halves, see wide().
 *
 * Calls: a value that is in memory goes to a function as the address of a
 * copy. A function that returns such a value gets the address for the
 * result as a first, hidden parameter.
 * shortcut: this is not the C convention for small structs. Change it
 * when nemo can call C functions.
 */
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

#include "ir.h"

/* A loop that counts, see count_begin(). */
typedef struct {
    int var;
    Block *head, *step, *end, *saved_break, *saved_continue;
} Count;

/* The two halves of a 128-bit integer. */
typedef struct {
    Val *lo, *hi;
} Wide;

static const Lexer *lx;
static Val *result;                     /* where the function puts a result */
static Block *break_to, *continue_to;
static int nstrings;
static Type word = { TY_INT, 8, 0, 0, 0, 0, 0, 0, 0 };

static Val *gen(Node *n);
static Val *addr(Node *n);
static void into(Node *n, Val *dst);
static Wide wide(Node *n);
static void stmt(Node *n);
static void stmts(Node *list);

static void fail(const Node *n, const char *fmt, ...)
{
    char msg[256];
    va_list ap;

    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    error_at(lx, n->text, "%s", msg);
    exit(1);
}

/* ---- Types and operators --------------------------------------------- */

int ir_type(const Type *t)
{
    static const int ints[] = { 0, T_I8, T_I16, 0, T_I32, 0, 0, 0, T_I64 };

    switch (t->kind) {
    case TY_BOOL:
        return T_I8;
    case TY_CHAR:
        return T_I32;
    case TY_INT:
        return t->size > 8 ? 0 : ints[t->size];
    case TY_FLOAT:
        return t->size == 4 ? T_F32 : T_F64;
    case TY_PTR:
    case TY_FUN:
        return T_I64;
    default:
        return T_VOID;
    }
}

/*
 * The operation for a binary operator on operands of type t. "a > b" is
 * "b < a", so *swap is set for ">" and ">=". Return -1 for "&&", "||" and
 * "$", which are not one operation.
 */
int ir_binop(const char *s, int len, const Type *t, int *swap)
{
    int sign = t->kind == TY_FLOAT || (t->kind == TY_INT && t->is_signed);

    *swap = 0;
    switch (s[0]) {
    case '+': return O_ADD;
    case '-': return O_SUB;
    case '*': return O_MUL;
    case '/': return sign ? O_SDIV : O_UDIV;
    case '%': return sign ? O_SREM : O_UREM;
    case '^': return O_XOR;
    case '&': return len == 1 ? O_AND : -1;
    case '|': return len == 1 ? O_OR : -1;
    case '=': return O_EQ;
    case '!': return O_NE;
    case '<':
        if (len == 2 && s[1] == '<')
            return O_SHL;
        return len == 2 ? (sign ? O_SLE : O_ULE) : (sign ? O_SLT : O_ULT);
    case '>':
        if (len == 2 && s[1] == '>')
            return sign ? O_SAR : O_SHR;
        *swap = 1;
        return len == 2 ? (sign ? O_SLE : O_ULE) : (sign ? O_SLT : O_ULT);
    default:
        return -1;
    }
}

/* The operation for a cast, or -1 if the bits do not change. */
int ir_cast_op(const Type *from, const Type *to)
{
    int f = ir_type(from), t = ir_type(to);
    int from_signed = from->kind == TY_INT && from->is_signed;

    if (f >= T_F32 && t >= T_F32)
        return f == t ? -1 : O_FTOF;
    if (f >= T_F32)
        return to->kind == TY_INT && to->is_signed ? O_FTOSI : O_FTOUI;
    if (t >= T_F32)
        return from_signed ? O_SITOF : O_UITOF;
    if (t > f)
        return from_signed ? O_SEXT : O_ZEXT;
    return t < f ? O_TRUNC : -1;
}

static int is_wide(const Type *t)
{
    return t->kind == TY_INT && t->size == 16;
}

/* The SSA type of the value of n, or 0 if the value is in memory. */
static int ty(const Node *n)
{
    return ir_type(n->type);
}

/* ---- Small operations ------------------------------------------------ */

static Val *konst(int type, long long v)
{
    return ir_leaf(O_CONST, type, v, NULL);
}

static Val *op(int o, Val *a, Val *b)
{
    return ir_emit(o, o >= O_EQ && o <= O_ULE ? T_I8 : a->type, a, b);
}

static Val *offset(Val *p, long bytes)
{
    return bytes ? op(O_ADD, p, konst(T_I64, bytes)) : p;
}

static Val *scale(Val *index, long size)
{
    return size == 1 ? index : op(O_MUL, index, konst(T_I64, size));
}

static Val *load(int type, Val *p, int is_volatile)
{
    Val *v = ir_emit(O_LOAD, type, p, NULL);

    v->imm = is_volatile;
    return v;
}

static void store(Val *p, Val *v)
{
    ir_emit(O_STORE, T_VOID, p, v);
}

static void copy(Val *dst, Val *src, long size)
{
    if (size)
        ir_emit(O_COPY, T_VOID, dst, src)->imm = size;
}

static Val *temp(Type *t)
{
    int align;
    long size = size_of(t, &align);

    return ir_slot(size, align);
}

/* The value of n as a 64-bit integer. */
static Val *widen(Node *n)
{
    Val *v;
    int o;

    if (is_wide(n->type))
        return wide(n).lo;
    v = gen(n);
    o = ir_cast_op(n->type, &word);
    return o < 0 ? v : ir_emit(o, T_I64, v, NULL);
}

/* A call to a routine that the code generator supplies. */
static Val *routine(const char *name, int type, int nargs, ...)
{
    Val **args = xalloc((size_t)nargs * sizeof *args), *v;
    va_list ap;
    int i;

    va_start(ap, nargs);
    for (i = 0; i < nargs; i++)
        args[i] = va_arg(ap, Val *);
    va_end(ap);
    v = ir_emit(O_CALL, type, ir_leaf(O_GLOBAL, T_I64, 0, name), NULL);
    v->args = args;
    v->nargs = nargs;
    return v;
}

/*
 * Start a loop: the counter goes from "from" to "to" - 1. Return the
 * counter. The loop body is the code up to count_end().
 */
static Val *count_begin(Count *c, Val *from, Val *to)
{
    Block *body = ir_block();
    Val *i;

    c->var = ir_var(T_I64);
    c->head = ir_block();
    c->step = ir_block();
    c->end = ir_block();
    c->saved_break = break_to;
    c->saved_continue = continue_to;
    ir_write(c->var, from);
    ir_jmp(c->head);
    ir_enter(c->head);
    i = ir_read(c->var);
    ir_br(op(O_SLT, i, to), body, c->end);
    ir_seal(body);
    ir_enter(body);
    break_to = c->end;
    continue_to = c->step;
    return i;
}

static void count_end(Count *c)
{
    ir_jmp(c->step);
    ir_seal(c->step);
    ir_enter(c->step);
    ir_write(c->var, op(O_ADD, ir_read(c->var), konst(T_I64, 1)));
    ir_jmp(c->head);
    ir_seal(c->head);
    ir_seal(c->end);
    ir_enter(c->end);
    break_to = c->saved_break;
    continue_to = c->saved_continue;
}

/* ---- 0-values -------------------------------------------------------- */

static int has_char(const Type *t)
{
    const Node *f;
    int i;

    switch (t->kind) {
    case TY_CHAR:
        return 1;
    case TY_ARRAY:
        return t->len && has_char(t->elem);
    case TY_TUPLE:
        for (i = 0; i < t->nitems; i++)
            if (has_char(t->items[i]))
                return 1;
        return 0;
    case TY_STRUCT:
        for (f = t->decl->child->child; f; f = f->next)
            if (has_char(f->type))
                return 1;
        return 0;
    default:
        return 0;
    }
}

/* The 0-value of a char is ' '. Put it in each char of a value that has
 * only 0 bits. A union keeps the 0 bits. */
static void spaces(Type *t, Val *dst)
{
    Node *f;
    Count c;
    Val *i;
    int k;

    if (!has_char(t))
        return;
    switch (t->kind) {
    case TY_CHAR:
        store(dst, konst(T_I32, ' '));
        break;
    case TY_ARRAY:
        i = count_begin(&c, konst(T_I64, 0), konst(T_I64, t->len));
        spaces(t->elem, op(O_ADD, dst, scale(i, size_of(t->elem, NULL))));
        count_end(&c);
        break;
    case TY_TUPLE:
        for (k = 0; k < t->nitems; k++)
            spaces(t->items[k], offset(dst, tuple_offset(t, k)));
        break;
    default:
        for (f = t->decl->child->child; f; f = f->next)
            spaces(f->type, offset(dst, (long)f->value));
    }
}

static Val *zero_value(const Type *t)
{
    return konst(ir_type(t), t->kind == TY_CHAR ? ' ' : 0);
}

static void zero(Type *t, Val *dst)
{
    long size = size_of(t, NULL);

    if (ir_type(t) > 0) {
        store(dst, zero_value(t));
        return;
    }
    if (size)
        ir_emit(O_ZERO, T_VOID, dst, NULL)->imm = size;
    spaces(t, dst);
}

/* ---- Places in memory ------------------------------------------------ */

/* The variable that holds the place n, or NULL if a pointer leads to it. */
static const Sym *root_var(const Node *n)
{
    for (; n->kind == N_INDEX || n->kind == N_MEMBER; n = n->child)
        if (n->child->type->kind == TY_PTR ||
            n->child->type->kind == TY_SLICE)
            return NULL;
    return n->kind == N_IDENT && n->sym->kind == SYM_VAR ? n->sym : NULL;
}

static int is_volatile(const Node *n)
{
    const Sym *s = root_var(n);

    return s && s->is_volatile;
}

/* The type that has the member n: a dot reads through one pointer. */
static Type *member_base(const Node *n)
{
    Type *t = n->child->type;

    return t->kind == TY_PTR ? t->elem : t;
}

static int is_len(const Node *n)
{
    return member_base(n)->kind == TY_ARRAY ||
           member_base(n)->kind == TY_SLICE;
}

static Val *index_addr(Node *n)
{
    Node *base = n->child;
    Val *p = addr(base);

    if (base->type->kind == TY_SLICE)
        p = load(T_I64, p, is_volatile(base));
    return op(O_ADD, p, scale(widen(base->next), size_of(n->type, NULL)));
}

/* "x.name", "x.0" and "x.&name". A pointer to a struct needs no "*". */
static Val *member_addr(Node *n)
{
    Node *base = n->child;
    Type *t = base->type;
    Val *p;

    if (t->kind == TY_PTR) {
        p = gen(base);
        t = t->elem;
    } else {
        p = addr(base);
    }
    return offset(p, t->kind == TY_TUPLE
                     ? tuple_offset(t, (int)strtol(n->text, NULL, 10))
                     : (long)find_field(t, n)->value);
}

/* The address of a place, or of a copy of a value that is in memory. */
static Val *addr(Node *n)
{
    Val *p;

    switch (n->kind) {
    case N_IDENT:
        if (!n->sym->addr)
            fail(n, "internal error: the variable has no address");
        /* "ah" and the same registers are the second byte of the copy. */
        return offset(n->sym->addr, n->sym->reg >= 16);
    case N_UNARY:
        if (n->text[0] == '*')
            return gen(n->child);
        break;
    case N_INDEX:
        return index_addr(n);
    case N_MEMBER:
        return member_addr(n);
    default:
        break;
    }
    p = temp(n->type);
    into(n, p);
    return p;
}

/* Write to the place n, which has the address p. */
static void put(const Node *n, Val *p, Val *v)
{
    /* A write to a 32-bit register sets the other 32 bits to 0. */
    if (n->kind == N_IDENT && n->sym->reg >= 0 && v->type == T_I32)
        v = ir_emit(O_ZEXT, T_I64, v, NULL);
    store(p, v);
}

/* Put the value of n at the address dst. */
static void set(Node *n, Val *dst)
{
    if (ty(n))
        store(dst, gen(n));
    else
        into(n, dst);
}

/* ---- 128-bit integers ------------------------------------------------ */

/*
 * The processor has no 128-bit registers for integers, so the operations
 * work on the two halves. Multiplication, division, the shifts and the
 * conversions to and from floats are routines of the code generator.
 * shortcut: the halves go through memory at each step, and the tree
 * optimization does not calculate 128-bit constants. Change this when the
 * speed of 128-bit code becomes important.
 */
static Wide wide_load(Val *p, int is_volatile)
{
    Wide w;

    w.lo = load(T_I64, p, is_volatile);
    w.hi = load(T_I64, offset(p, 8), is_volatile);
    return w;
}

static void wide_store(Val *p, Wide w)
{
    store(p, w.lo);
    store(offset(p, 8), w.hi);
}

/* A comparison result as a 64-bit number: the carry between the halves. */
static Val *carry(Val *flag)
{
    return ir_emit(O_ZEXT, T_I64, flag, NULL);
}

/* An operation from ADD to SAR. A shift uses the low half of the count. */
static Wide wide_op(int o, Wide a, Wide b)
{
    static const char *const shifts[] = {
        "nemo.shl128", "nemo.shr128", "nemo.sar128"
    };
    Val *dst;
    Wide r;

    switch (o) {
    case O_ADD:
        r.lo = op(O_ADD, a.lo, b.lo);
        r.hi = op(O_ADD, op(O_ADD, a.hi, b.hi), carry(op(O_ULT, r.lo, a.lo)));
        return r;
    case O_SUB:
        r.lo = op(O_SUB, a.lo, b.lo);
        r.hi = op(O_SUB, op(O_SUB, a.hi, b.hi), carry(op(O_ULT, a.lo, b.lo)));
        return r;
    case O_AND:
    case O_OR:
    case O_XOR:
        r.lo = op(o, a.lo, b.lo);
        r.hi = op(o, a.hi, b.hi);
        return r;
    default:
        break;
    }
    /* A routine writes its result at the address in its first argument. */
    dst = ir_slot(16, 16);
    if (o == O_MUL)
        routine("nemo.mul128", T_VOID, 5, dst, a.lo, a.hi, b.lo, b.hi);
    else if (o >= O_SHL)
        routine(shifts[o - O_SHL], T_VOID, 4, dst, a.lo, a.hi, b.lo);
    else
        routine("nemo.div128", T_VOID, 6, dst, a.lo, a.hi, b.lo, b.hi,
                konst(T_I64, o - O_SDIV));
    return wide_load(dst, 0);
}

/* A comparison from EQ to ULE. */
static Val *wide_compare(int o, Wide a, Wide b)
{
    Val *equal = op(O_EQ, a.hi, b.hi), *low, *high;

    if (o == O_EQ || o == O_NE) {
        low = op(O_AND, equal, op(O_EQ, a.lo, b.lo));
        return o == O_EQ ? low : op(O_XOR, low, konst(T_I8, 1));
    }
    /* The high halves have the sign. If they are equal, the low halves,
     * which have no sign, give the result. */
    high = op(o == O_SLT || o == O_SLE ? O_SLT : O_ULT, a.hi, b.hi);
    low = op(o == O_SLT || o == O_ULT ? O_ULT : O_ULE, a.lo, b.lo);
    return op(O_OR, high, op(O_AND, equal, low));
}

/* The power of 128-bit integers: the same steps as power(). */
static Wide wide_power(const Type *t, Wide base, Wide exp)
{
    Val *res = ir_slot(16, 16), *b = ir_slot(16, 16), *e = ir_slot(16, 16);
    Val *zero = konst(T_I64, 0), *one = konst(T_I64, 1), *negative = NULL;
    Val *bit;
    Wide unit, mask, x;
    Block *head = ir_block(), *body = ir_block(), *end = ir_block();
    Block *divide, *done;

    unit.lo = one;
    unit.hi = zero;
    if (t->is_signed) {
        negative = op(O_SLT, exp.hi, zero);
        mask.lo = mask.hi = op(O_SAR, exp.hi, konst(T_I64, 63));
        exp = wide_op(O_SUB, wide_op(O_XOR, exp, mask), mask);
    }
    wide_store(res, unit);
    wide_store(b, base);
    wide_store(e, exp);
    ir_jmp(head);
    ir_enter(head);
    exp = wide_load(e, 0);
    ir_br(op(O_NE, op(O_OR, exp.lo, exp.hi), zero), body, end);
    ir_seal(body);
    ir_enter(body);
    /* Multiply by the base if the low bit is 1, and by 1 if it is 0. */
    bit = op(O_AND, exp.lo, one);
    mask.lo = mask.hi = op(O_SUB, zero, bit);
    base = wide_load(b, 0);
    x = wide_op(O_AND, base, mask);
    x.lo = op(O_OR, x.lo, op(O_XOR, bit, one));
    wide_store(res, wide_op(O_MUL, wide_load(res, 0), x));
    wide_store(b, wide_op(O_MUL, base, base));
    x.lo = op(O_OR, op(O_SHR, exp.lo, one),
              op(O_SHL, exp.hi, konst(T_I64, 63)));
    x.hi = op(O_SHR, exp.hi, one);
    wide_store(e, x);
    ir_jmp(head);
    ir_seal(head);
    ir_seal(end);
    ir_enter(end);
    if (negative) {
        divide = ir_block();
        done = ir_block();
        ir_br(negative, divide, done);
        ir_seal(divide);
        ir_enter(divide);
        wide_store(res, wide_op(O_SDIV, unit, wide_load(res, 0)));
        ir_jmp(done);
        ir_seal(done);
        ir_enter(done);
    }
    return wide_load(res, 0);
}

static Wide wide_arith(const Node *n, int len, const Type *t, Wide l, Wide r)
{
    int swap, o = ir_binop(n->text, len, t, &swap);

    return o < 0 ? wide_power(t, l, r) : wide_op(o, l, r);
}

/* A 128-bit integer as a value of an SSA type. */
static Val *narrow(Wide w, int is_signed, int type)
{
    Val *v;

    if (type == T_I64)
        return w.lo;
    if (type < T_F32)
        return ir_emit(O_TRUNC, type, w.lo, NULL);
    /* The routine rounds one time, to the type of the result. */
    v = routine("nemo.itof128", T_F64, 3, w.lo, w.hi,
                konst(T_I64, is_signed | (type == T_F32) << 1));
    return type == T_F64 ? v : ir_emit(O_FTOF, type, v, NULL);
}

/* The value of n, which has a 128-bit integer type. */
static Wide wide(Node *n)
{
    Node *c = n->child;
    unsigned long long high;
    Wide w, r;
    Val *v, *p;

    switch (n->kind) {
    case N_INT:
        w.lo = konst(T_I64, (long long)int_value(n, &high));
        w.hi = konst(T_I64, (long long)high);
        return w;
    case N_UNARY:
        if (n->text[0] == '*')
            break;
        r = wide(c);
        if (n->text[0] == '~') {
            w.lo = ir_emit(O_NOT, T_I64, r.lo, NULL);
            w.hi = ir_emit(O_NOT, T_I64, r.hi, NULL);
            return w;
        }
        w.lo = w.hi = konst(T_I64, 0);
        return wide_op(O_SUB, w, r);
    case N_BINARY:
        w = wide(c);
        r = wide(c->next);
        return wide_arith(n, n->len, n->type, w, r);
    case N_CAST:
        if (is_wide(c->type))
            return wide(c);             /* only the sign changes */
        if (c->type->kind == TY_FLOAT) {
            v = gen(c);
            if (v->type == T_F32)
                v = ir_emit(O_FTOF, T_F64, v, NULL);
            p = ir_slot(16, 16);
            routine("nemo.ftoi128", T_VOID, 2, p, v);
            return wide_load(p, 0);
        }
        w.lo = widen(c);
        w.hi = c->type->kind == TY_INT && c->type->is_signed
               ? op(O_SAR, w.lo, konst(T_I64, 63)) : konst(T_I64, 0);
        return w;
    case N_IDENT:
    case N_INDEX:
    case N_MEMBER:
    case N_CALL:
        break;
    default:
        fail(n, "internal error: no code for this expression");
    }
    return wide_load(addr(n), is_volatile(n));
}

/* ---- Expressions ----------------------------------------------------- */

/* "ptr_to_slice" is the only function without a declaration. */
static Val *fun_addr(Sym *s)
{
    Fn *saved_fn = ir_fn;
    Block *saved_cur = ir_cur;
    Val *dst, *ptr;

    if (s->addr)
        return s->addr;
    s->addr = ir_leaf(O_GLOBAL, T_I64, 0, "nemo.ptr_to_slice");
    ir_begin(s->addr->name, T_VOID);
    dst = ir_param(T_I64);
    ptr = ir_param(T_I64);
    store(offset(dst, 8), ir_param(T_I64));
    store(dst, ptr);
    ir_emit(O_RET, T_VOID, NULL, NULL);
    ir_end();
    ir_fn = saved_fn;
    ir_cur = saved_cur;
    return s->addr;
}

/* dst is the place for a result that is in memory, or NULL. */
static Val *call(Node *n, Val *dst)
{
    Node *callee = n->child, *arg;
    Type *f = callee->type;
    int type = f->elem->kind == TY_VOID ? T_VOID : ty(n), nargs = 0;
    Val **args = xalloc((size_t)(f->nitems + 1) * sizeof *args);
    Val *fun = gen(callee), *v;

    if (!type && f->elem->kind != TY_VOID)
        args[nargs++] = dst = dst ? dst : temp(f->elem);
    for (arg = callee->next->child; arg; arg = arg->next) {
        if (ty(arg)) {
            args[nargs++] = gen(arg);
        } else {
            /* The function gets a copy that it can change. */
            args[nargs] = temp(arg->type);
            into(arg, args[nargs++]);
        }
    }
    v = ir_emit(O_CALL, type, fun, NULL);
    v->args = args;
    v->nargs = nargs;
    return dst ? dst : v;
}

/* The float power: a routine that works on float64. */
static Val *float_power(Val *base, Val *exp)
{
    int type = base->type;
    Val *v;

    if (type != T_F64) {
        base = ir_emit(O_FTOF, T_F64, base, NULL);
        exp = ir_emit(O_FTOF, T_F64, exp, NULL);
    }
    v = routine("nemo.pow", T_F64, 2, base, exp);
    return type == T_F64 ? v : ir_emit(O_FTOF, type, v, NULL);
}

/* The integer power: square the base for each bit of the exponent. */
static Val *power(const Type *t, Val *base, Val *exp)
{
    int type = base->type, res = ir_var(type), b = ir_var(type);
    int e = ir_var(type);
    Val *one = konst(type, 1), *zero = konst(type, 0), *negative = NULL;
    Val *mask, *bit, *v;
    Block *head = ir_block(), *body = ir_block(), *end = ir_block();
    Block *divide, *done;

    if (t->is_signed) {
        negative = op(O_SLT, exp, zero);
        mask = op(O_SAR, exp, konst(type, ir_size(type) * 8 - 1));
        exp = op(O_SUB, op(O_XOR, exp, mask), mask);    /* absolute value */
    }
    ir_write(res, one);
    ir_write(b, base);
    ir_write(e, exp);
    ir_jmp(head);
    ir_enter(head);
    ir_br(op(O_NE, ir_read(e), zero), body, end);
    ir_seal(body);
    ir_enter(body);
    /* Multiply by the base if the low bit is 1, and by 1 if it is 0. */
    bit = op(O_AND, ir_read(e), one);
    v = op(O_ADD, op(O_MUL, bit, op(O_SUB, ir_read(b), one)), one);
    ir_write(res, op(O_MUL, ir_read(res), v));
    ir_write(b, op(O_MUL, ir_read(b), ir_read(b)));
    ir_write(e, op(O_SHR, ir_read(e), one));
    ir_jmp(head);
    ir_seal(head);
    ir_seal(end);
    ir_enter(end);
    if (negative) {
        /* A negative exponent gives 1 / (base $ -exponent). */
        divide = ir_block();
        done = ir_block();
        ir_br(negative, divide, done);
        ir_seal(divide);
        ir_enter(divide);
        ir_write(res, op(O_SDIV, one, ir_read(res)));
        ir_jmp(done);
        ir_seal(done);
        ir_enter(done);
    }
    return ir_read(res);
}

/* Apply the operator at n->text, of len characters, to values of type t. */
static Val *arith(const Node *n, int len, const Type *t, Val *l, Val *r)
{
    int swap, o = ir_binop(n->text, len, t, &swap);

    if (o < 0)
        return t->kind == TY_FLOAT ? float_power(l, r) : power(t, l, r);
    return swap ? op(o, r, l) : op(o, l, r);
}

/* "&&" and "||": the right operand runs only if it is necessary. */
static Val *logic(Node *n)
{
    int var = ir_var(T_I8);
    Block *right = ir_block(), *end = ir_block();
    Val *l = gen(n->child);

    ir_write(var, l);
    if (n->text[0] == '&')
        ir_br(l, right, end);
    else
        ir_br(l, end, right);
    ir_seal(right);
    ir_enter(right);
    ir_write(var, gen(n->child->next));
    ir_jmp(end);
    ir_seal(end);
    ir_enter(end);
    return ir_read(var);
}

static Val *binary(Node *n)
{
    Node *a = n->child, *b = a->next;
    Val *l, *r, *v;
    Wide wl, wr;
    int o, swap;

    if (n->len == 2 && n->text[1] == n->text[0] &&
        (n->text[0] == '&' || n->text[0] == '|'))
        return logic(n);
    if (a->type->kind == TY_SLICE) {
        /* Slices are equal if the pointers and the lengths are equal. */
        l = addr(a);
        r = addr(b);
        v = op(O_AND, op(O_EQ, load(T_I64, l, 0), load(T_I64, r, 0)),
               op(O_EQ, load(T_I64, offset(l, 8), 0),
                  load(T_I64, offset(r, 8), 0)));
        return n->text[0] == '!' ? op(O_XOR, v, konst(T_I8, 1)) : v;
    }
    if (is_wide(a->type)) {
        /* Only a comparison gives an SSA value from 128-bit operands. */
        o = ir_binop(n->text, n->len, a->type, &swap);
        wl = wide(a);
        wr = wide(b);
        return swap ? wide_compare(o, wr, wl) : wide_compare(o, wl, wr);
    }
    l = gen(a);
    r = gen(b);
    return arith(n, n->len, a->type, l, r);
}

static Val *gen(Node *n)
{
    Node *c = n->child;
    int type = n->type->kind == TY_VOID ? T_VOID : ty(n), o;
    long long value;
    Val *v;

    if (const_value(n, &value))
        return konst(type, value);
    switch (n->kind) {
    case N_IDENT:
        if (n->sym->kind == SYM_FUN)
            return fun_addr(n->sym);
        if (!n->sym->addr)
            return ir_read(n->sym->var);
        return load(type, addr(n), n->sym->is_volatile);
    case N_UNARY:
        switch (n->text[0]) {
        case '-':
            return ir_emit(O_NEG, type, gen(c), NULL);
        case '~':
            return ir_emit(O_NOT, type, gen(c), NULL);
        case '!':
            return op(O_XOR, gen(c), konst(type, 1));
        case '*':
            return load(type, gen(c), 0);
        default:
            return addr(c);     /* "&" */
        }
    case N_BINARY:
        return binary(n);
    case N_MEMBER:
        if (!is_len(n))
            return load(type, member_addr(n), is_volatile(n));
        v = c->type->kind == TY_PTR ? gen(c) : addr(c);
        if (member_base(n)->kind == TY_ARRAY)
            return konst(T_I64, member_base(n)->len);
        return load(T_I64, offset(v, 8), is_volatile(n));
    case N_MEMBER_ADDR:
        return member_addr(n);
    case N_INDEX:
        return load(type, index_addr(n), is_volatile(n));
    case N_CAST:
        if (is_wide(c->type))
            return narrow(wide(c), c->type->is_signed, type);
        v = gen(c);
        o = ir_cast_op(c->type, n->type);
        return o < 0 ? v : ir_emit(o, type, v, NULL);
    case N_CALL:
        return call(n, NULL);
    default:
        fail(n, "internal error: no code for this expression");
        return NULL;
    }
}

/* The pointer and the length of the slice "&base[from..to]". */
static void slice(Node *n, Val **ptr, Val **len)
{
    Node *base = n->child, *from = base->next, *to = from->next;
    Val *p = addr(base), *lo, *hi = NULL;

    if (base->type->kind == TY_SLICE) {
        if (to->kind == N_NONE)
            hi = load(T_I64, offset(p, 8), 0);
        p = load(T_I64, p, 0);
    } else {
        hi = konst(T_I64, base->type->len);
    }
    lo = from->kind == N_NONE ? NULL : widen(from);
    if (to->kind != N_NONE)
        hi = widen(to);
    *ptr = lo ? op(O_ADD, p, scale(lo, size_of(base->type->elem, NULL))) : p;
    *len = lo ? op(O_SUB, hi, lo) : hi;
}

static Val *string(const Node *n, long *size)
{
    /* The bytes are never longer than the text of the literal. */
    unsigned char *bytes = xalloc((size_t)n->len);
    char *name = xalloc(24);
    const char *p = n->text + 1;

    for (*size = 0; *p != '"'; )
        *size += decode_char(p, &p, bytes + *size);
    sprintf(name, ".Lstr%d", nstrings++);
    ir_add_data(name, bytes, *size, 1);
    return ir_leaf(O_GLOBAL, T_I64, 0, name);
}

/* The number of elements that the items from c to the end give. */
static long count_items(const Node *c)
{
    long n = 0;

    for (; c; c = c->next)
        n += c->kind == N_SPREAD ? c->child->type->len : 1;
    return n;
}

static void array_lit(Node *n, Val *dst)
{
    Type *t = n->type;
    long size = size_of(t->elem, NULL), i = 0;
    int fill = !n->child;
    Node *c;

    for (c = n->child; c; c = c->next)
        fill |= c->kind == N_FILL;
    if (fill)
        zero(t, dst);
    for (c = n->child; c; c = c->next) {
        if (c->kind == N_FILL) {
            /* The items after "..." are the last elements. */
            i = t->len - count_items(c->next);
        } else if (c->kind == N_SPREAD) {
            copy(offset(dst, i * size), addr(c->child),
                 size_of(c->child->type, NULL));
            i += c->child->type->len;
        } else {
            set(c, offset(dst, i++ * size));
        }
    }
}

/*
 * Make the value of n, which is in memory, at the address dst. The
 * expression must not read the memory at dst.
 */
static void into(Node *n, Val *dst)
{
    Node *c = n->child;
    Type *t = n->type;
    Val *p, *len;
    long from, to;
    int i;

    /* A call writes its 128-bit result at dst, as for all other results
     * that are in memory. */
    if (is_wide(t) && n->kind != N_CALL) {
        wide_store(dst, wide(n));
        return;
    }
    switch (n->kind) {
    case N_STRING:
        p = string(n, &to);
        store(dst, p);
        store(offset(dst, 8), konst(T_I64, to));
        return;
    case N_NULL:
        zero(t, dst);
        return;
    case N_CALL:
        call(n, dst);
        return;
    case N_CAST:
        if (t->kind != TY_SLICE) {
            into(c, dst);
            return;
        }
        /* A slice cast keeps the pointer and the number of bytes. */
        p = addr(c);
        from = size_of(c->type->elem, NULL);
        to = size_of(t->elem, NULL);
        len = load(T_I64, offset(p, 8), 0);
        if (from != to)
            len = to ? op(O_UDIV, scale(len, from), konst(T_I64, to))
                     : konst(T_I64, 0);
        store(dst, load(T_I64, p, 0));
        store(offset(dst, 8), len);
        return;
    case N_UNARY:
        if (n->text[0] != '&')
            break;
        slice(c, &p, &len);
        store(dst, p);
        store(offset(dst, 8), len);
        return;
    case N_TUPLE:
        for (i = 0; c; c = c->next, i++)
            set(c, offset(dst, tuple_offset(t, i)));
        return;
    case N_ARRAY:
        array_lit(n, dst);
        return;
    case N_STRUCT_LIT:
        zero(t, dst);
        for (; c; c = c->next)
            set(c->child, offset(dst, (long)find_field(t, c)->value));
        return;
    default:
        break;
    }
    copy(dst, addr(n), size_of(t, NULL));
}

/* ---- Statements ------------------------------------------------------ */

/* Give a new variable with an SSA type its first value. */
static void bind(Node *name, Val *v)
{
    Sym *s = name->sym;

    if (s->addressed || s->is_volatile) {
        s->addr = temp(name->type);
        store(s->addr, v);
    } else {
        s->var = ir_var(v->type);
        ir_write(s->var, v);
    }
}

static void var_decl(Node *n, int global)
{
    Node *name = var_name(n), *init = n->last;
    Sym *s = name->sym;

    if (s->reg >= 0) {
        /* Without a value, the variable keeps the value of the register. */
        s->addr = ir_leaf(O_REG, T_I64, s->reg % 16, NULL);
        ir_fn->regs |= 1u << s->reg % 16;
        if (init->kind != N_NONE)
            put(name, addr(name), gen(init));
    } else if (global) {
        /* The memory starts with 0 bits, which a char must not keep. */
        if (init->kind != N_NONE)
            set(init, s->addr);
        else
            spaces(name->type, s->addr);
    } else if (ty(name)) {
        bind(name, init->kind != N_NONE ? gen(init) : zero_value(name->type));
    } else {
        s->addr = temp(name->type);
        if (init->kind != N_NONE)
            into(init, s->addr);
        else
            zero(name->type, s->addr);
    }
}

static void assign(Node *n)
{
    Node *target = n->child, *value = target->next;
    Sym *s = target->sym;
    int type = ty(target), compound = n->len > 1;
    Val *p, *v, *old = NULL;
    Wide w, r;

    if (target->kind == N_IDENT && !s->addr) {      /* an SSA variable */
        v = gen(value);
        if (compound)
            v = arith(n, n->len - 1, target->type, ir_read(s->var), v);
        ir_write(s->var, v);
        return;
    }
    p = addr(target);
    if (!type && compound) {            /* a 128-bit integer */
        w = wide_load(p, is_volatile(target));
        r = wide(value);
        wide_store(p, wide_arith(n, n->len - 1, target->type, w, r));
        return;
    }
    if (!type) {
        /* The value can read the target, so the value is complete before
         * the target changes. */
        v = temp(target->type);
        into(value, v);
        copy(p, v, size_of(target->type, NULL));
        return;
    }
    if (compound)
        old = load(type, p, is_volatile(target));
    v = gen(value);
    if (compound)
        v = arith(n, n->len - 1, target->type, old, v);
    put(target, p, v);
}

static void loop_body(Node *body, Block *on_break, Block *on_continue)
{
    Block *saved_break = break_to, *saved_continue = continue_to;

    break_to = on_break;
    continue_to = on_continue;
    stmt(body);
    break_to = saved_break;
    continue_to = saved_continue;
}

static void if_stmt(Node *n)
{
    Node *cond = n->child, *then = cond->next, *other = then->next;
    Block *a = ir_block(), *end = ir_block();
    Block *b = other->kind == N_NONE ? end : ir_block();

    ir_br(gen(cond), a, b);
    ir_seal(a);
    ir_enter(a);
    stmt(then);
    ir_jmp(end);
    if (b != end) {
        ir_seal(b);
        ir_enter(b);
        stmt(other);
        ir_jmp(end);
    }
    ir_seal(end);
    ir_enter(end);
}

/* "for cond { }" and "loop { }", which has no condition. */
static void while_stmt(Node *cond, Node *body)
{
    Block *head = ir_block(), *end = ir_block(), *start;

    ir_jmp(head);
    ir_enter(head);
    if (cond) {
        start = ir_block();
        ir_br(gen(cond), start, end);
        ir_seal(start);
        ir_enter(start);
    }
    loop_body(body, end, head);
    ir_jmp(head);
    ir_seal(head);
    ir_seal(end);
    ir_enter(end);
}

/* "for el = &x[a..b] { }" and "for el, i = &x[a..b] { }". */
static void for_each(Node *n)
{
    Node *el = n->child, *index = el->next, *range = index->next;
    long size = size_of(el->type->elem, NULL);
    Val *p, *len, *i;
    Count c;

    /* The variable is a pointer to the element. The loop makes it again
     * from the counter, so a change to the variable does not change the
     * loop. */
    slice(range->child, &p, &len);
    i = count_begin(&c, konst(T_I64, 0), len);
    bind(el, op(O_ADD, p, scale(i, size)));
    if (index->kind != N_NONE)
        bind(index, i);
    stmt(n->last);
    count_end(&c);
}

static void stmt(Node *n)
{
    Node *c = n->child;
    Count k;
    Val *from;

    switch (n->kind) {
    case N_VAR:
        var_decl(n, 0);
        break;
    case N_NONE:
        break;
    case N_BLOCK:
        stmts(n);
        break;
    case N_IF:
        if_stmt(n);
        break;
    case N_WHILE:
        while_stmt(c, c->next);
        break;
    case N_LOOP:
        while_stmt(NULL, c);
        break;
    case N_FOR_RANGE:
        /* The variable gets a copy of the counter. A change to the
         * variable in the body does not change the loop. */
        from = gen(c->next);
        bind(c, count_begin(&k, from, gen(c->next->next)));
        stmt(n->last);
        count_end(&k);
        break;
    case N_FOR_EACH:
        for_each(n);
        break;
    case N_BREAK:
        ir_jmp(break_to);
        break;
    case N_CONTINUE:
        ir_jmp(continue_to);
        break;
    case N_RETURN:
        if (c && !ty(c))
            into(c, result);
        ir_emit(O_RET, T_VOID, c && ty(c) ? gen(c) : NULL, NULL);
        break;
    case N_SYSCALL:
        ir_emit(O_SYSCALL, T_VOID, NULL, NULL);
        break;
    case N_ASSIGN:
        assign(n);
        break;
    default:
        if (n->type->kind == TY_VOID || ty(n))
            gen(n);
        else
            addr(n);
    }
}

static void stmts(Node *list)
{
    Node *c;

    for (c = list->child; c; c = c->next)
        stmt(c);
}

/*
 * Stop if the stack slots of the current function are too large for the
 * 32-bit offsets of the code generator.
 * shortcut: half of the range stays free for the SSA values, which have
 * 8 bytes each. Count them if a function can have more than 100 million
 * values.
 */
static void check_frame(const Node *n, const char *what)
{
    long size = 0;
    int i;

    for (i = 0; i < ir_fn->nslots && size <= MAX_SIZE / 2; i++)
        size += ir_fn->slot_size[i];
    if (size > MAX_SIZE / 2)
        fail(n, "%s needs too much stack", what);
}

static void function(Node *n)
{
    Type *ret = n->sym->type->elem;
    int type = ir_type(ret);
    Node *p;

    ir_begin(n->sym->addr->name, type);
    result = type || ret->kind == TY_VOID ? NULL : ir_param(T_I64);
    for (p = n->child->child; p; p = p->next) {
        if (ty(p))
            bind(p, ir_param(ty(p)));
        else
            p->sym->addr = ir_param(T_I64);
    }
    stmts(n->last);
    if (!ir_done())
        ir_emit(O_RET, T_VOID, NULL, NULL);
    check_frame(n, "the function");
    ir_end();
}

void lower(const Lexer *lexer, Node *root)
{
    Node *c, *name;
    char *label;
    int align;
    long size, total = 0;

    lx = lexer;
    /* Each global gets its symbol first, so that the code can use a
     * function or a variable that is below it. */
    for (c = root->child; c; c = c->next) {
        if (c->kind != N_VAR && c->kind != N_FUN)
            continue;
        name = c->kind == N_VAR ? var_name(c) : c;
        if (name->len == 6 && !strncmp(name->text, "_start", 6))
            fail(name, "the name '_start' is the entry point of the program");
        label = xalloc((size_t)name->len + 1);
        memcpy(label, name->text, (size_t)name->len);
        name->sym->addr = ir_leaf(O_GLOBAL, T_I64, 0, label);
        if (c->kind == N_FUN)
            continue;
        size = size_of(name->type, &align);
        /* The code reaches a global variable with a 32-bit offset. */
        if ((total += size) > MAX_SIZE / 2)
            fail(name, "the global variables are too large");
        ir_add_data(label, NULL, size, align);
    }

    /* The initial values run in program order. */
    ir_begin("nemo.init", T_VOID);
    for (c = root->child; c; c = c->next) {
        if (c->kind != N_VAR)
            continue;
        var_decl(c, 1);
        check_frame(var_name(c), "the initial value");
    }
    ir_emit(O_RET, T_VOID, NULL, NULL);
    ir_end();

    for (c = root->child; c; c = c->next)
        if (c->kind == N_FUN)
            function(c);
}
