"""Build the pinned Nestopia core and exercise the real adapter's ROM/save IO.

Requires a native C++ compiler (GCC/Clang, or --cxx /path/to/zig).
Uses generated ROMs for 15 mapper IDs and all PPU callback combinations;
no copyrighted game data or hardware required.
"""
import argparse
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
import re
import subprocess
import tempfile
import importlib.util
import hashlib

ROOT = Path(__file__).resolve().parents[1]
COMPONENT = ROOT / "retro-core/components/nestopia"

PRELUDE = r'''
#include <NstApiEmulator.hpp>
#include <NstApiMachine.hpp>
#include <NstApiInput.hpp>
#include <NstApiSound.hpp>
#include <NstApiUser.hpp>
#include <NstApiVideo.hpp>
#include <NstMachine.hpp>
#include <rg_input.h>
#include <algorithm>
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <streambuf>
#include <string>
#include <vector>
#include <cstring>
#include <stdexcept>
struct { const char *romPath; } appStorage = {"test"}, *app = &appStorage;
#define RG_PATH_SAVE_SRAM 0
#define RG_FILE_ALIGN_8KB 0
#define RG_LOGE(...) ((void)0)
#define RG_PANIC(msg) throw std::runtime_error(msg)
static char *rg_emu_get_path(int, const char *) { return strdup("test.sram"); }
static const char *rg_dirname(const char *) { return "."; }
static bool rg_storage_mkdir(const char *) { return true; }
static bool rg_extension_match(const char *path, const char *) {
    return std::string(path).find(".zip") != std::string::npos;
}
static std::string zipped;
static bool rg_storage_unzip_file(const char *, const char *, void **data, size_t *size, int) {
    *size = zipped.size(); *data = malloc(*size); memcpy(*data, zipped.data(), *size); return true;
}
'''

DIFFERENTIAL = r'''
// Record the ordering, addresses and exact dot timestamps of all PPU hook
// types, while changing mapped data inside callbacks as real mappers do.
struct PpuProbe {
    Nes::Core::Ppu &ppu;
    uint64_t digest=14695981039346656037ULL;
    unsigned lines=0, names=0, patterns=0, active=0, blank=0;
    bool changeAccessor=false;
    explicit PpuProbe(Nes::Core::Ppu &p): ppu(p) {}
    void event(unsigned kind, unsigned address, unsigned cycle=0) {
        for (unsigned value : {kind,address,cycle,ppu.GetPixelCycles()}) {
            for(unsigned i=0;i<4;i++) { digest^=(value>>(8*i))&255; digest*=1099511628211ULL; }
        }
    }
    static void NST_REGCALL line(void *p, Nes::Core::Address a, Nes::Core::Cycle c) {
        auto &s=*static_cast<PpuProbe*>(p); ++s.lines; s.event(1,a,c);
        s.ppu.GetChrMem().SwapBank<Nes::Core::SIZE_4K>(0,(a>>8)&1);
    }
    static Nes::Core::Data NST_REGCALL pattern(void *p, Nes::Core::Address a) {
        auto &s=*static_cast<PpuProbe*>(p); ++s.patterns; s.event(2,a);
        auto &chr=s.ppu.GetChrMem(); const auto value=chr.Peek(a);
        if((a&0xff8)==0xfd8 || (a&0xff8)==0xfe8)
            chr.SwapBank<Nes::Core::SIZE_4K>(a&0x1000,(a>>4)&1);
        return value;
    }
    template<unsigned Bank>
    static Nes::Core::Data NST_REGCALL name(void *p, Nes::Core::Address a) {
        auto &s=*static_cast<PpuProbe*>(p); ++s.names; s.event(3,a|Bank*1024);
        return s.ppu.GetNmtMem()[Bank][a];
    }
    static void NST_REGCALL hactive(void *p) {
        auto &s=*static_cast<PpuProbe*>(p); ++s.active; s.event(4,0);
    }
    static void NST_REGCALL hblank(void *p) {
        auto &s=*static_cast<PpuProbe*>(p); ++s.blank; s.event(5,0);
        // Change between standard and mapper-managed fetches inside one PPU
        // run. Fast tiles must follow whichever accessor the hook installed.
        if (s.changeAccessor && (s.blank & 31) == 1)
            s.ppu.GetChrMem().SetAccessor(&s,&pattern);
        if (s.changeAccessor && (s.blank & 31) == 17)
            s.ppu.GetChrMem().ResetAccessor();
    }
    void install(unsigned mask) {
        changeAccessor = mask == 8;
        if(mask&1) ppu.SetAddressLineHook(Nes::Core::Io::Line(this,&line));
        if(mask&2) ppu.GetChrMem().SetAccessor(this,&pattern);
        if(mask&4) ppu.GetNmtMem().SetAccessors(this,&name<0>,&name<1>,&name<2>,&name<3>);
        if(mask&8) {
            ppu.SetHActiveHook(Nes::Core::Hook(this,&hactive));
            ppu.SetHBlankHook(Nes::Core::Hook(this,&hblank));
        }
    }
};
// Exercise real background/sprite rendering, palette emphasis, NMI, OAM/DMC
// DMA, both controllers and all base audio channels with an original test ROM.
static void performance_regression() {
    uint64_t audioHash=14695981039346656037ULL, videoHash=audioHash, stateHash=audioHash;
    auto hash = [&](uint64_t &digest, const void *data, size_t size) {
        auto bytes = static_cast<const unsigned char *>(data);
        while (size--) { digest ^= *bytes++; digest *= 1099511628211ULL; }
    };
    // Real callback boards, plus every combination of the four callback kinds.
    for (unsigned scenario : {0U,1U,2U,3U,4U,5U,9U,10U,64U,90U,96U,118U,119U,163U,165U,209U,
                              257U,258U,259U,260U,261U,262U,263U,264U,265U,266U,267U,268U,269U,270U,271U})
    for (bool pal : {false, true}) for (unsigned scene=0;scene<(scenario==5?6U:4U);scene++) {
        const unsigned mapper=scenario<256?scenario:0, hooks=scenario<256?0:scenario-256;
        fprintf(stderr,"Mapper scenario %u %s scene %u\n",scenario,pal?"PAL":"NTSC",scene);
        const bool toggleRendering=scene==1;
        const unsigned prgSize=mapper?32768:16384, chrSize=mapper?16384:8192;
        std::string image(16 + prgSize + chrSize, '\0');
        memcpy(&image[0], "NES\x1a", 4); image[4]=prgSize/16384; image[5]=chrSize/8192;
        image[6]=(mapper<<4)|2; image[7]=mapper&0xf0; image[9]=pal;
        if(mapper) std::fill(image.begin()+16,image.begin()+16+prgSize,char(0xff));
        std::vector<unsigned char> code;
        auto emit = [&](std::initializer_list<unsigned char> bytes) { code.insert(code.end(),bytes); };
        auto imm = [&](unsigned op, unsigned value) { emit({(unsigned char)op,(unsigned char)value}); };
        auto absolute = [&](unsigned op, unsigned address) { emit({(unsigned char)op,(unsigned char)address,(unsigned char)(address>>8)}); };
        auto write = [&](unsigned address, unsigned value) { imm(0xa9,value); absolute(0x8d,address); };
        auto branch = [&](unsigned op, size_t label) { imm(op,unsigned(label-code.size()-2)); };
        emit({0x78,0xd8}); imm(0xa2,0xff); emit({0x9a});
        write(0x2000,0); write(0x2001,0); write(0x4017,0x40);
        if(mapper==5) {
            write(0x5102,2); write(0x5103,1); write(0x5113,0);
            // Ordinary CIRAM, mapped ExRAM, and mixed CPU-mode zero/fill banks.
            write(0x5105,scene==4?0xaa:scene==5?0xe4:0x44);
            write(0x5104,scene==5?2:scene&1);
            write(0x5200,scene>=2 && scene<4?0x90:0);
            write(0x5203,17); write(0x5204,0x80);
        }
        if(mapper==9 || mapper==10) {
            write(0xb000,0); write(0xc000,1); write(0xd000,2); write(0xe000,3);
        }
        size_t wait=code.size(); absolute(0x2c,0x2002); branch(0x10,wait);
        write(0x2006,0x3f); write(0x2006,0); imm(0xa2,0);
        size_t colors=code.size(); emit({0x8a}); absolute(0x8d,0x2007); emit({0xe8}); imm(0xe0,32); branch(0xd0,colors);
        write(0x2006,0x20); write(0x2006,0); imm(0xa0,4); imm(0xa2,0);
        size_t tiles=code.size(); emit({0x8a}); absolute(0x8d,0x2007); absolute(0x9d,0x0200); emit({0xe8}); branch(0xd0,tiles); emit({0x88}); branch(0xd0,tiles);
        if(scene>=2) {
            imm(0xa2,0); size_t objects=code.size();
            imm(0xa9,40); absolute(0x9d,0x0200);
            // Alternate the 8x16 pattern-table bit between adjacent slots.
            // MMC3 can observe several A12 transitions during sprite fetches.
            emit({0x8a,0x4a,0x4a}); absolute(0x9d,0x0201);
            emit({0x8a}); imm(0x49,0xa3); absolute(0x9d,0x0202);
            imm(0xa9,12); absolute(0x9d,0x0203);
            emit({0xe8,0xe8,0xe8,0xe8}); branch(0xd0,objects);
        }
        write(0x4015,0x1f); write(0x4000,0xbf); write(0x4002,0x80); write(0x4003,0x08);
        write(0x4004,0x7a); write(0x4006,0xc0); write(0x4007,0x08);
        write(0x4008,0xff); write(0x400a,0x40); write(0x400b,0x08);
        write(0x400c,0x3f); write(0x400e,0x06); write(0x400f,0x08);
        write(0x4010,0x4f); write(0x4012,0x00); write(0x4013,0x01); write(0x4015,0x1f);
        write(0x2005,0); write(0x2005,0); write(0x2000,0x80); write(0x2001,0x1e);
        if(mapper==4) emit({0x58}); // Accept real MMC3 IRQs, not just count edges.
        unsigned loopAddress=0xc000+code.size();
        if(toggleRendering) {
            // Repeatedly interrupt visible pixels and sprite fetches. This
            // distinguishes running X counters from frozen sprite shifters.
            emit({0xe6,0x01,0xa5,0x01}); imm(0x29,0x1f); absolute(0x8d,0x2001);
            // Observe secondary-OAM clearing/evaluation between rendering
            // changes, accumulating every returned latch value into RAM.
            absolute(0xad,0x2004); absolute(0x4d,0x6002); absolute(0x8d,0x6002);
        }
        if(mapper==1) {
            // Sample visible status and its open-bus bits across every frame.
            absolute(0xad,0x2002); absolute(0x4d,0x6003); absolute(0x8d,0x6003);
        }
        absolute(0x4c,loopAddress);
        unsigned nmi=0xc000+code.size();
        emit({0x48,0x8a,0x48,0xe6,0x00});
        write(0x2003,0); write(0x4014,2);
        emit({0xa5,0x00}); absolute(0x8d,0x2005); write(0x2005,0);
        emit({0xa5,0x00}); imm(0x29,0xe0); imm(0x09,0x1e); absolute(0x8d,0x2001);
        emit({0xa5,0x00}); absolute(0x8d,0x4002);
        if(mapper==1) {
            // Select alternating 8 KiB CHR banks through the serial register.
            write(0xa000,0);
            emit({0xa5,0x00}); imm(0x29,1); absolute(0x8d,0xa000);
            for (unsigned bit=2; bit<5; ++bit) write(0xa000,0);
        }
        if(mapper==2 || mapper==3 || mapper==4) {
            if(mapper==4) write(0x8000,6);
            emit({0xa5,0x00}); imm(0x29,1); absolute(0x8d,mapper==4?0x8001:0x8000);
            absolute(0xad,0x8000); absolute(0x8d,0x6004);
            if(mapper==4) {
                // Exercise both pattern tables, latch 0/1 as well as longer
                // IRQ distances, and enabled/disabled periods every frame.
                emit({0xa5,0x00}); imm(0x29,1);
                emit({0x0a,0x0a,0x0a,0x0a}); imm(0x09,0x88); absolute(0x8d,0x2000);
                emit({0xa5,0x00}); imm(0x29,31); absolute(0x8d,0xc000);
                write(0xc001,0); write(0xe001,0);
            }
        }
        write(0x4016,1); write(0x4016,0);
        absolute(0xad,0x4016); absolute(0x8d,0x6000); absolute(0xad,0x4017); absolute(0x8d,0x6001);
        emit({0x68,0xaa,0x68,0x40});
        unsigned irq=0xc000+code.size();
        emit({0x48}); absolute(0xee,0x6005); write(0xe000,0);
        emit({0x68,0x40});
        // Identical code/vectors in each bank keeps this fixture executable
        // across each board's power-on PRG mapping and bus-conflict writes.
        for(unsigned offset=0;offset<prgSize;offset+=8192) {
            memcpy(&image[16+offset],code.data(),code.size());
            for(unsigned i=0;i<3;i++) { unsigned address=i==1?0xc000:(i==2 && mapper==4)?irq:nmi; image[16+offset+8192-6+i*2]=char(address); image[16+offset+8192-5+i*2]=char(address>>8); }
        }
        for(unsigned i=0;i<chrSize;i++) image[16+prgSize+i]=char((i*13)^(i>>3)^(i>>13)*0x5a);
#ifdef RG_TEST_DIRECT_RGB
        std::vector<uint16_t> alternate(256*240+8);
#endif
        Nes::Api::Emulator emulator; Nes::Api::Machine machine(emulator);
        Nes::Api::User::fileIoCallback.Unset();
        MemoryStreamBuffer buffer(image.data(),image.size()); std::istream input(&buffer);
        assert(machine.Load(input,Nes::Api::Machine::FAVORED_NES_NTSC)>=0);
        assert(machine.SetMode(machine.GetDesiredMode())>=0);
        Nes::Api::Video video(emulator); Nes::Api::Video::RenderState state;
        assert(video.EnableUnlimSprites(scene==3)>=0);
        state.width=256; state.height=240; state.bits.count=16;
        state.bits.mask.r=0xf800; state.bits.mask.g=0x07e0; state.bits.mask.b=0x001f;
        state.filter=Nes::Api::Video::RenderState::FILTER_NONE;
        assert(video.SetRenderState(state)>=0);
        assert(Nes::Api::Input(emulator).AutoSelectControllers()>=0);
        assert(Nes::Api::Sound(emulator).SetSampleRate(32000)>=0);
        assert(machine.Power(true)>=0);
#ifdef RG_NESTOPIA_READ_BANK_SUPPORTED
        if(mapper==0 || mapper==1 || mapper==4)
            assert(static_cast<Nes::Core::Machine&>(emulator).cpu.GetDirectReadPageCount()==128);
#endif
        PpuProbe probe(static_cast<Nes::Core::Machine&>(emulator).ppu);
        probe.install(hooks);
        std::vector<uint16_t> pixels(256*240); int16_t pcm[641];
        Nes::Core::Input::Controllers pads;
        // Upstream leaves the background shift pixels uninitialized at power
        // on. The first NTSC visible frame can expose those heap bytes before
        // any fetch reloads them. Compare defined rendering after two warm-up
        // frames, with the same callbacks and audio active in both cores.
        pads.pad[0].buttons=pads.pad[1].buttons=0;
        for(unsigned warmup=0;warmup<2;warmup++) {
#ifdef RG_TEST_DIRECT_RGB
            const auto rgbResult=video.PrepareRgbFrame();
            assert(rgbResult>=0);
            if(mapper==4 || mapper==1 || mapper==0) assert(rgbResult==Nes::RESULT_OK);
            assert(static_cast<Nes::Core::Machine&>(emulator).ppu.GetScreen().rgbPixels == (rgbResult==Nes::RESULT_OK));
#endif
            Nes::Core::Sound::Output audio(pcm,641);
            assert(emulator.Execute(nullptr,&audio,&pads)>=0);
        }
        std::vector<uint64_t> frameHashes;
        for(unsigned frame=0;frame<240;frame++) {
            assert(video.SetDecoder(Nes::Api::Video::Decoder(
                static_cast<Nes::Api::Video::DecoderPreset>((frame/48)%5)))>=0);
#ifdef RG_TEST_DIRECT_RGB
            const auto rgbResult=video.PrepareRgbFrame();
            assert(rgbResult>=0);
            if(mapper==4 || mapper==1 || mapper==0) assert(rgbResult==Nes::RESULT_OK);
            assert(static_cast<Nes::Core::Machine&>(emulator).ppu.GetScreen().rgbPixels == (rgbResult==Nes::RESULT_OK));
            video.SetRgbFrameBuffer(frame % 2 ? alternate.data() : nullptr);
#endif
            pads.pad[0].buttons=frame&0xff; pads.pad[1].buttons=(frame^0x55)&0xff;
            Nes::Core::Sound::Output audio(pcm,641);
            Nes::Core::Video::Output output(pixels.data(),512);
#ifdef RG_TEST_DEFERRED_VIDEO
            const uint16_t *directPixels = nullptr;
#ifdef RG_TEST_DIRECT_RGB
            if (!(frame % 3))
                video.SetFrameWrites(false);
            else if (frame % 2)
                directPixels = video.GetRgbFrame();
            assert(bool(directPixels) == bool(frame % 3 && frame % 2 && rgbResult == Nes::RESULT_OK));
            if (directPixels) assert(directPixels == alternate.data());
#endif
            assert(emulator.Execute(nullptr,&audio,&pads)>=0);
#ifdef RG_TEST_DIRECT_RGB
            video.SetFrameWrites(true);
#endif
            if (directPixels)
                memcpy(pixels.data(), directPixels, 512 * 240);
            else if(frame%3)
                assert(video.Blit(output)>=0);
#else
            assert(emulator.Execute(frame%3?&output:nullptr,&audio,&pads)>=0);
#endif
            hash(audioHash,pcm,audio.length[0]*sizeof(pcm[0]));
            if(frame%3) hash(videoHash,pixels.data(),pixels.size()*sizeof(pixels[0]));
            uint64_t frameHash=14695981039346656037ULL;
            if(frame%3) hash(frameHash,pixels.data(),pixels.size()*sizeof(pixels[0]));
            frameHashes.push_back(frameHash);
            if(frame==119) {
                std::stringstream saved;
                assert(machine.SaveState(saved,Nes::Api::Machine::NO_COMPRESSION)>=0);
                assert(machine.LoadState(saved)>=0); probe.install(hooks);
#ifdef RG_NESTOPIA_READ_BANK_SUPPORTED
                if(mapper==0 || mapper==4)
                    assert(static_cast<Nes::Core::Machine&>(emulator).cpu.GetDirectReadPageCount()==128);
#endif
            }
        }
        std::stringstream saved; assert(machine.SaveState(saved,Nes::Api::Machine::NO_COMPRESSION)>=0);
        std::string bytes=saved.str(); hash(stateHash,bytes.data(),bytes.size());
        std::string name=std::string(pal?"pal":"ntsc")+(scene==3?"-unlimited":scene==2?"-crowded":toggleRendering?"-toggle":"");
        if(scenario) name+="-mapper"+std::to_string(scenario);
        if(hooks) {
            assert(!(hooks&1) || probe.lines>1000);
            assert(!(hooks&2) || probe.patterns>1000);
            assert(!(hooks&4) || probe.names>1000);
            assert(!(hooks&8) || (probe.active>100 && probe.blank>100));
            hash(stateHash,&probe.digest,sizeof(probe.digest));
            std::ofstream(name+".trace",std::ios::binary).write((const char*)&probe.digest,sizeof(probe.digest));
        }
        std::ofstream(name+".state",std::ios::binary).write(bytes.data(),bytes.size());
        std::ofstream(name+".frames",std::ios::binary).write((const char*)frameHashes.data(),frameHashes.size()*sizeof(frameHashes[0]));
        std::ofstream(name+".video",std::ios::binary).write((const char*)pixels.data(),pixels.size()*2);
    }
    printf("Video/audio/state fingerprints: %016llx %016llx %016llx\n",
           (unsigned long long)videoHash,(unsigned long long)audioHash,(unsigned long long)stateHash);
}
'''

RUNNER = r'''
#ifdef RG_NESTOPIA_READ_BANK_SUPPORTED
struct ReadBankProbe {
    const uint8_t* data=nullptr;
    const Nes::Core::Io::Port* next=nullptr;
    static Nes::Core::Data NST_REGCALL pure(void* p,Nes::Core::Address a) {
        return static_cast<ReadBankProbe*>(p)->data[a&8191];
    }
    static Nes::Core::Data NST_REGCALL other(void* p,Nes::Core::Address a) {
        return pure(p,a)^0x80;
    }
    static void NST_REGCALL write(void*,Nes::Core::Address,Nes::Core::Data) {}
    static Nes::Core::Data NST_REGCALL chained(void* p,Nes::Core::Address a) {
        return static_cast<ReadBankProbe*>(p)->next->Peek(a)^0x40;
    }
};
static void read_bank_contract() {
    Nes::Api::Emulator emulator;
    auto& cpu=static_cast<Nes::Core::Machine&>(emulator).cpu;
    std::vector<uint8_t> a(8192),b(8192);
    for(unsigned i=0;i<8192;i++) { a[i]=(i^0x37)&255; b[i]=(i^0x6b)&255; }
    ReadBankProbe probe,chain; probe.data=a.data();
    cpu.Map(0x8000,0x9fff).Set(&probe,&ReadBankProbe::pure,&ReadBankProbe::write);
    cpu.MapReadBank(0x8000,0x9fff,&probe,&ReadBankProbe::pure,&probe.data);
    assert(cpu.GetDirectReadPageCount()==32);
    for(unsigned i=0;i<8192;i++) assert(cpu.Peek(0x8000+i)==a[i]);
    probe.data=b.data(); // The live bank pointer changes without changing handlers.
    for(unsigned i=0;i<8192;i++) assert(cpu.Peek(0x8000+i)==b[i]);
    auto& retained=cpu.Map(0x8123);
    retained.Set(&ReadBankProbe::write); // A writer change preserves a pure reader.
    assert(cpu.GetDirectReadPageCount()==32 && cpu.Peek(0x8123)==b[0x123]);
    retained.Set(&ReadBankProbe::other);
    assert(cpu.GetDirectReadPageCount()==31 && cpu.Peek(0x8123)==(b[0x123]^0x80));
    assert(cpu.Peek(0x8122)==b[0x122]);
    cpu.MapReadBank(0x8000,0x9fff,&probe,&ReadBankProbe::pure,&probe.data);
    assert(cpu.GetDirectReadPageCount()==31); // A mixed page cannot opt in.
    retained.Set(&ReadBankProbe::pure,&ReadBankProbe::write);
    cpu.MapReadBank(0x8000,0x9fff,&probe,&ReadBankProbe::pure,&probe.data);
    assert(cpu.GetDirectReadPageCount()==32);
    retained=Nes::Core::Io::Port(&probe,&ReadBankProbe::other,&ReadBankProbe::write);
    assert(cpu.GetDirectReadPageCount()==31 && cpu.Peek(0x8123)==(b[0x123]^0x80));
    cpu.Map(0x8000,0x9fff).Set(&probe,&ReadBankProbe::pure,&ReadBankProbe::write);
    cpu.MapReadBank(0x8000,0x9fff,&probe,&ReadBankProbe::pure,&probe.data);
    chain.next=cpu.Link(0x81aa,Nes::Core::Cpu::LEVEL_HIGH,&chain,&ReadBankProbe::chained,&ReadBankProbe::write);
    assert(cpu.GetDirectReadPageCount()==31 && cpu.Peek(0x81aa)==(b[0x1aa]^0x40));
    cpu.Unlink(0x81aa,&chain,&ReadBankProbe::chained,&ReadBankProbe::write);
    assert(cpu.Peek(0x81aa)==b[0x1aa]);
    cpu.MapReadBank(0x8000,0x9fff,&probe,&ReadBankProbe::pure,&probe.data);
    assert(cpu.GetDirectReadPageCount()==32);
}
#endif
static std::string rom(bool pal) {
    std::string data(16 + 16384 + 8192, '\0');
    memcpy(&data[0], "NES\x1a", 4);
    data[4] = 1; data[5] = 1; data[6] = 2; data[9] = pal;
    // Write a battery byte and loop forever. All interrupt vectors point here.
    const unsigned char program[] = {0x78,0xa9,0x5a,0x8d,0x00,0x60,0x4c,0x06,0xc0};
    memcpy(&data[16], program, sizeof(program));
    for (int i = 0; i < 3; ++i) { data[16+16384-6+i*2] = 0; data[16+16384-5+i*2] = char(0xc0); }
    return data;
}
#ifdef RG_TEST_DIRECT_RGB
static void rgb_output_contract() {
    Nes::Api::Emulator emulator;
    Nes::Api::Machine machine(emulator);
    std::string image=rom(false);
    MemoryStreamBuffer buffer(image.data(),image.size()); std::istream input(&buffer);
    assert(machine.Load(input,Nes::Api::Machine::FAVORED_NES_NTSC)>=0);
    Nes::Api::Input controllers(emulator);
    assert(controllers.AutoSelectControllers()>=0);
    Nes::Api::Video video(emulator);
    Nes::Api::Video::RenderState state;
    state.width=256; state.height=240; state.bits.count=16;
    state.bits.mask.r=0xf800; state.bits.mask.g=0x07e0; state.bits.mask.b=0x001f;
    assert(video.SetRenderState(state)>=0);
    assert(machine.Power(true)>=0);
    auto &screen=static_cast<Nes::Core::Machine&>(emulator).ppu.GetScreen();
    assert(!screen.rgbPixels);
    assert(video.PrepareRgbFrame()==Nes::RESULT_OK && screen.rgbPixels);
    assert(video.GetRgbFrame() == screen.pixels);
    // RGB copying must accept the same unaligned, padded output as indexed blits.
    for(unsigned i=0;i<256*240;i++) screen.pixels[i]=uint16_t(i*313U);
    const unsigned pitch=519;
    std::vector<unsigned char> bytes(pitch*240+2,0xa5);
    Nes::Core::Video::Output output(bytes.data()+1,pitch);
    assert(video.Blit(output)>=0);
    for(unsigned y=0;y<240;y++) {
        assert(!memcmp(bytes.data()+1+y*pitch,screen.pixels+y*256,512));
        for(unsigned x=512;x<pitch;x++) assert(bytes[1+y*pitch+x]==0xa5);
    }
    assert(bytes.front()==0xa5 && bytes.back()==0xa5);
    assert(controllers.ConnectController(1,Nes::Api::Input::ZAPPER)>=0);
    assert(video.PrepareRgbFrame()==Nes::RESULT_NOP && !screen.rgbPixels);
    assert(controllers.ConnectController(1,Nes::Api::Input::PAD2)>=0);
    assert(video.PrepareRgbFrame()==Nes::RESULT_OK && screen.rgbPixels);
    // A format change cannot reinterpret RGB pixels as palette indices.
    state.bits.count=32; state.bits.mask.r=0xff0000; state.bits.mask.g=0xff00; state.bits.mask.b=0xff;
    assert(video.SetRenderState(state)>=0);
    assert(video.Blit(output)==Nes::RESULT_ERR_INVALID_PARAM);
    assert(video.PrepareRgbFrame()==Nes::RESULT_NOP && !screen.rgbPixels);
    state.bits.count=16; state.bits.mask.r=0xf800; state.bits.mask.g=0x07e0; state.bits.mask.b=0x001f;
    assert(video.SetRenderState(state)>=0);
    assert(video.PrepareRgbFrame()==Nes::RESULT_OK && screen.rgbPixels);
    assert(video.PrepareRgbFrame(false)==Nes::RESULT_NOP && !screen.rgbPixels);
    assert(machine.Unload()>=0);
    image=rom(false); image[6]=0x12; // MMC1 cartridges use the same RGB path with ordinary pads.
    MemoryStreamBuffer otherBuffer(image.data(),image.size()); std::istream other(&otherBuffer);
    assert(machine.Load(other,Nes::Api::Machine::FAVORED_NES_NTSC)>=0);
    assert(machine.Power(true)>=0);
    assert(video.PrepareRgbFrame()==Nes::RESULT_OK && screen.rgbPixels);
}
#endif
int main() {
    bool assertionsEnabled = false;
    assert(assertionsEnabled = true);
    if (!assertionsEnabled) std::abort();
    char bytes[] = "abcdef";
    MemoryStreamBuffer buffer(bytes, 6); std::istream input(&buffer);
    input.seekg(-2, std::ios::end); assert(input.tellg() == 4); assert(input.get() == 'e');
    input.seekg(-3, std::ios::cur); assert(input.get() == 'c');
    input.seekg(7); assert(input.fail()); input.clear(); input.seekg(0); assert(input.get() == 'a');
    for (bool pal : {false, true}) for (bool zip : {false, true}) {
        std::remove("test.sram.nestopia.battery");
        zipped = rom(pal);
        std::ofstream("test.nes", std::ios::binary).write(zipped.data(), zipped.size());
        Nes::Api::Emulator emulator; Nes::Api::Machine machine(emulator);
        Nes::Api::User::fileIoCallback.Set(file_io, nullptr);
        assert(load_image(machine, zip ? "test.zip" : "test.nes") >= 0);
        assert(machine.GetDesiredMode() == (pal ? Nes::Api::Machine::PAL : Nes::Api::Machine::NTSC));
        assert(machine.SetMode(machine.GetDesiredMode()) >= 0);
        Nes::Api::Sound sound(emulator); assert(sound.SetSampleRate(32000) >= 0);
        assert(machine.Power(true) >= 0);
        Nes::Core::Input::Controllers pads;
        unsigned total = 0;
        for (int frame = 0; frame < 600; ++frame) {
            int16_t samples[643]; std::fill(samples, samples+643, 12345);
            Nes::Core::Sound::Output output(samples+1, 641);
            assert(emulator.Execute(nullptr, &output, &pads) >= 0);
            assert(output.length[0] <= 641 && samples[0] == 12345 && samples[642] == 12345);
            total += output.length[0];
        }
        // Physical frame frequencies are ~60.10 / 50.007 Hz.
        const unsigned expected = pal ? 383950 : 319475;
        assert(total > expected-1500 && total < expected+1500);
        std::stringstream state;
        assert(machine.SaveState(state, Nes::Api::Machine::NO_COMPRESSION) >= 0);
        assert(machine.LoadState(state) >= 0);
        assert(machine.Power(false) >= 0);
        std::ifstream saved("test.sram.nestopia.battery", std::ios::binary);
        assert(saved && saved.get() == 0x5a);
        // Re-load a fresh machine to prove adapter callbacks restore SRAM.
        assert(machine.Unload() >= 0);
        const unsigned char readback[] = {0x78,0xad,0x00,0x60,0x8d,0x01,0x60,0x4c,0x07,0xc0};
        memcpy(&zipped[16], readback, sizeof(readback));
        std::ofstream("test.nes", std::ios::binary).write(zipped.data(), zipped.size());
        assert(load_image(machine, "test.nes") >= 0);
        assert(machine.Power(true) >= 0);
        assert(emulator.Execute(nullptr, nullptr, &pads) >= 0);
        assert(machine.Power(false) >= 0);
        std::ifstream restored("test.sram.nestopia.battery", std::ios::binary);
        assert(restored.get() == 0x5a && restored.get() == 0x5a);
        assert(machine.Unload() >= 0);
    }
    // Read both hardware NES ports into battery RAM using a generated ROM.
    for (int active=0; active<2; ++active) {
        // A known baseline reproduces Linux's original checksum/save failure
        // on Windows too, rather than depending on power-on RAM contents.
        const std::string initialRam(8192, '\0');
        std::ofstream("test.sram.nestopia.battery",std::ios::binary).write(initialRam.data(),initialRam.size());
        zipped=rom(false);
        const unsigned char program[] = {
            0x78,0xa9,1,0x8d,0x16,0x40,0xa9,0,0x8d,0x16,0x40,
            0xad,0x16,0x40,0x29,1,0x8d,0,0x60,
            0xad,0x17,0x40,0x29,1,0x8d,1,0x60,0x4c,1,0xc0};
        memcpy(&zipped[16],program,sizeof(program));
        Nes::Api::Emulator emulator; Nes::Api::Machine machine(emulator);
        assert(load_image(machine,"test.zip")>=0);
        assert(Nes::Api::Input(emulator).AutoSelectControllers()>=0);
        assert(machine.Power(true)>=0);
        Nes::Core::Input::Controllers pads;
        pads.pad[active].buttons=convert_buttons(RG_KEY_A);
        pads.pad[1-active].buttons=convert_buttons(RG_KEY_B);
        assert(emulator.Execute(nullptr,nullptr,&pads)>=0);
        assert(machine.Power(false)>=0);
        std::ifstream saved("test.sram.nestopia.battery",std::ios::binary);
        assert(saved.get()==(active==0) && saved.get()==(active==1));
        saved.close();
        // Reload the cartridge so the saved pressed-state becomes its battery
        // checksum baseline. A power toggle alone keeps the original baseline;
        // returning RAM to that original value may intentionally skip saving.
        assert(machine.Unload()>=0);
        assert(load_image(machine,"test.zip")>=0);
        assert(Nes::Api::Input(emulator).AutoSelectControllers()>=0);
        assert(machine.Power(true)>=0);
        pads.pad[0].buttons=pads.pad[1].buttons=0;
        assert(emulator.Execute(nullptr,nullptr,&pads)>=0);
        assert(machine.Power(false)>=0);
        std::ifstream released("test.sram.nestopia.battery",std::ios::binary);
        assert(released.get()==0 && released.get()==0);
    }
#ifdef RG_TEST_DIRECT_RGB
    rgb_output_contract();
#endif
#ifdef RG_NESTOPIA_READ_BANK_SUPPORTED
    read_bank_contract();
#endif
    performance_regression();
    fds_regression();
}
'''


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--source", type=Path, default=COMPONENT / "upstream", help="Checkout of the pinned Nestopia source")
    parser.add_argument('--fds-only', action='store_true', help='Run only the generated FDS BIOS/disk regression')
    parser.add_argument("--cxx", default="c++")
    parser.add_argument("--upstream", action="store_true", help="Test the unmodified pinned core for differential comparison")
    parser.add_argument("--direct-rgb", action="store_true", help="Exercise the optional fused RGB raster output")
    parser.add_argument("--artifacts", type=Path, help="Keep the native executable and final states for diagnosis")
    parser.add_argument("--reference", type=Path, help="Compare all frame fingerprints with a prior --upstream --artifacts run")
    parser.add_argument("--scalar-fds-timer", action="store_true", help="Keep scalar FDS device clocks in the prepared core")
    parser.add_argument("--benchmark", type=Path, metavar="ROM", help="Benchmark a local, extracted NES or FDS image")
    parser.add_argument("--benchmark-copy", action="store_true", help="Benchmark RGB output with the intermediate frame copy")
    parser.add_argument("--manifest", type=Path, help="Replay file for --benchmark (defaults to ROM.bench)")
    parser.add_argument("--bios", type=Path, help="Local disksys.rom for --benchmark")
    parser.add_argument("--sprite-limit", type=int, choices=(0, 1), default=1)
    parser.add_argument("--palette", type=int, choices=range(5), default=0)
    parser.add_argument("--repeat", type=int, choices=range(1, 11), default=1)
    parser.add_argument("--opt-level", type=int, choices=range(4), help="Host compiler optimization level")
    args = parser.parse_args()
    source_core = args.source.resolve() / "source/core"
    adapter = (ROOT / "retro-core/main/main_nestopia.cpp").read_text()
    stream_and_io = adapter[adapter.index("class MemoryStreamBuffer"):adapter.index("static void draw_nsf_overlay")]
    load = adapter[adapter.index("static Nes::Result load_image"):adapter.index("static void handle_nsf_input")]
    with tempfile.TemporaryDirectory() as directory:
        temp = args.artifacts.resolve() if args.artifacts else Path(directory)
        temp.mkdir(parents=True, exist_ok=True)
        core = source_core
        if not args.upstream:
            spec = importlib.util.spec_from_file_location("prepare_core", COMPONENT / "prepare_core.py")
            module = importlib.util.module_from_spec(spec)
            spec.loader.exec_module(module)
            core = module.prepare(source_core, temp / "core", batch_fds_timer=not args.scalar_fds_timer)
        source = temp / "test.cpp"
        buttons = adapter[adapter.index("static uint32_t convert_buttons"):adapter.index("static Nes::Result load_image")]
        deferred = "#define RG_TEST_DEFERRED_VIDEO 1\n" if not args.upstream else ""
        if args.direct_rgb:
            assert not args.upstream, 'Direct RGB requires the prepared core'
            deferred += '#define RG_TEST_DIRECT_RGB 1\n'
        fds_fixture = (ROOT / 'tools/tests/nestopia_fds.inc').read_text()
        if args.benchmark:
            runner = (ROOT / 'tools/tests/nestopia_benchmark.inc').read_text()
        else:
            runner = DIFFERENTIAL + fds_fixture + ('int main() { fds_regression(); }\n' if args.fds_only else RUNNER)
        source.write_text(deferred + PRELUDE + stream_and_io + buttons + load + runner)
        compiler = str(Path(args.cxx).resolve()) if Path(args.cxx).exists() else args.cxx
        command = [compiler] + (["c++"] if Path(args.cxx).stem == "zig" else [])
        prefix = len(command)
        # Exercise the exact production options with the Xtensa 16-bit wchar_t
        # ABI. The normal Linux host compiler uses 32-bit wchar_t and otherwise
        # misses the firmware's NstCore.hpp narrowing failure.
        component = (COMPONENT / "CMakeLists.txt").read_text()
        production_options = re.search(r"rg_setup_compile_options\((.*?)\)", component, re.S).group(1).split()
        wide_test = temp / "wide.cpp"
        wide_test.write_text('''#include "NstCore.hpp"
static_assert(sizeof(wchar_t)==2, "Test the Xtensa wchar_t ABI");
int main() {
    if (Nes::Core::StringCompare(L"mMc3", L"MMC3") != 0) return 1;
    if (Nes::Core::StringCompare(L"a", L"B") >= 0) return 2;
    if (Nes::Core::StringCompare(L"z", L"Y") <= 0) return 3;
    return 0;
}
''')
        wide_executable = temp / "wide.exe"
        subprocess.run(command + ["-std=c++11", "-fshort-wchar", "-Werror=narrowing"] + production_options +
                       ["-I" + str(core), str(wide_test), "-o", str(wide_executable)], check=True)
        subprocess.run([str(wide_executable)], check=True)
        opt_level = args.opt_level if args.opt_level is not None else (3 if args.benchmark else 1)
        command += ["-std=c++11", f"-O{opt_level}", "-UNDEBUG", "-DNST_NO_ZLIB", "-fno-rtti", "-Wno-narrowing",
                    "-I" + str(core), "-I" + str(core / "api"), "-I" + str(ROOT / "components/retro-go"),
                    "-I" + str(ROOT / "retro-core/main")]
        sources = [source] + list(core.rglob("*.cpp"))
        objects = [temp / f"{index}.o" for index in range(len(sources))]
        headers = hashlib.sha256()
        for path in sorted(core.rglob('*.hpp')):
            headers.update(path.read_bytes())
        compile_key = headers.digest() + repr(command).encode()
        def compile_one(item):
            path, obj = item
            extra = b''.join(p.read_bytes() for p in sorted(core.glob('*.inc'))) if path.name == 'NstPpu.cpp' else b''
            if args.benchmark and path == source:
                extra += (ROOT / "retro-core/main/nestopia_replay.hpp").read_bytes()
            signature = hashlib.sha256(compile_key + str(path).encode() + path.read_bytes() + extra).hexdigest()
            stamp = obj.with_suffix('.sha256')
            if args.artifacts and obj.exists() and stamp.exists() and stamp.read_text() == signature:
                return
            subprocess.run(command + ["-c", str(path), "-o", str(obj)], check=True)
            stamp.write_text(signature)
        # Bound compiler memory use on Windows and small CI workers.
        with ThreadPoolExecutor(max_workers=4) as pool:
            list(pool.map(compile_one, zip(sources, objects)))
        executable = temp / "nestopia-test.exe"
        command = command[:prefix] + [str(obj) for obj in objects] + ["-o", str(executable)]
        # A response file avoids Windows' command length limit.
        response = temp / "args.rsp"
        response.write_text("\n".join('"' + arg.replace('\\', '/') + '"' for arg in command[prefix:]))
        subprocess.run(command[:prefix] + ["@" + str(response)], check=True)
        if args.benchmark:
            image = args.benchmark.resolve(strict=True)
            if image.suffix.lower() == ".zip":
                parser.error("extract the selected ZIP member before benchmarking on the host")
            manifest = args.manifest or Path(str(image) + ".bench")
            parameters = [str(image), str(manifest.resolve(strict=True)) if args.manifest or manifest.exists() else "-",
                          str(args.bios.resolve(strict=True)) if args.bios else "-", str(args.sprite_limit), str(args.palette),
                          str(int(args.benchmark_copy))]
            for _ in range(args.repeat):
                subprocess.run([str(executable), *parameters], cwd=temp, check=True)
            return
        run_dir = temp
        if args.artifacts:
            run_dir = args.artifacts.resolve()
            run_dir.mkdir(parents=True, exist_ok=True)
        result = subprocess.run([str(executable)], cwd=run_dir, capture_output=True, text=True)
        if result.returncode:
            print(result.stdout, end='')
            print(result.stderr, end='')
            result.check_returncode()
        print(result.stdout, end='')
        fds_fingerprint = re.search(r'FDS video/audio/state fingerprints: ([0-9a-f ]+)', result.stdout).group(1).strip()
        if args.reference:
            assert fds_fingerprint == (args.reference / 'fds-fingerprints.txt').read_text().strip(), 'Upstream FDS fingerprints differ'
            for path in run_dir.glob('fds-*.state'):
                assert path.read_bytes() == (args.reference / path.name).read_bytes(), f'FDS state differs: {path.name}'
        if args.artifacts:
            (run_dir / 'fds-fingerprints.txt').write_text(fds_fingerprint)
        if args.fds_only:
            print('PASS: 1440 FDS frames, original BIOS, RAM/BIOS reads, IRQs, disk sides, expansion audio, RGB/fallback and state reload')
            return
        fingerprint = re.search(r'Video/audio/state fingerprints: ([0-9a-f ]+)', result.stdout).group(1).strip()
        if args.reference:
            assert fingerprint == (args.reference / 'fingerprints.txt').read_text().strip(), 'Upstream frame fingerprints differ'
            for pattern in ('*.state', '*.trace', '*.frames'):
                for path in run_dir.glob(pattern):
                    assert path.read_bytes() == (args.reference / path.name).read_bytes(), f'State/trace differs: {path.name}'
            print('PASS: every rendered frame and audio sample, plus final save states, match upstream')
        if args.artifacts:
            (run_dir / 'fingerprints.txt').write_text(fingerprint)
    print("PASS: production 16-bit wchar_t options, ZIP/PAL/NTSC ROMs, 2400 audio guard frames, 60480 video/audio stress frames (16 mapper IDs + 15 callback combinations), callback traces, states/battery IO, independent NES ports")


if __name__ == "__main__":
    main()
