if(NOT CONFIG_RG_SNES_EMULATOR_FULL)
    # IDF expands dependencies once before Kconfig is available. Older SDKs
    # used with the legacy SNES core may not have esp_mm.
    if(EXISTS "$ENV{IDF_PATH}/components/esp_mm/CMakeLists.txt")
        idf_component_register(PRIV_REQUIRES esp_mm)
    else()
        idf_component_register()
    endif()
    return()
endif()

option(RG_SNES_PROFILE "Log Snes9x frame timings on the serial console" OFF)
set(upstream "${CMAKE_CURRENT_LIST_DIR}/upstream")
if(NOT EXISTS "${upstream}/cpuexec.cpp")
    message(FATAL_ERROR "Snes9x sources missing. Run git submodule update --init retro-core/components/snes9x-full/upstream")
endif()

set(dsp_source_path "${upstream}/apu/bapu/dsp/sdsp.cpp")
set(core_sources
    apu/apu.cpp apu/bapu/smp/smp.cpp apu/bapu/smp/smp_state.cpp
    bml.cpp bsx.cpp c4.cpp c4emu.cpp cheats.cpp cheats2.cpp clip.cpp controls.cpp cpu.cpp
    cpuexec.cpp cpuops.cpp crosshairs.cpp dma.cpp dsp.cpp dsp1.cpp dsp2.cpp dsp3.cpp dsp4.cpp
    fscompat.cpp fxemu.cpp fxinst.cpp gfx.cpp globals.cpp memmap.cpp movie.cpp msu1.cpp
    obc1.cpp ppu.cpp sa1.cpp sa1cpu.cpp sdd1.cpp
    sdd1emu.cpp screenshot.cpp seta.cpp seta010.cpp seta011.cpp seta018.cpp sha256.cpp
    snapshot.cpp snes9x.cpp spc7110.cpp srtc.cpp stream.cpp tile.cpp
    tileimpl-h2x1.cpp tileimpl-n1x1.cpp tileimpl-n2x1.cpp)
list(TRANSFORM core_sources PREPEND "${upstream}/")

if(CONFIG_IDF_TARGET_ESP32P4)
    include(ppu_fast.cmake)
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${upstream}/tileimpl.h")
    file(READ "${upstream}/tileimpl.h" tile_header)
    rg_snes_prepare_tile_impl(tile_header)
    file(CONFIGURE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/rg_snes_tileimpl.h" CONTENT "${tile_header}" @ONLY)
    foreach(tile_file IN ITEMS tile.cpp tileimpl-n1x1.cpp tileimpl-n2x1.cpp tileimpl-h2x1.cpp)
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${upstream}/${tile_file}")
        file(READ "${upstream}/${tile_file}" tile_source)
        if(tile_file STREQUAL "tile.cpp")
            rg_snes_prepare_tile_source(tile_source)
        else()
            string(REPLACE "#include \"tileimpl.h\"" "#include \"rg_snes_tileimpl.h\"" tile_source "${tile_source}")
        endif()
        file(CONFIGURE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/${tile_file}" CONTENT "${tile_source}" @ONLY)
        list(REMOVE_ITEM core_sources "${upstream}/${tile_file}")
        list(APPEND core_sources "${CMAKE_CURRENT_BINARY_DIR}/${tile_file}")
    endforeach()
endif()

if(CONFIG_IDF_TARGET_ESP32P4)
    # Both callers only need to know whether the counter remainder is zero.
    # Keep the original rates and phase offsets, with a multiply/compare in
    # place of runtime division for each active envelope and noise clock.
    set(dsp_core_path "${upstream}/apu/bapu/dsp/SPC_DSP.cpp")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${dsp_core_path}" "${dsp_source_path}")
    file(READ "${dsp_core_path}" dsp_core)
    set(counter_remainder "return ((unsigned) m.counter + counter_offsets [rate]) % counter_rates [rate];")
    string(REGEX MATCHALL "read_counter\\(" counter_uses "${dsp_core}")
    list(LENGTH counter_uses counter_use_count)
    string(FIND "${dsp_core}" "${counter_remainder}" counter_at)
    if(NOT counter_use_count EQUAL 3 OR counter_at EQUAL -1)
        message(FATAL_ERROR "The Snes9x DSP counter no longer matches upstream")
    endif()
    string(REPLACE "#include \"../../../snes9x.h\"" "#include \"snes9x.h\"" dsp_core "${dsp_core}")
    string(REPLACE "static unsigned const counter_rates" "static constexpr unsigned counter_rates" dsp_core "${dsp_core}")
    string(REPLACE "${counter_remainder}"
        "static constexpr SnesDspCounterMultipliers<32> multipliers(counter_rates);\n\treturn !snes_dsp_counter_due(unsigned(m.counter) + counter_offsets[rate], multipliers.values[rate]);"
        dsp_core "${dsp_core}")
    include(dsp_fast.cmake)
    rg_snes_prepare_dsp(dsp_core)
    set(dsp_header_path "${upstream}/apu/bapu/dsp/SPC_DSP.h")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${dsp_header_path}")
    file(READ "${dsp_header_path}" dsp_header)
    rg_snes_prepare_dsp_header(dsp_header)
    # Match the namespace and include guard in bapu/snes/snes.hpp.
    set(dsp_override "${CMAKE_CURRENT_BINARY_DIR}/rg_spc_dsp.h")
    file(CONFIGURE OUTPUT "${dsp_override}"
        CONTENT "#include \"snes9x.h\"\n#include \"msu1.h\"\nnamespace SNES {\n${dsp_header}\n}\n" @ONLY)
    file(READ "${dsp_source_path}" dsp_source)
    string(REPLACE "#include \"../snes/snes.hpp\"" "#include \"snes/snes.hpp\"\n#include \"dsp_counter.h\"" dsp_source "${dsp_source}")
    if(RG_SNES_PROFILE)
        string(PREPEND dsp_source "#include \"snes_profile.h\"\n")
        string(REPLACE "void SPC_DSP::run( int clocks_remain )\n{"
            "void SPC_DSP::run( int clocks_remain )\n{\n\tSnesProfileScope profile(snes_profile_dsp);"
            dsp_core "${dsp_core}")
    endif()
    file(CONFIGURE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/rg_spc_dsp.inc" CONTENT "${dsp_core}" @ONLY)
    string(REPLACE "#include \"SPC_DSP.cpp\"" "#include \"rg_spc_dsp.inc\"" dsp_source "${dsp_source}")
    set(dsp_source_path "${CMAKE_CURRENT_BINARY_DIR}/sdsp.cpp")
    file(CONFIGURE OUTPUT "${dsp_source_path}" CONTENT "${dsp_source}" @ONLY)
    set_source_files_properties("${dsp_source_path}" PROPERTIES
        INCLUDE_DIRECTORIES "${upstream}/apu/bapu;${upstream}/apu/bapu/dsp")
endif()
list(APPEND core_sources "${dsp_source_path}")

# The fork checks the libc spelling of the byte-order macro, which this
# Newlib toolchain omits. Keep little-endian register layout and use the
# core's bytewise accesses for unaligned cartridge data.
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${upstream}/port.h")
file(READ "${upstream}/port.h" port_header)
string(REPLACE "__BYTE_ORDER ==" "__BYTE_ORDER__ ==" port_header "${port_header}")
string(REPLACE "#define FAST_LSB_WORD_ACCESS" "" port_header "${port_header}")
set(port_header_path "${CMAKE_CURRENT_BINARY_DIR}/rg_snes9x_port.h")
file(CONFIGURE OUTPUT "${port_header_path}" CONTENT "${port_header}" @ONLY)

# Newlib's uint32_t is unsigned long on this RV32 toolchain. Match the
# decoder cursor reference to the type its BPS and UPS callers use.
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${upstream}/memmap.cpp")
file(READ "${upstream}/memmap.cpp" memmap_source)
string(REPLACE "XPSdecode (const uint8 *data, unsigned &addr" "XPSdecode (const uint8 *data, uint32 &addr"
    memmap_source "${memmap_source}")
if(CONFIG_IDF_TARGET_ESP32P4)
    # CMemory is a singleton. Separate its hot maps from the large PSRAM object
    # while preserving their array types and the upstream mapping code.
    set(memory_header_path "${upstream}/memmap.h")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${memory_header_path}")
    file(READ "${memory_header_path}" memory_header)
    foreach(map IN ITEMS Map WriteMap)
        set(declaration "\tuint8\t*${map}[MEMMAP_NUM_BLOCKS];")
        string(FIND "${memory_header}" "${declaration}" declaration_at)
        if(declaration_at EQUAL -1)
            message(FATAL_ERROR "The Snes9x ${map} declaration no longer matches upstream")
        endif()
        string(REPLACE "${declaration}" "\tstatic uint8 *${map}[MEMMAP_NUM_BLOCKS];"
            memory_header "${memory_header}")
        string(APPEND memmap_source "\nuint8 *CMemory::${map}[MEMMAP_NUM_BLOCKS];\n")
    endforeach()
    set(memory_header_path "${CMAKE_CURRENT_BINARY_DIR}/rg_snes_memmap.h")
    string(PREPEND memory_header "#include \"snes9x.h\"\n#include \"65c816.h\"\n")
    file(CONFIGURE OUTPUT "${memory_header_path}" CONTENT "${memory_header}" @ONLY)
endif()
file(CONFIGURE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/memmap.cpp" CONTENT "${memmap_source}" @ONLY)
list(REMOVE_ITEM core_sources "${upstream}/memmap.cpp")
list(APPEND core_sources "${CMAKE_CURRENT_BINARY_DIR}/memmap.cpp")

# The single-threaded renderer uses this scratch table only for rotated sprite
# priority. Keep it in the component's PSRAM BSS rather than in the main task's
# stack frame, which the compiler reserves even for normal sprite priority.
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${upstream}/gfx.cpp")
file(READ "${upstream}/gfx.cpp" gfx_source)
set(obj_scratch "uint8 OBJOnLine[SNES_HEIGHT_EXTENDED][128];")
string(FIND "${gfx_source}" "${obj_scratch}" obj_scratch_at)
if(obj_scratch_at EQUAL -1)
    message(FATAL_ERROR "The Snes9x sprite scratch buffer no longer matches upstream")
endif()
string(REPLACE "${obj_scratch}" "static ${obj_scratch}" gfx_source "${gfx_source}")
# DrawOBJS stops at the first unused slot. Write one terminator after each
# sprite list is built and bound the read before indexing a full list.
string(REPLACE "\n\t\t\tfor (int j = 0; j < sprite_limit; j++)\n\t\t\t\tGFX.OBJLines[i].OBJ[j].Sprite = -1;" ""
    gfx_source "${gfx_source}")
string(REPLACE "\t\tfor (int Y = 1; Y < SNES_HEIGHT_EXTENDED; Y++)"
    "\t\tfor (int Y = 0; Y < SNES_HEIGHT_EXTENDED; Y++)\n\t\t\tif (LineOBJ[Y] < sprite_limit)\n\t\t\t\tGFX.OBJLines[Y].OBJ[LineOBJ[Y]].Sprite = -1;\n\n\t\tfor (int Y = 1; Y < SNES_HEIGHT_EXTENDED; Y++)"
    gfx_source "${gfx_source}")
string(REPLACE "for (int S = GFX.OBJLines[Y].OBJ[I].Sprite; S >= 0 && I < sprite_limit; S = GFX.OBJLines[Y].OBJ[++I].Sprite)\n\t\t{"
    "for (; I < sprite_limit; ++I)\n\t\t{\n\t\t\tint S = GFX.OBJLines[Y].OBJ[I].Sprite;\n\t\t\tif (S < 0)\n\t\t\t\tbreak;"
    gfx_source "${gfx_source}")

# Progressive modes only address the first half of each depth buffer.
# If a register write switches to double-height during rendering, clear
# the additional rows before the renderer can address them.
string(REPLACE "memset(GFX.ZBuffer, 0, GFX.ScreenSize);\n\t\tmemset(GFX.SubZBuffer, 0, GFX.ScreenSize);"
    "const size_t depth_bytes = GFX.PPL * SNES_HEIGHT_EXTENDED;\n\t\tmemset(GFX.ZBuffer, 0, depth_bytes);\n\t\tmemset(GFX.SubZBuffer, 0, depth_bytes);"
    gfx_source "${gfx_source}")
string(REPLACE "IPPU.DoubleHeightPixels = TRUE;\n\t\t\tIPPU.RenderedScreenHeight"
    "if (GFX.PPL == GFX.RealPPL)\n\t\t\t{\n\t\t\t\tconst size_t half = GFX.ScreenSize / 2;\n\t\t\t\tmemset(GFX.ZBuffer + half, 0, half);\n\t\t\t\tmemset(GFX.SubZBuffer + half, 0, half);\n\t\t\t}\n\t\t\tIPPU.DoubleHeightPixels = TRUE;\n\t\t\tIPPU.RenderedScreenHeight"
    gfx_source "${gfx_source}")
if(CONFIG_IDF_TARGET_ESP32P4)
    # The subscreen's depth is unused until a span renders it or reads it for
    # color math. Avoid a frame-sized PSRAM clear on ordinary opaque frames.
    set(sub_start "\t\tmemset(GFX.SubZBuffer, 0, depth_bytes);")
    set(sub_extra "\t\t\t\tmemset(GFX.SubZBuffer + half, 0, half);")
    set(sub_render "\t\tif (PPU.BGMode == 5 || PPU.BGMode == 6 || IPPU.PseudoHires ||")
    foreach(anchor IN ITEMS sub_start sub_extra sub_render)
        string(FIND "${gfx_source}" "${${anchor}}" found)
        if(found EQUAL -1)
            message(FATAL_ERROR "The Snes9x subscreen depth hook no longer matches upstream")
        endif()
    endforeach()
    string(REPLACE "void S9xStartScreenRefresh (void)" "static bool sub_depth_cleared;\n\nvoid S9xStartScreenRefresh (void)"
        gfx_source "${gfx_source}")
    string(REPLACE "${sub_start}" "\t\tsub_depth_cleared = false;" gfx_source "${gfx_source}")
    string(REPLACE "${sub_extra}" "\t\t\t\tif (sub_depth_cleared)\n\t\t\t\t\tmemset(GFX.SubZBuffer + half, 0, half);"
        gfx_source "${gfx_source}")
    set(sub_clear [=[
		if (!sub_depth_cleared && (PPU.BGMode == 5 || PPU.BGMode == 6 || IPPU.PseudoHires ||
		                           (Memory.FillRAM[0x2131] & 0x3f)))
		{
			memset(GFX.SubZBuffer, 0, GFX.PPL * SNES_HEIGHT_EXTENDED);
			sub_depth_cleared = true;
		}

]=])
    string(REPLACE "${sub_render}" "${sub_clear}${sub_render}" gfx_source "${gfx_source}")
endif()

set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${upstream}/apu/apu.cpp" "${upstream}/apu/bapu/smp/smp.cpp")
file(READ "${upstream}/apu/apu.cpp" apu_source)
# Deliver audio in 4 ms batches at 32 kHz. Keep scanline DSP timing unchanged.
string(REPLACE "APU_SAMPLE_BLOCK       = 48;" "APU_SAMPLE_BLOCK       = 256;" apu_source "${apu_source}")
if(CONFIG_IDF_TARGET_ESP32P4)
    set(apu_clock "    int cycles = S9xAPUGetClock(CPU.Cycles);\n    spc::remainder = S9xAPUGetClockRemainder(CPU.Cycles);")
    string(FIND "${apu_source}" "${apu_clock}" apu_at)
    if(apu_at EQUAL -1)
        message(FATAL_ERROR "The Snes9x APU clock calculation no longer matches upstream")
    endif()
    string(REPLACE "${apu_clock}" [=[
    const uint32 clocks = spc::ratio_numerator * (CPU.Cycles - spc::reference_time) + spc::remainder;
    int32 cycles;
    // Keep GCC from emitting a second divider instruction for the remainder.
    asm("divu %0, %1, %2" : "=r" (cycles) : "r" (clocks), "r" (spc::ratio_denominator));
    spc::remainder = clocks - cycles * spc::ratio_denominator;]=]
        apu_source "${apu_source}")
endif()
if(RG_SNES_PROFILE)
    string(REPLACE "void S9xUpdateScreen (void)\n{" "void S9xUpdateScreen (void)\n{\n\tSnesProfileScope profile(snes_profile_ppu);" gfx_source "${gfx_source}")
    string(PREPEND gfx_source "#include \"snes_profile.h\"\n")
    string(REPLACE "void S9xAPUEndScanline(void)\n{" "void S9xAPUEndScanline(void)\n{\n    SnesProfileScope profile(snes_profile_apu);" apu_source "${apu_source}")
    string(REPLACE "    SNES::smp.enter();"
        "    {\n        SnesProfileScope profile(snes_profile_spc);\n        SNES::smp.enter();\n    }" apu_source "${apu_source}")
    string(PREPEND apu_source "#include \"snes_profile.h\"\n")
endif()
file(CONFIGURE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/apu.cpp" CONTENT "${apu_source}" @ONLY)
list(REMOVE_ITEM core_sources "${upstream}/apu/apu.cpp")
list(APPEND core_sources "${CMAKE_CURRENT_BINARY_DIR}/apu.cpp")

# The SPC700 and DSP share this RAM and access it on every instruction and
# sample. Prefer internal memory and fall back to PSRAM when it is fragmented.
file(READ "${upstream}/apu/bapu/smp/smp.cpp" smp_source)
string(PREPEND smp_source "#include \"esp_heap_caps.h\"\n#include <cstdlib>\n")
string(REPLACE "apuram = new uint8[64 * 1024];"
    "apuram = static_cast<uint8 *>(heap_caps_malloc(64 * 1024, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));\n  if (!apuram)\n    apuram = static_cast<uint8 *>(heap_caps_malloc(64 * 1024, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));\n  if (!apuram)\n    std::abort();"
    smp_source "${smp_source}")
string(REPLACE "delete[] apuram;" "heap_caps_free(apuram);" smp_source "${smp_source}")
if(CONFIG_IDF_TARGET_ESP32P4)
    set(smp_core_path "${upstream}/apu/bapu/smp/core.cpp")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${smp_core_path}")
    include(smp_clock.cmake)
    file(READ "${smp_core_path}" smp_core)
    rg_snes_batch_smp(smp_source smp_core "${upstream}/apu/bapu/smp")
    file(CONFIGURE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/rg_smp_core.inc" CONTENT "${smp_core}" @ONLY)
endif()
file(CONFIGURE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/smp.cpp" CONTENT "${smp_source}" @ONLY)
list(REMOVE_ITEM core_sources "${upstream}/apu/bapu/smp/smp.cpp")
list(APPEND core_sources "${CMAKE_CURRENT_BINARY_DIR}/smp.cpp")
set_source_files_properties("${CMAKE_CURRENT_BINARY_DIR}/smp.cpp"
    PROPERTIES INCLUDE_DIRECTORIES "${upstream}/apu/bapu/smp")

file(CONFIGURE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/gfx.cpp" CONTENT "${gfx_source}" @ONLY)
list(REMOVE_ITEM core_sources "${upstream}/gfx.cpp")
list(APPEND core_sources "${CMAKE_CURRENT_BINARY_DIR}/gfx.cpp")

if(CONFIG_IDF_TARGET_ESP32P4 OR CONFIG_RG_SNES_RV32_JIT)
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${upstream}/cpuexec.cpp")
    file(READ "${upstream}/cpuexec.cpp" cpu_source)
    if(CONFIG_RG_SNES_RV32_JIT)
        set(fetch "Op = CPU.PCBase[Registers.PCw];")
        string(FIND "${cpu_source}" "${fetch}" hook)
        if(hook EQUAL -1)
            message(FATAL_ERROR "The Snes9x RV32 dispatch hook no longer matches upstream")
        endif()
        string(REPLACE "${fetch}" "${fetch}\n\t\t\t\tif (rg_snes_run_rv32_block(Op))\n\t\t\t\t\tcontinue;"
            cpu_source "${cpu_source}")
        string(REPLACE "#include \"movie.h\"" "#include \"movie.h\"\n#include \"rv32_jit.inc\"" cpu_source "${cpu_source}")
    endif()
    if(CONFIG_IDF_TARGET_ESP32P4)
        include(cpu_fast.cmake)
        rg_snes_prepare_cpu(cpu_source)
        # 65C816 instructions are at most four bytes. Avoid loading the
        # opcode-length table until a fetch is close to a mapping boundary.
        set(boundary "if ((Registers.PCw & MEMMAP_MASK) + ICPU.S9xOpLengths[Op] >= MEMMAP_BLOCK_SIZE)")
        string(FIND "${cpu_source}" "${boundary}" boundary_at)
        if(boundary_at EQUAL -1)
            message(FATAL_ERROR "The Snes9x opcode boundary check no longer matches upstream")
        endif()
        string(REPLACE "${boundary}"
            "const unsigned page_offset = Registers.PCw & MEMMAP_MASK;\n\t\t\tif (page_offset >= MEMMAP_BLOCK_SIZE - 4 && page_offset + ICPU.S9xOpLengths[Op] >= MEMMAP_BLOCK_SIZE)"
            cpu_source "${cpu_source}")
    endif()
    file(CONFIGURE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/cpuexec.cpp"
        CONTENT "${cpu_source}" @ONLY)
    list(REMOVE_ITEM core_sources "${upstream}/cpuexec.cpp")
    list(APPEND core_sources "${CMAKE_CURRENT_BINARY_DIR}/cpuexec.cpp")
endif()

idf_component_register(SRCS ${core_sources} INCLUDE_DIRS upstream "." PRIV_INCLUDE_DIRS "upstream/apu"
    PRIV_REQUIRES esp_mm LDFRAGMENTS linker.lf)
rg_setup_compile_options(-O2 -Wno-error=format -DRIGHTSHIFT_IS_SAR)
target_include_directories(${COMPONENT_LIB} PUBLIC "${CMAKE_CURRENT_BINARY_DIR}")
target_compile_options(${COMPONENT_LIB} PRIVATE -include "${port_header_path}")
if(CONFIG_IDF_TARGET_ESP32P4)
    target_compile_options(${COMPONENT_LIB} PRIVATE "SHELL:-include \"${memory_header_path}\"")
endif()
target_compile_definitions(${COMPONENT_LIB} PUBLIC HAVE_STDINT_H)
if(RG_SNES_PROFILE)
    target_compile_definitions(${COMPONENT_LIB} PUBLIC RG_SNES_PROFILE=1)
endif()

# The DSP mixes eight voices and echo on each audio sample.
set_source_files_properties("${dsp_source_path}" PROPERTIES COMPILE_OPTIONS "-O3")

# Keep the ROM loader and state serialization compact to leave space for hot paths.
set_source_files_properties(
    "${CMAKE_CURRENT_BINARY_DIR}/memmap.cpp" "${upstream}/snapshot.cpp"
    "${upstream}/snes9x.cpp" "${upstream}/bml.cpp" "${upstream}/cheats2.cpp"
    PROPERTIES COMPILE_OPTIONS "-Os")

if(CONFIG_IDF_TARGET_ESP32P4)
    include(resampler_fast.cmake)
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${upstream}/apu/resampler.h")
    file(READ "${upstream}/apu/resampler.h" resampler_source)
    rg_snes_prepare_resampler(resampler_source)
    set(resampler_header "${CMAKE_CURRENT_BINARY_DIR}/rg_snes_resampler.h")
    file(CONFIGURE OUTPUT "${resampler_header}" CONTENT "${resampler_source}" @ONLY)
    # All core translation units that include upstream Resampler must see the
    # same class definition, including save-state and MSU-1 audio code.
    set_property(SOURCE
        "${CMAKE_CURRENT_BINARY_DIR}/apu.cpp" "${dsp_source_path}"
        "${CMAKE_CURRENT_BINARY_DIR}/smp.cpp" "${upstream}/apu/bapu/smp/smp_state.cpp" "${upstream}/msu1.cpp"
        APPEND PROPERTY COMPILE_OPTIONS -include "${resampler_header}")
    set(apu_units "${CMAKE_CURRENT_BINARY_DIR}/apu.cpp" "${dsp_source_path}"
        "${CMAKE_CURRENT_BINARY_DIR}/smp.cpp" "${upstream}/apu/bapu/smp/smp_state.cpp")
    set_property(SOURCE ${apu_units} APPEND PROPERTY INCLUDE_DIRECTORIES "${upstream}/apu/bapu/dsp")
    set_property(SOURCE ${apu_units} APPEND PROPERTY COMPILE_OPTIONS -include "${dsp_override}")
endif()
