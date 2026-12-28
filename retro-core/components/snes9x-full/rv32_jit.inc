// Included in Snes9x's main CPU loop. Only straight-line instructions with
// fixed timing and no memory effects beyond instruction fetch are compiled.
#include "esp_cache.h"
#include "esp_heap_caps.h"
#include <algorithm>
#include <cstddef>
#ifdef ESP_PLATFORM
#include "esp_attr.h"
#elif !defined(DRAM_ATTR)
#define DRAM_ATTR
#endif

extern uint8 OpenBus;

namespace
{
constexpr unsigned slot_count = 512;
constexpr unsigned slot_bytes = 320;
constexpr unsigned max_instructions = 6;
constexpr unsigned cache_line = 64;
static_assert(offsetof(SRegisters, PL) == offsetof(SRegisters, P));
static_assert(offsetof(SRegisters, AL) == offsetof(SRegisters, A));

enum Register { zero = 0, ra = 1, t0 = 5, t1 = 6, t2 = 7, a0 = 10, a1 = 11, a2 = 12 };
enum Operation : uint8 { unsupported, load, logic, compare, change, shift, transfer, set_flag, clear_decimal, set_decimal, nop };
enum Shift : int8 { asl, lsr, rol, ror };

struct Opcode
{
    Operation operation;
    uint8 offset;
    int8 operand;
    bool accumulator;
};

constexpr auto make_opcodes()
{
    struct Table { Opcode opcode[256]{}; } table;
    table.opcode[0xa9] = {load, offsetof(SRegisters, A), 0, true};
    table.opcode[0xa2] = {load, offsetof(SRegisters, X), 0, false};
    table.opcode[0xa0] = {load, offsetof(SRegisters, Y), 0, false};
    table.opcode[0x09] = {logic, offsetof(SRegisters, A), 6, true}; // or
    table.opcode[0x29] = {logic, offsetof(SRegisters, A), 7, true}; // and
    table.opcode[0x49] = {logic, offsetof(SRegisters, A), 4, true}; // xor
    table.opcode[0xc9] = {compare, offsetof(SRegisters, A), 0, true};
    table.opcode[0xe0] = {compare, offsetof(SRegisters, X), 0, false};
    table.opcode[0xc0] = {compare, offsetof(SRegisters, Y), 0, false};
    table.opcode[0x1a] = {change, offsetof(SRegisters, A), 1, true};
    table.opcode[0x3a] = {change, offsetof(SRegisters, A), -1, true};
    table.opcode[0xe8] = {change, offsetof(SRegisters, X), 1, false};
    table.opcode[0xca] = {change, offsetof(SRegisters, X), -1, false};
    table.opcode[0xc8] = {change, offsetof(SRegisters, Y), 1, false};
    table.opcode[0x88] = {change, offsetof(SRegisters, Y), -1, false};
    table.opcode[0x0a] = {shift, offsetof(SRegisters, A), asl, true};
    table.opcode[0x4a] = {shift, offsetof(SRegisters, A), lsr, true};
    table.opcode[0x2a] = {shift, offsetof(SRegisters, A), rol, true};
    table.opcode[0x6a] = {shift, offsetof(SRegisters, A), ror, true};
    table.opcode[0xaa] = {transfer, offsetof(SRegisters, X), offsetof(SRegisters, A), false};
    table.opcode[0xa8] = {transfer, offsetof(SRegisters, Y), offsetof(SRegisters, A), false};
    table.opcode[0x8a] = {transfer, offsetof(SRegisters, A), offsetof(SRegisters, X), true};
    table.opcode[0x98] = {transfer, offsetof(SRegisters, A), offsetof(SRegisters, Y), true};
    table.opcode[0x9b] = {transfer, offsetof(SRegisters, Y), offsetof(SRegisters, X), false};
    table.opcode[0xbb] = {transfer, offsetof(SRegisters, X), offsetof(SRegisters, Y), false};
    table.opcode[0xba] = {transfer, offsetof(SRegisters, X), offsetof(SRegisters, S), false};
    table.opcode[0x18] = {set_flag, offsetof(SICPU, _Carry), 0, false};
    table.opcode[0x38] = {set_flag, offsetof(SICPU, _Carry), 1, false};
    table.opcode[0xb8] = {set_flag, offsetof(SICPU, _Overflow), 0, false};
    table.opcode[0xd8] = {clear_decimal, 0, 0, false};
    table.opcode[0xf8] = {set_decimal, 0, 0, false};
    table.opcode[0xea] = {nop, 0, 0, false};
    return table;
}
// Every opcode probes this table. Keep dispatch metadata in internal SRAM
// while the native code arena and cartridge ROM share PSRAM bandwidth.
DRAM_ATTR constexpr auto instructions = make_opcodes();

struct Block
{
    uintptr_t key;
    uint8 bytes;
    uint8 implied;
};

struct Emitter
{
    uint32 *next;

    void imm(unsigned opcode, unsigned funct, Register dest, Register src, int value)
    {
        *next++ = ((uint32(value) & 0xfff) << 20) | (src << 15) |
                  (funct << 12) | (dest << 7) | opcode;
    }

    void store(unsigned width, Register value, Register base, unsigned offset)
    {
        *next++ = ((offset >> 5) << 25) | (value << 20) | (base << 15) |
                  (width << 12) | ((offset & 31) << 7) | 0x23;
    }

    void logical(unsigned funct, Register dest, Register lhs, Register rhs)
    {
        *next++ = (rhs << 20) | (lhs << 15) | (funct << 12) | (dest << 7) | 0x33;
    }

    void subtract(Register dest, Register lhs, Register rhs)
    {
        *next++ = (0x20U << 25) | (rhs << 20) | (lhs << 15) | (dest << 7) | 0x33;
    }

    void constant(Register dest, unsigned value)
    {
        unsigned upper = (value + 0x800) & 0xfffff000;
        if (upper)
            *next++ = upper | (dest << 7) | 0x37;
        imm(0x13, 0, dest, upper ? dest : zero, int(value) - int(upper));
    }

    void nz(bool wide)
    {
        if (wide)
        {
            imm(0x13, 3, t1, t0, 1); // sltiu
            imm(0x13, 4, t1, t1, 1); // xori
            store(0, t1, a1, offsetof(SICPU, _Zero));
            imm(0x13, 5, t0, t0, 8); // srli
        }
        else
        {
            store(0, t0, a1, offsetof(SICPU, _Zero));
        }
        store(0, t0, a1, offsetof(SICPU, _Negative));
    }

    void truncate_word()
    {
        imm(0x13, 1, t0, t0, 16); // slli
        imm(0x13, 5, t0, t0, 16); // srli
    }
};

DRAM_ATTR static Block blocks[slot_count];
static uint32 *arena;
static bool disabled;

static void compile(Block &block, uint32 *code, uintptr_t key, const uint8 *rom,
                    unsigned limit, unsigned mode)
{
    struct Decoded
    {
        Opcode opcode;
        uint16 value;
        bool wide;
    };
    Decoded decoded[max_instructions];
    unsigned count = 0;
    unsigned bytes = 0;
    unsigned implied = 0;
    int last_nz = -1;
    int last_bus = -1;
    while (count < max_instructions && bytes < limit)
    {
        Opcode op = instructions.opcode[rom[bytes]];
        if (op.operation == unsupported)
            break;
        bool wide = !(mode & (op.accumulator ? MemoryFlag : IndexFlag));
        bool immediate = op.operation == load || op.operation == logic || op.operation == compare;
        unsigned length = immediate ? (wide ? 3 : 2) : 1;
        // The interpreter changes PCBase when the next PC reaches a map boundary.
        if (bytes + length >= limit)
            break;
        unsigned value = 0;
        if (immediate)
        {
            const uint8 *operand = rom + bytes + 1;
            value = wide ? operand[0] | (operand[1] << 8) : operand[0];
            last_bus = operand[wide ? 1 : 0];
        }
        if (immediate || op.operation == change || op.operation == shift || op.operation == transfer)
            last_nz = count;
        decoded[count++] = {op, static_cast<uint16>(value), wide};
        bytes += length;
        implied += !immediate;
    }
    // Cache short sequences as interpreter-only so common adjacent branches
    // do not repeatedly compile. Two guest instructions is the minimum.
    block = {key, 0, 0};
    if (count < 2)
        return;

    // No supported instruction reads N/Z or open bus. The dispatcher leaves
    // scheduled events outside the block, so only their final values escape.
    Emitter out{code};
    for (unsigned i = 0; i < count; ++i)
    {
        const auto [op, value, wide] = decoded[i];
        const bool write_nz = int(i) == last_nz;
        switch (op.operation)
        {
            case load:
            case logic:
            {
                out.constant(t0, value);
                if (op.operation == logic)
                {
                    out.imm(0x03, wide ? 5 : 4, t1, a0, op.offset); // lhu/lbu
                    out.logical(op.operand, t0, t1, t0);
                }
                out.store(wide, t0, a0, op.offset);
                if (write_nz)
                    out.nz(wide);
                break;
            }
            case compare:
            {
                out.constant(t1, value);
                out.imm(0x03, wide ? 5 : 4, t0, a0, op.offset);
                out.logical(3, t2, t0, t1); // sltu
                out.imm(0x13, 4, t2, t2, 1); // xori
                out.store(0, t2, a1, offsetof(SICPU, _Carry));
                if (write_nz)
                {
                    out.subtract(t0, t0, t1);
                    if (wide)
                        out.truncate_word();
                    out.nz(wide);
                }
                break;
            }
            case change:
            {
                out.imm(0x03, wide ? 5 : 4, t0, a0, op.offset); // lhu/lbu
                out.imm(0x13, 0, t0, t0, op.operand); // addi
                out.store(wide, t0, a0, op.offset);
                if (write_nz)
                {
                    if (wide)
                        out.truncate_word();
                    out.nz(wide);
                }
                break;
            }
            case shift:
            {
                const bool right = op.operand == lsr || op.operand == ror;
                const bool rotate = op.operand == rol || op.operand == ror;
                const int high_bit = wide ? 15 : 7;
                out.imm(0x03, wide ? 5 : 4, t0, a0, op.offset); // lhu/lbu
                out.imm(0x13, right ? 7 : 5, t1, t0, right ? 1 : high_bit); // andi/srli
                if (rotate)
                    out.imm(0x03, 4, t2, a1, offsetof(SICPU, _Carry)); // lbu
                out.store(0, t1, a1, offsetof(SICPU, _Carry));
                out.imm(0x13, right ? 5 : 1, t0, t0, 1); // srli/slli
                if (rotate)
                {
                    if (right)
                        out.imm(0x13, 1, t2, t2, high_bit); // slli
                    out.logical(6, t0, t0, t2); // or
                }
                out.store(wide, t0, a0, op.offset);
                if (write_nz)
                {
                    if (wide && !right)
                        out.truncate_word();
                    out.nz(wide);
                }
                break;
            }
            case transfer:
                out.imm(0x03, wide ? 5 : 4, t0, a0, op.operand); // lhu/lbu
                out.store(wide, t0, a0, op.offset);
                if (write_nz)
                    out.nz(wide);
                break;
            case set_flag:
                out.imm(0x13, 0, t0, zero, op.operand);
                out.store(0, t0, a1, op.offset);
                break;
            case clear_decimal:
            case set_decimal:
                out.imm(0x03, 4, t0, a0, offsetof(SRegisters, P)); // lbu
                out.imm(0x13, op.operation == set_decimal ? 6 : 7, t0, t0,
                        op.operation == set_decimal ? Decimal : ~Decimal);
                out.store(0, t0, a0, offsetof(SRegisters, P));
                break;
            case nop:
                break;
            case unsupported:
                break;
        }
    }
    if (last_bus >= 0)
    {
        out.constant(t0, last_bus);
        out.store(0, t0, a2, 0);
    }

    out.imm(0x67, 0, zero, ra, 0); // ret
    static_assert((max_instructions * 8 + 7 + 3) * sizeof(uint32) <= slot_bytes);
    size_t size = (reinterpret_cast<uintptr_t>(out.next) - reinterpret_cast<uintptr_t>(code)
                   + cache_line - 1) & ~(cache_line - 1);
    if (esp_cache_msync(code, size, ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_TYPE_DATA) != ESP_OK ||
        esp_cache_msync(code, size, ESP_CACHE_MSYNC_FLAG_DIR_M2C | ESP_CACHE_MSYNC_FLAG_TYPE_INST) != ESP_OK)
    {
        disabled = true;
        return;
    }
    asm volatile("fence.i" ::: "memory");
    block = {key, static_cast<uint8>(bytes), static_cast<uint8>(implied)};
}
}

static inline bool rg_snes_run_rv32_block(uint8 opcode)
{
    if (instructions.opcode[opcode].operation == unsupported || disabled ||
        Settings.SA1 || Settings.BS || Settings.ApplyCheats ||
        CPU.IRQLine || CPU.IRQExternal || CPU.InDMAorHDMA)
        return false;

    unsigned pc = Registers.PCw;
    unsigned page_bytes = MEMMAP_BLOCK_SIZE - (pc & MEMMAP_MASK);
    // Mirrored mappings of one ROM byte may end at different page boundaries.
    // Leave the entire maximum block length clear of the boundary.
    if (page_bytes <= max_instructions * 3)
        return false;
    const auto *rom = CPU.PCBase + pc;
    uintptr_t offset = reinterpret_cast<uintptr_t>(rom) - reinterpret_cast<uintptr_t>(Memory.ROM);
    if (offset >= Memory.CalculatedSize)
        return false;

    unsigned mode = CheckEmulation() ? MemoryFlag | IndexFlag : Registers.PL & (MemoryFlag | IndexFlag);
    uintptr_t key = ((offset + 1) << 2) | (mode >> 4);
    unsigned index = (key ^ (key >> 9) ^ (key >> 16)) & (slot_count - 1);
    Block &block = blocks[index];
    // Cached single instructions use the interpreter regardless of the
    // next event. Avoid computing the translation budget on that path.
    if (block.key == key && !block.bytes)
        return false;

    int32 deadline = std::min(CPU.NextEvent, Timings.NextIRQTimer);
    if (CPU.NMIPending)
        deadline = std::min(deadline, Timings.NMITriggerPos);
    int budget = deadline - CPU.Cycles;
    if (budget <= CPU.MemSpeed * 2)
        return false;
    if (!arena)
    {
#if defined(ESP_PLATFORM) && (!CONFIG_SPIRAM_XIP_FROM_PSRAM || CONFIG_SPIRAM_PRE_CONFIGURE_MEMORY_PROTECTION)
        disabled = true;
        return false;
#else
        arena = static_cast<uint32 *>(heap_caps_aligned_alloc(
            cache_line, slot_count * slot_bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        if (!arena)
        {
            disabled = true;
            return false;
        }
#endif
    }
    uint32 *code = arena + index * (slot_bytes / sizeof(uint32));
    if (block.key != key)
        compile(block, code, key, rom, std::min(page_bytes, unsigned(Memory.CalculatedSize - offset)), mode);
    int cycles = block.bytes * CPU.MemSpeed + block.implied * ONE_CYCLE;
    if (!block.bytes || cycles >= budget)
        return false;

    using NativeBlock = void (*)(SRegisters *, SICPU *, uint8 *);
    // Generated stores bypass the C++ alias analysis for SRegisters' unions.
    asm volatile("" ::: "memory");
    reinterpret_cast<NativeBlock>(code)(&Registers, &ICPU, &OpenBus);
    asm volatile("" ::: "memory");
    Registers.PCw += block.bytes;
    CPU.Cycles += cycles;
    return true;
}
