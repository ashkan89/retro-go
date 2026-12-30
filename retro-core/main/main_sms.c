#include "shared.h"

#include <smsplus.h>

static rg_app_t *app;
static rg_surface_t *updates[2];
static rg_surface_t *currentUpdate;
static int colecoKeypadPlayer;

const rg_keyboard_layout_t coleco_keyboard = {
    .layout = "123" "456" "789" "*0#",
    .columns = 3,
    .rows = 4,
};

static const char *SETTING_PALETTE = "palette";
// --- MAIN

// Called several times per frame by sound.c as soon as a chunk of PSG audio
// is ready, instead of once after the whole frame finishes rendering.
void sms_audio_flush(const int16 *left, const int16 *right, int count)
{
    rg_audio_sample_t mixbuffer[count];
    for (int i = 0; i < count; i++)
    {
        mixbuffer[i].left = (left[i] * 11) / 4;
        mixbuffer[i].right = (right[i] * 11) / 4;
    }
    rg_audio_submit(mixbuffer, count);
}


static void event_handler(int event, void *arg)
{
    if (event == RG_EVENT_REDRAW)
    {
        rg_display_submit(currentUpdate, 0);
    }
}

static bool screenshot_handler(const char *filename, int width, int height)
{
	return rg_surface_save_image_file(currentUpdate, filename, width, height);
}

static bool save_state_handler(const char *filename)
{
    FILE* f = fopen(filename, "w");
    if (f)
    {
        system_save_state(f);
        fclose(f);
        return true;
    }
    return false;
}

static bool load_state_handler(const char *filename)
{
    FILE* f = fopen(filename, "rb");
    if (f)
    {
        system_load_state(f);
        fclose(f);
        return true;
    }
    system_reset();
    return false;
}

static bool reset_handler(bool hard)
{
    system_reset();
    return true;
}

static rg_gui_event_t palette_update_cb(rg_gui_option_t *opt, rg_gui_event_t event)
{
    int pal = option.tms_pal;
    int max = 2;

    if (event == RG_DIALOG_PREV || event == RG_DIALOG_NEXT)
    {
        if (event == RG_DIALOG_PREV)
            pal = pal > 0 ? pal - 1 : max;
        else
            pal = pal < max ? pal + 1 : 0;

        if (option.tms_pal != pal)
        {
            rg_display_sync(true);
            option.tms_pal = pal;
            for (int i = 0; i < PALETTE_SIZE; i++)
                palette_sync(i);
            if (render_copy_palette(currentUpdate->palette))
                memcpy(updates[currentUpdate == updates[0]]->palette, currentUpdate->palette, 512);
            rg_settings_set_number(NS_APP, SETTING_PALETTE, pal);
        }
        return RG_DIALOG_REDRAW;
    }

    sprintf(opt->value, "%d/%d", pal + 1, max + 1);
    return RG_DIALOG_VOID;
}

static rg_gui_event_t keypad_player_cb(rg_gui_option_t *opt, rg_gui_event_t event)
{
    if (event == RG_DIALOG_PREV || event == RG_DIALOG_NEXT)
    {
        colecoKeypadPlayer ^= 1;
        rg_settings_set_number(NS_APP, "keypad_player", colecoKeypadPlayer);
    }
    strcpy(opt->value, colecoKeypadPlayer ? "P2" : "P1");
    return RG_DIALOG_VOID;
}

static void options_handler(rg_gui_option_t *dest)
{
    *dest++ = (rg_gui_option_t){0, _("Palette"), "-", RG_DIALOG_FLAG_NORMAL, &palette_update_cb};
    if (sms.console == CONSOLE_COLECO)
        *dest++ = (rg_gui_option_t){0, _("Keypad player"), "-", RG_DIALOG_FLAG_NORMAL, &keypad_player_cb};
    *dest++ = (rg_gui_option_t)RG_DIALOG_END;
}

void sms_main(void)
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
    colecoKeypadPlayer = rg_settings_get_number(NS_APP, "keypad_player", 0) == 1;

    updates[0] = rg_surface_create(SMS_WIDTH, SMS_HEIGHT, RG_PIXEL_PAL565_BE, MEM_FAST);
    updates[1] = rg_surface_create(SMS_WIDTH, SMS_HEIGHT, RG_PIXEL_PAL565_BE, MEM_FAST);
    currentUpdate = updates[0];

    system_reset_config();
    option.sndrate = AUDIO_SAMPLE_RATE;
    option.overscan = 0;
    option.extra_gg = 0;
    option.tms_pal = rg_settings_get_number(NS_APP, SETTING_PALETTE, 0);

    if (rg_extension_match(app->romPath, "sg"))
        option.console = 5;
    else if (strcmp(app->configNs, "col") == 0)
        option.console = 6;
    else
        option.console = 0;

    if (rg_extension_match(app->romPath, "zip"))
    {
        void *data;
        size_t size;
        if (!rg_storage_unzip_file(app->romPath, NULL, &data, &size, RG_FILE_ALIGN_16KB))
            RG_PANIC("ROM file unzipping failed!");
        if (!load_rom(data, RG_MAX(0x4000, size), size))
            RG_PANIC("ROM file loading failed!");
    }
    else if (!load_rom_file(app->romPath))
    {
        RG_PANIC("ROM file loading failed!");
    }

    bitmap.width = SMS_WIDTH;
    bitmap.height = SMS_HEIGHT;
    bitmap.pitch = bitmap.width;
    bitmap.data = currentUpdate->data;

    system_poweron();

    updates[0]->offset = bitmap.viewport.x;
    updates[0]->width = bitmap.viewport.w;
    updates[0]->height = bitmap.viewport.h;
    updates[1]->offset = bitmap.viewport.x;
    updates[1]->width = bitmap.viewport.w;
    updates[1]->height = bitmap.viewport.h;

    if (app->bootFlags & RG_BOOT_RESUME)
    {
        rg_emu_load_state(app->saveSlot);
    }

    rg_system_apply_saved_overclock();
    rg_system_set_tick_rate((sms.display == DISPLAY_NTSC) ? FPS_NTSC : FPS_PAL);
    app->frameskip = rg_display_uses_frame_copy() ? 0 : 1;

    int skipFrames = 0;
    int colecoKey = 0;
    int colecoKeyDecay = 0;
    int colecoKeyPlayer = 0;

    while (true)
    {
        const int64_t startTime = rg_system_timer();
        const uint32_t audioWaitStart = rg_system_get_audio_wait_time();
        uint32_t joystick = rg_input_read_gamepad_gameplay(RG_PLAYER_1);
        bool drawFrame = !skipFrames;

        if (joystick & (RG_KEY_MENU|RG_KEY_OPTION))
        {
            if (joystick & RG_KEY_MENU)
                rg_gui_game_menu();
            else
                rg_gui_options_menu();
            continue;
        }

        uint32_t joystick2 = rg_input_read_gamepad_gameplay(RG_PLAYER_2);

        input.pad[0] = 0x00;
        input.pad[1] = 0x00;
        input.system = 0x00;

        if (joystick & RG_KEY_UP)    input.pad[0] |= INPUT_UP;
        if (joystick & RG_KEY_DOWN)  input.pad[0] |= INPUT_DOWN;
        if (joystick & RG_KEY_LEFT)  input.pad[0] |= INPUT_LEFT;
        if (joystick & RG_KEY_RIGHT) input.pad[0] |= INPUT_RIGHT;
        if (joystick & RG_KEY_A)     input.pad[0] |= INPUT_BUTTON2;
        if (joystick & RG_KEY_B)     input.pad[0] |= INPUT_BUTTON1;

        if (joystick2 & RG_KEY_UP)    input.pad[1] |= INPUT_UP;
        if (joystick2 & RG_KEY_DOWN)  input.pad[1] |= INPUT_DOWN;
        if (joystick2 & RG_KEY_LEFT)  input.pad[1] |= INPUT_LEFT;
        if (joystick2 & RG_KEY_RIGHT) input.pad[1] |= INPUT_RIGHT;
        if (joystick2 & RG_KEY_A)     input.pad[1] |= INPUT_BUTTON2;
        if (joystick2 & RG_KEY_B)     input.pad[1] |= INPUT_BUTTON1;

        if (IS_SMS)
        {
            if (joystick & RG_KEY_START)  input.system |= INPUT_PAUSE;
            if (joystick & RG_KEY_SELECT) input.system |= INPUT_START;
        }
        else if (IS_GG)
        {
            if (joystick & RG_KEY_START)  input.system |= INPUT_START;
            if (joystick & RG_KEY_SELECT) input.system |= INPUT_PAUSE;
        }
        else // Coleco
        {
            coleco.keypad[0] = 0xff;
            coleco.keypad[1] = 0xff;

            if (colecoKeyDecay > 0)
            {
                coleco.keypad[colecoKeyPlayer] = colecoKey;
                colecoKeyDecay--;
            }

            uint32_t keyboard[8];
            if (rg_input_keyboard(keyboard))
            {
                bool shift = rg_input_key_down(keyboard, 0xe1) || rg_input_key_down(keyboard, 0xe5);
                for (int usage = 0x1e; usage <= 0x62; ++usage)
                {
                    if (!rg_input_key_down(keyboard, usage)) continue;
                    int key = rg_input_key_character(usage, shift);
                    if (key >= '0' && key <= '9') coleco.keypad[colecoKeypadPlayer] = key - '0';
                    if (key == '*') coleco.keypad[colecoKeypadPlayer] = 10;
                    if (key == '#') coleco.keypad[colecoKeypadPlayer] = 11;
                }
            }
            if (joystick & RG_KEY_START)
            {
                rg_gui_draw_text(RG_GUI_CENTER, RG_GUI_CENTER, 0, _("To start, try: 1 or * or #"), C_YELLOW, C_BLACK, RG_TEXT_BIGGER);
                rg_audio_set_mute(true);
                int key = rg_gui_input_char(&coleco_keyboard);
                rg_audio_set_mute(false);

                if (key >= '0' && key <= '9')
                    colecoKey = key - '0';
                else if (key == '*')
                    colecoKey = 10;
                else if (key == '#')
                    colecoKey = 11;
                else
                    colecoKey = 255;
                colecoKeyDecay = 4;
                colecoKeyPlayer = colecoKeypadPlayer;
                continue;
            }
            else if (joystick & RG_KEY_SELECT)
            {
                rg_task_delay(100);
                system_reset();
                continue;
            }
        }

        // Audio is queued incrementally via sms_audio_flush() as system_frame()
        // progresses through scanlines, so a slow scanline can't delay a whole
        // frame's worth of audio behind it.
        RG_PERF_BEGIN(guest);
        system_frame(!drawFrame);
        RG_PERF_END(CPU, guest);
        if (drawFrame)
            RG_PERF_RASTER();

        if (drawFrame && rg_display_sync(app->frameskipManual || !rg_display_uses_frame_copy()))
        {
            // Only update the spare palette after the previous borrow
            // ends. A dropped frame leaves pal_dirty set for the next one.
            if (render_copy_palette(currentUpdate->palette))
                memcpy(updates[currentUpdate == updates[0]]->palette, currentUpdate->palette, 512);
            rg_display_submit(currentUpdate, RG_DISPLAY_SUBMIT_BORROW);
            currentUpdate = updates[currentUpdate == updates[0]];
            bitmap.data = currentUpdate->data;
        }

        // Tick after both real-time audio handoff and display submission.
        const int work = rg_system_get_frame_work(rg_system_timer() - startTime, audioWaitStart);
        rg_system_tick(work);

        // See if we need to skip a frame to keep up
        if (skipFrames == 0)
        {
            skipFrames = rg_system_get_next_frameskip(work > app->frameTime + 1500);
        }
        else if (skipFrames > 0)
        {
            skipFrames--;
        }
    }
}
