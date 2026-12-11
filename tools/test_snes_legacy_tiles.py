"""Check Snes9x tile cache reuse and invalidation against scalar planar decoding."""

import argparse
from pathlib import Path
import subprocess
import tempfile


SRC = Path(__file__).resolve().parents[1] / "retro-core/components/snes9x/src"


def section(name, start, end):
    text = (SRC / name).read_text(encoding="utf-8")
    pos = text.index(start)
    return text[pos:text.index(end, pos)]


PRELUDE = """
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#define INLINE inline
"""

STUB = """
static uint8_t vram[65536];
static _Alignas(4) uint8_t decoded[TILE_CACHE_COUNT * 64];
static uint8_t tags[TILE_CACHE_COUNT];
static uint16_t palette[256];
static struct { uint8_t *VRAM; } Memory = {vram};
static struct {
    uint8_t *TileCache, *TileCached;
    uint16_t *DirectColors, *ScreenColors;
} IPPU = {decoded, tags, palette, palette};

static struct {
    unsigned TileAddress, NameSelect, TileShift, BitShift, PaletteMask,
             PaletteShift, StartPalette, DirectColourMode;
    uint8_t *Buffer, *Buffered;
} BG;

static unsigned conversions;
static struct { uint8_t *S, *DB; unsigned Z1, Z2; } GFX;
#include "tile.h"
"""

RUNNER = """
static void read_tile(unsigned Tile, uint8_t *pixels)
{
    TILE_PREAMBLE_VARS();
    TILE_PREAMBLE_CODE();
    memcpy(pixels, pCache, 64);
}

static void compare_tile(unsigned depth, unsigned index)
{
    uint8_t pixels[64] = {0};
    SelectTileCache(depth);
    BG.TileShift = 4 + depth;
    BG.BitShift = 2 << depth;
    BG.TileAddress = (index & ~1023U) << BG.TileShift;
    read_tile(index & 1023, pixels);
    const uint8_t *src = vram + (index << BG.TileShift);

    for (unsigned y = 0; y < 8; ++y)
        for (unsigned x = 0; x < 8; ++x) {
            unsigned color = 0;
            for (unsigned p = 0; p < BG.BitShift; ++p)
                color |= ((src[(p / 2) * 16 + y * 2 + (p & 1)] >> (7 - x)) & 1) << p;
            assert(pixels[y * 8 + x] == color);
        }
}

int main(void)
{
    for (unsigned repeat = 0; repeat < 64; ++repeat)
        for (unsigned depth = 0; depth < 3; ++depth)
            compare_tile(depth, 5);
    assert(conversions == 3);

    for (unsigned depth = 0; depth < 3; ++depth) {
        unsigned addr = 5 << (4 + depth);
        vram[addr] = 0x80 >> depth;
        InvalidateTileCache(addr);
    }
    for (unsigned repeat = 0; repeat < 64; ++repeat)
        for (unsigned depth = 0; depth < 3; ++depth)
            compare_tile(depth, 5);
    assert(conversions == 6);

    for (unsigned addr = 0; addr < 65536; ++addr) {
        unsigned i2 = addr >> 4;
        unsigned i4 = TILE_CACHE_4BIT + (addr >> 5);
        unsigned i8 = TILE_CACHE_8BIT + (addr >> 6);
        tags[i2] = tags[i4] = tags[i8] = 1;
        InvalidateTileCache(addr);
        assert(!tags[i2] && !tags[i4] && !tags[i8]);
    }

    uint32_t state = 0x1bd56d12;
    for (unsigned trial = 0; trial < 8192; ++trial) {
        state ^= state << 13;
        state ^= state >> 17;
        state ^= state << 5;
        unsigned addr = state & 65535;
        vram[addr] = state >> 16;
        InvalidateTileCache(addr);
        for (unsigned depth = 0; depth < 3; ++depth)
            compare_tile(depth, addr >> (4 + depth));
    }
    for (unsigned trial = 0; trial < 65536; ++trial)
    {
        uint16_t screen[8];
        uint8_t depth[8];
        _Alignas(4) uint8_t pixels[4];
        for (unsigned n = 0; n < 8; ++n)
        {
            palette[n] = 1000 + n;
            screen[n] = 42;
            depth[n] = (trial >> (n + 2)) & 15;
        }
        for (unsigned n = 0; n < 4; ++n)
            pixels[n] = (trial >> (n * 3)) & 7;
        const unsigned offset = trial % 5;
        const bool flipped = (trial & 16) != 0;
        GFX.S = (uint8_t *)screen; GFX.DB = depth; GFX.Z1 = (trial >> 12); GFX.Z2 = 19;
        write_pixels_s3(offset, pixels, palette, flipped);
        for (unsigned n = 0; n < 8; ++n)
        {
            const unsigned old_depth = (trial >> (n + 2)) & 15;
            unsigned pixel = 0;
            if (n >= offset && n < offset + 4 && GFX.Z1 > old_depth)
                pixel = pixels[flipped ? 3 - (n - offset) : n - offset];
            assert(screen[n] == (pixel ? palette[pixel] : 42));
            assert(depth[n] == (pixel ? GFX.Z2 : old_depth));
        }
    }
    puts("PASS: mixed-depth blank tile reuse, all VRAM invalidations and 24576 decoded tiles");
    puts("PASS: 65536 Xtensa tile composition cases with flips, transparency and priority");
    return 0;
}
"""


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cc", default="cc")
    args = parser.parse_args()

    decode = section("tile.c", "static const uint32_t odd", "#define PLOT_PIXEL")
    decode = decode.replace("   uint8_t* tp = &Memory.VRAM", "   ++conversions;\n   uint8_t* tp = &Memory.VRAM")
    assert "++conversions;" in decode
    source = (PRELUDE + section("ppu.h", "#define TILE_2BIT", "#define PPU_H_BEAM_IRQ_SOURCE")
              + section("gfx.h", "#define TILE_CACHE_READY", "typedef struct")
              + STUB + decode
              + section("tile.c", "static INLINE void write_pixels_s3", "\n#endif")
              + section("gfx.c", "static INLINE void SelectTileCache", "RG_EMULATOR_IRAM_ATTR static void DrawOBJS")
              + section("ppu.h", "static INLINE void InvalidateTileCache", "static INLINE void REGISTER_2118(")
              + RUNNER)
    with tempfile.TemporaryDirectory() as directory:
        path = Path(directory)
        (path / "test.c").write_text(source, encoding="utf-8")
        binary = path / "test.exe"
        command = [args.cc]
        if Path(args.cc).stem.lower() == "zig":
            command.append("cc")
        subprocess.run(command + ["-std=gnu11", "-O2", "-UNDEBUG", "-I", str(SRC),
                                  str(path / "test.c"), "-o", str(binary)], check=True)
        subprocess.run([str(binary)], check=True)


if __name__ == "__main__":
    main()
