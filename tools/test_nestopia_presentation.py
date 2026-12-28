"""Exercise Nestopia's production presentation path with a slow borrowed display."""
import argparse
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('--cxx', default='c++')
args = parser.parse_args()
source = (ROOT / 'retro-core/main/main_nestopia.cpp').read_text()
functions = source[source.index('static void submit_video('):source.index('static void event_handler(')]
draw = source[source.index('        const bool drawFrame = wantFrame && !discardVideo && acquire_video_surface();'):]
draw = draw[:draw.index('        if (nsfPlayer &&')]
nofrendo = (ROOT / 'retro-core/main/main_nes.c').read_text()
nofrendo_blit = nofrendo[nofrendo.index('static void blit_screen('):nofrendo.index('static void submit_audio(')]
nofrendo_advance = nofrendo[nofrendo.index('            const rg_surface_t *previous = currentUpdate;'):
                            nofrendo.index('            nes_setvidbuf(currentUpdate->data);')]

code = r'''
#include <cassert>
#include <cstdint>
#include <cstring>
#include <cstdio>
#include "rg_perf.h"
struct rg_surface_t { int width, height, stride, offset; void *data; int format; };
struct App { bool frameskipManual; } appValue, *app=&appValue;
static rg_surface_t surfaces[2], *updates[2], *currentUpdate;
static rg_surface_t coreUpdate;
static bool nsfPlayer;
static int overscan=true, refreshRate=60, autocrop;
static bool frameCopy=true;
static int64_t now, releaseAt, duration;
static const bool measure = false;
static struct { uint64_t blitUs; } *benchmark;
static int64_t rg_system_timer() { return now; }
static unsigned submitted, blocked, emulated;
static rg_surface_t *borrowed;
static rg_surface_t metadata;
static uint32_t pixels[2], corePixels, snapshot;
static void consume() {
    if (!borrowed || now<releaseAt) return;
    assert(std::memcmp(borrowed,&metadata,sizeof(metadata))==0);
    assert(*static_cast<uint32_t*>(borrowed->data)==snapshot);
    borrowed=nullptr;
}
static bool rg_display_uses_frame_copy() { return frameCopy; }
static bool rg_display_sync(bool wait) {
    consume();
    if (borrowed && wait) { ++blocked; now=releaseAt; consume(); }
    return !borrowed;
}
enum { RG_DISPLAY_SUBMIT_BORROW=1, RG_PIXEL_565_LE=2 };
static void rg_display_submit(rg_surface_t *s,unsigned flags) {
    assert(flags==RG_DISPLAY_SUBMIT_BORROW && !borrowed);
    borrowed=s; metadata=*s; snapshot=*static_cast<uint32_t*>(s->data);
    releaseAt=now+duration; ++submitted;
}
namespace Nes {
enum { RESULT_OK=0 };
using word = uint16_t;
namespace Core { namespace Video {
struct Output { void *data; int stride; Output(void *d,int s):data(d),stride(s) {} };
} }
namespace Api {
struct Video {
    word *target = reinterpret_cast<word *>(&corePixels);
    int PrepareRgbFrame(bool enabled) { return enabled ? RESULT_OK : 1; }
    void SetRgbFrameBuffer(word *data) { target = data ? data : reinterpret_cast<word *>(&corePixels); }
    word *GetRgbFrame() { return target; }
    int Blit(Nes::Core::Video::Output &out) {
        assert(!borrowed || out.data!=borrowed->data);
        *static_cast<uint32_t*>(out.data)=emulated;
        return Nes::RESULT_OK;
    }
};
}
}
static Nes::Api::Video video;
#define RG_NESTOPIA_RGB_OUTPUT_SUPPORTED 1
#define CONFIG_IDF_TARGET_ESP32P4 1
#define RG_PANIC(message) assert(false)
'''
code += functions
code += r'''
static bool step(bool wantFrame, bool direct = false, int64_t executeTime = 0) {
    bool discardVideo = false;
    rg_surface_t *directUpdate = direct ? prepare_rgb_frame(video, wantFrame, discardVideo) : nullptr;
    if (directUpdate) {
        assert(!borrowed || directUpdate->data != borrowed->data);
        *static_cast<uint32_t*>(directUpdate->data) = emulated;
    }
    now += executeTime;
''' + draw + '\nreturn drawFrame;\n}\n'
code += r'''
static void reset(bool manual,int64_t renderTime,bool copy=true) {
    now=releaseAt=0; duration=renderTime; borrowed=nullptr;
    submitted=blocked=emulated=0; frameCopy=copy; app->frameskipManual=manual;
    for(int i=0;i<2;++i) surfaces[i]={256,240,512,0,pixels+i};
    updates[0]=surfaces; updates[1]=copy?surfaces:surfaces+1;
    currentUpdate=updates[0];
}
static void run(unsigned frames,unsigned skip=0) {
    for(unsigned i=0;i<frames;++i) {
        now+=16667; consume(); ++emulated;
        step(i%(skip+1)==0);
    }
    rg_display_sync(true);
}
'''
code += r'''
namespace nofrendo {
using uint8 = uint8_t;
static const rg_surface_t *borrowedUpdate;
static struct { int overscan; } fakeCore{8}, *nes = &fakeCore;
enum {NES_SCREEN_WIDTH = 256, NES_SCREEN_HEIGHT = 240};
''' + nofrendo_blit + r'''
static void render() {
''' + nofrendo_advance + r'''
    assert(!borrowed || currentUpdate != borrowed);
    *static_cast<uint32_t*>(currentUpdate->data) = ++emulated;
    blit_screen(static_cast<uint8*>(currentUpdate->data));
}
static void run() {
    reset(false,35000,false);
    frameCopy = true;
    borrowedUpdate = nullptr;
    render();
    assert(submitted == 1);
    now += 16000;
    render();
    render();
    assert(submitted == 1 && *static_cast<uint32_t*>(borrowed->data) == 1);
    now += 35000;
    render();
    assert(submitted == 2 && *static_cast<uint32_t*>(borrowed->data) == 4);
    blit_screen(nullptr); // Menu redraw waits for the last borrow.
    assert(submitted == 3 && blocked == 1);
}
}
'''
code += r'''
int main() {
    reset(false,8000); run(600);
    assert(emulated==600 && submitted==600 && blocked==1 && now<10020000);
    reset(false,35000); run(600);
    assert(emulated==600 && submitted==200 && blocked==1 && now<10040000);
    reset(false,35000);
    ++emulated; assert(step(true,true));
    ++emulated; assert(!step(true,true));
    assert(borrowed && *static_cast<uint32_t*>(borrowed->data)==1);
    assert(borrowed == &coreUpdate);
    // The LCD releases the internal raster during Execute. Present the frame
    // that was rendered concurrently into the fallback surface.
    now = releaseAt - 1000;
    ++emulated; assert(step(true,true,2000));
    assert(borrowed == updates[0] && *static_cast<uint32_t*>(borrowed->data)==3);
    now = releaseAt - 1000;
    ++emulated; assert(step(true,true,2000));
    assert(borrowed == &coreUpdate && *static_cast<uint32_t*>(borrowed->data)==4 && blocked==0);
    ++emulated; assert(!step(false,true));
    assert(*static_cast<uint32_t*>(borrowed->data)==4);
    // A panel that finishes each transfer within one emulated frame period
    // can still hold the raster at the start of the next Execute.
    reset(false,13000);
    for (unsigned i=0; i<600; ++i) {
        now = i * 16667;
        ++emulated; assert(step(true,true,10000));
    }
    assert(submitted==600 && blocked==0);
    reset(true,35000);
    ++emulated; assert(step(true,true));
    ++emulated; assert(step(true,true,2000));
    assert(borrowed == updates[0] && *static_cast<uint32_t*>(borrowed->data)==2 && blocked==1);
    // Manual zero keeps every presentation, including its unavoidable wait.
    reset(true,35000); run(600);
    assert(emulated==600 && submitted==600 && blocked==600 && now>21000000);
    reset(true,35000); run(600,2);
    assert(emulated==600 && submitted==200);
    // A menu redraw must release the borrow before changing crop metadata.
    reset(false,35000); ++emulated; assert(step(true));
    autocrop=1; overscan=0; submit_video();
    assert(blocked==1 && borrowed->width==240 && borrowed->height==240);
    assert(borrowed->offset==16); rg_display_sync(true);
    // Switching from Manual to Auto must immediately stop waiting on the LCD.
    reset(true,35000); ++emulated; assert(step(true));
    app->frameskipManual=false; assert(!step(true)); assert(blocked==0);
    now=releaseAt; ++emulated; assert(step(true)); rg_display_sync(true);
    // Legacy double surfaces retain the original blocking submission behavior.
    reset(false,35000,false); run(12); assert(submitted==12);
    nofrendo::run();
    puts("PASS: Nestopia and Nofrendo frame ownership, slow-LCD Auto pacing, manual frameskip and redraw");
}
'''
with tempfile.TemporaryDirectory() as directory:
    temp = Path(directory)
    src, executable = temp / 'presentation.cpp', temp / 'presentation.exe'
    src.write_text(code)
    command = [args.cxx] + (['c++'] if Path(args.cxx).stem == 'zig' else [])
    subprocess.run(command + ['-std=c++11', '-O2', '-UNDEBUG', '-I', str(ROOT / 'components/retro-go'),
                              str(src), '-o', str(executable)], check=True)
    subprocess.run([str(executable)], check=True)
