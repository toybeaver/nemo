CC ?= cc
CFLAGS ?= -std=c99 -Wall -Wextra -pedantic -O2
BUILD ?= build

.PHONY: all test clean

all: $(BUILD)/lalrgen $(BUILD)/nemo

$(BUILD)/lalrgen: tools/lalrgen/lalrgen.c
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) -o $@ $<

$(BUILD)/nemo.gen.c: src/nemo.grammar $(BUILD)/lalrgen
	$(BUILD)/lalrgen -o $@ -H $(BUILD)/nemo.gen.h -r $(BUILD)/nemo.report $<

$(BUILD)/nemo: $(wildcard src/*.c src/*.h) $(BUILD)/nemo.gen.c
	$(CC) $(CFLAGS) -static -Isrc -I$(BUILD) -o $@ src/*.c $(BUILD)/nemo.gen.c

test: all
	CC="$(CC)" CFLAGS="$(CFLAGS)" sh tests/lalrgen/run.sh $(BUILD)/lalrgen $(BUILD)/tests
	sh tests/run.sh $(BUILD)/nemo $(BUILD)/tests/nemo

clean:
	rm -rf $(BUILD)
