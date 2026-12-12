/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "xtensa_codegen.h"
#include "common.h"

/* Xtensa windowed ABI. The leaf receives reg[] in a2 and the maximum
 * iteration count in a3. It returns the unused count and the branch outcome. */
enum { STATE = 2, PSR, LEFT, RIGHT, RESULT, TEMP, AUX, NZ, TAKEN,
       GUEST_R0, GUEST_R1, GUEST_R2, ITERATIONS };
enum { AND = 0x10, OR = 0x20, XOR = 0x30, ADD = 0x80, SUB = 0xc0,
       MULL = 0x82, MOVEQZ = 0x83 };
enum { LSL, LSR, ASR, ROR };
enum { OP_AND, OP_EOR, OP_SUB, OP_RSB, OP_ADD, OP_ADC, OP_SBC, OP_RSC,
       OP_TST, OP_TEQ, OP_CMP, OP_CMN, OP_ORR, OP_MOV, OP_BIC, OP_MVN,
       OP_MUL };
enum { NO_REG = 16 };
enum { CACHED_REGS = GUEST_R2 - GUEST_R0 + 1, LOOP_SETUP_SIZE = 2 };

struct emitter
{
  uint8_t *start;
  uint8_t *next;
  unsigned cached;
  unsigned dirty;
  bool cache_registers;
};

static void emit16(struct emitter *e, unsigned insn)
{
  *e->next++ = insn;
  *e->next++ = insn >> 8;
}

static void emit24(struct emitter *e, unsigned insn)
{
  emit16(e, insn);
  *e->next++ = insn >> 16;
}

static void alu(struct emitter *e, unsigned op, unsigned d, unsigned s, unsigned t)
{
  unsigned operands = (d << 12) | (s << 8) | (t << 4);
  if (op == ADD)
    emit16(e, operands | 0xa); /* ADD.N */
  else
    emit24(e, (op << 16) | operands);
}

static void mov(struct emitter *e, unsigned d, unsigned s)
{
  if (d != s)
    emit16(e, 0x000d | (s << 8) | (d << 4));
}

static void movi(struct emitter *e, unsigned d, int imm)
{
  if (imm >= -32 && imm <= 95)
    emit16(e, 0x000c | (d << 8) | (((unsigned)imm & 15) << 12) |
        ((unsigned)imm & 0x70));
  else
    emit24(e, 0x00a002 | (d << 4) | ((unsigned)imm & 0xf00) |
        (((unsigned)imm & 0xff) << 16));
}

static void addi(struct emitter *e, unsigned d, unsigned s, int imm)
{
  if (imm == -1 || (imm >= 1 && imm <= 15))
    emit16(e, 0x000b | (d << 12) | (s << 8) | ((imm == -1 ? 0 : imm) << 4));
  else
    emit24(e, 0x00c002 | (d << 4) | (s << 8) | ((uint32_t)(uint8_t)imm << 16));
}

static void extui(struct emitter *e, unsigned d, unsigned s, unsigned shift,
    unsigned width)
{
  /* EXTUI has a 1..16 bit mask, SLLI/SRLI cover the wider cases. */
  emit24(e, 0x040000 | ((width - 1) << 20) | ((shift & 16) << 12) |
      (d << 12) | ((shift & 15) << 8) | (s << 4));
}

static void shift_left(struct emitter *e, unsigned d, unsigned s, unsigned shift)
{
  unsigned sa = 32 - shift;
  emit24(e, 0x010000 | ((sa & 16) << 16) |
      (d << 12) | (s << 8) | ((sa & 15) << 4));
}

static void shift_right(struct emitter *e, unsigned d, unsigned s,
    unsigned shift, bool arithmetic)
{
  if (!arithmetic && shift >= 16)
    extui(e, d, s, shift, 32 - shift);
  else
    emit24(e, (arithmetic ? 0x210000 : 0x410000) |
        ((shift & 16) << 16) | (d << 12) | ((shift & 15) << 8) | (s << 4));
}

static void constant(struct emitter *e, unsigned d, uint32_t value)
{
  if ((int32_t)value >= -2048 && (int32_t)value <= 2047)
    movi(e, d, (int32_t)value);
  else if (!(value & 1))
  {
    unsigned zeroes = __builtin_ctz(value);
    constant(e, d, value >> zeroes);
    shift_left(e, d, d, zeroes);
  }
  else
  {
    /* Form an arbitrary 32-bit constant without an external literal pool. */
    uint32_t high = (value + 0x80) >> 8;
    constant(e, d, high);
    shift_left(e, d, d, 8);
    addi(e, d, d, (int8_t)value);
  }
}

static void load_state_reg(struct emitter *e, unsigned d, unsigned guest)
{
  emit16(e, 0x0008 | (d << 4) | (STATE << 8) | (guest << 12));
}

static void store_state_reg(struct emitter *e, unsigned s, unsigned guest)
{
  emit16(e, 0x0009 | (s << 4) | (STATE << 8) | (guest << 12));
}

static void load_reg(struct emitter *e, unsigned d, unsigned guest)
{
  if (e->cache_registers && guest < CACHED_REGS)
  {
    e->cached |= 1u << guest;
    mov(e, d, GUEST_R0 + guest);
  }
  else
    load_state_reg(e, d, guest);
}

static void store_reg(struct emitter *e, unsigned s, unsigned guest)
{
  if (e->cache_registers && guest < CACHED_REGS)
  {
    /* A conditional write may be skipped, so the old value must be loaded. */
    e->cached |= 1u << guest;
    e->dirty |= 1u << guest;
    mov(e, GUEST_R0 + guest, s);
  }
  else
    store_state_reg(e, s, guest);
}

/* Xtensa branches are relative to the address of the instruction plus four. */
static uint8_t *forward(struct emitter *e, unsigned insn)
{
  uint8_t *where = e->next;
  emit24(e, insn);
  return where;
}

static void patch_branch(struct emitter *e, uint8_t *where, bool wide)
{
  unsigned displacement = e->next - where - 4;
  if (wide)
  {
    where[1] |= (displacement & 15) << 4;
    where[2] = displacement >> 4;
  }
  else
    where[2] = displacement;
}

static uint8_t *skip_condition(struct emitter *e, unsigned cond, bool *wide)
{
  *wide = false;
  if (cond < 8)
  {
    static const uint8_t bits[] = {30, 29, 31, 28};
    unsigned bit = bits[cond >> 1];
    unsigned test = (cond & 1) ? 0xe000 : 0x6000; /* BBSI / BBCI */
    return forward(e, test | ((bit & 16) << 8) | ((bit & 15) << 4) |
        (PSR << 8) | 7);
  }
  if (cond < 10) /* HI = (C,Z) == (1,0) */
  {
    extui(e, TEMP, PSR, 29, 2);
    addi(e, TEMP, TEMP, -1);
  }
  else /* LT = N != V, LE = LT || Z */
  {
    shift_right(e, TEMP, PSR, 3, false);
    alu(e, XOR, TEMP, TEMP, PSR);
    extui(e, TEMP, TEMP, 28, 1);
    if (cond >= 12)
    {
      extui(e, AUX, PSR, 30, 1);
      alu(e, OR, TEMP, TEMP, AUX);
    }
  }
  *wide = true;
  return forward(e, ((cond & 1) ? 0x016 : 0x056) | (TEMP << 8));
}

static void clear_high(struct emitter *e, unsigned keep)
{
  shift_left(e, PSR, PSR, 32 - keep);
  /* SRLI only encodes shifts up to 15. */
  shift_right(e, PSR, PSR, 32 - keep, false);
}

static void emit_nz(struct emitter *e)
{
  extui(e, NZ, RESULT, 31, 1);
  shift_left(e, NZ, NZ, 31);
  constant(e, TEMP, UINT32_C(1) << 30);
  alu(e, MOVEQZ, NZ, TEMP, RESULT);
  alu(e, OR, PSR, PSR, NZ);
}

static void emit_arithmetic_flags(struct emitter *e, bool subtract)
{
  clear_high(e, 28);
  movi(e, TEMP, 0);
  /* C = (a >= b) for subtraction, (sum < b) for addition. */
  uint8_t *no_carry = forward(e, (subtract ? 0x3007 : 0xb007) |
      ((subtract ? LEFT : RESULT) << 8) | (RIGHT << 4));
  movi(e, TEMP, 1);
  patch_branch(e, no_carry, false);
  shift_left(e, TEMP, TEMP, 29);
  alu(e, OR, PSR, PSR, TEMP);

  alu(e, XOR, TEMP, LEFT, RESULT);
  alu(e, XOR, AUX, subtract ? LEFT : RIGHT, subtract ? RIGHT : RESULT);
  alu(e, AND, TEMP, TEMP, AUX);
  extui(e, TEMP, TEMP, 31, 1);
  shift_left(e, TEMP, TEMP, 28);
  alu(e, OR, PSR, PSR, TEMP);
  emit_nz(e);
}

static void emit_shift(struct emitter *e, unsigned type, unsigned amount,
    bool carry)
{
  if (!amount && type == LSL)
    return;
  if (carry)
  {
    unsigned bit = type == LSL ? 32 - amount : amount ? amount - 1 : 31;
    if (type == ROR && !amount)
      bit = 0;
    extui(e, AUX, RIGHT, bit, 1);
  }
  switch (type)
  {
    case LSL: shift_left(e, RIGHT, RIGHT, amount); break;
    case LSR:
      if (amount)
        shift_right(e, RIGHT, RIGHT, amount, false);
      else
        movi(e, RIGHT, 0);
      break;
    case ASR: shift_right(e, RIGHT, RIGHT, amount ? amount : 31, true); break;
    case ROR:
      if (amount)
        shift_left(e, TEMP, RIGHT, 32 - amount);
      else
      {
        extui(e, TEMP, PSR, 29, 1);
        shift_left(e, TEMP, TEMP, 31);
      }
      shift_right(e, RIGHT, RIGHT, amount ? amount : 1, false);
      alu(e, OR, RIGHT, RIGHT, TEMP);
      break;
  }
  if (carry)
  {
    clear_high(e, 29);
    shift_left(e, AUX, AUX, 29);
    alu(e, OR, PSR, PSR, AUX);
  }
}

static bool arithmetic(unsigned op)
{
  return op == OP_ADD || op == OP_SUB || op == OP_RSB ||
      op == OP_CMP || op == OP_CMN;
}

static void emit_operation(struct emitter *e, unsigned op, unsigned dest, bool flags)
{
  if (op == OP_RSB)
  {
    mov(e, TEMP, LEFT);
    mov(e, LEFT, RIGHT);
    mov(e, RIGHT, TEMP);
  }
  switch (op)
  {
    case OP_AND: case OP_TST: alu(e, AND, RESULT, LEFT, RIGHT); break;
    case OP_EOR: case OP_TEQ: alu(e, XOR, RESULT, LEFT, RIGHT); break;
    case OP_ADD: case OP_CMN: alu(e, ADD, RESULT, LEFT, RIGHT); break;
    case OP_SUB: case OP_RSB: case OP_CMP: alu(e, SUB, RESULT, LEFT, RIGHT); break;
    case OP_ORR: alu(e, OR, RESULT, LEFT, RIGHT); break;
    case OP_MOV: mov(e, RESULT, RIGHT); break;
    case OP_BIC:
      movi(e, TEMP, -1);
      alu(e, XOR, TEMP, RIGHT, TEMP);
      alu(e, AND, RESULT, LEFT, TEMP);
      break;
    case OP_MVN:
      movi(e, TEMP, -1);
      alu(e, XOR, RESULT, RIGHT, TEMP);
      break;
    case OP_MUL: alu(e, MULL, RESULT, LEFT, RIGHT); break;
  }
  if (dest != NO_REG)
    store_reg(e, RESULT, dest);
  if (flags)
  {
    if (arithmetic(op))
      emit_arithmetic_flags(e, op == OP_SUB || op == OP_RSB || op == OP_CMP);
    else
    {
      clear_high(e, 30);
      emit_nz(e);
    }
  }
}

static bool emit_arm(struct emitter *e, uint32_t opcode, uint32_t pc)
{
  unsigned cond = opcode >> 28;
  unsigned op = (opcode >> 21) & 15;
  bool immediate = opcode & (1u << 25);
  bool flags = opcode & (1u << 20);
  bool test = op >= OP_TST && op <= OP_CMN;
  unsigned rd = (opcode >> 12) & 15;
  unsigned rn = (opcode >> 16) & 15;
  unsigned rm = opcode & 15;
  bool use_left = op != OP_MOV && op != OP_MVN;
  if (cond == 15 || (opcode & 0x0c000000) || (test && !flags) ||
      (op >= OP_ADC && op <= OP_RSC) || (!test && rd == REG_PC) ||
      (!immediate && (opcode & 16)))
    return false;

  bool wide;
  uint8_t *skip = cond < 14 ? skip_condition(e, cond, &wide) : NULL;
  bool shift_carry = flags && !arithmetic(op);
  if (use_left)
  {
    if (rn == REG_PC)
      constant(e, LEFT, pc + 8);
    else
      load_reg(e, LEFT, rn);
  }
  if (immediate)
  {
    unsigned rotate = (opcode >> 7) & 30;
    uint32_t imm = opcode & 255;
    if (rotate)
      imm = (imm >> rotate) | (imm << (32 - rotate));
    constant(e, RIGHT, imm);
    if (rotate && shift_carry)
    {
      clear_high(e, 29);
      if (imm >> 31)
      {
        constant(e, TEMP, UINT32_C(1) << 29);
        alu(e, OR, PSR, PSR, TEMP);
      }
    }
  }
  else
  {
    if (rm == REG_PC)
      constant(e, RIGHT, pc + 8);
    else
      load_reg(e, RIGHT, rm);
    emit_shift(e, (opcode >> 5) & 3, (opcode >> 7) & 31, shift_carry);
  }
  emit_operation(e, op, test ? NO_REG : rd, flags);
  if (skip)
    patch_branch(e, skip, wide);
  return true;
}

static bool emit_thumb(struct emitter *e, uint16_t opcode, uint32_t pc)
{
  unsigned rd = opcode & 7;
  unsigned rs = (opcode >> 3) & 7;
  unsigned rn = (opcode >> 6) & 7;
  if (opcode < 0x1800) /* Immediate shifts */
  {
    load_reg(e, RIGHT, rs);
    emit_shift(e, opcode >> 11, (opcode >> 6) & 31, true);
    emit_operation(e, OP_MOV, rd, true);
  }
  else if (opcode < 0x2000) /* Three-operand ADD/SUB */
  {
    load_reg(e, LEFT, rs);
    if (opcode & 0x400)
      movi(e, RIGHT, rn);
    else
      load_reg(e, RIGHT, rn);
    emit_operation(e, (opcode & 0x200) ? OP_SUB : OP_ADD, rd, true);
  }
  else if (opcode < 0x4000) /* MOV/CMP/ADD/SUB immediate */
  {
    static const uint8_t ops[] = {OP_MOV, OP_CMP, OP_ADD, OP_SUB};
    unsigned op = ops[(opcode >> 11) & 3];
    rd = (opcode >> 8) & 7;
    if (op != OP_MOV)
      load_reg(e, LEFT, rd);
    movi(e, RIGHT, opcode & 255);
    emit_operation(e, op, op == OP_CMP ? NO_REG : rd, true);
  }
  else if (opcode < 0x4400) /* Two-operand ALU */
  {
    static const int8_t ops[] = {OP_AND, OP_EOR, -1, -1, -1, -1, -1, -1,
        OP_TST, OP_SUB, OP_CMP, OP_CMN, OP_ORR, OP_MUL, OP_BIC, OP_MVN};
    unsigned subop = (opcode >> 6) & 15;
    int op = ops[subop];
    if (op < 0)
      return false;
    if (subop == 9) /* NEG */
      movi(e, LEFT, 0);
    else if (op != OP_MVN)
      load_reg(e, LEFT, rd);
    load_reg(e, RIGHT, rs);
    emit_operation(e, op, op >= OP_TST && op <= OP_CMN ? NO_REG : rd, true);
  }
  else if (opcode < 0x4700) /* High register operations */
  {
    unsigned kind = (opcode >> 8) & 3;
    rd |= (opcode >> 4) & 8;
    rs = (opcode >> 3) & 15;
    if (rd == REG_PC)
      return false;
    if (kind != 2)
      load_reg(e, LEFT, rd);
    if (rs == REG_PC)
      constant(e, RIGHT, pc + 4);
    else
      load_reg(e, RIGHT, rs);
    emit_operation(e, kind == 0 ? OP_ADD : kind == 1 ? OP_CMP : OP_MOV,
        kind == 1 ? NO_REG : rd, kind == 1);
  }
  else if ((opcode & 0xf000) == 0xa000) /* ADR / ADD Rd, SP */
  {
    rd = (opcode >> 8) & 7;
    unsigned offset = (opcode & 255) * 4;
    if (opcode & 0x800)
    {
      load_reg(e, LEFT, REG_SP);
      movi(e, RIGHT, offset);
      emit_operation(e, OP_ADD, rd, false);
    }
    else
    {
      constant(e, RIGHT, ((pc + 4) & ~3u) + offset);
      store_reg(e, RIGHT, rd);
    }
  }
  else if ((opcode & 0xff00) == 0xb000) /* ADD/SUB SP, immediate */
  {
    int offset = (opcode & 127) * 4;
    movi(e, RIGHT, (opcode & 128) ? -offset : offset);
    load_reg(e, LEFT, REG_SP);
    emit_operation(e, OP_ADD, REG_SP, false);
  }
  else
    return false;
  return true;
}

static uint32_t branch_target(uint32_t opcode, uint32_t pc, bool thumb,
    unsigned *cond)
{
  if (!thumb && (opcode & 0x0e000000) == 0x0a000000 && (opcode >> 28) < 15)
  {
    *cond = opcode >> 28;
    return pc + 8 + ((int32_t)(opcode << 8) >> 6);
  }
  if (thumb && (opcode & 0xf000) == 0xd000 && ((opcode >> 8) & 15) < 14)
  {
    *cond = (opcode >> 8) & 15;
    return pc + 4 + (int8_t)opcode * 2;
  }
  if (thumb && (opcode & 0xf800) == 0xe000)
  {
    *cond = 14;
    return pc + 4 + ((int32_t)(opcode << 21) >> 20);
  }
  return 0;
}

static bool has_loop_backedge(const uint8_t *opcodes, uint32_t start_pc,
    bool thumb, unsigned count)
{
  unsigned width = thumb ? 2 : 4;
  for (unsigned i = 0; i < count; ++i)
  {
    unsigned offset = i * width;
    uint32_t op = thumb ? readaddress16(opcodes, offset) :
        readaddress32(opcodes, offset);
    unsigned condition;
    uint32_t target = branch_target(op, start_pc + offset, thumb, &condition);
    if (target)
      return target == start_pc;
  }
  return false;
}

static bool emit_literal_load(struct emitter *e, const uint8_t *page,
    uint32_t opcode, uint32_t pc, bool thumb, uint32_t rom_size)
{
  uint32_t address;
  unsigned dest;
  if (thumb && (opcode & 0xf800) == 0x4800)
  {
    address = ((pc + 4) & ~3u) + (opcode & 255) * 4;
    dest = (opcode >> 8) & 7;
  }
  else if (!thumb && (opcode & 0xff7f0000) == 0xe51f0000)
  {
    unsigned offset = opcode & 0xfff;
    address = pc + 8 + ((opcode & 0x00800000) ? offset : -offset);
    dest = (opcode >> 12) & 15;
  }
  else
    return false;

  /* Fold only aligned, immutable words already in the current ROM page. */
  uint32_t offset = address & 0x1ffffff;
  if (dest == REG_PC || (address & 3) || (address >> 15) != (pc >> 15) ||
      offset + 4 > rom_size || (offset >= 0xc4 && offset < 0xca))
    return false;
  constant(e, RIGHT, readaddress32(page, address & 0x7fff));
  store_reg(e, RIGHT, dest);
  return true;
}

/* End the block with an aligned, side-effect-free load. Work RAM mirrors
 * are handled here. Other addresses resume in the interpreter with the
 * preceding instructions already committed. */
static unsigned emit_ram_load(struct emitter *e, uint32_t op, bool thumb)
{
  unsigned base, dest, width;
  int offset;
  bool register_offset = false;
  if (thumb && (op & 0xf800) == 0x9800) /* LDR Rd, [SP, #imm] */
  {
    base = REG_SP;
    dest = (op >> 8) & 7;
    width = 4;
    offset = (op & 255) * 4;
  }
  else if (thumb && ((op & 0xe800) == 0x6800 || (op & 0xf800) == 0x8800))
  {
    base = (op >> 3) & 7;
    dest = op & 7;
    width = (op & 0x8000) ? 2 : (op & 0x1000) ? 1 : 4;
    offset = ((op >> 6) & 31) * width;
  }
  else if (thumb && ((op & 0xfa00) == 0x5800 || (op & 0xfe00) == 0x5a00))
  {
    base = (op >> 3) & 7;
    dest = op & 7;
    width = (op & 0x0400) ? 1 : (op & 0x0200) ? 2 : 4;
    offset = (op >> 6) & 7;
    register_offset = true;
  }
  else if (!thumb && ((op & 0xff300000) == 0xe5100000 ||
                      (op & 0xff7000f0) == 0xe15000b0))
  {
    base = (op >> 16) & 15;
    dest = (op >> 12) & 15;
    if (base == REG_PC || dest == REG_PC)
      return 0;
    width = (op & 0x04000000) ? ((op & 0x00400000) ? 1 : 4) : 2;
    offset = width == 2 ? ((op >> 4) & 0xf0) | (op & 15) : op & 0xfff;
    if (!(op & 0x00800000))
      offset = -offset;
  }
  else
    return 0;

  load_reg(e, LEFT, base);
  if (register_offset)
  {
    load_reg(e, RIGHT, offset);
    alu(e, ADD, LEFT, LEFT, RIGHT);
  }
  else if (offset >= -128 && offset <= 127)
  {
    if (offset)
      addi(e, LEFT, LEFT, offset);
  }
  else
  {
    constant(e, RIGHT, offset);
    alu(e, ADD, LEFT, LEFT, RIGHT);
  }

  movi(e, TAKEN, 0);
  uint8_t *unaligned = NULL;
  if (width > 1)
  {
    extui(e, TEMP, LEFT, 0, width == 4 ? 2 : 1);
    unaligned = forward(e, 0x056 | (TEMP << 8)); /* BNEZ */
  }
  extui(e, RESULT, LEFT, 24, 8);
  addi(e, TEMP, RESULT, -3);
  uint8_t *iwram_path = forward(e, 0x016 | (TEMP << 8)); /* BEQZ */
  addi(e, TEMP, RESULT, -2);
  uint8_t *outside_ram = forward(e, 0x056 | (TEMP << 8));
  constant(e, RIGHT, (uintptr_t)ewram);
  shift_left(e, LEFT, LEFT, 14);
  shift_right(e, LEFT, LEFT, 14, false);
  uint8_t *load = forward(e, 0x016 | (TAKEN << 8));
  patch_branch(e, iwram_path, true);
  constant(e, RIGHT, (uintptr_t)(iwram + 0x8000));
  extui(e, LEFT, LEFT, 0, 15);
  patch_branch(e, load, true);
  alu(e, ADD, LEFT, LEFT, RIGHT);
  /* L8UI, L16UI and L32I with a zero displacement. */
  emit24(e, (width == 1 ? 0x000002 : width == 2 ? 0x001002 : 0x002002) |
      (LEFT << 8) | (RIGHT << 4));
  store_reg(e, RIGHT, dest);
  mov(e, TAKEN, RESULT);
  patch_branch(e, outside_ram, true);
  if (unaligned)
    patch_branch(e, unaligned, true);
  return width;
}

struct gpsp_xtensa_translation gpsp_xtensa_compile(uint8_t *output,
    const uint8_t *page, uint32_t pc, bool thumb, unsigned limit, uint32_t rom_size)
{
  struct emitter e = { .start = output, .next = output };
  struct gpsp_xtensa_translation block = {0};
  uint32_t start_pc = pc;
  const uint8_t *source = page + (pc & 0x7fff);
  unsigned width = thumb ? 2 : 4;
  limit = MIN(limit, GPSP_XTENSA_MAX_INSTRUCTIONS);
  /* Repeated loop bodies amortize the entry loads and exit stores. */
  e.cache_registers = has_loop_backedge(source, start_pc, thumb, limit);
  emit24(&e, 0x004136); /* ENTRY a1, 32 */
  /* Fill the reserved prologue after the block has revealed its register use. */
  uint8_t *setup = e.next;
  e.next += LOOP_SETUP_SIZE + 2 * CACHED_REGS;
  emit24(&e, 0x002002 | (REG_CPSR << 16) | (STATE << 8) | (PSR << 4));
  uint8_t *loop = e.next;
  /* Each instruction template fits in 128 bytes including its condition,
   * constant and flags sequences. Reserve space for the final ABI epilogue. */
  while (block.count < limit &&
      e.next - e.start <= GPSP_XTENSA_MAX_CODE - 128 - 32)
  {
    uint32_t opcode = thumb ? readaddress16(source, 0) : readaddress32(source, 0);
    unsigned cond;
    uint32_t target = branch_target(opcode, pc, thumb, &cond);
    if (target && (target >> 24) == (pc >> 24))
    {
      bool wide;
      movi(&e, TAKEN, 0);
      uint8_t *skip = cond < 14 ? skip_condition(&e, cond, &wide) : NULL;
      if (!thumb && (opcode & (1u << 24)))
      {
        constant(&e, RIGHT, pc + 4);
        store_reg(&e, RIGHT, REG_LR);
      }
      movi(&e, TAKEN, 1);
      if (skip)
        patch_branch(&e, skip, wide);
      block.target = target;
      block.count++;
      block.last_literal = false;
      break;
    }
    bool literal = emit_literal_load(&e, page, opcode, pc, thumb, rom_size);
    if (!literal && !(thumb ? emit_thumb(&e, opcode, pc) : emit_arm(&e, opcode, pc)))
    {
      if (block.count)
        block.ram_load_width = emit_ram_load(&e, opcode, thumb);
      if (block.ram_load_width)
      {
        block.count++;
        block.last_literal = false;
      }
      break;
    }
    block.literal_loads += literal;
    block.last_literal = literal;
    block.count++;
    pc += width;
    source += width;
  }
  if (!block.target && !block.ram_load_width)
    movi(&e, TAKEN, 0);
  bool self_loop = block.target && block.target == start_pc;
  if (self_loop)
  {
    addi(&e, ITERATIONS, ITERATIONS, -1);
    uint8_t *last_iteration = forward(&e, 0x016 | (ITERATIONS << 8));
    uint8_t *not_taken = forward(&e, 0x016 | (TAKEN << 8));
    unsigned displacement = (unsigned)(loop - e.next - 4);
    emit24(&e, 6 | ((displacement & 0x3ffff) << 6)); /* J */
    patch_branch(&e, last_iteration, true);
    patch_branch(&e, not_taken, true);
    shift_left(&e, ITERATIONS, ITERATIONS, 1);
    alu(&e, OR, TAKEN, TAKEN, ITERATIONS);
  }
  for (unsigned r = 0; r < CACHED_REGS; ++r)
    if (e.dirty & (1u << r))
      store_state_reg(&e, GUEST_R0 + r, r);
  emit24(&e, 0x006002 | (REG_CPSR << 16) | (STATE << 8) | (PSR << 4));
  mov(&e, STATE, TAKEN);
  emit16(&e, 0xf01d); /* RETW.N */
  uint8_t *end = e.next;
  e.next = setup;
  if (self_loop)
    mov(&e, ITERATIONS, PSR);
  for (unsigned r = 0; r < CACHED_REGS; ++r)
    if (e.cached & (1u << r))
      load_state_reg(&e, GUEST_R0 + r, r);
  uint8_t *body = setup + LOOP_SETUP_SIZE + 2 * CACHED_REGS;
  if (e.next != body)
    memmove(e.next, body, end - body);
  e.next += end - body;
  block.size = e.next - e.start;
  return block;
}
