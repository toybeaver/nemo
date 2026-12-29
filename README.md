<img src="assets/icon.svg" width="64" height="64" alt="">

# nemo

Created in [T3 Code](https://t3.codes).

## Build

The build needs a C99 compiler and `make`. There are no other dependencies.

```sh
make        # build the tools into build/
make test   # run the tests
```

## Layout

- `tools/lalrgen/`: the LALR(1) parser generator that makes the parser of the
  compiler. The grammar file format is in the comment at the top of
  `lalrgen.c`.
- `tests/lalrgen/`: tests for the generator. The grammars there are test
  data and are not nemo syntax.
