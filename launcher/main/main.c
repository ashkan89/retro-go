#include <rg_system.h>
#include <sys/time.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef ESP_PLATFORM
#include <esp_heap_caps.h>
#include <esp_task.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#endif

#include <media.h>

#include "applications.h"
#include "bookmarks.h"
#include "browser.h"
#include "gui.h"
#include "media_tab.h"
#include "splash.h"
#include "webui.h"
#include "updater.h"
#include "sdcard_manager.h"

static rg_app_t *app;

#define SETTING_WEBUI "HTTPFileServer"
#define SETTING_SCREEN_DIM "ScreenDimTimeout"
#define SETTING_SCREEN_OFF "ScreenOffTimeout"

static rg_gui_event_t toggle_tab_cb(rg_gui_option_t *option, rg_gui_event_t event)
{
    tab_t *tab = gui.tabs[option->arg];
    if (event == RG_DIALOG_PREV || event == RG_DIALOG_NEXT || event == RG_DIALOG_ENTER)
    {
        size_t visible = 0;
        for (size_t i = 0; i < gui.tabs_count; ++i)
            visible += gui.tabs[i]->enabled;
        if (!tab->enabled || visible > 1)
            tab->enabled = !tab->enabled;
        else
            rg_gui_alert(_("Hide tabs"), _("Keep one tab visible"));
    }
    strcpy(option->value, tab->enabled ? _("Show") : _("Hide"));
    return RG_DIALOG_VOID;
}

static rg_gui_event_t toggle_tabs_cb(rg_gui_option_t *option, rg_gui_event_t event)
{
    if (event == RG_DIALOG_ENTER)
    {
        rg_gui_option_t options[gui.tabs_count + 1];
        rg_gui_option_t *opt = options;

        for (size_t i = 0; i < gui.tabs_count; ++i)
            *opt++ = (rg_gui_option_t){i, gui.tabs[i]->desc, "...", 1, &toggle_tab_cb};
        *opt++ = (rg_gui_option_t)RG_DIALOG_END;

        rg_gui_dialog(option->label, options, 0);
    }
    return RG_DIALOG_VOID;
}

/* Only the game list; menus and dialogs always scroll one row at a time (see rg_gui_draw_dialog). */
static rg_gui_event_t scroll_mode_cb(rg_gui_option_t *option, rg_gui_event_t event)
{
    const char *modes[SCROLL_MODE_COUNT] = {_("Centered"), _("Paging")};
    const int max = SCROLL_MODE_COUNT - 1;

    if (event == RG_DIALOG_PREV && --gui.scroll_mode < 0)
        gui.scroll_mode = max;
    if (event == RG_DIALOG_NEXT && ++gui.scroll_mode > max)
        gui.scroll_mode = 0;

    gui.scroll_mode %= SCROLL_MODE_COUNT;

    if (event == RG_DIALOG_PREV || event == RG_DIALOG_NEXT)
        return RG_DIALOG_REDRAW;

    strcpy(option->value, modes[gui.scroll_mode]);
    return RG_DIALOG_VOID;
}

static rg_gui_event_t start_screen_cb(rg_gui_option_t *option, rg_gui_event_t event)
{
    const char *modes[START_SCREEN_COUNT] = {_("Auto"), _("Carousel"), _("Browser")};
    const int max = START_SCREEN_COUNT - 1;

    if (event == RG_DIALOG_PREV && --gui.start_screen < 0)
        gui.start_screen = max;
    if (event == RG_DIALOG_NEXT && ++gui.start_screen > max)
        gui.start_screen = 0;

    gui.start_screen %= START_SCREEN_COUNT;

    strcpy(option->value, modes[gui.start_screen]);
    return RG_DIALOG_VOID;
}

static rg_gui_event_t show_preview_cb(rg_gui_option_t *option, rg_gui_event_t event)
{
    const char *modes[] = {_("None"), _("Cover,Save"), _("Save,Cover"), _("Cover only"), _("Save only")};
    const int max = PREVIEW_MODE_COUNT - 1;

    if (event == RG_DIALOG_PREV && --gui.show_preview < 0)
        gui.show_preview = max;
    if (event == RG_DIALOG_NEXT && ++gui.show_preview > max)
        gui.show_preview = 0;

    gui.show_preview %= PREVIEW_MODE_COUNT;

    if (event == RG_DIALOG_PREV || event == RG_DIALOG_NEXT)
    {
        gui_set_preview(gui_get_current_tab(), NULL);
        if (gui.browse)
        {
            // Ugly hack otherwise gui_load_preview will abort...
            rg_input_wait_for_key(RG_KEY_ALL, false, 1000);
            gui.joystick = 0;
            gui_load_preview(gui_get_current_tab());
        }
        return RG_DIALOG_REDRAW;
    }

    strcpy(option->value, modes[gui.show_preview]);
    return RG_DIALOG_VOID;
}

static rg_gui_event_t color_theme_cb(rg_gui_option_t *option, rg_gui_event_t event)
{
    int max = RG_COUNT(gui.themes) - 1;

    if (event == RG_DIALOG_PREV && --gui.color_theme < 0)
        gui.color_theme = max;
    if (event == RG_DIALOG_NEXT && ++gui.color_theme > max)
        gui.color_theme = 0;

    gui.color_theme %= RG_COUNT(gui.themes);
    gui.theme = &gui.themes[gui.color_theme];

    if (event == RG_DIALOG_PREV || event == RG_DIALOG_NEXT)
        return RG_DIALOG_REDRAW;

    sprintf(option->value, "%d/%d", gui.color_theme + 1, max + 1);
    return RG_DIALOG_VOID;
}

static rg_gui_event_t boot_animation_cb(rg_gui_option_t *option, rg_gui_event_t event)
{
    bool enabled = splash_enabled();

    if (event == RG_DIALOG_PREV || event == RG_DIALOG_NEXT || event == RG_DIALOG_ENTER)
        splash_set_enabled((enabled = !enabled));

    strcpy(option->value, enabled ? _("On") : _("Off"));
    return RG_DIALOG_VOID;
}

static rg_gui_event_t startup_app_cb(rg_gui_option_t *option, rg_gui_event_t event)
{
    const char *modes[] = {_("Last game"), _("Launcher")};
    int max = 1;

    if (event == RG_DIALOG_PREV && --gui.startup_mode < 0)
        gui.startup_mode = max;
    if (event == RG_DIALOG_NEXT && ++gui.startup_mode > max)
        gui.startup_mode = 0;

    strcpy(option->value, modes[gui.startup_mode % (max + 1)]);
    return RG_DIALOG_VOID;
}

#ifdef RG_ENABLE_NETWORKING
static rg_gui_event_t updater_cb(rg_gui_option_t *option, rg_gui_event_t event)
{
    if (rg_network_get_info().state != RG_NETWORK_CONNECTED)
    {
        option->flags = RG_DIALOG_FLAG_DISABLED;
        return RG_DIALOG_VOID;
    }
    if (event == RG_DIALOG_ENTER)
    {
        updater_show_dialog();
        return RG_DIALOG_REDRAW;
    }
    return RG_DIALOG_VOID;
}

static rg_gui_event_t webui_switch_cb(rg_gui_option_t *option, rg_gui_event_t event)
{
    bool enabled = rg_settings_get_number(NS_APP, SETTING_WEBUI, true);
    if (event == RG_DIALOG_PREV || event == RG_DIALOG_NEXT || event == RG_DIALOG_ENTER)
    {
        enabled = !enabled;
        webui_stop();
        if (enabled)
            webui_start();
        rg_settings_set_number(NS_APP, SETTING_WEBUI, enabled);
    }
    strcpy(option->value, enabled ? _("On") : _("Off"));
    return RG_DIALOG_VOID;
}
#endif

static rg_gui_event_t scan_games_cb(rg_gui_option_t *option, rg_gui_event_t event)
{
    if (event == RG_DIALOG_ENTER)
    {
        // Explicit rescan of every rom folder. The launcher normally trusts its cache, so this is
        // what you reach for after copying new games onto the card.
        rg_input_wait_for_key(RG_KEY_ANY, false, 1000);
        #ifdef RG_ENABLE_NETWORKING
        webui_stop();
        #endif
        applications_scan_all();
        #ifdef RG_ENABLE_NETWORKING
        if (rg_settings_get_number(NS_APP, SETTING_WEBUI, true))
            webui_start();
        #endif
        return RG_DIALOG_REDRAW;
    }
    return RG_DIALOG_VOID;
}

static rg_gui_event_t reboot_cb(rg_gui_option_t *option, rg_gui_event_t event)
{
    if (event == RG_DIALOG_ENTER)
    {
        if (rg_gui_confirm(_("Reboot"), _("Restart the console now?"), true))
        {
            gui_save_config();
            rg_settings_commit();
            // A software restart is not a cold boot as far as rg_system is concerned, so ask for the
            // animation explicitly: rebooting is exactly when you want to see it.
            splash_request();
            rg_system_restart();
        }
        return RG_DIALOG_REDRAW;
    }
    return RG_DIALOG_VOID;
}

static rg_gui_event_t prebuild_cache_cb(rg_gui_option_t *option, rg_gui_event_t event)
{
    if (event == RG_DIALOG_ENTER)
    {
        rg_input_wait_for_key(RG_KEY_ANY, false, 1000);
        #ifdef RG_ENABLE_NETWORKING
        webui_stop();
        #endif
        crc_cache_prebuild();
        #ifdef RG_ENABLE_NETWORKING
        if (rg_settings_get_number(NS_APP, SETTING_WEBUI, true))
            webui_start();
        #endif
        return RG_DIALOG_REDRAW;
    }
    return RG_DIALOG_VOID;
}

static const int screen_dim_timeouts[] = {0, 10, 20, 30, 60, 120, 300, 600};
static const int screen_off_timeouts[] = {0, 10, 20, 30, 60, 120, 300, 600};

static void format_timeout(char *out, size_t out_size, int seconds)
{
    if (seconds <= 0)
        snprintf(out, out_size, "%s", _("Never"));
    else if (seconds < 60)
        snprintf(out, out_size, "%ds", seconds);
    else
        snprintf(out, out_size, "%dm", seconds / 60);
}

static int cycle_timeout(int current, const int *values, size_t count, rg_gui_event_t event)
{
    int index = 0;

    for (size_t i = 0; i < count; ++i)
    {
        if (values[i] == current)
        {
            index = i;
            break;
        }
    }

    if (event == RG_DIALOG_PREV && --index < 0)
        index = count - 1;
    if (event == RG_DIALOG_NEXT && ++index >= count)
        index = 0;

    return values[index];
}

static rg_gui_event_t screen_dim_timeout_cb(rg_gui_option_t *option, rg_gui_event_t event)
{
    option->flags = RG_DIALOG_FLAG_NORMAL;
    if (event == RG_DIALOG_PREV || event == RG_DIALOG_NEXT)
    {
        gui.screen_dim_timeout = cycle_timeout(gui.screen_dim_timeout, screen_dim_timeouts,
                                               RG_COUNT(screen_dim_timeouts), event);
        rg_settings_set_number(NS_APP, SETTING_SCREEN_DIM, gui.screen_dim_timeout);
    }

    format_timeout(option->value, 32, gui.screen_dim_timeout);
    return RG_DIALOG_VOID;
}

static rg_gui_event_t screen_off_timeout_cb(rg_gui_option_t *option, rg_gui_event_t event)
{
    option->flags = RG_DIALOG_FLAG_NORMAL;
    if (event == RG_DIALOG_PREV || event == RG_DIALOG_NEXT)
    {
        gui.screen_off_timeout = cycle_timeout(gui.screen_off_timeout, screen_off_timeouts,
                                               RG_COUNT(screen_off_timeouts), event);
        rg_settings_set_number(NS_APP, SETTING_SCREEN_OFF, gui.screen_off_timeout);
    }

    format_timeout(option->value, 32, gui.screen_off_timeout);
    return RG_DIALOG_VOID;
}

static void retro_loop(void)
{
    tab_t *tab = NULL;
    int64_t next_repeat = 0;
    int64_t next_idle_event = 0;
    int repeats = 0;
    int joystick, prev_joystick;
    uint32_t interrupted_by = 0;
    int change_tab = 0;
    int browse_last = -1;
    bool redraw_pending = true;

    gui_init(app->isColdBoot);
    applications_init();
    media_tab_init();
    bookmarks_init();
    // browser_init();

#ifdef RG_ENABLE_NETWORKING
    rg_network_init();
    if (rg_settings_get_number(NS_APP, SETTING_WEBUI, true))
        webui_start();
#endif

    if (!gui_get_current_tab())
        gui.selected_tab = 0;
    tab = gui_set_current_tab(gui.selected_tab);
    size_t visible = 0;
    for (size_t i = 0; i < gui.tabs_count; ++i)
        visible += gui.tabs[i]->enabled;
    if (!visible)
        tab->enabled = true;

    while (true)
    {
        updater_poll();
        media_tick();
#ifdef RG_ENABLE_NETWORKING
        webui_poll();
#endif
        // At the moment the HTTP server has absolute priority because it may change UI elements.
        // It's also risky to let the user do file accesses at the same time (thread safety, SPI, etc)...
        if (gui.http_lock)
        {
            rg_gui_draw_message(_("HTTP Server Busy..."));
            redraw_pending = true;
            rg_task_delay(100);
            continue;
        }

        // Only the launcher thread may release lists and images referenced by dialogs.
        if (atomic_exchange(&gui.files_changed, false))
        {
            gui_invalidate();
            gui_update_theme();
            redraw_pending = true;
        }

        rg_input_ui_mode(true, false);
        prev_joystick = gui.joystick;
        joystick = 0;

        gui.joystick = interrupted_by ? interrupted_by : rg_input_read_gamepad();
        interrupted_by = 0;
        if (gui.joystick)
        {
            if (prev_joystick != gui.joystick)
            {
                joystick = gui.joystick;
                repeats = 0;
                next_repeat = rg_system_timer() + 400000;
            }
            else if ((rg_system_timer() - next_repeat) >= 0)
            {
                joystick = gui.joystick;
                // Bound auto-repeat and never repeat an action into a newly opened screen.
                if (joystick & ~(RG_KEY_UP | RG_KEY_DOWN | RG_KEY_LEFT | RG_KEY_RIGHT | RG_KEY_START | RG_KEY_SELECT))
                    joystick = 0;
                if (repeats < 6)
                    repeats++;
                next_repeat = rg_system_timer() + 400000 / (repeats + 1);
            }
        }

        int old_cursor = tab->listbox.cursor;
        if (gui_pointer_input(tab, &joystick))
            redraw_pending = true;

        if (joystick & RG_KEY_B)
            rg_gui_play_sound(RG_MENU_SOUND_BACK);
        else if (joystick & (RG_KEY_A | RG_KEY_MENU | RG_KEY_OPTION))
            rg_gui_play_sound(RG_MENU_SOUND_CONFIRM);
        else if (joystick & (RG_KEY_UP | RG_KEY_DOWN | RG_KEY_LEFT | RG_KEY_RIGHT | RG_KEY_SELECT | RG_KEY_START) ||
                 old_cursor != tab->listbox.cursor)
            rg_gui_play_sound(RG_MENU_SOUND_MOVE);

        if (joystick & (RG_KEY_MENU|RG_KEY_OPTION))
        {
            if (joystick == RG_KEY_MENU)
                rg_gui_about_menu();
            else
                rg_gui_options_menu();

            gui_update_theme();
            gui_save_config();
            rg_settings_commit();
            redraw_pending = true;
        }

        int64_t start_time = rg_system_timer();

        if (!tab->enabled && !change_tab)
        {
            change_tab = 1;
        }

        if (change_tab || gui.browse != browse_last)
        {
            if (change_tab)
            {
                gui_event(TAB_LEAVE, tab);
                tab = gui_set_current_tab(gui.selected_tab + change_tab);
                for (int tabs = gui.tabs_count; !tab->enabled && --tabs > 0;)
                    tab = gui_set_current_tab(gui.selected_tab + change_tab);
                change_tab = 0;
            }

            if (gui.browse)
            {
                if (!tab->initialized)
                {
                    gui_redraw();
                    gui_init_tab(tab);
                }
                gui_event(TAB_ENTER, tab);
            }

            browse_last = gui.browse;
            redraw_pending = true;
        }

        if (gui.browse)
        {
            if (joystick == RG_KEY_SELECT) {
                change_tab = -1;
            }
            else if (joystick == RG_KEY_START) {
                change_tab = 1;
            }
            else if (joystick == RG_KEY_UP) {
                gui_scroll_list(tab, SCROLL_LINE, -1);
                redraw_pending = true;
            }
            else if (joystick == RG_KEY_DOWN) {
                gui_scroll_list(tab, SCROLL_LINE, 1);
                redraw_pending = true;
            }
            else if (joystick == RG_KEY_LEFT) {
                gui_scroll_list(tab, repeats ? SCROLL_INITIAL : SCROLL_PAGE, -1);
                redraw_pending = true;
            }
            else if (joystick == RG_KEY_RIGHT) {
                gui_scroll_list(tab, repeats ? SCROLL_INITIAL : SCROLL_PAGE, 1);
                redraw_pending = true;
            }
            else if (joystick == RG_KEY_A) {
                gui_event(TAB_ACTION, tab);
                redraw_pending = true;
            }
            else if (joystick == RG_KEY_B) {
                if (tab->navpath)
                    gui_event(TAB_BACK, tab);
                else
                    gui.browse = false;
                redraw_pending = true;
            }
        }
        else
        {
            if (joystick & (RG_KEY_UP|RG_KEY_LEFT|RG_KEY_SELECT)) {
                change_tab = -1;
            }
            else if (joystick & (RG_KEY_DOWN|RG_KEY_RIGHT|RG_KEY_START)) {
                change_tab = 1;
            }
            else if (joystick == RG_KEY_A) {
                gui.browse = true;
            }
        }

        if (redraw_pending)
        {
            redraw_pending = false;
            gui_redraw();
        }

        rg_system_tick(rg_system_timer() - start_time);

        if ((gui.joystick|joystick) & RG_KEY_ANY)
        {
            gui.idle_counter = 0;
            next_idle_event = rg_system_timer() + 100000;
        }
        else if (rg_system_timer() >= next_idle_event)
        {
            gui.idle_counter++;
            gui.joystick = 0;
            prev_joystick = 0;
            gui_event(TAB_IDLE, tab);
            // Cover lookup and CRC calculation poll the pad to abort early.
            // Deliver even a short tap to the next loop as a new press.
            interrupted_by = gui.joystick;
            gui.joystick = 0;
            next_idle_event = rg_system_timer() + 100000;
            // Once a second for the clock and status text, but on every idle tick (100ms) while
            // something on screen is actually moving - that is what makes a long game name scroll
            // instead of stepping once per second.
            if (gui.idle_counter % 10 == 1 || gui_has_animation())
                redraw_pending = true;
        }
        if (!change_tab && !redraw_pending && browse_last == gui.browse)
            rg_task_delay(10);
    }
}

static void try_migrate(void)
{
    // A handful of retro-go versions used the weird /odroid/*.txt to store books. Let's move them!
    if (rg_settings_get_number(NS_GLOBAL, "Migration", 0) < 1290)
    {
    #ifdef RG_TARGET_ODROID_GO
        rg_storage_mkdir(RG_BASE_PATH_CONFIG);
        rename(RG_STORAGE_ROOT "/odroid/favorite.txt", RG_BASE_PATH_CONFIG "/favorite.txt");
        rename(RG_STORAGE_ROOT "/odroid/recent.txt", RG_BASE_PATH_CONFIG "/recent.txt");
    #endif
        rg_settings_set_number(NS_GLOBAL, "Migration", 1290);
        rg_settings_commit();
    }

    // Some of our save formats have diverged and cause issue when they're shared with Go-Play
    if (rg_settings_get_number(NS_GLOBAL, "Migration", 0) < 1390)
    {
    #ifdef RG_TARGET_ODROID_GO
        if (rg_storage_exists(RG_STORAGE_ROOT "/odroid/data"))
            rg_gui_alert("Save path changed in 1.32",
                "Save format is no longer fully compatible with Go-Play and can cause corruption.\n\n"
                "Please copy the contents of:\n /odroid/data\nto\n /retro-go/saves.");
    #endif
        rg_settings_set_number(NS_GLOBAL, "Migration", 1390);
        rg_settings_commit();
    }

    if (rg_settings_get_number(NS_GLOBAL, "Migration", 0) < 1440)
    {
        // Bit order and default value of the indicators has changed in 1.44, reset it
        rg_settings_set_number(NS_GLOBAL, "Indicators", (1 << RG_INDICATOR_POWER_LOW));
        rg_settings_set_number(NS_GLOBAL, "Migration", 1440);
        rg_settings_commit();
    }
}

void event_handler(int event, void *arg)
{
    if (event == RG_EVENT_SHUTDOWN)
    {
#ifdef RG_ENABLE_NETWORKING
        webui_stop();
#endif
        media_suspend_for_app();
        return;
    }
    // The media player owns the whole screen while it is up, and it repaints itself. Letting
    // the launcher draw here (a screen-timeout wake, for instance) would paint the carousel
    // over the player.
    if (event == RG_EVENT_REDRAW && !media_is_foreground())
        gui_redraw();

    // Caches the core knows nothing about: the media library index, and the rom lists we are
    // holding in RAM (their files have just been deleted underneath us).
    if (event == RG_EVENT_CLEAR_CACHE)
    {
        media_clear_cache();
        gui_invalidate();
        applications_forget_lists();
    }
}

static void options_handler(rg_gui_option_t *dest)
{
    const rg_gui_option_t options[] = {
        {0, _("Color theme"),  "-", RG_DIALOG_FLAG_NORMAL, &color_theme_cb},
        {0, _("Preview"),      "-", RG_DIALOG_FLAG_NORMAL, &show_preview_cb},
        {0, _("List scrolling"), "-", RG_DIALOG_FLAG_NORMAL, &scroll_mode_cb},
        {0, _("Start screen"), "-", RG_DIALOG_FLAG_NORMAL, &start_screen_cb},
        {0, _("Boot animation"), "-", RG_DIALOG_FLAG_NORMAL, &boot_animation_cb},
        {0, _("Screen dim"),   "-", RG_DIALOG_FLAG_NORMAL, &screen_dim_timeout_cb},
        {0, _("Screen off"),   "-", RG_DIALOG_FLAG_NORMAL, &screen_off_timeout_cb},
        {0, _("Hide tabs"),    "-", RG_DIALOG_FLAG_NORMAL, &toggle_tabs_cb},
        #ifdef RG_ENABLE_NETWORKING
        {0, _("Web manager"),  "-", RG_DIALOG_FLAG_NORMAL, &webui_switch_cb},
        #endif
        {0, _("Startup app"),  "-", RG_DIALOG_FLAG_NORMAL, &startup_app_cb},
        RG_DIALOG_END,
    };
    memcpy(dest, options, sizeof(options));
}

static void about_handler(rg_gui_option_t *dest)
{
    *dest++ = (rg_gui_option_t){0, _("Scan Game List"), NULL, RG_DIALOG_FLAG_NORMAL, &scan_games_cb};
    *dest++ = (rg_gui_option_t){0, _("Build CRC cache"), NULL, RG_DIALOG_FLAG_NORMAL, &prebuild_cache_cb};
    *dest++ = (rg_gui_option_t){0, _("Reboot"), NULL, RG_DIALOG_FLAG_NORMAL, &reboot_cb};
    #if defined(RG_ENABLE_NETWORKING) && RG_UPDATER_ENABLE
    *dest++ = (rg_gui_option_t){0, _("Check for updates"), NULL, RG_DIALOG_FLAG_NORMAL, &updater_cb};
    #endif
    *dest++ = (rg_gui_option_t)RG_DIALOG_END;
}

#if RG_P4_SELFTEST
#include "../../tools/tests/p4_hardware_selftest.h"
#endif

static void launcher_main(void)
{
    const rg_handlers_t handlers = {
        .event = &event_handler,
        .options = &options_handler,
        .about = &about_handler,
        #if CONFIG_IDF_TARGET_ESP32S3 || CONFIG_IDF_TARGET_ESP32P4
        .storageManager = &sdcard_manager_show_dialog,
        #endif
    };

    app = rg_system_init(32000, &handlers, NULL);
    app->configNs = "launcher";
    app->isLauncher = true;

#if RG_P4_SELFTEST
    p4_hardware_selftest();
#endif

    if (!rg_storage_ready())
    {
        rg_display_clear(C_SKY_BLUE);
        rg_gui_alert(_("SD Card Error"), _("Storage mount failed.\nMake sure the card is FAT32."));
    }
    else
    {
        rg_storage_mkdir(RG_BASE_PATH_CACHE);
        rg_storage_mkdir(RG_BASE_PATH_CONFIG);
        try_migrate();
    }

    // After the storage check so the animation can report the card state, and before anything that
    // touches the SD card: the scan below is the slow part of boot, and this is the only moment
    // where showing something on screen costs nothing.
    splash_show(app->isColdBoot);

#ifdef ESP_PLATFORM
    // The launcher makes a lot of small allocations and it sometimes fills internal RAM, causing the SD Card driver to
    // stop working. Lowering CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL and manually using rg_alloc to do internal allocs when
    // needed is a better solution, but that would have to be done for every app. This is a good workaround for now.
    heap_caps_malloc_extmem_enable(1024);
#endif

    retro_loop();
}

#if defined(ESP_PLATFORM) && RG_MEDIA_DUAL_CORE && !CONFIG_FREERTOS_UNICORE
static void launcher_task(void *arg)
{
    (void)arg;
    launcher_main();
    vTaskDelete(NULL);
}
#endif

void app_main(void)
{
#if defined(ESP_PLATFORM) && RG_MEDIA_DUAL_CORE && !CONFIG_FREERTOS_UNICORE
    // IDF's app_main is pinned by sdkconfig, independently of our task affinities.
    // Run initialization here too: peripheral interrupts inherit the installing core.
    BaseType_t result = xTaskCreatePinnedToCore(launcher_task, "launcher",
        CONFIG_ESP_MAIN_TASK_STACK_SIZE, NULL, ESP_TASK_MAIN_PRIO, NULL,
        RG_TASK_AFFINITY_MAIN);
    RG_ASSERT(result == pdPASS, "Unable to create launcher task");
#else
    launcher_main();
#endif
}
