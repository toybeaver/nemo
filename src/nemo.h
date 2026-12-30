#ifndef NEMO_H
#define NEMO_H

#include <stddef.h>

/* A name that starts with '=' means that the AST dump also shows the text. */
#define NODE_KINDS(X) \
    X(TOKEN, "token") X(NONE, "none") X(LIST, "list") X(BLOCK, "block") \
    /* These five have the same order as the first five tokens. */ \
    X(IDENT, "=ident") X(INT, "=int") X(FLOAT, "=float") X(CHAR, "=char") \
    X(STRING, "=string") \
    X(BOOL, "=bool") X(NULL, "null") \
    X(FUN, "=fun") X(PARAM, "=param") X(STRUCT, "=struct") \
    X(UNION, "=union") X(FIELD, "=field") X(TYPEDEF, "=typedef") \
    X(TYPE_NAME, "=type") X(TYPE_PTR, "ptr-type") \
    X(TYPE_SLICE, "slice-type") X(TYPE_ARRAY, "array-type") \
    X(TYPE_TUPLE, "tuple-type") X(TYPE_FUN, "fun-type") \
    X(VAR, "var") X(MOD, "=mod") X(DECL_PTR, "ptr-decl") \
    X(IF, "if") X(WHILE, "while") X(FOR_RANGE, "for-range") \
    X(FOR_EACH, "for-each") X(LOOP, "loop") X(BREAK, "break") \
    X(CONTINUE, "continue") X(RETURN, "return") X(SYSCALL, "syscall") \
    X(ASSIGN, "=assign") X(BINARY, "=binary") X(UNARY, "=unary") \
    X(MEMBER, "=member") X(MEMBER_ADDR, "=member-addr") X(CAST, "cast") \
    X(CALL, "call") X(INDEX, "index") X(SLICE, "slice") \
    X(TUPLE, "tuple") X(ARRAY, "array") X(FILL, "fill") \
    X(SPREAD, "spread") X(STRUCT_LIT, "struct-lit") \
    X(FIELD_INIT, "=field-init") X(CONST, "const")

enum {
#define X(name, text) N_##name,
    NODE_KINDS(X)
#undef X
    N_COUNT
};

typedef struct Type Type;
typedef struct Sym Sym;

typedef struct Node {
    int kind;
    const char *text;   /* points into the source text */
    int len;
    struct Node *child, *last, *next;
    Type *type;         /* set by check(): expressions, fields, parameters */
    Sym *sym;           /* set by check(): the declaration of a name */
    long long value;    /* N_CONST: the value. N_FIELD: the offset */
} Node;

enum {
    TY_VOID, TY_BOOL, TY_CHAR, TY_INT, TY_FLOAT, TY_PTR, TY_SLICE, TY_FUN,
    TY_ARRAY, TY_TUPLE, TY_STRUCT, TY_UNION,
    /* Types of literals before the context gives them a type. */
    TY_NULL, TY_INT_LIT, TY_FLOAT_LIT
};

struct Type {
    int kind;
    int size;           /* bytes, for TY_BOOL, TY_CHAR, TY_INT, TY_FLOAT */
    int is_signed;
    int state;          /* struct, union: 0 new, 1 in work, 2 complete */
    long len;           /* array length */
    Type *elem;         /* pointer, slice, array: element. fun: result */
    Type **items;       /* tuple members, fun parameters */
    int nitems;
    Node *decl;         /* struct, union: the declaration with the fields.
                           array, tuple: where the program writes the type */
};

enum { SYM_VAR, SYM_FUN, SYM_TYPE };

struct Sym {
    Node *node;         /* the node that has the name as its text */
    int kind;
    int state;          /* type alias: 1 while its type is in work */
    int is_const, is_volatile;
    int addressed;      /* the program uses "&" on the variable */
    int builtin;        /* a function that the compiler supplies */
    int reg;            /* x86_reg() of a "reg" variable, or -1 */
    Type *type;
    Sym *next;
    int var;            /* lower(): the SSA variable, if addr is not set */
    struct Val *addr;   /* lower(): the address of the variable or function */
};

typedef struct {
    const char *file, *src;
    const char *p;      /* next character to read */
    const char *tok;    /* start of the last token */
    int after_dot;
} Lexer;

#define END ((Node *)0)

void *xalloc(size_t size);       /* memory that is all 0 */
/* Make room for one more item in an array that has count items. */
void *xgrow(void *array, int count, size_t size);

Node *node(int kind, const char *text, int len);
Node *add(Node *list, Node *item);
Node *push_front(Node *list, Node *item);
Node *mk(Node *n, int kind, ...);   /* set kind, add children until END */
Node *at(Node *n, const Node *tok);  /* give n the source position of tok */
/* The name in a "var" node, which is after the "*" of a pointer. */
Node *var_name(const Node *n);
void dump(const Node *n, int depth);

/* Check names and types. Print the first error and exit if there is one. */
void check(const Lexer *lx, Node *root);
const char *type_name(const Type *t);
/* The code generator uses 32-bit offsets. A type is not larger than this. */
#define MAX_SIZE 0x7fffffffL
long size_of(Type *t, int *align);
long tuple_offset(Type *t, int index);
Node *find_field(Type *t, const Node *name);
/* The low 64 bits of an integer literal. The other bits go to *high. If
 * high is NULL, a literal with more than 64 bits is an error. */
unsigned long long int_value(const Node *n, unsigned long long *high);

/* Replace constant expressions with their value and remove dead code. */
void optimize(Node *root);
/* The value of a constant in the form that the SSA uses, see ir.h. */
int const_value(const Node *n, long long *value);

int lex(void *lexer, Node **value);
/* Decode the character or escape at p to UTF-8. Return the byte count. */
int decode_char(const char *p, const char **end, unsigned char *out);
void error_at(const Lexer *lx, const char *at, const char *fmt, ...);

/* The registers of x86-64, numbered in this order. */
enum {
    X86_RAX, X86_RBX, X86_RCX, X86_RDX, X86_RSI, X86_RDI, X86_RBP, X86_RSP,
    X86_R8, X86_R9, X86_R10, X86_R11
};
/*
 * The number of a register and its size in bytes, or -1 if the name is not
 * a register. The number of "ah", "bh", "ch" and "dh" is 16 plus the number
 * of the full register.
 */
int x86_reg(const char *name, int len, int *size);

#endif
