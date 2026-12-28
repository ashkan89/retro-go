#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

// Retro-Go logical key masks. Nestopia uses its original NES mask and disk
// side parser. Keep manifests bounded and reject partial or unordered events.
typedef struct
{
    unsigned frame;
    uint16_t keys;
} rg_replay_event_t;

typedef struct
{
    unsigned seconds, warmup, count, next;
    uint16_t keys;
    enum { RG_REPLAY_NORMAL, RG_REPLAY_NO_LCD, RG_REPLAY_NO_AUDIO, RG_REPLAY_CORE, RG_REPLAY_UNPROFILED } mode;
    rg_replay_event_t events[1024];
} rg_replay_t;

static inline bool rg_replay_load(rg_replay_t *r, FILE *file)
{
    char line[128];
    r->seconds = 60;
    r->warmup = 10;
    while (fgets(line, sizeof(line), file))
    {
        char key[16], extra, value[16];
        if (!strchr(line, '\n') && !feof(file))
            return false;
        if (sscanf(line, "%15s", key) != 1 || key[0] == '#')
            continue;
        if (!strcmp(key, "frame"))
        {
            unsigned frame, mask;
            int side;
            if (sscanf(line, "%*s %u %x %d %c", &frame, &mask, &side, &extra) != 3 ||
                frame > 1000000 || mask > UINT16_MAX || (mask & 0xc0) || side != -1 ||
                r->count == 1024 || (r->count && r->events[r->count - 1].frame >= frame))
                return false;
            r->events[r->count++] = (rg_replay_event_t){frame, mask};
        }
        else if (!strcmp(key, "mode"))
        {
            static const char *names[] = {"normal", "no-lcd", "no-audio", "core", "unprofiled"};
            if (sscanf(line, "%*s %15s %c", value, &extra) != 1)
                return false;
            unsigned i = 0;
            while (i < 5 && strcmp(value, names[i]))
                ++i;
            if (i == 5)
                return false;
            r->mode = i;
        }
        else if (!strcmp(key, "warmup") || !strcmp(key, "seconds"))
        {
            unsigned count;
            if (sscanf(line, "%*s %u %c", &count, &extra) != 1 || count > 3600)
                return false;
            if (key[0] == 'w')
                r->warmup = count;
            else if (count)
                r->seconds = count;
            else
                return false;
        }
        else
            return false;
    }
    return !ferror(file);
}

static inline uint16_t rg_replay_keys(rg_replay_t *r, unsigned frame)
{
    while (r->next < r->count && r->events[r->next].frame <= frame)
        r->keys = r->events[r->next++].keys;
    return r->keys;
}
