#include <rg_system.h>
#include <stdio.h>
#include <stdlib.h>

#include <gwenesis.h>

#define AUDIO_SAMPLE_RATE ((MCLOCK_NTSC + AUDIO_FREQ_DIVISOR) / (2 * AUDIO_FREQ_DIVISOR))
#define AUDIO_BUFFER_LENGTH GWENESIS_AUDIO_BUFFER_LENGTH_PAL

extern unsigned char* VRAM;
extern int zclk;
int system_clock;
int scan_line;
int audio_frame_cycles = LINES_PER_FRAME_PAL * VDP_CYCLES_PER_LINE;

int16_t gwenesis_sn76489_buffer[AUDIO_BUFFER_LENGTH];
int sn76489_index;
int sn76489_clock;
int16_t gwenesis_ym2612_buffer[AUDIO_BUFFER_LENGTH];
int ym2612_index;
int ym2612_clock;

static FILE *savestate_fp = NULL;
static int savestate_errors = 0;

static bool yfm_enabled = true;
static bool z80_enabled = true;
static bool sn76489_enabled = true;
static int audio_phase;
static int audio_flushed;

static inline int mixed_sample(int index)
{
    const int fm = yfm_enabled ? gwenesis_ym2612_buffer[index] : 0;
    return fm + (sn76489_enabled ? gwenesis_sn76489_buffer[index] : 0);
}

static inline rg_audio_frame_t average_pair(int sum)
{
    const int16_t sample = RG_MAX(-32768, RG_MIN(32767, sum / 2));
    return (rg_audio_frame_t){sample, sample};
}

// Both chips produce mono PCM at the master clock divided by 1009.
// Average each pair at the existing half-rate output and carry a lone
// sample across checkpoints and frame boundaries.
static void flush_audio(int target)
{
    static rg_audio_frame_t output[256];
    static int pending;
    static bool have_pending;
    RG_PERF_BEGIN(synthesis);
    ym2612_run(target);
    gwenesis_SN76489_run(target);
    RG_PERF_END(APU, synthesis);
    const int end = (target + audio_phase) / AUDIO_FREQ_DIVISOR;
    int i = audio_flushed;
    if (i >= end)
        return;
    size_t count = 0;
    if (have_pending)
    {
        output[count++] = average_pair(pending + mixed_sample(i++));
    }
    // Work on complete pairs. Only the two ends of a checkpoint need
    // to consult or update the carry from the previous call.
    for (; i + 1 < end; i += 2)
    {
        output[count++] = average_pair(mixed_sample(i) + mixed_sample(i + 1));
        if (count == RG_COUNT(output))
        {
            rg_audio_submit(output, count);
            count = 0;
        }
    }
    have_pending = i < end;
    if (have_pending)
        pending = mixed_sample(i);
    audio_flushed = end;
    if (count)
        rg_audio_submit(output, count);
}

static rg_surface_t *updates[2];
static rg_surface_t *currentUpdate;
static rg_surface_t *borrowedUpdate;
static rg_app_t *app;

static const char *SETTING_YFM_EMULATION = "yfm_enable";
static const char *SETTING_Z80_EMULATION = "z80_enable";
static const char *SETTING_SN76489_EMULATION = "sn_enable";
// --- MAIN

typedef struct {
    char key[28];
    uint32_t length;
} svar_t;

SaveState* saveGwenesisStateOpenForRead(const char* fileName)
{
    return (void*)1;
}

SaveState* saveGwenesisStateOpenForWrite(const char* fileName)
{
    return (void*)1;
}

int saveGwenesisStateGet(SaveState* state, const char* tagName)
{
    int value = 0;
    saveGwenesisStateGetBuffer(state, tagName, &value, sizeof(int));
    return value;
}

void saveGwenesisStateSet(SaveState* state, const char* tagName, int value)
{
    saveGwenesisStateSetBuffer(state, tagName, &value, sizeof(int));
}

void saveGwenesisStateGetBuffer(SaveState* state, const char* tagName, void* buffer, int length)
{
    size_t initial_pos = ftell(savestate_fp);
    bool from_start = false;
    svar_t var;

    // Odds are that calls to this func will be in order, so try searching from current file position.
    while (!from_start || ftell(savestate_fp) < initial_pos)
    {
        if (!fread(&var, sizeof(svar_t), 1, savestate_fp))
        {
            if (!from_start)
            {
                fseek(savestate_fp, 0, SEEK_SET);
                from_start = true;
                continue;
            }
            break;
        }
        if (strncmp(var.key, tagName, sizeof(var.key)) == 0)
        {
            fread(buffer, RG_MIN(var.length, length), 1, savestate_fp);
            RG_LOGI("Loaded key '%s'\n", tagName);
            return;
        }
        fseek(savestate_fp, var.length, SEEK_CUR);
    }
    RG_LOGW("Key %s NOT FOUND!\n", tagName);
    savestate_errors++;
}

void saveGwenesisStateSetBuffer(SaveState* state, const char* tagName, void* buffer, int length)
{
    // TO DO: seek the file to find if the key already exists. It's possible it could be written twice.
    svar_t var = {{0}, length};
    strncpy(var.key, tagName, sizeof(var.key) - 1);
    fwrite(&var, sizeof(var), 1, savestate_fp);
    fwrite(buffer, length, 1, savestate_fp);
    RG_LOGI("Saved key '%s'\n", tagName);
}

void gwenesis_io_get_buttons()
{
}


static rg_gui_event_t yfm_update_cb(rg_gui_option_t *option, rg_gui_event_t event)
{
    if (event == RG_DIALOG_PREV || event == RG_DIALOG_NEXT)
    {
        yfm_enabled = !yfm_enabled;
        rg_settings_set_number(NS_APP, SETTING_YFM_EMULATION, yfm_enabled);
    }
    strcpy(option->value, yfm_enabled ? _("On") : _("Off"));

    return RG_DIALOG_VOID;
}

static rg_gui_event_t sn76489_update_cb(rg_gui_option_t *option, rg_gui_event_t event)
{
    if (event == RG_DIALOG_PREV || event == RG_DIALOG_NEXT)
    {
        sn76489_enabled = !sn76489_enabled;
        rg_settings_set_number(NS_APP, SETTING_SN76489_EMULATION, sn76489_enabled);
    }
    strcpy(option->value, sn76489_enabled ? _("On") : _("Off"));

    return RG_DIALOG_VOID;
}

static rg_gui_event_t z80_update_cb(rg_gui_option_t *option, rg_gui_event_t event)
{
    if (event == RG_DIALOG_PREV || event == RG_DIALOG_NEXT)
    {
        z80_enabled = !z80_enabled;
        rg_settings_set_number(NS_APP, SETTING_Z80_EMULATION, z80_enabled);
    }
    strcpy(option->value, z80_enabled ? _("On") : _("Off"));

    return RG_DIALOG_VOID;
}

static bool screenshot_handler(const char *filename, int width, int height)
{
    return rg_surface_save_image_file(currentUpdate, filename, width, height);
}

static bool save_state_handler(const char *filename)
{
    if ((savestate_fp = fopen(filename, "wb")))
    {
        savestate_errors = 0;
        gwenesis_save_state();
        fclose(savestate_fp);
        return savestate_errors == 0;
    }
    return false;
}

static bool load_state_handler(const char *filename)
{
    if ((savestate_fp = fopen(filename, "rb")))
    {
        savestate_errors = 0;
        gwenesis_load_state();
        fclose(savestate_fp);
        if (savestate_errors == 0)
            return true;
    }
    reset_emulation();
    return false;
}

static bool reset_handler(bool hard)
{
    reset_emulation();
    return true;
}

static void event_handler(int event, void *arg)
{
    if (event == RG_EVENT_REDRAW)
    {
        rg_display_submit(currentUpdate, 0);
    }
}

static bool six_button;

static rg_gui_event_t pad_type_cb(rg_gui_option_t *option, rg_gui_event_t event)
{
    if (event == RG_DIALOG_NEXT || event == RG_DIALOG_PREV || event == RG_DIALOG_ENTER)
    {
        six_button = !six_button;
        gwenesis_io_set_six_button(six_button);
        rg_settings_set_number(NS_APP, "SixButton", six_button);
    }
    strcpy(option->value, six_button ? "6" : "3");
    return RG_DIALOG_VOID;
}

static void options_handler(rg_gui_option_t *dest)
{
    *dest++ = (rg_gui_option_t){0, "Pad buttons", "-", RG_DIALOG_FLAG_NORMAL, &pad_type_cb};
    *dest++ = (rg_gui_option_t){0, _("YM2612 audio "), "-", RG_DIALOG_FLAG_NORMAL, &yfm_update_cb};
    *dest++ = (rg_gui_option_t){0, _("SN76489 audio"), "-", RG_DIALOG_FLAG_NORMAL, &sn76489_update_cb};
    *dest++ = (rg_gui_option_t){0, _("Z80 emulation"), "-", RG_DIALOG_FLAG_NORMAL, &z80_update_cb};
    *dest++ = (rg_gui_option_t)RG_DIALOG_END;
}

void app_main(void)
{
    const rg_handlers_t handlers = {
        .loadState = &load_state_handler,
        .saveState = &save_state_handler,
        .reset = &reset_handler,
        .screenshot = &screenshot_handler,
        .event = &event_handler,
        .options = &options_handler,
    };

    app = rg_system_init(AUDIO_SAMPLE_RATE, &handlers, NULL);

    six_button = rg_settings_get_number(NS_APP, "SixButton", 1);
    gwenesis_io_set_six_button(six_button);
    yfm_enabled = rg_settings_get_number(NS_APP, SETTING_YFM_EMULATION, 1);
    sn76489_enabled = rg_settings_get_number(NS_APP, SETTING_SN76489_EMULATION, 0);
    z80_enabled = rg_settings_get_number(NS_APP, SETTING_Z80_EMULATION, 1);

    updates[0] = rg_surface_create(320, 241, RG_PIXEL_PAL565_BE, MEM_FAST);
    currentUpdate = updates[0];

    // This is a hack because our new surface format doesn't yet support overdraw space easily
    updates[0]->data += 160;
    updates[0]->height = 240;
#if CONFIG_IDF_TARGET_ESP32P4
    // Use PSRAM for the spare raster and retain the same VDP overdraw space.
    // If allocation fails the display can still take its own snapshot.
    if (rg_display_uses_frame_copy())
        updates[1] = rg_surface_create(320, 241, RG_PIXEL_PAL565_BE, MEM_SLOW | MEM_NOPANIC);
    if (updates[1])
    {
        updates[1]->data += 160;
        updates[1]->height = 240;
    }
#endif

    VRAM = rg_alloc(VRAM_MAX_SIZE, MEM_FAST);

    RG_LOGI("Genesis start\n");

    size_t rom_size;
    void *rom_data;

    if (rg_extension_match(app->romPath, "zip"))
    {
        if (!rg_storage_unzip_file(app->romPath, NULL, &rom_data, &rom_size, RG_FILE_ALIGN_64KB))
            RG_PANIC("ROM file unzipping failed!");
    }
    else if (!rg_storage_read_file(app->romPath, &rom_data, &rom_size, RG_FILE_ALIGN_64KB))
    {
        RG_PANIC("ROM load failed!");
    }

    RG_LOGI("load_cartridge(%p, %d)\n", rom_data, rom_size);
    load_cartridge(rom_data, rom_size);
    // free(rom_data); // load_cartridge takes ownership

    RG_LOGI("power_on()\n");
    power_on();

    RG_LOGI("reset_emulation()\n");
    reset_emulation();

    if (app->bootFlags & RG_BOOT_RESUME)
    {
        rg_emu_load_state(app->saveSlot);
    }

    rg_system_apply_saved_overclock();
    rg_system_set_tick_rate(60);
    app->frameskip = rg_display_uses_frame_copy() ? 0 : 3;

    extern unsigned char gwenesis_vdp_regs[0x20];
    extern unsigned int gwenesis_vdp_status;
    extern unsigned short CRAM565[256];
    extern unsigned int screen_width, screen_height;
    extern int hint_pending;

    const uint32_t keymap[] = {
        RG_KEY_UP, RG_KEY_DOWN, RG_KEY_LEFT, RG_KEY_RIGHT,
        RG_KEY_A, RG_KEY_B, RG_KEY_SELECT, RG_KEY_START,
        RG_KEY_R, RG_KEY_Y, RG_KEY_X, RG_KEY_L, // Z, Y, X, Mode
    };
    uint32_t joystick = 0, joystick_old = UINT32_MAX;
    uint32_t joystick2 = 0, joystick2_old = UINT32_MAX;

    int skipFrames = 0;

    RG_LOGI("emulation loop\n");
    while (true)
    {
        joystick = rg_input_read_gamepad_gameplay(RG_PLAYER_1);
        joystick2 = rg_input_read_gamepad_gameplay(RG_PLAYER_2);

        if (joystick & (RG_KEY_MENU | RG_KEY_OPTION))
        {
            if (joystick & RG_KEY_MENU)
                rg_gui_game_menu();
            else
                rg_gui_options_menu();
        }
        else
        {
            if (joystick != joystick_old)
            {
                for (int i = 0; i < RG_COUNT(keymap); i++)
                {
                    if ((joystick & keymap[i]) == keymap[i])
                        gwenesis_io_pad_press_button(0, i);
                    else
                        gwenesis_io_pad_release_button(0, i);
                }
                joystick_old = joystick;
            }
            if (joystick2 != joystick2_old)
            {
                for (int i = 0; i < RG_COUNT(keymap); i++)
                {
                    if ((joystick2 & keymap[i]) == keymap[i])
                        gwenesis_io_pad_press_button(1, i);
                    else
                        gwenesis_io_pad_release_button(1, i);
                }
                joystick2_old = joystick2;
            }
        }

        int64_t startTime = rg_system_timer();
        const uint32_t audioWaitStart = rg_system_get_audio_wait_time();
        bool drawFrame = skipFrames == 0;

        const bool pal = REG1_PAL;
        int lines_per_frame = pal ? LINES_PER_FRAME_PAL : LINES_PER_FRAME_NTSC;
        const int refresh = pal ? GWENESIS_REFRESH_RATE_PAL : GWENESIS_REFRESH_RATE_NTSC;
        if (app->tickRate != refresh)
        {
            const int clock = pal ? MCLOCK_PAL : MCLOCK_NTSC;
            rg_system_reinit((clock + AUDIO_FREQ_DIVISOR) / (2 * AUDIO_FREQ_DIVISOR), NULL, NULL);
            rg_system_set_tick_rate(refresh);
        }
        int hint_counter = gwenesis_vdp_regs[10];

        screen_width = REG12_MODE_H40 ? 320 : 256;
        screen_height = pal ? 240 : 224;

        if (drawFrame && currentUpdate == borrowedUpdate)
            currentUpdate = updates[currentUpdate == updates[0]];
        gwenesis_vdp_set_buffer(currentUpdate->data);
        gwenesis_vdp_render_config();

        /* Reset the difference clocks and audio index */
        system_clock = 0;
        zclk = z80_enabled ? 0 : 0x1000000;

        audio_frame_cycles = lines_per_frame * VDP_CYCLES_PER_LINE;
        ym2612_clock = yfm_enabled ? -audio_phase : 0x1000000;
        ym2612_index = 0;

        sn76489_clock = sn76489_enabled ? -audio_phase : 0x1000000;
        sn76489_index = 0;

        scan_line = 0;

        // Audio (YM2612+PSG) is generated incrementally as system_clock advances,
        // but used to be handed to the real-time queue only once, after the whole
        // scanline loop (CPUs + VDP render) finished. Flushing a few times per
        // frame instead means a slow scanline late in the frame can no longer
        // delay audio that was already generated earlier in that same frame.
        audio_flushed = 0;
        int next_audio_checkpoint = lines_per_frame / 4;

        while (scan_line < lines_per_frame)
        {
            RG_PERF_BEGIN(guest);
            m68k_run(system_clock + VDP_CYCLES_PER_LINE);
            z80_run(system_clock + VDP_CYCLES_PER_LINE);
            RG_PERF_END(CPU, guest);

            /* Audio */
            /*  GWENESIS_AUDIO_ACCURATE:
            *    =1 : cycle accurate mode. audio is refreshed when CPUs are performing a R/W access
            *    =0 : line  accurate mode. audio is refreshed every lines.
            */
            if (GWENESIS_AUDIO_ACCURATE == 0) {
                gwenesis_SN76489_run(system_clock + VDP_CYCLES_PER_LINE);
                ym2612_run(system_clock + VDP_CYCLES_PER_LINE);
            }

            /* Video */
            if (drawFrame && scan_line < screen_height)
            {
                RG_PERF_BEGIN(vdp);
                gwenesis_vdp_render_line(scan_line);
                RG_PERF_END(VIDEO, vdp);
            }

            // On these lines, the line counter interrupt is reloaded
            if ((scan_line == 0) || (scan_line > screen_height)) {
                //  if (REG0_LINE_INTERRUPT != 0)
                //    printf("HINTERRUPT counter reloaded: (scan_line: %d, new
                //    counter: %d)\n", scan_line, REG10_LINE_COUNTER);
                hint_counter = REG10_LINE_COUNTER;
            }

            // interrupt line counter
            if (--hint_counter < 0) {
                if ((REG0_LINE_INTERRUPT != 0) && (scan_line <= screen_height)) {
                    hint_pending = 1;
                    // printf("Line int pending %d\n",scan_line);
                    if ((gwenesis_vdp_status & STATUS_VIRQPENDING) == 0)
                    m68k_update_irq(4);
                }
                hint_counter = REG10_LINE_COUNTER;
            }

            scan_line++;

            // vblank begin at the end of last rendered line
            if (scan_line == screen_height) {
                if (REG1_VBLANK_INTERRUPT != 0) {
                    gwenesis_vdp_status |= STATUS_VIRQPENDING;
                    m68k_set_irq(6);
                }
                z80_irq_line(1);
            }
            if (scan_line == (screen_height + 1)) {
                z80_irq_line(0);
            }

            system_clock += VDP_CYCLES_PER_LINE;

            // Catch up and flush a chunk of audio at each quarter-frame checkpoint.
            if (scan_line >= next_audio_checkpoint && next_audio_checkpoint < lines_per_frame)
            {
                flush_audio(system_clock);
                next_audio_checkpoint += lines_per_frame / 4;
            }
        }

        flush_audio(system_clock);
        audio_phase = (audio_phase + system_clock) % AUDIO_FREQ_DIVISOR;

        // reset m68k cycles to the begin of next frame cycle
        m68k.cycles -= system_clock;

        if (drawFrame)
            RG_PERF_RASTER();
        if (drawFrame && (!updates[1] || rg_display_sync(app->frameskipManual)))
        {
            for (int i = 0; i < 256; ++i)
                currentUpdate->palette[i] = (CRAM565[i] << 8) | (CRAM565[i] >> 8);
            currentUpdate->width = screen_width;
            currentUpdate->height = screen_height;
            rg_display_submit(currentUpdate, updates[1] ? RG_DISPLAY_SUBMIT_BORROW : 0);
            if (updates[1])
                borrowedUpdate = currentUpdate;
        }

        const int work = rg_system_get_frame_work(rg_system_timer() - startTime, audioWaitStart);
        rg_system_tick(work);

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
