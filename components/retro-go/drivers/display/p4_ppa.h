// P4 scaler fast path. Preserve the software renderer for unsupported geometry
// and nearest-neighbour filtering; SRM uses bilinear filtering and 1/16 steps.
#include "driver/ppa.h"
#include "esp_heap_caps.h"
#include <string.h>
#include "p4_scale_geometry.h"

static ppa_client_handle_t ppa_scaler;
static rg_surface_t ppa_surface;
static size_t ppa_capacity;
static bool ppa_unavailable;
static void *ppa_input;
static size_t ppa_input_capacity;
#ifdef RG_P4_SELFTEST
static unsigned ppa_completed;
#endif

static bool p4_scaler_buffer(void **buffer, size_t *capacity, size_t size)
{
    size = (size + 63) & ~(size_t)63;
    // Bound retained scratch space, particularly when a custom zoom is used.
    if (size > 4 * 1024 * 1024)
        return false;
    if (*capacity < size)
    {
        free(*buffer);
        *buffer = heap_caps_aligned_alloc(64, size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        *capacity = *buffer ? size : 0;
    }
    return *buffer != NULL;
}

static bool p4_scale_into(const rg_surface_t *source, int width, int height, bool scan_order,
                          void *output, size_t capacity)
{
    int scale_x = p4_scale_factor(source->width, width);
    int scale_y = p4_scale_factor(source->height, height);
    bool indexed = source->format == RG_PIXEL_PAL565_BE || source->format == RG_PIXEL_PAL565_LE;
    if (ppa_unavailable || !source->data || !scale_x || !scale_y || source->offset < 0 ||
        (!indexed && source->format != RG_PIXEL_565_LE && source->format != RG_PIXEL_565_BE) ||
        source->stride < source->width * (indexed ? 1 : 2) ||
        (!indexed && (source->stride % 2 || source->offset % 2)) ||
        (indexed && !source->palette) || (!scan_order && width == source->width && height == source->height))
        return false;
    if (!output)
    {
        if (!p4_scaler_buffer(&ppa_surface.data, &ppa_capacity, (size_t)width * height * 2))
            return false;
        output = ppa_surface.data;
        capacity = ppa_capacity;
    }
    if (!ppa_scaler)
    {
        const ppa_client_config_t config = {.oper_type = PPA_OPERATION_SRM, .max_pending_trans_num = 1};
        if (ppa_register_client(&config, &ppa_scaler) != ESP_OK)
        {
            ppa_unavailable = true;
            return false;
        }
        RG_LOGI("P4 PPA hardware scaler ready");
    }
    const void *input = (const uint8_t *)source->data + source->offset;
    int input_width = source->stride / 2;
    int input_x = 0;
    bool byte_swap = source->format == RG_PIXEL_565_BE;
    if (indexed)
    {
        if (!p4_scaler_buffer(&ppa_input, &ppa_input_capacity,
                              (size_t)source->width * source->height * 2))
            return false;
        // Expand at SOURCE resolution. SRM then performs interpolation and
        // scaling without the CPU palette lookup/filter work per output pixel.
        // Keep palette byte order and let PPA swap BE input in hardware.
        for (int y = 0; y < source->height; ++y)
        {
            const uint8_t *row = (const uint8_t *)input + y * source->stride;
            uint16_t *dest = (uint16_t *)ppa_input + y * source->width;
            int x = 0;
            // Write pairs to PSRAM for the common even-width rasters. Odd
            // rows may begin on a halfword boundary and use the scalar path.
            if (!((uintptr_t)dest & 3))
            {
                uint16_t *aligned = __builtin_assume_aligned(dest, 4);
                for (; x + 1 < source->width; x += 2)
                {
                    uint32_t pair = source->palette[row[x]] | ((uint32_t)source->palette[row[x + 1]] << 16);
                    memcpy(aligned + x, &pair, sizeof(pair));
                }
            }
            for (; x < source->width; ++x)
                dest[x] = source->palette[row[x]];
        }
        input = ppa_input;
        input_width = source->width;
        byte_swap = source->format == RG_PIXEL_PAL565_BE;
    }
    else
    {
        // IDF writes back whole input rows before DMA. Describe a horizontal
        // crop in the block so that writeback ends at the real row boundary.
        const int x_bytes = source->offset % source->stride;
        if (source->width <= input_width - x_bytes / 2)
        {
            input = (const uint8_t *)input - x_bytes;
            input_x = x_bytes / 2;
        }
    }
    const ppa_srm_oper_config_t operation = {
        .in = {.buffer = input,
               .pic_w = input_width, .pic_h = source->height,
               .block_w = source->width, .block_h = source->height,
               .block_offset_x = input_x,
               .srm_cm = PPA_SRM_COLOR_MODE_RGB565},
        .out = {.buffer = output, .buffer_size = capacity,
                .pic_w = scan_order ? height : width, .pic_h = scan_order ? width : height,
                .srm_cm = PPA_SRM_COLOR_MODE_RGB565},
        // CCW rotation followed by a horizontal mirror starts at the logical
        // bottom-right pixel and advances up each column in GRAM scan order.
        .rotation_angle = scan_order ? PPA_SRM_ROTATION_ANGLE_90 : PPA_SRM_ROTATION_ANGLE_0,
        .mirror_x = scan_order,
        .scale_x = scale_x / 16.0f, .scale_y = scale_y / 16.0f,
        .byte_swap = byte_swap,
        .mode = PPA_TRANS_MODE_BLOCKING,
    };
    const bool completed = ppa_do_scale_rotate_mirror(ppa_scaler, &operation) == ESP_OK;
#ifdef RG_P4_SELFTEST
    ppa_completed += completed;
#endif
    return completed;
}

static const rg_surface_t *p4_scale_frame(const rg_surface_t *source, int width, int height)
{
    if (!p4_scale_into(source, width, height, false, NULL, 0))
        return NULL;
    ppa_surface.width = width;
    ppa_surface.height = height;
    ppa_surface.stride = width * 2;
    ppa_surface.format = RG_PIXEL_565_LE;
    return &ppa_surface;
}

static void p4_scaler_deinit(void)
{
    if (ppa_scaler)
        ppa_unregister_client(ppa_scaler);
    ppa_scaler = NULL;
    free(ppa_surface.data);
    free(ppa_input);
    ppa_input = NULL;
    ppa_input_capacity = 0;
    ppa_surface = (rg_surface_t){0};
    ppa_capacity = 0;
    ppa_unavailable = false;
}
