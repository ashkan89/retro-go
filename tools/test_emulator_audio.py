"""Check emulator audio clocks, PCM ordering and batch boundaries on the host."""
import argparse
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
cores = root / 'retro-core/components'
genesis = root / 'gwenesis/components/gwenesis/src'


def section(path, start, end):
    source = path.read_text()
    offset = source.index(start)
    return source[offset:source.index(end, offset)]


parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('--cc', default='cc')
args = parser.parse_args()
compiler = [args.cc] + (['cc'] if Path(args.cc).stem == 'zig' else [])

gb = r'''
#include <assert.h>
#include "gnuboy.h"
static int R_LCDC, R_LY, cpu_cycles, callbacks, videos, disable_at;
static struct {
    struct { bool enabled; int format; void *buffer; gb_video_cb_t *callback; } video;
    struct { int pos; void *buffer; gb_audio_cb_t *callback; } audio;
} GB;
static int gb_cpu_emulate(int cycles) {
    cpu_cycles += cycles;
    if (cpu_cycles == disable_at) R_LCDC = 0;
    return cycles;
}
static void gb_sound_emulate(void) { GB.audio.pos = 128; }
static void gb_hw_vblank(void) { gb_sound_emulate(); }
static void audio(void *buffer, size_t count) { assert(count == 128); callbacks++; }
static void video(void *buffer) { videos++; }
''' + section(cores / 'gnuboy/gnuboy.c', 'void gnuboy_run(', 'void gnuboy_set_pad(') + r'''
int main(void) {
    GB.video.format = GB_PIXEL_565_BE;
    GB.video.callback = video;
    GB.audio.callback = audio;
    gnuboy_run(true);
    assert(cpu_cycles == 154 * 228 && callbacks == 1 && videos == 0);
    R_LCDC = 0x80;
    disable_at = cpu_cycles + 228;
    gnuboy_run(true);
    assert(cpu_cycles == disable_at && callbacks == 2 && videos == 0);
    gnuboy_run(false);
    assert(cpu_cycles == disable_at + 154 * 228 && callbacks == 3 && videos == 0);
}
'''

sms = r'''
#include <assert.h>
#include "shared.h"
smsplus_t smsplus;
sms_t sms;
static int samples;
void sms_audio_flush(const int16 *left, const int16 *right, int count) {
    assert(left == snd.stream[0] + snd.flushed_so_far);
    assert(right == snd.stream[1] + snd.flushed_so_far);
    assert(count > 0 && snd.flushed_so_far + count <= snd.buffer_size / 2);
    samples += count;
}
int main(void) {
    option.sndrate = 32000;
    for (int pal = 0; pal <= 1; ++pal) {
        sms.display = pal ? DISPLAY_PAL : DISPLAY_NTSC;
        sound_init();
        samples = 0;
        for (int frame = 1; frame <= snd.fps; ++frame) {
            const int lines = pal ? 313 : 262;
            for (int line = 0; line < lines; ++line) {
                sound_update(line);
                assert(snd.done_so_far == (line + 1) * snd.sample_count / lines);
            }
            assert(samples == frame * 32000 / snd.fps);
        }
        sound_shutdown();
        snd.enabled = 0;
    }
}
'''

pce = r'''
#include <assert.h>
#include "psg.c"
PCE_t PCE;
int main(void) {
    psg_init(22050, true);
    PCE.PSG.volume = 0x11;
    psg_chan_t *chan = &PCE.PSG.chan[0];
    chan->control = PSG_CHAN_ENABLE | PSG_DDA_ENABLE | 31;
    chan->balance = 0xff;
    chan->dda_count = chan->dda_index = 100;
    for (int i = 0; i < 100; ++i) chan->dda_data[i] = i % 16;
    int16_t pcm[600];
    int offset = 0;
    for (int i = 0; i < 6; ++i) {
        const int count = i % 2 ? 62 : 38;
        psg_update(pcm + 2 * offset, count, 1);
        offset += count;
    }
    assert(offset == 300 && !chan->dda_count && !chan->dda_repeat);
    for (int i = 0; i < offset; ++i) {
        assert(pcm[i * 2] == (i / 3 % 16 - 16) * vol_tbl[30]);
        assert(pcm[i * 2] == pcm[i * 2 + 1]);
    }
}
'''

main = root / 'gwenesis/main/main.c'
mega = r'''
#include <assert.h>
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "rg_perf.h"
#define RG_COUNT(a) (sizeof(a) / sizeof((a)[0]))
#define RG_MIN(a,b) ((a)<(b)?(a):(b))
#define RG_MAX(a,b) ((a)>(b)?(a):(b))
typedef struct { int16_t left, right; } rg_audio_frame_t;
static int samples;
static void rg_audio_submit(const rg_audio_frame_t *pcm, size_t count) {
    for (size_t i = 0; i < count; ++i) {
        assert(pcm[i].left == pcm[i].right);
        assert(pcm[i].left == 4 * (samples++ % 500) + 101);
    }
}
static struct { int divisor; } ym2612 = {1009}, gwenesis_SN76489 = {1009};
static int fm, psg;
static void YM2612Update(int16_t *out, int count) {
    while (count--) *out++ = (fm++ % 1000) * 2;
}
static void gwenesis_SN76489_Update(int16_t *out, int count) {
    psg += count;
    while (count--) *out++ = 100;
}
'''
mega += section(genesis / 'bus/gwenesis_bus.h', '#define MCLOCK_PAL', 'enum mapped_address')
mega += section(main, '#define AUDIO_SAMPLE_RATE', 'static FILE')
mega += section(genesis / 'sound/ym2612.c', 'void ym2612_run(', '/* ym2612 write */')
mega += section(genesis / 'sound/gwenesis_sn76489.c', 'void gwenesis_SN76489_run(', 'void gwenesis_SN76489_Write')
mega += section(main, 'static bool yfm_enabled', 'static rg_surface_t')
mega += r'''
int main(void) {
    int64_t cycles = 0;
    for (int frame = 0; frame < 120; ++frame) {
        const int lines = frame < 60 ? LINES_PER_FRAME_NTSC : LINES_PER_FRAME_PAL;
        audio_frame_cycles = lines * VDP_CYCLES_PER_LINE;
        ym2612_clock = sn76489_clock = -audio_phase;
        ym2612_index = sn76489_index = audio_flushed = 0;
        for (int line = lines / 4; line < lines; line += lines / 4)
            flush_audio(line * VDP_CYCLES_PER_LINE);
        ym2612_run(audio_frame_cycles + 2000);
        gwenesis_SN76489_run(audio_frame_cycles + 2000);
        flush_audio(audio_frame_cycles);
        cycles += audio_frame_cycles;
        audio_phase = (audio_phase + audio_frame_cycles) % AUDIO_FREQ_DIVISOR;
        assert(fm == psg && fm == cycles / AUDIO_FREQ_DIVISOR);
        assert(samples == fm / 2 && ym2612_index <= AUDIO_BUFFER_LENGTH);
    }
}
'''

with tempfile.TemporaryDirectory() as tmp:
    for name, code, includes, extra in [
        ('Gnuboy LCD off', gb, cores / 'gnuboy', []),
        ('SMS', sms, cores / 'smsplus', ['sound/sound.c', 'sound/sn76489.c']),
        ('PCE', pce, cores / 'pce-go', []),
        ('Genesis', mega, genesis, []),
    ]:
        src, exe = Path(tmp) / 'test.c', Path(tmp) / 'test.exe'
        src.write_text(code)
        subprocess.run([*compiler, '-std=c11', '-O2', '-UNDEBUG', '-I', str(includes), '-I', str(root / 'components/retro-go'),
                        str(src), *(str(includes / path) for path in extra), '-o', str(exe)], check=True)
        subprocess.run([str(exe)], check=True)
        print(f'PASS: {name} audio')
