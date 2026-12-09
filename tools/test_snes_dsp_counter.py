"""Check the P4 DSP counter against upstream for every saved counter value."""

import argparse
from pathlib import Path
import re
import subprocess
import tempfile


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--cxx', default='c++')
    args = parser.parse_args()
    component = Path(__file__).resolve().parents[1] / 'retro-core/components/snes9x-full'
    upstream = (component / 'upstream/apu/bapu/dsp/SPC_DSP.cpp').read_text()
    ranges = []
    for name in ('simple_counter_range', 'counter_rates', 'counter_offsets'):
        match = re.search(r'^(?:static )?(?:unsigned const|int const) ' + name + r'\b[^;]*;', upstream, re.M)
        if not match:
            raise RuntimeError(f'Upstream declaration missing: {name}')
        ranges.append(match[0].replace('unsigned const', 'constexpr unsigned'))
    harness = """
#include "dsp_counter.h"
#include <cstdio>
""" + '\n'.join(ranges) + """
int main()
{
    constexpr SnesDspCounterMultipliers<32> multipliers(counter_rates);
    for (unsigned rate = 0; rate < 32; ++rate)
        for (unsigned counter = 0; counter <= UINT16_MAX; ++counter)
        {
            const unsigned position = counter + counter_offsets[rate];
            if (snes_dsp_counter_due(position, multipliers.values[rate]) != (position % counter_rates[rate] == 0))
            {
                std::fprintf(stderr, "Counter mismatch at rate %u, counter %u\\n", rate, counter);
                return 1;
            }
        }
    std::puts("PASS: all 2,097,152 DSP rate/counter combinations match upstream");
}
"""
    with tempfile.TemporaryDirectory() as folder:
        source = Path(folder) / 'dsp_counter.cpp'
        executable = Path(folder) / 'dsp_counter.exe'
        source.write_text(harness)
        command = [args.cxx] + (['c++'] if Path(args.cxx).stem == 'zig' else [])
        subprocess.run(command + ['-std=c++14', '-O2', '-I', str(component), str(source),
                                  '-o', str(executable)], check=True)
        subprocess.run([str(executable)], check=True)


if __name__ == '__main__':
    main()
