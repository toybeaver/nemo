/* For fork(), execvp(), waitpid() and mkdtemp(), which C99 does not have. */
#define _POSIX_C_SOURCE 200809L

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include "ir.h"
#include "nemo.gen.h"

static char *read_file(const char *path)
{
    FILE *f = fopen(path, "rb");
    size_t n = 0, cap = 1 << 16, got;
    char *buf = malloc(cap);

    if (!f || !buf)
        return NULL;
    while ((got = fread(buf + n, 1, cap - n - 1, f)) > 0) {
        n += got;
        if (n + 1 == cap && !(buf = realloc(buf, cap *= 2)))
            return NULL;
    }
    buf[n] = '\0';
    /* A NUL in the file would end the text early without an error. */
    return ferror(f) || strlen(buf) != n ? NULL : buf;
}

static void syntax_error(void *lexer, int token, const int *expected,
                         int count)
{
    const Lexer *lx = lexer;
    char want[128] = "";
    int i;

    /* A long list of expected tokens does not help the reader. */
    for (i = 0; i < count && count <= 4; i++)
        snprintf(want + strlen(want), sizeof want - strlen(want), "%s'%s'",
                 i ? " or " : ", expected ", nemo_token_name(expected[i]));
    if (token == NEMO_TOK_EOF)
        error_at(lx, lx->tok, "unexpected end of input%s", want);
    else
        error_at(lx, lx->tok, "unexpected '%.*s'%s", (int)(lx->p - lx->tok),
                 lx->tok, want);
}

/* Run a program of the system. Return 0 if it ends without an error. */
static int run(char *const args[])
{
    int status = 0;
    pid_t pid = fork();

    if (pid == 0) {
        execvp(args[0], args);
        fprintf(stderr, "nemo: cannot run '%s'\n", args[0]);
        _exit(127);
    }
    return pid < 0 || waitpid(pid, &status, 0) < 0 || !WIFEXITED(status) ||
           WEXITSTATUS(status);
}

/*
 * Make the program "path": write the assembly to a temporary directory,
 * then run the assembler and the linker of the system on it.
 * shortcut: "as" and "ld" do the last two steps. Replace run() when the
 * compiler has its own assembler and linker.
 */
static int build(char *path)
{
    const char *tmp = getenv("TMPDIR") ? getenv("TMPDIR") : "/tmp";
    char *dir = xalloc(strlen(tmp) + 16), *text, *object;
    char *as[] = { "as", "-o", NULL, NULL, NULL };
    char *ld[] = { "ld", "-o", NULL, NULL, NULL };
    FILE *f;
    int failed;

    sprintf(dir, "%s/nemo-XXXXXX", tmp);
    text = xalloc(strlen(dir) + 8);
    object = xalloc(strlen(dir) + 8);
    if (!mkdtemp(dir)) {
        fprintf(stderr, "nemo: cannot make a directory in %s\n", tmp);
        return 2;
    }
    sprintf(text, "%s/out.s", dir);
    sprintf(object, "%s/out.o", dir);
    as[2] = ld[3] = object;
    as[3] = text;
    ld[2] = path;
    f = fopen(text, "w");
    if (f)
        x86_emit(f);
    failed = !f || ferror(f) || fclose(f);
    if (failed)
        fprintf(stderr, "nemo: cannot write %s\n", text);
    else if ((failed = run(as)) != 0)
        fprintf(stderr, "nemo: the assembler 'as' failed\n");
    else if ((failed = run(ld)) != 0)
        fprintf(stderr, "nemo: the linker 'ld' failed\n");
    remove(text);
    remove(object);
    rmdir(dir);
    return failed ? 2 : 0;
}

/* The name of the source file without its directory and without ".nemo". */
static char *program_name(const char *file)
{
    const char *base = strrchr(file, '/');
    size_t len;
    char *name;

    base = base ? base + 1 : file;
    len = strlen(base);
    if (len <= 5 || strcmp(base + len - 5, ".nemo"))
        return NULL;
    name = xalloc(len);
    memcpy(name, base, len - 5);
    return name;
}

/*
 * Each stage has an option that prints its result and stops. Without such
 * an option, the result is the program.
 */
int main(int argc, char **argv)
{
    static const char *const modes[] = {
        "--ast", "--types", "--check", "--ast-opt", "--ssa", "--ssa-opt",
        "--asm", ""
    };
    const char *mode = "";
    char *path = NULL;
    Lexer lx = {0};
    Node *root = NULL;
    int i, stage = 7;

    for (i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-o") && i + 1 < argc)
            path = argv[++i];
        else if (argv[i][0] == '-' && !*mode)
            mode = argv[i];
        else if (argv[i][0] != '-' && !lx.file)
            lx.file = argv[i];
        else
            lx.file = NULL, i = argc;
    }
    while (stage >= 0 && strcmp(mode, modes[stage]))
        stage--;
    if (!lx.file || stage < 0) {
        fputs("usage: nemo [--ast | --types | --check | --ast-opt | --ssa | "
              "--ssa-opt | --asm] [-o file] file.nemo\n", stderr);
        return 2;
    }
    if (stage == 7 && !path && !(path = program_name(lx.file))) {
        fprintf(stderr, "nemo: %s does not end in .nemo, so give the name "
                "of the program with -o\n", lx.file);
        return 2;
    }
    lx.src = lx.p = lx.tok = read_file(lx.file);
    if (!lx.src) {
        fprintf(stderr, "nemo: cannot read %s\n", lx.file);
        return 2;
    }

    if (nemo_parse(lex, syntax_error, &lx, &root))
        return 1;
    if (stage >= 1)
        check(&lx, root);
    if (stage >= 3)
        optimize(root);
    if (stage >= 4)
        lower(&lx, root);
    if (stage >= 5)
        ir_optimize();
    /* All errors in the source come before this point, so such an error
     * leaves no file. */
    if (stage == 7)
        return build(path);
    /* The tree output goes to stdout, so "-o" changes stdout. */
    if (path && !freopen(path, "w", stdout)) {
        fprintf(stderr, "nemo: cannot write %s\n", path);
        return 2;
    }
    if (stage == 0 || stage == 1 || stage == 3)
        dump(root, 0);
    else if (stage == 4 || stage == 5)
        ir_print(stdout);
    else if (stage == 6)
        x86_emit(stdout);
    if (fflush(stdout) || ferror(stdout)) {
        fprintf(stderr, "nemo: cannot write the output\n");
        return 2;
    }
    return 0;
}
