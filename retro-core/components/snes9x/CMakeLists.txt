if(CONFIG_RG_SNES_EMULATOR_FULL)
    idf_component_register()
    return()
endif()

set(COMPONENT_SRCDIRS "src")
set(COMPONENT_ADD_INCLUDEDIRS ".")
set(COMPONENT_REQUIRES "retro-go")
register_component()
rg_setup_compile_options(
    -Wno-unused-function
    -Wno-unused-variable
    -Wno-array-bounds
    -Wno-implicit-fallthrough
    -DRIGHTSHIFT_IS_SAR
    -DFAST_LSB_WORD_ACCESS
    -DNO_ZERO_LUT
    -O2
)
option(RG_SNES_PROFILE "Log Snes9x frame timings on the serial console" OFF)
if(RG_SNES_PROFILE)
    target_compile_definitions(${COMPONENT_LIB} PUBLIC RG_SNES_PROFILE=1)
endif()
