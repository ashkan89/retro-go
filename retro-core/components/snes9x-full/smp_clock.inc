// The port runs one SMP. Between MMIO operations, reads and writes to sound
// RAM do not observe the timer counters or the DSP clock. Publish them at
// MMIO boundaries and before returning control to the 65C816.
static int32 smp_sync_clock;

template<unsigned Frequency>
static inline void advance_smp_timer(SMP::Timer<Frequency> &timer, unsigned clocks)
{
    const unsigned phase = timer.stage1_ticks + clocks;
    timer.stage1_ticks = phase % Frequency;
    unsigned edges = phase / Frequency;
    if (!edges || !timer.enable)
        return;

    // Stage two wraps as an 8-bit counter. Target zero fires on wrap, and a
    // target write can leave stage two past the new target until it wraps.
    const unsigned distance = uint8(timer.target - timer.stage2_ticks);
    const unsigned until_match = distance ? distance : 256;
    if (edges < until_match)
    {
        timer.stage2_ticks += edges;
        return;
    }
    edges -= until_match;
    const unsigned period = timer.target ? timer.target : 256;
    unsigned matches = 1;
    if (edges >= period)
    {
        matches += edges / period;
        edges -= (matches - 1) * period;
    }
    timer.stage2_ticks = edges;
    timer.stage3_ticks = (timer.stage3_ticks + matches) & 15;
}

static void sync_smp_clocks(SMP &chip)
{
    const unsigned elapsed = unsigned(chip.clock) - unsigned(smp_sync_clock);
    smp_sync_clock = chip.clock;
    dsp.clock += elapsed;
    advance_smp_timer(chip.timer0, elapsed);
    advance_smp_timer(chip.timer1, elapsed);
    advance_smp_timer(chip.timer2, elapsed);
}

void SMP::tick()
{
    ++clock;
}

void SMP::tick(unsigned clocks)
{
    clock += clocks;
}
