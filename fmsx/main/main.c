#include <rg_system.h>
#include <string.h>

#define AUDIO_SAMPLE_RATE (32000)

static rg_surface_t *updates[2];
static rg_surface_t *currentUpdate;
static rg_app_t *app;
static uint64_t audio_remainder;

static int JoyState, LastKey, InMenu, InKeyboard;
static int KeyboardCol, KeyboardRow, KeyboardKey;
static int64_t KeyboardDebounce = 0;
static int64_t FrameStartTime;
static uint32_t audioWaitStart;
#ifdef RG_PERF_PROFILE
static rg_perf_mark_t frameMark;
#endif
static int KeyboardEmulation, CropPicture, MousePort;
static char *PendingLoadSTA = NULL;

#define BPS16
#define BPP16
#define UNIX
#define GenericSetVideo SetVideo
#define LSB_FIRST
#define NARROW
#define WIDTH 256
#define HEIGHT 228
#define XKEYS 12
#define YKEYS 6

void PutImage(void);

static uint16_t BPal[256];
static uint16_t XPal[80];
static uint16_t XPal0;
static uint16_t *XBuf;

#include <fmsx.h>

static Image NormScreen;
const char *Title = "fMSX 6.0";
const char *Disks[2][MAXDISKS + 1];

static const unsigned char KBDKeys[YKEYS][XKEYS] = {
    {0x1B, CON_F1, CON_F2, CON_F3, CON_F4, CON_F5, CON_F6, CON_F7, CON_F8, CON_INSERT, CON_DELETE, CON_STOP},
    {'1', '2', '3', '4', '5', '6', '7', '8', '9', '0', '-', '='},
    {CON_TAB, 'Q', 'W', 'E', 'R', 'T', 'Y', 'U', 'I', 'O', 'P', CON_BS},
    {'^', 'A', 'S', 'D', 'F', 'G', 'H', 'J', 'K', 'L', ';', CON_ENTER},
    {'Z', 'X', 'C', 'V', 'B', 'N', 'M', ',', '.', '/', 0, 0},
    {'[', ']', ' ', ' ', ' ', ' ', ' ', '\\', '\'', 0, 0, 0}};

static const char *BiosFolder = RG_BASE_PATH_BIOS "/msx";
// We only check for absolutely essential files to avoid slowing down boot too much!
static const char *BiosFiles[] = {
    "MSX.ROM",
    "MSX2.ROM",
    "MSX2EXT.ROM",
    // "MSX2P.ROM",
    // "MSX2PEXT.ROM",
    // "FMPAC.ROM",
    "DISK.ROM",
    "MSXDOS2.ROM",
    // "PAINTER.ROM",
    // "KANJI.ROM",
};

static inline void SubmitFrame(uint32_t flags)
{
    int crop_v = CropPicture ? (ScanLines212 ? 8 : 18) : 0;
    currentUpdate->offset = crop_v * currentUpdate->stride;
    currentUpdate->height = HEIGHT - crop_v * 2;
    rg_display_submit(currentUpdate, flags);
}

static void physical_keyboard(void)
{
    // fMSX uses its own control codes and ASCII for the alphanumeric matrix.
    static const uint8_t special[256] = {
        [0x28] = KBD_ENTER, [0x29] = KBD_ESCAPE, [0x2a] = KBD_BS, [0x2b] = KBD_TAB,
        [0x39] = KBD_CAPSLOCK, [0x3a] = KBD_F1, [0x3b] = KBD_F2, [0x3c] = KBD_F3,
        [0x3d] = KBD_F4, [0x3e] = KBD_F5, [0x3f] = KBD_SELECT, [0x40] = KBD_COUNTRY,
        [0x48] = KBD_STOP, [0x49] = KBD_INSERT, [0x4a] = KBD_HOME, [0x4c] = KBD_DELETE,
        [0x4f] = KBD_RIGHT, [0x50] = KBD_LEFT, [0x51] = KBD_DOWN, [0x52] = KBD_UP,
        [0x58] = KBD_ENTER, [0x59] = KBD_NUMPAD1, [0x5a] = KBD_NUMPAD2,
        [0x5b] = KBD_NUMPAD3, [0x5c] = KBD_NUMPAD4, [0x5d] = KBD_NUMPAD5,
        [0x5e] = KBD_NUMPAD6, [0x5f] = KBD_NUMPAD7, [0x60] = KBD_NUMPAD8,
        [0x61] = KBD_NUMPAD9, [0x62] = KBD_NUMPAD0,
        [0xe0] = KBD_CONTROL, [0xe1] = KBD_SHIFT, [0xe2] = KBD_GRAPH,
        [0xe4] = KBD_CONTROL, [0xe5] = KBD_SHIFT, [0xe6] = KBD_GRAPH,
    };
    uint32_t keys[8];
    if (!rg_input_keyboard(keys)) return;
    for (int usage = 4; usage < 256; ++usage)
    {
        if (!rg_input_key_down(keys, usage)) continue;
        int key = special[usage] ? special[usage] : rg_input_key_character(usage, false);
        if (key) KBD_SET(key);
    }
}

static void process_events(bool gameplay)
{
    for (int i = 0; i < 16; ++i)
        KeyState[i] = 0xFF;
    JoyState = 0;

    uint32_t physical = rg_input_read_gamepad_player(RG_PLAYER_1);
    uint32_t joystick = physical & ~RG_KEY_TURBO;

    if (joystick & RG_KEY_MENU)
    {
        rg_gui_game_menu();
        return;
    }
    else if (joystick & RG_KEY_OPTION)
    {
        rg_gui_options_menu();
        return;
    }
    else if (joystick == RG_KEY_SELECT)
    {
        InKeyboard = !InKeyboard;
        rg_input_wait_for_key(RG_KEY_ANY, false, 500);
    }
    else if (joystick == RG_KEY_START)
    {
        // I think this key could be better used for something else
        // but for now the feedback is to keep a key for fMSX menu...
        InMenu = 2;
        return;
    }

    if (gameplay)
        joystick = rg_input_apply_turbo(InMenu || InKeyboard ? joystick : physical, RG_PLAYER_1);

    if (InMenu == 2)
    {
        InMenu = 1;
        rg_audio_set_mute(true);
        MenuMSX();
        rg_audio_set_mute(false);
        rg_input_wait_for_key(RG_KEY_ANY, false, 500);
        InMenu = 0;
    }
    else if (InMenu)
    {
        if (joystick == RG_KEY_LEFT)
            LastKey = CON_LEFT;
        if (joystick == RG_KEY_RIGHT)
            LastKey = CON_RIGHT;
        if (joystick == RG_KEY_UP)
            LastKey = CON_UP;
        if (joystick == RG_KEY_DOWN)
            LastKey = CON_DOWN;
        if (joystick == RG_KEY_A)
            LastKey = CON_OK;
        if (joystick == RG_KEY_B)
            LastKey = CON_EXIT;
    }
    else if (InKeyboard)
    {
        if (joystick & (RG_KEY_LEFT | RG_KEY_RIGHT | RG_KEY_UP | RG_KEY_DOWN))
        {
            if (rg_system_timer() > KeyboardDebounce)
            {
                if (joystick == RG_KEY_LEFT)
                    KeyboardCol--;
                if (joystick == RG_KEY_RIGHT)
                    KeyboardCol++;
                if (joystick == RG_KEY_UP)
                    KeyboardRow--;
                if (joystick == RG_KEY_DOWN)
                    KeyboardRow++;

                KeyboardCol = RG_MIN(RG_MAX(KeyboardCol, 0), XKEYS - 1);
                KeyboardRow = RG_MIN(RG_MAX(KeyboardRow, 0), YKEYS - 1);
                PutImage();
                KeyboardDebounce = rg_system_timer() + 250000;
            }
        }
        else if (joystick == RG_KEY_A)
        {
            KeyboardKey = KBDKeys[KeyboardRow][KeyboardCol];
            KBD_SET(KeyboardKey);
        }
        else if (joystick == RG_KEY_B)
        {
            rg_input_wait_for_key(RG_KEY_ANY, false, 500);
            InKeyboard = false;
        }
    }
    else if (KeyboardEmulation)
    {
        if (joystick & RG_KEY_LEFT)
            KBD_SET(KBD_LEFT);
        if (joystick & RG_KEY_RIGHT)
            KBD_SET(KBD_RIGHT);
        if (joystick & RG_KEY_UP)
            KBD_SET(KBD_UP);
        if (joystick & RG_KEY_DOWN)
            KBD_SET(KBD_DOWN);
        if (joystick & RG_KEY_A)
            KBD_SET(KBD_SPACE);
        if (joystick & RG_KEY_B)
            KBD_SET(KBD_ENTER);
    }
    else
    {
        if (joystick & RG_KEY_LEFT)
            JoyState |= JST_LEFT;
        if (joystick & RG_KEY_RIGHT)
            JoyState |= JST_RIGHT;
        if (joystick & RG_KEY_UP)
            JoyState |= JST_UP;
        if (joystick & RG_KEY_DOWN)
            JoyState |= JST_DOWN;
        if (joystick & RG_KEY_A)
            JoyState |= JST_FIREA;
        if (joystick & RG_KEY_B)
            JoyState |= JST_FIREB;
    }

    // fMSX packs both joystick ports into one word: low byte = port 1 (JoyState above),
    // high byte = port 2 (see MSX.c's `Port? (JoyState>>8):JoyState`).
    uint32_t joystick2 = gameplay ? rg_input_read_gamepad_gameplay(RG_PLAYER_2)
                                  : rg_input_read_gamepad_player(RG_PLAYER_2);
    uint16_t joy2State = 0;

    if (MousePort == 2) joystick2 = 0;
    if (joystick2 & RG_KEY_LEFT)
        joy2State |= JST_LEFT;
    if (joystick2 & RG_KEY_RIGHT)
        joy2State |= JST_RIGHT;
    if (joystick2 & RG_KEY_UP)
        joy2State |= JST_UP;
    if (joystick2 & RG_KEY_DOWN)
        joy2State |= JST_DOWN;
    if (joystick2 & RG_KEY_A)
        joy2State |= JST_FIREA;
    if (joystick2 & RG_KEY_B)
        joy2State |= JST_FIREB;

    if (MousePort == 1) JoyState = 0;
    JoyState |= joy2State << 8;
    if (!InMenu && !InKeyboard)
        physical_keyboard();
}

int InitMachine(void)
{
    NormScreen = (Image){
        .Data = currentUpdate->data,
        .W = WIDTH,
        .H = HEIGHT,
        .L = WIDTH,
        .D = 16,
    };

    XBuf = NormScreen.Data;
    SetScreenDepth(NormScreen.D);
    SetVideo(&NormScreen, 0, 0, WIDTH, HEIGHT);

    for (int J = 0; J < 80; J++)
        SetColor(J, 0, 0, 0);

    for (int J = 0; J < 256; J++)
    {
        uint16_t color = C_RGB(((J >> 2) & 0x07) * 255 / 7, ((J >> 5) & 0x07) * 255 / 7, (J & 0x03) * 255 / 3);
        BPal[J] = ((color >> 8) | (color << 8)) & 0xFFFF;
    }

    InitSound(AUDIO_SAMPLE_RATE, 150);
    SetChannels(64, 0xFFFFFFFF);

    RPLInit(SaveState, LoadState, MAX_STASIZE);
    RPLRecord(RPL_RESET);
    return 1;
}

void TrashMachine(void)
{
    RPLTrash();
    TrashSound();
}

void SetColor(byte N, byte R, byte G, byte B)
{
    uint16_t color = C_RGB(R, G, B);
    color = (color >> 8) | (color << 8);
    if (N)
        XPal[N] = color;
    else
        XPal0 = color;
}

void PutImage(void)
{
    RG_PERF_RASTER();
    if (InKeyboard)
        DrawKeyboard(&NormScreen, KBDKeys[KeyboardRow][KeyboardCol]);

    // Keep drawing into the same raster when the other one is still in use.
    if (!rg_display_sync(app->frameskipManual || !rg_display_uses_frame_copy()))
        return;
    SubmitFrame(RG_DISPLAY_SUBMIT_BORROW);
    currentUpdate = updates[currentUpdate == updates[0]];
    NormScreen.Data = currentUpdate->data;
    XBuf = NormScreen.Data;
}

unsigned int Joystick(void)
{
    process_events(true);
    return JoyState;
}

void Keyboard(void)
{
    static int skipFrames;
    // UPeriod controls both scanline rendering and presentation. Use whole
    // frames so Manual N renders exactly one out of every N + 1 frames.
    UPeriod = skipFrames == 0 ? 100 : 0;
    if (skipFrames == 0)
        skipFrames = rg_system_get_frameskip();
    else
        skipFrames--;
    // Keyboard() is a convenient place to do our vsync stuff :)
    // The VDP can switch between 262 and 313 lines during play. Match
    // the same scanline clock used by PlayAllSound for the frame budget.
    const int refresh = PALVideo ? 50 : 60;
    if (app->tickRate != refresh)
        rg_system_set_tick_rate(refresh);
    RG_PERF_END(CPU, frameMark);
    rg_system_tick(rg_system_get_frame_work(rg_system_timer() - FrameStartTime, audioWaitStart));
    FrameStartTime = rg_system_timer();
    audioWaitStart = rg_system_get_audio_wait_time();
#ifdef RG_PERF_PROFILE
    frameMark = rg_perf_begin();
#endif

    if (PendingLoadSTA)
    {
        LoadSTA(PendingLoadSTA);
        free(PendingLoadSTA);
        PendingLoadSTA = NULL;
    }
}

unsigned int Mouse(byte N)
{
    if (N + 1 != MousePort) return 0;
    rg_mouse_t mouse;
    rg_input_mouse(&mouse);
    uint32_t buttons = (mouse.buttons | mouse.pressed) & 3;
    // fMSX samples 8-bit coordinates. Keep the counters wrapping across
    // the boundary and use signed differences in its mouse protocol.
    static uint8_t x, y;
    x += RG_MAX(-127, RG_MIN(127, mouse.dx));
    y += RG_MAX(-127, RG_MIN(127, mouse.dy));
    return x | (y << 8) | (buttons << 16);
}

int ShowVideo(void)
{
    SubmitFrame(0);
    rg_system_tick(0);
    return 1;
}

unsigned int GetJoystick(void)
{
    process_events(false);
    return 0;
}

unsigned int GetMouse(void)
{
    return 0;
}

unsigned int GetKey(void)
{
    unsigned int J;
    process_events(false);
    J = LastKey;
    LastKey = 0;
    return J;
}

unsigned int WaitKey(void)
{
    GetKey();
    rg_input_wait_for_key(RG_KEY_ANY, false, 200);
    while (!rg_input_wait_for_key(RG_KEY_ANY, true, 100))
        continue;
    return GetKey();
}

unsigned int WaitKeyOrMouse(void)
{
    LastKey = WaitKey();
    return 0;
}

unsigned int InitAudio(unsigned int Rate, unsigned int Latency)
{
    audio_remainder = 0;
    return AUDIO_SAMPLE_RATE;
}

void TrashAudio(void)
{
    //
}

unsigned int GetFreeAudio(void)
{
    return 1024;
}

void PlayAllSound(int uSec)
{
    if (uSec <= 0) return;
    // This is called every eight scanlines. Rounding each small request loses
    // a significant fraction of a sample on every call; carry it forward.
    // EMULib produces one mono sample per frame. Render on the emulation
    // thread so register writes cannot race the mixer.
    audio_remainder += (uint64_t)uSec * AUDIO_SAMPLE_RATE;
    unsigned int samples = audio_remainder / 1000000;
    audio_remainder %= 1000000;
    if (samples) RenderAndPlayAudio(samples);
}

unsigned int WriteAudio(sample *Data, unsigned int Length)
{
    rg_audio_frame_t stereo[64];
    for (unsigned int offset = 0; offset < Length;)
    {
        const unsigned int count = RG_MIN(Length - offset, RG_COUNT(stereo));
        for (unsigned int i = 0; i < count; ++i)
            stereo[i].left = stereo[i].right = Data[offset + i];
        rg_audio_submit(stereo, count);
        offset += count;
    }
    return Length;
}

static bool save_state_handler(const char *filename)
{
    return SaveSTA(filename);
}

static bool load_state_handler(const char *filename)
{
    PendingLoadSTA = strdup(filename);
    return true;
}

static bool reset_handler(bool hard)
{
    ResetMSX(Mode,RAMPages,VRAMPages);
    return true;
}

static bool screenshot_handler(const char *filename, int width, int height)
{
    return rg_surface_save_image_file(currentUpdate, filename, width, height);
}

static void event_handler(int event, void *arg)
{
    if (event == RG_EVENT_REDRAW)
    {
        SubmitFrame(0);
    }
}

static rg_gui_event_t crop_select_cb(rg_gui_option_t *option, rg_gui_event_t event)
{
    if (event == RG_DIALOG_PREV || event == RG_DIALOG_NEXT)
    {
        CropPicture = !CropPicture;
        rg_settings_set_number(NS_APP, "Crop", CropPicture);
        return RG_DIALOG_REDRAW;
    }
    strcpy(option->value, CropPicture ? _("On") : _("Off"));
    return RG_DIALOG_VOID;
}

static rg_gui_event_t input_select_cb(rg_gui_option_t *option, rg_gui_event_t event)
{
    if (event == RG_DIALOG_PREV || event == RG_DIALOG_NEXT)
    {
        KeyboardEmulation = !KeyboardEmulation;
        rg_settings_set_number(NS_APP, "Input", KeyboardEmulation);
    }
    strcpy(option->value, KeyboardEmulation ? _("Keyboard") : _("Joystick"));
    return RG_DIALOG_VOID;
}

static void configure_mouse(void)
{
    SETJOYTYPE(0, MousePort == 1 ? JOY_MOUSE : JOY_STICK);
    SETJOYTYPE(1, MousePort == 2 ? JOY_MOUSE : JOY_STICK);
    rg_input_native_devices(true, MousePort != 0);
}

static rg_gui_event_t mouse_cb(rg_gui_option_t *option, rg_gui_event_t event)
{
    if (event == RG_DIALOG_NEXT || event == RG_DIALOG_PREV || event == RG_DIALOG_ENTER)
    {
        MousePort = (MousePort + (event == RG_DIALOG_PREV ? 2 : 1)) % 3;
        rg_settings_set_number(NS_APP, "MousePort", MousePort);
        configure_mouse();
    }
    strcpy(option->value, MousePort == 1 ? "P1" : MousePort == 2 ? "P2" : _("Off"));
    return RG_DIALOG_VOID;
}

static void options_handler(rg_gui_option_t *dest)
{
    *dest++ = (rg_gui_option_t){0, "MSX Mouse", "-", RG_DIALOG_FLAG_NORMAL, &mouse_cb};
    *dest++ = (rg_gui_option_t){0, _("Input"), "-", RG_DIALOG_FLAG_NORMAL, &input_select_cb};
    *dest++ = (rg_gui_option_t){0, _("Crop"),  "-", RG_DIALOG_FLAG_NORMAL, &crop_select_cb};
    *dest++ = (rg_gui_option_t)RG_DIALOG_END;
}

void app_main(void)
{
    const rg_handlers_t handlers = {
        .loadState = &load_state_handler,
        .saveState = &save_state_handler,
        .reset = &reset_handler,
        .screenshot = &screenshot_handler,
        .event = &event_handler,
        .options = &options_handler,
    };

    app = rg_system_init(AUDIO_SAMPLE_RATE, &handlers, NULL);

    updates[0] = rg_surface_create(WIDTH, HEIGHT, RG_PIXEL_565_BE, MEM_FAST);
    updates[1] = rg_surface_create(WIDTH, HEIGHT, RG_PIXEL_565_BE, MEM_FAST);
    currentUpdate = updates[0];

    KeyboardEmulation = rg_settings_get_number(NS_APP, "Input", 1);
    MousePort = (int)rg_settings_get_number(NS_APP, "MousePort", 0);
    if (MousePort < 0 || MousePort > 2) MousePort = 0;
    rg_input_native_devices(true, MousePort != 0);
    CropPicture = rg_settings_get_number(NS_APP, "Crop", 0);

    for (size_t i = 0; i < RG_COUNT(BiosFiles); ++i)
    {
        char pathbuf[RG_PATH_MAX + 1];
        snprintf(pathbuf, RG_PATH_MAX, "%s/%s", BiosFolder, BiosFiles[i]);
        if (!rg_storage_exists(pathbuf))
        {
            char message[512];
            snprintf(message, 512, "File: %s\nYou can find it at:\n%s",
                        rg_relpath(pathbuf), "https://fms.komkon.org/fMSX/");
            rg_gui_alert(_("BIOS file missing!"), message);
        }
    }

    if (app->bootFlags & RG_BOOT_RESUME)
    {
        PendingLoadSTA = rg_emu_get_path(RG_PATH_SAVE_STATE + app->saveSlot, app->romPath);
    }

    const char *argv[] = {
        "fmsx",
        "-ram", "2",
        "-vram", "2",
        "-skip", "0",
        "-home", BiosFolder,
        "-joy", MousePort == 1 ? "3" : "1",
        "-joy", MousePort == 2 ? "3" : "1",
        NULL, NULL, NULL,
    };
    int argc = RG_COUNT(argv) - 3;

    if (rg_extension_match(app->romPath, "dsk"))
    {
        argv[argc++] = "-diska";
    }
    argv[argc++] = app->romPath;

    rg_system_apply_saved_overclock();
    RG_LOGI("fMSX start");
    FrameStartTime = rg_system_timer();
    audioWaitStart = rg_system_get_audio_wait_time();
#ifdef RG_PERF_PROFILE
    frameMark = rg_perf_begin();
#endif
    fmsx_main(argc, (char **)argv);

    RG_LOGI("fMSX ended");
    rg_system_exit();
}
