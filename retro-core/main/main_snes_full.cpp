#include "shared.h"

#include "rg_snes9x_port.h"
#include "rg_snes_memmap.h"
#include "apu/apu.h"
#include "controls.h"
#include "display.h"
#include "gfx.h"
#include "movie.h"
#include "snapshot.h"
#include <algorithm>

#ifdef RG_SNES_PROFILE
#include "snes_profile.h"
#include <cinttypes>
unsigned snes_profile_ppu;
unsigned snes_profile_apu;
unsigned snes_profile_dsp;
unsigned snes_profile_spc;
#ifndef RG_PERF_PROFILE
static unsigned audio_submit_cycles;
static unsigned frame_cycles;
static unsigned present_cycles;
static int profile_frames;
static int profile_draws;
static int profile_presents;
static int profile_budget_skips;
static int profile_lcd_skips;
static int64_t profile_start;
static rg_display_transfer_stats_t profile_display;
static rg_audio_queue_stats_t profile_audio;
#endif
#endif

static rg_surface_t *picture;
static std::string sram_path;
static int rendered_width;
static int rendered_height;
static int rendered_pitch;
static rg_audio_frame_t samples[256];

static const struct
{
    uint32_t button;
    const char *name;
} buttons[] = {
    {RG_KEY_UP, "Up"}, {RG_KEY_DOWN, "Down"}, {RG_KEY_LEFT, "Left"}, {RG_KEY_RIGHT, "Right"},
    {RG_KEY_A, "A"}, {RG_KEY_B, "B"}, {RG_KEY_X, "X"}, {RG_KEY_Y, "Y"},
    {RG_KEY_L, "L"}, {RG_KEY_R, "R"}, {RG_KEY_START, "Start"}, {RG_KEY_SELECT, "Select"},
};

static int mouse_port;
static int16 mouse_x, mouse_y;
static constexpr unsigned mouse_id = 64;

static void init_controls()
{
    S9xUnmapAllControls();
    for (int player = 0; player < RG_PLAYER_COUNT; ++player)
    {
        if (player < 2)
            S9xSetController(player, CTL_JOYPAD, player, 0, 0, 0);
        for (unsigned i = 0; i < RG_COUNT(buttons); ++i)
        {
            char command[24];
            snprintf(command, sizeof(command), "Joypad%d %s", player + 1, buttons[i].name);
            S9xMapButton(player * RG_COUNT(buttons) + i, S9xGetCommandT(command), false);
        }
    }
#if defined(CONFIG_RG_BLUETOOTH) && defined(RG_ENABLE_NETWORKING)
    Settings.MultiPlayer5Master = true;
    S9xSetController(1, CTL_MP5, 1, 2, 3, -1);
#endif
    Settings.MouseMaster = true;
    if (mouse_port)
    {
        S9xSetController(mouse_port - 1, CTL_MOUSE, 0, 0, 0, 0);
        S9xMapPointer(mouse_id, S9xGetCommandT("Pointer Mouse1"), false);
        S9xMapButton(mouse_id + 1, S9xGetCommandT("Mouse1 L"), false);
        S9xMapButton(mouse_id + 2, S9xGetCommandT("Mouse1 R"), false);
    }
    rg_input_native_devices(false, mouse_port != 0);
    S9xVerifyControllers();
    S9xControlsSoftReset();
}

static void update_controls()
{
    if (mouse_port)
    {
        rg_mouse_t mouse;
        rg_input_mouse(&mouse);
        // Snes9x subtracts the previous position using a signed 16-bit delta.
        mouse_x += std::clamp(mouse.dx, -127, 127);
        mouse_y += std::clamp(mouse.dy, -127, 127);
        S9xReportPointer(mouse_id, mouse_x, mouse_y);
        S9xReportButton(mouse_id + 1, (mouse.buttons | mouse.pressed) & 1);
        S9xReportButton(mouse_id + 2, (mouse.buttons | mouse.pressed) & 2);
    }
    for (int player = 0; player < RG_PLAYER_COUNT; ++player)
    {
        uint32_t keys = rg_input_read_gamepad_gameplay(static_cast<rg_player_t>(player));
        if (keys & RG_KEY_MENU)
        {
            // Expose the buttons missing on the stock ten-button handheld.
            if (keys & RG_KEY_START) keys |= RG_KEY_X;
            if (keys & RG_KEY_SELECT) keys |= RG_KEY_Y;
            if (keys & RG_KEY_B) keys |= RG_KEY_L;
            if (keys & RG_KEY_A) keys |= RG_KEY_R;
            keys &= ~(RG_KEY_START | RG_KEY_SELECT | RG_KEY_B | RG_KEY_A);
        }
        for (unsigned i = 0; i < RG_COUNT(buttons); ++i)
            S9xReportButton(player * RG_COUNT(buttons) + i, keys & buttons[i].button);
    }
}

static void submit_audio(void *)
{
    int available = S9xGetSampleCount() / 2;
    while (available > 0)
    {
        int count = std::min(available, static_cast<int>(RG_COUNT(samples)));
        if (!S9xMixSamples(reinterpret_cast<uint8 *>(samples), count * 2))
            break;
#if defined(RG_SNES_PROFILE) && !defined(RG_PERF_PROFILE)
        {
            SnesProfileScope profile(audio_submit_cycles);
            rg_audio_submit(samples, count);
        }
#else
        rg_audio_submit(samples, count);
#endif
        available -= count;
    }
}

static bool save_state(const char *path)
{
    return S9xFreezeGame(path);
}

static bool load_state(const char *path)
{
    bool loaded = S9xUnfreezeGame(path);
    if (loaded)
        S9xClearSamples();
    return loaded;
}

static bool reset_game(bool hard)
{
    S9xAutoSaveSRAM();
    if (hard)
        S9xReset();
    else
        S9xSoftReset();
    S9xClearSamples();
    return true;
}

static bool screenshot(const char *path, int width, int height)
{
    return rg_surface_save_image_file(picture, path, width, height);
}

static void event_handler(int event, void *)
{
    if (event == RG_EVENT_REDRAW)
    {
        rg_display_sync(true);
        rg_display_submit(picture, RG_DISPLAY_SUBMIT_BORROW);
    }
    else if (event == RG_EVENT_SHUTDOWN)
        S9xAutoSaveSRAM();
}

static bool present_frame()
{
    if (!rendered_width || !rendered_height || !rg_display_sync(false))
        return false;
    picture->width = rendered_width;
    picture->height = rendered_height;
    // Keep the display-side raster packed. Snes9x renders 256-wide frames
    // with its maximum-width pitch, but DMA/cache sync needs only the pixels.
    const int row_bytes = rendered_width * sizeof(uint16_t);
    picture->stride = row_bytes;
    auto *dest = static_cast<uint8_t *>(picture->data);
    const auto *source = reinterpret_cast<const uint8_t *>(GFX.Screen);
    if (rendered_pitch == row_bytes)
        memcpy(dest, source, size_t(row_bytes) * rendered_height);
    else
        for (int y = 0; y < rendered_height; ++y)
            memcpy(dest + y * row_bytes, source + y * rendered_pitch, row_bytes);
    // The display owns this copy until staging finishes. PPA can release it
    // before waiting for TE, while the core draws into its separate GFX.Screen.
    rg_display_submit(picture, RG_DISPLAY_SUBMIT_BORROW);
    return true;
}

static rg_gui_event_t mouse_port_cb(rg_gui_option_t *option, rg_gui_event_t event)
{
    if (event == RG_DIALOG_NEXT || event == RG_DIALOG_PREV || event == RG_DIALOG_ENTER)
    {
        mouse_port = (mouse_port + (event == RG_DIALOG_PREV ? 2 : 1)) % 3;
        rg_settings_set_number(NS_APP, "MousePort", mouse_port);
        init_controls();
    }
    strcpy(option->value, mouse_port == 1 ? "P1" : mouse_port == 2 ? "P2" : _("Off"));
    return RG_DIALOG_VOID;
}

static void options_handler(rg_gui_option_t *dest)
{
    static char value[] = "-";
    *dest++ = {0, "SNES Mouse", value, RG_DIALOG_FLAG_NORMAL, mouse_port_cb};
    *dest = RG_DIALOG_END;
}

void snes_main()
{
    const rg_handlers_t handlers = {
        .loadState = load_state,
        .saveState = save_state,
        .reset = reset_game,
        .screenshot = screenshot,
        .event = event_handler,
        .options = options_handler,
    };
    rg_app_t *app = rg_system_reinit(AUDIO_SAMPLE_RATE, &handlers, nullptr);
    picture = rg_surface_create(MAX_SNES_WIDTH, MAX_SNES_HEIGHT, RG_PIXEL_565_LE, 0);
    if (!picture)
        RG_PANIC("Snes9x framebuffer allocation failed");
    picture->width = SNES_WIDTH;
    picture->height = SNES_HEIGHT;
    rg_surface_fill(picture, nullptr, 0);

    Settings.FrameTimePAL = 20000;
    Settings.FrameTimeNTSC = 16667;
    Settings.SixteenBitSound = TRUE;
    Settings.Stereo = TRUE;
    Settings.SoundPlaybackRate = AUDIO_SAMPLE_RATE;
    Settings.SoundInputRate = 32040;
    Settings.InterpolationMethod = DSP_INTERPOLATION_GAUSSIAN;
    Settings.Transparency = TRUE;
    Settings.HDMATimingHack = 100;
    Settings.SuperFXClockMultiplier = 100;
    Settings.MaxSpriteTilesPerLine = 34;
    Settings.BlockInvalidVRAMAccessMaster = TRUE;
    Settings.AutoSaveDelay = 10;
    Settings.DontSaveOopsSnapshot = TRUE;
    if (!Memory.Init() || !S9xInitAPU() || !S9xInitSound(64) || !S9xGraphicsInit())
        RG_PANIC("Snes9x initialization failed");
    S9xSetSoundMute(FALSE);
    S9xSetSamplesAvailableCallback(submit_audio, nullptr);
    mouse_port = std::clamp(int(rg_settings_get_number(NS_APP, "MousePort", 0)), 0, 2);
    init_controls();
    S9xMovieInit();

    bool loaded;
    if (rg_extension_match(app->romPath, "zip"))
    {
        void *data = nullptr;
        size_t size = 0;
        loaded = rg_storage_unzip_file(app->romPath, nullptr, &data, &size, 0) &&
            size >= 0x2000 && size <= CMemory::MAX_ROM_SIZE &&
            Memory.LoadROMMem(static_cast<const uint8 *>(data), size, app->romPath);
        free(data);
    }
    else
    {
        loaded = Memory.LoadROM(app->romPath);
    }
    if (!loaded)
        RG_PANIC("Snes9x ROM loading failed");

    char *path = rg_emu_get_path(RG_PATH_SAVE_SRAM, app->romPath);
    sram_path = path;
    free(path);
    Memory.LoadSRAM(sram_path.c_str());
    if (app->bootFlags & RG_BOOT_RESUME)
        rg_emu_load_state(app->saveSlot);
    rg_system_set_tick_rate(Memory.ROMFramesPerSecond);
    rg_system_apply_saved_overclock();
    // SNES budgets rendering below using measured frame time. The shared
    // monitor's busy-time heuristic cannot distinguish I2S pacing from load.
    app->frameskipDisplayOnly = true;

    int skip = 0;
    int render_debt = 0;
    int unpresented = 0;
#if defined(RG_SNES_PROFILE) && !defined(RG_PERF_PROFILE)
    profile_start = rg_system_timer();
    profile_display = rg_display_get_transfer_stats();
    profile_audio = rg_audio_get_queue_stats();
#endif
    bool menu_pressed = false;
    bool menu_chord = false;
    for (;;)
    {
        uint32_t keys = rg_input_read_gamepad();
        if (keys & RG_KEY_MENU)
        {
            menu_pressed = true;
            menu_chord |= (keys & ~RG_KEY_MENU) != 0;
        }
        else if (menu_pressed)
        {
            if (!menu_chord)
            {
                S9xAutoSaveSRAM();
                rg_gui_game_menu();
                render_debt = 0;
            }
            menu_pressed = menu_chord = false;
        }
        else if (keys & RG_KEY_OPTION)
        {
            rg_gui_options_menu();
            render_debt = 0;
        }

        int64_t start = rg_system_timer();
        const uint32_t audioWaitStart = rg_system_get_audio_wait_time();
#if defined(RG_SNES_PROFILE) && !defined(RG_PERF_PROFILE)
        unsigned profile_frame_start = esp_cpu_get_cycle_count();
#endif
        rendered_width = rendered_height = 0;
        bool manual = app->frameskipManual;
        IPPU.RenderThisFrame = manual ? skip == 0 : render_debt <= 0 || unpresented >= 5;
#if defined(RG_SNES_PROFILE) && !defined(RG_PERF_PROFILE)
        profile_budget_skips += !manual && !IPPU.RenderThisFrame;
#endif
        update_controls();
        RG_PERF_BEGIN(guest);
        S9xMainLoop();
        RG_PERF_END(CPU, guest);
        if (rendered_width)
            RG_PERF_RASTER();
#if defined(RG_SNES_PROFILE) && !defined(RG_PERF_PROFILE)
        const unsigned present_start = esp_cpu_get_cycle_count();
        frame_cycles += present_start - profile_frame_start;
#endif
        RG_PERF_BEGIN(present);
        bool presented = present_frame();
        RG_PERF_END(VIDEO, present);
#if defined(RG_SNES_PROFILE) && !defined(RG_PERF_PROFILE)
        present_cycles += esp_cpu_get_cycle_count() - present_start;
        profile_presents += presented;
        ++profile_frames;
        profile_draws += rendered_width != 0;
#endif
        int elapsed = rg_system_timer() - start;
#ifdef RG_PERF_PROFILE
        rg_perf_accumulate(RG_PERF_PPU, snes_profile_ppu, 1);
        rg_perf_accumulate(RG_PERF_APU, snes_profile_apu, 1);
        rg_perf_accumulate(RG_PERF_DSP, snes_profile_dsp, 1);
        rg_perf_accumulate(RG_PERF_SPC, snes_profile_spc, 1);
        snes_profile_ppu = snes_profile_apu = snes_profile_dsp = snes_profile_spc = 0;
#elif defined(RG_SNES_PROFILE)
        const int64_t now = start + elapsed;
        if (now - profile_start >= 3000000)
        {
            const auto display = rg_display_get_transfer_stats();
            const auto audio = rg_audio_get_queue_stats();
            printf("SNES profile: frames=%d render=%d present=%d wall_us=%lld cycles/frame=%u ppu=%u apu=%u spc=%u dsp=%u audio_submit=%u present_cycles=%u budget_skips=%d lcd_skips=%d render_debt=%d\n",
                   profile_frames, profile_draws, profile_presents, (long long)(now - profile_start),
                   frame_cycles / profile_frames, snes_profile_ppu / profile_frames,
                   snes_profile_apu / profile_frames, snes_profile_spc / profile_frames,
                   snes_profile_dsp / profile_frames, audio_submit_cycles / profile_frames,
                   present_cycles / profile_frames, profile_budget_skips, profile_lcd_skips, render_debt);
            printf("SNES output: lcd_changed=%" PRIu32 " lcd_unchanged=%" PRIu32 " ppa_us=%" PRIu32
                   " lcd_drain_us=%" PRIu32 " audio_queued=%" PRIu32 "/%" PRIu32 " audio_waits=%" PRIu32
                   " audio_gaps=%" PRIu32 " audio_errors=%" PRIu32
                   " audio_late_irqs=%" PRIu32 " audio_silence_frames=%" PRIu32 "\n",
                   display.changedFrames - profile_display.changedFrames,
                   display.unchangedUpdates - profile_display.unchangedUpdates,
                   display.ppaTimeUs - profile_display.ppaTimeUs, display.drainTimeUs - profile_display.drainTimeUs,
                   audio.queuedFrames, audio.capacityFrames, audio.producerWaits - profile_audio.producerWaits,
                   audio.dmaGapEvents - profile_audio.dmaGapEvents, audio.writeErrors - profile_audio.writeErrors,
                   audio.dmaLateEvents - profile_audio.dmaLateEvents,
                   audio.dmaSilenceFrames - profile_audio.dmaSilenceFrames);
            profile_display = display;
            profile_audio = audio;
            profile_frames = profile_draws = profile_presents = 0;
            snes_profile_ppu = snes_profile_apu = snes_profile_spc = snes_profile_dsp = 0;
            audio_submit_cycles = frame_cycles = present_cycles = 0;
            profile_budget_skips = profile_lcd_skips = 0;
            profile_start = now;
        }
#endif
        const int work = rg_system_get_frame_work(elapsed, audioWaitStart);
        rg_system_tick(work);
        skip = manual ? (skip ? skip - 1 : rg_system_get_frameskip()) : 0;
        unpresented = presented ? 0 : std::min(unpresented + 1, 5);
        int frame_time = app->frameTime;
        // Leave a little tolerance for the audio clock and FreeRTOS wake-up
        // jitter. Keep a bounded credit so an idle screen can't bank a burst.
        render_debt = std::clamp(render_debt + work - frame_time - 300,
                                 -frame_time / 3, frame_time);
    }
}

void S9xAutoSaveSRAM()
{
    if (sram_path.empty() || (!CPU.SRAMModified && !CPU.AutoSaveTimer))
        return;
    if (rg_storage_mkdir(rg_dirname(sram_path.c_str())) && Memory.SaveSRAM(sram_path.c_str()))
        rg_storage_commit();
    else
        RG_LOGE("Snes9x SRAM write failed: %s", sram_path.c_str());
}

bool8 S9xInitUpdate()
{
    // On P4 the display reads a separate picture. Check availability after
    // the CPU/PPU work, when the previous frame can already have been staged.
    const bool ready = CONFIG_IDF_TARGET_ESP32P4 || rg_system_get_app()->frameskipManual ||
                       IPPU.Interlace || GFX.DoInterlace || rg_display_sync(false);
#if defined(RG_SNES_PROFILE) && !defined(RG_PERF_PROFILE)
    profile_lcd_skips += !ready;
#endif
    return ready;
}
bool8 S9xContinueUpdate(int, int) { return TRUE; }
bool8 S9xDeinitUpdate(int width, int height)
{
    rendered_width = width;
    rendered_height = height;
    rendered_pitch = GFX.Pitch;
    return TRUE;
}

bool8 S9xOpenSnapshotFile(const char *path, bool8 read_only, STREAM *file)
{
    *file = OPEN_STREAM(path, read_only ? "rb" : "wb");
    return *file != nullptr;
}

void S9xCloseSnapshotFile(STREAM file) { CLOSE_STREAM(file); }
std::string S9xGetDirectory(s9x_getdirtype type)
{
    return type == BIOS_DIR ? RG_BASE_PATH_BIOS : rg_dirname(Memory.ROMFilename.c_str());
}

std::string S9xGetFilenameInc(std::string extension, s9x_getdirtype type)
{
    return S9xGetFilename(extension, type);
}

void S9xMessage(int type, int, const char *message)
{
    if (type == S9X_FATAL_ERROR)
        RG_PANIC(message);
    if (type == S9X_ERROR || type == S9X_WARNING)
        RG_LOGW("Snes9x: %s", message);
}

bool8 S9xOpenSoundDevice() { return TRUE; }
void S9xSyncSpeed() {}
void S9xExit() { rg_system_exit(); }
const char *S9xStringInput(const char *) { return nullptr; }
void S9xToggleSoundChannel(int) {}
void S9xHandlePortCommand(s9xcommand_t, int16, int16) {}
bool S9xPollButton(uint32, bool *) { return false; }
bool S9xPollAxis(uint32, int16 *) { return false; }
bool S9xPollPointer(uint32, int16 *, int16 *) { return false; }
