// Production renderer with a memory display and no SD artwork or peripherals.
#include <assert.h>
#include <ctype.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#define RG_PATH_MAX 255
#define RG_STORAGE_ROOT "/sd"
#include "rg_utils.h"
#include "gui.h"
#include "bookmarks.h"
#include "fonts/Sans12.c"
#include "fonts/VeraBold11.c"

#define RG_LOGD(...) ((void)0)
#define RG_LOGI(...) ((void)0)
#define RG_LOGW(...) ((void)0)
#define RG_PANIC(...) abort()
#define rg_alloc(bytes, caps) malloc(bytes)
#define rg_display_write_rect(a,b,c,d,e,buf,g) ((void)(buf), abort())
#define rg_text_shape(text) (text)
#define _(text) (text)
#define rg_relpath(path) (path)
typedef void cJSON;
static tab_t tab;
static int64_t now;
static int64_t rg_system_timer(void) { return now; }
tab_t *gui_get_current_tab(void) { return &tab; }
void gui_event(gui_event_t event, tab_t *t) {}
void gui_set_preview(tab_t *t, rg_image_t *image) { t->preview = image; }
listbox_item_t *gui_get_selected_item(tab_t *t) { return &t->listbox.items[t->listbox.cursor]; }
rg_image_t *gui_get_image(const char *type, const char *name) { return NULL; }
static rg_image_t *fit_image(rg_image_t *img, int w, int h) { return img; }
void rg_surface_free(rg_surface_t *surface) {}
rg_surface_t *rg_surface_convert(const rg_surface_t *s, int w, int h, int f) { abort(); }
void rg_gui_draw_icons(void) {}
bool rg_gui_poll_pointer(rg_gui_pointer_t *pointer) { return false; }
const char *rg_basename(const char *path) { return strrchr(path, '/') + 1; }
const char *rg_extension(const char *name) { return strrchr(name, '.') + 1; }
static bool fail_write;
static char saved[256];
bool rg_storage_write_file(const char *path, const void *data, size_t n, uint32_t flags)
{
    assert(flags == RG_FILE_ATOMIC_WRITE && n < sizeof(saved));
    if (fail_write) return false;
    memcpy(saved, data, n);
    saved[n] = 0;
    return true;
}
#include "production.h"
int rg_gui_get_font_height(void) { return renderer.font_height; }

static struct __attribute__((packed)) {
    romcache_header_t header;
    romcache_folder_t folder;
    char root[sizeof("/sd/roms/snes") - 1];
    romcache_entry_t entry;
    char name[8];
} cache;
static size_t cache_bytes;

bool rg_storage_read_file(const char *path, void **out, size_t *size, uint32_t flags)
{
    *out = malloc(cache_bytes);
    memcpy(*out, &cache, cache_bytes);
    *size = cache_bytes;
    return true;
}
const char *rg_unique_string(const char *s)
{
    assert(!strcmp(s, "/sd/roms/snes"));
    return "/sd/roms/snes";
}
rg_stat_t rg_storage_stat(const char *s)
{
    return (rg_stat_t){.exists = true, .is_dir = true, .mtime = 9};
}

static void test_rom_cache(void)
{
    retro_app_t app = {.short_name = "snes", .paths.roms = "/sd/roms/snes"};
    cache.header = (romcache_header_t){ROM_CACHE_MAGIC, ROM_CACHE_VERSION, UINT32_MAX, 1};
    cache.folder = (romcache_folder_t){sizeof(cache.root), 9};
    memcpy(cache.root, app.paths.roms, sizeof(cache.root));
    cache.entry = (romcache_entry_t){RETRO_TYPE_FILE, 0, sizeof(cache.name)};
    memcpy(cache.name, "demo.sfc", sizeof(cache.name));
    cache_bytes = sizeof(cache);
    bool stale = true;
    assert(!romcache_load(&app, &stale) && !app.files);
    cache.header.entries = 1;
    --cache_bytes;
    assert(!romcache_load(&app, &stale) && !app.files_count && !app.filenames);
    ++cache_bytes;
    cache.name[1] = '/';
    assert(!romcache_load(&app, &stale));
    cache.name[1] = 'e';
    cache.entry.folder_index = 1;
    assert(!romcache_load(&app, &stale));
    cache.entry.folder_index = 0;
    assert(romcache_load(&app, &stale) && !stale && app.files_count == 1);
    assert(!strcmp(app.files[0].name, "demo.sfc") && app.files[0].app == &app);
    rg_bucket_free(app.filenames);
    free(app.files);
}

static void test_book(void)
{
    retro_file_t entries[2] = {0};
    book_t book = {.capacity = 2, .items = entries};
    char name[] = "alpha.nes";
    retro_file_t file = {.folder = "/nes", .name = name, .type = RETRO_TYPE_FILE};
    assert(book_append(&book, &file, true));
    name[0] = 'z';
    assert(!strcmp(entries[0].name, "alpha.nes"));
    file.name = "beta.nes";
    assert(book_append(&book, &file, true));
    assert(book_append(&book, &entries[0], true));
    assert(book.count == 2 && !strcmp(saved, "/nes/beta.nes\n/nes/alpha.nes\n"));
    file.name = "delta.nes";
    fail_write = true;
    assert(!book_append(&book, &file, true) && !strcmp(entries[0].name, "beta.nes"));
    fail_write = false;
    assert(book_append(&book, &file, true));
    assert(!strcmp(saved, "/nes/alpha.nes\n/nes/delta.nes\n"));
    book_erase(&book, 0);
    assert(book.count == 1 && !strcmp(entries[0].name, "delta.nes") && !entries[1].name);
    assert(book_save(&book, 0, NULL) && !saved[0]);
    book_erase(&book, 0);
}

static void sample(const char *screen)
{
    char path[80];
    snprintf(path, sizeof(path), "%s-%d.rgb565", screen, gui.width);
    FILE *f = fopen(path, "wb");
    assert(f && fwrite(renderer.target.buffer, gui.width * gui.height * 2, 1, f) == 1);
    fclose(f);
}

static void render(int width, int height, const rg_font_t *font, bool preview)
{
    gui.width = renderer.screen_width = width;
    gui.height = renderer.screen_height = height;
    renderer.font_height = font->height;
    renderer.font = font;
    renderer.target = (rg_gui_target_t){calloc(width * height, 2), 0, 0, width, height, width};
    renderer.palette = (rg_gui_palette_t){
        .background = C_RGB(17,18,24), .text = C_RGB(232,236,245), .text_dim = C_RGB(150,158,176),
        .surface_alt = C_RGB(32,46,71), .surface = C_RGB(40,42,53), .divider = C_RGB(70,74,92), .accent = C_RGB(90,170,255),
        .accent_dim = C_RGB(44,75,110),
    };
    gui.theme = gui.themes;
    gui.theme->background = C_RGB(14,15,20);
    gui.theme->foreground = gui.theme->list.selected_fg = C_WHITE;
    gui.theme->list.standard_fg = C_RGB(172,178,194);
    gui.theme->list.standard_bg = gui.theme->list.selected_bg = C_TRANSPARENT;
    gui.browse = true;
    gui.show_preview = PREVIEW_MODE_SAVE_COVER;
    layout_t l = gui_layout(&tab);
    assert(l.list_rows >= 1 && l.list_y + l.list_h <= height - l.footer_h);
    assert(l.has_preview && l.list_x + l.list_w < l.preview_x);
    gui_draw_background(&tab, 3);
    gui_draw_header(&tab, 0);
    gui_draw_status(&tab);
    gui_draw_list(&tab);
    gui_draw_preview(&tab);
    gui_draw_footer(&tab);
    if (preview) sample("list");
    gui.browse = false;
    gui_draw_background(&tab, 0);
    draw_scrim(0, l.header_h, 160, 0);
    draw_scrim(height - l.footer_h * 2, l.footer_h * 2, 0, 175);
    gui_draw_header(&tab, 0);
    gui_draw_tab_indicator();
    if (preview) sample("carousel");
    free(renderer.target.buffer);
}

int main(int argc, char **argv)
{
    test_book();
    test_rom_cache();
    tab = (tab_t){.enabled = true, .initialized = true, .supports_preview = true,
                  .desc = "Super Nintendo", .listbox.sort_mode = SORT_TEXT_ASC};
    for (int i = 0; i < 20; i++) gui.tabs[gui.tabs_count++] = &tab;
    gui.selected_tab = 4;
    gui_set_status(&tab, "long media library status text beyond the buffer", "Playing");
    assert(strlen(tab.status[1].left) < sizeof(tab.status[1].left) && tab.initialized);
    gui_set_status(&tab, "", "");
    const char *names[] = {"Afterglow", "Alpine Sprint", "blue skies", "Bright Harbor", "Circuit Break",
        "Drift Racer", "Emerald Coast", "Frostline", "Gravity Shift", "Horizon", "Island Rally", "Jet Stream"};
    assert(gui_resize_list(&tab, RG_COUNT(names)));
    for (size_t i = 0; i < RG_COUNT(names); ++i) strcpy(tab.listbox.items[i].text, names[i]);
    assert(jump_initial(&tab.listbox, 0, 1) == 2);
    assert(jump_initial(&tab.listbox, 4, -1) == 2);
    assert(jump_initial(&tab.listbox, 0, -1) == 0);
    retro_app_t app = {.short_name = "snes", .description = "Super Nintendo"};
    retro_file_t game = {.app = &app, .name = "Bright Harbor.sfc"};
    tab.listbox.items[3].arg = &game;
    tab.listbox.cursor = 3;
    for (int size = 240; size <= 480; size += size == 240 ? 80 : 160)
    {
        render(size, size == 480 ? 320 : 240, &font_Sans12, false);
        render(size, size == 480 ? 320 : 240, &font_VeraBold11, argc > 1);
    }
    const char *title = "A very long title with \xc3\xa9 at the end";
    assert(marquee_text(title, 65) == title && !gui_has_animation());
    gui.browse = true;
    now = 1500000;
    assert(gui_has_animation() && marquee_text(title, 65) > title && !gui_has_animation());
    gui_resize_list(&tab, 0);
    assert(!gui_layout(&tab).has_preview && !tab.listbox.items);
    free(renderer.draw_buffer);
    puts("Launcher bookmarks, ROM cache, initial jumps, status bounds, marquee and three framebuffer sizes passed");
    return 0;
}
