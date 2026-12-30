#include <rg_system.h>
#include <string.h>
#include <stdlib.h>
#include <ctype.h>

#include "applications.h"
#include "gui.h"

/* Width reserved to the right of the list for the scrollbar, and how far a row's text sits from
 * the edge of its selection pill (past the accent bar). */
#define SCROLLBAR_GUTTER    (6)
#define ROW_TEXT_INSET      (8)

retro_gui_t gui;

static int max_visible_lines(const tab_t *tab, int *_line_height);

#define SETTING_SELECTED_TAB    "SelectedTab"
#define SETTING_START_SCREEN    "StartScreen"
#define SETTING_STARTUP_MODE    "StartupMode"
#define SETTING_LANGUAGE        "Language"
#define SETTING_COLOR_THEME     "ColorTheme"
#define SETTING_SHOW_PREVIEW    "ShowPreview"
#define SETTING_SCROLL_MODE     "ScrollMode"
#define SETTING_SCREEN_DIM      "ScreenDimTimeout"
#define SETTING_SCREEN_OFF      "ScreenOffTimeout"
#define SETTING_HIDE_TAB(name)  strcat((char[99]){"HideTab."}, (name))

static int option_index(const char *key, int count, int fallback)
{
    double value = rg_settings_get_number(NS_APP, key, fallback);
    return value >= 0 && value < count ? (int)value : fallback;
}

void gui_init(bool cold_boot)
{
    gui = (retro_gui_t){
        .selected_tab = rg_settings_get_number(NS_APP, SETTING_SELECTED_TAB, 0),
        .startup_mode = option_index(SETTING_STARTUP_MODE, 2, 0),
        .language     = rg_settings_get_number(NS_APP, SETTING_LANGUAGE, 0),
        .color_theme  = option_index(SETTING_COLOR_THEME, RG_COUNT(gui.themes), 0),
        .start_screen = option_index(SETTING_START_SCREEN, START_SCREEN_COUNT, START_SCREEN_AUTO),
        .show_preview = option_index(SETTING_SHOW_PREVIEW, PREVIEW_MODE_COUNT, PREVIEW_MODE_SAVE_COVER),
        .scroll_mode  = option_index(SETTING_SCROLL_MODE, SCROLL_MODE_COUNT, SCROLL_MODE_CENTER),
        .screen_dim_timeout = rg_settings_get_number(NS_APP, SETTING_SCREEN_DIM, 30),
        .screen_off_timeout = rg_settings_get_number(NS_APP, SETTING_SCREEN_OFF, 10),
        .width        = rg_display_get_width(),
        .height       = rg_display_get_height(),
    };
    // Auto: Show carousel on cold boot, browser on warm boot (after cleanly exiting an emulator)
    gui.browse = gui.start_screen == START_SCREEN_BROWSER || (gui.start_screen == START_SCREEN_AUTO && !cold_boot);
    gui.theme = &gui.themes[gui.color_theme % RG_COUNT(gui.themes)];
    gui.http_lock = false;
    gui.low_memory_mode = rg_system_get_app()->lowMemoryMode;
    gui.surface = rg_surface_create(gui.width, gui.height, RG_PIXEL_565_LE, MEM_SLOW);
    gui_update_theme();
}

void gui_event(gui_event_t event, tab_t *tab)
{
    if (tab && tab->event_handler)
        (*tab->event_handler)(event, tab);
}

tab_t *gui_add_tab(const char *name, const char *desc, void *arg, void *event_handler)
{
    RG_ASSERT_ARG(name && desc && gui.tabs_count < RG_COUNT(gui.tabs));

    tab_t *tab = calloc(1, sizeof(tab_t));
    RG_ASSERT(tab, "Tab allocation failed");

    snprintf(tab->name, sizeof(tab->name), "%s", name);
    snprintf(tab->desc, sizeof(tab->desc), "%s", desc);


    tab->event_handler = event_handler;
    tab->initialized = false;
    tab->enabled = !rg_settings_get_number(NS_APP, SETTING_HIDE_TAB(name), 0);
    tab->arg = arg;
    tab->listbox = (listbox_t){
        .length = 0,
        .cursor = 0,
        .sort_mode = SORT_TEXT_ASC,
    };

    gui.tabs[gui.tabs_count++] = tab;

    RG_LOGI("Tab '%s' added at index %d\n", tab->name, gui.tabs_count - 1);

    return tab;
}

void gui_init_tab(tab_t *tab)
{
    if (!tab || tab->initialized)
        return;

    tab->initialized = true;

    gui_event(TAB_INIT, tab);
    gui_scroll_list(tab, SCROLL_SET, tab->listbox.cursor);
}

void gui_deinit_tab(tab_t *tab)
{
    if (!tab || !tab->initialized)
        return;

    gui_event(TAB_DEINIT, tab);
    gui_set_preview(tab, NULL);
    gui_resize_list(tab, 0);
    tab->navpath = NULL;

    tab->initialized = false;
}

tab_t *gui_get_tab(int index)
{
    return (index >= 0 && index < gui.tabs_count) ? gui.tabs[index] : NULL;
}

void gui_invalidate(void)
{
    for (size_t i = 0; i < gui.tabs_count; ++i)
        gui_deinit_tab(gui.tabs[i]);
    // Kick the user out of the tab and only re-init upon manual re-entry
    gui.browse = false;
}

rg_image_t *gui_get_image(const char *type, const char *subtype)
{
    char name[64];

    if (gui.low_memory_mode)
        return NULL;

    if (subtype && *subtype)
        snprintf(name, sizeof(name), "%s_%s.png", type, subtype);
    else
        snprintf(name, sizeof(name), "%s.png", type);

    // Try to get image from theme
    rg_image_t *img = rg_gui_get_theme_image(name);
    if (img)
        return img;

    // Default artwork lives on SD as well. Missing media falls back to the
    // existing text header and procedural background, including with no card.
    const char *theme = rg_gui_get_theme_name();
    if (theme && strcmp(theme, "default") == 0)
        return NULL; // The selected-theme lookup already tried this file.
    char path[RG_PATH_MAX];
    snprintf(path, sizeof(path), RG_BASE_PATH_THEMES "/default/%s", name);
    return rg_surface_load_image_file(path, 0);
}

tab_t *gui_get_current_tab(void)
{
    tab_t *tab = gui_get_tab(gui.selected_tab);
    if (!tab)
        RG_LOGE("current tab is NULL!");
    return tab;
}

tab_t *gui_set_current_tab(int index)
{
    tab_t *prev_tab = gui_get_tab(gui.selected_tab);
    tab_t *curr_tab;

    index %= (int)gui.tabs_count;

    if (index < 0)
        index += gui.tabs_count;

    gui.selected_tab = index;

    curr_tab = gui_get_tab(gui.selected_tab);

    if (prev_tab && prev_tab != curr_tab)
    {
        // Keep only the active full-screen background in PSRAM.
        rg_surface_free(prev_tab->background), prev_tab->background = NULL;
        prev_tab->background_checked = false;
    }

    return curr_tab;
}

void gui_set_status(tab_t *tab, const char *left, const char *right)
{
    if (!tab)
        tab = gui_get_current_tab();
    if (tab && left)
        snprintf(tab->status[1].left, sizeof(tab->status[1].left), "%s", left);
    if (tab && right)
        snprintf(tab->status[1].right, sizeof(tab->status[1].right), "%s", right);
}

void gui_update_theme(void)
{
    // Load our four color schemes from gui theme
    gui.themes[0].background = rg_gui_get_theme_color("launcher_1", "background", C_RGB(14, 15, 20));
    gui.themes[0].foreground = rg_gui_get_theme_color("launcher_1", "foreground", C_RGB(242, 245, 250));
    gui.themes[0].list.standard_bg = rg_gui_get_theme_color("launcher_1", "list_standard_bg", C_TRANSPARENT);
    gui.themes[0].list.standard_fg = rg_gui_get_theme_color("launcher_1", "list_standard_fg", C_RGB(172, 178, 194));
    gui.themes[0].list.selected_bg = rg_gui_get_theme_color("launcher_1", "list_selected_bg", C_TRANSPARENT);
    gui.themes[0].list.selected_fg = rg_gui_get_theme_color("launcher_1", "list_selected_fg", C_RGB(255, 255, 255));

    gui.themes[1].background = rg_gui_get_theme_color("launcher_2", "background", C_RGB(10, 18, 14));
    gui.themes[1].foreground = rg_gui_get_theme_color("launcher_2", "foreground", C_RGB(236, 250, 240));
    gui.themes[1].list.standard_bg = rg_gui_get_theme_color("launcher_2", "list_standard_bg", C_TRANSPARENT);
    gui.themes[1].list.standard_fg = rg_gui_get_theme_color("launcher_2", "list_standard_fg", C_RGB(150, 176, 158));
    gui.themes[1].list.selected_bg = rg_gui_get_theme_color("launcher_2", "list_selected_bg", C_TRANSPARENT);
    gui.themes[1].list.selected_fg = rg_gui_get_theme_color("launcher_2", "list_selected_fg", C_RGB(120, 240, 150));

    gui.themes[2].background = rg_gui_get_theme_color("launcher_3", "background", C_BLACK);
    gui.themes[2].foreground = rg_gui_get_theme_color("launcher_3", "foreground", C_SNOW);
    gui.themes[2].list.standard_bg = rg_gui_get_theme_color("launcher_3", "list_standard_bg", C_TRANSPARENT);
    gui.themes[2].list.standard_fg = rg_gui_get_theme_color("launcher_3", "list_standard_fg", C_GRAY);
    gui.themes[2].list.selected_bg = rg_gui_get_theme_color("launcher_3", "list_selected_bg", C_WHITE);
    gui.themes[2].list.selected_fg = rg_gui_get_theme_color("launcher_3", "list_selected_fg", C_BLACK);

    gui.themes[3].background = rg_gui_get_theme_color("launcher_4", "background", C_BLACK);
    gui.themes[3].foreground = rg_gui_get_theme_color("launcher_4", "foreground", C_SNOW);
    gui.themes[3].list.standard_bg = rg_gui_get_theme_color("launcher_4", "list_standard_bg", C_TRANSPARENT);
    gui.themes[3].list.standard_fg = rg_gui_get_theme_color("launcher_4", "list_standard_fg", C_RGB(190, 196, 210));
    gui.themes[3].list.selected_bg = rg_gui_get_theme_color("launcher_4", "list_selected_bg", C_WHITE);
    gui.themes[3].list.selected_fg = rg_gui_get_theme_color("launcher_4", "list_selected_fg", C_BLACK);

    // Flush our image cache to make sure the new images are loaded next time
    for (size_t i = 0; i < gui.tabs_count; ++i)
    {
        tab_t *tab = gui.tabs[i];
        rg_surface_free(tab->background), tab->background = NULL;
        rg_surface_free(tab->banner), tab->banner = NULL;
        rg_surface_free(tab->logo), tab->logo = NULL;
        tab->background_checked = tab->banner_checked = tab->logo_checked = false;
    }
}

void gui_save_config(void)
{
    rg_settings_set_number(NS_APP, SETTING_SELECTED_TAB, gui.selected_tab);
    rg_settings_set_number(NS_APP, SETTING_START_SCREEN, gui.start_screen);
    rg_settings_set_number(NS_APP, SETTING_SHOW_PREVIEW, gui.show_preview);
    rg_settings_set_number(NS_APP, SETTING_SCROLL_MODE, gui.scroll_mode);
    rg_settings_set_number(NS_APP, SETTING_SCREEN_DIM, gui.screen_dim_timeout);
    rg_settings_set_number(NS_APP, SETTING_SCREEN_OFF, gui.screen_off_timeout);
    rg_settings_set_number(NS_APP, SETTING_COLOR_THEME, gui.color_theme);
    rg_settings_set_number(NS_APP, SETTING_STARTUP_MODE, gui.startup_mode);
    for (int i = 0; i < gui.tabs_count; i++)
        rg_settings_set_number(NS_APP, SETTING_HIDE_TAB(gui.tabs[i]->name), !gui.tabs[i]->enabled);
    rg_settings_commit();
}

listbox_item_t *gui_get_selected_item(tab_t *tab)
{
    if (tab && gui.browse)
    {
        listbox_t *list = &tab->listbox;
        if (list->cursor >= 0 && list->cursor < list->length)
            return &list->items[list->cursor];
    }
    return NULL;
}

static int list_comp_text_asc(const listbox_item_t *a, const listbox_item_t *b)
{
    return a->group == b->group ? strcasecmp(a->text, b->text) : ((int)a->group - b->group);
}

static int list_comp_text_desc(const listbox_item_t *a, const listbox_item_t *b)
{
    return a->group == b->group ? strcasecmp(b->text, a->text) : ((int)a->group - b->group);
}

static int list_comp_id_asc(const listbox_item_t *a, const listbox_item_t *b)
{
    return a->group == b->group ? ((int)a->order - b->order) : ((int)a->group - b->group);
}

static int list_comp_id_desc(const listbox_item_t *a, const listbox_item_t *b)
{
    return a->group == b->group ? ((int)b->order - a->order) : ((int)a->group - b->group);
}

void gui_sort_list(tab_t *tab)
{
    void *comp[] = {&list_comp_id_asc, &list_comp_id_desc, &list_comp_text_asc, &list_comp_text_desc};
    size_t sort_mode = tab->listbox.sort_mode - 1;

    if (!tab->listbox.length || sort_mode > RG_COUNT(comp) - 1)
        return;

    qsort((void*)tab->listbox.items, tab->listbox.length, sizeof(listbox_item_t), comp[sort_mode]);
}

bool gui_resize_list(tab_t *tab, int new_size)
{
    listbox_t *list = &tab->listbox;
    if (new_size == list->length)
        return true;

    if (new_size <= 0)
    {
        free(list->items);
        list->items = NULL;
        list->capacity = 0;
        list->length = list->cursor = 0;
        return new_size == 0;
    }

    if (new_size > list->capacity || list->capacity - new_size >= 20)
    {
        listbox_item_t *items = (size_t)new_size <= SIZE_MAX / sizeof(*items)
            ? realloc(list->items, new_size * sizeof(*items)) : NULL;
        if (!items && new_size > list->capacity)
        {
            // Old rows might reference a discarded scan or a repacked book.
            gui_resize_list(tab, 0);
            snprintf(tab->empty_hint, sizeof(tab->empty_hint), "%s", _("Not enough memory"));
            gui_set_preview(tab, NULL);
            return false;
        }
        if (items)
        {
            list->items = items;
            list->capacity = new_size;
        }
    }
    if (new_size > list->length)
        memset(list->items + list->length, 0, (new_size - list->length) * sizeof(*list->items));
    list->length = new_size;
    if (list->cursor >= new_size)
        list->cursor = new_size - 1;
    return true;
}

static int item_initial(const listbox_item_t *row)
{
    const char *p = row->text;
    if (row->group == 1 && *p == '[')
        ++p;
    int first = rg_utf8_decode(&p);
    return first >= 0 && first < 128 ? toupper(first) : first;
}

static int jump_initial(const listbox_t *list, int index, int direction)
{
    int initial = item_initial(&list->items[index]);
    int group = list->items[index].group;
    while (index + direction >= 0 && index + direction < list->length)
    {
        index += direction;
        const listbox_item_t *row = &list->items[index];
        if (row->group != group || item_initial(row) != initial)
            break;
    }
    if (direction < 0)
    {
        initial = item_initial(&list->items[index]);
        group = list->items[index].group;
        while (index && list->items[index - 1].group == group &&
               item_initial(&list->items[index - 1]) == initial)
            --index;
    }
    return index;
}

static void reset_marquee(void);

void gui_scroll_list(tab_t *tab, scroll_whence_t mode, int arg)
{
    listbox_t *list = &tab->listbox;
    int list_length = list->length;
    int old_cursor = list->cursor;
    int new_cursor = RG_MAX(RG_MIN(old_cursor, list_length - 1), 0);

    if (list_length == 0)
    {
        // new_cursor = -1;
        new_cursor = 0;
    }
    else if (mode == SCROLL_SET)
    {
        new_cursor = arg;
    }
    else if (mode == SCROLL_LINE)
    {
        new_cursor += arg;
        // In line mode we wrap around
        if (new_cursor > list_length - 1)
            new_cursor = 0;
        else if (new_cursor < 0)
            new_cursor = list_length - 1;
    }
    else if (mode == SCROLL_INITIAL && list->sort_mode == SORT_TEXT_ASC && arg)
    {
        new_cursor = jump_initial(list, new_cursor, arg > 0 ? 1 : -1);
    }
    else if (mode == SCROLL_PAGE || mode == SCROLL_INITIAL)
    {
        new_cursor += arg * max_visible_lines(tab, NULL);
        // In page mode we stop at the edges
        if (new_cursor > list_length - 1)
            new_cursor = list_length - 1;
        else if (new_cursor < 0)
            new_cursor = 0;
    }

    if (new_cursor < 0 || new_cursor >= list_length)
        new_cursor = 0;
    if (new_cursor != old_cursor || mode == SCROLL_SET)
    {
        reset_marquee();
        list->cursor = new_cursor;
        gui_event(TAB_SCROLL, tab);
    }
}

/* -------------------------------------------------------------------------------------- */
/* Layout                                                                                   */
/* -------------------------------------------------------------------------------------- */

/**
 * Every screen is measured from the font and the panel size rather than from constants, because
 * the supported targets run from 240x240 to 480x320 and a layout tuned for 320x240 either wastes
 * half of the big panels or overflows the small ones.
 */
static layout_t gui_layout(const tab_t *tab)
{
    layout_t l = {0};

    l.width = gui.width;
    l.height = gui.height;
    l.pad = RG_MAX(l.width / 64, 3);
    l.line_h = rg_gui_get_font_height() + 2;
    l.row_h = l.line_h + (l.height >= 300 ? 5 : 3);
    l.header_h = RG_MAX(l.line_h * 3 + l.pad * 2, 40);
    l.footer_h = l.line_h + l.pad * 2;
    l.content_y = l.header_h + l.pad;
    l.content_h = l.height - l.content_y - l.footer_h - l.pad;

    // The preview gets its own column instead of floating over the list: covers used to sit on
    // top of the game names, which is exactly where the eye is while scrolling.
    l.has_preview = tab && tab->supports_preview && tab->listbox.length &&
                    !gui.low_memory_mode && gui.show_preview != PREVIEW_MODE_NONE;
    l.preview_w = l.has_preview ? (l.width * (l.width < 300 ? 34 : 40)) / 100 : 0;
    l.preview_x = l.width - l.pad - l.preview_w;
    l.preview_y = l.content_y;
    l.preview_h = l.content_h;

    l.list_x = l.pad;
    l.list_y = l.content_y;
    l.list_w = l.width - l.pad * 2 - SCROLLBAR_GUTTER - (l.has_preview ? l.preview_w + l.pad : 0);
    l.list_h = l.content_h;

    if (tab && tab->navpath)
    {
        l.list_y += l.line_h + 2;
        l.list_h -= l.line_h + 2;
    }

    l.list_rows = RG_MAX(l.list_h / l.row_h, 1);
    l.list_h = l.list_rows * l.row_h; // Trim the remainder so rows fill the area exactly

    return l;
}

static int max_visible_lines(const tab_t *tab, int *_line_height)
{
    layout_t l = gui_layout(tab);
    if (_line_height)
        *_line_height = l.row_h;
    return l.list_rows;
}

/* Scale an image down to fit a box, once, replacing it. Resampling on every redraw was costing
 * more than the whole rest of the frame for a cover-sized image. */
static rg_image_t *fit_image(rg_image_t *img, int max_width, int max_height)
{
    if (!img || max_width < 1 || max_height < 1)
        return img;
    if (img->width <= max_width && img->height <= max_height)
        return img;

    float scale = RG_MIN((float)max_width / img->width, (float)max_height / img->height);
    rg_image_t *scaled = rg_surface_resize(img, RG_MAX((int)(img->width * scale), 1),
                                           RG_MAX((int)(img->height * scale), 1));
    if (!scaled)
    {
        rg_surface_free(img);
        return NULL;
    }

    rg_surface_free(img);
    return scaled;
}

/* A top-down or bottom-up darkening ramp. Theme backgrounds are photos and artwork, and text on
 * top of them is only readable if we put something between the two. */
static void draw_scrim(int y, int height, int alpha_top, int alpha_bottom)
{
    if (height < 1)
        return;

    for (int i = 0; i < height; ++i)
    {
        int alpha = alpha_top + ((alpha_bottom - alpha_top) * i) / RG_MAX(height - 1, 1);
        rg_gui_fill_blend(0, y + i, gui.width, 1, C_BLACK, alpha);
    }
}

// Compute UTF-8 boundaries once per selection. Use binary search for the
// first suffix that fits instead of measuring every suffix on every frame.
static struct {
    char text[sizeof(((listbox_item_t *)0)->text)];
    uint8_t offsets[sizeof(((listbox_item_t *)0)->text)];
    int width, steps, last_step;
    int64_t started;
} marquee;

static void reset_marquee(void)
{
    marquee.width = 0;
    marquee.steps = 0;
}

static int marquee_step(void)
{
    const int hold = 1000, travel = marquee.steps * 130;
    int elapsed = (int)(((rg_system_timer() - marquee.started) / 1000) % (2 * (hold + travel)));
    if (elapsed < hold)
        return 0;
    if (elapsed < hold + travel)
        return (elapsed - hold) / 130;
    if (elapsed < 2 * hold + travel)
        return marquee.steps;
    return marquee.steps - (elapsed - 2 * hold - travel) / 130;
}

static const char *marquee_text(const char *text, int width)
{
    if (marquee.width != width || strcmp(marquee.text, text))
    {
        snprintf(marquee.text, sizeof(marquee.text), "%s", text);
        marquee.width = width;
        marquee.started = rg_system_timer();
        marquee.steps = 0;
        if (TEXT_RECT(text, 0).width > width)
        {
            int lo = 0, hi = 0;
            for (const char *p = text; *p && hi + 1 < (int)RG_COUNT(marquee.offsets);)
            {
                rg_utf8_decode(&p);
                marquee.offsets[++hi] = p - text;
            }
            while (lo + 1 < hi)
            {
                int mid = (lo + hi) / 2;
                if (TEXT_RECT(text + marquee.offsets[mid], 0).width > width)
                    lo = mid;
                else
                    hi = mid;
            }
            marquee.steps = hi;
        }
    }
    marquee.last_step = marquee_step();
    return text + marquee.offsets[marquee.last_step];
}

bool gui_has_animation(void)
{
    return gui.browse && marquee.steps && marquee_step() != marquee.last_step;
}

/* -------------------------------------------------------------------------------------- */
/* Drawing                                                                                  */
/* -------------------------------------------------------------------------------------- */

static rg_gui_pointer_t pointer;

void gui_redraw(void)
{
    rg_display_sync(true);
    rg_gui_set_surface(gui.surface);

    tab_t *tab = gui_get_current_tab();
    if (!tab)
    {
        RG_LOGW("No tab to redraw...");
    }
    else if (gui.browse)
    {
        gui_draw_background(tab, 3);
        gui_draw_header(tab, 0);
        gui_draw_status(tab);
        gui_draw_list(tab);
        gui_draw_preview(tab);
        gui_draw_footer(tab);
    }
    else
    {
        layout_t l = gui_layout(tab);
        gui_draw_background(tab, 0);
        // Scrims top and bottom: the artwork is full brightness on this screen, and the status
        // icons and hint line have to stay readable over whatever the theme puts behind them.
        draw_scrim(0, l.header_h, 160, 0);
        draw_scrim(l.height - l.footer_h * 2, l.footer_h * 2, 0, 175);
        gui_draw_header(tab, 0);
        gui_draw_tab_indicator();
        rg_gui_draw_icons();
    }

    rg_gui_draw_pointer(&pointer);
    rg_gui_set_surface(NULL);
    rg_display_submit(gui.surface, 0);
}

void gui_draw_background(tab_t *tab, int shade)
{
    // We can't losslessly change shade, must reload!
    if (tab->background && tab->background_shade > 0 && tab->background_shade != shade)
    {
        rg_surface_free(tab->background);
        tab->background = NULL;
        tab->background_checked = false;
    }

    if (!tab->background_checked)
    {
        tab->background_checked = true;
        tab->background = gui_get_image("background", tab->name); // Try background_<tabname>.png
        if (!tab->background)
            tab->background = gui_get_image("background", NULL); // Fallback to a background.png
        tab->background_shade = 0;
        if (tab->background && (tab->background->width != gui.width || tab->background->height != gui.height))
        {
            rg_image_t *temp = rg_surface_resize(tab->background, gui.width, gui.height);
            if (temp)
            {
                rg_surface_free(tab->background);
                tab->background = temp;
            }
        }
    }

    if (tab->background && tab->background_shade != shade && shade > 0)
    {
        rg_image_t *img = tab->background;
        for (int y = 0; y < img->height; ++y)
        {
            uint16_t *line = img->data + y * img->stride;
            for (int x = 0; x < img->width; ++x)
            {
                int pixel = line[x];
                int r = ((pixel >> 11) & 0x1F) / shade;
                int g = ((pixel >> 5) & 0x3F) / shade;
                int b = ((pixel) & 0x1F) / shade;
                line[x] = ((r & 0x1F) << 11) | ((g & 0x3F) << 5) | ((b & 0x1F) << 0);
            }
        }
        tab->background_shade = shade;
    }

    if (tab->background)
        rg_gui_draw_image(0, 0, gui.width, gui.height, false, tab->background);
    else
        rg_gui_draw_rect(0, 0, gui.width, gui.height, 0, 0, gui.theme->background);

    // Without a theme image the flat background is very plain, so put a soft accent glow in the
    // corner. It costs one gradient and gives the default look some depth.
    if (!tab->background)
    {
        const rg_gui_palette_t *pal = rg_gui_get_palette();
        rg_gui_draw_gradient(0, 0, gui.width, gui.height / 2, rg_gui_blend_color(gui.theme->background, pal->accent, 40),
                             gui.theme->background, false, 255);
    }
}

/**
 * The header: system logo, name, and (in the browser) the item counter and status text.
 *
 * In the carousel it is a centered card with the tab's banner artwork, because that screen is
 * about picking a system and the artwork is the whole point. In the browser it is a slim band, so
 * the list gets the space instead.
 */
static void draw_title(int x, int y, int width, int height, const char *title)
{
    const int scale = RG_TEXT_BIGGER | RG_TEXT_WIDE;
    rg_rect_t big = rg_gui_draw_text(0, 0, 0, title, 0, 0, scale | RG_TEXT_DUMMY_DRAW);
    bool fits = big.width < width && big.height <= height;
    int text_h = fits ? big.height : rg_gui_get_font_height() + 2;
    rg_gui_draw_text(x, y + (height - text_h) / 2, width, title, gui.theme->foreground,
                     C_TRANSPARENT, RG_TEXT_ALIGN_LEFT | (fits ? scale : 0));
}

void gui_draw_header(tab_t *tab, int offset)
{
    const rg_gui_palette_t *pal = rg_gui_get_palette();
    layout_t l = gui_layout(tab);
    int logo_box = l.header_h - l.pad * 2;
    int icon_box = l.header_h - l.line_h - l.pad - 2;

    if (!tab->logo_checked)
    {
        tab->logo_checked = true;
        tab->logo = fit_image(gui_get_image("logo", tab->name), icon_box, icon_box);
    }

    if (gui.browse)
    {
        rg_gui_fill_blend(0, 0, l.width, l.header_h, pal->background, 185);
        rg_gui_fill_blend(0, l.header_h - 1, l.width, 1, pal->divider, 220);
        int y = l.line_h + l.pad;
        int h = l.header_h - y - 2;
        int x = l.pad;
        if (tab->logo)
        {
            rg_gui_draw_image(x, y + (h - tab->logo->height) / 2, 0, 0, false, tab->logo);
            x += tab->logo->width + l.pad;
        }
        draw_title(x, y, l.width - x - l.pad, h, tab->desc);
        return;
    }

    // Carousel: a card holding the logo and the banner, centered a little above the middle so the
    // tab indicator and the hint line below it have room to breathe.
    int card_w = l.width - l.pad * 6;
    int card_h = logo_box + l.pad * 5 + l.line_h;
    int card_x = (l.width - card_w) / 2;
    int card_y = (l.height - card_h) / 2 - l.line_h + offset;

    // Fitted to the space it will actually occupy inside the card, next to the logo
    if (!tab->banner_checked)
    {
        tab->banner_checked = true;
        tab->banner = fit_image(gui_get_image("banner", tab->name), card_w - l.pad * 6 - logo_box, l.line_h * 2 + 6);
    }

    rg_gui_draw_shadow(card_x, card_y, card_w, card_h, 8, 3);
    rg_gui_draw_panel(card_x, card_y, card_w, card_h, 8, pal->surface, pal->divider, 175);
    rg_gui_draw_panel(card_x + l.pad * 2, card_y, card_w / 5, 3, 1, pal->accent, C_NONE, 255);
    rg_gui_draw_text(0, card_y + (card_h - l.line_h) / 2, card_x, "<", pal->text, C_TRANSPARENT, RG_TEXT_ALIGN_CENTER);
    rg_gui_draw_text(l.width - card_x, card_y + (card_h - l.line_h) / 2, card_x, ">", pal->text, C_TRANSPARENT, RG_TEXT_ALIGN_CENTER);

    int content_x = card_x + l.pad * 2;
    int content_w = card_w - l.pad * 4;

    if (tab->logo)
    {
        rg_gui_draw_image(content_x, card_y + 2 * l.pad + (logo_box - tab->logo->height) / 2, 0, 0, false, tab->logo);
        content_x += tab->logo->width + l.pad * 2;
        content_w -= tab->logo->width + l.pad * 2;
    }

    if (tab->banner)
        rg_gui_draw_image(content_x, card_y + 2 * l.pad + (logo_box - tab->banner->height) / 2, 0, 0, false, tab->banner);
    else
        draw_title(content_x, card_y + 2 * l.pad, content_w, logo_box, tab->desc);

    char count[32];
    const char *status = tab->status[1].left;
    if (!*status)
    {
        snprintf(count, sizeof(count), _("%d items"), tab->listbox.length);
        status = count;
    }
    int status_y = card_y + card_h - l.pad - l.line_h;
    int w = card_w - l.pad * 4;
    rg_gui_fill_blend(card_x + l.pad * 2, status_y - l.pad, w, 1, pal->divider, 200);
    rg_gui_draw_text(card_x + l.pad * 2, status_y, w, status, pal->text, C_TRANSPARENT, RG_TEXT_ALIGN_LEFT);
}

// The icon cluster has its own line, so a long system name can use the full width below it.
void gui_draw_status(tab_t *tab)
{
    const rg_gui_palette_t *pal = rg_gui_get_palette();
    layout_t l = gui_layout(tab);
    const char *status = tab->status[1].right;
    if (!*status) status = tab->status[1].left;
    if (!*status) status = tab->navpath ? rg_basename(tab->navpath) : "RETRO-GO";
    rg_gui_draw_panel(l.pad, 3, 3, l.line_h - 2, 1, pal->accent, C_NONE, 255);
    rg_gui_draw_text(l.pad + 6, 2, l.width / 2 - l.pad - 6, status, pal->accent, C_TRANSPARENT, RG_TEXT_ALIGN_LEFT);
    rg_gui_draw_icons();
}

static int list_offset(const listbox_t *list, const layout_t *layout)
{
    int rows = layout->list_rows;
    int offset = gui.scroll_mode == SCROLL_MODE_PAGING ? list->cursor / rows * rows : list->cursor - rows / 2;
    return RG_MAX(0, RG_MIN(offset, list->length - rows));
}

bool gui_pointer_input(tab_t *tab, int *joystick)
{
    if (!rg_gui_poll_pointer(&pointer)) return false;
    layout_t layout = gui_layout(tab);
    if (pointer.pressed & 2)
        *joystick = RG_KEY_B;
    else if (pointer.wheel)
        *joystick = pointer.wheel > 0 ? RG_KEY_UP : RG_KEY_DOWN;
    else if (pointer.pan)
        *joystick = pointer.pan > 0 ? RG_KEY_RIGHT : RG_KEY_LEFT;
    else if (!gui.browse && (pointer.pressed & 1))
        *joystick = RG_KEY_A;
    else if (gui.browse && pointer.x >= layout.list_x && pointer.x < layout.list_x + layout.list_w &&
             pointer.y >= layout.list_y && pointer.y < layout.list_y + layout.list_h)
    {
        int index = list_offset(&tab->listbox, &layout) + (pointer.y - layout.list_y) / layout.row_h;
        if (index < tab->listbox.length)
        {
            if (pointer.pressed & 1)
                *joystick = RG_KEY_A;
            if (index != tab->listbox.cursor)
                gui_scroll_list(tab, SCROLL_SET, index);
        }
    }
    return true;
}

void gui_draw_list(tab_t *tab)
{
    const rg_gui_palette_t *pal = rg_gui_get_palette();
    const listbox_t *list = &tab->listbox;
    layout_t l = gui_layout(tab);
    int line_offset;

    if (tab->navpath)
    {
        // Breadcrumb chip for the folder we are inside
        int width = l.list_w;
        rg_gui_draw_panel(l.list_x, l.content_y, width, l.line_h + 2, 3, pal->surface_alt, C_NONE, 200);
        rg_gui_draw_text(l.list_x + l.pad, l.content_y + 1, width - l.pad * 2, rg_relpath(tab->navpath), pal->text, C_TRANSPARENT,
                         RG_TEXT_ALIGN_LEFT);
    }

    line_offset = list_offset(list, &l);

    if (list->length == 0)
    {
        reset_marquee();
        int y = l.list_y + l.list_h / 2 - 2 * l.line_h;
        rg_gui_draw_panel(l.pad, y - l.pad, l.width - 2 * l.pad, 4 * l.line_h + 2 * l.pad, 7,
                          pal->surface, pal->divider, 215);
        rg_gui_draw_text(l.pad * 2, y, l.width - l.pad * 4, tab->initialized ? _("No files") : _("Loading..."),
                         pal->accent, C_TRANSPARENT, RG_TEXT_ALIGN_CENTER);
        if (tab->initialized && *tab->empty_hint)
            rg_gui_draw_text(l.pad * 2, y + l.line_h + l.pad, l.width - l.pad * 4, tab->empty_hint, pal->text,
                             C_TRANSPARENT, RG_TEXT_ALIGN_CENTER | RG_TEXT_MULTILINE);
        return;
    }

    for (int i = 0; i < l.list_rows; i++)
    {
        int idx = line_offset + i;
        int y = l.list_y + i * l.row_h;
        bool selected = idx == list->cursor;
        rg_color_t fg = selected ? gui.theme->list.selected_fg : gui.theme->list.standard_fg;
        rg_color_t bg = selected ? gui.theme->list.selected_bg : gui.theme->list.standard_bg;

        if (idx < 0 || idx >= list->length)
            continue;

        if (selected)
        {
            // Selection pill with a leading accent bar. A theme that sets an opaque
            // list_selected_bg gets its own color for the pill, otherwise we tint the accent.
            rg_color_t pill = (bg == C_TRANSPARENT) ? pal->accent_dim : bg;
            int alpha = (bg == C_TRANSPARENT) ? 210 : 255;
            rg_gui_draw_panel(l.list_x, y, l.list_w, l.row_h, RG_MIN(4, l.row_h / 2), pill, C_NONE, alpha);
            rg_gui_draw_panel(l.list_x, y + 1, 3, l.row_h - 2, 1, pal->accent, C_NONE, 255);
        }
        else if (bg != C_TRANSPARENT)
        {
            rg_gui_draw_panel(l.list_x, y, l.list_w, l.row_h, RG_MIN(4, l.row_h / 2), bg, C_NONE, 255);
        }

        int width = l.list_w - ROW_TEXT_INSET - l.pad;
        const char *text = list->items[idx].text;
        rg_gui_draw_text(l.list_x + ROW_TEXT_INSET, y + (l.row_h - l.line_h) / 2, width,
                         selected ? marquee_text(text, width) : text, fg, C_TRANSPARENT, RG_TEXT_ALIGN_LEFT);
    }

    rg_gui_draw_scrollbar(l.list_x + l.list_w + 1, l.list_y, l.list_h, l.list_rows, list->length, line_offset);
}

// Theme-colored cartridge for games without artwork. No decoder, SD
// access or extra surface is needed, even on the small panels.
static void draw_cartridge(int x, int y, int size, const char *extension)
{
    const rg_gui_palette_t *pal = rg_gui_get_palette();
    int unit = RG_MAX(1, size / 16);
    int line = rg_gui_get_font_height() + 2;
    rg_gui_draw_shadow(x, y, size, size, 2 * unit, 2);
    rg_gui_draw_panel(x, y, size, size, 2 * unit, pal->surface_alt, pal->divider, 255);
    rg_gui_draw_panel(x + 2 * unit, y + unit, size - 4 * unit, size - 5 * unit,
                      unit, pal->accent_dim, C_NONE, 255);
    rg_gui_draw_panel(x + 2 * unit, y + size - 3 * unit, size - 4 * unit,
                      2 * unit, unit, pal->background, C_NONE, 255);
    for (int i = 4; i < 12; i += 2)
        rg_gui_fill_blend(x + i * unit, y + size - 3 * unit, unit, 2 * unit, pal->accent, 200);

    char label[8] = {0};
    for (size_t i = 0; extension && extension[i] && i < sizeof(label) - 1; ++i)
        label[i] = toupper((unsigned char)extension[i]);
    rg_gui_fill_blend(x + 3 * unit, y + 2 * unit, size - 6 * unit, unit, pal->accent, 255);
    rg_gui_draw_text(x + 2 * unit, y + (size - line) / 2, size - 4 * unit, label, pal->text,
                     C_TRANSPARENT, RG_TEXT_ALIGN_CENTER);
}

/* Cover art or save-state screenshot, in a card of its own on the right of the list. */
void gui_draw_preview(tab_t *tab)
{
    const rg_gui_palette_t *pal = rg_gui_get_palette();
    layout_t l = gui_layout(tab);

    if (!l.has_preview)
        return;

    int inner_w = l.preview_w - 6;
    int inner_h = l.preview_h - 6;
    int img_w = tab->preview ? RG_MIN(tab->preview->width, inner_w) : inner_w;
    int img_h = tab->preview ? RG_MIN(tab->preview->height, inner_h) : RG_MIN(inner_h, (inner_w * 3) / 4);
    int card_w = img_w + 6;
    int card_h = img_h + 6;
    int card_x = l.preview_x + (l.preview_w - card_w) / 2;
    int card_y = l.preview_y + (l.preview_h - card_h) / 2;

    rg_gui_draw_shadow(card_x, card_y, card_w, card_h, 5, 3);
    rg_gui_draw_panel(card_x, card_y, card_w, card_h, 5, pal->surface, pal->divider, tab->preview ? 235 : 150);

    if (tab->preview)
    {
        rg_gui_draw_image(card_x + 3, card_y + 3, img_w, img_h, false, tab->preview);
    }
    else
    {
        const listbox_item_t *item = gui_get_selected_item(tab);
        const retro_file_t *file = item ? item->arg : NULL;
        int size = RG_MIN(card_h - l.line_h - l.pad * 3, card_w - l.pad * 4);
        bool folder = item && item->group == 1;
        if (size >= 30 && file && !folder)
            draw_cartridge(card_x + (card_w - size) / 2, card_y + l.pad, size, rg_extension(file->name));
        else if (tab->logo && tab->logo->height <= size)
            rg_gui_draw_image(card_x + (card_w - tab->logo->width) / 2,
                              card_y + l.pad + (size - tab->logo->height) / 2, 0, 0, false, tab->logo);

        const char *label = folder ? _("Folder") : file ? file->app->description : tab->desc;
        if (!folder && file && TEXT_RECT(label, 0).width > card_w - 6)
            label = file->app->short_name;
        rg_gui_draw_text(card_x + 3, card_y + card_h - l.line_h - l.pad, card_w - 6, label, pal->text,
                         C_TRANSPARENT, RG_TEXT_ALIGN_CENTER);
    }
}

// Fit complete key/label pairs in priority order. Each keycap and its label
// are measured in the active font so the counter never overwrites a hint.
static int draw_hint(int x, int limit, int y, int h, const char *key, const char *label)
{
    const rg_gui_palette_t *pal = rg_gui_get_palette();
    int key_w = TEXT_RECT(key, 0).width + 6;
    int label_w = TEXT_RECT(label, 0).width;
    if (x + key_w + 3 + label_w > limit)
        return x;
    rg_gui_draw_panel(x, y - 1, key_w, h + 2, 3, pal->accent_dim, C_NONE, 255);
    rg_gui_draw_text(x, y, key_w, key, pal->accent, C_TRANSPARENT, RG_TEXT_ALIGN_CENTER);
    rg_gui_draw_text(x + key_w + 3, y, label_w, label, pal->text, C_TRANSPARENT, RG_TEXT_ALIGN_LEFT);
    return x + key_w + label_w + 12;
}

void gui_draw_footer(tab_t *tab)
{
    const rg_gui_palette_t *pal = rg_gui_get_palette();
    layout_t l = gui_layout(tab);
    int y = l.height - l.footer_h;
    int limit = l.width - l.pad;
    int x = l.pad;
    rg_gui_fill_blend(0, y, l.width, l.footer_h, pal->background, 210);
    rg_gui_fill_blend(0, y, l.width, 1, pal->divider, 220);
    y += l.pad;
    if (gui.browse && tab->listbox.length)
    {
        char counter[32];
        snprintf(counter, sizeof(counter), "%d / %d", tab->listbox.cursor + 1, tab->listbox.length);
        int width = TEXT_RECT(counter, 0).width;
        limit -= width;
        rg_gui_draw_text(limit, y, width, counter, pal->text, C_TRANSPARENT, RG_TEXT_ALIGN_RIGHT);
        limit -= l.pad;
    }
    if (!gui.browse || tab->listbox.length)
        x = draw_hint(x, limit, y, l.line_h, "A", _("Open"));
    if (gui.browse)
    {
        x = draw_hint(x, limit, y, l.line_h, "B", _("Back"));
        if (tab->listbox.sort_mode == SORT_TEXT_ASC && tab->listbox.length > l.list_rows)
        {
            int next = draw_hint(x, limit, y, l.line_h, "< >", _("Hold for A-Z"));
            x = next == x ? draw_hint(x, limit, y, l.line_h, "< >", _("Hold A-Z")) : next;
        }
    }
    else
        x = draw_hint(x, limit, y, l.line_h, "< >", _("Systems"));
    draw_hint(x, limit, y, l.line_h, "MENU", _("Info"));
}

/* Which system you are on, as pills at the bottom of the carousel. */
void gui_draw_tab_indicator(void)
{
    const rg_gui_palette_t *pal = rg_gui_get_palette();
    layout_t l = gui_layout(gui_get_current_tab());
    int dot = RG_MAX(l.pad, 4);
    int gap = RG_MAX(l.pad - 1, 3);
    int active_w = dot * 3;
    int count = 0, active_index = 0;

    for (size_t i = 0; i < gui.tabs_count; ++i)
    {
        if (!gui.tabs[i]->enabled)
            continue;
        if ((int)i == gui.selected_tab)
            active_index = count;
        count++;
    }

    if (count < 1)
        return;

    int total = (count - 1) * (dot + gap) + active_w;
    int x = (l.width - total) / 2;
    int y = l.height - l.footer_h - dot - l.pad * 2;
    char position[48];
    snprintf(position, sizeof(position), "RETRO-GO   %02d / %02d", active_index + 1, count);
    if (TEXT_RECT(position, 0).width > l.width / 2 - l.pad)
        snprintf(position, sizeof(position), "%02d / %02d", active_index + 1, count);
    rg_gui_draw_text(l.pad, 2, l.width / 2 - l.pad, position, pal->text, C_TRANSPARENT, RG_TEXT_ALIGN_LEFT);

    for (int i = 0, drawn = 0; i < (int)gui.tabs_count; ++i)
    {
        if (!gui.tabs[i]->enabled)
            continue;

        bool active = drawn == active_index;
        int width = active ? active_w : dot;
        rg_gui_draw_panel(x, y, width, dot, dot / 2, active ? pal->accent : pal->text_dim, C_NONE, active ? 255 : 150);
        x += width + gap;
        drawn++;
    }

    gui_draw_footer(gui_get_current_tab());
}

void gui_set_preview(tab_t *tab, rg_image_t *preview)
{
    if (!tab)
        return;

    if (tab->preview)
        rg_surface_free(tab->preview);

    // Scale to the card once, here, rather than resampling it on every redraw
    if (preview)
    {
        layout_t l = gui_layout(tab);
        preview = fit_image(preview, RG_MAX(l.preview_w - 6, 8), RG_MAX(l.preview_h - 6, 8));
    }

    tab->preview = preview;
}

void gui_load_preview(tab_t *tab)
{
    listbox_item_t *item = gui_get_selected_item(tab);
    uint32_t order;

    gui_set_preview(tab, NULL);

    if (!tab || !tab->supports_preview || !item || !item->arg || gui.low_memory_mode ||
        ((retro_file_t *)item->arg)->type != RETRO_TYPE_FILE)
        return;

    switch (gui.show_preview)
    {
        case PREVIEW_MODE_COVER_SAVE:
            order = 0x4123;
            break;
        case PREVIEW_MODE_SAVE_COVER:
            order = 0x1234;
            break;
        case PREVIEW_MODE_COVER_ONLY:
            order = 0x0123;
            break;
        case PREVIEW_MODE_SAVE_ONLY:
            order = 0x0004;
            break;
        default:
            order = 0x0000;
    }

    retro_file_t *file = item->arg;
    retro_app_t *app = file->app;

    while (order && !tab->preview)
    {
        char path[RG_PATH_MAX + 1];
        size_t path_len = 0;
        int type = order & 0xF;

        order >>= 4;

        // Give up on any button press to improve responsiveness
        if ((gui.joystick |= rg_input_read_gamepad()))
            break;

        if (file->missing_cover & (1 << type))
            continue;

        if (type == 0x1 && app->use_crc_covers && application_get_file_crc32(file)) // Game cover (old format)
            path_len = snprintf(path, RG_PATH_MAX, "%s/%X/%08X.art", app->paths.covers, (int)(file->checksum >> 28), (int)file->checksum);
        else if (type == 0x2 && app->use_crc_covers && application_get_file_crc32(file)) // Game cover (png)
            path_len = snprintf(path, RG_PATH_MAX, "%s/%X/%08X.png", app->paths.covers, (int)(file->checksum >> 28), (int)file->checksum);
        else if (type == 0x3) // Game cover (based on filename)
        {
            path_len = snprintf(path, RG_PATH_MAX, "%s/%s", app->paths.covers, file->name);
            if (path_len < RG_PATH_MAX - 3) // Don't bother if we already have an overflow
                strcpy(path + path_len - strlen(rg_extension(file->name) ?: ""), "png");
        }
        else if (type == 0x4 && strlen(file->folder) + 1 + strlen(file->name) <= ROM_PATH_LIMIT) // Save state screenshot (png)
        {
            strcpy(path, file->folder);
            strcat(path, "/");
            strcat(path, file->name);
            uint8_t last_used_slot = rg_emu_get_last_used_slot(path);
            if (last_used_slot != 0xFF)
            {
                char *preview = rg_emu_get_path(RG_PATH_SCREENSHOT + last_used_slot, path);
                path_len = snprintf(path, RG_PATH_MAX, "%s", preview);
                free(preview);
            }
        }

        if (path_len > 0 && path_len < RG_PATH_MAX)
        {
            RG_LOGD("Looking for %s", path);
            gui_set_preview(tab, rg_surface_load_image_file(path, 0));
        }
        if (gui.joystick)
            break; // Interrupted CRC reads are not evidence of a missing cover.
        if (!tab->preview)
            file->missing_cover |= 1 << type;
    }
}
