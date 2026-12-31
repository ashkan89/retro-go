"""Host regression tests for Bluetooth mapping, HOGP, wire framing and player routing."""
import argparse
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
RG = ROOT / "components/retro-go"

# Use the production manager with only the RTOS, flash and radio calls stubbed.
PRELUDE = r"""
#define CONFIG_RG_BLUETOOTH 1
#define RG_ENABLE_NETWORKING 1
#include "rg_input.h"
#include "rg_gamepad.h"
#include "rg_gamepad_hid.h"
#include "rg_gamepad_wire.h"
#include <assert.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
typedef HANDLE thrd_t;
typedef CRITICAL_SECTION mtx_t;
#define mtx_init(m,t) InitializeCriticalSection(m)
#define mtx_lock(m) EnterCriticalSection(m)
#define mtx_unlock(m) LeaveCriticalSection(m)
#define mtx_destroy(m) DeleteCriticalSection(m)
#define thrd_create(t,f,a) ((*(t) = CreateThread(NULL,0,(LPTHREAD_START_ROUTINE)(f),a,0,NULL)) != NULL)
#define thrd_success 1
#define thrd_join(t,r) do { WaitForSingleObject(t,INFINITE); CloseHandle(t); } while(0)
#else
#include <threads.h>
#endif
#include <stdatomic.h>
#include <time.h>

#define CONFIG_RG_BT_MAX_CONTROLLERS 4
#define CONFIG_ESP_HOSTED_CP_TARGET_ESP32 1
typedef int portMUX_TYPE;
typedef int nvs_handle_t;
typedef void *QueueHandle_t;
typedef void *SemaphoreHandle_t;
typedef int StaticSemaphore_t;
#define portMUX_INITIALIZER_UNLOCKED 0
#define portENTER_CRITICAL(x) mtx_lock(&mutex)
#define portEXIT_CRITICAL(x) mtx_unlock(&mutex)
#define pdTRUE 1
#define xQueueSend(a,b,c) 1
static mtx_t mutex;
static atomic_llong clock_us;
static int64_t esp_timer_get_time(void) { return atomic_fetch_add(&clock_us, 1); }
static void strlcpy(char *to, const char *from, size_t size) { snprintf(to, size, "%s", from); }
typedef struct { const char *configNs, *name; } rg_app_t;
static rg_app_t app = {"nes","retro-core"};
static void *dummy;
#define rg_system_get_app() (&app)
static char data_store[128], profile_name[48];
static char *rg_settings_get_string(const char *ns, const char *key, const char *fallback)
{
    if (strcmp(key, profile_name)) return NULL;
    char *copy = malloc(strlen(data_store) + 1);
    return strcpy(copy, data_store);
}
static void rg_settings_set_string(const char *ns, const char *key, const char *value)
{
    strcpy(data_store, value);
    strcpy(profile_name, key);
}
"""

SDIO_TEST = r"""
#include "rg_hosted_sdio.h"
#define ESP_TX_BUFFER_MAX 4096
#define ESP_RX_BYTE_MAX 1048576
#define ESP_SLAVE_LEN_MASK (ESP_RX_BYTE_MAX - 1)
#define ESP_SLAVE_PACKET_LEN_REG 0x60
#define CONFIG_ESP_HOSTED_SDIO_RX_Q_SIZE 20
#define ACQUIRE_LOCK false
#define ESP_RST_SW 1
#define ESP_LOGI(...) ((void)0)
#define TRANSPORT_RX_ACTIVE 1
rg_sdio_session_t rg_sdio_session;
static uint32_t sdio_tx_buf_count, sdio_rx_byte_count, packet_length, credits;
static int reset_reason, active, init_error;
static void *sdio_bus_lock = &dummy;
static int esp_reset_reason(void) { return reset_reason; }
static int transport_card_init(void *bus, int timeout) { return init_error; }
static int is_transport_tx_ready(void) { return active; }
static void set_transport_state(int state) { active = state; }
static int lock_bus(void *bus, int timeout) { return 0; }
static int sdio_get_tx_buffer_num(uint32_t *count, bool lock) { *count = credits; return 0; }
static int read_reg(void *bus, uint32_t reg, uint8_t *data, size_t len, bool lock)
{
    assert(reg == ESP_SLAVE_PACKET_LEN_REG && len == sizeof(packet_length));
    memcpy(data, &packet_length, len);
    return 0;
}
static struct {
    struct {
        int (*_h_lock_mutex)(void *, int);
        int (*_h_sdio_read_reg)(void *, uint32_t, uint8_t *, size_t, bool);
    } *funcs;
} g_h;
#include "rg_hosted_sdio.inc"

static void sdio_handoff(void)
{
    g_h.funcs = &(typeof(*g_h.funcs)){lock_bus, read_reg};
    active = 1;
    reset_reason = ESP_RST_SW;
    credits = 20;
    sdio_tx_buf_count = 17;
    sdio_rx_byte_count = packet_length = 456;
    rg_hosted_sdio_prepare_restart(true);
    active = sdio_tx_buf_count = sdio_rx_byte_count = 0;
    assert(rg_hosted_sdio_resume(&dummy));
    assert(active && sdio_tx_buf_count == 17 && sdio_rx_byte_count == 456);
    assert(!rg_hosted_sdio_resume(&dummy)); // A saved session is single-use.
    rg_hosted_sdio_prepare_restart(true);
    packet_length = 0;
    active = sdio_tx_buf_count = sdio_rx_byte_count = 0;
    assert(!rg_hosted_sdio_resume(&dummy));
    assert(!active && !sdio_tx_buf_count && !sdio_rx_byte_count);
    active = 1;
    rg_hosted_sdio_prepare_restart(true);
    reset_reason = 0;
    assert(!rg_hosted_sdio_resume(&dummy));
    reset_reason = ESP_RST_SW;
    rg_hosted_sdio_prepare_restart(false);
    assert(!rg_hosted_sdio_resume(&dummy));
    rg_hosted_sdio_prepare_restart(true);
    init_error = 1;
    assert(!rg_hosted_sdio_resume(&dummy));
    puts("PASS: SDIO warm reboot, stale counter rejection, cold boot and failed initialization");
}
"""

TESTS = r"""
static void hid(void)
{
    const uint8_t generic[] = {
        5,1,9,5,0xa1,1,0x85,1,0x15,0x81,0x25,0x7f,0x75,8,0x95,2,
        9,0x30,9,0x31,0x81,2,0x15,0,0x25,7,0x75,4,0x95,1,9,0x39,0x81,0x42,
        0x75,4,0x81,1,5,9,0x19,1,0x29,8,0x15,0,0x25,1,0x75,1,0x95,8,0x81,2,0xc0
    };
    rg_hid_map_t map;
    assert(rg_hid_parse(&map, generic, sizeof(generic), false));
    uint8_t sample[] = {0x81,0x7f,7,3};
    rg_gamepad_state_t s = {0};
    assert(rg_hid_decode(&map, 1, sample, sizeof(sample), &s));
    assert(s.axis[0] == -32768 && s.axis[1] == 32767);
    assert(s.buttons == (9 | 1<<BT_SOUTH | 1<<BT_EAST));
    assert(!rg_hid_decode(&map, 1, sample, 3, &s));
    assert(!rg_hid_decode(&map, 2, sample, sizeof(sample), &s));
    assert(s.buttons == (9 | 1<<BT_SOUTH | 1<<BT_EAST));
    for (unsigned i=0; i<sizeof(generic); i++)
        assert(!rg_hid_parse(&map, generic, i, false));
    const uint8_t xbox[] = {
        5,1,9,5,0xa1,1,0x85,1,0x15,0,0x26,0xff,0xff,0x75,16,0x95,4,
        9,0x30,9,0x31,9,0x32,9,0x35,0x81,2,5,2,9,0xc5,9,0xc4,0x26,0xff,3,
        0x75,10,0x95,2,0x81,2,0x75,4,0x95,1,0x81,1,5,9,0x19,1,0x29,16,
        0x25,1,0x75,1,0x95,16,0x81,2,0x85,3,0x91,2,0xc0
    };
    assert(rg_hid_parse(&map, xbox, sizeof(xbox), true));
    uint8_t report[] = {0,0,255,255,0,128,0,128,255,3,0,0x09,0x14};
    assert(rg_hid_decode(&map,1,report,sizeof(report),&s));
    assert(s.trigger[0] == 65535 && s.trigger[1] == 0 && map.rumble);
    assert(s.buttons & 1<<BT_WEST);
    assert(s.buttons & 1<<BT_HOME);
    assert(s.buttons & 1<<BT_SELECT);
    uint8_t output[8];
    assert(rg_hid_xbox_output(output, &(rg_bt_command_t){.op=BT_RUMBLE,.duration=250,.strong=255}));
    assert(output[0]==15 && output[3]==100 && output[5]==25);
    assert(!rg_hid_parse(&map, (uint8_t[]){0x75,0xff}, 2, false));
}

static void mapping(void)
{
    rg_gamepad_profile_t p;
    rg_bt_defaults(&p);
    rg_gamepad_state_t s = {.axis={2000,-500,0,0}, .buttons=1<<BT_SOUTH};
    assert(rg_bt_map(&p,&s)==RG_KEY_B);
    p.keys[BT_SOUTH]=14;
    p.invert=1;
    s.axis[0]=30000;
    s.trigger[1]=65535;
    assert(rg_bt_map(&p,&s)==(RG_KEY_TURBO_A|RG_KEY_LEFT|RG_KEY_R));
    p.center[0]=30000;
    assert(rg_bt_map(&p,&s)==(RG_KEY_TURBO_A|RG_KEY_R));
    p.keys[BT_SOUTH]=16;
    assert(rg_bt_map(&p,&s)==RG_KEY_R);
}

static void wire(void)
{
    for (int i=W_HELLO;i<=W_COMMAND;i++)
    {
        rg_wire_t packet = {.kind=i,.seq=7,.id=42}, decoded;
        size_t length = rg_wire_encode(&packet);
        assert(rg_wire_decode(&decoded,&packet,length));
        assert(!rg_wire_decode(&decoded,&packet,length-1));
        assert(!rg_wire_decode(&decoded,&packet,length+1));
        for (size_t j=0;j<length;j++)
        {
            ((uint8_t *)&packet)[j]^=1;
            assert(!rg_wire_decode(&decoded,&packet,length));
            ((uint8_t *)&packet)[j]^=1;
        }
    }
}

static bool support_handoff;
static unsigned commands_sent;
static rg_wire_t last_command;
static int esp_hosted_configure_heartbeat(bool enable, int seconds) { return 0; }
static void rg_task_delay(int ms) { clock_us += ms * 1000; }
static int esp_hosted_send_custom_data(uint32_t id, const uint8_t *data, size_t size)
{
    assert(rg_wire_decode(&last_command, data, size));
    commands_sent++;
    if (last_command.data.command.op == BT_HANDOFF)
    {
        rg_wire_t ack = {.kind=W_HELLO, .seq=received+1,
            .data.hello={.limit=4,.enabled=support_handoff ? RG_BT_HANDOFF_ACK : 1,
                         .revision=1,.echo=last_command.seq}};
        size = rg_wire_encode(&ack);
        receive(id, (uint8_t *)&ack, size, NULL);
    }
    return 0;
}

static void wroom_transport(void)
{
    mtx_init(&mutex,mtx_plain);
    commands = &dummy;
    info.enabled = info.shared = true;
    info.protocols = RG_BT_CLASSIC | RG_BT_BLE;
    for (int i=0;i<MAX_PEERS;i++) rg_bt_defaults(&profiles[i]);
    rg_wire_t packet = {.kind=W_HELLO, .seq=1,
        .data.hello={.limit=4,.enabled=1,.revision=1}};
    size_t size = rg_wire_encode(&packet);
    receive(RG_BT_MSG_ID, (uint8_t *)&packet, size, NULL);
    assert(info.available);
    packet = (rg_wire_t){.kind=W_STATE, .seq=2, .id=1,
        .data.state={.protocol=RG_BT_CLASSIC,.buttons=1<<BT_SOUTH,.battery=255}};
    size = rg_wire_encode(&packet);
    receive(RG_BT_MSG_ID, (uint8_t *)&packet, size, NULL);
    assert(rg_bt_input(0,0,true) == RG_KEY_B);
    packet.crc ^= 1;
    receive(RG_BT_MSG_ID, (uint8_t *)&packet, size, NULL);
    assert(info.invalid == 1 && rg_bt_input(0,0,true) == RG_KEY_B);
    packet = (rg_wire_t){.kind=W_HELLO, .seq=4,
        .data.hello={.limit=4,.enabled=1,.revision=1}};
    size = rg_wire_encode(&packet);
    receive(RG_BT_MSG_ID, (uint8_t *)&packet, size, NULL);
    assert(info.dropped == 1 && resync && rg_bt_input(0,0,true) == 0);
    packet.seq++;
    packet.data.hello.revision++;
    size = rg_wire_encode(&packet);
    receive(RG_BT_MSG_ID, (uint8_t *)&packet, size, NULL);
    assert(!info.available);
    registered = true;
    assert(!rg_bt_backend_handoff()); // A legacy companion only sends ordinary heartbeats.
    support_handoff = true;
    assert(rg_bt_backend_handoff());
    assert(commands_sent == 2 && last_command.data.command.op == BT_HANDOFF);
    resync = false;
    rg_bt_backend_command(&(rg_bt_command_t){.op=BT_ENABLE,.value=1});
    rg_bt_backend_tick();
    assert(last_command.data.command.op == BT_PROBE && last_command.data.command.value == 1);
    assert(!resync);
    memset(peers,0,sizeof(peers));
    mtx_destroy(&mutex);
}

#ifdef _WIN32
static DWORD WINAPI update(void *arg)
#else
static int update(void *arg)
#endif
{
    for (int i=0; i<10000; i++)
        rg_bt_report(&(rg_gamepad_state_t){.device_id=1,.sequence=i,.protocol=RG_BT_BLE,
            .buttons=(i&1)<<BT_EAST,.axis={i,-i}});
    return 0;
}

static void routing(void)
{
    mtx_init(&mutex,mtx_plain);
    commands = &dummy;
    info.enabled = info.available = info.shared = true;
    for (int i=0;i<MAX_PEERS;i++) rg_bt_defaults(&profiles[i]);
    for (int i=0;i<4;i++)
        rg_bt_report(&(rg_gamepad_state_t){.device_id=i+1,.protocol=RG_BT_BLE,.buttons=1<<i});
    for (int i=0;i<4;i++) assert(rg_bt_input(i,0,true)==1u<<i);
    rg_bt_physical_players(1u << RG_PLAYER_2);
    assert(rg_bt_input(1,RG_KEY_X,true)==RG_KEY_X);
    rg_bt_physical_players(0);
    rg_bt_assignment(1,RG_PLAYER_4);
    assert(rg_bt_input(3,0,true)==RG_KEY_UP);
    rg_bt_disconnect(1);
    assert(!(rg_bt_input(3,0,true)&RG_KEY_UP));
    rg_bt_report(&(rg_gamepad_state_t){.device_id=1,.protocol=RG_BT_CLASSIC,.buttons=1<<BT_EAST});
    rg_bt_report(&(rg_gamepad_state_t){.device_id=1,.protocol=RG_BT_CLASSIC});
    assert(rg_bt_input(3,0,true)==RG_KEY_A);
    assert(rg_bt_input(3,0,true)==0);
    info.protocols=RG_BT_BLE;
    rg_bt_report(&(rg_gamepad_state_t){.device_id=1,.protocol=RG_BT_CLASSIC,.buttons=1<<BT_EAST});
    assert(rg_bt_input(3,0,true)==0);
    rg_gamepad_profile_t p;
    assert(rg_bt_profile(1,&p,false));
    p.deadzone=25;
    assert(rg_bt_profile(1,&p,true));
    rg_bt_defaults(&profiles[0]);
    load_profile(0);
    assert(profiles[0].deadzone==25);
    app.configNs="snes";
    rg_bt_defaults(&profiles[0]);
    load_profile(0);
    assert(profiles[0].deadzone==15);
    app.name="launcher";
    assert(rg_bt_profile(1,&p,true));
    app.name="retro-core";
    load_profile(0);
    assert(profiles[0].deadzone==25);
    thrd_t writer;
    assert(thrd_create(&writer,update,NULL)==thrd_success);
    for (int i=0;i<10000;i++)
    {
        rg_bt_snapshot_t snap;
        assert(rg_bt_snapshot(0,&snap));
        assert(snap.state.axis[0]==-snap.state.axis[1]);
        rg_bt_input(3,0,true);
    }
    thrd_join(writer,NULL);
    rg_bt_status("Transport failed",false,false);
    for (int i=0;i<4;i++) assert(rg_bt_input(i,RG_KEY_B,true)==RG_KEY_B);
    mtx_destroy(&mutex);
}

#ifdef BENCHMARK
/* Host-only timing. The manager still uses the simulated RTOS clock. */
static uint64_t ticks(void)
{
#ifdef _WIN32
    LARGE_INTEGER counter;
    QueryPerformanceCounter(&counter);
    return counter.QuadPart;
#else
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return now.tv_sec * 1000000000ULL + now.tv_nsec;
#endif
}

static int compare_ticks(const void *left, const void *right)
{
    uint64_t a = *(const uint64_t *)left, b = *(const uint64_t *)right;
    return (a > b) - (a < b);
}

static void benchmark(void)
{
    enum { SAMPLES = 100000, WARMUP = 5000, BATCH = 100 };
    static uint64_t times[SAMPLES];
    double frequency = 1e9;
#ifdef _WIN32
    LARGE_INTEGER counter;
    QueryPerformanceFrequency(&counter);
    frequency = counter.QuadPart;
#endif
    const uint8_t descriptor[] = {
        5,1,9,5,0xa1,1,0x85,1,0x15,0,0x26,0xff,0xff,0x75,16,0x95,4,
        9,0x30,9,0x31,9,0x32,9,0x35,0x81,2,5,9,0x19,1,0x29,16,
        0x25,1,0x75,1,0x95,16,0x81,2,0xc0
    };
    rg_hid_map_t map;
    assert(rg_hid_parse(&map, descriptor, sizeof(descriptor), true));
    mtx_init(&mutex,mtx_plain);
    memset(peers, 0, sizeof(peers));
    info.protocols = RG_BT_BLE;
    info.enabled = info.available = info.shared = true;
    for (int i=0;i<MAX_PEERS;i++) rg_bt_defaults(&profiles[i]);
    for (int pads = 1; pads <= 4; pads *= 2)
    {
        rg_bt_disconnect(0);
        uint64_t batch_ticks = 0;
        // Measure a batch as well as individual samples on coarse host clocks.
        for (int pass=0; pass<2; pass++)
        {
            int batch = pass ? 1 : BATCH;
            for (int i=0; i<SAMPLES+WARMUP; i+=batch)
            {
                uint64_t start = ticks();
                for (int j=i; j<i+batch; j++)
                {
                    int player = j % pads;
                    rg_gamepad_state_t state = {.device_id=player+1, .protocol=RG_BT_BLE, .sequence=j};
                    uint8_t report[] = {j,128,0,128,0,128,0,128,(j/pads)&1,0};
                    assert(rg_hid_decode(&map, 1, report, sizeof(report), &state));
                    rg_bt_report(&state);
                    uint32_t keys = rg_bt_input(player, 0, true);
                    assert(!!(keys & RG_KEY_B) == report[8]);
                }
                uint64_t elapsed = ticks() - start;
                if (i < WARMUP) continue;
                if (pass) times[i-WARMUP] = elapsed;
                else batch_ticks += elapsed;
            }
        }
        qsort(times, SAMPLES, sizeof(times[0]), compare_ticks);
        printf("Host only, %d pads, mean %.3f us, median %.3f us, p95 %.3f us\n",
               pads, batch_ticks*1e6/frequency/SAMPLES, times[SAMPLES/2]*1e6/frequency,
               times[SAMPLES*95/100-1]*1e6/frequency);
    }
    mtx_destroy(&mutex);
}
#endif

int main(void) {
    hid(); mapping(); wire(); wroom_transport(); routing(); sdio_handoff();
    puts("PASS: WROOM wire validation, sequence loss, handoff acknowledgement and snapshot resync");
    puts("PASS: HID, Xbox BLE, mapping, CRC, four players, short presses, profiles, concurrency and link loss");
#ifdef BENCHMARK
    benchmark();
#endif
}
"""


def check_targets():
    counts = {"ESP32": 0, "ESP32C61": 0}
    for path in (RG / "targets").glob("esp32-p4*-n16r32-*/sdkconfig"):
        settings = set(path.read_text().splitlines())
        radio, = [name for name in counts if f"CONFIG_ESP_HOSTED_CP_TARGET_{name}=y" in settings]
        counts[radio] += 1
        assert "# CONFIG_RG_BLUETOOTH is not set" in settings, path
        assert "# CONFIG_BT_ENABLED is not set" in settings, path
        assert not any(line.startswith(("CONFIG_BT_", "CONFIG_ESP_HOSTED_ENABLE_BT_",
                                        "CONFIG_ESP_HOSTED_NIMBLE_")) for line in settings), path
        assert radio == ("ESP32C61" if path.parent.name.startswith("esp32-p4x-") else "ESP32"), path
        if radio == "ESP32C61":
            assert "CONFIG_ESP_HOSTED_SDIO_CLOCK_FREQ_KHZ=20000" in settings
        else:
            assert "CONFIG_ESP_HOSTED_ENABLE_PEER_DATA_TRANSFER=y" in settings
            assert "CONFIG_ESP_HOSTED_SDIO_CLOCK_FREQ_KHZ=1000" in settings
    assert counts == {"ESP32": 6, "ESP32C61": 6}
    print("PASS: 6 WROOM and 6 C61 board profiles")


def main():
    check_targets()
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cc", default="cc")
    parser.add_argument("--benchmark", action="store_true", help="Time synthetic host-side input processing")
    args = parser.parse_args()
    compiler = Path(args.cc)
    command = [str(compiler.resolve()) if compiler.exists() else args.cc]
    if compiler.stem == "zig":
        command.append("cc")
    if args.benchmark:
        command.extend(["-DBENCHMARK", "-D_POSIX_C_SOURCE=200809L"])
    source = (RG / "rg_gamepad.c").read_text()
    manager = source[source.index("#define NS_BT"):source.index("static void hosted_event")]
    wroom = (RG / "rg_gamepad_wroom.c").read_text()
    receiver = wroom[wroom.index("static uint32_t outgoing"):wroom.index("bool rg_bt_backend_start")]
    backend = wroom[wroom.index("void rg_bt_backend_command"):wroom.rindex("#endif")]
    with tempfile.TemporaryDirectory() as directory:
        test = Path(directory) / "gamepad.c"
        (Path(directory) / "esp_system.h").write_text("")
        test.write_text(PRELUDE + "#define ESP_OK 0\n" + manager + receiver + SDIO_TEST + TESTS + backend)
        executable = Path(directory) / "gamepad.exe"
        subprocess.run(command + ["-std=gnu11", "-O2", "-I", directory, "-I", str(RG), str(test),
                                  str(RG / "rg_gamepad_map.c"), str(RG / "rg_gamepad_hid.c"),
                                  "-o", str(executable)], check=True)
        subprocess.run([str(executable)], check=True)


if __name__ == "__main__":
    main()




