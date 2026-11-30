/****************************************************************************
 *  FinalBurn Neo EX -- Win32 GUI frontend
 *  Copyright (c) 2026 Hazem Abdelghani
 *
 *  input.c -- feeds the core's input.pad[] / input.analog[] once per frame.
 *
 *  Keyboard state is polled rather than driven from WM_KEYDOWN so that
 *  several buttons held at once behave correctly and key repeat never leaks
 *  into the emulated pad. Polling reads the global key state, so everything
 *  is gated on the window actually having focus.
 *
 *  XInput is resolved at runtime: linking against it directly would stop the
 *  executable from starting on systems where the DLL is missing, and a
 *  gamepad is optional.
 *
 *  Gamepads reach here through two independent backends, picked per pad by
 *  t_pad_map.device (see GUI_INPUT_XPAD_COUNT in gui.h):
 *
 *   - XInput, for the four modern-pad slots the rest of this file already
 *     had. Kept exactly as it was.
 *   - DirectInput, for everything XInput doesn't cover -- older joysticks,
 *     wheels, flight sticks, and any pad without an XInput-compatible
 *     driver. DirectInput itself also sees XInput-capable pads (as raw HID
 *     joysticks with none of XInput's button semantics), so those are
 *     filtered back out of the DirectInput device list on sight; a modern
 *     pad is only ever addressed through its XInput slot.
 *
 *  The two backends store completely different things in a button mask
 *  (DI_* bits vs XPAD_* bits below), so a mask is only ever meaningful
 *  alongside the device it was captured against -- every function that
 *  takes or returns one also takes that device.
 ****************************************************************************/

#include <windows.h>

#define DIRECTINPUT_VERSION 0x0800
#define COBJMACROS
#include <dinput.h>

#include "shared.h"
#include "gui.h"
#include "netplay.h"
#include "fbcore.h"
#include "libretro/libretro.h"
#include "resource.h"
#include <zlib.h>

/* The buttons as read_pad() collects them (one bit each); to_libretro() turns them into the bits of a libretro joypad.
   FinalBurn Neo's fire buttons are numbered B, A, Y, X, R, L, R2, L2 (B1 to B8); to_libretro() puts them in the core's own columns.
   Select is the coin, Start is start. */
#define INPUT_UP     0x0001
#define INPUT_DOWN   0x0002
#define INPUT_LEFT   0x0004
#define INPUT_RIGHT  0x0008
#define INPUT_B      0x0010
#define INPUT_C      0x0020
#define INPUT_A      0x0040
#define INPUT_START  0x0080
#define INPUT_X      0x0100
#define INPUT_Y      0x0200
#define INPUT_Z      0x0400
#define INPUT_MODE   0x0800
#define INPUT_G      0x1000      /* Button 7: the core's seventh fire button (R2) */
#define INPUT_H      0x2000      /* Button 8 (L2) */

static unsigned to_libretro(unsigned p)
{
  unsigned m = 0;

  if (p & INPUT_UP)    m |= 1u << RETRO_DEVICE_ID_JOYPAD_UP;
  if (p & INPUT_DOWN)  m |= 1u << RETRO_DEVICE_ID_JOYPAD_DOWN;
  if (p & INPUT_LEFT)  m |= 1u << RETRO_DEVICE_ID_JOYPAD_LEFT;
  if (p & INPUT_RIGHT) m |= 1u << RETRO_DEVICE_ID_JOYPAD_RIGHT;
  /* The core's own four columns of two buttons: the bottom row is RetroPad B A R R2 (fire 1, 2, 5, 7), the top row Y X L L2 (fire 3, 4, 6, 8). The
     picture and the Controls window have the same columns; INPUT_A B C G are the bottom row and INPUT_X Y Z H the top row, left to right. */
  if (p & INPUT_A)     m |= 1u << RETRO_DEVICE_ID_JOYPAD_B;      /* B1 */
  if (p & INPUT_B)     m |= 1u << RETRO_DEVICE_ID_JOYPAD_A;      /* B2 */
  if (p & INPUT_C)     m |= 1u << RETRO_DEVICE_ID_JOYPAD_R;      /* B5 */
  if (p & INPUT_G)     m |= 1u << RETRO_DEVICE_ID_JOYPAD_R2;     /* B7 */
  if (p & INPUT_X)     m |= 1u << RETRO_DEVICE_ID_JOYPAD_Y;      /* B3 */
  if (p & INPUT_Y)     m |= 1u << RETRO_DEVICE_ID_JOYPAD_X;      /* B4 */
  if (p & INPUT_Z)     m |= 1u << RETRO_DEVICE_ID_JOYPAD_L;      /* B6 */
  if (p & INPUT_H)     m |= 1u << RETRO_DEVICE_ID_JOYPAD_L2;     /* B8 */
  if (p & INPUT_START) m |= 1u << RETRO_DEVICE_ID_JOYPAD_START;
  if (p & INPUT_MODE)  m |= 1u << RETRO_DEVICE_ID_JOYPAD_SELECT; /* coin */
  return m;
}

/****************************************************************************
 * XInput, loaded on demand
 ****************************************************************************/

#define XPAD_DPAD_UP        0x0001
#define XPAD_DPAD_DOWN      0x0002
#define XPAD_DPAD_LEFT      0x0004
#define XPAD_DPAD_RIGHT     0x0008
#define XPAD_START          0x0010
#define XPAD_BACK           0x0020
#define XPAD_LEFT_SHOULDER  0x0100
#define XPAD_RIGHT_SHOULDER 0x0200
#define XPAD_A              0x1000
#define XPAD_B              0x2000
#define XPAD_X              0x4000
#define XPAD_Y              0x8000
#define XPAD_LEFT_TRIGGER   0x00010000
#define XPAD_RIGHT_TRIGGER  0x00020000
#define XPAD_RS_CLICK       0x00000080   /* a press of the right stick */
#define XPAD_RS_UP          0x00040000   /* the right stick, as four more buttons */
#define XPAD_RS_DOWN        0x00080000
#define XPAD_RS_LEFT        0x00100000
#define XPAD_RS_RIGHT       0x00200000

#define XPAD_TRIGGER_THRESHOLD 30   /* out of 0-255; comfortably past resting noise */

#define XPAD_MAX_DEVICES    GUI_INPUT_XPAD_COUNT   /* gui.h -- also where DirectInput's own device range starts */
#define XPAD_DEADZONE       10000

/* gui.deadzone[] is 0-100%, the units a person actually sees and adjusts on
   the slider; everywhere else in this file wants it in XInput's own
   -32768..32767 raw units instead. Falls back to this file's own prior
   fixed constant, scaled to a percentage, for a player index outside 0/1 --
   should never actually happen, but a sensible default beats an out-of-
   bounds array read if it ever did. */
static int deadzone_raw(int player)
{
  int pct = (player >= 0 && player < GUI_PLAYERS) ? gui.deadzone[player] : 30;

  if (pct < 0) pct = 0;
  if (pct > 100) pct = 100;
  return (pct * 32767) / 100;
}

typedef struct
{
  WORD  wButtons;
  BYTE  bLeftTrigger;
  BYTE  bRightTrigger;
  SHORT sThumbLX;
  SHORT sThumbLY;
  SHORT sThumbRX;
  SHORT sThumbRY;
} XPAD_GAMEPAD;

typedef struct
{
  DWORD        dwPacketNumber;
  XPAD_GAMEPAD Gamepad;
} XPAD_STATE;

typedef DWORD (WINAPI *xinput_get_state_fn)(DWORD, XPAD_STATE *);
typedef struct { WORD wLeftMotorSpeed; WORD wRightMotorSpeed; } XPAD_VIBRATION;
typedef DWORD (WINAPI *xinput_set_state_fn)(DWORD, XPAD_VIBRATION *);
static xinput_set_state_fn xinput_set_state;
static int rumble_shutdown(void);
static unsigned rumble_strong[FB_MAX_PLAYERS], rumble_weak[FB_MAX_PLAYERS];      /* what the core asked for, for each player (0..65535) */

static HMODULE             xinput_dll;
static xinput_get_state_fn xinput_get_state;

/* Cached once per frame so four devices do not mean four polls each. */
static XPAD_STATE xpad_state[XPAD_MAX_DEVICES];
static int        xpad_connected[XPAD_MAX_DEVICES];

static int  has_focus = 1;
static int  frame_advance_armed;

/****************************************************************************
 * DirectInput, for joysticks/pads XInput doesn't cover
 *
 * Devices are polled through IDirectInputDevice8::GetDeviceState rather than
 * the buffered/event-driven API: this file already re-reads everything once
 * a frame (and, for the fast-forward/rewind hotkeys, on demand outside the
 * frame loop too), so there is nothing to buffer between reads.
 ****************************************************************************/

/* First 24 joystick buttons as individual bits, then the D-pad/POV/stick
   folded together the same way gamepad_buttons() already folds XInput's
   thumbstick into its own d-pad bits below -- one set of 4 "direction" bits
   fed from whichever of POV hat or main stick is actually deflected, rather
   than separate, individually mappable bits for each. Distinct numeric
   values from the XPAD_* bits above are not required (a mask is only ever
   compared against another mask captured for the very same device, never
   across backends), but bits 24-27 are used here anyway to leave buttons
   25-32 of a device with that many free for the future without renumbering
   anything already saved to finalburn-neo-ex.ini. */
#define DI_MAX_BUTTONS   24
#define DI_BTN(n)        PADBIT(n)
#define DI_DPAD_UP       PADBIT(24)
#define DI_DPAD_DOWN     PADBIT(25)
#define DI_DPAD_LEFT     PADBIT(26)
#define DI_DPAD_RIGHT    PADBIT(27)
#define DI_RS_UP         PADBIT(28)   /* the right stick, as four more buttons */
#define DI_RS_DOWN       PADBIT(29)
#define DI_RS_LEFT       PADBIT(30)
#define DI_RS_RIGHT      PADBIT(31)
/* The other analog axes as buttons (the triggers of a pad that reports them as axes): Z, Rx, Ry and Rz, each pushed far enough one way (d = 0:
   below where it rests, d = 1: above). These are the bits above 31 of a mask. */
#define DI_AX_COUNT      4
#define DI_AX(a, d)      PADBIT(32 + (a) * 2 + (d))
#define DI_AX_THRESHOLD  16384     /* of the 32767 either way the axes are set to report */

static IDirectInput8A *di_iface;

typedef struct
{
  GUID guidInstance;
  char name[64];
  unsigned vendor;      /* the USB vendor id: 054C is Sony */
  unsigned product;     /* the USB product id */
} di_joy_info;

static di_joy_info          joy_info[GUI_INPUT_DI_MAX];
static int                  joy_count;
static IDirectInputDevice8A *joy_dev[GUI_INPUT_DI_MAX];
static DIJOYSTATE2          joy_state[GUI_INPUT_DI_MAX];
static LONG                 joy_ax_base[GUI_INPUT_DI_MAX][DI_AX_COUNT];     /* where Z, Rx, Ry and Rz rested when first read */
static int                  joy_ax_ok[GUI_INPUT_DI_MAX];
static int                  joy_rs_pair[GUI_INPUT_DI_MAX];       /* 0 = Rx/Ry is the right stick, 1 = Z/Rz, -1 = none */
static LONG                 joy_rs_base[GUI_INPUT_DI_MAX][2];    /* where those axes rested when first read */
static int                  joy_rs_base_ok[GUI_INPUT_DI_MAX];
static int                  joy_connected[GUI_INPUT_DI_MAX];

/* Same slow-reprobe idea as xpad_known[]/xpad_next_probe[] below: a device
   that failed to Acquire (unplugged, or another app holding it exclusively)
   is only retried about once a second rather than on every single call. */
static int   joy_known[GUI_INPUT_DI_MAX];
static DWORD joy_next_probe[GUI_INPUT_DI_MAX];

static int is_di_device(int device)
{
  return device >= GUI_INPUT_XPAD_COUNT && device < GUI_INPUT_XPAD_COUNT + GUI_INPUT_DI_MAX;
}

/* DirectInput enumerates XInput-capable pads too, as plain HID joysticks
   with none of XInput's button/trigger semantics -- this app already talks
   to those through the XInput backend above, so they're filtered back out
   here rather than showing up a second time as an unlabelled generic
   joystick. Standard technique (see the DirectX SDK's XInput/DirectInput
   sample): an XInput device's underlying HID interface name always
   contains "IG_", and DirectInput's own product GUID happens to pack the
   same vendor/product IDs Raw Input reports for that HID device into its
   first 4 bytes, so matching those two together identifies it without ever
   opening the device itself. */
typedef struct
{
  RAWINPUTDEVICELIST *list;
  UINT                 count;
} raw_input_snapshot;

/* One GetRawInputDeviceList() call, reused for every candidate device
   di_enum_callback() sees below -- system-wide raw input device count
   doesn't change between those calls, so re-fetching and re-scanning the
   whole list from scratch per candidate (as this used to) turns an
   attached-joystick count of N and a system HID device count of M into
   O(N*M) work for no reason; snapshotting it once here is O(N+M). */
static void raw_input_snapshot_take(raw_input_snapshot *snap)
{
  UINT count = 0;

  snap->list = NULL;
  snap->count = 0;

  if (GetRawInputDeviceList(NULL, &count, sizeof(RAWINPUTDEVICELIST)) != 0 || count == 0)
    return;

  snap->list = (RAWINPUTDEVICELIST *)malloc(sizeof(RAWINPUTDEVICELIST) * count);
  if (!snap->list) return;

  if (GetRawInputDeviceList(snap->list, &count, sizeof(RAWINPUTDEVICELIST)) == (UINT)-1)
  {
    free(snap->list);
    snap->list = NULL;
    return;
  }

  snap->count = count;
}

static void raw_input_snapshot_free(raw_input_snapshot *snap)
{
  if (snap->list) free(snap->list);
  snap->list = NULL;
  snap->count = 0;
}

static int is_xinput_device(const GUID *guid_product, const raw_input_snapshot *snap)
{
  UINT i;
  int found = 0;

  for (i = 0; i < snap->count && !found; i++)
  {
    RID_DEVICE_INFO info;
    UINT size;
    UINT namelen = 0;
    char *name;

    if (snap->list[i].dwType != RIM_TYPEHID) continue;

    info.cbSize = sizeof(info);
    size = sizeof(info);
    if ((int)GetRawInputDeviceInfoA(snap->list[i].hDevice, RIDI_DEVICEINFO, &info, &size) <= 0)
      continue;

    if ((LONG)MAKELONG((WORD)info.hid.dwVendorId, (WORD)info.hid.dwProductId) != (LONG)guid_product->Data1)
      continue;

    GetRawInputDeviceInfoA(snap->list[i].hDevice, RIDI_DEVICENAME, NULL, &namelen);
    if (namelen == 0 || namelen > 4096) continue;

    name = (char *)malloc(namelen);
    if (!name) continue;

    if ((int)GetRawInputDeviceInfoA(snap->list[i].hDevice, RIDI_DEVICENAME, name, &namelen) >= 0 &&
        strstr(name, "IG_"))
    {
      found = 1;
    }
    free(name);
  }

  return found;
}

/* The product names DirectInput gives the XInput (Xbox-style) pads, in the order it lists them: the Controls
   window shows them instead of "Gamepad 1" (XInput itself has no names). */
static char xi_names[4][64];
static int  xi_count;

static BOOL CALLBACK di_enum_callback(const DIDEVICEINSTANCEA *inst, void *ref)
{
  const raw_input_snapshot *snap = (const raw_input_snapshot *)ref;

  if (joy_count >= GUI_INPUT_DI_MAX) return DIENUM_STOP;
  if (is_xinput_device(&inst->guidProduct, snap))
  {
    gui_log("Controller: \"%s\" (vendor %04lX, product %04lX) is an XInput pad, read through XInput", inst->tszProductName,
            (unsigned long)(inst->guidProduct.Data1 & 0xFFFF), (unsigned long)(inst->guidProduct.Data1 >> 16));
    if (xi_count < 4) lstrcpynA(xi_names[xi_count++], inst->tszProductName, sizeof(xi_names[0]));
    return DIENUM_CONTINUE;
  }

  gui_log("Controller: \"%s\" (vendor %04lX, product %04lX) is a joystick, read through DirectInput", inst->tszProductName,
          (unsigned long)(inst->guidProduct.Data1 & 0xFFFF), (unsigned long)(inst->guidProduct.Data1 >> 16));
  joy_info[joy_count].guidInstance = inst->guidInstance;
  lstrcpynA(joy_info[joy_count].name, inst->tszProductName, sizeof(joy_info[joy_count].name));
  joy_info[joy_count].vendor = (unsigned)(inst->guidProduct.Data1 & 0xFFFF);
  joy_info[joy_count].product = (unsigned)(inst->guidProduct.Data1 >> 16);
  joy_count++;
  return DIENUM_CONTINUE;
}

/* Releases every currently-open device and re-enumerates from scratch, so a
   joystick plugged in after this app started shows up too. Indices can
   shift across a refresh (the OS enumeration order isn't a stable identity),
   which is exactly what t_pad_map.joy_name/gui_input_resolve_device() below
   exist to paper over. */
void gui_input_refresh_joysticks(void)
{
  int i;

  for (i = 0; i < GUI_INPUT_DI_MAX; i++)
  {
    if (joy_dev[i])
    {
      IDirectInputDevice8_Unacquire(joy_dev[i]);
      IDirectInputDevice8_Release(joy_dev[i]);
      joy_dev[i] = NULL;
    }
    joy_known[i] = 0;
    joy_next_probe[i] = 0;
    joy_connected[i] = 0;
    ZeroMemory(&joy_state[i], sizeof(joy_state[i]));
  }

  joy_count = 0;
  xi_count = 0;

  /* Created here, lazily, on the first call -- rather than unconditionally
     at startup -- so a session where nobody ever opens the config dialog
     never touches DirectInput (or any attached joystick) at all. Whatever
     interaction it is that some XInput pads apparently don't like sharing
     their HID interface with, this keeps it strictly opt-in: it can only
     start once someone has actually asked to see the device list. */
  if (!di_iface)
  {
    if (FAILED(DirectInput8Create(g_inst, DIRECTINPUT_VERSION, &IID_IDirectInput8A, (void **)&di_iface, NULL)))
    {
      di_iface = NULL;
      return;
    }
  }

  {
    raw_input_snapshot snap;

    raw_input_snapshot_take(&snap);
    IDirectInput8_EnumDevices(di_iface, DI8DEVCLASS_GAMECTRL, di_enum_callback, &snap, DIEDFL_ATTACHEDONLY);
    raw_input_snapshot_free(&snap);
  }

  /* Both players, not just whichever one's dialog triggered this refresh --
     a device's index can shift for everyone once enumeration order changes
     (a joystick replugged, another one plugged in first), and leaving the
     other player's mapping on its old, now-possibly-wrong index until they
     separately happen to open their own dialog would silently hand them a
     different controller's input in the meantime. gui_input_resolve_device()
     itself is a no-op for a slot that isn't a DirectInput device or has no
     name to match, so this costs nothing for the common XInput-only case. */
  gui.pad[0].device = gui_input_resolve_device(gui.pad[0].device, gui.pad[0].joy_name, -1);
  { int p; for (p = 1; p < GUI_PLAYERS; p++) gui.pad[p].device = gui_input_resolve_device(gui.pad[p].device, gui.pad[p].joy_name, gui.pad[p - 1].device); }
}

/* A USB / Bluetooth device came or went: look for joysticks again. A joystick that just appeared becomes
   Player 1's pad when Player 1 has no working pad (an XInput pad that is plugged in works the same way). */
static int xpad_poll_slot(int d, int force);       /* (defined with xpad_query below) */
static CRITICAL_SECTION xp_cs;
static HANDLE xp_thread;
static volatile LONG xp_quit;
static DWORD WINAPI xpad_thread_proc(LPVOID arg);

/* Which XInput slots have a pad: a bit each. Asked afresh (the once-a-second probing of empty slots is skipped). */
static int xpad_connected_mask(void)
{
  int s, m = 0;
  for (s = 0; s < XPAD_MAX_DEVICES; s++)
  {
    if (xinput_get_state) xpad_poll_slot(s, 1);
    if (gui_input_xpad_connected(s)) m |= 1 << s;
  }
  return m;
}

/* Asks every XInput slot now (a pad that was just plugged in is not waiting for the next once-a-second look). */
void gui_input_poll_xpads(void) { (void)xpad_connected_mask(); }

static int xpad_prev_mask = -1;       /* -1: not taken yet */
static char xpad_last_name[XPAD_MAX_DEVICES][64];   /* what each slot was called while it had a pad, for the "disconnected" message */

static void xpad_remember_names(int mask)
{
  int s;
  for (s = 0; s < XPAD_MAX_DEVICES; s++)
    if (mask & (1 << s)) lstrcpynA(xpad_last_name[s], gui_input_xpad_name(s)[0] ? gui_input_xpad_name(s) : "Gamepad", sizeof(xpad_last_name[s]));
}

void gui_input_devices_changed(void)
{
  GUID old[GUI_INPUT_DI_MAX];
  char old_name[GUI_INPUT_DI_MAX][64];
  int n_old = joy_count, i, k, fresh = -1;
  int cur_x, fresh_x = -1, d0;

  DWORD scan_t0 = GetTickCount();

  gui_diag_start();

  for (i = 0; i < n_old; i++) { old[i] = joy_info[i].guidInstance; lstrcpynA(old_name[i], joy_info[i].name, sizeof(old_name[i])); }
  gui_input_refresh_joysticks();
  gui_log("Controller change: looking for joysticks took %lu ms", (unsigned long)(GetTickCount() - scan_t0));

  /* Pads that just went away (an Xbox-style slot that is empty now, or a joystick no longer listed). */
  cur_x = xpad_connected_mask();
  if (xpad_prev_mask >= 0)
    for (i = 0; i < XPAD_MAX_DEVICES; i++)
    {
      if ((xpad_prev_mask & ~cur_x) & (1 << i))
      {
        gui_notify("Controller disconnected: %s", xpad_last_name[i][0] ? xpad_last_name[i] : "Gamepad");
        if (gui.pad[0].device == i) gui_pad_lost(xpad_last_name[i][0] ? xpad_last_name[i] : "Gamepad");
      }
    }
  for (k = 0; k < n_old; k++)
  {
    int still = 0;
    for (i = 0; i < joy_count; i++) if (IsEqualGUID(&old[k], &joy_info[i].guidInstance)) still = 1;
    if (!still)
    {
      gui_notify("Controller disconnected: %s", old_name[k]);
      if (gui.pad[0].device >= XPAD_MAX_DEVICES && gui.pad[0].joy_name[0] && lstrcmpiA(gui.pad[0].joy_name, old_name[k]) == 0)
        gui_pad_lost(old_name[k]);
    }
  }

  /* An Xbox-style pad that just appeared. */
  if (xpad_prev_mask >= 0)
    for (i = 0; i < XPAD_MAX_DEVICES && fresh_x < 0; i++)
      if ((cur_x & ~xpad_prev_mask) & (1 << i)) fresh_x = i;
  xpad_prev_mask = cur_x;
  xpad_remember_names(cur_x);
  d0 = gui.pad[0].device;
  if (fresh_x >= 0)
  {
    /* Always announced; Player 1 only moves to it when it has no working pad of its own. */
    if (!((d0 >= 0 && d0 < XPAD_MAX_DEVICES && (cur_x & (1 << d0))) || (d0 >= XPAD_MAX_DEVICES && d0 - XPAD_MAX_DEVICES < joy_count)))
    {
      gui.pad[0].device = fresh_x;
      gui.pad[0].joy_name[0] = '\0';
      gui_input_fit_buttons(&gui.pad[0]);
    }
    gui_notify("Controller connected: %s", gui_input_xpad_name(fresh_x)[0] ? gui_input_xpad_name(fresh_x) : "Gamepad");
    { int d1 = gui.pad[0].device; if (d1 >= 0 && d1 < XPAD_MAX_DEVICES && (cur_x & (1 << d1))) gui_pad_back(gui_input_xpad_name(d1)); }
    return;
  }

  for (i = 0; i < joy_count && fresh < 0; i++)
  {
    int known = 0;
    for (k = 0; k < n_old; k++) if (IsEqualGUID(&old[k], &joy_info[i].guidInstance)) known = 1;
    if (!known) fresh = i;
  }

  if (fresh >= 0)
  {
    int d = gui.pad[0].device;
    int working = (d >= 0 && d < XPAD_MAX_DEVICES && gui_input_xpad_connected(d)) ||
                  (d >= XPAD_MAX_DEVICES && d - XPAD_MAX_DEVICES < joy_count);
    if (!working)
    {
      gui.pad[0].device = XPAD_MAX_DEVICES + fresh;
      lstrcpynA(gui.pad[0].joy_name, joy_info[fresh].name, sizeof(gui.pad[0].joy_name));
      gui_input_fit_buttons(&gui.pad[0]);
    }
    gui_notify("Controller connected: %s", joy_info[fresh].name);   /* always announced, as for an Xbox-style pad */
    { int d1 = gui.pad[0].device; if (d1 >= XPAD_MAX_DEVICES && d1 - XPAD_MAX_DEVICES < joy_count) gui_pad_back(joy_info[d1 - XPAD_MAX_DEVICES].name); }
  }
}

int gui_input_joystick_count(void)
{
  return joy_count;
}

const char *gui_input_joystick_name(int index)
{
  if (index < 0 || index >= joy_count) return "";
  return joy_info[index].name;
}

#define VENDOR_SONY      0x054C
#define VENDOR_NINTENDO  0x057E

/* The button layouts of pads: SDL's game controller database (gamecontrollerdb.txt of SDL_GameControllerDB, zlib license; tools/make_controllerdb.py makes
   the compressed controllerdb.bin from it, with only what is used here). A pad is found by its USB vendor and product id; its entry says which pad
   button (or axis) is a, b, x, y, back, start, leftshoulder, rightshoulder, lefttrigger and righttrigger, and those are laid out like a Control Pad
   (A = SDL x, B = SDL a, C = SDL b, X = SDL y, Y = right shoulder, Z = right trigger, Start, Mode = back, the same places the XInput default uses).
   A button of the pad is "bN" (from 0, as DirectInput counts them); an axis is "aN" (X Y Z Rx Ry Rz = 0 to 5), "+aN" or "-aN" for one direction of
   it, "~" after it for turned around: only Z, Rx, Ry and Rz can be used as buttons (see DI_AX). What an entry does not say is left to the maker's layout below. */
static const char *padlayout_text;                     /* the decompressed list, kept for the life of the program */

static void padlayout_load(void)
{
  HRSRC res;
  HGLOBAL h;
  const unsigned char *src;
  uLongf len;
  char *text;

  if (padlayout_text) return;
  padlayout_text = "";
  res = FindResourceA(NULL, MAKEINTRESOURCEA(IDR_CONTROLLERDB), (LPCSTR)RT_RCDATA);
  if (!res) return;
  h = LoadResource(NULL, res);
  src = h ? (const unsigned char *)LockResource(h) : NULL;
  if (!src || SizeofResource(NULL, res) < 5) return;
  len = (uLongf)src[0] | ((uLongf)src[1] << 8) | ((uLongf)src[2] << 16) | ((uLongf)src[3] << 24);
  if (len == 0 || len > (1u << 22)) return;
  text = (char *)malloc((size_t)len + 1);
  if (!text) return;
  if (uncompress((Bytef *)text, &len, src + 4, SizeofResource(NULL, res) - 4) != Z_OK) { free(text); return; }
  text[len] = '\0';
  padlayout_text = text;
}

/* One value of an entry ("b3", "+a2", "a4~") as the bit of a mask: 1 and the bit, or 0 when it cannot be used. */
static int padlayout_value(const char *v, padmask_t *out)
{
  int sign = 0, inv = 0, n = 0, axis;

  if (*v == '+') { sign = 1; v++; } else if (*v == '-') { sign = -1; v++; }
  if (*v != 'a' && *v != 'b') return 0;
  axis = (*v == 'a');
  v++;
  if (*v < '0' || *v > '9') return 0;
  while (*v >= '0' && *v <= '9') n = n * 10 + (*v++ - '0');
  if (*v == '~') inv = 1;
  if (!axis)
  {
    if (n >= DI_MAX_BUTTONS) return 0;
    *out = DI_BTN(n);
    return 1;
  }
  if (n < 2 || n > 5) return 0;                       /* X and Y are the left stick; only Z, Rx, Ry and Rz are buttons here */
  {
    int dir = (sign < 0) ? 0 : 1;                      /* a whole-range axis (a trigger) is pressed toward its far end */
    if (inv) dir = !dir;
    *out = DI_AX(n - 2, dir);
  }
  return 1;
}

/* Lays the entry of a pad over the buttons already in button[]. 1 when the pad is in the list. */
static int padlayout_apply(unsigned vid, unsigned pid, padmask_t *button)
{
  static const char *const sdl[8] = { "a", "b", "x", "y", "righttrigger", "rightshoulder", "start", "back" };
  static const int pad_of[8] = { PAD_A, PAD_B, PAD_X, PAD_Y, PAD_C, PAD_Z, PAD_START, PAD_MODE };      /* B1 B2 B3 B4 B5 B6: by position (a is the bottom face button, b the right, x the left, y the top) */
  char head[16];
  const char *p;
  size_t hl;

  padlayout_load();
  wsprintfA(head, "\n%04X:%04X|", vid & 0xFFFF, pid & 0xFFFF);
  hl = strlen(head);
  if (!strncmp(padlayout_text, head + 1, hl - 1)) p = padlayout_text + hl - 1;
  else
  {
    p = strstr(padlayout_text, head);
    if (!p) return 0;
    p += hl;
  }
  {
    const char *e = strchr(p, '\n');
    int k;
    size_t n = e ? (size_t)(e - p) : strlen(p);

    for (k = 0; k < 8; k++)
    {
      size_t kl = strlen(sdl[k]);
      const char *q = p;
      while (q && q < p + n)
      {
        if (!strncmp(q, sdl[k], kl) && q[kl] == '=' && (q == p || q[-1] == ','))
        {
          padmask_t bit;
          if (padlayout_value(q + kl + 1, &bit)) button[pad_of[k]] = bit;
          break;
        }
        q = (const char *)memchr(q, ',', (size_t)(p + n - q));
        if (q) q++;
      }
    }
  }
  return 1;
}

/* The face buttons of a DirectInput pad by its maker (D-pad, hat). */
static void di_vendor_layout(unsigned vendor, padmask_t *button)
{
  button[PAD_UP]    = DI_DPAD_UP;
  button[PAD_DOWN]  = DI_DPAD_DOWN;
  button[PAD_LEFT]  = DI_DPAD_LEFT;
  button[PAD_RIGHT] = DI_DPAD_RIGHT;
  if (vendor == VENDOR_SONY)
  {
    /* counted Square 0, Cross 1, Circle 2, Triangle 3, L1 4, R1 5, L2 6, R2 7, Share 8, Options 9 */
    button[PAD_A] = DI_BTN(1); button[PAD_B] = DI_BTN(2); button[PAD_X] = DI_BTN(0);      /* B1 Cross, B2 Circle, B3 Square */
    button[PAD_Y] = DI_BTN(3); button[PAD_C] = DI_BTN(7); button[PAD_Z] = DI_BTN(5);      /* B4 Triangle, B5 R2, B6 R1 */
    button[PAD_START] = DI_BTN(9); button[PAD_MODE] = DI_BTN(8);
    button[PAD_G] = 0; button[PAD_H] = 0;
  }
  else if (vendor == VENDOR_NINTENDO)
  {
    /* counted B 0, A 1, Y 2, X 3, L 4, R 5, ZL 6, ZR 7, - 8, + 9 */
    button[PAD_A] = DI_BTN(0); button[PAD_B] = DI_BTN(1); button[PAD_X] = DI_BTN(2);      /* B1 the bottom button (B), B2 the right one (A), B3 the left one (Y) */
    button[PAD_Y] = DI_BTN(3); button[PAD_C] = DI_BTN(7); button[PAD_Z] = DI_BTN(5);      /* B4 the top one (X), B5 ZR, B6 R */
    button[PAD_START] = DI_BTN(9); button[PAD_MODE] = DI_BTN(8);
    button[PAD_G] = 0; button[PAD_H] = 0;
  }
  else
  {
    /* counted A 0, B 1, X 2, Y 3, LB 4, RB 5, Back 6, Start 7 (the triggers are axes here: B5 is left unassigned unless the pad list knows the trigger) */
    button[PAD_A] = DI_BTN(0); button[PAD_B] = DI_BTN(1); button[PAD_X] = DI_BTN(2);
    button[PAD_Y] = DI_BTN(3); button[PAD_C] = 0; button[PAD_Z] = DI_BTN(5);
    button[PAD_START] = DI_BTN(7); button[PAD_MODE] = DI_BTN(6);
    button[PAD_G] = 0; button[PAD_H] = 0;
  }
}

/* The pad buttons a mapping starts with on a device, laid out for six fire buttons. An XInput pad (and the keyboard, which
   keeps the XInput set for when a pad is picked) uses XInput's own masks. A DirectInput joystick numbers its buttons from 0
   and reports the D-pad as a hat, so XInput's masks would land the D-pad on its face buttons: it gets its own set, by the
   maker of the pad (the vendor id). The fire buttons go by where the buttons are, the same on every pad: B1 the bottom face button, B2 the right one, B3 the left one, B4 the top one, B5 the right trigger and B6 the right shoulder button; B7 and B8 are left unassigned. A Sony pad counts Square, Cross, Circle, Triangle, L1, R1, L2, R2, Share, Options. A Nintendo
   pad (Switch Pro Controller and its kin) counts B, A, Y, X, L, R, ZL, ZR, -, +. Other pads are taken as Xbox-style:
   A, B, X, Y, LB, RB, Back, Start. The buttons that are placed like the Control Pad's are the ones at the same spot on the pad. */
/* The defaults are laid out for the Standard picture: the bottom row B1 B2 B3 is the left, bottom and right face buttons (X A B on an Xbox pad), the top row
   B4 B5 B6 the top face button, the right shoulder and the right trigger (Y RB RT). The tables above and below name the buttons by where they are (A bottom,
   B right, X left, Y top, C the right trigger, Z the right shoulder: the order the Standard picture had before); this puts them in that order. */
static void defaults_for_standard(padmask_t *b)
{
  padmask_t bottom = b[PAD_A], right = b[PAD_B], left = b[PAD_X], top = b[PAD_Y], trigger = b[PAD_C], shoulder = b[PAD_Z];

  b[PAD_A] = left;  b[PAD_B] = bottom; b[PAD_X] = right;       /* B1 B2 B3 */
  b[PAD_Y] = top;   b[PAD_C] = shoulder; b[PAD_Z] = trigger;   /* B4 B5 B6 */
}

/* The same buttons for another picture. Neo Geo and Capcom keep the defaults they had before the Standard ones changed. On the Sega layout A B C are the left, bottom and right face buttons and X Y Z the top one, the right shoulder and the
   right trigger (a Mega Drive pad is held the same way). `button` holds the defaults of the Standard layout (gui_input_default_buttons()). */
void gui_input_layout_buttons(int layout, padmask_t *button)
{
  if (layout == 4 || layout == 6 || layout == 8)       /* Neo Geo, Capcom, Atomiswave (the Neo Geo's A B C D and E on the fifth button): the buttons they have always had (B1 the bottom face button, B2 the right, B3 the left, B4 the top, B5 the right trigger, B6 the right shoulder) */
  {
    padmask_t left = button[PAD_A], bottom = button[PAD_B], right = button[PAD_X], shoulder = button[PAD_C], trigger = button[PAD_Z];

    button[PAD_A] = bottom;  button[PAD_B] = right;  button[PAD_X] = left;
    button[PAD_C] = trigger; button[PAD_Z] = shoulder;                /* (Y, the top one, stays) */
    if (layout == 4) button[PAD_C] = button[PAD_Z] = 0;               /* the Neo Geo picture's AB and CD (combinations of the others): no button of the pad by default, as no key */
    if (layout == 8) { button[PAD_C] = shoulder; button[PAD_Z] = 0; } /* Atomiswave: E (the core's R, B5) is the Right Bumper, the Standard layout's B5 */
    return;
  }
  if (layout == 7)
  {
    padmask_t right = button[PAD_X], top = button[PAD_Y], shoulder = button[PAD_C];

    button[PAD_C] = right;       /* C: the right face button (B3 of the Standard layout) */
    button[PAD_X] = top;         /* X: the top face button */
    button[PAD_Y] = shoulder;    /* Y: the right shoulder */
    /* A, B and Z keep what they are: the left face button, the bottom one, the right trigger */
  }
}

/* The keyboard defaults, by the place of each button on the picture (Player 1 only): 4 5 6 over 1 2 3 on the keypad. Standard: B4 B5 B6 over B1 B2 B3; Neo Geo: the
   bottom row A B C D is 1 2 4 5 and the top row has none; Capcom and Sega: 4 5 6 over 1 2 3. B7 and B8 have no key. */
void gui_input_default_keys(int layout, int *key)
{
  int i;

  for (i = PAD_A; i <= PAD_Z; i++) key[i] = 0;
  key[PAD_G] = key[PAD_H] = 0;
  if (layout == 4 || layout == 8)
  {
    key[PAD_A] = VK_NUMPAD1; key[PAD_B] = VK_NUMPAD2; key[PAD_X] = VK_NUMPAD4; key[PAD_Y] = VK_NUMPAD5;
    if (layout == 8) key[PAD_C] = VK_NUMPAD3;                       /* Atomiswave: E, the fifth button */
  }
  else if (layout == 6 || layout == 7)
  {
    key[PAD_A] = VK_NUMPAD1; key[PAD_B] = VK_NUMPAD2; key[PAD_C] = VK_NUMPAD3;
    key[PAD_X] = VK_NUMPAD4; key[PAD_Y] = VK_NUMPAD5; key[PAD_Z] = VK_NUMPAD6;
  }
  else
  {
    key[PAD_A] = VK_NUMPAD1; key[PAD_B] = VK_NUMPAD2; key[PAD_X] = VK_NUMPAD3;
    key[PAD_Y] = VK_NUMPAD4; key[PAD_C] = VK_NUMPAD5; key[PAD_Z] = VK_NUMPAD6;
  }
}

static void default_buttons_legacy(int device, padmask_t *button);

void gui_input_default_buttons(int device, padmask_t *button)
{
  default_buttons_legacy(device, button);
  defaults_for_standard(button);
}

static void default_buttons_legacy(int device, padmask_t *button)
{
  if (is_di_device(device))
  {
    unsigned vendor = joy_info[device - XPAD_MAX_DEVICES].vendor;

    button[PAD_UP]    = DI_DPAD_UP;
    button[PAD_DOWN]  = DI_DPAD_DOWN;
    button[PAD_LEFT]  = DI_DPAD_LEFT;
    button[PAD_RIGHT] = DI_DPAD_RIGHT;
    di_vendor_layout(vendor, button);                          /* the maker's order first ... */
    padlayout_apply(vendor, joy_info[device - XPAD_MAX_DEVICES].product, button);     /* ... then what the list knows of this pad */
    return;
  }

  button[PAD_UP]    = XPAD_DPAD_UP;
  button[PAD_DOWN]  = XPAD_DPAD_DOWN;
  button[PAD_LEFT]  = XPAD_DPAD_LEFT;
  button[PAD_RIGHT] = XPAD_DPAD_RIGHT;
  button[PAD_A]     = XPAD_A;                  /* B1 */
  button[PAD_B]     = XPAD_B;                  /* B2 */
  button[PAD_X]     = XPAD_X;                  /* B3 */
  button[PAD_Y]     = XPAD_Y;                  /* B4 */
  button[PAD_C]     = XPAD_RIGHT_TRIGGER;      /* B5 */
  button[PAD_Z]     = XPAD_RIGHT_SHOULDER;     /* B6 */
  button[PAD_START] = XPAD_START;
  button[PAD_MODE]  = XPAD_BACK;
  button[PAD_G]     = 0;                       /* B7, B8: unassigned */
  button[PAD_H]     = 0;
}

/* A mapping that was made for one kind of pad but is on the other kind (a pad that came up as a DirectInput joystick once and as an XInput pad
   now, say): while its buttons are still the other kind's own defaults, they are replaced by this device's defaults. Buttons set by hand stay. */
void gui_input_fit_buttons(t_pad_map *m)
{
  padmask_t xdef[PAD_KEYS], ddef[PAD_KEYS];

  if (m->device >= 0 && m->device < XPAD_MAX_DEVICES)
  {
    gui_input_default_buttons(-1, xdef);
    /* A D-pad on the hat bits (DI_DPAD_*) is a DirectInput mapping: those bits are not an XInput button. */
    if (m->button[PAD_UP] == DI_DPAD_UP || m->button[PAD_DOWN] == DI_DPAD_DOWN || m->button[PAD_LEFT] == DI_DPAD_LEFT || m->button[PAD_RIGHT] == DI_DPAD_RIGHT)
      { memcpy(m->button, xdef, sizeof(xdef)); memset(m->button2, 0, sizeof(m->button2)); }      /* (the second buttons were for the other kind of pad) */
  }
  else if (is_di_device(m->device) && m->device - XPAD_MAX_DEVICES < joy_count)
  {
    gui_input_default_buttons(-1, xdef);
    gui_input_default_buttons(m->device, ddef);
    if (!memcmp(m->button, xdef, sizeof(xdef))) { memcpy(m->button, ddef, sizeof(ddef)); memset(m->button2, 0, sizeof(m->button2)); }
  }
}

/* avoid_device: a device value (typically the other player's, already
   resolved) this call must never return, even if its name is also a match --
   two identical controller models is a common two-player setup, and without
   this both players' by-name search would happily return the very same
   physical device, leaving the other one unpolled and unusable. Pass -1 (or
   any value that is never a DirectInput device, like an XInput slot) when
   there is nothing to avoid. */
int gui_input_resolve_device(int device, const char *joy_name, int avoid_device)
{
  int i, cur;

  if (!is_di_device(device) || !joy_name || !joy_name[0]) return device;

  /* Keeps the index this mapping already has, if it's still a valid name
     match, rather than researching from scratch every refresh -- besides
     being pointless extra work, a fresh search has no way to prefer "the
     one this player already had" over "the one a same-model device
     happens to enumerate first", so this also avoids two same-model
     controllers trading assignments back and forth across refreshes. */
  cur = device - GUI_INPUT_XPAD_COUNT;
  if (device != avoid_device && cur >= 0 && cur < joy_count &&
      lstrcmpiA(joy_info[cur].name, joy_name) == 0)
  {
    return device;
  }

  for (i = 0; i < joy_count; i++)
  {
    int candidate = GUI_INPUT_XPAD_COUNT + i;
    if (candidate != avoid_device && lstrcmpiA(joy_info[i].name, joy_name) == 0) return candidate;
  }

  return device;   /* not currently attached -- keeps reading as disconnected rather than losing the assignment */
}

/* Opens the device and configures it the first time something actually asks
   for its state -- not at enumeration time, since that happens before
   create_main_window() gives this file a window handle to hand
   SetCooperativeLevel(), and there is no reason to open every attached
   joystick if only one of them ends up mapped to a player. */
static int di_ensure_acquired(int idx)
{
  DIPROPRANGE range;
  HRESULT hr;

  if (idx < 0 || idx >= joy_count) return 0;
  if (joy_dev[idx]) return 1;
  if (!di_iface || !g_hwnd) return 0;

  hr = IDirectInput8_CreateDevice(di_iface, &joy_info[idx].guidInstance, &joy_dev[idx], NULL);
  if (FAILED(hr))
  {
    joy_dev[idx] = NULL;
    return 0;
  }

  IDirectInputDevice8_SetDataFormat(joy_dev[idx], &c_dfDIJoystick2);
  /* Background: this app's own "keep controller input working while
     unfocused" option (gui.background_input) already gates every call in
     here on pad_input_allowed(), so the device itself doesn't need to
     refuse input the moment focus moves elsewhere. Non-exclusive: nothing
     here needs to stop other applications (or a second instance) from also
     reading the same joystick. */
  IDirectInputDevice8_SetCooperativeLevel(joy_dev[idx], g_hwnd, DISCL_NONEXCLUSIVE | DISCL_BACKGROUND);

  /* Ranged to XInput's own -32768..32767 so every place downstream that
     folds a stick into a d-pad or scales it by gui.deadzone[] treats both
     backends identically. A device that refuses this (rare) just keeps
     whatever narrower default range it already reports -- deadzone
     thresholds computed for the wider range then end up too small to
     matter for it, not too large, so the worst case is a d-pad that goes
     digital a bit earlier than the slider says, never one that doesn't
     respond at all. */
  ZeroMemory(&range, sizeof(range));
  range.diph.dwSize = sizeof(range);
  range.diph.dwHeaderSize = sizeof(DIPROPHEADER);
  range.diph.dwHow = DIPH_BYOFFSET;
  range.lMin = -32768;
  range.lMax = 32767;

  range.diph.dwObj = DIJOFS_X;
  IDirectInputDevice8_SetProperty(joy_dev[idx], DIPROP_RANGE, &range.diph);
  range.diph.dwObj = DIJOFS_Y;
  IDirectInputDevice8_SetProperty(joy_dev[idx], DIPROP_RANGE, &range.diph);
  /* The right stick's axes get the same range (a missing axis just refuses). */
  range.diph.dwObj = DIJOFS_Z;   IDirectInputDevice8_SetProperty(joy_dev[idx], DIPROP_RANGE, &range.diph);
  range.diph.dwObj = DIJOFS_RX;  IDirectInputDevice8_SetProperty(joy_dev[idx], DIPROP_RANGE, &range.diph);
  range.diph.dwObj = DIJOFS_RY;  IDirectInputDevice8_SetProperty(joy_dev[idx], DIPROP_RANGE, &range.diph);
  range.diph.dwObj = DIJOFS_RZ;  IDirectInputDevice8_SetProperty(joy_dev[idx], DIPROP_RANGE, &range.diph);
  {
    /* Which axes are the right stick: Rx / Ry on Xbox-style pads, Z / Rz on PlayStation-style ones. */
    DIDEVICEOBJECTINSTANCEA oi;
    ZeroMemory(&oi, sizeof(oi));
    oi.dwSize = sizeof(oi);
    if (SUCCEEDED(IDirectInputDevice8_GetObjectInfo(joy_dev[idx], &oi, DIJOFS_RX, DIPH_BYOFFSET)))
    {
      ZeroMemory(&oi, sizeof(oi));
      oi.dwSize = sizeof(oi);
      joy_rs_pair[idx] = SUCCEEDED(IDirectInputDevice8_GetObjectInfo(joy_dev[idx], &oi, DIJOFS_RY, DIPH_BYOFFSET)) ? 0 : -1;
    }
    else joy_rs_pair[idx] = -1;
    if (joy_rs_pair[idx] < 0)
    {
      ZeroMemory(&oi, sizeof(oi));
      oi.dwSize = sizeof(oi);
      if (SUCCEEDED(IDirectInputDevice8_GetObjectInfo(joy_dev[idx], &oi, DIJOFS_Z, DIPH_BYOFFSET)))
      {
        ZeroMemory(&oi, sizeof(oi));
        oi.dwSize = sizeof(oi);
        if (SUCCEEDED(IDirectInputDevice8_GetObjectInfo(joy_dev[idx], &oi, DIJOFS_RZ, DIPH_BYOFFSET))) joy_rs_pair[idx] = 1;
      }
    }
    /* A Sony pad has the analog triggers on Rx / Ry (they rest at the end of their range, not in the middle) and the right
       stick on Z / Rz: taking the triggers for the stick leaves a "pressed" direction that never goes away. A Nintendo pad
       has its right stick on Z / Rz too. */
    if (joy_info[idx].vendor == VENDOR_SONY || joy_info[idx].vendor == VENDOR_NINTENDO)
    {
      ZeroMemory(&oi, sizeof(oi));
      oi.dwSize = sizeof(oi);
      if (SUCCEEDED(IDirectInputDevice8_GetObjectInfo(joy_dev[idx], &oi, DIJOFS_Z, DIPH_BYOFFSET)))
      {
        ZeroMemory(&oi, sizeof(oi));
        oi.dwSize = sizeof(oi);
        if (SUCCEEDED(IDirectInputDevice8_GetObjectInfo(joy_dev[idx], &oi, DIJOFS_RZ, DIPH_BYOFFSET))) joy_rs_pair[idx] = 1;
      }
    }
    joy_rs_base_ok[idx] = 0;
    joy_ax_ok[idx] = 0;
  }

  {
    DIDEVCAPS caps;
    ZeroMemory(&caps, sizeof(caps));
    caps.dwSize = sizeof(caps);
    if (SUCCEEDED(IDirectInputDevice8_GetCapabilities(joy_dev[idx], &caps)))
      gui_log("Controller: \"%s\" opened: %lu buttons, %lu axes, %lu hats, right stick on %s", joy_info[idx].name,
              (unsigned long)caps.dwButtons, (unsigned long)caps.dwAxes, (unsigned long)caps.dwPOVs,
              joy_rs_pair[idx] == 0 ? "Rx / Ry" : joy_rs_pair[idx] == 1 ? "Z / Rz" : "no axes");
  }

  IDirectInputDevice8_Acquire(joy_dev[idx]);
  return 1;
}

static int di_query(int idx, DIJOYSTATE2 *out)
{
  DWORD now = GetTickCount();
  HRESULT hr;

  if (idx < 0 || idx >= joy_count) return 0;
  if (!joy_known[idx] && (int)(now - joy_next_probe[idx]) < 0) return 0;

  if (!di_ensure_acquired(idx))
  {
    joy_known[idx] = 0;
    joy_next_probe[idx] = now + 1000;
    return 0;
  }

  IDirectInputDevice8_Poll(joy_dev[idx]);   /* some devices need this pumped; harmless on the rest */
  hr = IDirectInputDevice8_GetDeviceState(joy_dev[idx], sizeof(DIJOYSTATE2), out);

  if (hr == DIERR_INPUTLOST || hr == DIERR_NOTACQUIRED)
  {
    if (SUCCEEDED(IDirectInputDevice8_Acquire(joy_dev[idx])))
      hr = IDirectInputDevice8_GetDeviceState(joy_dev[idx], sizeof(DIJOYSTATE2), out);
  }

  if (FAILED(hr))
  {
    joy_known[idx] = 0;
    joy_next_probe[idx] = now + 1000;
    return 0;
  }

  joy_known[idx] = 1;
  return 1;
}

/* Every joystick button plus the POV hat, folded into the bits above -- just
   the parts of gamepad_buttons()'s job that don't need a deadzone. Shared by
   the once-per-frame cached poll and the on-demand fresh reads (hotkeys
   during rewind, and the "listening" capture in the config dialog) so the
   two never disagree about what a given raw state means. */
static padmask_t di_raw_buttons(const DIJOYSTATE2 *js)
{
  padmask_t b = 0;
  DWORD pov = js->rgdwPOV[0];
  int i;

  for (i = 0; i < DI_MAX_BUTTONS; i++)
  {
    if (js->rgbButtons[i] & 0x80) b |= DI_BTN(i);
  }

  if (LOWORD(pov) != 0xFFFF)   /* 0xFFFF (all bits of the low word set) = hat centered */
  {
    int deg = (int)(pov / 100);   /* hundredths of a degree, clockwise from north */

    if (deg >= 315 || deg <= 45)  b |= DI_DPAD_UP;
    if (deg >= 45  && deg <= 135) b |= DI_DPAD_RIGHT;
    if (deg >= 135 && deg <= 225) b |= DI_DPAD_DOWN;
    if (deg >= 225 && deg <= 315) b |= DI_DPAD_LEFT;
  }

  return b;
}

/****************************************************************************
 * Setup
 ****************************************************************************/

void gui_input_init(void)
{
  static const char *candidates[] =
  {
    "xinput1_4.dll",     /* Windows 8 and later  */
    "xinput1_3.dll",     /* DirectX SDK redist   */
    "xinput9_1_0.dll",   /* Windows 7 in-box     */
    NULL
  };
  int i;

  for (i = 0; candidates[i]; i++)
  {
    xinput_dll = LoadLibraryExA(candidates[i], NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (xinput_dll) break;
  }

  InitializeCriticalSection(&xp_cs);
  if (xinput_dll)
  {
    xinput_get_state =
      (xinput_get_state_fn)(void *)GetProcAddress(xinput_dll, "XInputGetState");
    xinput_set_state =
      (xinput_set_state_fn)(void *)GetProcAddress(xinput_dll, "XInputSetState");
  }
  if (xinput_get_state)
  {
    xp_quit = 0;
    xp_thread = CreateThread(NULL, 0, xpad_thread_proc, NULL, 0, NULL);
    if (xp_thread) SetThreadPriority(xp_thread, THREAD_PRIORITY_ABOVE_NORMAL);
  }

  /* DirectInput itself is not set up here -- see gui_input_refresh_joysticks(),
     which creates it lazily on first use (the config dialog opening) rather
     than unconditionally on every launch. A player saved on a joystick is the exception: it has to be
     found again for the game to use it. */
  if (gui.pad[0].joy_name[0] || gui.pad[1].joy_name[0] || gui.pad[2].joy_name[0] || gui.pad[3].joy_name[0]) gui_input_refresh_joysticks();
  xpad_prev_mask = xpad_connected_mask();
  xpad_remember_names(xpad_prev_mask);
}

void gui_input_shutdown(void)
{
  int i;

  for (i = 0; i < GUI_INPUT_DI_MAX; i++)
  {
    if (joy_dev[i])
    {
      IDirectInputDevice8_Unacquire(joy_dev[i]);
      IDirectInputDevice8_Release(joy_dev[i]);
      joy_dev[i] = NULL;
    }
  }
  joy_count = 0;

  if (di_iface)
  {
    IDirectInput8_Release(di_iface);
    di_iface = NULL;
  }

  if (!rumble_shutdown()) xinput_dll = NULL;        /* (stuck inside the driver: the library stays loaded, as below) */
  if (xp_thread)
  {
    xp_quit = 1;
    if (WaitForSingleObject(xp_thread, 1000) != WAIT_OBJECT_0) xinput_dll = NULL;     /* stuck inside the driver: the library stays loaded, not pulled from under it */
    CloseHandle(xp_thread);
    xp_thread = NULL;
  }
  if (xinput_dll)
  {
    FreeLibrary(xinput_dll);
    xinput_dll = NULL;
    xinput_get_state = NULL;
    xinput_set_state = NULL;
  }
}

void gui_input_set_focus(int focused)
{
  has_focus = focused;
  if (!focused) gui_combos_release();          /* like keys that are let go when the window loses the focus */
}

/****************************************************************************
 * Polling helpers
 ****************************************************************************/

/* Tracks the last time either Alt or Ctrl was seen held, so a brief
   grace period after release (below) can still suppress game input --
   not just while the modifier is physically down. Both are shortcut
   modifiers used throughout this app's own accelerator table (Ctrl+O,
   Ctrl+R, Ctrl+C, etc., alongside Alt+Enter), so a key that's also
   mapped to a game button shouldn't leak through as gameplay input
   during or immediately around one of those combos. */
static DWORD last_modifier_seen;

/* Controller input (pad keys, gamepads) can optionally keep working while
   another window has focus. Hotkeys and the mouse never do: typing digits
   or clicking elsewhere must not trigger save slots or lightgun shots. */
static int pad_input_allowed(void)
{
  return has_focus || gui.background_input;
}

/* Ctrl and Alt themselves. A pad button assigned to one of these has to work
   while it is held, so the shortcut-modifier suppression below cannot apply. */
static int is_ctrl_alt_key(int vk)
{
  switch (vk)
  {
    case VK_CONTROL: case VK_LCONTROL: case VK_RCONTROL:
    case VK_MENU:    case VK_LMENU:    case VK_RMENU:
      return 1;
    default:
      return 0;
  }
}

static int key_down_any(int vk, int allowed)
{
  if (!vk || !allowed) return 0;

  if (is_ctrl_alt_key(vk)) return (GetAsyncKeyState(vk) & 0x8000) != 0;

  if ((GetAsyncKeyState(VK_MENU) & 0x8000) || (GetAsyncKeyState(VK_CONTROL) & 0x8000))
  {
    last_modifier_seen = GetTickCount();
    return 0;
  }
  if (GetTickCount() - last_modifier_seen < 1000) return 0;

  return (GetAsyncKeyState(vk) & 0x8000) != 0;
}

static int key_down(int vk)      { return key_down_any(vk, has_focus); }            /* hotkeys */
static unsigned svc_logged;                  /* the service keys whose first press of this game is in the log */
void gui_input_service_log_reset(void) { svc_logged = 0; }

static int pad_key_down(int vk)  { return key_down_any(vk, pad_input_allowed()); }  /* controller keys */

/* Asking XInput about an empty controller slot can be slow (older XInput DLLs
   look for hardware each time), so a slot that was empty is only tried again
   about once a second. */
static int   xpad_known[XPAD_MAX_DEVICES];
static DWORD xpad_next_probe[XPAD_MAX_DEVICES];

/* XInputGetState() is a call into the driver and can take from a few to dozens of milliseconds (a pad that was just
   plugged in, a wireless pad waking up, the system busy with the device change). Called from the frame loop that is a
   dropped frame. A thread of its own asks every 2 ms and keeps the answer; the frame loop only copies it. */
static XPAD_STATE xp_snap[XPAD_MAX_DEVICES];

/* Asks the driver about one slot (force: even one that was empty a moment ago) and stores the answer. */
static int xpad_poll_slot(int d, int force)
{
  DWORD now = GetTickCount(), t0, r, took;
  XPAD_STATE st;
  int known, due;

  EnterCriticalSection(&xp_cs);
  known = xpad_known[d];
  due = force || known || (int)(now - xpad_next_probe[d]) >= 0;
  LeaveCriticalSection(&xp_cs);
  if (!due) return 0;

  ZeroMemory(&st, sizeof(st));
  t0 = GetTickCount();
  r = xinput_get_state((DWORD)d, &st);
  took = GetTickCount() - t0;
  if (took >= 8) gui_log("XInput slot %d took %lu ms to answer (%s)", d, (unsigned long)took, r == ERROR_SUCCESS ? "connected" : "empty");   /* for finding a slow frame */

  EnterCriticalSection(&xp_cs);
  if (r == ERROR_SUCCESS)
  {
    xp_snap[d] = st;
    xpad_known[d] = 1;
  }
  else
  {
    xpad_known[d] = 0;
    xpad_next_probe[d] = now + 2000;     /* an empty slot is only tried again about every two seconds */
  }
  LeaveCriticalSection(&xp_cs);
  return r == ERROR_SUCCESS;
}

static DWORD WINAPI xpad_thread_proc(LPVOID arg)
{
  (void)arg;
  while (!xp_quit)
  {
    int i;
    for (i = 0; i < XPAD_MAX_DEVICES; i++) xpad_poll_slot(i, 0);
    Sleep(2);
  }
  return 0;
}

static int xpad_query(int device, XPAD_STATE *st)
{
  int ok;

  if (!xinput_get_state || device < 0 || device >= XPAD_MAX_DEVICES) return 0;
  if (!xp_thread) xpad_poll_slot(device, 0);       /* no thread (it could not be started): ask directly */

  EnterCriticalSection(&xp_cs);
  ok = xpad_known[device];
  if (ok) *st = xp_snap[device];
  LeaveCriticalSection(&xp_cs);
  return ok;
}

/* The name of the pad in this XInput slot ("" when not known): the nth connected slot gets the nth name
   DirectInput listed for an XInput pad (the usual order), which is a best guess when pads were swapped about. */
const char *gui_input_xpad_name(int slot)
{
  int k, rank = 0;

  if (slot < 0 || slot >= XPAD_MAX_DEVICES || !gui_input_xpad_connected(slot)) return "";
  for (k = 0; k < slot; k++) if (gui_input_xpad_connected(k)) rank++;
  return rank < xi_count ? xi_names[rank] : "";
}

/* Whether an XInput pad is plugged into this slot right now (for the Controls window's device list). */
int gui_input_xpad_connected(int slot)
{
  XPAD_STATE st;
  return xpad_query(slot, &st);
}

/* Whether some player is actually mapped to this DirectInput device right
   now. Unlike XInputGetState() -- a stateless, side-effect-free poll that
   was already being called for all four slots regardless of whether
   anything used them -- a DirectInput device has to be opened and
   Acquire()'d before it can be read at all, and holding it open is a real,
   continuous side effect: it contends with any other application (or this
   one's own XInput backend, for a pad whose separate DirectInput-visible
   HID interface didn't get filtered out by is_xinput_device()) also trying
   to read that same physical device. Polling every attached joystick every
   frame regardless of whether anyone chose it was exactly that -- silently
   acquiring hardware nobody asked this app to touch, XInput pads included. */
static int di_wanted(int idx)
{
  int dev = GUI_INPUT_XPAD_COUNT + idx;
  return gui.pad[0].device == dev || gui.pad[1].device == dev || gui.pad[2].device == dev || gui.pad[3].device == dev;
}

static void poll_gamepads(void)
{
  int i;

  for (i = 0; i < XPAD_MAX_DEVICES; i++)
  {
    xpad_connected[i] = 0;
    ZeroMemory(&xpad_state[i], sizeof(XPAD_STATE));
  }
  for (i = 0; i < GUI_INPUT_DI_MAX; i++)
  {
    joy_connected[i] = 0;
    ZeroMemory(&joy_state[i], sizeof(joy_state[i]));
  }

  if (!pad_input_allowed()) return;

  if (xinput_get_state)
  {
    for (i = 0; i < XPAD_MAX_DEVICES; i++)
    {
      if (xpad_query(i, &xpad_state[i])) xpad_connected[i] = 1;
    }
  }

  for (i = 0; i < joy_count; i++)
  {
    if (di_wanted(i) && di_query(i, &joy_state[i])) joy_connected[i] = 1;
  }
}

/* Raw stick position, X and Y each -32768..32767, in XInput's own sign
   convention (Y positive = up) regardless of which backend actually holds
   the device -- DirectInput reports Y the opposite way round (down is
   positive), so the DI branch below flips it on the way out rather than
   leaving every caller to remember which backend it's talking to. Returns
   0, leaving the outputs untouched, for an unmapped or disconnected
   device. */
/* The right stick as four buttons. */
static padmask_t xpad_rs_bits(const XPAD_STATE *st, int dz)
{
  padmask_t b = 0;
  if (st->Gamepad.sThumbRY >  dz) b |= XPAD_RS_UP;
  if (st->Gamepad.sThumbRY < -dz) b |= XPAD_RS_DOWN;
  if (st->Gamepad.sThumbRX < -dz) b |= XPAD_RS_LEFT;
  if (st->Gamepad.sThumbRX >  dz) b |= XPAD_RS_RIGHT;
  return b;
}

/* Same for a DirectInput pad. Triggers can share these axes and rest at one end, so the
   deflection is measured from where the axis rested when first read. */
/* The axes that are not the right stick, as buttons: a trigger that is an axis. Measured from where the axis rested when it was first read
   (a trigger rests at one end of its range, and a pair of them on one axis rests in the middle). */
static padmask_t di_axis_bits(int idx, const DIJOYSTATE2 *st)
{
  LONG v[DI_AX_COUNT];
  padmask_t b = 0;
  int a;

  if (idx < 0 || idx >= GUI_INPUT_DI_MAX) return 0;
  v[0] = st->lZ; v[1] = st->lRx; v[2] = st->lRy; v[3] = st->lRz;
  if (!joy_ax_ok[idx]) { for (a = 0; a < DI_AX_COUNT; a++) joy_ax_base[idx][a] = v[a]; joy_ax_ok[idx] = 1; }
  for (a = 0; a < DI_AX_COUNT; a++)
  {
    LONG d;
    if (joy_rs_pair[idx] == 0 && (a == 1 || a == 2)) continue;       /* the right stick's own axes */
    if (joy_rs_pair[idx] == 1 && (a == 0 || a == 3)) continue;
    d = v[a] - joy_ax_base[idx][a];
    if (d >  DI_AX_THRESHOLD) b |= DI_AX(a, 1);
    if (d < -DI_AX_THRESHOLD) b |= DI_AX(a, 0);
  }
  return b;
}

static padmask_t di_rs_bits(int idx, const DIJOYSTATE2 *st, int dz)
{
  LONG x, y;
  padmask_t b = di_axis_bits(idx, st);

  if (idx < 0 || idx >= GUI_INPUT_DI_MAX || joy_rs_pair[idx] < 0) return b;
  if (joy_rs_pair[idx] == 0) { x = st->lRx; y = st->lRy; }
  else                       { x = st->lZ;  y = st->lRz; }
  if (!joy_rs_base_ok[idx]) { joy_rs_base[idx][0] = x; joy_rs_base[idx][1] = y; joy_rs_base_ok[idx] = 1; }
  x -= joy_rs_base[idx][0];
  y -= joy_rs_base[idx][1];
  if (y >  dz) b |= DI_RS_DOWN;
  if (y < -dz) b |= DI_RS_UP;
  if (x < -dz) b |= DI_RS_LEFT;
  if (x >  dz) b |= DI_RS_RIGHT;
  return b;
}

/* The right stick of a pad, -32768..32767 each way, up and right positive (0 for a pad that is not there or has no right stick). */
static int pad_right_stick(int device, int *x, int *y)
{
  if (device >= 0 && device < XPAD_MAX_DEVICES)
  {
    if (!xpad_connected[device]) return 0;
    *x = xpad_state[device].Gamepad.sThumbRX;
    *y = xpad_state[device].Gamepad.sThumbRY;
    return 1;
  }
  if (is_di_device(device))
  {
    int idx = device - XPAD_MAX_DEVICES;
    LONG ax, ay;

    if (!joy_connected[idx] || joy_rs_pair[idx] < 0 || !joy_rs_base_ok[idx]) return 0;
    if (joy_rs_pair[idx] == 0) { ax = joy_state[idx].lRx; ay = joy_state[idx].lRy; }
    else                       { ax = joy_state[idx].lZ;  ay = joy_state[idx].lRz; }
    *x = (int)(ax - joy_rs_base[idx][0]);
    *y = (int)-(ay - joy_rs_base[idx][1]);            /* (DirectInput has down as positive) */
    return 1;
  }
  return 0;
}

static int pad_stick(int device, int *x, int *y)
{
  if (device >= 0 && device < XPAD_MAX_DEVICES)
  {
    if (!xpad_connected[device]) return 0;
    *x = xpad_state[device].Gamepad.sThumbLX;
    *y = xpad_state[device].Gamepad.sThumbLY;
    return 1;
  }

  if (is_di_device(device))
  {
    int idx = device - XPAD_MAX_DEVICES;
    if (!joy_connected[idx]) return 0;
    *x = joy_state[idx].lX;
    *y = -joy_state[idx].lY;
    return 1;
  }

  return 0;
}

/* Buttons plus the left stick folded into the d-pad bits, and (XInput only)
   the analog triggers folded in as digital past XPAD_TRIGGER_THRESHOLD.
   deadzone_raw is in XInput's own -32768..32767 units, already converted by
   the caller from the 0-100% the person actually sees and adjusts (see
   gui.deadzone[]) -- kept that way here so this function has no notion of
   percentages or which player is asking, just a threshold to compare
   against, the same as the fixed constant this replaced. */
static padmask_t gamepad_buttons(int device, int deadzone_raw)
{
  padmask_t b;
  int x, y;

  if (device >= 0 && device < XPAD_MAX_DEVICES)
  {
    if (!xpad_connected[device]) return 0;

    b = xpad_state[device].Gamepad.wButtons;
    if (xpad_state[device].Gamepad.bLeftTrigger  > XPAD_TRIGGER_THRESHOLD) b |= XPAD_LEFT_TRIGGER;
    if (xpad_state[device].Gamepad.bRightTrigger > XPAD_TRIGGER_THRESHOLD) b |= XPAD_RIGHT_TRIGGER;
    b |= xpad_rs_bits(&xpad_state[device], deadzone_raw);
  }
  else if (is_di_device(device))
  {
    int idx = device - XPAD_MAX_DEVICES;
    if (!joy_connected[idx]) return 0;
    b = di_raw_buttons(&joy_state[idx]);
    b |= di_rs_bits(idx, &joy_state[idx], deadzone_raw);
  }
  else
  {
    return 0;
  }

  if (!(gui.analog_sticks && !gui.four_way && emu_running && !netplay_active() && !fb_core_is_flycast()) && pad_stick(device, &x, &y))       /* (with Analog Sticks on, the stick goes to the game as a stick, not as the D-pad; an Atomiswave game (Flycast) gets it both ways: its games move with the D-pad, and a few want the stick) */
  {
    padmask_t up = is_di_device(device) ? DI_DPAD_UP : XPAD_DPAD_UP;
    padmask_t dn = is_di_device(device) ? DI_DPAD_DOWN : XPAD_DPAD_DOWN;
    padmask_t lf = is_di_device(device) ? DI_DPAD_LEFT : XPAD_DPAD_LEFT;
    padmask_t rt = is_di_device(device) ? DI_DPAD_RIGHT : XPAD_DPAD_RIGHT;

    if (gui.stick_shape <= 0)
    {
      /* Classic: each axis is compared with the deadzone on its own, so the deadzone also sets how soon a second direction (a diagonal) joins. */
      if (y >  deadzone_raw) b |= up;
      if (y < -deadzone_raw) b |= dn;
      if (x < -deadzone_raw) b |= lf;
      if (x >  deadzone_raw) b |= rt;
    }
    else
    {
      /* By angle: the deadzone is only how far the stick has to be pushed (a circle round the middle); which direction it counts as depends on the
         angle. A push is straight when its smaller axis is under a share of its larger one, else a diagonal: 0.70 (35 degrees off an axis) gives
         wide straight zones, 0.41 (22.5 degrees) even eight directions, 0.21 (12 degrees) wide diagonals. */
      static const int share[4] = { 0, 717, 424, 218 };        /* of 1024 */
      long long ax = x < 0 ? -(long long)x : x, ay = y < 0 ? -(long long)y : y, dz = deadzone_raw;

      if (ax * ax + ay * ay > dz * dz)
      {
        int horiz = ay * 1024 <= ax * share[gui.stick_shape < 4 ? gui.stick_shape : 2];
        int vert  = ax * 1024 <= ay * share[gui.stick_shape < 4 ? gui.stick_shape : 2];

        if (!vert) b |= x < 0 ? lf : rt;
        if (!horiz) b |= y < 0 ? dn : up;
      }
    }
  }

  return b;
}

/*
 * Returns the mapping to use for a given emulated device slot.
 *
 * Slots 0 to 3 are the four players, each with a mapping of their own (Players 3
 * and 4 start on the matching XInput pads).
 */
static int np_seen;           /* the players whose first netplay press was logged */
int input_press_logged;     /* 0 after a game is loaded; set when the first press is written to the log */

/* Which controls player `slot` (0-3) uses: the settings of the Controls window's tab for that player. */
/* 4-way stick (Input > 4-Way Stick): a diagonal never reaches the game. When a horizontal and a vertical direction are held
   together, the one that was held first stays and the newer one is ignored until the first is let go (the way 4-way arcade
   sticks and their gates behave); opposite directions held together cancel each other. */
static unsigned four_way_filter(int slot, unsigned m)
{
  static int axis[FB_MAX_PLAYERS];                   /* 1 horizontal, 2 vertical: the axis held on its own last time */
  const unsigned H = (1u << RETRO_DEVICE_ID_JOYPAD_LEFT) | (1u << RETRO_DEVICE_ID_JOYPAD_RIGHT);
  const unsigned V = (1u << RETRO_DEVICE_ID_JOYPAD_UP) | (1u << RETRO_DEVICE_ID_JOYPAD_DOWN);
  unsigned h = m & H, v = m & V;

  if (h == H) { m &= ~H; h = 0; }
  if (v == V) { m &= ~V; v = 0; }
  if (h && v)
  {
    if (axis[slot] == 2) m &= ~H; else m &= ~V;      /* (with no history, horizontal wins) */
  }
  else axis[slot] = h ? 1 : v ? 2 : 0;
  return m;
}

static void resolve_map(int slot, t_pad_map *out)
{
  *out = gui.pad[slot >= 0 && slot < GUI_PLAYERS ? slot : 0];
}

/* Counts frames, for the turbo buttons. */
static unsigned turbo_frames;
static int turbo_master = 1;     /* the gamepad hotkey "Toggle Turbo": 0 = every Turbo button acts as a plain button (for this run) */
int gui_input_toggle_turbo(void) { turbo_master = !turbo_master; return turbo_master; }
/* Whether a Turbo button is held down in this frame: it goes through num / den turns (down, then up) a frame, which is 7.5, 10, 15 and 22.5 presses a second at 60 frames, and Faster 20 with a longer press (see below); in older words: 7.5, 10, 15, 22.5 and 30
   presses a second at 60 frames (gui.turbo_rate 0-4). */
static int turbo_down(unsigned frame)
{
  static const unsigned num[5] = { 1, 1, 1, 3, 1 }, den[5] = { 8, 6, 4, 8, 2 };
  int r = gui.turbo_rate < 0 || gui.turbo_rate > 4 ? 2 : gui.turbo_rate;
  /* Faster: let go for one frame in three (the button is down for two frames, then up for one: 20 presses a second). A press of one single
     frame, as 30 a second would give, is too short for a game that wants a button held for two frames: it saw nothing at all. */
  if (r == 4) return frame % 3 == 2;
  return (frame * num[r]) % den[r] >= den[r] / 2;
}

/* Combo buttons: lines like "Q = A+B" or "Pad:LB = B+C" (gui.combo_text): one key or pad button presses several game buttons
   together. Parsed again whenever the text changes.

   An action can be Held ("Down:H1000" for 1 s, "Down:Hold" until the player lets go of it), and a pause can sit between actions
   ("P500" for half a second): "Pad:Y = Down:H1000+P70+A" holds Down for a second and presses A 70 ms after it went down. The
   actions are laid out on a time line that starts when the trigger is pressed. A combo with no Hold and no pause is the plain
   kind: its buttons are pressed together for as long as the trigger is. */
#define COMBO_TAP_MS 50          /* a pressed action stays down at least this long, even for a quick tap of the trigger */
#define COMBO_AUTO_PAUSE 70      /* between a Held action and the next one, when no pause is given */

typedef struct { unsigned bit; int hold, ms, start; } CSTEP;      /* hold: 0 pressed with the trigger, 1 Held; ms: 0 = until the player lets go; start: ms after the trigger */
typedef struct
{
  int vk; padmask_t padbit;
  int player;                    /* the player (0-5) whose buttons it presses: "P2:Num7 = B2+B3"; no prefix is Player 1 */
  unsigned game;                 /* every button the combo uses */
  int adv, nsteps, end;          /* adv: Hold or pause used; end: when the time line is over (ms) */
  CSTEP st[12];
  unsigned holdbits, forever;    /* the Held buttons; those of them held until the player lets go */
  int toggle;                    /* every action is held until let go: the trigger switches them on and off */
  int was, alive;                /* the trigger was down last time; the time line is running */
  DWORD t0;                      /* when the trigger was pressed */
  unsigned latched, pending, ph; /* held until let go: down now / waiting for their start / the player's own presses last time */
} COMBO;
static COMBO combos[12];
static int n_combos;

/* Lets go of every combo that is being held. */
void gui_combos_release(void)
{
  int k;
  for (k = 0; k < n_combos; k++) { combos[k].latched = combos[k].pending = 0; combos[k].alive = 0; }
}
static char combo_parsed[512];

static void combos_parse(void)
{
  char buf[512], *line, *next;
  static const struct { const char *n; padmask_t m; } pads[] =
  {
    { "A", 0x1000 }, { "B", 0x2000 }, { "X", 0x4000 }, { "Y", 0x8000 }, { "LB", 0x0100 }, { "RB", 0x0200 },
    { "BACK", 0x0020 }, { "START", 0x0010 }, { "LT", XPAD_LEFT_TRIGGER }, { "RT", XPAD_RIGHT_TRIGGER },
    { "UP", 0x0001 }, { "DOWN", 0x0002 }, { "LEFT", 0x0004 }, { "RIGHT", 0x0008 }
  };
  static const struct { const char *n; unsigned m; } gb[] =
  {
    { "B1", INPUT_A }, { "B2", INPUT_B }, { "B3", INPUT_X }, { "B4", INPUT_Y }, { "B5", INPUT_C }, { "B6", INPUT_Z }, { "B7", INPUT_G }, { "B8", INPUT_H },
    { "A", INPUT_A }, { "B", INPUT_B }, { "C", INPUT_C }, { "X", INPUT_X }, { "Y", INPUT_Y }, { "Z", INPUT_Z }, { "D", INPUT_X }, { "E", INPUT_Y }, { "F", INPUT_Z },   /* (the names of older settings) */
    { "G", INPUT_G }, { "H", INPUT_H },
    { "START", INPUT_START }, { "MODE", INPUT_MODE },
    { "UP", INPUT_UP }, { "DOWN", INPUT_DOWN }, { "LEFT", INPUT_LEFT }, { "RIGHT", INPUT_RIGHT }
  };


  lstrcpynA(combo_parsed, gui.combo_text, sizeof(combo_parsed));
  lstrcpynA(buf, gui.combo_text, sizeof(buf));
  n_combos = 0;
  for (line = buf; line && *line && n_combos < 12; line = next)
  {
    char *eq, *t;
    COMBO c;
    int i, ok = 0, pause = -1, prev_start = 0, prev_hold = 0;

    next = strpbrk(line, "\r\n;");
    if (next) { *next++ = '\0'; while (*next == '\r' || *next == '\n' || *next == ';') next++; }
    eq = strchr(line, '=');
    if (!eq) continue;
    *eq++ = '\0';
    ZeroMemory(&c, sizeof(c));
    for (t = line; *t; t++) *t = (char)toupper((unsigned char)*t);
    for (t = eq; *t; t++) *t = (char)toupper((unsigned char)*t);
    while (*line == ' ') line++;
    { char *e = line + strlen(line); while (e > line && e[-1] == ' ') *--e = '\0'; }
    if (line[0] == 'P' && line[1] >= '1' && line[1] <= '6' && line[2] == ':')   /* "P2:": the combo presses that player's buttons */
    {
      c.player = line[1] - '1';
      line += 3;
    }
    if (!strncmp(line, "PAD:", 4))
    {
      for (i = 0; i < 14; i++) if (!strcmp(line + 4, pads[i].n)) { c.padbit = pads[i].m; ok = 1; }
    }
    else if (strlen(line) == 1 && isalnum((unsigned char)line[0])) { c.vk = line[0]; ok = 1; }
    else if (line[0] == 'F' && atoi(line + 1) >= 1 && atoi(line + 1) <= 12) { c.vk = VK_F1 + atoi(line + 1) - 1; ok = 1; }
    else if (!strncmp(line, "NUM", 3) && line[3] >= '0' && line[3] <= '9') { c.vk = VK_NUMPAD0 + (line[3] - '0'); ok = 1; }
    else if (!strcmp(line, "NUM+")) { c.vk = VK_ADD; ok = 1; }
    else if (!strcmp(line, "NUM-")) { c.vk = VK_SUBTRACT; ok = 1; }
    else if (!strcmp(line, "NUM*")) { c.vk = VK_MULTIPLY; ok = 1; }
    else if (!strcmp(line, "NUM/")) { c.vk = VK_DIVIDE; ok = 1; }
    else if (!strcmp(line, "NUM.")) { c.vk = VK_DECIMAL; ok = 1; }
    else if (!strcmp(line, "SPACE")) { c.vk = VK_SPACE; ok = 1; }
    else if (!strcmp(line, "UP")) { c.vk = VK_UP; ok = 1; }
    else if (!strcmp(line, "DOWN")) { c.vk = VK_DOWN; ok = 1; }
    else if (!strcmp(line, "LEFT")) { c.vk = VK_LEFT; ok = 1; }
    else if (!strcmp(line, "RIGHT")) { c.vk = VK_RIGHT; ok = 1; }
    if (!ok) continue;

    for (t = strtok(eq, "+ "); t; t = strtok(NULL, "+ "))
    {
      char *colon;
      int held = 0, ms = 0, first = (c.nsteps == 0);

      if (t[0] == 'P' && t[1] >= '0' && t[1] <= '9')                 /* "P500": a pause of half a second before the next action */
      {
        pause = atoi(t + 1);
        if (pause > 60000) pause = 60000;
        c.adv = 1;
        continue;
      }
      colon = strchr(t, ':');                                        /* "DOWN:H1000" / "DOWN:HOLD" */
      if (colon)
      {
        *colon = '\0';
        if (colon[1] == 'H')
        {
          held = 1;
          if (colon[2] >= '0' && colon[2] <= '9') ms = atoi(colon + 2);
          if (ms > 60000) ms = 60000;
        }
      }
      for (i = 0; i < (int)(sizeof(gb) / sizeof(gb[0])); i++)
        if (!strcmp(t, gb[i].n) && c.nsteps < 12 && !(c.game & gb[i].m))
        {
          CSTEP *s = &c.st[c.nsteps++];
          s->bit = gb[i].m;
          s->hold = held;
          s->ms = ms;
          s->start = first ? 0 : prev_start + (pause >= 0 ? pause : (prev_hold ? COMBO_AUTO_PAUSE : 0));
          if (!first && pause < 0 && prev_hold) c.adv = 1;
          prev_start = s->start;
          prev_hold = held;
          pause = -1;
          c.game |= gb[i].m;
          if (held) { c.adv = 1; c.holdbits |= gb[i].m; if (!ms) c.forever |= gb[i].m; }
        }
    }
    if (!c.game) continue;
    for (i = 0; i < c.nsteps; i++)
    {
      int e = c.st[i].hold ? (c.st[i].ms ? c.st[i].start + c.st[i].ms : c.st[i].start) : c.st[i].start + COMBO_TAP_MS;
      if (e > c.end) c.end = e;
    }
    c.toggle = (c.holdbits && c.forever == c.game);               /* nothing but "until let go": the trigger is a switch */
    combos[n_combos++] = c;
  }
}

/* Collects one pad's state into a set of INPUT_* bits. */
static int gamepad_button_held_now(int device, padmask_t mask, int deadzone_raw_val);
static int padhk_gate(void);

static uint16 read_pad(int slot)
{
  t_pad_map map;
  padmask_t buttons;
  uint16 pad = 0;

  resolve_map(slot, &map);
  buttons = gamepad_buttons(map.device, deadzone_raw(slot));

  #define PRESSED(idx) \
    (pad_key_down(map.key[idx]) || pad_key_down(map.key2[idx]) || (map.button[idx] && (buttons & map.button[idx])) || (map.button2[idx] && (buttons & map.button2[idx])))

  if (PRESSED(PAD_A))     pad |= INPUT_A;
  if (PRESSED(PAD_B))     pad |= INPUT_B;
  if (PRESSED(PAD_C))     pad |= INPUT_C;
  if (PRESSED(PAD_START)) pad |= INPUT_START;
  if (PRESSED(PAD_X))     pad |= INPUT_X;
  if (PRESSED(PAD_Y))     pad |= INPUT_Y;
  if (PRESSED(PAD_Z))     pad |= INPUT_Z;
  if (PRESSED(PAD_MODE))  pad |= INPUT_MODE;
  if (PRESSED(PAD_G))     pad |= INPUT_G;
  if (PRESSED(PAD_H))     pad |= INPUT_H;

  /* Turbo buttons fire on and off while they are held: 7.5 to 30 times a second (Controls > Turbo Rate). */
  if (map.turbo && turbo_master && turbo_down(turbo_frames))
  {
    if (map.turbo & (1u << PAD_A)) pad &= ~INPUT_A;
    if (map.turbo & (1u << PAD_B)) pad &= ~INPUT_B;
    if (map.turbo & (1u << PAD_C)) pad &= ~INPUT_C;
    if (map.turbo & (1u << PAD_X)) pad &= ~INPUT_X;
    if (map.turbo & (1u << PAD_Y)) pad &= ~INPUT_Y;
    if (map.turbo & (1u << PAD_Z)) pad &= ~INPUT_Z;
    if (map.turbo & (1u << PAD_G)) pad &= ~INPUT_G;
    if (map.turbo & (1u << PAD_H)) pad &= ~INPUT_H;
  }

  /* Both of two opposite directions go to the game: what a game does with them is FinalBurn Neo's SOCD setting (Settings > Input), which the core applies. */
  if (PRESSED(PAD_UP))    pad |= INPUT_UP;
  if (PRESSED(PAD_DOWN))  pad |= INPUT_DOWN;
  if (PRESSED(PAD_LEFT))  pad |= INPUT_LEFT;
  if (PRESSED(PAD_RIGHT)) pad |= INPUT_RIGHT;

  #undef PRESSED

  {                                                            /* every player's own combos ("P2:" in front of the trigger; none is Player 1) */
    int k;
    uint16 own;

    if (strcmp(combo_parsed, gui.combo_text)) combos_parse();
    own = pad;                                                 /* what the player presses himself, before the combos add theirs */

    for (k = 0; k < n_combos; k++)
    {
      COMBO *c = &combos[k];
      int down;

      if (c->player != slot) continue;
      down =(c->vk && pad_key_down(c->vk)) ||
                 (c->padbit && map.device >= 0 && map.device < XPAD_MAX_DEVICES && (buttons & c->padbit));   /* the PAD: names are XInput buttons: no meaning on a DirectInput device */

      if (!c->adv)                                                  /* the plain kind: the buttons go down with the trigger */
      {
        if (down) pad |= (uint16)c->game;
        continue;
      }
      else
      {
        DWORD now = GetTickCount();
        unsigned mine = own & c->holdbits;
        int e, i;

        if (down && !c->was)                                        /* the trigger was pressed: the time line starts over */
        {
          if (c->toggle) c->latched = c->latched ? 0 : c->game;     /* a switch: held, or let go again */
          else { c->t0 = now; c->alive = 1; c->pending = c->forever; }
        }
        c->was = down;
        if (c->latched & mine & ~c->ph) c->latched &= ~(mine & ~c->ph);   /* the player presses a held button himself: it is let go (the press goes through) */
        c->ph = mine;

        if (c->alive)
        {
          e = (int)(now - c->t0);
          for (i = 0; i < c->nsteps; i++)
          {
            const CSTEP *s = &c->st[i];
            if (e < s->start) continue;
            if (s->hold && !s->ms) { if (c->pending & s->bit) { c->latched |= s->bit; c->pending &= ~s->bit; } }
            else if (s->hold) { if (e < s->start + s->ms) pad |= (uint16)s->bit; }
            else if (down || e < s->start + COMBO_TAP_MS) pad |= (uint16)s->bit;
          }
          if (!down && e >= c->end) c->alive = 0;
        }
        pad |= (uint16)c->latched;
      }
    }
  }

  return pad;
}

/* ---- the light gun: the mouse pointer over the picture is where the gun points ---- */

/* The pointer is over the program's window (not another window in front of it) or its Direct3D 11 picture. */
static int pointer_in_game_window(POINT *out)
{
  POINT pt;
  HWND w;
  char cls[32] = "";

  if (!GetCursorPos(&pt)) return 0;
  w = WindowFromPoint(pt);
  if (w != g_hwnd)
  {
    if (w) GetClassNameA(w, cls, sizeof(cls));
    if (lstrcmpA(cls, "FBNEXD3D11Surface") != 0 && lstrcmpA(cls, "FBNEXD3D12Surface") != 0) return 0;
  }
  if (!ScreenToClient(g_hwnd, &pt)) return 0;
  *out = pt;
  return 1;
}

/* In a netplay session the PC's own players are the global ports n and n+2 (two PCs: n is 0 for the host, 1 for the guest) or just n (more PCs): the kind of device
   a local player has is the one of that port, so what this PC reads with the pointer matches what the core of the other PC expects. */
static int local_port(int k)
{
  int n = netplay_node(), nodes = netplay_node_count();

  return k == 0 ? n : (nodes == 2 ? n + 2 : 4);          /* (four: no port, as a PC of a session of more than two PCs has one player) */
}

static int local_kind(int k)
{
  return fb_device(netplay_active() ? local_port(k) : k);
}

/* ---- two mice: each player has a mouse of their own, read with Raw Input ---- */

static int two_mice;
static HANDLE rm_dev[2];                 /* the mouse found for each player (0: none yet) */
static volatile LONG rm_dx[2], rm_dy[2]; /* movement since the last frame, in mouse counts */
static volatile LONG rm_btn[2];          /* the buttons held: 1 left, 2 right, 4 middle */
static int rm_aim_x[2], rm_aim_y[2];     /* the aim of a light gun, integrated from the movement (-0x7FFF..0x7FFF) */

int gui_input_two_mice_active(void)
{
  return two_mice;
}

void gui_input_two_mice(int on)
{
  RAWINPUTDEVICE rid;

  if (on == two_mice) return;
  rid.usUsagePage = 1;
  rid.usUsage = 2;
  rid.dwFlags = on ? RIDEV_INPUTSINK : RIDEV_REMOVE;
  rid.hwndTarget = on ? g_hwnd : NULL;
  if (!RegisterRawInputDevices(&rid, 1, sizeof(rid))) { gui_notify("Two mice: Windows would not give the program the mice"); return; }
  two_mice = on;
  memset(rm_dev, 0, sizeof(rm_dev));
  rm_dx[0] = rm_dx[1] = rm_dy[0] = rm_dy[1] = 0;
  rm_btn[0] = rm_btn[1] = 0;
  rm_aim_x[0] = rm_aim_y[0] = rm_aim_x[1] = rm_aim_y[1] = 0;
  if (on) gui_notify("Two mice: move the mouse for Player 1, then the mouse for Player 2");
  else gui_notify("Two mice off");
}

void gui_input_raw_mouse(LPARAM lp)
{
  BYTE buf[128];
  UINT size = sizeof(buf);
  RAWINPUT *ri = (RAWINPUT *)buf;
  int k;

  if (!two_mice) return;
  if (GetRawInputData((HRAWINPUT)lp, RID_INPUT, buf, &size, sizeof(RAWINPUTHEADER)) == (UINT)-1) return;
  if (ri->header.dwType != RIM_TYPEMOUSE || !ri->header.hDevice) return;
  if (ri->data.mouse.usFlags & MOUSE_MOVE_ABSOLUTE) return;               /* (a tablet or a remote desktop: not a mouse that moves by counts) */
  if (!ri->data.mouse.lLastX && !ri->data.mouse.lLastY && !ri->data.mouse.usButtonFlags) return;

  if (rm_dev[0] == ri->header.hDevice) k = 0;
  else if (rm_dev[1] == ri->header.hDevice) k = 1;
  else if (!rm_dev[0]) { rm_dev[0] = ri->header.hDevice; k = 0; gui_notify("Player 1 has this mouse; now move the one for Player 2"); }
  else if (!rm_dev[1]) { rm_dev[1] = ri->header.hDevice; k = 1; gui_notify("Player 2 has this mouse"); }
  else return;                                                                    /* a third mouse: ignored */

  if (!emu_running || !has_focus) return;
  rm_dx[k] += ri->data.mouse.lLastX;
  rm_dy[k] += ri->data.mouse.lLastY;
  {
    USHORT f = ri->data.mouse.usButtonFlags;

    if (f & RI_MOUSE_LEFT_BUTTON_DOWN)   rm_btn[k] |= 1;
    if (f & RI_MOUSE_LEFT_BUTTON_UP)     rm_btn[k] &= ~1;
    if (f & RI_MOUSE_RIGHT_BUTTON_DOWN)  rm_btn[k] |= 2;
    if (f & RI_MOUSE_RIGHT_BUTTON_UP)    rm_btn[k] &= ~2;
    if (f & RI_MOUSE_MIDDLE_BUTTON_DOWN) rm_btn[k] |= 4;
    if (f & RI_MOUSE_MIDDLE_BUTTON_UP)   rm_btn[k] &= ~4;
  }
}

/* Each player with a gun or a mouse takes the movement and the buttons of their own mouse. A gun's aim is the movement added up
   (the picture's width is as many counts as it is pixels on the screen, so the aim follows the hand about as the pointer would) and
   a shot with the aim pushed to the edge of the picture is a shot off the screen (a reload). */
static void two_mice_read(void)
{
  int k;
  RECT dest;
  int sw = 0, sh = 0;

  if (!two_mice) return;
  video_get_output_rect(&dest, &sw, &sh);
  for (k = 0; k < 2; k++)
  {
    int dx = (int)rm_dx[k], dy = (int)rm_dy[k], kind = fb_device(k), rot = gui_rotation_now(), ddx, ddy;
    unsigned btn = (unsigned)rm_btn[k];

    rm_dx[k] = rm_dy[k] = 0;
    if (kind == FB_DEV_PAD || !emu_running || !has_focus || netplay_active()) continue;
    if (kind == FB_DEV_MOUSE)
    {
      static const int pct[7] = { 25, 50, 75, 100, 150, 200, 300 };
      int p = pct[gui.mouse_sens >= 0 && gui.mouse_sens < 7 ? gui.mouse_sens : 3];
      fb_mouse_t *m = k ? &fb_mouse2 : &fb_mouse;

      m->dx = dx * p / 100;
      m->dy = dy * p / 100;
      m->btn = btn;
      continue;
    }
    switch (rot)                                   /* (the picture was turned clockwise: the movement is turned back) */
    {
      case 1:  ddx = dy;  ddy = -dx; break;
      case 2:  ddx = -dx; ddy = -dy; break;
      case 3:  ddx = -dy; ddy = dx;  break;
      default: ddx = dx;  ddy = dy;  break;
    }
    {
      int w = dest.right - dest.left, h = dest.bottom - dest.top;
      fb_gun_t *g = k ? &fb_gun2 : &fb_gun;

      if (w < 1) w = 1;
      if (h < 1) h = 1;
      if ((rot & 1) != 0) { int t = w; w = h; h = t; }
      rm_aim_x[k] += (int)((long long)ddx * 65534 / w);
      rm_aim_y[k] += (int)((long long)ddy * 65534 / h);
      if (rm_aim_x[k] < -0x7FFF) rm_aim_x[k] = -0x7FFF; else if (rm_aim_x[k] > 0x7FFF) rm_aim_x[k] = 0x7FFF;
      if (rm_aim_y[k] < -0x7FFF) rm_aim_y[k] = -0x7FFF; else if (rm_aim_y[k] > 0x7FFF) rm_aim_y[k] = 0x7FFF;
      g->x = rm_aim_x[k];
      g->y = rm_aim_y[k];
      g->offscreen = (g->x == -0x7FFF || g->x == 0x7FFF || g->y == -0x7FFF || g->y == 0x7FFF) ? 1 : 0;
      g->btn = btn;
    }
  }
}

/* 1 while a game runs with a light gun plugged in. */
int gui_input_gun_active(void)
{
  return emu_running && local_kind(0) == FB_DEV_GUN;
}

static int cursor_over_picture(void)
{
  POINT pt;
  RECT dest;

  if (!pointer_in_game_window(&pt)) return 0;
  video_get_output_rect(&dest, NULL, NULL);
  return PtInRect(&dest, pt) ? 1 : 0;
}

/* 1 = show a crosshair over the picture with a light gun, 0 = the normal pointer. */
int gui_input_gun_cursor(void)
{
  if (emu_running && two_mice && (fb_device(0) != FB_DEV_PAD || fb_device(1) != FB_DEV_PAD) && has_focus && cursor_over_picture()) return 2;      /* two mice: the pointer is not the aim */
  if (emu_running && local_kind(0) == FB_DEV_MOUSE && has_focus && gui_mouse_held() && cursor_over_picture()) return 2;      /* a mouse / trackball: no pointer */
  if (!gui_input_gun_active() || !has_focus || !cursor_over_picture()) return 0;
  return gui.gun_pointer == 2 ? 2 : (config.gun_cursor[0] || fb_aw_gun_run()) ? 1 : 0;          /* (2: no pointer over the picture; the crosshair too for an Atomiswave gun game, this run only) */
}

/* 1 while the mouse is used as a pointing device for the game (a light gun or a mouse / trackball): Confine Mouse applies. */
int gui_input_pointer_device(void)
{
  return emu_running && (local_kind(0) != FB_DEV_PAD || (two_mice && fb_device(1) != FB_DEV_PAD));
}

/* Reads the pointer into fb_gun: where on the game's own picture it is (turned back through Video > Rotation, and the aim offset of Settings > Input), whether it is off the picture, and the mouse buttons. */
/* One stick axis for libretro (down and right positive): outside the deadzone, stretched back over the full range. */
static int stick_axis(int v, int dz)
{
  int a = v < 0 ? -v : v, r;

  if (a <= dz) return 0;
  r = (int)(((long long)(a - dz) * 32767) / (32767 - dz > 0 ? 32767 - dz : 1));
  if (r > 32767) r = 32767;
  return v < 0 ? -r : r;
}

/* The sticks and triggers of each player's pad (the keyboard has none: a game that wants an analog value gets the digital one from the core). */
static void analog_read(void)
{
  int slot;

  for (slot = 0; slot < FB_MAX_PLAYERS; slot++)
  {
    t_pad_map map;
    int x = 0, y = 0, dz = deadzone_raw(slot);
    fb_analog_t *a = &fb_analog[slot];

    memset(a, 0, sizeof(*a));
    if (!gui.analog_sticks) continue;
    resolve_map(slot, &map);
    if (map.device < 0) continue;
    if (!gui.four_way && pad_stick(map.device, &x, &y)) { a->lx = stick_axis(x, dz); a->ly = -stick_axis(y, dz); }      /* (4-way: the left stick is a D-pad, so it can be held to four directions) */
    if (pad_right_stick(map.device, &x, &y)) { a->rx = stick_axis(x, dz); a->ry = -stick_axis(y, dz); }
    if (map.device < XPAD_MAX_DEVICES && xpad_connected[map.device])
    {
      a->lt = xpad_state[map.device].Gamepad.bLeftTrigger  * 32767 / 255;
      a->rt = xpad_state[map.device].Gamepad.bRightTrigger * 32767 / 255;
    }
  }
}

/* A mouse or trackball: how far the pointer moved over the game since the last frame. The pointer is hidden and put back in the middle of the picture's room each frame, so it never runs out of room. */
static void mouse_read(void)
{
  static int primed;
  POINT c, now;
  RECT area;
  static const int pct[7] = { 25, 50, 75, 100, 150, 200, 300 };
  int p = pct[gui.mouse_sens >= 0 && gui.mouse_sens < 7 ? gui.mouse_sens : 3];

  memset(&fb_mouse, 0, sizeof(fb_mouse));
  if (!emu_running || local_kind(0) != FB_DEV_MOUSE || !has_focus || !gui_mouse_held()) { primed = 0; return; }      /* (not while a menu is open, or after Alt+Enter, until the picture is clicked) */
  video_get_area_rect(&area);
  c.x = (area.left + area.right) / 2;
  c.y = (area.top + area.bottom) / 2;
  ClientToScreen(g_hwnd, &c);
  if (!GetCursorPos(&now)) return;
  if (primed)
  {
    fb_mouse.dx = (now.x - c.x) * p / 100;
    fb_mouse.dy = (now.y - c.y) * p / 100;
  }
  primed = 1;
  SetCursorPos(c.x, c.y);
  if (GetAsyncKeyState(VK_LBUTTON) & 0x8000) fb_mouse.btn |= 1;
  if (GetAsyncKeyState(VK_RBUTTON) & 0x8000) fb_mouse.btn |= 2;
  if (GetAsyncKeyState(VK_MBUTTON) & 0x8000) fb_mouse.btn |= 4;
}

/* Player 2's gun or mouse: there is one mouse pointer, so the second one is steered with the right stick of Player 2's gamepad.
   Gun: the stick moves the aim over the picture (it stays where it is when the stick is let go); holding L aims off the picture, so a
   shot there is a reload. Mouse: the stick's push is the ball's movement. B and A (the first two fire keys) are the buttons. Called after fb_pad is filled. */
static void player2_read(void)
{
  static int gx, gy, was_gun;
  int x = 0, y = 0, sx = 0, sy = 0;
  t_pad_map map;

  memset(&fb_mouse2, 0, sizeof(fb_mouse2));
  if (!emu_running || netplay_active() || fb_device(1) == FB_DEV_PAD) { memset(&fb_gun2, 0, sizeof(fb_gun2)); fb_gun2.offscreen = 1; fb_gun2.x = fb_gun2.y = -0x8000; was_gun = 0; return; }
  resolve_map(1, &map);
  if (map.device >= 0 && pad_right_stick(map.device, &x, &y)) { sx = stick_axis(x, deadzone_raw(1)); sy = -stick_axis(y, deadzone_raw(1)); }

  if (fb_device(1) == FB_DEV_MOUSE)
  {
    static const int pct[7] = { 25, 50, 75, 100, 150, 200, 300 };
    int p = pct[gui.mouse_sens >= 0 && gui.mouse_sens < 7 ? gui.mouse_sens : 3];

    fb_mouse2.dx = sx * 14 / 32767 * p / 100;        /* (up to about 14 pixels a frame at full push) */
    fb_mouse2.dy = sy * 14 / 32767 * p / 100;
    return;
  }

  if (!was_gun) { gx = gy = 0; was_gun = 1; }          /* (the aim starts in the middle of the picture) */
  gx += sx * 1200 / 32767;                             /* (a full push crosses the picture in about a second) */
  gy += sy * 1200 / 32767;
  if (gx < -0x7FFF) gx = -0x7FFF; else if (gx > 0x7FFF) gx = 0x7FFF;
  if (gy < -0x7FFF) gy = -0x7FFF; else if (gy > 0x7FFF) gy = 0x7FFF;
  fb_gun2.x = gx;
  fb_gun2.y = gy;
  fb_gun2.offscreen = (fb_pad[1] & (1u << RETRO_DEVICE_ID_JOYPAD_L)) ? 1 : 0;
  fb_gun2.btn = 0;
}

static void gun_read(void)
{
  POINT pt;
  RECT dest, area;
  int sw = 0, sh = 0, in_pic, in_area;

  memset(&fb_gun, 0, sizeof(fb_gun));
  fb_gun.offscreen = 1;
  fb_gun.x = fb_gun.y = -0x8000;
  if (!gui_input_gun_active() || !has_focus || !pointer_in_game_window(&pt)) return;

  video_get_output_rect(&dest, &sw, &sh);
  video_get_area_rect(&area);
  in_pic = PtInRect(&dest, pt) ? 1 : 0;
  in_area = in_pic || PtInRect(&area, pt);       /* (the bars and the frame round the picture count: a shot there is a shot off the screen) */
  if (!in_area) return;

  if (in_pic && dest.right > dest.left && dest.bottom > dest.top)
  {
    double u = (double)(pt.x - dest.left) / (double)(dest.right - dest.left);
    double v = (double)(pt.y - dest.top) / (double)(dest.bottom - dest.top);
    double su, sv;
    int x, y;

    switch (gui_rotation_now())                    /* the picture was turned clockwise: the point is turned back */
    {
      case 1:  su = v;       sv = 1.0 - u; break;
      case 2:  su = 1.0 - u; sv = 1.0 - v; break;
      case 3:  su = 1.0 - v; sv = u;       break;
      default: su = u;       sv = v;       break;
    }
    if (sw > 0) su += (double)((gui.gun_ox - 3) * 4) / (double)sw;       /* aim offset, in pixels of the picture */
    if (sh > 0) sv += (double)((gui.gun_oy - 3) * 4) / (double)sh;
    if (su < 0.0) su = 0.0; else if (su > 1.0) su = 1.0;
    if (sv < 0.0) sv = 0.0; else if (sv > 1.0) sv = 1.0;
    x = (int)(su * 65534.0) - 0x7FFF;
    y = (int)(sv * 65534.0) - 0x7FFF;
    fb_gun.x = x; fb_gun.y = y;
    fb_gun.offscreen = 0;
  }
  if (GetAsyncKeyState(VK_LBUTTON) & 0x8000) fb_gun.btn |= 1;
  if (GetAsyncKeyState(VK_RBUTTON) & 0x8000) fb_gun.btn |= 2;
  if (GetAsyncKeyState(VK_MBUTTON) & 0x8000) fb_gun.btn |= 4;
}

/****************************************************************************
 * Per-frame update, called by the core
 ****************************************************************************/

/* What travels with a PC's pads in a session: its gun and mouse (read for its first player) and the sticks and triggers of its two players. */
static void put16(unsigned char *p, int v)
{
  if (v > 32767) v = 32767; else if (v < -32768) v = -32768;
  p[0] = (unsigned char)(v & 0xFF);
  p[1] = (unsigned char)((v >> 8) & 0xFF);
}

static int get16(const unsigned char *p)
{
  return (short)(p[0] | (p[1] << 8));
}

/* net_pack() writes 11 + 2 x 12 bytes and the service buttons go in the last one: the extras must have room for them. */
typedef char np_xtra_has_room[(NP_XTRA >= 11 + 12 * 2 + 1) ? 1 : -1];

static void net_pack(unsigned char *x)
{
  int k;

  memset(x, 0, NP_XTRA);
  put16(x + 0, fb_gun.x); put16(x + 2, fb_gun.y);
  x[4] = (unsigned char)(fb_gun.offscreen ? 1 : 0);
  x[5] = (unsigned char)fb_gun.btn;
  put16(x + 6, fb_mouse.dx); put16(x + 8, fb_mouse.dy);
  x[10] = (unsigned char)fb_mouse.btn;
  for (k = 0; k < 2; k++)
  {
    unsigned char *a = x + 11 + 12 * k;
    put16(a, fb_analog[k].lx); put16(a + 2, fb_analog[k].ly); put16(a + 4, fb_analog[k].rx);
    put16(a + 6, fb_analog[k].ry); put16(a + 8, fb_analog[k].lt); put16(a + 10, fb_analog[k].rt);
  }
}

/* The extras of PC n go to the ports that are its own: the gun and the mouse to port 0 or 1 (the core has them there only), the sticks to port n
   and, with two PCs, n + 2 for its second player. */
static void net_unpack(unsigned char x[4][NP_XTRA], int nodes)
{
  int n, k;

  memset(&fb_gun, 0, sizeof(fb_gun)); fb_gun.offscreen = 1; fb_gun.x = fb_gun.y = -0x8000;
  memset(&fb_gun2, 0, sizeof(fb_gun2)); fb_gun2.offscreen = 1; fb_gun2.x = fb_gun2.y = -0x8000;
  memset(&fb_mouse, 0, sizeof(fb_mouse));
  memset(&fb_mouse2, 0, sizeof(fb_mouse2));
  memset(fb_analog, 0, sizeof(fb_analog));
  for (n = 0; n < nodes && n < 4; n++)
  {
    const unsigned char *e = x[n];

    if (n < 2)
    {
      fb_gun_t *g = n ? &fb_gun2 : &fb_gun;
      fb_mouse_t *m = n ? &fb_mouse2 : &fb_mouse;

      g->x = get16(e + 0); g->y = get16(e + 2);
      g->offscreen = e[4];
      g->btn = e[5];
      m->dx = get16(e + 6); m->dy = get16(e + 8);
      m->btn = e[10];
    }
    for (k = 0; k < (nodes == 2 ? 2 : 1); k++)
    {
      const unsigned char *a = e + 11 + 12 * k;
      fb_analog_t *o = &fb_analog[n + 2 * k];

      o->lx = get16(a); o->ly = get16(a + 2); o->rx = get16(a + 4);
      o->ry = get16(a + 6); o->lt = get16(a + 8); o->rt = get16(a + 10);
    }
  }
}

int win32_input_update(void)
{
  int slot;

  turbo_frames++;
  poll_gamepads();
  gun_read();
  mouse_read();
  analog_read();
  if (netplay_active())          /* (the second gun / mouse of this PC and the two-mice mode are not used in a session: the PC's first player has the pointer) */
  {
    memset(&fb_gun2, 0, sizeof(fb_gun2)); fb_gun2.offscreen = 1; fb_gun2.x = fb_gun2.y = -0x8000;
    memset(&fb_mouse2, 0, sizeof(fb_mouse2));
  }

  for (slot = 0; slot < FB_MAX_PLAYERS; slot++)
  {
    fb_pad[slot] = to_libretro(read_pad(slot));
    if (gui.four_way) fb_pad[slot] = four_way_filter(slot, fb_pad[slot]);
  }
  player2_read();
  two_mice_read();

  unsigned svc_now = 0;                  /* the service buttons held: they are kept apart from the players' own buttons */

  /* The cabinet's service and test buttons: FinalBurn Neo has them on Player 1's R3, L3, L2 and R2 (the last two are also the seventh and eighth
     fire buttons; Button 7 and 8 of a player are not service buttons). */
  {
    static const unsigned bits[4] = { 1u << RETRO_DEVICE_ID_JOYPAD_R3, 1u << RETRO_DEVICE_ID_JOYPAD_L3, 1u << RETRO_DEVICE_ID_JOYPAD_L2, 1u << RETRO_DEVICE_ID_JOYPAD_R2 };
    int k;

    for (k = 0; k < 4; k++)
      if (gui.svc_key[k] && pad_key_down(gui.svc_key[k])) svc_now |= bits[k];

    {                                   /* the log says the first press of each service key and whether the game has that button (a key does something only in a game that uses it) */
      static const char *const svc_name[4] = { "R3", "L3", "L2", "R2" };
      static const unsigned svc_id[4] = { RETRO_DEVICE_ID_JOYPAD_R3, RETRO_DEVICE_ID_JOYPAD_L3, RETRO_DEVICE_ID_JOYPAD_L2, RETRO_DEVICE_ID_JOYPAD_R2 };

      for (k = 0; k < 4; k++)
        if ((svc_now & bits[k]) && !(svc_logged & bits[k]))
        {
          const char *nm = fb_button_name(0, svc_id[k]);

          svc_logged |= bits[k];
          gui_log("Input: service key %d (%s) pressed: %s", k + 1, svc_name[k], nm && nm[0] ? nm : "the game does not use this button");
        }
    }

    {                                   /* the same on Player 1's gamepad */
      t_pad_map m0;

      resolve_map(0, &m0);
      if (m0.device >= 0)
      {
        padmask_t held = gamepad_buttons(m0.device, deadzone_raw(0));
        int di = is_di_device(m0.device) ? 1 : 0;

        for (k = 0; k < 4; k++)
          if (gui.svc_pad[di][k] && (held & gui.svc_pad[di][k])) svc_now |= bits[k];
      }
    }
  }

  /* Netplay: swap in the agreed inputs for this frame (no-op otherwise). */
  if (netplay_active())
  {
    unsigned short np[4];
    int q;

    unsigned svc_local = (svc_now >> RETRO_DEVICE_ID_JOYPAD_L2) & 0xF;      /* the service buttons (L2 R2 L3 R3) belong to the machine, not to this PC's player: they travel apart */

    np[0] = (unsigned short)fb_pad[0];                                        /* this PC's players: the two local players (Player 1 and 2 controls) */
    np[1] = (unsigned short)fb_pad[1];
    np[2] = np[3] = 0;
    {
      unsigned char xl[NP_XTRA], xo[4][NP_XTRA];

      net_pack(xl);                                 /* the PC's pointer (gun or mouse) and its two players' sticks */
      xl[NP_XTRA - 1] = (unsigned char)svc_local;
      netplay_apply_input(np, xl, xo);
      net_unpack(xo, netplay_node_count());
      for (q = 0; q < netplay_node_count() && q < 4; q++) np[0] |= (unsigned short)((xo[q][NP_XTRA - 1] & 0xFu) << RETRO_DEVICE_ID_JOYPAD_L2);      /* a service button pressed on any PC reaches Player 1's port, where the core has them */
    }
    for (q = 0; q < 4; q++) fb_pad[q] = np[q];
    for (q = 4; q < FB_MAX_PLAYERS; q++) fb_pad[q] = 0;       /* (a netplay game has four players) */
    {                                                         /* for the log: which players' first presses reached this PC */
      for (q = 0; q < 4; q++)
        if (np[q] && !(np_seen & (1 << q))) { np_seen |= 1 << q; gui_log("Netplay: the first input of Player %d arrived (%04X)", q + 1, np[q]); }
    }
  }
  else np_seen = 0;
  if (!netplay_active()) fb_pad[0] |= svc_now;

  if (!input_press_logged && (fb_pad[0] || fb_pad[1]))      /* for the log: the first button press of the game was seen */
  {
    input_press_logged = 1;
    gui_log("Input: the first press was seen (Player 1 %04X, Player 2 %04X)", fb_pad[0], fb_pad[1]);
  }

  movie_frame();     /* input recording / playback */

  return 1;
}

/****************************************************************************
 * Host shortcuts polled outside the core
 ****************************************************************************/

/* Independent of xpad_state[]/joy_state[]/poll_gamepads() on purpose -- that
   cache is only refreshed once per forward emulated frame (inside
   win32_input_update()), which the rewind path deliberately never calls.
   A hotkey checked against that cache while rewinding would read
   whatever button state happened to be true the instant rewind started,
   forever, regardless of what's actually being pressed right now. This
   does its own fresh read every single call instead (xpad_query()/di_query()
   already back off a device that isn't there rather than genuinely
   re-querying it every call, so this isn't as wasteful as it looks), the
   same way input_capture_gamepad() already does for the "listening"
   dialog. */
/* The pad's buttons (the d-pad bits include the left stick, the trigger and right stick bits are folded in)
   for XInput or DirectInput. Several shortcuts ask in one frame, and a DirectInput read is real work
   (a poll of the device), so the answer is kept for a few milliseconds and shared. */
static padmask_t pad_bits_now(int device, int deadzone_raw_val)
{
  if (device >= 0 && device < XPAD_MAX_DEVICES)
  {
    XPAD_STATE st;
    padmask_t b;

    if (!xinput_get_state) return 0;
    ZeroMemory(&st, sizeof(st));
    if (!xpad_query(device, &st)) return 0;

    b = st.Gamepad.wButtons;
    if (st.Gamepad.sThumbLY >  deadzone_raw_val) b |= XPAD_DPAD_UP;
    if (st.Gamepad.sThumbLY < -deadzone_raw_val) b |= XPAD_DPAD_DOWN;
    if (st.Gamepad.sThumbLX < -deadzone_raw_val) b |= XPAD_DPAD_LEFT;
    if (st.Gamepad.sThumbLX >  deadzone_raw_val) b |= XPAD_DPAD_RIGHT;
    if (st.Gamepad.bLeftTrigger  > XPAD_TRIGGER_THRESHOLD) b |= XPAD_LEFT_TRIGGER;
    if (st.Gamepad.bRightTrigger > XPAD_TRIGGER_THRESHOLD) b |= XPAD_RIGHT_TRIGGER;
    b |= xpad_rs_bits(&st, deadzone_raw_val);
    return b;
  }

  if (is_di_device(device))
  {
    int idx = device - XPAD_MAX_DEVICES;
    DIJOYSTATE2 st;
    padmask_t b;

    ZeroMemory(&st, sizeof(st));
    if (!di_query(idx, &st)) return 0;

    b = di_raw_buttons(&st);
    if (st.lY >  deadzone_raw_val) b |= DI_DPAD_DOWN;
    if (st.lY < -deadzone_raw_val) b |= DI_DPAD_UP;
    if (st.lX < -deadzone_raw_val) b |= DI_DPAD_LEFT;
    if (st.lX >  deadzone_raw_val) b |= DI_DPAD_RIGHT;
    b |= di_rs_bits(idx, &st, deadzone_raw_val);
    return b;
  }

  return 0;
}

static int gamepad_button_held_now(int device, padmask_t mask, int deadzone_raw_val)
{
  static struct { int device, dz; DWORD tick; padmask_t bits; int used; } cache[4];
  static int next;
  DWORD now;
  int i;

  if (!mask) return 0;
  now = GetTickCount();
  for (i = 0; i < 4; i++)
    if (cache[i].used && cache[i].device == device && cache[i].dz == deadzone_raw_val && (DWORD)(now - cache[i].tick) < 4)
      return (cache[i].bits & mask) != 0;

  i = next; next = (next + 1) & 3;
  cache[i].device = device; cache[i].dz = deadzone_raw_val; cache[i].tick = now; cache[i].used = 1;
  cache[i].bits = pad_bits_now(device, deadzone_raw_val);
  return (cache[i].bits & mask) != 0;
}

static int ff_latched, rw_latched;   /* Emulation > Fast Forward / Rewind, ticked */
int gui_input_ff_latched(void) { return ff_latched; }
int gui_input_rewind_latched(void) { return rw_latched; }
void gui_input_toggle_ff(void) { ff_latched = !ff_latched; if (ff_latched) rw_latched = 0; }
void gui_input_toggle_rewind(void) { rw_latched = !rw_latched; if (rw_latched) ff_latched = 0; }
void gui_input_clear_latches(void) { ff_latched = rw_latched = 0; }

int gui_input_fast_forward(void)
{
  if (ff_latched) return 1;
  /* Deliberately absent from the accelerator table so it reaches us here
     regardless of which key it's mapped to. */
  int vk = hotkey_hold_vk(HK_FASTFWD);
  if (vk && key_down(vk)) return 1;
  if (gui.pad[0].device >= 0 &&      /* XInput or DirectInput: padhk_mask() gives the numbers of Player 1's own kind */
      padhk_gate() &&
      gamepad_button_held_now(gui.pad[0].device, padhk_mask(PADHK_FASTFWD), deadzone_raw(0))) return 1;
  return 0;
}

/* Gamepad hotkeys can be set to need a held button (Controls > Gamepad Hotkeys): 1 when they may run now. */
static int padhk_gate(void)
{
  int dev = gui.pad[0].device;
  padmask_t mask;

  if (!gui.padhk_hold_on || dev < 0) return 1;
  mask = gui.padhk_hold[dev >= XPAD_MAX_DEVICES ? 1 : 0];
  return mask && gamepad_button_held_now(dev, mask, deadzone_raw(0));
}

int gui_input_rewind(void)
{
  if (rw_latched) return 1;
  int vk = hotkey_hold_vk(HK_REWIND);
  if (vk && key_down(vk)) return 1;
  if (gui.pad[0].device >= 0 &&
      padhk_gate() &&
      gamepad_button_held_now(gui.pad[0].device, padhk_mask(PADHK_REWIND), deadzone_raw(0))) return 1;
  return 0;
}

/* Moving through the in-game pause menu with the pad: the D-pad and the left stick (bit 1 up, 2 down) and the pad's own A or Start
   (4 choose) and B (8 back), each reported once per press. */
int gui_input_menu_pad(void)
{
  static int prev;
  t_pad_map map;
  padmask_t b, up, dn;
  int bits = 0, now;

  poll_gamepads();
  resolve_map(0, &map);
  if (map.device < 0) return 0;
  b = gamepad_buttons(map.device, deadzone_raw(0));
  up = is_di_device(map.device) ? DI_DPAD_UP : XPAD_DPAD_UP;
  dn = is_di_device(map.device) ? DI_DPAD_DOWN : XPAD_DPAD_DOWN;
  if (b & up) bits |= 1;
  if (b & dn) bits |= 2;
  if ((map.button[PAD_A] && (b & map.button[PAD_A])) || (map.button[PAD_START] && (b & map.button[PAD_START])) ||
      (map.button2[PAD_A] && (b & map.button2[PAD_A])) || (map.button2[PAD_START] && (b & map.button2[PAD_START]))) bits |= 4;
  if ((map.button[PAD_B] && (b & map.button[PAD_B])) || (map.button2[PAD_B] && (b & map.button2[PAD_B]))) bits |= 8;
  now = bits & ~prev;
  prev = bits;
  return now;
}

int gui_input_frame_advance(void)
{
  int vk = hotkey_frame_advance_vk();   /* backslash unless changed under Input > Hotkeys */
  int down = vk ? key_down(vk) : 0;

  static int ff_armed;
  int ffvk = hotkey_hold_vk(HK_FASTFWD);   /* the Fast Forward key (Tab) steps a frame too while paused */
  int ffdown = ffvk ? key_down(ffvk) : 0;
  int fire = 0;

  if (down && !frame_advance_armed) { frame_advance_armed = 1; fire = 1; }
  if (!down) frame_advance_armed = 0;
  if (ffdown && !ff_armed) { ff_armed = 1; fire = 1; }
  if (!ffdown) ff_armed = 0;

  return fire;
}

/* Gamepad hotkeys: a press of the pad button set for a shortcut (Controls > Gamepad Hotkeys) on Player 1's
   XInput pad. Returns the menu command that was just pressed, or 0. Fast Forward and Rewind are held
   buttons, read separately. */
int gui_input_pad_hotkey(void)
{
  static int armed[24];
  int dev = gui.pad[0].device, i, result = 0;
  padmask_t rs[4];

  if (dev < 0) return 0;                              /* keyboard only: no pad */

  if (!padhk_gate())
  {
    for (i = 0; i < 24; i++) armed[i] = 0;
    return 0;
  }
  if (dev < XPAD_MAX_DEVICES) { rs[0] = XPAD_RS_UP; rs[1] = XPAD_RS_DOWN; rs[2] = XPAD_RS_LEFT; rs[3] = XPAD_RS_RIGHT; }
  else                        { rs[0] = DI_RS_UP; rs[1] = DI_RS_DOWN; rs[2] = DI_RS_LEFT; rs[3] = DI_RS_RIGHT; }

  for (i = 0; i < padhk_count() && i < 24; i++)
  {
    int down, k, is_rs = 0;
    padmask_t m = padhk_mask(i);
    if (padhk_is_hold(i)) continue;
    down = m && gamepad_button_held_now(dev, m, 20000);
    for (k = 0; k < 4; k++) if (m == rs[k]) is_rs = 1;
    /* A diagonal push of the right stick would run two shortcuts at once: it counts as neither. */
    if (down && is_rs)
    {
      int held = 0;
      for (k = 0; k < 4; k++) held += gamepad_button_held_now(dev, rs[k], 20000);
      if (held > 1) down = 0;
    }
    if (down && !armed[i]) { armed[i] = 1; if (!result) result = padhk_cmd(i); }
    if (!down) armed[i] = 0;
  }
  return result;
}

static int save_slot_armed[10];
static int load_slot_armed[10];

/* Returns the slot 0-9 whose Shift+digit was just pressed, or -1. */
int gui_input_save_slot_shortcut(void)
{
  int i;

  for (i = 0; i <= 9; i++)
  {
    int down = key_down('0' + i) && (GetAsyncKeyState(VK_SHIFT) & 0x8000);

    if (down && !save_slot_armed[i])
    {
      save_slot_armed[i] = 1;
      load_slot_armed[i] = 1;   /* same physical key is still down -- don't let releasing Shift a moment early re-trigger this as a plain-digit load */
      return i;
    }
    if (!down) save_slot_armed[i] = 0;
  }

  return -1;
}

/* Returns the slot 0-9 whose plain digit was just pressed, or -1.
   Shift held excludes this so the same key press can't register as
   both a save and a load. */
int gui_input_load_slot_shortcut(void)
{
  int i;

  for (i = 0; i <= 9; i++)
  {
    int key_is_down = key_down('0' + i);
    int shift_down = (GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0;

    if (key_is_down && !shift_down && !load_slot_armed[i])
    {
      load_slot_armed[i] = 1;
      return i;
    }
    /* Cleared only once the physical key itself comes up -- not merely
       when Shift changes -- so a Shift release that happens a moment
       before the digit key's own release can't be misread as a fresh,
       separate plain-digit press of the same still-held key. */
    if (!key_is_down) load_slot_armed[i] = 0;
  }

  return -1;
}

/****************************************************************************
 * Capture helpers for the configuration dialog
 *
 * These read the raw key state directly instead of going through key_down():
 * while the dialog is up the main window has lost focus, which is exactly
 * when the emulated pad should go quiet but capture should still work.
 ****************************************************************************/

int input_capture_key(void)
{
  int vk;

  for (vk = 1; vk < 256; vk++)
  {
    switch (vk)
    {
      /* Mouse buttons belong to the pointer devices, Esc cancels. */
      case VK_LBUTTON: case VK_RBUTTON: case VK_MBUTTON:
      case VK_XBUTTON1: case VK_XBUTTON2:
      case VK_ESCAPE:
        continue;
      default:
        break;
    }

    if (GetAsyncKeyState(vk) & 0x8000) return vk;
  }

  return 0;
}

/* Everything held down on a pad right now (stick and triggers folded into the
   same bits the assignments use), for showing live presses. */
int input_pad_button_down(int device, padmask_t mask)
{
  if (!mask) return 0;

  if (device >= 0 && device < XPAD_MAX_DEVICES)
  {
    XPAD_STATE st;
    padmask_t b;

    if (!xinput_get_state) return 0;
    ZeroMemory(&st, sizeof(st));
    if (!xpad_query(device, &st)) return 0;

    b = st.Gamepad.wButtons;
    if (st.Gamepad.sThumbLY >  XPAD_DEADZONE) b |= XPAD_DPAD_UP;
    if (st.Gamepad.sThumbLY < -XPAD_DEADZONE) b |= XPAD_DPAD_DOWN;
    if (st.Gamepad.sThumbLX < -XPAD_DEADZONE) b |= XPAD_DPAD_LEFT;
    if (st.Gamepad.sThumbLX >  XPAD_DEADZONE) b |= XPAD_DPAD_RIGHT;
    if (st.Gamepad.bLeftTrigger  > XPAD_TRIGGER_THRESHOLD) b |= XPAD_LEFT_TRIGGER;
    if (st.Gamepad.bRightTrigger > XPAD_TRIGGER_THRESHOLD) b |= XPAD_RIGHT_TRIGGER;
    b |= xpad_rs_bits(&st, XPAD_DEADZONE);
    return (b & mask) != 0;
  }

  if (is_di_device(device))
  {
    DIJOYSTATE2 st;
    padmask_t b;

    ZeroMemory(&st, sizeof(st));
    if (!di_query(device - XPAD_MAX_DEVICES, &st)) return 0;

    b = di_raw_buttons(&st);
    if (st.lY >  XPAD_DEADZONE) b |= DI_DPAD_DOWN;
    if (st.lY < -XPAD_DEADZONE) b |= DI_DPAD_UP;
    if (st.lX < -XPAD_DEADZONE) b |= DI_DPAD_LEFT;
    if (st.lX >  XPAD_DEADZONE) b |= DI_DPAD_RIGHT;
    b |= di_rs_bits(device - XPAD_MAX_DEVICES, &st, XPAD_DEADZONE);
    return (b & mask) != 0;
  }

  return 0;
}

/* Buttons the Controls window has been told to leave out when it listens for a button: a pad that reports a button as held all the time
   (the window found it still down after waiting for every button to be let go). */
static padmask_t capture_ignore;
void gui_input_capture_ignore_clear(void) { capture_ignore = 0; }

padmask_t input_capture_gamepad(int device)
{
  if (device >= 0 && device < XPAD_MAX_DEVICES)
  {
    static const padmask_t masks[] =
    {
      XPAD_DPAD_UP, XPAD_DPAD_DOWN, XPAD_DPAD_LEFT, XPAD_DPAD_RIGHT,
      XPAD_START, XPAD_BACK, XPAD_LEFT_SHOULDER, XPAD_RIGHT_SHOULDER,
      0x0040, 0x0080,                              /* the clicks of the left and right sticks (LSB, RSB) */
      XPAD_A, XPAD_B, XPAD_X, XPAD_Y, XPAD_LEFT_TRIGGER, XPAD_RIGHT_TRIGGER,
      XPAD_RS_UP, XPAD_RS_DOWN, XPAD_RS_LEFT, XPAD_RS_RIGHT
    };

    XPAD_STATE st;
    padmask_t b;
    int i;

    if (!xinput_get_state) return 0;

    ZeroMemory(&st, sizeof(st));
    if (!xpad_query(device, &st)) return 0;

    b = st.Gamepad.wButtons;
    if (st.Gamepad.sThumbLY >  XPAD_DEADZONE) b |= XPAD_DPAD_UP;
    if (st.Gamepad.sThumbLY < -XPAD_DEADZONE) b |= XPAD_DPAD_DOWN;
    if (st.Gamepad.sThumbLX < -XPAD_DEADZONE) b |= XPAD_DPAD_LEFT;
    if (st.Gamepad.sThumbLX >  XPAD_DEADZONE) b |= XPAD_DPAD_RIGHT;
    if (st.Gamepad.bLeftTrigger  > XPAD_TRIGGER_THRESHOLD) b |= XPAD_LEFT_TRIGGER;
    if (st.Gamepad.bRightTrigger > XPAD_TRIGGER_THRESHOLD) b |= XPAD_RIGHT_TRIGGER;
    b |= xpad_rs_bits(&st, XPAD_DEADZONE);
    b &= ~capture_ignore;

    for (i = 0; i < (int)(sizeof(masks) / sizeof(masks[0])); i++)
    {
      if (b & masks[i]) return masks[i];
    }

    return 0;
  }

  if (is_di_device(device))
  {
    int idx = device - XPAD_MAX_DEVICES;
    DIJOYSTATE2 st;
    padmask_t b;
    int i;

    ZeroMemory(&st, sizeof(st));
    if (!di_query(idx, &st)) return 0;

    b = di_raw_buttons(&st);
    if (st.lY >  XPAD_DEADZONE) b |= DI_DPAD_DOWN;
    if (st.lY < -XPAD_DEADZONE) b |= DI_DPAD_UP;
    if (st.lX < -XPAD_DEADZONE) b |= DI_DPAD_LEFT;
    if (st.lX >  XPAD_DEADZONE) b |= DI_DPAD_RIGHT;
    b |= di_rs_bits(idx, &st, XPAD_DEADZONE);
    b &= ~capture_ignore;

    if (b & DI_DPAD_UP)    return DI_DPAD_UP;
    if (b & DI_DPAD_DOWN)  return DI_DPAD_DOWN;
    if (b & DI_DPAD_LEFT)  return DI_DPAD_LEFT;
    if (b & DI_DPAD_RIGHT) return DI_DPAD_RIGHT;
    for (i = 0; i < DI_MAX_BUTTONS; i++)
    {
      if (b & DI_BTN(i)) return DI_BTN(i);
    }
    if (b & DI_RS_UP)    return DI_RS_UP;
    if (b & DI_RS_DOWN)  return DI_RS_DOWN;
    if (b & DI_RS_LEFT)  return DI_RS_LEFT;
    if (b & DI_RS_RIGHT) return DI_RS_RIGHT;
    for (i = 0; i < DI_AX_COUNT * 2; i++)
      if (b & DI_AX(i / 2, i % 2)) return DI_AX(i / 2, i % 2);

    return 0;
  }

  return 0;
}

/* Leaves out every button that is down now (and until the list is cleared): the ones a pad keeps reporting. Returns what it left out. */
padmask_t gui_input_capture_ignore_held(int device)
{
  int n;
  for (n = 0; n < 48; n++)
  {
    padmask_t m = input_capture_gamepad(device);
    if (!m) break;
    capture_ignore |= m;
  }
  return capture_ignore;
}

/* Everything the pad reports as pressed right now, by name ("Button 9, Axis Z+"), mapped or not: for the Controls window's test mode. */
void gui_input_pad_held_text(int device, char *out, int len)
{
  padmask_t b = 0, m;
  int i, n = 0;
  static const padmask_t xmasks[] =
  {
    XPAD_DPAD_UP, XPAD_DPAD_DOWN, XPAD_DPAD_LEFT, XPAD_DPAD_RIGHT, XPAD_START, XPAD_BACK, 0x0040, 0x0080, XPAD_LEFT_SHOULDER, XPAD_RIGHT_SHOULDER,
    XPAD_A, XPAD_B, XPAD_X, XPAD_Y, XPAD_LEFT_TRIGGER, XPAD_RIGHT_TRIGGER, XPAD_RS_UP, XPAD_RS_DOWN, XPAD_RS_LEFT, XPAD_RS_RIGHT
  };

  if (len < 1) return;
  out[0] = '\0';
  if (device >= 0 && device < XPAD_MAX_DEVICES)
  {
    XPAD_STATE st;
    if (!xinput_get_state) return;
    ZeroMemory(&st, sizeof(st));
    if (!xpad_query(device, &st)) return;
    b = st.Gamepad.wButtons;
    if (st.Gamepad.sThumbLY >  XPAD_DEADZONE) b |= XPAD_DPAD_UP;
    if (st.Gamepad.sThumbLY < -XPAD_DEADZONE) b |= XPAD_DPAD_DOWN;
    if (st.Gamepad.sThumbLX < -XPAD_DEADZONE) b |= XPAD_DPAD_LEFT;
    if (st.Gamepad.sThumbLX >  XPAD_DEADZONE) b |= XPAD_DPAD_RIGHT;
    if (st.Gamepad.bLeftTrigger  > XPAD_TRIGGER_THRESHOLD) b |= XPAD_LEFT_TRIGGER;
    if (st.Gamepad.bRightTrigger > XPAD_TRIGGER_THRESHOLD) b |= XPAD_RIGHT_TRIGGER;
    b |= xpad_rs_bits(&st, XPAD_DEADZONE);
    for (i = 0; i < (int)(sizeof(xmasks) / sizeof(xmasks[0])); i++)
      if (b & xmasks[i])
      {
        const char *nm = input_pad_button_name(device, xmasks[i]);
        if (n + (int)strlen(nm) + 3 >= len) return;
        n += wsprintfA(out + n, "%s%s", n ? ", " : "", nm);
      }
    return;
  }
  if (is_di_device(device))
  {
    DIJOYSTATE2 st;
    ZeroMemory(&st, sizeof(st));
    if (!di_query(device - XPAD_MAX_DEVICES, &st)) return;
    b = di_raw_buttons(&st);
    if (st.lY >  XPAD_DEADZONE) b |= DI_DPAD_DOWN;
    if (st.lY < -XPAD_DEADZONE) b |= DI_DPAD_UP;
    if (st.lX < -XPAD_DEADZONE) b |= DI_DPAD_LEFT;
    if (st.lX >  XPAD_DEADZONE) b |= DI_DPAD_RIGHT;
    b |= di_rs_bits(device - XPAD_MAX_DEVICES, &st, XPAD_DEADZONE);
    for (i = 0; i < 64; i++)
    {
      m = PADBIT(i);
      if (b & m)
      {
        const char *nm = input_pad_button_name(device, m);
        if (n + (int)strlen(nm) + 3 >= len) return;
        n += wsprintfA(out + n, "%s%s", n ? ", " : "", nm);
      }
    }
  }
}

int input_any_input_down(int device)
{
  if (GetAsyncKeyState(VK_ESCAPE) & 0x8000) return 1;
  if (input_capture_key()) return 1;
  if (input_capture_gamepad(device)) return 1;
  return 0;
}

/****************************************************************************
 * Names for the configuration dialog
 ****************************************************************************/

const char *input_key_name(int vk)
{
  static char name[64];
  UINT scan;
  LONG lparam;

  if (!vk) return "(Unassigned)";

  scan = MapVirtualKeyA((UINT)vk, MAPVK_VK_TO_VSC);
  if (!scan) { wsprintfA(name, "Key %d", vk); return name; }

  lparam = (LONG)(scan << 16);

  switch (vk)
  {
    /* Keys on the gray block report the same scan code as the numpad. */
    case VK_LEFT: case VK_RIGHT: case VK_UP: case VK_DOWN:
    case VK_PRIOR: case VK_NEXT: case VK_END: case VK_HOME:
    case VK_INSERT: case VK_DELETE: case VK_DIVIDE: case VK_NUMLOCK:
      lparam |= (1 << 24);
      break;
    default:
      break;
  }

  if (GetKeyNameTextA(lparam, name, sizeof(name)) > 0) return name;

  wsprintfA(name, "Key %d", vk);
  return name;
}

/* mask is only meaningful alongside the device it was captured against (see
   the file banner comment) -- the two backends use overlapping numeric bit
   values for entirely different things, so device picks which of the two
   naming tables below applies. */
const char *input_pad_button_name(int device, padmask_t mask)
{
  static const struct { padmask_t mask; const char *name; } xinput_names[] =
  {
    { XPAD_DPAD_UP,        "D-Pad Up"    },
    { XPAD_DPAD_DOWN,      "D-Pad Down"  },
    { XPAD_DPAD_LEFT,      "D-Pad Left"  },
    { XPAD_DPAD_RIGHT,     "D-Pad Right" },
    { XPAD_START,          "Start"  },
    { XPAD_BACK,           "Back"   },
    { 0x0040,              "LSB" },
    { 0x0080,              "RSB" },
    { XPAD_LEFT_SHOULDER,  "LB"   },
    { XPAD_RIGHT_SHOULDER, "RB"   },
    { XPAD_A,              "A"    },
    { XPAD_B,              "B"    },
    { XPAD_X,              "X"    },
    { XPAD_Y,              "Y"    },
    { XPAD_LEFT_TRIGGER,   "LT"   },
    { XPAD_RIGHT_TRIGGER,  "RT"   },
    { XPAD_RS_UP,          "RS Up"    },
    { XPAD_RS_DOWN,        "RS Down"  },
    { XPAD_RS_LEFT,        "RS Left"  },
    { XPAD_RS_RIGHT,       "RS Right" },
  };
  static char name[32];
  int i;

  if (!mask) return "(Unassigned)";

  if (is_di_device(device))
  {
    if (mask == DI_DPAD_UP)    return "D-Pad/Stick Up";
    if (mask == DI_DPAD_DOWN)  return "D-Pad/Stick Down";
    if (mask == DI_DPAD_LEFT)  return "D-Pad/Stick Left";
    if (mask == DI_DPAD_RIGHT) return "D-Pad/Stick Right";
    if (mask == DI_RS_UP)      return "RS Up";
    if (mask == DI_RS_DOWN)    return "RS Down";
    if (mask == DI_RS_LEFT)    return "RS Left";
    if (mask == DI_RS_RIGHT)   return "RS Right";

    for (i = 0; i < DI_MAX_BUTTONS; i++)
    {
      if (mask == DI_BTN(i))
      {
        wsprintfA(name, "Button %d", i + 1);
        return name;
      }
    }

    for (i = 0; i < DI_AX_COUNT * 2; i++)
      if (mask == DI_AX(i / 2, i % 2))
      {
        static const char *const axn[DI_AX_COUNT] = { "Z", "RX", "RY", "RZ" };
        wsprintfA(name, "Axis %s%c", axn[i / 2], (i % 2) ? '+' : '-');
        return name;
      }

    wsprintfA(name, "Pad 0x%X%08X", (unsigned)(mask >> 32), (unsigned)mask);
    return name;
  }

  for (i = 0; i < (int)(sizeof(xinput_names) / sizeof(xinput_names[0])); i++)
  {
    if (xinput_names[i].mask == mask) return xinput_names[i].name;
  }

  /* Should not happen for anything this app itself ever assigns, but
     falls back to the raw value rather than showing nothing if it does. */
  wsprintfA(name, "Pad 0x%X%08X", (unsigned)(mask >> 32), (unsigned)mask);
  return name;
}

const char *input_button_label(int index)
{
  static const char *labels[PAD_KEYS] =
  {
    "Up", "Down", "Left", "Right",
    "B1", "B2", "B5",
    "B3", "B4", "B6", "Start", "Coin", "B7", "B8"
  };

  if (index < 0 || index >= PAD_KEYS) return "?";
  return labels[index];
}


/* Vibration: the core sets a strong (low frequency) and a weak (high frequency) motor for a player; they go to the XInput pad that player uses.
   Only an XInput pad has the motors this way (a DirectInput joystick is left alone). XInputSetState can take a few milliseconds when the slot has no
   pad, so a thread of its own sends the values and the game never waits for it. */
static HANDLE        rumble_thread, rumble_event;
static volatile LONG rumble_quit, rumble_dirty;

static DWORD WINAPI rumble_thread_proc(LPVOID arg)
{
  (void)arg;
  for (;;)
  {
    LONG mask;
    int p;

    WaitForSingleObject(rumble_event, INFINITE);
    mask = InterlockedExchange(&rumble_dirty, 0);            /* (the last values are sent before the thread ends) */
    for (p = 0; p < FB_MAX_PLAYERS; p++)
      if (mask & (1L << p))
      {
        int d = gui.pad[p].device;
        XPAD_VIBRATION v;

        if (d < 0 || d >= GUI_INPUT_XPAD_COUNT || d >= XPAD_MAX_DEVICES || !xinput_set_state) continue;
        v.wLeftMotorSpeed = (WORD)(gui.rumble ? rumble_strong[p] : 0);
        v.wRightMotorSpeed = (WORD)(gui.rumble ? rumble_weak[p] : 0);
        if ((v.wLeftMotorSpeed || v.wRightMotorSpeed) && !xpad_connected[d]) continue;     /* (a motor is only started on a pad that is there; "off" is always sent, so a pad that blinked out of the list never stays shaking) */
        xinput_set_state((DWORD)d, &v);
      }
    if (rumble_quit) break;
  }
  return 0;
}

static void rumble_send(int player)
{
  if (player < 0 || player >= FB_MAX_PLAYERS || !xinput_set_state) return;
  if (!rumble_thread)
  {
    rumble_event = CreateEventA(NULL, FALSE, FALSE, NULL);
    rumble_quit = 0;
    if (rumble_event) rumble_thread = CreateThread(NULL, 0, rumble_thread_proc, NULL, 0, NULL);
    if (!rumble_thread) return;
  }
  InterlockedOr(&rumble_dirty, 1L << player);
  SetEvent(rumble_event);
}

/* The thread is told to end, after it has sent what was asked last (the motors are off by then); 0 when it did not end in time. */
static int rumble_shutdown(void)
{
  int ok = 1;

  if (!rumble_thread) return 1;
  rumble_quit = 1;
  SetEvent(rumble_event);
  if (WaitForSingleObject(rumble_thread, 1000) != WAIT_OBJECT_0) ok = 0;
  CloseHandle(rumble_thread);
  CloseHandle(rumble_event);
  rumble_thread = NULL;
  rumble_event = NULL;
  return ok;
}

void gui_input_rumble(int player, int strong, unsigned strength)
{
  if (player < 0 || player >= FB_MAX_PLAYERS) return;
  if (strong) rumble_strong[player] = strength; else rumble_weak[player] = strength;
  rumble_send(player);
}

/* Every motor off (the game stopped or paused, or the setting was switched off). */
void gui_input_rumble_stop(void)
{
  int p;
  for (p = 0; p < FB_MAX_PLAYERS; p++) { rumble_strong[p] = rumble_weak[p] = 0; rumble_send(p); }
}
