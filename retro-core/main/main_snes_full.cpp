#include "shared.h"

#include "rg_snes9x_port.h"
#include "snes9x.h"
#include "apu/apu.h"
#include "controls.h"
#include "display.h"
#include "gfx.h"
#include "memmap.h"
#include "movie.h"
#include "snapshot.h"
#include <algorithm>

#ifdef RG_SNES_PROFILE
#include "snes_profile.h"
unsigned snes_profile_ppu;
unsigned snes_profile_apu;
static unsigned audio_submit_cycles;
static unsigned frame_cycles;
static unsigned present_cycles;
static int profile_frames;
static int profile_draws;
static int profile_presents;
static int64_t profile_start;
#endif

static rg_surface_t *picture;
static rg_surface_t *alternate_picture;
static rg_surface_t core_picture;
static std::string sram_path;
static int rendered_width;
static int rendered_height;
static bool pending_field;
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

static void init_controls()
{
    S9xUnmapAllControls();
    for (int player = 0; player < RG_PLAYER_COUNT; ++player)
    {
        S9xSetController(player, CTL_JOYPAD, player, 0, 0, 0);
        for (unsigned i = 0; i < RG_COUNT(buttons); ++i)
        {
            char command[24];
            snprintf(command, sizeof(command), "Joypad%d %s", player + 1, buttons[i].name);
            S9xMapButton(player * RG_COUNT(buttons) + i, S9xGetCommandT(command), false);
        }
    }
    S9xVerifyControllers();
}

static void update_controls()
{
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
#ifdef RG_SNES_PROFILE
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

static void select_writable_picture()
{
    if (GFX.Screen == picture->data)
        GFX.Screen = static_cast<uint16 *>(picture == &core_picture ? alternate_picture->data : core_picture.data);
}

static bool load_state(const char *path)
{
    // Unfreeze can write a screenshot into GFX.Screen. Keep the last
    // completed picture available for menu redraws and in-flight transfers.
    select_writable_picture();
    bool loaded = S9xUnfreezeGame(path);
    if (loaded)
    {
        pending_field = false;
        S9xClearSamples();
    }
    return loaded;
}

static bool reset_game(bool hard)
{
    S9xAutoSaveSRAM();
    if (hard)
        S9xReset();
    else
        S9xSoftReset();
    pending_field = false;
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
    picture = GFX.Screen == core_picture.data ? &core_picture : alternate_picture;
    picture->width = rendered_width;
    picture->height = rendered_height;
    rg_display_submit(picture, RG_DISPLAY_SUBMIT_BORROW);
    return true;
}

void snes_main()
{
    const rg_handlers_t handlers = {
        .loadState = load_state,
        .saveState = save_state,
        .reset = reset_game,
        .screenshot = screenshot,
        .event = event_handler,
    };
    rg_app_t *app = rg_system_reinit(AUDIO_SAMPLE_RATE, &handlers, nullptr);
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
    // Match the core's 32 guard rows on both sides, used by its renderer
    // and screenshot code. Each completed raster can be borrowed directly.
    alternate_picture = rg_surface_create(MAX_SNES_WIDTH, MAX_SNES_HEIGHT + 64, RG_PIXEL_565_LE, MEM_SLOW);
    if (!alternate_picture)
        RG_PANIC("Snes9x framebuffer allocation failed");
    alternate_picture->data = static_cast<uint16 *>(alternate_picture->data) + GFX.RealPPL * 32;
    alternate_picture->width = SNES_WIDTH;
    alternate_picture->height = SNES_HEIGHT;
    core_picture = *alternate_picture;
    core_picture.data = GFX.Screen;
    picture = alternate_picture;
    S9xSetSoundMute(FALSE);
    S9xSetSamplesAvailableCallback(submit_audio, nullptr);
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
#ifdef RG_SNES_PROFILE
    profile_start = rg_system_timer();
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
#ifdef RG_SNES_PROFILE
        unsigned profile_frame_start = esp_cpu_get_cycle_count();
#endif
        rendered_width = rendered_height = 0;
        bool manual = app->frameskipManual;
        IPPU.RenderThisFrame = pending_field || (manual ? skip == 0 : render_debt <= 0 || unpresented >= 5);
        update_controls();
        S9xMainLoop();
#ifdef RG_SNES_PROFILE
        const unsigned present_start = esp_cpu_get_cycle_count();
        frame_cycles += present_start - profile_frame_start;
#endif
        bool presented = present_frame();
#ifdef RG_SNES_PROFILE
        present_cycles += esp_cpu_get_cycle_count() - present_start;
        profile_presents += presented;
        ++profile_frames;
        profile_draws += rendered_width != 0;
#endif
        int elapsed = rg_system_timer() - start;
#ifdef RG_SNES_PROFILE
        if (start - profile_start >= 3000000)
        {
            printf("SNES profile: frames=%d render=%d present=%d wall_us=%lld cycles/frame=%u ppu=%u apu=%u audio_submit=%u present_cycles=%u render_debt=%d\n",
                   profile_frames, profile_draws, profile_presents, (long long)(start - profile_start),
                   frame_cycles / profile_frames, snes_profile_ppu / profile_frames,
                   snes_profile_apu / profile_frames, audio_submit_cycles / profile_frames,
                   present_cycles / profile_frames, render_debt);
            profile_frames = profile_draws = profile_presents = 0;
            snes_profile_ppu = snes_profile_apu = audio_submit_cycles = frame_cycles = present_cycles = 0;
            profile_start = start;
        }
#endif
        rg_system_tick(elapsed);
        skip = manual ? (skip ? skip - 1 : rg_system_get_frameskip()) : 0;
        unpresented = presented ? 0 : std::min(unpresented + 1, 5);
        int frame_time = app->frameTime;
        // Leave a little tolerance for the audio clock and FreeRTOS wake-up
        // jitter. Keep a bounded credit so an idle screen can't bank a burst.
        render_debt = std::clamp(render_debt + elapsed - frame_time - 300,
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
    // Skip work on frames the LCD cannot accept. Keep Interlace's two fields
    // together and let the emulator's CPU-based frameskip handle heavy games.
    if (!rg_system_get_app()->frameskipManual && !IPPU.Interlace && !GFX.DoInterlace && !rg_display_sync(false))
        return FALSE;
    // Snes9x calls this at the start of a new picture. The second interlace
    // field may bypass this hook and must draw into the same working buffer.
    select_writable_picture();
    return TRUE;
}
bool8 S9xContinueUpdate(int, int)
{
    pending_field = true;
    return TRUE;
}
bool8 S9xDeinitUpdate(int width, int height)
{
    pending_field = false;
    rendered_width = width;
    rendered_height = height;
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
