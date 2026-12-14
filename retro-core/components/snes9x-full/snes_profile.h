#pragma once

#include <esp_cpu.h>

extern unsigned snes_profile_ppu;
extern unsigned snes_profile_apu;
extern unsigned snes_profile_dsp;
extern unsigned snes_profile_spc;

struct SnesProfileScope
{
    unsigned &total;
    unsigned start = esp_cpu_get_cycle_count();

    explicit SnesProfileScope(unsigned &total) : total(total) {}
    ~SnesProfileScope() { total += esp_cpu_get_cycle_count() - start; }
};
