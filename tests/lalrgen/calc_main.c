/* Test driver for the parser that lalrgen makes from calc.grammar. */
#include <ctype.h>
#include <stdio.h>
#include <string.h>

#include "calc.gen.h"

static int lex(void *user, long *value)
{
    const char **p = user;
    const char *ops = "+-*/();", *op;

    while (**p == ' ')
        ++*p;
    if (**p == '\0')
        return CALC_TOK_EOF;
    if (isdigit((unsigned char)**p)) {
        *value = 0;
        while (isdigit((unsigned char)**p))
            *value = *value * 10 + (*(*p)++ - '0');
        return CALC_TOK_NUM;
    }
    op = strchr(ops, **p);
    if (!op) {
        printf("bad character '%c'\n", **p);
        return -1;
    }
    ++*p;
    return CALC_TOK_PLUS + (int)(op - ops);
}

static void on_error(void *user, int token, const int *expected, int count)
{
    int i;

    (void)user;
    printf("syntax error: unexpected %s, expected", calc_token_name(token));
    for (i = 0; i < count; i++)
        printf("%s %s", i ? "," : "", calc_token_name(expected[i]));
    printf("\n");
}

int main(int argc, char **argv)
{
    const char *p = argc > 1 ? argv[1] : "";
    long result = 0;
    int status = calc_parse(lex, on_error, &p, &result);

    if (status == 0)
        printf("%ld\n", result);
    return status;
}
