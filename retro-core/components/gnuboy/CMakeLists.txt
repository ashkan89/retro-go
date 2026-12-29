set(COMPONENT_SRCDIRS ".")
set(COMPONENT_ADD_INCLUDEDIRS ".")
set(COMPONENT_REQUIRES "retro-go")
register_component()
rg_setup_compile_options(-O3)
if(IDF_TARGET STREQUAL "esp32s3")
    # Keep the interpreter in IRAM while leaving room for the Xtensa
    # exception handlers within the vectors' signed 18-bit jump range.
    set_source_files_properties(cpu.c PROPERTIES COMPILE_OPTIONS "-Os")
endif()
