#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef enum
{
    RG_KEY_UP      = (1 << 0),
    RG_KEY_RIGHT   = (1 << 1),
    RG_KEY_DOWN    = (1 << 2),
    RG_KEY_LEFT    = (1 << 3),
    RG_KEY_SELECT  = (1 << 4),
    RG_KEY_START   = (1 << 5),
    RG_KEY_MENU    = (1 << 6),
    RG_KEY_OPTION  = (1 << 7),
    RG_KEY_A       = (1 << 8),
    RG_KEY_B       = (1 << 9),
    RG_KEY_X       = (1 << 10),
    RG_KEY_Y       = (1 << 11),
    RG_KEY_L       = (1 << 12),
    RG_KEY_R       = (1 << 13),
    RG_KEY_TURBO_A = (1 << 14),
    RG_KEY_TURBO_B = (1 << 15),
    RG_KEY_COUNT   = 16,
    RG_KEY_TURBO   = RG_KEY_TURBO_A | RG_KEY_TURBO_B,
    RG_KEY_ANY     = 0xFFFF,
    RG_KEY_ALL     = 0xFFFF,
    RG_KEY_NONE    = 0,
} rg_key_t;

// #define RG_GAMEPAD_ADC_MAP {{}, ...} to use ADC driver
typedef struct
{
    rg_key_t key;
    int unit;   // adc_unit_t
    int channel;// adc_channel_t
    int atten;  // adc_atten_t
    int min, max;
} rg_keymap_adc_t;

// #define RG_GAMEPAD_GPIO_MAP {{}, ...} to use GPIO driver
typedef struct
{
    rg_key_t key;
    int num;      // gpio_num_t
    int pullup;   // Enable pullup (if supported by pin)
    int pulldown; // Enable pulldown (if supported by pin)
    int level;    // 0-1
} rg_keymap_gpio_t;

// #define RG_GAMEPAD_I2C_MAP {{}, ...} to use I2C driver
typedef struct
{
    rg_key_t key;
    int num;      // pin (or bit) number
    int pullup;   // Enable pullup (if supported by chip, currently MCP23017)
    int pulldown; // Enable pullup (if supported by chip, currently none)
    int level;    // 0-1
} rg_keymap_i2c_t;

// #define RG_GAMEPAD_KBD_MAP {{}, ...} for Keyboard driver
typedef struct
{
    rg_key_t key;
    uint32_t src;
} rg_keymap_kbd_t;

// #define RG_GAMEPAD_SERIAL_MAP {{}, ...} to use Serial (74164, SNES, etc) driver
typedef struct
{
    rg_key_t key;
    int num;    // pin (or bit) number
    int level;  // 0-1
} rg_keymap_serial_t;

// #define RG_GAMEPAD_VIRT_MAP {{}, ...} to add virtual buttons (eg start+select = menu)
typedef struct
{
    rg_key_t key;
    uint32_t src;
} rg_keymap_virt_t;

// FIXME: Create a single unified keymap...
// ...

typedef struct
{
    float level;
    float volts;
    bool present;
    bool charging;
} rg_battery_t;

#define RG_BATTERY_LOW_PERCENT 10.f

// Local multiplayer: which player a physical input source's presses count towards.
typedef enum
{
    RG_PLAYER_1 = 0,
    RG_PLAYER_2 = 1,
#if defined(CONFIG_RG_BLUETOOTH) && defined(RG_ENABLE_NETWORKING)
    RG_PLAYER_3,
    RG_PLAYER_4,
#endif
    RG_PLAYER_COUNT,
} rg_player_t;

// A physical input source that can independently be assigned to a player.
typedef enum
{
    RG_INPUT_SOURCE_BUILTIN = 0,
    RG_INPUT_SOURCE_USB_GAMEPAD_1,
    RG_INPUT_SOURCE_USB_GAMEPAD_2,
    RG_INPUT_SOURCE_USB_KEYBOARD,
    RG_INPUT_SOURCE_USB_MOUSE,
    RG_INPUT_SOURCE_XINPUT_1,
    RG_INPUT_SOURCE_XINPUT_2,
    RG_INPUT_SOURCE_COUNT,
} rg_input_source_t;

// Stored assignment values (in addition to RG_PLAYER_1/RG_PLAYER_2):
#define RG_INPUT_PLAYER_AUTO (-2) // Resolve USB controllers in connection order
#define RG_INPUT_PLAYER_OFF  (-1) // Never contributes to any player

typedef struct
{
    int dx, dy, wheel, pan;
    uint32_t buttons, pressed;
} rg_mouse_t;

// USB keyboard usages, including modifiers, and relative mouse movement.
// Reading a mouse consumes its movement and press edges.
bool rg_input_keyboard(uint32_t keys[8]);
int rg_input_key_character(uint8_t usage, bool shift);
bool rg_input_mouse(rg_mouse_t *mouse);
void rg_input_native_devices(bool keyboard, bool mouse);
void rg_input_ui_mode(bool active, bool text);
static inline bool rg_input_key_down(const uint32_t keys[8], uint8_t usage)
{
    return (keys[usage / 32] & (1u << (usage % 32))) != 0;
}

void rg_input_init(void);
void rg_input_deinit(void);
void rg_input_load_settings(void); // Must be called after rg_settings_init()
bool rg_input_key_is_present(rg_key_t mask);
bool rg_input_key_is_pressed(rg_key_t mask);
bool rg_input_wait_for_key(rg_key_t mask, bool pressed, int timeout_ms);
uint32_t rg_input_read_gamepad(void);
uint32_t rg_input_read_gamepad_unfiltered(void);
// Physical logical keys, including Turbo A/B. P1 still honors screen wake filtering.
uint32_t rg_input_read_gamepad_player(rg_player_t player);
void rg_input_rumble(rg_player_t player, uint8_t strong, uint8_t weak, uint16_t duration_ms);
// Gameplay bindings are scoped to the current emulator. Menu controls
// stay available even when the game uses a different button arrangement.
void rg_input_load_game_mapping(void);
rg_key_t rg_input_game_binding(int index);
void rg_input_set_game_binding(int index, rg_key_t key);
uint32_t rg_input_map_gameplay(uint32_t keys);
// Call once per emulated frame (or game tic) for each player.
uint32_t rg_input_apply_turbo(uint32_t keys, rg_player_t player);
static inline uint32_t rg_input_read_gamepad_gameplay(rg_player_t player)
{
    return rg_input_apply_turbo(rg_input_read_gamepad_player(player), player);
}
rg_battery_t rg_input_read_battery(void);
bool rg_input_read_gamepad_raw(uint32_t *out);
bool rg_input_read_battery_raw(rg_battery_t *out);
const char *rg_input_get_key_name(rg_key_t key);

// Local multiplayer: source discovery and player assignment.
bool rg_input_source_connected(rg_input_source_t source);
const char *rg_input_source_name(rg_input_source_t source);
int rg_input_source_get_assignment(rg_input_source_t source); // Raw stored value: RG_INPUT_PLAYER_AUTO/OFF or a player index
void rg_input_source_set_assignment(rg_input_source_t source, int assignment);
int rg_input_source_get_player(rg_input_source_t source); // Resolved player index, or RG_INPUT_PLAYER_OFF if unassigned
