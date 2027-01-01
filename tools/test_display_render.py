"""Run the production display renderer against known RGB565/palette surfaces."""
import argparse
import os
from pathlib import Path
import subprocess
import tempfile

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('--cc', default='cc')
args = parser.parse_args()
root = Path(__file__).resolve().parents[1]
source = (root / 'components/retro-go/rg_display.c').read_text()
start = source.index('#if CONFIG_IDF_TARGET_ESP32P4\nstatic void record_ppa_transfer(')
end = source.index('static void update_viewport_scaling(', start)
viewport_end = source.index('#if CONFIG_IDF_TARGET_ESP32P4 && defined(RG_P4_SELFTEST)', end)
i80_source = (root / 'components/retro-go/drivers/display/lcd_i80.h').read_text()
pack_start = i80_source.index('static void lcd_pack_scan_order(')
present_end = i80_source.index('static void lcd_init(', pack_start)
code = r'''
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <assert.h>
#if CONFIG_IDF_TARGET_ESP32P4
#define p4_copy_rgb565_be p4_uninstrumented_copy_rgb565_be
#include "drivers/display/p4_pixels.h"
#include "drivers/display/p4_scale_geometry.h"
#include "rg_pixels.h"
#undef p4_copy_rgb565_be
#define RG_DISPLAY_PPA_VIEWPORT 1
#endif
#define IRAM_ATTR
#define RG_LOGI(...) ((void)0)
#define RG_MIN(a,b) ((a)<(b)?(a):(b))
#define RG_SCREEN_WIDTH 480
#define RG_SCREEN_HEIGHT 320
#define RG_PIXEL_PALETTE 0x80
#define RG_PIXEL_565_BE 1
#define RG_PIXEL_565_LE 2
#define RG_PIXEL_PAL565_BE (RG_PIXEL_PALETTE|RG_PIXEL_565_BE)
#define RG_PIXEL_PAL565_LE (RG_PIXEL_PALETTE|RG_PIXEL_565_LE)
#if RG_SCREEN_DRIVER == 2
#define LCD_PIXEL_FORMAT RG_PIXEL_565_LE
#define LCD_SWAP_PIXEL_FORMAT RG_PIXEL_565_BE
#define LCD_SWAP_PALETTE_FORMAT RG_PIXEL_PAL565_BE
#else
#define LCD_PIXEL_FORMAT RG_PIXEL_565_BE
#define LCD_SWAP_PIXEL_FORMAT RG_PIXEL_565_LE
#define LCD_SWAP_PALETTE_FORMAT RG_PIXEL_PAL565_LE
#endif
#define RG_DISPLAY_FILTER_BOTH 3
#define RG_DISPLAY_FILTER_HORIZ 1
#define RG_DISPLAY_FILTER_VERT 2
#define RG_DISPLAY_SCALING_FIT 1
#define RG_DISPLAY_SCALING_FULL 2
#define RG_DISPLAY_SCALING_ZOOM 3
#define FLOAT_TO_INT(x) ((int)((x) + 0.1f))
#define RG_PIXEL_GET_SIZE(f) ((f)&RG_PIXEL_PALETTE ? 1 : 2)
#define RG_SCREEN_PARTIAL_UPDATES partial_updates
#define LCD_BUFFER_LENGTH (480*4)
static int lcd_buffer_pixels = LCD_BUFFER_LENGTH;
#define LINE_IS_REPEATED(y) (map_viewport_to_source_y[y] == map_viewport_to_source_y[(y)-1])
typedef struct { int width,height,format,stride,offset; void *data; uint16_t *palette; } rg_surface_t;
static struct { int filter, scaling; double custom_zoom; } config = {3};
static bool hardware_enabled;
#if CONFIG_IDF_TARGET_ESP32P4
static int source_releases;
static size_t swapped_pixels;
static rg_surface_t *borrowed_source;
static void release_display_source(void) {
    ++source_releases;
    // Simulate a producer reusing its descriptor immediately on release.
    borrowed_source->data = NULL;
}
#endif
#if CONFIG_IDF_TARGET_ESP32P4
// PPA's real pixel math/endian handling is checked on the device. This stub
// isolates the renderer's hardware-surface row selection and SPI byte order.
static const rg_surface_t *p4_scale_frame(const rg_surface_t *s,int w,int h) {
    if (!hardware_enabled) return NULL;
    static uint16_t pixels[480*320];
    static rg_surface_t out;
    for(int y=0;y<h;++y) for(int x=0;x<w;++x) {
        const uint8_t *p=(const uint8_t*)s->data+s->offset+(y*s->height/h)*s->stride;
        uint16_t v;
        if(s->format&RG_PIXEL_PALETTE) v=s->palette[p[x*s->width/w]];
        else memcpy(&v,p+(x*s->width/w)*2,2);
        if(s->format==RG_PIXEL_565_BE || s->format==(RG_PIXEL_PALETTE|RG_PIXEL_565_BE)) v=(v<<8)|(v>>8);
        pixels[y*w+x]=v;
    }
    out=(rg_surface_t){.width=w,.height=h,.format=2,.stride=w*2,.data=pixels}; return &out;
}
static void p4_copy_rgb565_be(uint16_t *d,const uint16_t *s,size_t n) {
    swapped_pixels += n;
    while(n--) { uint16_t p=*s++; *d++=(p<<8)|(p>>8); }
}
#endif
static struct {
    struct { bool filter_x, filter_y; int left, top, width, height; float step_x, step_y; } viewport;
    struct { int width, height; struct { int left, top; } margins; } screen;
    struct { int width, height, logical_width; } source;
} display;
static struct { int fullFrames, partFrames; long busyTime; } counters;
static struct { uint32_t ppaTimeUs, drainTimeUs, ppaTransfers, ppaFallbacks; } transfer_stats;
static int16_t map_viewport_to_source_x[481], map_viewport_to_source_y[321];
static uint32_t screen_line_checksum[321];
#if RG_SCREEN_DRIVER == 2
static int scan_source_format;
static bool scan_source_valid;
#endif
static void invalidate_display_rows(int top, int count) {
    memset(screen_line_checksum + top, 0, count * sizeof(*screen_line_checksum));
#if RG_SCREEN_DRIVER == 2
    scan_source_valid = false;
#endif
}
static uint16_t horizontal_blend_columns[480];
static int horizontal_blend_count;
static bool partial_updates;
static uint16_t result[480*320];
static int out_pos, send_count, pixels_sent, window_count;
static unsigned hashed_bytes;
static long rg_system_timer(void) { return 0; }
static uint32_t rg_hash(const void *data, int size) {
    hashed_bytes += size;
    const uint8_t *p = data; uint32_t h = 2166136261u;
    while (size--) h = (h ^ *p++) * 16777619u;
    return h;
}
static unsigned blend_pixels(unsigned a, unsigned b) { return (a + b) / 2; }
#if RG_SCREEN_DRIVER != 2
static uint16_t dma_buffer[LCD_BUFFER_LENGTH];
static int dma_buffer_requests;
static uint16_t *lcd_get_buffer(int size) { ++dma_buffer_requests; return dma_buffer; }
static void lcd_set_window(int l, int t, int w, int h) { out_pos = t*w+l; ++window_count; }
static void lcd_send_buffer(uint16_t *data, size_t count) {
    if (count) { memcpy(result+out_pos, data, count*2); out_pos += count; ++send_count; pixels_sent += count; }
}
#endif
static int draw_on_screen_display(int end, bool *wrote_to_panel) { return 0; }
'''
code += r'''
#if RG_SCREEN_DRIVER == 2
#define I80_FRAME_PIXELS (RG_SCREEN_WIDTH * RG_SCREEN_HEIGHT)
#define I80_BUFFER_COUNT 2
#define I80_DMA_ALIGN 64
#define ESP_CACHE_MSYNC_FLAG_DIR_C2M 0
#define ESP_ERROR_CHECK(expr) assert((expr) == 0)
static uint16_t lcd_render_pixels[480*320];
static uint16_t scan0[480*320], scan1[480*320], tail0[32], tail1[32];
static uint16_t *lcd_scan_buffers[] = {scan0, scan1};
static uint16_t *lcd_buffers[] = {tail0, tail1};
static unsigned lcd_next_buffer, lcd_next_scan_buffer;
static int panel_left, panel_top, panel_width, panel_height;
static int ppa_scans, writebacks;
static bool ppa_unavailable;
static bool p4_scale_into(const rg_surface_t *source, int width, int height, bool scan_order,
                          void *output, size_t capacity) {
    assert(scan_order && capacity >= width * height * 2);
    const rg_surface_t *scaled = p4_scale_frame(source, width, height);
    if (!scaled) return false;
    uint16_t *out = output;
    const uint16_t *in = scaled->data;
    for (int x = width - 1; x >= 0; --x)
        for (int y = height - 1; y >= 0; --y)
            *out++ = in[y * width + x];
    ++ppa_scans;
    return true;
}
static void lcd_sync(void) {}
static void lcd_set_address_order(bool scan_order) { assert(scan_order); }
static int esp_cache_msync(const void *address, size_t bytes, unsigned flags) {
    assert(bytes > 0 && bytes % I80_DMA_ALIGN == 0);
    ++writebacks;
    return 0;
}
static void lcd_set_address_window(int left, int top, int width, int height) {
    assert(left >= 0 && left + width <= RG_SCREEN_HEIGHT);
    assert(top >= 0 && top + height <= RG_SCREEN_WIDTH);
    panel_left = left; panel_top = top; panel_width = width; panel_height = height;
    out_pos = 0;
    ++window_count;
}
static void lcd_send_buffer(uint16_t *data, size_t count) {
    if (!count) return;
    if (data == scan0 || data == scan1)
        assert(count * sizeof(*data) % I80_DMA_ALIGN == 0);
    else
        assert(data == lcd_buffers[lcd_next_buffer] && count * sizeof(*data) < I80_DMA_ALIGN);
    for (size_t i = 0; i < count; ++i, ++out_pos) {
        assert(out_pos < panel_width * panel_height);
        int x = RG_SCREEN_WIDTH - 1 - (panel_top + out_pos / panel_width);
        int y = RG_SCREEN_HEIGHT - 1 - (panel_left + out_pos % panel_width);
        result[y * display.viewport.width + x] = data[i];
    }
    lcd_next_buffer = (lcd_next_buffer + 1) % I80_BUFFER_COUNT;
    ++send_count;
    pixels_sent += count;
}
'''
code += i80_source[pack_start:present_end] + '#endif\n'
code += source[start:end]
code += source[end:viewport_end]
code += r'''
int main(void) {
    static uint8_t data[480*324*2];
    uint16_t palette[256];
    for (int i = 0; i < 256; ++i) palette[i] = i * 211;
    int widths[] = {160, 162, 256, 300, 320, 480};
    for (int accelerated = 0; accelerated <= CONFIG_IDF_TARGET_ESP32P4; ++accelerated)
    for (int wi = 0; wi < sizeof(widths) / sizeof(widths[0]); ++wi)
    for (int format = 1; format <= 4; ++format)
    for (int scale = 1; scale <= 2; ++scale)
    for (int partial = 0; partial <= 1; ++partial) {
        int w = widths[wi], h = 240, src_w = w / scale;
        hardware_enabled = accelerated;
        int pixel_size = format >= 3 ? 1 : 2;
        rg_surface_t surface = {.width=src_w,.height=h/2,
            .format = format >= 3 ? RG_PIXEL_PALETTE|(format-2) : format,
            .stride = src_w*pixel_size + 8, .offset = 16, .data = data, .palette = palette};
        for (size_t i = 0; i < sizeof(data); ++i) data[i] = i * 17 + i / 13;
        display.viewport.width = w; display.viewport.height = h;
        display.viewport.step_x = 1.f / scale; display.viewport.step_y = 0.5f;
        for (int x = 0; x <= w; ++x) map_viewport_to_source_x[x] = x/scale;
        for (int y = 0; y <= h; ++y) map_viewport_to_source_y[y] = y/2;
        partial_updates = partial;
        invalidate_display_rows(0, 320);
        memset(result, 0, sizeof(result)); send_count = window_count = 0;
        assert(write_update(&surface, NULL));
        assert(window_count == 1);
        for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            uint8_t *p = data + surface.offset + (y/2)*surface.stride + (x/scale)*pixel_size;
            uint16_t expected;
            if (format >= 3) {
                expected = palette[*p];
                if (surface.format == LCD_SWAP_PALETTE_FORMAT) expected = __builtin_bswap16(expected);
            } else {
                memcpy(&expected, p, 2);
                if (format == LCD_SWAP_PIXEL_FORMAT) expected = __builtin_bswap16(expected);
            }
            assert(result[y*w+x] == expected);
        }
        if (partial) {
            send_count = 0;
            assert(!write_update(&surface, NULL));
            assert(send_count == 0);
            pixels_sent = 0;
            memset(data + surface.offset + 7 * surface.stride, 0, src_w * pixel_size);
            assert(write_update(&surface, NULL));
            assert(pixels_sent == (RG_SCREEN_DRIVER == 2 && accelerated ? h : 2) * w);
            for (int y = 14; y < 16; ++y)
                for (int x = 0; x < w; ++x)
                    assert(result[y * w + x] == 0);
            if (format >= 3) {
                palette[0] = 0x1234;
                assert(write_update(&surface, NULL));
                assert(result[14*w] == (surface.format == LCD_SWAP_PALETTE_FORMAT ? 0x3412 : 0x1234));
                assert(!write_update(&surface, NULL));
                palette[0] = 0;
            }
        }
    }
    // Same pixel bytes can have different wire colors. Exercise a partial
    // redraw starting on a repeated row and the filter's clean neighbors.
    hardware_enabled = false;
    partial_updates = true;
    display.viewport.width = 320; display.viewport.height = 6;
    display.viewport.step_x = 0.5f; display.viewport.step_y = 0.5f;
    for (int x = 0; x <= 320; ++x) map_viewport_to_source_x[x] = x/2;
    for (int y = 0; y <= 6; ++y) map_viewport_to_source_y[y] = y/2;
    uint16_t rows[3][160];
    for (int y = 0; y < 3; ++y)
        for (int x = 0; x < 160; ++x) rows[y][x] = 100 + 20*y;
    rg_surface_t small = {.width=160,.height=3,.format=LCD_PIXEL_FORMAT,.stride=320,.data=rows};
    invalidate_display_rows(0, 6);
    hashed_bytes = 0;
    assert(write_update(&small, NULL) && hashed_bytes == sizeof(rows));
    assert(!write_update(&small, NULL));
    result[320] = 0;
    invalidate_display_rows(1, 1);
    pixels_sent = 0;
    assert(write_update(&small, NULL) && result[320] == 100 && pixels_sent == 320);
    small.format = LCD_SWAP_PIXEL_FORMAT;
    assert(write_update(&small, NULL) && result[320] == __builtin_bswap16(100));
    small.format = LCD_PIXEL_FORMAT;
    display.viewport.height = 5;
    map_viewport_to_source_y[5] = 3;
    display.viewport.filter_y = true;
    assert(write_update(&small, NULL) && result[320] == 110);
    rows[1][0] = 200;
    assert(write_update(&small, NULL) && result[320] == 150 && result[960] == 170);
    assert(!write_update(&small, NULL));
    display.viewport.filter_y = false;
#if CONFIG_IDF_TARGET_ESP32P4
#if RG_SCREEN_DRIVER != 2
    // At 2x scale a clean indexed frame needs only one hash of each
    // 160-byte source row on both P4 revisions. It never takes a SPI staging buffer.
    static uint16_t indexed_pixels[120][80];
    memset(indexed_pixels, 42, sizeof(indexed_pixels));
    rg_surface_t indexed = {.width=160,.height=120,.format=LCD_SWAP_PALETTE_FORMAT,
        .stride=160,.data=indexed_pixels,.palette=palette};
    display.viewport.width = 320; display.viewport.height = 240;
    display.viewport.step_x = display.viewport.step_y = 0.5f;
    for (int x = 0; x <= 320; ++x) map_viewport_to_source_x[x] = x/2;
    for (int y = 0; y <= 240; ++y) map_viewport_to_source_y[y] = y/2;
    invalidate_display_rows(0, 240);
    assert(write_update(&indexed, NULL));
    int buffers_before = dma_buffer_requests;
    hashed_bytes = 0;
    assert(!write_update(&indexed, NULL));
    assert(hashed_bytes == sizeof(indexed_pixels) && dma_buffer_requests == buffers_before);

    // PPA outputs an odd-width viewport. Redraw a row starting at an odd
    // pixel offset and send only that row from the aligned SPI buffer base.
    uint16_t odd_pixels[7*4];
    for (int i = 0; i < 7*4; ++i) odd_pixels[i] = i + 1;
    rg_surface_t odd = {.width=7,.height=4,.format=RG_PIXEL_565_LE,.stride=14,.data=odd_pixels};
    hardware_enabled = true;
    display.viewport.width = 9; display.viewport.height = 8;
    display.viewport.step_x = 7.0f/9; display.viewport.step_y = 0.5f;
    invalidate_display_rows(0, 8);
    assert(write_update(&odd, NULL));
    swapped_pixels = 0;
    int requests_before = dma_buffer_requests;
    assert(!write_update(&odd, NULL));
    assert(swapped_pixels == 0 && dma_buffer_requests == requests_before);
    invalidate_display_rows(3, 1);
    memset(result + 27, 0, 9 * sizeof(*result));
    assert(write_update(&odd, NULL) && swapped_pixels == 9);
    for (int x = 0; x < 9; ++x)
        assert(result[27 + x] == __builtin_bswap16(odd_pixels[7 + x*7/9]));
#endif
    rg_surface_t surface = {.width=160,.height=120,.format=RG_PIXEL_565_LE,.stride=320,.data=data};
    borrowed_source = &surface;
    display.viewport.width = 320; display.viewport.height = 240;
    partial_updates = false;
    bool released = false;
    hardware_enabled = true;
    assert(write_update(&surface, &released));
    assert(released && source_releases == 1 && !surface.data);
    surface.data = data;
    released = false;
    hardware_enabled = false;
    display.viewport.step_x = display.viewport.step_y = 0.5f;
    for (int x = 0; x <= 320; ++x) map_viewport_to_source_x[x] = x/2;
    for (int y = 0; y <= 240; ++y) map_viewport_to_source_y[y] = y/2;
    assert(write_update(&surface, &released));
#if RG_SCREEN_DRIVER == 2
    assert(released && source_releases == 2 && !surface.data);
#else
    assert(!released && source_releases == 1 && surface.data == data);
#endif
#endif
#if RG_SCREEN_DRIVER == 2
    // Nearest-neighbour resizing still accelerates the 1:1 transpose of its
    // software-rendered result. An accelerated transform skips CPU writeback.
    hardware_enabled = true;
    config.filter = 0;
    rg_surface_t nearest = {.width=160,.height=120,.format=RG_PIXEL_565_LE,.stride=320,.data=data};
    int scans_before = ppa_scans, writebacks_before = writebacks;
    assert(write_update(&nearest, NULL));
    assert(ppa_scans == scans_before + 1 && writebacks == writebacks_before);

    // Invalidate a directly painted row and replay otherwise identical source.
    config.filter = RG_DISPLAY_FILTER_BOTH;
    partial_updates = true;
    assert(write_update(&nearest, NULL));
    assert(!write_update(&nearest, NULL));
    invalidate_display_rows(2, 1);
    assert(write_update(&nearest, NULL));
#endif
#if CONFIG_IDF_TARGET_ESP32P4
    // Exercise the production crop map and renderer together. A crop of 3
    // output pixels at 2x zoom starts at a fractional source coordinate.
    uint16_t crop_pixels[8][12];
    for (int y = 0; y < 8; ++y)
        for (int x = 0; x < 12; ++x)
            crop_pixels[y][x] = 1 + y * 12 + x;
    display.screen.width = 8;
    display.screen.height = 4;
    hardware_enabled = true;
    partial_updates = false;
    config.filter = 0;
    for (int zoom = 0; zoom <= 1; ++zoom) {
        rg_surface_t cropped = {.width=zoom ? 7 : 12, .height=zoom ? 5 : 8,
            .format=LCD_PIXEL_FORMAT, .stride=sizeof(crop_pixels[0]), .data=crop_pixels};
        display.source.width = cropped.width;
        display.source.height = cropped.height;
        config.scaling = zoom ? RG_DISPLAY_SCALING_ZOOM : 0;
        config.custom_zoom = 2;
        update_viewport_scaling();
        assert(write_update(&cropped, NULL));
        const int pitch = RG_SCREEN_DRIVER == 2 ? display.viewport.width : 8;
        for (int y = 0; y < 4; ++y)
            for (int x = 0; x < 8; ++x)
                assert(result[y * pitch + x] == crop_pixels[zoom ? (y + 3) / 2 : y + 2]
                                                          [zoom ? (x + 3) / 2 : x + 2]);
    }
    config.filter = RG_DISPLAY_FILTER_BOTH;
    config.scaling = RG_DISPLAY_SCALING_FIT;
    update_viewport_scaling();
    assert(!display.viewport.filter_x && !display.viewport.filter_y);

    // PSX supplies the full horizontal pixel grid and a 320-pixel layout.
    static uint16_t wide[640 * 240];
    for (int i = 0; i < 640 * 240; ++i) wide[i] = i * 17 + 1;
    display.screen.width = 480;
    display.screen.height = 320;
    display.source.height = 240;
    display.source.logical_width = 320;
    for (int width = 512; width <= 640; width += 128) {
        rg_surface_t psx = {.width=width, .height=240, .format=RG_PIXEL_565_LE,
                            .stride=width*2, .data=wide};
        display.source.width = width;
        config.filter = RG_DISPLAY_FILTER_BOTH;
        config.scaling = RG_DISPLAY_SCALING_FIT;
        update_viewport_scaling();
        assert(display.viewport.width == (width == 512 ? 416 : 400));
        assert(display.viewport.height == (width == 512 ? 315 : 300));
        assert(p4_scale_factor(width, display.viewport.width));
        config.scaling = RG_DISPLAY_SCALING_FULL;
        update_viewport_scaling();
        assert(display.viewport.width == 480 && display.viewport.height == 315);
        config.scaling = 0;
        update_viewport_scaling();
        assert(display.viewport.width == 320 && display.viewport.height == 240);
        assert(display.viewport.step_x == width / 320.f);
        const unsigned transfers = transfer_stats.ppaTransfers;
        hardware_enabled = true;
        assert(write_update(&psx, NULL));
        assert(transfer_stats.ppaTransfers == transfers + 1);
        const unsigned fallbacks = transfer_stats.ppaFallbacks;
        hardware_enabled = false;
        assert(write_update(&psx, NULL));
        assert(transfer_stats.ppaFallbacks > fallbacks);
        const int x = 117, y = 80;
        const uint16_t expected = wide[y*width + x*width/320];
#if RG_SCREEN_DRIVER == 2
        assert(result[(40+y)*320+80+x] == expected);
#else
        assert(result[(40+y)*320+80+x] == __builtin_bswap16(expected));
#endif
    }
#endif
}
'''
with tempfile.TemporaryDirectory() as tmp:
    src = Path(tmp) / 'render.c'
    exe = Path(tmp) / ('render.exe' if os.name == 'nt' else 'render')
    src.write_text(code)
    for hardware, driver, revision in ((0, 0, 0), (1, 0, 100), (1, 0, 301), (1, 2, 100), (1, 2, 301)):
        subprocess.run([args.cc, '-std=gnu99', '-O2', '-UNDEBUG', f'-DCONFIG_IDF_TARGET_ESP32P4={hardware}',
                        f'-DRG_SCREEN_DRIVER={driver}', f'-DCONFIG_ESP32P4_REV_MIN_FULL={revision}',
                        '-I' + str(root / 'components/retro-go'),
                        str(src), '-o', str(exe)], check=True)
        subprocess.run([str(exe)], check=True)
print('PASS: SPI and i80 RGB565/palette rendering, PPA and software paths, native scan order, cropped viewports, and dirty rows')

# Run the production SPI ring and window serializer with a FIFO that leaves
# descriptors and buffers in flight until a producer reclaims them.
spi_source = (root / 'components/retro-go/drivers/display/ili9341.h').read_text()
spi_code = r'''
#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#define DRAM_ATTR
#define IRAM_ATTR
#define LCD_BUFFER_LENGTH 64
static int lcd_buffer_pixels = LCD_BUFFER_LENGTH;
#define pdMS_TO_TICKS(t) (t)
#define portMAX_DELAY 0
#define ESP_OK 0
#define SPI_TRANS_VARIABLE_ADDR 1
#define RG_PANIC(message) abort()
#define RG_LOGW(...) abort()
#define RG_ASSERT_ARG(x) assert(x)
#define RG_GPIO_LCD_DC 0
typedef int spi_device_handle_t;
typedef int SemaphoreHandle_t;
typedef struct { void *user; const void *tx_buffer; size_t length; uint64_t addr; int flags; } spi_transaction_t;
typedef struct { spi_transaction_t base; int address_bits; } spi_transaction_ext_t;
static struct { struct { int real_width, real_height; } screen; } display = {{480, 320}};
static spi_transaction_t *in_flight[8];
static unsigned read_index, pending, submitted, dc, peak_pending;
static unsigned expected_count, expected[1024];
static void expect(unsigned value) { expected[expected_count++] = value; }
static void xSemaphoreTakeRecursive(int m, int ticks) {}
static void xSemaphoreGiveRecursive(int m) {}
static void gpio_set_level(int pin, int value) { dc = value; }
static void spi_pre_transfer_cb(spi_transaction_t *t);
static int spi_device_queue_trans(int dev, spi_transaction_t *t, int ticks)
{
    assert(pending < 8);
    for (unsigned i = 0; i < pending; ++i)
        assert(in_flight[(read_index + i) % 8] != t);
    in_flight[(read_index + pending++) % 8] = t;
    if (peak_pending < pending) peak_pending = pending;
    return ESP_OK;
}
static int spi_device_get_trans_result(int dev, spi_transaction_t **result, int ticks)
{
    assert(pending);
    spi_transaction_t *t = in_flight[read_index++ % 8];
    --pending;
    spi_pre_transfer_cb(t);
    if (t->flags & SPI_TRANS_VARIABLE_ADDR) {
        assert(!t->length && !t->tx_buffer);
        int bits = ((spi_transaction_ext_t *)t)->address_bits;
        assert(bits > 0 && bits <= 32 && bits % 8 == 0);
        for (int shift = bits - 8; shift >= 0; shift -= 8) {
            assert(submitted < expected_count);
            assert(((dc << 8) | ((t->addr >> shift) & 255)) == expected[submitted++]);
        }
    } else {
        assert(t->length && t->tx_buffer);
        const uint8_t *data = t->tx_buffer;
        for (size_t i = 0; i < t->length / 8; ++i) {
            assert(submitted < expected_count);
            assert(((dc << 8) | data[i]) == expected[submitted++]);
        }
    }
    *result = t;
    return ESP_OK;
}
'''
spi_code += spi_source[spi_source.index('#define SPI_TRANSACTION_COUNT'):spi_source.index('static void spi_init(')]
spi_code += spi_source[spi_source.index('static void lcd_set_window('):spi_source.index('static void lcd_sync(')]
spi_code += r'''
int main(void)
{
    static uint16_t buffers[SPI_BUFFER_COUNT][LCD_BUFFER_LENGTH];
    for (unsigned i = 0; i < SPI_BUFFER_COUNT; ++i)
        spi_buffers[spi_free_buffers++] = buffers[i];
    lcd_left = lcd_right = lcd_top = lcd_bottom = -1;
    lcd_set_window(257, 258, 2, 2);
    expect(0x2a); expect(0x101); expect(0x101); expect(0x101); expect(0x102);
    expect(0x2b); expect(0x101); expect(0x102); expect(0x101); expect(0x103);
    expect(0x2c);
    lcd_set_window(257, 258, 2, 2);
    expect(0x2c);
    lcd_set_window(257, 259, 2, 1);
    expect(0x2b); expect(0x101); expect(0x103); expect(0x101); expect(0x103);
    expect(0x2c);
    lcd_set_window(256, 259, 3, 1);
    expect(0x2a); expect(0x101); expect(0x100); expect(0x101); expect(0x102);
    expect(0x2c);

    for (unsigned i = 0; i < 40; ++i) {
        ILI9341_CMD(0x36, i);
        expect(0x36); expect(0x100 | i);
        uint16_t *pixels = lcd_get_buffer(2);
        ((uint8_t *)pixels)[0] = i;
        ((uint8_t *)pixels)[1] = i + 1;
        lcd_send_buffer(pixels, 1);
        expect(0x100 | i); expect(0x100 | (i + 1));

        uint16_t *unused = lcd_get_buffer(2);
        lcd_send_buffer(unused, 0);
    }
    ILI9341_CMD(0xE0, 1, 2, 3, 4, 5);
    expect(0xE0);
    for (unsigned i = 1; i <= 5; ++i) expect(0x100 | i);
    spi_drain();
    assert(!pending && !spi_pending && spi_free_buffers == SPI_BUFFER_COUNT);
    assert(submitted == expected_count && peak_pending == SPI_TRANSACTION_COUNT);
    return 0;
}
'''
with tempfile.TemporaryDirectory() as tmp:
    src = Path(tmp) / 'spi.c'
    exe = Path(tmp) / ('spi.exe' if os.name == 'nt' else 'spi')
    src.write_text(spi_code)
    subprocess.run([args.cc, '-std=gnu99', '-O2', '-UNDEBUG', '-DCONFIG_IDF_TARGET_ESP32S3=1',
                    str(src), '-o', str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
print('PASS: SPI command byte order, window reuse, FIFO wraparound, buffer reuse, and drain')
