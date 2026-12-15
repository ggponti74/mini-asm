#ifndef DIRECTIVE_H
#define DIRECTIVE_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#include "codegen.h"

// True if `token` is a recognized directive name. Z80-only data and layout
// directives are recognized only when the Z80 architecture is selected.
int directive_is(const char *token);

// True if `token` is the EQU directive (case-insensitive).
int directive_is_equ(const char *token);

// True if `token` is the INCLUDE directive (case-insensitive).
int directive_is_include(const char *token);

// Evaluate an instruction-operand expression against EQU constants and labels.
int directive_evaluate_expression(const char *text, uint32_t code_base,
                                  long long *value);

// If `code` (a line with any label already removed) starts with a
// directive, processes it and returns the number of errors (0 or 1).
// `label` is the optional label from the line; EQU requires one. Returns -1
// if the line is not a directive, so the caller should use the instruction
// path.
int directive_assemble(const char *code, const char *label, size_t line_num,
                       int pass, OutputBuffer *buf, uint32_t code_base);

// Prints the directives mini-asm understands (for -l/--list).
void directive_print_list(FILE *out);

#endif // DIRECTIVE_H