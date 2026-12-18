"""Check ESP32-P4 Snes9x tile, backdrop and resampler kernels."""

import argparse
from pathlib import Path
import subprocess
import tempfile


HARNESS = r"""
#include <cassert>
#include <cstdio>
#include <initializer_list>
#include "ppu_fast.h"
#define Resampler ReferenceResampler
#include "apu/resampler.h"
#undef Resampler
#undef __NEW_RESAMPLER_H
#include "resampler_fast.h"

static uint32_t random_word()
{
    static uint32_t state = 0x48f7ac09;
    state ^= state << 13;
    state ^= state >> 17;
    return state ^= state << 5;
}

template<unsigned Planes>
static void test_tiles()
{
    for (unsigned trial = 0; trial < 16384; ++trial)
    {
        uint8_t source[Planes * 8];
        for (auto &byte : source)
            byte = trial % 8 == 0 || (random_word() & 3) == 0 ? 0 : uint8_t(random_word());
        uint8_t expected[64];
        bool nonzero = false;
        for (unsigned y = 0; y < 8; ++y)
            for (unsigned x = 0; x < 8; ++x)
            {
                unsigned pixel = 0;
                for (unsigned bit = 0; bit < Planes; ++bit)
                    pixel |= ((source[(bit / 2) * 16 + y * 2 + bit % 2] >> (7 - x)) & 1) << bit;
                expected[y * 8 + x] = pixel;
                nonzero |= pixel != 0;
            }
        uint32_t result[18] = {};
        result[0] = result[17] = 0xcc55cc55;
        assert(RetroGoSnes::convert_tile<Planes>(source, result + 1) == nonzero);
        assert(std::memcmp(expected, result + 1, sizeof(expected)) == 0);
        assert(result[0] == 0xcc55cc55 && result[17] == 0xcc55cc55);
    }
}

static void test_backdrop()
{
    for (unsigned trial = 0; trial < 16384; ++trial)
    {
        alignas(4) uint8_t depth[276], expected_depth[276];
        uint16_t pixels[276], expected_pixels[276];
        for (unsigned i = 0; i < 276; ++i)
        {
            depth[i] = (trial % 4 == 0 || (trial % 4 > 1 && (random_word() & 7) != 0))
                ? 0 : uint8_t(1 + random_word() % 255);
            pixels[i] = random_word();
        }
        std::memcpy(expected_depth, depth, sizeof(depth));
        std::memcpy(expected_pixels, pixels, sizeof(pixels));
        const unsigned offset = trial % 8;
        const unsigned pixel_offset = (trial / 8) % 8;
        const unsigned count = random_word() % 257;
        const uint16_t color = random_word();
        for (unsigned i = 0; i < count; ++i)
            if (!expected_depth[offset + i])
            {
                expected_depth[offset + i] = 1;
                expected_pixels[pixel_offset + i] = color;
            }
        RetroGoSnes::draw_backdrop(pixels + pixel_offset, depth + offset, count, color);
        assert(std::memcmp(expected_depth, depth, sizeof(depth)) == 0);
        assert(std::memcmp(expected_pixels, pixels, sizeof(pixels)) == 0);
    }
}

static void test_resampler()
{
    const double rates[] = {1, 32040.0 / 32000, 44100.0 / 32000, 32040.0 / 48000, 0.25, 2.125};
    for (int capacity : {14, 138, 1024})
    {
        Resampler fast(capacity);
        ReferenceResampler reference(capacity);
        for (double rate : rates)
        {
            fast.clear();
            reference.clear();
            fast.time_ratio(rate);
            reference.time_ratio(rate);
            for (unsigned i = 0; i < 200000; ++i)
            {
                const int16_t left = random_word(), right = random_word();
                fast.push_sample(left, right);
                reference.push_sample(left, right);
                assert(fast.end == reference.end && fast.avail() == reference.avail());
                const int samples = 2 * (1 + (random_word() & 7));
                if (fast.avail() < samples)
                    continue;
                int16_t output[16] = {}, expected[16] = {};
                fast.read(output, samples);
                reference.read(expected, samples);
                assert(std::memcmp(output, expected, sizeof(output)) == 0);
                assert(fast.start == reference.start && fast.r_frac == reference.r_frac);
                assert(std::memcmp(fast.r_left, reference.r_left, sizeof(fast.r_left)) == 0);
                assert(std::memcmp(fast.r_right, reference.r_right, sizeof(fast.r_right)) == 0);
            }
        }
    }
}

template<bool flip_x>
static void test_flipped_tiles()
{
    uint16_t palette[256];
    for (auto &color : palette)
        color = random_word();
    for (unsigned trial = 0; trial < 4096; ++trial)
    {
        constexpr unsigned pitch = 12;
        alignas(4) uint8_t tile[64], depth[8 * pitch], expected_depth[8 * pitch];
        alignas(4) uint16_t pixels[8 * pitch], expected_pixels[8 * pitch];
        for (auto &index : tile)
            index = trial & 1 ? random_word() & 3 : random_word();
        for (unsigned i = 0; i < 8 * pitch; ++i)
        {
            expected_depth[i] = depth[i] = random_word() & 127;
            expected_pixels[i] = pixels[i] = random_word();
        }
        const unsigned start = random_word() & 7;
        const unsigned count = 1 + random_word() % (8 - start);
        const bool flip_y = trial & 2;
        for (unsigned y = 0; y < count; ++y)
            for (unsigned x = 0; x < 8; ++x)
            {
                const unsigned row = flip_y ? 7 - start - y : start + y;
                const unsigned index = tile[8 * row + (flip_x ? 7 - x : x)];
                const unsigned pos = y * pitch + x;
                if (index && depth[pos] < 64)
                {
                    expected_pixels[pos] = palette[index];
                    expected_depth[pos] = 17;
                }
            }
        RetroGoSnes::draw_tile_rows<flip_x>(pixels, depth, tile, palette, pitch,
            start * 8, count, flip_y, 0xbfbfbfbfu, 0x11111111u);
        assert(std::memcmp(depth, expected_depth, sizeof(depth)) == 0);
        assert(std::memcmp(pixels, expected_pixels, sizeof(pixels)) == 0);
    }
}

static void test_tile_rows()
{
    uint16_t palette[256];
    for (auto &color : palette)
        color = random_word();
    for (unsigned trial = 0; trial < 16384; ++trial)
    {
        alignas(4) uint8_t indices[8], depth[8], expected_depth[8];
        alignas(4) uint16_t pixels[8], expected_pixels[8];
        const uint8_t priority = (random_word() & 63) + 1;
        const uint8_t written = (random_word() & 63) + 1;
        for (unsigned x = 0; x < 8; ++x)
        {
            indices[x] = trial & 1 ? random_word() & 3 : (random_word() & 15) + 1;
            expected_depth[x] = depth[x] = trial & 2 ? random_word() & 127 : 0;
            expected_pixels[x] = pixels[x] = random_word();
            if (indices[x] && priority > depth[x])
            {
                expected_pixels[x] = palette[indices[x]];
                expected_depth[x] = written;
            }
        }
        RetroGoSnes::draw_tile_row(pixels, depth, indices, palette,
                                   0x80808080U | (priority - 1) * 0x01010101U,
                                   written * 0x01010101U);
        assert(std::memcmp(depth, expected_depth, sizeof(depth)) == 0);
        assert(std::memcmp(pixels, expected_pixels, sizeof(pixels)) == 0);
    }
}

int main()
{
    test_tiles<2>();
    test_tiles<4>();
    test_tile_rows();
    test_flipped_tiles<false>();
    test_flipped_tiles<true>();
    test_backdrop();
    test_resampler();
    std::puts("PASS 32768 planar tiles, 16384 priority rows, 8192 tile orientations, 16384 backdrop spans and exact PCM at six rates");
}
"""


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="c++")
    parser.add_argument("--cmake", default="cmake")
    args = parser.parse_args()
    port = Path(__file__).resolve().parents[1] / "retro-core/components/snes9x-full"
    with tempfile.TemporaryDirectory() as directory:
        temp = Path(directory)
        script = temp / "prepare.cmake"
        script.write_text(f"""
include("{(port / 'resampler_fast.cmake').as_posix()}")
include("{(port / 'ppu_fast.cmake').as_posix()}")
file(READ "{(port / 'upstream/apu/resampler.h').as_posix()}" source)
rg_snes_prepare_resampler(source)
file(WRITE "{(temp / 'resampler_fast.h').as_posix()}" "${{source}}")
file(READ "{(port / 'upstream/tileimpl.h').as_posix()}" tiles)
rg_snes_prepare_tile_impl(tiles)
file(WRITE "{(temp / 'tileimpl.h').as_posix()}" "${{tiles}}")
""")
        subprocess.run([args.cmake, "-P", str(script)], check=True)
        tiles = (temp / "tileimpl.h").read_text()
        assert tiles.count("RetroGoSnes::draw_tile_rows<") == 1
        assert tiles.index("struct DrawTile16") < tiles.index("RetroGoSnes::draw_tile_rows<") < tiles.index("struct DrawClippedTile16")
        source = temp / "kernels.cpp"
        source.write_text(HARNESS)
        exe = temp / "kernels.exe"
        command = [args.cxx] + (["c++"] if Path(args.cxx).stem == "zig" else [])
        subprocess.run(command + ["-std=c++17", "-O2", "-UNDEBUG", "-I", str(port),
                                  "-I", str(port / "upstream"), str(source), "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True)


if __name__ == "__main__":
    main()
