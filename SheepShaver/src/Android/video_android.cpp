/*
 *  video_android.cpp - Video/graphics emulation, Android implementation
 *
 *  SheepShaver (C) 1997-2008 Marc Hellwig and Christian Bauer
 *  Android port (C) 2025 the macemu Android port contributors
 *
 *  Renders the Mac frame buffer into an ANativeWindow obtained from a
 *  Java SurfaceView through JNI, and feeds keyboard/mouse/touch input
 *  from Java into the ADB emulation. Modeled after video_sdl.cpp.
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 */

#include "sysdeps.h"

#include <android/native_window.h>
#include <android/keycodes.h>

#include <vector>
#include <deque>
#include <iterator>
#include <new>

#include "cpu_emulation.h"
#include "main.h"
#include "prefs.h"
#include "user_strings.h"
#include "video.h"
#include "video_defs.h"
#include "video_blit.h"
#include "vm_alloc.h"
#include "video_android.h"
#include "android_glue.h"
#include "adb.h"

#define DEBUG 0
#include "debug.h"

/*
 *  The ANativeWindow we render into (set from JNI before the emulator starts)
 */

static ANativeWindow *the_window = NULL;
static int display_width = 1024, display_height = 768;  // Android display bounds
static volatile bool video_paused = false;

// Desired pointer semantics: 0 = absolute (direct touch: the Mac pointer
// jumps to the finger), 1 = relative (virtual touchpad: the Mac pointer
// moves by deltas, like a real mouse). Apps that grab the mouse (games,
// 3D programs like Bryce) read relative motion and re-center the cursor
// themselves; feeding them absolute positions inverts or runs the view
// away. Set from the input-mode setting before/at boot; the video driver
// applies it when it initializes, and android_input_set_mouse_mode() can
// switch it live afterwards.
static int mouse_mode_relative = 0;

// Mutex protecting the_window / drv pointer changes
static pthread_mutex_t video_lock = PTHREAD_MUTEX_INITIALIZER;

/*
 *  SheepShaver glue (same structure as the SDL driver)
 */

#ifdef SHEEPSHAVER
typedef int video_depth;

static inline bool IsDirectMode(VIDEO_MODE const & mode)
{
        return IsDirectMode(mode.viAppleMode);
}

// Abstract base class representing one (virtual) monitor
class monitor_desc {
public:
        monitor_desc(const std::vector<VIDEO_MODE> &available_modes, video_depth default_depth, uint32 default_id) {}
        virtual ~monitor_desc() {}

        uint32 get_mac_frame_base(void) const {return screen_base;}
        void set_mac_frame_base(uint32 base) {screen_base = base;}
        const VIDEO_MODE &get_current_mode(void) const {return VModes[cur_mode];}
        virtual void switch_to_current_mode(void) = 0;
        virtual void set_palette(uint8 *pal, int num) = 0;
};

static std::vector<monitor_desc *> VideoMonitors;
static std::vector<VIDEO_MODE> VideoModes;

// Display error alert
static void ErrorAlert(int error)
{
        ErrorAlert(GetString(error));
}
#endif

class Android_monitor_desc : public monitor_desc {
public:
        Android_monitor_desc(const std::vector<VIDEO_MODE> &available_modes, video_depth default_depth, uint32 default_id)
                : monitor_desc(available_modes, default_depth, default_id) {}
        ~Android_monitor_desc() {}

        virtual void switch_to_current_mode(void);
        virtual void set_palette(uint8 *pal, int num);

        bool video_open(void);
        void video_close(void);
};

/*
 *  Framebuffer allocation
 *  NOTE: with MEM_BULK the frame buffer lives inside the big Mac address
 *  space reservation. We never munmap() it (this would punch holes into the
 *  bulk reservation); instead the address is reused across video modes.
 */

static void *vm_acquire_framebuffer(uint32 size)
{
        // always try to reallocate framebuffer at the same address
        static uint8 *fb = NULL;
        static uint32 fb_size = 0;
        if (fb != NULL) {
                if (size <= fb_size)
                        return fb;
                if (vm_acquire_fixed(fb, size) == 0) {
                        fb_size = size;
                        return fb;
                }
        }
        if (fb == NULL) {
                fb = (uint8 *)vm_acquire(size, VM_MAP_DEFAULT);
                if (fb != VM_MAP_FAILED)
                        fb_size = size;
        }
        return fb;
}

/*
 *  Display driver (window is always the single Android SurfaceView)
 */

struct driver_base {
        driver_base(Android_monitor_desc &m);
        ~driver_base();

        void init();
        bool init_ok;

        Android_monitor_desc &monitor;
        const VIDEO_MODE &mode;

        uint8 *the_buffer;                      // Mac frame buffer (host address space)
        uint8 *the_buffer_copy;         // Copy of frame buffer to detect changes
        uint32 the_buffer_size;
};

static driver_base *drv = NULL;

driver_base::driver_base(Android_monitor_desc &m)
        : monitor(m), mode(m.get_current_mode()), init_ok(false)
{
        the_buffer = NULL;
        the_buffer_copy = NULL;
        the_buffer_size = 0;
}

// Blitter used when the Mac runs in 32-bit direct mode: convert Mac
// big-endian xRGB to little-endian RGB565
static void blit_mac32_to_rgb565(uint8 *dest, const uint8 *source, uint32 length)
{
        const uint32 n = length >> 2;
        const uint32 *s = (const uint32 *)source;
        uint16 *d = (uint16 *)dest;
        for (uint32 i = 0; i < n; i++) {
                const uint32 p = s[i];                  // 0xAARRGGBB (big-endian Mac pixel)
                const uint32 r = (p >> 16) & 0xff;
                const uint32 g = (p >> 8) & 0xff;
                const uint32 b = p & 0xff;
                d[i] = (uint16)(((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3));
        }
}

static inline uint16 rgb888_to_rgb565(int r, int g, int b)
{
        return (uint16)(((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3));
}

void driver_base::init()
{
        const int mac_depth = VIDEO_MODE_DEPTH;
        int aligned_height = (VIDEO_MODE_Y + 15) & ~15;

        // Allocate memory for frame buffer (Mac side) and change-detection copy
        const int bytes_per_pixel = (mac_depth == APPLE_32_BIT) ? 4
                              : (mac_depth == APPLE_16_BIT) ? 2
                              : (mac_depth == APPLE_8_BIT) ? 1 : 1;
        the_buffer_size = (aligned_height + 2) * VIDEO_MODE_ROW_BYTES;
        the_buffer_copy = (uint8 *)calloc(1, the_buffer_size);
        the_buffer = (uint8 *)vm_acquire_framebuffer(the_buffer_size);
        D(bug("video_android: the_buffer = %p, copy = %p, size = %d\n", the_buffer, the_buffer_copy, the_buffer_size));
        if (the_buffer == NULL || the_buffer == VM_MAP_FAILED || the_buffer_copy == NULL) {
                if (the_buffer_copy) { free(the_buffer_copy); the_buffer_copy = NULL; }
                return;
        }

        // Set Mac frame buffer base address
        monitor.set_mac_frame_base(Host2MacAddr(the_buffer));
        D(bug("video_android: mac_frame_base = %08x\n", monitor.get_mac_frame_base()));

        // Init blitting routines (host visual is always RGB565)
        if (mac_depth == APPLE_32_BIT) {
                Screen_blit = blit_mac32_to_rgb565;
        } else {
                VisualFormat visualFormat;
                visualFormat.fullscreen = false;
                visualFormat.depth = 16;
                visualFormat.Rmask = 0xf800;
                visualFormat.Gmask = 0x07e0;
                visualFormat.Bmask = 0x001f;
                Screen_blitter_init(visualFormat, true, mac_depth);
                // Load gray ramp to 1/2/4/8-bit expand map until the real palette arrives
                if (!IsDirectMode(mode))
                        for (int i = 0; i < 256; i++)
                                ExpandMap[i] = rgb888_to_rgb565(i, i, i);
        }

        // Pointer semantics follow the input mode: direct touch = absolute,
        // virtual touchpad = relative deltas (see mouse_mode_relative).
        ADBSetRelMouseMode(mouse_mode_relative != 0);

        // MacOS draws a software cursor when there is no hardware cursor
        if (private_data)
                private_data->cursorHardware = false;

        init_ok = true;
}

driver_base::~driver_base()
{
        // NOTE: the_buffer stays mapped on purpose (see vm_acquire_framebuffer)
        if (the_buffer_copy) {
                free(the_buffer_copy);
                the_buffer_copy = NULL;
        }
}

/*
 *  Utility functions
 */

static int palette_size(int mode)
{
        switch (mode) {
        case VIDEO_DEPTH_1BIT: return 2;
        case VIDEO_DEPTH_2BIT: return 4;
        case VIDEO_DEPTH_4BIT: return 16;
        case VIDEO_DEPTH_8BIT: return 256;
        case VIDEO_DEPTH_16BIT: return 32;
        case VIDEO_DEPTH_32BIT: return 256;
        default: return 0;
        }
}

static int find_apple_resolution(int xsize, int ysize)
{
        if (xsize == 640 && ysize == 480)
                return APPLE_640x480;
        if (xsize == 800 && ysize == 600)
                return APPLE_800x600;
        if (xsize == 1024 && ysize == 768)
                return APPLE_1024x768;
        if (xsize == 1152 && ysize == 768)
                return APPLE_1152x768;
        if (xsize == 1152 && ysize == 900)
                return APPLE_1152x900;
        if (xsize == 1280 && ysize == 1024)
                return APPLE_1280x1024;
        if (xsize == 1600 && ysize == 1200)
                return APPLE_1600x1200;
        return APPLE_CUSTOM;
}

// Check whether specified mode is available
static bool has_mode(int type, int width, int height, int depth)
{
        // Filter out modes larger than the Android display
        if (width > display_width || height > display_height)
                return false;
        return true;
}

// Add mode to list of supported modes
static void add_mode(int type, int width, int height, int resolution_id, int bytes_per_row, int depth)
{
        if (!has_mode(type, width, height, depth))
                return;

        VIDEO_MODE mode;
        resolution_id = find_apple_resolution(width, height);
        mode.viType = type;
        VIDEO_MODE_X = width;
        VIDEO_MODE_Y = height;
        VIDEO_MODE_RESOLUTION = resolution_id;
        VIDEO_MODE_ROW_BYTES = bytes_per_row;
        VIDEO_MODE_DEPTH = (video_depth)depth;
        VideoModes.push_back(mode);
}

/*
 *  Input queue (fed from JNI threads, drained on the refresh thread)
 */

enum input_event_type {
        EV_MOUSE_MOVE = 1,      // a/b = x/y in 1/10000 fractions of the screen
        EV_MOUSE_BUTTON,        // a = button (0/1/2), b = 1 down / 0 up
        EV_KEY,                                 // a = android keycode, b = 1 down / 0 up
        EV_TEXT,                                        // a = unicode char
        EV_WHEEL,                                       // a = +1 up / -1 down
        EV_MOUSE_REL            // a/b = x/y delta in Mac pixels (relative mode)
};

struct input_event {
        int type;
        int a, b;
};

static pthread_mutex_t input_lock = PTHREAD_MUTEX_INITIALIZER;
static std::deque<input_event> input_queue;

static void queue_event(int type, int a = 0, int b = 0)
{
        input_event e;
        e.type = type; e.a = a; e.b = b;
        pthread_mutex_lock(&input_lock);
        if (input_queue.size() < 256)
                input_queue.push_back(e);
        pthread_mutex_unlock(&input_lock);
}

/*
 *  Android keycode -> Mac keycode translation
 */

static bool caps_on = false;

/*
 *  Mac modifier keys currently held down (mac keycode -> count), tracked
 *  so soft-keyboard text injection can raise them while typing. A count
 *  (not a bool) because the same Mac modifier is reached from several
 *  Android keys (left/right, on-screen toggles, hardware keyboards).
 */
static int mac_mods_down[256];

static bool is_mac_modifier(int code)
{
        switch (code) {
        case 0x36: case 0x37: case 0x3a: case 0x38:   // Ctrl, Cmd, Option, Shift
                return true;
        }
        return false;
}

static int android_key_to_mac(int keycode)
{
        switch (keycode) {
        // Letters
        case AKEYCODE_A: return 0x00;
        case AKEYCODE_B: return 0x0b;
        case AKEYCODE_C: return 0x08;
        case AKEYCODE_D: return 0x02;
        case AKEYCODE_E: return 0x0e;
        case AKEYCODE_F: return 0x03;
        case AKEYCODE_G: return 0x05;
        case AKEYCODE_H: return 0x04;
        case AKEYCODE_I: return 0x22;
        case AKEYCODE_J: return 0x26;
        case AKEYCODE_K: return 0x28;
        case AKEYCODE_L: return 0x25;
        case AKEYCODE_M: return 0x2e;
        case AKEYCODE_N: return 0x2d;
        case AKEYCODE_O: return 0x1f;
        case AKEYCODE_P: return 0x23;
        case AKEYCODE_Q: return 0x0c;
        case AKEYCODE_R: return 0x0f;
        case AKEYCODE_S: return 0x01;
        case AKEYCODE_T: return 0x11;
        case AKEYCODE_U: return 0x20;
        case AKEYCODE_V: return 0x09;
        case AKEYCODE_W: return 0x0d;
        case AKEYCODE_X: return 0x07;
        case AKEYCODE_Y: return 0x10;
        case AKEYCODE_Z: return 0x06;

        // Digits
        case AKEYCODE_0: return 0x1d;
        case AKEYCODE_1: return 0x12;
        case AKEYCODE_2: return 0x13;
        case AKEYCODE_3: return 0x14;
        case AKEYCODE_4: return 0x15;
        case AKEYCODE_5: return 0x17;
        case AKEYCODE_6: return 0x16;
        case AKEYCODE_7: return 0x1a;
        case AKEYCODE_8: return 0x1c;
        case AKEYCODE_9: return 0x19;

        // Punctuation
        case AKEYCODE_GRAVE: return 0x0a;
        case AKEYCODE_MINUS: return 0x1b;
        case AKEYCODE_EQUALS: return 0x18;
        case AKEYCODE_LEFT_BRACKET: return 0x21;
        case AKEYCODE_RIGHT_BRACKET: return 0x1e;
        case AKEYCODE_BACKSLASH: return 0x2a;
        case AKEYCODE_SEMICOLON: return 0x29;
        case AKEYCODE_APOSTROPHE: return 0x27;
        case AKEYCODE_COMMA: return 0x2b;
        case AKEYCODE_PERIOD: return 0x2f;
        case AKEYCODE_SLASH: return 0x2c;

        // Whitespace / edit
        case AKEYCODE_TAB: return 0x30;
        case AKEYCODE_ENTER: case AKEYCODE_NUMPAD_ENTER: return 0x24;
        case AKEYCODE_SPACE: return 0x31;
        case AKEYCODE_DEL: return 0x33;                         // Backspace
        case AKEYCODE_FORWARD_DEL: return 0x75;         // Delete
        case AKEYCODE_INSERT: return 0x72;
        case AKEYCODE_ESCAPE: return 0x35;
        case AKEYCODE_PAGE_UP: return 0x74;
        case AKEYCODE_PAGE_DOWN: return 0x79;
        case AKEYCODE_MOVE_HOME: case AKEYCODE_HELP: return 0x73;
        case AKEYCODE_MOVE_END: return 0x77;

        // Modifiers
        case AKEYCODE_SHIFT_LEFT: case AKEYCODE_SHIFT_RIGHT: return 0x38;
        case AKEYCODE_CTRL_LEFT: case AKEYCODE_CTRL_RIGHT: return 0x36;
        case AKEYCODE_ALT_LEFT: case AKEYCODE_ALT_RIGHT: return 0x3a;           // Option
        case AKEYCODE_META_LEFT: case AKEYCODE_META_RIGHT: return 0x37; // Command
        case AKEYCODE_CAPS_LOCK: return 0x39;
        case AKEYCODE_NUM_LOCK: return 0x47;
        case AKEYCODE_SCROLL_LOCK: return 0x6b;

        // Cursor keys
        case AKEYCODE_DPAD_UP: return 0x3e;
        case AKEYCODE_DPAD_DOWN: return 0x3d;
        case AKEYCODE_DPAD_LEFT: return 0x3b;
        case AKEYCODE_DPAD_RIGHT: return 0x3c;

        // Function keys
        case AKEYCODE_F1: return 0x7a;
        case AKEYCODE_F2: return 0x78;
        case AKEYCODE_F3: return 0x63;
        case AKEYCODE_F4: return 0x76;
        case AKEYCODE_F5: return 0x60;
        case AKEYCODE_F6: return 0x61;
        case AKEYCODE_F7: return 0x62;
        case AKEYCODE_F8: return 0x64;
        case AKEYCODE_F9: return 0x65;
        case AKEYCODE_F10: return 0x6d;
        case AKEYCODE_F11: return 0x67;
        case AKEYCODE_F12: return 0x6f;

        // Keypad
        case AKEYCODE_NUMPAD_0: return 0x52;
        case AKEYCODE_NUMPAD_1: return 0x53;
        case AKEYCODE_NUMPAD_2: return 0x54;
        case AKEYCODE_NUMPAD_3: return 0x55;
        case AKEYCODE_NUMPAD_4: return 0x56;
        case AKEYCODE_NUMPAD_5: return 0x57;
        case AKEYCODE_NUMPAD_6: return 0x58;
        case AKEYCODE_NUMPAD_7: return 0x59;
        case AKEYCODE_NUMPAD_8: return 0x5b;
        case AKEYCODE_NUMPAD_9: return 0x5c;
        case AKEYCODE_NUMPAD_DOT: return 0x41;
        case AKEYCODE_NUMPAD_ADD: return 0x45;
        case AKEYCODE_NUMPAD_SUBTRACT: return 0x4e;
        case AKEYCODE_NUMPAD_MULTIPLY: return 0x43;
        case AKEYCODE_NUMPAD_DIVIDE: return 0x4b;
        case AKEYCODE_NUMPAD_EQUALS: return 0x51;
        }
        return -1;
}

// Unicode character -> Mac keycode (used for soft keyboard text input).
// Maps the full printable US-ASCII set: letters, digits and every
// shifted symbol the IME symbol page can produce.
static int char_to_mac_key(uint32 c, bool &needs_shift)
{
        needs_shift = false;
        if (c >= 'a' && c <= 'z')
                return android_key_to_mac(AKEYCODE_A + (c - 'a'));
        if (c >= 'A' && c <= 'Z') {
                needs_shift = true;
                return android_key_to_mac(AKEYCODE_A + (c - 'A'));
        }
        if (c >= '0' && c <= '9') {
                if (c == '0')
                        return 0x1d;
                return 0x12 + (c - '1');
        }
        switch (c) {
        case ' ': return 0x31;
        case '.': return 0x2f;
        case ',': return 0x2b;
        case '-': return 0x1b;
        case '/': return 0x2c;
        case ';': return 0x29;
        case '\'': return 0x27;
        case '[': return 0x21;
        case ']': return 0x1e;
        case '\\': return 0x2a;
        case '`': return 0x0a;
        case '=': return 0x18;
        case '\n': case '\r': return 0x24;
        case '\t': return 0x30;

        // Shifted symbols (Mac keycode, Shift held)
        case '!': needs_shift = true; return 0x12;    // 1
        case '@': needs_shift = true; return 0x13;    // 2
        case '#': needs_shift = true; return 0x14;    // 3
        case '$': needs_shift = true; return 0x15;    // 4
        case '%': needs_shift = true; return 0x17;    // 5
        case '^': needs_shift = true; return 0x16;    // 6
        case '&': needs_shift = true; return 0x1a;    // 7
        case '*': needs_shift = true; return 0x1c;    // 8
        case '(': needs_shift = true; return 0x19;    // 9
        case ')': needs_shift = true; return 0x1d;    // 0
        case '_': needs_shift = true; return 0x1b;    // -
        case '+': needs_shift = true; return 0x18;    // =
        case '{': needs_shift = true; return 0x21;    // [
        case '}': needs_shift = true; return 0x1e;    // ]
        case '|': needs_shift = true; return 0x2a;    // backslash
        case ':': needs_shift = true; return 0x29;    // ;
        case '"': needs_shift = true; return 0x27;    // '
        case '<': needs_shift = true; return 0x2b;    // ,
        case '>': needs_shift = true; return 0x2f;    // .
        case '?': needs_shift = true; return 0x2c;    // /
        case '~': needs_shift = true; return 0x0a;    // `
        }
        return -1;
}

// Mouse wheel: mouse_wheel_mode 0 = page up/down, 1 = cursor up/down
static int mouse_wheel_mode = 1;
static int mouse_wheel_lines = 3;

static void handle_wheel(int dy)
{
        if (mouse_wheel_mode == 0) {
                const int key = (dy > 0) ? 0x74 : 0x79;         // Page up/down
                ADBKeyDown(key);
                ADBKeyUp(key);
        } else {
                const int key = (dy > 0) ? 0x3e : 0x3d;         // Cursor up/down
                for (int i = 0; i < mouse_wheel_lines; i++) {
                        ADBKeyDown(key);
                        ADBKeyUp(key);
                }
        }
}

static void handle_events(void)
{
        input_event events[32];
        int n_events = 0;

        pthread_mutex_lock(&input_lock);
        while (n_events < 32 && !input_queue.empty()) {
                events[n_events++] = input_queue.front();
                input_queue.pop_front();
        }
        pthread_mutex_unlock(&input_lock);

        if (drv == NULL)
                return;
        const VIDEO_MODE &mode = drv->mode;

        for (int i = 0; i < n_events; i++) {
                const input_event &e = events[i];
                switch (e.type) {
                case EV_MOUSE_MOVE: {
                        if (mouse_mode_relative)
                                break;  // absolute positions are meaningless in relative mode
                        int x = (int)(((int64)e.a * VIDEO_MODE_X) / 10000);
                        int y = (int)(((int64)e.b * VIDEO_MODE_Y) / 10000);
                        if (x < 0) x = 0;
                        if (y < 0) y = 0;
                        if (x >= VIDEO_MODE_X) x = VIDEO_MODE_X - 1;
                        if (y >= VIDEO_MODE_Y) y = VIDEO_MODE_Y - 1;
                        ADBMouseMoved(x, y);
                        break;
                }
                case EV_MOUSE_REL:
                        if (!mouse_mode_relative)
                                break;  // deltas are meaningless in absolute mode
                        ADBMouseMoved(e.a, e.b);
                        break;
                case EV_MOUSE_BUTTON:
                        if (e.b)
                                ADBMouseDown(e.a);
                        else
                                ADBMouseUp(e.a);
                        break;
                case EV_KEY: {
                        const int code = android_key_to_mac(e.a);
                        if (code < 0)
                                break;
                        if (e.b) {
                                if (code == 0x39) {                     // Caps Lock pressed
                                        if (caps_on) {
                                                ADBKeyUp(code);
                                                caps_on = false;
                                        } else {
                                                ADBKeyDown(code);
                                                caps_on = true;
                                        }
                                } else {
                                        ADBKeyDown(code);
                                        if (is_mac_modifier(code) && mac_mods_down[code] < 255)
                                                mac_mods_down[code]++;
                                }
                        } else {
                                if (code != 0x39) {                     // Caps Lock is toggled, not released
                                        ADBKeyUp(code);
                                        if (is_mac_modifier(code) && mac_mods_down[code] > 0)
                                                mac_mods_down[code]--;
                                }
                        }
                        break;
                }
                case EV_TEXT: {
                        // Soft-keyboard text must arrive as plain characters:
                        // with Ctrl/Cmd/Option held on the Mac, letters would
                        // turn into control codes (tofu boxes) or shortcuts.
                        // Raise every held modifier for the duration of the
                        // tap, then restore the ones that were down.
                        static const int mac_mods[4] = {0x36, 0x37, 0x3a, 0x38};   // Ctrl, Cmd, Opt, Shift
                        bool held[4] = {false, false, false, false};
                        for (int m = 0; m < 4; m++) {
                                held[m] = mac_mods_down[mac_mods[m]] > 0;
                                if (held[m])
                                        ADBKeyUp(mac_mods[m]);
                        }
                        bool shift;
                        const int code = char_to_mac_key((uint32)e.a, shift);
                        if (code >= 0) {
                                if (shift)
                                        ADBKeyDown(0x38);
                                ADBKeyDown(code);
                                ADBKeyUp(code);
                                if (shift)
                                        ADBKeyUp(0x38);
                        }
                        for (int m = 0; m < 4; m++) {
                                if (held[m])
                                        ADBKeyDown(mac_mods[m]);
                        }
                        break;
                }
                case EV_WHEEL:
                        handle_wheel(e.a);
                        break;
                }
        }
}

/*
 *  Palette changes
 */

static bool palette_changed = false;

static void handle_palette_changes(void)
{
        if (!palette_changed || drv == NULL)
                return;
        palette_changed = false;
        const VIDEO_MODE &mode = drv->mode;
        if ((int)VIDEO_MODE_DEPTH <= VIDEO_DEPTH_8BIT) {
                for (int i = 0; i < 256; i++)
                        ExpandMap[i] = rgb888_to_rgb565(mac_pal[i].red, mac_pal[i].green, mac_pal[i].blue);
                // Force full refresh so the new palette becomes visible
                if (drv->the_buffer_copy)
                        memset(drv->the_buffer_copy, 0xff, drv->the_buffer_size);
        }
}

/*
 *  Display update (called from refresh thread)
 */

static int frame_skip = 1;
static uint32 refresh_tick = 0;

static void update_display(void)
{
        if (drv == NULL || the_window == NULL || video_paused)
                return;

        const VIDEO_MODE &mode = drv->mode;
        const int bytes_per_row = VIDEO_MODE_ROW_BYTES;
        const int height = VIDEO_MODE_Y;
        const uint32 frame_size = bytes_per_row * height;

        if (++refresh_tick < (uint32)frame_skip)
                return;
        refresh_tick = 0;

        // Anything changed?
        if (memcmp(drv->the_buffer, drv->the_buffer_copy, frame_size) == 0)
                return;

        ANativeWindow_Buffer buffer;
        if (ANativeWindow_lock(the_window, &buffer, NULL) != 0)
                return;

        if (buffer.format == WINDOW_FORMAT_RGB_565) {
                uint8 *dst_base = (uint8 *)buffer.bits;
                const int dst_stride_bytes = buffer.stride * 2;
                for (int y = 0; y < height; y++)
                        Screen_blit(dst_base + y * dst_stride_bytes, drv->the_buffer + y * bytes_per_row, bytes_per_row);
        } else if (buffer.format == WINDOW_FORMAT_RGBA_8888 || buffer.format == WINDOW_FORMAT_RGBX_8888) {
                // Fallback: fill with dark gray (should not happen, we request RGB_565)
                memset(buffer.bits, 0x20, buffer.stride * buffer.height * 4);
        }

        ANativeWindow_unlockAndPost(the_window);
        memcpy(drv->the_buffer_copy, drv->the_buffer, frame_size);
}

/*
 *  Refresh thread (screen updates + input handling, 60 Hz)
 */

static pthread_t refresh_thread;
static volatile bool refresh_thread_cancel = false;
static bool refresh_thread_active = false;

static void *refresh_thread_func(void *arg)
{
        uint64 next = GetTicks_usec() + 16667;
        while (!refresh_thread_cancel) {
                next += 16667;
                const int64 delay = (int64)(next - GetTicks_usec());
                if (delay > 0)
                        Delay_usec(delay);
                else if (delay < -16667)
                        next = GetTicks_usec();

                handle_events();
                pthread_mutex_lock(&video_lock);
                update_display();
                pthread_mutex_unlock(&video_lock);
                handle_palette_changes();
        }
        return NULL;
}

/*
 *  Initialization
 */

bool VideoInit(void)
{
        // Read prefs
        frame_skip = PrefsFindInt32("frameskip");
        if (frame_skip < 1)
                frame_skip = 1;
        mouse_wheel_mode = PrefsFindInt32("mousewheelmode");
        mouse_wheel_lines = PrefsFindInt32("mousewheellines");

        // Get screen mode from preferences
        const char *mode_str = PrefsFindString("screen");
        int default_width = 640, default_height = 480;
        display_type = DIS_WINDOW;
        if (mode_str) {
                if (sscanf(mode_str, "win/%d/%d", &default_width, &default_height) == 2)
                        display_type = DIS_WINDOW;
                else if (sscanf(mode_str, "dga/%d/%d", &default_width, &default_height) == 2)
                        display_type = DIS_SCREEN;              // treated like a window on Android
        }
        if (default_width <= 0)
                default_width = display_width;
        else if (default_width > display_width)
                default_width = display_width;
        if (default_height <= 0)
                default_height = display_height;
        else if (default_height > display_height)
                default_height = display_height;

        // Mac screen depth: default to thousands of colors (RGB565 host visual)
        const int default_depth = VIDEO_DEPTH_16BIT;

        // Initialize list of video modes to try
        struct {
                int w;
                int h;
                int resolution_id;
        } video_modes[] = {
                {   -1,   -1, 0x80 },
                {  512,  384, 0x80 },
                {  640,  480, 0x81 },
                {  800,  600, 0x82 },
                { 1024,  768, 0x83 },
                { 1152,  870, 0x84 },
                { 1280, 1024, 0x85 },
                { 1600, 1200, 0x86 },
                { 0, }
        };
        video_modes[0].w = default_width;
        video_modes[0].h = default_height;

        // Construct list of supported modes
        for (int i = 0; video_modes[i].w != 0; i++) {
                const int w = video_modes[i].w;
                const int h = video_modes[i].h;
                if (i > 0 && (w >= default_width || h >= default_height))
                        continue;
                for (int d = VIDEO_DEPTH_1BIT; d <= VIDEO_DEPTH_32BIT; d++)
                        add_mode(DIS_WINDOW, w, h, video_modes[i].resolution_id, TrivialBytesPerRow(w, (video_depth)d), d);
        }

        if (VideoModes.empty()) {
                ErrorAlert(GetString(STR_NO_XVISUAL_ERR));
                return false;
        }

        // Find requested default mode with specified dimensions
        uint32 default_id = VideoModes[0].viAppleID;
        cur_mode = 0;
        std::vector<VIDEO_MODE>::const_iterator i, end = VideoModes.end();
        for (i = VideoModes.begin(); i != end; ++i) {
                const VIDEO_MODE &mode = (*i);
                if (VIDEO_MODE_X == default_width && VIDEO_MODE_Y == default_height && VIDEO_MODE_DEPTH == default_depth) {
                        default_id = VIDEO_MODE_RESOLUTION;
                        cur_mode = (int)(i - VideoModes.cbegin());
                        break;
                }
        }

        // Copy to SheepShaver VModes table
        for (int j = 0; j < (int)VideoModes.size(); j++)
                VModes[j] = VideoModes[j];
        VideoInfo *p = &VModes[VideoModes.size()];
        p->viType = DIS_INVALID;                // End marker
        p->viRowBytes = 0;
        p->viXsize = p->viYsize = 0;
        p->viAppleMode = 0;
        p->viAppleID = 0;

        // Create monitor description for this (the only) display
        Android_monitor_desc *monitor = new Android_monitor_desc(VideoModes, (video_depth)default_depth, default_id);
        VideoMonitors.push_back(monitor);

        // Open display
        return monitor->video_open();
}

bool Android_monitor_desc::video_open(void)
{
        D(bug("video_android: video_open()\n"));

        pthread_mutex_lock(&video_lock);
        drv = new(std::nothrow) driver_base(*this);
        if (drv == NULL) {
                pthread_mutex_unlock(&video_lock);
                return false;
        }
        drv->init();
        if (!drv->init_ok) {
                delete drv;
                drv = NULL;
                pthread_mutex_unlock(&video_lock);
                return false;
        }

        // Configure the native window to the Mac video mode
        if (the_window)
                ANativeWindow_setBuffersGeometry(the_window, VModes[cur_mode].viXsize, VModes[cur_mode].viYsize, WINDOW_FORMAT_RGB_565);
        pthread_mutex_unlock(&video_lock);

        // Start refresh thread
        refresh_thread_cancel = false;
        refresh_thread_active = (pthread_create(&refresh_thread, NULL, refresh_thread_func, NULL) == 0);
        if (!refresh_thread_active) {
                printf("FATAL: cannot create video refresh thread\n");
                return false;
        }
        return true;
}

/*
 *  Switch video mode (called from the MacOS video driver via video.cpp)
 */

int16 video_mode_change(VidLocals *csSave, uint32 ParamPtr)
{
        /* return if no mode change */
        if ((csSave->saveData == ReadMacInt32(ParamPtr + csData)) &&
            (csSave->saveMode == ReadMacInt16(ParamPtr + csMode))) return noErr;

        /* first find video mode in table */
        for (int i=0; VModes[i].viType != DIS_INVALID; i++) {
                if ((ReadMacInt16(ParamPtr + csMode) == VModes[i].viAppleMode) &&
                    (ReadMacInt32(ParamPtr + csData) == VModes[i].viAppleID)) {
                        csSave->saveMode = ReadMacInt16(ParamPtr + csMode);
                        csSave->saveData = ReadMacInt32(ParamPtr + csData);
                        csSave->savePage = ReadMacInt16(ParamPtr + csPage);

                        // Disable interrupts and block the refresh thread
                        DisableInterrupt();
                        pthread_mutex_lock(&video_lock);

                        cur_mode = i;
                        monitor_desc *monitor = VideoMonitors[0];
                        monitor->switch_to_current_mode();

                        pthread_mutex_unlock(&video_lock);
                        WriteMacInt32(ParamPtr + csBaseAddr, screen_base);
                        csSave->saveBaseAddr = screen_base;
                        csSave->saveData = VModes[cur_mode].viAppleID;  /* First mode ... */
                        csSave->saveMode = VModes[cur_mode].viAppleMode;

                        // Enable interrupts and resume refresh thread
                        EnableInterrupt();
                        return noErr;
                }
        }
        return paramErr;
}

/*
 *  Deinitialization
 */

void Android_monitor_desc::video_close(void)
{
        D(bug("video_android: video_close()\n"));

        // Stop refresh thread
        if (refresh_thread_active) {
                refresh_thread_cancel = true;
                pthread_join(refresh_thread, NULL);
                refresh_thread_active = false;
        }

        pthread_mutex_lock(&video_lock);
        delete drv;
        drv = NULL;
        pthread_mutex_unlock(&video_lock);
}

void VideoExit(void)
{
        std::vector<monitor_desc *>::iterator i, end = VideoMonitors.end();
        for (i = VideoMonitors.begin(); i != end; ++i)
                dynamic_cast<Android_monitor_desc *>(*i)->video_close();
}

/*
 *  Close down full-screen mode
 */

void VideoQuitFullScreen(void)
{
        D(bug("VideoQuitFullScreen()\n"));
}

/*
 *  Mac VBL interrupt (called from the emulation thread)
 */

static volatile bool emerg_quit = false;

void VideoVBL(void)
{
        // Emergency quit requested? Then quit
        if (emerg_quit)
                QuitEmulator();

        // Execute video VBL
        if (private_data != NULL && private_data->interruptsEnabled)
                VSLDoInterruptService(private_data->vslServiceID);
}

/*
 *  Set palette (called when the MacOS palette changes)
 */

void video_set_palette(void)
{
        monitor_desc *monitor = VideoMonitors[0];
        int n_colors = palette_size(monitor->get_current_mode().viAppleMode);
        uint8 pal[256 * 3];
        for (int c = 0; c < n_colors; c++) {
                pal[c*3 + 0] = mac_pal[c].red;
                pal[c*3 + 1] = mac_pal[c].green;
                pal[c*3 + 2] = mac_pal[c].blue;
        }
        monitor->set_palette(pal, n_colors);
}

void Android_monitor_desc::set_palette(uint8 *pal, int num_in)
{
        const VIDEO_MODE &mode = get_current_mode();

        // In direct modes the "palette" is a gamma table; not supported here
        if ((int)VIDEO_MODE_DEPTH > VIDEO_DEPTH_8BIT)
                return;

        // Update the 8-bit expand map
        const int num_out = 256;
        const bool stretch = num_in < num_out;
        for (int i = 0; i < num_out; i++) {
                const int c = stretch ? (i * num_in) / num_out : i;
                if (c < num_in)
                        ExpandMap[i] = rgb888_to_rgb565(pal[c*3 + 0], pal[c*3 + 1], pal[c*3 + 2]);
        }
        palette_changed = true;
}

void Android_monitor_desc::switch_to_current_mode(void)
{
        // Close and reopen display
        video_close();
        video_open();
        if (drv == NULL) {
                ErrorAlert(GetString(STR_NO_XVISUAL_ERR));
                QuitEmulator();
        }
}

/*
 *  Cursor (MacOS draws a software cursor; no hardware cursor support)
 */

bool video_can_change_cursor(void)
{
        return false;
}

void video_set_cursor(void)
{
}

/*
 *  Record dirty area from NQD (no VOSF on Android; the refresh thread
 *  detects changes by comparing the frame buffer with its copy)
 */

void video_set_dirty_area(int x, int y, int w, int h)
{
}

/*
 *  Gamma ramp: not supported on Android
 */

void video_set_gamma(int n_colors)
{
}

/*
 *  JNI interface (implemented in video_android.h terms)
 */

extern "C" {

void android_video_set_window(void *anative_window)
{
        ANativeWindow *win = (ANativeWindow *)anative_window;
        pthread_mutex_lock(&video_lock);
        if (the_window == win) {
                pthread_mutex_unlock(&video_lock);
                return;
        }
        if (the_window)
                ANativeWindow_release(the_window);
        the_window = win;
        if (the_window) {
                ANativeWindow_acquire(the_window);
                if (drv)
                        ANativeWindow_setBuffersGeometry(the_window, VModes[cur_mode].viXsize, VModes[cur_mode].viYsize, WINDOW_FORMAT_RGB_565);
                // Force full redraw
                if (drv && drv->the_buffer_copy)
                        memset(drv->the_buffer_copy, 0xff, drv->the_buffer_size);
        }
        pthread_mutex_unlock(&video_lock);
}

void android_video_set_display_size(int width, int height)
{
        display_width = width;
        display_height = height;
}

void android_input_mouse_motion(int x, int y)
{
        queue_event(EV_MOUSE_MOVE, x, y);
}

void android_input_mouse_motion_rel(int dx, int dy)
{
        queue_event(EV_MOUSE_REL, dx, dy);
}

void android_input_set_mouse_mode(int relative)
{
        // Applies immediately (clears any stale accumulation) and is also
        // remembered for the next video-driver (re)initialization.
        mouse_mode_relative = relative ? 1 : 0;
        ADBSetRelMouseMode(mouse_mode_relative != 0);
}

void android_input_mouse_button(int button, int down)
{
        queue_event(EV_MOUSE_BUTTON, button, down);
}

void android_input_key(int android_keycode, int down)
{
        queue_event(EV_KEY, android_keycode, down);
}

void android_input_text(uint32_t unicode)
{
        queue_event(EV_TEXT, (int)unicode, 0);
}

void android_input_mouse_wheel(int dy)
{
        queue_event(EV_WHEEL, dy, 0);
}

void android_video_set_paused(int paused)
{
        video_paused = paused;
}

int android_video_is_ready(void)
{
        return drv != NULL;
}

void android_emulator_request_quit(void)
{
        // Make sure the 60Hz interrupt source is running again so that
        // VideoVBL() gets a chance to process the quit request
        android_emulator_set_tick_inhibit(0);
        emerg_quit = true;
}

} // extern "C"
