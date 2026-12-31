// Keep the JIT stack pointer inside the main task's stack.
#pragma once
#define psxRegs (*psx_regs_ptr)
#define rv32rec_gte_known (*psx_gte_known_ptr)
#define rv32rec_gte_unr (*psx_gte_unr_ptr)
