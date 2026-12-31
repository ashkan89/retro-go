#include <rg_system.h>
#include <stdlib.h>
#include <stdio.h>
#include <ctype.h>
#include <string.h>
#include <errno.h>

#include <media.h>

#include "applications.h"
#include "bookmarks.h"
#include "gui.h"

#define CRC_CACHE_MAGIC 0x21112223
#define CRC_CACHE_MAX_ENTRIES 8192
static struct __attribute__((__packed__))
{
    uint32_t magic;
    uint32_t count;
    struct {
        uint32_t key;
        uint32_t crc;
    } entries[CRC_CACHE_MAX_ENTRIES];
} *crc_cache;
static bool crc_cache_dirty = true;

static retro_app_t *apps[24];
static int apps_count = 0;

static int scan_folder_cb(const rg_scandir_t *entry, void *arg)
{
    retro_app_t *app = (retro_app_t *)arg;
    uint8_t type = RETRO_TYPE_INVALID;

    // Skip hidden files
    if (entry->basename[0] == '.')
        return RG_SCANDIR_SKIP;

    if (entry->is_file)
    {
        if (rg_extension_match(entry->basename, app->extensions))
            type = RETRO_TYPE_FILE;
    }
    else if (entry->is_dir)
    {
        RG_LOGI("Found subdirectory '%s'", entry->path);
        type = RETRO_TYPE_FOLDER;
    }

    if (type == RETRO_TYPE_INVALID)
        return RG_SCANDIR_CONTINUE;

    if (app->files_count + 1 > app->files_capacity)
    {
        size_t new_capacity = (app->files_capacity * 1.5) + 1;
        retro_file_t *new_buf = realloc(app->files, new_capacity * sizeof(retro_file_t));
        if (!new_buf)
        {
            RG_LOGW("Ran out of memory, file scanning stopped at %d entries ...", app->files_count);
            return RG_SCANDIR_ERROR;
        }
        app->files = new_buf;
        app->files_capacity = new_capacity;
    }

    char *name = rg_bucket_insert(app->filenames, entry->basename, strlen(entry->basename) + 1);
    if (!name)
    {
        RG_LOGW("Ran out of memory for names, file scanning stopped at %d entries ...", app->files_count);
        return RG_SCANDIR_ERROR;
    }

    app->files[app->files_count++] = (retro_file_t) {
        .name = name,
        .folder = rg_unique_string(entry->dirname),
        .checksum = 0,
        .missing_cover = 0,
        .type = type,
        .app = (void*)app,
    };

    return RG_SCANDIR_CONTINUE;
}

/* -------------------------------------------------------------------------------------------- */
/* ROM list cache                                                                                 */
/* -------------------------------------------------------------------------------------------- */
/**
 * Scanning a rom folder is the slowest thing the launcher does: every tab used to sit on
 * "Loading..." until it had walked the whole directory tree, and it did that again every time the
 * tab was re-entered. So the result of a scan is written to the cache folder and read back on the
 * next boot, which makes opening a tab instant and lets the game count be shown before a tab has
 * ever been opened.
 *
 * The cache records the folders it came from together with their modification times, so a folder
 * whose contents changed is rescanned by itself. Because FAT does not always update a directory's
 * timestamp when a file is added, that check is a best effort and not the only way out: a reboot
 * revalidates everything, and "Scan Game List" in the menu forces a full rescan on demand.
 */

#define ROM_CACHE_MAGIC   0x4C524752 // "RGRL"
#define ROM_CACHE_VERSION 2 // Discard caches created from unchecked/partial scans.

typedef struct __attribute__((packed))
{
    uint32_t magic;
    uint32_t version;
    uint32_t entries;  // Number of files and folders in the list
    uint32_t folders;  // Number of distinct folders in the mtime table that follows the header
} romcache_header_t;

/* Both tables are written as length-prefixed strings so the file stays valid whatever RG_PATH_MAX
 * happens to be in the build that reads it. */
typedef struct __attribute__((packed))
{
    uint16_t path_len;
    int64_t mtime;
} romcache_folder_t;

typedef struct __attribute__((packed))
{
    uint8_t type;
    uint16_t folder_index;
    uint8_t name_len;
} romcache_entry_t;

static void romcache_path(const retro_app_t *app, char *out, size_t out_len)
{
    snprintf(out, out_len, RG_BASE_PATH_CACHE "/roms_%s.list", app->short_name);
}

/**
 * Distinct folders of an app's current file list. Folder strings are interned (rg_unique_string), so
 * they can be compared by pointer.
 *
 * Returns SIZE_MAX if there are more folders than the table can hold, which means no cache is
 * written for that app: getting a folder wrong would rewrite the path of every game in it, so the
 * only safe answer is to keep scanning.
 */
static size_t romcache_collect_folders(const retro_app_t *app, const char **folders, size_t max)
{
    size_t count = 0;

    for (size_t i = 0; i < app->files_count; i++)
    {
        const char *folder = app->files[i].folder;
        size_t j = 0;

        if (!folder)
            continue;

        for (; j < count; j++)
            if (folders[j] == folder)
                break;

        if (j < count)
            continue;

        if (count >= max)
            return SIZE_MAX;

        folders[count++] = folder;
    }

    // A freshly created (empty) rom folder still has to be recorded, or an app with no games would
    // have nothing to revalidate and could never notice the first game being added.
    if (count == 0 && max > 0)
        folders[count++] = rg_unique_string(app->paths.roms);

    return count;
}

static bool romcache_save(const retro_app_t *app)
{
    const char *folders[64];
    size_t folders_count = romcache_collect_folders(app, folders, RG_COUNT(folders));
    size_t size = sizeof(romcache_header_t);

    if (folders_count == SIZE_MAX)
    {
        RG_LOGW("'%s' spans more than %d folders, not caching its list", app->short_name,
                (int)RG_COUNT(folders));
        return false;
    }

    for (size_t i = 0; i < folders_count; i++)
        size += sizeof(romcache_folder_t) + strlen(folders[i]);

    for (size_t i = 0; i < app->files_count; i++)
        size += sizeof(romcache_entry_t) + strlen(app->files[i].name ?: "");

    uint8_t *data = malloc(size);
    if (!data)
    {
        RG_LOGW("Not enough memory to build the rom list cache for '%s'", app->short_name);
        return false;
    }

    uint8_t *ptr = data;

    romcache_header_t header = {
        .magic = ROM_CACHE_MAGIC,
        .version = ROM_CACHE_VERSION,
        .entries = app->files_count,
        .folders = folders_count,
    };
    memcpy(ptr, &header, sizeof(header)), ptr += sizeof(header);

    for (size_t i = 0; i < folders_count; i++)
    {
        rg_stat_t stat = rg_storage_stat(folders[i]);
        if (!stat.exists || !stat.is_dir) { free(data); return false; }
        size_t path_len = strlen(folders[i]);
        romcache_folder_t entry = {.path_len = path_len, .mtime = (int64_t)stat.mtime};
        memcpy(ptr, &entry, sizeof(entry)), ptr += sizeof(entry);
        memcpy(ptr, folders[i], path_len), ptr += path_len;
    }

    for (size_t i = 0; i < app->files_count; i++)
    {
        const retro_file_t *file = &app->files[i];
        const char *name = file->name ?: "";
        size_t name_len = RG_MIN(strlen(name), 255);
        uint16_t folder_index = 0;

        for (size_t j = 0; j < folders_count; j++)
        {
            if (folders[j] == file->folder)
            {
                folder_index = j;
                break;
            }
        }

        romcache_entry_t entry = {.type = file->type, .folder_index = folder_index, .name_len = name_len};
        memcpy(ptr, &entry, sizeof(entry)), ptr += sizeof(entry);
        memcpy(ptr, name, name_len), ptr += name_len;
    }

    char path[RG_PATH_MAX];
    romcache_path(app, path, sizeof(path));

    size_t written = ptr - data;
    bool success = rg_storage_write_file(path, data, written, RG_FILE_ATOMIC_WRITE);
    free(data);

    if (success)
        RG_LOGI("Cached %d entries for '%s' (%d bytes)", (int)app->files_count, app->short_name, (int)written);
    else
        RG_LOGW("Failed to write the rom list cache for '%s'", app->short_name);

    return success;
}

/**
 * Fill an app's file list from its cache file.
 *
 * `out_stale` reports that the cache was read but one of the folders it came from has since
 * changed, which means the list is usable right now (so a tab can open instantly) but should be
 * rescanned. The caller decides when that happens.
 */
static bool romcache_load(retro_app_t *app, bool *out_stale)
{
    char path[RG_PATH_MAX];
    void *data = NULL;
    size_t data_len = 0;
    bool stale = false;

    romcache_path(app, path, sizeof(path));

    if (!rg_storage_read_file(path, &data, &data_len, 0))
        return false;

    const uint8_t *ptr = data;
    const uint8_t *end = (const uint8_t *)data + data_len;
    const char *folders[64];
    size_t folders_count = 0;
    bool valid = false;

    romcache_header_t header;

    if (data_len < sizeof(header))
        goto done;

    memcpy(&header, ptr, sizeof(header)), ptr += sizeof(header);

    if (header.magic != ROM_CACHE_MAGIC || header.version != ROM_CACHE_VERSION)
    {
        RG_LOGI("Rom list cache for '%s' is from another version, ignoring it", app->short_name);
        goto done;
    }

    if (!header.folders || header.folders > RG_COUNT(folders) ||
        header.entries > (size_t)(end - ptr) / (sizeof(romcache_entry_t) + 1) ||
        header.entries > UINT32_MAX / sizeof(retro_file_t))
        goto done;

    for (uint32_t i = 0; i < header.folders; i++)
    {
        romcache_folder_t entry;
        char folder[RG_PATH_MAX + 1];

        if ((size_t)(end - ptr) < sizeof(entry))
            goto done;

        memcpy(&entry, ptr, sizeof(entry)), ptr += sizeof(entry);

        if (entry.path_len > RG_PATH_MAX || (size_t)(end - ptr) < entry.path_len)
            goto done;

        memcpy(folder, ptr, entry.path_len), ptr += entry.path_len;
        folder[entry.path_len] = 0;
        size_t root_len = strlen(app->paths.roms);
        if (strlen(folder) != entry.path_len || strncmp(folder, app->paths.roms, root_len) ||
            (folder[root_len] && folder[root_len] != '/') || strstr(folder, "/.") ||
            strstr(folder, "//") || strchr(folder, '\\'))
            goto done;
        folders[folders_count++] = rg_unique_string(folder);

        rg_stat_t stat = rg_storage_stat(folder);
        if (!stat.is_dir || (int64_t)stat.mtime != entry.mtime)
        {
            RG_LOGI("Folder '%s' changed since it was cached", folder);
            stale = true;
        }
    }

    // Grow once for the whole list instead of reallocating per entry like the scanner has to
    if (header.entries > app->files_capacity)
    {
        retro_file_t *files = realloc(app->files, header.entries * sizeof(retro_file_t));
        if (!files)
            goto done;
        app->files = files;
        app->files_capacity = header.entries;
    }

    app->files_count = 0;

    if (header.entries && !app->filenames)
    {
        app->filenames = rg_bucket_create(4096);
        if (!app->filenames)
            goto done;
    }

    for (uint32_t i = 0; i < header.entries; i++)
    {
        romcache_entry_t entry;

        if ((size_t)(end - ptr) < sizeof(entry))
            goto done;

        memcpy(&entry, ptr, sizeof(entry)), ptr += sizeof(entry);

        if ((size_t)(end - ptr) < entry.name_len || entry.folder_index >= folders_count)
            goto done;

        // Copied through a local buffer because the bucket has to receive the terminator too, and
        // reading it from the file buffer would step one byte past the end on the last entry.
        char name_buffer[256];
        memcpy(name_buffer, ptr, entry.name_len);
        name_buffer[entry.name_len] = 0;
        ptr += entry.name_len;

        if (!entry.name_len || strlen(name_buffer) != entry.name_len || name_buffer[0] == '.' ||
            strpbrk(name_buffer, "/\\\r\n") ||
            strlen(folders[entry.folder_index]) + 1 + entry.name_len >= RG_PATH_MAX ||
            (entry.type != RETRO_TYPE_FOLDER && entry.type != RETRO_TYPE_FILE))
            goto done;

        char *name = rg_bucket_insert(app->filenames, name_buffer, entry.name_len + 1);
        if (!name)
            goto done;

        app->files[app->files_count++] = (retro_file_t){
            .name = name,
            .folder = folders[entry.folder_index],
            .checksum = 0,
            .missing_cover = 0,
            .type = entry.type,
            .app = app,
        };
    }

    valid = ptr == end;

done:
    free(data);

    if (!valid)
    {
        // A truncated or corrupt cache leaves a partial list behind, which would show up as missing
        // games with no explanation. Drop it and let the caller scan.
        app->files_count = 0;
        rg_bucket_free(app->filenames);
        app->filenames = NULL;
        return false;
    }

    if (out_stale)
        *out_stale = stale;

    RG_LOGI("Loaded %d cached entries for '%s'%s", (int)app->files_count, app->short_name,
            stale ? " (stale)" : "");
    return true;
}

/**
 * Read just the entry count out of an app's cache file.
 *
 * This is what lets a tab show its game count on the carousel before it has ever been opened,
 * without paying for the whole list: it reads sixteen bytes, not the file.
 */
static int romcache_peek_count(const retro_app_t *app)
{
    char path[RG_PATH_MAX];
    romcache_header_t header;
    FILE *fp;
    int count = -1;

    romcache_path(app, path, sizeof(path));

    if ((fp = fopen(path, "rb")))
    {
        if (fread(&header, sizeof(header), 1, fp) == 1 && header.magic == ROM_CACHE_MAGIC &&
            header.version == ROM_CACHE_VERSION)
            count = (int)header.entries;
        fclose(fp);
    }

    return count;
}

/* Forget an app's list so the next application_init() has to scan the card again. */
static void romcache_forget(retro_app_t *app)
{
    rg_bucket_free(app->filenames);
    app->filenames = NULL;
    free(app->files);
    app->files = NULL;
    app->files_capacity = 0;
    app->files_count = 0;
    app->initialized = false;
    app->cached = false;
}

/* Walk the card and write the result to the cache. This is the slow path, in every sense. */
static bool application_scan(retro_app_t *app, bool interactive)
{
    if (interactive) rg_gui_draw_message(_("Scanning %s..."), app->short_name);
    // Scan into a separate snapshot: an incomplete scan must never replace
    // either the live list or the last complete cache on the SD card.
    retro_app_t scanned = *app;
    scanned.files_count = 0;
    scanned.files_capacity = 100;
    scanned.files = calloc(scanned.files_capacity, sizeof(retro_file_t));
    scanned.filenames = rg_bucket_create(4096);
    bool complete = scanned.files && scanned.filenames &&
        rg_storage_scandir(app->paths.roms, scan_folder_cb, &scanned, RG_SCANDIR_RECURSIVE);
    if (!complete)
    {
        free(scanned.files);
        rg_bucket_free(scanned.filenames);
        RG_LOGW("Incomplete ROM scan for '%s'; keeping previous list", app->short_name);
        if (interactive) rg_gui_alert(_("SD card read failed"), _("Scan incomplete. Previous game list was kept. Try Scan Game List again."));
        return false;
    }
    free(app->files);
    rg_bucket_free(app->filenames);
    app->files = scanned.files;
    app->files_capacity = scanned.files_capacity;
    app->files_count = scanned.files_count;
    app->filenames = scanned.filenames;
    for (size_t i = 0; i < app->files_count; ++i) app->files[i].app = app;
    romcache_save(app);
    app->cached = true;
    app->cached_count = app->files_count;
    return true;
}

static void application_init(retro_app_t *app)
{
    RG_LOGI("Initializing application '%s' (%s)", app->description, app->partition);

    if (app->initialized)
        return;

    rg_storage_mkdir(app->paths.covers);
    rg_storage_mkdir(app->paths.saves);
    rg_storage_mkdir(app->paths.roms);

    // The list comes from the cache whenever there is one, which is what makes opening a tab
    // instant. A folder that changed since it was cached is rescanned, and so is a missing or
    // unreadable cache.
    if (!app->cached)
    {
        bool stale = false;
        if (romcache_load(app, &stale))
            app->cached = true;
        if ((!app->cached || stale) && !application_scan(app, true) && !app->cached)
            return; // Leave initialization pending so re-entering can retry.
    }

    app->cached_count = app->files_count;

    // Resolve the selected game's exact save path lazily. Walking every
    // save and matching filename prefixes was quadratic and mixed folders.
    app->use_crc_covers = rg_storage_exists(strcat(app->paths.covers, "/0"));
    app->paths.covers[strlen(app->paths.covers) - 2] = 0;

    app->initialized = true;
}

static const char *get_file_path(retro_file_t *file)
{
    static char buffer[RG_PATH_MAX + 1];
    RG_ASSERT_ARG(file);
    snprintf(buffer, RG_PATH_MAX, "%s/%s", file->folder, file->name);
    return buffer;
}

static void application_start(retro_file_t *file, const char *path, int load_state)
{
    RG_ASSERT_ARG(file);
    if (!rg_storage_stat(path).is_file)
    {
        rg_gui_alert(_("File not found"), file->name);
        return;
    }
    const retro_app_t *app = file->app;
    int flags = (gui.startup_mode ? RG_BOOT_ONCE : 0);
    if (load_state != -1)
    {
        flags |= RG_BOOT_RESUME;
        flags |= (load_state << 4) & RG_BOOT_SLOT_MASK;
    }
    if (!bookmark_add(BOOK_TYPE_RECENT, file))
        RG_LOGW("Could not save recently played list");
    // Emulator audio owns I2S exclusively, so hand the hardware back before switching apps.
    media_suspend_for_app();
    rg_system_switch_app(app->partition, app->short_name, path, flags);
}

static uint32_t crc_read_file(retro_file_t *file, bool interactive)
{
    uint8_t buffer[0x800];
    uint32_t crc_tmp = 0;
    bool done = false;
    int count = -1;
    FILE *fp;

    if (file == NULL)
        return 0;

    if ((fp = fopen(get_file_path(file), "rb")))
    {
        fseek(fp, file->app->crc_offset, SEEK_SET);

        while (count != 0)
        {
            // Give up on any button press to improve responsiveness
            if (interactive && (gui.joystick = rg_input_read_gamepad()))
                break;

            count = fread(buffer, 1, sizeof(buffer), fp);
            crc_tmp = rg_crc32(crc_tmp, buffer, count);
        }

        done = feof(fp);

        fclose(fp);
    }

    return done ? crc_tmp : 0;
}

static void crc_cache_init(void)
{
    crc_cache = calloc(1, sizeof(*crc_cache));
    if (!crc_cache)
    {
        RG_LOGE("Failed to allocate crc_cache!");
        return;
    }

    void *data_ptr = crc_cache;
    size_t data_len = sizeof(*crc_cache);
    if (rg_storage_read_file(RG_BASE_PATH_CACHE "/crc32.bin", &data_ptr, &data_len, RG_FILE_USER_BUFFER) &&
        crc_cache->magic == CRC_CACHE_MAGIC && crc_cache->count <= CRC_CACHE_MAX_ENTRIES &&
        data_len == 8 + crc_cache->count * sizeof(crc_cache->entries[0]))
    {
        RG_LOGI("Loaded CRC cache (entries: %d)", (int)crc_cache->count);
        crc_cache_dirty = false;
    }
    else
    {
        crc_cache->count = 0;
    }
}

static void crc_cache_save(void)
{
    if (!crc_cache || !crc_cache_dirty)
        return;

    RG_LOGI("Saving CRC cache...");
    size_t data_len = RG_MIN(8 + (crc_cache->count * sizeof(crc_cache->entries[0])), sizeof(*crc_cache));
    crc_cache_dirty = !rg_storage_write_file(RG_BASE_PATH_CACHE"/crc32.bin", crc_cache, data_len, RG_FILE_ATOMIC_WRITE);
}

static uint32_t crc_cache_calc_key(retro_file_t *file)
{
    // return ((uint64_t)rg_crc32(0, (void *)file->name, strlen(file->name)) << 33 | file->size);
    // This should be reasonably unique
    const char *path = get_file_path(file);
    return rg_crc32(0, (const uint8_t *)path, strlen(path));
}

static int crc_cache_find(retro_file_t *file)
{
    if (!crc_cache)
        return -1;

    uint32_t key = crc_cache_calc_key(file);

    for (int i = 0; i < crc_cache->count; i++)
    {
        if (crc_cache->entries[i].key == key)
            return i;
    }

    return -1;
}

static uint32_t crc_cache_lookup(retro_file_t *file)
{
    int index = crc_cache_find(file);
    if (index != -1)
        return crc_cache->entries[index].crc;
    return 0;
}

static void crc_cache_update(retro_file_t *file)
{
    if (!crc_cache)
        return;

    uint32_t key = crc_cache_calc_key(file);
    int index = crc_cache_find(file);
    if (index == -1)
    {
        if (crc_cache->count < CRC_CACHE_MAX_ENTRIES)
            index = crc_cache->count++;
        else
            index = rand() % CRC_CACHE_MAX_ENTRIES;

        RG_LOGI("Adding %08X => %08X to cache (new total: %d)",
            (int)key, (int)file->checksum, (int)crc_cache->count);
    }
    else
    {
        RG_LOGI("Updating %08X => %08X to cache (total: %d)",
            (int)key, (int)file->checksum, (int)crc_cache->count);
    }

    crc_cache->magic = CRC_CACHE_MAGIC;
    crc_cache->entries[index].key = key;
    crc_cache->entries[index].crc = file->checksum;
    crc_cache_dirty = true;

    // crc_cache_save();
}

void crc_cache_prebuild(void)
{
    if (!crc_cache)
        return;

    for (int i = 0; i < apps_count; i++)
    {
        retro_app_t *app = apps[i];

        if (!app->available)
            continue;

        bool already_open = app->initialized;
        if (!already_open)
            application_init(app);

        int64_t last_progress = 0;
        for (int j = 0; j < app->files_count; j++)
        {
            retro_file_t *file = &app->files[j];

            if (file->type != RETRO_TYPE_FILE)
                continue;
            if (!last_progress || rg_system_timer() - last_progress >= 150000)
            {
                rg_gui_draw_message(_("Scanning %s %d/%d"), app->short_name, j + 1, app->files_count);
                last_progress = rg_system_timer();
            }

            // Give up on any button press to improve responsiveness
            if (rg_input_read_gamepad())
                break;

            if (file->checksum)
                continue;

            if ((file->checksum = crc_cache_lookup(file)))
                continue;

            if ((file->checksum = crc_read_file(file, true)))
                crc_cache_update(file);
        }

        if (!already_open)
            romcache_forget(app);
        if (rg_input_read_gamepad())
            break;

        crc_cache_save();
        gui_redraw();
    }

    crc_cache_save();
}

static void tab_refresh(tab_t *tab, const char *selected)
{
    retro_app_t *app = (retro_app_t *)tab->arg;

    memset(&tab->status, 0, sizeof(tab->status));

    const char *basepath = rg_unique_string(app->paths.roms);
    const char *folder = rg_unique_string(tab->navpath ?: basepath);
    size_t items_count = 0;
    char *ext = NULL;

    if (folder == basepath)
        tab->navpath = NULL;

    if (app->files_count > 0)
    {
        // Allocate only the current folder, not a row for every ROM on the card.
        size_t rows = 0;
        for (size_t i = 0; i < app->files_count; ++i)
            if (app->files[i].folder == folder && app->files[i].type != RETRO_TYPE_INVALID)
                ++rows;
        if (!gui_resize_list(tab, rows))
            return;

        for (size_t i = 0; i < app->files_count; i++)
        {
            retro_file_t *file = &app->files[i];

            if (file->type == RETRO_TYPE_INVALID || !file->name)
                continue;

            if (file->folder != folder)
                continue;

            if (file->type == RETRO_TYPE_FOLDER)
            {
                listbox_item_t *item = &tab->listbox.items[items_count++];
                snprintf(item->text, sizeof(item->text), "[%.40s]", file->name);
                item->group = 1;
                item->arg = file;
            }
            else if (file->type == RETRO_TYPE_FILE)
            {
                listbox_item_t *item = &tab->listbox.items[items_count++];
                snprintf(item->text, sizeof(item->text), "%s", file->name);
                if ((ext = strrchr(item->text, '.')))
                    *ext = 0;
                item->group = 2;
                item->arg = file;
            }
        }
    }

    gui_resize_list(tab, items_count);
    gui_sort_list(tab);

    if (items_count == 0)
    {
        if (!app->initialized)
            snprintf(tab->empty_hint, sizeof(tab->empty_hint), "%s", _("SD read failed"));
        else
        {
            int n = snprintf(tab->empty_hint, sizeof(tab->empty_hint), _("Place roms in folder: %s"), rg_relpath(folder));
            if (n > 0 && (size_t)n + 2 < sizeof(tab->empty_hint))
            {
                tab->empty_hint[n++] = '\n';
                snprintf(tab->empty_hint + n, sizeof(tab->empty_hint) - n, _("With file extension: %s"), app->extensions);
            }
        }
    }
    else if (selected)
    {
        for (int i = 0; i < tab->listbox.length; i++)
        {
            retro_file_t *file = tab->listbox.items[i].arg;
            if (file && strcmp(file->name, selected) == 0) // file->folder == selected->folder
            {
                tab->listbox.cursor = i;
                break;
            }
        }
    }

    gui_scroll_list(tab, SCROLL_SET, tab->listbox.cursor);
}

static void event_handler(gui_event_t event, tab_t *tab)
{
    listbox_item_t *item = gui_get_selected_item(tab);
    retro_app_t *app = (retro_app_t *)tab->arg;
    retro_file_t *file = (retro_file_t *)(item ? item->arg : NULL);

    if (event == TAB_INIT)
    {
        application_init(app);
        tab->navpath = NULL;

        retro_file_t *selected = bookmark_find_by_app(BOOK_TYPE_RECENT, app);
        if (selected) // && !rg_storage_exists(get_file_path(selected)))
        {
            // rg_storage_exists can take a long time on large folders (200ms), this is much faster
            for (size_t i = 0; i < app->files_count; ++i)
            {
                retro_file_t *file = &app->files[i];
                if (selected->folder == file->folder && strcmp(selected->name, file->name) == 0)
                {
                    tab->navpath = file->folder;
                    break;
                }
            }
        }

        tab_refresh(tab, selected ? selected->name : NULL);
    }
    else if (event == TAB_DEINIT)
    {
        // The list is dropped to get the memory back; re-entering the tab reloads it from the cache,
        // which is a single file read rather than another walk of the card.
        if (app && app->initialized)
            romcache_forget(app);
    }
    else if (event == TAB_REFRESH)
    {
        tab_refresh(tab, NULL);
    }
    else if (event == TAB_ENTER || event == TAB_LEAVE || event == TAB_SCROLL)
    {
        if (event == TAB_ENTER && !app->initialized)
        {
            application_init(app);
            tab_refresh(tab, NULL);
        }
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
        {
            if (file->type == RETRO_TYPE_FOLDER)
            {
                tab->navpath = rg_unique_string(get_file_path(file));
                tab->listbox.cursor = 0;
                tab_refresh(tab, NULL);
            }
            else if (file->type == RETRO_TYPE_FILE)
            {
                application_show_file_menu(file, false);
            }
        }
    }
    else if (event == TAB_BACK)
    {
        if (tab->navpath)
        {
            const char *from = rg_basename(rg_unique_string(tab->navpath));

            tab->navpath = rg_unique_string(rg_dirname(tab->navpath));
            tab->listbox.cursor = 0;

            tab_refresh(tab, from);
        }
    }
}

bool application_path_to_file(const char *path, retro_file_t *file)
{
    RG_ASSERT_ARG(path && file);
    if (strlen(path) >= RG_PATH_MAX || !*rg_basename(path) || strstr(path, "/.") ||
        strstr(path, "//") || strchr(path, '\\'))
        return false;

    for (int i = 0; i < apps_count; ++i)
    {
        size_t baselen = strlen(apps[i]->paths.roms);
        if (strncmp(path, apps[i]->paths.roms, baselen) == 0 && path[baselen] == '/')
        {
            *file = (retro_file_t) {
                .name = rg_basename(path),
                .folder = rg_unique_string(rg_dirname(path)),
                .type = RETRO_TYPE_FILE,
                .app = apps[i],
            };
            return true;
        }
    }

    return false;
}

bool application_get_file_crc32(retro_file_t *file)
{
    uint32_t crc_tmp = 0;

    if (file == NULL)
        return false;

    if (file->checksum > 0)
        return true;

    if ((crc_tmp = crc_cache_lookup(file)))
    {
        file->checksum = crc_tmp;
    }
    else
    {
        tab_t *tab = gui_get_current_tab();
        gui_set_status(tab, NULL, "CRC32...");
        gui_redraw(); // gui_draw_status(tab);

        if ((crc_tmp = crc_read_file(file, true)))
        {
            file->checksum = crc_tmp;
            crc_cache_update(file);
        }

        gui_set_status(tab, NULL, "");
        gui_redraw(); // gui_draw_status(tab);
    }

    return file->checksum > 0;
}

static void show_file_info(retro_file_t *file, const char *rom_path)
{
    char filesize[16];
    char filecrc[16] = "Compute";
    rg_stat_t info = rg_storage_stat(rom_path);

    if (!info.exists)
    {
        rg_gui_alert(_("File not found"), file->name);
        return;
    }

    rg_gui_option_t options[] = {
        {0, _("Name"), (char *)file->name, 1, NULL},
        {0, _("Folder"), (char *)file->folder, 1, NULL},
        {0, _("Size"), filesize, 1, NULL},
        {3, _("CRC32"), filecrc, 1, NULL},
        RG_DIALOG_SEPARATOR,
        {5, _("Delete file"), NULL, 1, NULL},
        {1, _("Close"), NULL, 1, NULL},
        RG_DIALOG_END,
    };

    sprintf(filesize, "%d KB", (int)info.size / 1024);

    while (true) // We loop in case we need to update the CRC
    {
        if (file->checksum)
            sprintf(filecrc, "%08X (%d)", (int)file->checksum, file->app->crc_offset);

        switch (rg_gui_dialog(_("File properties"), options, -1))
        {
        case 3:
            application_get_file_crc32(file);
            continue;
        case 5:
            if (rg_gui_confirm(_("Delete selected file?"), 0, 0))
            {
                if (remove(rom_path) == 0)
                {
                    // Removing a bookmark can move the entry we were called with.
                    // Keep the key in independent storage until both books are updated.
                    retro_file_t key = *file;
                    key.name = rg_basename(rom_path);
                    bookmark_remove(BOOK_TYPE_FAVORITE, &key);
                    bookmark_remove(BOOK_TYPE_RECENT, &key);
                    char cache_path[RG_PATH_MAX];
                    romcache_path(key.app, cache_path, sizeof(cache_path));
                    remove(cache_path);
                    for (int i = 0; i < apps_count; ++i)
                    {
                        if (apps[i] != key.app)
                            continue;
                        tab_t *tab = gui_get_tab(i);
                        for (size_t j = 0; j < key.app->files_count; ++j)
                        {
                            retro_file_t *entry = &key.app->files[j];
                            if (entry->folder == key.folder && !strcmp(entry->name, key.name))
                                entry->type = RETRO_TYPE_INVALID;
                        }
                        if (tab->initialized)
                            gui_event(TAB_REFRESH, tab);
                        else
                            gui_set_status(tab, _("Not scanned"), "");
                    }
                    return;
                }
            }
            continue;
        default:
            return;
        }
    }
}

void application_show_file_menu(retro_file_t *file, bool advanced)
{
    if (strlen(get_file_path(file)) > ROM_PATH_LIMIT)
    {
        rg_gui_alert(_("Path too long"), _("Shorten the file or folder name."));
        return;
    }
    char rom_path[RG_PATH_MAX];
    strcpy(rom_path, get_file_path(file));
    char *sram_path = rg_emu_get_path(RG_PATH_SAVE_SRAM, rom_path);
    rg_emu_states_t *savestates = rg_emu_get_states(rom_path, 4);
    bool has_save = savestates->used > 0;
    bool has_sram = rg_storage_exists(sram_path);
    bool is_fav = bookmark_exists(BOOK_TYPE_FAVORITE, file);
    int slot = -1;

    rg_gui_option_t choices[] = {
        {0, _("Resume game"), NULL, has_save, NULL},
        {1, _("New game"), NULL, 1, NULL},
        RG_DIALOG_SEPARATOR,
        {3, is_fav ? _("Del favorite") : _("Add favorite"), NULL, 1, NULL},
        {2, _("Delete save"), NULL, has_save || has_sram, NULL},
        RG_DIALOG_SEPARATOR,
        {4, _("Properties"), NULL, 1, NULL},
        RG_DIALOG_END,
    };

    int sel = rg_gui_dialog(NULL, choices, has_save ? 0 : 1);
    switch (sel)
    {
    case 0:
        if ((slot = rg_gui_savestate_menu(_("Resume"), rom_path)) == -1)
            break;
        if (slot < 0 || slot >= 4 || !savestates->slots[slot].is_used)
        {
            rg_gui_alert(_("Resume"), _("Empty slot"));
            break;
        }
        /* fallthrough */
    case 1:
        crc_cache_save();
        gui_save_config();
        application_start(file, rom_path, slot);
        break;

    case 2:
        while (savestates->used && (slot = rg_gui_savestate_menu(_("Delete save?"), rom_path)) != -1)
        {
            if (slot < 0 || slot >= 4 || !savestates->slots[slot].is_used)
                continue;
            if (remove(savestates->slots[slot].file) != 0)
            {
                rg_gui_alert(_("Delete save"), _("Could not save changes."));
                break;
            }
            remove(savestates->slots[slot].preview);
            savestates->slots[slot].is_used = false;
            --savestates->used;
            if (rg_emu_get_last_used_slot(rom_path) == slot)
            {
                uint8_t latest = 0xFF;
                for (int i = 0; i < 4; ++i)
                    if (savestates->slots[i].is_used &&
                        (latest == 0xFF || savestates->slots[i].mtime > savestates->slots[latest].mtime))
                        latest = i;
                char *marker = rg_emu_get_path(RG_PATH_SAVE_STATE + 0xFF, rom_path);
                if (latest == 0xFF)
                    remove(marker);
                else if (!rg_storage_write_file(marker, &latest, sizeof(latest), RG_FILE_ATOMIC_WRITE))
                    RG_LOGW("Could not update last save slot");
                free(marker);
            }
            file->missing_cover = 0;
            gui_set_preview(gui_get_current_tab(), NULL);
        }
        if (has_sram && rg_gui_confirm(_("Delete sram file?"), 0, 0))
        {
            remove(sram_path);
        }
        break;

    case 3:
        if (!(is_fav ? bookmark_remove(BOOK_TYPE_FAVORITE, file) : bookmark_add(BOOK_TYPE_FAVORITE, file)))
            rg_gui_alert(_("Favorites"), _("Could not save changes."));
        break;

    case 4:
        show_file_info(file, rom_path);
        break;

    default:
        break;
    }

    free(sram_path);
    free(savestates);

    // gui_redraw();
}

static void application(const char *desc, const char *name, const char *exts, const char *part, uint16_t crc_offset)
{
    RG_ASSERT_ARG(desc && name && exts && part);

    if (!rg_system_have_app(part))
    {
        RG_LOGI("Application '%s' (%s) not present, skipping", desc, part);
        return;
    }

    retro_app_t *app = calloc(1, sizeof(retro_app_t));
    apps[apps_count++] = app;

    snprintf(app->description, sizeof(app->description), "%s", desc);
    snprintf(app->short_name, sizeof(app->short_name), "%s", name);
    snprintf(app->partition, sizeof(app->partition), "%s", part);
    snprintf(app->extensions, sizeof(app->extensions), " %s ", exts);
    snprintf(app->paths.covers, RG_PATH_MAX, RG_BASE_PATH_COVERS "/%s", app->short_name);
    snprintf(app->paths.saves, RG_PATH_MAX, RG_BASE_PATH_SAVES "/%s", app->short_name);
    snprintf(app->paths.roms, RG_PATH_MAX, RG_BASE_PATH_ROMS "/%s", app->short_name);
    app->available = rg_system_have_app(app->partition);
    app->crc_offset = crc_offset;

    gui_add_tab(app->short_name, app->description, app, event_handler)->supports_preview = true;
}

void applications_init(void)
{
    application("Nintendo Entertainment System", "nes", "nes fc fds nsf zip", "retro-core", 16);
    application("Super Nintendo", "snes", "smc sfc zip", "retro-core", 0);
    application("Nintendo Gameboy", "gb", "gb gbc zip", "retro-core", 0);
    application("Nintendo Gameboy Color", "gbc", "gbc gb zip", "retro-core", 0);
    application("Nintendo Gameboy Advance", "gba", "gba zip", "gbsp", 0);
    application("Nintendo Game & Watch", "gw", "gw", "retro-core", 0);
    // application("Sega SG-1000", "sg1", "sms sg sg1", "retro-core", 0);
    application("Sega Master System", "sms", "sms sg zip", "retro-core", 0);
    application("Sega Game Gear", "gg", "gg zip", "retro-core", 0);
    application("Sega Mega Drive", "md", "md gen bin zip", "gwenesis", 0);
    application("Coleco ColecoVision", "col", "col rom zip", "retro-core", 0);
    application("NEC PC Engine", "pce", "pce zip", "retro-core", 0);
    application("Atari Lynx", "lnx", "lnx zip", "retro-core", 64);
    application("Sinclair ZX Spectrum 48K", "spectrum", "sna z80", "retro-legacy", 0);
    application("Atari 2600", "a26", "a26 bin", "retro-legacy", 0);
    application("Atari 7800", "a78", "a78", "retro-legacy", 0);
    // application("Atari 2600", "a26", "a26 zip", "stella-go", 0);
    // application("Neo Geo Pocket Color", "ngp", "ngp ngc zip", "ngpocket-go", 0);
    application("DOOM", "doom", "wad zip", "prboom-go", 0);
    application("Sony PlayStation", "psx", "cue m3u chd pbp iso img bin mdf", "psx", 0);
    application("MSX", "msx", "rom mx1 mx2 dsk", "fmsx", 0);

    // Special app to bootstrap native esp32 binaries from the SD card
    // application("Bootstrap", "apps", "bin elf", "bootstrap", 0);

    if (!rg_system_get_app()->lowMemoryMode)
        crc_cache_init();

    // Tell each tab how many games it holds, from the cache header alone. This is why a tab no
    // longer sits on "Loading..." until it is opened: the count is known before any scanning.
    for (int i = 0; i < apps_count; i++)
    {
        retro_app_t *app = apps[i];
        tab_t *tab = gui_get_tab(i);
        char status[32];

        app->cached_count = romcache_peek_count(app);

        if (!tab)
            continue;

        if (app->cached_count > 0)
            snprintf(status, sizeof(status), _("%d games"), app->cached_count);
        else if (app->cached_count == 0)
            snprintf(status, sizeof(status), "%s", _("No games"));
        else
            snprintf(status, sizeof(status), "%s", _("Not scanned"));

        gui_set_status(tab, status, "");
    }
}

void applications_forget_lists(void)
{
    for (int i = 0; i < apps_count; i++)
    {
        romcache_forget(apps[i]);
        apps[i]->cached_count = -1;
    }

    if (crc_cache) crc_cache->count = 0;
    crc_cache_dirty = false;
}

/**
 * Rescan every rom folder and rewrite the caches.
 *
 * This is the "Scan Game List" menu action, and the answer to "I copied new games onto the card":
 * it does not trust the cached folder timestamps, it walks everything.
 */
void applications_scan_all(void)
{
    int total = 0;

    for (int i = 0; i < apps_count; i++)
    {
        retro_app_t *app = apps[i];
        char status[32];

        if (!app->available)
            continue;

        // Give up on any button press, like the CRC prebuild does, so a big card is never a trap
        if (rg_input_read_gamepad())
            break;

        rg_storage_mkdir(app->paths.roms);
        if (!application_scan(app, true))
        {
            gui_set_status(gui_get_tab(i), _("SD read failed"), "");
            continue;
        }
        total += app->files_count;

        if (app->files_count > 0)
            snprintf(status, sizeof(status), _("%d games"), (int)app->files_count);
        else
            snprintf(status, sizeof(status), "%s", _("No games"));
        gui_set_status(gui_get_tab(i), status, "");

        // Discard rows alongside their snapshot before another progress
        // screen or wake event can redraw pointers from the previous scan.
        gui_deinit_tab(gui_get_tab(i));
        if (app->cached)
            romcache_forget(app);
    }

    rg_storage_commit();
    rg_gui_draw_message(_("Found %d games"), total);
    rg_task_delay(900);

    // Kick every tab so the next entry picks up the new lists
    gui_invalidate();
}
