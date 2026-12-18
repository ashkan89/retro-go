function(rg_snes_prepare_dsp_header input_var)
    # One DSP per emulator. Keep the optional 64 KiB echo store in external
    # BSS independently of the frequently accessed DSP registers and voices.
    set(buffer "uint8_t separate_echo_buffer [0x10000];")
    string(FIND "${${input_var}}" "${buffer}" found)
    if(found EQUAL -1)
        message(FATAL_ERROR "Snes9x DSP echo storage changed")
    endif()
    string(REPLACE "${buffer}" "inline static ${buffer}" header "${${input_var}}")
    set(${input_var} "${header}" PARENT_SCOPE)
endfunction()

function(rg_snes_prepare_dsp input_var)
    set(source "${${input_var}}")
    set(old_output [=[
		int output = interpolate( v );

		// Noise
		if ( m.t_non & v->vbit )
			output = (int16_t) (m.noise * 2);

		// Apply envelope
		m.t_output = (output * v->env) >> 11 & ~1;
]=])
    set(new_output [=[
		// A zero envelope contributes zero, including to pitch modulation.
		// Noise replaces the interpolated waveform without changing its state.
		const int env = v->env;
		int sample = 0;
		if (env)
		{
			const int output = (m.t_non & v->vbit) ? (int16_t) (m.noise * 2) : interpolate(v);
			sample = (output * env) >> 11 & ~1;
		}
		m.t_output = sample;
]=])
    set(old_mix [=[
	int amp = (m.t_output * (int8_t) VREG(v->regs,voll + ch)) >> 7;
	amp *= ((stereo_switch & (1 << (v->voice_number + ch * voice_count))) ? 1 : 0);
]=])
    set(new_mix [=[
	if (!m.t_output || !(stereo_switch & (v->vbit << (ch * voice_count))))
		return;
	const int amp = (m.t_output * (int8_t) VREG(v->regs,voll + ch)) >> 7;
]=])
    string(FIND "${source}" "${old_output}" output_at)
    string(FIND "${source}" "${old_mix}" mix_at)
    if(output_at EQUAL -1 OR mix_at EQUAL -1)
        message(FATAL_ERROR "The Snes9x DSP mixer no longer matches upstream")
    endif()
    string(REPLACE "${old_output}" "${new_output}" source "${source}")
    string(REPLACE "${old_mix}" "${new_mix}" source "${source}")

    set(old_timing [=[
	loop:

		#define PHASE( n ) if ( n && !--clocks_remain ) break; /* Fall through */ case n:
		GEN_DSP_TIMING
		#undef PHASE
]=])
    set(new_timing [=[
	loop:
		case 0:
			// Once aligned, a whole sample can run without testing the
			// clock budget after each of its 32 phases.
			while (clocks_remain >= 32)
			{
				#define PHASE_ZERO
				#define PHASE(n)
				GEN_DSP_TIMING
				#undef PHASE
				#undef PHASE_ZERO
				clocks_remain -= 32;
			}
			if (!clocks_remain)
				break;

		#define PHASE_ZERO
		#define PHASE(n) if (!--clocks_remain) break; /* Fall through */ case n:
		GEN_DSP_TIMING
		#undef PHASE
		#undef PHASE_ZERO
]=])
    string(FIND "${source}" "${old_timing}" timing_at)
    string(FIND "${source}" "PHASE( 0)  V(V5,0)V(V2,1)" phase_zero_at)
    if(timing_at EQUAL -1 OR phase_zero_at EQUAL -1)
        message(FATAL_ERROR "The Snes9x DSP sample schedule no longer matches upstream")
    endif()
    string(REPLACE "PHASE( 0)  V(V5,0)V(V2,1)" "PHASE_ZERO V(V5,0)V(V2,1)" source "${source}")
    string(REPLACE "${old_timing}" "${new_timing}" source "${source}")
    set(${input_var} "${source}" PARENT_SCOPE)
endfunction()
