function(rg_snes_prepare_cpu input_var)
    set(source "${${input_var}}")
    set(wait_step "\t\t\tCPU.Cycles += ONE_CYCLE;\n\t\t\twhile (CPU.Cycles >= CPU.NextEvent)")
    string(FIND "${source}" "${wait_step}" wait_at)
    if(wait_at EQUAL -1)
        message(FATAL_ERROR "The Snes9x WAI loop no longer matches upstream")
    endif()
    set(wait_fast [=[
#ifndef DEBUGGER
			// WAI has no bus accesses. Advance to the same 65C816 cycle at
			// which the interpreter would next see an event or interrupt.
			// SA-1 still gets its original per-iteration scheduling below.
			if (!Settings.SA1)
			{
				int32 next = CPU.NextEvent;
				if (CPU.V_Counter < Timings.V_Max && Timings.NextIRQTimer < next)
					next = Timings.NextIRQTimer;
				if (CPU.NMIPending && Timings.NMITriggerPos < next)
					next = Timings.NMITriggerPos;
				const int32 distance = next - CPU.Cycles;
				if (distance > ONE_CYCLE)
					CPU.Cycles += ((distance - 1) / ONE_CYCLE) * ONE_CYCLE;
			}
#endif
]=])
    string(REPLACE "${wait_step}" "${wait_fast}${wait_step}" source "${source}")
    set(${input_var} "${source}" PARENT_SCOPE)
endfunction()
