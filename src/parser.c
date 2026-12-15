#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "directives.h"
#include "opcodes.h"
#include "parser.h"
#include "srcloc.h"

static int parse_register(const char *s, int *reg);
static int parse_reglist(const char *tok, int32_t *mask);
static int parse_immediate(const char *token, int32_t *value, const char **symbol);
static char *copy_string(const char *s);

static int is_z80_arch(void)
{
  const char *arch = opcodes_active_arch_name();
  return arch && strcmp(arch, "z80") == 0;
}

static int is_6501_arch(void)
{
  const char *arch = opcodes_active_arch_name();
  return arch && strcmp(arch, "6501") == 0;
}

static int parse_6501_register(const char *s, int *reg)
{
  if (!s || !*s)
    return 0;
  if (strcasecmp(s, "A") == 0) { *reg = 0; return 1; }
  if (strcasecmp(s, "X") == 0) { *reg = 1; return 1; }
  if (strcasecmp(s, "Y") == 0) { *reg = 2; return 1; }
  return 0;
}

static int parse_6501_indirect(const char *token, Operand *op)
{
  if (!token || !*token || token[0] != '(')
    return 0;

  /* Leave room for the maximum supported symbol plus ,X syntax. */
  char inner[128];
  size_t len = strlen(token);
  int outside_y = len > 3 && token[len - 2] == ',' &&
                  (tolower((unsigned char)token[len - 1]) == 'y');
  size_t wrapped_len = outside_y ? len - 2 : len;
  if (wrapped_len < 2 || token[wrapped_len - 1] != ')' ||
      wrapped_len >= sizeof(inner))
    return 0;
  memcpy(inner, token + 1, wrapped_len - 2);
  inner[wrapped_len - 2] = '\0';

  char *comma = strrchr(inner, ',');
  if (comma)
  {
    if (outside_y)
      return 0;
    *comma = '\0';
    int reg = -1;
    char *suffix = comma + 1;
    if (strcasecmp(suffix, "X") == 0)
      reg = 1;
    if (reg >= 0)
    {
      int32_t value = 0;
      const char *symbol = NULL;
      if (parse_immediate(inner, &value, &symbol) ||
          (symbol = copy_string(inner)) != NULL)
      {
        op->type = OPERAND_DISP;
        op->disp = value;
        op->symbol = symbol;
        op->value.reg = reg;
        op->is_immediate_prefix = false;
        return 1;
      }
    }
    return 0;
  }

  int32_t value = 0;
  const char *symbol = NULL;
  if (parse_immediate(inner, &value, &symbol) ||
      (symbol = copy_string(inner)) != NULL)
  {
    if (outside_y)
    {
      op->type = OPERAND_DISP;
      op->disp = value;
      op->value.reg = 2;
      op->symbol = symbol;
      op->is_indirect = false;
    }
    else
    {
      op->type = OPERAND_IMMEDIATE;
      op->value.imm = value;
      op->symbol = symbol;
      op->is_immediate_prefix = false;
      op->is_indirect = true;
    }
    return 1;
  }
  return 0;
}

static int parse_z80_number(const char *token, int32_t *value, const char **symbol)
{
  if (!token || !*token)
    return 0;
  if (parse_immediate(token, value, symbol))
    return 1;
  if (strpbrk(token, "+-*/%&|^~<>()") &&
      (isalpha((unsigned char)token[0]) || token[0] == '_' ||
       token[0] == '

static int parse_z80_register(const char *s, int *reg)
{
  static const struct { const char *name; int code; } regs[] = {
      {"B", 0}, {"C", 1}, {"D", 2}, {"E", 3}, {"H", 4}, {"L", 5}, {"A", 7},
      {"F", 6}, {"AF", 0x10}, {"BC", 0x11}, {"DE", 0x12}, {"HL", 0x13},
      {"SP", 0x14}, {"I", 0x15}, {"R", 0x16}, {"AF\'", 0x1D},
      {"IX", 0x17}, {"IY", 0x18},
  };
  if (!s || !*s)
    return 0;
  for (size_t i = 0; i < sizeof(regs) / sizeof(regs[0]); i++)
  {
    size_t len = strlen(regs[i].name);
    if (strlen(s) != len)
      continue;
    if (strcasecmp(s, regs[i].name) == 0)
    {
      *reg = regs[i].code;
      return 1;
    }
  }
  return 0;
}


static int parse_z80_condition(const char *s, int *condition)
{
  static const struct { const char *name; int code; } conditions[] = {
      {"NZ", 0x30}, {"Z", 0x31}, {"NC", 0x32}, {"C", 0x33},
      {"PO", 0x34}, {"PE", 0x35}, {"P", 0x36}, {"M", 0x37}
  };
  for (size_t i = 0; i < sizeof(conditions) / sizeof(conditions[0]); i++)
    if (strcasecmp(s, conditions[i].name) == 0)
    {
      *condition = conditions[i].code;
      return 1;
    }
  return 0;
}

static int parse_z80_memory(const char *token, Operand *op)
{
  size_t len = strlen(token);
  if (len < 3 || token[0] != '(' || token[len - 1] != ')')
    return 0;

  char inner[128];
  size_t n = len - 2;
  if (n >= sizeof(inner))
    return 0;
  memcpy(inner, token + 1, n);
  inner[n] = '\0';

  /* IX/IY indexed memory: (IX), (IX+disp), (IX-disp), and IY equivalents.
     Keep the index-register identity in value.reg; main.c resolves symbolic
     EQU displacements in pass 2. */
  if (toupper((unsigned char)inner[0]) == 'I' &&
      (toupper((unsigned char)inner[1]) == 'X' ||
       toupper((unsigned char)inner[1]) == 'Y'))
  {
    int index_reg = toupper((unsigned char)inner[1]) == 'X' ? 0x24 : 0x25;
    const char *tail = inner + 2;
    int sign = 1;
    if (*tail == '+' || *tail == '-')
    {
      if (*tail == '-') sign = -1;
      tail++;
      if (!*tail) return 0;
    }
    else if (*tail)
      return 0;

    int32_t disp = 0;
    const char *symbol = NULL;
    if (*tail && !parse_z80_number(tail, &disp, &symbol))
      return 0;
    op->type = OPERAND_DISP;
    op->disp = symbol ? sign : disp * sign;
    op->value.reg = index_reg;
    op->symbol = symbol ? copy_string(symbol) : NULL;
    op->is_indirect = true;
    return 1;
  }

  if (strcasecmp(inner, "SP") == 0)
  {
    op->type = OPERAND_REGISTER;
    op->value.reg = 0x26;
    op->is_indirect = true;
    return 1;
  }
  if (strcasecmp(inner, "HL") == 0)
  {
    op->type = OPERAND_REGISTER;
    op->value.reg = 0x20;
    op->is_indirect = true;
    return 1;
  }
  if (strcasecmp(inner, "BC") == 0)
  {
    op->type = OPERAND_REGISTER;
    op->value.reg = 0x21;
    op->is_indirect = true;
    return 1;
  }
  if (strcasecmp(inner, "DE") == 0)
  {
    op->type = OPERAND_REGISTER;
    op->value.reg = 0x22;
    op->is_indirect = true;
    return 1;
  }
  if (strcasecmp(inner, "C") == 0)
  {
    op->type = OPERAND_REGISTER;
    op->value.reg = 0x23;
    op->is_indirect = true;
    return 1;
  }

  int32_t imm = 0;
  const char *symbol = NULL;
  if (parse_z80_number(inner, &imm, &symbol))
  {
    op->type = OPERAND_IMMEDIATE;
    op->value.imm = imm;
    op->symbol = symbol ? copy_string(symbol) : NULL;
    op->is_indirect = true;
    return 1;
  }
  if (isalpha((unsigned char)inner[0]) || inner[0] == '_')
  {
    for (const char *p = inner + 1; *p; p++)
      if (!(isalnum((unsigned char)*p) || *p == '_'))
        return 0;
    op->type = OPERAND_IMMEDIATE;
    op->value.imm = 0;
    op->symbol = copy_string(inner);
    op->is_indirect = true;
    return 1;
  }
  return 0;
}

// malloc-based copy (strdup isn't standard C).
static char *copy_string(const char *s) {
  size_t n = strlen(s) + 1;
  char *p = malloc(n);
  if (p)
    memcpy(p, s, n);
  return p;
}

static int parse_immediate(const char *token, int32_t *value,
                           const char **symbol) {
  const char *p = token;
  int negative = 0;
  *symbol = NULL;
  if (*p == '-' || *p == '+') {
    negative = *p == '-';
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
  if (!*p) return 0;

  int numeric = 1;
  for (const char *q = p; *q; q++)
    if (base == 16 ? !isxdigit((unsigned char)*q) : !isdigit((unsigned char)*q))
      numeric = 0;
  if (!numeric) {
    if (negative || !(isalpha((unsigned char)token[0]) || token[0] == '_'))
      return 0;
    for (const char *q = token + 1; *q; q++)
      if (!(isalnum((unsigned char)*q) || *q == '_'))
        return 0;
    *symbol = copy_string(token);
    return *symbol != NULL;
  }

  errno = 0;
  long long parsed = strtoll(p, NULL, base);
  if (errno == ERANGE) return 0;
  if (negative) parsed = -parsed;
  if (parsed < INT32_MIN || parsed > (long long)UINT32_MAX) return 0;
  *value = (int32_t)(uint32_t)parsed;
  return 1;
}

// Recognizes the address-register memory modes:  (An)  (An)+  -(An)
// Returns 0 if `tok` isn't an attempt at one (it doesn't start with '(' or
// "-("), 1 and sets *type / *reg (An = 8..15) if it is valid, or -1 if it
// looks like one but is malformed. Spaces inside the token aren't allowed
// (the tokenizer splits on them), and data registers can't be used.
static int parse_indirect(const char *tok, OperandType *type, int *reg) {
  const char *p = tok;
  int pre = 0;
  if (p[0] == '-' && p[1] == '(') {
    pre = 1;
    p++;
  }
  if (p[0] != '(')
    return 0;

  char name[3] = {p[1], p[1] ? p[2] : '\0', '\0'};
  int r;
  if (!parse_register(name, &r) || r < 8 || p[3] != ')')
    return -1;

  const char *tail = p + 4;
  if (pre) {
    if (*tail != '\0')
      return -1;
    *type = OPERAND_PREDEC;
  } else if (*tail == '\0') {
    *type = OPERAND_IND;
  } else if (tail[0] == '+' && tail[1] == '\0') {
    *type = OPERAND_POSTINC;
  } else {
    return -1;
  }
  *reg = r;
  return 1;
}

// Recognizes the displacement mode  d(An):  a number (decimal, $hex, 0xhex, optional
// sign) or an EQU constant name, then "(An)" -- no spaces anywhere in the token.
// Returns 0 if `tok` isn't an attempt at one (no '(' after a first character),
// 1 and sets *disp / *symbol / *reg on success, -1 if malformed.
static int parse_displacement(const char *tok, int32_t *disp, const char **symbol, int *reg) {
  const char *open = strchr(tok, '(');
  if (!open || open == tok)
    return 0;
  if (open[1] == '\0' || open[2] == '\0' || open[3] != ')' || open[4] != '\0')
    return -1;
  char name[3] = {open[1], open[2], '\0'};
  int r;
  if (!parse_register(name, &r) || r < 8)
    return -1;
  char prefix[48];
  size_t n = (size_t)(open - tok);
  if (n >= sizeof prefix)
    return -1;
  memcpy(prefix, tok, n);
  prefix[n] = '\0';
  if (!parse_immediate(prefix, disp, symbol))
    return -1;
  *reg = r;
  return 1;
}

// Simple error reporting
static void report_error(size_t line, size_t col, const char *msg) {
  fprintf(stderr, "Error in %s at line %zu, column %zu: %s\n", g_src_file, line, col, msg);
}

void strip_comment(char *line) {
  // A ';' starts a comment unless it sits inside a '...' or "..." string
  // (dc.b "a;b"). A doubled delimiter inside a string just closes and
  // reopens it, so plain toggling handles that too.
  char quote = '\0';
  for (char *p = line; *p; p++) {
    if (quote) {
      if (*p == quote)
        quote = '\0';
    } else if (*p == '"' || *p == '\'') {
      quote = *p;
    } else if (*p == ';') {
      *p = '\0';
      break;
    }
  }

  // Trim trailing whitespace, including the newline fgets() leaves in.
  size_t len = strlen(line);
  while (len > 0 && isspace((unsigned char)line[len - 1])) {
    line[--len] = '\0';
  }
}

const OpcodeEntry *parse_line(const char *line, size_t line_num) {

  char mnemonic[32];
  int mnemonic_end = 0;
  int n = sscanf(line, "%31s%n", mnemonic, &mnemonic_end);
  if (n != 1) {
    report_error(line_num, 1, "Empty or invalid line");
    return NULL;
  }

  // Lookup mnemonic
  const OpcodeEntry *entry = lookup_opcode(mnemonic);

  if (!entry) {
    report_error(line_num, 1, "Unknown mnemonic");
    return NULL;
  }

  // Validate operand count for zero-operand instructions (e.g. RTS, RET)
  if (entry->operand_count == 0) {
    char extra[32];
    if (sscanf(line + mnemonic_end, "%31s", extra) == 1) {
      report_error(line_num, (size_t)(mnemonic_end + 2),
                   "instruction does not take operands");
      return NULL;
    }
  }
  // Future: add MOVE, ADD, etc. with operand validation

  return entry;
}

int parse_size_suffix(const char *line, const OpcodeEntry *entry, OpSize *size,
                      size_t line_num) {
  *size = SIZE_UNSPEC;

  const char *start = line;
  while (*start && isspace((unsigned char)*start))
    start++;
  const char *end = start;
  while (*end && !isspace((unsigned char)*end))
    end++;

  const char *dot = NULL;
  for (const char *q = start; q < end; q++)
    if (*q == '.')
      dot = q;
  if (!dot)
    return 1;

  size_t col = (size_t)(start - line) + 1;
  char c = (dot + 2 == end) ? (char)tolower((unsigned char)dot[1]) : '\0';
  OpSize s = c == 'b' ? SIZE_B : c == 'w' ? SIZE_W : c == 'l' ? SIZE_L : SIZE_UNSPEC;
  if (s == SIZE_UNSPEC) {
    report_error(line_num, col, "Invalid size suffix (use .b, .w or .l)");
    return 0;
  }
  if (!(entry->size_mask & (1u << (s - 1)))) {
    report_error(line_num, col,
                 "this instruction does not accept that size on this target");
    return 0;
  }
  *size = s;
  return 1;
}

// Very simple tokenizer for demo purposes
/* Reject missing operands around top-level commas before tokenization.
   Commas inside parentheses belong to the operand (for example, 6501
   indexed-indirect syntax), but Z80 operand lists use commas only between
   complete operands. */
static int z80_has_empty_operand(const char *line)
{
  const char *p = line;
  while (*p && isspace((unsigned char)*p))
    p++;
  while (*p && !isspace((unsigned char)*p))
    p++;
  while (*p && isspace((unsigned char)*p))
    p++;

  int depth = 0;
  int have_operand = 0;
  int saw_comma = 0;
  for (; *p; p++)
  {
    if (*p == '(')
    {
      depth++;
      have_operand = 1;
    }
    else if (*p == ')')
    {
      if (depth > 0)
        depth--;
      have_operand = 1;
    }
    else if (*p == ',' && depth == 0)
    {
      if (!have_operand)
        return 1;
      have_operand = 0;
      saw_comma = 1;
    }
    else if (!isspace((unsigned char)*p))
    {
      have_operand = 1;
    }
  }
  return saw_comma && !have_operand;
}

size_t extract_operands(const char *line, Operand *ops, size_t max_ops) {
  size_t count = 0;

  /* Do not let the tokenizer silently discard empty Z80 operands. */
  if (is_z80_arch() && z80_has_empty_operand(line))
    return max_ops + 1;

  // Find where the operand list starts: skip any leading indentation,
  // then skip the mnemonic itself (the run of non-whitespace characters),
  // then skip the whitespace that separates it from the operands.
  //
  // The previous approach ("the first space in the whole line") broke on
  // any leading indentation before the mnemonic -- that first space would
  // be one of the indentation characters, not the one after the mnemonic,
  // so the mnemonic itself got glued onto the first operand into one
  // unrecognizable token.
  const char *p = line;
  while (*p && isspace((unsigned char)*p))
    p++;
  while (*p && !isspace((unsigned char)*p))
    p++;
  while (*p && isspace((unsigned char)*p))
    p++;
  if (!*p)
    return 0;

  char mnemonic[32] = "";
  const char *mnemonic_start = line;
  while (*mnemonic_start && isspace((unsigned char)*mnemonic_start))
    mnemonic_start++;
  size_t mnemonic_len = strcspn(mnemonic_start, " \t");
  if (mnemonic_len >= sizeof(mnemonic))
    mnemonic_len = sizeof(mnemonic) - 1;
  memcpy(mnemonic, mnemonic_start, mnemonic_len);
  mnemonic[mnemonic_len] = '\0';

  /* Leave room for the longest supported symbol plus indexed-memory syntax. */
  char token[128];
  while (*p && count < max_ops) {
    int paren_depth = 0;

    // skip white spaces and commas between tokens
    while (*p != '\0' && (isspace((unsigned char)*p) || (*p == ',' && paren_depth == 0))) {
      if (*p == '(')
        paren_depth++;
      if (*p == ')')
        paren_depth--;
      p++;
    }
    if (*p == '\0')
      break;

    // copy token until comma at top level, whitespace, or end. Commas inside
    // parentheses are part of the operand (e.g. 6501 indirect-indexed mode).
    size_t len = 0;
    while (*p && (paren_depth > 0 || *p != ',') && !isspace((unsigned char)*p) &&
           len < sizeof(token) - 1) {
      if (*p == '(')
        paren_depth++;
      else if (*p == ')')
        paren_depth--;
      token[len++] = *p++;
    }
    if (is_6501_arch() && len + 2 < sizeof(token) && len > 0 &&
        token[0] == '(' && paren_depth == 0) {
      /* The indexed-indirect form places its comma inside the parentheses;
         indirect-indexed places it after them. Accept whitespace around the
         latter comma just as we do for ordinary indexed operands. */
      const char *suffix = p;
      while (*suffix && isspace((unsigned char)*suffix))
        suffix++;
      if (*suffix == ',') {
        const char *index = suffix + 1;
        while (*index && isspace((unsigned char)*index))
          index++;
        if ((tolower((unsigned char)*index) == 'x' ||
             tolower((unsigned char)*index) == 'y') &&
            (index[1] == '\0' || index[1] == ',' ||
             isspace((unsigned char)index[1]))) {
          token[len++] = ',';
          token[len++] = *index;
          p = index + 1;
        }
      }
    }
    token[len] = '\0';
    if (len == 0)
      break;

    ops[count].symbol = NULL;
    ops[count].is_immediate_prefix = false;
    ops[count].is_indirect = false;

    // classify operand
    int reg;
    int disp_kind;
    int reglist;
    OperandType mem_type;
    ops[count].disp = 0;
    int ind = is_z80_arch() ? 0 : parse_indirect(token, &mem_type, &reg);
    if (is_6501_arch() && parse_6501_indirect(token, &ops[count])) {
      /* handled separately */
    } else if (ind == 1) {
      ops[count].type = mem_type;
      ops[count].value.reg = reg;
    } else if (ind == -1) {
      ops[count].type = OPERAND_BAD;
      ops[count].value.label = copy_string(token);
    } else if (is_z80_arch() && parse_z80_memory(token, &ops[count])) {
      /* handled separately */
    } else if (is_6501_arch() && parse_6501_register(token, &reg)) {
      ops[count].type = OPERAND_REGISTER;
      ops[count].value.reg = reg;
    } else if (is_z80_arch() && count == 0 &&
               (strcasecmp(mnemonic, "JR") == 0 ||
                strcasecmp(mnemonic, "JP") == 0 ||
                strcasecmp(mnemonic, "CALL") == 0 ||
                strcasecmp(mnemonic, "RET") == 0) &&
               parse_z80_condition(token, &reg)) {
      ops[count].type = OPERAND_REGISTER;
      ops[count].value.reg = reg;
    } else if (is_z80_arch() && parse_z80_register(token, &reg)) {
      ops[count].type = OPERAND_REGISTER;
      ops[count].value.reg = reg;
    } else if (is_z80_arch() && parse_z80_number(token, &ops[count].value.imm, &ops[count].symbol)) {
      ops[count].type = OPERAND_IMMEDIATE;
    } else if (!is_6501_arch() && parse_register(token, &reg)) {
      ops[count].type = OPERAND_REGISTER;
      ops[count].value.reg = reg;
    } else if ((reglist = parse_reglist(token, &ops[count].value.imm)) != 0) {
      ops[count].type = reglist == 1 ? OPERAND_REGLIST : OPERAND_BAD;
      if (reglist != 1)
        ops[count].value.label = copy_string(token);
    } else if ((disp_kind = parse_displacement(token, &ops[count].disp, &ops[count].symbol, &reg)) != 0) {
      if (disp_kind == 1) {
        ops[count].type = OPERAND_DISP;
        ops[count].value.reg = reg;
      } else {
        ops[count].type = OPERAND_BAD;
        ops[count].value.label = copy_string(token);
      }
    } else if (token[0] == '#') {
      ops[count].type = OPERAND_IMMEDIATE;
      ops[count].is_immediate_prefix = true;
      ops[count].value.imm = 0;
      if (!parse_immediate(token + 1, &ops[count].value.imm,
                         &ops[count].symbol)) {
        if (strpbrk(token + 1, "+-*/%&|^~<>()") &&
            (isalpha((unsigned char)token[1]) || token[1] == '_' ||
             token[1] == '
    } else if (is_6501_arch() && parse_immediate(token, &ops[count].value.imm, &ops[count].symbol)) {
      ops[count].type = OPERAND_IMMEDIATE;
      ops[count].is_immediate_prefix = false;
    } else if (is_6501_arch() && strpbrk(token, "+-*/%&|^~<>()") &&
               (isalpha((unsigned char)token[0]) || token[0] == '_' ||
                token[0] == '
      ops[count].type = OPERAND_LABEL;
      ops[count].value.label = copy_string(token);
    }

    count++;
  }

  /* The caller allocates exactly max_ops slots. If anything remains after
     those slots are filled, report one extra operand without writing past
     the caller's array; the caller only needs to know that the count is too
     large. */
  if (count == max_ops)
  {
    while (*p && isspace((unsigned char)*p))
      p++;
    if (*p)
      return max_ops + 1;
  }

  return count;
}

// Recognizes a register name: exactly "D0".."D7" or "A0".."A7" (either
// case). Returns 1 and sets *reg (Dn = 0..7, An = 8..15) on success.
static int parse_register(const char *s, int *reg) {
  if (!s[0] || !s[1] || s[2] != '\0')
    return 0;
  if (s[1] < '0' || s[1] > '7')
    return 0;
  int n = s[1] - '0';
  if (s[0] == 'D' || s[0] == 'd') {
    *reg = n;
    return 1;
  }
  if (s[0] == 'A' || s[0] == 'a') {
    *reg = 8 + n;
    return 1;
  }
  return 0;
}

// MOVEM register list: registers and ascending ranges of one kind, joined by '/',
// e.g. "d0-d3/a0/a2-a4". Returns 1 and the mask (bit n = register n, D0-D7 = 0-7,
// A0-A7 = 8-15), 0 when the token is not a list at all (no '/' or '-' between
// register names), or -1 for a malformed one.
static int parse_reglist(const char *tok, int32_t *mask) {
  int reg;
  if (!tok[0] || !tok[1] || (tok[2] != '/' && tok[2] != '-') || !(tok[0] == 'D' || tok[0] == 'd' || tok[0] == 'A' || tok[0] == 'a'))
    return 0;
  char first[3] = {tok[0], tok[1], '\0'};
  if (!parse_register(first, &reg))
    return 0;
  int32_t m = 0;
  const char *p = tok;
  while (*p) {
    char a[3] = {p[0], p[0] ? p[1] : '\0', '\0'};
    int lo, hi;
    if (!a[1] || !parse_register(a, &lo))
      return -1;
    hi = lo;
    p += 2;
    if (*p == '-') {
      char b[3] = {p[1], p[1] ? p[2] : '\0', '\0'};
      if (!b[1] || !parse_register(b, &hi) || (hi >> 3) != (lo >> 3) || hi < lo)
        return -1;
      p += 3;
    }
    for (int r = lo; r <= hi; r++)
      m |= 1 << r;
    if (*p == '/')
      p++;
    else if (*p)
      return -1;
    else
      break;
    if (!*p)
      return -1;
  }
  *mask = m;
  return 1;
}

static int is_register_name(const char *s) {
  int reg;
  return parse_register(s, &reg);
}

// Label names: start with a letter or '_', then letters, digits or '_'.
// Register names are rejected so a label can never be shadowed by the
// register classification in extract_operands().
static int is_valid_label_name(const char *s) {
  if (!(isalpha((unsigned char)s[0]) || s[0] == '_'))
    return 0;
  for (const char *p = s + 1; *p; p++) {
    if (!(isalnum((unsigned char)*p) || *p == '_'))
      return 0;
  }
  return !is_register_name(s);
}

const char *split_label(const char *line, char *label_out, size_t label_size,
                        size_t line_num) {
  label_out[0] = '\0';

  // Skip indentation; `start` is the first token's first character.
  const char *start = line;
  while (*start && isspace((unsigned char)*start))
    start++;

  // First token = run of non-whitespace characters.
  const char *end = start;
  while (*end && !isspace((unsigned char)*end))
    end++;
  size_t len = (size_t)(end - start);
  if (len == 0)
    return start; // empty line; parse_line() will complain

  /* Preserve the complete token so overlong labels are rejected rather than
     silently truncated into a different, valid symbol name. */
  char first[256];
  if (len >= sizeof first) {
    report_error(line_num, (size_t)(start - line) + 1, "Invalid label name");
    return NULL;
  }
  memcpy(first, start, len);
  first[len] = '\0';

  // Case 1: trailing colon forces label parsing (so "move:" is legal).
  if (first[len - 1] == ':') {
    first[len - 1] = '\0';
    if (!is_valid_label_name(first) || strlen(first) >= label_size) {
      report_error(line_num, (size_t)(start - line) + 1, "Invalid label name");
      return NULL;
    }
    strcpy(label_out, first);
    const char *rest = end;
    while (*rest && isspace((unsigned char)*rest))
      rest++;
    return rest;
  }

  // Case 2: first token is a mnemonic or directive -> no label.
  if (lookup_opcode(first) || directive_is(first))
    return start;

  // Case 3: not a mnemonic, but the second token is -> colon-less label.
  const char *second = end;
  while (*second && isspace((unsigned char)*second))
    second++;
  const char *second_end = second;
  while (*second_end && !isspace((unsigned char)*second_end))
    second_end++;
  size_t len2 = (size_t)(second_end - second);

  if (len2 > 0 && len2 < 32) {
    char tok[32];
    memcpy(tok, second, len2);
    tok[len2] = '\0';
    if (lookup_opcode(tok) || directive_is(tok)) {
      if (!is_valid_label_name(first) || strlen(first) >= label_size) {
        report_error(line_num, (size_t)(start - line) + 1,
                     "Invalid label name");
        return NULL;
      }
      strcpy(label_out, first);
      return second;
    }
  }

  // Case 4: no label; let parse_line() report "Unknown mnemonic".
  return start;
} || isdigit((unsigned char)token[0]))) {
    *symbol = copy_string(token);
    return *symbol != NULL;
  }
  return 0;
}

static int parse_z80_register(const char *s, int *reg)
{
  static const struct { const char *name; int code; } regs[] = {
      {"B", 0}, {"C", 1}, {"D", 2}, {"E", 3}, {"H", 4}, {"L", 5}, {"A", 7},
      {"F", 6}, {"AF", 0x10}, {"BC", 0x11}, {"DE", 0x12}, {"HL", 0x13},
      {"SP", 0x14}, {"I", 0x15}, {"R", 0x16}, {"AF\'", 0x1D},
      {"IX", 0x17}, {"IY", 0x18},
  };
  if (!s || !*s)
    return 0;
  for (size_t i = 0; i < sizeof(regs) / sizeof(regs[0]); i++)
  {
    size_t len = strlen(regs[i].name);
    if (strlen(s) != len)
      continue;
    if (strcasecmp(s, regs[i].name) == 0)
    {
      *reg = regs[i].code;
      return 1;
    }
  }
  return 0;
}


static int parse_z80_condition(const char *s, int *condition)
{
  static const struct { const char *name; int code; } conditions[] = {
      {"NZ", 0x30}, {"Z", 0x31}, {"NC", 0x32}, {"C", 0x33},
      {"PO", 0x34}, {"PE", 0x35}, {"P", 0x36}, {"M", 0x37}
  };
  for (size_t i = 0; i < sizeof(conditions) / sizeof(conditions[0]); i++)
    if (strcasecmp(s, conditions[i].name) == 0)
    {
      *condition = conditions[i].code;
      return 1;
    }
  return 0;
}

static int parse_z80_memory(const char *token, Operand *op)
{
  size_t len = strlen(token);
  if (len < 3 || token[0] != '(' || token[len - 1] != ')')
    return 0;

  char inner[128];
  size_t n = len - 2;
  if (n >= sizeof(inner))
    return 0;
  memcpy(inner, token + 1, n);
  inner[n] = '\0';

  /* IX/IY indexed memory: (IX), (IX+disp), (IX-disp), and IY equivalents.
     Keep the index-register identity in value.reg; main.c resolves symbolic
     EQU displacements in pass 2. */
  if (toupper((unsigned char)inner[0]) == 'I' &&
      (toupper((unsigned char)inner[1]) == 'X' ||
       toupper((unsigned char)inner[1]) == 'Y'))
  {
    int index_reg = toupper((unsigned char)inner[1]) == 'X' ? 0x24 : 0x25;
    const char *tail = inner + 2;
    int sign = 1;
    if (*tail == '+' || *tail == '-')
    {
      if (*tail == '-') sign = -1;
      tail++;
      if (!*tail) return 0;
    }
    else if (*tail)
      return 0;

    int32_t disp = 0;
    const char *symbol = NULL;
    if (*tail && !parse_z80_number(tail, &disp, &symbol))
      return 0;
    op->type = OPERAND_DISP;
    op->disp = symbol ? sign : disp * sign;
    op->value.reg = index_reg;
    op->symbol = symbol ? copy_string(symbol) : NULL;
    op->is_indirect = true;
    return 1;
  }

  if (strcasecmp(inner, "SP") == 0)
  {
    op->type = OPERAND_REGISTER;
    op->value.reg = 0x26;
    op->is_indirect = true;
    return 1;
  }
  if (strcasecmp(inner, "HL") == 0)
  {
    op->type = OPERAND_REGISTER;
    op->value.reg = 0x20;
    op->is_indirect = true;
    return 1;
  }
  if (strcasecmp(inner, "BC") == 0)
  {
    op->type = OPERAND_REGISTER;
    op->value.reg = 0x21;
    op->is_indirect = true;
    return 1;
  }
  if (strcasecmp(inner, "DE") == 0)
  {
    op->type = OPERAND_REGISTER;
    op->value.reg = 0x22;
    op->is_indirect = true;
    return 1;
  }
  if (strcasecmp(inner, "C") == 0)
  {
    op->type = OPERAND_REGISTER;
    op->value.reg = 0x23;
    op->is_indirect = true;
    return 1;
  }

  int32_t imm = 0;
  const char *symbol = NULL;
  if (parse_z80_number(inner, &imm, &symbol))
  {
    op->type = OPERAND_IMMEDIATE;
    op->value.imm = imm;
    op->symbol = symbol ? copy_string(symbol) : NULL;
    op->is_indirect = true;
    return 1;
  }
  if (isalpha((unsigned char)inner[0]) || inner[0] == '_')
  {
    for (const char *p = inner + 1; *p; p++)
      if (!(isalnum((unsigned char)*p) || *p == '_'))
        return 0;
    op->type = OPERAND_IMMEDIATE;
    op->value.imm = 0;
    op->symbol = copy_string(inner);
    op->is_indirect = true;
    return 1;
  }
  return 0;
}

// malloc-based copy (strdup isn't standard C).
static char *copy_string(const char *s) {
  size_t n = strlen(s) + 1;
  char *p = malloc(n);
  if (p)
    memcpy(p, s, n);
  return p;
}

static int parse_immediate(const char *token, int32_t *value,
                           const char **symbol) {
  const char *p = token;
  int negative = 0;
  *symbol = NULL;
  if (*p == '-' || *p == '+') {
    negative = *p == '-';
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
  if (!*p) return 0;

  int numeric = 1;
  for (const char *q = p; *q; q++)
    if (base == 16 ? !isxdigit((unsigned char)*q) : !isdigit((unsigned char)*q))
      numeric = 0;
  if (!numeric) {
    if (negative || !(isalpha((unsigned char)token[0]) || token[0] == '_'))
      return 0;
    for (const char *q = token + 1; *q; q++)
      if (!(isalnum((unsigned char)*q) || *q == '_'))
        return 0;
    *symbol = copy_string(token);
    return *symbol != NULL;
  }

  errno = 0;
  long long parsed = strtoll(p, NULL, base);
  if (errno == ERANGE) return 0;
  if (negative) parsed = -parsed;
  if (parsed < INT32_MIN || parsed > (long long)UINT32_MAX) return 0;
  *value = (int32_t)(uint32_t)parsed;
  return 1;
}

// Recognizes the address-register memory modes:  (An)  (An)+  -(An)
// Returns 0 if `tok` isn't an attempt at one (it doesn't start with '(' or
// "-("), 1 and sets *type / *reg (An = 8..15) if it is valid, or -1 if it
// looks like one but is malformed. Spaces inside the token aren't allowed
// (the tokenizer splits on them), and data registers can't be used.
static int parse_indirect(const char *tok, OperandType *type, int *reg) {
  const char *p = tok;
  int pre = 0;
  if (p[0] == '-' && p[1] == '(') {
    pre = 1;
    p++;
  }
  if (p[0] != '(')
    return 0;

  char name[3] = {p[1], p[1] ? p[2] : '\0', '\0'};
  int r;
  if (!parse_register(name, &r) || r < 8 || p[3] != ')')
    return -1;

  const char *tail = p + 4;
  if (pre) {
    if (*tail != '\0')
      return -1;
    *type = OPERAND_PREDEC;
  } else if (*tail == '\0') {
    *type = OPERAND_IND;
  } else if (tail[0] == '+' && tail[1] == '\0') {
    *type = OPERAND_POSTINC;
  } else {
    return -1;
  }
  *reg = r;
  return 1;
}

// Recognizes the displacement mode  d(An):  a number (decimal, $hex, 0xhex, optional
// sign) or an EQU constant name, then "(An)" -- no spaces anywhere in the token.
// Returns 0 if `tok` isn't an attempt at one (no '(' after a first character),
// 1 and sets *disp / *symbol / *reg on success, -1 if malformed.
static int parse_displacement(const char *tok, int32_t *disp, const char **symbol, int *reg) {
  const char *open = strchr(tok, '(');
  if (!open || open == tok)
    return 0;
  if (open[1] == '\0' || open[2] == '\0' || open[3] != ')' || open[4] != '\0')
    return -1;
  char name[3] = {open[1], open[2], '\0'};
  int r;
  if (!parse_register(name, &r) || r < 8)
    return -1;
  char prefix[48];
  size_t n = (size_t)(open - tok);
  if (n >= sizeof prefix)
    return -1;
  memcpy(prefix, tok, n);
  prefix[n] = '\0';
  if (!parse_immediate(prefix, disp, symbol))
    return -1;
  *reg = r;
  return 1;
}

// Simple error reporting
static void report_error(size_t line, size_t col, const char *msg) {
  fprintf(stderr, "Error in %s at line %zu, column %zu: %s\n", g_src_file, line, col, msg);
}

void strip_comment(char *line) {
  // A ';' starts a comment unless it sits inside a '...' or "..." string
  // (dc.b "a;b"). A doubled delimiter inside a string just closes and
  // reopens it, so plain toggling handles that too.
  char quote = '\0';
  for (char *p = line; *p; p++) {
    if (quote) {
      if (*p == quote)
        quote = '\0';
    } else if (*p == '"' || *p == '\'') {
      quote = *p;
    } else if (*p == ';') {
      *p = '\0';
      break;
    }
  }

  // Trim trailing whitespace, including the newline fgets() leaves in.
  size_t len = strlen(line);
  while (len > 0 && isspace((unsigned char)line[len - 1])) {
    line[--len] = '\0';
  }
}

const OpcodeEntry *parse_line(const char *line, size_t line_num) {

  char mnemonic[32];
  int mnemonic_end = 0;
  int n = sscanf(line, "%31s%n", mnemonic, &mnemonic_end);
  if (n != 1) {
    report_error(line_num, 1, "Empty or invalid line");
    return NULL;
  }

  // Lookup mnemonic
  const OpcodeEntry *entry = lookup_opcode(mnemonic);

  if (!entry) {
    report_error(line_num, 1, "Unknown mnemonic");
    return NULL;
  }

  // Validate operand count for zero-operand instructions (e.g. RTS, RET)
  if (entry->operand_count == 0) {
    char extra[32];
    if (sscanf(line + mnemonic_end, "%31s", extra) == 1) {
      report_error(line_num, (size_t)(mnemonic_end + 2),
                   "instruction does not take operands");
      return NULL;
    }
  }
  // Future: add MOVE, ADD, etc. with operand validation

  return entry;
}

int parse_size_suffix(const char *line, const OpcodeEntry *entry, OpSize *size,
                      size_t line_num) {
  *size = SIZE_UNSPEC;

  const char *start = line;
  while (*start && isspace((unsigned char)*start))
    start++;
  const char *end = start;
  while (*end && !isspace((unsigned char)*end))
    end++;

  const char *dot = NULL;
  for (const char *q = start; q < end; q++)
    if (*q == '.')
      dot = q;
  if (!dot)
    return 1;

  size_t col = (size_t)(start - line) + 1;
  char c = (dot + 2 == end) ? (char)tolower((unsigned char)dot[1]) : '\0';
  OpSize s = c == 'b' ? SIZE_B : c == 'w' ? SIZE_W : c == 'l' ? SIZE_L : SIZE_UNSPEC;
  if (s == SIZE_UNSPEC) {
    report_error(line_num, col, "Invalid size suffix (use .b, .w or .l)");
    return 0;
  }
  if (!(entry->size_mask & (1u << (s - 1)))) {
    report_error(line_num, col,
                 "this instruction does not accept that size on this target");
    return 0;
  }
  *size = s;
  return 1;
}

// Very simple tokenizer for demo purposes
/* Reject missing operands around top-level commas before tokenization.
   Commas inside parentheses belong to the operand (for example, 6501
   indexed-indirect syntax), but Z80 operand lists use commas only between
   complete operands. */
static int z80_has_empty_operand(const char *line)
{
  const char *p = line;
  while (*p && isspace((unsigned char)*p))
    p++;
  while (*p && !isspace((unsigned char)*p))
    p++;
  while (*p && isspace((unsigned char)*p))
    p++;

  int depth = 0;
  int have_operand = 0;
  int saw_comma = 0;
  for (; *p; p++)
  {
    if (*p == '(')
    {
      depth++;
      have_operand = 1;
    }
    else if (*p == ')')
    {
      if (depth > 0)
        depth--;
      have_operand = 1;
    }
    else if (*p == ',' && depth == 0)
    {
      if (!have_operand)
        return 1;
      have_operand = 0;
      saw_comma = 1;
    }
    else if (!isspace((unsigned char)*p))
    {
      have_operand = 1;
    }
  }
  return saw_comma && !have_operand;
}

size_t extract_operands(const char *line, Operand *ops, size_t max_ops) {
  size_t count = 0;

  /* Do not let the tokenizer silently discard empty Z80 operands. */
  if (is_z80_arch() && z80_has_empty_operand(line))
    return max_ops + 1;

  // Find where the operand list starts: skip any leading indentation,
  // then skip the mnemonic itself (the run of non-whitespace characters),
  // then skip the whitespace that separates it from the operands.
  //
  // The previous approach ("the first space in the whole line") broke on
  // any leading indentation before the mnemonic -- that first space would
  // be one of the indentation characters, not the one after the mnemonic,
  // so the mnemonic itself got glued onto the first operand into one
  // unrecognizable token.
  const char *p = line;
  while (*p && isspace((unsigned char)*p))
    p++;
  while (*p && !isspace((unsigned char)*p))
    p++;
  while (*p && isspace((unsigned char)*p))
    p++;
  if (!*p)
    return 0;

  char mnemonic[32] = "";
  const char *mnemonic_start = line;
  while (*mnemonic_start && isspace((unsigned char)*mnemonic_start))
    mnemonic_start++;
  size_t mnemonic_len = strcspn(mnemonic_start, " \t");
  if (mnemonic_len >= sizeof(mnemonic))
    mnemonic_len = sizeof(mnemonic) - 1;
  memcpy(mnemonic, mnemonic_start, mnemonic_len);
  mnemonic[mnemonic_len] = '\0';

  /* Leave room for the longest supported symbol plus indexed-memory syntax. */
  char token[128];
  while (*p && count < max_ops) {
    int paren_depth = 0;

    // skip white spaces and commas between tokens
    while (*p != '\0' && (isspace((unsigned char)*p) || (*p == ',' && paren_depth == 0))) {
      if (*p == '(')
        paren_depth++;
      if (*p == ')')
        paren_depth--;
      p++;
    }
    if (*p == '\0')
      break;

    // copy token until comma at top level, whitespace, or end. Commas inside
    // parentheses are part of the operand (e.g. 6501 indirect-indexed mode).
    size_t len = 0;
    while (*p && (paren_depth > 0 || *p != ',') && !isspace((unsigned char)*p) &&
           len < sizeof(token) - 1) {
      if (*p == '(')
        paren_depth++;
      else if (*p == ')')
        paren_depth--;
      token[len++] = *p++;
    }
    if (is_6501_arch() && len + 2 < sizeof(token) && len > 0 &&
        token[0] == '(' && paren_depth == 0) {
      /* The indexed-indirect form places its comma inside the parentheses;
         indirect-indexed places it after them. Accept whitespace around the
         latter comma just as we do for ordinary indexed operands. */
      const char *suffix = p;
      while (*suffix && isspace((unsigned char)*suffix))
        suffix++;
      if (*suffix == ',') {
        const char *index = suffix + 1;
        while (*index && isspace((unsigned char)*index))
          index++;
        if ((tolower((unsigned char)*index) == 'x' ||
             tolower((unsigned char)*index) == 'y') &&
            (index[1] == '\0' || index[1] == ',' ||
             isspace((unsigned char)index[1]))) {
          token[len++] = ',';
          token[len++] = *index;
          p = index + 1;
        }
      }
    }
    token[len] = '\0';
    if (len == 0)
      break;

    ops[count].symbol = NULL;
    ops[count].is_immediate_prefix = false;
    ops[count].is_indirect = false;

    // classify operand
    int reg;
    int disp_kind;
    int reglist;
    OperandType mem_type;
    ops[count].disp = 0;
    int ind = is_z80_arch() ? 0 : parse_indirect(token, &mem_type, &reg);
    if (is_6501_arch() && parse_6501_indirect(token, &ops[count])) {
      /* handled separately */
    } else if (ind == 1) {
      ops[count].type = mem_type;
      ops[count].value.reg = reg;
    } else if (ind == -1) {
      ops[count].type = OPERAND_BAD;
      ops[count].value.label = copy_string(token);
    } else if (is_z80_arch() && parse_z80_memory(token, &ops[count])) {
      /* handled separately */
    } else if (is_6501_arch() && parse_6501_register(token, &reg)) {
      ops[count].type = OPERAND_REGISTER;
      ops[count].value.reg = reg;
    } else if (is_z80_arch() && count == 0 &&
               (strcasecmp(mnemonic, "JR") == 0 ||
                strcasecmp(mnemonic, "JP") == 0 ||
                strcasecmp(mnemonic, "CALL") == 0 ||
                strcasecmp(mnemonic, "RET") == 0) &&
               parse_z80_condition(token, &reg)) {
      ops[count].type = OPERAND_REGISTER;
      ops[count].value.reg = reg;
    } else if (is_z80_arch() && parse_z80_register(token, &reg)) {
      ops[count].type = OPERAND_REGISTER;
      ops[count].value.reg = reg;
    } else if (is_z80_arch() && parse_z80_number(token, &ops[count].value.imm, &ops[count].symbol)) {
      ops[count].type = OPERAND_IMMEDIATE;
    } else if (!is_6501_arch() && parse_register(token, &reg)) {
      ops[count].type = OPERAND_REGISTER;
      ops[count].value.reg = reg;
    } else if ((reglist = parse_reglist(token, &ops[count].value.imm)) != 0) {
      ops[count].type = reglist == 1 ? OPERAND_REGLIST : OPERAND_BAD;
      if (reglist != 1)
        ops[count].value.label = copy_string(token);
    } else if ((disp_kind = parse_displacement(token, &ops[count].disp, &ops[count].symbol, &reg)) != 0) {
      if (disp_kind == 1) {
        ops[count].type = OPERAND_DISP;
        ops[count].value.reg = reg;
      } else {
        ops[count].type = OPERAND_BAD;
        ops[count].value.label = copy_string(token);
      }
    } else if (token[0] == '#') {
      ops[count].type = OPERAND_IMMEDIATE;
      ops[count].is_immediate_prefix = true;
      ops[count].value.imm = 0;
      if (!parse_immediate(token + 1, &ops[count].value.imm,
                         &ops[count].symbol)) {
        ops[count].type = OPERAND_BAD;
        ops[count].value.label = copy_string(token);
      }
    } else if (is_6501_arch() && parse_immediate(token, &ops[count].value.imm, &ops[count].symbol)) {
      ops[count].type = OPERAND_IMMEDIATE;
      ops[count].is_immediate_prefix = false;
    } else {
      ops[count].type = OPERAND_LABEL;
      ops[count].value.label = copy_string(token);
    }

    count++;
  }

  /* The caller allocates exactly max_ops slots. If anything remains after
     those slots are filled, report one extra operand without writing past
     the caller's array; the caller only needs to know that the count is too
     large. */
  if (count == max_ops)
  {
    while (*p && isspace((unsigned char)*p))
      p++;
    if (*p)
      return max_ops + 1;
  }

  return count;
}

// Recognizes a register name: exactly "D0".."D7" or "A0".."A7" (either
// case). Returns 1 and sets *reg (Dn = 0..7, An = 8..15) on success.
static int parse_register(const char *s, int *reg) {
  if (!s[0] || !s[1] || s[2] != '\0')
    return 0;
  if (s[1] < '0' || s[1] > '7')
    return 0;
  int n = s[1] - '0';
  if (s[0] == 'D' || s[0] == 'd') {
    *reg = n;
    return 1;
  }
  if (s[0] == 'A' || s[0] == 'a') {
    *reg = 8 + n;
    return 1;
  }
  return 0;
}

// MOVEM register list: registers and ascending ranges of one kind, joined by '/',
// e.g. "d0-d3/a0/a2-a4". Returns 1 and the mask (bit n = register n, D0-D7 = 0-7,
// A0-A7 = 8-15), 0 when the token is not a list at all (no '/' or '-' between
// register names), or -1 for a malformed one.
static int parse_reglist(const char *tok, int32_t *mask) {
  int reg;
  if (!tok[0] || !tok[1] || (tok[2] != '/' && tok[2] != '-') || !(tok[0] == 'D' || tok[0] == 'd' || tok[0] == 'A' || tok[0] == 'a'))
    return 0;
  char first[3] = {tok[0], tok[1], '\0'};
  if (!parse_register(first, &reg))
    return 0;
  int32_t m = 0;
  const char *p = tok;
  while (*p) {
    char a[3] = {p[0], p[0] ? p[1] : '\0', '\0'};
    int lo, hi;
    if (!a[1] || !parse_register(a, &lo))
      return -1;
    hi = lo;
    p += 2;
    if (*p == '-') {
      char b[3] = {p[1], p[1] ? p[2] : '\0', '\0'};
      if (!b[1] || !parse_register(b, &hi) || (hi >> 3) != (lo >> 3) || hi < lo)
        return -1;
      p += 3;
    }
    for (int r = lo; r <= hi; r++)
      m |= 1 << r;
    if (*p == '/')
      p++;
    else if (*p)
      return -1;
    else
      break;
    if (!*p)
      return -1;
  }
  *mask = m;
  return 1;
}

static int is_register_name(const char *s) {
  int reg;
  return parse_register(s, &reg);
}

// Label names: start with a letter or '_', then letters, digits or '_'.
// Register names are rejected so a label can never be shadowed by the
// register classification in extract_operands().
static int is_valid_label_name(const char *s) {
  if (!(isalpha((unsigned char)s[0]) || s[0] == '_'))
    return 0;
  for (const char *p = s + 1; *p; p++) {
    if (!(isalnum((unsigned char)*p) || *p == '_'))
      return 0;
  }
  return !is_register_name(s);
}

const char *split_label(const char *line, char *label_out, size_t label_size,
                        size_t line_num) {
  label_out[0] = '\0';

  // Skip indentation; `start` is the first token's first character.
  const char *start = line;
  while (*start && isspace((unsigned char)*start))
    start++;

  // First token = run of non-whitespace characters.
  const char *end = start;
  while (*end && !isspace((unsigned char)*end))
    end++;
  size_t len = (size_t)(end - start);
  if (len == 0)
    return start; // empty line; parse_line() will complain

  /* Preserve the complete token so overlong labels are rejected rather than
     silently truncated into a different, valid symbol name. */
  char first[256];
  if (len >= sizeof first) {
    report_error(line_num, (size_t)(start - line) + 1, "Invalid label name");
    return NULL;
  }
  memcpy(first, start, len);
  first[len] = '\0';

  // Case 1: trailing colon forces label parsing (so "move:" is legal).
  if (first[len - 1] == ':') {
    first[len - 1] = '\0';
    if (!is_valid_label_name(first) || strlen(first) >= label_size) {
      report_error(line_num, (size_t)(start - line) + 1, "Invalid label name");
      return NULL;
    }
    strcpy(label_out, first);
    const char *rest = end;
    while (*rest && isspace((unsigned char)*rest))
      rest++;
    return rest;
  }

  // Case 2: first token is a mnemonic or directive -> no label.
  if (lookup_opcode(first) || directive_is(first))
    return start;

  // Case 3: not a mnemonic, but the second token is -> colon-less label.
  const char *second = end;
  while (*second && isspace((unsigned char)*second))
    second++;
  const char *second_end = second;
  while (*second_end && !isspace((unsigned char)*second_end))
    second_end++;
  size_t len2 = (size_t)(second_end - second);

  if (len2 > 0 && len2 < 32) {
    char tok[32];
    memcpy(tok, second, len2);
    tok[len2] = '\0';
    if (lookup_opcode(tok) || directive_is(tok)) {
      if (!is_valid_label_name(first) || strlen(first) >= label_size) {
        report_error(line_num, (size_t)(start - line) + 1,
                     "Invalid label name");
        return NULL;
      }
      strcpy(label_out, first);
      return second;
    }
  }

  // Case 4: no label; let parse_line() report "Unknown mnemonic".
  return start;
} || isdigit((unsigned char)token[1])))
          ops[count].symbol = copy_string(token + 1);
        if (!ops[count].symbol) {
          ops[count].type = OPERAND_BAD;
          ops[count].value.label = copy_string(token);
        }
      }
    } else if (is_6501_arch() && parse_immediate(token, &ops[count].value.imm, &ops[count].symbol)) {
      ops[count].type = OPERAND_IMMEDIATE;
      ops[count].is_immediate_prefix = false;
    } else {
      ops[count].type = OPERAND_LABEL;
      ops[count].value.label = copy_string(token);
    }

    count++;
  }

  /* The caller allocates exactly max_ops slots. If anything remains after
     those slots are filled, report one extra operand without writing past
     the caller's array; the caller only needs to know that the count is too
     large. */
  if (count == max_ops)
  {
    while (*p && isspace((unsigned char)*p))
      p++;
    if (*p)
      return max_ops + 1;
  }

  return count;
}

// Recognizes a register name: exactly "D0".."D7" or "A0".."A7" (either
// case). Returns 1 and sets *reg (Dn = 0..7, An = 8..15) on success.
static int parse_register(const char *s, int *reg) {
  if (!s[0] || !s[1] || s[2] != '\0')
    return 0;
  if (s[1] < '0' || s[1] > '7')
    return 0;
  int n = s[1] - '0';
  if (s[0] == 'D' || s[0] == 'd') {
    *reg = n;
    return 1;
  }
  if (s[0] == 'A' || s[0] == 'a') {
    *reg = 8 + n;
    return 1;
  }
  return 0;
}

// MOVEM register list: registers and ascending ranges of one kind, joined by '/',
// e.g. "d0-d3/a0/a2-a4". Returns 1 and the mask (bit n = register n, D0-D7 = 0-7,
// A0-A7 = 8-15), 0 when the token is not a list at all (no '/' or '-' between
// register names), or -1 for a malformed one.
static int parse_reglist(const char *tok, int32_t *mask) {
  int reg;
  if (!tok[0] || !tok[1] || (tok[2] != '/' && tok[2] != '-') || !(tok[0] == 'D' || tok[0] == 'd' || tok[0] == 'A' || tok[0] == 'a'))
    return 0;
  char first[3] = {tok[0], tok[1], '\0'};
  if (!parse_register(first, &reg))
    return 0;
  int32_t m = 0;
  const char *p = tok;
  while (*p) {
    char a[3] = {p[0], p[0] ? p[1] : '\0', '\0'};
    int lo, hi;
    if (!a[1] || !parse_register(a, &lo))
      return -1;
    hi = lo;
    p += 2;
    if (*p == '-') {
      char b[3] = {p[1], p[1] ? p[2] : '\0', '\0'};
      if (!b[1] || !parse_register(b, &hi) || (hi >> 3) != (lo >> 3) || hi < lo)
        return -1;
      p += 3;
    }
    for (int r = lo; r <= hi; r++)
      m |= 1 << r;
    if (*p == '/')
      p++;
    else if (*p)
      return -1;
    else
      break;
    if (!*p)
      return -1;
  }
  *mask = m;
  return 1;
}

static int is_register_name(const char *s) {
  int reg;
  return parse_register(s, &reg);
}

// Label names: start with a letter or '_', then letters, digits or '_'.
// Register names are rejected so a label can never be shadowed by the
// register classification in extract_operands().
static int is_valid_label_name(const char *s) {
  if (!(isalpha((unsigned char)s[0]) || s[0] == '_'))
    return 0;
  for (const char *p = s + 1; *p; p++) {
    if (!(isalnum((unsigned char)*p) || *p == '_'))
      return 0;
  }
  return !is_register_name(s);
}

const char *split_label(const char *line, char *label_out, size_t label_size,
                        size_t line_num) {
  label_out[0] = '\0';

  // Skip indentation; `start` is the first token's first character.
  const char *start = line;
  while (*start && isspace((unsigned char)*start))
    start++;

  // First token = run of non-whitespace characters.
  const char *end = start;
  while (*end && !isspace((unsigned char)*end))
    end++;
  size_t len = (size_t)(end - start);
  if (len == 0)
    return start; // empty line; parse_line() will complain

  /* Preserve the complete token so overlong labels are rejected rather than
     silently truncated into a different, valid symbol name. */
  char first[256];
  if (len >= sizeof first) {
    report_error(line_num, (size_t)(start - line) + 1, "Invalid label name");
    return NULL;
  }
  memcpy(first, start, len);
  first[len] = '\0';

  // Case 1: trailing colon forces label parsing (so "move:" is legal).
  if (first[len - 1] == ':') {
    first[len - 1] = '\0';
    if (!is_valid_label_name(first) || strlen(first) >= label_size) {
      report_error(line_num, (size_t)(start - line) + 1, "Invalid label name");
      return NULL;
    }
    strcpy(label_out, first);
    const char *rest = end;
    while (*rest && isspace((unsigned char)*rest))
      rest++;
    return rest;
  }

  // Case 2: first token is a mnemonic or directive -> no label.
  if (lookup_opcode(first) || directive_is(first))
    return start;

  // Case 3: not a mnemonic, but the second token is -> colon-less label.
  const char *second = end;
  while (*second && isspace((unsigned char)*second))
    second++;
  const char *second_end = second;
  while (*second_end && !isspace((unsigned char)*second_end))
    second_end++;
  size_t len2 = (size_t)(second_end - second);

  if (len2 > 0 && len2 < 32) {
    char tok[32];
    memcpy(tok, second, len2);
    tok[len2] = '\0';
    if (lookup_opcode(tok) || directive_is(tok)) {
      if (!is_valid_label_name(first) || strlen(first) >= label_size) {
        report_error(line_num, (size_t)(start - line) + 1,
                     "Invalid label name");
        return NULL;
      }
      strcpy(label_out, first);
      return second;
    }
  }

  // Case 4: no label; let parse_line() report "Unknown mnemonic".
  return start;
} || isdigit((unsigned char)token[0]))) {
    *symbol = copy_string(token);
    return *symbol != NULL;
  }
  return 0;
}

static int parse_z80_register(const char *s, int *reg)
{
  static const struct { const char *name; int code; } regs[] = {
      {"B", 0}, {"C", 1}, {"D", 2}, {"E", 3}, {"H", 4}, {"L", 5}, {"A", 7},
      {"F", 6}, {"AF", 0x10}, {"BC", 0x11}, {"DE", 0x12}, {"HL", 0x13},
      {"SP", 0x14}, {"I", 0x15}, {"R", 0x16}, {"AF\'", 0x1D},
      {"IX", 0x17}, {"IY", 0x18},
  };
  if (!s || !*s)
    return 0;
  for (size_t i = 0; i < sizeof(regs) / sizeof(regs[0]); i++)
  {
    size_t len = strlen(regs[i].name);
    if (strlen(s) != len)
      continue;
    if (strcasecmp(s, regs[i].name) == 0)
    {
      *reg = regs[i].code;
      return 1;
    }
  }
  return 0;
}


static int parse_z80_condition(const char *s, int *condition)
{
  static const struct { const char *name; int code; } conditions[] = {
      {"NZ", 0x30}, {"Z", 0x31}, {"NC", 0x32}, {"C", 0x33},
      {"PO", 0x34}, {"PE", 0x35}, {"P", 0x36}, {"M", 0x37}
  };
  for (size_t i = 0; i < sizeof(conditions) / sizeof(conditions[0]); i++)
    if (strcasecmp(s, conditions[i].name) == 0)
    {
      *condition = conditions[i].code;
      return 1;
    }
  return 0;
}

static int parse_z80_memory(const char *token, Operand *op)
{
  size_t len = strlen(token);
  if (len < 3 || token[0] != '(' || token[len - 1] != ')')
    return 0;

  char inner[128];
  size_t n = len - 2;
  if (n >= sizeof(inner))
    return 0;
  memcpy(inner, token + 1, n);
  inner[n] = '\0';

  /* IX/IY indexed memory: (IX), (IX+disp), (IX-disp), and IY equivalents.
     Keep the index-register identity in value.reg; main.c resolves symbolic
     EQU displacements in pass 2. */
  if (toupper((unsigned char)inner[0]) == 'I' &&
      (toupper((unsigned char)inner[1]) == 'X' ||
       toupper((unsigned char)inner[1]) == 'Y'))
  {
    int index_reg = toupper((unsigned char)inner[1]) == 'X' ? 0x24 : 0x25;
    const char *tail = inner + 2;
    int sign = 1;
    if (*tail == '+' || *tail == '-')
    {
      if (*tail == '-') sign = -1;
      tail++;
      if (!*tail) return 0;
    }
    else if (*tail)
      return 0;

    int32_t disp = 0;
    const char *symbol = NULL;
    if (*tail && !parse_z80_number(tail, &disp, &symbol))
      return 0;
    op->type = OPERAND_DISP;
    op->disp = symbol ? sign : disp * sign;
    op->value.reg = index_reg;
    op->symbol = symbol ? copy_string(symbol) : NULL;
    op->is_indirect = true;
    return 1;
  }

  if (strcasecmp(inner, "SP") == 0)
  {
    op->type = OPERAND_REGISTER;
    op->value.reg = 0x26;
    op->is_indirect = true;
    return 1;
  }
  if (strcasecmp(inner, "HL") == 0)
  {
    op->type = OPERAND_REGISTER;
    op->value.reg = 0x20;
    op->is_indirect = true;
    return 1;
  }
  if (strcasecmp(inner, "BC") == 0)
  {
    op->type = OPERAND_REGISTER;
    op->value.reg = 0x21;
    op->is_indirect = true;
    return 1;
  }
  if (strcasecmp(inner, "DE") == 0)
  {
    op->type = OPERAND_REGISTER;
    op->value.reg = 0x22;
    op->is_indirect = true;
    return 1;
  }
  if (strcasecmp(inner, "C") == 0)
  {
    op->type = OPERAND_REGISTER;
    op->value.reg = 0x23;
    op->is_indirect = true;
    return 1;
  }

  int32_t imm = 0;
  const char *symbol = NULL;
  if (parse_z80_number(inner, &imm, &symbol))
  {
    op->type = OPERAND_IMMEDIATE;
    op->value.imm = imm;
    op->symbol = symbol ? copy_string(symbol) : NULL;
    op->is_indirect = true;
    return 1;
  }
  if (isalpha((unsigned char)inner[0]) || inner[0] == '_')
  {
    for (const char *p = inner + 1; *p; p++)
      if (!(isalnum((unsigned char)*p) || *p == '_'))
        return 0;
    op->type = OPERAND_IMMEDIATE;
    op->value.imm = 0;
    op->symbol = copy_string(inner);
    op->is_indirect = true;
    return 1;
  }
  return 0;
}

// malloc-based copy (strdup isn't standard C).
static char *copy_string(const char *s) {
  size_t n = strlen(s) + 1;
  char *p = malloc(n);
  if (p)
    memcpy(p, s, n);
  return p;
}

static int parse_immediate(const char *token, int32_t *value,
                           const char **symbol) {
  const char *p = token;
  int negative = 0;
  *symbol = NULL;
  if (*p == '-' || *p == '+') {
    negative = *p == '-';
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
  if (!*p) return 0;

  int numeric = 1;
  for (const char *q = p; *q; q++)
    if (base == 16 ? !isxdigit((unsigned char)*q) : !isdigit((unsigned char)*q))
      numeric = 0;
  if (!numeric) {
    if (negative || !(isalpha((unsigned char)token[0]) || token[0] == '_'))
      return 0;
    for (const char *q = token + 1; *q; q++)
      if (!(isalnum((unsigned char)*q) || *q == '_'))
        return 0;
    *symbol = copy_string(token);
    return *symbol != NULL;
  }

  errno = 0;
  long long parsed = strtoll(p, NULL, base);
  if (errno == ERANGE) return 0;
  if (negative) parsed = -parsed;
  if (parsed < INT32_MIN || parsed > (long long)UINT32_MAX) return 0;
  *value = (int32_t)(uint32_t)parsed;
  return 1;
}

// Recognizes the address-register memory modes:  (An)  (An)+  -(An)
// Returns 0 if `tok` isn't an attempt at one (it doesn't start with '(' or
// "-("), 1 and sets *type / *reg (An = 8..15) if it is valid, or -1 if it
// looks like one but is malformed. Spaces inside the token aren't allowed
// (the tokenizer splits on them), and data registers can't be used.
static int parse_indirect(const char *tok, OperandType *type, int *reg) {
  const char *p = tok;
  int pre = 0;
  if (p[0] == '-' && p[1] == '(') {
    pre = 1;
    p++;
  }
  if (p[0] != '(')
    return 0;

  char name[3] = {p[1], p[1] ? p[2] : '\0', '\0'};
  int r;
  if (!parse_register(name, &r) || r < 8 || p[3] != ')')
    return -1;

  const char *tail = p + 4;
  if (pre) {
    if (*tail != '\0')
      return -1;
    *type = OPERAND_PREDEC;
  } else if (*tail == '\0') {
    *type = OPERAND_IND;
  } else if (tail[0] == '+' && tail[1] == '\0') {
    *type = OPERAND_POSTINC;
  } else {
    return -1;
  }
  *reg = r;
  return 1;
}

// Recognizes the displacement mode  d(An):  a number (decimal, $hex, 0xhex, optional
// sign) or an EQU constant name, then "(An)" -- no spaces anywhere in the token.
// Returns 0 if `tok` isn't an attempt at one (no '(' after a first character),
// 1 and sets *disp / *symbol / *reg on success, -1 if malformed.
static int parse_displacement(const char *tok, int32_t *disp, const char **symbol, int *reg) {
  const char *open = strchr(tok, '(');
  if (!open || open == tok)
    return 0;
  if (open[1] == '\0' || open[2] == '\0' || open[3] != ')' || open[4] != '\0')
    return -1;
  char name[3] = {open[1], open[2], '\0'};
  int r;
  if (!parse_register(name, &r) || r < 8)
    return -1;
  char prefix[48];
  size_t n = (size_t)(open - tok);
  if (n >= sizeof prefix)
    return -1;
  memcpy(prefix, tok, n);
  prefix[n] = '\0';
  if (!parse_immediate(prefix, disp, symbol))
    return -1;
  *reg = r;
  return 1;
}

// Simple error reporting
static void report_error(size_t line, size_t col, const char *msg) {
  fprintf(stderr, "Error in %s at line %zu, column %zu: %s\n", g_src_file, line, col, msg);
}

void strip_comment(char *line) {
  // A ';' starts a comment unless it sits inside a '...' or "..." string
  // (dc.b "a;b"). A doubled delimiter inside a string just closes and
  // reopens it, so plain toggling handles that too.
  char quote = '\0';
  for (char *p = line; *p; p++) {
    if (quote) {
      if (*p == quote)
        quote = '\0';
    } else if (*p == '"' || *p == '\'') {
      quote = *p;
    } else if (*p == ';') {
      *p = '\0';
      break;
    }
  }

  // Trim trailing whitespace, including the newline fgets() leaves in.
  size_t len = strlen(line);
  while (len > 0 && isspace((unsigned char)line[len - 1])) {
    line[--len] = '\0';
  }
}

const OpcodeEntry *parse_line(const char *line, size_t line_num) {

  char mnemonic[32];
  int mnemonic_end = 0;
  int n = sscanf(line, "%31s%n", mnemonic, &mnemonic_end);
  if (n != 1) {
    report_error(line_num, 1, "Empty or invalid line");
    return NULL;
  }

  // Lookup mnemonic
  const OpcodeEntry *entry = lookup_opcode(mnemonic);

  if (!entry) {
    report_error(line_num, 1, "Unknown mnemonic");
    return NULL;
  }

  // Validate operand count for zero-operand instructions (e.g. RTS, RET)
  if (entry->operand_count == 0) {
    char extra[32];
    if (sscanf(line + mnemonic_end, "%31s", extra) == 1) {
      report_error(line_num, (size_t)(mnemonic_end + 2),
                   "instruction does not take operands");
      return NULL;
    }
  }
  // Future: add MOVE, ADD, etc. with operand validation

  return entry;
}

int parse_size_suffix(const char *line, const OpcodeEntry *entry, OpSize *size,
                      size_t line_num) {
  *size = SIZE_UNSPEC;

  const char *start = line;
  while (*start && isspace((unsigned char)*start))
    start++;
  const char *end = start;
  while (*end && !isspace((unsigned char)*end))
    end++;

  const char *dot = NULL;
  for (const char *q = start; q < end; q++)
    if (*q == '.')
      dot = q;
  if (!dot)
    return 1;

  size_t col = (size_t)(start - line) + 1;
  char c = (dot + 2 == end) ? (char)tolower((unsigned char)dot[1]) : '\0';
  OpSize s = c == 'b' ? SIZE_B : c == 'w' ? SIZE_W : c == 'l' ? SIZE_L : SIZE_UNSPEC;
  if (s == SIZE_UNSPEC) {
    report_error(line_num, col, "Invalid size suffix (use .b, .w or .l)");
    return 0;
  }
  if (!(entry->size_mask & (1u << (s - 1)))) {
    report_error(line_num, col,
                 "this instruction does not accept that size on this target");
    return 0;
  }
  *size = s;
  return 1;
}

// Very simple tokenizer for demo purposes
/* Reject missing operands around top-level commas before tokenization.
   Commas inside parentheses belong to the operand (for example, 6501
   indexed-indirect syntax), but Z80 operand lists use commas only between
   complete operands. */
static int z80_has_empty_operand(const char *line)
{
  const char *p = line;
  while (*p && isspace((unsigned char)*p))
    p++;
  while (*p && !isspace((unsigned char)*p))
    p++;
  while (*p && isspace((unsigned char)*p))
    p++;

  int depth = 0;
  int have_operand = 0;
  int saw_comma = 0;
  for (; *p; p++)
  {
    if (*p == '(')
    {
      depth++;
      have_operand = 1;
    }
    else if (*p == ')')
    {
      if (depth > 0)
        depth--;
      have_operand = 1;
    }
    else if (*p == ',' && depth == 0)
    {
      if (!have_operand)
        return 1;
      have_operand = 0;
      saw_comma = 1;
    }
    else if (!isspace((unsigned char)*p))
    {
      have_operand = 1;
    }
  }
  return saw_comma && !have_operand;
}

size_t extract_operands(const char *line, Operand *ops, size_t max_ops) {
  size_t count = 0;

  /* Do not let the tokenizer silently discard empty Z80 operands. */
  if (is_z80_arch() && z80_has_empty_operand(line))
    return max_ops + 1;

  // Find where the operand list starts: skip any leading indentation,
  // then skip the mnemonic itself (the run of non-whitespace characters),
  // then skip the whitespace that separates it from the operands.
  //
  // The previous approach ("the first space in the whole line") broke on
  // any leading indentation before the mnemonic -- that first space would
  // be one of the indentation characters, not the one after the mnemonic,
  // so the mnemonic itself got glued onto the first operand into one
  // unrecognizable token.
  const char *p = line;
  while (*p && isspace((unsigned char)*p))
    p++;
  while (*p && !isspace((unsigned char)*p))
    p++;
  while (*p && isspace((unsigned char)*p))
    p++;
  if (!*p)
    return 0;

  char mnemonic[32] = "";
  const char *mnemonic_start = line;
  while (*mnemonic_start && isspace((unsigned char)*mnemonic_start))
    mnemonic_start++;
  size_t mnemonic_len = strcspn(mnemonic_start, " \t");
  if (mnemonic_len >= sizeof(mnemonic))
    mnemonic_len = sizeof(mnemonic) - 1;
  memcpy(mnemonic, mnemonic_start, mnemonic_len);
  mnemonic[mnemonic_len] = '\0';

  /* Leave room for the longest supported symbol plus indexed-memory syntax. */
  char token[128];
  while (*p && count < max_ops) {
    int paren_depth = 0;

    // skip white spaces and commas between tokens
    while (*p != '\0' && (isspace((unsigned char)*p) || (*p == ',' && paren_depth == 0))) {
      if (*p == '(')
        paren_depth++;
      if (*p == ')')
        paren_depth--;
      p++;
    }
    if (*p == '\0')
      break;

    // copy token until comma at top level, whitespace, or end. Commas inside
    // parentheses are part of the operand (e.g. 6501 indirect-indexed mode).
    size_t len = 0;
    while (*p && (paren_depth > 0 || *p != ',') && !isspace((unsigned char)*p) &&
           len < sizeof(token) - 1) {
      if (*p == '(')
        paren_depth++;
      else if (*p == ')')
        paren_depth--;
      token[len++] = *p++;
    }
    if (is_6501_arch() && len + 2 < sizeof(token) && len > 0 &&
        token[0] == '(' && paren_depth == 0) {
      /* The indexed-indirect form places its comma inside the parentheses;
         indirect-indexed places it after them. Accept whitespace around the
         latter comma just as we do for ordinary indexed operands. */
      const char *suffix = p;
      while (*suffix && isspace((unsigned char)*suffix))
        suffix++;
      if (*suffix == ',') {
        const char *index = suffix + 1;
        while (*index && isspace((unsigned char)*index))
          index++;
        if ((tolower((unsigned char)*index) == 'x' ||
             tolower((unsigned char)*index) == 'y') &&
            (index[1] == '\0' || index[1] == ',' ||
             isspace((unsigned char)index[1]))) {
          token[len++] = ',';
          token[len++] = *index;
          p = index + 1;
        }
      }
    }
    token[len] = '\0';
    if (len == 0)
      break;

    ops[count].symbol = NULL;
    ops[count].is_immediate_prefix = false;
    ops[count].is_indirect = false;

    // classify operand
    int reg;
    int disp_kind;
    int reglist;
    OperandType mem_type;
    ops[count].disp = 0;
    int ind = is_z80_arch() ? 0 : parse_indirect(token, &mem_type, &reg);
    if (is_6501_arch() && parse_6501_indirect(token, &ops[count])) {
      /* handled separately */
    } else if (ind == 1) {
      ops[count].type = mem_type;
      ops[count].value.reg = reg;
    } else if (ind == -1) {
      ops[count].type = OPERAND_BAD;
      ops[count].value.label = copy_string(token);
    } else if (is_z80_arch() && parse_z80_memory(token, &ops[count])) {
      /* handled separately */
    } else if (is_6501_arch() && parse_6501_register(token, &reg)) {
      ops[count].type = OPERAND_REGISTER;
      ops[count].value.reg = reg;
    } else if (is_z80_arch() && count == 0 &&
               (strcasecmp(mnemonic, "JR") == 0 ||
                strcasecmp(mnemonic, "JP") == 0 ||
                strcasecmp(mnemonic, "CALL") == 0 ||
                strcasecmp(mnemonic, "RET") == 0) &&
               parse_z80_condition(token, &reg)) {
      ops[count].type = OPERAND_REGISTER;
      ops[count].value.reg = reg;
    } else if (is_z80_arch() && parse_z80_register(token, &reg)) {
      ops[count].type = OPERAND_REGISTER;
      ops[count].value.reg = reg;
    } else if (is_z80_arch() && parse_z80_number(token, &ops[count].value.imm, &ops[count].symbol)) {
      ops[count].type = OPERAND_IMMEDIATE;
    } else if (!is_6501_arch() && parse_register(token, &reg)) {
      ops[count].type = OPERAND_REGISTER;
      ops[count].value.reg = reg;
    } else if ((reglist = parse_reglist(token, &ops[count].value.imm)) != 0) {
      ops[count].type = reglist == 1 ? OPERAND_REGLIST : OPERAND_BAD;
      if (reglist != 1)
        ops[count].value.label = copy_string(token);
    } else if ((disp_kind = parse_displacement(token, &ops[count].disp, &ops[count].symbol, &reg)) != 0) {
      if (disp_kind == 1) {
        ops[count].type = OPERAND_DISP;
        ops[count].value.reg = reg;
      } else {
        ops[count].type = OPERAND_BAD;
        ops[count].value.label = copy_string(token);
      }
    } else if (token[0] == '#') {
      ops[count].type = OPERAND_IMMEDIATE;
      ops[count].is_immediate_prefix = true;
      ops[count].value.imm = 0;
      if (!parse_immediate(token + 1, &ops[count].value.imm,
                         &ops[count].symbol)) {
        ops[count].type = OPERAND_BAD;
        ops[count].value.label = copy_string(token);
      }
    } else if (is_6501_arch() && parse_immediate(token, &ops[count].value.imm, &ops[count].symbol)) {
      ops[count].type = OPERAND_IMMEDIATE;
      ops[count].is_immediate_prefix = false;
    } else {
      ops[count].type = OPERAND_LABEL;
      ops[count].value.label = copy_string(token);
    }

    count++;
  }

  /* The caller allocates exactly max_ops slots. If anything remains after
     those slots are filled, report one extra operand without writing past
     the caller's array; the caller only needs to know that the count is too
     large. */
  if (count == max_ops)
  {
    while (*p && isspace((unsigned char)*p))
      p++;
    if (*p)
      return max_ops + 1;
  }

  return count;
}

// Recognizes a register name: exactly "D0".."D7" or "A0".."A7" (either
// case). Returns 1 and sets *reg (Dn = 0..7, An = 8..15) on success.
static int parse_register(const char *s, int *reg) {
  if (!s[0] || !s[1] || s[2] != '\0')
    return 0;
  if (s[1] < '0' || s[1] > '7')
    return 0;
  int n = s[1] - '0';
  if (s[0] == 'D' || s[0] == 'd') {
    *reg = n;
    return 1;
  }
  if (s[0] == 'A' || s[0] == 'a') {
    *reg = 8 + n;
    return 1;
  }
  return 0;
}

// MOVEM register list: registers and ascending ranges of one kind, joined by '/',
// e.g. "d0-d3/a0/a2-a4". Returns 1 and the mask (bit n = register n, D0-D7 = 0-7,
// A0-A7 = 8-15), 0 when the token is not a list at all (no '/' or '-' between
// register names), or -1 for a malformed one.
static int parse_reglist(const char *tok, int32_t *mask) {
  int reg;
  if (!tok[0] || !tok[1] || (tok[2] != '/' && tok[2] != '-') || !(tok[0] == 'D' || tok[0] == 'd' || tok[0] == 'A' || tok[0] == 'a'))
    return 0;
  char first[3] = {tok[0], tok[1], '\0'};
  if (!parse_register(first, &reg))
    return 0;
  int32_t m = 0;
  const char *p = tok;
  while (*p) {
    char a[3] = {p[0], p[0] ? p[1] : '\0', '\0'};
    int lo, hi;
    if (!a[1] || !parse_register(a, &lo))
      return -1;
    hi = lo;
    p += 2;
    if (*p == '-') {
      char b[3] = {p[1], p[1] ? p[2] : '\0', '\0'};
      if (!b[1] || !parse_register(b, &hi) || (hi >> 3) != (lo >> 3) || hi < lo)
        return -1;
      p += 3;
    }
    for (int r = lo; r <= hi; r++)
      m |= 1 << r;
    if (*p == '/')
      p++;
    else if (*p)
      return -1;
    else
      break;
    if (!*p)
      return -1;
  }
  *mask = m;
  return 1;
}

static int is_register_name(const char *s) {
  int reg;
  return parse_register(s, &reg);
}

// Label names: start with a letter or '_', then letters, digits or '_'.
// Register names are rejected so a label can never be shadowed by the
// register classification in extract_operands().
static int is_valid_label_name(const char *s) {
  if (!(isalpha((unsigned char)s[0]) || s[0] == '_'))
    return 0;
  for (const char *p = s + 1; *p; p++) {
    if (!(isalnum((unsigned char)*p) || *p == '_'))
      return 0;
  }
  return !is_register_name(s);
}

const char *split_label(const char *line, char *label_out, size_t label_size,
                        size_t line_num) {
  label_out[0] = '\0';

  // Skip indentation; `start` is the first token's first character.
  const char *start = line;
  while (*start && isspace((unsigned char)*start))
    start++;

  // First token = run of non-whitespace characters.
  const char *end = start;
  while (*end && !isspace((unsigned char)*end))
    end++;
  size_t len = (size_t)(end - start);
  if (len == 0)
    return start; // empty line; parse_line() will complain

  /* Preserve the complete token so overlong labels are rejected rather than
     silently truncated into a different, valid symbol name. */
  char first[256];
  if (len >= sizeof first) {
    report_error(line_num, (size_t)(start - line) + 1, "Invalid label name");
    return NULL;
  }
  memcpy(first, start, len);
  first[len] = '\0';

  // Case 1: trailing colon forces label parsing (so "move:" is legal).
  if (first[len - 1] == ':') {
    first[len - 1] = '\0';
    if (!is_valid_label_name(first) || strlen(first) >= label_size) {
      report_error(line_num, (size_t)(start - line) + 1, "Invalid label name");
      return NULL;
    }
    strcpy(label_out, first);
    const char *rest = end;
    while (*rest && isspace((unsigned char)*rest))
      rest++;
    return rest;
  }

  // Case 2: first token is a mnemonic or directive -> no label.
  if (lookup_opcode(first) || directive_is(first))
    return start;

  // Case 3: not a mnemonic, but the second token is -> colon-less label.
  const char *second = end;
  while (*second && isspace((unsigned char)*second))
    second++;
  const char *second_end = second;
  while (*second_end && !isspace((unsigned char)*second_end))
    second_end++;
  size_t len2 = (size_t)(second_end - second);

  if (len2 > 0 && len2 < 32) {
    char tok[32];
    memcpy(tok, second, len2);
    tok[len2] = '\0';
    if (lookup_opcode(tok) || directive_is(tok)) {
      if (!is_valid_label_name(first) || strlen(first) >= label_size) {
        report_error(line_num, (size_t)(start - line) + 1,
                     "Invalid label name");
        return NULL;
      }
      strcpy(label_out, first);
      return second;
    }
  }

  // Case 4: no label; let parse_line() report "Unknown mnemonic".
  return start;
} || isdigit((unsigned char)token[0]))) {
      ops[count].type = OPERAND_IMMEDIATE;
      ops[count].value.imm = 0;
      ops[count].symbol = copy_string(token);
      ops[count].is_immediate_prefix = false;
    } else {
      ops[count].type = OPERAND_LABEL;
      ops[count].value.label = copy_string(token);
    }

    count++;
  }

  /* The caller allocates exactly max_ops slots. If anything remains after
     those slots are filled, report one extra operand without writing past
     the caller's array; the caller only needs to know that the count is too
     large. */
  if (count == max_ops)
  {
    while (*p && isspace((unsigned char)*p))
      p++;
    if (*p)
      return max_ops + 1;
  }

  return count;
}

// Recognizes a register name: exactly "D0".."D7" or "A0".."A7" (either
// case). Returns 1 and sets *reg (Dn = 0..7, An = 8..15) on success.
static int parse_register(const char *s, int *reg) {
  if (!s[0] || !s[1] || s[2] != '\0')
    return 0;
  if (s[1] < '0' || s[1] > '7')
    return 0;
  int n = s[1] - '0';
  if (s[0] == 'D' || s[0] == 'd') {
    *reg = n;
    return 1;
  }
  if (s[0] == 'A' || s[0] == 'a') {
    *reg = 8 + n;
    return 1;
  }
  return 0;
}

// MOVEM register list: registers and ascending ranges of one kind, joined by '/',
// e.g. "d0-d3/a0/a2-a4". Returns 1 and the mask (bit n = register n, D0-D7 = 0-7,
// A0-A7 = 8-15), 0 when the token is not a list at all (no '/' or '-' between
// register names), or -1 for a malformed one.
static int parse_reglist(const char *tok, int32_t *mask) {
  int reg;
  if (!tok[0] || !tok[1] || (tok[2] != '/' && tok[2] != '-') || !(tok[0] == 'D' || tok[0] == 'd' || tok[0] == 'A' || tok[0] == 'a'))
    return 0;
  char first[3] = {tok[0], tok[1], '\0'};
  if (!parse_register(first, &reg))
    return 0;
  int32_t m = 0;
  const char *p = tok;
  while (*p) {
    char a[3] = {p[0], p[0] ? p[1] : '\0', '\0'};
    int lo, hi;
    if (!a[1] || !parse_register(a, &lo))
      return -1;
    hi = lo;
    p += 2;
    if (*p == '-') {
      char b[3] = {p[1], p[1] ? p[2] : '\0', '\0'};
      if (!b[1] || !parse_register(b, &hi) || (hi >> 3) != (lo >> 3) || hi < lo)
        return -1;
      p += 3;
    }
    for (int r = lo; r <= hi; r++)
      m |= 1 << r;
    if (*p == '/')
      p++;
    else if (*p)
      return -1;
    else
      break;
    if (!*p)
      return -1;
  }
  *mask = m;
  return 1;
}

static int is_register_name(const char *s) {
  int reg;
  return parse_register(s, &reg);
}

// Label names: start with a letter or '_', then letters, digits or '_'.
// Register names are rejected so a label can never be shadowed by the
// register classification in extract_operands().
static int is_valid_label_name(const char *s) {
  if (!(isalpha((unsigned char)s[0]) || s[0] == '_'))
    return 0;
  for (const char *p = s + 1; *p; p++) {
    if (!(isalnum((unsigned char)*p) || *p == '_'))
      return 0;
  }
  return !is_register_name(s);
}

const char *split_label(const char *line, char *label_out, size_t label_size,
                        size_t line_num) {
  label_out[0] = '\0';

  // Skip indentation; `start` is the first token's first character.
  const char *start = line;
  while (*start && isspace((unsigned char)*start))
    start++;

  // First token = run of non-whitespace characters.
  const char *end = start;
  while (*end && !isspace((unsigned char)*end))
    end++;
  size_t len = (size_t)(end - start);
  if (len == 0)
    return start; // empty line; parse_line() will complain

  /* Preserve the complete token so overlong labels are rejected rather than
     silently truncated into a different, valid symbol name. */
  char first[256];
  if (len >= sizeof first) {
    report_error(line_num, (size_t)(start - line) + 1, "Invalid label name");
    return NULL;
  }
  memcpy(first, start, len);
  first[len] = '\0';

  // Case 1: trailing colon forces label parsing (so "move:" is legal).
  if (first[len - 1] == ':') {
    first[len - 1] = '\0';
    if (!is_valid_label_name(first) || strlen(first) >= label_size) {
      report_error(line_num, (size_t)(start - line) + 1, "Invalid label name");
      return NULL;
    }
    strcpy(label_out, first);
    const char *rest = end;
    while (*rest && isspace((unsigned char)*rest))
      rest++;
    return rest;
  }

  // Case 2: first token is a mnemonic or directive -> no label.
  if (lookup_opcode(first) || directive_is(first))
    return start;

  // Case 3: not a mnemonic, but the second token is -> colon-less label.
  const char *second = end;
  while (*second && isspace((unsigned char)*second))
    second++;
  const char *second_end = second;
  while (*second_end && !isspace((unsigned char)*second_end))
    second_end++;
  size_t len2 = (size_t)(second_end - second);

  if (len2 > 0 && len2 < 32) {
    char tok[32];
    memcpy(tok, second, len2);
    tok[len2] = '\0';
    if (lookup_opcode(tok) || directive_is(tok)) {
      if (!is_valid_label_name(first) || strlen(first) >= label_size) {
        report_error(line_num, (size_t)(start - line) + 1,
                     "Invalid label name");
        return NULL;
      }
      strcpy(label_out, first);
      return second;
    }
  }

  // Case 4: no label; let parse_line() report "Unknown mnemonic".
  return start;
} || isdigit((unsigned char)token[0]))) {
    *symbol = copy_string(token);
    return *symbol != NULL;
  }
  return 0;
}

static int parse_z80_register(const char *s, int *reg)
{
  static const struct { const char *name; int code; } regs[] = {
      {"B", 0}, {"C", 1}, {"D", 2}, {"E", 3}, {"H", 4}, {"L", 5}, {"A", 7},
      {"F", 6}, {"AF", 0x10}, {"BC", 0x11}, {"DE", 0x12}, {"HL", 0x13},
      {"SP", 0x14}, {"I", 0x15}, {"R", 0x16}, {"AF\'", 0x1D},
      {"IX", 0x17}, {"IY", 0x18},
  };
  if (!s || !*s)
    return 0;
  for (size_t i = 0; i < sizeof(regs) / sizeof(regs[0]); i++)
  {
    size_t len = strlen(regs[i].name);
    if (strlen(s) != len)
      continue;
    if (strcasecmp(s, regs[i].name) == 0)
    {
      *reg = regs[i].code;
      return 1;
    }
  }
  return 0;
}


static int parse_z80_condition(const char *s, int *condition)
{
  static const struct { const char *name; int code; } conditions[] = {
      {"NZ", 0x30}, {"Z", 0x31}, {"NC", 0x32}, {"C", 0x33},
      {"PO", 0x34}, {"PE", 0x35}, {"P", 0x36}, {"M", 0x37}
  };
  for (size_t i = 0; i < sizeof(conditions) / sizeof(conditions[0]); i++)
    if (strcasecmp(s, conditions[i].name) == 0)
    {
      *condition = conditions[i].code;
      return 1;
    }
  return 0;
}

static int parse_z80_memory(const char *token, Operand *op)
{
  size_t len = strlen(token);
  if (len < 3 || token[0] != '(' || token[len - 1] != ')')
    return 0;

  char inner[128];
  size_t n = len - 2;
  if (n >= sizeof(inner))
    return 0;
  memcpy(inner, token + 1, n);
  inner[n] = '\0';

  /* IX/IY indexed memory: (IX), (IX+disp), (IX-disp), and IY equivalents.
     Keep the index-register identity in value.reg; main.c resolves symbolic
     EQU displacements in pass 2. */
  if (toupper((unsigned char)inner[0]) == 'I' &&
      (toupper((unsigned char)inner[1]) == 'X' ||
       toupper((unsigned char)inner[1]) == 'Y'))
  {
    int index_reg = toupper((unsigned char)inner[1]) == 'X' ? 0x24 : 0x25;
    const char *tail = inner + 2;
    int sign = 1;
    if (*tail == '+' || *tail == '-')
    {
      if (*tail == '-') sign = -1;
      tail++;
      if (!*tail) return 0;
    }
    else if (*tail)
      return 0;

    int32_t disp = 0;
    const char *symbol = NULL;
    if (*tail && !parse_z80_number(tail, &disp, &symbol))
      return 0;
    op->type = OPERAND_DISP;
    op->disp = symbol ? sign : disp * sign;
    op->value.reg = index_reg;
    op->symbol = symbol ? copy_string(symbol) : NULL;
    op->is_indirect = true;
    return 1;
  }

  if (strcasecmp(inner, "SP") == 0)
  {
    op->type = OPERAND_REGISTER;
    op->value.reg = 0x26;
    op->is_indirect = true;
    return 1;
  }
  if (strcasecmp(inner, "HL") == 0)
  {
    op->type = OPERAND_REGISTER;
    op->value.reg = 0x20;
    op->is_indirect = true;
    return 1;
  }
  if (strcasecmp(inner, "BC") == 0)
  {
    op->type = OPERAND_REGISTER;
    op->value.reg = 0x21;
    op->is_indirect = true;
    return 1;
  }
  if (strcasecmp(inner, "DE") == 0)
  {
    op->type = OPERAND_REGISTER;
    op->value.reg = 0x22;
    op->is_indirect = true;
    return 1;
  }
  if (strcasecmp(inner, "C") == 0)
  {
    op->type = OPERAND_REGISTER;
    op->value.reg = 0x23;
    op->is_indirect = true;
    return 1;
  }

  int32_t imm = 0;
  const char *symbol = NULL;
  if (parse_z80_number(inner, &imm, &symbol))
  {
    op->type = OPERAND_IMMEDIATE;
    op->value.imm = imm;
    op->symbol = symbol ? copy_string(symbol) : NULL;
    op->is_indirect = true;
    return 1;
  }
  if (isalpha((unsigned char)inner[0]) || inner[0] == '_')
  {
    for (const char *p = inner + 1; *p; p++)
      if (!(isalnum((unsigned char)*p) || *p == '_'))
        return 0;
    op->type = OPERAND_IMMEDIATE;
    op->value.imm = 0;
    op->symbol = copy_string(inner);
    op->is_indirect = true;
    return 1;
  }
  return 0;
}

// malloc-based copy (strdup isn't standard C).
static char *copy_string(const char *s) {
  size_t n = strlen(s) + 1;
  char *p = malloc(n);
  if (p)
    memcpy(p, s, n);
  return p;
}

static int parse_immediate(const char *token, int32_t *value,
                           const char **symbol) {
  const char *p = token;
  int negative = 0;
  *symbol = NULL;
  if (*p == '-' || *p == '+') {
    negative = *p == '-';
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
  if (!*p) return 0;

  int numeric = 1;
  for (const char *q = p; *q; q++)
    if (base == 16 ? !isxdigit((unsigned char)*q) : !isdigit((unsigned char)*q))
      numeric = 0;
  if (!numeric) {
    if (negative || !(isalpha((unsigned char)token[0]) || token[0] == '_'))
      return 0;
    for (const char *q = token + 1; *q; q++)
      if (!(isalnum((unsigned char)*q) || *q == '_'))
        return 0;
    *symbol = copy_string(token);
    return *symbol != NULL;
  }

  errno = 0;
  long long parsed = strtoll(p, NULL, base);
  if (errno == ERANGE) return 0;
  if (negative) parsed = -parsed;
  if (parsed < INT32_MIN || parsed > (long long)UINT32_MAX) return 0;
  *value = (int32_t)(uint32_t)parsed;
  return 1;
}

// Recognizes the address-register memory modes:  (An)  (An)+  -(An)
// Returns 0 if `tok` isn't an attempt at one (it doesn't start with '(' or
// "-("), 1 and sets *type / *reg (An = 8..15) if it is valid, or -1 if it
// looks like one but is malformed. Spaces inside the token aren't allowed
// (the tokenizer splits on them), and data registers can't be used.
static int parse_indirect(const char *tok, OperandType *type, int *reg) {
  const char *p = tok;
  int pre = 0;
  if (p[0] == '-' && p[1] == '(') {
    pre = 1;
    p++;
  }
  if (p[0] != '(')
    return 0;

  char name[3] = {p[1], p[1] ? p[2] : '\0', '\0'};
  int r;
  if (!parse_register(name, &r) || r < 8 || p[3] != ')')
    return -1;

  const char *tail = p + 4;
  if (pre) {
    if (*tail != '\0')
      return -1;
    *type = OPERAND_PREDEC;
  } else if (*tail == '\0') {
    *type = OPERAND_IND;
  } else if (tail[0] == '+' && tail[1] == '\0') {
    *type = OPERAND_POSTINC;
  } else {
    return -1;
  }
  *reg = r;
  return 1;
}

// Recognizes the displacement mode  d(An):  a number (decimal, $hex, 0xhex, optional
// sign) or an EQU constant name, then "(An)" -- no spaces anywhere in the token.
// Returns 0 if `tok` isn't an attempt at one (no '(' after a first character),
// 1 and sets *disp / *symbol / *reg on success, -1 if malformed.
static int parse_displacement(const char *tok, int32_t *disp, const char **symbol, int *reg) {
  const char *open = strchr(tok, '(');
  if (!open || open == tok)
    return 0;
  if (open[1] == '\0' || open[2] == '\0' || open[3] != ')' || open[4] != '\0')
    return -1;
  char name[3] = {open[1], open[2], '\0'};
  int r;
  if (!parse_register(name, &r) || r < 8)
    return -1;
  char prefix[48];
  size_t n = (size_t)(open - tok);
  if (n >= sizeof prefix)
    return -1;
  memcpy(prefix, tok, n);
  prefix[n] = '\0';
  if (!parse_immediate(prefix, disp, symbol))
    return -1;
  *reg = r;
  return 1;
}

// Simple error reporting
static void report_error(size_t line, size_t col, const char *msg) {
  fprintf(stderr, "Error in %s at line %zu, column %zu: %s\n", g_src_file, line, col, msg);
}

void strip_comment(char *line) {
  // A ';' starts a comment unless it sits inside a '...' or "..." string
  // (dc.b "a;b"). A doubled delimiter inside a string just closes and
  // reopens it, so plain toggling handles that too.
  char quote = '\0';
  for (char *p = line; *p; p++) {
    if (quote) {
      if (*p == quote)
        quote = '\0';
    } else if (*p == '"' || *p == '\'') {
      quote = *p;
    } else if (*p == ';') {
      *p = '\0';
      break;
    }
  }

  // Trim trailing whitespace, including the newline fgets() leaves in.
  size_t len = strlen(line);
  while (len > 0 && isspace((unsigned char)line[len - 1])) {
    line[--len] = '\0';
  }
}

const OpcodeEntry *parse_line(const char *line, size_t line_num) {

  char mnemonic[32];
  int mnemonic_end = 0;
  int n = sscanf(line, "%31s%n", mnemonic, &mnemonic_end);
  if (n != 1) {
    report_error(line_num, 1, "Empty or invalid line");
    return NULL;
  }

  // Lookup mnemonic
  const OpcodeEntry *entry = lookup_opcode(mnemonic);

  if (!entry) {
    report_error(line_num, 1, "Unknown mnemonic");
    return NULL;
  }

  // Validate operand count for zero-operand instructions (e.g. RTS, RET)
  if (entry->operand_count == 0) {
    char extra[32];
    if (sscanf(line + mnemonic_end, "%31s", extra) == 1) {
      report_error(line_num, (size_t)(mnemonic_end + 2),
                   "instruction does not take operands");
      return NULL;
    }
  }
  // Future: add MOVE, ADD, etc. with operand validation

  return entry;
}

int parse_size_suffix(const char *line, const OpcodeEntry *entry, OpSize *size,
                      size_t line_num) {
  *size = SIZE_UNSPEC;

  const char *start = line;
  while (*start && isspace((unsigned char)*start))
    start++;
  const char *end = start;
  while (*end && !isspace((unsigned char)*end))
    end++;

  const char *dot = NULL;
  for (const char *q = start; q < end; q++)
    if (*q == '.')
      dot = q;
  if (!dot)
    return 1;

  size_t col = (size_t)(start - line) + 1;
  char c = (dot + 2 == end) ? (char)tolower((unsigned char)dot[1]) : '\0';
  OpSize s = c == 'b' ? SIZE_B : c == 'w' ? SIZE_W : c == 'l' ? SIZE_L : SIZE_UNSPEC;
  if (s == SIZE_UNSPEC) {
    report_error(line_num, col, "Invalid size suffix (use .b, .w or .l)");
    return 0;
  }
  if (!(entry->size_mask & (1u << (s - 1)))) {
    report_error(line_num, col,
                 "this instruction does not accept that size on this target");
    return 0;
  }
  *size = s;
  return 1;
}

// Very simple tokenizer for demo purposes
/* Reject missing operands around top-level commas before tokenization.
   Commas inside parentheses belong to the operand (for example, 6501
   indexed-indirect syntax), but Z80 operand lists use commas only between
   complete operands. */
static int z80_has_empty_operand(const char *line)
{
  const char *p = line;
  while (*p && isspace((unsigned char)*p))
    p++;
  while (*p && !isspace((unsigned char)*p))
    p++;
  while (*p && isspace((unsigned char)*p))
    p++;

  int depth = 0;
  int have_operand = 0;
  int saw_comma = 0;
  for (; *p; p++)
  {
    if (*p == '(')
    {
      depth++;
      have_operand = 1;
    }
    else if (*p == ')')
    {
      if (depth > 0)
        depth--;
      have_operand = 1;
    }
    else if (*p == ',' && depth == 0)
    {
      if (!have_operand)
        return 1;
      have_operand = 0;
      saw_comma = 1;
    }
    else if (!isspace((unsigned char)*p))
    {
      have_operand = 1;
    }
  }
  return saw_comma && !have_operand;
}

size_t extract_operands(const char *line, Operand *ops, size_t max_ops) {
  size_t count = 0;

  /* Do not let the tokenizer silently discard empty Z80 operands. */
  if (is_z80_arch() && z80_has_empty_operand(line))
    return max_ops + 1;

  // Find where the operand list starts: skip any leading indentation,
  // then skip the mnemonic itself (the run of non-whitespace characters),
  // then skip the whitespace that separates it from the operands.
  //
  // The previous approach ("the first space in the whole line") broke on
  // any leading indentation before the mnemonic -- that first space would
  // be one of the indentation characters, not the one after the mnemonic,
  // so the mnemonic itself got glued onto the first operand into one
  // unrecognizable token.
  const char *p = line;
  while (*p && isspace((unsigned char)*p))
    p++;
  while (*p && !isspace((unsigned char)*p))
    p++;
  while (*p && isspace((unsigned char)*p))
    p++;
  if (!*p)
    return 0;

  char mnemonic[32] = "";
  const char *mnemonic_start = line;
  while (*mnemonic_start && isspace((unsigned char)*mnemonic_start))
    mnemonic_start++;
  size_t mnemonic_len = strcspn(mnemonic_start, " \t");
  if (mnemonic_len >= sizeof(mnemonic))
    mnemonic_len = sizeof(mnemonic) - 1;
  memcpy(mnemonic, mnemonic_start, mnemonic_len);
  mnemonic[mnemonic_len] = '\0';

  /* Leave room for the longest supported symbol plus indexed-memory syntax. */
  char token[128];
  while (*p && count < max_ops) {
    int paren_depth = 0;

    // skip white spaces and commas between tokens
    while (*p != '\0' && (isspace((unsigned char)*p) || (*p == ',' && paren_depth == 0))) {
      if (*p == '(')
        paren_depth++;
      if (*p == ')')
        paren_depth--;
      p++;
    }
    if (*p == '\0')
      break;

    // copy token until comma at top level, whitespace, or end. Commas inside
    // parentheses are part of the operand (e.g. 6501 indirect-indexed mode).
    size_t len = 0;
    while (*p && (paren_depth > 0 || *p != ',') && !isspace((unsigned char)*p) &&
           len < sizeof(token) - 1) {
      if (*p == '(')
        paren_depth++;
      else if (*p == ')')
        paren_depth--;
      token[len++] = *p++;
    }
    if (is_6501_arch() && len + 2 < sizeof(token) && len > 0 &&
        token[0] == '(' && paren_depth == 0) {
      /* The indexed-indirect form places its comma inside the parentheses;
         indirect-indexed places it after them. Accept whitespace around the
         latter comma just as we do for ordinary indexed operands. */
      const char *suffix = p;
      while (*suffix && isspace((unsigned char)*suffix))
        suffix++;
      if (*suffix == ',') {
        const char *index = suffix + 1;
        while (*index && isspace((unsigned char)*index))
          index++;
        if ((tolower((unsigned char)*index) == 'x' ||
             tolower((unsigned char)*index) == 'y') &&
            (index[1] == '\0' || index[1] == ',' ||
             isspace((unsigned char)index[1]))) {
          token[len++] = ',';
          token[len++] = *index;
          p = index + 1;
        }
      }
    }
    token[len] = '\0';
    if (len == 0)
      break;

    ops[count].symbol = NULL;
    ops[count].is_immediate_prefix = false;
    ops[count].is_indirect = false;

    // classify operand
    int reg;
    int disp_kind;
    int reglist;
    OperandType mem_type;
    ops[count].disp = 0;
    int ind = is_z80_arch() ? 0 : parse_indirect(token, &mem_type, &reg);
    if (is_6501_arch() && parse_6501_indirect(token, &ops[count])) {
      /* handled separately */
    } else if (ind == 1) {
      ops[count].type = mem_type;
      ops[count].value.reg = reg;
    } else if (ind == -1) {
      ops[count].type = OPERAND_BAD;
      ops[count].value.label = copy_string(token);
    } else if (is_z80_arch() && parse_z80_memory(token, &ops[count])) {
      /* handled separately */
    } else if (is_6501_arch() && parse_6501_register(token, &reg)) {
      ops[count].type = OPERAND_REGISTER;
      ops[count].value.reg = reg;
    } else if (is_z80_arch() && count == 0 &&
               (strcasecmp(mnemonic, "JR") == 0 ||
                strcasecmp(mnemonic, "JP") == 0 ||
                strcasecmp(mnemonic, "CALL") == 0 ||
                strcasecmp(mnemonic, "RET") == 0) &&
               parse_z80_condition(token, &reg)) {
      ops[count].type = OPERAND_REGISTER;
      ops[count].value.reg = reg;
    } else if (is_z80_arch() && parse_z80_register(token, &reg)) {
      ops[count].type = OPERAND_REGISTER;
      ops[count].value.reg = reg;
    } else if (is_z80_arch() && parse_z80_number(token, &ops[count].value.imm, &ops[count].symbol)) {
      ops[count].type = OPERAND_IMMEDIATE;
    } else if (!is_6501_arch() && parse_register(token, &reg)) {
      ops[count].type = OPERAND_REGISTER;
      ops[count].value.reg = reg;
    } else if ((reglist = parse_reglist(token, &ops[count].value.imm)) != 0) {
      ops[count].type = reglist == 1 ? OPERAND_REGLIST : OPERAND_BAD;
      if (reglist != 1)
        ops[count].value.label = copy_string(token);
    } else if ((disp_kind = parse_displacement(token, &ops[count].disp, &ops[count].symbol, &reg)) != 0) {
      if (disp_kind == 1) {
        ops[count].type = OPERAND_DISP;
        ops[count].value.reg = reg;
      } else {
        ops[count].type = OPERAND_BAD;
        ops[count].value.label = copy_string(token);
      }
    } else if (token[0] == '#') {
      ops[count].type = OPERAND_IMMEDIATE;
      ops[count].is_immediate_prefix = true;
      ops[count].value.imm = 0;
      if (!parse_immediate(token + 1, &ops[count].value.imm,
                         &ops[count].symbol)) {
        ops[count].type = OPERAND_BAD;
        ops[count].value.label = copy_string(token);
      }
    } else if (is_6501_arch() && parse_immediate(token, &ops[count].value.imm, &ops[count].symbol)) {
      ops[count].type = OPERAND_IMMEDIATE;
      ops[count].is_immediate_prefix = false;
    } else {
      ops[count].type = OPERAND_LABEL;
      ops[count].value.label = copy_string(token);
    }

    count++;
  }

  /* The caller allocates exactly max_ops slots. If anything remains after
     those slots are filled, report one extra operand without writing past
     the caller's array; the caller only needs to know that the count is too
     large. */
  if (count == max_ops)
  {
    while (*p && isspace((unsigned char)*p))
      p++;
    if (*p)
      return max_ops + 1;
  }

  return count;
}

// Recognizes a register name: exactly "D0".."D7" or "A0".."A7" (either
// case). Returns 1 and sets *reg (Dn = 0..7, An = 8..15) on success.
static int parse_register(const char *s, int *reg) {
  if (!s[0] || !s[1] || s[2] != '\0')
    return 0;
  if (s[1] < '0' || s[1] > '7')
    return 0;
  int n = s[1] - '0';
  if (s[0] == 'D' || s[0] == 'd') {
    *reg = n;
    return 1;
  }
  if (s[0] == 'A' || s[0] == 'a') {
    *reg = 8 + n;
    return 1;
  }
  return 0;
}

// MOVEM register list: registers and ascending ranges of one kind, joined by '/',
// e.g. "d0-d3/a0/a2-a4". Returns 1 and the mask (bit n = register n, D0-D7 = 0-7,
// A0-A7 = 8-15), 0 when the token is not a list at all (no '/' or '-' between
// register names), or -1 for a malformed one.
static int parse_reglist(const char *tok, int32_t *mask) {
  int reg;
  if (!tok[0] || !tok[1] || (tok[2] != '/' && tok[2] != '-') || !(tok[0] == 'D' || tok[0] == 'd' || tok[0] == 'A' || tok[0] == 'a'))
    return 0;
  char first[3] = {tok[0], tok[1], '\0'};
  if (!parse_register(first, &reg))
    return 0;
  int32_t m = 0;
  const char *p = tok;
  while (*p) {
    char a[3] = {p[0], p[0] ? p[1] : '\0', '\0'};
    int lo, hi;
    if (!a[1] || !parse_register(a, &lo))
      return -1;
    hi = lo;
    p += 2;
    if (*p == '-') {
      char b[3] = {p[1], p[1] ? p[2] : '\0', '\0'};
      if (!b[1] || !parse_register(b, &hi) || (hi >> 3) != (lo >> 3) || hi < lo)
        return -1;
      p += 3;
    }
    for (int r = lo; r <= hi; r++)
      m |= 1 << r;
    if (*p == '/')
      p++;
    else if (*p)
      return -1;
    else
      break;
    if (!*p)
      return -1;
  }
  *mask = m;
  return 1;
}

static int is_register_name(const char *s) {
  int reg;
  return parse_register(s, &reg);
}

// Label names: start with a letter or '_', then letters, digits or '_'.
// Register names are rejected so a label can never be shadowed by the
// register classification in extract_operands().
static int is_valid_label_name(const char *s) {
  if (!(isalpha((unsigned char)s[0]) || s[0] == '_'))
    return 0;
  for (const char *p = s + 1; *p; p++) {
    if (!(isalnum((unsigned char)*p) || *p == '_'))
      return 0;
  }
  return !is_register_name(s);
}

const char *split_label(const char *line, char *label_out, size_t label_size,
                        size_t line_num) {
  label_out[0] = '\0';

  // Skip indentation; `start` is the first token's first character.
  const char *start = line;
  while (*start && isspace((unsigned char)*start))
    start++;

  // First token = run of non-whitespace characters.
  const char *end = start;
  while (*end && !isspace((unsigned char)*end))
    end++;
  size_t len = (size_t)(end - start);
  if (len == 0)
    return start; // empty line; parse_line() will complain

  /* Preserve the complete token so overlong labels are rejected rather than
     silently truncated into a different, valid symbol name. */
  char first[256];
  if (len >= sizeof first) {
    report_error(line_num, (size_t)(start - line) + 1, "Invalid label name");
    return NULL;
  }
  memcpy(first, start, len);
  first[len] = '\0';

  // Case 1: trailing colon forces label parsing (so "move:" is legal).
  if (first[len - 1] == ':') {
    first[len - 1] = '\0';
    if (!is_valid_label_name(first) || strlen(first) >= label_size) {
      report_error(line_num, (size_t)(start - line) + 1, "Invalid label name");
      return NULL;
    }
    strcpy(label_out, first);
    const char *rest = end;
    while (*rest && isspace((unsigned char)*rest))
      rest++;
    return rest;
  }

  // Case 2: first token is a mnemonic or directive -> no label.
  if (lookup_opcode(first) || directive_is(first))
    return start;

  // Case 3: not a mnemonic, but the second token is -> colon-less label.
  const char *second = end;
  while (*second && isspace((unsigned char)*second))
    second++;
  const char *second_end = second;
  while (*second_end && !isspace((unsigned char)*second_end))
    second_end++;
  size_t len2 = (size_t)(second_end - second);

  if (len2 > 0 && len2 < 32) {
    char tok[32];
    memcpy(tok, second, len2);
    tok[len2] = '\0';
    if (lookup_opcode(tok) || directive_is(tok)) {
      if (!is_valid_label_name(first) || strlen(first) >= label_size) {
        report_error(line_num, (size_t)(start - line) + 1,
                     "Invalid label name");
        return NULL;
      }
      strcpy(label_out, first);
      return second;
    }
  }

  // Case 4: no label; let parse_line() report "Unknown mnemonic".
  return start;
} || isdigit((unsigned char)token[1])))
          ops[count].symbol = copy_string(token + 1);
        if (!ops[count].symbol) {
          ops[count].type = OPERAND_BAD;
          ops[count].value.label = copy_string(token);
        }
      }
    } else if (is_6501_arch() && parse_immediate(token, &ops[count].value.imm, &ops[count].symbol)) {
      ops[count].type = OPERAND_IMMEDIATE;
      ops[count].is_immediate_prefix = false;
    } else {
      ops[count].type = OPERAND_LABEL;
      ops[count].value.label = copy_string(token);
    }

    count++;
  }

  /* The caller allocates exactly max_ops slots. If anything remains after
     those slots are filled, report one extra operand without writing past
     the caller's array; the caller only needs to know that the count is too
     large. */
  if (count == max_ops)
  {
    while (*p && isspace((unsigned char)*p))
      p++;
    if (*p)
      return max_ops + 1;
  }

  return count;
}

// Recognizes a register name: exactly "D0".."D7" or "A0".."A7" (either
// case). Returns 1 and sets *reg (Dn = 0..7, An = 8..15) on success.
static int parse_register(const char *s, int *reg) {
  if (!s[0] || !s[1] || s[2] != '\0')
    return 0;
  if (s[1] < '0' || s[1] > '7')
    return 0;
  int n = s[1] - '0';
  if (s[0] == 'D' || s[0] == 'd') {
    *reg = n;
    return 1;
  }
  if (s[0] == 'A' || s[0] == 'a') {
    *reg = 8 + n;
    return 1;
  }
  return 0;
}

// MOVEM register list: registers and ascending ranges of one kind, joined by '/',
// e.g. "d0-d3/a0/a2-a4". Returns 1 and the mask (bit n = register n, D0-D7 = 0-7,
// A0-A7 = 8-15), 0 when the token is not a list at all (no '/' or '-' between
// register names), or -1 for a malformed one.
static int parse_reglist(const char *tok, int32_t *mask) {
  int reg;
  if (!tok[0] || !tok[1] || (tok[2] != '/' && tok[2] != '-') || !(tok[0] == 'D' || tok[0] == 'd' || tok[0] == 'A' || tok[0] == 'a'))
    return 0;
  char first[3] = {tok[0], tok[1], '\0'};
  if (!parse_register(first, &reg))
    return 0;
  int32_t m = 0;
  const char *p = tok;
  while (*p) {
    char a[3] = {p[0], p[0] ? p[1] : '\0', '\0'};
    int lo, hi;
    if (!a[1] || !parse_register(a, &lo))
      return -1;
    hi = lo;
    p += 2;
    if (*p == '-') {
      char b[3] = {p[1], p[1] ? p[2] : '\0', '\0'};
      if (!b[1] || !parse_register(b, &hi) || (hi >> 3) != (lo >> 3) || hi < lo)
        return -1;
      p += 3;
    }
    for (int r = lo; r <= hi; r++)
      m |= 1 << r;
    if (*p == '/')
      p++;
    else if (*p)
      return -1;
    else
      break;
    if (!*p)
      return -1;
  }
  *mask = m;
  return 1;
}

static int is_register_name(const char *s) {
  int reg;
  return parse_register(s, &reg);
}

// Label names: start with a letter or '_', then letters, digits or '_'.
// Register names are rejected so a label can never be shadowed by the
// register classification in extract_operands().
static int is_valid_label_name(const char *s) {
  if (!(isalpha((unsigned char)s[0]) || s[0] == '_'))
    return 0;
  for (const char *p = s + 1; *p; p++) {
    if (!(isalnum((unsigned char)*p) || *p == '_'))
      return 0;
  }
  return !is_register_name(s);
}

const char *split_label(const char *line, char *label_out, size_t label_size,
                        size_t line_num) {
  label_out[0] = '\0';

  // Skip indentation; `start` is the first token's first character.
  const char *start = line;
  while (*start && isspace((unsigned char)*start))
    start++;

  // First token = run of non-whitespace characters.
  const char *end = start;
  while (*end && !isspace((unsigned char)*end))
    end++;
  size_t len = (size_t)(end - start);
  if (len == 0)
    return start; // empty line; parse_line() will complain

  /* Preserve the complete token so overlong labels are rejected rather than
     silently truncated into a different, valid symbol name. */
  char first[256];
  if (len >= sizeof first) {
    report_error(line_num, (size_t)(start - line) + 1, "Invalid label name");
    return NULL;
  }
  memcpy(first, start, len);
  first[len] = '\0';

  // Case 1: trailing colon forces label parsing (so "move:" is legal).
  if (first[len - 1] == ':') {
    first[len - 1] = '\0';
    if (!is_valid_label_name(first) || strlen(first) >= label_size) {
      report_error(line_num, (size_t)(start - line) + 1, "Invalid label name");
      return NULL;
    }
    strcpy(label_out, first);
    const char *rest = end;
    while (*rest && isspace((unsigned char)*rest))
      rest++;
    return rest;
  }

  // Case 2: first token is a mnemonic or directive -> no label.
  if (lookup_opcode(first) || directive_is(first))
    return start;

  // Case 3: not a mnemonic, but the second token is -> colon-less label.
  const char *second = end;
  while (*second && isspace((unsigned char)*second))
    second++;
  const char *second_end = second;
  while (*second_end && !isspace((unsigned char)*second_end))
    second_end++;
  size_t len2 = (size_t)(second_end - second);

  if (len2 > 0 && len2 < 32) {
    char tok[32];
    memcpy(tok, second, len2);
    tok[len2] = '\0';
    if (lookup_opcode(tok) || directive_is(tok)) {
      if (!is_valid_label_name(first) || strlen(first) >= label_size) {
        report_error(line_num, (size_t)(start - line) + 1,
                     "Invalid label name");
        return NULL;
      }
      strcpy(label_out, first);
      return second;
    }
  }

  // Case 4: no label; let parse_line() report "Unknown mnemonic".
  return start;
} || isdigit((unsigned char)token[0]))) {
    *symbol = copy_string(token);
    return *symbol != NULL;
  }
  return 0;
}

static int parse_z80_register(const char *s, int *reg)
{
  static const struct { const char *name; int code; } regs[] = {
      {"B", 0}, {"C", 1}, {"D", 2}, {"E", 3}, {"H", 4}, {"L", 5}, {"A", 7},
      {"F", 6}, {"AF", 0x10}, {"BC", 0x11}, {"DE", 0x12}, {"HL", 0x13},
      {"SP", 0x14}, {"I", 0x15}, {"R", 0x16}, {"AF\'", 0x1D},
      {"IX", 0x17}, {"IY", 0x18},
  };
  if (!s || !*s)
    return 0;
  for (size_t i = 0; i < sizeof(regs) / sizeof(regs[0]); i++)
  {
    size_t len = strlen(regs[i].name);
    if (strlen(s) != len)
      continue;
    if (strcasecmp(s, regs[i].name) == 0)
    {
      *reg = regs[i].code;
      return 1;
    }
  }
  return 0;
}


static int parse_z80_condition(const char *s, int *condition)
{
  static const struct { const char *name; int code; } conditions[] = {
      {"NZ", 0x30}, {"Z", 0x31}, {"NC", 0x32}, {"C", 0x33},
      {"PO", 0x34}, {"PE", 0x35}, {"P", 0x36}, {"M", 0x37}
  };
  for (size_t i = 0; i < sizeof(conditions) / sizeof(conditions[0]); i++)
    if (strcasecmp(s, conditions[i].name) == 0)
    {
      *condition = conditions[i].code;
      return 1;
    }
  return 0;
}

static int parse_z80_memory(const char *token, Operand *op)
{
  size_t len = strlen(token);
  if (len < 3 || token[0] != '(' || token[len - 1] != ')')
    return 0;

  char inner[128];
  size_t n = len - 2;
  if (n >= sizeof(inner))
    return 0;
  memcpy(inner, token + 1, n);
  inner[n] = '\0';

  /* IX/IY indexed memory: (IX), (IX+disp), (IX-disp), and IY equivalents.
     Keep the index-register identity in value.reg; main.c resolves symbolic
     EQU displacements in pass 2. */
  if (toupper((unsigned char)inner[0]) == 'I' &&
      (toupper((unsigned char)inner[1]) == 'X' ||
       toupper((unsigned char)inner[1]) == 'Y'))
  {
    int index_reg = toupper((unsigned char)inner[1]) == 'X' ? 0x24 : 0x25;
    const char *tail = inner + 2;
    int sign = 1;
    if (*tail == '+' || *tail == '-')
    {
      if (*tail == '-') sign = -1;
      tail++;
      if (!*tail) return 0;
    }
    else if (*tail)
      return 0;

    int32_t disp = 0;
    const char *symbol = NULL;
    if (*tail && !parse_z80_number(tail, &disp, &symbol))
      return 0;
    op->type = OPERAND_DISP;
    op->disp = symbol ? sign : disp * sign;
    op->value.reg = index_reg;
    op->symbol = symbol ? copy_string(symbol) : NULL;
    op->is_indirect = true;
    return 1;
  }

  if (strcasecmp(inner, "SP") == 0)
  {
    op->type = OPERAND_REGISTER;
    op->value.reg = 0x26;
    op->is_indirect = true;
    return 1;
  }
  if (strcasecmp(inner, "HL") == 0)
  {
    op->type = OPERAND_REGISTER;
    op->value.reg = 0x20;
    op->is_indirect = true;
    return 1;
  }
  if (strcasecmp(inner, "BC") == 0)
  {
    op->type = OPERAND_REGISTER;
    op->value.reg = 0x21;
    op->is_indirect = true;
    return 1;
  }
  if (strcasecmp(inner, "DE") == 0)
  {
    op->type = OPERAND_REGISTER;
    op->value.reg = 0x22;
    op->is_indirect = true;
    return 1;
  }
  if (strcasecmp(inner, "C") == 0)
  {
    op->type = OPERAND_REGISTER;
    op->value.reg = 0x23;
    op->is_indirect = true;
    return 1;
  }

  int32_t imm = 0;
  const char *symbol = NULL;
  if (parse_z80_number(inner, &imm, &symbol))
  {
    op->type = OPERAND_IMMEDIATE;
    op->value.imm = imm;
    op->symbol = symbol ? copy_string(symbol) : NULL;
    op->is_indirect = true;
    return 1;
  }
  if (isalpha((unsigned char)inner[0]) || inner[0] == '_')
  {
    for (const char *p = inner + 1; *p; p++)
      if (!(isalnum((unsigned char)*p) || *p == '_'))
        return 0;
    op->type = OPERAND_IMMEDIATE;
    op->value.imm = 0;
    op->symbol = copy_string(inner);
    op->is_indirect = true;
    return 1;
  }
  return 0;
}

// malloc-based copy (strdup isn't standard C).
static char *copy_string(const char *s) {
  size_t n = strlen(s) + 1;
  char *p = malloc(n);
  if (p)
    memcpy(p, s, n);
  return p;
}

static int parse_immediate(const char *token, int32_t *value,
                           const char **symbol) {
  const char *p = token;
  int negative = 0;
  *symbol = NULL;
  if (*p == '-' || *p == '+') {
    negative = *p == '-';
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
  if (!*p) return 0;

  int numeric = 1;
  for (const char *q = p; *q; q++)
    if (base == 16 ? !isxdigit((unsigned char)*q) : !isdigit((unsigned char)*q))
      numeric = 0;
  if (!numeric) {
    if (negative || !(isalpha((unsigned char)token[0]) || token[0] == '_'))
      return 0;
    for (const char *q = token + 1; *q; q++)
      if (!(isalnum((unsigned char)*q) || *q == '_'))
        return 0;
    *symbol = copy_string(token);
    return *symbol != NULL;
  }

  errno = 0;
  long long parsed = strtoll(p, NULL, base);
  if (errno == ERANGE) return 0;
  if (negative) parsed = -parsed;
  if (parsed < INT32_MIN || parsed > (long long)UINT32_MAX) return 0;
  *value = (int32_t)(uint32_t)parsed;
  return 1;
}

// Recognizes the address-register memory modes:  (An)  (An)+  -(An)
// Returns 0 if `tok` isn't an attempt at one (it doesn't start with '(' or
// "-("), 1 and sets *type / *reg (An = 8..15) if it is valid, or -1 if it
// looks like one but is malformed. Spaces inside the token aren't allowed
// (the tokenizer splits on them), and data registers can't be used.
static int parse_indirect(const char *tok, OperandType *type, int *reg) {
  const char *p = tok;
  int pre = 0;
  if (p[0] == '-' && p[1] == '(') {
    pre = 1;
    p++;
  }
  if (p[0] != '(')
    return 0;

  char name[3] = {p[1], p[1] ? p[2] : '\0', '\0'};
  int r;
  if (!parse_register(name, &r) || r < 8 || p[3] != ')')
    return -1;

  const char *tail = p + 4;
  if (pre) {
    if (*tail != '\0')
      return -1;
    *type = OPERAND_PREDEC;
  } else if (*tail == '\0') {
    *type = OPERAND_IND;
  } else if (tail[0] == '+' && tail[1] == '\0') {
    *type = OPERAND_POSTINC;
  } else {
    return -1;
  }
  *reg = r;
  return 1;
}

// Recognizes the displacement mode  d(An):  a number (decimal, $hex, 0xhex, optional
// sign) or an EQU constant name, then "(An)" -- no spaces anywhere in the token.
// Returns 0 if `tok` isn't an attempt at one (no '(' after a first character),
// 1 and sets *disp / *symbol / *reg on success, -1 if malformed.
static int parse_displacement(const char *tok, int32_t *disp, const char **symbol, int *reg) {
  const char *open = strchr(tok, '(');
  if (!open || open == tok)
    return 0;
  if (open[1] == '\0' || open[2] == '\0' || open[3] != ')' || open[4] != '\0')
    return -1;
  char name[3] = {open[1], open[2], '\0'};
  int r;
  if (!parse_register(name, &r) || r < 8)
    return -1;
  char prefix[48];
  size_t n = (size_t)(open - tok);
  if (n >= sizeof prefix)
    return -1;
  memcpy(prefix, tok, n);
  prefix[n] = '\0';
  if (!parse_immediate(prefix, disp, symbol))
    return -1;
  *reg = r;
  return 1;
}

// Simple error reporting
static void report_error(size_t line, size_t col, const char *msg) {
  fprintf(stderr, "Error in %s at line %zu, column %zu: %s\n", g_src_file, line, col, msg);
}

void strip_comment(char *line) {
  // A ';' starts a comment unless it sits inside a '...' or "..." string
  // (dc.b "a;b"). A doubled delimiter inside a string just closes and
  // reopens it, so plain toggling handles that too.
  char quote = '\0';
  for (char *p = line; *p; p++) {
    if (quote) {
      if (*p == quote)
        quote = '\0';
    } else if (*p == '"' || *p == '\'') {
      quote = *p;
    } else if (*p == ';') {
      *p = '\0';
      break;
    }
  }

  // Trim trailing whitespace, including the newline fgets() leaves in.
  size_t len = strlen(line);
  while (len > 0 && isspace((unsigned char)line[len - 1])) {
    line[--len] = '\0';
  }
}

const OpcodeEntry *parse_line(const char *line, size_t line_num) {

  char mnemonic[32];
  int mnemonic_end = 0;
  int n = sscanf(line, "%31s%n", mnemonic, &mnemonic_end);
  if (n != 1) {
    report_error(line_num, 1, "Empty or invalid line");
    return NULL;
  }

  // Lookup mnemonic
  const OpcodeEntry *entry = lookup_opcode(mnemonic);

  if (!entry) {
    report_error(line_num, 1, "Unknown mnemonic");
    return NULL;
  }

  // Validate operand count for zero-operand instructions (e.g. RTS, RET)
  if (entry->operand_count == 0) {
    char extra[32];
    if (sscanf(line + mnemonic_end, "%31s", extra) == 1) {
      report_error(line_num, (size_t)(mnemonic_end + 2),
                   "instruction does not take operands");
      return NULL;
    }
  }
  // Future: add MOVE, ADD, etc. with operand validation

  return entry;
}

int parse_size_suffix(const char *line, const OpcodeEntry *entry, OpSize *size,
                      size_t line_num) {
  *size = SIZE_UNSPEC;

  const char *start = line;
  while (*start && isspace((unsigned char)*start))
    start++;
  const char *end = start;
  while (*end && !isspace((unsigned char)*end))
    end++;

  const char *dot = NULL;
  for (const char *q = start; q < end; q++)
    if (*q == '.')
      dot = q;
  if (!dot)
    return 1;

  size_t col = (size_t)(start - line) + 1;
  char c = (dot + 2 == end) ? (char)tolower((unsigned char)dot[1]) : '\0';
  OpSize s = c == 'b' ? SIZE_B : c == 'w' ? SIZE_W : c == 'l' ? SIZE_L : SIZE_UNSPEC;
  if (s == SIZE_UNSPEC) {
    report_error(line_num, col, "Invalid size suffix (use .b, .w or .l)");
    return 0;
  }
  if (!(entry->size_mask & (1u << (s - 1)))) {
    report_error(line_num, col,
                 "this instruction does not accept that size on this target");
    return 0;
  }
  *size = s;
  return 1;
}

// Very simple tokenizer for demo purposes
/* Reject missing operands around top-level commas before tokenization.
   Commas inside parentheses belong to the operand (for example, 6501
   indexed-indirect syntax), but Z80 operand lists use commas only between
   complete operands. */
static int z80_has_empty_operand(const char *line)
{
  const char *p = line;
  while (*p && isspace((unsigned char)*p))
    p++;
  while (*p && !isspace((unsigned char)*p))
    p++;
  while (*p && isspace((unsigned char)*p))
    p++;

  int depth = 0;
  int have_operand = 0;
  int saw_comma = 0;
  for (; *p; p++)
  {
    if (*p == '(')
    {
      depth++;
      have_operand = 1;
    }
    else if (*p == ')')
    {
      if (depth > 0)
        depth--;
      have_operand = 1;
    }
    else if (*p == ',' && depth == 0)
    {
      if (!have_operand)
        return 1;
      have_operand = 0;
      saw_comma = 1;
    }
    else if (!isspace((unsigned char)*p))
    {
      have_operand = 1;
    }
  }
  return saw_comma && !have_operand;
}

size_t extract_operands(const char *line, Operand *ops, size_t max_ops) {
  size_t count = 0;

  /* Do not let the tokenizer silently discard empty Z80 operands. */
  if (is_z80_arch() && z80_has_empty_operand(line))
    return max_ops + 1;

  // Find where the operand list starts: skip any leading indentation,
  // then skip the mnemonic itself (the run of non-whitespace characters),
  // then skip the whitespace that separates it from the operands.
  //
  // The previous approach ("the first space in the whole line") broke on
  // any leading indentation before the mnemonic -- that first space would
  // be one of the indentation characters, not the one after the mnemonic,
  // so the mnemonic itself got glued onto the first operand into one
  // unrecognizable token.
  const char *p = line;
  while (*p && isspace((unsigned char)*p))
    p++;
  while (*p && !isspace((unsigned char)*p))
    p++;
  while (*p && isspace((unsigned char)*p))
    p++;
  if (!*p)
    return 0;

  char mnemonic[32] = "";
  const char *mnemonic_start = line;
  while (*mnemonic_start && isspace((unsigned char)*mnemonic_start))
    mnemonic_start++;
  size_t mnemonic_len = strcspn(mnemonic_start, " \t");
  if (mnemonic_len >= sizeof(mnemonic))
    mnemonic_len = sizeof(mnemonic) - 1;
  memcpy(mnemonic, mnemonic_start, mnemonic_len);
  mnemonic[mnemonic_len] = '\0';

  /* Leave room for the longest supported symbol plus indexed-memory syntax. */
  char token[128];
  while (*p && count < max_ops) {
    int paren_depth = 0;

    // skip white spaces and commas between tokens
    while (*p != '\0' && (isspace((unsigned char)*p) || (*p == ',' && paren_depth == 0))) {
      if (*p == '(')
        paren_depth++;
      if (*p == ')')
        paren_depth--;
      p++;
    }
    if (*p == '\0')
      break;

    // copy token until comma at top level, whitespace, or end. Commas inside
    // parentheses are part of the operand (e.g. 6501 indirect-indexed mode).
    size_t len = 0;
    while (*p && (paren_depth > 0 || *p != ',') && !isspace((unsigned char)*p) &&
           len < sizeof(token) - 1) {
      if (*p == '(')
        paren_depth++;
      else if (*p == ')')
        paren_depth--;
      token[len++] = *p++;
    }
    if (is_6501_arch() && len + 2 < sizeof(token) && len > 0 &&
        token[0] == '(' && paren_depth == 0) {
      /* The indexed-indirect form places its comma inside the parentheses;
         indirect-indexed places it after them. Accept whitespace around the
         latter comma just as we do for ordinary indexed operands. */
      const char *suffix = p;
      while (*suffix && isspace((unsigned char)*suffix))
        suffix++;
      if (*suffix == ',') {
        const char *index = suffix + 1;
        while (*index && isspace((unsigned char)*index))
          index++;
        if ((tolower((unsigned char)*index) == 'x' ||
             tolower((unsigned char)*index) == 'y') &&
            (index[1] == '\0' || index[1] == ',' ||
             isspace((unsigned char)index[1]))) {
          token[len++] = ',';
          token[len++] = *index;
          p = index + 1;
        }
      }
    }
    token[len] = '\0';
    if (len == 0)
      break;

    ops[count].symbol = NULL;
    ops[count].is_immediate_prefix = false;
    ops[count].is_indirect = false;

    // classify operand
    int reg;
    int disp_kind;
    int reglist;
    OperandType mem_type;
    ops[count].disp = 0;
    int ind = is_z80_arch() ? 0 : parse_indirect(token, &mem_type, &reg);
    if (is_6501_arch() && parse_6501_indirect(token, &ops[count])) {
      /* handled separately */
    } else if (ind == 1) {
      ops[count].type = mem_type;
      ops[count].value.reg = reg;
    } else if (ind == -1) {
      ops[count].type = OPERAND_BAD;
      ops[count].value.label = copy_string(token);
    } else if (is_z80_arch() && parse_z80_memory(token, &ops[count])) {
      /* handled separately */
    } else if (is_6501_arch() && parse_6501_register(token, &reg)) {
      ops[count].type = OPERAND_REGISTER;
      ops[count].value.reg = reg;
    } else if (is_z80_arch() && count == 0 &&
               (strcasecmp(mnemonic, "JR") == 0 ||
                strcasecmp(mnemonic, "JP") == 0 ||
                strcasecmp(mnemonic, "CALL") == 0 ||
                strcasecmp(mnemonic, "RET") == 0) &&
               parse_z80_condition(token, &reg)) {
      ops[count].type = OPERAND_REGISTER;
      ops[count].value.reg = reg;
    } else if (is_z80_arch() && parse_z80_register(token, &reg)) {
      ops[count].type = OPERAND_REGISTER;
      ops[count].value.reg = reg;
    } else if (is_z80_arch() && parse_z80_number(token, &ops[count].value.imm, &ops[count].symbol)) {
      ops[count].type = OPERAND_IMMEDIATE;
    } else if (!is_6501_arch() && parse_register(token, &reg)) {
      ops[count].type = OPERAND_REGISTER;
      ops[count].value.reg = reg;
    } else if ((reglist = parse_reglist(token, &ops[count].value.imm)) != 0) {
      ops[count].type = reglist == 1 ? OPERAND_REGLIST : OPERAND_BAD;
      if (reglist != 1)
        ops[count].value.label = copy_string(token);
    } else if ((disp_kind = parse_displacement(token, &ops[count].disp, &ops[count].symbol, &reg)) != 0) {
      if (disp_kind == 1) {
        ops[count].type = OPERAND_DISP;
        ops[count].value.reg = reg;
      } else {
        ops[count].type = OPERAND_BAD;
        ops[count].value.label = copy_string(token);
      }
    } else if (token[0] == '#') {
      ops[count].type = OPERAND_IMMEDIATE;
      ops[count].is_immediate_prefix = true;
      ops[count].value.imm = 0;
      if (!parse_immediate(token + 1, &ops[count].value.imm,
                         &ops[count].symbol)) {
        ops[count].type = OPERAND_BAD;
        ops[count].value.label = copy_string(token);
      }
    } else if (is_6501_arch() && parse_immediate(token, &ops[count].value.imm, &ops[count].symbol)) {
      ops[count].type = OPERAND_IMMEDIATE;
      ops[count].is_immediate_prefix = false;
    } else {
      ops[count].type = OPERAND_LABEL;
      ops[count].value.label = copy_string(token);
    }

    count++;
  }

  /* The caller allocates exactly max_ops slots. If anything remains after
     those slots are filled, report one extra operand without writing past
     the caller's array; the caller only needs to know that the count is too
     large. */
  if (count == max_ops)
  {
    while (*p && isspace((unsigned char)*p))
      p++;
    if (*p)
      return max_ops + 1;
  }

  return count;
}

// Recognizes a register name: exactly "D0".."D7" or "A0".."A7" (either
// case). Returns 1 and sets *reg (Dn = 0..7, An = 8..15) on success.
static int parse_register(const char *s, int *reg) {
  if (!s[0] || !s[1] || s[2] != '\0')
    return 0;
  if (s[1] < '0' || s[1] > '7')
    return 0;
  int n = s[1] - '0';
  if (s[0] == 'D' || s[0] == 'd') {
    *reg = n;
    return 1;
  }
  if (s[0] == 'A' || s[0] == 'a') {
    *reg = 8 + n;
    return 1;
  }
  return 0;
}

// MOVEM register list: registers and ascending ranges of one kind, joined by '/',
// e.g. "d0-d3/a0/a2-a4". Returns 1 and the mask (bit n = register n, D0-D7 = 0-7,
// A0-A7 = 8-15), 0 when the token is not a list at all (no '/' or '-' between
// register names), or -1 for a malformed one.
static int parse_reglist(const char *tok, int32_t *mask) {
  int reg;
  if (!tok[0] || !tok[1] || (tok[2] != '/' && tok[2] != '-') || !(tok[0] == 'D' || tok[0] == 'd' || tok[0] == 'A' || tok[0] == 'a'))
    return 0;
  char first[3] = {tok[0], tok[1], '\0'};
  if (!parse_register(first, &reg))
    return 0;
  int32_t m = 0;
  const char *p = tok;
  while (*p) {
    char a[3] = {p[0], p[0] ? p[1] : '\0', '\0'};
    int lo, hi;
    if (!a[1] || !parse_register(a, &lo))
      return -1;
    hi = lo;
    p += 2;
    if (*p == '-') {
      char b[3] = {p[1], p[1] ? p[2] : '\0', '\0'};
      if (!b[1] || !parse_register(b, &hi) || (hi >> 3) != (lo >> 3) || hi < lo)
        return -1;
      p += 3;
    }
    for (int r = lo; r <= hi; r++)
      m |= 1 << r;
    if (*p == '/')
      p++;
    else if (*p)
      return -1;
    else
      break;
    if (!*p)
      return -1;
  }
  *mask = m;
  return 1;
}

static int is_register_name(const char *s) {
  int reg;
  return parse_register(s, &reg);
}

// Label names: start with a letter or '_', then letters, digits or '_'.
// Register names are rejected so a label can never be shadowed by the
// register classification in extract_operands().
static int is_valid_label_name(const char *s) {
  if (!(isalpha((unsigned char)s[0]) || s[0] == '_'))
    return 0;
  for (const char *p = s + 1; *p; p++) {
    if (!(isalnum((unsigned char)*p) || *p == '_'))
      return 0;
  }
  return !is_register_name(s);
}

const char *split_label(const char *line, char *label_out, size_t label_size,
                        size_t line_num) {
  label_out[0] = '\0';

  // Skip indentation; `start` is the first token's first character.
  const char *start = line;
  while (*start && isspace((unsigned char)*start))
    start++;

  // First token = run of non-whitespace characters.
  const char *end = start;
  while (*end && !isspace((unsigned char)*end))
    end++;
  size_t len = (size_t)(end - start);
  if (len == 0)
    return start; // empty line; parse_line() will complain

  /* Preserve the complete token so overlong labels are rejected rather than
     silently truncated into a different, valid symbol name. */
  char first[256];
  if (len >= sizeof first) {
    report_error(line_num, (size_t)(start - line) + 1, "Invalid label name");
    return NULL;
  }
  memcpy(first, start, len);
  first[len] = '\0';

  // Case 1: trailing colon forces label parsing (so "move:" is legal).
  if (first[len - 1] == ':') {
    first[len - 1] = '\0';
    if (!is_valid_label_name(first) || strlen(first) >= label_size) {
      report_error(line_num, (size_t)(start - line) + 1, "Invalid label name");
      return NULL;
    }
    strcpy(label_out, first);
    const char *rest = end;
    while (*rest && isspace((unsigned char)*rest))
      rest++;
    return rest;
  }

  // Case 2: first token is a mnemonic or directive -> no label.
  if (lookup_opcode(first) || directive_is(first))
    return start;

  // Case 3: not a mnemonic, but the second token is -> colon-less label.
  const char *second = end;
  while (*second && isspace((unsigned char)*second))
    second++;
  const char *second_end = second;
  while (*second_end && !isspace((unsigned char)*second_end))
    second_end++;
  size_t len2 = (size_t)(second_end - second);

  if (len2 > 0 && len2 < 32) {
    char tok[32];
    memcpy(tok, second, len2);
    tok[len2] = '\0';
    if (lookup_opcode(tok) || directive_is(tok)) {
      if (!is_valid_label_name(first) || strlen(first) >= label_size) {
        report_error(line_num, (size_t)(start - line) + 1,
                     "Invalid label name");
        return NULL;
      }
      strcpy(label_out, first);
      return second;
    }
  }

  // Case 4: no label; let parse_line() report "Unknown mnemonic".
  return start;
}