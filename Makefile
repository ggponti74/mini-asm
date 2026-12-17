# Compiler and flags
CC = gcc   # or cl.exe for MSVC

# Target platform selection now happens at runtime (mini-asm -t <target>),
# not at build time, so a single binary bundles every output writer.
# See src/platform.c for the list of available -t targets.
CFLAGS = -Wall -Wextra -I./src

# Source and output
SRC = $(wildcard src/*.c)
ifeq ($(OS),Windows_NT)
	CFLAGS += -D__USE_MINGW_ANSI_STDIO=1
    OUT = mini-asm.exe
else
    OUT = mini-asm
endif

# Default target
all: $(OUT)

$(OUT): $(SRC)
	$(CC) $(CFLAGS) -o $@ $^

clean:
	rm -f $(OUT)*

# Regression tests (native ELF runtime tests are skipped on Windows): see tests/run.sh
test: $(OUT)
	sh tests/run.sh ./$(OUT)
	sh tests/6501_invalid_mode_matrix.sh ./$(OUT)
	sh tests/z80_alu_matrix.sh ./$(OUT)
	sh tests/z80_long_symbol_operands.sh ./$(OUT)
	sh tests/z80_misc_matrix.sh ./$(OUT)
	sh tests/z80_operand_arity.sh ./$(OUT)
	sh tests/z80_directives.sh ./$(OUT)
	sh tests/source_line_length.sh ./$(OUT)
	sh tests/6501_long_symbol_operands.sh ./$(OUT)
	sh tests/6501_directives.sh ./$(OUT)
	sh tests/assembler_expressions.sh ./$(OUT)
	sh tests/cmpm_forms.sh ./$(OUT)
	sh tests/movem_forms.sh ./$(OUT)
	sh tests/movea_alias.sh ./$(OUT)
	sh tests/movep_forms.sh ./$(OUT)
	sh tests/tas_forms.sh ./$(OUT)

.PHONY: all clean test
	
