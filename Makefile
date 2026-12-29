CC ?= cc
CFLAGS ?= -std=c99 -Wall -Wextra -pedantic -O2
BUILD ?= build

.PHONY: all test clean

all: $(BUILD)/lalrgen

$(BUILD)/lalrgen: tools/lalrgen/lalrgen.c
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) -o $@ $<

test: $(BUILD)/lalrgen
	CC="$(CC)" CFLAGS="$(CFLAGS)" sh tests/lalrgen/run.sh $(BUILD)/lalrgen $(BUILD)/tests

clean:
	rm -rf $(BUILD)
