function(rg_snes_prepare_resampler input_var)
    set(source "${${input_var}}")
    set(push_old [=[
            buffer[end] = l;
            buffer[end + 1] = r;
            end = (end + 2) % buffer_size;
]=])
    set(push_new [=[
            const int cursor = end;
            buffer[cursor] = l;
            buffer[cursor + 1] = r;
            const int next = cursor + 2;
            end = next == buffer_size ? 0 : next;
]=])
    set(read_old [=[
            int s_left = buffer[start];
            int s_right = buffer[start + 1];
]=])
    set(read_new [=[
            const int cursor = start;
            int s_left = buffer[cursor];
            int s_right = buffer[cursor + 1];
]=])
    set(advance_old [=[
                start += 2;
                if (start >= buffer_size)
                    start -= buffer_size;
]=])
    set(advance_new [=[
                const int next = cursor + 2;
                start = next == buffer_size ? 0 : next;
]=])
    set(avail_old "(int)trunc(((size >> 1) - r_frac) / r_step)")
    set(avail_new "(int)(((size >> 1) - r_frac) / r_step)")
    foreach(edit IN ITEMS push read advance avail)
        string(FIND "${source}" "${${edit}_old}" found)
        if(found EQUAL -1)
            message(FATAL_ERROR "The Snes9x resampler ${edit} path no longer matches upstream")
        endif()
        string(REPLACE "${${edit}_old}" "${${edit}_new}" source "${source}")
    endforeach()
    # The history is 16-bit PCM. Halving differences between two samples
    # is exact in float, and the P4 has single-precision hardware.
    string(REPLACE " * 0.5;" " * 0.5f;" source "${source}")
    string(REPLACE "r_frac <= 1.0" "r_frac <= 1.0f" source "${source}")
    string(REPLACE "r_frac > 1.0" "r_frac > 1.0f" source "${source}")
    string(REPLACE "r_frac -= 1.0;" "r_frac -= 1.0f;" source "${source}")
    set(${input_var} "${source}" PARENT_SCOPE)
endfunction()
