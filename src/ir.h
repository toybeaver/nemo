#ifndef IR_H
#define IR_H

#include <stdio.h>

#include "nemo.h"

/*
 * The SSA form of a program.
 *
 * A value of 1, 2, 4 or 8 bytes has one of the types below. All other
 * values (arrays, slices, tuples, structs and unions) are in memory, and
 * the SSA has only their address, which is an I64.
 */
enum { T_VOID, T_I8, T_I16, T_I32, T_I64, T_F32, T_F64 };

/*
 * CONST    imm is the value. For an integer, the bits above its type are
 *          equal to its sign bit. For a float, imm is the bit pattern.
 * SLOT     the address of stack slot imm of the function
 * GLOBAL   the address of the symbol "name"
 * REG      the address of the copy of register imm, see SYSCALL
 * PARAM    parameter imm of the function
 * PHI      args has one value for each predecessor of the block
 * LOAD     read from address a. imm is 1 if the read must stay
 * STORE    write b to address a
 * COPY     copy imm bytes from address b to address a
 * ZERO     set imm bytes at address a to 0
 * CALL     call a with args
 * SYSCALL  load the register copies, do "syscall", save the registers
 * BR       go to block t if a is not 0, and to block f if it is 0
 *
 * SDIV, SLT and SLE are also the float operations. The x86 tables use the
 * order from ADD to ULE, and ssa.c uses the range from ADD to FTOF.
 */
#define OPS(X) \
    /* Values that are not in a block. */ \
    X(CONST, "const") X(SLOT, "slot") X(GLOBAL, "global") X(REG, "reg") \
    X(PARAM, "param") X(PHI, "phi") X(LOAD, "load") X(STORE, "store") \
    X(COPY, "copy") X(ZERO, "zero") X(CALL, "call") X(SYSCALL, "syscall") \
    /* Operations without an effect, from ADD to FTOF. */ \
    X(ADD, "add") X(SUB, "sub") X(MUL, "mul") X(SDIV, "sdiv") \
    X(UDIV, "udiv") X(SREM, "srem") X(UREM, "urem") X(AND, "and") \
    X(OR, "or") X(XOR, "xor") X(SHL, "shl") X(SHR, "shr") X(SAR, "sar") \
    X(NEG, "neg") X(NOT, "not") X(EQ, "eq") X(NE, "ne") X(SLT, "slt") \
    X(SLE, "sle") X(ULT, "ult") X(ULE, "ule") \
    X(SEXT, "sext") X(ZEXT, "zext") X(TRUNC, "trunc") X(SITOF, "sitof") \
    X(UITOF, "uitof") X(FTOSI, "ftosi") X(FTOUI, "ftoui") X(FTOF, "ftof") \
    /* The last operation of a block. */ \
    X(JMP, "jmp") X(BR, "br") X(RET, "ret")

enum {
#define X(name, text) O_##name,
    OPS(X)
#undef X
    O_COUNT
};

typedef struct Val Val;
typedef struct Block Block;
typedef struct Fn Fn;
typedef struct Data Data;

struct Val {
    int op, type;
    Val *a, *b;
    Val **args;
    int nargs;
    long long imm;
    const char *name;
    Block *t, *f;
    Block *block;
    Val *prev, *next;
    Val *fwd;           /* the value that replaces this one */
    int id;             /* ir_print(): the number in the text */
    int live;           /* ir_optimize(): the program uses the value */
    long off;           /* x86_emit(): the place below the frame pointer */
};

struct Block {
    int id;
    Val *first, *last;
    Block **preds;
    int npreds;
    Block *next;        /* the order in the function */
    int linked, sealed, live;
    Val **defs;         /* the value of each variable at the block end */
    int ndefs;
};

struct Fn {
    const char *name;
    Block *entry, *last;
    int nblocks;
    int *params, nparams;
    int ret;
    long *slot_size;
    int *slot_align, nslots;
    int *vars, nvars;   /* the type of each SSA variable */
    unsigned regs;      /* one bit for each register with a "reg" variable */
    Fn *next;
};

/* A symbol in the data of the program. Without bytes, it starts as 0. */
struct Data {
    const char *name;
    const unsigned char *bytes;
    long size;
    int align;
    Data *next;
};

extern Fn *ir_fns, *ir_fn;      /* all functions, the function in work */
extern Block *ir_cur;           /* the block that gets the next operation */
extern Data *ir_data;

int ir_size(int type);
void ir_add_data(const char *name, const unsigned char *bytes, long size,
                 int align);

/* Start a function. Its first block becomes the current block. */
void ir_begin(const char *name, int ret);
void ir_end(void);
Val *ir_param(int type);
Val *ir_slot(long size, int align);
Val *ir_leaf(int op, int type, long long imm, const char *name);
Val *ir_emit(int op, int type, Val *a, Val *b);
void ir_unlink(Val *v);
/* A removed value points to the value that replaces it. */
Val *ir_real(Val *v);
void ir_resolve(Fn *f);         /* give each operand its real value */

/*
 * A new block has no predecessors. ir_jmp() and ir_br() add them. Call
 * ir_seal() when the block has all its predecessors.
 */
Block *ir_block(void);
void ir_enter(Block *b);
void ir_seal(Block *b);
void ir_jmp(Block *t);
void ir_br(Val *cond, Block *t, Block *f);
int ir_done(void);              /* does the current block have its end? */

/* SSA variables: ir_read() gives the value of the last ir_write(). */
int ir_var(int type);
void ir_write(int var, Val *v);
Val *ir_read(int var);

/*
 * Calculate an operation from ADD to FTOF on constants. "from" is the type
 * of the operands. Return 0 if the result is not known before run time.
 */
int ir_fold(int op, int type, int from, long long a, long long b,
            long long *out);
void ir_print(FILE *f);

/* lower.c */
int ir_type(const Type *t);     /* 0: the value is in memory */
int ir_binop(const char *text, int len, const Type *t, int *swap);
int ir_cast_op(const Type *from, const Type *to);
void lower(const Lexer *lx, Node *root);

/* ssa.c */
void ir_optimize(void);

/* x86.c */
const char *x86_reg_name(int id);
void x86_emit(FILE *f);

#endif
