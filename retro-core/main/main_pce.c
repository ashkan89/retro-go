#include "shared.h"

#include <string.h>
#include <ctype.h>
#include <stdarg.h>
#include <stdlib.h>
#include <stdio.h>

#include <pce-go.h>
#include <psg.h>

#undef AUDIO_SAMPLE_RATE
#define AUDIO_SAMPLE_RATE 22050

static int64_t frameStart;
static uint32_t audioWaitStart;
static int overscan = false;
static int skipFrames = 0;
static bool drawFrame = true;

static rg_app_t *app;
static rg_surface_t *updates[2];
static rg_surface_t *currentUpdate;

static const char *SETTING_OVERSCAN  = "overscan";
// --- MAIN


static rg_gui_event_t overscan_update_cb(rg_gui_option_t *option, rg_gui_event_t event)
{
    if (event == RG_DIALOG_PREV || event == RG_DIALOG_NEXT)
    {
        overscan = !overscan;
        rg_settings_set_number(NS_APP, SETTING_OVERSCAN, overscan);
        return RG_DIALOG_REDRAW;
    }

    strcpy(option->value, overscan ? _("On") : _("Off"));

    return RG_DIALOG_VOID;
}

uint8_t *osd_gfx_framebuffer(int width, int height)
{
    if (width > 0 && height > 0)
    {
        currentUpdate->width = width;
        currentUpdate->height = height;
    }
    return drawFrame ? currentUpdate->data : NULL;
}

void osd_vsync(void)
{
    if (drawFrame)
        RG_PERF_RASTER();
    if (drawFrame && rg_display_sync(app->frameskipManual || !rg_display_uses_frame_copy()))
    {
        rg_display_submit(currentUpdate, RG_DISPLAY_SUBMIT_BORROW);
        currentUpdate = updates[currentUpdate == updates[0]];
    }

    const int work = rg_system_get_frame_work(rg_system_timer() - frameStart, audioWaitStart);
    // Let the audio clock pace emulation. A second timer would drift against
    // the hardware sample clock and periodically starve the PCM queue.
#if !CONFIG_IDF_TARGET_ESP32P4
    const char *driver = rg_audio_get_driver();
    if (!RG_AUDIO_FRAME_PACING || !driver || strcmp(driver, "i2s") != 0)
    {
        const int remaining = app->frameTime - (rg_system_timer() - frameStart);
        if (remaining > 0)
            rg_usleep(remaining);
    }

#endif
    rg_system_tick(work);
    if (skipFrames == 0)
    {
        skipFrames = rg_system_get_next_frameskip(work > app->frameTime + 1500);
    }
    else if (skipFrames > 0)
    {
        skipFrames--;
    }

    drawFrame = (skipFrames == 0);
}

void osd_input_read(uint8_t joypads[8])
{
    uint32_t joystick = rg_input_read_gamepad_gameplay(RG_PLAYER_1);
    uint32_t buttons = 0;

    if (joystick & (RG_KEY_MENU|RG_KEY_OPTION))
    {
        if (joystick & RG_KEY_MENU)
            rg_gui_game_menu();
        else
            rg_gui_options_menu();
    }
    frameStart = rg_system_timer();
    audioWaitStart = rg_system_get_audio_wait_time();

    if (joystick & RG_KEY_LEFT)   buttons |= JOY_LEFT;
    if (joystick & RG_KEY_RIGHT)  buttons |= JOY_RIGHT;
    if (joystick & RG_KEY_UP)     buttons |= JOY_UP;
    if (joystick & RG_KEY_DOWN)   buttons |= JOY_DOWN;
    if (joystick & RG_KEY_A)      buttons |= JOY_A;
    if (joystick & RG_KEY_B)      buttons |= JOY_B;
    if (joystick & RG_KEY_START)  buttons |= JOY_RUN;
    if (joystick & RG_KEY_SELECT) buttons |= JOY_SELECT;

    joypads[0] = buttons;

    uint32_t joystick2 = rg_input_read_gamepad_gameplay(RG_PLAYER_2);
    uint32_t buttons2 = 0;

    if (joystick2 & RG_KEY_LEFT)   buttons2 |= JOY_LEFT;
    if (joystick2 & RG_KEY_RIGHT)  buttons2 |= JOY_RIGHT;
    if (joystick2 & RG_KEY_UP)     buttons2 |= JOY_UP;
    if (joystick2 & RG_KEY_DOWN)   buttons2 |= JOY_DOWN;
    if (joystick2 & RG_KEY_A)      buttons2 |= JOY_A;
    if (joystick2 & RG_KEY_B)      buttons2 |= JOY_B;
    if (joystick2 & RG_KEY_START)  buttons2 |= JOY_RUN;
    if (joystick2 & RG_KEY_SELECT) buttons2 |= JOY_SELECT;

    joypads[1] = buttons2;
}

void osd_audio(void)
{
    enum { BATCHES_PER_SECOND = 60 * 6 };
    static unsigned remainder;
    rg_audio_sample_t samples[(AUDIO_SAMPLE_RATE + BATCHES_PER_SECOND - 1) / BATCHES_PER_SECOND];
    remainder += AUDIO_SAMPLE_RATE;
    const size_t count = remainder / BATCHES_PER_SECOND;
    remainder %= BATCHES_PER_SECOND;
    psg_update((int16_t *)samples, count, 0xFF);
    rg_audio_submit(samples, count);
}

static void event_handler(int event, void *arg)
{
    if (event == RG_EVENT_REDRAW)
    {
        // We must use previous update because at this point current has been wiped.
        rg_display_submit(updates[currentUpdate == updates[0]], 0);
    }
}

static bool screenshot_handler(const char *filename, int width, int height)
{
    // We must use previous update because at this point current has been wiped.
    return rg_surface_save_image_file(updates[currentUpdate == updates[0]], filename, width, height);
}

static bool save_state_handler(const char *filename)
{
    return SaveState(filename) == 0;
}

static bool load_state_handler(const char *filename)
{
    if (LoadState(filename) != 0)
    {
        ResetPCE(false);
        return false;
    }
    return true;
}

static bool reset_handler(bool hard)
{
    ResetPCE(hard);
    return true;
}

static void options_handler(rg_gui_option_t *dest)
{
    *dest++ = (rg_gui_option_t){0, _("Overscan"), "-", RG_DIALOG_FLAG_NORMAL, &overscan_update_cb};
    *dest++ = (rg_gui_option_t)RG_DIALOG_END;
}

void pce_main(void)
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
    overscan = rg_settings_get_number(NS_APP, SETTING_OVERSCAN, 1);

    updates[0] = rg_surface_create(XBUF_WIDTH, XBUF_HEIGHT, RG_PIXEL_PAL565_BE, MEM_FAST);
    updates[1] = rg_surface_create(XBUF_WIDTH, XBUF_HEIGHT, RG_PIXEL_PAL565_BE, MEM_FAST);
    currentUpdate = updates[0];

    updates[0]->data += 16;
    updates[0]->width -= 16;
    updates[1]->data += 16;
    updates[1]->width -= 16;

    uint16_t *palette = PalettePCE(16);
    for (int i = 0; i < 256; i++)
    {
        uint16_t color = (palette[i] << 8) | (palette[i] >> 8);
        updates[0]->palette[i] = color;
        updates[1]->palette[i] = color;
    }
    free(palette);

    InitPCE(app->sampleRate, true);

    if (rg_extension_match(app->romPath, "zip"))
    {
        void *data;
        size_t size;
        if (!rg_storage_unzip_file(app->romPath, NULL, &data, &size, RG_FILE_ALIGN_8KB))
            RG_PANIC("ROM file unzipping failed!");
        if (LoadCard(data, size) != 0)
            RG_PANIC("ROM loading failed");
    }
    else if (LoadFile(app->romPath) != 0)
    {
        RG_PANIC("ROM loading failed");
    }

    if (app->bootFlags & RG_BOOT_RESUME)
    {
        rg_emu_load_state(app->saveSlot);
    }

    rg_system_apply_saved_overclock();
    rg_system_set_tick_rate(60);
    app->frameskip = rg_display_uses_frame_copy() ? 0 : 1;

    RunPCE();

    RG_PANIC("PCE-GO died.");
}
