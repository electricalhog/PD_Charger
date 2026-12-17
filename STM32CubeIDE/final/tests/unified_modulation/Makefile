# Host build of the unified modulation law test (no HAL, no target toolchain).
#   make -C STM32CubeIDE/final/tests/unified_modulation
CC     ?= cc
CFLAGS ?= -std=c11 -O1 -g -Wall -Wextra -Werror -Wno-unused-parameter
SRC    := ../../Core/Src/unified_modulation.c test_unified_modulation.c
OUT    := build/test_unified_modulation

.PHONY: test clean
test: $(OUT)
	./$(OUT)

$(OUT): $(SRC) ../../Core/Inc/unified_modulation.h
	mkdir -p build
	$(CC) $(CFLAGS) -I../../Core/Inc $(SRC) -lm -o $@

clean:
	rm -rf build
