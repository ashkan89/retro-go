#include <rg_system.h>
#include <string.h>
#include <stdlib.h>
#include <stdio.h>

#include "bookmarks.h"
#include "gui.h"

static book_t books[BOOK_TYPE_COUNT];

static void tab_refresh(book_t *book);

static void event_handler(gui_event_t event, tab_t *tab)
{
    listbox_item_t *item = gui_get_selected_item(tab);
    retro_file_t *file = (retro_file_t *)(item ? item->arg : NULL);
    if (event == TAB_INIT || event == TAB_REFRESH)
        tab_refresh(tab->arg);
    else if (event == TAB_ENTER || event == TAB_LEAVE || event == TAB_SCROLL)
    {
        gui_set_status(tab, NULL, "");
        gui_set_preview(tab, NULL);
    }
    else if (event == TAB_IDLE)
    {
        if (file && !tab->preview && gui.idle_counter == 1)
            gui_load_preview(tab);
    }
    else if (event == TAB_ACTION)
    {
        if (file)
            application_show_file_menu(file, false);
    }
    else if (event == TAB_BACK)
    {
        // This is now reserved for subfolder navigation (go back)
    }
}

static void tab_refresh(book_t *book)
{
    tab_t *tab = book->tab;

    if (!tab || !gui_resize_list(tab, book->count))
        return;

    gui_set_preview(tab, NULL);
    gui_set_status(tab, "", "");
    snprintf(tab->empty_hint, sizeof(tab->empty_hint), _("You have no %s games"), book->name);

    for (size_t i = 0; i < book->count; ++i)
    {
        retro_file_t *file = &book->items[i];
        listbox_item_t *row = &tab->listbox.items[i];
        // Sort favorites by title so initial jumps also work across systems.
        const char *ext = strrchr(file->name, '.');
        int length = ext ? (int)(ext - file->name) : (int)strlen(file->name);
        snprintf(row->text, sizeof(row->text), "%.*s  [%s]", length, file->name, file->app->short_name);
        row->arg = file;
        row->order = i;
    }
    gui_sort_list(tab);
}

// Books own their names. ROM scans can replace the entire filename bucket,
// and the source of a promotion can itself be an entry in this book.
static int book_find(const book_t *book, const retro_file_t *file)
{
    for (size_t i = 0; i < book->count; ++i)
        if (book->items[i].folder == file->folder && !strcmp(book->items[i].name, file->name))
            return (int)i;
    return -1;
}

static void book_erase(book_t *book, size_t index)
{
    free((void *)book->items[index].name);
    --book->count;
    memmove(book->items + index, book->items + index + 1,
            (book->count - index) * sizeof(*book->items));
    book->items[book->count] = (retro_file_t){0};
}

// Serialize the proposed change first. A full card must leave both the
// previous file and the visible list intact, including an empty last removal.
static bool book_save(const book_t *book, int omit, const retro_file_t *append)
{
    size_t size = 0;
    for (size_t i = 0; i <= book->count; ++i)
    {
        const retro_file_t *entry = i < book->count ? &book->items[i] : append;
        if (entry && (int)i != omit)
            size += strlen(entry->folder) + strlen(entry->name) + 2;
    }

    char *data = malloc(size + 1);
    if (!data)
        return false;
    char *out = data;
    for (size_t i = 0; i <= book->count; ++i)
    {
        const retro_file_t *entry = i < book->count ? &book->items[i] : append;
        if (entry && (int)i != omit)
            out += sprintf(out, "%s/%s\n", entry->folder, entry->name);
    }
    bool ok = rg_storage_write_file(book->path, data, size, RG_FILE_ATOMIC_WRITE);
    free(data);
    return ok;
}

static bool book_append(book_t *book, const retro_file_t *file, bool persist)
{
    if (!book->capacity || !book->items)
        return false;
    int omit = book_find(book, file);
    if (omit < 0 && book->count == book->capacity)
        omit = 0;

    retro_file_t copy = *file;
    copy.name = strdup(file->name);
    if (!copy.name || (persist && !book_save(book, omit, &copy)))
    {
        free((void *)copy.name);
        return false;
    }

    if (omit >= 0)
        book_erase(book, omit);
    book->items[book->count++] = copy;
    return true;
}

static void book_load(book_t *book)
{
    FILE *fp = fopen(book->path, "r");
    if (!fp)
        return;

    char line[RG_PATH_MAX + 3];
    while (fgets(line, sizeof(line), fp))
    {
        if (!strchr(line, '\n') && !feof(fp))
        {
            int c;
            while ((c = fgetc(fp)) != '\n' && c != EOF) {}
            continue;
        }
        line[strcspn(line, "\r\n")] = 0;
        retro_file_t file;
        if (application_path_to_file(line, &file) && !book_append(book, &file, false))
            break;
    }
    fclose(fp);
}

static void book_init(book_type_t book_type, const char *name, const char *desc, size_t capacity)
{
    book_t *book = &books[book_type];
    char path[RG_PATH_MAX + 1];

    sprintf(path, "%s/%s.txt", RG_BASE_PATH_CONFIG, name);

    book->name = strdup(name);
    book->path = strdup(path);
    book->capacity = capacity;
    book->count = 0;
    book->items = calloc(capacity, sizeof(retro_file_t));
    book->tab = gui_add_tab(name, desc, book, event_handler);
    book->tab->supports_preview = true;
    book->initialized = true;

    if (book_type == BOOK_TYPE_RECENT)
    {
        book->tab->listbox.sort_mode = SORT_ID_DESC;
        book->tab->listbox.cursor = 0;
    }

    book_load(book);
    tab_refresh(book);
}

retro_file_t *bookmark_find_by_app(book_type_t book_type, const retro_app_t *app)
{
    RG_ASSERT_ARG(book_type < BOOK_TYPE_COUNT && app != NULL);

    book_t *book = &books[book_type];

    // Find the last entry (most recent)
    for (int i = (int)book->count - 1; i >= 0; --i)
    {
        if (book->items[i].type == RETRO_TYPE_INVALID)
            continue;

        if (app && book->items[i].app != app)
            continue;

        return &book->items[i];
    }

    return NULL;
}

bool bookmark_exists(book_type_t book_type, const retro_file_t *file)
{
    RG_ASSERT_ARG(book_type < BOOK_TYPE_COUNT && file != NULL);

    return book_find(&books[book_type], file) >= 0;
}

bool bookmark_add(book_type_t book_type, const retro_file_t *file)
{
    RG_ASSERT_ARG(book_type < BOOK_TYPE_COUNT && file != NULL);

    book_t *book = &books[book_type];

    if (!book_append(book, file, true))
        return false;
    if (book_type == BOOK_TYPE_RECENT)
        book->tab->listbox.cursor = 0;
    tab_refresh(book);
    return true;
}

bool bookmark_remove(book_type_t book_type, const retro_file_t *file)
{
    RG_ASSERT_ARG(book_type < BOOK_TYPE_COUNT && file != NULL);

    book_t *book = &books[book_type];
    int index = book_find(book, file);
    if (index < 0 || !book_save(book, index, NULL))
        return false;
    book_erase(book, index);
    tab_refresh(book);
    return true;
}

void bookmarks_init(void)
{
    book_init(BOOK_TYPE_FAVORITE, "favorite", "Favorites", 2000);
    book_init(BOOK_TYPE_RECENT, "recent", "Recently played", 100);
}
