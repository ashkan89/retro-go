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

set(upstream "${CMAKE_CURRENT_LIST_DIR}/upstream")
if(NOT EXISTS "${upstream}/cpuexec.cpp")
    message(FATAL_ERROR "Snes9x sources missing. Run git submodule update --init retro-core/components/snes9x-full/upstream")
endif()

set(core_sources
    apu/apu.cpp apu/bapu/dsp/sdsp.cpp apu/bapu/smp/smp.cpp apu/bapu/smp/smp_state.cpp
    bml.cpp bsx.cpp c4.cpp c4emu.cpp cheats.cpp cheats2.cpp clip.cpp controls.cpp cpu.cpp
    cpuexec.cpp cpuops.cpp crosshairs.cpp dma.cpp dsp.cpp dsp1.cpp dsp2.cpp dsp3.cpp dsp4.cpp
    fscompat.cpp fxemu.cpp fxinst.cpp gfx.cpp globals.cpp memmap.cpp movie.cpp msu1.cpp
    obc1.cpp ppu.cpp sa1.cpp sa1cpu.cpp sdd1.cpp
    sdd1emu.cpp screenshot.cpp seta.cpp seta010.cpp seta011.cpp seta018.cpp sha256.cpp
    snapshot.cpp snes9x.cpp spc7110.cpp srtc.cpp stream.cpp tile.cpp
    tileimpl-h2x1.cpp tileimpl-n1x1.cpp tileimpl-n2x1.cpp)
list(TRANSFORM core_sources PREPEND "${upstream}/")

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
file(CONFIGURE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/gfx.cpp" CONTENT "${gfx_source}" @ONLY)
list(REMOVE_ITEM core_sources "${upstream}/gfx.cpp")
list(APPEND core_sources "${CMAKE_CURRENT_BINARY_DIR}/gfx.cpp")

if(CONFIG_RG_SNES_RV32_JIT)
    # Insert the dispatch hook in a build-local copy of the pinned core.
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${upstream}/cpuexec.cpp")
    file(READ "${upstream}/cpuexec.cpp" cpu_source)
    set(fetch "Op = CPU.PCBase[Registers.PCw];")
    string(FIND "${cpu_source}" "${fetch}" hook)
    if(hook EQUAL -1)
        message(FATAL_ERROR "The Snes9x RV32 dispatch hook no longer matches upstream")
    endif()
    string(REPLACE "${fetch}" "${fetch}\n\t\t\t\tif (rg_snes_run_rv32_block(Op))\n\t\t\t\t\tcontinue;"
        cpu_source "${cpu_source}")
    string(REPLACE "#include \"movie.h\"" "#include \"movie.h\"\n#include \"rv32_jit.inc\"" cpu_source "${cpu_source}")
    file(CONFIGURE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/cpuexec.cpp"
        CONTENT "${cpu_source}" @ONLY)
    list(REMOVE_ITEM core_sources "${upstream}/cpuexec.cpp")
    list(APPEND core_sources "${CMAKE_CURRENT_BINARY_DIR}/cpuexec.cpp")
endif()

idf_component_register(SRCS ${core_sources} INCLUDE_DIRS upstream PRIV_INCLUDE_DIRS "."
    PRIV_REQUIRES esp_mm LDFRAGMENTS linker.lf)
rg_setup_compile_options(-O2 -Wno-error=format -DRIGHTSHIFT_IS_SAR)
target_include_directories(${COMPONENT_LIB} PUBLIC "${CMAKE_CURRENT_BINARY_DIR}")
target_compile_options(${COMPONENT_LIB} PRIVATE -include "${port_header_path}")
target_compile_definitions(${COMPONENT_LIB} PUBLIC HAVE_STDINT_H)
