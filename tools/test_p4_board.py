"""Check the Wireless-Tag P4 target pin maps and SDMMC/USB initialization."""
import argparse
from pathlib import Path
import re
import shutil
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
TARGETS = ['esp32-p4-n16r32-st7796', 'esp32-p4-n16r32-ili9341',
           'esp32-p4-n16r32-st7789', 'esp32-p4-n16r32-st7789v2',
           'esp32-p4-n16r32-ili9488', 'esp32-p4-n16r32-st7796s']


def function(source, start):
    begin = source.index(start)
    end = source.index('{', begin) + 1
    depth = 1
    while depth:
        if source[end] == '{': depth += 1
        if source[end] == '}': depth -= 1
        end += 1
    return source[begin:end] + '\n'


STUBS = r'''
#pragma once
#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#define GPIO_NUM_NC -1
#define SDMMC_HOST_SLOT_0 0
#define SDMMC_HOST_SLOT_1 1
#define SDMMC_FREQ_DEFAULT 20000
#define SDMMC_FREQ_HIGHSPEED 40000
#define SDMMC_HOST_FLAG_1BIT 1
#define SDMMC_HOST_FLAG_4BIT 2
#define SDMMC_HOST_FLAG_8BIT 4
#define SDMMC_HOST_FLAG_DDR 8
#define SDMMC_HOST_FLAG_DEINIT_ARG 32
#define SDMMC_SLOT_FLAG_INTERNAL_PULLUP 1
#define ESP_OK 0
#define ESP_FAIL -1
#define ESP_ERR_NO_MEM -2
#define ESP_ERR_TIMEOUT 0x107
#define ESP_ERR_INVALID_RESPONSE 0x108
#define ESP_ERR_INVALID_CRC 0x109
#define SDMMC_CMD_READ_SINGLE 17
#define SDMMC_CMD_READ_MULTIPLE 18
#define SDMMC_CMD_WRITE_SINGLE 24
#define SDMMC_CMD_WRITE_MULTIPLE 25
#define C_GREEN 1
#define C_RED 2
typedef int esp_err_t;
typedef struct { int opcode; } sdmmc_command_t;
typedef struct {
    int flags, slot, max_freq_khz;
    int (*init)(void);
    int (*deinit_p)(int);
    int (*do_transaction)(int, sdmmc_command_t *);
} sdmmc_host_t;
typedef struct { sdmmc_host_t host; } sdmmc_card_t;
typedef struct { int clk,cmd,d0,d1,d2,d3,d4,d5,d6,d7,cd,wp,width,flags; } sdmmc_slot_config_t;
static int usb_activity_color, usb_activity_sequence, transfers;
static unsigned allocations, host_inits, force_stops, slot_stops;
static bool power_ok=true, fail_alloc, fail_host, fail_slot, fail_card;
static bool host_alive, card_slot_alive, radio_alive;
#ifdef RG_STORAGE_SDMMC_RETRY_SPEED
static bool retry_card;
static unsigned card_retries;
#endif
static sdmmc_slot_config_t seen_slot;
static bool rg_storage_init_sdcard_power(void) { return power_ok; }
static int sdmmc_host_init(void) {
    assert(power_ok); host_inits++;
    if (fail_host) return ESP_FAIL;
    host_alive=true; return ESP_OK;
}
static int sdmmc_host_deinit_slot(int slot) {
    assert(slot==RG_STORAGE_SDMMC_HOST && card_slot_alive);
    slot_stops++; card_slot_alive=false; host_alive=radio_alive; return ESP_OK;
}
static int sdmmc_host_deinit(void) {
    assert(!radio_alive); force_stops++; host_alive=card_slot_alive=false; return ESP_OK;
}
static int sdmmc_host_init_slot(int number,const sdmmc_slot_config_t *slot) {
    assert(number==RG_STORAGE_SDMMC_HOST && host_alive);
    seen_slot=*slot;
    if (fail_slot) return ESP_FAIL;
    card_slot_alive=true; return ESP_OK;
}
static int sdmmc_host_do_transaction(int slot,sdmmc_command_t *cmd) {
    assert(slot==RG_STORAGE_SDMMC_HOST && cmd); transfers++; return ESP_OK;
}
static int sdmmc_card_init(const sdmmc_host_t *host,sdmmc_card_t *card) {
    assert(host_alive && card_slot_alive && host->slot==RG_STORAGE_SDMMC_HOST);
#ifdef RG_STORAGE_SDMMC_RETRY_SPEED
    if (retry_card) {
        assert(host->max_freq_khz==RG_STORAGE_SDMMC_SPEED);
        retry_card=false; card_retries++; return ESP_ERR_TIMEOUT;
    }
    if (card_retries)
        assert(host->max_freq_khz==RG_STORAGE_SDMMC_RETRY_SPEED);
    else
#endif
    assert(host->max_freq_khz==RG_STORAGE_SDMMC_SPEED);
    card->host=*host;
    return fail_card?ESP_FAIL:ESP_OK;
}
static void *test_calloc(size_t count,size_t bytes) {
    if (fail_alloc) return NULL;
    void *p=calloc(count,bytes); if (p) allocations++; return p;
}
static void test_free(void *p) { assert(p && allocations); allocations--; free(p); }
#define SDMMC_HOST_DEFAULT() { .flags=1|2|4|8|32, .slot=1, .max_freq_khz=20000, \
    .init=sdmmc_host_init, .deinit_p=sdmmc_host_deinit_slot, .do_transaction=sdmmc_host_do_transaction }
#define SDMMC_SLOT_CONFIG_DEFAULT() { .clk=43,.cmd=44,.d0=39,.d1=40,.d2=41,.d3=42, \
    .d4=45,.d5=46,.d6=47,.d7=48,.cd=-1,.wp=-1,.width=8 }
'''

RUN = r'''
int main(void) {
    sdmmc_host_t host;
    sdmmc_slot_config_t slot;
    rg_storage_configure_sdmmc(&host,&slot);
    assert(host.flags & SDMMC_HOST_FLAG_DEINIT_ARG);
    assert(host.flags & SDMMC_HOST_FLAG_1BIT);
    assert(!(host.flags & (SDMMC_HOST_FLAG_8BIT|SDMMC_HOST_FLAG_DDR)));
    assert(host.deinit_p==sdmmc_host_deinit_slot && slot.cd==-1 && slot.wp==-1);
#if RG_STORAGE_SDMMC_PULLUPS
    assert(slot.flags==SDMMC_SLOT_FLAG_INTERNAL_PULLUP);
#else
    assert(slot.flags==0);
#endif
#if TEST_LEGACY
    assert(slot.width==1 && !(host.flags & SDMMC_HOST_FLAG_4BIT));
    assert(slot.clk==14 && slot.cmd==15 && slot.d0==2);
    assert(slot.d1==-1 && slot.d2==-1 && slot.d3==-1);
#else
    assert(host.slot==0 && slot.width==4 && host.max_freq_khz==RG_STORAGE_SDMMC_SPEED);
    assert(host.flags & SDMMC_HOST_FLAG_4BIT);
    assert(slot.clk==43 && slot.cmd==44 && slot.d0==39);
    assert(slot.d1==40 && slot.d2==41 && slot.d3==42);
    assert(slot.d4==-1 && slot.d5==-1 && slot.d6==-1 && slot.d7==-1);
#endif
    sdmmc_card_t *card=NULL;
    int number=-1;
    power_ok=false;
    assert(init_raw_sdcard(&card,&number)==ESP_FAIL && !allocations && !host_inits);
    power_ok=true; fail_alloc=true;
    assert(init_raw_sdcard(&card,&number)==ESP_ERR_NO_MEM && !host_inits);
    fail_alloc=false; fail_host=true;
    assert(init_raw_sdcard(&card,&number)==ESP_FAIL && !allocations && !host_alive);
    fail_host=false; fail_slot=true;
    assert(init_raw_sdcard(&card,&number)==ESP_FAIL && !allocations && !host_alive && force_stops==1);
    fail_slot=false; fail_card=true;
    assert(init_raw_sdcard(&card,&number)==ESP_FAIL && !allocations && !host_alive && slot_stops==1);
    fail_card=false; radio_alive=host_alive=true;
#ifdef RG_STORAGE_SDMMC_RETRY_SPEED
    retry_card=true;
#endif
    assert(init_raw_sdcard(&card,&number)==ESP_OK && allocations==1 && number==host.slot);
#ifdef RG_STORAGE_SDMMC_RETRY_SPEED
    assert(card_retries==1 && slot_stops==2 && card->host.max_freq_khz==RG_STORAGE_SDMMC_RETRY_SPEED);
#else
    assert(slot_stops==1);
#endif
    assert(seen_slot.width==slot.width && seen_slot.clk==slot.clk && seen_slot.d3==slot.d3);
    const int commands[]={17,18,24,25,52,5};
    for (unsigned n=0;n<sizeof(commands)/sizeof(commands[0]);n++) {
        sdmmc_command_t cmd={commands[n]};
        assert(card->host.do_transaction(number,&cmd)==ESP_OK);
    }
    assert(usb_activity_sequence==4 && usb_activity_color==C_RED && transfers==6);
    unsigned stops_before_cleanup=slot_stops;
    cleanup_usb_card(card,number);
    assert(!allocations && !card_slot_alive && radio_alive && host_alive && slot_stops==stops_before_cleanup+1);
    puts("PASS: production SDMMC flags/pins, USB power/init/failure cleanup, activity and slot-scoped ownership");
}
'''


def check_target(target):
    folder = ROOT / 'components/retro-go/targets' / target
    config = (folder / 'config.h').read_text()
    sdk = (folder / 'sdkconfig').read_text()
    assert '#define RG_STORAGE_SDSPI_HOST' not in config
    assert '#define RG_GPIO_SDSPI_' not in config
    assert re.search(r'^#define RG_STORAGE_SDMMC_SPEED\s+SDMMC_FREQ_HIGHSPEED\b', config, re.M)
    assert '#define RG_GPIO_LED_WS2812_RGB' not in config
    parallel = target.endswith(('-ili9488', '-st7796s'))
    settings = set(sdk.splitlines())
    assert 'CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ_400=y' in settings, target
    assert 'CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ=400' in settings, target
    assert 'CONFIG_ESP_FORCE_400MHZ_ON_REV_LESS_V3=y' in settings, target
    assert 'CONFIG_SPIRAM_SPEED_200M=y' in settings, target
    assert 'CONFIG_ESP32P4_REV_MIN_100=y' in sdk
    assert 'CONFIG_ESP32P4_SELECTS_REV_LESS_V3=y' in sdk
    assert 'CONFIG_USB_HOST_DWC_DMA_CAP_MEMORY_IN_PSRAM=y' in settings, target
    assert 'CONFIG_ESP_HOSTED_SDIO_SLOT_1=y' in sdk
    assert 'CONFIG_ESP_HOSTED_SDIO_1_BIT_BUS=y' in sdk
    pins = {}
    for name, pin in re.findall(r'^#define (RG_(?:GPIO|BATTERY_ADC_GPIO)\w*)\s+GPIO_NUM_(\d+)', config, re.M):
        pins[name] = int(pin)
    for button, pin in re.findall(r'\{(RG_KEY_\w+),\s+\.num = GPIO_NUM_(\d+)', config):
        pins[button] = int(pin)
    assert 'CONFIG_SLAVE_IDF_TARGET_ESP32=y' in settings
    assert 'CONFIG_ESP_HOSTED_CP_TARGET_ESP32=y' in settings
    assert 'CONFIG_ESP_HOSTED_SDIO_CLOCK_FREQ_KHZ=1000' in settings
    assert 'CONFIG_ESP_HOSTED_ENABLE_PEER_DATA_TRANSFER=y' in settings
    assert '# CONFIG_RG_BLUETOOTH is not set' in sdk
    assert '# CONFIG_BT_ENABLED is not set' in sdk
    if parallel:
        assert pins['RG_GPIO_VIBRATOR'] == 18 and pins['RG_GPIO_LCD_TE'] == 48
        data = re.search(r'#define RG_GPIO_LCD_DATA\s*\{([^}]+)\}', config)[1]
        data_pins = [int(pin) for pin in re.findall(r'GPIO_NUM_(\d+)', data)]
        assert data_pins == [2, 3, 4, 5, 6, 9, 10, 11, 12, 13, 14, 15, 23, 26, 27, 29]
        pins.update({f'DB{index}': pin for index, pin in enumerate(data_pins)})
        assert 'RG_GAMEPAD_GPIO_MAP' not in config
        for feature in ('RG_ENABLE_USB_HID_HOST', 'RG_ENABLE_USB_XINPUT'):
            assert re.search(rf'^#define {feature}\s+1\b', config, re.M)
    radio_keys = ['CLK_SLOT_1', 'CMD_SLOT_1', 'D0_SLOT_1', 'D1_1BIT_BUS_SLOT_1']
    for key in radio_keys:
        pins['RADIO_' + key] = int(re.search(r'CONFIG_ESP_HOSTED_PRIV_SDIO_PIN_' + key + r'=(\d+)', sdk)[1])
    pins['RADIO_RESET'] = int(re.search(r'CONFIG_ESP_HOSTED_SDIO_GPIO_RESET_SLAVE=(\d+)', sdk)[1])
    assert len(pins) == len(set(pins.values())), pins
    # Manufacturer header table: exclude FPC/USB/BOOT/UART/strap pins.
    exposed = set(range(2,7)) | set(range(9,24)) | set(range(26,34)) | set(range(39,55))
    assert set(pins.values()) <= exposed
    assert [pins['RADIO_'+key] for key in radio_keys] == [49,50,52,53]
    assert pins['RADIO_RESET'] == 54
    assert pins['RG_GPIO_LED'] == 51
    assert pins['RG_GPIO_LCD_CS'] == 28
    if parallel:
        assert pins['RG_GPIO_LCD_WR'] == 30
    else:
        assert pins['RG_GPIO_LCD_MOSI'] == 29 and pins['RG_GPIO_LCD_CLK'] == 30
    print(f'PASS: {target}: 400 MHz/pre-v3 profile, onboard SD, all {len(pins)} GPIO assignments unique and exposed')
    return folder


def check_p4x_target(target, compiler):
    sdk = (ROOT / 'components/retro-go/targets' / target / 'sdkconfig').read_text()
    assert '# CONFIG_RG_BLUETOOTH is not set' in sdk
    assert '# CONFIG_BT_ENABLED is not set' in sdk
    settings = dict(re.findall(r'^(CONFIG_\w+)=(.+)$', sdk, re.M))
    for option in ('ESP32P4_REV_MIN_301', 'ESP_DEFAULT_CPU_FREQ_MHZ_400', 'SPIRAM_SPEED_250M', 'I2S_ISR_IRAM_SAFE',
                   'USB_HOST_DWC_DMA_CAP_MEMORY_IN_PSRAM',
                   'SLAVE_IDF_TARGET_ESP32C61', 'ESP_HOSTED_CP_TARGET_ESP32C61',
                   'ESP_HOSTED_SDIO_SLOT_1', 'ESP_HOSTED_SDIO_4_BIT_BUS',
                   'ESP_HOSTED_SDIO_RESET_ACTIVE_HIGH'):
        assert settings[f'CONFIG_{option}'] == 'y', (target, option)
    assert 'CONFIG_ESP32P4_SELECTS_REV_LESS_V3' not in settings
    assert 'CONFIG_ESP_FORCE_400MHZ_ON_REV_LESS_V3' not in settings

    component = ROOT / 'components/retro-go'
    target_macro = 'RG_TARGET_' + target.upper().replace('-', '_')
    config = subprocess.run(
        compiler + ['-E', '-dM', '-x', 'c', '-I', str(component), f'-D{target_macro}=1', '-'],
        input='#include "config.h"\n', text=True, capture_output=True, check=True,
    ).stdout
    macros = dict(re.findall(r'^#define (\w+) (.+)$', config, re.M))
    assert macros['RG_TARGET_NAME'] == f'"{target.upper()}"'
    assert macros['RG_AUDIO_DMA_BUFFER_COUNT'] == '8'
    assert macros['RG_AUDIO_DMA_BUFFER_LENGTH'] == '128'
    assert macros['RG_AUDIO_I2S_DMA_REFILL'] == '1'
    assert macros['RG_TASK_AFFINITY_AUDIO_IRQ'] == macros['RG_TASK_AFFINITY_MAIN'] == '0'
    assert macros['RG_TASK_AFFINITY_DISPLAY'] == 'RG_TASK_AFFINITY_IO' and macros['RG_TASK_AFFINITY_IO'] == '1'
    assert ('RG_LCD_INIT_ON_DISPLAY_CORE' in macros) == target.endswith(('-ili9488', '-st7796s'))
    assert ('RG_SCREEN_PREFER_NATIVE_SCALING' in macros) == target.endswith(('-ili9341', '-st7796'))
    assert macros['RG_STORAGE_SDMMC_HOST'] == 'SDMMC_HOST_SLOT_0'
    assert macros['RG_STORAGE_SDMMC_WIDTH'] == '4'
    assert macros['RG_STORAGE_SDMMC_SPEED'] == 'SDMMC_FREQ_HIGHSPEED'
    assert macros['RG_STORAGE_SDMMC_RETRY_SPEED'] == 'SDMMC_FREQ_DEFAULT'
    assert macros['RG_STORAGE_SD_IO_LDO_CHANNEL'] == '4'
    assert macros['RG_STORAGE_SD_IO_VOLTAGE_MV'] == '3300'
    assert macros['RG_STORAGE_SD_IO_RESET'] == macros['RG_STORAGE_SDMMC_PULLUPS'] == '1'
    assert 'RG_STORAGE_SDSPI_HOST' not in macros
    for signal, pin in {'CLK': 43, 'CMD': 44, 'D0': 39, 'D1': 40, 'D2': 41, 'D3': 42}.items():
        assert macros[f'RG_GPIO_SDMMC_{signal}'] == f'GPIO_NUM_{pin}'

    radio_signals = ('CLK_SLOT_1', 'CMD_SLOT_1', 'D0_SLOT_1', 'D1_4BIT_BUS_SLOT_1',
                     'D2_4BIT_BUS_SLOT_1', 'D3_4BIT_BUS_SLOT_1')
    radio = [int(settings[f'CONFIG_ESP_HOSTED_PRIV_SDIO_PIN_{signal}']) for signal in radio_signals]
    radio.append(int(settings['CONFIG_ESP_HOSTED_SDIO_GPIO_RESET_SLAVE']))
    assert radio == [18, 19, 14, 15, 16, 17, 13]
    for signal, pin in {'I2S_BCK': 20, 'I2S_WS': 21, 'I2S_DATA': 22, 'AMP_ENABLE': 50}.items():
        assert macros[f'RG_GPIO_SND_{signal}'] == f'GPIO_NUM_{pin}', (target, signal)

    gpio = {name: value for name, value in macros.items()
            if name.startswith('RG_GPIO_') or name == 'RG_BATTERY_ADC_GPIO'}
    pins = [int(pin) for value in gpio.values() for pin in re.findall(r'GPIO_NUM_(\d+)', value)]
    if target.endswith(('-ili9488', '-st7796s')):
        assert macros['RG_SCREEN_DRIVER'] == '2'
        assert len(re.findall(r'GPIO_NUM_\d+', macros['RG_GPIO_LCD_DATA'])) == 16
        assert 'RG_GAMEPAD_GPIO_MAP' not in macros
    else:
        assert macros['RG_SCREEN_HOST'] == 'SPI2_HOST'
        buttons = [int(pin) for pin in re.findall(r'GPIO_NUM_(\d+)', macros['RG_GAMEPAD_GPIO_MAP'])]
        assert len(buttons) == 10
        pins.extend(buttons)
    assert len(pins) == len(set(pins)) and set(pins).isdisjoint(radio), target
    # J3/J4 plus the onboard RGB LED.
    usable = {3, 4, 5, 6, 9, 10, 11, 20, 21, 22, 23}
    usable.update(range(26, 35))
    usable.update(range(39, 52))
    assert set(pins) <= usable, target
    print(f'PASS: {target}: rev3.x profile, onboard SD and C61, {len(pins)} GPIO assignments')
    return component / 'targets' / target


def check_sdmmc_build(cmake, work, targets):
    # Run the production module in script mode so the test needs no IDF toolchain.
    module = ROOT / 'components/retro-go/p4_sdmmc.cmake'
    script = work / 'check_sdmmc.cmake'
    lines = ['cmake_minimum_required(VERSION 3.16)',
             'set(IDF_VERSION_MAJOR 5)', 'set(IDF_VERSION_MINOR 5)',
             'function(target_compile_definitions target scope)',
             '    file(APPEND "${target}.txt" "${ARGN}\\n")',
             'endfunction()',
             'function(target_link_options target scope)',
             '    file(APPEND "${target}.txt" "${ARGN}\\n")',
             'endfunction()']
    for folder in targets:
        target = 'RG_TARGET_' + folder.name.upper().replace('-', '_')
        sdk = (folder / 'sdkconfig').read_text()
        width = 4 if 'CONFIG_ESP_HOSTED_SDIO_4_BIT_BUS=y' in sdk else 1
        lines.extend([f'set(RG_BUILD_TARGET {target})', f'set(COMPONENT_LIB {target})',
                      'unset(CONFIG_ESP_HOSTED_CP_TARGET_ESP32)', 'unset(CONFIG_ESP_HOSTED_CP_TARGET_ESP32C61)',
                      'set(CONFIG_ESP_HOSTED_SDIO_SLOT 1)', f'set(CONFIG_ESP_HOSTED_SDIO_BUS_WIDTH {width})'])
        for key, value in re.findall(r'^(CONFIG_ESP_HOSTED_\w+)=(\w+)$', sdk, re.M):
            if key.startswith('CONFIG_ESP_HOSTED_PRIV_SDIO_PIN_'):
                key = re.sub(r'_(?:[14]BIT_BUS_)?SLOT_1$', '', key.replace('PRIV_', ''))
            lines.append(f'set({key} {value})')
        lines.append(f'include("{module.as_posix()}")')
    script.write_text('\n'.join(lines))
    subprocess.run([cmake, '-P', str(script)], cwd=work, check=True)
    for folder in targets:
        target = 'RG_TARGET_' + folder.name.upper().replace('-', '_')
        options = (work / f'{target}.txt').read_text().splitlines()
        assert 'RG_SDMMC_EXPLICIT_WRITE_STOP=1' in options, target
        for operation in ('do_transaction', 'start_command', 'init_slot', 'deinit_slot',
                          'set_card_clk', 'set_cclk_always_on', 'set_bus_width', 'set_input_delay'):
            assert f'-Wl,--wrap=sdmmc_host_{operation}' in options, (target, operation)
    print(f'PASS: SDMMC write protection and controller hooks for all {len(targets)} targets')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--cc', default='cc')
    parser.add_argument('--cmake', default=shutil.which('cmake'))
    args = parser.parse_args()
    compiler = [args.cc] + (['cc'] if Path(args.cc).stem.lower() == 'zig' else [])
    p4x_targets = [check_p4x_target(target.replace('esp32-p4-', 'esp32-p4x-', 1), compiler)
                   for target in TARGETS]
    usb = (ROOT / 'components/retro-go/rg_usb_msc.c').read_text()
    native_start = usb.index('#else\nstatic esp_err_t init_raw_sdcard')
    native = function(usb[native_start:], 'static esp_err_t init_raw_sdcard(')
    transaction = function(usb, 'static esp_err_t usb_sdcard_transaction(')
    cleanup_start = usb.rindex('    if (card)\n')
    cleanup = usb[cleanup_start:usb.index('    rg_task_delay(100);', cleanup_start)]
    with tempfile.TemporaryDirectory() as directory:
        work = Path(directory)
        (work / 'driver').mkdir()
        (work / 'driver/sdmmc_host.h').write_text(STUBS)
        gpio = '\n'.join(f'#define GPIO_NUM_{n} {n}' for n in range(55))
        targets = [check_target(target) for target in TARGETS] + p4x_targets
        if args.cmake:
            check_sdmmc_build(args.cmake, work, targets)
        else:
            print('SKIP: SDMMC build checks require CMake (use --cmake to set the path)')
        modes = [(folder, False) for folder in targets] + [(None, True)]
        for folder, legacy in modes:
            config = (f'#include "{(folder / "config.h").as_posix()}"\n' if folder else
                      '#define RG_STORAGE_SDMMC_HOST 1\n#define RG_STORAGE_SDMMC_SPEED 20000\n'
                      '#define RG_GPIO_SDSPI_CLK 14\n#define RG_GPIO_SDSPI_CMD 15\n#define RG_GPIO_SDSPI_D0 2\n')
            source = gpio + '\n' + config + '\n#include "rg_storage_sdmmc.h"\n'
            source += '#define calloc test_calloc\n#define free test_free\n' + transaction + native
            source += 'static void cleanup_usb_card(sdmmc_card_t *card,int sd_slot) {\n' + cleanup + '}\n' + RUN
            harness, executable = work / 'board.c', work / 'board.exe'
            harness.write_text(source)
            subprocess.run(compiler + ['-std=gnu11', '-Wall', '-Wextra', '-Werror', '-O2', '-UNDEBUG',
                '-DSOC_SDMMC_USE_GPIO_MATRIX=1', f'-DTEST_LEGACY={int(legacy)}',
                '-I', str(work), '-I', str(ROOT / 'components/retro-go'), str(harness), '-o', str(executable)], check=True)
            subprocess.run([str(executable)], check=True)


if __name__ == '__main__':
    main()
