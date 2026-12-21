#include <string.h>
#include <stdlib.h>

#include "codegen.h"

// Write a single byte into buffer
void buffer_write(OutputBuffer *out, uint8_t byte)
{
    if (out->size == out->capacity)
    {
        size_t new_capacity = out->capacity ? out->capacity * 2 : 1024;
        uint8_t *grown = realloc(out->data, new_capacity);
        if (!grown)
            abort();
        out->data = grown;
        out->capacity = new_capacity;
    }
    out->data[out->size++] = byte;
}

// Encode one operand (simplified)
static void encode_operand(const Operand *op, OutputBuffer *out)
{
    switch (op->type)
    {
    case OPERAND_REGISTER:
        buffer_write(out, (uint8_t)op->value.reg);
        break;
    case OPERAND_IMMEDIATE:
        buffer_write(out, (uint8_t)(op->value.imm >> 8));
        buffer_write(out, (uint8_t)(op->value.imm & 0xFF));
        break;
    case OPERAND_LABEL:
        // placeholder: labels resolved later
        buffer_write(out, 0x00);
        buffer_write(out, 0x00);
        break;
    default:
        break;
    }
}

static const char *g_emit_error = NULL;

const char *codegen_error(void) { return g_emit_error; }

static bool fail(const char *why)
{
    g_emit_error = why;
    return false;
}

// 68K immediates must fit the operation size (as signed or unsigned).
static bool imm_fits(int32_t v, OpSize size)
{
    if (size == SIZE_B)
        return v >= -128 && v <= 255;
    if (size == SIZE_W)
        return v >= -32768 && v <= 65535;
    return true;
}

static void write_le(OutputBuffer *out, uint32_t v, int bytes)
{
    for (int i = 0; i < bytes; i++)
        buffer_write(out, (uint8_t)((v >> (8 * i)) & 0xFF));
}

#define X86_OPSIZE_PREFIX 0x66 // switches a 32-bit x86 operation to 16 bits
#define ERR_BYTE_REG "byte-sized operations only work on D0-D3 on this target (D4-D7 would hit AH/CH/DH/BH)"

static uint32_t g_pc = 0;
static bool g_final_pass = false;
static uint32_t g_regfile_base = 0;

void codegen_set_regfile(uint32_t base)
{
    g_regfile_base = base;
}

uint32_t codegen_regfile_base(void)
{
    return g_regfile_base;
}

// Address of the TRAP #0 dispatcher; 0 = the target has none.
static uint32_t g_dispatcher = 0;

void codegen_set_dispatcher(uint32_t addr)
{
    g_dispatcher = addr;
}

void codegen_set_context(uint32_t pc, bool final_pass)
{
    g_pc = pc;
    g_final_pass = final_pass;
}

static int x86_reg_code(int reg); // defined below

static int z80_reg8_code(const Operand *op)
{
    if (!op || op->type != OPERAND_REGISTER)
        return -1;
    switch (op->value.reg)
    {
    case 0x00: return 0; // B
    case 0x01: return 1; // C
    case 0x02: return 2; // D
    case 0x03: return 3; // E
    case 0x04: return 4; // H
    case 0x05: return 5; // L
    case 0x20: return 6; // (HL)
    case 0x07: return 7; // A
    default: return -1;
    }
}

static int z80_pair_code(const Operand *op)
{
    if (!op || op->type != OPERAND_REGISTER)
        return -1;
    switch (op->value.reg)
    {
    case 0x11: return 0; // BC
    case 0x12: return 1; // DE
    case 0x13: return 2; // HL
    case 0x14: return 3; // SP
    case 0x10: return 3; // AF for PUSH/POP
    default: return -1;
    }
}

static int z80_index_prefix_reg(int reg)
{
    return reg == 0x17 ? 0xDD : reg == 0x18 ? 0xFD : -1;
}

static int z80_index_prefix(const Operand *op)
{
    return op && op->type == OPERAND_REGISTER ?
           z80_index_prefix_reg(op->value.reg) : -1;
}

static bool z80_is_indexed_memory(const Operand *op)
{
    return op && op->type == OPERAND_DISP &&
           (op->value.reg == 0x24 || op->value.reg == 0x25);
}

static int z80_indexed_prefix(const Operand *op)
{
    return z80_is_indexed_memory(op) ?
           (op->value.reg == 0x24 ? 0xDD : 0xFD) : -1;
}

static bool z80_write_index_disp(const Operand *op, OutputBuffer *out)
{
    if (!z80_is_indexed_memory(op))
        return false;
    if (op->disp < -128 || op->disp > 127)
        return fail("Z80 indexed displacement must fit in -128..127");
    buffer_write(out, (uint8_t)op->disp);
    return true;
}

static int z80_index_pair_code(const Operand *op)
{
    if (!op || op->type != OPERAND_REGISTER)
        return -1;
    switch (op->value.reg)
    {
    case 0x11: return 0;
    case 0x12: return 1;
    case 0x14: return 3;
    case 0x17: return 2;
    case 0x18: return 2;
    default: return -1;
    }
}

static int z80_condition_code(const Operand *op)
{
    if (!op || op->type != OPERAND_REGISTER ||
        op->value.reg < 0x30 || op->value.reg > 0x37)
        return -1;
    return op->value.reg - 0x30;
}

static bool z80_relative_displacement(const Operand *op, int32_t *rel)
{
    if (!op || op->type != OPERAND_IMMEDIATE || op->is_indirect)
        return fail("Z80 relative branch requires a label or absolute target, not an indirect operand");
    if (op->value.imm < 0 || op->value.imm > 65535)
        return fail("Z80 relative branch target must fit in 16 bits");
    *rel = 0;
    if (g_final_pass)
    {
        int32_t next_pc = (int32_t)((g_pc + 2) & 0xFFFFu);
        int32_t distance = (op->value.imm - next_pc + 65536) & 0xFFFF;
        if (distance >= 32768)
            distance -= 65536;
        *rel = distance;
        if (*rel < -128 || *rel > 127)
            return fail("Z80 relative branch target is out of range (-128..127)");
    }
    return true;
}

static bool emit_z80_jr(const Operand *ops, OutputBuffer *out)
{
    static const uint8_t conditional[] = {0x20, 0x28, 0x30, 0x38};
    const Operand *target = &ops[0];
    uint8_t opcode = 0x18;
    if (ops[1].type != OPERAND_NONE)
    {
        int cc = z80_condition_code(&ops[0]);
        if (cc < 0 || cc > 3)
            return fail("Z80 JR condition must be NZ, Z, NC, or C");
        opcode = conditional[cc];
        target = &ops[1];
    }
    int32_t rel;
    if (!z80_relative_displacement(target, &rel))
        return false;
    buffer_write(out, opcode);
    buffer_write(out, (uint8_t)rel);
    return true;
}

static bool emit_z80_djnz(const Operand *op, OutputBuffer *out)
{
    int32_t rel;
    if (!z80_relative_displacement(op, &rel))
        return false;
    buffer_write(out, 0x10);
    buffer_write(out, (uint8_t)rel);
    return true;
}

static bool emit_z80_ld(const Operand *ops, OutputBuffer *out)
{
    const Operand *dst = &ops[0];
    const Operand *src = &ops[1];

    /* IX/IY register-pair loads and absolute memory transfers. */
    int dst_index_prefix = z80_index_prefix(dst);
    int src_index_prefix = z80_index_prefix(src);
    if (dst_index_prefix >= 0 && src->type == OPERAND_IMMEDIATE && !src->is_indirect)
    {
        if (src->value.imm < -32768 || src->value.imm > 65535)
            return fail("Z80 16-bit LD immediate is out of range");
        buffer_write(out, (uint8_t)dst_index_prefix);
        buffer_write(out, 0x21);
        buffer_write(out, (uint8_t)src->value.imm);
        buffer_write(out, (uint8_t)(src->value.imm >> 8));
        return true;
    }
    if (dst_index_prefix >= 0 && src->type == OPERAND_IMMEDIATE && src->is_indirect)
    {
        if (src->value.imm < 0 || src->value.imm > 65535)
            return fail("Z80 absolute memory address is out of range");
        buffer_write(out, (uint8_t)dst_index_prefix);
        buffer_write(out, 0x2A);
        buffer_write(out, (uint8_t)src->value.imm);
        buffer_write(out, (uint8_t)(src->value.imm >> 8));
        return true;
    }
    if (dst->type == OPERAND_IMMEDIATE && dst->is_indirect && src_index_prefix >= 0)
    {
        if (dst->value.imm < 0 || dst->value.imm > 65535)
            return fail("Z80 absolute memory address is out of range");
        buffer_write(out, (uint8_t)src_index_prefix);
        buffer_write(out, 0x22);
        buffer_write(out, (uint8_t)dst->value.imm);
        buffer_write(out, (uint8_t)(dst->value.imm >> 8));
        return true;
    }
    if (dst->type == OPERAND_REGISTER && dst->value.reg == 0x14 &&
        (src_index_prefix >= 0 ||
         (src->type == OPERAND_REGISTER && src->value.reg == 0x13)))
    {
        if (src_index_prefix >= 0)
            buffer_write(out, (uint8_t)src_index_prefix);
        buffer_write(out, 0xF9);
        return true;
    }

    /* Indexed-memory LD forms. */
    int dst_mem_prefix = z80_indexed_prefix(dst);
    int src_mem_prefix = z80_indexed_prefix(src);
    if (dst_mem_prefix >= 0)
    {
        if (src->type == OPERAND_REGISTER)
        {
            int r = z80_reg8_code(src);
            if (r < 0 || r == 6)
                return fail("Z80 indexed LD source must be an 8-bit register");
            buffer_write(out, (uint8_t)dst_mem_prefix);
            buffer_write(out, (uint8_t)(0x70 + r));
            return z80_write_index_disp(dst, out);
        }
        if (src->type == OPERAND_IMMEDIATE && !src->is_indirect)
        {
            if (src->value.imm < -128 || src->value.imm > 255)
                return fail("Z80 8-bit LD immediate is out of range");
            buffer_write(out, (uint8_t)dst_mem_prefix);
            buffer_write(out, 0x36);
            if (!z80_write_index_disp(dst, out)) return false;
            buffer_write(out, (uint8_t)src->value.imm);
            return true;
        }
        return fail("unsupported Z80 indexed LD destination form");
    }
    if (src_mem_prefix >= 0)
    {
        if (dst->type != OPERAND_REGISTER)
            return fail("Z80 indexed LD destination must be an 8-bit register");
        int r = z80_reg8_code(dst);
        if (r < 0 || r == 6)
            return fail("Z80 indexed LD destination must be an 8-bit register");
        buffer_write(out, (uint8_t)src_mem_prefix);
        buffer_write(out, (uint8_t)(0x46 + r * 8));
        return z80_write_index_disp(src, out);
    }

    /* Special-register transfers and ED-prefixed absolute pair transfers. */
    if (dst->type == OPERAND_REGISTER && src->type == OPERAND_REGISTER)
    {
        if ((dst->value.reg == 0x15 || dst->value.reg == 0x16) &&
            src->value.reg == 0x07)
        {
            buffer_write(out, 0xED);
            buffer_write(out, dst->value.reg == 0x15 ? 0x47 : 0x4F);
            return true;
        }
        if (dst->value.reg == 0x07 &&
            (src->value.reg == 0x15 || src->value.reg == 0x16))
        {
            buffer_write(out, 0xED);
            buffer_write(out, src->value.reg == 0x15 ? 0x57 : 0x5F);
            return true;
        }
    }
    if (dst->type == OPERAND_IMMEDIATE && dst->is_indirect &&
        src->type == OPERAND_REGISTER)
    {
        int p = z80_pair_code(src);
        if (p >= 0 && src->value.reg != 0x10)
        {
            if (dst->value.imm < 0 || dst->value.imm > 65535)
                return fail("Z80 absolute memory address is out of range");
            if (p == 2) /* LD (nn),HL has a documented base opcode. */
                buffer_write(out, 0x22);
            else
            {
                buffer_write(out, 0xED);
                buffer_write(out, (uint8_t)(0x43 + p * 0x10));
            }
            buffer_write(out, (uint8_t)dst->value.imm);
            buffer_write(out, (uint8_t)(dst->value.imm >> 8));
            return true;
        }
    }
    if (dst->type == OPERAND_REGISTER && src->type == OPERAND_IMMEDIATE &&
        src->is_indirect)
    {
        int p = z80_pair_code(dst);
        if (p >= 0 && dst->value.reg != 0x10)
        {
            if (src->value.imm < 0 || src->value.imm > 65535)
                return fail("Z80 absolute memory address is out of range");
            if (p == 2) /* LD HL,(nn) has a documented base opcode. */
                buffer_write(out, 0x2A);
            else
            {
                buffer_write(out, 0xED);
                buffer_write(out, (uint8_t)(0x4B + p * 0x10));
            }
            buffer_write(out, (uint8_t)src->value.imm);
            buffer_write(out, (uint8_t)(src->value.imm >> 8));
            return true;
        }
    }

    /* LD r,n and LD rr,nn. Parenthesized addresses are memory operands,
       not immediate constants, even though both share OPERAND_IMMEDIATE. */
    if (dst->type == OPERAND_REGISTER &&
        src->type == OPERAND_IMMEDIATE && !src->is_indirect)
    {
        int d = z80_reg8_code(dst);
        if (d >= 0)
        {
            if (src->value.imm < -128 || src->value.imm > 255)
                return fail("Z80 8-bit LD immediate is out of range");
            if (d == 6)
            {
                buffer_write(out, 0x36); /* LD (HL),n */
                buffer_write(out, (uint8_t)src->value.imm);
                return true;
            }
            buffer_write(out, (uint8_t)(0x06 + (d * 8)));
            buffer_write(out, (uint8_t)src->value.imm);
            return true;
        }

        int p = z80_pair_code(dst);
        if (p >= 0 && dst->value.reg != 0x10) /* AF is not an LD rr,nn pair */
        {
            if (src->value.imm < -32768 || src->value.imm > 65535)
                return fail("Z80 16-bit LD immediate is out of range");
            static const uint8_t codes[] = {0x01, 0x11, 0x21, 0x31};
            buffer_write(out, codes[p]);
            buffer_write(out, (uint8_t)(src->value.imm & 0xFF));
            buffer_write(out, (uint8_t)((src->value.imm >> 8) & 0xFF));
            return true;
        }
    }

    /* LD r,r' includes (HL) as register code 6. */
    if (dst->type == OPERAND_REGISTER && src->type == OPERAND_REGISTER)
    {
        int d = z80_reg8_code(dst);
        int s = z80_reg8_code(src);
        if (d >= 0 && s >= 0)
        {
            /* 0x76 is HALT; the Z80 has no LD (HL),(HL) instruction. */
            if (d == 6 && s == 6)
                return fail("Z80 LD does not support (HL),(HL)");
            buffer_write(out, (uint8_t)(0x40 + (d * 8) + s));
            return true;
        }

        /* The accumulator is the only 8-bit register supported with (BC)/(DE). */
        if (dst->value.reg == 0x07 && src->is_indirect &&
            (src->value.reg == 0x21 || src->value.reg == 0x22))
        {
            buffer_write(out, src->value.reg == 0x21 ? 0x0A : 0x1A);
            return true;
        }
        if (src->value.reg == 0x07 && dst->is_indirect &&
            (dst->value.reg == 0x21 || dst->value.reg == 0x22))
        {
            buffer_write(out, dst->value.reg == 0x21 ? 0x02 : 0x12);
            return true;
        }
    }

    /* LD A,(nn) and LD (nn),A use the same parsed value type as immediates. */
    if (dst->type == OPERAND_REGISTER && dst->value.reg == 0x07 &&
        src->type == OPERAND_IMMEDIATE && src->is_indirect)
    {
        if (src->value.imm < 0 || src->value.imm > 65535)
            return fail("Z80 absolute memory address is out of range");
        buffer_write(out, 0x3A);
        buffer_write(out, (uint8_t)(src->value.imm & 0xFF));
        buffer_write(out, (uint8_t)((src->value.imm >> 8) & 0xFF));
        return true;
    }
    if (dst->type == OPERAND_IMMEDIATE && dst->is_indirect &&
        dst->value.imm >= 0 && dst->value.imm <= 65535 &&
        src->type == OPERAND_REGISTER && src->value.reg == 0x07)
    {
        buffer_write(out, 0x32);
        buffer_write(out, (uint8_t)(dst->value.imm & 0xFF));
        buffer_write(out, (uint8_t)((dst->value.imm >> 8) & 0xFF));
        return true;
    }
    if (dst->type == OPERAND_IMMEDIATE && dst->is_indirect &&
        src->type == OPERAND_REGISTER && src->value.reg == 0x07)
        return fail("Z80 absolute memory address is out of range");

    return fail("unsupported Z80 LD form");
}

static bool emit_z80_alu(const char *mnemonic, const Operand *ops,
                           size_t count, OutputBuffer *out)
{
    const Operand *dst = count == 2 ? &ops[0] : NULL;
    const Operand *src = count == 2 ? &ops[1] : &ops[0];

    if (strcmp(mnemonic, "INC") == 0 || strcmp(mnemonic, "DEC") == 0)
    {
        int index_prefix = z80_index_prefix(src);
        if (index_prefix >= 0)
        {
            buffer_write(out, (uint8_t)index_prefix);
            buffer_write(out, strcmp(mnemonic, "INC") == 0 ? 0x23 : 0x2B);
            return true;
        }
        int indexed_prefix = z80_indexed_prefix(src);
        if (indexed_prefix >= 0)
        {
            buffer_write(out, (uint8_t)indexed_prefix);
            buffer_write(out, strcmp(mnemonic, "INC") == 0 ? 0x34 : 0x35);
            return z80_write_index_disp(src, out);
        }
        int r = z80_reg8_code(src);
        if (r >= 0)
        {
            buffer_write(out, (uint8_t)((strcmp(mnemonic, "INC") == 0 ? 0x04 : 0x05) + r * 8));
            return true;
        }
        int pair = z80_pair_code(src);
        if (pair >= 0 && src->value.reg != 0x10) /* AF is stack-only */
        {
            buffer_write(out, (uint8_t)((strcmp(mnemonic, "INC") == 0 ? 0x03 : 0x0B) + pair * 0x10));
            return true;
        }
        return fail("unsupported Z80 INC/DEC operand");
    }

    /* 16-bit indexed arithmetic: ADD IX/IY,BC/DE/IX-or-IY/SP. */
    if (strcmp(mnemonic, "ADD") == 0 && count == 2)
    {
        int index_prefix = z80_index_prefix(dst);
        int pair = z80_index_pair_code(src);
        if (index_prefix >= 0)
        {
            if (pair < 0 || (pair == 2 && src->value.reg != dst->value.reg) ||
                (src->value.reg == 0x17 && dst->value.reg != 0x17) ||
                (src->value.reg == 0x18 && dst->value.reg != 0x18))
                return fail("Z80 ADD IX/IY source must be BC, DE, the same index register, or SP");
            buffer_write(out, (uint8_t)index_prefix);
            buffer_write(out, (uint8_t)(0x09 + pair * 0x10));
            return true;
        }
    }

    /* 16-bit arithmetic: ADD HL,rr; ADC/SBC HL,rr. */
    if (strcmp(mnemonic, "ADD") == 0 || strcmp(mnemonic, "ADC") == 0 ||
        strcmp(mnemonic, "SBC") == 0)
    {
        if (count == 2 && dst->type == OPERAND_REGISTER && dst->value.reg == 0x13)
        {
            int pair = z80_pair_code(src);
            if (pair < 0 || src->value.reg == 0x10)
                return fail("Z80 16-bit arithmetic source must be BC, DE, HL, or SP");
            if (strcmp(mnemonic, "ADD") == 0)
                buffer_write(out, (uint8_t)(0x09 + pair * 0x10));
            else
            {
                buffer_write(out, 0xED);
                buffer_write(out, (uint8_t)((strcmp(mnemonic, "ADC") == 0 ? 0x4A : 0x42) + pair * 0x10));
            }
            return true;
        }
    }

    const char *opname = mnemonic;
    if (strcmp(mnemonic, "ADD") == 0 || strcmp(mnemonic, "ADC") == 0 ||
        strcmp(mnemonic, "SBC") == 0)
    {
        if (count != 2 || !dst || dst->type != OPERAND_REGISTER || dst->value.reg != 0x07)
            return fail("Z80 8-bit ADD/ADC/SBC destination must be A");
    }
    else if (count != 1)
        return fail("Z80 SUB/AND/OR/XOR/CP take one source operand");

    static const struct { const char *name; uint8_t reg_base, imm_opcode; } forms[] = {
        {"ADD", 0x80, 0xC6}, {"ADC", 0x88, 0xCE},
        {"SUB", 0x90, 0xD6}, {"SBC", 0x98, 0xDE},
        {"AND", 0xA0, 0xE6}, {"XOR", 0xA8, 0xEE},
        {"OR",  0xB0, 0xF6}, {"CP",  0xB8, 0xFE}
    };
    uint8_t reg_base = 0, imm_opcode = 0;
    bool found = false;
    for (size_t i = 0; i < sizeof(forms) / sizeof(forms[0]); i++)
        if (strcmp(opname, forms[i].name) == 0)
        {
            reg_base = forms[i].reg_base;
            imm_opcode = forms[i].imm_opcode;
            found = true;
            break;
        }
    if (!found)
        return fail("unsupported Z80 arithmetic/logical instruction");

    int indexed_prefix = z80_indexed_prefix(src);
    if (indexed_prefix >= 0)
    {
        static const struct { const char *name; uint8_t opcode; } indexed_forms[] = {
            {"ADD", 0x86}, {"ADC", 0x8E}, {"SUB", 0x96}, {"SBC", 0x9E},
            {"AND", 0xA6}, {"XOR", 0xAE}, {"OR", 0xB6}, {"CP", 0xBE}
        };
        for (size_t i = 0; i < sizeof(indexed_forms) / sizeof(indexed_forms[0]); i++)
            if (strcmp(mnemonic, indexed_forms[i].name) == 0)
            {
                buffer_write(out, (uint8_t)indexed_prefix);
                buffer_write(out, indexed_forms[i].opcode);
                return z80_write_index_disp(src, out);
            }
    }

    if (src->type == OPERAND_IMMEDIATE && !src->is_indirect)
    {
        if (src->value.imm < -128 || src->value.imm > 255)
            return fail("Z80 8-bit ALU immediate is out of range (-128..255)");
        buffer_write(out, imm_opcode);
        buffer_write(out, (uint8_t)src->value.imm);
        return true;
    }

    int r = z80_reg8_code(src);
    if (src->type == OPERAND_REGISTER && r >= 0)
    {
        buffer_write(out, (uint8_t)(reg_base + r));
        return true;
    }
    return fail("unsupported Z80 arithmetic/logical source operand");
}

static bool emit_z80_io(const char *mnemonic, const Operand *ops,
                        OutputBuffer *out)
{
    bool is_in = strcmp(mnemonic, "IN") == 0;
    const Operand *port = is_in ? &ops[1] : &ops[0];
    const Operand *reg = is_in ? &ops[0] : &ops[1];

    int r = z80_reg8_code(reg);
    /* (HL) shares opcode field 6 with a register code in LD/ALU forms,
       but documented IN/OUT (C) forms accept only B, C, D, E, H, L, or A. */
    if (r < 0 || r == 6)
        return fail("Z80 IN/OUT requires B, C, D, E, H, L, or A");

    if (port->type == OPERAND_REGISTER && port->is_indirect &&
        port->value.reg == 0x23)
    {
        buffer_write(out, 0xED);
        buffer_write(out, (uint8_t)((is_in ? 0x40 : 0x41) + r * 8));
        return true;
    }

    if (port->type == OPERAND_IMMEDIATE && port->is_indirect)
    {
        if (r != 7)
            return fail("Z80 immediate-port IN/OUT is only supported with A");
        if (port->value.imm < 0 || port->value.imm > 255)
            return fail("Z80 immediate I/O port must be in the range 0..255");
        buffer_write(out, is_in ? 0xDB : 0xD3);
        buffer_write(out, (uint8_t)port->value.imm);
        return true;
    }
    return fail("unsupported Z80 IN/OUT operand form");
}

static bool emit_z80_ed_special(const char *mnemonic,
                                 const Operand *ops, OutputBuffer *out)
{
    static const struct { const char *name; uint8_t opcode; } fixed[] = {
        {"NEG", 0x44}, {"RETN", 0x45}, {"RETI", 0x4D},
        {"RRD", 0x67}, {"RLD", 0x6F}
    };
    for (size_t i = 0; i < sizeof(fixed) / sizeof(fixed[0]); i++)
        if (strcmp(mnemonic, fixed[i].name) == 0)
        {
            buffer_write(out, 0xED);
            buffer_write(out, fixed[i].opcode);
            return true;
        }
    if (strcmp(mnemonic, "IM") == 0)
    {
        if (ops[0].type != OPERAND_IMMEDIATE ||
            ops[0].is_indirect || ops[0].value.imm < 0 ||
            ops[0].value.imm > 2)
            return fail("Z80 IM mode must be 0, 1, or 2");
        static const uint8_t modes[] = {0x46, 0x56, 0x5E};
        buffer_write(out, 0xED);
        buffer_write(out, modes[ops[0].value.imm]);
        return true;
    }
    return fail("unsupported Z80 ED special instruction");
}

static bool emit_z80_block(const char *mnemonic, OutputBuffer *out)
{
    static const struct { const char *name; uint8_t opcode; } forms[] = {
        {"LDI", 0xA0}, {"LDIR", 0xB0}, {"LDD", 0xA8}, {"LDDR", 0xB8},
        {"CPI", 0xA1}, {"CPIR", 0xB1}, {"CPD", 0xA9}, {"CPDR", 0xB9},
        {"INI", 0xA2}, {"INIR", 0xB2}, {"IND", 0xAA}, {"INDR", 0xBA},
        {"OUTI", 0xA3}, {"OTIR", 0xB3}, {"OUTD", 0xAB}, {"OTDR", 0xBB}
    };

    for (size_t i = 0; i < sizeof(forms) / sizeof(forms[0]); i++)
        if (strcmp(mnemonic, forms[i].name) == 0)
        {
            buffer_write(out, 0xED);
            buffer_write(out, forms[i].opcode);
            return true;
        }
    return fail("unsupported Z80 block instruction");
}

static bool emit_z80_bit(const char *mnemonic, const Operand *ops,
                         OutputBuffer *out)
{
    const Operand *bit = &ops[0], *target = &ops[1];
    bool has_result = strcmp(mnemonic, "BIT") != 0 && ops[2].type != OPERAND_NONE;
    if (bit->type != OPERAND_IMMEDIATE || bit->is_indirect ||
        bit->value.imm < 0 || bit->value.imm > 7)
        return fail("Z80 bit number must be an immediate in the range 0..7");
    if (has_result)
        return fail("Z80 indexed RES/SET result-register forms are undocumented");
    bool indexed = z80_is_indexed_memory(target);
    int r = indexed ? 6 : z80_reg8_code(target);
    if (r < 0)
        return fail("Z80 BIT/RES/SET requires an 8-bit register, (HL), or indexed memory");
    if (indexed)
    {
        buffer_write(out, (uint8_t)z80_indexed_prefix(target));
        buffer_write(out, 0xCB);
        if (!z80_write_index_disp(target, out)) return false;
    }
    uint8_t base;
    if (strcmp(mnemonic, "BIT") == 0) base = 0x40;
    else if (strcmp(mnemonic, "RES") == 0) base = 0x80;
    else if (strcmp(mnemonic, "SET") == 0) base = 0xC0;
    else return fail("unsupported Z80 bit instruction");
    if (!indexed) buffer_write(out, 0xCB);
    buffer_write(out, (uint8_t)(base + bit->value.imm * 8 + r));
    return true;
}

static bool emit_z80_rotate_shift(const char *mnemonic, const Operand *ops,
                                  OutputBuffer *out)
{
    const Operand *op = &ops[0];
    if (ops[1].type != OPERAND_NONE)
        return fail("Z80 indexed rotate/shift result-register forms are undocumented");
    static const struct { const char *name; uint8_t base; } forms[] = {
        {"RLC", 0x00}, {"RRC", 0x08}, {"RL", 0x10}, {"RR", 0x18},
        {"SLA", 0x20}, {"SRA", 0x28}, {"SRL", 0x38}
    };
    bool indexed = z80_is_indexed_memory(op);
    if (indexed)
    {
        buffer_write(out, (uint8_t)z80_indexed_prefix(op));
        buffer_write(out, 0xCB);
        if (!z80_write_index_disp(op, out)) return false;
    }
    int r = indexed ? 6 : z80_reg8_code(op);
    if (r < 0)
        return fail("Z80 rotate/shift requires an 8-bit register, (HL), or indexed memory");
    for (size_t i = 0; i < sizeof(forms) / sizeof(forms[0]); i++)
        if (strcmp(mnemonic, forms[i].name) == 0)
        {
            if (!indexed) buffer_write(out, 0xCB);
            buffer_write(out, (uint8_t)(forms[i].base + r));
            return true;
        }
    return fail("unsupported Z80 rotate/shift instruction");
}

static bool emit_z80_pushpop(const char *mnemonic, const Operand *op, OutputBuffer *out)
{
    int index_prefix = z80_index_prefix(op);
    if (index_prefix >= 0)
    {
        buffer_write(out, (uint8_t)index_prefix);
        buffer_write(out, strcmp(mnemonic, "PUSH") == 0 ? 0xE5 : 0xE1);
        return true;
    }
    /* SP shares the pair code used by AF, but PUSH/POP SP do not exist. */
    if (op->type == OPERAND_REGISTER && op->value.reg == 0x14)
        return fail("Z80 PUSH/POP supports AF, BC, DE, HL, IX, or IY; not SP");
    int p = z80_pair_code(op);
    if (p < 0)
        return fail("unsupported Z80 PUSH/POP register");
    if (strcmp(mnemonic, "PUSH") == 0)
    {
        static const uint8_t codes[] = {0xC5, 0xD5, 0xE5, 0xF5};
        buffer_write(out, codes[p]);
        return true;
    }
    if (strcmp(mnemonic, "POP") == 0)
    {
        static const uint8_t codes[] = {0xC1, 0xD1, 0xE1, 0xF1};
        buffer_write(out, codes[p]);
        return true;
    }
    return fail("unsupported Z80 stack op");
}

static bool emit_z80_call_or_jp(const char *mnemonic, const Operand *ops,
                                OutputBuffer *out)
{
    static const uint8_t jp_conditions[] =
        {0xC2, 0xCA, 0xD2, 0xDA, 0xE2, 0xEA, 0xF2, 0xFA};
    static const uint8_t call_conditions[] =
        {0xC4, 0xCC, 0xD4, 0xDC, 0xE4, 0xEC, 0xF4, 0xFC};
    bool is_jp = strcmp(mnemonic, "JP") == 0;
    const Operand *target = &ops[0];
    uint8_t opcode = is_jp ? 0xC3 : 0xCD;

    if (ops[1].type != OPERAND_NONE)
    {
        int cc = z80_condition_code(&ops[0]);
        if (cc < 0)
            return fail("Z80 JP/CALL condition must be NZ, Z, NC, C, PO, PE, P, or M");
        opcode = is_jp ? jp_conditions[cc] : call_conditions[cc];
        target = &ops[1];
    }

    if (is_jp && ops[1].type == OPERAND_NONE && z80_is_indexed_memory(target) &&
        target->disp == 0)
    {
        int prefix = z80_indexed_prefix(target);
        buffer_write(out, (uint8_t)prefix);
        buffer_write(out, 0xE9);
        return true;
    }

    if (target->type == OPERAND_IMMEDIATE && !target->is_indirect)
    {
        if (target->value.imm < 0 || target->value.imm > 65535)
            return fail("Z80 JP/CALL target must fit in 16 bits (0..65535)");
        buffer_write(out, opcode);
        buffer_write(out, (uint8_t)(target->value.imm & 0xFF));
        buffer_write(out, (uint8_t)((target->value.imm >> 8) & 0xFF));
        return true;
    }

    if (ops[1].type == OPERAND_NONE && is_jp && target->type == OPERAND_REGISTER &&
        target->is_indirect && target->value.reg == 0x20)
    {
        buffer_write(out, 0xE9); /* JP (HL) */
        return true;
    }
    return fail("unsupported Z80 JP/CALL form");
}

static bool emit_z80_ret(const Operand *ops, OutputBuffer *out)
{
    static const uint8_t conditional[] =
        {0xC0, 0xC8, 0xD0, 0xD8, 0xE0, 0xE8, 0xF0, 0xF8};
    if (ops[0].type == OPERAND_NONE)
    {
        buffer_write(out, 0xC9);
        return true;
    }
    int cc = z80_condition_code(&ops[0]);
    if (cc < 0)
        return fail("Z80 RET condition must be NZ, Z, NC, C, PO, PE, P, or M");
    buffer_write(out, conditional[cc]);
    return true;
}

static bool emit_z80_exchange(const Operand *ops, OutputBuffer *out)
{
    if (ops[0].type == OPERAND_REGISTER &&
        ops[1].type == OPERAND_REGISTER)
    {
        if (ops[0].value.reg == 0x10 && ops[1].value.reg == 0x1D)
        {
            buffer_write(out, 0x08); /* EX AF,AF' */
            return true;
        }
        if (ops[0].value.reg == 0x12 && ops[1].value.reg == 0x13)
        {
            buffer_write(out, 0xEB); /* EX DE,HL */
            return true;
        }
    }

    if (ops[0].type == OPERAND_REGISTER && ops[0].is_indirect &&
        ops[0].value.reg == 0x26 && ops[1].type == OPERAND_REGISTER)
    {
        if (ops[1].value.reg == 0x13)
        {
            buffer_write(out, 0xE3); /* EX (SP),HL */
            return true;
        }
        if (ops[1].value.reg == 0x17 || ops[1].value.reg == 0x18)
        {
            buffer_write(out, ops[1].value.reg == 0x17 ? 0xDD : 0xFD);
            buffer_write(out, 0xE3); /* EX (SP),IX/IY */
            return true;
        }
    }

    return fail("unsupported Z80 EX/EXX form");
}

static bool emit_z80_instruction(const OpcodeEntry *entry, Operand *operands, OpSize size, OutputBuffer *out)
{
    (void)size;
    const char *m = entry->mnemonic;
    if (strcmp(m, "NOP") == 0) { buffer_write(out, 0x00); return true; }
    if (strcmp(m, "HALT") == 0) { buffer_write(out, 0x76); return true; }
    if (strcmp(m, "DI") == 0) { buffer_write(out, 0xF3); return true; }
    if (strcmp(m, "EI") == 0) { buffer_write(out, 0xFB); return true; }
    if (strcmp(m, "EXX") == 0) { buffer_write(out, 0xD9); return true; }
    if (strcmp(m, "EX") == 0) return emit_z80_exchange(operands, out);
    if (strcmp(m, "RET") == 0) return emit_z80_ret(operands, out);
    if (strcmp(m, "LD") == 0) return emit_z80_ld(operands, out);
    if (strcmp(m, "IM") == 0 || strcmp(m, "NEG") == 0 ||
        strcmp(m, "RETI") == 0 || strcmp(m, "RETN") == 0 ||
        strcmp(m, "RRD") == 0 || strcmp(m, "RLD") == 0)
        return emit_z80_ed_special(m, operands, out);
    if (strcmp(m, "JR") == 0) return emit_z80_jr(operands, out);
    if (strcmp(m, "DJNZ") == 0) return emit_z80_djnz(&operands[0], out);
    if (strcmp(m, "JP") == 0 || strcmp(m, "CALL") == 0)
        return emit_z80_call_or_jp(m, operands, out);
    if (strcmp(m, "PUSH") == 0 || strcmp(m, "POP") == 0) return emit_z80_pushpop(m, &operands[0], out);
    if (strcmp(m, "INC") == 0 || strcmp(m, "DEC") == 0)
        return emit_z80_alu(m, operands, entry->operand_count, out);
    if (strcmp(m, "ADD") == 0 || strcmp(m, "ADC") == 0 || strcmp(m, "SUB") == 0 ||
        strcmp(m, "SBC") == 0 || strcmp(m, "AND") == 0 || strcmp(m, "OR") == 0 ||
        strcmp(m, "XOR") == 0 || strcmp(m, "CP") == 0)
        return emit_z80_alu(m, operands, entry->operand_count, out);
    if (strcmp(m, "IN") == 0 || strcmp(m, "OUT") == 0)
        return emit_z80_io(m, operands, out);
    if (strcmp(m, "LDI") == 0 || strcmp(m, "LDIR") == 0 ||
        strcmp(m, "LDD") == 0 || strcmp(m, "LDDR") == 0 ||
        strcmp(m, "CPI") == 0 || strcmp(m, "CPIR") == 0 ||
        strcmp(m, "CPD") == 0 || strcmp(m, "CPDR") == 0 ||
        strcmp(m, "INI") == 0 || strcmp(m, "INIR") == 0 ||
        strcmp(m, "IND") == 0 || strcmp(m, "INDR") == 0 ||
        strcmp(m, "OUTI") == 0 || strcmp(m, "OTIR") == 0 ||
        strcmp(m, "OUTD") == 0 || strcmp(m, "OTDR") == 0)
        return emit_z80_block(m, out);
    if (strcmp(m, "BIT") == 0 || strcmp(m, "RES") == 0 || strcmp(m, "SET") == 0)
        return emit_z80_bit(m, operands, out);
    if (strcmp(m, "RLC") == 0 || strcmp(m, "RRC") == 0 || strcmp(m, "RL") == 0 ||
        strcmp(m, "RR") == 0 || strcmp(m, "SLA") == 0 || strcmp(m, "SRA") == 0 ||
        strcmp(m, "SRL") == 0)
        return emit_z80_rotate_shift(m, operands, out);
    if (strcmp(m, "RLCA") == 0) { buffer_write(out, 0x07); return true; }
    if (strcmp(m, "RRCA") == 0) { buffer_write(out, 0x0F); return true; }
    if (strcmp(m, "RLA") == 0) { buffer_write(out, 0x17); return true; }
    if (strcmp(m, "RRA") == 0) { buffer_write(out, 0x1F); return true; }
    if (strcmp(m, "CPL") == 0) { buffer_write(out, 0x2F); return true; }
    if (strcmp(m, "DAA") == 0) { buffer_write(out, 0x27); return true; }
    if (strcmp(m, "SCF") == 0) { buffer_write(out, 0x37); return true; }
    if (strcmp(m, "CCF") == 0) { buffer_write(out, 0x3F); return true; }
    if (strcmp(m, "RST") == 0)
    {
        if (operands[0].type != OPERAND_IMMEDIATE ||
            operands[0].is_indirect)
            return fail("Z80 RST requires a numeric vector immediate");
        int32_t v = operands[0].value.imm;
        if (v < 0 || v > 0x38 || (v & 7) != 0)
            return fail("Z80 RST immediate must be a multiple of 8 in the range 0..0x38");
        buffer_write(out, (uint8_t)(0xC7 | ((v / 8) << 3)));
        return true;
    }
    return fail("unsupported Z80 opcode");
}

typedef enum
{
    M6501_IMMEDIATE,
    M6501_ZERO_PAGE,
    M6501_ZERO_PAGE_X,
    M6501_ZERO_PAGE_Y,
    M6501_ABSOLUTE,
    M6501_ABSOLUTE_X,
    M6501_ABSOLUTE_Y,
    M6501_INDIRECT_X,
    M6501_INDIRECT_Y,
    M6501_INDIRECT,
    M6501_ACCUMULATOR
} M6501AddressMode;

typedef struct
{
    const char *mnemonic;
    uint8_t immediate, zero_page, zero_page_x, zero_page_y;
    uint8_t absolute, absolute_x, absolute_y, indirect_x, indirect_y;
    uint8_t indirect, accumulator;
} M6501OpcodeForms;

static const M6501OpcodeForms k_6501_forms[] = {
    {"ADC", 0x69, 0x65, 0x75, 0,    0x6D, 0x7D, 0x79, 0x61, 0x71, 0,    0},
    {"AND", 0x29, 0x25, 0x35, 0,    0x2D, 0x3D, 0x39, 0x21, 0x31, 0,    0},
    {"CMP", 0xC9, 0xC5, 0xD5, 0,    0xCD, 0xDD, 0xD9, 0xC1, 0xD1, 0,    0},
    {"EOR", 0x49, 0x45, 0x55, 0,    0x4D, 0x5D, 0x59, 0x41, 0x51, 0,    0},
    {"ORA", 0x09, 0x05, 0x15, 0,    0x0D, 0x1D, 0x19, 0x01, 0x11, 0,    0},
    {"SBC", 0xE9, 0xE5, 0xF5, 0,    0xED, 0xFD, 0xF9, 0xE1, 0xF1, 0,    0},
    {"LDA", 0xA9, 0xA5, 0xB5, 0,    0xAD, 0xBD, 0xB9, 0xA1, 0xB1, 0,    0},
    {"STA", 0,    0x85, 0x95, 0,    0x8D, 0x9D, 0x99, 0x81, 0x91, 0,    0},
    {"LDX", 0xA2, 0xA6, 0,    0xB6, 0xAE, 0,    0xBE, 0,    0,    0,    0},
    {"STX", 0,    0x86, 0,    0x96, 0x8E, 0,    0,    0,    0,    0,    0},
    {"LDY", 0xA0, 0xA4, 0xB4, 0,    0xAC, 0xBC, 0,    0,    0,    0,    0},
    {"STY", 0,    0x84, 0x94, 0,    0x8C, 0,    0,    0,    0,    0,    0},
    {"CPX", 0xE0, 0xE4, 0,    0,    0xEC, 0,    0,    0,    0,    0,    0},
    {"CPY", 0xC0, 0xC4, 0,    0,    0xCC, 0,    0,    0,    0,    0,    0},
    {"BIT", 0,    0x24, 0,    0,    0x2C, 0,    0,    0,    0,    0,    0},
    {"INC", 0,    0xE6, 0xF6, 0,    0xEE, 0xFE, 0,    0,    0,    0,    0},
    {"DEC", 0,    0xC6, 0xD6, 0,    0xCE, 0xDE, 0,    0,    0,    0,    0},
    {"ASL", 0,    0x06, 0x16, 0,    0x0E, 0x1E, 0,    0,    0,    0, 0x0A},
    {"LSR", 0,    0x46, 0x56, 0,    0x4E, 0x5E, 0,    0,    0,    0, 0x4A},
    {"ROL", 0,    0x26, 0x36, 0,    0x2E, 0x3E, 0,    0,    0,    0, 0x2A},
    {"ROR", 0,    0x66, 0x76, 0,    0x6E, 0x7E, 0,    0,    0,    0, 0x6A},
    {"JMP", 0,    0,    0,    0,    0x4C, 0,    0,    0,    0, 0x6C, 0},
    {"JSR", 0,    0,    0,    0,    0x20, 0,    0,    0,    0, 0,    0},
};

static bool emit_6501_branch(const char *mnemonic, const Operand *op,
                             OutputBuffer *out)
{
    static const struct
    {
        const char *mnemonic;
        uint8_t opcode;
    } branches[] = {
        {"BCC", 0x90}, {"BCS", 0xB0}, {"BEQ", 0xF0},
        {"BMI", 0x30}, {"BNE", 0xD0}, {"BPL", 0x10}, {"BVC", 0x50},
        {"BVS", 0x70},
    };
    uint8_t opcode = 0;
    for (size_t i = 0; i < sizeof branches / sizeof branches[0]; i++)
        if (strcmp(mnemonic, branches[i].mnemonic) == 0)
        {
            opcode = branches[i].opcode;
            break;
        }
    if (opcode == 0 || op->type != OPERAND_IMMEDIATE ||
        op->is_immediate_prefix || op->is_indirect)
        return fail("6501 branch requires a label or absolute target");
    if (op->value.imm < 0 || op->value.imm > 65535)
        return fail("6501 branch target must fit in 16 bits (0..65535)");

    int32_t rel = 0;
    if (g_final_pass)
    {
        /* The 6501 program counter wraps at 16 bits before the branch
           displacement is applied. Measure the shortest signed distance
           from the wrapped address of the next instruction. */
        int32_t next_pc = (int32_t)((g_pc + 2) & 0xFFFFu);
        rel = ((int32_t)op->value.imm - next_pc + 65536) % 65536;
        if (rel >= 32768)
            rel -= 65536;
    }
    if (g_final_pass && (rel < -128 || rel > 127))
        return fail("6501 branch target is out of range for an 8-bit relative jump");
    buffer_write(out, opcode);
    buffer_write(out, (uint8_t)rel);
    return true;
}

static uint8_t m6501_form_opcode(const char *mnemonic, M6501AddressMode mode)
{
    for (size_t i = 0; i < sizeof k_6501_forms / sizeof k_6501_forms[0]; i++)
    {
        const M6501OpcodeForms *f = &k_6501_forms[i];
        if (strcmp(mnemonic, f->mnemonic) != 0)
            continue;
        switch (mode)
        {
        case M6501_IMMEDIATE: return f->immediate;
        case M6501_ZERO_PAGE: return f->zero_page;
        case M6501_ZERO_PAGE_X: return f->zero_page_x;
        case M6501_ZERO_PAGE_Y: return f->zero_page_y;
        case M6501_ABSOLUTE: return f->absolute;
        case M6501_ABSOLUTE_X: return f->absolute_x;
        case M6501_ABSOLUTE_Y: return f->absolute_y;
        case M6501_INDIRECT_X: return f->indirect_x;
        case M6501_INDIRECT_Y: return f->indirect_y;
        case M6501_INDIRECT: return f->indirect;
        case M6501_ACCUMULATOR: return f->accumulator;
        }
    }
    return 0;
}

static bool m6501_emit_address(OutputBuffer *out, M6501AddressMode mode,
                               uint32_t address)
{
    switch (mode)
    {
    case M6501_IMMEDIATE:
    case M6501_ZERO_PAGE:
    case M6501_ZERO_PAGE_X:
    case M6501_ZERO_PAGE_Y:
    case M6501_INDIRECT_X:
    case M6501_INDIRECT_Y:
        buffer_write(out, (uint8_t)address);
        return true;
    case M6501_ABSOLUTE:
    case M6501_ABSOLUTE_X:
    case M6501_ABSOLUTE_Y:
    case M6501_INDIRECT:
        buffer_write(out, (uint8_t)address);
        buffer_write(out, (uint8_t)(address >> 8));
        return true;
    case M6501_ACCUMULATOR:
        return true;
    }
    return false;
}

static bool emit_6501_form(const char *mnemonic, const Operand *operands,
                           bool has_index, OutputBuffer *out)
{
    const Operand *operand = &operands[0];
    int index_reg = has_index ? operands[1].value.reg : -1;
    M6501AddressMode mode;
    int32_t value;

    if (operand->type == OPERAND_DISP)
    {
        value = operand->disp;
        if (has_index || operand->is_immediate_prefix)
            return fail("invalid 6501 indirect-indexed operand");
        if (operand->value.reg == 1)
            mode = M6501_INDIRECT_X;
        else if (operand->value.reg == 2)
            mode = M6501_INDIRECT_Y;
        else
            return fail("unsupported 6501 indirect addressing mode");
        if (value < 0 || value > 255)
            return fail("6501 indexed-indirect address must fit in zero page (0..255)");
    }
    else if (operand->type != OPERAND_IMMEDIATE)
    {
        return fail("invalid 6501 operand");
    }
    else if (operand->is_indirect)
    {
        if (has_index)
            return fail("6501 indirect JMP does not take an index register");
        mode = M6501_INDIRECT;
        value = operand->value.imm;
        if (value < 0 || value > 65535)
            return fail("6501 indirect JMP address must fit in 16 bits (0..65535)");
    }
    else if (operand->is_immediate_prefix)
    {
        if (has_index)
            return fail("6501 immediate operands cannot be indexed");
        mode = M6501_IMMEDIATE;
        value = operand->value.imm;
        if (value < -128 || value > 255)
            return fail("6501 immediate value must fit in a byte (-128..255)");
    }
    else
    {
        value = operand->value.imm;
        if (value < 0 || value > 65535)
            return fail("6501 address must fit in 16 bits (0..65535)");
        M6501AddressMode zero_page_mode;
        M6501AddressMode absolute_mode;
        if (!has_index)
        {
            zero_page_mode = M6501_ZERO_PAGE;
            absolute_mode = M6501_ABSOLUTE;
        }
        else if (index_reg == 1)
        {
            zero_page_mode = M6501_ZERO_PAGE_X;
            absolute_mode = M6501_ABSOLUTE_X;
        }
        else if (index_reg == 2)
        {
            zero_page_mode = M6501_ZERO_PAGE_Y;
            absolute_mode = M6501_ABSOLUTE_Y;
        }
        else
        {
            return fail("6501 indexed addressing requires X or Y");
        }

        /* Prefer zero page only when this instruction actually has that
           addressing form. Some legal forms (JMP $xx, LDA $xx,Y, etc.)
           exist only in absolute mode even when the address is below $100. */
        bool use_zero_page = value <= 255 && !operand->is_label_reference &&
                             m6501_form_opcode(mnemonic, zero_page_mode) != 0;
        mode = use_zero_page ? zero_page_mode : absolute_mode;
    }

    uint8_t opcode = m6501_form_opcode(mnemonic, mode);
    if (opcode == 0)
        return fail("unsupported 6501 addressing mode for instruction");
    buffer_write(out, opcode);
    return m6501_emit_address(out, mode, (uint32_t)value);
}

static bool emit_6501_implied(const char *mnemonic, OutputBuffer *out)
{
    static const struct
    {
        const char *mnemonic;
        uint8_t opcode;
    } implied[] = {
        {"NOP", 0xEA}, {"BRK", 0x00}, {"RTI", 0x40}, {"RTS", 0x60},
        {"PHP", 0x08}, {"PLP", 0x28}, {"PHA", 0x48}, {"PLA", 0x68},
        {"TAX", 0xAA}, {"TXA", 0x8A}, {"TAY", 0xA8}, {"TYA", 0x98},
        {"TSX", 0xBA}, {"TXS", 0x9A}, {"INX", 0xE8}, {"DEX", 0xCA},
        {"INY", 0xC8}, {"DEY", 0x88}, {"CLC", 0x18}, {"SEC", 0x38},
        {"CLI", 0x58}, {"SEI", 0x78}, {"CLV", 0xB8}, {"CLD", 0xD8},
        {"SED", 0xF8},
    };
    for (size_t i = 0; i < sizeof implied / sizeof implied[0]; i++)
        if (strcmp(mnemonic, implied[i].mnemonic) == 0)
        {
            buffer_write(out, implied[i].opcode);
            return true;
        }
    return false;
}

static bool emit_6501_instruction(const OpcodeEntry *entry, Operand *operands,
                                  OpSize size, OutputBuffer *out)
{
    (void)size;
    const char *mnemonic = entry->mnemonic;
    if (entry->operand_count == 0)
        return emit_6501_implied(mnemonic, out);
    if (mnemonic[0] == 'B' &&
        (strcmp(mnemonic, "BIT") != 0))
        return emit_6501_branch(mnemonic, &operands[0], out);

    bool has_index = entry->operand_count > 1 &&
                     operands[1].type == OPERAND_REGISTER;
    if (strcmp(mnemonic, "ASL") == 0 || strcmp(mnemonic, "LSR") == 0 ||
        strcmp(mnemonic, "ROL") == 0 || strcmp(mnemonic, "ROR") == 0)
    {
        if (operands[0].type == OPERAND_REGISTER)
        {
            if (operands[0].value.reg != 0 || has_index)
                return fail("6501 accumulator shifts require A");
            uint8_t opcode = m6501_form_opcode(mnemonic, M6501_ACCUMULATOR);
            buffer_write(out, opcode);
            return true;
        }
    }
    return emit_6501_form(mnemonic, operands, has_index, out);
}

static int x86_reg_code(int reg); // defined below

// CMP / CMPA / CMPI: compute (dst - src) at the operation size, set the
// flags, and change no register. 68K CMP sets N, Z, V and C (C is the
// borrow) and leaves X alone; x86 CMP sets SF, ZF, OF and CF the same way
// from the same subtraction, so it is a direct match:
//   cmp src, Dn : 38 /r | 66 39 /r | 39 /r   (ModRM = 11 sss ddd:
//                 "CMP r/m, r" is r/m - r, so r/m = dst, reg = src)
//   cmp #i, Dn  : 80 /7 ib | 66 81 /7 iw | 81 /7 id   (ModRM = 11 111 ddd)
// CMPA (also CMP with an A-register destination) always compares all 32
// bits of An; a .w source is sign-extended first:
//   immediate   -> sign-extended at assembly time, then 81 /7 id
//   register    -> push src; movsx src,src16; cmp ; pop src (pop leaves
//                  the flags alone), so the source register is unchanged.
//                  When src is An itself the compare goes against the
//                  pushed copy: cmp [esp], src.
typedef enum
{
    CMP_PLAIN,
    CMP_ADDR,
    CMP_IMM
} CmpKind;

static bool emit_x86_cmp(const Operand *operands, OpSize size, CmpKind kind,
                         OutputBuffer *out)
{
    const Operand *src = &operands[0], *dst = &operands[1];
    if (dst->type != OPERAND_REGISTER)
        return false;
    bool dst_addr = dst->value.reg >= 8;
    int d = x86_reg_code(dst->value.reg);
    if (d < 0)
        return false;

    if (kind == CMP_IMM && dst_addr)
        return fail("CMPI needs a data register (D0-D7) destination");
    if (kind == CMP_ADDR && !dst_addr)
        return fail("CMPA needs an address register destination (use CMP for data registers)");
    bool addr_cmp = dst_addr; // CMPA semantics
    if (size == SIZE_UNSPEC)
        size = DEFAULT_OPSIZE;
    if (addr_cmp && size == SIZE_B)
        return fail("comparing with an address register can't be byte-sized (CMPA has no .b)");
    if (!addr_cmp && size == SIZE_B && d > 3)
        return fail(ERR_BYTE_REG);

    if (src->type == OPERAND_IMMEDIATE)
    {
        if (!imm_fits(src->value.imm, size))
            return fail("immediate value doesn't fit the operation size");
        uint32_t v = (uint32_t)src->value.imm;
        if (addr_cmp)
        {
            if (size == SIZE_W)
                v = (uint32_t)(int32_t)(int16_t)v; // CMPA.W sign-extends
            buffer_write(out, 0x81);
            buffer_write(out, (uint8_t)(0xF8 | d));
            write_le(out, v, 4);
            return true;
        }
        if (size == SIZE_W)
            buffer_write(out, X86_OPSIZE_PREFIX);
        buffer_write(out, size == SIZE_B ? 0x80 : 0x81);
        buffer_write(out, (uint8_t)(0xF8 | d));
        write_le(out, v, size == SIZE_B ? 1 : size == SIZE_W ? 2
                                                             : 4);
        return true;
    }

    if (src->type != OPERAND_REGISTER)
        return false;
    if (size == SIZE_B && src->value.reg >= 8)
        return fail("byte-sized CMP can't use an address register as the source");
    int s = x86_reg_code(src->value.reg);
    if (s < 0)
        return false;
    if (size == SIZE_B && s > 3)
        return fail(ERR_BYTE_REG);

    if (addr_cmp && size == SIZE_W)
    {
        if (s == 4)
            return fail("CMPA.W with D4 as the source isn't supported on this target (D4 is ESP)");
        buffer_write(out, (uint8_t)(0x50 + s)); // push src
        buffer_write(out, 0x0F);
        buffer_write(out, 0xBF); // movsx src, src16
        buffer_write(out, (uint8_t)(0xC0 | (s << 3) | s));
        if (s == d)
        { // cmp [esp], src
            buffer_write(out, 0x39);
            buffer_write(out, (uint8_t)(0x04 | (s << 3)));
            buffer_write(out, 0x24);
        }
        else
        { // cmp dst, src
            buffer_write(out, 0x39);
            buffer_write(out, (uint8_t)(0xC0 | (s << 3) | d));
        }
        buffer_write(out, (uint8_t)(0x58 + s)); // pop src
        return true;
    }
    if (size == SIZE_W)
        buffer_write(out, X86_OPSIZE_PREFIX);
    buffer_write(out, size == SIZE_B ? 0x38 : 0x39);
    buffer_write(out, (uint8_t)(0xC0 | (s << 3) | d));
    return true;
}

// 68K condition -> x86 condition code (the low nibble of Jcc: 7x / 0F 8x).
// After a 68K compare/arithmetic instruction the N, Z, V, C flags are in the
// x86 SF, ZF, OF, CF with the same meaning (C is the borrow for compares),
// so every 68K condition is exactly one x86 condition:
//   HI C=0&Z=0 -> A   LS C=1|Z=1 -> BE   CC/HS C=0 -> AE   CS/LO C=1 -> B
//   NE Z=0 -> NE      EQ Z=1 -> E        VC V=0 -> NO      VS V=1 -> O
//   PL N=0 -> NS      MI N=1 -> S        GE N=V -> GE      LT N!=V -> L
//   GT Z=0&N=V -> G   LE Z=1|N!=V -> LE
static const struct
{
    const char *mnemonic;
    int x86_cc;
} k_bcc[] = {
    {"BHI", 0x7},
    {"BLS", 0x6},
    {"BCC", 0x3},
    {"BHS", 0x3},
    {"BCS", 0x2},
    {"BLO", 0x2},
    {"BNE", 0x5},
    {"BEQ", 0x4},
    {"BVC", 0x1},
    {"BVS", 0x0},
    {"BPL", 0x9},
    {"BMI", 0x8},
    {"BGE", 0xD},
    {"BLT", 0xC},
    {"BGT", 0xF},
    {"BLE", 0xE},
};

// Returns the x86 condition code for a Bcc mnemonic, or -1 if it isn't one.
static int bcc_x86_cc(const char *mnemonic)
{
    for (size_t i = 0; i < sizeof k_bcc / sizeof k_bcc[0]; i++)
        if (strcmp(mnemonic, k_bcc[i].mnemonic) == 0)
            return k_bcc[i].x86_cc;
    return -1;
}

static bool is_branch_mnemonic(const char *m)
{
    return strcmp(m, "BRA") == 0 || strcmp(m, "BSR") == 0 ||
           strcmp(m, "JMP") == 0 || strcmp(m, "JSR") == 0 ||
           bcc_x86_cc(m) >= 0;
}

// BRA / BSR / Bcc with the target already turned into an absolute address:
//   BRA.b      EB cb        jmp rel8    (2 bytes, target within -128..+127)
//   BRA.w/.l   E9 cd        jmp rel32   (5 bytes)
//   BSR.any    E8 cd        call rel32  (5 bytes)
//   Bcc.b      7x cb        jcc rel8    (2 bytes, target within -128..+127)
//   Bcc.w/.l   0F 8x cd     jcc rel32   (6 bytes)
// rel = target - address of the *next* x86 instruction. x86 has no short
// call, so BSR.b is as long as BSR.w. On the 68K the suffix is the
// displacement size; here only .b changes the encoding (a 16-bit x86 branch
// would truncate EIP). CALL pushes the return address and RTS (ret) pops it,
// the same stack protocol as BSR/RTS; jmp, jcc and call change no flags, like
// BRA, Bcc and BSR. The x86 distance differs from what the 68K encoding
// would need, so 68K's own .b/.w range limits are not enforced -- only the
// real x86 limit of the short form is.
static bool emit_x86_branch(const OpcodeEntry *entry, const Operand *operands,
                            OpSize size, OutputBuffer *out)
{
    if (operands[0].type != OPERAND_IMMEDIATE)
        return false; // resolved label
    bool is_bsr = strcmp(entry->mnemonic, "BSR") == 0;
    int cc = bcc_x86_cc(entry->mnemonic); // -1 for BRA/BSR
    if (size == SIZE_UNSPEC)
        size = BRANCH_DEFAULT_SIZE;
    bool is_short = !is_bsr && size == SIZE_B;
    uint32_t len = is_short ? 2 : (cc >= 0 ? 6 : 5);

    int32_t rel = 0; // pass 1 only reserves space
    if (g_final_pass)
        rel = (int32_t)((uint32_t)operands[0].value.imm - (g_pc + len));

    if (is_short)
    {
        if (g_final_pass && (rel < -128 || rel > 127))
            return fail("branch target is too far for a .B branch on this target (the x86 code between is more than 127 bytes); use .W");
        buffer_write(out, cc >= 0 ? (uint8_t)(0x70 + cc) : 0xEB);
        write_le(out, (uint32_t)rel, 1);
    }
    else if (cc >= 0)
    {
        buffer_write(out, 0x0F);
        buffer_write(out, (uint8_t)(0x80 + cc));
        write_le(out, (uint32_t)rel, 4);
    }
    else
    {
        buffer_write(out, is_bsr ? 0xE8 : 0xE9);
        write_le(out, (uint32_t)rel, 4);
    }
    return true;
}

// Maps mini-asm register numbers (Dn = 0..7, An = 8..15) to x86 register
// encodings (0..7 = EAX, ECX, EDX, EBX, ESP, EBP, ESI, EDI). D0-D7 keep
// the same-numbered x86 register. A0 maps to ESI, which means it shares
// a register with D6 -- x86-32 only has 8 general registers, so D0-D7
// and A0-A7 can't all be distinct. A1-A7 have no x86 register at all: they
// live in the emulated-register block (see "A1-A7" below), and only get one
// while emit_x86_two_operand() has a scratch register standing in for them
// (g_subst holds that register's code + 1, 0 = none). Otherwise -1.
static int g_subst[18]; // 9..15: A1-A7 stand-ins; 16, 17: effective-address temporaries of d(An)

static int x86_reg_code(int reg)
{
    if (reg >= 0 && reg <= 7)
        return reg;
    if (reg == 8)
        return 6; // A0 -> ESI
    if ((reg >= 9 && reg <= 15) || reg == 16 || reg == 17)
        return g_subst[reg] - 1;
    return -1;
}

// x86 MOVE Rs, Rd (register to register) at the requested size.
//   MOVE Ds/As, Dn : 88 /r | 66 89 /r | 89 /r   (ModRM = 11 sss ddd)
//     .b/.w only replace the low byte/word of Dn, like the 68K. Sets N,Z from
//     the value moved and clears V,C (X untouched): x86 "mov" touches no flags,
//     so a same-size "test d,d" follows.
//   MOVEA Rs, An   : 89 /r (.l)  |  0F BF /r movsx (.w, sign-extends)
//     No byte size, and no flags change.
// As on the 68K, an address register can't be a byte-sized source.
static bool emit_x86_move_reg(const Operand *src, const Operand *dst, OpSize size,
                              OutputBuffer *out)
{
    int s = x86_reg_code(src->value.reg), d = x86_reg_code(dst->value.reg);
    if (s < 0 || d < 0)
        return false;
    bool to_addr = dst->value.reg >= 8;

    if (size == SIZE_UNSPEC)
        size = DEFAULT_OPSIZE;
    if (size == SIZE_B && to_addr)
        return fail("MOVE to an address register can't be byte-sized (MOVEA has no .b)");
    if (size == SIZE_B && src->value.reg >= 8)
        return fail("byte-sized MOVE can't use an address register as the source");
    if (size == SIZE_B && (s > 3 || d > 3))
        return fail(ERR_BYTE_REG);

    if (to_addr)
    {
        if (size == SIZE_W)
        { // MOVEA.W: sign-extend
            buffer_write(out, 0x0F);
            buffer_write(out, 0xBF);
            buffer_write(out, (uint8_t)(0xC0 | (d << 3) | s));
        }
        else
        {
            buffer_write(out, 0x89);
            buffer_write(out, (uint8_t)(0xC0 | (s << 3) | d));
        }
        return true;
    }
    if (size == SIZE_W)
        buffer_write(out, X86_OPSIZE_PREFIX);
    buffer_write(out, size == SIZE_B ? 0x88 : 0x89);
    buffer_write(out, (uint8_t)(0xC0 | (s << 3) | d));
    if (size == SIZE_W)
        buffer_write(out, X86_OPSIZE_PREFIX);
    buffer_write(out, size == SIZE_B ? 0x84 : 0x85); // test d,d
    buffer_write(out, (uint8_t)(0xC0 | (d << 3) | d));
    return true;
}

// ---- MOVE with address-register memory operands ---------------------------
// Modes: (An), (An)+ (post-increment), -(An) (pre-decrement). The pointer is
// A0, which lives in ESI on this target, or A1-A7, which are copied into a
// scratch register around the instruction (see "A1-A7" below). The
// increment/decrement is the operand size: 1, 2 or 4 bytes.
//
//   load   MOVE.s <mem>, Dn   : 8A /r | 66 8B /r | 8B /r      (mov d,[esi])
//          MOVEA.s <mem>, An  : 0F BF /r (.w, sign-extends) | 8B /r (.l)
//   store  MOVE.s Dn, <mem>   : 88 /r | 66 89 /r | 89 /r      (mov [esi],s)
//          MOVE.s #i, <mem>   : C6 /0 ib | 66 C7 /0 iw | C7 /0 id
//   mem to mem goes through a scratch register (EAX..EBX, saved with
//   push/pop), since x86 has no memory-to-memory mov.
// ModRM is 00 reg 110 ([esi]). The pointer update is "lea esi,[esi+-n]"
// (8D /r, disp8), which changes no flags. Flags are the 68K MOVE flags (N,Z
// from the data, V=C=0, X untouched), as for register MOVE: "test r,r" of the
// value moved, or, for an immediate, "cmp [mem],0" (CF=OF=0, SF/ZF from the
// stored value). MOVEA sets no flags.
//
// The 68K evaluates the source operand (with its increment/decrement) before
// the destination's, and the sequence below does the same, so e.g.
// MOVE.W (A0)+,(A0)+ copies a word to the next word. "MOVEA.s (A0)+,A0"
// ends up with the loaded value, because the register write comes after the
// increment, so the increment is skipped.
#define ERR_MEM_PTR "this address register can't be used as a memory pointer on this target"
#define ERR_MEM_ALIAS "D6 shares a register with A0 on this target, so it can't be used with an A0 memory operand yet"
#define ERR_MEM_SAMEREG "MOVE An,(An)+ and MOVE An,-(An) with the same register aren't supported (what gets stored isn't something I could confirm, and it may differ between 68K models)"

static int op_bytes(OpSize s) { return s == SIZE_B ? 1 : s == SIZE_W ? 2
                                                                     : 4; }

// Pointer registers whose [reg] encoding needs no SIB byte or displacement.
static bool plain_base(int base) { return base >= 0 && base != 4 && base != 5; }

static void write_modrm_mem(OutputBuffer *out, int reg_field, int base)
{
    buffer_write(out, (uint8_t)((reg_field << 3) | base)); // mod = 00
}

// lea base,[base+delta]
static void write_ptr_adjust(OutputBuffer *out, int base, int delta)
{
    buffer_write(out, 0x8D);
    buffer_write(out, (uint8_t)(0x40 | (base << 3) | base));
    buffer_write(out, (uint8_t)(int8_t)delta);
}

static void mem_pre(OutputBuffer *out, OperandType mode, int base, int n)
{
    if (mode == OPERAND_PREDEC)
        write_ptr_adjust(out, base, -n);
}

static void mem_post(OutputBuffer *out, OperandType mode, int base, int n)
{
    if (mode == OPERAND_POSTINC)
        write_ptr_adjust(out, base, n);
}

// test r,r at the operation size (sets SF/ZF, clears CF/OF)
static void write_test(OutputBuffer *out, int r, OpSize size)
{
    if (size == SIZE_W)
        buffer_write(out, X86_OPSIZE_PREFIX);
    buffer_write(out, size == SIZE_B ? 0x84 : 0x85);
    buffer_write(out, (uint8_t)(0xC0 | (r << 3) | r));
}

// ---- byte order ------------------------------------------------------
// 68K memory is big-endian but x86 is little-endian, so a word or long moving
// between a register and memory is byte-swapped (bytes need nothing). That
// keeps the bytes in memory, and in dc.w / dc.l data, laid out as on a real
// 68K, while registers always hold the plain value.
//
// write_swap() is for a scratch register T = EAX..EBX and changes no flags
// (bswap, or xchg of the low and high byte halves). write_swap_any() works
// on any register but a word swap (rol) changes flags, so it is only for
// places where a "test" follows. EBX/ECX/EDX/EAX are the only registers with
// byte halves, which is why scratch registers come from that set.
#define ERR_ESP_SWAP \
    "D4 maps to ESP on this target, so it can't be the register operand of a word/long memory operation with AND/OR/EOR"

static void write_swap(OutputBuffer *out, int t, OpSize size)
{
    if (size == SIZE_L)
    {
        buffer_write(out, 0x0F);
        buffer_write(out, (uint8_t)(0xC8 + t)); // bswap t
    }
    else if (size == SIZE_W)
    {
        buffer_write(out, 0x86);
        buffer_write(out, (uint8_t)(0xC0 | (t << 3) | (t + 4))); // xchg t8,t8h
    }
}

static void write_swap_any(OutputBuffer *out, int r, OpSize size)
{
    if (size == SIZE_L)
    {
        buffer_write(out, 0x0F);
        buffer_write(out, (uint8_t)(0xC8 + r)); // bswap r
    }
    else if (size == SIZE_W)
    {
        buffer_write(out, X86_OPSIZE_PREFIX);
        buffer_write(out, 0xC1);
        buffer_write(out, (uint8_t)(0xC0 | r)); // rol r16,8
        buffer_write(out, 0x08);
    }
}

// A scratch register in EAX..EBX that isn't in `avoid` (a bit per x86
// register number), or -1.
static int pick_scratch(unsigned avoid)
{
    for (int t = 0; t < 4; t++)
        if (!(avoid & (1u << t)))
            return t;
    return -1;
}
#define ERR_NO_SCRATCH \
    "no free scratch register for the byte swap of this memory operation"

static void write_push(OutputBuffer *out, int t) { buffer_write(out, (uint8_t)(0x50 + t)); }
static void write_pop(OutputBuffer *out, int t) { buffer_write(out, (uint8_t)(0x58 + t)); }

// mov t,s  (t is already pushed, so a source of ESP is read through lea)
static void write_copy_reg(OutputBuffer *out, int t, int s)
{
    if (s == 4)
    { // lea t,[esp+4]
        buffer_write(out, 0x8D);
        buffer_write(out, (uint8_t)(0x44 | (t << 3)));
        buffer_write(out, 0x24);
        buffer_write(out, 0x04);
    }
    else
    {
        buffer_write(out, 0x89);
        buffer_write(out, (uint8_t)(0xC0 | (s << 3) | t));
    }
}

// mov t,imm at the operation size (.w writes only the low 16 bits)
static void write_mov_imm(OutputBuffer *out, int t, uint32_t v, OpSize size)
{
    if (size == SIZE_W)
        buffer_write(out, X86_OPSIZE_PREFIX);
    buffer_write(out, (uint8_t)(0xB8 + t));
    write_le(out, v, size == SIZE_W ? 2 : 4);
}

// mov r,[base] (load) at the operation size
static void write_load(OutputBuffer *out, int r, int base, OpSize size)
{
    if (size == SIZE_W)
        buffer_write(out, X86_OPSIZE_PREFIX);
    buffer_write(out, size == SIZE_B ? 0x8A : 0x8B);
    write_modrm_mem(out, r, base);
}

// mov [base],r (store) at the operation size
static void write_store(OutputBuffer *out, int r, int base, OpSize size)
{
    if (size == SIZE_W)
        buffer_write(out, X86_OPSIZE_PREFIX);
    buffer_write(out, size == SIZE_B ? 0x88 : 0x89);
    write_modrm_mem(out, r, base);
}

static bool emit_x86_move_mem(const Operand *operands, OpSize size, OutputBuffer *out)
{
    const Operand *src = &operands[0], *dst = &operands[1];
    bool src_mem = operand_is_memory(src->type);
    bool dst_mem = operand_is_memory(dst->type);
    if (size == SIZE_UNSPEC)
        size = DEFAULT_OPSIZE;
    int n = op_bytes(size);

    int sbase = -1, dbase = -1;
    if (src_mem)
    {
        sbase = x86_reg_code(src->value.reg);
        if (!plain_base(sbase))
            return fail(ERR_MEM_PTR);
    }
    if (dst_mem)
    {
        dbase = x86_reg_code(dst->value.reg);
        if (!plain_base(dbase))
            return fail(ERR_MEM_PTR);
    }

    // memory -> register
    if (src_mem && !dst_mem)
    {
        if (dst->type != OPERAND_REGISTER)
            return false;
        bool to_addr = dst->value.reg >= 8;
        int d = x86_reg_code(dst->value.reg);
        if (d < 0)
            return false;
        if (to_addr && size == SIZE_B)
            return fail("MOVE to an address register can't be byte-sized (MOVEA has no .b)");
        if (!to_addr && d == sbase)
            return fail(ERR_MEM_ALIAS);
        if (!to_addr && size == SIZE_B && d > 3)
            return fail(ERR_BYTE_REG);

        mem_pre(out, src->type, sbase, n);
        if (to_addr && size == SIZE_W)
        { // MOVEA.W: swap, then sign-extend
            int t = pick_scratch((1u << sbase) | (1u << d));
            if (t < 0)
                return fail(ERR_NO_SCRATCH);
            write_push(out, t);
            write_load(out, t, sbase, SIZE_W);
            write_swap(out, t, SIZE_W); // flags untouched, as MOVEA must
            buffer_write(out, 0x0F);
            buffer_write(out, 0xBF); // movsx d,t16
            buffer_write(out, (uint8_t)(0xC0 | (d << 3) | t));
            write_pop(out, t);
        }
        else
        {
            OpSize load_size = to_addr ? SIZE_L : size;
            write_load(out, d, sbase, load_size);
            write_swap_any(out, d, load_size); // a "test" (MOVE) or bswap (MOVEA) follows
        }
        if (!to_addr)
            write_test(out, d, size);
        // Writing the register after the increment makes the increment moot.
        if (!(to_addr && d == sbase))
            mem_post(out, src->type, sbase, n);
        return true;
    }

    // register / immediate -> memory
    if (!src_mem && dst_mem)
    {
        if (src->type == OPERAND_IMMEDIATE)
        {
            if (!imm_fits(src->value.imm, size))
                return fail("immediate value doesn't fit the operation size");
            uint32_t v = (uint32_t)src->value.imm;
            mem_pre(out, dst->type, dbase, n);
            if (size == SIZE_B)
            {
                buffer_write(out, 0xC6);
                write_modrm_mem(out, 0, dbase);
                write_le(out, v, n);
                buffer_write(out, 0x80); // cmp [mem],0
                write_modrm_mem(out, 7, dbase);
                buffer_write(out, 0x00);
            }
            else
            {
                // Word/long: N and Z come from the plain value, then it is
                // stored byte-swapped.
                int t = pick_scratch(1u << dbase);
                if (t < 0)
                    return fail(ERR_NO_SCRATCH);
                write_push(out, t);
                write_mov_imm(out, t, v, size);
                write_test(out, t, size);
                write_swap(out, t, size);
                write_store(out, t, dbase, size);
                write_pop(out, t);
            }
            mem_post(out, dst->type, dbase, n);
            return true;
        }
        if (src->type != OPERAND_REGISTER)
            return false;
        bool from_addr = src->value.reg >= 8;
        int s = x86_reg_code(src->value.reg);
        if (s < 0)
            return false;
        if (from_addr && size == SIZE_B)
            return fail("byte-sized MOVE can't use an address register as the source");
        if (from_addr && s == dbase && dst->type != OPERAND_IND)
            return fail(ERR_MEM_SAMEREG);
        if (!from_addr && s == dbase)
            return fail(ERR_MEM_ALIAS);
        if (size == SIZE_B && s > 3)
            return fail(ERR_BYTE_REG);

        mem_pre(out, dst->type, dbase, n);
        if (size == SIZE_B)
        {
            write_store(out, s, dbase, size);
            write_test(out, s, size);
        }
        else
        {
            write_test(out, s, size); // N,Z of the plain value
            int t = pick_scratch((1u << dbase) | (s <= 3 ? 1u << s : 0));
            if (t < 0)
                return fail(ERR_NO_SCRATCH);
            write_push(out, t);
            write_copy_reg(out, t, s);
            write_swap(out, t, size);
            write_store(out, t, dbase, size);
            write_pop(out, t);
        }
        mem_post(out, dst->type, dbase, n);
        return true;
    }

    // memory -> memory, through a scratch register
    if (!src_mem || !dst_mem)
        return false;
    int t = pick_scratch((1u << sbase) | (1u << dbase)); // EAX, ECX, EDX or EBX
    if (t < 0)
        return fail(ERR_NO_SCRATCH);
    write_push(out, t);
    mem_pre(out, src->type, sbase, n);
    write_load(out, t, sbase, size);
    mem_post(out, src->type, sbase, n);
    write_swap(out, t, size); // plain value, for N and Z
    write_test(out, t, size);
    write_swap(out, t, size); // back to big-endian
    mem_pre(out, dst->type, dbase, n);
    write_store(out, t, dbase, size);
    mem_post(out, dst->type, dbase, n);
    write_pop(out, t); // flags untouched
    return true;
}

// x86 MOVE #imm, reg at the requested size:
//   .b  B0+r ib              (writes only the low byte: AL/CL/DL/BL)
//   .w  66 B8+r iw           (writes only the low 16 bits)
//   .l  B8+r id
// Like the 68K, .b/.w leave the register's upper bits untouched.
// MOVE to an address register is MOVEA: no byte size, .w sign-extends to
// 32 bits, and no flags change. Otherwise 68K MOVE sets N and Z from the
// value and clears V and C (X untouched); x86 "mov" touches no flags, so a
// "test r,r" of the same size follows (84 /r, 66 85 /r or 85 /r): it sets
// SF/ZF, clears CF/OF, and leaves the register alone.
static bool emit_x86_move_imm(const Operand *operands, OpSize size, OutputBuffer *out)
{
    if (operand_is_memory(operands[0].type) || operand_is_memory(operands[1].type))
        return emit_x86_move_mem(operands, size, out);
    if (operands[0].type == OPERAND_REGISTER && operands[1].type == OPERAND_REGISTER)
        return emit_x86_move_reg(&operands[0], &operands[1], size, out);
    const Operand *imm = NULL, *reg = NULL;
    for (int i = 0; i < 2; i++)
    {
        if (operands[i].type == OPERAND_IMMEDIATE)
            imm = &operands[i];
        if (operands[i].type == OPERAND_REGISTER)
            reg = &operands[i];
    }
    if (!imm || !reg)
        return false;
    int r = x86_reg_code(reg->value.reg);
    if (r < 0)
        return false;

    bool is_addr = reg->value.reg >= 8;
    if (size == SIZE_UNSPEC)
        size = DEFAULT_OPSIZE;
    if (is_addr && size == SIZE_B)
        return fail("MOVE to an address register can't be byte-sized (MOVEA has no .b)");
    if (!imm_fits(imm->value.imm, size))
        return fail("immediate value doesn't fit the operation size");
    if (size == SIZE_B && r > 3)
        return fail(ERR_BYTE_REG);

    uint32_t v = (uint32_t)imm->value.imm;
    if (is_addr)
    {
        if (size == SIZE_W)
            v = (uint32_t)(int32_t)(int16_t)v; // MOVEA.W sign-extends
        buffer_write(out, (uint8_t)(0xB8 + r));
        write_le(out, v, 4);
        return true;
    }

    if (size == SIZE_B)
    {
        buffer_write(out, (uint8_t)(0xB0 + r));
        write_le(out, v, 1);
        buffer_write(out, 0x84);
    }
    else if (size == SIZE_W)
    {
        buffer_write(out, X86_OPSIZE_PREFIX);
        buffer_write(out, (uint8_t)(0xB8 + r));
        write_le(out, v, 2);
        buffer_write(out, X86_OPSIZE_PREFIX);
        buffer_write(out, 0x85);
    }
    else
    {
        buffer_write(out, (uint8_t)(0xB8 + r));
        write_le(out, v, 4);
        buffer_write(out, 0x85);
    }
    buffer_write(out, (uint8_t)(0xC0 | (r << 3) | r));
    return true;
}

// x86 "LEA r32, [disp32]": opcode 8D, ModRM = 00 rrr 101 (absolute
// 32-bit address, no base register), then the address as a 4-byte
// little-endian value. main.c has already turned the label operand into
// an immediate holding the label's absolute address.
static bool emit_x86_lea(const Operand *operands, OutputBuffer *out)
{
    const Operand *addr = &operands[0], *reg = &operands[1];
    if (addr->type == OPERAND_IND && reg->type == OPERAND_REGISTER && reg->value.reg >= 8)
    {
        // LEA (An),Am (and d(An),Am, which the displacement wrapper turned into this):
        // Am = An, a plain register copy.
        int s = x86_reg_code(addr->value.reg), d = x86_reg_code(reg->value.reg);
        if (s < 0 || d < 0)
            return false;
        if (s != d)
        {
            buffer_write(out, 0x89); // mov d,s
            buffer_write(out, (uint8_t)(0xC0 | (s << 3) | d));
        }
        return true;
    }
    if (addr->type != OPERAND_IMMEDIATE || reg->type != OPERAND_REGISTER)
        return false;
    // Like the real 68K, LEA targets an address register (A0-A7) only.
    if (reg->value.reg < 8)
        return false;
    int r = x86_reg_code(reg->value.reg);
    if (r < 0)
        return false;

    buffer_write(out, 0x8D);
    buffer_write(out, (uint8_t)((r << 3) | 0x05));
    uint32_t v = (uint32_t)addr->value.imm;
    buffer_write(out, (uint8_t)(v & 0xFF));
    buffer_write(out, (uint8_t)((v >> 8) & 0xFF));
    buffer_write(out, (uint8_t)((v >> 16) & 0xFF));
    buffer_write(out, (uint8_t)((v >> 24) & 0xFF));
    return true;
}

// x86 ADD / SUB, with 68K operand order (op src, dst  ->  dst = dst op src),
// at the requested size (.b operates on the low byte only, .w on the low 16
// bits, leaving the rest of the register untouched, as on the 68K):
//   op #imm, Dn : 80 /n ib | 66 81 /n iw | 81 /n id   (ModRM = 11 nnn ddd)
//   op Ds,  Dn  : 00 /r    | 66 01 /r    | 01 /r      (ModRM = 11 sss ddd)
// with /n = /0 and base opcode 00/01 for ADD, /5 and 28/29 for SUB.
// x86 ADD/SUB set ZF/SF/CF/OF from the result at that size, which is what
// the 68K sets in Z/N/C/V (for SUB, x86 CF is a borrow, like the 68K's C),
// so no extra code is needed for the condition codes.
static bool emit_x86_addsub(const Operand *operands, OpSize size, bool is_sub,
                            OutputBuffer *out)
{
    const Operand *src = &operands[0], *dst = &operands[1];
    if (dst->type != OPERAND_REGISTER)
        return false;
    // Like the real 68K, these target a data register (A-register targets
    // would be ADDA/SUBA, different instructions).
    if (dst->value.reg > 7)
        return fail(is_sub ? "SUB needs a data register (D0-D7) destination (SUBA for address registers)"
                           : "ADD needs a data register (D0-D7) destination (ADDA for address registers)");
    int d = x86_reg_code(dst->value.reg);
    if (d < 0)
        return false;
    if (size == SIZE_UNSPEC)
        size = DEFAULT_OPSIZE;
    if (size == SIZE_B && d > 3)
        return fail(ERR_BYTE_REG);

    if (src->type == OPERAND_IMMEDIATE)
    {
        if (!imm_fits(src->value.imm, size))
            return fail("immediate value doesn't fit the operation size");
        if (size == SIZE_W)
            buffer_write(out, X86_OPSIZE_PREFIX);
        buffer_write(out, size == SIZE_B ? 0x80 : 0x81);
        buffer_write(out, (uint8_t)((is_sub ? 0xE8 : 0xC0) | d));
        write_le(out, (uint32_t)src->value.imm, size == SIZE_B ? 1 : size == SIZE_W ? 2
                                                                                    : 4);
        return true;
    }
    if (src->type == OPERAND_REGISTER)
    {
        if (size == SIZE_B && src->value.reg >= 8)
            return fail(is_sub ? "byte-sized SUB can't use an address register as the source"
                               : "byte-sized ADD can't use an address register as the source");
        int sr = x86_reg_code(src->value.reg);
        if (sr < 0)
            return false;
        if (size == SIZE_B && sr > 3)
            return fail(ERR_BYTE_REG);
        if (size == SIZE_W)
            buffer_write(out, X86_OPSIZE_PREFIX);
        buffer_write(out, (uint8_t)((is_sub ? 0x28 : 0x00) + (size == SIZE_B ? 0 : 1)));
        buffer_write(out, (uint8_t)(0xC0 | (sr << 3) | d));
        return true;
    }
    return false;
}

// The arithmetic/logic group shares one x86 encoding scheme: base opcode 00 ADD, 08 OR,
// 20 AND, 28 SUB, 30 XOR, 38 CMP, "/digit" 0 1 4 5 6 7 in the 80/81 immediate group.
// (CMP, CMPA and CMPI only compare: they never store a result.)
static int x86_alu_base(const char *m)
{
    if (strcmp(m, "ADD") == 0)
        return 0x00;
    if (strcmp(m, "OR") == 0)
        return 0x08;
    if (strcmp(m, "AND") == 0)
        return 0x20;
    if (strcmp(m, "SUB") == 0)
        return 0x28;
    if (strcmp(m, "EOR") == 0)
        return 0x30;
    return 0x38; // CMP, CMPA, CMPI
}

static bool x86_alu_compares(const char *m)
{
    return strcmp(m, "CMP") == 0 || strcmp(m, "CMPA") == 0 || strcmp(m, "CMPI") == 0;
}

static int x86_logic_opcode(const char *mnemonic, bool byte, bool memory_to_reg)
{
    return x86_alu_base(mnemonic) + (byte ? 0 : 1) + (memory_to_reg ? 2 : 0);
}

// AND/OR/EOR #imm,<ea> (ANDI/ORI/EORI): the 80/81 group, /4 AND, /1 OR, /6 XOR.
// A memory destination is big-endian, so word/long work on a swapped copy in a
// scratch register, like the register/memory forms below.
static bool emit_x86_logic_imm(const OpcodeEntry *entry, int32_t imm, const Operand *dst,
                               OpSize size, OutputBuffer *out)
{
    if (size == SIZE_B && (imm < -128 || imm > 255))
        return fail("the immediate does not fit in a byte");
    if (size == SIZE_W && (imm < -32768 || imm > 65535))
        return fail("the immediate does not fit in a word");
    int ext = x86_alu_base(entry->mnemonic) >> 3; // 80/81 group: ADD 0 OR 1 AND 4 SUB 5 XOR 6 CMP 7
    bool compare = x86_alu_compares(entry->mnemonic);
    int bytes = size == SIZE_B ? 1 : size == SIZE_W ? 2 : 4;
    if (dst->type == OPERAND_REGISTER)
    {
        if (dst->value.reg >= 8)
            return fail("an immediate needs a data register or memory destination");
        int d = x86_reg_code(dst->value.reg);
        if (size == SIZE_B && d > 3)
            return fail(ERR_BYTE_REG);
        if (size == SIZE_W)
            buffer_write(out, X86_OPSIZE_PREFIX);
        buffer_write(out, size == SIZE_B ? 0x80 : 0x81);
        buffer_write(out, (uint8_t)(0xC0 | (ext << 3) | d));
        write_le(out, (uint32_t)imm, bytes);
        return true;
    }
    if (!operand_is_memory(dst->type))
        return false;
    int base = x86_reg_code(dst->value.reg);
    if (!plain_base(base))
        return fail(ERR_MEM_PTR);
    mem_pre(out, dst->type, base, op_bytes(size));
    if (size == SIZE_B)
    {
        buffer_write(out, 0x80);
        write_modrm_mem(out, ext, base);
        write_le(out, (uint32_t)imm, 1);
    }
    else
    {
        int t = pick_scratch(1u << base);
        if (t < 0)
            return fail(ERR_NO_SCRATCH);
        write_push(out, t);
        write_load(out, t, base, size);
        write_swap(out, t, size);
        if (size == SIZE_W)
            buffer_write(out, X86_OPSIZE_PREFIX);
        buffer_write(out, 0x81);
        buffer_write(out, (uint8_t)(0xC0 | (ext << 3) | t));
        write_le(out, (uint32_t)imm, bytes);
        if (!compare)
        {
            write_swap(out, t, size);
            write_store(out, t, base, size);
        }
        write_pop(out, t);
    }
    mem_post(out, dst->type, base, op_bytes(size));
    return true;
}

static bool emit_x86_logic(const OpcodeEntry *entry, const Operand *operands,
                           OpSize size, OutputBuffer *out)
{
    const Operand *src = &operands[0], *dst = &operands[1];
    if (size == SIZE_UNSPEC)
        size = DEFAULT_OPSIZE;
    if (src->type == OPERAND_IMMEDIATE)
        return emit_x86_logic_imm(entry, src->value.imm, dst, size, out);
    if (src->type == OPERAND_REGISTER && dst->type == OPERAND_REGISTER)
    {
        if (src->value.reg >= 8 || dst->value.reg >= 8)
            return fail("AND/OR/EOR register operations need data registers");
        int s = x86_reg_code(src->value.reg), d = x86_reg_code(dst->value.reg);
        if (size == SIZE_B && (s > 3 || d > 3))
            return fail(ERR_BYTE_REG);
        if (size == SIZE_W)
            buffer_write(out, X86_OPSIZE_PREFIX);
        buffer_write(out, (uint8_t)x86_logic_opcode(entry->mnemonic, size == SIZE_B, false));
        buffer_write(out, (uint8_t)(0xC0 | (s << 3) | d));
        return true;
    }

    bool src_mem = operand_is_memory(src->type);
    bool dst_mem = operand_is_memory(dst->type);
    if (src_mem == dst_mem)
        return false;
    bool compare = x86_alu_compares(entry->mnemonic);
    if (compare && dst_mem)
        return fail("CMP can't compare into memory (use CMPI #imm,<ea>, or CMP <ea>,Dn)");
    const Operand *regop = src_mem ? dst : src;
    // CMP/CMPA <ea>,An compares all 32 bits of An (a .w source is sign-extended first)
    bool cmpa = compare && src_mem && regop->type == OPERAND_REGISTER && regop->value.reg >= 8;
    if (regop->type != OPERAND_REGISTER || (regop->value.reg >= 8 && !cmpa))
        return fail(regop->type == OPERAND_REGISTER && regop->value.reg >= 8
                        ? "ADD/SUB need a data register (use ADDA/SUBA for address registers)"
                        : "memory operations need a data register");
    if (cmpa && size == SIZE_B)
        return fail("comparing with an address register can't be byte-sized (CMPA has no .b)");
    int r = x86_reg_code(regop->value.reg);
    if (r < 0)
        return false;
    if (size == SIZE_B && r > 3)
        return fail(ERR_BYTE_REG);
    const Operand *mem = src_mem ? src : dst;
    int base = x86_reg_code(mem->value.reg);
    if (!plain_base(base))
        return fail(ERR_MEM_PTR);
    mem_pre(out, mem->type, base, op_bytes(size));
    if (size == SIZE_B)
    {
        buffer_write(out, (uint8_t)x86_logic_opcode(entry->mnemonic, true, src_mem));
        write_modrm_mem(out, r, base);
    }
    else
    {
        // Word/long: work on the plain value in a scratch register. The
        // logic op comes last (or just before the swap back, which changes
        // no flags), so N and Z are those of the result.
        if (r == 4)
            return fail(ERR_ESP_SWAP);
        int t = pick_scratch((1u << base) | (r <= 3 ? 1u << r : 0));
        if (t < 0)
            return fail(ERR_NO_SCRATCH);
        write_push(out, t);
        write_load(out, t, base, size);
        write_swap(out, t, size);
        bool wide = cmpa && size == SIZE_W; // sign-extend, then a full 32-bit compare
        if (wide)
        {
            buffer_write(out, 0x0F);
            buffer_write(out, 0xBF); // movsx t, t16
            buffer_write(out, (uint8_t)(0xC0 | (t << 3) | t));
        }
        if (size == SIZE_W && !wide)
            buffer_write(out, X86_OPSIZE_PREFIX);
        buffer_write(out, (uint8_t)x86_logic_opcode(entry->mnemonic, false, false));
        if (src_mem)
        {
            buffer_write(out, (uint8_t)(0xC0 | (t << 3) | r)); // r = r op t
        }
        else
        {
            buffer_write(out, (uint8_t)(0xC0 | (r << 3) | t)); // t = t op r
            write_swap(out, t, size);
            write_store(out, t, base, size);
        }
        write_pop(out, t);
    }
    mem_post(out, mem->type, base, op_bytes(size));
    return true;
}

// ADDA / SUBA <ea>,An: An = An +/- source, the source sign-extended from a word for .w, and NO
// flags change (the 68K leaves CCR alone, x86 ADD/SUB would not), so the add/sub is bracketed
// by pushfd/popfd. Because of the push, D4 (ESP) can't be the source. A .w register or memory
// source goes through a scratch register: movsx t,src16, then the add. (An is a real register:
// A0 = ESI, or the stand-in the spill wrapper picked for A1-A7.)
static bool emit_x86_adda(const Operand *operands, OpSize size, bool is_sub, OutputBuffer *out)
{
    const Operand *src = &operands[0], *dst = &operands[1];
    if (dst->type != OPERAND_REGISTER || dst->value.reg < 8)
        return fail(is_sub ? "SUBA needs an address register destination (use SUB for data registers)"
                           : "ADDA needs an address register destination (use ADD for data registers)");
    if (size == SIZE_UNSPEC)
        size = DEFAULT_OPSIZE;
    if (size == SIZE_B)
        return fail("ADDA/SUBA have no byte size");
    int d = x86_reg_code(dst->value.reg);
    if (d < 0)
        return false;
    int ext = is_sub ? 5 : 0;            // 81 /0 add, 81 /5 sub (immediate group)
    uint8_t rm_op = is_sub ? 0x29 : 0x01; // add/sub r/m32, r32

    if (src->type == OPERAND_IMMEDIATE)
    {
        if (!imm_fits(src->value.imm, size))
            return fail("immediate value doesn't fit the operation size");
        uint32_t v = size == SIZE_W ? (uint32_t)(int32_t)(int16_t)src->value.imm
                                    : (uint32_t)src->value.imm;
        buffer_write(out, 0x9C); // pushfd
        buffer_write(out, 0x81);
        buffer_write(out, (uint8_t)(0xC0 | (ext << 3) | d));
        write_le(out, v, 4);
        buffer_write(out, 0x9D); // popfd
        return true;
    }
    if (src->type == OPERAND_REGISTER)
    {
        int s = x86_reg_code(src->value.reg);
        if (s < 0)
            return false;
        if (s == 4)
            return fail("D4 maps to ESP on this target, so it can't be the source of ADDA/SUBA");
        if (size == SIZE_W)
        {
            int t = pick_scratch((1u << d) | (s <= 3 ? 1u << s : 0));
            if (t < 0)
                return fail(ERR_NO_SCRATCH);
            write_push(out, t);
            buffer_write(out, 0x0F);
            buffer_write(out, 0xBF); // movsx t, s16
            buffer_write(out, (uint8_t)(0xC0 | (t << 3) | s));
            buffer_write(out, 0x9C);
            buffer_write(out, rm_op);
            buffer_write(out, (uint8_t)(0xC0 | (t << 3) | d));
            buffer_write(out, 0x9D);
            write_pop(out, t);
            return true;
        }
        buffer_write(out, 0x9C);
        buffer_write(out, rm_op);
        buffer_write(out, (uint8_t)(0xC0 | (s << 3) | d));
        buffer_write(out, 0x9D);
        return true;
    }
    if (!operand_is_memory(src->type))
        return false;
    int base = x86_reg_code(src->value.reg);
    if (!plain_base(base))
        return fail(ERR_MEM_PTR);
    int t = pick_scratch((1u << base) | (1u << d));
    if (t < 0)
        return fail(ERR_NO_SCRATCH);
    mem_pre(out, src->type, base, op_bytes(size));
    write_push(out, t);
    write_load(out, t, base, size);
    write_swap(out, t, size);
    if (size == SIZE_W)
    {
        buffer_write(out, 0x0F);
        buffer_write(out, 0xBF); // movsx t, t16
        buffer_write(out, (uint8_t)(0xC0 | (t << 3) | t));
    }
    buffer_write(out, 0x9C);
    buffer_write(out, rm_op);
    buffer_write(out, (uint8_t)(0xC0 | (t << 3) | d));
    buffer_write(out, 0x9D);
    write_pop(out, t);
    mem_post(out, src->type, base, op_bytes(size));
    return true;
}

// CMPM (Ay)+,(Ax)+: compare the memory at Ax with the memory at Ay (Ax - Ay, the flags are CMP's),
// then both pointers move on by the operand size. The source is fetched first, so with Ay == Ax the
// second operand sits right behind the first, as on the 68K. Two scratch registers hold the
// byte-swapped values; the pointer updates (LEA) don't touch the flags, and the CMP comes last.
static bool emit_x86_cmpm(const Operand *operands, OpSize size, OutputBuffer *out)
{
    const Operand *src = &operands[0], *dst = &operands[1];
    if (src->type != OPERAND_POSTINC || dst->type != OPERAND_POSTINC)
        return false;
    if (size == SIZE_UNSPEC)
        size = DEFAULT_OPSIZE;
    int bs = x86_reg_code(src->value.reg), bd = x86_reg_code(dst->value.reg);
    if (bs < 0 || bd < 0 || !plain_base(bs) || !plain_base(bd))
        return fail(ERR_MEM_PTR);
    uint32_t taken = (1u << bs) | (1u << bd);
    int t1 = pick_scratch(taken);
    int t2 = t1 < 0 ? -1 : pick_scratch(taken | (1u << t1));
    if (t1 < 0 || t2 < 0)
        return fail(ERR_NO_SCRATCH);
    write_push(out, t1);
    write_push(out, t2);
    write_load(out, t1, bs, size);
    write_swap(out, t1, size);
    mem_post(out, src->type, bs, op_bytes(size));
    write_load(out, t2, bd, size);
    write_swap(out, t2, size);
    mem_post(out, dst->type, bd, op_bytes(size));
    if (size == SIZE_W)
        buffer_write(out, X86_OPSIZE_PREFIX);
    buffer_write(out, size == SIZE_B ? 0x38 : 0x39); // cmp t2, t1: t2 - t1
    buffer_write(out, (uint8_t)(0xC0 | (t1 << 3) | t2));
    write_pop(out, t2);
    write_pop(out, t1);
    return true;
}

static bool emit_x86_clrtst(const char *mnemonic, const Operand *operand,
                            OpSize size, OutputBuffer *out)
{
    bool is_clr = strcmp(mnemonic, "CLR") == 0;
    if (size == SIZE_UNSPEC)
        size = DEFAULT_OPSIZE;
    if (operand->type == OPERAND_REGISTER)
    {
        if (operand->value.reg >= 8)
            return fail(is_clr ? "CLR needs a data register or memory destination"
                               : "TST needs a data register or memory operand");
        int r = x86_reg_code(operand->value.reg);
        if (size == SIZE_B && r > 3)
            return fail(ERR_BYTE_REG);
        if (size == SIZE_W)
            buffer_write(out, X86_OPSIZE_PREFIX);
        if (is_clr)
        {
            buffer_write(out, size == SIZE_B ? 0x30 : 0x31);
            buffer_write(out, (uint8_t)(0xC0 | (r << 3) | r));
        }
        else
        {
            buffer_write(out, size == SIZE_B ? 0x84 : 0x85);
            buffer_write(out, (uint8_t)(0xC0 | (r << 3) | r));
        }
        return true;
    }
    if (!operand_is_memory(operand->type))
        return false;
    int base = x86_reg_code(operand->value.reg);
    if (!plain_base(base))
        return fail(ERR_MEM_PTR);
    int n = op_bytes(size);
    mem_pre(out, operand->type, base, n);
    if (is_clr)
    {
        // All-zero bytes read the same in either byte order.
        if (size == SIZE_W)
            buffer_write(out, X86_OPSIZE_PREFIX);
        buffer_write(out, size == SIZE_B ? 0xC6 : 0xC7);
        write_modrm_mem(out, 0, base);
        write_le(out, 0, n);
        if (size == SIZE_W)
            buffer_write(out, X86_OPSIZE_PREFIX);
        buffer_write(out, size == SIZE_B ? 0x80 : 0x83); // cmp [mem],0
        write_modrm_mem(out, 7, base);
        buffer_write(out, 0);
    }
    else if (size == SIZE_B)
    {
        // CMP [mem],0 sets N,Z like 68K TST. (TEST [mem],0 would always yield Z=1.)
        buffer_write(out, 0x80);
        write_modrm_mem(out, 7, base);
        buffer_write(out, 0);
    }
    else
    {
        // Word/long: the sign bit is in the first byte in memory, so test the
        // plain value in a scratch register.
        int t = pick_scratch(1u << base);
        if (t < 0)
            return fail(ERR_NO_SCRATCH);
        write_push(out, t);
        write_load(out, t, base, size);
        write_swap_any(out, t, size);
        write_test(out, t, size);
        write_pop(out, t);
    }
    mem_post(out, operand->type, base, n);
    return true;
}

static bool emit_x86_quick(const Operand *operands, OpSize size, bool is_sub,
                           OutputBuffer *out)
{
    const Operand *imm = &operands[0], *dst = &operands[1];
    int q = imm->value.imm;
    if (q < 1 || q > 8)
        return fail("ADDQ/SUBQ immediate must be in the range 1..8");
    OpSize requested = size;
    if (size == SIZE_UNSPEC)
        size = DEFAULT_OPSIZE;
    if (dst->type == OPERAND_REGISTER && dst->value.reg >= 8)
    {
        if (requested == SIZE_B)
            return fail("ADDQ/SUBQ to an address register can't be byte-sized");
        int r = x86_reg_code(dst->value.reg);
        if (r < 0)
            return false;
        buffer_write(out, 0x8D);
        buffer_write(out, (uint8_t)(0x40 | (r << 3) | r));
        buffer_write(out, (uint8_t)(is_sub ? -q : q));
        return true;
    }
    if (operand_is_memory(dst->type))
    {
        int base = x86_reg_code(dst->value.reg);
        if (!plain_base(base))
            return fail(ERR_MEM_PTR);
        mem_pre(out, dst->type, base, op_bytes(size));
        if (size == SIZE_B)
        {
            buffer_write(out, 0x80);
            write_modrm_mem(out, is_sub ? 5 : 0, base);
            buffer_write(out, (uint8_t)q);
        }
        else
        {
            // Word/long: add/sub on the plain value in a scratch register
            // (the carry has to ripple the 68K way), then store it swapped.
            int t = pick_scratch(1u << base);
            if (t < 0)
                return fail(ERR_NO_SCRATCH);
            write_push(out, t);
            write_load(out, t, base, size);
            write_swap(out, t, size);
            if (size == SIZE_W)
                buffer_write(out, X86_OPSIZE_PREFIX);
            buffer_write(out, 0x83);
            buffer_write(out, (uint8_t)((is_sub ? 0xE8 : 0xC0) | t));
            buffer_write(out, (uint8_t)q);
            write_swap(out, t, size); // flags untouched
            write_store(out, t, base, size);
            write_pop(out, t);
        }
        mem_post(out, dst->type, base, op_bytes(size));
        return true;
    }
    Operand adjusted[2] = {*imm, *dst};
    adjusted[0].value.imm = q;
    return emit_x86_addsub(adjusted, size, is_sub, out);
}

static bool emit_x86_moveq(const Operand *operands, OutputBuffer *out)
{
    const Operand *imm = &operands[0], *dst = &operands[1];
    if (imm->type != OPERAND_IMMEDIATE || dst->type != OPERAND_REGISTER ||
        dst->value.reg >= 8)
        return fail("MOVEQ requires an immediate and a data register");
    if (imm->value.imm < -128 || imm->value.imm > 127)
        return fail("MOVEQ immediate must fit in a signed byte");
    int d = x86_reg_code(dst->value.reg);
    if (d < 0)
        return false;
    buffer_write(out, (uint8_t)(0xB8 + d));
    write_le(out, (uint32_t)(int32_t)(int8_t)imm->value.imm, 4);
    write_test(out, d, SIZE_L);
    return true;
}

static bool emit_x86_jump(const char *mnemonic, const Operand *operand,
                          OutputBuffer *out)
{
    bool call = strcmp(mnemonic, "JSR") == 0;
    if (operand->type == OPERAND_IMMEDIATE)
    {
        int32_t rel = g_final_pass
                          ? (int32_t)((uint32_t)operand->value.imm - (g_pc + 5))
                          : 0;
        buffer_write(out, call ? 0xE8 : 0xE9);
        write_le(out, (uint32_t)rel, 4);
        return true;
    }
    if (operand->type != OPERAND_IND)
        return fail("JMP/JSR support labels and (An) indirect targets");
    if (operand->value.reg >= 9 && operand->value.reg <= 15)
    {
        buffer_write(out, 0xFF);
        buffer_write(out, call ? 0x15 : 0x25); // indirect through absolute slot
        write_le(out, g_regfile_base + 4u * (uint32_t)operand->value.reg, 4);
        return true;
    }
    int r = x86_reg_code(operand->value.reg);
    if (!plain_base(r))
        return fail(ERR_MEM_PTR);
    buffer_write(out, 0xFF);
    write_modrm_mem(out, call ? 2 : 4, r);
    return true;
}

static bool emit_x86_dbra(const Operand *operands, OutputBuffer *out)
{
    const Operand *reg = &operands[0], *target = &operands[1];
    if (reg->type != OPERAND_REGISTER || reg->value.reg >= 8 ||
        target->type != OPERAND_IMMEDIATE)
        return fail("DBRA requires a data register and a label");
    int r = x86_reg_code(reg->value.reg);
    if (r == 4)
        return fail("DBRA can't use D4 on this target");
    int32_t rel = g_final_pass
                      ? (int32_t)((uint32_t)target->value.imm - (g_pc + 15))
                      : 0;
    buffer_write(out, 0x9C); // pushfd
    buffer_write(out, 0x66);
    buffer_write(out, (uint8_t)(0x48 + r)); // dec Dn.w
    buffer_write(out, 0x66);
    buffer_write(out, 0x83);
    buffer_write(out, (uint8_t)(0xF8 | r));
    buffer_write(out, 0xFF); // cmp Dn.w,-1
    buffer_write(out, 0x74);
    buffer_write(out, 0x06); // skip popfd+jmp at -1
    buffer_write(out, 0x9D); // popfd
    buffer_write(out, 0xE9);
    write_le(out, (uint32_t)rel, 4);
    buffer_write(out, 0x9D); // popfd, no branch
    return true;
}

static void write_slot_access(OutputBuffer *out, uint8_t opcode, int t, int reg);

// ---- Scc / DBcc / EXG / PEA (x86) --------------------------------------------
// The 68K N,Z,V,C flags live in the x86 SF,ZF,OF,CF with the same meaning (see
// k_bcc), so every 68K condition is one x86 condition code.
//
// Scc <ea>        byte = 0xFF if the condition holds, else 0x00; flags unchanged.
//                 SETcc gives 01/00 and NEG turns 01 into FF but changes the flags,
//                 so the sequence runs between pushfd and popfd:
//                   register: pushfd; setcc r8; neg r8; popfd        (D0-D3 only)
//                   memory:   pushfd; setcc [m]; neg byte [m]; popfd
//                 ST and SF are plain stores of FF / 00.
// DBcc Dn,label   if the condition holds: fall through (Dn untouched); else
//                 Dn.w -= 1 and branch unless Dn.w became -1. Flags unchanged.
//                 DBT therefore never does anything (one NOP); DBF/DBRA is the
//                 older loop-only form above.
//                   pushfd; jcc done; dec Dn.w; cmp Dn.w,-1; je done; popfd;
//                   jmp target; done: popfd                          (18 bytes)
#define COND_TRUE (-2)
#define COND_FALSE (-3)

// Condition suffix ("EQ", "HI", "T", "F", ...) -> x86 condition code,
// COND_TRUE / COND_FALSE, or -1 when it isn't a condition.
static int cond_suffix_x86_cc(const char *suffix, bool allow_ra)
{
    if (strcmp(suffix, "T") == 0)
        return COND_TRUE;
    if (strcmp(suffix, "F") == 0 || (allow_ra && strcmp(suffix, "RA") == 0))
        return COND_FALSE;
    if (strlen(suffix) < 2 || strlen(suffix) > 3)
        return -1;
    char name[8];
    snprintf(name, sizeof name, "B%s", suffix);
    return bcc_x86_cc(name);
}

static bool emit_x86_scc(const char *mnemonic, const Operand *operand, OpSize size,
                         OutputBuffer *out)
{
    int cc = cond_suffix_x86_cc(mnemonic + 1, false);
    if (cc == -1)
        return false;
    if (size != SIZE_UNSPEC && size != SIZE_B)
        return fail("Scc is byte-sized only");
    bool constant = cc == COND_TRUE || cc == COND_FALSE;
    uint8_t value = cc == COND_TRUE ? 0xFF : 0x00;
    if (operand->type == OPERAND_REGISTER)
    {
        if (operand->value.reg >= 8)
            return fail("Scc needs a data register or memory destination");
        int r = x86_reg_code(operand->value.reg);
        if (r < 0)
            return false;
        if (r > 3)
            return fail(ERR_BYTE_REG);
        if (constant)
        {
            buffer_write(out, (uint8_t)(0xB0 + r)); // mov r8,imm8 (no flag change)
            buffer_write(out, value);
            return true;
        }
        buffer_write(out, 0x9C); // pushfd
        buffer_write(out, 0x0F);
        buffer_write(out, (uint8_t)(0x90 + cc)); // setcc r8
        buffer_write(out, (uint8_t)(0xC0 | r));
        buffer_write(out, 0xF6); // neg r8
        buffer_write(out, (uint8_t)(0xD8 | r));
        buffer_write(out, 0x9D); // popfd
        return true;
    }
    if (!operand_is_memory(operand->type))
        return false;
    int base = x86_reg_code(operand->value.reg);
    if (!plain_base(base))
        return fail(ERR_MEM_PTR);
    mem_pre(out, operand->type, base, 1);
    if (constant)
    {
        buffer_write(out, 0xC6); // mov byte [m],imm8
        write_modrm_mem(out, 0, base);
        buffer_write(out, value);
    }
    else
    {
        buffer_write(out, 0x9C); // pushfd
        buffer_write(out, 0x0F);
        buffer_write(out, (uint8_t)(0x90 + cc)); // setcc byte [m]
        write_modrm_mem(out, 0, base);
        buffer_write(out, 0xF6); // neg byte [m]
        write_modrm_mem(out, 3, base);
        buffer_write(out, 0x9D); // popfd
    }
    mem_post(out, operand->type, base, 1);
    return true;
}

static bool emit_x86_dbcc(const char *mnemonic, const Operand *operands, OutputBuffer *out)
{
    int cc = cond_suffix_x86_cc(mnemonic + 2, true);
    if (cc == -1)
        return false;
    const Operand *reg = &operands[0], *target = &operands[1];
    if (reg->type != OPERAND_REGISTER || reg->value.reg >= 8 ||
        target->type != OPERAND_IMMEDIATE)
        return fail("DBcc requires a data register and a label");
    if (cc == COND_FALSE)
        return emit_x86_dbra(operands, out);
    if (cc == COND_TRUE)
    {
        buffer_write(out, 0x90); // the condition always holds: no decrement, no branch
        return true;
    }
    int r = x86_reg_code(reg->value.reg);
    if (r == 4)
        return fail("DBcc can't use D4 on this target");
    int32_t rel = g_final_pass
                      ? (int32_t)((uint32_t)target->value.imm - (g_pc + 17))
                      : 0;
    buffer_write(out, 0x9C); // pushfd
    buffer_write(out, (uint8_t)(0x70 + cc));
    buffer_write(out, 14); // jcc done
    buffer_write(out, 0x66);
    buffer_write(out, (uint8_t)(0x48 + r)); // dec Dn.w
    buffer_write(out, 0x66);
    buffer_write(out, 0x83);
    buffer_write(out, (uint8_t)(0xF8 | r));
    buffer_write(out, 0xFF); // cmp Dn.w,-1
    buffer_write(out, 0x74);
    buffer_write(out, 6);    // je done
    buffer_write(out, 0x9D); // popfd
    buffer_write(out, 0xE9);
    write_le(out, (uint32_t)rel, 4); // jmp target
    buffer_write(out, 0x9D);         // done: popfd
    return true;
}

// EXG Rx,Ry (long): swaps two registers (Dn/An in any mix); flags unchanged.
// D0-D7 and A0 are x86 registers (xchg); A1-A7 live in the register block
// (xchg [slot],r; two block registers go through a pushed EAX).
static bool emit_x86_exg(const Operand *operands, OpSize size, OutputBuffer *out)
{
    const Operand *a = &operands[0], *b = &operands[1];
    if (a->type != OPERAND_REGISTER || b->type != OPERAND_REGISTER)
        return fail("EXG needs two registers");
    if (size != SIZE_UNSPEC && size != SIZE_L)
        return fail("EXG is long-sized only");
    int ra = a->value.reg, rb = b->value.reg;
    if (ra == rb)
    {
        buffer_write(out, 0x90); // swapping a register with itself changes nothing
        return true;
    }
    if ((ra == 6 && rb == 8) || (ra == 8 && rb == 6))
        return fail("D6 shares a register with A0 on this target, so EXG can't swap them");
    bool sa = ra >= 9 && ra <= 15, sb = rb >= 9 && rb <= 15;
    if (!sa && !sb)
    {
        int ca = x86_reg_code(ra), cb = x86_reg_code(rb);
        if (ca < 0 || cb < 0)
            return false;
        buffer_write(out, 0x87); // xchg r/m32,r32
        buffer_write(out, (uint8_t)(0xC0 | (ca << 3) | cb));
        return true;
    }
    if (sa != sb)
    {
        int slot = sa ? ra : rb;
        int phys = x86_reg_code(sa ? rb : ra);
        if (phys < 0)
            return false;
        write_slot_access(out, 0x87, phys, slot); // xchg [slot],r32
        return true;
    }
    buffer_write(out, 0x50);                 // push eax
    write_slot_access(out, 0x8B, 0, ra);     // mov eax,[A]
    write_slot_access(out, 0x87, 0, rb);     // xchg eax,[B]
    write_slot_access(out, 0x89, 0, ra);     // mov [A],eax
    buffer_write(out, 0x58);                 // pop eax
    return true;
}

// PEA <ea>: A7 -= 4, then the 32-bit effective address is stored at (A7),
// big-endian like every long in 68K memory. <ea> is a label, (An) or d(An).
// A7 is just a register-block entry here (nothing sets it up), so the program
// must load A7 with a stack area first. Flags unchanged. EAX and ECX are
// saved around the sequence.
//   t1 = EA; t2 = [A7slot] - 4; [A7slot] = t2; bswap t1; mov [t2],t1
static bool emit_x86_pea(const Operand *operand, OpSize size, OutputBuffer *out)
{
    if (size != SIZE_UNSPEC && size != SIZE_L)
        return fail("PEA is long-sized only");
    const int t1 = 0, t2 = 1; // EAX, ECX
    buffer_write(out, (uint8_t)(0x50 + t1));
    buffer_write(out, (uint8_t)(0x50 + t2));
    if (operand->type == OPERAND_IMMEDIATE)
    {
        buffer_write(out, (uint8_t)(0xB8 + t1)); // mov t1,imm32
        write_le(out, (uint32_t)operand->value.imm, 4);
    }
    else if (operand->type == OPERAND_IND || operand->type == OPERAND_DISP)
    {
        int reg = operand->value.reg;
        int32_t d = operand->type == OPERAND_DISP ? operand->disp : 0;
        bool fixed = operand->type == OPERAND_DISP && operand->symbol != NULL;
        if (reg >= 9 && reg <= 15)
            write_slot_access(out, 0x8B, t1, reg); // mov t1,[An slot]
        else
        {
            int c = x86_reg_code(reg);
            if (c < 0)
                return false;
            buffer_write(out, 0x89); // mov t1,An
            buffer_write(out, (uint8_t)(0xC0 | (c << 3) | t1));
        }
        if (operand->type == OPERAND_DISP && (d != 0 || fixed))
        {
            buffer_write(out, 0x8D); // lea t1,[t1+disp32] (same length in every pass)
            buffer_write(out, (uint8_t)(0x80 | (t1 << 3) | t1));
            write_le(out, (uint32_t)d, 4);
        }
    }
    else
        return fail("PEA takes a label, (An) or d(An)");
    write_slot_access(out, 0x8B, t2, 15); // mov t2,[A7]
    write_ptr_adjust(out, t2, -4);        // lea t2,[t2-4]
    write_slot_access(out, 0x89, t2, 15); // mov [A7],t2
    buffer_write(out, 0x0F);              // bswap t1
    buffer_write(out, (uint8_t)(0xC8 + t1));
    buffer_write(out, 0x89); // mov [t2],t1
    buffer_write(out, (uint8_t)((t1 << 3) | t2));
    buffer_write(out, (uint8_t)(0x58 + t2));
    buffer_write(out, (uint8_t)(0x58 + t1));
    return true;
}


// LINK An,#d / UNLK An (x86). A7 is a register-block entry (see PEA).
//   LINK: A7 -= 4; store An (big-endian) at (A7); An = A7; A7 += d (sign-extended 16 bits).
//   UNLK: A7 = An; An = long at (A7), big-endian; A7 += 4.
// No flag changes. A7 itself is refused as the register: what the 68K does with
// LINK A7 / UNLK A7 is a special case I didn't implement. EAX and ECX are saved.
static bool link_unlk_reg(const Operand *o, const char *what)
{
    if (o->type != OPERAND_REGISTER || o->value.reg < 8 || o->value.reg > 14)
        return fail(o->type == OPERAND_REGISTER && o->value.reg == 15
                        ? "LINK/UNLK with A7 isn't supported"
                        : what);
    return true;
}

// mov t,An / mov An,t  for A0 (ESI) and the A1-A6 block entries
static void write_an_to_reg(OutputBuffer *out, int an, int t)
{
    if (an >= 9)
        write_slot_access(out, 0x8B, t, an);
    else
    {
        buffer_write(out, 0x89); // mov t,esi
        buffer_write(out, (uint8_t)(0xC0 | (6 << 3) | t));
    }
}

static void write_reg_to_an(OutputBuffer *out, int an, int t)
{
    if (an >= 9)
        write_slot_access(out, 0x89, t, an);
    else
    {
        buffer_write(out, 0x89); // mov esi,t
        buffer_write(out, (uint8_t)(0xC0 | (t << 3) | 6));
    }
}

static bool emit_x86_link(const Operand *operands, OpSize size, OutputBuffer *out)
{
    if (size != SIZE_UNSPEC && size != SIZE_W)
        return fail("LINK is word-sized only");
    if (!link_unlk_reg(&operands[0], "LINK needs an address register and a displacement, e.g. LINK A6,#-8"))
        return false;
    if (operands[1].type != OPERAND_IMMEDIATE)
        return fail("LINK needs an address register and a displacement, e.g. LINK A6,#-8");
    int32_t d = operands[1].value.imm;
    if (d < -32768 || d > 32767)
        return fail("LINK displacement must fit in 16 bits");
    int an = operands[0].value.reg;
    const int t1 = 0, t2 = 1; // EAX, ECX
    buffer_write(out, (uint8_t)(0x50 + t1));
    buffer_write(out, (uint8_t)(0x50 + t2));
    write_slot_access(out, 0x8B, t2, 15); // mov ecx,[A7]
    write_ptr_adjust(out, t2, -4);        // lea ecx,[ecx-4]
    write_an_to_reg(out, an, t1);         // mov eax,An
    buffer_write(out, 0x0F);              // bswap eax
    buffer_write(out, (uint8_t)(0xC8 + t1));
    buffer_write(out, 0x89); // mov [ecx],eax
    buffer_write(out, (uint8_t)((t1 << 3) | t2));
    write_reg_to_an(out, an, t2);         // An = A7
    buffer_write(out, 0x8D);              // lea ecx,[ecx+disp32]
    buffer_write(out, (uint8_t)(0x80 | (t2 << 3) | t2));
    write_le(out, (uint32_t)d, 4);
    write_slot_access(out, 0x89, t2, 15); // mov [A7],ecx
    buffer_write(out, (uint8_t)(0x58 + t2));
    buffer_write(out, (uint8_t)(0x58 + t1));
    return true;
}

static bool emit_x86_unlk(const Operand *operand, OutputBuffer *out)
{
    if (!link_unlk_reg(operand, "UNLK needs an address register, e.g. UNLK A6"))
        return false;
    int an = operand->value.reg;
    const int t1 = 0, t2 = 1;
    buffer_write(out, (uint8_t)(0x50 + t1));
    buffer_write(out, (uint8_t)(0x50 + t2));
    write_an_to_reg(out, an, t2); // mov ecx,An
    buffer_write(out, 0x8B);      // mov eax,[ecx]
    buffer_write(out, (uint8_t)((t1 << 3) | t2));
    buffer_write(out, 0x0F);      // bswap eax
    buffer_write(out, (uint8_t)(0xC8 + t1));
    write_reg_to_an(out, an, t1); // An = old frame pointer
    write_ptr_adjust(out, t2, 4); // lea ecx,[ecx+4]
    write_slot_access(out, 0x89, t2, 15); // mov [A7],ecx
    buffer_write(out, (uint8_t)(0x58 + t2));
    buffer_write(out, (uint8_t)(0x58 + t1));
    return true;
}


// ---- MOVEM -------------------------------------------------------------------
// MOVEM.w|.l <list>,<ea>   registers to memory: (An), d(An), -(An)
// MOVEM.w|.l <ea>,<list>   memory to registers: (An), d(An), (An)+
// Registers are always handled in the order D0-D7, A0-A7 at ascending addresses
// (for -(An) the block ends at the old An, so the layout is the same). Words are
// stored as the low 16 bits; a word load sign-extends into the whole register,
// address registers included. Memory is big-endian. No flags change.
// The base register may not be in the list for -(An) / (An)+: what the 68K leaves
// in it differs between models, so it's refused.
typedef struct
{
    bool to_memory;
    const Operand *mem;
    unsigned mask; // bit n = register n (D0-D7 = 0-7, A0-A7 = 8-15)
    int count;
} MovemArgs;

static bool movem_parse(const Operand *operands, OpSize size, MovemArgs *a)
{
    (void)size;
    bool list0 = operands[0].type == OPERAND_REGISTER || operands[0].type == OPERAND_REGLIST;
    bool list1 = operands[1].type == OPERAND_REGISTER || operands[1].type == OPERAND_REGLIST;
    bool mem0 = operand_is_memory(operands[0].type), mem1 = operand_is_memory(operands[1].type);
    if (!((list0 && mem1) || (mem0 && list1)))
        return fail("MOVEM needs a register list and a memory operand, e.g. MOVEM.L D0-D3/A0,-(A7)");
    a->to_memory = list0;
    const Operand *l = list0 ? &operands[0] : &operands[1];
    a->mem = list0 ? &operands[1] : &operands[0];
    a->mask = l->type == OPERAND_REGISTER ? 1u << l->value.reg : (unsigned)l->value.imm;
    a->count = 0;
    for (int r = 0; r < 16; r++)
        if (a->mask & (1u << r))
            a->count++;
    if (a->to_memory && a->mem->type == OPERAND_POSTINC)
        return fail("MOVEM registers to memory can't use (An)+ (use -(An) or (An))");
    if (!a->to_memory && a->mem->type == OPERAND_PREDEC)
        return fail("MOVEM memory to registers can't use -(An) (use (An)+ or (An))");
    if ((a->mem->type == OPERAND_PREDEC || a->mem->type == OPERAND_POSTINC) &&
        (a->mask & (1u << a->mem->value.reg)))
        return fail("MOVEM with -(An) or (An)+ can't have An in the register list (the result differs between 68K models)");
    return true;
}

// x86: D0-D3, D5, D7 are EAX..EBX, EBP, EDI; A0 and D6 are both ESI; D4 is ESP and is
// refused; A1-A7 live in the register block. The base address goes in a scratch register
// P (not in the list), a second one V is used for words and for block registers. All
// flag changes are undone by one pushfd/popfd around the sequence.
static bool emit_x86_movem(const Operand *operands, OpSize size, OutputBuffer *out)
{
    MovemArgs a;
    if (!movem_parse(operands, size, &a))
        return false;
    if (size == SIZE_UNSPEC)
        size = DEFAULT_OPSIZE;
    if (size == SIZE_B)
        return fail("MOVEM is .w or .l only");
    int sz = size == SIZE_W ? 2 : 4;
    int base = a.mem->value.reg;
    if (a.mask & (1u << 4))
        return fail("D4 maps to ESP on this target, so MOVEM can't use it");
    if ((a.mask & (1u << 6)) && (a.mask & (1u << 8)))
        return fail("D6 and A0 share a register on this target, so MOVEM can't have both in the list");
    if ((a.mask & (1u << 6)) && base == 8)
        return fail(ERR_MEM_ALIAS);
    unsigned avoid = 1u << 4; // ESP
    bool need_v = size == SIZE_W;
    for (int r = 0; r < 16; r++)
    {
        if (!(a.mask & (1u << r)))
            continue;
        if (r >= 9)
            need_v = true;
        else
            avoid |= 1u << x86_reg_code(r);
    }
    if (base == 8)
        avoid |= 1u << 6;
    static const int order[] = {0, 1, 2, 3, 7, 5, 6};
    int p = -1, v = -1;
    for (size_t i = 0; i < sizeof order / sizeof order[0]; i++)
    {
        if (avoid & (1u << order[i]))
            continue;
        if (p < 0)
            p = order[i];
        else if (v < 0)
        {
            v = order[i];
            break;
        }
    }
    if (p < 0 || (need_v && v < 0))
        return fail("MOVEM: no free scratch register for this register list on this target");

    buffer_write(out, (uint8_t)(0x50 + p));
    if (need_v)
        buffer_write(out, (uint8_t)(0x50 + v));
    buffer_write(out, 0x9C); // pushfd

    // P = base address
    if (base == 8)
    {
        buffer_write(out, 0x89); // mov P,esi
        buffer_write(out, (uint8_t)(0xC0 | (6 << 3) | p));
    }
    else
        write_slot_access(out, 0x8B, p, base);
    int32_t delta = 0;
    bool wide = false; // lea P,[P+disp32], same length in every pass
    if (a.mem->type == OPERAND_DISP)
    {
        delta = a.mem->disp;
        wide = true;
    }
    else if (a.mem->type == OPERAND_PREDEC)
    {
        delta = -a.count * sz;
        wide = true;
    }
    if (wide)
    {
        buffer_write(out, 0x8D);
        buffer_write(out, (uint8_t)(0x80 | (p << 3) | p));
        write_le(out, (uint32_t)delta, 4);
    }

    int off = 0;
    for (int r = 0; r < 16; r++)
    {
        if (!(a.mask & (1u << r)))
            continue;
        bool slot = r >= 9;
        int phys = slot ? -1 : x86_reg_code(r); // A0 -> ESI
        uint8_t mem_modrm_p = (uint8_t)(0x40 | p); // [P+disp8], reg field added per use
        if (a.to_memory)
        {
            if (size == SIZE_L && !slot)
            {
                buffer_write(out, 0x0F); // bswap r
                buffer_write(out, (uint8_t)(0xC8 + phys));
                buffer_write(out, 0x89); // mov [P+off],r
                buffer_write(out, (uint8_t)(mem_modrm_p | (phys << 3)));
                buffer_write(out, (uint8_t)off);
                buffer_write(out, 0x0F); // bswap r
                buffer_write(out, (uint8_t)(0xC8 + phys));
                off += sz;
                continue;
            }
            if (slot)
                write_slot_access(out, 0x8B, v, r); // mov V,[slot]
            else
            {
                buffer_write(out, 0x89); // mov V,r
                buffer_write(out, (uint8_t)(0xC0 | (phys << 3) | v));
            }
            if (size == SIZE_L)
            {
                buffer_write(out, 0x0F); // bswap V
                buffer_write(out, (uint8_t)(0xC8 + v));
                buffer_write(out, 0x89); // mov [P+off],V
            }
            else
            {
                buffer_write(out, X86_OPSIZE_PREFIX); // rol V16,8
                buffer_write(out, 0xC1);
                buffer_write(out, (uint8_t)(0xC0 | v));
                buffer_write(out, 8);
                buffer_write(out, X86_OPSIZE_PREFIX); // mov [P+off],V16
                buffer_write(out, 0x89);
            }
            buffer_write(out, (uint8_t)(mem_modrm_p | (v << 3)));
            buffer_write(out, (uint8_t)off);
        }
        else
        {
            if (size == SIZE_L)
            {
                int t = slot ? v : phys;
                buffer_write(out, 0x8B); // mov t,[P+off]
                buffer_write(out, (uint8_t)(mem_modrm_p | (t << 3)));
                buffer_write(out, (uint8_t)off);
                buffer_write(out, 0x0F); // bswap t
                buffer_write(out, (uint8_t)(0xC8 + t));
                if (slot)
                    write_slot_access(out, 0x89, t, r);
            }
            else
            {
                buffer_write(out, 0x0F); // movzx V,word [P+off]
                buffer_write(out, 0xB7);
                buffer_write(out, (uint8_t)(mem_modrm_p | (v << 3)));
                buffer_write(out, (uint8_t)off);
                buffer_write(out, X86_OPSIZE_PREFIX); // rol V16,8
                buffer_write(out, 0xC1);
                buffer_write(out, (uint8_t)(0xC0 | v));
                buffer_write(out, 8);
                int t = slot ? v : phys;
                buffer_write(out, 0x0F); // movsx t,V16
                buffer_write(out, 0xBF);
                buffer_write(out, (uint8_t)(0xC0 | (t << 3) | v));
                if (slot)
                    write_slot_access(out, 0x89, t, r);
            }
        }
        off += sz;
    }

    if (a.mem->type == OPERAND_POSTINC)
    {
        buffer_write(out, 0x8D); // lea P,[P+n*sz]
        buffer_write(out, (uint8_t)(0x40 | (p << 3) | p));
        buffer_write(out, (uint8_t)(a.count * sz));
    }
    if (a.mem->type == OPERAND_PREDEC || a.mem->type == OPERAND_POSTINC)
    {
        if (base == 8)
        {
            buffer_write(out, 0x89); // mov esi,P
            buffer_write(out, (uint8_t)(0xC0 | (p << 3) | 6));
        }
        else
            write_slot_access(out, 0x89, p, base);
    }
    buffer_write(out, 0x9D); // popfd
    if (need_v)
        buffer_write(out, (uint8_t)(0x58 + v));
    buffer_write(out, (uint8_t)(0x58 + p));
    return true;
}

// ---- MULU/MULS/DIVU/DIVS ---------------------------------------------------
// The 68000 forms are word-sized only:
//   MULU.W / MULS.W  <ea>,Dn : Dn(32) = Dn.w * <ea>.w   (unsigned / signed)
//   DIVU.W / DIVS.W  <ea>,Dn : Dn(32) / <ea>.w -> low word = quotient,
//                              high word = remainder
// The source is a data register or an immediate (never an address register).
// Flags: MUL sets N,Z from the 32-bit result and clears V,C. DIV sets N,Z
// from the 16-bit quotient and clears C; V is set (and Dn left untouched) if
// the quotient doesn't fit 16 bits (N and Z are undefined then; we leave
// N=1, Z=0). X is not modelled on x86 (see the other instructions).
// Dividing by zero traps, as on the 68K (on Linux: SIGFPE).
//
// D4 maps to ESP, which these sequences push/pop through, so it's refused.
#define X86_ESP 4
#define ERR_ESP_REG "D4 maps to ESP on this target; MULU/MULS/DIVU/DIVS can't use it yet"

// Shared operand checks. On success fills *d (x86 code of Dn), *s (x86
// code of the source register, or -1 for an immediate) and *imm.
static bool muldiv_operands(const Operand *operands, OpSize size,
                            int *d, int *s, int32_t *imm)
{
    const Operand *src = &operands[0], *dst = &operands[1];
    if (dst->type != OPERAND_REGISTER || dst->value.reg > 7)
        return fail("MULU/MULS/DIVU/DIVS need a data register (D0-D7) destination");
    if (size != SIZE_UNSPEC && size != SIZE_W)
        return fail("MULU/MULS/DIVU/DIVS only exist as .w");
    *d = x86_reg_code(dst->value.reg);
    if (*d < 0)
        return false;
    if (*d == X86_ESP)
        return fail(ERR_ESP_REG);
    *s = -1;
    *imm = 0;
    if (src->type == OPERAND_IMMEDIATE)
    {
        if (!imm_fits(src->value.imm, SIZE_W))
            return fail("immediate value doesn't fit the operation size");
        *imm = src->value.imm;
        return true;
    }
    if (src->type != OPERAND_REGISTER)
        return false;
    if (src->value.reg >= 8)
        return fail("MULU/MULS/DIVU/DIVS can't take an address register as the source");
    *s = x86_reg_code(src->value.reg);
    if (*s < 0)
        return false;
    if (*s == X86_ESP)
        return fail(ERR_ESP_REG);
    return true;
}

// MULU.W / MULS.W. x86 "imul r32,r/m32" gives the right low 32 bits for
// both signs once the 16-bit inputs are extended (zero-extended for MULU,
// sign-extended for MULS), and the product always fits 32 bits. imul leaves
// SF/ZF undefined, so a final "test d,d" sets them (and clears CF/OF = C/V).
//   [push s ; ext s,s16 ;] ext d,d16 ; imul d,s|imm ; [pop s ;] test d,d
// The source register is saved on the stack and restored: the 68K never
// modifies the source.
static bool emit_x86_mul(const Operand *operands, OpSize size, bool is_signed,
                         OutputBuffer *out)
{
    int d, s;
    int32_t imm;
    if (!muldiv_operands(operands, size, &d, &s, &imm))
        return false;
    uint8_t ext = is_signed ? 0xBF : 0xB7; // movsx / movzx r32,r/m16

    if (s >= 0 && s != d)
    {
        // Save the source first, then extend it in place.
        buffer_write(out, (uint8_t)(0x50 + s)); // push s
        buffer_write(out, 0x0F);
        buffer_write(out, ext);
        buffer_write(out, (uint8_t)(0xC0 | (s << 3) | s)); // ext s, s16
    }
    buffer_write(out, 0x0F);
    buffer_write(out, ext);
    buffer_write(out, (uint8_t)(0xC0 | (d << 3) | d)); // ext d, d16

    if (s < 0)
    {
        uint32_t v = is_signed ? (uint32_t)(int32_t)(int16_t)imm : (uint32_t)(uint16_t)imm;
        buffer_write(out, 0x69); // imul d,d,imm32
        buffer_write(out, (uint8_t)(0xC0 | (d << 3) | d));
        write_le(out, v, 4);
    }
    else
    {
        buffer_write(out, 0x0F);
        buffer_write(out, 0xAF); // imul d,s (s==d: squares)
        buffer_write(out, (uint8_t)(0xC0 | (d << 3) | s));
        if (s != d)
            buffer_write(out, (uint8_t)(0x58 + s)); // pop s
    }
    buffer_write(out, 0x85); // test d,d
    buffer_write(out, (uint8_t)(0xC0 | (d << 3) | d));
    return true;
}

// DIVU.W / DIVS.W via x86 div/idiv r32 (EDX:EAX / r32), which needs EAX and
// EDX, plus a scratch register t for the extended divisor. EAX, EDX and t
// are saved on the stack and restored, so only Dn changes. The 32-bit x86
// quotient is then range-checked against 16 bits to reproduce the 68K's
// overflow rule (the x86 itself only traps when the *32-bit* quotient
// overflows, which can't happen for unsigned and is special-cased for
// signed INT_MIN / -1).
//
//   push eax ; push edx ; push t
//   t = ext16(divisor) | imm
//   mov eax,Dn ; xor edx,edx | cdq
//   div t | (cmp t,-1 ; jne L ; neg eax ; xor edx,edx ; jmp M ; L: idiv t ; M:)
//   overflow check -> jne OVF
//   Dn = (edx << 16) | ax ; test ax,ax     (flags: N,Z from quotient, C=V=0)
//   jmp DONE
//   OVF: mov al,7Fh ; add al,1             (flags: V=1, C=0; Dn untouched)
//   DONE: pop t ; pop edx ; pop eax
static bool emit_x86_div(const Operand *operands, OpSize size, bool is_signed,
                         OutputBuffer *out)
{
    int d, s;
    int32_t imm;
    if (!muldiv_operands(operands, size, &d, &s, &imm))
        return false;

    // Scratch register: first of ECX, EBX, EBP, ESI, EDI not used as Dn / source.
    static const int cand[] = {1, 3, 5, 6, 7};
    int t = -1;
    for (size_t i = 0; i < sizeof cand / sizeof cand[0]; i++)
        if (cand[i] != d && cand[i] != s)
        {
            t = cand[i];
            break;
        }

    buffer_write(out, 0x50);                // push eax
    buffer_write(out, 0x52);                // push edx
    buffer_write(out, (uint8_t)(0x50 + t)); // push t

    if (s >= 0)
    { // movzx/movsx t, s16
        buffer_write(out, 0x0F);
        buffer_write(out, is_signed ? 0xBF : 0xB7);
        buffer_write(out, (uint8_t)(0xC0 | (t << 3) | s));
    }
    else
    { // mov t, imm32
        uint32_t v = is_signed ? (uint32_t)(int32_t)(int16_t)imm : (uint32_t)(uint16_t)imm;
        buffer_write(out, (uint8_t)(0xB8 + t));
        write_le(out, v, 4);
    }
    if (d != 0)
    { // mov eax, Dn
        buffer_write(out, 0x89);
        buffer_write(out, (uint8_t)(0xC0 | (d << 3)));
    }

    if (!is_signed)
    {
        buffer_write(out, 0x31);
        buffer_write(out, 0xD2); // xor edx,edx
        buffer_write(out, 0xF7);
        buffer_write(out, (uint8_t)(0xF0 | t)); // div t
        buffer_write(out, 0xA9);                // test eax,FFFF0000h
        write_le(out, 0xFFFF0000u, 4);
    }
    else
    {
        buffer_write(out, 0x99); // cdq
        buffer_write(out, 0x83);
        buffer_write(out, (uint8_t)(0xF8 | t));
        buffer_write(out, 0xFF); // cmp t,-1
        buffer_write(out, 0x75);
        buffer_write(out, 0x06); // jne L (skip 6 bytes)
        buffer_write(out, 0xF7);
        buffer_write(out, 0xD8); // neg eax
        buffer_write(out, 0x31);
        buffer_write(out, 0xD2); // xor edx,edx
        buffer_write(out, 0xEB);
        buffer_write(out, 0x02); // jmp M (skip idiv)
        buffer_write(out, 0xF7);
        buffer_write(out, (uint8_t)(0xF8 | t)); // L: idiv t
        buffer_write(out, 0x0F);
        buffer_write(out, 0xBF);
        buffer_write(out, (uint8_t)(0xC0 | (t << 3))); // M: movsx t,ax
        buffer_write(out, 0x39);
        buffer_write(out, (uint8_t)(0xC0 | (t << 3))); // cmp eax,t
    }

    // Size of the "normal" path that follows, so the jne can skip it.
    size_t write_len = (d == 0 || d == 2) ? 4 : 2;     // store result into Dn
    size_t normal_len = 3 + 3 + 2 + 3 + write_len + 2; // shl, movzx, or, test, store, jmp
    buffer_write(out, 0x75);
    buffer_write(out, (uint8_t)normal_len); // jne/jnz OVF

    buffer_write(out, 0xC1);
    buffer_write(out, 0xE2);
    buffer_write(out, 0x10); // shl edx,16
    buffer_write(out, 0x0F);
    buffer_write(out, 0xB7);
    buffer_write(out, 0xC0); // movzx eax,ax
    buffer_write(out, 0x09);
    buffer_write(out, 0xD0); // or eax,edx
    buffer_write(out, 0x66);
    buffer_write(out, 0x85);
    buffer_write(out, 0xC0); // test ax,ax
    if (d == 0)
    { // result replaces the saved EAX
        buffer_write(out, 0x89);
        buffer_write(out, 0x44);
        buffer_write(out, 0x24);
        buffer_write(out, 0x08);
    }
    else if (d == 2)
    { // ... or the saved EDX
        buffer_write(out, 0x89);
        buffer_write(out, 0x44);
        buffer_write(out, 0x24);
        buffer_write(out, 0x04);
    }
    else
    { // mov Dn, eax
        buffer_write(out, 0x89);
        buffer_write(out, (uint8_t)(0xC0 | d));
    }
    buffer_write(out, 0xEB);
    buffer_write(out, 0x04); // jmp DONE (skip OVF)

    buffer_write(out, 0xB0);
    buffer_write(out, 0x7F); // OVF: mov al,7Fh
    buffer_write(out, 0x04);
    buffer_write(out, 0x01); //      add al,1  -> OF=1, CF=0

    buffer_write(out, (uint8_t)(0x58 + t)); // pop t
    buffer_write(out, 0x5A);                // pop edx
    buffer_write(out, 0x58);                // pop eax
    return true;
}

// MULU/MULS/DIVU/DIVS <mem>,Dn (.w): the word is loaded (byte-swapped) into a scratch register
// that then serves as the source register of the register forms above, so the multiply/divide
// code and its flags are exactly the same. The scratch is saved/restored around it, and the
// pointer update of (An)+ / -(An) (LEA, no flags) happens after the flags were set.
static bool emit_x86_muldiv_mem(const char *m, const Operand *operands, OpSize size, OutputBuffer *out)
{
    const Operand *src = &operands[0], *dst = &operands[1];
    if (dst->type != OPERAND_REGISTER || dst->value.reg > 7)
        return fail("MULU/MULS/DIVU/DIVS need a data register (D0-D7) destination");
    if (size != SIZE_UNSPEC && size != SIZE_W)
        return fail("MULU/MULS/DIVU/DIVS only exist as .w");
    int d = x86_reg_code(dst->value.reg);
    if (d < 0)
        return false;
    if (d == X86_ESP)
        return fail(ERR_ESP_REG);
    int base = x86_reg_code(src->value.reg);
    if (!plain_base(base))
        return fail(ERR_MEM_PTR);
    int t = pick_scratch((1u << d) | (1u << base)); // EAX..EBX: the word swap needs a byte register
    if (t < 0)
        return fail(ERR_NO_SCRATCH);
    mem_pre(out, src->type, base, 2);
    write_push(out, t);
    write_load(out, t, base, SIZE_W);
    write_swap(out, t, SIZE_W);
    Operand reg_src = *src;
    reg_src.type = OPERAND_REGISTER;
    reg_src.value.reg = t; // D0..D3 are x86 registers 0..3
    Operand ops[2] = {reg_src, *dst};
    bool is_signed = strcmp(m, "MULS") == 0 || strcmp(m, "DIVS") == 0;
    bool ok = m[0] == 'M' ? emit_x86_mul(ops, size, is_signed, out) : emit_x86_div(ops, size, is_signed, out);
    if (!ok)
        return false;
    write_pop(out, t);
    mem_post(out, src->type, base, 2);
    return true;
}

// ---- bit manipulation: NOT NEG SWAP EXT, BTST/BSET/BCLR/BCHG, shifts/rotates
// Everything here follows the 68K flag rules (X is not modelled, as elsewhere):
//   NOT          N,Z from the result, V=C=0
//   NEG          like SUB from zero: N,Z,V,C (C = result != 0)
//   SWAP, EXT    N,Z from the result, V=C=0
//   BTST..BCHG   Z = the tested bit was 0; N,V,C untouched
//   shifts/rot.  N,Z from the result; C = last bit shifted out (0 for a
//                count of 0); V = 0, except ASL: 1 if the sign bit changed at
//                any point during the shift
// x86 doesn't match: bt* report the bit in CF (68K wants it, inverted, in Z),
// rotates leave SF/ZF alone, and SHL/SHR/SAR/ROL/ROR leave OF undefined for
// counts above 1 (and CF for counts at or above the operand size). So the
// shifts are done one bit at a time (every 1-bit form is fully defined) and
// the final flags are assembled in a flags image on the stack:
//   pushfd ; ...result flags... ; pushfd ; pop S ; and [esp],keep ; or [esp],S ; popfd
// which uses the stack, so D4 (= ESP) can't take part in those instructions.
#define ERR_BIT_ESP \
    "D4 maps to ESP on this target and this instruction uses the stack, so D4 can't be used with it yet"
#define ERR_BIT_NOREG "no free scratch register for this instruction"

static bool is_dreg(const Operand *o)
{
    return o->type == OPERAND_REGISTER && o->value.reg >= 0 && o->value.reg <= 7;
}

// Reserves a scratch register not in *avoid (x86 register bits) and not ESP;
// low_only limits it to EAX..EBX, the ones with a byte half. -1 if none.
static int pick_free(unsigned *avoid, bool low_only)
{
    for (int t = 0; t < (low_only ? 4 : 8); t++)
    {
        if (t == 4 || (*avoid & (1u << t)))
            continue;
        *avoid |= 1u << t;
        return t;
    }
    return -1;
}

static void wr_pushfd(OutputBuffer *out) { buffer_write(out, 0x9C); }
static void wr_popfd(OutputBuffer *out) { buffer_write(out, 0x9D); }

// and dword [esp],imm32
static void wr_and_esp(OutputBuffer *out, uint32_t imm)
{
    buffer_write(out, 0x81);
    buffer_write(out, 0x24);
    buffer_write(out, 0x24);
    write_le(out, imm, 4);
}

// or [esp],r
static void wr_or_esp(OutputBuffer *out, int r)
{
    buffer_write(out, 0x09);
    buffer_write(out, (uint8_t)((r << 3) | 0x04));
    buffer_write(out, 0x24);
}

// xor r,r
static void wr_zero(OutputBuffer *out, int r)
{
    buffer_write(out, 0x31);
    buffer_write(out, (uint8_t)(0xC0 | (r << 3) | r));
}

// Z := !CF with the other flags as they were when the stack image was
// pushed. Expects: the original flags just pushed (pushfd) and the bit just
// tested into CF. S is a free register (already saved by the caller).
//   setnc S8 ; movzx S,S8 ; shl S,6 ; and [esp],~ZF ; or [esp],S ; popfd
static void wr_z_from_carry(OutputBuffer *out, int s)
{
    buffer_write(out, 0x0F);
    buffer_write(out, 0x93);
    buffer_write(out, (uint8_t)(0xC0 | s));
    buffer_write(out, 0x0F);
    buffer_write(out, 0xB6);
    buffer_write(out, (uint8_t)(0xC0 | (s << 3) | s));
    buffer_write(out, 0xC1);
    buffer_write(out, (uint8_t)(0xE0 | s));
    buffer_write(out, 6);
    wr_and_esp(out, ~0x40u);
    wr_or_esp(out, s);
    wr_popfd(out);
}

// ---- BTST / BSET / BCLR / BCHG ---------------------------------------------
// bt/bts/btr/btc: 0F A3 / AB / B3 / BB /r (bit number in a register) or
// 0F BA /4../7 ib (immediate). On a data register the bit number is taken
// mod 32 (what the 68K does and what bt does on a register); on memory it is
// a byte, bit number mod 8, so the byte is loaded into a scratch register,
// worked on there (bit number masked with 7) and stored back.
static bool emit_x86_bitop(const char *m, const Operand *operands, OpSize size,
                           OutputBuffer *out)
{
    static const struct
    {
        const char *name;
        uint8_t reg_op;
        uint8_t sub;
        bool modifies;
    } k[] = {
        {"BTST", 0xA3, 4, false},
        {"BSET", 0xAB, 5, true},
        {"BCLR", 0xB3, 6, true},
        {"BCHG", 0xBB, 7, true},
    };
    int kind = 0;
    while (strcmp(k[kind].name, m) != 0)
        kind++;
    const Operand *src = &operands[0], *dst = &operands[1];
    bool by_reg = src->type == OPERAND_REGISTER;
    int s = -1;
    if (by_reg)
    {
        if (!is_dreg(src))
            return fail("the bit number must be an immediate or a data register");
        s = x86_reg_code(src->value.reg);
        if (s == X86_ESP)
            return fail(ERR_BIT_ESP);
    }
    else if (src->value.imm < 0 || src->value.imm > 255)
    {
        return fail("the bit number must be in the range 0..255");
    }
    unsigned n = by_reg ? 0 : (unsigned)src->value.imm;
    unsigned avoid = by_reg ? 1u << s : 0;

    if (dst->type == OPERAND_REGISTER)
    {
        if (!is_dreg(dst))
            return fail("BTST/BSET/BCLR/BCHG need a data register or memory destination");
        if (size == SIZE_B)
            return fail("bit operations on a data register are long-sized (.l)");
        int d = x86_reg_code(dst->value.reg);
        if (d == X86_ESP)
            return fail(ERR_BIT_ESP);
        avoid |= 1u << d;
        int t = pick_free(&avoid, true);
        if (t < 0)
            return fail(ERR_BIT_NOREG);
        write_push(out, t);
        wr_pushfd(out);
        buffer_write(out, 0x0F);
        if (by_reg)
        {
            buffer_write(out, k[kind].reg_op);
            buffer_write(out, (uint8_t)(0xC0 | (s << 3) | d));
        }
        else
        {
            buffer_write(out, 0xBA);
            buffer_write(out, (uint8_t)(0xC0 | (k[kind].sub << 3) | d));
            buffer_write(out, (uint8_t)(n & 31));
        }
        wr_z_from_carry(out, t);
        write_pop(out, t);
        return true;
    }

    if (!operand_is_memory(dst->type))
        return false;
    if (size == SIZE_W || size == SIZE_L)
        return fail("bit operations on memory are byte-sized (.b)");
    int base = x86_reg_code(dst->value.reg);
    if (!plain_base(base))
        return fail(ERR_MEM_PTR);
    avoid |= 1u << base;
    int t = pick_free(&avoid, true);
    int u = by_reg ? pick_free(&avoid, false) : -1;
    if (t < 0 || (by_reg && u < 0))
        return fail(ERR_BIT_NOREG);
    mem_pre(out, dst->type, base, 1);
    write_push(out, t);
    if (by_reg)
        write_push(out, u);
    wr_pushfd(out);
    buffer_write(out, 0x0F);
    buffer_write(out, 0xB6); // movzx t,byte [base]
    write_modrm_mem(out, t, base);
    if (by_reg)
    {
        buffer_write(out, 0x89);
        buffer_write(out, (uint8_t)(0xC0 | (s << 3) | u)); // mov u,s
        buffer_write(out, 0x83);
        buffer_write(out, (uint8_t)(0xE0 | u));
        buffer_write(out, 7);
        buffer_write(out, 0x0F);
        buffer_write(out, k[kind].reg_op);
        buffer_write(out, (uint8_t)(0xC0 | (u << 3) | t));
    }
    else
    {
        buffer_write(out, 0x0F);
        buffer_write(out, 0xBA);
        buffer_write(out, (uint8_t)(0xC0 | (k[kind].sub << 3) | t));
        buffer_write(out, (uint8_t)(n & 7));
    }
    if (k[kind].modifies)
        write_store(out, t, base, SIZE_B); // mov [base],t8 (no flags)
    wr_z_from_carry(out, t);
    if (by_reg)
        write_pop(out, u);
    write_pop(out, t);
    mem_post(out, dst->type, base, 1);
    return true;
}

// ---- NOT / NEG --------------------------------------------------------------
// F6/F7 /2 (not), /3 (neg). x86 NOT sets no flags, so N,Z come from a test
// that follows; NEG's flags are already the 68K's. In memory NOT inverts the
// bytes in place (byte order is irrelevant to it); the flags still need the
// plain value, so word/long read it into a scratch register. NEG does its
// arithmetic on the plain value there.
static bool emit_x86_notneg(const char *m, const Operand *o, OpSize size, OutputBuffer *out)
{
    bool is_neg = strcmp(m, "NEG") == 0;
    uint8_t sub = is_neg ? 3 : 2;
    if (size == SIZE_UNSPEC)
        size = DEFAULT_OPSIZE;
    if (o->type == OPERAND_REGISTER)
    {
        if (!is_dreg(o))
            return fail("NOT/NEG need a data register or memory operand");
        int r = x86_reg_code(o->value.reg);
        if (size == SIZE_B && r > 3)
            return fail(ERR_BYTE_REG);
        if (size == SIZE_W)
            buffer_write(out, X86_OPSIZE_PREFIX);
        buffer_write(out, size == SIZE_B ? 0xF6 : 0xF7);
        buffer_write(out, (uint8_t)(0xC0 | (sub << 3) | r));
        if (!is_neg)
            write_test(out, r, size);
        return true;
    }
    if (!operand_is_memory(o->type))
        return false;
    int base = x86_reg_code(o->value.reg);
    if (!plain_base(base))
        return fail(ERR_MEM_PTR);
    int n = op_bytes(size);
    mem_pre(out, o->type, base, n);
    if (size == SIZE_B)
    {
        buffer_write(out, 0xF6);
        write_modrm_mem(out, sub, base);
        if (!is_neg)
        { // cmp byte [base],0
            buffer_write(out, 0x80);
            write_modrm_mem(out, 7, base);
            buffer_write(out, 0);
        }
    }
    else
    {
        if (!is_neg)
        {
            if (size == SIZE_W)
                buffer_write(out, X86_OPSIZE_PREFIX);
            buffer_write(out, 0xF7);
            write_modrm_mem(out, sub, base);
        }
        int t = pick_scratch(1u << base);
        if (t < 0)
            return fail(ERR_NO_SCRATCH);
        write_push(out, t);
        write_load(out, t, base, size);
        if (is_neg)
        {
            write_swap(out, t, size);
            if (size == SIZE_W)
                buffer_write(out, X86_OPSIZE_PREFIX);
            buffer_write(out, 0xF7);
            buffer_write(out, (uint8_t)(0xC0 | (3 << 3) | t)); // neg t
            write_swap(out, t, size);                          // flags untouched
            write_store(out, t, base, size);
        }
        else
        {
            write_swap_any(out, t, size);
            write_test(out, t, size);
        }
        write_pop(out, t);
    }
    mem_post(out, o->type, base, n);
    return true;
}

// TAS.B: set bit 7 after deriving N/Z from the original byte; V=C=0.
// Save the condition codes while updating the destination so host logic
// instructions cannot replace the 68K flags.
static bool emit_x86_tas(const Operand *o, OpSize size, OutputBuffer *out)
{
    if (size != SIZE_UNSPEC && size != SIZE_B)
        return fail("TAS is byte-sized (.b)");
    if (o->type == OPERAND_REGISTER)
    {
        if (!is_dreg(o))
            return fail("TAS needs a data register or memory operand");
        int d = x86_reg_code(o->value.reg);
        if (d == X86_ESP)
            return fail(ERR_BIT_ESP);
        unsigned avoid = 1u << d;
        int r = pick_free(&avoid, true);
        if (r < 0)
            return fail(ERR_BIT_NOREG);
        write_push(out, r);
        buffer_write(out, 0x89); buffer_write(out, (uint8_t)(0xC0 | (d << 3) | r)); // mov r,d
        buffer_write(out, 0x81); buffer_write(out, (uint8_t)(0xE0 | r)); write_le(out, 0xFF, 4); // and r,255
        write_test(out, r, SIZE_B);
        wr_pushfd(out);
        buffer_write(out, 0x80); buffer_write(out, (uint8_t)(0xC8 | r)); buffer_write(out, 0x80); // or r8,80h
        buffer_write(out, 0x81); buffer_write(out, (uint8_t)(0xE0 | d)); write_le(out, 0xFFFFFF00u, 4); // and d,~255
        buffer_write(out, 0x09); buffer_write(out, (uint8_t)(0xC0 | (r << 3) | d)); // or d,r
        wr_popfd(out);
        write_pop(out, r);
        return true;
    }
    if (!operand_is_memory(o->type))
        return fail("TAS needs a data register or memory operand");
    int base = x86_reg_code(o->value.reg);
    if (!plain_base(base))
        return fail(ERR_MEM_PTR);
    unsigned avoid = 1u << base;
    int r = pick_free(&avoid, true);
    if (r < 0)
        return fail(ERR_BIT_NOREG);
    mem_pre(out, o->type, base, 1);
    write_push(out, r);
    buffer_write(out, 0x0F); buffer_write(out, 0xB6); write_modrm_mem(out, r, base); // movzx r,byte [base]
    write_test(out, r, SIZE_B);
    wr_pushfd(out);
    buffer_write(out, 0x80); buffer_write(out, (uint8_t)(0xC8 | r)); buffer_write(out, 0x80); // or r8,80h
    write_store(out, r, base, SIZE_B);
    wr_popfd(out);
    write_pop(out, r);
    mem_post(out, o->type, base, 1);
    return true;
}

// SWAP Dn: ror r,16 then test r,r (the 32-bit result sets N,Z; V=C=0).
static bool emit_x86_swap(const Operand *o, OutputBuffer *out)
{
    if (!is_dreg(o))
        return fail("SWAP needs a data register");
    int r = x86_reg_code(o->value.reg);
    buffer_write(out, 0xC1);
    buffer_write(out, (uint8_t)(0xC8 | r));
    buffer_write(out, 16);
    write_test(out, r, SIZE_L);
    return true;
}

// EXT.w Dn: movsx r16,r8   EXT.l Dn: movsx r32,r16   then test (N,Z; V=C=0).
static bool emit_x86_ext(const Operand *o, OpSize size, OutputBuffer *out)
{
    if (!is_dreg(o))
        return fail("EXT needs a data register");
    int r = x86_reg_code(o->value.reg);
    if (size == SIZE_UNSPEC)
        size = SIZE_W;
    if (size == SIZE_W)
    {
        if (r > 3)
            return fail(ERR_BYTE_REG);
        buffer_write(out, X86_OPSIZE_PREFIX);
        buffer_write(out, 0x0F);
        buffer_write(out, 0xBE);
    }
    else
    {
        buffer_write(out, 0x0F);
        buffer_write(out, 0xBF);
    }
    buffer_write(out, (uint8_t)(0xC0 | (r << 3) | r));
    write_test(out, r, size);
    return true;
}

// ---- ASL ASR LSL LSR ROL ROR -----------------------------------------------
typedef enum
{
    SH_ASL,
    SH_ASR,
    SH_LSL,
    SH_LSR,
    SH_ROL,
    SH_ROR
} ShiftKind;

static bool shift_kind_of(const char *m, ShiftKind *kind)
{
    static const char *names[] = {"ASL", "ASR", "LSL", "LSR", "ROL", "ROR"};
    for (int i = 0; i < 6; i++)
        if (strcmp(m, names[i]) == 0)
        {
            *kind = (ShiftKind)i;
            return true;
        }
    return false;
}

// One-bit shift/rotate of register r: D0/D1 /sub. shl=/4 shr=/5 sar=/7 rol=/0 ror=/1
static size_t wr_shift1(OutputBuffer *out, ShiftKind k, int r, OpSize size)
{
    static const uint8_t sub[] = {4, 7, 4, 5, 0, 1};
    size_t before = out->size;
    if (size == SIZE_W)
        buffer_write(out, X86_OPSIZE_PREFIX);
    buffer_write(out, size == SIZE_B ? 0xD0 : 0xD1);
    buffer_write(out, (uint8_t)(0xC0 | (sub[k] << 3) | r));
    return out->size - before;
}

// Final flags of a shift/rotate whose last 1-bit step has just run (CF = the
// bit shifted out, OF = ASL's "sign changed" for that step). The caller has
// saved S (a free register) and, for ASL, put the V collected over the earlier
// steps in vacc (0/1; -1 when there are none). Leaves N,Z from the result in
// r, C from CF, V from OF (ASL only) or 0.
static void wr_shift_finish(OutputBuffer *out, int r, OpSize size, int s, int vacc,
                            bool is_asl)
{
    wr_pushfd(out); // A: CF/OF of the last step
    if (vacc >= 0)
    { // vacc <<= 11 (the OF bit)
        buffer_write(out, 0xC1);
        buffer_write(out, (uint8_t)(0xE0 | vacc));
        buffer_write(out, 11);
    }
    write_test(out, r, size);                // SF,ZF from the result; CF=OF=0
    wr_pushfd(out);                          // B
    write_pop(out, s);                       // s = B
    wr_and_esp(out, is_asl ? 0x801u : 0x1u); // A & (CF | OF for ASL)
    wr_or_esp(out, s);                       // ... | B
    if (vacc >= 0)
        wr_or_esp(out, vacc);
    wr_popfd(out);
}

static bool emit_x86_shift(const char *m, const Operand *operands, OpSize size,
                           OutputBuffer *out)
{
    ShiftKind k;
    if (!shift_kind_of(m, &k))
        return false;
    bool is_asl = k == SH_ASL;
    const Operand *a = &operands[0], *b = &operands[1];
    if (size == SIZE_UNSPEC)
        size = DEFAULT_OPSIZE;

    if (b->type == OPERAND_NONE)
    { // <mem>: one word, shifted by one bit
        if (!operand_is_memory(a->type))
            return fail("a shift/rotate with one operand needs a memory operand "
                        "(registers use the Dx,Dy or #n,Dy forms)");
        if (size != SIZE_W)
            return fail("shifts and rotates of memory are word-sized (.w) and move one bit");
        int base = x86_reg_code(a->value.reg);
        if (!plain_base(base))
            return fail(ERR_MEM_PTR);
        unsigned avoid = 1u << base;
        int t = pick_free(&avoid, true);
        int s = pick_free(&avoid, false);
        if (t < 0 || s < 0)
            return fail(ERR_BIT_NOREG);
        mem_pre(out, a->type, base, 2);
        write_push(out, t);
        write_push(out, s);
        write_load(out, t, base, SIZE_W);
        write_swap(out, t, SIZE_W);
        wr_shift1(out, k, t, SIZE_W);
        wr_shift_finish(out, t, SIZE_W, s, -1, is_asl);
        write_swap(out, t, SIZE_W); // flags untouched
        write_store(out, t, base, SIZE_W);
        write_pop(out, s);
        write_pop(out, t);
        mem_post(out, a->type, base, 2);
        return true;
    }

    if (!is_dreg(b))
        return fail("a shift/rotate of a register needs a data register destination");
    int d = x86_reg_code(b->value.reg);
    if (d == X86_ESP)
        return fail(ERR_BIT_ESP);
    if (size == SIZE_B && d > 3)
        return fail(ERR_BYTE_REG);
    bool by_reg = a->type == OPERAND_REGISTER;
    int x = -1, n = 0;
    if (by_reg)
    {
        if (!is_dreg(a))
            return fail("the shift count must be an immediate or a data register");
        x = x86_reg_code(a->value.reg);
        if (x == X86_ESP)
            return fail(ERR_BIT_ESP);
    }
    else
    {
        n = a->value.imm;
        if (n < 1 || n > 8)
            return fail("an immediate shift/rotate count must be in the range 1..8 "
                        "(use a data register for other counts)");
    }
    unsigned avoid = (1u << d) | (by_reg ? 1u << x : 0);
    int s = pick_free(&avoid, true);
    int vacc = is_asl ? pick_free(&avoid, false) : -1;
    int cnt = by_reg ? pick_free(&avoid, false) : -1;
    if (s < 0 || (is_asl && vacc < 0) || (by_reg && cnt < 0))
        return fail(ERR_BIT_NOREG);

    write_push(out, s);
    if (vacc >= 0)
        write_push(out, vacc);
    if (cnt >= 0)
        write_push(out, cnt);
    if (is_asl)
    {
        wr_zero(out, vacc);
        wr_zero(out, s);
    } // s stays 0/1 for seto

    // ASL collects the "sign changed" bit of every step but the last in vacc.
    // seto s8 ; or vacc,s  (the flags are only needed after the last step)
    size_t collect_len = is_asl ? 5 : 0;
    if (!by_reg)
    {
        for (int i = 0; i < n; i++)
        {
            wr_shift1(out, k, d, size);
            if (is_asl && i < n - 1)
            {
                buffer_write(out, 0x0F);
                buffer_write(out, 0x90);
                buffer_write(out, (uint8_t)(0xC0 | s));
                buffer_write(out, 0x09);
                buffer_write(out, (uint8_t)(0xC0 | (s << 3) | vacc));
            }
        }
    }
    else
    {
        // cnt = Dx & 63; zero skips the loop (and leaves CF=OF=0 from the "and").
        buffer_write(out, 0x89);
        buffer_write(out, (uint8_t)(0xC0 | (x << 3) | cnt));
        buffer_write(out, 0x83);
        buffer_write(out, (uint8_t)(0xE0 | cnt));
        buffer_write(out, 63);
        size_t step_len = size == SIZE_W ? 3 : 2;
        size_t body_len = step_len + collect_len;
        size_t loop_len = 1 + 2 + body_len + 2 + step_len;
        buffer_write(out, 0x74);
        buffer_write(out, (uint8_t)loop_len);     // jz finish
        buffer_write(out, (uint8_t)(0x48 + cnt)); // head: dec cnt
        buffer_write(out, 0x74);
        buffer_write(out, (uint8_t)(body_len + 2)); // jz last
        wr_shift1(out, k, d, size);
        if (is_asl)
        {
            buffer_write(out, 0x0F);
            buffer_write(out, 0x90);
            buffer_write(out, (uint8_t)(0xC0 | s));
            buffer_write(out, 0x09);
            buffer_write(out, (uint8_t)(0xC0 | (s << 3) | vacc));
        }
        buffer_write(out, 0xEB);
        buffer_write(out, (uint8_t)(-(int)(body_len + 5))); // jmp head
        wr_shift1(out, k, d, size);                         // last
    }
    wr_shift_finish(out, d, size, s, vacc, is_asl);
    if (cnt >= 0)
        write_pop(out, cnt);
    if (vacc >= 0)
        write_pop(out, vacc);
    write_pop(out, s);
    return true;
}

// ---- A1-A7: address registers kept in the emulated-register block ---------
// D0-D7 already use all eight x86 registers (A0 shares ESI with D6), so
// A1-A7 live in memory: register number r (Dn = 0..7, An = 8..15) has the
// 4-byte slot at regfile_base + 4*r, i.e. A1 = base+36 ... A7 = base+60.
// The slot is addressed with an absolute 32-bit displacement, so the
// instruction length never depends on the base address (which is only
// known after pass 1).
//
// The per-instruction encoders above only know x86 registers, so an
// instruction that names A1-A7 (as a register, or as the pointer of
// (An), (An)+ or -(An)) is wrapped, with a scratch register T standing in
// for each such An (T is one of EAX, ECX, EDX, EBX that the instruction
// doesn't use itself):
//
//   push T ; mov T,[slot]          save T, load An (skipped when the
//                                  instruction only writes An)
//   <the instruction, with T as An>
//   mov [slot],T ; pop T           store An back if it changed, restore T
//
// push, pop and mov change no flags, so the flags the instruction sets are
// the ones the program sees. An changes when it is a written destination
// (MOVE/MOVEA/LEA) or the pointer of a pre-decrement/post-increment mode;
// the encoders already update the scratch copy in those cases. Up to two
// different A1-A7 can appear in one instruction (e.g. MOVE.B (A1)+,(A2)+).
//
// D4 is ESP on this target and the wrapper uses the stack, so D4 can't be
// combined with A1-A7 yet.
#define ERR_SPILL_ESP "D4 maps to ESP on this target, so it can't be combined with A1-A7 yet"

static bool is_reg_operand(const Operand *op)
{
    return op->type == OPERAND_REGISTER || operand_is_memory(op->type);
}

static bool is_spilled(const Operand *op)
{
    return is_reg_operand(op) && op->value.reg >= 9 && op->value.reg <= 15;
}

static bool is_move_or_lea(const char *m)
{
    return strcmp(m, "MOVE") == 0 || strcmp(m, "LEA") == 0;
}

static bool x86_writes_destination(const char *m)
{
    return is_move_or_lea(m) || strcmp(m, "ADD") == 0 ||
           strcmp(m, "SUB") == 0 || strcmp(m, "ADDA") == 0 ||
           strcmp(m, "SUBA") == 0 || strcmp(m, "CLR") == 0 ||
           strcmp(m, "AND") == 0 || strcmp(m, "OR") == 0 ||
           strcmp(m, "EOR") == 0 || strcmp(m, "ADDQ") == 0 ||
           strcmp(m, "SUBQ") == 0;
}

static bool is_bitop_mnemonic(const char *m)
{
    static const char *names[] = {"NOT", "NEG", "BTST", "BSET", "BCLR", "BCHG",
                                  "ASL", "ASR", "LSL", "LSR", "ROL", "ROR"};
    for (size_t i = 0; i < sizeof names / sizeof names[0]; i++)
        if (strcmp(m, names[i]) == 0)
            return true;
    return false;
}

static bool is_scc_mnemonic(const char *m)
{
    return m[0] == 'S' && cond_suffix_x86_cc(m + 1, false) != -1;
}

static bool spill_capable(const char *m)
{
    return is_scc_mnemonic(m) || is_move_or_lea(m) || strcmp(m, "ADD") == 0 || strcmp(m, "SUB") == 0 ||
           strcmp(m, "ADDA") == 0 || strcmp(m, "SUBA") == 0 || strcmp(m, "CMP") == 0 || strcmp(m, "CMPA") == 0 || strcmp(m, "CMPI") == 0 ||
           strcmp(m, "CLR") == 0 || strcmp(m, "TST") == 0 ||
           strcmp(m, "AND") == 0 || strcmp(m, "OR") == 0 ||
           strcmp(m, "EOR") == 0 || strcmp(m, "ADDQ") == 0 ||
           strcmp(m, "SUBQ") == 0 || strcmp(m, "CMPM") == 0 || strcmp(m, "MOVEP") == 0 || strcmp(m, "TAS") == 0 || strcmp(m, "MULU") == 0 ||
           strcmp(m, "MULS") == 0 || strcmp(m, "DIVU") == 0 || strcmp(m, "DIVS") == 0 ||
           is_bitop_mnemonic(m);
}

// mov t,[slot] (opcode 8B) or mov [slot],t (opcode 89), ModRM = 00 ttt 101
static void write_slot_access(OutputBuffer *out, uint8_t opcode, int t, int reg)
{
    buffer_write(out, opcode);
    buffer_write(out, (uint8_t)((t << 3) | 0x05));
    write_le(out, g_regfile_base + 4u * (uint32_t)reg, 4);
}

// MOVEP transfers a word/long as bytes at offsets 0,2,4,6. The
// displacement wrapper has already turned d(An) into an indirect scratch base.
static bool emit_x86_movep(const Operand *ops, OpSize size, OutputBuffer *out)
{
    const Operand *a = &ops[0], *b = &ops[1];
    const Operand *mem = operand_is_memory(a->type) ? a : b;
    const Operand *reg = mem == a ? b : a;
    bool load = mem == a;

    if (mem->type != OPERAND_IND || mem->value.reg < 16 || mem->value.reg > 17 ||
        reg->type != OPERAND_REGISTER || reg->value.reg < 0 || reg->value.reg >= 8)
        return fail("MOVEP requires Dn and d16(An) operands");
    if (size == SIZE_UNSPEC)
        size = DEFAULT_OPSIZE;
    if (size != SIZE_W && size != SIZE_L)
        return fail("MOVEP is word- or long-sized (.w/.l)");
    int base = x86_reg_code(mem->value.reg);
    int data = x86_reg_code(reg->value.reg);
    if (!plain_base(base) || data < 0 || data == X86_ESP)
        return fail("MOVEP cannot use this register/address combination on x86");

    bool used[8] = {false};
    used[base] = true;
    used[data] = true;
    int acc = -1, byte_reg = -1;
    for (int i = 0; i < 4; i++)
        if (!used[i])
        {
            if (acc < 0) acc = i;
            else { byte_reg = i; break; }
        }
    if (acc < 0 || byte_reg < 0)
        return fail("no free scratch registers for MOVEP on x86");

    int count = size == SIZE_W ? 2 : 4;
    buffer_write(out, 0x9C); // pushfd: MOVEP leaves all condition codes unchanged
    buffer_write(out, (uint8_t)(0x50 + acc));
    buffer_write(out, (uint8_t)(0x50 + byte_reg));
    if (load)
    {
        // Assemble the bytes in big-endian order.
        buffer_write(out, 0x31);
        buffer_write(out, (uint8_t)(0xC0 | (acc << 3) | acc)); // xor acc,acc
        for (int i = 0; i < count; i++)
        {
            buffer_write(out, 0x31);
            buffer_write(out, (uint8_t)(0xC0 | (byte_reg << 3) | byte_reg)); // clear high bits
            write_load(out, byte_reg, base, SIZE_B);
            if (i)
            {
                buffer_write(out, 0xC1);
                buffer_write(out, (uint8_t)(0xE0 | acc));
                buffer_write(out, 0x08); // shl acc,8
            }
            buffer_write(out, 0x09);
            buffer_write(out, (uint8_t)(0xC0 | (byte_reg << 3) | acc)); // or acc,byte
            if (i + 1 < count)
                write_ptr_adjust(out, base, 2);
        }
        if (size == SIZE_W)
        {
            buffer_write(out, 0x81);
            buffer_write(out, (uint8_t)(0xE0 | data)); // and data,FFFF0000h
            write_le(out, 0xFFFF0000u, 4);
            buffer_write(out, 0x09);
            buffer_write(out, (uint8_t)(0xC0 | (acc << 3) | data)); // or data,acc
        }
        else
        {
            buffer_write(out, 0x89);
            buffer_write(out, (uint8_t)(0xC0 | (acc << 3) | data)); // mov data,acc
        }
    }
    else
    {
        // Copy Dn to a scratch register so shifting never changes the source.
        buffer_write(out, 0x89);
        buffer_write(out, (uint8_t)(0xC0 | (data << 3) | acc)); // mov acc,data
        if (size == SIZE_W)
        {
            buffer_write(out, 0xC1);
            buffer_write(out, (uint8_t)(0xE0 | acc));
            buffer_write(out, 0x10); // shl acc,16: word's high byte first
        }
        for (int i = 0; i < count; i++)
        {
            buffer_write(out, 0x89);
            buffer_write(out, (uint8_t)(0xC0 | (acc << 3) | byte_reg)); // mov byte_reg,acc
            buffer_write(out, 0xC1);
            buffer_write(out, (uint8_t)(0xE8 | byte_reg));
            buffer_write(out, 0x18); // shr byte_reg,24
            write_store(out, byte_reg, base, SIZE_B);
            if (i + 1 < count)
            {
                buffer_write(out, 0xC1);
                buffer_write(out, (uint8_t)(0xE0 | acc));
                buffer_write(out, 0x08); // shl acc,8
                write_ptr_adjust(out, base, 2);
            }
        }
    }
    buffer_write(out, (uint8_t)(0x58 + byte_reg));
    buffer_write(out, (uint8_t)(0x58 + acc));
    buffer_write(out, 0x9D); // popfd
    return true;
}

// Runs the encoder for a two-operand x86 mnemonic: 1 = encoded, 0 = failed,
// -1 = not one of the mnemonics handled here.
static int x86_dispatch2(const OpcodeEntry *entry, Operand *operands, OpSize size,
                         OutputBuffer *out)
{
    const char *m = entry->mnemonic;
    if (strcmp(m, "MOVE") == 0)
        return emit_x86_move_imm(operands, size, out) ? 1 : 0;
    if (strcmp(m, "MOVEQ") == 0)
        return emit_x86_moveq(operands, out) ? 1 : 0;
    if (strcmp(m, "LEA") == 0)
        return emit_x86_lea(operands, out) ? 1 : 0;
    if ((strcmp(m, "ADD") == 0 || strcmp(m, "SUB") == 0 || strcmp(m, "CMP") == 0 ||
         strcmp(m, "CMPA") == 0 || strcmp(m, "CMPI") == 0) &&
        (operand_is_memory(operands[0].type) || operand_is_memory(operands[1].type)))
        return emit_x86_logic(entry, operands, size, out) ? 1 : 0;
    if (strcmp(m, "CMPM") == 0)
        return emit_x86_cmpm(operands, size, out) ? 1 : 0;
    if (strcmp(m, "MOVEP") == 0)
        return emit_x86_movep(operands, size, out) ? 1 : 0;
    if (strcmp(m, "ADDA") == 0)
        return emit_x86_adda(operands, size, false, out) ? 1 : 0;
    if (strcmp(m, "SUBA") == 0)
        return emit_x86_adda(operands, size, true, out) ? 1 : 0;
    if (strcmp(m, "ADD") == 0)
        return emit_x86_addsub(operands, size, false, out) ? 1 : 0;
    if (strcmp(m, "SUB") == 0)
        return emit_x86_addsub(operands, size, true, out) ? 1 : 0;
    if ((strcmp(m, "MULU") == 0 || strcmp(m, "MULS") == 0 || strcmp(m, "DIVU") == 0 ||
         strcmp(m, "DIVS") == 0) && operand_is_memory(operands[0].type))
        return emit_x86_muldiv_mem(m, operands, size, out) ? 1 : 0;
    if (strcmp(m, "MULU") == 0)
        return emit_x86_mul(operands, size, false, out) ? 1 : 0;
    if (strcmp(m, "MULS") == 0)
        return emit_x86_mul(operands, size, true, out) ? 1 : 0;
    if (strcmp(m, "DIVU") == 0)
        return emit_x86_div(operands, size, false, out) ? 1 : 0;
    if (strcmp(m, "DIVS") == 0)
        return emit_x86_div(operands, size, true, out) ? 1 : 0;
    if (strcmp(m, "CMP") == 0)
        return emit_x86_cmp(operands, size, CMP_PLAIN, out) ? 1 : 0;
    if (strcmp(m, "CMPA") == 0)
        return emit_x86_cmp(operands, size, CMP_ADDR, out) ? 1 : 0;
    if (strcmp(m, "CMPI") == 0)
        return emit_x86_cmp(operands, size, CMP_IMM, out) ? 1 : 0;
    if (strcmp(m, "AND") == 0 || strcmp(m, "OR") == 0 || strcmp(m, "EOR") == 0)
        return emit_x86_logic(entry, operands, size, out) ? 1 : 0;
    if (strcmp(m, "ADDQ") == 0)
        return emit_x86_quick(operands, size, false, out) ? 1 : 0;
    if (strcmp(m, "SUBQ") == 0)
        return emit_x86_quick(operands, size, true, out) ? 1 : 0;
    if (strncmp(m, "DB", 2) == 0 && cond_suffix_x86_cc(m + 2, true) != -1)
        return emit_x86_dbcc(m, operands, out) ? 1 : 0;
    if (strcmp(m, "EXG") == 0)
        return emit_x86_exg(operands, size, out) ? 1 : 0;
    if (strcmp(m, "LINK") == 0)
        return emit_x86_link(operands, size, out) ? 1 : 0;
    if (strcmp(m, "BTST") == 0 || strcmp(m, "BSET") == 0 ||
        strcmp(m, "BCLR") == 0 || strcmp(m, "BCHG") == 0)
        return emit_x86_bitop(m, operands, size, out) ? 1 : 0;
    if (strcmp(m, "ASL") == 0 || strcmp(m, "ASR") == 0 || strcmp(m, "LSL") == 0 ||
        strcmp(m, "LSR") == 0 || strcmp(m, "ROL") == 0 || strcmp(m, "ROR") == 0)
        return emit_x86_shift(m, operands, size, out) ? 1 : 0;
    return -1;
}

static int x86_dispatch1(const OpcodeEntry *entry, Operand *operand, OpSize size,
                         OutputBuffer *out)
{
    if (strcmp(entry->mnemonic, "CLR") == 0 || strcmp(entry->mnemonic, "TST") == 0)
        return emit_x86_clrtst(entry->mnemonic, operand, size, out) ? 1 : 0;
    if (strcmp(entry->mnemonic, "NOT") == 0 || strcmp(entry->mnemonic, "NEG") == 0)
        return emit_x86_notneg(entry->mnemonic, operand, size, out) ? 1 : 0;
    if (strcmp(entry->mnemonic, "TAS") == 0)
        return emit_x86_tas(operand, size, out) ? 1 : 0;
    if (strcmp(entry->mnemonic, "SWAP") == 0)
        return emit_x86_swap(operand, out) ? 1 : 0;
    if (strcmp(entry->mnemonic, "EXT") == 0)
        return emit_x86_ext(operand, size, out) ? 1 : 0;
    if (strcmp(entry->mnemonic, "JMP") == 0 || strcmp(entry->mnemonic, "JSR") == 0)
        return emit_x86_jump(entry->mnemonic, operand, out) ? 1 : 0;
    if (strcmp(entry->mnemonic, "UNLK") == 0)
        return emit_x86_unlk(operand, out) ? 1 : 0;
    if (entry->mnemonic[0] == 'S' && cond_suffix_x86_cc(entry->mnemonic + 1, false) != -1)
        return emit_x86_scc(entry->mnemonic, operand, size, out) ? 1 : 0;
    return -1;
}

// Same return values as x86_dispatch2, plus the A1-A7 wrapper described above.
static int emit_x86_two_operand(const OpcodeEntry *entry, Operand *operands, OpSize size,
                                OutputBuffer *out)
{
    int regs[2], n = 0;
    if (spill_capable(entry->mnemonic))
    {
        for (int i = 0; i < 2; i++)
        {
            if (!is_spilled(&operands[i]))
                continue;
            if (n == 1 && regs[0] == operands[i].value.reg)
                continue; // same An twice
            regs[n++] = operands[i].value.reg;
        }
    }
    if (n == 0)
        return x86_dispatch2(entry, operands, size, out);

    // Scratch registers must not collide with the x86 registers the
    // instruction uses directly (D0-D7, A0).
    bool used[8] = {false};
    for (int i = 0; i < 2; i++)
    {
        if (!is_reg_operand(&operands[i]) || is_spilled(&operands[i]))
            continue;
        int c = x86_reg_code(operands[i].value.reg);
        if (c == X86_ESP)
        {
            fail(ERR_SPILL_ESP);
            return 0;
        }
        if (c >= 0)
            used[c] = true;
    }
    int scratch[2];
    for (int k = 0; k < n; k++)
    {
        int t = 0;
        while (t < 4 && used[t])
            t++;
        if (t == 4)
        {
            fail("no free scratch register for A1-A7 in this instruction");
            return 0;
        }
        used[t] = true;
        scratch[k] = t;
    }

    // Per register: is the old value needed, and does the instruction change it?
    bool load[2], store[2];
    bool dst_write = x86_writes_destination(entry->mnemonic) &&
                     operands[1].type == OPERAND_REGISTER;
    for (int k = 0; k < n; k++)
    {
        int r = regs[k];
        bool in_src = is_reg_operand(&operands[0]) && operands[0].value.reg == r;
        bool in_dst = is_reg_operand(&operands[1]) && operands[1].value.reg == r;
        store[k] = (dst_write && in_dst && operands[1].type == OPERAND_REGISTER) ||
                   (in_src && (operands[0].type == OPERAND_POSTINC || operands[0].type == OPERAND_PREDEC)) ||
                   (in_dst && (operands[1].type == OPERAND_POSTINC || operands[1].type == OPERAND_PREDEC));
        // Only MOVE/LEA overwrite the destination; ADDQ/SUBQ to An read it.
        bool overwrites = is_move_or_lea(entry->mnemonic);
        load[k] = !(overwrites && dst_write && in_dst && operands[1].type == OPERAND_REGISTER && !in_src);
    }

    size_t start = out->size;
    for (int k = 0; k < n; k++)
    {
        buffer_write(out, (uint8_t)(0x50 + scratch[k])); // push T
        g_subst[regs[k]] = scratch[k] + 1;
    }
    for (int k = 0; k < n; k++)
        if (load[k])
            write_slot_access(out, 0x8B, scratch[k], regs[k]); // mov T,[slot]

    int r = x86_dispatch2(entry, operands, size, out);

    for (int k = 0; k < n; k++)
        g_subst[regs[k]] = 0;
    if (r != 1)
    {
        out->size = start; // drop the partial sequence
        return 0;
    }
    for (int k = 0; k < n; k++)
        if (store[k])
            write_slot_access(out, 0x89, scratch[k], regs[k]); // mov [slot],T
    for (int k = n - 1; k >= 0; k--)
        buffer_write(out, (uint8_t)(0x58 + scratch[k])); // pop T
    return 1;
}

static int emit_x86_one_operand(const OpcodeEntry *entry, Operand *operand,
                                OpSize size, OutputBuffer *out)
{
    if (!spill_capable(entry->mnemonic) || !is_spilled(operand))
        return x86_dispatch1(entry, operand, size, out);
    int reg = operand->value.reg;
    int scratch = 0;
    size_t start = out->size;
    buffer_write(out, (uint8_t)(0x50 + scratch));
    g_subst[reg] = scratch + 1;
    write_slot_access(out, 0x8B, scratch, reg);
    int r = x86_dispatch1(entry, operand, size, out);
    g_subst[reg] = 0;
    if (r != 1)
    {
        out->size = start;
        return 0;
    }
    write_slot_access(out, 0x89, scratch, reg);
    buffer_write(out, (uint8_t)(0x58 + scratch));
    return 1;
}

// ---- d(An): displacement addressing on x86 ----------------------------------
// The memory encoders only know [base] (see write_modrm_mem), so a d(An) operand is
// turned into a plain (T) operand: T is a scratch register (EAX..EBX, saved with
// push/pop like the A1-A7 stand-ins) that holds the effective address An + d for the
// duration of the instruction, computed with LEA so no flag changes. The operand is
// rewritten to an indirect through a pseudo register (16 or 17) that g_subst maps to
// T, so the instruction body can't confuse the address with An itself, even when An
// is another operand of the same instruction (MOVE.L A0,4(A0) stores the old A0;
// MOVEA.L 4(A0),A0 loads through the old A0). The 68K evaluates a source operand's
// address (and its side effect) before the destination's, which this can't copy
// when the same An is also used with (An)+ / -(An): that combination is rejected.
// Supported where A1-A7 stand-ins are (spill_capable) plus LEA; JMP/JSR aren't.
#define ERR_DISP_UNSUPPORTED "d(An) isn't supported with this instruction yet (LEA d(An),A0 first, then use (A0))"
#define ERR_DISP_SAMEREG "d(An) can't be combined with (An)+ or -(An) of the same register in one instruction"
#define ERR_DISP_ESP "D4 maps to ESP on this target, so it can't be combined with d(An) yet"

static int emit_x86_disp(const OpcodeEntry *entry, Operand *operands, OpSize size,
                         OutputBuffer *out)
{
    int count = (int)entry->operand_count;
    if (!spill_capable(entry->mnemonic))
    {
        fail(ERR_DISP_UNSUPPORTED);
        return 0;
    }
    int ea_of[2] = {-1, -1}, n = 0; // operand index of each d(An)
    for (int i = 0; i < count; i++)
        if (operands[i].type == OPERAND_DISP)
            ea_of[n++] = i;

    bool used[8] = {false};
    for (int i = 0; i < count; i++)
    {
        const Operand *o = &operands[i];
        if (o->type == OPERAND_REGISTER && o->value.reg == 4)
        {
            fail(ERR_DISP_ESP);
            return 0;
        }
        if (o->type == OPERAND_REGISTER || operand_is_memory(o->type))
        {
            // D6 and A0 are both ESI: with an A0-based address the two can't be told apart
            if (o->type == OPERAND_REGISTER && o->value.reg == 6)
                for (int k = 0; k < n; k++)
                    if (operands[ea_of[k]].value.reg == 8)
                    {
                        fail(ERR_MEM_ALIAS);
                        return 0;
                    }
            // the same An with a side effect elsewhere in the instruction
            if ((o->type == OPERAND_POSTINC || o->type == OPERAND_PREDEC))
                for (int k = 0; k < n; k++)
                    if (operands[ea_of[k]].value.reg == o->value.reg)
                    {
                        fail(ERR_DISP_SAMEREG);
                        return 0;
                    }
        }
        if (o->type == OPERAND_REGISTER)
        {
            int c = x86_reg_code(o->value.reg);
            if (c >= 0 && c < 8)
                used[c] = true;
        }
    }

    int scratch[2];
    for (int k = 0; k < n; k++)
    {
        int t = 0;
        while (t < 4 && used[t])
            t++;
        if (t == 4)
        {
            fail("no free scratch register for d(An) in this instruction");
            return 0;
        }
        used[t] = true;
        scratch[k] = t;
    }

    size_t start = out->size;
    Operand saved[2] = {operands[0], operands[count - 1]};
    (void)saved;
    Operand original[2];
    for (int i = 0; i < count; i++)
        original[i] = operands[i];
    for (int k = 0; k < n; k++)
    {
        Operand *o = &operands[ea_of[k]];
        int base = o->value.reg;
        int t = scratch[k];
        buffer_write(out, (uint8_t)(0x50 + t)); // push T
        int32_t d = o->disp;
        // A displacement named by an EQU is still 0 in pass 1, so its encoding must not depend
        // on the value: the widest form is used for it in both passes.
        bool fixed = o->symbol != NULL;
        if (base == 8)
        { // A0 = ESI: lea T,[esi+d]
            if (!fixed && (d == 0 || (d >= -128 && d <= 127)))
            {
                buffer_write(out, 0x8D);
                buffer_write(out, (uint8_t)((d == 0 ? 0x00 : 0x40) | (t << 3) | 6));
                if (d != 0)
                    buffer_write(out, (uint8_t)(int8_t)d);
            }
            else
            {
                buffer_write(out, 0x8D);
                buffer_write(out, (uint8_t)(0x80 | (t << 3) | 6));
                write_le(out, (uint32_t)d, 4);
            }
        }
        else
        { // A1-A7: mov T,[slot]; lea T,[T+d]
            write_slot_access(out, 0x8B, t, base);
            if (d != 0 || fixed)
            {
                bool small = !fixed && d >= -128 && d <= 127;
                buffer_write(out, 0x8D);
                buffer_write(out, (uint8_t)((small ? 0x40 : 0x80) | (t << 3) | t));
                if (small)
                    buffer_write(out, (uint8_t)(int8_t)d);
                else
                    write_le(out, (uint32_t)d, 4);
            }
        }
        g_subst[16 + k] = t + 1;
        o->type = OPERAND_IND;
        o->value.reg = 16 + k;
    }

    int r = count == 2 ? emit_x86_two_operand(entry, operands, size, out)
                       : emit_x86_one_operand(entry, &operands[0], size, out);

    for (int k = 0; k < n; k++)
        g_subst[16 + k] = 0;
    for (int i = 0; i < count; i++)
        operands[i] = original[i];
    if (r != 1)
    {
        out->size = start; // drop the partial sequence
        return 0;
    }
    for (int k = n - 1; k >= 0; k--)
        buffer_write(out, (uint8_t)(0x58 + scratch[k])); // pop T
    return 1;
}

static void arm_write_word(OutputBuffer *out, uint32_t word)
{
    buffer_write(out, (uint8_t)word);
    buffer_write(out, (uint8_t)(word >> 8));
    buffer_write(out, (uint8_t)(word >> 16));
    buffer_write(out, (uint8_t)(word >> 24));
}

static bool arm_encode_imm(uint32_t value, uint32_t *operand2)
{
    for (uint32_t rotate = 0; rotate < 16; rotate++)
    {
        uint32_t amount = rotate * 2;
        uint32_t rotated = amount == 0 ? value
                                       : (value << amount) | (value >> (32 - amount));
        if ((rotated & ~0xFFu) == 0)
        {
            *operand2 = (rotate << 8) | rotated;
            return true;
        }
    }
    return false;
}

static uint32_t arm_dp_reg_word(unsigned opcode, bool set_flags, unsigned rd,
                                unsigned rn, unsigned rm)
{
    return 0xE0000000u | (opcode << 21) | (set_flags ? 1u << 20 : 0) |
           (rn << 16) | (rd << 12) | rm;
}

static bool arm_dp_imm(OutputBuffer *out, unsigned opcode, bool set_flags,
                       unsigned rd, unsigned rn, uint32_t immediate)
{
    uint32_t operand2;
    if (!arm_encode_imm(immediate, &operand2))
        return false;
    arm_write_word(out, 0xE2000000u | (opcode << 21) |
                            (set_flags ? 1u << 20 : 0) | (rn << 16) |
                            (rd << 12) | (1u << 25) | operand2);
    return true;
}

static bool arm_update_flags(OutputBuffer *out, unsigned opcode,
                             uint32_t mask)
{
    arm_write_word(out, 0xE10FC000u); // mrs r12,cpsr
    if (!arm_dp_imm(out, opcode, false, 12, 12, mask))
        return fail("internal ARM error: flag mask is not encodable");
    arm_write_word(out, 0xE128F00Cu); // msr cpsr_f,r12
    return true;
}

static bool arm_clear_cv_flags(OutputBuffer *out)
{
    return arm_update_flags(out, 14, 0x30000000u); // bic C and V
}

static bool arm_invert_carry_flag(OutputBuffer *out)
{
    return arm_update_flags(out, 1, 0x20000000u); // eor C
}

static void arm_slot_access(OutputBuffer *out, bool load, unsigned physical,
                            unsigned virtual_reg)
{
    uint32_t address = codegen_regfile_base() + 4u * virtual_reg;
    arm_write_word(out, 0xE59FC004u); // ldr r12, [pc, #4]
    arm_write_word(out, (load ? 0xE59C0000u : 0xE58C0000u) |
                            (physical << 12));
    arm_write_word(out, 0xEA000000u); // skip the literal
    arm_write_word(out, address);
}

static void arm_load_vreg(OutputBuffer *out, unsigned physical,
                          unsigned virtual_reg)
{
    arm_slot_access(out, true, physical, virtual_reg);
}

static void arm_store_vreg(OutputBuffer *out, unsigned physical,
                           unsigned virtual_reg)
{
    arm_slot_access(out, false, physical, virtual_reg);
}

static void arm_load_literal(OutputBuffer *out, unsigned physical,
                             uint32_t value)
{
    arm_write_word(out, 0xE59F0000u | (physical << 12));
    arm_write_word(out, 0xEA000000u);
    arm_write_word(out, value);
}

static int arm_bytes(OpSize size)
{
    if (size == SIZE_B)
        return 1;
    if (size == SIZE_W)
        return 2;
    return 4;
}

static void arm_pointer_adjust(OutputBuffer *out, unsigned base, int bytes)
{
    unsigned opcode = bytes < 0 ? 2 : 4;
    uint32_t amount = (uint32_t)(bytes < 0 ? -bytes : bytes);
    if (!arm_dp_imm(out, opcode, false, base, base, amount))
        fail("internal ARM error: pointer adjustment is not encodable");
}

// base += d for a d(An) operand: add/sub with an immediate when ARM can encode it,
// otherwise the displacement goes through r12 (free between the register-block accesses).
// No flags are set.
static void arm_pointer_add_disp(OutputBuffer *out, unsigned base, int32_t disp, bool fixed_size)
{
    // fixed_size: the displacement is an EQU name, still 0 in pass 1, so the code has to be the
    // same length whatever the value (always the literal form)
    if (disp == 0 && !fixed_size)
        return;
    unsigned opcode = disp < 0 ? 2 : 4; // sub / add
    uint32_t amount = disp < 0 ? 0u - (uint32_t)disp : (uint32_t)disp;
    if (!fixed_size && arm_dp_imm(out, opcode, false, base, base, amount))
        return;
    arm_load_literal(out, 12, amount);
    arm_write_word(out, arm_dp_reg_word(opcode, false, base, base, 12));
}

static bool arm_pointer_load(OutputBuffer *out, const Operand *memory,
                             unsigned physical)
{
    if (!operand_is_memory(memory->type))
        return false;
    arm_load_vreg(out, physical, (unsigned)memory->value.reg);
    if (memory->type == OPERAND_DISP)
        arm_pointer_add_disp(out, physical, memory->disp, memory->symbol != NULL);
    return true;
}

// rev / rev16 rd,rd (ARMv6+): the byte swaps between a register and 68K
// (big-endian) memory. They change no flags.
static void arm_swap(OutputBuffer *out, unsigned reg, OpSize size)
{
    if (size == SIZE_L)
        arm_write_word(out, 0xE6BF0F30u | (reg << 12) | reg); // rev
    else if (size == SIZE_W)
        arm_write_word(out, 0xE6BF0FB0u | (reg << 12) | reg); // rev16
}

// Loads leave the plain value in `data`; stores leave `data` unchanged
// (it is swapped for the store and swapped back).
static void arm_mem_transfer(OutputBuffer *out, bool load, unsigned data,
                             unsigned base, OpSize size)
{
    if (!load)
        arm_swap(out, data, size);
    if (size == SIZE_W)
    {
        arm_write_word(out, (load ? 0xE1D000B0u : 0xE1C000B0u) |
                                (base << 16) | (data << 12));
    }
    else
    {
        uint32_t opcode = size == SIZE_B
                              ? (load ? 0xE5D00000u : 0xE5C00000u)
                              : (load ? 0xE5900000u : 0xE5800000u);
        arm_write_word(out, opcode | (base << 16) | (data << 12));
    }
    arm_swap(out, data, size); // load: make it the plain value; store: restore
}

static void arm_mem_begin(OutputBuffer *out, const Operand *memory,
                          unsigned base, OpSize size)
{
    arm_pointer_load(out, memory, base);
    if (memory->type == OPERAND_PREDEC)
        arm_pointer_adjust(out, base, -arm_bytes(size));
}

static void arm_mem_finish(OutputBuffer *out, const Operand *memory,
                           unsigned base, OpSize size)
{
    if (memory->type == OPERAND_POSTINC)
        arm_pointer_adjust(out, base, arm_bytes(size));
    if (memory->type == OPERAND_PREDEC || memory->type == OPERAND_POSTINC)
        arm_store_vreg(out, base, (unsigned)memory->value.reg);
}

static void arm_test_value(OutputBuffer *out, unsigned value, OpSize size)
{
    if (size == SIZE_L)
    {
        arm_write_word(out, arm_dp_reg_word(8, true, 0, value, value));
        return;
    }
    unsigned shift = size == SIZE_B ? 24 : 16;
    arm_write_word(out, 0xE1A00000u | (12u << 12) | (value << 0) |
                            (shift << 7) | (1u << 20)); // movs r12,value,lsl #shift
}

static void arm_mov_shift(OutputBuffer *out, unsigned rd, unsigned rm,
                          bool right, unsigned amount)
{
    uint32_t shift_type = right ? 1u : 0u;
    uint32_t encoded_amount = amount == 32 ? 0 : amount;
    arm_write_word(out, 0xE1A00000u | (rd << 12) | (encoded_amount << 7) |
                            (shift_type << 5) | rm);
}

static bool arm_write_sized_result(OutputBuffer *out, unsigned original,
                                   unsigned rhs, unsigned result,
                                   unsigned opcode, OpSize size)
{
    if (size == SIZE_L)
    {
        arm_write_word(out, arm_dp_reg_word(opcode, true, original, original, rhs));
        if (opcode == 2)
            return arm_invert_carry_flag(out);
        if (opcode == 0 || opcode == 1 || opcode == 12)
            return arm_clear_cv_flags(out);
        return true;
    }
    unsigned shift = size == SIZE_B ? 24 : 16;
    unsigned keep = 32 - shift; // bits above the byte/word, which stay as they are
    arm_mov_shift(out, result, original, false, shift);
    if (opcode == 2 || opcode == 4)
    {
        arm_mov_shift(out, 12, rhs, false, shift);
        arm_write_word(out, arm_dp_reg_word(opcode, true, result, result, 12));
        arm_write_word(out, 0xE10FC000u); // save arithmetic flags
        arm_mov_shift(out, result, result, true, shift);
        arm_mov_shift(out, original, original, true, keep); // clear the low byte/word
        arm_mov_shift(out, original, original, false, keep);
        arm_write_word(out, arm_dp_reg_word(12, false, original, original, result));
        if (opcode == 2 &&
            !arm_dp_imm(out, 1, false, 12, 12, 0x20000000u))
            return fail("internal ARM error: carry mask is not encodable");
        arm_write_word(out, 0xE128F00Cu); // restore operation flags
        return true;
    }
    arm_mov_shift(out, result, result, true, shift); // low byte/word of the destination, zero-extended
    arm_mov_shift(out, 12, rhs, false, shift);
    arm_mov_shift(out, 12, 12, true, shift);         // ... and of the source
    arm_write_word(out, arm_dp_reg_word(opcode, false, result, result, 12));
    arm_mov_shift(out, original, original, true, keep); // clear the low byte/word of the destination
    arm_mov_shift(out, original, original, false, keep);
    arm_write_word(out, arm_dp_reg_word(12, false, original, original, result));
    arm_test_value(out, result, size);
    return arm_clear_cv_flags(out);
}

static bool arm_emit_quick(const Operand *operands, OpSize size, bool is_sub,
                           OutputBuffer *out)
{
    const Operand *immediate = &operands[0], *dst = &operands[1];
    int amount = immediate->value.imm;
    if (amount < 1 || amount > 8)
        return fail("ADDQ/SUBQ immediate must be in the range 1..8");
    if (size == SIZE_UNSPEC)
        size = DEFAULT_OPSIZE;
    if (dst->type == OPERAND_REGISTER)
    {
        unsigned reg = (unsigned)dst->value.reg;
        if (reg >= 16)
            return false;
        if (reg >= 8)
        {
            if (size != SIZE_W && size != SIZE_L)
                return fail("ADDQ/SUBQ to an address register only supports .w or .l");
            arm_load_vreg(out, 0, reg);
            if (!arm_dp_imm(out, is_sub ? 2 : 4, false, 0, 0, (uint32_t)amount))
                return false;
            arm_store_vreg(out, 0, reg);
            return true;
        }
        arm_load_vreg(out, 0, reg);
        if (size == SIZE_L)
        {
            if (!arm_dp_imm(out, is_sub ? 2 : 4, true, 0, 0, (uint32_t)amount))
                return false;
        }
        else
        {
            if (!arm_dp_imm(out, 13, false, 1, 0, (uint32_t)amount))
                return false;
            arm_write_sized_result(out, 0, 1, 2, is_sub ? 2 : 4, size);
        }
        arm_store_vreg(out, 0, reg);
        return true;
    }
    if (!operand_is_memory(dst->type))
        return false;
    if (size == SIZE_UNSPEC)
        size = DEFAULT_OPSIZE;
    arm_mem_begin(out, dst, 1, size);
    arm_mem_transfer(out, true, 0, 1, size);
    if (!arm_dp_imm(out, 13, false, 2, 0, (uint32_t)amount))
        return false;
    arm_write_sized_result(out, 0, 2, 3, is_sub ? 2 : 4, size);
    arm_mem_transfer(out, false, 0, 1, size);
    arm_mem_finish(out, dst, 1, size);
    return true;
}

static bool arm_emit_clrtst(const char *mnemonic, const Operand *operand,
                            OpSize size, OutputBuffer *out)
{
    bool clear = strcmp(mnemonic, "CLR") == 0;
    if (size == SIZE_UNSPEC)
        size = DEFAULT_OPSIZE;
    if (operand->type == OPERAND_REGISTER)
    {
        unsigned reg = (unsigned)operand->value.reg;
        if (reg >= 8)
            return fail("CLR/TST accept data registers or address-register memory operands");
        arm_load_vreg(out, 0, reg);
        if (clear)
        {
            if (size == SIZE_L)
            {
                arm_write_word(out, 0xE3B00000u); // movs r0,#0
            }
            else
            {
                unsigned keep = size == SIZE_B ? 8 : 16; // clear the low byte/word only
                arm_mov_shift(out, 0, 0, true, keep);
                arm_mov_shift(out, 0, 0, false, keep);
                arm_test_value(out, 0, size);
            }
            if (!arm_clear_cv_flags(out))
                return false;
            arm_store_vreg(out, 0, reg);
        }
        else
        {
            if (size == SIZE_L)
                arm_write_word(out, arm_dp_reg_word(8, true, 0, 0, 0));
            else
                arm_test_value(out, 0, size);
            if (!arm_clear_cv_flags(out))
                return false;
        }
        return true;
    }
    if (!operand_is_memory(operand->type))
        return false;
    arm_mem_begin(out, operand, 1, size);
    if (clear)
    {
        arm_write_word(out, 0xE3A00000u);
        arm_mem_transfer(out, false, 0, 1, size);
        arm_test_value(out, 0, size);
    }
    else
    {
        arm_mem_transfer(out, true, 0, 1, size);
        arm_test_value(out, 0, size);
    }
    if (!arm_clear_cv_flags(out))
        return false;
    arm_mem_finish(out, operand, 1, size);
    return true;
}

static bool arm_emit_logic(const OpcodeEntry *entry, const Operand *operands,
                           OpSize size, OutputBuffer *out)
{
    if (size == SIZE_UNSPEC)
        size = DEFAULT_OPSIZE;
    unsigned op = strcmp(entry->mnemonic, "AND") == 0   ? 0
                  : strcmp(entry->mnemonic, "EOR") == 0 ? 1
                                                        : 12;
    const Operand *src = &operands[0], *dst = &operands[1];
    bool src_mem = operand_is_memory(src->type);
    bool dst_mem = operand_is_memory(dst->type);
    if (src_mem && dst_mem)
        return false;
    unsigned destination = 0;
    if (!dst_mem)
    {
        if (dst->type != OPERAND_REGISTER || dst->value.reg >= 8)
            return fail("ARM logical operations require a data-register destination");
        destination = (unsigned)dst->value.reg;
    }
    unsigned source = 1;
    if (src_mem)
    {
        arm_mem_begin(out, src, 2, size);
        arm_mem_transfer(out, true, source, 2, size);
        arm_mem_finish(out, src, 2, size);
    }
    else if (src->type == OPERAND_REGISTER && src->value.reg < 8)
    {
        arm_load_vreg(out, source, (unsigned)src->value.reg);
    }
    else if (src->type == OPERAND_IMMEDIATE)
    {
        int32_t imm = src->value.imm;
        if (size == SIZE_B && (imm < -128 || imm > 255))
            return fail("the immediate does not fit in a byte");
        if (size == SIZE_W && (imm < -32768 || imm > 65535))
            return fail("the immediate does not fit in a word");
        arm_load_literal(out, source, (uint32_t)imm);
    }
    else
    {
        return fail("ARM logical operations require data-register operands");
    }
    if (dst_mem)
    {
        arm_mem_begin(out, dst, 2, size);
        arm_mem_transfer(out, true, 0, 2, size);
        arm_write_sized_result(out, 0, source, 3, op, size);
        arm_mem_transfer(out, false, 0, 2, size);
        arm_mem_finish(out, dst, 2, size);
    }
    else
    {
        arm_load_vreg(out, 0, destination);
        arm_write_sized_result(out, 0, source, 3, op, size);
        arm_store_vreg(out, 0, destination);
    }
    return true;
}

static bool arm_emit_moveq(const Operand *operands, OutputBuffer *out)
{
    int32_t value = operands[0].value.imm;
    unsigned reg = (unsigned)operands[1].value.reg;
    if (operands[0].type != OPERAND_IMMEDIATE ||
        operands[1].type != OPERAND_REGISTER || reg >= 8)
        return fail("MOVEQ requires an immediate and a data register");
    if (value < -128 || value > 127)
        return fail("MOVEQ immediate must fit in a signed byte");
    uint32_t extended = (uint32_t)value;
    arm_load_literal(out, 0, extended);
    arm_test_value(out, 0, SIZE_L);
    if (!arm_clear_cv_flags(out))
        return false;
    arm_store_vreg(out, 0, reg);
    return true;
}

// asr rd,rm,#amount (arm_mov_shift only knows lsl/lsr)
static void arm_asr(OutputBuffer *out, unsigned rd, unsigned rm, unsigned amount)
{
    arm_write_word(out, 0xE1A00000u | (rd << 12) | (amount << 7) | (2u << 5) | rm);
}

// rd = low word of rm, sign-extended to 32 bits (the .w -> .l rule of MOVEA/CMPA)
static void arm_sign_extend_word(OutputBuffer *out, unsigned rd, unsigned rm)
{
    arm_mov_shift(out, rd, rm, false, 16);
    arm_asr(out, rd, rd, 16);
}

// dst = dst with its low byte/word replaced by the low byte/word of src
// (the 68K .b/.w register write). Uses r12; src is left unchanged.
static void arm_merge_low(OutputBuffer *out, unsigned dst, unsigned src,
                          OpSize size)
{
    unsigned keep = size == SIZE_B ? 8 : 16;
    arm_mov_shift(out, dst, dst, true, keep); // clear the low part ...
    arm_mov_shift(out, dst, dst, false, keep);
    arm_mov_shift(out, 12, src, false, 32 - keep); // r12 = zero-extended low part
    arm_mov_shift(out, 12, 12, true, 32 - keep);
    arm_write_word(out, arm_dp_reg_word(12, false, dst, dst, 12)); // orr
}

// Loads the value of a MOVE/ADD/SUB/CMP source operand into `phys` (a
// register operand, an immediate, or memory through an address register
// using `base` as the pointer register). Sized memory loads zero-extend.
static bool arm_load_source(OutputBuffer *out, const Operand *src, OpSize size,
                            unsigned phys, unsigned base)
{
    if (src->type == OPERAND_IMMEDIATE)
    {
        arm_load_literal(out, phys, (uint32_t)src->value.imm);
        return true;
    }
    if (src->type == OPERAND_REGISTER)
    {
        if (src->value.reg < 0 || src->value.reg >= 16)
            return false;
        arm_load_vreg(out, phys, (unsigned)src->value.reg);
        return true;
    }
    if (!operand_is_memory(src->type))
        return false;
    arm_mem_begin(out, src, base, size);
    arm_mem_transfer(out, true, phys, base, size);
    arm_mem_finish(out, src, base, size);
    return true;
}

// MOVE <src>, <dst> for every source/destination the x86 target accepts:
//   MOVE  Dn|An|#imm|(An)|(An)+|-(An) , Dn|(An)|(An)+|-(An)
//   MOVEA <same sources>, An         (.w sign-extends, no .b, no flags)
// .b/.w to Dn only replace the low byte/word. Every form except MOVEA sets
// N,Z from the value moved and clears V,C (X is not modelled).
static bool arm_emit_move(const Operand *operands, OpSize size,
                          OutputBuffer *out)
{
    const Operand *src = &operands[0], *dst = &operands[1];
    bool dst_mem = operand_is_memory(dst->type);
    if (size == SIZE_UNSPEC)
        size = DEFAULT_OPSIZE;
    if (dst->type != OPERAND_REGISTER && !dst_mem)
        return false;
    bool dst_addr = dst->type == OPERAND_REGISTER && dst->value.reg >= 8;
    if (dst->type == OPERAND_REGISTER && dst->value.reg >= 16)
        return false;
    if (dst_addr && size == SIZE_B)
        return fail("MOVE to an address register can't be byte-sized (MOVEA has no .b)");
    if (src->type == OPERAND_REGISTER && src->value.reg >= 8 && size == SIZE_B)
        return fail("byte-sized MOVE can't use an address register as the source");
    if (src->type == OPERAND_IMMEDIATE && !imm_fits(src->value.imm, size))
        return fail("immediate value doesn't fit the operation size");

    if (!arm_load_source(out, src, size, 1, 2))
        return false; // value -> r1

    if (dst_addr)
    { // MOVEA
        if (size == SIZE_W)
            arm_sign_extend_word(out, 1, 1);
        arm_store_vreg(out, 1, (unsigned)dst->value.reg);
        return true;
    }
    if (dst_mem)
    {
        arm_mem_begin(out, dst, 3, size);
        arm_mem_transfer(out, false, 1, 3, size);
        arm_test_value(out, 1, size);
        if (!arm_clear_cv_flags(out))
            return false;
        arm_mem_finish(out, dst, 3, size);
        return true;
    }
    unsigned reg = (unsigned)dst->value.reg;
    if (size == SIZE_L)
    {
        arm_store_vreg(out, 1, reg);
    }
    else
    {
        arm_load_vreg(out, 0, reg);
        arm_merge_low(out, 0, 1, size);
        arm_store_vreg(out, 0, reg);
    }
    arm_test_value(out, 1, size);
    return arm_clear_cv_flags(out);
}

// ADD/SUB <Dn|An|#imm>, Dn. Same rules as the x86 target: a data-register
// destination, .b/.w/.l, no byte-sized address-register source. Flags are
// kept in 68K form (C = carry for ADD, borrow for SUB), like ADDQ/SUBQ.
static bool arm_emit_addsub(const Operand *operands, OpSize size, bool is_sub,
                            OutputBuffer *out)
{
    const Operand *src = &operands[0], *dst = &operands[1];
    if (operand_is_memory(dst->type))
    {
        // ADD/SUB Dn|#imm,<mem>: load the source, then read-modify-write the memory
        // (the same shape as AND/OR/EOR to memory; ARM keeps the flags in 68K form)
        if (operand_is_memory(src->type))
            return false;
        if (size == SIZE_UNSPEC)
            size = DEFAULT_OPSIZE;
        if (src->type == OPERAND_IMMEDIATE)
        {
            if (!imm_fits(src->value.imm, size))
                return fail("immediate value doesn't fit the operation size");
        }
        else if (src->type != OPERAND_REGISTER || src->value.reg >= 8)
        {
            return fail("ADD/SUB to memory need a data register or an immediate source");
        }
        arm_load_source(out, src, size, 1, 2);
        arm_mem_begin(out, dst, 2, size);
        arm_mem_transfer(out, true, 0, 2, size);
        if (!arm_write_sized_result(out, 0, 1, 3, is_sub ? 2 : 4, size))
            return false;
        arm_mem_transfer(out, false, 0, 2, size);
        arm_mem_finish(out, dst, 2, size);
        return true;
    }
    if (dst->type != OPERAND_REGISTER)
        return false;
    if (dst->value.reg > 7)
        return fail(is_sub ? "SUB needs a data register (D0-D7) destination (SUBA for address registers)"
                           : "ADD needs a data register (D0-D7) destination (ADDA for address registers)");
    if (size == SIZE_UNSPEC)
        size = DEFAULT_OPSIZE;
    if (src->type == OPERAND_IMMEDIATE)
    {
        if (!imm_fits(src->value.imm, size))
            return fail("immediate value doesn't fit the operation size");
    }
    else if (src->type == OPERAND_REGISTER)
    {
        if (size == SIZE_B && src->value.reg >= 8)
            return fail(is_sub ? "byte-sized SUB can't use an address register as the source"
                               : "byte-sized ADD can't use an address register as the source");
    }
    else if (!operand_is_memory(src->type))
    {
        return false;
    }
    unsigned reg = (unsigned)dst->value.reg;
    if (!arm_load_source(out, src, size, 1, 2))
        return false;
    arm_load_vreg(out, 0, reg);
    if (!arm_write_sized_result(out, 0, 1, 2, is_sub ? 2 : 4, size))
        return false;
    arm_store_vreg(out, 0, reg);
    return true;
}

// CMP / CMPA / CMPI: compute dst - src, keep only the flags (68K form: C is
// the borrow, so ARM's carry is inverted). CMP #imm,Dn is CMPI and CMP src,An
// is CMPA, as on the x86 target. CMPA.W sign-extends its source.
static bool arm_emit_cmp(const Operand *operands, OpSize size, CmpKind kind,
                         OutputBuffer *out)
{
    const Operand *src = &operands[0], *dst = &operands[1];
    if (operand_is_memory(dst->type))
    {
        // CMPI #imm,<mem>: compare the memory value with the immediate, store nothing
        if (src->type != OPERAND_IMMEDIATE) // (CMP #imm,<ea> is CMPI)
            return fail("CMP can't compare into memory (use CMPI #imm,<ea>, or CMP <ea>,Dn)");
        if (size == SIZE_UNSPEC)
            size = DEFAULT_OPSIZE;
        if (!imm_fits(src->value.imm, size))
            return fail("immediate value doesn't fit the operation size");
        arm_load_literal(out, 1, (uint32_t)src->value.imm);
        arm_mem_begin(out, dst, 4, size);
        arm_mem_transfer(out, true, 0, 4, size);
        arm_mem_finish(out, dst, 4, size);
        if (size == SIZE_L)
        {
            arm_write_word(out, arm_dp_reg_word(10, true, 0, 0, 1)); // cmp r0,r1
        }
        else
        {
            unsigned shift = size == SIZE_B ? 24 : 16;
            arm_mov_shift(out, 2, 0, false, shift);
            arm_mov_shift(out, 3, 1, false, shift);
            arm_write_word(out, arm_dp_reg_word(10, true, 0, 2, 3)); // cmp r2,r3
        }
        return arm_invert_carry_flag(out);
    }
    if (dst->type != OPERAND_REGISTER)
        return false;
    bool addr_cmp = dst->value.reg >= 8;
    if (dst->value.reg >= 16)
        return false;
    if (kind == CMP_IMM && addr_cmp)
        return fail("CMPI needs a data register (D0-D7) destination");
    if (kind == CMP_ADDR && !addr_cmp)
        return fail("CMPA needs an address register destination (use CMP for data registers)");
    if (size == SIZE_UNSPEC)
        size = DEFAULT_OPSIZE;
    if (addr_cmp && size == SIZE_B)
        return fail("comparing with an address register can't be byte-sized (CMPA has no .b)");
    if (src->type == OPERAND_IMMEDIATE)
    {
        if (!imm_fits(src->value.imm, size))
            return fail("immediate value doesn't fit the operation size");
    }
    else if (src->type == OPERAND_REGISTER)
    {
        if (size == SIZE_B && src->value.reg >= 8)
            return fail("byte-sized CMP can't use an address register as the source");
    }
    else if (!operand_is_memory(src->type))
    {
        return false;
    }
    if (!arm_load_source(out, src, size, 1, 2))
        return false;
    arm_load_vreg(out, 0, (unsigned)dst->value.reg);
    if (addr_cmp)
    {
        if (size == SIZE_W)
            arm_sign_extend_word(out, 1, 1);
        arm_write_word(out, arm_dp_reg_word(10, true, 0, 0, 1)); // cmp r0,r1
    }
    else if (size == SIZE_L)
    {
        arm_write_word(out, arm_dp_reg_word(10, true, 0, 0, 1));
    }
    else
    {
        unsigned shift = size == SIZE_B ? 24 : 16;
        arm_mov_shift(out, 2, 0, false, shift);                  // compare the top byte/word
        arm_mov_shift(out, 3, 1, false, shift);                  // so N,Z,C,V come out right
        arm_write_word(out, arm_dp_reg_word(10, true, 0, 2, 3)); // cmp r2,r3
    }
    return arm_invert_carry_flag(out);
}

// CMPM (Ay)+,(Ax)+: compare the memory at Ax with the memory at Ay (Ax - Ay), then both pointers
// move on by the operand size; the source is fetched first (Ay == Ax works as on the 68K).
static bool arm_emit_cmpm(const Operand *operands, OpSize size, OutputBuffer *out)
{
    const Operand *src = &operands[0], *dst = &operands[1];
    if (src->type != OPERAND_POSTINC || dst->type != OPERAND_POSTINC)
        return false;
    if (size == SIZE_UNSPEC)
        size = DEFAULT_OPSIZE;
    arm_mem_begin(out, src, 2, size);
    arm_mem_transfer(out, true, 1, 2, size);
    arm_mem_finish(out, src, 2, size);
    arm_mem_begin(out, dst, 2, size);
    arm_mem_transfer(out, true, 0, 2, size);
    arm_mem_finish(out, dst, 2, size);
    if (size == SIZE_L)
    {
        arm_write_word(out, arm_dp_reg_word(10, true, 0, 0, 1)); // cmp r0,r1
    }
    else
    {
        unsigned shift = size == SIZE_B ? 24 : 16;
        arm_mov_shift(out, 2, 0, false, shift);
        arm_mov_shift(out, 3, 1, false, shift);
        arm_write_word(out, arm_dp_reg_word(10, true, 0, 2, 3)); // cmp r2,r3
    }
    return arm_invert_carry_flag(out);
}

// ADDA / SUBA <ea>,An: An = An +/- source (a .w source is sign-extended), no flags change.
static bool arm_emit_adda(const Operand *operands, OpSize size, bool is_sub, OutputBuffer *out)
{
    const Operand *src = &operands[0], *dst = &operands[1];
    if (dst->type != OPERAND_REGISTER || dst->value.reg < 8 || dst->value.reg >= 16)
        return fail(is_sub ? "SUBA needs an address register destination (use SUB for data registers)"
                           : "ADDA needs an address register destination (use ADD for data registers)");
    if (size == SIZE_UNSPEC)
        size = DEFAULT_OPSIZE;
    if (size == SIZE_B)
        return fail("ADDA/SUBA have no byte size");
    if (src->type == OPERAND_IMMEDIATE && !imm_fits(src->value.imm, size))
        return fail("immediate value doesn't fit the operation size");
    if (!arm_load_source(out, src, size, 1, 2))
        return false;
    if (size == SIZE_W)
        arm_sign_extend_word(out, 1, 1);
    arm_load_vreg(out, 0, (unsigned)dst->value.reg);
    arm_write_word(out, arm_dp_reg_word(is_sub ? 2 : 4, false, 0, 0, 1)); // add/sub r0,r0,r1 (no S)
    arm_store_vreg(out, 0, (unsigned)dst->value.reg);
    return true;
}

static bool arm_emit_lea(const Operand *operands, OutputBuffer *out)
{
    if ((operands[0].type == OPERAND_IND || operands[0].type == OPERAND_DISP) &&
        operands[1].type == OPERAND_REGISTER && operands[1].value.reg >= 8)
    {
        arm_pointer_load(out, &operands[0], 0); // r0 = An (+ d)
        arm_store_vreg(out, 0, (unsigned)operands[1].value.reg);
        return true;
    }
    if (operands[0].type != OPERAND_IMMEDIATE ||
        operands[1].type != OPERAND_REGISTER || operands[1].value.reg < 8)
        return fail("LEA requires a label and an address register");
    arm_load_literal(out, 0, (uint32_t)operands[0].value.imm);
    arm_store_vreg(out, 0, (unsigned)operands[1].value.reg);
    return true;
}

static bool arm_emit_jump(const char *mnemonic, const Operand *operand,
                          OutputBuffer *out)
{
    bool call = strcmp(mnemonic, "JSR") == 0;
    if (operand->type == OPERAND_IMMEDIATE)
    {
        if (call)
            arm_write_word(out, 0xE92D4000u); // push {lr}
        int64_t delta = g_final_pass
                            ? (int64_t)(uint32_t)operand->value.imm -
                                  (int64_t)(g_pc + (call ? 12 : 8))
                            : 0;
        if ((delta & 3) != 0 || delta < -33554432 || delta > 33554428)
            return fail("ARM branch target is outside the encodable range");
        uint32_t imm24 = (uint32_t)(delta >> 2) & 0x00FFFFFFu;
        arm_write_word(out, (call ? 0xEB000000u : 0xEA000000u) | imm24);
        if (call)
            arm_write_word(out, 0xE8BD4000u); // pop {lr}
        return true;
    }
    if (operand->type != OPERAND_IND)
        return fail("ARM JMP/JSR support labels and (An) indirect targets");
    arm_load_vreg(out, 0, (unsigned)operand->value.reg);
    if (call)
    {
        arm_write_word(out, 0xE92D4000u); // push {lr}
        arm_write_word(out, 0xE12FFF30u); // blx r0
        arm_write_word(out, 0xE8BD4000u); // pop {lr}
    }
    else
    {
        arm_write_word(out, 0xE1A0F000u); // mov pc,r0
    }
    return true;
}

// DBRA/DBF: the loop-only form. prefix_bytes is the length of any code a DBcc puts in
// front of it (the condition test), which the branch distance has to count.
#define ARM_DBRA_BYTES 80u
static bool arm_dbra_body(const Operand *operands, OutputBuffer *out, uint32_t prefix_bytes)
{
    size_t start = out->size;
    unsigned reg = (unsigned)operands[0].value.reg;
    if (operands[0].type != OPERAND_REGISTER || reg >= 8 ||
        operands[1].type != OPERAND_IMMEDIATE)
        return fail("DBRA requires a data register and a label");
    arm_load_vreg(out, 0, reg);
    arm_write_word(out, 0xE10F3000u); // mrs r3,cpsr
    arm_write_word(out, 0xE1A01820u); // mov r1,r0,lsr #16
    arm_write_word(out, 0xE2400001u); // sub r0,r0,#1
    arm_write_word(out, 0xE1A00800u); // mov r0,r0,lsl #16
    arm_write_word(out, 0xE1A00820u); // mov r0,r0,lsr #16
    arm_write_word(out, 0xE1800801u); // orr r0,r0,r1,lsl #16
    arm_store_vreg(out, 0, reg);
    arm_write_word(out, 0xE1A02800u); // mov r2,r0,lsl #16
    if (!arm_dp_imm(out, 11, true, 0, 2, 0x10000u))
        return false;                 // cmn r2,#0x10000
    arm_write_word(out, 0x0A000001u); // beq over restore+branch
    arm_write_word(out, 0xE128F003u); // msr cpsr_f,r3
    int64_t delta = g_final_pass
                        ? (int64_t)(uint32_t)operands[1].value.imm -
                              (int64_t)(g_pc + prefix_bytes + (uint32_t)(out->size - start) + 8)
                        : 0;
    if ((delta & 3) != 0 || delta < -33554432 || delta > 33554428)
        return fail("ARM DBRA target is outside the encodable range");
    arm_write_word(out, 0xEA000000u |
                            ((uint32_t)(delta >> 2) & 0x00FFFFFFu));
    arm_write_word(out, 0xE128F003u); // restore original flags
    if (out->size - start != ARM_DBRA_BYTES)
        return fail("internal ARM error: DBRA sequence length changed");
    return true;
}


// MULU/MULS/DIVU/DIVS (.w): fixed ARM sequences, assembled with GNU as
// (ARMv6, no hardware divide so they also run on ARM11 cores) and kept as
// words. The sequence expects the 16-bit source (register or immediate) in
// r1 and Dn in r0; the word at *_ADDR_WORD is the register-block address of
// Dn, patched in below. They use r0-r5, r7 and r12.
//   MULU/MULS: 16x16 -> 32 multiply; N,Z from the result, V=C=0.
//   DIVU/DIVS: 32/16 -> 16r:16q by shift-and-subtract; N,Z from the
//     quotient, V=C=0. If the quotient doesn't fit 16 bits (unsigned >
//     $FFFF, signed outside -32768..32767) Dn is left alone and the flags
//     become N=1 Z=0 V=1 C=0 -- exactly what the x86 target produces.
//     Division by zero raises SIGFPE (kill(getpid(), SIGFPE)), like x86 does.
static const uint32_t arm_mulu_code[] = {
    0xE1A00800, 0xE1A00820, 0xE1A01801, 0xE1A01821,
    0xE0020190, 0xE1B0C002, 0xE10FC000, 0xE3CCC203,
    0xE128F00C, 0xE59FC004, 0xE58C2000, 0xEA000000,
    0xDEADBEEF};
#define ARM_MULU_ADDR_WORD 12

static const uint32_t arm_muls_code[] = {
    0xE1A00800, 0xE1A00840, 0xE1A01801, 0xE1A01841,
    0xE0020190, 0xE1B0C002, 0xE10FC000, 0xE3CCC203,
    0xE128F00C, 0xE59FC004, 0xE58C2000, 0xEA000000,
    0xDEADBEEF};
#define ARM_MULS_ADDR_WORD 12

static const uint32_t arm_divu_code[] = {
    0xE1A01801, 0xE1A01821, 0xE3510000, 0x1A000004,
    0xE3A07014, 0xEF000000, 0xE3A01008, 0xE3A07025,
    0xEF000000, 0xE3A02000, 0xE3A03020, 0xE0900000,
    0xE0A22002, 0xE1520001, 0x20422001, 0x23800001,
    0xE2533001, 0x1AFFFFF8, 0xE1B03820, 0x1A00000A,
    0xE1A03802, 0xE1833000, 0xE59FC004, 0xE58C3000,
    0xEA000000, 0xDEADBEEF, 0xE1B0C800, 0xE10FC000,
    0xE3CCC203, 0xE128F00C, 0xEA000003, 0xE10FC000,
    0xE3CCC20F, 0xE38CC209, 0xE128F00C};
#define ARM_DIVU_ADDR_WORD 25

static const uint32_t arm_divs_code[] = {
    0xE1A01801, 0xE1A01841, 0xE3510000, 0x1A000004,
    0xE3A07014, 0xEF000000, 0xE3A01008, 0xE3A07025,
    0xEF000000, 0xE1A04FC0, 0xE1A0CFC1, 0xE02C5004,
    0xE021100C, 0xE041100C, 0xE0200004, 0xE0400004,
    0xE3A02000, 0xE3A03020, 0xE0900000, 0xE0A22002,
    0xE1520001, 0x20422001, 0x23800001, 0xE2533001,
    0x1AFFFFF8, 0xE2053001, 0xE2833C7F, 0xE28330FF,
    0xE1500003, 0x8A00000F, 0xE0200005, 0xE0400005,
    0xE0222004, 0xE0422004, 0xE1A03802, 0xE1A0C800,
    0xE183382C, 0xE59FC004, 0xE58C3000, 0xEA000000,
    0xDEADBEEF, 0xE1B0C800, 0xE10FC000, 0xE3CCC203,
    0xE128F00C, 0xEA000003, 0xE10FC000, 0xE3CCC20F,
    0xE38CC209, 0xE128F00C};
#define ARM_DIVS_ADDR_WORD 40

static bool arm_emit_muldiv(const char *m, const Operand *operands,
                            OpSize size, OutputBuffer *out)
{
    const Operand *src = &operands[0], *dst = &operands[1];
    if (dst->type != OPERAND_REGISTER || dst->value.reg > 7)
        return fail("MULU/MULS/DIVU/DIVS need a data register (D0-D7) destination");
    if (size != SIZE_UNSPEC && size != SIZE_W)
        return fail("MULU/MULS/DIVU/DIVS only exist as .w");
    if (src->type == OPERAND_IMMEDIATE)
    {
        if (!imm_fits(src->value.imm, SIZE_W))
            return fail("immediate value doesn't fit the operation size");
    }
    else if (src->type == OPERAND_REGISTER)
    {
        if (src->value.reg >= 8)
            return fail("MULU/MULS/DIVU/DIVS can't take an address register as the source");
    }
    else if (!operand_is_memory(src->type))
    {
        return false;
    }
    const uint32_t *code;
    size_t count;
    size_t addr_word;
    if (strcmp(m, "MULU") == 0)
    {
        code = arm_mulu_code;
        count = sizeof arm_mulu_code / 4;
        addr_word = ARM_MULU_ADDR_WORD;
    }
    else if (strcmp(m, "MULS") == 0)
    {
        code = arm_muls_code;
        count = sizeof arm_muls_code / 4;
        addr_word = ARM_MULS_ADDR_WORD;
    }
    else if (strcmp(m, "DIVU") == 0)
    {
        code = arm_divu_code;
        count = sizeof arm_divu_code / 4;
        addr_word = ARM_DIVU_ADDR_WORD;
    }
    else
    {
        code = arm_divs_code;
        count = sizeof arm_divs_code / 4;
        addr_word = ARM_DIVS_ADDR_WORD;
    }
    unsigned reg = (unsigned)dst->value.reg;
    if (!arm_load_source(out, src, SIZE_W, 1, 2))
        return false;
    arm_load_vreg(out, 0, reg);
    for (size_t i = 0; i < count; i++)
        arm_write_word(out, i == addr_word ? codegen_regfile_base() + 4u * reg : code[i]);
    return true;
}

// Bcc. The CPSR holds the 68K flags (see arm_emit_cmp), so most conditions
// are the ARM condition of the same name; only HI and LS (which on the 68K
// test the borrow-style C) need a second instruction.
static const struct
{
    const char *mnemonic;
    uint32_t cond;
} k_arm_bcc[] = {
    {"BCC", 0x3},
    {"BHS", 0x3},
    {"BCS", 0x2},
    {"BLO", 0x2},
    {"BNE", 0x1},
    {"BEQ", 0x0},
    {"BVC", 0x7},
    {"BVS", 0x6},
    {"BPL", 0x5},
    {"BMI", 0x4},
    {"BGE", 0xA},
    {"BLT", 0xB},
    {"BGT", 0xC},
    {"BLE", 0xD},
};

// TRAP #0 -> call the target's service dispatcher (core.c). The dispatcher
// preserves every register except D0 and sets N/Z from D0 (C and V cleared),
// so the caller sees the 68K convention described in core.c. Only vector 0
// exists; the other vectors are left free for later.
//
//   x86  E8 cd       call rel32; CALL pushes the return address and the
//                    dispatcher ends with RET (the stack protocol of BSR).
//   ARM  push {lr}   the 68K registers live in the register block, which the
//        ldr r12,=block   dispatcher finds through r12 (every other ARM
//        bl dispatcher    instruction loads r12 itself, so nothing else holds
//        pop {lr}         it); lr is saved around the BL like JSR does. 24 bytes.
static bool emit_trap(const Operand *operands, OutputBuffer *out)
{
    if (operands[0].type != OPERAND_IMMEDIATE)
        return fail("TRAP needs a vector number, e.g. TRAP #0");
    if (operands[0].value.imm != 0)
        return fail("only TRAP #0 is implemented (the mini-asm services)");
    const char *arch = opcodes_active_arch_name();
    bool arm = arch && strcmp(arch, "arm") == 0;
    if (!arch || (!arm && strcmp(arch, "x86") != 0) || (g_final_pass && g_dispatcher == 0))
        return fail("TRAP is not supported on this target yet");

    if (arm)
    {
        arm_write_word(out, 0xE92D4000u);                  // push {lr}
        arm_load_literal(out, 12, codegen_regfile_base()); // ldr r12,=block (3 words)
        int64_t delta = g_final_pass
                            ? (int64_t)g_dispatcher - (int64_t)(g_pc + 16 + 8)
                            : 0; // the BL is word 4
        if ((delta & 3) != 0 || delta < -33554432 || delta > 33554428)
            return fail("ARM branch target is outside the encodable range");
        arm_write_word(out, 0xEB000000u | ((uint32_t)(delta >> 2) & 0x00FFFFFFu)); // bl dispatcher
        arm_write_word(out, 0xE8BD4000u);                                          // pop {lr}
        return true;
    }

    int32_t rel = 0; // pass 1 only reserves space
    if (g_final_pass)
        rel = (int32_t)(g_dispatcher - (g_pc + 5));
    buffer_write(out, 0xE8);
    write_le(out, (uint32_t)rel, 4);
    return true;
}

static bool arm_is_bcc(const char *m)
{
    if (strcmp(m, "BHI") == 0 || strcmp(m, "BLS") == 0)
        return true;
    for (size_t i = 0; i < sizeof k_arm_bcc / sizeof k_arm_bcc[0]; i++)
        if (strcmp(m, k_arm_bcc[i].mnemonic) == 0)
            return true;
    return false;
}

// Emits "b<cond> target" as the instruction at address g_pc + offset.
static bool arm_branch_at(OutputBuffer *out, uint32_t cond, uint32_t offset,
                          uint32_t target)
{
    int64_t delta = g_final_pass
                        ? (int64_t)target - (int64_t)(g_pc + offset + 8)
                        : 0;
    if ((delta & 3) != 0 || delta < -33554432 || delta > 33554428)
        return fail("ARM branch target is outside the encodable range");
    arm_write_word(out, (cond << 28) | 0x0A000000u |
                            ((uint32_t)(delta >> 2) & 0x00FFFFFFu));
    return true;
}

static bool arm_emit_bcc(const char *m, const Operand *operand, OutputBuffer *out)
{
    if (operand->type != OPERAND_IMMEDIATE)
        return fail("branch target must be a label");
    uint32_t target = (uint32_t)operand->value.imm;
    if (strcmp(m, "BHI") == 0)
    {                                              // C=0 and Z=0: skip when Z=1, then bcc
        arm_write_word(out, 0x0A000000u);          // beq +4 (skip next)
        return arm_branch_at(out, 0x3, 4, target); // bcc target
    }
    if (strcmp(m, "BLS") == 0)
    {                                                // C=1 or Z=1
        return arm_branch_at(out, 0x0, 0, target) && // beq target
               arm_branch_at(out, 0x2, 4, target);   // bcs target
    }
    for (size_t i = 0; i < sizeof k_arm_bcc / sizeof k_arm_bcc[0]; i++)
        if (strcmp(m, k_arm_bcc[i].mnemonic) == 0)
            return arm_branch_at(out, k_arm_bcc[i].cond, 0, target);
    return false;
}


// ---- ARM: Scc / DBcc / EXG / PEA -------------------------------------------------
static void arm_mov_small(OutputBuffer *out, unsigned rd, unsigned value);
static void arm_cond_mov_small(OutputBuffer *out, unsigned cond, unsigned rd, unsigned value);
// The CPSR holds the 68K flags (see arm_emit_cmp), so conditional MOVs (no S bit)
// evaluate a 68K condition without disturbing them; HI and LS need two of them.

// r<rd> = 0xFF if the 68K condition `suffix` holds, else 0; flags unchanged.
static bool arm_scc_value(OutputBuffer *out, const char *suffix, unsigned rd)
{
    if (strcmp(suffix, "T") == 0)
    {
        arm_mov_small(out, rd, 0xFF);
        return true;
    }
    arm_mov_small(out, rd, 0);
    if (strcmp(suffix, "F") == 0)
        return true;
    if (strcmp(suffix, "HI") == 0)
    { // C=0 and Z=0
        arm_cond_mov_small(out, 0x3, rd, 0xFF); // movcc
        arm_cond_mov_small(out, 0x0, rd, 0);    // moveq
        return true;
    }
    if (strcmp(suffix, "LS") == 0)
    { // C=1 or Z=1
        arm_cond_mov_small(out, 0x2, rd, 0xFF); // movcs
        arm_cond_mov_small(out, 0x0, rd, 0xFF); // moveq
        return true;
    }
    char name[8];
    if (strlen(suffix) < 2 || strlen(suffix) > 3)
        return false;
    snprintf(name, sizeof name, "B%s", suffix);
    for (size_t i = 0; i < sizeof k_arm_bcc / sizeof k_arm_bcc[0]; i++)
        if (strcmp(name, k_arm_bcc[i].mnemonic) == 0)
        {
            arm_cond_mov_small(out, k_arm_bcc[i].cond, rd, 0xFF);
            return true;
        }
    return false;
}

static bool arm_is_cond_suffix(const char *suffix, bool allow_ra)
{
    if (strcmp(suffix, "T") == 0 || strcmp(suffix, "F") == 0 ||
        strcmp(suffix, "HI") == 0 || strcmp(suffix, "LS") == 0 ||
        (allow_ra && strcmp(suffix, "RA") == 0))
        return true;
    char name[8];
    if (strlen(suffix) < 2 || strlen(suffix) > 3)
        return false;
    snprintf(name, sizeof name, "B%s", suffix);
    for (size_t i = 0; i < sizeof k_arm_bcc / sizeof k_arm_bcc[0]; i++)
        if (strcmp(name, k_arm_bcc[i].mnemonic) == 0)
            return true;
    return false;
}

static bool arm_emit_scc(const char *m, const Operand *operand, OpSize size, OutputBuffer *out)
{
    if (size != SIZE_UNSPEC && size != SIZE_B)
        return fail("Scc is byte-sized only");
    if (operand->type == OPERAND_REGISTER)
    {
        if (operand->value.reg >= 8)
            return fail("Scc needs a data register or memory destination");
        arm_load_vreg(out, 0, (unsigned)operand->value.reg);
        if (!arm_scc_value(out, m + 1, 1))
            return false;
        arm_merge_low(out, 0, 1, SIZE_B);
        arm_store_vreg(out, 0, (unsigned)operand->value.reg);
        return true;
    }
    if (!operand_is_memory(operand->type))
        return false;
    arm_mem_begin(out, operand, 1, SIZE_B);
    if (!arm_scc_value(out, m + 1, 0))
        return false;
    arm_mem_transfer(out, false, 0, 1, SIZE_B);
    arm_mem_finish(out, operand, 1, SIZE_B);
    return true;
}

// DBcc: when the condition holds, skip the whole DBRA sequence (Dn untouched, no branch).
// The test runs first, while the flags are still the program's.
static bool arm_emit_dbcc(const char *m, const Operand *operands, OutputBuffer *out)
{
    const char *suffix = m + 2;
    if (operands[0].type != OPERAND_REGISTER || operands[0].value.reg >= 8 ||
        operands[1].type != OPERAND_IMMEDIATE)
        return fail("DBcc requires a data register and a label");
    if (strcmp(suffix, "F") == 0 || strcmp(suffix, "RA") == 0)
        return arm_dbra_body(operands, out, 0);
    if (strcmp(suffix, "T") == 0)
    {
        arm_write_word(out, 0xE1A00000u); // nop: the condition always holds
        return true;
    }
    bool two = strcmp(suffix, "HI") == 0 || strcmp(suffix, "LS") == 0;
    uint32_t prefix = two ? 8u : 4u;
    uint32_t end = g_pc + prefix + ARM_DBRA_BYTES;
    if (strcmp(suffix, "HI") == 0)
    {                                    // C=0 and Z=0 -> done
        arm_write_word(out, 0x0A000000u); // beq +0 (skips the next word)
        if (!arm_branch_at(out, 0x3, 4, end)) // bcc done
            return false;
    }
    else if (strcmp(suffix, "LS") == 0)
    { // C=1 or Z=1 -> done
        if (!arm_branch_at(out, 0x0, 0, end) || !arm_branch_at(out, 0x2, 4, end))
            return false;
    }
    else
    {
        char name[8];
        snprintf(name, sizeof name, "B%s", suffix);
        uint32_t cond = 0xF;
        for (size_t i = 0; i < sizeof k_arm_bcc / sizeof k_arm_bcc[0]; i++)
            if (strcmp(name, k_arm_bcc[i].mnemonic) == 0)
                cond = k_arm_bcc[i].cond;
        if (cond == 0xF)
            return false;
        if (!arm_branch_at(out, cond, 0, end))
            return false;
    }
    return arm_dbra_body(operands, out, prefix);
}

// EXG: both registers sit in the register block, so load both and store them crossed.
static bool arm_emit_exg(const Operand *operands, OpSize size, OutputBuffer *out)
{
    if (operands[0].type != OPERAND_REGISTER || operands[1].type != OPERAND_REGISTER)
        return fail("EXG needs two registers");
    if (size != SIZE_UNSPEC && size != SIZE_L)
        return fail("EXG is long-sized only");
    unsigned a = (unsigned)operands[0].value.reg, b = (unsigned)operands[1].value.reg;
    arm_load_vreg(out, 0, a);
    arm_load_vreg(out, 1, b);
    arm_store_vreg(out, 0, b);
    arm_store_vreg(out, 1, a);
    return true;
}

// PEA: r0 = EA; A7 -= 4; store r0 big-endian at (A7). No flags change.
static bool arm_emit_pea(const Operand *operand, OpSize size, OutputBuffer *out)
{
    if (size != SIZE_UNSPEC && size != SIZE_L)
        return fail("PEA is long-sized only");
    if (operand->type == OPERAND_IMMEDIATE)
        arm_load_literal(out, 0, (uint32_t)operand->value.imm);
    else if (operand->type == OPERAND_IND || operand->type == OPERAND_DISP)
        arm_pointer_load(out, operand, 0);
    else
        return fail("PEA takes a label, (An) or d(An)");
    arm_load_vreg(out, 1, 15);
    arm_pointer_adjust(out, 1, -4);
    arm_store_vreg(out, 1, 15);
    arm_mem_transfer(out, false, 0, 1, SIZE_L);
    return true;
}


// LINK / UNLK (ARM): same behaviour as the x86 versions above.
static bool arm_link_unlk_reg(const Operand *o, const char *what)
{
    if (o->type != OPERAND_REGISTER || o->value.reg < 8 || o->value.reg > 14)
        return fail(o->type == OPERAND_REGISTER && o->value.reg == 15
                        ? "LINK/UNLK with A7 isn't supported"
                        : what);
    return true;
}

static bool arm_emit_link(const Operand *operands, OpSize size, OutputBuffer *out)
{
    if (size != SIZE_UNSPEC && size != SIZE_W)
        return fail("LINK is word-sized only");
    if (!arm_link_unlk_reg(&operands[0], "LINK needs an address register and a displacement, e.g. LINK A6,#-8"))
        return false;
    if (operands[1].type != OPERAND_IMMEDIATE)
        return fail("LINK needs an address register and a displacement, e.g. LINK A6,#-8");
    int32_t d = operands[1].value.imm;
    if (d < -32768 || d > 32767)
        return fail("LINK displacement must fit in 16 bits");
    unsigned an = (unsigned)operands[0].value.reg;
    arm_load_vreg(out, 0, 15);
    arm_pointer_adjust(out, 0, -4);                 // r0 = A7 - 4
    arm_load_vreg(out, 1, an);
    arm_mem_transfer(out, false, 1, 0, SIZE_L);     // [r0] = An (big-endian)
    arm_store_vreg(out, 0, an);                     // An = A7
    arm_pointer_add_disp(out, 0, d, true);          // r0 += d (always the same length)
    arm_store_vreg(out, 0, 15);
    return true;
}

static bool arm_emit_unlk(const Operand *operand, OutputBuffer *out)
{
    if (!arm_link_unlk_reg(operand, "UNLK needs an address register, e.g. UNLK A6"))
        return false;
    unsigned an = (unsigned)operand->value.reg;
    arm_load_vreg(out, 0, an);
    arm_mem_transfer(out, true, 1, 0, SIZE_L);      // r1 = long at (An)
    arm_pointer_adjust(out, 0, 4);
    arm_store_vreg(out, 0, 15);                     // A7 = An + 4
    arm_store_vreg(out, 1, an);                     // An = old frame pointer
    return true;
}


// MOVEM (ARM): r0 walks the block, r1 carries each value, r2 keeps the start for -(An).
static bool arm_emit_movem(const Operand *operands, OpSize size, OutputBuffer *out)
{
    MovemArgs a;
    if (!movem_parse(operands, size, &a))
        return false;
    if (size == SIZE_UNSPEC)
        size = DEFAULT_OPSIZE;
    if (size == SIZE_B)
        return fail("MOVEM is .w or .l only");
    int sz = size == SIZE_W ? 2 : 4;
    unsigned base = (unsigned)a.mem->value.reg;
    arm_pointer_load(out, a.mem, 0); // r0 = An (+ d)
    if (a.mem->type == OPERAND_PREDEC)
    {
        arm_pointer_adjust(out, 0, -a.count * sz);
        arm_write_word(out, arm_dp_reg_word(13, false, 2, 0, 0)); // mov r2,r0
    }
    for (unsigned r = 0; r < 16; r++)
    {
        if (!(a.mask & (1u << r)))
            continue;
        if (a.to_memory)
        {
            arm_load_vreg(out, 1, r);
            arm_mem_transfer(out, false, 1, 0, size);
        }
        else
        {
            arm_mem_transfer(out, true, 1, 0, size);
            if (size == SIZE_W)
                arm_sign_extend_word(out, 1, 1);
            arm_store_vreg(out, 1, r);
        }
        arm_pointer_adjust(out, 0, sz);
    }
    if (a.mem->type == OPERAND_PREDEC)
        arm_store_vreg(out, 2, base);
    else if (a.mem->type == OPERAND_POSTINC)
        arm_store_vreg(out, 0, base);
    return true;
}

// ---- ARM: bit manipulation (same instructions and flag rules as the x86 code)
// The CPSR holds the 68K flags (N Z V C; see arm_emit_cmp). Registers r0-r7
// and r12 are scratch (the 68K registers live in the register block).
enum
{
    ARM_LSL = 0,
    ARM_LSR = 1,
    ARM_ASR = 2,
    ARM_ROR = 3
};

// op rd, rn, rm, <type> #amount  (data-processing, register operand with an
// immediate shift; opcode as in arm_dp_reg_word)
static void arm_dp_shifted(OutputBuffer *out, unsigned opcode, bool set_flags,
                           unsigned rd, unsigned rn, unsigned rm,
                           unsigned type, unsigned amount)
{
    arm_write_word(out, arm_dp_reg_word(opcode, set_flags, rd, rn, rm) |
                            (amount << 7) | (type << 5));
}

// mov{s} rd, rm, <type> rs   (shift amount in a register, taken from its low byte)
static void arm_shift_reg(OutputBuffer *out, unsigned type, bool set_flags,
                          unsigned rd, unsigned rm, unsigned rs)
{
    arm_write_word(out, 0xE1A00010u | (set_flags ? 1u << 20 : 0) | (rd << 12) |
                            (rs << 8) | (type << 5) | rm);
}

static void arm_mov_small(OutputBuffer *out, unsigned rd, unsigned value)
{
    arm_dp_imm(out, 13, false, rd, 0, value);
}

// mov<cond> rd,#value
static void arm_cond_mov_small(OutputBuffer *out, unsigned cond, unsigned rd, unsigned value)
{
    arm_write_word(out, (cond << 28) | 0x03A00000u | (rd << 12) | value);
}

// N,Z from the low bits of `res` at `size`; C from the 0/1 value in `creg`;
// V from the 0/1 value in `vreg` (or cleared when vreg < 0).
static bool arm_flags_from(OutputBuffer *out, unsigned res, OpSize size,
                           unsigned creg, int vreg)
{
    arm_test_value(out, res, size);
    arm_write_word(out, 0xE10FC000u); // mrs r12,cpsr
    if (!arm_dp_imm(out, 14, false, 12, 12, 0x30000000u))
        return false;                                          // bic C,V
    arm_dp_shifted(out, 12, false, 12, 12, creg, ARM_LSL, 29); // orr r12,r12,creg,lsl #29
    if (vreg >= 0)
        arm_dp_shifted(out, 12, false, 12, 12, (unsigned)vreg, ARM_LSL, 28);
    arm_write_word(out, 0xE128F00Cu); // msr cpsr_f,r12
    return true;
}

// Destination of a one-operand instruction as r0 (the plain, zero-extended
// value for memory; the whole register for Dn). Returns false if `o` isn't
// something these instructions accept.
static bool arm_unary_begin(OutputBuffer *out, const Operand *o, OpSize size,
                            const char *what, unsigned base)
{
    if (o->type == OPERAND_REGISTER)
    {
        if (o->value.reg >= 8)
            return fail(what);
        arm_load_vreg(out, 0, (unsigned)o->value.reg);
        return true;
    }
    if (!operand_is_memory(o->type))
        return false;
    arm_mem_begin(out, o, base, size);
    arm_mem_transfer(out, true, 0, base, size);
    return true;
}

// Writes r0 (Dn: .b/.w only replace the low part, done by the caller) back.
static void arm_unary_end(OutputBuffer *out, const Operand *o, OpSize size, unsigned base)
{
    if (o->type == OPERAND_REGISTER)
    {
        arm_store_vreg(out, 0, (unsigned)o->value.reg);
    }
    else
    {
        arm_mem_transfer(out, false, 0, base, size);
        arm_mem_finish(out, o, base, size);
    }
}

// NOT / NEG
static bool arm_emit_notneg(const char *m, const Operand *o, OpSize size, OutputBuffer *out)
{
    bool is_neg = strcmp(m, "NEG") == 0;
    if (size == SIZE_UNSPEC)
        size = DEFAULT_OPSIZE;
    if (!arm_unary_begin(out, o, size, "NOT/NEG need a data register or memory operand", 4))
        return false;
    unsigned shift = size == SIZE_B ? 24 : size == SIZE_W ? 16
                                                          : 0;
    if (!is_neg)
    {
        arm_write_word(out, arm_dp_reg_word(15, false, 1, 0, 0)); // mvn r1,r0
        if (size != SIZE_L)
            arm_merge_low(out, 0, 1, size);
        else
            arm_write_word(out, arm_dp_reg_word(13, false, 0, 0, 1)); // mov r0,r1
        arm_test_value(out, 1, size);
        if (!arm_clear_cv_flags(out))
            return false;
    }
    else
    {
        // 0 - value on the value shifted to the top of the register, so the
        // 32-bit N,Z,V are those of the sized operation; ARM's carry is the
        // inverse of the 68K's borrow.
        if (shift)
            arm_mov_shift(out, 1, 0, false, shift);
        else
            arm_write_word(out, arm_dp_reg_word(13, false, 1, 0, 0));
        if (!arm_dp_imm(out, 3, true, 2, 1, 0))
            return false; // rsbs r2,r1,#0
        if (!arm_invert_carry_flag(out))
            return false;
        if (shift)
        {
            arm_mov_shift(out, 3, 2, true, shift); // plain result
            arm_merge_low(out, 0, 3, size);
        }
        else
        {
            arm_write_word(out, arm_dp_reg_word(13, false, 0, 0, 2));
        }
    }
    arm_unary_end(out, o, size, 4);
    return true;
}

// TAS.B: N/Z describe the original byte; then set bit 7 without changing flags.
static bool arm_emit_tas(const Operand *o, OpSize size, OutputBuffer *out)
{
    if (size != SIZE_UNSPEC && size != SIZE_B)
        return fail("TAS is byte-sized (.b)");
    if (!arm_unary_begin(out, o, SIZE_B,
                         "TAS needs a data register or memory operand", 4))
        return false;
    arm_test_value(out, 0, SIZE_B);
    if (!arm_clear_cv_flags(out))
        return false;
    if (!arm_dp_imm(out, 12, false, 0, 0, 0x80))
        return false; // orr r0,r0,#0x80
    arm_unary_end(out, o, SIZE_B, 4);
    return true;
}

static bool arm_emit_swap(const Operand *o, OutputBuffer *out)
{
    if (o->type != OPERAND_REGISTER || o->value.reg >= 8)
        return fail("SWAP needs a data register");
    arm_load_vreg(out, 0, (unsigned)o->value.reg);
    arm_dp_shifted(out, 13, false, 1, 0, 0, ARM_ROR, 16); // mov r1,r0,ror #16
    arm_test_value(out, 1, SIZE_L);
    if (!arm_clear_cv_flags(out))
        return false;
    arm_store_vreg(out, 1, (unsigned)o->value.reg);
    return true;
}

static bool arm_emit_ext(const Operand *o, OpSize size, OutputBuffer *out)
{
    if (o->type != OPERAND_REGISTER || o->value.reg >= 8)
        return fail("EXT needs a data register");
    if (size == SIZE_UNSPEC)
        size = SIZE_W;
    unsigned reg = (unsigned)o->value.reg;
    arm_load_vreg(out, 0, reg);
    if (size == SIZE_W)
    {
        arm_mov_shift(out, 2, 0, false, 24);
        arm_asr(out, 2, 2, 24); // sign-extended byte
        arm_merge_low(out, 0, 2, SIZE_W);
        arm_test_value(out, 2, SIZE_W);
    }
    else
    {
        arm_sign_extend_word(out, 0, 0);
        arm_test_value(out, 0, SIZE_L);
    }
    if (!arm_clear_cv_flags(out))
        return false;
    arm_store_vreg(out, 0, reg);
    return true;
}

// MOVEP accesses the bytes of a word/long at successive even offsets.
static bool arm_emit_movep(const Operand *ops, OpSize size, OutputBuffer *out)
{
    const Operand *a = &ops[0], *b = &ops[1];
    const Operand *mem = operand_is_memory(a->type) ? a : b;
    const Operand *reg = mem == a ? b : a;
    bool load = mem == a;

    if (mem->type != OPERAND_DISP || reg->type != OPERAND_REGISTER ||
        reg->value.reg < 0 || reg->value.reg >= 8)
        return fail("MOVEP requires Dn and d16(An) operands");
    if (size == SIZE_UNSPEC)
        size = DEFAULT_OPSIZE;
    if (size != SIZE_W && size != SIZE_L)
        return fail("MOVEP is word- or long-sized (.w/.l)");

    unsigned count = size == SIZE_W ? 2 : 4;
    arm_mem_begin(out, mem, 4, SIZE_B);
    if (load)
    {
        arm_mov_small(out, 0, 0); // assembled value
        for (unsigned i = 0; i < count; i++)
        {
            arm_mem_transfer(out, true, 1, 4, SIZE_B);
            if (i)
                arm_mov_shift(out, 0, 0, false, 8); // lsl r0,r0,#8
            arm_write_word(out, arm_dp_reg_word(12, false, 0, 0, 1)); // orr r0,r0,r1
            if (i + 1 < count)
                arm_pointer_adjust(out, 4, 2);
        }
        if (size == SIZE_W)
        {
            arm_load_vreg(out, 2, (unsigned)reg->value.reg);
            arm_mov_shift(out, 2, 2, true, 16); // retain old upper word
            arm_mov_shift(out, 2, 2, false, 16);
            arm_write_word(out, arm_dp_reg_word(12, false, 0, 0, 2));
        }
        arm_store_vreg(out, 0, (unsigned)reg->value.reg);
    }
    else
    {
        arm_load_vreg(out, 0, (unsigned)reg->value.reg);
        if (size == SIZE_W)
            arm_mov_shift(out, 0, 0, false, 16); // move low word to the high half
        for (unsigned i = 0; i < count; i++)
        {
            arm_mov_shift(out, 1, 0, true, 24); // top byte
            arm_mem_transfer(out, false, 1, 4, SIZE_B);
            if (i + 1 < count)
            {
                arm_mov_shift(out, 0, 0, false, 8);
                arm_pointer_adjust(out, 4, 2);
            }
        }
    }
    return true;
}

// BTST/BSET/BCLR/BCHG: Z := (bit was 0); the other flags stay as they were.
static bool arm_emit_bitop(const char *m, const Operand *operands, OpSize size,
                           OutputBuffer *out)
{
    const Operand *src = &operands[0], *dst = &operands[1];
    bool by_reg = src->type == OPERAND_REGISTER;
    if (by_reg && src->value.reg >= 8)
        return fail("the bit number must be an immediate or a data register");
    if (!by_reg && (src->value.imm < 0 || src->value.imm > 255))
        return fail("the bit number must be in the range 0..255");
    bool mem = operand_is_memory(dst->type);
    if (dst->type == OPERAND_REGISTER)
    {
        if (dst->value.reg >= 8)
            return fail("BTST/BSET/BCLR/BCHG need a data register or memory destination");
        if (size == SIZE_B)
            return fail("bit operations on a data register are long-sized (.l)");
    }
    else if (!mem)
    {
        return false;
    }
    else if (size == SIZE_W || size == SIZE_L)
    {
        return fail("bit operations on memory are byte-sized (.b)");
    }
    unsigned mask_bits = mem ? 7 : 31;
    if (by_reg)
    {
        arm_load_vreg(out, 1, (unsigned)src->value.reg);
        if (!arm_dp_imm(out, 0, false, 1, 1, mask_bits))
            return false; // and r1,r1,#7|31
    }
    else
    {
        arm_mov_small(out, 1, (unsigned)src->value.imm & mask_bits);
    }
    if (mem)
    {
        arm_mem_begin(out, dst, 4, SIZE_B);
        arm_mem_transfer(out, true, 0, 4, SIZE_B);
    }
    else
    {
        arm_load_vreg(out, 0, (unsigned)dst->value.reg);
    }
    arm_mov_small(out, 2, 1);
    arm_shift_reg(out, ARM_LSL, false, 2, 2, 1);            // r2 = 1 << bit
    arm_write_word(out, 0xE10F3000u);                       // mrs r3,cpsr
    arm_write_word(out, arm_dp_reg_word(8, true, 0, 0, 2)); // tst r0,r2 -> Z
    arm_write_word(out, 0xE10FC000u);                       // mrs r12,cpsr
    if (strcmp(m, "BSET") == 0)
        arm_write_word(out, arm_dp_reg_word(12, false, 0, 0, 2)); // orr
    else if (strcmp(m, "BCLR") == 0)
        arm_write_word(out, arm_dp_reg_word(14, false, 0, 0, 2)); // bic
    else if (strcmp(m, "BCHG") == 0)
        arm_write_word(out, arm_dp_reg_word(1, false, 0, 0, 2)); // eor
    if (!arm_dp_imm(out, 14, false, 3, 3, 0x40000000u))
        return false; // r3 &= ~Z
    if (!arm_dp_imm(out, 0, false, 12, 12, 0x40000000u))
        return false;                                          // r12 &= Z
    arm_write_word(out, arm_dp_reg_word(12, false, 3, 3, 12)); // r3 |= r12
    arm_write_word(out, 0xE128F003u);                          // msr cpsr_f,r3
    if (strcmp(m, "BTST") != 0)
    {
        if (mem)
        {
            arm_mem_transfer(out, false, 0, 4, SIZE_B);
            arm_mem_finish(out, dst, 4, SIZE_B);
        }
        else
        {
            arm_store_vreg(out, 0, (unsigned)dst->value.reg);
        }
    }
    else if (mem)
    {
        arm_mem_finish(out, dst, 4, SIZE_B);
    }
    return true;
}

// ASL ASR LSL LSR ROL ROR. r0 = the register (or the word loaded from memory),
// r1 = count (0..63). The shifts run on a form of the value that makes the
// ARM shifter give the 68K carry directly (LSL: value at the top of the
// register, LSR: zero-extended, ASR: sign-extended); rotates run on the value
// replicated across the register and take C from the result (0 for a count of
// 0). Flags are then assembled by arm_flags_from().
static bool arm_shift_core(OutputBuffer *out, const char *m, OpSize size, bool count_is_imm)
{
    bool left = m[1] == 'S' ? m[2] == 'L' : m[2] == 'L'; // ASL/LSL/ROL
    char t = m[0];                                       // 'A', 'L' or 'R'
    unsigned bits = size == SIZE_B ? 8 : size == SIZE_W ? 16
                                                        : 32;
    unsigned shift = 32 - bits;
    unsigned result = 3; // register with the plain result
    int vreg = -1;
    if (t == 'R')
    {
        if (size == SIZE_L)
            arm_write_word(out, arm_dp_reg_word(13, false, 2, 0, 0));
        else if (size == SIZE_W)
        {
            arm_mov_shift(out, 2, 0, false, 16);
            arm_mov_shift(out, 2, 2, true, 16);
            arm_dp_shifted(out, 12, false, 2, 2, 2, ARM_LSL, 16);
        }
        else
        {
            if (!arm_dp_imm(out, 0, false, 2, 0, 0xFF))
                return false;
            arm_dp_shifted(out, 12, false, 2, 2, 2, ARM_LSL, 8);
            arm_dp_shifted(out, 12, false, 2, 2, 2, ARM_LSL, 16);
        }
        if (left)
        {
            if (!arm_dp_imm(out, 3, false, 6, 1, 0))
                return false;
        } // rsb r6,r1,#0
        else
            arm_write_word(out, arm_dp_reg_word(13, false, 6, 0, 1)); // mov r6,r1
        if (!arm_dp_imm(out, 0, false, 6, 6, bits - 1))
            return false;                            // and r6,r6,#bits-1
        arm_shift_reg(out, ARM_ROR, false, 3, 2, 6); // r3 = rotated
        if (left)
        {
            if (!arm_dp_imm(out, 0, false, 4, 3, 1))
                return false;
        } // C = bit 0
        else
        {
            arm_mov_shift(out, 4, 3, true, bits - 1);
            if (!arm_dp_imm(out, 0, false, 4, 4, 1))
                return false; // C = bit bits-1
        }
        if (!count_is_imm)
        {
            arm_write_word(out, arm_dp_reg_word(10, true, 0, 1, 0) | (1u << 25) | 0); // cmp r1,#0
            arm_cond_mov_small(out, 0x0, 4, 0);                                       // moveq r4,#0
        }
    }
    else
    {
        bool is_asl = t == 'A' && left;
        if (!arm_clear_cv_flags(out))
            return false; // C,V = 0 so a count of 0 leaves C = 0
        if (left)
        { // ASL/LSL
            if (shift)
                arm_mov_shift(out, 2, 0, false, shift);
            else
                arm_write_word(out, arm_dp_reg_word(13, false, 2, 0, 0));
            arm_shift_reg(out, ARM_LSL, true, 3, 2, 1);
        }
        else if (t == 'L')
        { // LSR
            if (shift)
            {
                arm_mov_shift(out, 2, 0, false, shift);
                arm_mov_shift(out, 2, 2, true, shift);
            }
            else
                arm_write_word(out, arm_dp_reg_word(13, false, 2, 0, 0));
            arm_shift_reg(out, ARM_LSR, true, 3, 2, 1);
        }
        else
        { // ASR
            if (shift)
            {
                arm_mov_shift(out, 2, 0, false, shift);
                arm_asr(out, 2, 2, shift);
            }
            else
                arm_write_word(out, arm_dp_reg_word(13, false, 2, 0, 0));
            arm_shift_reg(out, ARM_ASR, true, 3, 2, 1);
        }
        arm_mov_small(out, 4, 0);                                             // r4 = C
        arm_write_word(out, arm_dp_reg_word(5, false, 4, 4, 0) | (1u << 25)); // adc r4,r4,#0
        if (is_asl)
        {
            // sign changed at some point <=> shifting back doesn't restore the value
            arm_shift_reg(out, ARM_ASR, false, 6, 3, 1);
            arm_write_word(out, arm_dp_reg_word(9, true, 0, 6, 2)); // teq r6,r2
            arm_mov_small(out, 5, 0);
            arm_cond_mov_small(out, 0x1, 5, 1); // movne r5,#1
            vreg = 5;
        }
        if (left && shift)
        {
            arm_mov_shift(out, 6, 3, true, shift);
            result = 6;
        } // plain result
    }
    if (size == SIZE_L)
        arm_write_word(out, arm_dp_reg_word(13, false, 0, 0, result));
    else
        arm_merge_low(out, 0, result, size);
    return arm_flags_from(out, 0, size, 4, vreg);
}

static bool arm_emit_shift(const char *m, const Operand *operands, OpSize size, OutputBuffer *out)
{
    const Operand *a = &operands[0], *b = &operands[1];
    if (size == SIZE_UNSPEC)
        size = DEFAULT_OPSIZE;
    if (b->type == OPERAND_NONE)
    { // <mem>: one word, one bit
        if (!operand_is_memory(a->type))
            return fail("a shift/rotate with one operand needs a memory operand "
                        "(registers use the Dx,Dy or #n,Dy forms)");
        if (size != SIZE_W)
            return fail("shifts and rotates of memory are word-sized (.w) and move one bit");
        arm_mem_begin(out, a, 7, SIZE_W);
        arm_mem_transfer(out, true, 0, 7, SIZE_W);
        arm_mov_small(out, 1, 1);
        if (!arm_shift_core(out, m, SIZE_W, true))
            return false;
        arm_mem_transfer(out, false, 0, 7, SIZE_W);
        arm_mem_finish(out, a, 7, SIZE_W);
        return true;
    }
    if (b->type != OPERAND_REGISTER || b->value.reg >= 8)
        return fail("a shift/rotate of a register needs a data register destination");
    bool by_reg = a->type == OPERAND_REGISTER;
    if (by_reg)
    {
        if (a->value.reg >= 8)
            return fail("the shift count must be an immediate or a data register");
        arm_load_vreg(out, 1, (unsigned)a->value.reg);
        if (!arm_dp_imm(out, 0, false, 1, 1, 63))
            return false; // count mod 64
    }
    else
    {
        if (a->value.imm < 1 || a->value.imm > 8)
            return fail("an immediate shift/rotate count must be in the range 1..8 "
                        "(use a data register for other counts)");
        arm_mov_small(out, 1, (unsigned)a->value.imm);
    }
    arm_load_vreg(out, 0, (unsigned)b->value.reg);
    if (!arm_shift_core(out, m, size, !by_reg))
        return false;
    arm_store_vreg(out, 0, (unsigned)b->value.reg);
    return true;
}

static int emit_arm_instruction(const OpcodeEntry *entry, Operand *operands,
                                OpSize size, OutputBuffer *out)
{
    const char *m = entry->mnemonic;
    if (strcmp(m, "MOVE") == 0)
        return arm_emit_move(operands, size, out) ? 1 : 0;
    if (strcmp(m, "LEA") == 0)
        return arm_emit_lea(operands, out) ? 1 : 0;
    if (strcmp(m, "MOVEQ") == 0)
        return arm_emit_moveq(operands, out) ? 1 : 0;
    if (strcmp(m, "CLR") == 0 || strcmp(m, "TST") == 0)
        return arm_emit_clrtst(m, &operands[0], size, out) ? 1 : 0;
    if (strcmp(m, "AND") == 0 || strcmp(m, "OR") == 0 ||
        strcmp(m, "EOR") == 0)
        return arm_emit_logic(entry, operands, size, out) ? 1 : 0;
    if (strcmp(m, "ADDQ") == 0)
        return arm_emit_quick(operands, size, false, out) ? 1 : 0;
    if (strcmp(m, "SUBQ") == 0)
        return arm_emit_quick(operands, size, true, out) ? 1 : 0;
    if (strcmp(m, "JMP") == 0 || strcmp(m, "JSR") == 0)
        return arm_emit_jump(m, &operands[0], out) ? 1 : 0;
    if (strncmp(m, "DB", 2) == 0 && arm_is_cond_suffix(m + 2, true))
        return arm_emit_dbcc(m, operands, out) ? 1 : 0;
    if (strcmp(m, "EXG") == 0)
        return arm_emit_exg(operands, size, out) ? 1 : 0;
    if (strcmp(m, "PEA") == 0)
        return arm_emit_pea(&operands[0], size, out) ? 1 : 0;
    if (strcmp(m, "MOVEM") == 0)
        return arm_emit_movem(operands, size, out) ? 1 : 0;
    if (strcmp(m, "LINK") == 0)
        return arm_emit_link(operands, size, out) ? 1 : 0;
    if (strcmp(m, "UNLK") == 0)
        return arm_emit_unlk(&operands[0], out) ? 1 : 0;
    if (m[0] == 'S' && arm_is_cond_suffix(m + 1, false))
        return arm_emit_scc(m, &operands[0], size, out) ? 1 : 0;
    if (strcmp(m, "CMPM") == 0)
        return arm_emit_cmpm(operands, size, out) ? 1 : 0;
    if (strcmp(m, "MOVEP") == 0)
        return arm_emit_movep(operands, size, out) ? 1 : 0;
    if (strcmp(m, "ADDA") == 0)
        return arm_emit_adda(operands, size, false, out) ? 1 : 0;
    if (strcmp(m, "SUBA") == 0)
        return arm_emit_adda(operands, size, true, out) ? 1 : 0;
    if (strcmp(m, "ADD") == 0)
        return arm_emit_addsub(operands, size, false, out) ? 1 : 0;
    if (strcmp(m, "SUB") == 0)
        return arm_emit_addsub(operands, size, true, out) ? 1 : 0;
    if (strcmp(m, "CMP") == 0)
        return arm_emit_cmp(operands, size, CMP_PLAIN, out) ? 1 : 0;
    if (strcmp(m, "CMPA") == 0)
        return arm_emit_cmp(operands, size, CMP_ADDR, out) ? 1 : 0;
    if (strcmp(m, "CMPI") == 0)
        return arm_emit_cmp(operands, size, CMP_IMM, out) ? 1 : 0;
    if (strcmp(m, "BRA") == 0)
        return arm_emit_jump("JMP", &operands[0], out) ? 1 : 0;
    if (strcmp(m, "BSR") == 0)
        return arm_emit_jump("JSR", &operands[0], out) ? 1 : 0;
    if (strcmp(m, "MULU") == 0 || strcmp(m, "MULS") == 0 ||
        strcmp(m, "DIVU") == 0 || strcmp(m, "DIVS") == 0)
        return arm_emit_muldiv(m, operands, size, out) ? 1 : 0;
    if (arm_is_bcc(m))
        return arm_emit_bcc(m, &operands[0], out) ? 1 : 0;
    if (strcmp(m, "NOT") == 0 || strcmp(m, "NEG") == 0)
        return arm_emit_notneg(m, &operands[0], size, out) ? 1 : 0;
    if (strcmp(m, "TAS") == 0)
        return arm_emit_tas(&operands[0], size, out) ? 1 : 0;
    if (strcmp(m, "SWAP") == 0)
        return arm_emit_swap(&operands[0], out) ? 1 : 0;
    if (strcmp(m, "EXT") == 0)
        return arm_emit_ext(&operands[0], size, out) ? 1 : 0;
    if (strcmp(m, "BTST") == 0 || strcmp(m, "BSET") == 0 ||
        strcmp(m, "BCLR") == 0 || strcmp(m, "BCHG") == 0)
        return arm_emit_bitop(m, operands, size, out) ? 1 : 0;
    if (strcmp(m, "ASL") == 0 || strcmp(m, "ASR") == 0 || strcmp(m, "LSL") == 0 ||
        strcmp(m, "LSR") == 0 || strcmp(m, "ROL") == 0 || strcmp(m, "ROR") == 0)
        return arm_emit_shift(m, operands, size, out) ? 1 : 0;
    return -1;
}

// Emit full instruction
int emit_code(const OpcodeEntry *entry, Operand *operands, OpSize size,
              OutputBuffer *out)
{
    if (!entry || !out)
        return -1;
    g_emit_error = NULL;

    if (strcmp(entry->mnemonic, "TRAP") == 0)
        return emit_trap(operands, out) ? 0 : -1;

    /* MOVEA is the explicit 68K address-register form of MOVE. */
    if (strcmp(entry->mnemonic, "MOVEA") == 0)
    {
        if (operands[1].type != OPERAND_REGISTER || operands[1].value.reg < 8)
            return fail("MOVEA destination must be an address register (A0-A7)") ? 0 : -1;
        entry = lookup_opcode("MOVE");
        if (!entry)
            return -1;
    }

    if (entry->operand_count == 2 && operand_is_memory(operands[0].type) &&
        operand_is_memory(operands[1].type) &&
        (strcmp(entry->mnemonic, "ADD") == 0 || strcmp(entry->mnemonic, "SUB") == 0 ||
         strcmp(entry->mnemonic, "CMP") == 0 || strcmp(entry->mnemonic, "AND") == 0 ||
         strcmp(entry->mnemonic, "OR") == 0))
        return fail("one operand must be a data register: the 68K can't do this with two memory operands") ? 0 : -1;

    // ANDI/ORI/EORI/ADDI/SUBI share the code of AND/OR/EOR/ADD/SUB, which take an
    // immediate source (the table row of the I-form already made sure it is one).
    static const struct { const char *immediate_form, *base; } k_imm_forms[] = {
        {"ANDI", "AND"}, {"ORI", "OR"}, {"EORI", "EOR"}, {"ADDI", "ADD"}, {"SUBI", "SUB"}};
    for (size_t i = 0; i < sizeof(k_imm_forms) / sizeof(k_imm_forms[0]); i++)
    {
        if (strcmp(entry->mnemonic, k_imm_forms[i].immediate_form) != 0)
            continue;
        if (operands[1].type == OPERAND_REGISTER && operands[1].value.reg >= 8)
            return fail(i < 3 ? "ANDI/ORI/EORI need a data register or memory destination"
                              : "ADDI/SUBI need a data register destination") ? 0 : -1;
        const OpcodeEntry *base = lookup_opcode(k_imm_forms[i].base);
        if (base)
            entry = base;
        break;
    }

    const char *arch = opcodes_active_arch_name();
    if (arch && strcmp(arch, "arm") == 0)
    {
        int r = emit_arm_instruction(entry, operands, size, out);
        if (r >= 0)
            return r ? 0 : -1;
    }
    if (arch && strcmp(arch, "x86") == 0 && strcmp(entry->mnemonic, "MOVEM") == 0)
        return emit_x86_movem(operands, size, out) ? 0 : -1;
    if (arch && strcmp(arch, "x86") == 0 && strcmp(entry->mnemonic, "PEA") == 0)
        return emit_x86_pea(&operands[0], size, out) ? 0 : -1;
    if (arch && strcmp(arch, "x86") == 0 && entry->operand_count <= 2)
    {
        for (size_t i = 0; i < entry->operand_count; i++)
            if (operands[i].type == OPERAND_DISP)
                return emit_x86_disp(entry, operands, size, out) == 1 ? 0 : -1;
    }
    if (arch && strcmp(arch, "x86") == 0 && entry->operand_count == 2)
    {
        int r = emit_x86_two_operand(entry, operands, size, out);
        if (r >= 0)
            return r ? 0 : -1;
    }
    if (arch && strcmp(arch, "x86") == 0 && entry->operand_count == 1 &&
        is_branch_mnemonic(entry->mnemonic))
        return (strcmp(entry->mnemonic, "JMP") == 0 ||
                        strcmp(entry->mnemonic, "JSR") == 0
                    ? emit_x86_one_operand(entry, &operands[0], size, out) == 1
                    : emit_x86_branch(entry, operands, size, out))
                   ? 0
                   : -1;
    if (arch && strcmp(arch, "x86") == 0 && entry->operand_count == 1)
    {
        int r = emit_x86_one_operand(entry, &operands[0], size, out);
        if (r >= 0)
            return r ? 0 : -1;
    }
    if (arch && strcmp(arch, "z80") == 0)
    {
        return emit_z80_instruction(entry, operands, size, out) ? 0 : -1;
    }
    if (arch && strcmp(arch, "6501") == 0)
    {
        return emit_6501_instruction(entry, operands, size, out) ? 0 : -1;
    }

    for (size_t i = entry->size; i > 0; i--)
    {
        buffer_write(out, (uint8_t)(entry->opcode >> ((i - 1) * 8)));
    }
    for (size_t i = 0; i < entry->operand_count; i++)
    {
        encode_operand(&operands[i], out);
    }
    return 0;
}