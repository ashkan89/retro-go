"""Exercise USB host startup, app-switch detach, and failure handling."""
import argparse
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
STUBS = r'''
#include <assert.h>
#include <setjmp.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#define ESP_OK 0
#define ESP_ERR_NO_MEM 0x101
#define pdPASS 1
#define ESP_INTR_FLAG_LEVEL1 1
#define RG_TASK_PRIORITY_7 7
#define RG_TASK_AFFINITY_IO 1
#define BIT0 1
#define pdMS_TO_TICKS(x) (x)
#define RG_LOGI(...) ((void)0)
#define RG_LOGE(...) ((void)0)
#define RG_LOGW(...) ((void)0)
typedef int esp_err_t;
typedef void *usb_host_client_handle_t;
typedef void *usb_device_handle_t;
typedef struct {
    bool skip_phy_setup, root_port_unpowered;
    int intr_flags;
    unsigned peripheral_map;
} usb_host_config_t;
typedef struct { int num_devices; } usb_host_lib_info_t;
static int install_error, power_error, clients, devices, deletes, step;
static bool powered, drain_stuck, create_fails;
static int64_t now;
static jmp_buf task_exit;
static char calls[32];
static void record(char c) { size_t n = strlen(calls); calls[n] = c; calls[n+1] = 0; }
static void service_events(void);
static void service_delay(int ticks);
esp_err_t __real_usb_host_device_open(usb_host_client_handle_t client, uint8_t address, usb_device_handle_t *device) {
    assert(client == (void *)1);
    if (address != 7 || !device) return -1;
    *device = (void *)2;
    return ESP_OK;
}
static int usb_host_install(const usb_host_config_t *config) {
    record('I');
    assert(!config->skip_phy_setup && config->root_port_unpowered);
#if TEST_FORCE_FULL_SPEED
    assert(config->peripheral_map == BIT0);
#else
    assert(config->peripheral_map == 0);
#endif
    return install_error;
}
#if TEST_FORCE_FULL_SPEED
typedef struct {
    struct { unsigned vbvalidoven, vbvalidovval, avalidoven, avalidovval; } gotgctl_reg;
    bool hnp;
} mock_hw_t;
static mock_hw_t hardware[2];
#define USB_DWC_LL_GET_HW(n) (&hardware[n])
typedef struct { mock_hw_t *dev; } usb_dwc_hal_context_t;
static bool full_speed;
void __real_usb_dwc_hal_init(usb_dwc_hal_context_t *hal, int port_id) {
    hal->dev = USB_DWC_LL_GET_HW(port_id);
    memset(hal->dev, 0, sizeof(*hal->dev)); full_speed = false; record('N');
}
void __real_usb_dwc_hal_core_soft_reset(usb_dwc_hal_context_t *hal) {
    memset(hal->dev, 0, sizeof(*hal->dev)); full_speed = false; record('R');
}
#if CONFIG_ESP32P4_SELECTS_REV_LESS_V3
static void usb_dwc_ll_gusbcfg_en_hnp_cap(mock_hw_t *hw) { hw->hnp = true; }
#endif
static void usb_dwc_ll_hcfg_set_fsls_supp_only(mock_hw_t *hw) {
    assert(hw == USB_DWC_LL_GET_HW(0)); full_speed = true; record('F');
}
#endif
static int usb_host_lib_set_root_port_power(bool enable) {
    if (enable) {
        assert(clients == 2 && !powered);
#if TEST_FORCE_FULL_SPEED
        assert(full_speed);
#endif
        record('P');
        if (power_error) return power_error;
        powered = true;
        devices = 1;
    } else {
        assert(powered);
        record('D');
        powered = false;
    }
    return ESP_OK;
}
static void usb_host_lib_handle_events(int ticks, uint32_t *flags) {
    (void)ticks; (void)flags;
    service_events();
}
static void usb_host_lib_unblock(void) { record('W'); }
static int usb_host_lib_info(usb_host_lib_info_t *info) {
    info->num_devices = devices;
    return ESP_OK;
}
static int64_t rg_system_timer(void) { return now; }
static void rg_task_delay(int ticks) { service_delay(ticks); }
static int xTaskCreatePinnedToCore(void (*task)(void *), const char *name, int stack,
                                  void *arg, int priority, void *handle, int core) {
    (void)task; (void)name; (void)stack; (void)arg; (void)priority; (void)handle; (void)core;
    assert(create_fails);
    return 0;
}
static void vTaskDelete(void *task) { assert(task == NULL); ++deletes; }
typedef void *hid_host_device_handle_t;
typedef struct { int unused; } hid_host_device_config_t;
static bool hid_running;
static int open_attempts, open_failures, open_error;
static esp_err_t hid_host_device_open(hid_host_device_handle_t handle, const hid_host_device_config_t *config) {
    assert(handle && config);
    return ++open_attempts <= open_failures ? open_error : ESP_OK;
}
'''
RUN = r'''
static void check_hid_open(int failures, int error, bool success, int attempts) {
    const hid_host_device_config_t config = {0};
    hid_running = true;
    open_failures = failures;
    open_error = error;
    open_attempts = 0;
    now = 0;
    assert(open_hid_interface((void *)1, &config) == success);
    assert(open_attempts == attempts && now == (attempts - 1) * 25000);
}
static void service_delay(int ticks) {
    now += ticks * 1000;
    if (port_state == PORT_STOP) update_root_port();
    else if (!powered && !drain_stuck) devices = 0;
}
static void service_events(void) {
    assert(init_done && init_ok);
    if (step++ == 0) {
        assert(!powered && port_state == PORT_OFF);
        // A controller is already physically present. Both clients register
        // before the app lets the host enumerate the device.
        clients = 2;
        record('C');
        rg_usb_host_start();
        return;
    }
    assert(powered == !power_error);
    rg_usb_host_stop();
    assert(!powered && port_state == PORT_OFF);
    assert(devices == drain_stuck);
    if (!power_error) assert(now == (drain_stuck ? 500000 : 20000));
    longjmp(task_exit, 1);
}
static void run(int install_result, int power_result, bool stuck, const char *expected) {
    install_error = install_result; power_error = power_result;
    drain_stuck = stuck; powered = false; port_state = PORT_OFF;
    calls[0] = 0; deletes = step = clients = devices = 0; now = 0; init_done = init_ok = false;
    if (setjmp(task_exit) == 0) usb_host_task(NULL);
    assert(init_done && init_ok == !install_result && deletes == !!install_result);
    assert(strcmp(calls, expected) == 0);
}
int main(void) {
    check_hid_open(0, ESP_ERR_NO_MEM, true, 1);
    check_hid_open(1, ESP_ERR_NO_MEM, true, 2);
    check_hid_open(3, ESP_ERR_NO_MEM, false, 3);
    check_hid_open(1, -1, false, 1);
    usb_device_handle_t device = (void *)3;
    assert(__wrap_usb_host_device_open((void *)1, 6, &device) != ESP_OK && device == NULL);
    assert(__wrap_usb_host_device_open((void *)1, 7, &device) == ESP_OK && device == (void *)2);
    assert(__wrap_usb_host_device_open((void *)1, 7, NULL) != ESP_OK);
#if TEST_FORCE_FULL_SPEED
    run(0, 0, false, "IFCWPWD");
    run(0, 0, true, "IFCWPWD");
    run(0, 1, false, "IFCWP");
    // A controller reset clears HCFG. Repeated hub reconnects must restore it.
    usb_dwc_hal_context_t hal = {.dev = USB_DWC_LL_GET_HW(0)};
    calls[0] = 0;
    __wrap_usb_dwc_hal_init(&hal, 0);
    assert(full_speed && strcmp(calls, "NF") == 0);
    assert(hal.dev->hnp == CONFIG_ESP32P4_SELECTS_REV_LESS_V3);
    assert(hal.dev->gotgctl_reg.vbvalidoven == CONFIG_ESP32P4_SELECTS_REV_LESS_V3);
    assert(hal.dev->gotgctl_reg.avalidoven == CONFIG_ESP32P4_SELECTS_REV_LESS_V3);
    for (int reconnect = 0; reconnect < 3; ++reconnect) {
        calls[0] = 0;
        __wrap_usb_dwc_hal_core_soft_reset(&hal);
        assert(full_speed && strcmp(calls, "RF") == 0);
        assert(hal.dev->hnp == CONFIG_ESP32P4_SELECTS_REV_LESS_V3);
        assert(hal.dev->gotgctl_reg.vbvalidovval == CONFIG_ESP32P4_SELECTS_REV_LESS_V3);
        assert(hal.dev->gotgctl_reg.avalidovval == CONFIG_ESP32P4_SELECTS_REV_LESS_V3);
    }
    calls[0] = 0;
    __wrap_usb_dwc_hal_init(&hal, 1);
    assert(!full_speed && !hal.dev->hnp && strcmp(calls, "N") == 0);
    assert(!hal.dev->gotgctl_reg.vbvalidoven && !hal.dev->gotgctl_reg.avalidoven);
    calls[0] = 0;
    __wrap_usb_dwc_hal_core_soft_reset(&hal);
    assert(!full_speed && strcmp(calls, "R") == 0);
#else
    run(0, 0, false, "ICWPWD");
    run(0, 1, false, "ICWP");
#endif
    run(1, 0, false, "I");
    assert(!rg_usb_host_init());
    create_fails = true; init_done = false;
    assert(!rg_usb_host_init());
    puts("PASS: USB host startup, clients before enumeration, warm detach and drain, recovery and failures");
}
'''


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--cc', default='cc')
    args = parser.parse_args()
    compiler = [args.cc] + (['cc'] if Path(args.cc).stem.lower() == 'zig' else [])
    source = (ROOT / 'components/retro-go/rg_usb_host.c').read_text()
    hid = (ROOT / 'components/retro-go/rg_usb_hid.c').read_text()
    open_interface = hid[hid.index('static bool open_hid_interface('):hid.index('static void hid_device_task(')]
    task = source[source.index('static bool init_done;'):source.rindex('\n#endif')]
    dispatch = source[source.index('esp_err_t __real_usb_host_device_open('):source.index('\n#endif\n\n#if defined(ESP_PLATFORM) && (defined')]
    reset = source[source.index('static void configure_p4_host('):
                   source.index('\n#endif\n\n#if defined(ESP_PLATFORM) && (')]
    with tempfile.TemporaryDirectory() as directory:
        work = Path(directory)
        harness, executable = work / 'host.c', work / 'host.exe'
        for target in ('esp32-p4-n16r32-st7796', 'esp32-p4-n16r32-ili9341', 'esp32-p4x-n16r32-st7796', None):
            harness.write_text(STUBS + (reset if target else '') + dispatch + task + open_interface + RUN)
            defines = []
            if target:
                config = ROOT / 'components/retro-go/targets' / target / 'config.h'
                defines = ['-DCONFIG_IDF_TARGET_ESP32P4=1', '-DTEST_FORCE_FULL_SPEED=1',
                           '-DCONFIG_ESP32P4_SELECTS_REV_LESS_V3=' + str(int(not target.startswith('esp32-p4x'))),
                           '-include', str(config)]
            subprocess.run(compiler + ['-std=c11', '-Wall', '-Wextra', '-Werror', '-UNDEBUG'] +
                           defines + [str(harness), '-o', str(executable)], check=True)
            subprocess.run([str(executable)], check=True)
            print(f'PASS: {target or "non-P4 default host"}', flush=True)


if __name__ == '__main__':
    main()
