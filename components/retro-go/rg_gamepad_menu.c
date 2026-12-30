#include "rg_system.h"
#if defined(CONFIG_RG_BLUETOOTH) && defined(RG_ENABLE_NETWORKING)
#include "rg_gamepad.h"
#include <string.h>

static const char *const labels[BT_BUTTONS] = {
    "Up", "Right", "Down", "Left", "Select", "Start", "Home", "Capture",
    "East", "South", "North", "West", "L1", "R1", "L2", "R2", "L3", "R3"
};
static const char *const keys[] = {
    "Up", "Right", "Down", "Left", "Select", "Start", "Menu", "Option",
    "A", "B", "X", "Y", "L", "R", "Turbo A", "Turbo B", "Off"
};

static bool snapshot(uint32_t id, rg_bt_snapshot_t *out)
{
    for (int i = 0; i < RG_BT_SLOTS; i++)
        if (rg_bt_snapshot(i, out) && out->state.device_id == id)
            return true;
    return false;
}

static void test_controller(uint32_t id)
{
    rg_input_wait_for_key(RG_KEY_ALL, false, 500);
    rg_bt_snapshot_t pad;
    while (snapshot(id, &pad) && !(rg_input_read_gamepad() & (RG_KEY_MENU | RG_KEY_OPTION)))
    {
        rg_bt_info_t info;
        rg_bt_info(&info);
        rg_gamepad_state_t *s = &pad.state;
        rg_gamepad_profile_t profile;
        if (!rg_bt_profile(id, &profile, false))
            break;
        char buttons[96] = "", battery[12] = "--", latency[24] = "--";
        for (int i = 0; i < BT_BUTTONS; i++)
            if (s->buttons & (1u << i))
            {
                strlcat(buttons, labels[i], sizeof(buttons));
                strlcat(buttons, " ", sizeof(buttons));
            }
        if (s->battery != RG_BT_UNKNOWN_BATTERY)
            snprintf(battery, sizeof(battery), "%u%%", s->battery);
        if (info.latency_us)
            snprintf(latency, sizeof(latency), "%lu us", (unsigned long)info.latency_us);
        rg_gui_draw_message("%s  P%d  %s  %s\n%s\nL %d %d    R %d %d\nLT %u   RT %u\n"
            "Mapped %04lx    %lu Hz\nHost %lu us    Sample age %lu us\n"
            "RPC RTT %s  Lost %lu  Invalid %lu\nMenu / Option to exit",
            s->name, s->player + 1, s->protocol == RG_BT_BLE ? "BLE" : "Classic", battery,
            buttons, s->axis[0], s->axis[1], s->axis[2], s->axis[3], s->trigger[0], s->trigger[1],
            (unsigned long)rg_bt_map(&profile, s), (unsigned long)pad.hz,
            (unsigned long)pad.processing_us, (unsigned long)pad.sample_us,
            latency, (unsigned long)info.dropped, (unsigned long)info.invalid);
        rg_task_delay(80);
    }
    rg_input_wait_for_key(RG_KEY_ALL, false, 500);
}

static void edit_mapping(uint32_t id, rg_gamepad_profile_t *p)
{
    rg_gui_option_t options[BT_BUTTONS+1] = {0};
    for (int i = 0; i < BT_BUTTONS; i++)
        options[i] = (rg_gui_option_t){i, labels[i], (char *)keys[p->keys[i] <= RG_KEY_COUNT ? p->keys[i] : RG_KEY_COUNT],
                                       RG_DIALOG_FLAG_NORMAL, NULL};
    int selected = 0;
    while ((selected = rg_gui_dialog("Button mapping", options, selected)) != RG_DIALOG_CANCELLED)
    {
        rg_gui_option_t choices[RG_KEY_COUNT+2] = {0};
        for (int i = 0; i <= RG_KEY_COUNT; i++)
            choices[i] = (rg_gui_option_t){i, keys[i], NULL, RG_DIALOG_FLAG_NORMAL, NULL};
        int key = rg_gui_dialog(labels[selected], choices, p->keys[selected]);
        if (key != RG_DIALOG_CANCELLED)
        {
            p->keys[selected] = key;
            options[selected].value = (char *)keys[key];
            rg_bt_profile(id, p, true);
        }
    }
}

static void calibration(uint32_t id, rg_gamepad_profile_t *p)
{
    int selected = 0;
    for (;;)
    {
        char values[8][16];
        snprintf(values[0], 16, "%u%%", p->deadzone);
        snprintf(values[1], 16, "%u%%", p->sensitivity);
        snprintf(values[2], 16, "%u%%", p->threshold);
        snprintf(values[3], 16, "%s", p->dpad == 1 ? "Left" : p->dpad == 2 ? "Right" : "Off");
        for (int i = 0; i < 4; i++)
            snprintf(values[4+i], 16, "%s", p->invert & (1 << i) ? "Yes" : "No");
        rg_gui_option_t options[] = {
            {0,"Dead zone",values[0],1,NULL}, {1,"Sensitivity",values[1],1,NULL},
            {2,"Trigger threshold",values[2],1,NULL}, {3,"Stick to D-pad",values[3],1,NULL},
            {4,"Invert left X",values[4],1,NULL}, {5,"Invert left Y",values[5],1,NULL},
            {6,"Invert right X",values[6],1,NULL}, {7,"Invert right Y",values[7],1,NULL},
            {8,"Set neutral position",NULL,1,NULL}, RG_DIALOG_END,
        };
        selected = rg_gui_dialog("Analog calibration", options, selected);
        if (selected == RG_DIALOG_CANCELLED)
            return;
        if (selected < 3)
        {
            uint8_t *value = selected == 0 ? &p->deadzone : selected == 1 ? &p->sensitivity : &p->threshold;
            int limit = selected == 0 ? 90 : selected == 1 ? 200 : 100;
            *value = *value >= limit ? (selected == 1 ? 25 : 0) : *value + 5;
        }
        else if (selected == 3)
            p->dpad = (p->dpad + 1) % 3;
        else if (selected < 8)
            p->invert ^= 1 << (selected-4);
        else
        {
            rg_bt_snapshot_t pad;
            if (snapshot(id, &pad))
                memcpy(p->center, pad.state.axis, sizeof(p->center));
        }
        rg_bt_profile(id, p, true);
    }
}

static void device_menu(rg_bt_peer_t peer)
{
    static const char *const players[] = {"Auto", "Off", "P1", "P2", "P3", "P4"};
    rg_gamepad_profile_t profile;
    if (!rg_bt_profile(peer.id, &profile, false))
        return;
    static const char *const families[] = {"Gamepad", "Xbox", "PlayStation", "Nintendo"};
    int selected = 0;
    for (;;)
    {
        rg_bt_snapshot_t pad;
        bool online = snapshot(peer.id, &pad);
        char status[64], battery[12] = "--";
        if (online && pad.state.battery != RG_BT_UNKNOWN_BATTERY)
            snprintf(battery, sizeof(battery), "%u%%", pad.state.battery);
        snprintf(status, sizeof(status), "%s  %s  %s  %s", families[peer.type <= RG_BT_NINTENDO ? peer.type : 0],
                 online ? "Connected" : "Offline", peer.protocol == RG_BT_BLE ? "BLE" : "Classic", battery);
        const char *assignment = players[peer.assignment + 2];
        if (online && peer.assignment == RG_INPUT_PLAYER_AUTO)
            assignment = players[pad.state.player + 2];
        rg_gui_option_t options[] = {
            {0,status,NULL,RG_DIALOG_FLAG_MESSAGE,NULL},
            {1,"Player assignment",(char *)assignment,1,NULL},
            {2,"Button mapping",NULL,1,NULL}, {3,"Analog calibration",NULL,1,NULL},
            {4,"Controller test",NULL,online ? 1 : 0,NULL},
            {5,"Identify by vibration",NULL,online && (pad.state.capabilities & RG_BT_RUMBLE) ? 1 : 0,NULL},
            {6,"Disconnect",NULL,online ? 1 : 0,NULL},
            {7,"Forget controller",NULL,1,NULL}, {8,"Reset profile",NULL,1,NULL}, RG_DIALOG_END,
        };
        selected = rg_gui_dialog(peer.name, options, selected);
        switch (selected)
        {
        case 1:
            peer.assignment = peer.assignment == RG_PLAYER_4 ? RG_INPUT_PLAYER_AUTO : peer.assignment + 1;
            rg_bt_assignment(peer.id, peer.assignment);
            break;
        case 2: edit_mapping(peer.id, &profile); break;
        case 3: calibration(peer.id, &profile); break;
        case 4: test_controller(peer.id); break;
        case 5: rg_bt_command((rg_bt_command_t){.op = BT_RUMBLE, .id = peer.id, .duration = 300, .strong = 180, .weak = 100}); break;
        case 6: rg_bt_command((rg_bt_command_t){.op = BT_DISCONNECT, .id = peer.id}); return;
        case 7:
            if (rg_gui_confirm("Forget controller?", peer.name, false))
            {
                rg_bt_command((rg_bt_command_t){.op = BT_FORGET, .id = peer.id});
                return;
            }
            break;
        case 8: rg_bt_defaults(&profile); rg_bt_profile(peer.id, &profile, true); break;
        default: return;
        }
    }
}

static void devices(bool connected_only)
{
    rg_bt_peer_t peers[8];
    rg_gui_option_t options[9] = {0};
    int count = 0;
    for (int i = 0; i < 8; i++)
    {
        rg_bt_snapshot_t pad;
        if (!rg_bt_peer(i, &peers[count]))
            continue;
        bool online = snapshot(peers[count].id, &pad);
        if (!online && connected_only)
            continue;
        options[count] = (rg_gui_option_t){count, peers[count].name, online ? "Connected" : "Offline", 1, NULL};
        count++;
    }
    if (!count)
        rg_gui_alert("Controllers", "No controllers found.");
    else
    {
        int index = rg_gui_dialog(connected_only ? "Connected controllers" : "Paired controllers", options, 0);
        if (index != RG_DIALOG_CANCELLED)
            device_menu(peers[index]);
    }
}

static void pair(void)
{
    rg_bt_info_t info;
    rg_bt_info(&info);
    if (!info.available || !rg_bt_command((rg_bt_command_t){.op = BT_PAIR, .value = 1}))
    {
        rg_gui_alert("Bluetooth", info.status);
        return;
    }
    rg_input_wait_for_key(RG_KEY_ALL, false, 500);
    int64_t start = rg_system_timer();
    while (rg_system_timer() - start < 30000000)
    {
        rg_bt_info(&info);
        if ((!info.pairing && rg_system_timer() - start > 1500000) || !info.available ||
            (rg_input_read_gamepad() & (RG_KEY_B | RG_KEY_MENU)))
            break;
        rg_gui_draw_message("%s\n%s\n%lld s remaining\nB to stop",
            info.protocols & RG_BT_CLASSIC ? "Classic or BLE" : "BLE only. Classic controllers cannot connect.",
            info.status, (long long)(30 - (rg_system_timer() - start)/1000000));
        rg_task_delay(150);
    }
    rg_bt_command((rg_bt_command_t){.op = BT_PAIR});
    rg_input_wait_for_key(RG_KEY_ALL, false, 500);
}

void rg_bt_menu(void)
{
    int selected = 0;
    for (;;)
    {
        rg_bt_info_t info;
        rg_bt_info(&info);
        rg_gui_option_t options[] = {
            {0,"Bluetooth",info.enabled ? (info.available ? "On" : "Waiting") : "Off",1,NULL},
            {1,"Pair new controller",NULL,info.available ? 1 : 0,NULL},
            {2,"Connected controllers",NULL,1,NULL}, {3,"Paired controllers",NULL,1,NULL},
            {4,"Share P1",info.shared ? "Yes" : "No",1,NULL},
            {5,"Auto reconnect",info.reconnect ? "On" : "Off",1,NULL},
            {6,"Vibration",info.rumble ? "On" : "Off",1,NULL},
            {7,"Wi-Fi during gameplay",info.wifi == 1 ? "Enabled" : info.wifi == 2 ? "Performance" : "Disabled",1,NULL},
            {8,"Bluetooth diagnostics",NULL,1,NULL}, {9,"Clear Bluetooth bonds",NULL,info.available ? 1 : 0,NULL},
            RG_DIALOG_END,
        };
        selected = rg_gui_dialog("Controllers", options, selected);
        switch (selected)
        {
        case 0: rg_bt_setting("Enabled", !info.enabled); break;
        case 1: pair(); break;
        case 2: case 3: devices(selected == 2); break;
        case 4: rg_bt_setting("Shared", !info.shared); break;
        case 5: rg_bt_setting("Reconnect", !info.reconnect); break;
        case 6: rg_bt_setting("Rumble", !info.rumble); break;
        case 7: rg_bt_setting("WiFi", (info.wifi+1)%3); break;
        case 8: {
            char text[200];
            snprintf(text, sizeof(text), "%s   %s\n%s\nHost %s   Radio %s   %s\nLimit %u   Lost %lu   Invalid %lu",
                info.radio, info.protocols & RG_BT_CLASSIC ? "Classic + BLE" : "BLE only",
                info.status, info.host_version, info.firmware[0] ? info.firmware : "--", info.transport, info.limit,
                (unsigned long)info.dropped, (unsigned long)info.invalid);
            rg_gui_alert("Bluetooth diagnostics", text);
            break;
        }
        case 9:
            if (rg_gui_confirm("Clear Bluetooth bonds?", "Pair controllers again to use them.", false))
                rg_bt_command((rg_bt_command_t){.op = BT_CLEAR});
            break;
        default: rg_settings_commit(); return;
        }
    }
}
#endif

