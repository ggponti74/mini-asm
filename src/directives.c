#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "directives.h"
#include "srcloc.h"
#include "symtab.h"
#include "opcodes.h"

static int ci_equal(const char *a, const char *b) {
  while (*a && *b) {
    if (tolower((unsigned char)*a) != tolower((unsigned char)*b))
      return 0;
    a++;
    b++;
  }
  return *a == *b;
}

// Size in bytes of one dc.x value: 1, 2 or 4. Returns 0 if `token` is
// not a dc directive.
static size_t dc_unit(const char *token) {
  if (strlen(token) != 4)
    return 0;
  if (tolower((unsigned char)token[0]) != 'd' ||
      tolower((unsigned char)token[1]) != 'c' || token[2] != '.')
    return 0;
  switch (tolower((unsigned char)token[3])) {
  case 'b':
    return 1;
  case 'w':
    return 2;
  case 'l':
    return 4;
  default:
    return 0;
  }
}

static int is_z80(void) {
  const char *arch = opcodes_active_arch_name();
  return arch && strcmp(arch, "z80") == 0;
}
static int is_6501(void) {
  const char *arch = opcodes_active_arch_name();
  return arch && strcmp(arch, "6501") == 0;
}

static size_t z80_data_unit(const char *token) {
  if (!is_z80()) return 0;
  if (ci_equal(token, "DB") || ci_equal(token, "DEFB")) return 1;
  if (ci_equal(token, "DW") || ci_equal(token, "DEFW")) return 2;
  return 0;
}

static int z80_layout_directive(const char *token) {
  return is_z80() && (ci_equal(token, "ORG") || ci_equal(token, "DS") ||
                      ci_equal(token, "DEFS"));
}
static size_t m6501_data_unit(const char *token) {
  if (!is_6501()) return 0;
  if (ci_equal(token, "DB") || ci_equal(token, "BYTE")) return 1;
  if (ci_equal(token, "DW") || ci_equal(token, "WORD")) return 2;
  return 0;
}
static int m6501_layout_directive(const char *token) {
  return is_6501() && (ci_equal(token, "ORG") || ci_equal(token, "DS") ||
                       ci_equal(token, "RES"));
}

int directive_is_equ(const char *token) { return ci_equal(token, "EQU"); }

int directive_is_include(const char *token) { return ci_equal(token, "INCLUDE"); }

int directive_is(const char *token) {
  return directive_is_equ(token) || directive_is_include(token) ||
         dc_unit(token) != 0 || z80_data_unit(token) != 0 ||
         m6501_data_unit(token) != 0 || z80_layout_directive(token) ||
         m6501_layout_directive(token);
}

void directive_print_list(FILE *out) {
  fprintf(out, "Directives:\n");
  fprintf(out, "  EQU              define an absolute constant: NAME EQU value\n");
  fprintf(out, "  INCLUDE          assemble another source file at this location\n");
  fprintf(out, "  dc.b dc.w dc.l   define constant data (1, 2 or 4 bytes per value)\n");
  fprintf(out, "                   dc.b also takes strings: dc.b \"Hello\",13,10,0  ('...' works too;\n"
               "                   a doubled quote inside is one quote; no backslash escapes)\n");
  if (is_z80())
    fprintf(out, "  ORG addr         set the Z80 address (forward gaps are zero-filled)\n"
                 "  DB/DEFB          define bytes; DW/DEFW define little-endian words\n"
                 "  DS/DEFS n[,v]    reserve n bytes, optionally filled with byte v\n");
  if (is_6501())
    fprintf(out, "  ORG addr         set the 6501 address (forward gaps are zero-filled)\n"
                 "  DB/BYTE          define bytes; DW/WORD define little-endian words\n"
                 "  DS/RES n[,v]     reserve n bytes, optionally filled with byte v\n");
}

static int dc_error(size_t line_num, const char *fmt, const char *arg) {
  fprintf(stderr, "Error in %s at line %zu: ", g_src_file, line_num);
  fprintf(stderr, fmt, arg);
  fputc('\n', stderr);
  return 1;
}

static int equ_error(size_t line_num, const char *message) {
  fprintf(stderr, "Error in %s at line %zu: EQU %s\n", g_src_file, line_num, message);
  return 1;
}

// Parses a numeric literal: decimal (optionally signed), $hex or 0xhex.
// Returns 1 and sets *out on success, 0 if `tok` isn't a valid number.
static int parse_number(const char *tok, long long *out) {
  const char *p = tok;
  int neg = 0;
  if (*p == '-') {
    neg = 1;
    p++;
  } else if (*p == '+') {
    p++;
  }

  int base = 10;
  if (*p == '$') {
    base = 16;
    p++;
  } else if (p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) {
    base = 16;
    p += 2;
  }

  if (*p == '\0')
    return 0;
  for (const char *q = p; *q; q++) {
    if (base == 16 ? !isxdigit((unsigned char)*q) : !isdigit((unsigned char)*q))
      return 0;
  }

  errno = 0;
  long long v = strtoll(p, NULL, base);
  if (errno == ERANGE)
    return 0;
  *out = neg ? -v : v;
  return 1;
}

static int is_identifier(const char *s) {
  if (!(isalpha((unsigned char)s[0]) || s[0] == '_'))
    return 0;
  for (const char *p = s + 1; *p; p++)
    if (!(isalnum((unsigned char)*p) || *p == '_'))
      return 0;
  return 1;
}

typedef struct {
  const char *p;
  int pass;
  uint32_t code_base;
  int resolve_labels;
  int allow_unresolved;
  int error;
} ExprParser;

static void expr_space(ExprParser *e) {
  while (*e->p && isspace((unsigned char)*e->p)) e->p++;
}
static long long expr_or(ExprParser *e);

static long long expr_primary(ExprParser *e) {
  expr_space(e);
  if (*e->p == '(') {
    e->p++;
    long long v = expr_or(e);
    expr_space(e);
    if (*e->p != ')') e->error = 1;
    else e->p++;
    return v;
  }
  const char *start = e->p;
  while (isalnum((unsigned char)*e->p) || *e->p == '_' || *e->p == '// Data is laid out as on a real 68K: multi-byte values are emitted high byte
// first (big-endian), whatever the target CPU. The code generators swap
// words and longs on every memory access to match.
static void emit_value(OutputBuffer *buf, long long v, size_t unit) {
  unsigned long long u = (unsigned long long)v;
  for (size_t i = unit; i > 0; i--)
    buffer_write(buf, (uint8_t)((u >> (8 * (i - 1))) & 0xFF));
}

static int in_range(long long v, size_t unit) {
  switch (unit) {
  case 1:
    return v >= -128 && v <= 255;
  case 2:
    return v >= -32768 && v <= 65535;
  default:
    return v >= -2147483648LL && v <= 4294967295LL;
  }
}

// Copies the quoted string at *pp into the output, one byte per character,
// and leaves *pp just past the closing quote. Either ' or " opens a string,
// and the same character closes it; a doubled delimiter inside the string is
// one literal delimiter ('It''s' or "It's"). There are no backslash escapes:
// non-printing bytes such as CR/LF go in as separate numeric values
// (dc.b "Hi",13,10,0). Returns 1 on success, 0 after reporting an error.
static int emit_string(const char **pp, OutputBuffer *buf, const char *name,
                       size_t line_num) {
  const char *p = *pp;
  char delim = *p++;
  for (;;) {
    if (*p == '\0') {
      dc_error(line_num, "%s: unterminated string (missing closing quote)", name);
      return 0;
    }
    if (*p == delim) {
      if (p[1] == delim) { // doubled delimiter = one literal quote
        buffer_write(buf, (uint8_t)delim);
        p += 2;
        continue;
      }
      p++; // closing quote
      break;
    }
    buffer_write(buf, (uint8_t)*p++);
  }
  *pp = p;
  return 1;
}

static int parse_single_value(const char *p, long long *value) {
  char token[64];
  size_t n = 0;
  while (*p && isspace((unsigned char)*p)) p++;
  while (*p && *p != ',' && !isspace((unsigned char)*p)) {
    if (n + 1 >= sizeof token) return 0;
    token[n++] = *p++;
  }
  token[n] = '\0';
  while (*p && isspace((unsigned char)*p)) p++;
  if (!n || *p) return 0;
  if (parse_number(token, value)) return 1;
  if (is_identifier(token)) {
    int32_t equ;
    if (symtab_find_equ(token, &equ)) {
      *value = equ;
      return 1;
    }
  }
  return 0;
}

static int z80_layout_error(size_t line_num, const char *name,
                            const char *message) {
  fprintf(stderr, "Error in %s at line %zu: %s %s\n",
          g_src_file, line_num, name, message);
  return 1;
}

static int assemble_z80_layout(const char *name, const char *p,
                               size_t line_num, OutputBuffer *buf,
                               uint32_t code_base) {
  long long count = 0, fill = 0;
  if (ci_equal(name, "ORG")) {
    if (!parse_single_value(p, &count) || count < 0 || count > 65535)
      return z80_layout_error(line_num, name, "requires one address in 0..65535");
    uint64_t current = (uint64_t)code_base + buf->size;
    if ((uint64_t)count < current)
      return z80_layout_error(line_num, name, "cannot move the location counter backwards");
    while (current++ < (uint64_t)count) buffer_write(buf, 0);
    return 0;
  }

  while (*p && isspace((unsigned char)*p)) p++;
  const char *comma = strchr(p, ',');
  if (comma) {
    char count_token[64];
    size_t n = (size_t)(comma - p);
    if (!n || n >= sizeof count_token)
      return z80_layout_error(line_num, name, "has an invalid size");
    memcpy(count_token, p, n);
    count_token[n] = '\0';
    while (n && isspace((unsigned char)count_token[n - 1]))
      count_token[--n] = '\0';
    if (!parse_single_value(count_token, &count) ||
        !parse_single_value(comma + 1, &fill))
      return z80_layout_error(line_num, name, "requires size[,fill-byte]");
  } else if (!parse_single_value(p, &count)) {
    return z80_layout_error(line_num, name, "requires a size");
  }
  if (count < 0 || count > 65536 || fill < 0 || fill > 255)
    return z80_layout_error(line_num, name, "size/fill value is out of range");
  if ((uint64_t)code_base + buf->size + (uint64_t)count > 65536u)
    return z80_layout_error(line_num, name, "extends beyond the 16-bit address space");
  for (long long i = 0; i < count; i++) buffer_write(buf, (uint8_t)fill);
  return 0;
}

int directive_assemble(const char *code, const char *label, size_t line_num,
                       int pass, OutputBuffer *buf, uint32_t code_base) {
  const char *p = code;
  while (*p && isspace((unsigned char)*p))
    p++;
  const char *name_start = p;
  while (*p && !isspace((unsigned char)*p))
    p++;

  char name[16];
  size_t name_len = (size_t)(p - name_start);
  if (name_len >= sizeof name)
    return -1;
  memcpy(name, name_start, name_len);
  name[name_len] = '\0';

  if (directive_is_equ(name)) {
    while (*p && isspace((unsigned char)*p))
      p++;
    if (!label || !*label)
      return equ_error(line_num, "requires a label");
    if (!*p)
      return equ_error(line_num, "requires a numeric value");

    char value_token[64];
    size_t value_len = 0;
    while (*p && !isspace((unsigned char)*p) && *p != ',') {
      if (value_len < sizeof value_token - 1)
        value_token[value_len++] = *p;
      p++;
    }
    value_token[value_len] = '\0';
    while (*p && isspace((unsigned char)*p))
      p++;
    if (*p)
      return equ_error(line_num, "takes exactly one numeric value");

    const char *number_token = value_token[0] == '#' ? value_token + 1 : value_token;
    long long value;
    if (!parse_number(number_token, &value)) {
      if (!is_identifier(number_token))
        return dc_error(line_num, "invalid EQU value '%s'", value_token);
      int32_t prior_value;
      if (!symtab_find_equ(number_token, &prior_value))
        return dc_error(line_num, "undefined EQU value '%s'", number_token);
      value = prior_value;
    }
    if (value < INT32_MIN || value > INT32_MAX)
      return equ_error(line_num, "value is outside the signed 32-bit range");
    if (pass == 1) {
      size_t prev;
      const char *prev_file;
      if (symtab_define_equ(label, (int32_t)value, line_num, &prev, &prev_file) != 0) {
        fprintf(stderr,
                "Error in %s at line %zu: symbol '%s' already defined in %s at line %zu\n",
                g_src_file, line_num, label, prev_file, prev);
        return 1;
      }
    }
    return 0;
  }

  if (z80_layout_directive(name) || m6501_layout_directive(name)) {
    if (is_6501() && code_base > 65535u)
      return z80_layout_error(line_num, name, "cannot be used with a base above $FFFF");
    return assemble_z80_layout(name, p, line_num, buf, code_base);
  }

  size_t unit = dc_unit(name);
  int z80_data = 0;
  if (unit == 0) {
    unit = z80_data_unit(name);
    z80_data = unit != 0;
  }
  if (unit == 0)
    unit = m6501_data_unit(name);
  if (unit == 0)
    return -1; // not a directive

  int count = 0;
  for (;;) {
    while (*p && isspace((unsigned char)*p))
      p++;
    if (*p == '\0') {
      if (count == 0)
        return dc_error(line_num, "%s needs at least one value", name);
      return dc_error(line_num, "%s: expected a value after ','", name);
    }

    if (*p == '"' || *p == '\'') {
      // A string: one byte per character, dc.b only.
      if (unit != 1)
        return dc_error(line_num, "%s: strings are only allowed in dc.b", name);
      if (!emit_string(&p, buf, name, line_num))
        return 1;
    } else {
      // One value: everything up to a comma, whitespace or end of line.
      char tok[64];
      size_t len = 0;
      while (*p && *p != ',' && !isspace((unsigned char)*p)) {
        if (len < sizeof tok - 1)
          tok[len++] = *p;
        p++;
      }
      tok[len] = '\0';
      if (len == 0)
        return dc_error(line_num, "%s: expected a value", name);

      long long value = 0;
      if (tok[0] == '#') {
        return dc_error(line_num, "%s values don't take '#'", name);
      } else if (parse_number(tok, &value)) {
        /* literal */
      } else if (is_identifier(tok)) {
        if (pass == 2) {
          int32_t equ_value;
          if (symtab_find_equ(tok, &equ_value)) {
            value = equ_value;
          } else {
            size_t off;
            if (!symtab_find(tok, &off))
              return dc_error(line_num, "undefined label '%s'", tok);
            value = (long long)code_base + (long long)off;
            const char *arch = opcodes_active_arch_name();
            if (arch && strcmp(arch, "6501") == 0)
              value &= 0xFFFF;
          }
        }
      } else {
        return dc_error(line_num, "invalid value '%s'", tok);
      }

      if (!in_range(value, unit))
        return dc_error(line_num, "value '%s' is out of range for this size",
                        tok);

      /* Z80 DW/DEFW use the CPU's little-endian byte order. The shared
         dc.w directive deliberately retains its historical big-endian form. */
      if ((z80_data || is_6501()) && unit == 2) {
        buffer_write(buf, (uint8_t)(value & 0xFF));
        buffer_write(buf, (uint8_t)((value >> 8) & 0xFF));
      } else {
        emit_value(buf, value, unit);
      }
    }
    count++;

    while (*p && isspace((unsigned char)*p))
      p++;
    if (*p == '\0')
      return 0; // end of list
    if (*p != ',')
      return dc_error(line_num, "%s: expected ',' between values", name);
    p++; // consume the comma
  }
}
) e->p++;
  size_t n = (size_t)(e->p - start);
  if (!n || n >= 128) { e->error = 1; return 0; }
  char token[128];
  memcpy(token, start, n);
  token[n] = '\0';
  long long v;
  if (parse_number(token, &v)) return v;
  if (is_identifier(token)) {
    int32_t equ;
    size_t off;
    if (symtab_find_equ(token, &equ)) return equ;
    if (e->resolve_labels && e->pass == 2 && symtab_find(token, &off)) {
      v = (long long)e->code_base + (long long)off;
      if (is_6501()) v &= 0xFFFF;
      return v;
    }
    if (e->allow_unresolved) return 0;
  }
  e->error = 1;
  return 0;
}
static long long expr_unary(ExprParser *e) {
  expr_space(e);
  if (*e->p == '+') { e->p++; return expr_unary(e); }
  if (*e->p == '-') {
    e->p++;
    long long v = expr_unary(e);
    if (v == LLONG_MIN) e->error = 1;
    return -v;
  }
  if (*e->p == '~') { e->p++; return ~expr_unary(e); }
  return expr_primary(e);
}
static long long expr_mul(ExprParser *e) {
  long long v = expr_unary(e);
  for (;;) {
    expr_space(e);
    char op = *e->p;
    if (op != '*' && op != '/' && op != '%') return v;
    e->p++;
    long long rhs = expr_unary(e);
    if (op == '*') {
      long long result;
      if (__builtin_mul_overflow(v, rhs, &result)) e->error = 1;
      else v = result;
    } else if (!rhs || (v == LLONG_MIN && rhs == -1)) e->error = 1;
    else v = op == '/' ? v / rhs : v % rhs;
  }
}
static long long expr_add(ExprParser *e) {
  long long v = expr_mul(e);
  for (;;) {
    expr_space(e);
    char op = *e->p;
    if (op != '+' && op != '-') return v;
    e->p++;
    long long rhs = expr_mul(e), result;
    int overflow = op == '+' ? __builtin_add_overflow(v, rhs, &result)
                             : __builtin_sub_overflow(v, rhs, &result);
    if (overflow) e->error = 1;
    else v = result;
  }
}
static long long expr_shift(ExprParser *e) {
  long long v = expr_add(e);
  for (;;) {
    expr_space(e);
    int left = e->p[0] == '<' && e->p[1] == '<';
    int right = e->p[0] == '>' && e->p[1] == '>';
    if (!left && !right) return v;
    e->p += 2;
    long long n = expr_add(e);
    if (n < 0 || n > 63) e->error = 1;
    else if (left) v = (long long)((unsigned long long)v << n);
    else v >>= n;
  }
}
static long long expr_and(ExprParser *e) {
  long long v = expr_shift(e);
  for (;;) {
    expr_space(e);
    if (*e->p != '&' || e->p[1] == '&') return v;
    e->p++;
    v &= expr_shift(e);
  }
}
static long long expr_xor(ExprParser *e) {
  long long v = expr_and(e);
  for (;;) {
    expr_space(e);
    if (*e->p != '^') return v;
    e->p++;
    v ^= expr_and(e);
  }
}
static long long expr_or(ExprParser *e) {
  long long v = expr_xor(e);
  for (;;) {
    expr_space(e);
    if (*e->p != '|' || e->p[1] == '|') return v;
    e->p++;
    v |= expr_xor(e);
  }
}
static int evaluate_expression(const char *text, int pass, uint32_t base,
                               int labels, int unresolved, long long *value) {
  ExprParser e = {text, pass, base, labels, unresolved, 0};
  *value = expr_or(&e);
  expr_space(&e);
  return !e.error && *e.p == '\0';
}

// Data is laid out as on a real 68K: multi-byte values are emitted high byte
// first (big-endian), whatever the target CPU. The code generators swap
// words and longs on every memory access to match.
static void emit_value(OutputBuffer *buf, long long v, size_t unit) {
  unsigned long long u = (unsigned long long)v;
  for (size_t i = unit; i > 0; i--)
    buffer_write(buf, (uint8_t)((u >> (8 * (i - 1))) & 0xFF));
}

static int in_range(long long v, size_t unit) {
  switch (unit) {
  case 1:
    return v >= -128 && v <= 255;
  case 2:
    return v >= -32768 && v <= 65535;
  default:
    return v >= -2147483648LL && v <= 4294967295LL;
  }
}

// Copies the quoted string at *pp into the output, one byte per character,
// and leaves *pp just past the closing quote. Either ' or " opens a string,
// and the same character closes it; a doubled delimiter inside the string is
// one literal delimiter ('It''s' or "It's"). There are no backslash escapes:
// non-printing bytes such as CR/LF go in as separate numeric values
// (dc.b "Hi",13,10,0). Returns 1 on success, 0 after reporting an error.
static int emit_string(const char **pp, OutputBuffer *buf, const char *name,
                       size_t line_num) {
  const char *p = *pp;
  char delim = *p++;
  for (;;) {
    if (*p == '\0') {
      dc_error(line_num, "%s: unterminated string (missing closing quote)", name);
      return 0;
    }
    if (*p == delim) {
      if (p[1] == delim) { // doubled delimiter = one literal quote
        buffer_write(buf, (uint8_t)delim);
        p += 2;
        continue;
      }
      p++; // closing quote
      break;
    }
    buffer_write(buf, (uint8_t)*p++);
  }
  *pp = p;
  return 1;
}

static int parse_single_value(const char *p, long long *value) {
  char token[64];
  size_t n = 0;
  while (*p && isspace((unsigned char)*p)) p++;
  while (*p && *p != ',' && !isspace((unsigned char)*p)) {
    if (n + 1 >= sizeof token) return 0;
    token[n++] = *p++;
  }
  token[n] = '\0';
  while (*p && isspace((unsigned char)*p)) p++;
  if (!n || *p) return 0;
  if (parse_number(token, value)) return 1;
  if (is_identifier(token)) {
    int32_t equ;
    if (symtab_find_equ(token, &equ)) {
      *value = equ;
      return 1;
    }
  }
  return 0;
}

static int z80_layout_error(size_t line_num, const char *name,
                            const char *message) {
  fprintf(stderr, "Error in %s at line %zu: %s %s\n",
          g_src_file, line_num, name, message);
  return 1;
}

static int assemble_z80_layout(const char *name, const char *p,
                               size_t line_num, OutputBuffer *buf,
                               uint32_t code_base) {
  long long count = 0, fill = 0;
  if (ci_equal(name, "ORG")) {
    if (!parse_single_value(p, &count) || count < 0 || count > 65535)
      return z80_layout_error(line_num, name, "requires one address in 0..65535");
    uint64_t current = (uint64_t)code_base + buf->size;
    if ((uint64_t)count < current)
      return z80_layout_error(line_num, name, "cannot move the location counter backwards");
    while (current++ < (uint64_t)count) buffer_write(buf, 0);
    return 0;
  }

  while (*p && isspace((unsigned char)*p)) p++;
  const char *comma = strchr(p, ',');
  if (comma) {
    char count_token[64];
    size_t n = (size_t)(comma - p);
    if (!n || n >= sizeof count_token)
      return z80_layout_error(line_num, name, "has an invalid size");
    memcpy(count_token, p, n);
    count_token[n] = '\0';
    while (n && isspace((unsigned char)count_token[n - 1]))
      count_token[--n] = '\0';
    if (!parse_single_value(count_token, &count) ||
        !parse_single_value(comma + 1, &fill))
      return z80_layout_error(line_num, name, "requires size[,fill-byte]");
  } else if (!parse_single_value(p, &count)) {
    return z80_layout_error(line_num, name, "requires a size");
  }
  if (count < 0 || count > 65536 || fill < 0 || fill > 255)
    return z80_layout_error(line_num, name, "size/fill value is out of range");
  if ((uint64_t)code_base + buf->size + (uint64_t)count > 65536u)
    return z80_layout_error(line_num, name, "extends beyond the 16-bit address space");
  for (long long i = 0; i < count; i++) buffer_write(buf, (uint8_t)fill);
  return 0;
}

int directive_assemble(const char *code, const char *label, size_t line_num,
                       int pass, OutputBuffer *buf, uint32_t code_base) {
  const char *p = code;
  while (*p && isspace((unsigned char)*p))
    p++;
  const char *name_start = p;
  while (*p && !isspace((unsigned char)*p))
    p++;

  char name[16];
  size_t name_len = (size_t)(p - name_start);
  if (name_len >= sizeof name)
    return -1;
  memcpy(name, name_start, name_len);
  name[name_len] = '\0';

  if (directive_is_equ(name)) {
    while (*p && isspace((unsigned char)*p))
      p++;
    if (!label || !*label)
      return equ_error(line_num, "requires a label");
    if (!*p)
      return equ_error(line_num, "requires a numeric value");

    char value_token[64];
    size_t value_len = 0;
    while (*p && !isspace((unsigned char)*p) && *p != ',') {
      if (value_len < sizeof value_token - 1)
        value_token[value_len++] = *p;
      p++;
    }
    value_token[value_len] = '\0';
    while (*p && isspace((unsigned char)*p))
      p++;
    if (*p)
      return equ_error(line_num, "takes exactly one numeric value");

    const char *number_token = value_token[0] == '#' ? value_token + 1 : value_token;
    long long value;
    if (!parse_number(number_token, &value)) {
      if (!is_identifier(number_token))
        return dc_error(line_num, "invalid EQU value '%s'", value_token);
      int32_t prior_value;
      if (!symtab_find_equ(number_token, &prior_value))
        return dc_error(line_num, "undefined EQU value '%s'", number_token);
      value = prior_value;
    }
    if (value < INT32_MIN || value > INT32_MAX)
      return equ_error(line_num, "value is outside the signed 32-bit range");
    if (pass == 1) {
      size_t prev;
      const char *prev_file;
      if (symtab_define_equ(label, (int32_t)value, line_num, &prev, &prev_file) != 0) {
        fprintf(stderr,
                "Error in %s at line %zu: symbol '%s' already defined in %s at line %zu\n",
                g_src_file, line_num, label, prev_file, prev);
        return 1;
      }
    }
    return 0;
  }

  if (z80_layout_directive(name) || m6501_layout_directive(name)) {
    if (is_6501() && code_base > 65535u)
      return z80_layout_error(line_num, name, "cannot be used with a base above $FFFF");
    return assemble_z80_layout(name, p, line_num, buf, code_base);
  }

  size_t unit = dc_unit(name);
  int z80_data = 0;
  if (unit == 0) {
    unit = z80_data_unit(name);
    z80_data = unit != 0;
  }
  if (unit == 0)
    unit = m6501_data_unit(name);
  if (unit == 0)
    return -1; // not a directive

  int count = 0;
  for (;;) {
    while (*p && isspace((unsigned char)*p))
      p++;
    if (*p == '\0') {
      if (count == 0)
        return dc_error(line_num, "%s needs at least one value", name);
      return dc_error(line_num, "%s: expected a value after ','", name);
    }

    if (*p == '"' || *p == '\'') {
      // A string: one byte per character, dc.b only.
      if (unit != 1)
        return dc_error(line_num, "%s: strings are only allowed in dc.b", name);
      if (!emit_string(&p, buf, name, line_num))
        return 1;
    } else {
      // One value: everything up to a comma, whitespace or end of line.
      char tok[64];
      size_t len = 0;
      while (*p && *p != ',' && !isspace((unsigned char)*p)) {
        if (len < sizeof tok - 1)
          tok[len++] = *p;
        p++;
      }
      tok[len] = '\0';
      if (len == 0)
        return dc_error(line_num, "%s: expected a value", name);

      long long value = 0;
      if (tok[0] == '#') {
        return dc_error(line_num, "%s values don't take '#'", name);
      } else if (parse_number(tok, &value)) {
        /* literal */
      } else if (is_identifier(tok)) {
        if (pass == 2) {
          int32_t equ_value;
          if (symtab_find_equ(tok, &equ_value)) {
            value = equ_value;
          } else {
            size_t off;
            if (!symtab_find(tok, &off))
              return dc_error(line_num, "undefined label '%s'", tok);
            value = (long long)code_base + (long long)off;
            const char *arch = opcodes_active_arch_name();
            if (arch && strcmp(arch, "6501") == 0)
              value &= 0xFFFF;
          }
        }
      } else {
        return dc_error(line_num, "invalid value '%s'", tok);
      }

      if (!in_range(value, unit))
        return dc_error(line_num, "value '%s' is out of range for this size",
                        tok);

      /* Z80 DW/DEFW use the CPU's little-endian byte order. The shared
         dc.w directive deliberately retains its historical big-endian form. */
      if ((z80_data || is_6501()) && unit == 2) {
        buffer_write(buf, (uint8_t)(value & 0xFF));
        buffer_write(buf, (uint8_t)((value >> 8) & 0xFF));
      } else {
        emit_value(buf, value, unit);
      }
    }
    count++;

    while (*p && isspace((unsigned char)*p))
      p++;
    if (*p == '\0')
      return 0; // end of list
    if (*p != ',')
      return dc_error(line_num, "%s: expected ',' between values", name);
    p++; // consume the comma
  }
}
