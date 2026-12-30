#include "shared.h"

#include <snes9x.h>
#include <math.h>

typedef struct
{
	char name[16];
	struct {
		uint16_t snes9x_mask;
		uint16_t local_mask;
		uint16_t mod_mask;
	} keys[16];
} keymap_t;

static const keymap_t KEYMAPS[] = {
	{"Type A", {
		{SNES_A_MASK, RG_KEY_A, 0},
		{SNES_B_MASK, RG_KEY_B, 0},
		{SNES_X_MASK, RG_KEY_START, 0},
		{SNES_Y_MASK, RG_KEY_SELECT, 0},
		{SNES_TL_MASK, RG_KEY_B, RG_KEY_MENU},
		{SNES_TR_MASK, RG_KEY_A, RG_KEY_MENU},
		{SNES_START_MASK, RG_KEY_START, RG_KEY_MENU},
		{SNES_SELECT_MASK, RG_KEY_SELECT, RG_KEY_MENU},
		{SNES_UP_MASK, RG_KEY_UP, 0},
		{SNES_DOWN_MASK, RG_KEY_DOWN, 0},
		{SNES_LEFT_MASK, RG_KEY_LEFT, 0},
		{SNES_RIGHT_MASK, RG_KEY_RIGHT, 0},
	}},
	{"Type B", {
		{SNES_A_MASK, RG_KEY_START, 0},
		{SNES_B_MASK, RG_KEY_A, 0},
		{SNES_X_MASK, RG_KEY_SELECT, 0},
		{SNES_Y_MASK, RG_KEY_B, 0},
		{SNES_TL_MASK, RG_KEY_B, RG_KEY_MENU},
		{SNES_TR_MASK, RG_KEY_A, RG_KEY_MENU},
		{SNES_START_MASK, RG_KEY_START, RG_KEY_MENU},
		{SNES_SELECT_MASK, RG_KEY_SELECT, RG_KEY_MENU},
		{SNES_UP_MASK, RG_KEY_UP, 0},
		{SNES_DOWN_MASK, RG_KEY_DOWN, 0},
		{SNES_LEFT_MASK, RG_KEY_LEFT, 0},
		{SNES_RIGHT_MASK, RG_KEY_RIGHT, 0},
	}},
	{"Type C", {
		{SNES_A_MASK, RG_KEY_A, 0},
		{SNES_B_MASK, RG_KEY_B, 0},
		{SNES_X_MASK, RG_KEY_X, 0},
		{SNES_Y_MASK, RG_KEY_Y, 0},
		{SNES_TL_MASK, RG_KEY_L, 0},
		{SNES_TR_MASK, RG_KEY_R, 0},
		{SNES_START_MASK, RG_KEY_START, 0},
		{SNES_SELECT_MASK, RG_KEY_SELECT, 0},
		{SNES_UP_MASK, RG_KEY_UP, 0},
		{SNES_DOWN_MASK, RG_KEY_DOWN, 0},
		{SNES_LEFT_MASK, RG_KEY_LEFT, 0},
		{SNES_RIGHT_MASK, RG_KEY_RIGHT, 0},
	}},
};

static const size_t KEYMAPS_COUNT = (sizeof(KEYMAPS) / sizeof(keymap_t));

static const char *SNES_BUTTONS[] = {
	"None", "None", "None", "None", "R", "L", "X", "A", "Right", "Left", "Down", "Up", "Start", "Select", "Y", "B"
};

#define AUDIO_LOW_PASS_RANGE ((60 * 65536) / 100)

static rg_app_t *app;
static rg_surface_t *updates[2];
static rg_surface_t *currentUpdate;
static rg_surface_t *borrowedUpdate;
#ifdef RG_SNES_PROFILE
extern unsigned snes_legacy_ppu_us;
static unsigned profile_mix_us, profile_i2s_us;
#endif
static rg_audio_sample_t *audioBuffer;

static bool apu_enabled = true;
static bool lowpass_filter = false;

static int keymap_id = 0;
static keymap_t keymap;
static uint32_t frame_buttons[RG_PLAYER_COUNT];

static const char *SETTING_KEYMAP = "keymap";
static const char *SETTING_APU_EMULATION = "apu";
// --- MAIN

static void update_keymap(int id)
{
    keymap_id = id >= 0 && id < KEYMAPS_COUNT ? id : 2;
    keymap = KEYMAPS[keymap_id];
}

static bool screenshot_handler(const char *filename, int width, int height)
{
    return rg_surface_save_image_file(currentUpdate, filename, width, height);
}

static bool save_state_handler(const char *filename)
{
    return S9xSaveState(filename);
}

static bool load_state_handler(const char *filename)
{
    return S9xLoadState(filename);
}

static bool reset_handler(bool hard)
{
    S9xReset();
    return true;
}

static void event_handler(int event, void *arg)
{
    if (event == RG_EVENT_REDRAW)
    {
        if (updates[1])
        {
            rg_display_sync(true);
            borrowedUpdate = currentUpdate;
        }
        rg_display_submit(currentUpdate, updates[1] ? RG_DISPLAY_SUBMIT_BORROW : 0);
    }
}

static rg_gui_event_t apu_toggle_cb(rg_gui_option_t *option, rg_gui_event_t event)
{
    if (event == RG_DIALOG_PREV || event == RG_DIALOG_NEXT)
    {
        apu_enabled = !apu_enabled;
        rg_settings_set_number(NS_APP, SETTING_APU_EMULATION, apu_enabled);
    }

    strcpy(option->value, apu_enabled ? _("On") : _("Off"));

    return RG_DIALOG_VOID;
}

static rg_gui_event_t lowpass_filter_cb(rg_gui_option_t *option, rg_gui_event_t event)
{
    if (event == RG_DIALOG_PREV || event == RG_DIALOG_NEXT)
        lowpass_filter = !lowpass_filter;

    strcpy(option->value, lowpass_filter ? _("On") : _("Off"));

    return RG_DIALOG_VOID;
}

static rg_gui_event_t change_keymap_cb(rg_gui_option_t *option, rg_gui_event_t event)
{
    if (event == RG_DIALOG_PREV || event == RG_DIALOG_NEXT)
    {
        if (event == RG_DIALOG_PREV && --keymap_id < 0)
            keymap_id = KEYMAPS_COUNT - 1;
        if (event == RG_DIALOG_NEXT && ++keymap_id > KEYMAPS_COUNT - 1)
            keymap_id = 0;
        update_keymap(keymap_id);
        rg_settings_set_number(NS_APP, SETTING_KEYMAP, keymap_id);
        return RG_DIALOG_REDRAW;
    }

    if (event == RG_DIALOG_ENTER)
    {
        return RG_DIALOG_CANCEL;
    }

    if (option->arg == -1)
    {
        strcat(strcat(strcpy(option->value, "< "), keymap.name), " >");
    }
    else if (option->arg >= 0)
    {
        int local_button = keymap.keys[option->arg].local_mask;
        int mod_button = keymap.keys[option->arg].mod_mask;
        uint16_t mask = keymap.keys[option->arg].snes9x_mask;
        int snes9x_button = mask ? __builtin_ctz(mask) : 0;

        if (snes9x_button < 4 || (local_button & (RG_KEY_UP|RG_KEY_DOWN|RG_KEY_LEFT|RG_KEY_RIGHT)))
        {
            option->flags = RG_DIALOG_FLAG_HIDDEN;
            return RG_DIALOG_VOID;
        }

        if (keymap.keys[option->arg].mod_mask)
            sprintf(option->value, "%s + %s", rg_input_get_key_name(mod_button), rg_input_get_key_name(local_button));
        else
            sprintf(option->value, "%s", rg_input_get_key_name(local_button));

        option->label = SNES_BUTTONS[snes9x_button];
        option->flags = RG_DIALOG_FLAG_NORMAL;
    }

    return RG_DIALOG_VOID;
}

static rg_gui_event_t menu_keymap_cb(rg_gui_option_t *option, rg_gui_event_t event)
{
    if (event == RG_DIALOG_ENTER)
    {
        const rg_gui_option_t options[] = {
            {-1, _("Profile"), "-", RG_DIALOG_FLAG_NORMAL, &change_keymap_cb},
            {-2, "", NULL, RG_DIALOG_FLAG_MESSAGE, NULL},
            {-3, "snes9x  ", "handheld", RG_DIALOG_FLAG_MESSAGE, NULL},
            {0, "-", "-", RG_DIALOG_FLAG_HIDDEN, &change_keymap_cb},
            {1, "-", "-", RG_DIALOG_FLAG_HIDDEN, &change_keymap_cb},
            {2, "-", "-", RG_DIALOG_FLAG_HIDDEN, &change_keymap_cb},
            {3, "-", "-", RG_DIALOG_FLAG_HIDDEN, &change_keymap_cb},
            {4, "-", "-", RG_DIALOG_FLAG_HIDDEN, &change_keymap_cb},
            {5, "-", "-", RG_DIALOG_FLAG_HIDDEN, &change_keymap_cb},
            {6, "-", "-", RG_DIALOG_FLAG_HIDDEN, &change_keymap_cb},
            {7, "-", "-", RG_DIALOG_FLAG_HIDDEN, &change_keymap_cb},
            {8, "-", "-", RG_DIALOG_FLAG_HIDDEN, &change_keymap_cb},
            {9, "-", "-", RG_DIALOG_FLAG_HIDDEN, &change_keymap_cb},
            {10, "-", "-", RG_DIALOG_FLAG_HIDDEN, &change_keymap_cb},
            {11, "-", "-", RG_DIALOG_FLAG_HIDDEN, &change_keymap_cb},
            {12, "-", "-", RG_DIALOG_FLAG_HIDDEN, &change_keymap_cb},
            {13, "-", "-", RG_DIALOG_FLAG_HIDDEN, &change_keymap_cb},
            {14, "-", "-", RG_DIALOG_FLAG_HIDDEN, &change_keymap_cb},
            {15, "-", "-", RG_DIALOG_FLAG_HIDDEN, &change_keymap_cb},
            RG_DIALOG_END,
        };
        rg_gui_dialog(option->label, options, 0);
        return RG_DIALOG_REDRAW;
    }

    strcpy(option->value, keymap.name);
    return RG_DIALOG_VOID;
}

bool S9xInitDisplay(void)
{
    GFX.Pitch = SNES_WIDTH * 2;
    GFX.ZPitch = SNES_WIDTH;
    GFX.Screen = currentUpdate->data;
    GFX.SubScreen = malloc(GFX.Pitch * SNES_HEIGHT_EXTENDED);
    GFX.ZBuffer = malloc(GFX.ZPitch * SNES_HEIGHT_EXTENDED);
    GFX.SubZBuffer = malloc(GFX.ZPitch * SNES_HEIGHT_EXTENDED);
    return GFX.Screen && GFX.SubScreen && GFX.ZBuffer && GFX.SubZBuffer;
}

void S9xDeinitDisplay(void)
{
}

uint32_t S9xReadJoypad(int32_t port)
{
    if (port != 0 && port != 1)
        return 0;

    uint32_t joystick = frame_buttons[port];
    uint32_t joypad = 0;

    for (int i = 0; i < RG_COUNT(keymap.keys); ++i)
    {
        uint32_t bitmask = keymap.keys[i].local_mask | keymap.keys[i].mod_mask;
        if (bitmask && bitmask == (joystick & bitmask))
        {
            joypad |= keymap.keys[i].snes9x_mask;
        }
    }

    return joypad;
}

bool S9xReadMousePosition(int32_t which1, int32_t *x, int32_t *y, uint32_t *buttons)
{
    if (which1 != 1) return false;
    rg_mouse_t mouse;
    rg_input_mouse(&mouse);
    *x = IPPU.PrevMouseX[1] + mouse.dx;
    *y = IPPU.PrevMouseY[1] + mouse.dy;
    *buttons = (mouse.buttons | mouse.pressed) & 3;
    return true;
}

bool S9xReadSuperScopePosition(int32_t *x, int32_t *y, uint32_t *buttons)
{
    return false;
}

bool JustifierOffscreen(void)
{
    return true;
}

void JustifierButtons(uint32_t *justifiers)
{
    (void)justifiers;
}

#ifdef USE_BLARGG_APU
static void S9xAudioCallback(void)
{
    S9xFinalizeSamples();
    int available = S9xGetSampleCount() / 2;
    while (available > 0)
    {
        const int count = RG_MIN(available, AUDIO_BUFFER_LENGTH);
        if (!S9xMixSamples((int16_t *)audioBuffer, count * 2))
            break;
        rg_audio_submit(audioBuffer, count);
        available -= count;
    }
}
#else
// Called once per scanline from cpuexec.c's HBlank-end event. Mixing and
// submitting audio in a few chunks per frame (instead of once after
// S9xMainLoop() returns) means a slow/heavy scanline late in the frame can no
// longer delay audio that was already generated earlier in that same frame.
// v_counter == 0 marks the point where the frame that just ended wraps over;
// that call flushes whatever's left of it before resetting for the new one.
void S9xAudioTick(int v_counter, int v_counter_max)
{
    static int audio_samples_done = 0;
    static int frame_samples = 0;
    static int next_mix_line = 0;
    static unsigned sample_remainder = 0;

    if (!apu_enabled)
        return;

    // AUDIO_BUFFER_LENGTH is the allocation limit for PAL, not the number
    // generated by every frame. Using it at 60 Hz makes the audio clock hold
    // NTSC emulation to about 50 fps. Carry fractions instead of rounding each
    // frame so the output remains exactly AUDIO_SAMPLE_RATE samples/sec.
    if (!frame_samples)
    {
        sample_remainder += AUDIO_SAMPLE_RATE;
        frame_samples = sample_remainder / Memory.ROMFramesPerSecond;
        sample_remainder %= Memory.ROMFramesPerSecond;
        next_mix_line = ((frame_samples / 4) * v_counter_max + frame_samples - 1) / frame_samples;
    }
    if (v_counter && v_counter < next_mix_line)
        return;

    const int target_samples = v_counter ? frame_samples * v_counter / v_counter_max : frame_samples;
    const int pending = target_samples - audio_samples_done;

    if (pending > 0)
    {
#ifdef RG_SNES_PROFILE
        int64_t profile_start = rg_system_timer();
#endif
        if (lowpass_filter)
            S9xMixSamplesLowPass((void *)(audioBuffer + audio_samples_done), pending << 1, AUDIO_LOW_PASS_RANGE);
        else
            S9xMixSamples((void *)(audioBuffer + audio_samples_done), pending << 1);

#ifdef RG_SNES_PROFILE
        profile_mix_us += rg_system_timer() - profile_start;
        profile_start = rg_system_timer();
#endif
        rg_audio_submit(audioBuffer + audio_samples_done, pending);
#ifdef RG_SNES_PROFILE
        profile_i2s_us += rg_system_timer() - profile_start;
#endif
        audio_samples_done = target_samples;
        // Invert floor(samples * line / lines) to find the next line
        // where a quarter-frame batch is ready.
        const int next_sample = audio_samples_done + frame_samples / 4;
        next_mix_line = (next_sample * v_counter_max + frame_samples - 1) / frame_samples;
    }

    if (v_counter == 0)
    {
        audio_samples_done = 0;
        frame_samples = 0;
    }
}
#endif

static rg_gui_event_t mouse_cb(rg_gui_option_t *option, rg_gui_event_t event)
{
    if (event == RG_DIALOG_NEXT || event == RG_DIALOG_PREV || event == RG_DIALOG_ENTER)
    {
        Settings.Mouse = Settings.MouseMaster = !Settings.Mouse;
        Settings.ControllerOption = Settings.Mouse ? SNES_MOUSE : SNES_JOYPAD;
        IPPU.Controller = Settings.ControllerOption;
        rg_input_native_devices(false, Settings.Mouse);
        rg_settings_set_number(NS_APP, "MousePort", Settings.Mouse ? 2 : 0);
    }
    strcpy(option->value, Settings.Mouse ? "P2" : _("Off"));
    return RG_DIALOG_VOID;
}

static void options_handler(rg_gui_option_t *dest)
{
    *dest++ = (rg_gui_option_t){0, "SNES Mouse", "-", RG_DIALOG_FLAG_NORMAL, &mouse_cb};
    *dest++ = (rg_gui_option_t){0, _("Audio enable"), "-", RG_DIALOG_FLAG_NORMAL, &apu_toggle_cb};
    *dest++ = (rg_gui_option_t){0, _("Audio filter"), "-", RG_DIALOG_FLAG_NORMAL, &lowpass_filter_cb};
    *dest++ = (rg_gui_option_t){0, _("Controls"),     "-", RG_DIALOG_FLAG_NORMAL, &menu_keymap_cb};
    *dest++ = (rg_gui_option_t)RG_DIALOG_END;
}

void snes_main(void)
{
    const rg_handlers_t handlers = {
        .loadState = &load_state_handler,
        .saveState = &save_state_handler,
        .reset = &reset_handler,
        .screenshot = &screenshot_handler,
        .event = &event_handler,
        .options = &options_handler,
    };
    app = rg_system_reinit(AUDIO_SAMPLE_RATE, &handlers, NULL);

    apu_enabled = rg_settings_get_number(NS_APP, SETTING_APU_EMULATION, 1);

    updates[0] = rg_surface_create(SNES_WIDTH, SNES_HEIGHT_EXTENDED, RG_PIXEL_565_LE, 0);
    updates[0]->height = SNES_HEIGHT;
    currentUpdate = updates[0];

    audioBuffer = (rg_audio_sample_t *)malloc(AUDIO_BUFFER_LENGTH * 4);

    update_keymap(rg_settings_get_number(NS_APP, SETTING_KEYMAP, 2));

    Settings.CyclesPercentage = 100;
    Settings.H_Max = SNES_CYCLES_PER_SCANLINE;
    Settings.FrameTimePAL = 20000;
    Settings.FrameTimeNTSC = 16667;
    Settings.Mouse = rg_settings_get_number(NS_APP, "MousePort", 0) == 2;
    Settings.ControllerOption = Settings.Mouse ? SNES_MOUSE : SNES_JOYPAD;
    rg_input_native_devices(false, Settings.Mouse);
    Settings.HBlankStart = (256 * Settings.H_Max) / SNES_HCOUNTER_MAX;
    Settings.SoundPlaybackRate = AUDIO_SAMPLE_RATE;
    Settings.SoundInputRate = AUDIO_SAMPLE_RATE;
    Settings.DisableSoundEcho = false;
    Settings.InterpolatedSound = true;

    if (!S9xInitDisplay())
        RG_PANIC("Display init failed!");

    if (!S9xInitMemory())
        RG_PANIC("Memory init failed!");

    if (!S9xInitAPU())
        RG_PANIC("APU init failed!");

    if (!S9xInitSound(0, 0))
        RG_PANIC("Sound init failed!");

    if (!S9xInitGFX())
        RG_PANIC("Graphics init failed!");

    const char *filename = app->romPath;

    if (rg_extension_match(filename, "zip"))
    {
        if (!rg_storage_unzip_file(filename, NULL, (void **)&Memory.ROM, &Memory.ROM_AllocSize, RG_FILE_USER_BUFFER))
            RG_PANIC("ROM file unzipping failed!");
        filename = NULL;
    }

    if (!LoadROM(filename))
        RG_PANIC("ROM loading failed!");

#ifdef USE_BLARGG_APU
    S9xSetSamplesAvailableCallback(S9xAudioCallback);
#else
    S9xSetPlaybackRate(Settings.SoundPlaybackRate);
#endif

    if (app->bootFlags & RG_BOOT_RESUME)
    {
        rg_emu_load_state(app->saveSlot);
    }

    rg_system_apply_saved_overclock();
    rg_system_set_tick_rate(Memory.ROMFramesPerSecond);
    const bool async_display = rg_display_uses_frame_copy();
    if (async_display)
    {
        updates[1] = rg_surface_create(SNES_WIDTH, SNES_HEIGHT_EXTENDED, RG_PIXEL_565_LE, MEM_SLOW | MEM_NOPANIC);
        if (updates[1])
            updates[1]->height = SNES_HEIGHT;
    }
    app->frameskip = async_display ? 0 : 3;

    bool menuCancelled = false;
    bool menuPressed = false;
    int skipFrames = 0;
#ifdef RG_SNES_PROFILE
    int64_t profile_start = rg_system_timer();
    unsigned profile_frames = 0, profile_draws = 0, profile_presents = 0;
    unsigned profile_core_us = 0, profile_present_us = 0;
#endif

    while (1)
    {
        uint32_t joystick = rg_input_read_gamepad();

        if (menuPressed && !(joystick & RG_KEY_MENU))
        {
            if (!menuCancelled)
            {
                rg_task_delay(50);
                rg_gui_game_menu();
            }
            menuCancelled = false;
        }
        else if (joystick & RG_KEY_OPTION)
        {
            rg_gui_options_menu();
        }

        menuPressed = joystick & RG_KEY_MENU;

        if (menuPressed && joystick & ~RG_KEY_MENU)
        {
            menuCancelled = true;
        }

        int64_t startTime = rg_system_timer();
        const uint32_t audioWaitStart = rg_system_get_audio_wait_time();
        bool drawFrame = (skipFrames == 0);
        bool slowFrame = false;

        // The display borrows the last submitted surface. Draw into the
        // other one and publish it only when the single display slot is free.
        rg_surface_t *draw_update = currentUpdate;
        if (drawFrame && updates[1])
            draw_update = borrowedUpdate == updates[0] ? updates[1] : updates[0];
        IPPU.RenderThisFrame = drawFrame;
        GFX.Screen = draw_update->data;

        // Audio is mixed and queued incrementally by S9xAudioTick() (called from
        // cpuexec.c once per scanline) as S9xMainLoop() progresses, instead of
        // once in a lump here after the whole frame's emulation finishes.
        frame_buttons[RG_PLAYER_1] = rg_input_read_gamepad_gameplay(RG_PLAYER_1);
        frame_buttons[RG_PLAYER_2] = rg_input_read_gamepad_gameplay(RG_PLAYER_2);
        RG_PERF_BEGIN(guest);
        S9xMainLoop();
        RG_PERF_END(CPU, guest);
        if (drawFrame)
            RG_PERF_RASTER();

#ifdef RG_SNES_PROFILE
        const int64_t present_start = rg_system_timer();
        profile_core_us += present_start - startTime;
        ++profile_frames;
        profile_draws += drawFrame;
#endif
        if (drawFrame)
        {
            currentUpdate = draw_update;
            slowFrame = !rg_display_sync(false);
            if (!updates[1] || !slowFrame)
            {
                if (updates[1])
                    borrowedUpdate = currentUpdate;
                rg_display_submit(currentUpdate, updates[1] ? RG_DISPLAY_SUBMIT_BORROW : 0);
#ifdef RG_SNES_PROFILE
                ++profile_presents;
#endif
            }
        }

        const int64_t frame_end = rg_system_timer();
        const int work = rg_system_get_frame_work(frame_end - startTime, audioWaitStart);
        rg_system_tick(work);
#ifdef RG_SNES_PROFILE
        profile_present_us += frame_end - present_start;
        const int64_t elapsed_us = frame_end - profile_start;
        if (elapsed_us >= 2000000)
        {
            printf("SNES-LEGACY %.2f fps frames=%u draws=%u presents=%u core_us=%u ppu_us=%u mix_us=%u i2s_us=%u present_us=%u\n",
                   profile_frames * 1000000.0 / elapsed_us, profile_frames, profile_draws, profile_presents,
                   profile_core_us / profile_frames, snes_legacy_ppu_us / profile_frames,
                   profile_mix_us / profile_frames, profile_i2s_us / profile_frames, profile_present_us / profile_frames);
            profile_start = frame_end;
            profile_frames = profile_draws = profile_presents = 0;
            profile_core_us = profile_present_us = snes_legacy_ppu_us = profile_mix_us = profile_i2s_us = 0;
        }
#endif
        if (skipFrames == 0)
        {
            skipFrames = rg_system_get_next_frameskip(
                work > app->frameTime + 1500 || (slowFrame && !async_display));
        }
        else if (skipFrames > 0)
        {
            skipFrames--;
        }
    }
}
