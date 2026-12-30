/*
 * Code generation for x86-64 Linux, in the syntax of the GNU assembler.
 *
 * shortcut: there is no register allocation. Each SSA value has 8 bytes on
 * the stack, and each operation loads its operands into fixed registers.
 * Add an allocator when the speed of the programs becomes important.
 *
 * The bits of a value above its type are not defined. Each operation that
 * needs them extends its operands first.
 */
#include <stdarg.h>
#include <string.h>

#include "ir.h"

enum { RAW, SIGN, ZERO };       /* how to fill the bits above the type */

/* The order of X86_RAX and the other numbers in nemo.h. */
static const char *const names[4][16] = {
    { "rax", "rbx", "rcx", "rdx", "rsi", "rdi", "rbp", "rsp",
      "r8", "r9", "r10", "r11", "r12", "r13", "r14", "r15" },
    { "eax", "ebx", "ecx", "edx", "esi", "edi", "ebp", "esp",
      "r8d", "r9d", "r10d", "r11d", "r12d", "r13d", "r14d", "r15d" },
    { "ax", "bx", "cx", "dx", "si", "di", "bp", "sp",
      "r8w", "r9w", "r10w", "r11w", "r12w", "r13w", "r14w", "r15w" },
    { "al", "bl", "cl", "dl", "sil", "dil", "bpl", "spl",
      "r8b", "r9b", "r10b", "r11b", "r12b", "r13b", "r14b", "r15b" }
};

/* The operations from ADD to ULE: operands in rax and rcx, result in rax. */
static const struct {
    int ext;
    const char *code;
} int_ops[] = {
    { RAW, "add %rcx, %rax" },
    { RAW, "sub %rcx, %rax" },
    { RAW, "imul %rcx, %rax" },
    { SIGN, "cqto\n\tidiv %rcx" },
    { ZERO, "xor %edx, %edx\n\tdiv %rcx" },
    { SIGN, "cqto\n\tidiv %rcx\n\tmov %rdx, %rax" },
    { ZERO, "xor %edx, %edx\n\tdiv %rcx\n\tmov %rdx, %rax" },
    { RAW, "and %rcx, %rax" },
    { RAW, "or %rcx, %rax" },
    { RAW, "xor %rcx, %rax" },
    { RAW, "shl %cl, %rax" },
    { ZERO, "shr %cl, %rax" },
    { SIGN, "sar %cl, %rax" },
    { RAW, "neg %rax" },
    { RAW, "not %rax" },
    { ZERO, "cmp %rcx, %rax\n\tsete %al\n\tmovzbl %al, %eax" },
    { ZERO, "cmp %rcx, %rax\n\tsetne %al\n\tmovzbl %al, %eax" },
    { SIGN, "cmp %rcx, %rax\n\tsetl %al\n\tmovzbl %al, %eax" },
    { SIGN, "cmp %rcx, %rax\n\tsetle %al\n\tmovzbl %al, %eax" },
    { ZERO, "cmp %rcx, %rax\n\tsetb %al\n\tmovzbl %al, %eax" },
    { ZERO, "cmp %rcx, %rax\n\tsetbe %al\n\tmovzbl %al, %eax" }
};

/*
 * The start of each program: make "args" from the arguments of the
 * process, give the global variables their values, call "main", and exit
 * with the code 0.
 */
static const char startup[] =
    "\t.text\n"
    "\t.globl _start\n"
    "_start:\n"
    "\tmov (%rsp), %rcx\n"              /* the number of arguments */
    "\tlea 8(%rsp), %rsi\n"             /* the argument pointers */
    "\tmov %rcx, %rax\n"                /* room for one slice for each */
    "\tshl $4, %rax\n"
    "\tsub %rax, %rsp\n"
    "\tand $-16, %rsp\n"
    "\tmov %rsp, %rdi\n"
    "\txor %edx, %edx\n"
    "1:\tcmp %rcx, %rdx\n"
    "\tjae 4f\n"
    "\tmov (%rsi,%rdx,8), %r8\n"
    "\txor %r9d, %r9d\n"                /* the length up to the 0 byte */
    "2:\tcmpb $0, (%r8,%r9)\n"
    "\tje 3f\n"
    "\tinc %r9\n"
    "\tjmp 2b\n"
    "3:\tmov %rdx, %rax\n"
    "\tshl $4, %rax\n"
    "\tmov %r8, (%rdi,%rax)\n"
    "\tmov %r9, 8(%rdi,%rax)\n"
    "\tinc %rdx\n"
    "\tjmp 1b\n"
    "4:\tpush %rcx\n"                   /* "args": pointer and length */
    "\tpush %rdi\n"
    "\tcall nemo.init\n"
    "\tmov %rsp, %rdi\n"
    "\tcall main\n"
    "\tmov $60, %eax\n"                 /* exit(0) */
    "\txor %edi, %edi\n"
    "\tsyscall\n";

/*
 * "x $ y" on floats: the arguments and the result are float64. The result
 * is 2 to the power y * log2(x), which the x87 instructions calculate with
 * 64 bits of precision. The special cases follow the function pow() of C.
 */
static const char pow_code[] =
    "\nnemo.pow:\n"
    "\tsub $24, %rsp\n"
    "\tmovsd %xmm0, (%rsp)\n"
    "\tmovsd %xmm1, 8(%rsp)\n"
    "\txor %eax, %eax\n"                /* 1 if the result is negative */
    "\tfldl 8(%rsp)\n"                  /* y */
    "\tfldz\n"
    "\tfucomip %st(1), %st\n"
    "\tjp 1f\n"
    "\tje .Lpow_one\n"                  /* x $ 0 is 1 */
    "1:\tfldl (%rsp)\n"                 /* x y */
    "\tfld1\n"
    "\tfucomip %st(1), %st\n"
    "\tjp 1f\n"
    "\tje .Lpow_one2\n"                 /* 1 $ y is 1 */
    "1:\tmov (%rsp), %rdx\n"
    "\ttest %rdx, %rdx\n"
    "\tjns .Lpow_log\n"
    /* x is negative. The result has a sign if y is an odd integer. */
    "\tfabs\n"
    "\tfld %st(1)\n"
    "\tfrndint\n"
    "\tfucomip %st(2), %st\n"           /* is y an integer? */
    "\tjp .Lpow_fraction\n"
    "\tjne .Lpow_fraction\n"
    "\tmovl $0x3f000000, 16(%rsp)\n"    /* 0.5 */
    "\tfld %st(1)\n"
    "\tfmuls 16(%rsp)\n"
    "\tfld %st(0)\n"
    "\tfrndint\n"
    "\tfucomip %st(1), %st\n"           /* y is odd if y / 2 is no integer */
    "\tfstp %st(0)\n"
    "\tsetne %al\n"
    "\tjmp .Lpow_log\n"
    /* y is not an integer. The result is "not a number", which the
     * logarithm of a negative number gives, unless x is 0 or infinite. */
    ".Lpow_fraction:\n"
    "\tshl $1, %rdx\n"
    "\tjz .Lpow_log\n"
    "\tmovabs $0xffe0000000000000, %rcx\n"
    "\tcmp %rcx, %rdx\n"
    "\tje .Lpow_log\n"
    "\tfchs\n"
    ".Lpow_log:\n"
    "\tfld1\n"
    "\tfucomip %st(1), %st\n"
    "\tjp 1f\n"
    "\tje .Lpow_unit\n"                 /* x was -1 */
    "1:\tfyl2x\n"                       /* t = y * log2(x) */
    "\tfucomi %st(0), %st\n"
    "\tjp .Lpow_done\n"                 /* not a number */
    /* Keep t in a range where 2 to the power t is infinite or 0. */
    "\tmovl $20000, 16(%rsp)\n"
    "\tfildl 16(%rsp)\n"
    "\tfxch\n"
    "\tfucomi %st(1), %st\n"
    "\tfcmovnbe %st(1), %st\n"
    "\tfstp %st(1)\n"
    "\tmovl $-20000, 16(%rsp)\n"
    "\tfildl 16(%rsp)\n"
    "\tfxch\n"
    "\tfucomi %st(1), %st\n"
    "\tfcmovb %st(1), %st\n"
    "\tfstp %st(1)\n"
    /* 2 to the power t: the fraction of t first, then the integer. */
    "\tfld %st(0)\n"
    "\tfrndint\n"
    "\tfxch\n"
    "\tfsub %st(1), %st\n"
    "\tf2xm1\n"
    "\tfld1\n"
    "\tfaddp\n"
    "\tfscale\n"
    "\tfstp %st(1)\n"
    ".Lpow_done:\n"
    "\ttest %eax, %eax\n"
    "\tjz 1f\n"
    "\tfchs\n"
    "1:\tfstpl (%rsp)\n"
    "\tmovsd (%rsp), %xmm0\n"
    "\tadd $24, %rsp\n"
    "\tret\n"
    ".Lpow_unit:\n"
    "\tfstp %st(1)\n"
    "\tjmp .Lpow_done\n"
    ".Lpow_one2:\n"
    "\tfstp %st(0)\n"
    ".Lpow_one:\n"
    "\tfstp %st(0)\n"
    "\tfld1\n"
    "\tjmp .Lpow_done\n";

/*
 * The routines for 128-bit integers. The arguments are the address for the
 * result and then the halves of each operand, low half first.
 */
static const char mul128_code[] =
    "\nnemo.mul128:\n"                  /* rdi, rsi:rdx, rcx:r8 */
    "\timul %rcx, %rdx\n"
    "\timul %rsi, %r8\n"
    "\tadd %rdx, %r8\n"                 /* the two products for the high half */
    "\tmov %rsi, %rax\n"
    "\tmul %rcx\n"
    "\tadd %r8, %rdx\n"
    "\tmov %rax, (%rdi)\n"
    "\tmov %rdx, 8(%rdi)\n"
    "\tret\n";

/*
 * r9 says which result: bit 0 for no sign, bit 1 for the remainder. The
 * routine uses bit 2 for a negative quotient and bit 3 for a negative
 * remainder.
 * shortcut: one bit of the quotient for each turn of the loop. Use the
 * 64-bit "div" instruction when the speed becomes important.
 */
static const char div128_code[] =
    "\nnemo.div128:\n"                  /* rdi, rsi:rdx, rcx:r8, r9 */
    "\ttest $1, %r9b\n"
    "\tjnz 2f\n"
    "\ttest %rdx, %rdx\n"
    "\tjns 1f\n"
    "\tneg %rsi\n"
    "\tadc $0, %rdx\n"
    "\tneg %rdx\n"
    "\tor $12, %r9\n"
    "1:\ttest %r8, %r8\n"
    "\tjns 2f\n"
    "\tneg %rcx\n"
    "\tadc $0, %r8\n"
    "\tneg %r8\n"
    "\txor $4, %r9\n"
    "2:\tmov %rcx, %rax\n"
    "\tor %r8, %rax\n"
    "\tjz .Ldiv128_stop\n"              /* a division by 0 */
    "\txor %eax, %eax\n"                /* the remainder is r11:rax */
    "\txor %r11d, %r11d\n"
    "\tmov $128, %r10d\n"
    "3:\tadd %rsi, %rsi\n"              /* move one bit into the remainder */
    "\tadc %rdx, %rdx\n"
    "\tadc %rax, %rax\n"
    "\tadc %r11, %r11\n"
    "\tjc 4f\n"                         /* 129 bits: more than the divisor */
    "\tsub %rcx, %rax\n"
    "\tsbb %r8, %r11\n"
    "\tjnc 5f\n"
    "\tadd %rcx, %rax\n"                /* less than the divisor: undo */
    "\tadc %r8, %r11\n"
    "\tjmp 6f\n"
    "4:\tsub %rcx, %rax\n"
    "\tsbb %r8, %r11\n"
    "5:\tinc %rsi\n"                    /* a 1 bit of the quotient */
    "6:\tdec %r10d\n"
    "\tjnz 3b\n"
    "\ttest $5, %r9b\n"
    "\tjnz 7f\n"
    "\ttest %rdx, %rdx\n"
    "\tjs .Ldiv128_stop\n"              /* the quotient does not fit */
    "7:\ttest $2, %r9b\n"
    "\tjz 8f\n"
    "\tmov %rax, %rsi\n"
    "\tmov %r11, %rdx\n"
    "\tshr $1, %r9\n"                   /* the sign of the remainder */
    "8:\ttest $4, %r9b\n"
    "\tjz 9f\n"
    "\tneg %rsi\n"
    "\tadc $0, %rdx\n"
    "\tneg %rdx\n"
    "9:\tmov %rsi, (%rdi)\n"
    "\tmov %rdx, 8(%rdi)\n"
    "\tret\n"
    /* Stop the program in the same way as a 64-bit division does. */
    ".Ldiv128_stop:\n"
    "\txor %eax, %eax\n"
    "\tdiv %rax\n";

/* The shifts: rdi, rsi:rdx, and the count in rcx. The processor uses 6
 * bits of the count, and bit 6 moves a full half. */
static const char shl128_code[] =
    "\nnemo.shl128:\n"
    "\tshld %cl, %rsi, %rdx\n"
    "\tshl %cl, %rsi\n"
    "\ttest $64, %cl\n"
    "\tjz 1f\n"
    "\tmov %rsi, %rdx\n"
    "\txor %esi, %esi\n"
    "1:\tmov %rsi, (%rdi)\n"
    "\tmov %rdx, 8(%rdi)\n"
    "\tret\n";

static const char shr128_code[] =
    "\nnemo.shr128:\n"
    "\tshrd %cl, %rdx, %rsi\n"
    "\tshr %cl, %rdx\n"
    "\ttest $64, %cl\n"
    "\tjz 1f\n"
    "\tmov %rdx, %rsi\n"
    "\txor %edx, %edx\n"
    "1:\tmov %rsi, (%rdi)\n"
    "\tmov %rdx, 8(%rdi)\n"
    "\tret\n";

static const char sar128_code[] =
    "\nnemo.sar128:\n"
    "\tshrd %cl, %rdx, %rsi\n"
    "\tsar %cl, %rdx\n"
    "\ttest $64, %cl\n"
    "\tjz 1f\n"
    "\tmov %rdx, %rsi\n"
    "\tsar $63, %rdx\n"
    "1:\tmov %rsi, (%rdi)\n"
    "\tmov %rdx, 8(%rdi)\n"
    "\tret\n";

/*
 * A 128-bit integer in rdi:rsi to a float64 in xmm0. rdx: bit 0 for a
 * signed integer, bit 1 for the rounding of a float32. The routine keeps
 * the top 63 bits, and sets the last of them if a bit below is 1. The x87
 * unit then rounds one time, when it stores the result.
 */
static const char itof128_code[] =
    "\nnemo.itof128:\n"
    "\txor %r8d, %r8d\n"                /* 1 if the number is negative */
    "\ttest $1, %dl\n"
    "\tjz 1f\n"
    "\ttest %rsi, %rsi\n"
    "\tjns 1f\n"
    "\tneg %rdi\n"
    "\tadc $0, %rsi\n"
    "\tneg %rsi\n"
    "\tmov $1, %r8d\n"
    /* Shift left until the top bit is 1. ecx counts the shift. */
    "1:\ttest %rsi, %rsi\n"
    "\tjnz 2f\n"
    "\tpxor %xmm0, %xmm0\n"
    "\ttest %rdi, %rdi\n"
    "\tjz 7f\n"                         /* the number is 0 */
    "\tbsr %rdi, %rcx\n"
    "\txor $63, %ecx\n"
    "\tshl %cl, %rdi\n"
    "\tmov %rdi, %rsi\n"
    "\txor %edi, %edi\n"
    "\tadd $64, %ecx\n"
    "\tjmp 3f\n"
    "2:\tbsr %rsi, %rcx\n"
    "\txor $63, %ecx\n"
    "\tshld %cl, %rdi, %rsi\n"
    "\tshl %cl, %rdi\n"
    "3:\tmov %rsi, %rax\n"
    "\tshr %rax\n"                      /* 63 bits */
    "\tand $1, %esi\n"
    "\tor %rdi, %rsi\n"
    "\tjz 4f\n"
    "\tor $1, %rax\n"                   /* a bit below was 1 */
    "4:\tsub $16, %rsp\n"
    "\tmov %rax, (%rsp)\n"
    "\tfildq (%rsp)\n"
    "\tmov $1088, %eax\n"               /* times 2 to the power 65 - ecx */
    "\tsub %ecx, %eax\n"
    "\tshl $52, %rax\n"
    "\tmov %rax, (%rsp)\n"
    "\tfmull (%rsp)\n"
    "\ttest %r8d, %r8d\n"
    "\tjz 5f\n"
    "\tfchs\n"
    "5:\ttest $2, %dl\n"
    "\tjz 6f\n"
    "\tfstps (%rsp)\n"
    "\tcvtss2sd (%rsp), %xmm0\n"
    "\tadd $16, %rsp\n"
    "\tret\n"
    "6:\tfstpl (%rsp)\n"
    "\tmovsd (%rsp), %xmm0\n"
    "\tadd $16, %rsp\n"
    "7:\tret\n";

/*
 * A float64 in xmm0 to a 128-bit integer at the address in rdi, without
 * the fraction. The value is the 53 bits of the float, shifted by its
 * exponent. A value that does not fit gives a result that is not defined.
 */
static const char ftoi128_code[] =
    "\nnemo.ftoi128:\n"
    "\tmovq %xmm0, %rax\n"
    "\tmov %rax, %r8\n"                 /* for the sign */
    "\tmov %rax, %rcx\n"
    "\tshr $52, %rcx\n"
    "\tand $0x7ff, %ecx\n"
    "\tshl $12, %rax\n"
    "\tshr $12, %rax\n"
    "\tbts $52, %rax\n"
    "\txor %esi, %esi\n"                /* the result is rsi:rax */
    "\tsub $1075, %ecx\n"
    "\tjge 1f\n"
    "\tneg %ecx\n"
    "\tcmp $53, %ecx\n"
    "\tjae 2f\n"
    "\tshr %cl, %rax\n"
    "\tjmp 3f\n"
    "1:\tshld %cl, %rax, %rsi\n"
    "\tshl %cl, %rax\n"
    "\ttest $64, %cl\n"
    "\tjz 3f\n"
    "\tmov %rax, %rsi\n"
    "2:\txor %eax, %eax\n"
    "3:\ttest %r8, %r8\n"
    "\tjns 4f\n"
    "\tneg %rax\n"
    "\tadc $0, %rsi\n"
    "\tneg %rsi\n"
    "4:\tmov %rax, (%rdi)\n"
    "\tmov %rsi, 8(%rdi)\n"
    "\tret\n";

/* The routines that the compiler supplies to the programs that call them. */
static const struct {
    const char *name, *code;
} routines[] = {
    { "nemo.pow", pow_code },
    { "nemo.mul128", mul128_code },
    { "nemo.div128", div128_code },
    { "nemo.shl128", shl128_code },
    { "nemo.shr128", shr128_code },
    { "nemo.sar128", sar128_code },
    { "nemo.itof128", itof128_code },
    { "nemo.ftoi128", ftoi128_code }
};

static FILE *out;
static int fn_id;
static long *slot_off, reg_off[16];

int x86_reg(const char *name, int len, int *size)
{
    int i, r;

    for (i = 0; i < 4; i++)
        for (r = 0; r < 16; r++)
            if ((int)strlen(names[i][r]) == len &&
                !strncmp(names[i][r], name, (size_t)len)) {
                *size = 8 >> i;
                return r;
            }
    *size = 1;
    return len == 2 && name[1] == 'h' && name[0] >= 'a' && name[0] <= 'd'
           ? 16 + name[0] - 'a' : -1;
}

const char *x86_reg_name(int id)
{
    return names[0][id];
}

static void emit(const char *fmt, ...)
{
    va_list ap;

    fputc('\t', out);
    va_start(ap, fmt);
    vfprintf(out, fmt, ap);
    va_end(ap);
    fputc('\n', out);
}

static const char *sized(int reg, int size)
{
    return names[size == 8 ? 0 : size == 4 ? 1 : size == 2 ? 2 : 3][reg];
}

/* Load a value into an integer register. A float keeps its bit pattern. */
static void load(const Val *v, int reg, int ext)
{
    const char *r = names[0][reg];
    int size = ir_size(v->type);
    long long imm = v->imm;

    switch (v->op) {
    case O_CONST:
        if (ext == ZERO && size < 8)
            imm &= (1ll << size * 8) - 1;
        emit(imm == (int)imm ? "mov $%lld, %%%s" : "movabs $%lld, %%%s", imm,
             r);
        break;
    case O_SLOT:
        emit("lea %ld(%%rbp), %%%s", -slot_off[v->imm], r);
        break;
    case O_GLOBAL:
        emit("lea %s(%%rip), %%%s", v->name, r);
        break;
    case O_REG:
        emit("lea %ld(%%rbp), %%%s", -reg_off[v->imm], r);
        break;
    default:
        if (ext == RAW || size == 8)
            emit("mov %ld(%%rbp), %%%s", -v->off, r);
        else if (ext == SIGN)
            emit("movs%cq %ld(%%rbp), %%%s", "?bw?l"[size], -v->off, r);
        else if (size == 4)
            emit("mov %ld(%%rbp), %%%s", -v->off, names[1][reg]);
        else
            emit("movz%cl %ld(%%rbp), %%%s", "?bw"[size], -v->off,
                 names[1][reg]);
    }
}

static void save(const Val *v, int reg)
{
    emit("mov %%%s, %ld(%%rbp)", names[0][reg], -v->off);
}

static char suffix(const Val *v)
{
    return v->type == T_F32 ? 's' : 'd';
}

static void fload(const Val *v, int xmm)
{
    if (v->op == O_CONST) {
        load(v, X86_RAX, RAW);
        emit("movq %%rax, %%xmm%d", xmm);
    } else {
        emit("movs%c %ld(%%rbp), %%xmm%d", suffix(v), -v->off, xmm);
    }
}

static void fsave(const Val *v, int xmm)
{
    emit("movs%c %%xmm%d, %ld(%%rbp)", suffix(v), xmm, -v->off);
}

/*
 * Where the System V convention puts each argument: a register number, 16
 * plus the number of an xmm register, or -1 minus the place on the stack.
 * Return the number of arguments on the stack.
 */
static int place_args(const int *types, int n, int *where)
{
    static const int regs[] = {
        X86_RDI, X86_RSI, X86_RDX, X86_RCX, X86_R8, X86_R9
    };
    int ints = 0, floats = 0, stack = 0, i;

    for (i = 0; i < n; i++) {
        if (types[i] >= T_F32)
            where[i] = floats < 8 ? 16 + floats++ : -1 - stack++;
        else
            where[i] = ints < 6 ? regs[ints++] : -1 - stack++;
    }
    return stack;
}

static void call(const Val *v)
{
    int n = v->nargs, i, stack;
    int *types = xalloc((size_t)(n + 1) * sizeof *types);
    int *where = xalloc((size_t)(n + 1) * sizeof *where);

    for (i = 0; i < n; i++)
        types[i] = v->args[i]->type;
    stack = place_args(types, n, where);
    if (stack & 1)                      /* keep rsp a multiple of 16 */
        emit("sub $8, %%rsp");
    for (i = n - 1; i >= 0; i--)
        if (where[i] < 0) {
            load(v->args[i], X86_RAX, RAW);
            emit("push %%rax");
        }
    for (i = 0; i < n; i++)
        if (where[i] >= 16)
            fload(v->args[i], where[i] - 16);
    for (i = 0; i < n; i++)
        if (where[i] >= 0 && where[i] < 16)
            load(v->args[i], where[i], RAW);
    if (v->a->op == O_GLOBAL) {
        emit("call %s", v->a->name);
    } else {
        load(v->a, X86_R11, RAW);
        emit("call *%%r11");
    }
    stack += stack & 1;
    if (stack)
        emit("add $%d, %%rsp", stack * 8);
    if (v->type >= T_F32)
        fsave(v, 0);
    else if (v->type)
        save(v, X86_RAX);
}

/* Operations on floats, and comparisons of floats. */
static void float_op(const Val *v)
{
    static const char *const arith[] = { "add", "sub", "mul", "div" };
    char s = suffix(v->a);

    if (v->op == O_NEG) {
        load(v->a, X86_RAX, RAW);
        emit("btc $%d, %%rax", s == 's' ? 31 : 63);     /* the sign bit */
        save(v, X86_RAX);
        return;
    }
    fload(v->a, 0);
    fload(v->b, 1);
    if (v->op <= O_SDIV) {
        emit("%ss%c %%xmm1, %%xmm0", arith[v->op - O_ADD], s);
        fsave(v, 0);
        return;
    }
    /* A comparison with a value that is not a number is false, but "!="
     * is true. The parity flag shows such a value. */
    if (v->op == O_EQ || v->op == O_NE) {
        emit("ucomis%c %%xmm1, %%xmm0", s);
        emit(v->op == O_EQ ? "sete %%al" : "setne %%al");
        emit(v->op == O_EQ ? "setnp %%cl" : "setp %%cl");
        emit(v->op == O_EQ ? "and %%cl, %%al" : "or %%cl, %%al");
    } else {
        emit("ucomis%c %%xmm0, %%xmm1", s);
        emit(v->op == O_SLT ? "seta %%al" : "setae %%al");
    }
    emit("movzbl %%al, %%eax");
    save(v, X86_RAX);
}

static void int_to_float(const Val *v)
{
    char s = suffix(v);

    load(v->a, X86_RAX, v->op == O_SITOF ? SIGN : ZERO);
    if (v->op == O_SITOF || v->a->type != T_I64) {
        emit("cvtsi2s%cq %%rax, %%xmm0", s);
    } else {
        /* The instruction reads a signed number. For a value with the
         * top bit set, convert half of the value and add it to itself.
         * The low bit stays, so that the result has the correct rounding. */
        emit("test %%rax, %%rax");
        emit("js 1f");
        emit("cvtsi2s%cq %%rax, %%xmm0", s);
        emit("jmp 2f");
        fputs("1:\n", out);
        emit("mov %%rax, %%rcx");
        emit("shr %%rax");
        emit("and $1, %%ecx");
        emit("or %%rcx, %%rax");
        emit("cvtsi2s%cq %%rax, %%xmm0", s);
        emit("adds%c %%xmm0, %%xmm0", s);
        fputs("2:\n", out);
    }
    fsave(v, 0);
}

static void float_to_int(const Val *v)
{
    fload(v->a, 0);
    if (v->a->type == T_F32)
        emit("cvtss2sd %%xmm0, %%xmm0");
    if (v->op == O_FTOSI || v->type != T_I64) {
        emit("cvttsd2si %%xmm0, %%rax");
    } else {
        /* The instruction gives a signed number. For a value of 2 to the
         * power 63 or more, convert the value minus that number and set
         * the top bit. */
        emit("movabs $0x43E0000000000000, %%rcx");
        emit("movq %%rcx, %%xmm1");
        emit("ucomisd %%xmm1, %%xmm0");
        emit("jae 1f");
        emit("cvttsd2si %%xmm0, %%rax");
        emit("jmp 2f");
        fputs("1:\n", out);
        emit("subsd %%xmm1, %%xmm0");
        emit("cvttsd2si %%xmm0, %%rax");
        emit("btc $63, %%rax");
        fputs("2:\n", out);
    }
    save(v, X86_RAX);
}

/*
 * Give the phis of block "to" their values for the jump from "from".
 * All phis change at the same time. If a phi is the source of another
 * phi, the values go through the stack.
 */
static void phi_moves(const Block *from, const Block *to)
{
    const Val *phi, *last = NULL;
    int i, direct = 1;

    for (i = 0; to->preds[i] != from; i++)
        ;
    for (phi = to->first; phi && phi->op == O_PHI; phi = phi->next) {
        if (phi->args[i]->op == O_PHI && phi->args[i]->block == to)
            direct = 0;
        last = phi;
    }
    for (phi = to->first; phi && phi->op == O_PHI; phi = phi->next) {
        load(phi->args[i], X86_RAX, RAW);
        if (direct)
            save(phi, X86_RAX);
        else
            emit("push %%rax");
    }
    for (phi = last; phi && !direct; phi = phi->prev)
        emit("popq %ld(%%rbp)", -phi->off);
}

static void jump(const Block *from, const Block *to)
{
    phi_moves(from, to);
    if (to != from->next)
        emit("jmp .L%d_%d", fn_id, to->id);
}

static void operation(const Fn *f, const Val *v)
{
    const Block *b = v->block;
    int size = ir_size(v->type), r;

    switch (v->op) {
    case O_PARAM:       /* see function() */
    case O_PHI:         /* see phi_moves() */
        break;
    case O_LOAD:
        load(v->a, X86_RAX, RAW);
        if (size < 4)
            emit("movz%cl (%%rax), %%eax", "?bw"[size]);
        else
            emit("mov (%%rax), %%%s", sized(X86_RAX, size));
        save(v, X86_RAX);
        break;
    case O_STORE:
        load(v->a, X86_RAX, RAW);
        load(v->b, X86_RCX, RAW);
        emit("mov %%%s, (%%rax)", sized(X86_RCX, ir_size(v->b->type)));
        break;
    case O_COPY:
        load(v->a, X86_RDI, RAW);
        load(v->b, X86_RSI, RAW);
        emit("mov $%lld, %%rcx", v->imm);
        emit("rep movsb");
        break;
    case O_ZERO:
        load(v->a, X86_RDI, RAW);
        emit("xor %%eax, %%eax");
        emit("mov $%lld, %%rcx", v->imm);
        emit("rep stosb");
        break;
    case O_CALL:
        call(v);
        break;
    case O_SYSCALL:
        /* shortcut: rbx and r12 to r15 keep the value of a "reg"
         * variable after the function. Save them when nemo calls C. */
        for (r = 0; r < 16; r++)
            if (f->regs >> r & 1)
                emit("mov %ld(%%rbp), %%%s", -reg_off[r], names[0][r]);
        emit("syscall");
        for (r = 0; r < 16; r++)
            if (f->regs >> r & 1)
                emit("mov %%%s, %ld(%%rbp)", names[0][r], -reg_off[r]);
        break;
    case O_SEXT:
    case O_ZEXT:
    case O_TRUNC:
        load(v->a, X86_RAX, v->op == O_SEXT ? SIGN : v->op == O_ZEXT ? ZERO
                                                                    : RAW);
        save(v, X86_RAX);
        break;
    case O_SITOF:
    case O_UITOF:
        int_to_float(v);
        break;
    case O_FTOSI:
    case O_FTOUI:
        float_to_int(v);
        break;
    case O_FTOF:
        fload(v->a, 0);
        emit(v->type == T_F64 ? "cvtss2sd %%xmm0, %%xmm0"
                              : "cvtsd2ss %%xmm0, %%xmm0");
        fsave(v, 0);
        break;
    case O_JMP:
        jump(b, v->t);
        break;
    case O_BR:
        load(v->a, X86_RAX, RAW);
        emit("test %%al, %%al");
        emit("je .L%d_%df", fn_id, b->id);
        phi_moves(b, v->t);
        emit("jmp .L%d_%d", fn_id, v->t->id);
        fprintf(out, ".L%d_%df:\n", fn_id, b->id);
        jump(b, v->f);
        break;
    case O_RET:
        if (v->a && v->a->type >= T_F32)
            fload(v->a, 0);
        else if (v->a)
            load(v->a, X86_RAX, RAW);
        emit("leave");
        emit("ret");
        break;
    default:
        if (v->a->type >= T_F32) {
            float_op(v);
            break;
        }
        load(v->a, X86_RAX, int_ops[v->op - O_ADD].ext);
        if (v->b)
            load(v->b, X86_RCX, int_ops[v->op - O_ADD].ext);
        emit("%s", int_ops[v->op - O_ADD].code);
        save(v, X86_RAX);
    }
}

static void function(const Fn *f)
{
    int *where = xalloc((size_t)(f->nparams + 1) * sizeof *where);
    long off = 0;
    Block *b;
    Val *v;
    int i;

    /* The frame: stack slots, copies of registers, then the SSA values. */
    slot_off = xalloc((size_t)(f->nslots + 1) * sizeof *slot_off);
    for (i = 0; i < f->nslots; i++) {
        off += f->slot_size[i] + f->slot_align[i] - 1;
        off -= off % f->slot_align[i];
        slot_off[i] = off;
    }
    off = (off + 7) / 8 * 8;
    for (i = 0; i < 16; i++)
        if (f->regs >> i & 1)
            reg_off[i] = off += 8;
    for (b = f->entry; b; b = b->next)
        for (v = b->first; v; v = v->next)
            if (v->type)
                v->off = off += 8;

    fprintf(out, "\n%s:\n", f->name);
    emit("push %%rbp");
    emit("mov %%rsp, %%rbp");
    if (off)
        emit("sub $%ld, %%rsp", (off + 15) / 16 * 16);
    /* A "reg" variable without a value has the value of the register. */
    for (i = 0; i < 16; i++)
        if (f->regs >> i & 1)
            emit("mov %%%s, %ld(%%rbp)", names[0][i], -reg_off[i]);
    /* Save all parameters now: the code that follows uses the registers
     * that hold them. */
    place_args(f->params, f->nparams, where);
    for (v = f->entry->first; v; v = v->next) {
        if (v->op != O_PARAM)
            continue;
        i = where[v->imm];
        if (i >= 16) {
            emit("movq %%xmm%d, %ld(%%rbp)", i - 16, -v->off);
        } else if (i >= 0) {
            save(v, i);
        } else {
            emit("mov %d(%%rbp), %%rax", 16 + 8 * (-1 - i));
            save(v, X86_RAX);
        }
    }
    for (b = f->entry; b; b = b->next) {
        fprintf(out, ".L%d_%d:\n", fn_id, b->id);
        for (v = b->first; v; v = v->next)
            operation(f, v);
    }
    fn_id++;
}

/* Does the program call the function with this symbol? */
static int calls(const char *name)
{
    const Fn *f;
    const Block *b;
    const Val *v;

    for (f = ir_fns; f; f = f->next)
        for (b = f->entry; b; b = b->next)
            for (v = b->first; v; v = v->next)
                if (v->op == O_CALL && v->a->op == O_GLOBAL &&
                    !strcmp(v->a->name, name))
                    return 1;
    return 0;
}

void x86_emit(FILE *f)
{
    const Fn *fn;
    const Data *d;
    long i;

    out = f;
    fputs(startup, out);
    for (fn = ir_fns; fn; fn = fn->next)
        function(fn);
    for (i = 0; i < (long)(sizeof routines / sizeof *routines); i++)
        if (calls(routines[i].name))
            fputs(routines[i].code, out);
    for (d = ir_data; d; d = d->next) {
        if (!d->bytes) {
            fprintf(out, "\n\t.bss\n\t.balign %d\n%s:\n\t.zero %ld\n",
                    d->align, d->name, d->size);
            continue;
        }
        fprintf(out, "\n\t.section .rodata\n%s:\n", d->name);
        for (i = 0; i < d->size; i++)
            fprintf(out, "%s%d%s", i % 16 ? ", " : "\t.byte ", d->bytes[i],
                    i % 16 == 15 || i == d->size - 1 ? "\n" : "");
    }
    fputs("\n\t.section .note.GNU-stack,\"\",@progbits\n", out);
}
