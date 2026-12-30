<img src="assets/icon.svg" width="64" height="64" alt="">

# nemo

Created in [T3 Code](https://t3.codes).

## Build

The build needs a C99 compiler and `make`. There are no other dependencies.
The compiler is a static program.

```sh
make        # build build/lalrgen and build/nemo
make test   # run all tests (the tests also need `as` and `ld`)
```

## Use

The compiler reads one `.nemo` file and makes a static x86-64 program for
Linux. The program uses no library. The startup code (`_start`) is part of
the program.

```sh
build/nemo examples/hello.nemo            # makes ./hello
build/nemo examples/hello.nemo -o /tmp/hi # makes /tmp/hi
./hello
```

Without `-o`, the program gets the name of the source file without `.nemo`,
in the current directory.

The compiler writes assembly in GNU `as` syntax. Then it starts `as` and
`ld`, which must be in the `PATH`. These two programs are separate tools
for now. The temporary files go to `$TMPDIR`, or to `/tmp`.

One option stops the compiler after a stage and prints the result of that
stage:

| Option      | Output                                              |
|-------------|-----------------------------------------------------|
| `--ast`     | the syntax tree, no checks                          |
| `--types`   | the syntax tree with types                          |
| `--check`   | nothing, the compiler only checks the file          |
| `--ast-opt` | the syntax tree after the first optimization step   |
| `--ssa`     | the SSA form                                        |
| `--ssa-opt` | the SSA form after the second optimization step     |
| `--asm`     | the assembly. The compiler does not start `as`      |

With one of these options, the output goes to the standard output, or to
the file of `-o`.

An error in the source file goes to the standard error output as
`file:line:column: error: text`, and the exit code is 1. The compiler stops
at the first error. All other failures give the exit code 2: an incorrect
command, a file that the compiler cannot read or write, and a failure of
`as` or `ld`.

## Stages

1. `lexer.c`: the tokenizer.
2. `nemo.grammar`: the LALR(1) parser. Its actions build the syntax tree
   (`ast.c`).
3. `sema.c`: names and types.
4. `opt.c`: the first optimization step, on the syntax tree. It calculates
   constant expressions and removes code that cannot run.
5. `lower.c` and `ir.c`: the SSA form. `ir.h` describes it.
6. `ssa.c`: the second optimization step, on the SSA form. It calculates
   constants, removes operations that change nothing, and removes values and
   blocks that the program does not use.
7. `x86.c`: the x86-64 assembly, the startup code, and the routines for
   the operations that are not one instruction (`$` on floats, 128-bit
   multiplication, division, shifts and float conversions).
8. `main.c`: the command. It starts `as` and `ld` on the assembly.

## Limits

- `int128` and `uint128` work, but they are slow: the division calculates
  one bit at a time, and the compiler does not calculate 128-bit constant
  expressions.
- `$` on floats can be different from the `pow` function of C by one unit
  in the last place. The compiler does not calculate it for constants.
- The code generator keeps each value on the stack. There is no register
  allocation.
- A type cannot be larger than 2 GiB. The variables of one function cannot
  be larger than 1 GiB in total, and the same limit applies to all global
  variables together.
- The only target is Linux on x86-64.

## Layout

- `src/nemo.grammar`: the grammar of the language, with the lexical rules in
  the comment at the top.
- `src/`: the compiler.
- `examples/`: one valid program for each part of the language.
- `tests/run.sh`: the test program. The comment at the top lists the types
  of tests.
- `tests/run/`: programs with their expected output in a `.out` file. Each
  program gets `prelude.nemo` before it, which has the print functions.
- `tests/syntax/bad/`, `tests/sema/bad/` and `tests/codegen/bad/`: programs
  that the compiler must reject. The first line of each file is the expected
  error.
- `tests/syntax/ast/`, `tests/sema/ast/` and `tests/opt/ast/`: programs with
  the expected tree in a `.ast` file. After an intended change, make the
  file again with `build/nemo --ast file.nemo > file.ast` (`--types` for
  `sema`, `--ast-opt` for `opt`) and examine the difference.
- `tests/ssa/`: programs with the expected SSA form in a `.ssa` file
  (`--ssa`) and a `.opt` file (`--ssa-opt`).
- `tools/lalrgen/`: the LALR(1) parser generator that makes the parser from
  the grammar. The grammar file format is in the comment at the top of
  `lalrgen.c`.
- `tests/lalrgen/`: tests for the generator. The grammars there are test
  data and are not nemo syntax.
