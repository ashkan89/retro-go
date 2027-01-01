#include "rg_system.h"
#include "libretro.h"
#include "platform.h"
#include "frameskip.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static rg_app_t *app;
static rg_surface_t screen;
static rg_surface_t display_frame;
static int logical_width;
static uint16_t pads[2];
static const struct retro_core_option_v2_definition *options;
static struct retro_disk_control_callback discs;
static char *card_path;
static bool card_dirty;
static bool fast_boot;

static void core_log(enum retro_log_level level, const char *format, ...)
{
    if (level == RETRO_LOG_DEBUG)
        return;
    va_list args;
    va_start(args, format);
    vprintf(format, args);
    va_end(args);
}

static bool get_variable(struct retro_variable *var)
{
    if (!strcmp(var->key, "pcsx_rearmed_show_bios_bootlogo"))
    {
        // Let the BIOS run both screens with the disc's regional ID.
        var->value = fast_boot ? "disabled" : "enabled_no_pcsx";
        return true;
    }
    static const struct { const char *key, *value; } overrides[] = {
        {"pcsx_rearmed_gpu_thread_rendering", "enabled"},
        {"pcsx_rearmed_scale_hires", "enabled"},
        {"pcsx_rearmed_rgb32_output", "disabled"},
        {"pcsx_rearmed_memcard1", "libretro"},
        {"pcsx_rearmed_memcard2", "disabled"},
        {"pcsx_rearmed_spu_interpolation", "simple"},
        {"pcsx_rearmed_spu_reverb", "enabled"},
    };
    for (size_t i = 0; i < RG_COUNT(overrides); i++)
    {
        if (!strcmp(var->key, overrides[i].key))
        {
            var->value = overrides[i].value;
            return true;
        }
    }
    for (const struct retro_core_option_v2_definition *opt = options; opt && opt->key; opt++)
    {
        if (!strcmp(var->key, opt->key))
        {
            var->value = opt->default_value;
            return var->value != NULL;
        }
    }
    var->value = NULL;
    return false;
}

static bool environment(unsigned cmd, void *data)
{
    switch (cmd)
    {
        case RETRO_ENVIRONMENT_GET_LOG_INTERFACE:
            ((struct retro_log_callback *)data)->log = core_log;
            return true;
        case RETRO_ENVIRONMENT_GET_CORE_OPTIONS_VERSION:
            *(unsigned *)data = 2;
            return true;
        case RETRO_ENVIRONMENT_SET_CORE_OPTIONS_V2:
            options = ((struct retro_core_options_v2 *)data)->definitions;
            return true;
        case RETRO_ENVIRONMENT_GET_VARIABLE:
            return get_variable(data);
        case RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE:
            *(bool *)data = false;
            return true;
        case RETRO_ENVIRONMENT_GET_LANGUAGE:
            *(unsigned *)data = RETRO_LANGUAGE_ENGLISH;
            return true;
        case RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY:
            *(const char **)data = RG_BASE_PATH_BIOS "/psx";
            return true;
        case RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY:
            *(const char **)data = RG_BASE_PATH_SAVES "/psx";
            return true;
        case RETRO_ENVIRONMENT_SET_DISK_CONTROL_INTERFACE:
            discs = *(struct retro_disk_control_callback *)data;
            return true;
        case RETRO_ENVIRONMENT_GET_CAN_DUPE:
            *(bool *)data = true;
            return true;
        case RETRO_ENVIRONMENT_SET_PIXEL_FORMAT:
            return *(enum retro_pixel_format *)data == RETRO_PIXEL_FORMAT_RGB565;
        case RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO:
            rg_system_set_native_rate(((struct retro_system_av_info *)data)->timing.fps);
            return true;
        case RETRO_ENVIRONMENT_SET_MESSAGE:
            RG_LOGI("%s", ((struct retro_message *)data)->msg);
            return true;
        case RETRO_ENVIRONMENT_GET_INPUT_BITMASKS:
        case RETRO_ENVIRONMENT_SET_INPUT_DESCRIPTORS:
        case RETRO_ENVIRONMENT_SET_GEOMETRY:
            return true;
        default:
            return false;
    }
}

static void video_refresh(const void *pixels, unsigned width, unsigned height, size_t pitch)
{
    if (!pixels || !width || !height || pitch < width * 2)
        return;
    screen = (rg_surface_t){
        .width = width, .height = height, .stride = pitch,
        .format = RG_PIXEL_565_LE, .data = (void *)pixels,
    };
    // PCSX normally decimates 512/640 horizontal modes to 320 pixels.
    // Keep those samples for PPA while retaining the same layout.
    logical_width = width >= 512 - 4 ? 320 : width;
    RG_PERF_RASTER();
    // A busy display retains the previous buffer. Keep rendering into the
    // other one and drop only this presentation.
    if (!rg_display_sync(false))
        return;
    if (psx_video_swap(pixels))
    {
        display_frame = screen;
        rg_display_submit_aspect(&display_frame, RG_DISPLAY_SUBMIT_BORROW, logical_width);
    }
    else
    {
        rg_display_submit_aspect(&screen, 0, logical_width);
    }
}

static size_t audio_batch(const int16_t *samples, size_t frames)
{
    rg_audio_submit((const rg_audio_frame_t *)samples, frames);
    return frames;
}

static uint16_t map_pad(uint32_t keys)
{
    static const uint16_t map[] = {
        RG_KEY_B, RG_KEY_Y, RG_KEY_SELECT, RG_KEY_START, RG_KEY_UP, RG_KEY_DOWN,
        RG_KEY_LEFT, RG_KEY_RIGHT, RG_KEY_A, RG_KEY_X, RG_KEY_L, RG_KEY_R,
    };
    uint16_t result = 0;
    for (size_t i = 0; i < RG_COUNT(map); i++)
        if (keys & map[i])
            result |= 1u << i;

    // Select + shoulder gives access to the second pair on digital pads.
    if ((keys & RG_KEY_SELECT) && (keys & (RG_KEY_L | RG_KEY_R)))
    {
        result &= ~(1u << RETRO_DEVICE_ID_JOYPAD_SELECT);
        result = (result & ~(3u << RETRO_DEVICE_ID_JOYPAD_L)) |
                 ((result & (3u << RETRO_DEVICE_ID_JOYPAD_L)) << 2);
    }
    return result;
}

static void input_poll(void)
{
    pads[0] = map_pad(rg_input_read_gamepad_gameplay(RG_PLAYER_1));
    pads[1] = map_pad(rg_input_read_gamepad_gameplay(RG_PLAYER_2));
}

static int16_t input_state(unsigned port, unsigned device, unsigned index, unsigned id)
{
    if (port >= RG_COUNT(pads) || device != RETRO_DEVICE_JOYPAD || index)
        return 0;
    if (id == RETRO_DEVICE_ID_JOYPAD_MASK)
        return (int16_t)pads[port];
    return id < 16 && (pads[port] & (1u << id));
}

static void load_card(void)
{
    void *card = retro_get_memory_data(RETRO_MEMORY_SAVE_RAM);
    size_t size = retro_get_memory_size(RETRO_MEMORY_SAVE_RAM);
    if (!card || !size)
        return;

    card_path = rg_emu_get_path(RG_PATH_SAVE_SRAM, app->romPath);
    void *data = NULL;
    size_t length = 0;
    if (rg_storage_read_file(card_path, &data, &length, 0))
    {
        if (length == size)
            memcpy(card, data, size);
        free(data);
    }
}

void psx_card_written(const char *data, uint32_t offset, int length)
{
    if (data == retro_get_memory_data(RETRO_MEMORY_SAVE_RAM))
        card_dirty = true;
}

static bool save_card(void)
{
    if (!card_dirty || !card_path)
        return true;
    void *card = retro_get_memory_data(RETRO_MEMORY_SAVE_RAM);
    size_t size = retro_get_memory_size(RETRO_MEMORY_SAVE_RAM);
    if (!rg_storage_mkdir(rg_dirname(card_path)) ||
        !rg_storage_write_file(card_path, card, size, RG_FILE_ATOMIC_WRITE))
        return false;
    card_dirty = false;
    return true;
}

static bool save_state(const char *path)
{
    size_t size = retro_serialize_size();
    void *data = rg_alloc(size, MEM_SLOW | MEM_NOPANIC);
    bool ok = data && retro_serialize(data, size) && rg_storage_write_file(path, data, size, 0);
    free(data);
    return save_card() && ok;
}

static bool load_state(const char *path)
{
    void *data = NULL;
    size_t size = 0;
    bool ok = rg_storage_read_file(path, &data, &size, 0) &&
              size == retro_serialize_size() && retro_unserialize(data, size);
    free(data);
    return ok;
}

static bool reset(bool hard)
{
    retro_reset();
    return true;
}

static bool screenshot(const char *path, int width, int height)
{
    if (screen.data && screen.width != logical_width)
    {
        if (width <= 0 && height <= 0)
            width = logical_width;
        if (width <= 0)
            width = height * logical_width / screen.height;
        if (height <= 0)
            height = width * screen.height / logical_width;
    }
    return screen.data && rg_surface_save_image_file(&screen, path, width, height);
}

static void event(int event, void *arg)
{
    if (event == RG_EVENT_REDRAW && screen.data)
        rg_display_submit_aspect(&screen, 0, logical_width);
    if (event == RG_EVENT_SHUTDOWN)
        save_card();
}

static rg_gui_event_t change_disc(rg_gui_option_t *option, rg_gui_event_t event)
{
    unsigned current = discs.get_image_index();
    unsigned count = discs.get_num_images();
    if (event == RG_DIALOG_ENTER || event == RG_DIALOG_NEXT || event == RG_DIALOG_PREV)
    {
        unsigned next = (current + (event == RG_DIALOG_PREV ? count - 1 : 1)) % count;
        if (discs.set_eject_state(true))
        {
            if (!discs.set_image_index(next))
            {
                discs.set_image_index(current);
                rg_gui_alert("PlayStation", "Unable to open disc");
            }
            discs.set_eject_state(false);
        }
    }
    snprintf(option->value, 16, "%u / %u", discs.get_image_index() + 1, count);
    return RG_DIALOG_VOID;
}

static rg_gui_event_t change_fast_boot(rg_gui_option_t *option, rg_gui_event_t event)
{
    if (event == RG_DIALOG_ENTER || event == RG_DIALOG_NEXT || event == RG_DIALOG_PREV)
    {
        fast_boot = !fast_boot;
        rg_settings_set_boolean(NS_APP, "FastBoot", fast_boot);
    }
    snprintf(option->value, 16, "%s", fast_boot ? "On" : "Off");
    return RG_DIALOG_VOID;
}

static void emulator_options(rg_gui_option_t *dest)
{
    *dest++ = (rg_gui_option_t){0, "Fast boot", "-", RG_DIALOG_FLAG_NORMAL, change_fast_boot};
    if (discs.get_num_images && discs.get_num_images() > 1)
        *dest++ = (rg_gui_option_t){0, "Disc", "-", RG_DIALOG_FLAG_NORMAL, change_disc};
    *dest = (rg_gui_option_t)RG_DIALOG_END;
}

void app_main(void)
{
    const rg_handlers_t handlers = {
        .saveState = save_state, .loadState = load_state, .reset = reset,
        .screenshot = screenshot, .event = event, .options = emulator_options,
    };
    app = rg_system_init(44100, &handlers, NULL);
    int timeout = app->tickTimeout;
    app->tickTimeout = 60000000;
    app->frameskipManaged = true;
    app->frameskipAutoMinimum = 0;
    app->frameskip = 0;
    fast_boot = rg_settings_get_boolean(NS_APP, "FastBoot", false);
    psx_stack_t stack;
    psx_platform_init(&stack);

    retro_set_environment(environment);
    retro_set_video_refresh(video_refresh);
    retro_set_audio_sample_batch(audio_batch);
    retro_set_input_poll(input_poll);
    retro_set_input_state(input_state);
    retro_init();
    const struct retro_game_info game = {.path = app->romPath};
    if (!game.path || !*game.path || !retro_load_game(&game))
    {
        rg_gui_alert("PlayStation", "Unable to load disc image");
        rg_system_exit();
    }
    retro_set_controller_port_device(0, RETRO_DEVICE_JOYPAD);
    retro_set_controller_port_device(1, RETRO_DEVICE_JOYPAD);
    struct retro_system_av_info av;
    retro_get_system_av_info(&av);
    rg_system_set_native_rate(av.timing.fps);
    load_card();
    if (app->bootFlags & RG_BOOT_RESUME)
        rg_emu_load_state(app->saveSlot);
    rg_system_apply_saved_overclock();
    int64_t last_save = rg_system_timer();
    rg_system_tick(0);
    app->tickTimeout = timeout;

    psx_frameskip_t timing = {0};
    while (true)
    {
        uint32_t keys = rg_input_read_gamepad_player(RG_PLAYER_1);
        if (keys & (RG_KEY_MENU | RG_KEY_OPTION))
        {
            save_card();
            if (keys & RG_KEY_MENU)
                rg_gui_game_menu();
            else
                rg_gui_options_menu();
            timing = (psx_frameskip_t){0};
        }
        int64_t start = rg_system_timer();
        uint32_t wait = rg_system_get_audio_wait_time();
        RG_PERF_BEGIN(guest);
        const bool skipping = psx_set_frameskip(rg_system_get_frameskip());
        retro_run();
        RG_PERF_END(CPU, guest);
        int work = rg_system_get_frame_work(rg_system_timer() - start, wait);
        if (!app->frameskipManual)
        {
            const rg_audio_queue_stats_t queue = rg_audio_get_queue_stats();
            app->frameskip = psx_auto_frameskip(&timing, app->frameskip, work, app->frameTime,
                                                skipping, queue.queuedFrames, queue.capacityFrames,
                                                rg_audio_get_sample_rate());
        }
        rg_system_tick(work);
        if (start - last_save >= 5000000)
        {
            save_card();
            last_save = start;
        }
    }
}
