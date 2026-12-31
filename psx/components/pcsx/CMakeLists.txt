# PCSX ReARMed and the pcsx-esp32 RV32 port. See THIRD_PARTY_NOTICES.md.
set(core_sources
    core/libpcsxcore/cdriso.c
    core/libpcsxcore/cdrom.c
    core/libpcsxcore/cdrom-async.c
    core/libpcsxcore/cheat.c
    core/libpcsxcore/database.c
    core/libpcsxcore/decode_xa.c
    core/libpcsxcore/mdec.c
    core/libpcsxcore/misc.c
    core/libpcsxcore/plugins.c
    core/libpcsxcore/ppf.c
    core/libpcsxcore/psxbios.c
    core/libpcsxcore/psxcommon.c
    core/libpcsxcore/psxcounters.c
    core/libpcsxcore/psxdma.c
    core/libpcsxcore/psxhw.c
    core/libpcsxcore/psxinterpreter.c
    core/libpcsxcore/psxmem.c
    core/libpcsxcore/psxevents.c
    core/libpcsxcore/r3000a.c
    core/libpcsxcore/sio.c
    core/libpcsxcore/gpu.c
    core/libpcsxcore/pad.c
    core/libpcsxcore/gte.c
    core/libpcsxcore/gte_nf.c
    core/libpcsxcore/gte_divider.c
    spu/spu_core.c
    core/plugins/dfsound/dma.c
    core/plugins/dfsound/freeze.c
    core/plugins/dfsound/registers.c
    core/plugins/dfsound/spu.c
    core/plugins/dfsound/out.c
    core/plugins/dfsound/nullsnd.c
    core/plugins/gpulib/gpu.c
    core/plugins/gpulib/vout_pl.c
    core/plugins/gpulib/prim.c
    core/plugins/gpulib/gpu_async.c
    core/frontend/cspace.c
    core/frontend/libretro.c
    core/frontend/main.c
    core/frontend/plugin.c
    unai/unai_sprite.c
    unai/unai_fill.c
    core/deps/libchdr/deps/miniz-3.1.2/miniz.c
    core/deps/libchdr/src/libchdr_bitstream.c
    core/deps/libchdr/src/libchdr_cdrom.c
    core/deps/libchdr/src/libchdr_chd.c
    core/deps/libchdr/src/libchdr_codec_cdfl.c
    core/deps/libchdr/src/libchdr_codec_cdlz.c
    core/deps/libchdr/src/libchdr_codec_cdzl.c
    core/deps/libchdr/src/libchdr_codec_cdzs.c
    core/deps/libchdr/src/libchdr_codec_flac.c
    core/deps/libchdr/src/libchdr_codec_huff.c
    core/deps/libchdr/src/libchdr_codec_lzma.c
    core/deps/libchdr/src/libchdr_codec_zlib.c
    core/deps/libchdr/src/libchdr_codec_zstd.c
    core/deps/libchdr/src/libchdr_flac.c
    core/deps/libchdr/src/libchdr_huffman.c
    core/deps/libchdr/deps/lzma-26.02/src/LzmaDec.c
    core/deps/libchdr/deps/zstd-1.5.7/zstddeclib.c
    rv32rec/rv32rec.c
    rv32rec/rv32rec_gen.c
    rv32rec/rv32rec_decode.c
    rv32rec/rv32rec_rvc.c
    rv32rec/rv32rec_gte.c
    core/plugins/gpu_unai/gpulib_if.cpp
    unai/unai_poly.c
    unai/unai_poly_esp_pie.S
    unai/unai_poly_esp_pie_b0.S
    unai/unai_poly_lit8_pie.S
    unai/unai_poly_rows.S
    unai/unai_poly_rows_il.S
    unai/unai_poly_gt.S
    unai/unai_poly_gt_il.S
    cspace/cspace_rgb565.c
    cspace/cspace_rgb565_esp_pie.S
    spu/spu_mix.c
    spu/spu_mix_esp_pie.S
    vram/vram_copy48_esp_pie.S
    mdec/mdec_rgb24.c
    mdec/mdec_rgb24_esp_pie.S
)

if(NOT IDF_TARGET STREQUAL "esp32p4")
    message(FATAL_ERROR "PCSX requires ESP32-P4")
endif()

idf_component_register(SRCS ${core_sources} "platform.c" "threads.c"
    INCLUDE_DIRS "core/deps/libretro-common/include" "."
    PRIV_INCLUDE_DIRS "compat" "core/include" "core/frontend" "core/deps/libchdr/include"
        "core/deps/libchdr/deps/miniz-3.1.2" "core/deps/libchdr/deps/lzma-26.02/include"
        "core/deps/libchdr/deps/zstd-1.5.7" "rv32rec" "unai" "spu" "vram" "mdec" "pie"
    PRIV_REQUIRES retro-go esp_mm esp_timer pthread
    LDFRAGMENTS "linker.lf")

target_compile_definitions(${COMPONENT_LIB} PRIVATE
    HAVE_LIBRETRO HAVE_NO_LANGEXTRA NO_FRONTEND NO_DYLIB GPU_UNAI GPU_UNAI_NO_OLD
    USE_GPULIB=1 GPULIB_USE_MMAP=1 REARMED BUILTIN_GPU=unai USE_MINIZ P_HAVE_MMAP=0
    P_HAVE_POSIX_MEMALIGN=0 DISABLE_MEM_LUTS=0 PCSX_VRAM_STRIDE=1056 NDEBUG
    RV32REC RV32REC_CODE_KB=4096 CONFIG_PCSX_RV32REC=1 GTE_CTC2_HOOK=rv32rec_gte_ctc2
    PCSX_CPU0_STACK_REGS USE_ASYNC_GPU PCSX_VRAM_COPY48 HAVE_CHD Z7_ST ZSTD_DISABLE_ASM
    PCSX_UNAI_FAST_SPRITES PCSX_UNAI_FAST_FILL PCSX_UNAI_FAST_POLYS PCSX_UNAI_PIE
    PCSX_UNAI_ROWS_ASM PCSX_CSPACE_ESP_PIE)
target_compile_options(${COMPONENT_LIB} PRIVATE -O2 -Wno-error=all -Wno-format -fomit-frame-pointer
    "$<$<COMPILE_LANGUAGE:C,CXX>:-include${CMAKE_CURRENT_SOURCE_DIR}/compat/psx_regs.h>"
    $<$<COMPILE_LANGUAGE:CXX>:-std=gnu++11>
    $<$<COMPILE_LANGUAGE:CXX>:-fno-exceptions>
    $<$<COMPILE_LANGUAGE:CXX>:-fno-rtti>
    $<$<COMPILE_LANGUAGE:CXX>:-fno-threadsafe-statics>)

# IDF selects the PIE encoding via the target revision. Pre-v3 lacks Zba/Zbb/Zbs.
if(CONFIG_ESP32P4_SELECTS_REV_LESS_V3)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE PSX_PIE_V1)
    target_compile_options(${COMPONENT_LIB} PRIVATE
        "$<$<COMPILE_LANGUAGE:ASM>:-include${CMAKE_CURRENT_SOURCE_DIR}/compat/zb_v1.inc>")
else()
    # IDF's default v3 ISA omits the bit-manipulation extensions used by UNAI.
    target_compile_options(${COMPONENT_LIB} PRIVATE
        -march=rv32imafc_zicsr_zifencei_zba_zbb_zbs_zcb_xespv)
endif()

set_source_files_properties(core/deps/libchdr/deps/miniz-3.1.2/miniz.c PROPERTIES
    COMPILE_DEFINITIONS "MINIZ_NO_STDIO;MINIZ_NO_DEFLATE_APIS;MINIZ_NO_ARCHIVE_APIS")
if(RG_BUILD_RELEASE)
    # Keep the CPU, GPU and audio paths at -O2. The disc codecs are used
    # for compressed images and account for a large part of the PSX binary.
    set(disc_sources ${core_sources})
    list(FILTER disc_sources INCLUDE REGEX "^core/deps/libchdr/")
    set_source_files_properties(${disc_sources} PROPERTIES COMPILE_OPTIONS -Os)
endif()
set_source_files_properties(core/frontend/cspace.c PROPERTIES COMPILE_DEFINITIONS HAVE_bgr555_to_rgb565)
set_source_files_properties(core/plugins/dfsound/spu.c PROPERTIES COMPILE_DEFINITIONS PCSX_SPU_MIX)
set_source_files_properties(core/libpcsxcore/sio.c PROPERTIES COMPILE_DEFINITIONS SIO_MCD_SAVE_HOOK=psx_card_written)
set_source_files_properties(core/libpcsxcore/mdec.c PROPERTIES COMPILE_DEFINITIONS PCSX_MDEC_RGB24)
