#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <ctype.h>

#include "codegen.h"
#include "opcodes.h"
#include "parser.h"
#include "platform.h"
#include "bin_writer.h"
#include "srcloc.h"
#include "symtab.h"
#include "directives.h"

#if defined(__unix__) || defined(__APPLE__) || defined(__linux__)
#define MINI_ASM_POSIX_HOST 1
#include <sys/stat.h>
#include <sys/types.h>
#endif

/* A 6501 symbolic operand may be an EQU expression or a code-label
   expression. Only expressions made entirely from known EQU names may
   use zero-page addressing; labels must stay absolute in both passes,
   including forward references that are not in the symbol table yet. */
static int expression_uses_code_label(const char *expression)
{
  const char *p = expression;
  while (*p)
  {
    if (isalpha((unsigned char)*p) || *p == '_' || *p == '.')
    {
      const char *start = p++;
      while (isalnum((unsigned char)*p) || *p == '_' || *p == '.')
        p++;
      /* Do not mistake the x in a 0x hexadecimal literal for a symbol. */
      if (start > expression &&
          ((start[-1] == '0' && (start[0] == 'x' || start[0] == 'X')) ||
           start[-1] == '
      size_t length = (size_t)(p - start);
      char name[128];
      if (length >= sizeof name)
        return 1;
      memcpy(name, start, length);
      name[length] = '\\0';
      int32_t equ_value;
      if (!symtab_find_equ(name, &equ_value))
        return 1;
      continue;
    }
    p++;
  }
  return 0;
}

static void print_usage(const char *prog)
{
  fprintf(stderr, "Usage: %s [-t target] [-o output] [--base addr] <source.asm>\n", prog);
  fprintf(stderr, "       %s [-t target] -l\n\n", prog);
  fprintf(
      stderr,
      "  -t, --target <name>   output format to assemble to (default: %s)\n",
      platform_default()->name);
  fprintf(stderr,
          "  -o, --output <file>   override the assembled file's name\n");
  fprintf(stderr,
          "  -l, --list            list the instructions and directives available\n"
          "                        for the target (no source file needed)\n");
  fprintf(stderr,
          "  --base <addr>     load address of byte 0 (flat-binary targets only;\n"
          "                        decimal or 0x-hex, default 0)\n");
  fprintf(stderr, "  -h, --help            show this help\n\n");
  fprintf(stderr, "Available targets:\n");
  platform_print_targets(stderr);
}

// Derives "name" from "path/name.ext" (drops directory components and
// the final extension) so the default output name tracks the source
// file instead of always being "a.out".
static void derive_base_name(const char *source_path, char *out,
                             size_t out_size)
{
  const char *slash = strrchr(source_path, '/');
  const char *bslash = strrchr(source_path, '\\');
  const char *base = source_path;
  if (slash && slash > base)
    base = slash + 1;
  if (bslash && bslash + 1 > base)
    base = bslash + 1;

  const char *dot = strrchr(base, '.');
  size_t len = dot ? (size_t)(dot - base) : strlen(base);
  if (len >= out_size)
    len = out_size - 1;

  memcpy(out, base, len);
  out[len] = '\0';
  if (out[0] == '\0')
  {
    // Fallback for degenerate paths (e.g. "" or ".asm")
    snprintf(out, out_size, "a");
  }
}

#define MAX_INCLUDE_DEPTH 32

static int is_6501_target(void)
{
  const char *arch = opcodes_active_arch_name();
  return arch && strcmp(arch, "6501") == 0;
}

/* The 6501 has a 16-bit address bus: code labels wrap at $FFFF.
   Other targets retain the assembler's existing 32-bit address behavior. */
static int32_t resolve_label_address(uint32_t code_base, size_t offset)
{
  if (is_6501_target())
    return (int32_t)((code_base + offset) & 0xFFFFu);
  return (int32_t)(code_base + offset);
}

static int parse_include_path(const char *line, const char *code,
                              const char **path_start,
                              size_t *path_len, size_t *column)
{
  const char *p = code;
  while (*p && isspace((unsigned char)*p))
    p++;
  while (*p && !isspace((unsigned char)*p))
    p++;
  while (*p && isspace((unsigned char)*p))
    p++;

  *column = (size_t)(p - line) + 1;
  if (*p == '\0')
    return 0;

  char quote = '\0';
  if (*p == '"' || *p == '\'')
    quote = *p++;
  *path_start = p;
  if (quote)
  {
    while (*p && *p != quote)
      p++;
    if (*p != quote)
      return 0;
    *path_len = (size_t)(p - *path_start);
    p++;
  }
  else
  {
    while (*p && !isspace((unsigned char)*p))
      p++;
    *path_len = (size_t)(p - *path_start);
  }
  while (*p && isspace((unsigned char)*p))
    p++;
  return *path_len > 0 && *p == '\0';
}

static int path_is_absolute(const char *path)
{
  return path[0] == '/' || path[0] == '\\' ||
         (isalpha((unsigned char)path[0]) && path[1] == ':');
}

static char *resolve_include_path(const char *source_path,
                                  const char *include_path)
{
  if (path_is_absolute(include_path))
  {
    size_t len = strlen(include_path) + 1;
    char *resolved = malloc(len);
    if (resolved)
      memcpy(resolved, include_path, len);
    return resolved;
  }

  const char *slash = strrchr(source_path, '/');
  const char *backslash = strrchr(source_path, '\\');
  const char *separator = slash;
  if (backslash && (!separator || backslash > separator))
    separator = backslash;
  size_t directory_len = separator ? (size_t)(separator - source_path + 1) : 0;
  size_t include_len = strlen(include_path);
  char *resolved = malloc(directory_len + include_len + 1);
  if (!resolved)
    return NULL;
  memcpy(resolved, source_path, directory_len);
  memcpy(resolved + directory_len, include_path, include_len + 1);
  return resolved;
}

/* Read one complete physical source line. The assembler intentionally
   caps lines at capacity - 1 characters, but must never treat the remainder
   of an overlong line as a second instruction. The newline is consumed in
   either case so the next call always starts at the next physical line. */
static int read_source_line(FILE *src, char *line, size_t capacity,
                            int *too_long)
{
  if (!fgets(line, (int)capacity, src))
    return 0;

  *too_long = 0;
  size_t length = strlen(line);
  if (length > 0 && line[length - 1] == '\n')
    return 1;

  /* A full buffer may still contain a complete final line, or exactly
     capacity - 1 characters followed by a newline. */
  int ch = fgetc(src);
  if (ch == EOF || ch == '\n')
    return 1;

  *too_long = 1;
  while (ch != EOF && ch != '\n')
    ch = fgetc(src);
  return 1;
}

static int assemble_source(FILE *src, const char *source_path, int pass,
                           OutputBuffer *buf, uint32_t code_base,
                           size_t depth, const char **include_stack)
{
  char line[1024];
  size_t line_num = 1;
  int errors = 0;
  const char *outer_file = g_src_file; // restored when an INCLUDE returns
  g_src_file = source_path;

  int too_long = 0;
  while (read_source_line(src, line, sizeof line, &too_long))
  {
    if (too_long)
    {
      fprintf(stderr,
              "Error in %s at line %zu: source line exceeds %zu characters\n",
              g_src_file, line_num, sizeof line - 1);
      errors++;
      line_num++;
      continue;
    }

    strip_comment(line);
    if (line[0] == '\0')
    {
      line_num++;
      continue;
    }

    char label[64];
    const char *code = split_label(line, label, sizeof label, line_num);
    if (!code)
    {
      errors++;
      line_num++;
      continue;
    }

    char first_token[16] = "";
    sscanf(code, "%15s", first_token);
    int equ_line = directive_is_equ(first_token);

    if (label[0] && pass == 1 && !equ_line)
    {
      size_t prev;
      const char *prev_file;
      if (symtab_define(label, buf->size, line_num, &prev, &prev_file) != 0)
      {
        fprintf(stderr,
                "Error in %s at line %zu: label '%s' already defined in %s at line %zu\n",
                g_src_file, line_num, label, prev_file, prev);
        errors++;
      }
    }

    if (directive_is_include(first_token))
    {
      const char *include_arg;
      size_t include_len;
      size_t column;
      if (!parse_include_path(line, code, &include_arg, &include_len,
                              &column))
      {
        fprintf(stderr,
                "Error in %s at line %zu, column %zu: INCLUDE requires one path\n", g_src_file,
                line_num, column);
        errors++;
      }
      else
      {
        char *include_name = malloc(include_len + 1);
        if (!include_name)
        {
          fprintf(stderr, "Error in %s at line %zu, column %zu: out of memory\n", g_src_file,
                  line_num, column);
          errors++;
        }
        else
        {
          memcpy(include_name, include_arg, include_len);
          include_name[include_len] = '\0';
          char *resolved_path = resolve_include_path(source_path, include_name);
          free(include_name);
          if (!resolved_path)
          {
            fprintf(stderr, "Error in %s at line %zu, column %zu: out of memory\n", g_src_file,
                    line_num, column);
            errors++;
          }
          else if (depth >= MAX_INCLUDE_DEPTH)
          {
            fprintf(stderr,
                    "Error in %s at line %zu, column %zu: INCLUDE nesting exceeds %d\n", g_src_file,
                    line_num, column, MAX_INCLUDE_DEPTH);
            errors++;
            free(resolved_path);
          }
          else
          {
            int cycle = 0;
            for (size_t i = 0; i <= depth; i++)
            {
              if (strcmp(include_stack[i], resolved_path) == 0)
              {
                cycle = 1;
                break;
              }
            }
            if (cycle)
            {
              fprintf(stderr,
                      "Error in %s at line %zu, column %zu: recursive INCLUDE '%s'\n", g_src_file,
                      line_num, column, resolved_path);
              errors++;
              free(resolved_path);
            }
            else
            {
              FILE *included = fopen(resolved_path, "r");
              if (!included)
              {
                fprintf(stderr,
                        "Error in %s at line %zu, column %zu: cannot open INCLUDE '%s'\n", g_src_file,
                        line_num, column, resolved_path);
                errors++;
                free(resolved_path);
              }
              else
              {
                include_stack[depth + 1] = resolved_path;
                errors += assemble_source(included, resolved_path, pass, buf,
                                          code_base, depth + 1, include_stack);
                fclose(included);
                free(resolved_path);
              }
            }
          }
        }
      }
      line_num++;
      continue;
    }

    if (*code == '\0')
    { /* label-only line */
      line_num++;
      continue;
    }

    int derr = directive_assemble(code, label, line_num, pass, buf, code_base);
    if (derr >= 0)
    {
      errors += derr;
      line_num++;
      continue;
    }

    const OpcodeEntry *entry = parse_line(code, line_num);
    if (!entry)
    {
      errors++;
      line_num++;
      continue;
    }

    OpSize size;
    if (!parse_size_suffix(code, entry, &size, line_num))
    {
      errors++;
      line_num++;
      continue;
    }

    Operand ops[entry->operand_count];
    memset(ops, 0, sizeof ops); /* operands left out (optional forms) read as OPERAND_NONE */
    size_t op_count = extract_operands(code, ops, entry->operand_count);
    size_t min_ops = entry->operand_count;
    if (min_ops > 0 &&
        (entry->operand_types[min_ops - 1] == OPERAND_OPT_REG ||
         entry->operand_types[min_ops - 1] == OPERAND_OPT_ANY))
      min_ops--; /* trailing optional operand */

    if (op_count < min_ops || op_count > entry->operand_count)
    {
      if (min_ops == entry->operand_count)
        fprintf(stderr, "Error in %s at line %zu: expected %zu operands, got %zu\n", g_src_file,
                line_num, entry->operand_count, op_count);
      else
        fprintf(stderr, "Error in %s at line %zu: expected %zu or %zu operands, got %zu\n",
                g_src_file, line_num, min_ops, entry->operand_count, op_count);
      errors++;
      line_num++;
      continue;
    }

    /* Each operand must be the kind the opcode table asks for. */
    int ok = 1;
    for (size_t i = 0; i < op_count; i++)
    {
      if (ops[i].type == OPERAND_BAD)
      {
        fprintf(stderr,
                "Error in %s at line %zu: operand %zu '%s' is malformed (address "
                "register modes are (An), (An)+, -(An) and d(An), no spaces inside; register lists look "
                "like d0-d3/a0/a2-a4, with ascending ranges of one register kind)\n",
                g_src_file,
                line_num, i + 1, ops[i].value.label);
        ok = 0;
      }
      else if (!operand_matches(entry->operand_types[i], ops[i].type))
      {
        fprintf(stderr, "Error in %s at line %zu: operand %zu has the wrong type for %s\n", g_src_file,
                line_num, i + 1, entry->mnemonic);
        ok = 0;
      }
    }

    /* Label operands become absolute addresses. In pass 1 the label may
       not be defined yet, so a placeholder of the same size is used. */
    for (size_t i = 0; ok && i < op_count; i++)
    {
      if (ops[i].type == OPERAND_IMMEDIATE && ops[i].symbol)
      {
        if (opcodes_active_arch_name() &&
            strcmp(opcodes_active_arch_name(), "6501") == 0 &&
            expression_uses_code_label(ops[i].symbol))
          ops[i].is_label_reference = true;
        if (pass == 2)
        {
          long long value;
          if (directive_evaluate_expression(ops[i].symbol, code_base, &value) &&
              value >= INT32_MIN && value <= UINT32_MAX)
          {
            ops[i].value.imm = (int32_t)(uint32_t)value;
          }
          else
          {
            fprintf(stderr, "Error in %s at line %zu: invalid or undefined operand expression '%s'\n", g_src_file,
                    line_num, ops[i].symbol);
            ok = 0;
            break;
          }
        }
        continue;
      }
      if (ops[i].type == OPERAND_DISP)
      {
        const char *active_arch = opcodes_active_arch_name();
        bool is_6501_indirect = active_arch && strcmp(active_arch, "6501") == 0;
        bool is_z80 = active_arch && strcmp(active_arch, "z80") == 0;
        bool is_z80_indexed = is_z80 &&
                              (ops[i].value.reg == 0x24 || ops[i].value.reg == 0x25);
        bool is_z80_sp_relative = is_z80 && ops[i].value.reg == 0x26;
        int displacement_sign = (is_z80_indexed || is_z80_sp_relative) &&
                                ops[i].disp < 0 ? -1 : 1;
        if (ops[i].symbol && pass == 2)
        {
          long long value;
          if (directive_evaluate_expression(ops[i].symbol, code_base, &value) &&
              value >= INT32_MIN && value <= INT32_MAX)
            ops[i].disp = (int32_t)value * displacement_sign;
          else
          {
            if (strpbrk(ops[i].symbol, "+-*/%&|^~<>()") == NULL)
            {
              if (is_6501_indirect)
                fprintf(stderr, "Error in %s at line %zu: undefined symbol '%s'\n",
                        g_src_file, line_num, ops[i].symbol);
              else
                fprintf(stderr, "Error in %s at line %zu: undefined EQU constant '%s'\n",
                        g_src_file, line_num, ops[i].symbol);
            }
            else
              fprintf(stderr, "Error in %s at line %zu: invalid or undefined displacement expression '%s'\n",
                      g_src_file, line_num, ops[i].symbol);
            ok = 0;
            break;
          }
        }
        if ((!ops[i].symbol || pass == 2) &&
            (is_z80_indexed ? (ops[i].disp < -128 || ops[i].disp > 127) :
             is_6501_indirect ? (ops[i].disp < 0 || ops[i].disp > 65535) :
                                (ops[i].disp < -32768 || ops[i].disp > 32767)))
        {
          if (is_z80_indexed)
            fprintf(stderr, "Error in %s at line %zu: Z80 indexed displacement must fit in -128..127\n",
                    g_src_file, line_num);
          else if (is_6501_indirect)
            fprintf(stderr, "Error in %s at line %zu: 6501 indirect address must fit in 16 bits (0..65535)\n",
                    g_src_file, line_num);
          else
            fprintf(stderr, "Error in %s at line %zu: displacement %d does not fit in 16 bits (-32768..32767)\n",
                    g_src_file, line_num, ops[i].disp);
          ok = 0;
          break;
        }
        continue;
      }
      if (ops[i].type != OPERAND_LABEL)
        continue;
      int32_t addr = 0;
      const char *label_expr = ops[i].value.label;
      if (pass == 2)
      {
        /* A bare symbol is the common absolute-address form. Also allow
           arithmetic expressions rooted in labels (for example buf+1),
           using the same evaluator as EQU and data directives. */
        if (strpbrk(label_expr, "+-*/%&|^~<>()") != NULL)
        {
          long long value;
          if (!directive_evaluate_expression(label_expr, code_base, &value) ||
              value < INT32_MIN || value > UINT32_MAX)
          {
            fprintf(stderr, "Error in %s at line %zu: invalid or undefined label expression '%s'\\n",
                    g_src_file, line_num, label_expr);
            ok = 0;
            break;
          }
          addr = (int32_t)(uint32_t)value;
        }
        else
        {
          size_t off;
          if (!symtab_find(label_expr, &off))
          {
            fprintf(stderr, "Error in %s at line %zu: undefined label '%s'\\n", g_src_file,
                    line_num, label_expr);
            ok = 0;
            break;
          }
          addr = resolve_label_address(code_base, off);
        }
      }
      /* A 6501 label is always encoded as an absolute address. Keep its
         symbolic identity through code generation so pass 1 and pass 2
         choose the same instruction length, even for a forward reference
         whose address is not known yet. */
      if (opcodes_active_arch_name() &&
          strcmp(opcodes_active_arch_name(), "6501") == 0)
        ops[i].symbol = ops[i].value.label;
      ops[i].is_label_reference = true;
      ops[i].type = OPERAND_IMMEDIATE;
      ops[i].value.imm = addr;
    }

    if (!ok)
    {
      errors++;
      line_num++;
      continue;
    }

    codegen_set_context(code_base + (uint32_t)buf->size, pass == 2);
    if (emit_code(entry, ops, size, buf) != 0)
    {
      const char *why = codegen_error();
      if (why)
      {
        fprintf(stderr, "Error in %s at line %zu: %s\n", g_src_file, line_num, why);
        errors++;
        line_num++;
        continue;
      }
      fprintf(stderr,
              "Error in %s at line %zu: can't encode %s with these operands on this "
              "target (supported registers: D0-D7 and A0; LEA needs an A register; ADD/SUB/MULU/MULS/DIVU/DIVS need a D register destination)\n",
              g_src_file,
              line_num, entry->mnemonic);
      errors++;
    }

    line_num++;
  }

  g_src_file = outer_file;
  return errors;
}

static int assemble_pass(FILE *src, const char *source_path, int pass,
                         OutputBuffer *buf, uint32_t code_base)
{
  const char *include_stack[MAX_INCLUDE_DEPTH + 1];
  include_stack[0] = source_path;
  int errors = assemble_source(src, source_path, pass, buf, code_base, 0,
                               include_stack);
  printf("Pass %d complete. %d error(s) found.\n", pass, errors);
  return errors;
}

int main(int argc, char *argv[])
{
  const PlatformTarget *target = NULL;
  const char *output_override = NULL;
  const char *source_path = NULL;
  int list_only = 0;
  int have_base = 0;
  uint32_t base_override = 0;

  for (int i = 1; i < argc; i++)
  {
    if (strcmp(argv[i], "-t") == 0 || strcmp(argv[i], "--target") == 0)
    {
      if (i + 1 >= argc)
      {
        fprintf(stderr, "%s: %s requires an argument\n", argv[0], argv[i]);
        return 1;
      }
      target = platform_find(argv[++i]);
      if (!target)
      {
        fprintf(stderr, "%s: unknown target '%s'\n\n", argv[0], argv[i]);
        fprintf(stderr, "Available targets:\n");
        platform_print_targets(stderr);
        return 1;
      }
    }
    else if (strcmp(argv[i], "-o") == 0 || strcmp(argv[i], "--output") == 0)
    {
      if (i + 1 >= argc)
      {
        fprintf(stderr, "%s: %s requires an argument\n", argv[0], argv[i]);
        return 1;
      }
      output_override = argv[++i];
    }
    else if (strcmp(argv[i], "--base") == 0)
    {
      if (i + 1 >= argc)
      {
        fprintf(stderr, "%s: %s requires an argument\n", argv[0], argv[i]);
        return 1;
      }
      char *end = NULL;
      unsigned long v = strtoul(argv[++i], &end, 0);
      if (end == argv[i] || *end != '\0' || v > 0xFFFFFFFFul)
      {
        fprintf(stderr, "%s: bad --base address '%s'\n", argv[0], argv[i]);
        return 1;
      }
      base_override = (uint32_t)v;
      have_base = 1;
    }
    else if (strcmp(argv[i], "-l") == 0 || strcmp(argv[i], "--list") == 0)
    {
      list_only = 1;
    }
    else if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0)
    {
      print_usage(argv[0]);
      return 0;
    }
    else if (!source_path)
    {
      source_path = argv[i];
    }
    else
    {
      fprintf(stderr, "%s: unexpected argument '%s'\n", argv[0], argv[i]);
      print_usage(argv[0]);
      return 1;
    }
  }

  if (!source_path && !list_only)
  {
    print_usage(argv[0]);
    return 1;
  }
  if (!target)
  {
    target = platform_default();
  }

  // --base only makes sense where the file is the raw code: the executable
  // formats fix their own load address (the stubs/headers assume it).
  PlatformTarget target_copy;
  if (have_base)
  {
    if (target->write != write_bin)
    {
      fprintf(stderr, "%s: --base is only valid for the flat-binary targets (bin, bin-arm)\n",
              argv[0]);
      return 1;
    }
    if (target->code_align > 1 && (base_override % target->code_align) != 0)
    {
      fprintf(stderr, "%s: --base must be a multiple of %u for target '%s'\n",
              argv[0], (unsigned)target->code_align, target->name);
      return 1;
    }
    if (target->has_regfile && (base_override & 3u) != 0)
    {
      fprintf(stderr, "%s: --base must be 4-byte aligned (the register block is word-aligned)\n",
              argv[0]);
      return 1;
    }
    target_copy = *target;
    target_copy.code_base = base_override;
    target = &target_copy;
  }

  // Instruction encoding is CPU-specific, not just the container format,
  // so the target also drives which opcode table parsing/codegen uses.
  if (!opcodes_select_arch(target->cpu_arch))
  {
    fprintf(stderr, "%s: internal error: no opcode table for arch '%s'\n",
            argv[0], target->cpu_arch);
    return 1;
  }

  if (list_only)
  {
    opcodes_print_table(stdout);
    printf("\n");
    directive_print_list(stdout);
    printf("\nSuffix: .b/.w/.l (unsuffixed = .w). Mnemonics are case-insensitive.\n");
    printf("Memory operands: (An), (An)+ (post-increment), -(An) (pre-decrement);\n"
           "                 see each instruction's operand forms above.\n");
    return 0;
  }

  FILE *src = fopen(source_path, "r");
  if (!src)
  {
    perror("fopen");
    return 1;
  }

  OutputBuffer buf;
  buf.data = malloc(1024);
  buf.size = 0;
  buf.capacity = 1024;

  int errors = assemble_pass(src, source_path, 1, &buf, target->code_base);

  if (errors == 0)
  {
    // The TRAP dispatcher follows the code (and the writer's epilogue); like
    // the register block, its address is only known once pass 1 has sized
    // the code. 0 tells codegen the target has none.
    // (ARM pads the code to a whole number of words first, see code_align.)
    uint32_t code_len = (uint32_t)buf.size;
    if (target->code_align > 1)
      code_len = (code_len + target->code_align - 1) / target->code_align * target->code_align;
    codegen_set_dispatcher(target->dispatcher_off
                               ? target->code_base + code_len + target->dispatcher_off
                               : 0);
    if (target->has_regfile)
    {
      // Code size is final after pass 1 (pass 2 emits the same number of
      // bytes), so this is where the writer's REGFILE_SIZE bytes will sit.
      // code_base is 4-byte aligned, so rounding the absolute address up
      // matches the writers' round-up of the code-relative offset.
      uint32_t regfile = REGFILE_ALIGN_UP(target->code_base + (uint32_t)buf.size +
                                          target->code_tail);
      codegen_set_regfile(regfile);
      // printf("Register block at 0x%08X (%d bytes)\n", regfile, REGFILE_SIZE);
    }
    rewind(src);
    buf.size = 0; /* discard pass-1 output */
    errors = assemble_pass(src, source_path, 2, &buf, target->code_base);
  }

  // char line[256];
  // size_t line_num = 1;
  // int errors = 0;

  // errors =
  //     assemble_pass(src, 1, &buf); /* pass 1: measure, define labels later */

  // if (errors > 0)
  //   rewind(src);

  // buf.size = 0; /* discard pass-1 output */
  // errors = assemble_pass(src, 2, &buf);

  // while (fgets(line, sizeof(line), src))
  // {
  //   strip_comment(line);
  //   if (line[0] == '\0')
  //   {
  //     // Blank line, or a line that was only a comment -- nothing to assemble.
  //     line_num++;
  //     continue;
  //   }

  //   // Parse line → returns OpcodeEntry or NULL
  //   const OpcodeEntry *entry = parse_line(line, line_num);
  //   if (!entry)
  //   {
  //     errors++;
  //     line_num++;
  //     continue;
  //   }

  //   // Build operands (parser should fill this)
  //   Operand ops[entry->operand_count];
  //   size_t op_count = extract_operands(line, ops, entry->operand_count);

  //   // Validate operand count
  //   if (op_count != entry->operand_count)
  //   {
  //     fprintf(stderr, "Error in %s at line %zu: expected %zu operands, got %zu\n", g_src_file,
  //             line_num, entry->operand_count, op_count);
  //     errors++;
  //     line_num++;
  //     continue;
  //   }

  //   // Emit machine code
  //   emit_code(entry, ops, &buf);

  //   line_num++;
  // }

  fclose(src);

  if (errors == 0)
  {
    printf("Assembly complete. %zu bytes emitted.\n", buf.size);

    char output_name[512];
    if (output_override)
    {
      snprintf(output_name, sizeof(output_name), "%s", output_override);
    }
    else
    {
      char base[400];
      derive_base_name(source_path, base, sizeof(base));
      snprintf(output_name, sizeof(output_name), "%s%s", base,
               target->default_ext);
    }

    target->write(output_name, &buf);
    printf("Wrote %s (target: %s)\n", output_name, target->name);
    if (target->write == write_bin)
    {
      if (target->has_regfile)
      {
        // The register block is not part of the file; whoever loads the
        // binary must provide 64 zero-initialised writable bytes here.
        printf("Flat binary: byte 0 = 0x%08X; if the code uses D4-D7/A1-A7, "
               "%u zeroed bytes of RAM are needed at 0x%08X\n",
               (unsigned)target->code_base, (unsigned)REGFILE_SIZE,
               (unsigned)codegen_regfile_base());
      }
      else
      {
        printf("Flat binary: byte 0 = 0x%08X\n",
               (unsigned)target->code_base);
      }
    }

#if defined(MINI_ASM_POSIX_HOST)
    if (target->needs_exec_bit)
    {
      struct stat st;
      if (stat(output_name, &st) == 0)
      {
        mode_t mode = st.st_mode | S_IXUSR | S_IXGRP | S_IXOTH;
        if (chmod(output_name, mode) != 0)
        {
          perror("chmod");
        }
      }
    }
#endif
  }
  else
  {
    printf("Assembly failed with %d error(s).\n", errors);
  }

  // Dump hex output
  for (size_t i = 0; i < buf.size; i++)
  {
    printf("%02X ", buf.data[i]);
  }
  printf("\n");

  symtab_free();
  free(buf.data);

  return errors ? 1 : 0;
}))
        continue;
      size_t length = (size_t)(p - start);
      char name[128];
      if (length >= sizeof name)
        return 1;
      memcpy(name, start, length);
      name[length] = '\\0';
      int32_t equ_value;
      if (!symtab_find_equ(name, &equ_value))
        return 1;
      continue;
    }
    p++;
  }
  return 0;
}

static void print_usage(const char *prog)
{
  fprintf(stderr, "Usage: %s [-t target] [-o output] [--base addr] <source.asm>\n", prog);
  fprintf(stderr, "       %s [-t target] -l\n\n", prog);
  fprintf(
      stderr,
      "  -t, --target <name>   output format to assemble to (default: %s)\n",
      platform_default()->name);
  fprintf(stderr,
          "  -o, --output <file>   override the assembled file's name\n");
  fprintf(stderr,
          "  -l, --list            list the instructions and directives available\n"
          "                        for the target (no source file needed)\n");
  fprintf(stderr,
          "  --base <addr>     load address of byte 0 (flat-binary targets only;\n"
          "                        decimal or 0x-hex, default 0)\n");
  fprintf(stderr, "  -h, --help            show this help\n\n");
  fprintf(stderr, "Available targets:\n");
  platform_print_targets(stderr);
}

// Derives "name" from "path/name.ext" (drops directory components and
// the final extension) so the default output name tracks the source
// file instead of always being "a.out".
static void derive_base_name(const char *source_path, char *out,
                             size_t out_size)
{
  const char *slash = strrchr(source_path, '/');
  const char *bslash = strrchr(source_path, '\\');
  const char *base = source_path;
  if (slash && slash > base)
    base = slash + 1;
  if (bslash && bslash + 1 > base)
    base = bslash + 1;

  const char *dot = strrchr(base, '.');
  size_t len = dot ? (size_t)(dot - base) : strlen(base);
  if (len >= out_size)
    len = out_size - 1;

  memcpy(out, base, len);
  out[len] = '\0';
  if (out[0] == '\0')
  {
    // Fallback for degenerate paths (e.g. "" or ".asm")
    snprintf(out, out_size, "a");
  }
}

#define MAX_INCLUDE_DEPTH 32

static int is_6501_target(void)
{
  const char *arch = opcodes_active_arch_name();
  return arch && strcmp(arch, "6501") == 0;
}

/* The 6501 has a 16-bit address bus: code labels wrap at $FFFF.
   Other targets retain the assembler's existing 32-bit address behavior. */
static int32_t resolve_label_address(uint32_t code_base, size_t offset)
{
  if (is_6501_target())
    return (int32_t)((code_base + offset) & 0xFFFFu);
  return (int32_t)(code_base + offset);
}

static int parse_include_path(const char *line, const char *code,
                              const char **path_start,
                              size_t *path_len, size_t *column)
{
  const char *p = code;
  while (*p && isspace((unsigned char)*p))
    p++;
  while (*p && !isspace((unsigned char)*p))
    p++;
  while (*p && isspace((unsigned char)*p))
    p++;

  *column = (size_t)(p - line) + 1;
  if (*p == '\0')
    return 0;

  char quote = '\0';
  if (*p == '"' || *p == '\'')
    quote = *p++;
  *path_start = p;
  if (quote)
  {
    while (*p && *p != quote)
      p++;
    if (*p != quote)
      return 0;
    *path_len = (size_t)(p - *path_start);
    p++;
  }
  else
  {
    while (*p && !isspace((unsigned char)*p))
      p++;
    *path_len = (size_t)(p - *path_start);
  }
  while (*p && isspace((unsigned char)*p))
    p++;
  return *path_len > 0 && *p == '\0';
}

static int path_is_absolute(const char *path)
{
  return path[0] == '/' || path[0] == '\\' ||
         (isalpha((unsigned char)path[0]) && path[1] == ':');
}

static char *resolve_include_path(const char *source_path,
                                  const char *include_path)
{
  if (path_is_absolute(include_path))
  {
    size_t len = strlen(include_path) + 1;
    char *resolved = malloc(len);
    if (resolved)
      memcpy(resolved, include_path, len);
    return resolved;
  }

  const char *slash = strrchr(source_path, '/');
  const char *backslash = strrchr(source_path, '\\');
  const char *separator = slash;
  if (backslash && (!separator || backslash > separator))
    separator = backslash;
  size_t directory_len = separator ? (size_t)(separator - source_path + 1) : 0;
  size_t include_len = strlen(include_path);
  char *resolved = malloc(directory_len + include_len + 1);
  if (!resolved)
    return NULL;
  memcpy(resolved, source_path, directory_len);
  memcpy(resolved + directory_len, include_path, include_len + 1);
  return resolved;
}

/* Read one complete physical source line. The assembler intentionally
   caps lines at capacity - 1 characters, but must never treat the remainder
   of an overlong line as a second instruction. The newline is consumed in
   either case so the next call always starts at the next physical line. */
static int read_source_line(FILE *src, char *line, size_t capacity,
                            int *too_long)
{
  if (!fgets(line, (int)capacity, src))
    return 0;

  *too_long = 0;
  size_t length = strlen(line);
  if (length > 0 && line[length - 1] == '\n')
    return 1;

  /* A full buffer may still contain a complete final line, or exactly
     capacity - 1 characters followed by a newline. */
  int ch = fgetc(src);
  if (ch == EOF || ch == '\n')
    return 1;

  *too_long = 1;
  while (ch != EOF && ch != '\n')
    ch = fgetc(src);
  return 1;
}

static int assemble_source(FILE *src, const char *source_path, int pass,
                           OutputBuffer *buf, uint32_t code_base,
                           size_t depth, const char **include_stack)
{
  char line[1024];
  size_t line_num = 1;
  int errors = 0;
  const char *outer_file = g_src_file; // restored when an INCLUDE returns
  g_src_file = source_path;

  int too_long = 0;
  while (read_source_line(src, line, sizeof line, &too_long))
  {
    if (too_long)
    {
      fprintf(stderr,
              "Error in %s at line %zu: source line exceeds %zu characters\n",
              g_src_file, line_num, sizeof line - 1);
      errors++;
      line_num++;
      continue;
    }

    strip_comment(line);
    if (line[0] == '\0')
    {
      line_num++;
      continue;
    }

    char label[64];
    const char *code = split_label(line, label, sizeof label, line_num);
    if (!code)
    {
      errors++;
      line_num++;
      continue;
    }

    char first_token[16] = "";
    sscanf(code, "%15s", first_token);
    int equ_line = directive_is_equ(first_token);

    if (label[0] && pass == 1 && !equ_line)
    {
      size_t prev;
      const char *prev_file;
      if (symtab_define(label, buf->size, line_num, &prev, &prev_file) != 0)
      {
        fprintf(stderr,
                "Error in %s at line %zu: label '%s' already defined in %s at line %zu\n",
                g_src_file, line_num, label, prev_file, prev);
        errors++;
      }
    }

    if (directive_is_include(first_token))
    {
      const char *include_arg;
      size_t include_len;
      size_t column;
      if (!parse_include_path(line, code, &include_arg, &include_len,
                              &column))
      {
        fprintf(stderr,
                "Error in %s at line %zu, column %zu: INCLUDE requires one path\n", g_src_file,
                line_num, column);
        errors++;
      }
      else
      {
        char *include_name = malloc(include_len + 1);
        if (!include_name)
        {
          fprintf(stderr, "Error in %s at line %zu, column %zu: out of memory\n", g_src_file,
                  line_num, column);
          errors++;
        }
        else
        {
          memcpy(include_name, include_arg, include_len);
          include_name[include_len] = '\0';
          char *resolved_path = resolve_include_path(source_path, include_name);
          free(include_name);
          if (!resolved_path)
          {
            fprintf(stderr, "Error in %s at line %zu, column %zu: out of memory\n", g_src_file,
                    line_num, column);
            errors++;
          }
          else if (depth >= MAX_INCLUDE_DEPTH)
          {
            fprintf(stderr,
                    "Error in %s at line %zu, column %zu: INCLUDE nesting exceeds %d\n", g_src_file,
                    line_num, column, MAX_INCLUDE_DEPTH);
            errors++;
            free(resolved_path);
          }
          else
          {
            int cycle = 0;
            for (size_t i = 0; i <= depth; i++)
            {
              if (strcmp(include_stack[i], resolved_path) == 0)
              {
                cycle = 1;
                break;
              }
            }
            if (cycle)
            {
              fprintf(stderr,
                      "Error in %s at line %zu, column %zu: recursive INCLUDE '%s'\n", g_src_file,
                      line_num, column, resolved_path);
              errors++;
              free(resolved_path);
            }
            else
            {
              FILE *included = fopen(resolved_path, "r");
              if (!included)
              {
                fprintf(stderr,
                        "Error in %s at line %zu, column %zu: cannot open INCLUDE '%s'\n", g_src_file,
                        line_num, column, resolved_path);
                errors++;
                free(resolved_path);
              }
              else
              {
                include_stack[depth + 1] = resolved_path;
                errors += assemble_source(included, resolved_path, pass, buf,
                                          code_base, depth + 1, include_stack);
                fclose(included);
                free(resolved_path);
              }
            }
          }
        }
      }
      line_num++;
      continue;
    }

    if (*code == '\0')
    { /* label-only line */
      line_num++;
      continue;
    }

    int derr = directive_assemble(code, label, line_num, pass, buf, code_base);
    if (derr >= 0)
    {
      errors += derr;
      line_num++;
      continue;
    }

    const OpcodeEntry *entry = parse_line(code, line_num);
    if (!entry)
    {
      errors++;
      line_num++;
      continue;
    }

    OpSize size;
    if (!parse_size_suffix(code, entry, &size, line_num))
    {
      errors++;
      line_num++;
      continue;
    }

    Operand ops[entry->operand_count];
    memset(ops, 0, sizeof ops); /* operands left out (optional forms) read as OPERAND_NONE */
    size_t op_count = extract_operands(code, ops, entry->operand_count);
    size_t min_ops = entry->operand_count;
    if (min_ops > 0 &&
        (entry->operand_types[min_ops - 1] == OPERAND_OPT_REG ||
         entry->operand_types[min_ops - 1] == OPERAND_OPT_ANY))
      min_ops--; /* trailing optional operand */

    if (op_count < min_ops || op_count > entry->operand_count)
    {
      if (min_ops == entry->operand_count)
        fprintf(stderr, "Error in %s at line %zu: expected %zu operands, got %zu\n", g_src_file,
                line_num, entry->operand_count, op_count);
      else
        fprintf(stderr, "Error in %s at line %zu: expected %zu or %zu operands, got %zu\n",
                g_src_file, line_num, min_ops, entry->operand_count, op_count);
      errors++;
      line_num++;
      continue;
    }

    /* Each operand must be the kind the opcode table asks for. */
    int ok = 1;
    for (size_t i = 0; i < op_count; i++)
    {
      if (ops[i].type == OPERAND_BAD)
      {
        fprintf(stderr,
                "Error in %s at line %zu: operand %zu '%s' is malformed (address "
                "register modes are (An), (An)+, -(An) and d(An), no spaces inside; register lists look "
                "like d0-d3/a0/a2-a4, with ascending ranges of one register kind)\n",
                g_src_file,
                line_num, i + 1, ops[i].value.label);
        ok = 0;
      }
      else if (!operand_matches(entry->operand_types[i], ops[i].type))
      {
        fprintf(stderr, "Error in %s at line %zu: operand %zu has the wrong type for %s\n", g_src_file,
                line_num, i + 1, entry->mnemonic);
        ok = 0;
      }
    }

    /* Label operands become absolute addresses. In pass 1 the label may
       not be defined yet, so a placeholder of the same size is used. */
    for (size_t i = 0; ok && i < op_count; i++)
    {
      if (ops[i].type == OPERAND_IMMEDIATE && ops[i].symbol)
      {
        if (opcodes_active_arch_name() &&
            strcmp(opcodes_active_arch_name(), "6501") == 0 &&
            expression_uses_code_label(ops[i].symbol))
          ops[i].is_label_reference = true;
        if (pass == 2)
        {
          long long value;
          if (directive_evaluate_expression(ops[i].symbol, code_base, &value) &&
              value >= INT32_MIN && value <= UINT32_MAX)
          {
            ops[i].value.imm = (int32_t)(uint32_t)value;
          }
          else
          {
            fprintf(stderr, "Error in %s at line %zu: invalid or undefined operand expression '%s'\n", g_src_file,
                    line_num, ops[i].symbol);
            ok = 0;
            break;
          }
        }
        continue;
      }
      if (ops[i].type == OPERAND_DISP)
      {
        const char *active_arch = opcodes_active_arch_name();
        bool is_6501_indirect = active_arch && strcmp(active_arch, "6501") == 0;
        bool is_z80 = active_arch && strcmp(active_arch, "z80") == 0;
        bool is_z80_indexed = is_z80 &&
                              (ops[i].value.reg == 0x24 || ops[i].value.reg == 0x25);
        bool is_z80_sp_relative = is_z80 && ops[i].value.reg == 0x26;
        int displacement_sign = (is_z80_indexed || is_z80_sp_relative) &&
                                ops[i].disp < 0 ? -1 : 1;
        if (ops[i].symbol && pass == 2)
        {
          long long value;
          if (directive_evaluate_expression(ops[i].symbol, code_base, &value) &&
              value >= INT32_MIN && value <= INT32_MAX)
            ops[i].disp = (int32_t)value * displacement_sign;
          else
          {
            if (strpbrk(ops[i].symbol, "+-*/%&|^~<>()") == NULL)
            {
              if (is_6501_indirect)
                fprintf(stderr, "Error in %s at line %zu: undefined symbol '%s'\n",
                        g_src_file, line_num, ops[i].symbol);
              else
                fprintf(stderr, "Error in %s at line %zu: undefined EQU constant '%s'\n",
                        g_src_file, line_num, ops[i].symbol);
            }
            else
              fprintf(stderr, "Error in %s at line %zu: invalid or undefined displacement expression '%s'\n",
                      g_src_file, line_num, ops[i].symbol);
            ok = 0;
            break;
          }
        }
        if ((!ops[i].symbol || pass == 2) &&
            (is_z80_indexed ? (ops[i].disp < -128 || ops[i].disp > 127) :
             is_6501_indirect ? (ops[i].disp < 0 || ops[i].disp > 65535) :
                                (ops[i].disp < -32768 || ops[i].disp > 32767)))
        {
          if (is_z80_indexed)
            fprintf(stderr, "Error in %s at line %zu: Z80 indexed displacement must fit in -128..127\n",
                    g_src_file, line_num);
          else if (is_6501_indirect)
            fprintf(stderr, "Error in %s at line %zu: 6501 indirect address must fit in 16 bits (0..65535)\n",
                    g_src_file, line_num);
          else
            fprintf(stderr, "Error in %s at line %zu: displacement %d does not fit in 16 bits (-32768..32767)\n",
                    g_src_file, line_num, ops[i].disp);
          ok = 0;
          break;
        }
        continue;
      }
      if (ops[i].type != OPERAND_LABEL)
        continue;
      int32_t addr = 0;
      const char *label_expr = ops[i].value.label;
      if (pass == 2)
      {
        /* A bare symbol is the common absolute-address form. Also allow
           arithmetic expressions rooted in labels (for example buf+1),
           using the same evaluator as EQU and data directives. */
        if (strpbrk(label_expr, "+-*/%&|^~<>()") != NULL)
        {
          long long value;
          if (!directive_evaluate_expression(label_expr, code_base, &value) ||
              value < INT32_MIN || value > UINT32_MAX)
          {
            fprintf(stderr, "Error in %s at line %zu: invalid or undefined label expression '%s'\\n",
                    g_src_file, line_num, label_expr);
            ok = 0;
            break;
          }
          addr = (int32_t)(uint32_t)value;
        }
        else
        {
          size_t off;
          if (!symtab_find(label_expr, &off))
          {
            fprintf(stderr, "Error in %s at line %zu: undefined label '%s'\\n", g_src_file,
                    line_num, label_expr);
            ok = 0;
            break;
          }
          addr = resolve_label_address(code_base, off);
        }
      }
      /* A 6501 label is always encoded as an absolute address. Keep its
         symbolic identity through code generation so pass 1 and pass 2
         choose the same instruction length, even for a forward reference
         whose address is not known yet. */
      if (opcodes_active_arch_name() &&
          strcmp(opcodes_active_arch_name(), "6501") == 0)
        ops[i].symbol = ops[i].value.label;
      ops[i].is_label_reference = true;
      ops[i].type = OPERAND_IMMEDIATE;
      ops[i].value.imm = addr;
    }

    if (!ok)
    {
      errors++;
      line_num++;
      continue;
    }

    codegen_set_context(code_base + (uint32_t)buf->size, pass == 2);
    if (emit_code(entry, ops, size, buf) != 0)
    {
      const char *why = codegen_error();
      if (why)
      {
        fprintf(stderr, "Error in %s at line %zu: %s\n", g_src_file, line_num, why);
        errors++;
        line_num++;
        continue;
      }
      fprintf(stderr,
              "Error in %s at line %zu: can't encode %s with these operands on this "
              "target (supported registers: D0-D7 and A0; LEA needs an A register; ADD/SUB/MULU/MULS/DIVU/DIVS need a D register destination)\n",
              g_src_file,
              line_num, entry->mnemonic);
      errors++;
    }

    line_num++;
  }

  g_src_file = outer_file;
  return errors;
}

static int assemble_pass(FILE *src, const char *source_path, int pass,
                         OutputBuffer *buf, uint32_t code_base)
{
  const char *include_stack[MAX_INCLUDE_DEPTH + 1];
  include_stack[0] = source_path;
  int errors = assemble_source(src, source_path, pass, buf, code_base, 0,
                               include_stack);
  printf("Pass %d complete. %d error(s) found.\n", pass, errors);
  return errors;
}

int main(int argc, char *argv[])
{
  const PlatformTarget *target = NULL;
  const char *output_override = NULL;
  const char *source_path = NULL;
  int list_only = 0;
  int have_base = 0;
  uint32_t base_override = 0;

  for (int i = 1; i < argc; i++)
  {
    if (strcmp(argv[i], "-t") == 0 || strcmp(argv[i], "--target") == 0)
    {
      if (i + 1 >= argc)
      {
        fprintf(stderr, "%s: %s requires an argument\n", argv[0], argv[i]);
        return 1;
      }
      target = platform_find(argv[++i]);
      if (!target)
      {
        fprintf(stderr, "%s: unknown target '%s'\n\n", argv[0], argv[i]);
        fprintf(stderr, "Available targets:\n");
        platform_print_targets(stderr);
        return 1;
      }
    }
    else if (strcmp(argv[i], "-o") == 0 || strcmp(argv[i], "--output") == 0)
    {
      if (i + 1 >= argc)
      {
        fprintf(stderr, "%s: %s requires an argument\n", argv[0], argv[i]);
        return 1;
      }
      output_override = argv[++i];
    }
    else if (strcmp(argv[i], "--base") == 0)
    {
      if (i + 1 >= argc)
      {
        fprintf(stderr, "%s: %s requires an argument\n", argv[0], argv[i]);
        return 1;
      }
      char *end = NULL;
      unsigned long v = strtoul(argv[++i], &end, 0);
      if (end == argv[i] || *end != '\0' || v > 0xFFFFFFFFul)
      {
        fprintf(stderr, "%s: bad --base address '%s'\n", argv[0], argv[i]);
        return 1;
      }
      base_override = (uint32_t)v;
      have_base = 1;
    }
    else if (strcmp(argv[i], "-l") == 0 || strcmp(argv[i], "--list") == 0)
    {
      list_only = 1;
    }
    else if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0)
    {
      print_usage(argv[0]);
      return 0;
    }
    else if (!source_path)
    {
      source_path = argv[i];
    }
    else
    {
      fprintf(stderr, "%s: unexpected argument '%s'\n", argv[0], argv[i]);
      print_usage(argv[0]);
      return 1;
    }
  }

  if (!source_path && !list_only)
  {
    print_usage(argv[0]);
    return 1;
  }
  if (!target)
  {
    target = platform_default();
  }

  // --base only makes sense where the file is the raw code: the executable
  // formats fix their own load address (the stubs/headers assume it).
  PlatformTarget target_copy;
  if (have_base)
  {
    if (target->write != write_bin)
    {
      fprintf(stderr, "%s: --base is only valid for the flat-binary targets (bin, bin-arm)\n",
              argv[0]);
      return 1;
    }
    if (target->code_align > 1 && (base_override % target->code_align) != 0)
    {
      fprintf(stderr, "%s: --base must be a multiple of %u for target '%s'\n",
              argv[0], (unsigned)target->code_align, target->name);
      return 1;
    }
    if (target->has_regfile && (base_override & 3u) != 0)
    {
      fprintf(stderr, "%s: --base must be 4-byte aligned (the register block is word-aligned)\n",
              argv[0]);
      return 1;
    }
    target_copy = *target;
    target_copy.code_base = base_override;
    target = &target_copy;
  }

  // Instruction encoding is CPU-specific, not just the container format,
  // so the target also drives which opcode table parsing/codegen uses.
  if (!opcodes_select_arch(target->cpu_arch))
  {
    fprintf(stderr, "%s: internal error: no opcode table for arch '%s'\n",
            argv[0], target->cpu_arch);
    return 1;
  }

  if (list_only)
  {
    opcodes_print_table(stdout);
    printf("\n");
    directive_print_list(stdout);
    printf("\nSuffix: .b/.w/.l (unsuffixed = .w). Mnemonics are case-insensitive.\n");
    printf("Memory operands: (An), (An)+ (post-increment), -(An) (pre-decrement);\n"
           "                 see each instruction's operand forms above.\n");
    return 0;
  }

  FILE *src = fopen(source_path, "r");
  if (!src)
  {
    perror("fopen");
    return 1;
  }

  OutputBuffer buf;
  buf.data = malloc(1024);
  buf.size = 0;
  buf.capacity = 1024;

  int errors = assemble_pass(src, source_path, 1, &buf, target->code_base);

  if (errors == 0)
  {
    // The TRAP dispatcher follows the code (and the writer's epilogue); like
    // the register block, its address is only known once pass 1 has sized
    // the code. 0 tells codegen the target has none.
    // (ARM pads the code to a whole number of words first, see code_align.)
    uint32_t code_len = (uint32_t)buf.size;
    if (target->code_align > 1)
      code_len = (code_len + target->code_align - 1) / target->code_align * target->code_align;
    codegen_set_dispatcher(target->dispatcher_off
                               ? target->code_base + code_len + target->dispatcher_off
                               : 0);
    if (target->has_regfile)
    {
      // Code size is final after pass 1 (pass 2 emits the same number of
      // bytes), so this is where the writer's REGFILE_SIZE bytes will sit.
      // code_base is 4-byte aligned, so rounding the absolute address up
      // matches the writers' round-up of the code-relative offset.
      uint32_t regfile = REGFILE_ALIGN_UP(target->code_base + (uint32_t)buf.size +
                                          target->code_tail);
      codegen_set_regfile(regfile);
      // printf("Register block at 0x%08X (%d bytes)\n", regfile, REGFILE_SIZE);
    }
    rewind(src);
    buf.size = 0; /* discard pass-1 output */
    errors = assemble_pass(src, source_path, 2, &buf, target->code_base);
  }

  // char line[256];
  // size_t line_num = 1;
  // int errors = 0;

  // errors =
  //     assemble_pass(src, 1, &buf); /* pass 1: measure, define labels later */

  // if (errors > 0)
  //   rewind(src);

  // buf.size = 0; /* discard pass-1 output */
  // errors = assemble_pass(src, 2, &buf);

  // while (fgets(line, sizeof(line), src))
  // {
  //   strip_comment(line);
  //   if (line[0] == '\0')
  //   {
  //     // Blank line, or a line that was only a comment -- nothing to assemble.
  //     line_num++;
  //     continue;
  //   }

  //   // Parse line → returns OpcodeEntry or NULL
  //   const OpcodeEntry *entry = parse_line(line, line_num);
  //   if (!entry)
  //   {
  //     errors++;
  //     line_num++;
  //     continue;
  //   }

  //   // Build operands (parser should fill this)
  //   Operand ops[entry->operand_count];
  //   size_t op_count = extract_operands(line, ops, entry->operand_count);

  //   // Validate operand count
  //   if (op_count != entry->operand_count)
  //   {
  //     fprintf(stderr, "Error in %s at line %zu: expected %zu operands, got %zu\n", g_src_file,
  //             line_num, entry->operand_count, op_count);
  //     errors++;
  //     line_num++;
  //     continue;
  //   }

  //   // Emit machine code
  //   emit_code(entry, ops, &buf);

  //   line_num++;
  // }

  fclose(src);

  if (errors == 0)
  {
    printf("Assembly complete. %zu bytes emitted.\n", buf.size);

    char output_name[512];
    if (output_override)
    {
      snprintf(output_name, sizeof(output_name), "%s", output_override);
    }
    else
    {
      char base[400];
      derive_base_name(source_path, base, sizeof(base));
      snprintf(output_name, sizeof(output_name), "%s%s", base,
               target->default_ext);
    }

    target->write(output_name, &buf);
    printf("Wrote %s (target: %s)\n", output_name, target->name);
    if (target->write == write_bin)
    {
      if (target->has_regfile)
      {
        // The register block is not part of the file; whoever loads the
        // binary must provide 64 zero-initialised writable bytes here.
        printf("Flat binary: byte 0 = 0x%08X; if the code uses D4-D7/A1-A7, "
               "%u zeroed bytes of RAM are needed at 0x%08X\n",
               (unsigned)target->code_base, (unsigned)REGFILE_SIZE,
               (unsigned)codegen_regfile_base());
      }
      else
      {
        printf("Flat binary: byte 0 = 0x%08X\n",
               (unsigned)target->code_base);
      }
    }

#if defined(MINI_ASM_POSIX_HOST)
    if (target->needs_exec_bit)
    {
      struct stat st;
      if (stat(output_name, &st) == 0)
      {
        mode_t mode = st.st_mode | S_IXUSR | S_IXGRP | S_IXOTH;
        if (chmod(output_name, mode) != 0)
        {
          perror("chmod");
        }
      }
    }
#endif
  }
  else
  {
    printf("Assembly failed with %d error(s).\n", errors);
  }

  // Dump hex output
  for (size_t i = 0; i < buf.size; i++)
  {
    printf("%02X ", buf.data[i]);
  }
  printf("\n");

  symtab_free();
  free(buf.data);

  return errors ? 1 : 0;
}