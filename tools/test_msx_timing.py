"""Check production MSX frame accounting at long uptimes and with audio waits."""
import argparse
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('--cc', default='cc')
args = parser.parse_args()
source = (ROOT / 'fmsx/main/main.c').read_text()
timing = source[source.index('static int64_t FrameStartTime;'):source.index('static int KeyboardEmulation')]
header = (ROOT / 'components/retro-go/rg_system.h').read_text()
start = header.index('static inline int rg_system_get_frame_work(')
frame_work = header[start:header.index('\n}', start) + 2]
keyboard = source[source.index('void Keyboard(void)'):source.index('unsigned int Mouse(')]
audio = source[source.index('void PlayAllSound('):source.index('unsigned int WriteAudio(')]
code = r'''
#include <assert.h>
#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include "rg_perf.h"
#define AUDIO_SAMPLE_RATE 32000
#define RG_AUDIO_FRAME_PACING 1
static int UPeriod;
static int PALVideo;
static struct { int tickRate; } state, *app = &state;
static void rg_system_set_tick_rate(int rate) { app->tickRate = rate; }
static char *PendingLoadSTA;
static uint64_t audio_remainder;
static int64_t now, busy, wait_time;
static uint32_t audio_wait_us;
static uint32_t rg_system_get_audio_wait_time(void) { return audio_wait_us; }
static int64_t rg_system_timer(void) { return now; }
static int rg_system_get_frameskip(void) { return 0; }
static void rg_system_tick(int duration) { busy=duration; }
static void LoadSTA(char *path) { (void)path; }
static unsigned int RenderAndPlayAudio(unsigned int samples) {
    assert(samples == 16 || samples == 17);
    now += 250 + wait_time;
    audio_wait_us += wait_time;
    return samples;
}
'''
code += timing + frame_work + '\n' + keyboard + audio + r'''
int main(void) {
    const int64_t starts[]={0,INT32_MAX-10000LL,INT32_MAX+10000LL,UINT32_MAX-10000LL,86400000000LL};
    for (unsigned start=0;start<sizeof(starts)/sizeof(starts[0]);start++)
    for (unsigned blocked=0;blocked<2;blocked++) {
        now=FrameStartTime=starts[start]; audio_remainder=0;
        audioWaitStart = audio_wait_us = UINT32_MAX - 1000;
        wait_time=blocked?5000:0;
        for (int frame=0;frame<1000;frame++) {
            PALVideo = frame >= 500;
            now+=11000; PlayAllSound(509); now+=5000; Keyboard();
            assert(app->tickRate == (PALVideo ? 50 : 60));
            assert(busy==16250 && FrameStartTime==now && UPeriod==100);
            assert(audioWaitStart == audio_wait_us);
        }
    }
    puts("PASS: MSX frame accounting across 32-bit boundaries and 24-hour uptime, with/without audio waits (10000 frames)");
}
'''
with tempfile.TemporaryDirectory() as directory:
    folder = Path(directory)
    harness, executable = folder / 'msx_timing.c', folder / 'msx_timing.exe'
    harness.write_text(code)
    subprocess.run([args.cc, '-std=c99', '-Wall', '-Wextra', '-Werror', '-O2', '-UNDEBUG',
                    '-I', str(ROOT / 'components/retro-go'), str(harness), '-o', str(executable)], check=True)
    subprocess.run([str(executable)], check=True)
