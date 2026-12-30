"""Run Bluepad32's Classic DualShock parser and the companion's normalized packet adapter."""
from pathlib import Path
import argparse
import re
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
BLUEPAD = ROOT / ".cache/bluepad32/src/components"
RG = ROOT / "components/retro-go"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cc", default="cc")
    args = parser.parse_args()
    compiler = Path(args.cc)
    command = [str(compiler.resolve()) if compiler.exists() else args.cc]
    if compiler.stem == "zig":
        command.append("cc")
    bp = BLUEPAD / "bluepad32"
    bt = BLUEPAD / "btstack"
    if not (bt / "include/btstack_config.h").exists():
        parser.error("Build the WROOM Bluetooth companion first to install the pinned libraries.")
    source = (ROOT / "tools/wifi-companion/gamepad/gamepad.c").read_text()
    platform = source.split("static struct uni_platform platform = {", 1)[1].split("};", 1)[0]
    required = {"init", "on_init_complete", "on_device_connected", "on_device_disconnected",
                "on_device_ready", "on_controller_data", "on_oob_event"}
    registered = set(re.findall(r"\.(\w+)\s*=\s*\w+", platform))
    assert not (required - registered), required - registered
    adapter = source[source.index("static uint8_t family"):source.index("static uni_error_t discovered")]
    parser_source = (bp / "parser/uni_hid_parser.c").read_text()
    start = parser_source.index("uint8_t uni_hid_parser_hat_to_dpad")
    hat = parser_source[start:parser_source.index("\n}", start)+2]
    with tempfile.TemporaryDirectory() as name:
        directory = Path(name)
        (directory / "sdkconfig.h").write_text("#define CONFIG_IDF_TARGET_ESP32 1\n")
        # Link only the input parser, excluding the radio-dependent initialization and output routines.
        ds4 = (bp / "parser/uni_hid_parser_ds4.c").read_text()
        def section(start, end):
            offset = ds4.index(start)
            return ds4[offset:ds4.index(end, offset)]
        parser_file = directory / "parser.c"
        parser_file.write_text(
            ds4[:ds4.index("static ds4_instance_t* get_ds4_instance")] +
            section("static ds4_instance_t* get_ds4_instance(uni_hid_device_t* d) {", "static void ds4_send_output_report") +
            "static void ds4_parse_mouse(uni_hid_device_t* d, const ds4_input_report_11_t* r) {}\n" +
            section("void uni_hid_parser_ds4_setup(", "    // Send in order:") + "}\n" +
            section("void uni_hid_parser_ds4_init_report", "void uni_hid_parser_ds4_parse_feature_report") +
            section("static void ds4_parse_input_report_01", "void uni_hid_parser_ds4_set_lightbar_color"))
        test = directory / "ds4.c"
        test.write_text(r"""
#include <assert.h>
#include <stdio.h>
#include "uni_log.h"
#include <string.h>
#include "rg_gamepad_wire.h"
#include "uni_hid_device.h"
#include "parser/uni_hid_parser_ds4.h"
static uint32_t active[1] = {123};
static bool authorize[1];
static rg_wire_t packet, latest[1];
static void send_packet(rg_wire_t *p) { packet = *p; }
int uni_hid_device_get_idx_for_instance(const uni_hid_device_t *d) { return 0; }
bool uni_bt_allowlist_add_addr(bd_addr_t addr) { return true; }
void uni_bt_allowlist_get_all(const bd_addr_t **list, int *count) {
    static const bd_addr_t saved[] = {{1,2,3,4,5,6}};
    *list = saved;
    *count = 1;
}
void uni_hid_device_disconnect(uni_hid_device_t *d) { assert(0); }
static void strlcpy(char *dst, const char *src, size_t size) { strncpy(dst,src,size); }
""" + hat + adapter + r"""
int main(void) {
    uni_hid_device_t device = {0};
    uni_hid_parser_ds4_setup(&device);
    device.conn.protocol = UNI_BT_CONN_PROTOCOL_BR_EDR;
    device.controller_type = CONTROLLER_TYPE_PS4Controller;
    uint8_t data[78] = {0x11,0,0,127,127,127,127,0x21,0x11,1,255,0};
    uni_hid_parser_ds4_init_report(&device);
    uni_hid_parser_ds4_parse_input_report(&device, data, sizeof(data));
    assert(known_address((bd_addr_t){1,2,3,4,5,6}));
    assert(!known_address((bd_addr_t){6,5,4,3,2,1}));
    report(&device, &device.controller);
    assert(packet.kind == W_STATE && packet.id == 123);
    assert(packet.data.state.protocol == RG_BT_CLASSIC && packet.data.state.type == RG_BT_PLAYSTATION);
    assert(packet.data.state.buttons == (3 | 1u<<BT_SOUTH | 1u<<BT_L1 | 1u<<BT_SELECT | 1u<<BT_HOME));
    assert(packet.data.state.trigger[0] == 255*4*64);
    uni_hid_parser_ds4_init_report(&device);
    uni_hid_parser_ds4_parse_input_report(&device, data, 77);
    assert(device.controller.gamepad.buttons == 0);
    puts("PASS: Bluepad32 DualShock 4 Classic report, malformed length and WROOM normalization");
}
""")
        exe = directory / "ds4.exe"
        paths = [directory, RG, bp / "include", bt / "include", bt / "src", bt / "src/ble",
                 bt / "src/ble/gatt-service", bt / "src/classic", bt / "platform/embedded"]
        paths += [bt / "3rd-party/bluedroid/encoder/include", bt / "3rd-party/bluedroid/decoder/include",
                  bt / "3rd-party/yxml", bt / "3rd-party/md5"]
        flags = ["-std=gnu11", "-O2"]
        subprocess.run(command + flags + ["-I" + str(p) for p in paths] +
                       [str(test), str(parser_file), "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True)


if __name__ == "__main__":
    main()





