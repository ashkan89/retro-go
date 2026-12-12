get_filename_component(core "../../.." ABSOLUTE)
idf_component_register(SRCS test.cc "${core}/xtensa/xtensa_codegen.c"
    "${core}/xtensa/xtensa_jit.c"
    INCLUDE_DIRS "${core}" "${core}/include" "${core}/libretro/libretro-common/include"
    PRIV_REQUIRES esp_mm esp_psram)
target_compile_definitions(${COMPONENT_LIB} PRIVATE FRONTEND_SUPPORTS_RGB565
    HAVE_INTTYPES_H HAVE_STDINT_H HAVE_STRINGS_H INLINE=inline __LIBRETRO__ GPSP_XTENSA_JIT=1)
target_compile_options(${COMPONENT_LIB} PRIVATE -O2 -fjump-tables)
