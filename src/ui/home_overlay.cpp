/* The in-game Home overlay (ui/home_overlay.h). */
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "ui/home_overlay.h"

#ifdef DOD3_HOME_OVERLAY

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <tlhelp32.h>
#include <wbemidl.h>
#elif defined(__APPLE__)
#include "rsx_metal_backend.h"
#else
extern "C" int rsx_vulkan_engine_cursor(float* x, float* y, unsigned* buttons);
#endif
#if defined(__linux__)
#include <dirent.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <sys/types.h>
#endif

#include "app_version.h"
#include "cpu/eboot.h"
#include "input/freecam.h"
#include "input/kbm.h"
#include "input/pad_map.h"
#include "kernel/achievements.h"
#include "lang.h"
#include "patches/cheats.h"
#include "patches/prompts.h"
#include "photomode/photomode.h"
#include "rsx_draw_engine.h"
#include "rsx_host_mouse.h"
#include "ui/ini.h"
#include "ui/look.h"
#include "ui/overlay.h"
#include "ui/trophies.h"
#include "util.h"

#include "imgui_internal.h"
#include "pad_sprites.h"

#include <SDL3/SDL.h>

#include <zlib.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#if defined(__linux__)
#include <strings.h>
#include <fstream>
#endif
#include <filesystem>
#include <string>
#include <thread>
#include <vector>

extern "C" int cellPad_host_kind(uint32_t port);
namespace dod3setup {
bool png_rgba(const std::vector<uint8_t>& file, std::vector<uint8_t>* rgba, int* w, int* h);
}

void dod3_quit();
const char* dod3_settings_path();
void dod3_overlay_perf_stats(float* fps, float* ms, float* worst);
int dod3_overlay_perf_mode();

std::thread g_pad_worker;
std::atomic<bool> g_pad_stop{false};

void join_pad_assets()
{
    g_pad_stop.store(true, std::memory_order_relaxed);
    if (g_pad_worker.joinable()) g_pad_worker.join();
}

struct PadAssetsJoin {
    ~PadAssetsJoin() { join_pad_assets(); }
} g_pad_assets_join;

namespace {

using namespace dod3setup::look;
using dod3::tr;
using dod3::trc;
using dod3::trf;

enum Tab { kStatus, kAchievements, kCheats, kController, kActions, kTabs };
enum NavLevel { kNavTabs, kNavCategory, kNavGamepadSection, kNavGamepadActive };

std::atomic<bool> g_open{ false };
bool g_guide_prev = false;
bool g_combo_prev = false;
bool g_home_prev = false;
bool g_overlay_key_prev = false;
bool g_esc_prev = false;
bool g_circle_prev = false;
uint64_t g_toggle_lock_us = 0;
int g_tab = kStatus;
int g_tab_req = -1;          /* one frame: BeginTabItem selects this tab, then it is cleared */
int g_focus_tab = -1;        /* put focus on that tab's first control */
float g_list_scroll = 0;     /* pixels to move the open list this frame */
bool g_q_prev = false, g_e_prev = false;
bool g_left_prev = false, g_right_prev = false;
bool g_cross_prev = false, g_enter_prev = false, g_space_prev = false;
NavLevel g_nav = kNavTabs;
int g_pad_section = 0;       /* 0 diagram and chips, 1 bindings and reset */
uint64_t g_circle_tap_us = 0;
bool g_confirm_hold = false;
bool g_exit_ask = false;
bool g_apply_ask = false;
int g_exit_choice = 1;       /* 0 Yes, 1 No */
bool g_edit = false;
int g_tab_after_edit = -1;
bool g_chord_prev = false;
dod3pad::Map g_edit_snap{};
int g_touch_snap = -1;
int g_capture_touch = 0;     /* 1 while the touchpad pill is waiting for a button */
const char* g_mode_hint = "";
int g_family = 1;
int g_capture = -1;          /* game button waiting for a replacement, or -1 */
bool g_capture_ready = false;
uint16_t g_pad_prev = 0;
uint16_t g_pad_pressed = 0; /* edge bits for this frame, saved before g_pad_prev advances */
bool g_nav_left_edge = false;
bool g_nav_right_edge = false;
bool g_prev_interactive = false;
bool g_draw_cursor = false;
dod3setup::TrophiesPanel g_trophies;
bool g_trophies_started = false;
Kit g_kit;

constexpr uint16_t kUp = 0x0010, kRight = 0x0020, kDown = 0x0040, kLeft = 0x0080, kL1 = 0x0400, kR1 = 0x0800,
                   kCircle = 0x2000, kCross = 0x4000;

const char* const kCheatKeys[] = { "DOD3_CHEAT_HEALTH", "DOD3_CHEAT_INTONER", "DOD3_CHEAT_ITEMS",
                                   "DOD3_CHEAT_TIME", "DOD3_SONG_PROMPTS", "DOD3_SONG_AUTOPLAY" };
const char* const kCheatLabels[] = { TR_NOOP("Infinite Health"), TR_NOOP("Full Intoner Gauge"), TR_NOOP("Infinite Items"),
                                     TR_NOOP("Frozen Time Limits"), TR_NOOP("Final Song Prompts"),
                                     TR_NOOP("Final Song Auto-Play") };
const char* const kCheatDescs[] = {
    TR_NOOP("Your health stays full, Zero's or the dragon's. Enemies are hurt as usual."),
    TR_NOOP("The Intoner gauge fills at the first blood and stays full, in Intoner mode too."),
    TR_NOOP("Items are not used up, and upgrading a weapon keeps its materials (the gold is still paid)."),
    TR_NOOP("A mission's time limit does not count down."),
    TR_NOOP("Branch D's final song draws each note down to a line, on the note's own time. Any of the song's buttons still counts."),
    TR_NOOP("Branch D's final song presses every note for you, on its time."),
};

bool sdl_ready()
{
    if (SDL_WasInit(SDL_INIT_GAMEPAD) == 0 && !SDL_InitSubSystem(SDL_INIT_GAMEPAD)) return false;
    return true;
}

SDL_Gamepad* pad0()
{
    if (!sdl_ready()) return nullptr;
    SDL_UpdateGamepads();
    int n = 0;
    SDL_JoystickID* ids = SDL_GetGamepads(&n);
    SDL_Gamepad* g = nullptr;
    if (ids && n > 0) {
        g = SDL_GetGamepadFromID(ids[0]);
        if (!g) g = SDL_OpenGamepad(ids[0]);
    }
    SDL_free(ids);
    return g;
}

bool guide_held()
{
    SDL_Gamepad* g = pad0();
    return g && SDL_GetGamepadButton(g, SDL_GAMEPAD_BUTTON_GUIDE);
}

bool south_held()
{
    SDL_Gamepad* g = pad0();
    return g && SDL_GetGamepadButton(g, SDL_GAMEPAD_BUTTON_SOUTH);
}

bool steam_process_running()
{
#ifdef _WIN32
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return false;
    PROCESSENTRY32W pe {};
    pe.dwSize = sizeof pe;
    bool found = false;
    if (Process32FirstW(snap, &pe)) {
        do {
            if (_wcsicmp(pe.szExeFile, L"steam.exe") == 0) {
                found = true;
                break;
            }
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    return found;
#elif defined(__linux__)
    DIR* proc = opendir("/proc");
    if (!proc) return false;
    bool found = false;
    while (dirent* ent = readdir(proc)) {
        if (ent->d_name[0] < '0' || ent->d_name[0] > '9') continue;
        char path[64];
        snprintf(path, sizeof path, "/proc/%s/comm", ent->d_name);
        FILE* f = fopen(path, "r");
        if (!f) continue;
        char comm[32] = {};
        if (fgets(comm, sizeof comm, f)) {
            size_t n = strlen(comm);
            while (n && (comm[n - 1] == '\n' || comm[n - 1] == '\r')) comm[--n] = 0;
            if (!strcasecmp(comm, "steam") || !strcasecmp(comm, "steam.exe")) found = true;
        }
        fclose(f);
        if (found) break;
    }
    closedir(proc);
    return found;
#else
    return false;
#endif
}

bool steam_running()
{
    static uint64_t checked_us = 0;
    static bool cached = false;
    static bool ready = false;
    const uint64_t now = dod3_now_us();
    if (!ready || now - checked_us >= 2500000) {
        cached = steam_process_running();
        checked_us = now;
        ready = true;
    }
    return cached;
}

enum OverlayMode { kOverlayOff, kOverlayPs, kOverlayCombo, kOverlayAuto };

OverlayMode overlay_mode()
{
    const char* e = getenv("DOD3_OVERLAY");
    if (!e || !*e || !strcmp(e, "auto")) return kOverlayAuto;
    if (!strcmp(e, "0") || !strcmp(e, "off") || !strcmp(e, "disabled")) return kOverlayOff;
    if (!strcmp(e, "ps")) return kOverlayPs;
    if (!strcmp(e, "combo") || !strcmp(e, "ps_cross") || !strcmp(e, "ps_x") ||
        !strcmp(e, "square") || !strcmp(e, "ps_square"))
        return kOverlayCombo;
    return kOverlayAuto;
}

bool overlay_combo_active()
{
    const OverlayMode mode = overlay_mode();
    if (mode == kOverlayCombo) return true;
    if (mode == kOverlayAuto) return steam_running();
    return false;
}

bool overlay_cross_glyph()
{
    ImFont* font = ImGui::GetFont();
    return font && font->IsGlyphInFont((ImWchar)0x00D7);
}

bool key_named(const char* name);
const char* overlay_key_name();

const char* overlay_close_hint()
{
    static char hint[96];
    const char* base = !overlay_combo_active() ? tr("PS / Home / Esc: close")
                       : overlay_cross_glyph() ? tr("PS + × / Esc: close")
                                               : tr("PS + X / Esc: close");
    if (dod3_kbm_present())
        std::snprintf(hint, sizeof hint, "%s / %s", overlay_key_name(), base);
    else
        std::snprintf(hint, sizeof hint, "%s", base);
    return hint;
}

const char* overlay_key_name()
{
    const char* e = getenv("DOD3_OVERLAY_KEY");
    return (e && *e) ? e : "Shift+F1";
}

bool overlay_key_held()
{
    const char* spec = overlay_key_name();
    char part[32];
    int n = 0;
    bool any = false;
    for (const char* p = spec;; p++) {
        if (*p && *p != '+') {
            if (n < 31) part[n++] = *p;
            continue;
        }
        part[n] = 0;
        if (n) {
            any = true;
            if (!key_named(part)) return false;
        }
        n = 0;
        if (!*p) break;
    }
    return any;
}

bool key_named(const char* name)
{
    int keys[4];
    const int n = dod3_kbm_keys(name, keys, 4);
    for (int i = 0; i < n; i++)
        if (dod3_kbm_key_held(keys[i])) return true;
#ifdef _WIN32
    if (!strcmp(name, "Home")) return (GetAsyncKeyState(VK_HOME) & 0x8000) != 0;
    if (!strcmp(name, "Esc")) return (GetAsyncKeyState(VK_ESCAPE) & 0x8000) != 0;
    if (!strcmp(name, "Shift")) return (GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0;
    if (name[0] == 'F' && name[1] >= '1' && name[1] <= '9' && name[2] == 0)
        return (GetAsyncKeyState(VK_F1 + name[1] - '1') & 0x8000) != 0;
#endif
    return false;
}

uint16_t pad_dpad()
{
    /* D-pad only. The Gamepad tab must not let the sticks move ImGui focus. */
    SDL_Gamepad* g = pad0();
    if (!g) return 0;
    uint16_t b = 0;
    if (SDL_GetGamepadButton(g, SDL_GAMEPAD_BUTTON_DPAD_UP)) b |= kUp;
    if (SDL_GetGamepadButton(g, SDL_GAMEPAD_BUTTON_DPAD_RIGHT)) b |= kRight;
    if (SDL_GetGamepadButton(g, SDL_GAMEPAD_BUTTON_DPAD_DOWN)) b |= kDown;
    if (SDL_GetGamepadButton(g, SDL_GAMEPAD_BUTTON_DPAD_LEFT)) b |= kLeft;
    return b;
}

uint16_t pad_bits()
{
    /* Live host pad. The guest's last report freezes while the overlay pauses
     * the game, so shoulders and the D-pad are read here, not from that copy. */
    SDL_Gamepad* g = pad0();
    if (!g) return dod3_freecam_pad_buttons();
    uint16_t b = 0;
    auto on = [&](SDL_GamepadButton btn, uint16_t bit) {
        if (SDL_GetGamepadButton(g, btn)) b |= bit;
    };
    on(SDL_GAMEPAD_BUTTON_DPAD_UP, kUp);
    on(SDL_GAMEPAD_BUTTON_DPAD_RIGHT, kRight);
    on(SDL_GAMEPAD_BUTTON_DPAD_DOWN, kDown);
    on(SDL_GAMEPAD_BUTTON_DPAD_LEFT, kLeft);
    on(SDL_GAMEPAD_BUTTON_LEFT_SHOULDER, kL1);
    on(SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER, kR1);
    on(SDL_GAMEPAD_BUTTON_EAST, kCircle);
    on(SDL_GAMEPAD_BUTTON_SOUTH, kCross);
    const int lx = SDL_GetGamepadAxis(g, SDL_GAMEPAD_AXIS_LEFTX);
    const int ly = SDL_GetGamepadAxis(g, SDL_GAMEPAD_AXIS_LEFTY);
    if (ly < -16000) b |= kUp;
    if (ly > 16000) b |= kDown;
    if (lx < -16000) b |= kLeft;
    if (lx > 16000) b |= kRight;
    return b;
}

int pad_source_pressed()
{
    SDL_Gamepad* g = pad0();
    if (!g) return -1;
    if (SDL_GetGamepadButton(g, SDL_GAMEPAD_BUTTON_BACK)) return 0;
    if (SDL_GetGamepadButton(g, SDL_GAMEPAD_BUTTON_LEFT_STICK)) return 1;
    if (SDL_GetGamepadButton(g, SDL_GAMEPAD_BUTTON_RIGHT_STICK)) return 2;
    if (SDL_GetGamepadButton(g, SDL_GAMEPAD_BUTTON_START)) return 3;
    if (SDL_GetGamepadButton(g, SDL_GAMEPAD_BUTTON_DPAD_UP)) return 4;
    if (SDL_GetGamepadButton(g, SDL_GAMEPAD_BUTTON_DPAD_RIGHT)) return 5;
    if (SDL_GetGamepadButton(g, SDL_GAMEPAD_BUTTON_DPAD_DOWN)) return 6;
    if (SDL_GetGamepadButton(g, SDL_GAMEPAD_BUTTON_DPAD_LEFT)) return 7;
    if (SDL_GetGamepadAxis(g, SDL_GAMEPAD_AXIS_LEFT_TRIGGER) > 8000) return 8;
    if (SDL_GetGamepadAxis(g, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER) > 8000) return 9;
    if (SDL_GetGamepadButton(g, SDL_GAMEPAD_BUTTON_LEFT_SHOULDER)) return 10;
    if (SDL_GetGamepadButton(g, SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER)) return 11;
    if (SDL_GetGamepadButton(g, SDL_GAMEPAD_BUTTON_NORTH)) return 12;
    if (SDL_GetGamepadButton(g, SDL_GAMEPAD_BUTTON_EAST)) return 13;
    if (SDL_GetGamepadButton(g, SDL_GAMEPAD_BUTTON_SOUTH)) return 14;
    if (SDL_GetGamepadButton(g, SDL_GAMEPAD_BUTTON_WEST)) return 15;
    return -1;
}

void persist_ini(const char* key, const char* value)
{
    const char* path = dod3_settings_path();
    if (!path || !*path) return;
    dod3::ini_write(std::filesystem::u8path(path), { { key, value } });
}

void start_pad_assets();

void set_open(bool on)
{
    const bool was = g_open.exchange(on);
    if (was == on) return;
    g_toggle_lock_us = dod3_now_us() + 200000;
    g_capture = -1;
    g_pad_prev = pad_bits();   /* a button already held does not also change tabs */
    g_circle_prev = (g_pad_prev & kCircle) != 0;
    g_cross_prev = (g_pad_prev & kCross) != 0;
    g_nav = kNavTabs;
    g_pad_section = 0;
    g_circle_tap_us = 0;
    g_exit_ask = false;
    g_apply_ask = false;
    g_exit_choice = 1;
    g_edit = false;
    g_chord_prev = false;
    g_focus_tab = -1;
    if (on) {
        g_tab = kStatus;
        g_tab_req = kStatus;
    }
    fprintf(stderr, "[home] overlay %s\n", on ? "open" : "closed");
    if (on) start_pad_assets();
}

void toggle()
{
    if (dod3_now_us() < g_toggle_lock_us) return;
    set_open(!g_open.load());
}

const char* family_name(int kind)
{
    switch (kind) {
    case 1: return "Xbox";
    case 2: return "PS3";
    case 3: return "PS4";
    case 4: return "PS5";
    case 5: return "Switch";
    case 6: return tr("Other");
    default: return tr("Keyboard");
    }
}

/* The header names the pad that is plugged in. cellPad_host_kind() reports
 * the keyboard while that was the last device touched, even with a pad still
 * connected and reporting a battery. */
int connected_family()
{
    SDL_Gamepad* g = pad0();
    if (!g) return 0;
    switch (SDL_GetGamepadType(g)) {
    case SDL_GAMEPAD_TYPE_PS5: return 4;
    case SDL_GAMEPAD_TYPE_PS4: return 3;
    case SDL_GAMEPAD_TYPE_PS3: return 2;
    case SDL_GAMEPAD_TYPE_XBOX360:
    case SDL_GAMEPAD_TYPE_XBOXONE: return 1;
    case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_PRO:
    case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_LEFT:
    case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_RIGHT:
    case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_PAIR: return 5;
    default: return 6;
    }
}

const char* battery_text(char* buf, size_t n)
{
    SDL_Gamepad* g = pad0();
    if (!g) {
        snprintf(buf, n, "%s", tr("No controller"));
        return buf;
    }
    int pct = -1;
    const SDL_PowerState st = SDL_GetGamepadPowerInfo(g, &pct);
    switch (st) {
    case SDL_POWERSTATE_ON_BATTERY:
        if (pct >= 0) snprintf(buf, n, "%s %d%%", tr("Battery"), pct);
        else snprintf(buf, n, "%s", tr("On battery"));
        break;
    case SDL_POWERSTATE_CHARGING:
        if (pct >= 0) snprintf(buf, n, "%s %d%%", tr("Charging"), pct);
        else snprintf(buf, n, "%s", tr("Charging"));
        break;
    case SDL_POWERSTATE_CHARGED:
        snprintf(buf, n, "%s", tr("Charged"));
        break;
    case SDL_POWERSTATE_NO_BATTERY:
        snprintf(buf, n, "%s", tr("Wired"));
        break;
    default:
        snprintf(buf, n, "%s", tr("Battery unknown"));
        break;
    }
    return buf;
}

const char* renderer_name(int api)
{
    if (api == RSX_OVERLAY_D3D12) return "D3D12";
    if (api == RSX_OVERLAY_VULKAN) return "Vulkan";
    if (api == RSX_OVERLAY_METAL) return "Metal";
    return tr("Unknown");
}

const char* upscaler_name(int mode)
{
    switch (mode) {
    case RSX_UPSCALE_FSR1: return "FSR 1";
    case RSX_UPSCALE_TAA: return "TAA";
    case RSX_UPSCALE_SGSR2: return "SGSR 2";
    case RSX_UPSCALE_FSR3: return "FSR 3";
    case RSX_UPSCALE_XESS: return "XeSS";
    case RSX_UPSCALE_DLSS: return "DLSS";
    default: return tr("Off");
    }
}

void apply_cheat(int i, bool on)
{
    dod3_cheat_set(kCheatKeys[i], on);
    dod3_setenv(kCheatKeys[i], on ? "1" : "0", 1);
    persist_ini(kCheatKeys[i], on ? "1" : nullptr);
    if (on) dod3_achievements_casual_cheats();
}

void save_touch(int family, int button)
{
    if (family != 3 && family != 4) return;
    dod3pad::set_touch_dup(family, button);
    const char* key = dod3pad::touch_keys[family];
    if (button < 0) {
        dod3_unsetenv(key);
        persist_ini(key, nullptr);
    } else {
        dod3_setenv(key, dod3pad::buttons[button], 1);
        persist_ini(key, dod3pad::buttons[button]);
    }
}

void save_map(int family, const dod3pad::Map& map)
{
    if (family < 1 || family > 5) return;
    dod3pad::store(family, map);
    const std::string pairs = map.save();
    const char* value = pairs.empty() ? nullptr : pairs.c_str();
    if (value) dod3_setenv(dod3pad::keys[family], value, 1);
    else dod3_unsetenv(dod3pad::keys[family]);
    persist_ini(dod3pad::keys[family], value);
    dod3_prompts_invalidate();
}

bool overlay_mouse(const rsx_overlay_frame* f, float* mx, float* my, bool* lmb, bool* rmb)
{
#ifdef _WIN32
    HWND fg = GetForegroundWindow();
    DWORD pid = 0;
    if (fg) GetWindowThreadProcessId(fg, &pid);
    if (!fg || pid != GetCurrentProcessId()) return false;
    if (!g_prev_interactive) PostMessageA(fg, WM_SETCURSOR, (WPARAM)fg, MAKELPARAM(HTCLIENT, WM_MOUSEMOVE));
    POINT pt{};
    RECT rc{};
    GetCursorPos(&pt);
    ScreenToClient(fg, &pt);
    GetClientRect(fg, &rc);
    const float cw = (float)std::max<LONG>(1, rc.right - rc.left);
    const float ch = (float)std::max<LONG>(1, rc.bottom - rc.top);
    *mx = (float)pt.x * (float)f->width / cw;
    *my = (float)pt.y * (float)f->height / ch;
    *lmb = (GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0;
    *rmb = (GetAsyncKeyState(VK_RBUTTON) & 0x8000) != 0;
    return true;
#elif defined(__APPLE__)
    float x = 0.0f, y = 0.0f;
    unsigned b = 0;
    if (!rsx_metal_backend_cursor(&x, &y, &b)) return false;
    *mx = x * (float)f->width;
    *my = y * (float)f->height;
    *lmb = (b & 1u) != 0;
    *rmb = (b & 2u) != 0;
    return true;
#else
    float x = 0.0f, y = 0.0f;
    unsigned b = 0;
    if (!rsx_vulkan_engine_cursor(&x, &y, &b)) return false;
    g_draw_cursor = true;
    *mx = x * (float)f->width;
    *my = y * (float)f->height;
    *lmb = (b & 1u) != 0;
    *rmb = (b & 2u) != 0;
    return true;
#endif
}

void feed_key(ImGuiIO& io, ImGuiKey key, const char* name)
{
    io.AddKeyEvent(key, key_named(name));
}

void leave_edit(bool keep)
{
    if (g_edit && !keep) {
        save_map(g_family, g_edit_snap);
        save_touch(g_family, g_touch_snap);
    }
    g_edit = false;
    g_apply_ask = false;
    g_capture = -1;
    g_capture_touch = 0;
    g_confirm_hold = true;
    g_focus_tab = -1;
    ImGui::SetNavID(0, ImGuiNavLayer_Main, 0, ImRect());
    ImGui::SetNavCursorVisible(false);
}

void request_tab(int tab)
{
    if (tab < 0 || tab >= kTabs) return;
    if (g_edit) {
        g_exit_ask = true;
        g_exit_choice = 1;
        g_confirm_hold = true;
        g_tab_after_edit = tab;
        return;
    }
    g_tab = tab;
    g_tab_req = g_tab;
    g_nav = kNavTabs;
    g_focus_tab = -1;
    g_circle_tap_us = 0;
    g_apply_ask = false;
}

const int kTabOrder[kTabs] = { kCheats, kAchievements, kStatus, kController, kActions };

int tab_order_index(int tab)
{
    for (int i = 0; i < kTabs; i++)
        if (kTabOrder[i] == tab) return i;
    return 0;
}

void step_tab(int dir)
{
    const int next = (tab_order_index(g_tab) + dir + kTabs) % kTabs;
    request_tab(kTabOrder[next]);
}

void enter_category()
{
    g_circle_tap_us = 0;
    g_confirm_hold = true;
    /* Status is a passive readout. Cross and click stay on the tab bar. */
    if (g_tab == kStatus) return;
    if (g_tab == kController) {
        g_nav = kNavGamepadActive;
        g_focus_tab = -1;
        g_edit = false;
    } else {
        g_nav = kNavCategory;
        g_focus_tab = g_tab;
    }
}

void begin_edit()
{
    g_edit_snap = dod3pad::live(g_family);
    g_touch_snap = dod3pad::touch_dup(g_family);
    g_edit = true;
    g_focus_tab = kController;
    g_capture = -1;
}

bool edit_changed()
{
    return dod3pad::live(g_family).physical != g_edit_snap.physical || dod3pad::touch_dup(g_family) != g_touch_snap;
}

void ask_apply()
{
    if (!edit_changed()) {
        leave_edit(true);
        return;
    }
    g_apply_ask = true;
    g_exit_choice = 0;
    g_confirm_hold = true;
    g_capture = -1;
}

int prompt_family();
int sdl_family();

int shown_family()
{
    const int chosen = prompt_family();
    return chosen ? chosen : sdl_family();
}

const char* shoulder_left(int family)
{
    if (family == 1) return "LB";
    if (family == 5) return "L";
    return "L1";
}

const char* shoulder_right(int family)
{
    if (family == 1) return "RB";
    if (family == 5) return "R";
    return "R1";
}

const char* nav_footer()
{
    const int family = g_family >= 1 && g_family <= 5 ? g_family : shown_family();
    if (g_exit_ask || g_apply_ask) {
        if (family == 1) return tr("Left / Right: choose | A: confirm | B: cancel");
        if (family == 5) return tr("Left / Right: choose | B: confirm | A: cancel");
        return tr("Left / Right: choose | X: confirm | O: cancel");
    }
    if (g_nav == kNavGamepadActive && g_edit) {
        if (family == 1) return tr("A: remap | Y + Up: finish | B x2: exit");
        if (family == 5) return tr("B: remap | X + Up: finish | A x2: exit");
        return tr("X: remap | Triangle + Up: finish | O x2: exit");
    }
    if (g_nav == kNavGamepadActive) {
        if (family == 1) return tr("Test the buttons | Y + Up: edit | B x2: exit");
        if (family == 5) return tr("Test the buttons | X + Up: edit | A x2: exit");
        return tr("Test the buttons | Triangle + Up: edit | O x2: exit");
    }
    if (g_circle_tap_us && dod3_now_us() - g_circle_tap_us < 550000) {
        if (g_nav == kNavGamepadActive) {
            if (family == 1) return tr("Press B again to leave the Gamepad category");
            if (family == 5) return tr("Press A again to leave the Gamepad category");
            return tr("Press Circle again to leave the Gamepad category");
        }
        if (family == 1) return tr("Press B again to return to the tabs");
        if (family == 5) return tr("Press A again to return to the tabs");
        return tr("Press Circle again to return to the tabs");
    }
    if (g_nav == kNavTabs) {
        if (family == 1) return tr("LB / RB: tabs | A: enter | B: close");
        if (family == 5) return tr("L / R: tabs | B: enter | A: close");
        return tr("L1 / R1: tabs | X: enter | O: close");
    }
    if (g_nav == kNavGamepadActive) return tr("X: remap | O x2: exit");
    if (family == 1) return tr("A: select | B x2: tabs");
    if (family == 5) return tr("B: select | A x2: tabs");
    return tr("X: select | O x2: tabs");
}

bool circle_double()
{
    const uint64_t now = dod3_now_us();
    if (g_circle_tap_us && now - g_circle_tap_us <= 550000) {
        g_circle_tap_us = 0;
        return true;
    }
    g_circle_tap_us = now;
    return false;
}

constexpr ImU32 kCrimson = IM_COL32(222, 48, 62, 255);
constexpr ImU32 kCrimsonFill = IM_COL32(196, 30, 45, 56);

void focus_ring()
{
    const bool focused = ImGui::IsItemFocused();
    if (!focused && !ImGui::IsItemHovered()) return;
    const ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float pill = std::max(4.0f, (b.y - a.y) * 0.5f);
    if (focused) dl->AddRectFilled(a, b, kCrimsonFill, pill);
    dl->AddRect(a - ImVec2(3, 3), b + ImVec2(3, 3), focused ? kCrimson : IM_COL32(255, 255, 255, 80), pill + 3.0f, 0,
                focused ? 2.6f : 1.2f);
    if (focused && g_tab != kController) ImGui::SetScrollHereY(0.35f);
}

void take_focus(int tab)
{
    if (g_focus_tab != tab) return;
    ImGui::SetKeyboardFocusHere();
    g_focus_tab = -1;
}

bool nav_left_pressed()
{
    if (g_nav_left_edge) return true;
    if (ImGui::IsKeyPressed(ImGuiKey_GamepadDpadLeft, false)) return true;
    ImGuiContext* nav = ImGui::GetCurrentContext();
    return nav && nav->NavMoveSubmitted && nav->NavMoveDir == ImGuiDir_Left;
}

bool nav_right_pressed()
{
    if (g_nav_right_edge) return true;
    if (ImGui::IsKeyPressed(ImGuiKey_GamepadDpadRight, false)) return true;
    ImGuiContext* nav = ImGui::GetCurrentContext();
    return nav && nav->NavMoveSubmitted && nav->NavMoveDir == ImGuiDir_Right;
}

void overlay_cursor(bool open)
{
    static int saved_capture = -1;
    if (open) {
        if (saved_capture < 0) saved_capture = rsx_host_mouse_captured() ? 1 : 0;
        rsx_host_mouse_capture(0);
        rsx_host_mouse_free(RSX_MOUSE_FREE_SHOWN);
    } else if (saved_capture >= 0) {
        rsx_host_mouse_free(RSX_MOUSE_FREE_DEFAULT);
        if (saved_capture || dod3_kbm_mouse_look()) rsx_host_mouse_capture(1);
        saved_capture = -1;
    }
}

struct HwSample {
    bool ram_ok = false, disk_ok = false, cpu_ok = false, gpu_ok = false;
    bool cpu_pct_ok = false, gpu_pct_ok = false, ram_pct_ok = false;
    double ram_used = 0, ram_total = 0;
    int ram_pct = 0, disk_pct = 0, cpu_pct = 0, gpu_pct = 0;
    int cpu_c = 0, gpu_c = 0;
    uint64_t at_us = 0;
};
HwSample g_hw;

#if defined(__linux__)
bool read_int_file(const std::string& path, int* out)
{
    std::ifstream in(path);
    long v = 0;
    if (!(in >> v)) return false;
    *out = (int)v;
    return true;
}

int linux_cpu_temp()
{
    for (int i = 0; i < 8; i++) {
        int milli = 0;
        const std::string path = "/sys/class/thermal/thermal_zone" + std::to_string(i) + "/temp";
        if (read_int_file(path, &milli) && milli > 1000 && milli < 125000) return (milli + 500) / 1000;
    }
    return -1;
}

int linux_gpu_temp()
{
    for (int card = 0; card < 4; card++) {
        for (int hw = 0; hw < 4; hw++) {
            int milli = 0;
            const std::string path = "/sys/class/drm/card" + std::to_string(card) + "/device/hwmon/hwmon" +
                                     std::to_string(hw) + "/temp1_input";
            if (read_int_file(path, &milli) && milli > 1000 && milli < 125000) return (milli + 500) / 1000;
        }
    }
    return -1;
}

int linux_gpu_busy()
{
    for (int card = 0; card < 4; card++) {
        int busy = -1;
        const std::string path = "/sys/class/drm/card" + std::to_string(card) + "/device/gpu_busy_percent";
        if (read_int_file(path, &busy) && busy >= 0 && busy <= 100) return busy;
    }
    return -1;
}

bool linux_cpu_times(uint64_t* idle, uint64_t* total)
{
    std::ifstream in("/proc/stat");
    std::string cpu;
    uint64_t user = 0, nice = 0, system = 0, idle_t = 0, iowait = 0, irq = 0, softirq = 0, steal = 0;
    if (!(in >> cpu >> user >> nice >> system >> idle_t >> iowait >> irq >> softirq >> steal) || cpu != "cpu")
        return false;
    *idle = idle_t + iowait;
    *total = user + nice + system + idle_t + iowait + irq + softirq + steal;
    return *total > 0;
}

bool linux_disk_io_ticks(uint64_t* ticks)
{
    struct stat st {};
    if (stat(".", &st) != 0) return false;
    const unsigned maj = major(st.st_dev), min = minor(st.st_dev);
    std::ifstream in("/proc/diskstats");
    unsigned dmaj = 0, dmin = 0;
    std::string name;
    uint64_t fields[11] = {};
    uint64_t fallback = 0;
    bool have_fallback = false;
    while (in >> dmaj >> dmin >> name) {
        bool ok = true;
        for (int i = 0; i < 11; i++) {
            if (!(in >> fields[i])) {
                ok = false;
                break;
            }
        }
        if (!ok) break;
        /* fields[9] is io_ticks: milliseconds spent doing I/O. */
        if (dmaj == maj && dmin == min) {
            *ticks = fields[9];
            return true;
        }
        if (!have_fallback && dmin == 0) {
            fallback = fields[9];
            have_fallback = true;
        }
        in.ignore(256, '\n');
    }
    if (have_fallback) {
        *ticks = fallback;
        return true;
    }
    return false;
}
#endif

#ifdef _WIN32
struct NvmlUtilization {
    unsigned gpu;
    unsigned memory;
};

HMODULE g_nvml = nullptr;
bool g_nvml_tried = false;
void* g_nvml_dev = nullptr;
using NvmlInitFn = int (*)();
using NvmlHandleFn = int (*)(unsigned, void**);
using NvmlTempFn = int (*)(void*, int, unsigned*);
using NvmlUtilFn = int (*)(void*, NvmlUtilization*);
NvmlTempFn g_nvml_temp = nullptr;
NvmlUtilFn g_nvml_util = nullptr;

bool nvml_ready()
{
    if (g_nvml_tried) return g_nvml_dev != nullptr;
    g_nvml_tried = true;
    g_nvml = LoadLibraryA("nvml.dll");
    if (!g_nvml) return false;
    auto init = (NvmlInitFn)GetProcAddress(g_nvml, "nvmlInit_v2");
    auto handle = (NvmlHandleFn)GetProcAddress(g_nvml, "nvmlDeviceGetHandleByIndex_v2");
    g_nvml_temp = (NvmlTempFn)GetProcAddress(g_nvml, "nvmlDeviceGetTemperature");
    g_nvml_util = (NvmlUtilFn)GetProcAddress(g_nvml, "nvmlDeviceGetUtilizationRates");
    if (!init || !handle || init() != 0) return false;
    if (handle(0, &g_nvml_dev) != 0) g_nvml_dev = nullptr;
    return g_nvml_dev != nullptr;
}

int windows_gpu_temp()
{
    if (!nvml_ready() || !g_nvml_temp) return -1;
    unsigned c = 0;
    if (g_nvml_temp(g_nvml_dev, 0, &c) == 0 && c > 0 && c < 125) return (int)c;
    return -1;
}

int windows_gpu_busy()
{
    if (!nvml_ready() || !g_nvml_util) return -1;
    NvmlUtilization rates{};
    if (g_nvml_util(g_nvml_dev, &rates) != 0 || rates.gpu > 100) return -1;
    return (int)rates.gpu;
}

using PdhOpenFn = long (*)(const char*, uintptr_t, void**);
using PdhAddFn = long (*)(void*, const char*, uintptr_t, void**);
using PdhCollectFn = long (*)(void*);
struct PdhValue {
    unsigned status;
    double value;
};
using PdhGetFn = long (*)(void*, unsigned, unsigned*, PdhValue*);

void* g_pdh_query = nullptr;
void* g_pdh_counter = nullptr;
bool g_pdh_tried = false;
PdhCollectFn g_pdh_collect = nullptr;
PdhGetFn g_pdh_get = nullptr;
bool g_pdh_primed = false;

bool pdh_ready()
{
    if (g_pdh_tried) return g_pdh_query && g_pdh_counter;
    g_pdh_tried = true;
    HMODULE pdh = LoadLibraryA("pdh.dll");
    if (!pdh) return false;
    auto open = (PdhOpenFn)GetProcAddress(pdh, "PdhOpenQueryA");
    auto add = (PdhAddFn)GetProcAddress(pdh, "PdhAddCounterA");
    g_pdh_collect = (PdhCollectFn)GetProcAddress(pdh, "PdhCollectQueryData");
    g_pdh_get = (PdhGetFn)GetProcAddress(pdh, "PdhGetFormattedCounterValue");
    if (!open || !add || !g_pdh_collect || !g_pdh_get) return false;
    if (open(nullptr, 0, &g_pdh_query) != 0) return false;
    if (add(g_pdh_query, "\\PhysicalDisk(_Total)\\% Disk Time", 0, &g_pdh_counter) != 0) {
        g_pdh_counter = nullptr;
        return false;
    }
    g_pdh_collect(g_pdh_query);
    return true;
}

int windows_cpu_temp()
{
    /* PDH thermal zone, no admin prompt. Temperature is Kelvin. */
    HMODULE pdh = LoadLibraryA("pdh.dll");
    if (pdh) {
        using OpenFn = long (*)(const char*, uintptr_t, void**);
        using AddFn = long (*)(void*, const char*, uintptr_t, void**);
        using CollectFn = long (*)(void*);
        using GetFn = long (*)(void*, unsigned, unsigned*, PdhValue*);
        using CloseFn = long (*)(void*);
        auto open = (OpenFn)GetProcAddress(pdh, "PdhOpenQueryA");
        auto add = (AddFn)GetProcAddress(pdh, "PdhAddEnglishCounterA");
        auto collect = (CollectFn)GetProcAddress(pdh, "PdhCollectQueryData");
        auto get = (GetFn)GetProcAddress(pdh, "PdhGetFormattedCounterValue");
        auto close = (CloseFn)GetProcAddress(pdh, "PdhCloseQuery");
        void* query = nullptr;
        void* counter = nullptr;
        if (open && add && collect && get && open(nullptr, 0, &query) == 0) {
            if (add(query, "\\Thermal Zone Information(*)\\Temperature", 0, &counter) == 0) {
                collect(query);
                collect(query);
                PdhValue value{};
                unsigned type = 0;
                if (get(counter, 0x00000200, &type, &value) == 0) {
                    int c = (int)(value.value + 0.5);
                    if (c > 200) c -= 273;
                    if (c > 0 && c < 125) {
                        if (close) close(query);
                        return c;
                    }
                }
            }
            if (close) close(query);
        }
    }
    /* WMI thermal zones. MSAcpi reports tenths of a Kelvin. */
    HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    const bool uninit = SUCCEEDED(hr);
    IWbemLocator* loc = nullptr;
    if (SUCCEEDED(CoCreateInstance(CLSID_WbemLocator, nullptr, CLSCTX_INPROC_SERVER, IID_IWbemLocator, (void**)&loc)) && loc) {
        const wchar_t* spaces[] = { L"ROOT\\WMI", L"ROOT\\CIMV2" };
        const wchar_t* queries[] = {
            L"SELECT CurrentTemperature FROM MSAcpi_ThermalZoneTemperature",
            L"SELECT Temperature FROM Win32_PerfFormattedData_Counters_ThermalZoneInformation",
        };
        for (int q = 0; q < 2; q++) {
            IWbemServices* svc = nullptr;
            BSTR space = SysAllocString(spaces[q]);
            if (FAILED(loc->ConnectServer(space, nullptr, nullptr, nullptr, 0, nullptr, nullptr, &svc)) || !svc) {
                SysFreeString(space);
                continue;
            }
            SysFreeString(space);
            CoSetProxyBlanket(svc, RPC_C_AUTHN_WINNT, RPC_C_AUTHZ_NONE, nullptr, RPC_C_AUTHN_LEVEL_CALL,
                              RPC_C_IMP_LEVEL_IMPERSONATE, nullptr, EOAC_NONE);
            IEnumWbemClassObject* en = nullptr;
            BSTR lang = SysAllocString(L"WQL");
            BSTR query = SysAllocString(queries[q]);
            if (SUCCEEDED(svc->ExecQuery(lang, query, WBEM_FLAG_FORWARD_ONLY | WBEM_FLAG_RETURN_IMMEDIATELY, nullptr, &en)) && en) {
                IWbemClassObject* obj = nullptr;
                ULONG got = 0;
                if (en->Next(2000, 1, &obj, &got) == S_OK && obj) {
                    VARIANT v;
                    VariantInit(&v);
                    const wchar_t* field = q == 0 ? L"CurrentTemperature" : L"Temperature";
                    if (SUCCEEDED(obj->Get(field, 0, &v, nullptr, nullptr))) {
                        int raw = v.vt == VT_I4 ? v.lVal : v.vt == VT_UI4 ? (int)v.ulVal : 0;
                        int c = q == 0 ? raw / 10 - 273 : raw;
                        if (c > 200) c -= 273;
                        VariantClear(&v);
                        obj->Release();
                        en->Release();
                        svc->Release();
                        loc->Release();
                        if (uninit) CoUninitialize();
                        if (c > 0 && c < 125) return c;
                        continue;
                    }
                    VariantClear(&v);
                    obj->Release();
                }
                en->Release();
            }
            SysFreeString(lang);
            SysFreeString(query);
            svc->Release();
        }
        loc->Release();
    }
    if (uninit) CoUninitialize();
    return -1;
}

int windows_disk_busy()
{
    if (!pdh_ready()) return -1;
    if (g_pdh_collect(g_pdh_query) != 0) return -1;
    if (!g_pdh_primed) {
        g_pdh_primed = true;
        return -1;
    }
    PdhValue value{};
    unsigned type = 0;
    /* PDH_FMT_DOUBLE */
    if (g_pdh_get(g_pdh_counter, 0x00000200, &type, &value) != 0) return -1;
    int pct = (int)(value.value + 0.5);
    if (pct < 0) pct = 0;
    if (pct > 100) pct = 100;
    return pct;
}

uint64_t filetime_u64(const FILETIME& ft)
{
    return ((uint64_t)ft.dwHighDateTime << 32) | ft.dwLowDateTime;
}

bool windows_cpu_times(uint64_t* idle, uint64_t* total)
{
    FILETIME idle_ft{}, kernel_ft{}, user_ft{};
    if (!GetSystemTimes(&idle_ft, &kernel_ft, &user_ft)) return false;
    *idle = filetime_u64(idle_ft);
    *total = filetime_u64(kernel_ft) + filetime_u64(user_ft);
    return *total > 0;
}
#endif

int g_cpu_pct_prev_ok = 0;
uint64_t g_cpu_idle_prev = 0, g_cpu_total_prev = 0;
int g_disk_ticks_prev_ok = 0;
uint64_t g_disk_ticks_prev = 0, g_disk_at_us = 0;

int sample_cpu_pct()
{
    uint64_t idle = 0, total = 0;
#ifdef _WIN32
    if (!windows_cpu_times(&idle, &total)) return -1;
#elif defined(__linux__)
    if (!linux_cpu_times(&idle, &total)) return -1;
#else
    return -1;
#endif
    int pct = -1;
    if (g_cpu_pct_prev_ok && total > g_cpu_total_prev) {
        const uint64_t didle = idle - g_cpu_idle_prev;
        const uint64_t dtotal = total - g_cpu_total_prev;
        if (dtotal > 0) {
            const uint64_t busy = dtotal > didle ? dtotal - didle : 0;
            pct = (int)((busy * 100 + dtotal / 2) / dtotal);
            if (pct < 0) pct = 0;
            if (pct > 100) pct = 100;
        }
    }
    g_cpu_idle_prev = idle;
    g_cpu_total_prev = total;
    g_cpu_pct_prev_ok = 1;
    return pct;
}

int sample_disk_pct(uint64_t now)
{
#ifdef _WIN32
    (void)now;
    return windows_disk_busy();
#elif defined(__linux__)
    uint64_t ticks = 0;
    if (!linux_disk_io_ticks(&ticks)) return -1;
    int pct = -1;
    if (g_disk_ticks_prev_ok && now > g_disk_at_us) {
        const uint64_t dt_ms = (now - g_disk_at_us) / 1000;
        if (dt_ms > 0) {
            const uint64_t dticks = ticks >= g_disk_ticks_prev ? ticks - g_disk_ticks_prev : 0;
            pct = (int)((dticks * 100 + dt_ms / 2) / dt_ms);
            if (pct < 0) pct = 0;
            if (pct > 100) pct = 100;
        }
    }
    g_disk_ticks_prev = ticks;
    g_disk_at_us = now;
    g_disk_ticks_prev_ok = 1;
    return pct;
#else
    (void)now;
    return -1;
#endif
}

void poll_hardware()
{
    const uint64_t now = dod3_now_us();
    if (g_hw.at_us && now - g_hw.at_us < 1800000) return;
    g_hw.at_us = now;
    g_hw.ram_ok = g_hw.disk_ok = g_hw.cpu_ok = g_hw.gpu_ok = false;
    g_hw.ram_pct_ok = g_hw.cpu_pct_ok = g_hw.gpu_pct_ok = false;
#ifdef _WIN32
    MEMORYSTATUSEX mem{};
    mem.dwLength = sizeof mem;
    if (GlobalMemoryStatusEx(&mem) && mem.ullTotalPhys) {
        g_hw.ram_total = mem.ullTotalPhys / (1024.0 * 1024.0 * 1024.0);
        g_hw.ram_used = (mem.ullTotalPhys - mem.ullAvailPhys) / (1024.0 * 1024.0 * 1024.0);
        g_hw.ram_pct = (int)mem.dwMemoryLoad;
        g_hw.ram_ok = true;
        g_hw.ram_pct_ok = true;
    }
    const int gpu = windows_gpu_temp();
    if (gpu > 0) {
        g_hw.gpu_c = gpu;
        g_hw.gpu_ok = true;
    }
    const int gpu_pct = windows_gpu_busy();
    if (gpu_pct >= 0) {
        g_hw.gpu_pct = gpu_pct;
        g_hw.gpu_pct_ok = true;
    }
    const int cpu = windows_cpu_temp();
    if (cpu > 0) {
        g_hw.cpu_c = cpu;
        g_hw.cpu_ok = true;
    }
#elif defined(__linux__)
    std::ifstream mem("/proc/meminfo");
    std::string key;
    long kb = 0, total_kb = 0, avail_kb = 0;
    std::string unit;
    while (mem >> key >> kb >> unit) {
        if (key == "MemTotal:") total_kb = kb;
        if (key == "MemAvailable:") avail_kb = kb;
    }
    if (total_kb > 0) {
        g_hw.ram_total = total_kb / (1024.0 * 1024.0);
        g_hw.ram_used = (total_kb - avail_kb) / (1024.0 * 1024.0);
        g_hw.ram_pct = (int)(((total_kb - avail_kb) * 100 + total_kb / 2) / total_kb);
        if (g_hw.ram_pct < 0) g_hw.ram_pct = 0;
        if (g_hw.ram_pct > 100) g_hw.ram_pct = 100;
        g_hw.ram_ok = true;
        g_hw.ram_pct_ok = true;
    }
    const int cpu = linux_cpu_temp();
    if (cpu > 0) {
        g_hw.cpu_c = cpu;
        g_hw.cpu_ok = true;
    }
    const int gpu = linux_gpu_temp();
    if (gpu > 0) {
        g_hw.gpu_c = gpu;
        g_hw.gpu_ok = true;
    }
    const int gpu_pct = linux_gpu_busy();
    if (gpu_pct >= 0) {
        g_hw.gpu_pct = gpu_pct;
        g_hw.gpu_pct_ok = true;
    }
#endif
    const int cpu_pct = sample_cpu_pct();
    if (cpu_pct >= 0) {
        g_hw.cpu_pct = cpu_pct;
        g_hw.cpu_pct_ok = true;
    }
    const int disk_pct = sample_disk_pct(now);
    if (disk_pct >= 0) {
        g_hw.disk_pct = disk_pct;
        g_hw.disk_ok = true;
    }
}

ImTextureData* pad_texture(int family, int* w, int* h);

void draw_status(const Fonts& fonts, float s, int api)
{
    auto px = [s](float v) { return v * s; };
    ImGui::PushFont(fonts.regular, px(14));
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    const float avail_w = ImGui::GetContentRegionAvail().x;

    const int kind = connected_family();
    ImGui::SetCursorScreenPos(origin);
    ImGui::Text("%s: %s", tr("Gamepad"), family_name(kind));
    char bat[64];
    battery_text(bat, sizeof bat);
    const char* bat_value = bat;
    if (!strncmp(bat, tr("Battery"), strlen(tr("Battery")))) {
        bat_value = bat + strlen(tr("Battery"));
        while (*bat_value == ' ') bat_value++;
    }
    ImGui::Text("%s  %s", tr("Battery"), bat_value);
    ImGui::Text("%s  %s", tr("Renderer"), renderer_name(api));
    ImGui::Text("%s  %s", tr("Upscaler"), upscaler_name(rsx_upscale_mode()));

    float fps = 0, ms = 0, worst = 0;
    dod3_overlay_perf_stats(&fps, &ms, &worst);
    poll_hardware();
    const char* na = tr("n/a");
    char perf[512];
    int n = std::snprintf(perf, sizeof perf, "%s  %.0f\n%s  %.1f %s\n%s  %.1f %s\n",
                          tr("FPS"), fps, tr("Frame time"), ms, tr("ms"), tr("Worst frame"), worst, tr("ms"));
    if (g_hw.ram_ok && g_hw.ram_pct_ok)
        n += std::snprintf(perf + n, sizeof perf - (size_t)n, "%s  %d%%\n", tr("RAM"), g_hw.ram_pct);
    else
        n += std::snprintf(perf + n, sizeof perf - (size_t)n, "%s  %s\n", tr("RAM"), na);
    if (g_hw.disk_ok)
        n += std::snprintf(perf + n, sizeof perf - (size_t)n, "%s  %d%%\n", tr("Disk"), g_hw.disk_pct);
    else
        n += std::snprintf(perf + n, sizeof perf - (size_t)n, "%s  %s\n", tr("Disk"), na);
    if (g_hw.gpu_ok && g_hw.gpu_pct_ok)
        n += std::snprintf(perf + n, sizeof perf - (size_t)n, "%s: %d %s %d%%\n", tr("GPU"), g_hw.gpu_c, tr("C"), g_hw.gpu_pct);
    else if (g_hw.gpu_ok)
        n += std::snprintf(perf + n, sizeof perf - (size_t)n, "%s: %d %s\n", tr("GPU"), g_hw.gpu_c, tr("C"));
    else if (g_hw.gpu_pct_ok)
        n += std::snprintf(perf + n, sizeof perf - (size_t)n, "%s: %d%%\n", tr("GPU"), g_hw.gpu_pct);
    else
        n += std::snprintf(perf + n, sizeof perf - (size_t)n, "%s: %s\n", tr("GPU"), na);
    if (g_hw.cpu_ok && g_hw.cpu_pct_ok)
        std::snprintf(perf + n, sizeof perf - (size_t)n, "%s: %d %s %d%%", tr("CPU"), g_hw.cpu_c, tr("C"), g_hw.cpu_pct);
    else if (g_hw.cpu_ok)
        std::snprintf(perf + n, sizeof perf - (size_t)n, "%s: %d %s", tr("CPU"), g_hw.cpu_c, tr("C"));
    else if (g_hw.cpu_pct_ok)
        std::snprintf(perf + n, sizeof perf - (size_t)n, "%s: %d%%", tr("CPU"), g_hw.cpu_pct);
    else
        std::snprintf(perf + n, sizeof perf - (size_t)n, "%s: %s", tr("CPU"), na);
    const ImVec2 perf_sz = ImGui::CalcTextSize(perf);
    ImGui::SetCursorScreenPos(ImVec2(origin.x + avail_w - perf_sz.x, origin.y));
    ImGui::TextUnformatted(perf);
    ImGui::PopFont();
}

bool g_cheats_warmed = false;
bool g_cheats_drawn = false;

/* ImGui 1.92 rasterizes a glyph the first time it is drawn. The Cheats tab
 * is the first place several Russian lines appear, so warm those glyphs on
 * the first overlay frame instead of on the tab switch. */
void warm_cheats(const Fonts& fonts, float s)
{
    if (g_cheats_warmed) return;
    /* ImGui 1.92 PushFont rasterizes through the current atlas. That is only
     * valid inside NewFrame/EndFrame, after the backend has a context. */
    ImGuiContext* ctx = ImGui::GetCurrentContext();
    if (!ctx || !ctx->WithinFrameScope || !fonts.regular || !ImGui::GetIO().Fonts) {
        std::fprintf(stderr, "[overlay] cheats warm skipped: imgui frame not ready\n");
        return;
    }
    g_cheats_warmed = true;
    std::fprintf(stderr, "[overlay] cheats warm begin\n");
    const auto t0 = std::chrono::steady_clock::now();
    auto px = [s](float v) { return v * s; };
    ImGui::PushFont(fonts.regular, px(13.5f));
    ImGui::CalcTextSize(tr("These apply immediately and are saved to dod3.ini. Turning any cheat on marks this session Casual."));
    for (int i = 0; i < 6; i++) {
        (void)dod3_cheat_enabled(kCheatKeys[i]);
        ImGui::CalcTextSize(tr(kCheatLabels[i]));
        ImGui::CalcTextSize(tr(kCheatDescs[i]));
    }
    ImGui::PopFont();
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    std::fprintf(stderr, "[overlay] cheats warm %.1f ms\n", ms);
}

void draw_cheats(const Fonts& fonts, float s)
{
    const auto t0 = std::chrono::steady_clock::now();
    auto px = [s](float v) { return v * s; };
    ImGui::PushFont(fonts.regular, px(13.5f));
    ImGui::Indent(px(8));
    ImGui::TextWrapped("%s", tr("These apply immediately and are saved to dod3.ini. Turning any cheat on marks this session Casual."));
    ImGui::Spacing();
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, px(12));
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(px(10), px(6)));
    for (int i = 0; i < 6; i++) {
        bool on = dod3_cheat_enabled(kCheatKeys[i]);
        ImGui::PushID(i);
        if (i == 0) take_focus(kCheats);
        if (ImGui::Checkbox(tr(kCheatLabels[i]), &on)) apply_cheat(i, on);
        {
            const bool focused = ImGui::IsItemFocused();
            if (focused || ImGui::IsItemHovered()) {
                const ImVec2 a = ImGui::GetItemRectMin() - ImVec2(px(14), px(4));
                const ImVec2 b = ImGui::GetItemRectMax() + ImVec2(px(14), px(4));
                ImDrawList* cdl = ImGui::GetWindowDrawList();
                const float pill = (b.y - a.y) * 0.5f;
                if (focused) cdl->AddRectFilled(a, b, kCrimsonFill, pill);
                cdl->AddRect(a, b, focused ? kCrimson : IM_COL32(255, 255, 255, 80), pill, 0, focused ? 2.4f : 1.2f);
            }
        }
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.68f, 0.66f, 0.72f, 1));
        ImGui::TextWrapped("%s", tr(kCheatDescs[i]));
        ImGui::PopStyleColor();
        ImGui::Spacing();
        ImGui::PopID();
    }
    ImGui::PopStyleVar(2);
    ImGui::Unindent(px(8));
    ImGui::PopFont();
    if (!g_cheats_drawn) {
        g_cheats_drawn = true;
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        std::fprintf(stderr, "[overlay] cheats first draw %.1f ms\n", ms);
    }
}

struct Pt { float x, y; };

/* Centre and half-size on the sprite, in image UV. hw/hh are fractions of
 * image width and height. A circle uses hw as its radius in image widths.
 * Order: Select, L3, R3, Start, Up, Right, Down, Left, L2, R2, L1, R1,
 * North, East, South, West. */
struct Mark { float u, v, hw, hh; };

/* Seed points inside each button, measured on the front sprites. Masks are
 * flood-filled from these seeds so the highlight follows the PNG outline. */
const Mark kMark[6][16] = {
    {},
    {   /* Xbox */
        { 0.4431f, 0.3740f, 0.016f, 0.020f }, { 0.3013f, 0.3733f, 0.055f, 0.055f },
        { 0.5994f, 0.5295f, 0.055f, 0.055f }, { 0.5563f, 0.3740f, 0.016f, 0.020f },
        { 0.3974f, 0.5000f, 0.022f, 0.022f }, { 0.4300f, 0.5358f, 0.022f, 0.022f },
        { 0.3974f, 0.5720f, 0.022f, 0.022f }, { 0.3660f, 0.5358f, 0.022f, 0.022f },
        { 0.3023f, 0.2016f, 0.070f, 0.028f }, { 0.6966f, 0.2016f, 0.070f, 0.028f },
        { 0.3023f, 0.2016f, 0.070f, 0.028f }, { 0.6966f, 0.2016f, 0.070f, 0.028f },
        { 0.6971f, 0.3045f, 0.024f, 0.024f }, { 0.7497f, 0.3754f, 0.024f, 0.024f },
        { 0.6971f, 0.4464f, 0.024f, 0.024f }, { 0.6445f, 0.3754f, 0.024f, 0.024f },
    },
    {   /* PS3 */
        { 0.4314f, 0.3957f, 0.018f, 0.014f }, { 0.3883f, 0.5355f, 0.053f, 0.053f },
        { 0.6112f, 0.5355f, 0.053f, 0.053f }, { 0.5644f, 0.3957f, 0.018f, 0.014f },
        { 0.2798f, 0.3447f, 0.020f, 0.028f }, { 0.3176f, 0.3957f, 0.022f, 0.024f },
        { 0.2793f, 0.4461f, 0.020f, 0.028f }, { 0.2420f, 0.3957f, 0.022f, 0.024f },
        { 0.2809f, 0.1858f, 0.040f, 0.010f }, { 0.7186f, 0.1858f, 0.040f, 0.010f },
        { 0.2793f, 0.2241f, 0.060f, 0.036f }, { 0.7202f, 0.2241f, 0.060f, 0.036f },
        { 0.7197f, 0.3191f, 0.024f, 0.024f }, { 0.7771f, 0.3957f, 0.024f, 0.024f },
        { 0.7197f, 0.4716f, 0.024f, 0.024f }, { 0.6622f, 0.3957f, 0.024f, 0.024f },
    },
    {   /* PS4 */
        { 0.3486f, 0.2782f, 0.012f, 0.026f }, { 0.3810f, 0.5174f, 0.064f, 0.064f },
        { 0.6180f, 0.5174f, 0.064f, 0.064f }, { 0.6509f, 0.2782f, 0.012f, 0.026f },
        { 0.2699f, 0.3293f, 0.020f, 0.030f }, { 0.3077f, 0.3797f, 0.024f, 0.024f },
        { 0.2694f, 0.4308f, 0.020f, 0.030f }, { 0.2317f, 0.3797f, 0.024f, 0.024f },
        { 0.2726f, 0.2016f, 0.028f, 0.008f }, { 0.7274f, 0.2016f, 0.028f, 0.008f },
        { 0.2763f, 0.2115f, 0.044f, 0.012f }, { 0.7232f, 0.2115f, 0.044f, 0.012f },
        { 0.7295f, 0.3087f, 0.023f, 0.023f }, { 0.7821f, 0.3797f, 0.023f, 0.023f },
        { 0.7295f, 0.4507f, 0.023f, 0.023f }, { 0.6769f, 0.3797f, 0.023f, 0.023f },
    },
    {   /* PS5 */
        { 0.3261f, 0.2773f, 0.012f, 0.022f }, { 0.3809f, 0.5170f, 0.055f, 0.055f },
        { 0.6181f, 0.5170f, 0.055f, 0.055f }, { 0.6729f, 0.2773f, 0.012f, 0.022f },
        { 0.2686f, 0.3284f, 0.020f, 0.028f }, { 0.3074f, 0.3801f, 0.022f, 0.022f },
        { 0.2686f, 0.4319f, 0.020f, 0.028f }, { 0.2298f, 0.3801f, 0.022f, 0.022f },
        { 0.2676f, 0.2085f, 0.044f, 0.014f }, { 0.7324f, 0.2085f, 0.044f, 0.014f },
        { 0.2691f, 0.2199f, 0.048f, 0.018f }, { 0.7298f, 0.2199f, 0.048f, 0.018f },
        { 0.7293f, 0.3085f, 0.022f, 0.022f }, { 0.7824f, 0.3801f, 0.022f, 0.022f },
        { 0.7293f, 0.4511f, 0.022f, 0.022f }, { 0.6771f, 0.3801f, 0.022f, 0.022f },
    },
    {   /* Switch */
        { 0.4090f, 0.3043f, 0.016f, 0.016f }, { 0.2995f, 0.3759f, 0.065f, 0.065f },
        { 0.5979f, 0.5113f, 0.065f, 0.065f }, { 0.5894f, 0.3050f, 0.016f, 0.016f },
        { 0.3888f, 0.4700f, 0.020f, 0.020f }, { 0.4300f, 0.5121f, 0.020f, 0.020f },
        { 0.3888f, 0.5540f, 0.020f, 0.020f }, { 0.3480f, 0.5121f, 0.020f, 0.020f },
        { 0.3027f, 0.1972f, 0.080f, 0.030f }, { 0.6968f, 0.1972f, 0.080f, 0.030f },
        { 0.3027f, 0.1972f, 0.080f, 0.030f }, { 0.6968f, 0.1972f, 0.080f, 0.030f },
        { 0.6973f, 0.3071f, 0.022f, 0.022f }, { 0.7495f, 0.3766f, 0.022f, 0.022f },
        { 0.6973f, 0.4454f, 0.022f, 0.022f }, { 0.6452f, 0.3766f, 0.022f, 0.022f },
    },
};

/* Top-view seeds after the loaded sprite is flipped horizontally: L2, L1, R2, R1.
 * L* stay on the left half and R* stay on the right half. Extra seeds cover
 * Xbox trigger shells and the split wrap-around bumper bars. A zero seed is unused. */
const float kTopSeed[6][4][2] = {
    {},
    { { 0.2810f, 0.3830f }, { 0.3060f, 0.6400f }, { 0.7190f, 0.3830f }, { 0.6930f, 0.6400f } },
    { { 0.2690f, 0.3570f }, { 0.2690f, 0.6390f }, { 0.7300f, 0.3570f }, { 0.7310f, 0.6390f } },
    { { 0.2710f, 0.3040f }, { 0.2660f, 0.5860f }, { 0.7270f, 0.3010f }, { 0.7340f, 0.5860f } },
    { { 0.2710f, 0.3180f }, { 0.2660f, 0.6120f }, { 0.7260f, 0.3150f }, { 0.7330f, 0.6120f } },
    { { 0.2690f, 0.3860f }, { 0.2990f, 0.6500f }, { 0.7310f, 0.3860f }, { 0.7010f, 0.6500f } },
};
const float kTopSeedB[6][4][2] = {
    {},
    { { 0.2543f, 0.3808f }, { 0.3320f, 0.5500f }, { 0.7453f, 0.3808f }, { 0.6680f, 0.5500f } },
    {}, {}, {}, {},
};
const float kTopSeedC[6][4][2] = {
    {},
    { { 0, 0 }, { 0.3220f, 0.7280f }, { 0, 0 }, { 0.6780f, 0.7280f } },
    {}, {}, {}, {},
};
const float kTouchSeed[6][2] = { {}, {}, {}, { 0.4995f, 0.3600f }, { 0.5000f, 0.3600f }, {} };

/* Stick socket and cap radii as fractions of the full front-sprite width. */
const float kStickR[6] = { 0, 0.055f, 0.053f, 0.064f, 0.055f, 0.065f };
const float kStickCap[6] = { 0, 0.026f, 0.030f, 0.025f, 0.026f, 0.028f };

Mark ctrl_mark(int family, int id)
{
    if (family < 1 || family > 5 || id < 0 || id > 15) return { 0.5f, 0.5f, 0.03f, 0.03f };
    return kMark[family][id];
}

ImVec2 mark_at(ImVec2 img_min, ImVec2 img_size, const Mark& m)
{
    return ImVec2(img_min.x + m.u * img_size.x, img_min.y + m.v * img_size.y);
}

struct PadTex {
    ImTextureData* tex = nullptr;
    std::vector<uint8_t> cpu;
    int w = 0, h = 0;
    bool tried = false;
};
PadTex g_pad_tex[6];
std::atomic<bool> g_pad_cpu_build{false};
std::atomic<int> g_pad_cpu_state{0}; /* 0 idle, 1 building, 2 ready */
std::atomic<int> g_pad_families_done{0};
std::atomic<bool> g_pad_generating{false};
bool g_pad_uploaded[6] = {};
std::chrono::steady_clock::time_point g_assets_t0{};
bool g_assets_done_logged = false;

uint8_t* pad_pixels(PadTex& t)
{
    if (t.tex && t.tex->Pixels) return t.tex->Pixels;
    if (!t.cpu.empty()) return t.cpu.data();
    return nullptr;
}

void pad_mark_dirty(PadTex& t)
{
    if (t.tex && t.tex->Status == ImTextureStatus_OK) t.tex->SetStatus(ImTextureStatus_WantUpdates);
}

void store_pad_tex(PadTex& out, std::vector<uint8_t>& rgba, int w, int h)
{
    out.w = w;
    out.h = h;
    out.tried = true;
    if (g_pad_cpu_build.load(std::memory_order_relaxed)) {
        /* Copy. The top-sprite path keeps reading rgba after this returns:
         * content_uv, the shoulder masks, and the lightbar fallback all use it.
         * swap() left that vector empty, and the next alpha read was address 3. */
        out.cpu = rgba;
        out.tex = nullptr;
        return;
    }
    out.tex = art_texture(rgba, w, h);
}

const unsigned char* pad_png(int family, size_t* n)
{
    if (n) *n = 0;
    if (!n || family < 1 || family > 5) return nullptr;
    switch (family) {
    case 1: *n = sizeof kPadPng_xbox; return kPadPng_xbox;
    case 2: *n = sizeof kPadPng_ps3; return kPadPng_ps3;
    case 3: *n = sizeof kPadPng_ps4; return kPadPng_ps4;
    case 4: *n = sizeof kPadPng_ps5; return kPadPng_ps5;
    case 5: *n = sizeof kPadPng_switch; return kPadPng_switch;
    default: *n = 0; return nullptr;
    }
}

void make_body_fill(const std::vector<uint8_t>& rgba, int w, int h, PadTex& out);
extern PadTex g_pad_body[6];

void decode_pad_front(int family)
{
    if (family < 1 || family > 5) return;
    PadTex& t = g_pad_tex[family];
    if (t.tried) return;
    t.tried = true;
    size_t n = 0;
    const unsigned char* png = pad_png(family, &n);
    if (!png || !n) return;
    std::vector<uint8_t> file(png, png + n), rgba;
    if (dod3setup::png_rgba(file, &rgba, &t.w, &t.h) && t.w > 0 && t.h > 0) {
        store_pad_tex(t, rgba, t.w, t.h);
        make_body_fill(rgba, t.w, t.h, g_pad_body[family]);
    }
}

ImTextureData* pad_texture(int family, int* w, int* h)
{
    if (family < 1 || family > 5) return nullptr;
    PadTex& t = g_pad_tex[family];
    if (w) *w = t.w;
    if (h) *h = t.h;
    return t.tex;
}

PadTex g_pad_top[6];
PadTex g_pad_face[6];
PadTex g_front_mask[6][16];
PadTex g_top_mask[6][4];
PadTex g_touch_mask[6];
PadTex g_led_front[6];
PadTex g_led_top[6];
PadTex g_touch_cover[6];
PadTex g_ps5_l1_cover; /* dark DualSense L1 pixels redrawn over the sprite */
PadTex g_pad_body[6];
PadTex g_top_body[6];
float g_touch_box[6][4] = {}; /* x0, y0, x1, y1 of the touchpad layer, in sprite pixels */
float g_touch_trap[6][6] = {}; /* top y, bottom y, top left/right, bottom left/right */
bool g_masks_ready[6] = {};
float g_top_uv[6][4] = {};    /* u0, v0, u1, v1 of the visible top-view art */
float g_front_uv[6][4] = {};  /* u0, v0, u1, v1 of the visible front-view art */

const unsigned char* pad_touch_png(int family, size_t* n)
{
    if (n) *n = 0;
    if (!n || family < 1 || family > 5) return nullptr;
    switch (family) {
    case 3: *n = sizeof kPadPng_ps4_touch; return kPadPng_ps4_touch;
    case 4: *n = sizeof kPadPng_ps5_touch; return kPadPng_ps5_touch;
    default: *n = 0; return nullptr;
    }
}

const unsigned char* pad_led_png(int family, size_t* n)
{
    if (n) *n = 0;
    if (!n || family < 1 || family > 5) return nullptr;
    switch (family) {
    case 3: *n = sizeof kPadPng_ps4_led; return kPadPng_ps4_led;
    case 4: *n = sizeof kPadPng_ps5_led; return kPadPng_ps5_led;
    default: *n = 0; return nullptr;
    }
}

const unsigned char* pad_led_top_png(int family, size_t* n)
{
    if (n) *n = 0;
    if (!n || family < 1 || family > 5) return nullptr;
    switch (family) {
    case 3: *n = sizeof kPadPng_ps4_led_top; return kPadPng_ps4_led_top;
    case 4: *n = sizeof kPadPng_ps5_led_top; return kPadPng_ps5_led_top;
    default: *n = 0; return nullptr;
    }
}

const unsigned char* pad_top_png(int family, size_t* n)
{
    if (n) *n = 0;
    if (!n || family < 1 || family > 5) return nullptr;
    switch (family) {
    case 1: *n = sizeof kPadPng_xbox_top; return kPadPng_xbox_top;
    case 2: *n = sizeof kPadPng_ps3_top; return kPadPng_ps3_top;
    case 3: *n = sizeof kPadPng_ps4_top; return kPadPng_ps4_top;
    case 4: *n = sizeof kPadPng_ps5_top; return kPadPng_ps5_top;
    case 5: *n = sizeof kPadPng_switch_top; return kPadPng_switch_top;
    default: *n = 0; return nullptr;
    }
}

const unsigned char* pad_face_png(int family, size_t* n)
{
    if (n) *n = 0;
    if (!n || family < 1 || family > 5) return nullptr;
    switch (family) {
    case 1: *n = sizeof kPadPng_xbox_face; return kPadPng_xbox_face;
    case 2: *n = sizeof kPadPng_ps3_face; return kPadPng_ps3_face;
    case 3: *n = sizeof kPadPng_ps4_face; return kPadPng_ps4_face;
    case 4: *n = sizeof kPadPng_ps5_face; return kPadPng_ps5_face;
    case 5: *n = sizeof kPadPng_switch_face; return kPadPng_switch_face;
    default: *n = 0; return nullptr;
    }
}

void content_uv(const std::vector<uint8_t>& rgba, int w, int h, float* uv)
{
    if (w <= 0 || h <= 0 || (int)rgba.size() < w * h * 4) {
        std::fprintf(stderr, "[overlay] content_uv skipped: rgba %zu for %dx%d\n", rgba.size(), w, h);
        uv[0] = 0;
        uv[1] = 0;
        uv[2] = 1;
        uv[3] = 1;
        return;
    }
    int x0 = w, y0 = h, x1 = 0, y1 = 0;
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            const size_t i = ((size_t)y * w + x) * 4;
            if (rgba[i + 3] <= 20) continue;
            if (rgba[i] <= 20 && rgba[i + 1] <= 20 && rgba[i + 2] <= 20) continue;
            if (x < x0) x0 = x;
            if (y < y0) y0 = y;
            if (x > x1) x1 = x;
            if (y > y1) y1 = y;
        }
    }
    if (x1 < x0) {
        uv[0] = 0;
        uv[1] = 0;
        uv[2] = 1;
        uv[3] = 1;
        return;
    }
    uv[0] = (float)x0 / (float)w;
    uv[1] = (float)y0 / (float)h;
    uv[2] = (float)(x1 + 1) / (float)w;
    uv[3] = (float)(y1 + 1) / (float)h;
}

bool pad_wall(const std::vector<uint8_t>& src, int i)
{
    return src[(size_t)i * 4 + 3] > 40 && src[(size_t)i * 4] > 70;
}

bool pad_wall_dim(const std::vector<uint8_t>& src, int i);

bool find_seed(const std::vector<uint8_t>& src, int w, int h, int* sx, int* sy)
{
    if (*sx >= 0 && *sy >= 0 && *sx < w && *sy < h && !pad_wall(src, *sy * w + *sx)) return true;
    for (int r = 1; r <= 14; r++) {
        for (int dy = -r; dy <= r; dy++) {
            for (int dx = -r; dx <= r; dx++) {
                const int x = *sx + dx, y = *sy + dy;
                if (x < 0 || y < 0 || x >= w || y >= h) continue;
                if (!pad_wall(src, y * w + x)) {
                    *sx = x;
                    *sy = y;
                    return true;
                }
            }
        }
    }
    return false;
}

/* The diagram is drawn about 500 px wide, so a half-size mask matches the
 * full sprite. Halving cuts the Direct3D 12 upload and VRAM of each mask by 4. */
void halve_rgba(std::vector<uint8_t>& rgba, int& w, int& h)
{
    const int nw = std::max(1, w / 2);
    const int nh = std::max(1, h / 2);
    std::vector<uint8_t> out((size_t)nw * nh * 4);
    for (int y = 0; y < nh; y++) {
        for (int x = 0; x < nw; x++) {
            int sum[4] = {};
            int n = 0;
            for (int dy = 0; dy < 2; dy++) {
                for (int dx = 0; dx < 2; dx++) {
                    const int sx = x * 2 + dx, sy = y * 2 + dy;
                    if (sx >= w || sy >= h) continue;
                    const size_t p = ((size_t)sy * w + sx) * 4;
                    for (int c = 0; c < 4; c++) sum[c] += rgba[p + c];
                    n++;
                }
            }
            const size_t d = ((size_t)y * nw + x) * 4;
            for (int c = 0; c < 4; c++) out[d + c] = (uint8_t)(sum[c] / std::max(1, n));
        }
    }
    rgba.swap(out);
    w = nw;
    h = nh;
}

void mask_from_fill(const std::vector<uint8_t>& fill, int w, int h, PadTex& out)
{
    std::vector<uint8_t> mask((size_t)w * h * 4, 0);
    for (int i = 0; i < w * h; i++) {
        if (!fill[(size_t)i]) continue;
        mask[(size_t)i * 4 + 0] = 255;
        mask[(size_t)i * 4 + 1] = 255;
        mask[(size_t)i * 4 + 2] = 255;
        mask[(size_t)i * 4 + 3] = 255;
    }
    halve_rgba(mask, w, h);
    out.w = w;
    out.h = h;
    store_pad_tex(out, mask, w, h);
}

void mask_from_fill_full(const std::vector<uint8_t>& fill, int w, int h, PadTex& out)
{
    std::vector<uint8_t> mask((size_t)w * h * 4, 0);
    for (int i = 0; i < w * h; i++) {
        if (!fill[(size_t)i]) continue;
        mask[(size_t)i * 4 + 0] = 255;
        mask[(size_t)i * 4 + 1] = 255;
        mask[(size_t)i * 4 + 2] = 255;
        mask[(size_t)i * 4 + 3] = 255;
    }
    out.w = w;
    out.h = h;
    store_pad_tex(out, mask, w, h);
}

bool flood_fill(const std::vector<uint8_t>& src, int w, int h, int sx, int sy, std::vector<uint8_t>& fill)
{
    if (!find_seed(src, w, h, &sx, &sy)) return false;
    fill.assign((size_t)w * h, 0);
    std::vector<int> stack = { sy * w + sx };
    fill[(size_t)sy * w + sx] = 1;
    int n = 0;
    while (!stack.empty()) {
        const int i = stack.back();
        stack.pop_back();
        n++;
        const int x = i % w, y = i / w;
        const int nb[4] = { i - 1, i + 1, i - w, i + w };
        const bool ok[4] = { x > 0, x < w - 1, y > 0, y < h - 1 };
        for (int k = 0; k < 4; k++) {
            if (!ok[k] || fill[(size_t)nb[k]] || pad_wall(src, nb[k])) continue;
            fill[(size_t)nb[k]] = 1;
            stack.push_back(nb[k]);
        }
    }
    return n > 8 && n < w * h / 3;
}

void dilate_fill(std::vector<uint8_t>& fill, int w, int h)
{
    std::vector<uint8_t> next = fill;
    for (int y = 1; y < h - 1; y++) {
        for (int x = 1; x < w - 1; x++) {
            const int i = y * w + x;
            if (fill[(size_t)i]) continue;
            if (fill[(size_t)i - 1] || fill[(size_t)i + 1] || fill[(size_t)i - w] || fill[(size_t)i + w])
                next[(size_t)i] = 1;
        }
    }
    fill.swap(next);
}

void drop_stray_fill(std::vector<uint8_t>& fill, int w, int h)
{
    std::vector<uint8_t> next = fill;
    for (int y = 1; y < h - 1; y++) {
        for (int x = 1; x < w - 1; x++) {
            const size_t i = (size_t)y * w + x;
            if (!fill[i]) continue;
            int n = 0;
            for (int dy = -1; dy <= 1; dy++)
                for (int dx = -1; dx <= 1; dx++)
                    n += fill[(size_t)(y + dy) * w + (x + dx)] != 0;
            if (n <= 2) next[i] = 0;
        }
    }
    fill.swap(next);
}

bool layer_lit(const std::vector<uint8_t>& src, int i);

void drop_small_components(std::vector<uint8_t>& fill, int w, int h, int min_px)
{
    std::vector<int> seen((size_t)w * h, 0);
    std::vector<int> stack;
    std::vector<int> comp;
    for (int start = 0; start < w * h; start++) {
        if (!fill[(size_t)start] || seen[(size_t)start]) continue;
        stack.clear();
        comp.clear();
        stack.push_back(start);
        seen[(size_t)start] = 1;
        while (!stack.empty()) {
            const int i = stack.back();
            stack.pop_back();
            comp.push_back(i);
            const int x = i % w, y = i / w;
            const int nb[4] = { i - 1, i + 1, i - w, i + w };
            const bool ok[4] = { x > 0, x < w - 1, y > 0, y < h - 1 };
            for (int k = 0; k < 4; k++) {
                if (!ok[k] || seen[(size_t)nb[k]] || !fill[(size_t)nb[k]]) continue;
                seen[(size_t)nb[k]] = 1;
                stack.push_back(nb[k]);
            }
        }
        if ((int)comp.size() < min_px) {
            for (int i : comp) fill[(size_t)i] = 0;
        }
    }
}

void silhouette_mask(const std::vector<uint8_t>& rgba, int w, int h, std::vector<uint8_t>& sil)
{
    std::vector<uint8_t> wall((size_t)w * h, 0);
    for (int i = 0; i < w * h; i++)
        if (layer_lit(rgba, i)) wall[(size_t)i] = 1;
    std::vector<uint8_t> exterior((size_t)w * h, 0);
    std::vector<int> stack;
    auto push_ext = [&](int x, int y) {
        if (x < 0 || y < 0 || x >= w || y >= h) return;
        const int i = y * w + x;
        if (exterior[(size_t)i] || wall[(size_t)i]) return;
        exterior[(size_t)i] = 1;
        stack.push_back(i);
    };
    for (int x = 0; x < w; x++) {
        push_ext(x, 0);
        push_ext(x, h - 1);
    }
    for (int y = 0; y < h; y++) {
        push_ext(0, y);
        push_ext(w - 1, y);
    }
    while (!stack.empty()) {
        const int i = stack.back();
        stack.pop_back();
        const int x = i % w, y = i / w;
        push_ext(x + 1, y);
        push_ext(x - 1, y);
        push_ext(x, y + 1);
        push_ext(x, y - 1);
    }
    sil.assign((size_t)w * h, 0);
    for (int i = 0; i < w * h; i++)
        if (wall[(size_t)i] || !exterior[(size_t)i]) sil[(size_t)i] = 1;
}

void clip_fill_to_mask(std::vector<uint8_t>& fill, const std::vector<uint8_t>& mask)
{
    const size_t n = std::min(fill.size(), mask.size());
    for (size_t i = 0; i < n; i++)
        if (!mask[i]) fill[i] = 0;
}

/* Drop fill that sits outside the outer edge of a white outline. The outline
 * itself stays fillable so the redrawn stroke covers the seam. */
void clip_fill_inside_outline(std::vector<uint8_t>& fill, const std::vector<uint8_t>& rgba, int w, int h)
{
    if ((int)fill.size() != w * h || (int)rgba.size() < w * h * 4) return;
    std::vector<uint8_t> wall((size_t)w * h, 0);
    for (int i = 0; i < w * h; i++)
        if (layer_lit(rgba, i)) wall[(size_t)i] = 1;
    std::vector<uint8_t> exterior((size_t)w * h, 0);
    std::vector<int> stack;
    auto push_ext = [&](int x, int y) {
        if (x < 0 || y < 0 || x >= w || y >= h) return;
        const int i = y * w + x;
        if (exterior[(size_t)i] || wall[(size_t)i]) return;
        exterior[(size_t)i] = 1;
        stack.push_back(i);
    };
    for (int x = 0; x < w; x++) {
        push_ext(x, 0);
        push_ext(x, h - 1);
    }
    for (int y = 0; y < h; y++) {
        push_ext(0, y);
        push_ext(w - 1, y);
    }
    while (!stack.empty()) {
        const int i = stack.back();
        stack.pop_back();
        const int x = i % w, y = i / w;
        push_ext(x + 1, y);
        push_ext(x - 1, y);
        push_ext(x, y + 1);
        push_ext(x, y - 1);
    }
    std::vector<uint8_t> next = fill;
    int kept = 0;
    for (int i = 0; i < w * h; i++) {
        if (exterior[(size_t)i]) next[(size_t)i] = 0;
        else if (next[(size_t)i]) kept++;
    }
    /* A broken outline lets the exterior flood eat the interior. Keep the
     * previous fill in that case rather than wiping the button. */
    if (kept < 20) return;
    fill.swap(next);
}

/* Bright strokes are the visible outer contour. Dim fringe pixels sit outside
 * that contour, so a layer_lit flood can leave a red halo past the white line. */
void clip_fill_outside_bright_stroke(std::vector<uint8_t>& fill, const std::vector<uint8_t>& rgba, int w, int h)
{
    if ((int)fill.size() != w * h || (int)rgba.size() < w * h * 4) return;
    std::vector<uint8_t> wall((size_t)w * h, 0);
    for (int i = 0; i < w * h; i++)
        if (pad_wall(rgba, i)) wall[(size_t)i] = 1;
    std::vector<uint8_t> exterior((size_t)w * h, 0);
    std::vector<int> stack;
    auto push_ext = [&](int x, int y) {
        if (x < 0 || y < 0 || x >= w || y >= h) return;
        const int i = y * w + x;
        if (exterior[(size_t)i] || wall[(size_t)i]) return;
        exterior[(size_t)i] = 1;
        stack.push_back(i);
    };
    for (int x = 0; x < w; x++) {
        push_ext(x, 0);
        push_ext(x, h - 1);
    }
    for (int y = 0; y < h; y++) {
        push_ext(0, y);
        push_ext(w - 1, y);
    }
    while (!stack.empty()) {
        const int i = stack.back();
        stack.pop_back();
        const int x = i % w, y = i / w;
        push_ext(x + 1, y);
        push_ext(x - 1, y);
        push_ext(x, y + 1);
        push_ext(x, y - 1);
    }
    std::vector<uint8_t> next = fill;
    int kept = 0;
    for (int i = 0; i < w * h; i++) {
        if (exterior[(size_t)i]) next[(size_t)i] = 0;
        else if (next[(size_t)i]) kept++;
    }
    if (kept < 20) return;
    fill.swap(next);
}

/* Drop fill that sits on the outer rim of the white stroke. Those pixels show
 * through the anti-aliased edge as a red fringe once the outline is redrawn. */
void clip_fill_off_outer_rim(std::vector<uint8_t>& fill, const std::vector<uint8_t>& rgba, int w, int h)
{
    if ((int)fill.size() != w * h || (int)rgba.size() < w * h * 4) return;
    std::vector<uint8_t> wall((size_t)w * h, 0);
    for (int i = 0; i < w * h; i++)
        if (layer_lit(rgba, i)) wall[(size_t)i] = 1;
    std::vector<uint8_t> exterior((size_t)w * h, 0);
    std::vector<int> stack;
    auto push_ext = [&](int x, int y) {
        if (x < 0 || y < 0 || x >= w || y >= h) return;
        const int i = y * w + x;
        if (exterior[(size_t)i] || wall[(size_t)i]) return;
        exterior[(size_t)i] = 1;
        stack.push_back(i);
    };
    for (int x = 0; x < w; x++) {
        push_ext(x, 0);
        push_ext(x, h - 1);
    }
    for (int y = 0; y < h; y++) {
        push_ext(0, y);
        push_ext(w - 1, y);
    }
    while (!stack.empty()) {
        const int i = stack.back();
        stack.pop_back();
        const int x = i % w, y = i / w;
        push_ext(x + 1, y);
        push_ext(x - 1, y);
        push_ext(x, y + 1);
        push_ext(x, y - 1);
    }
    std::vector<uint8_t> next = fill;
    int kept = 0;
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            const size_t i = (size_t)y * w + x;
            if (!next[i]) continue;
            bool rim = exterior[i] != 0;
            for (int dy = -1; dy <= 1 && !rim; dy++) {
                for (int dx = -1; dx <= 1; dx++) {
                    const int nx = x + dx, ny = y + dy;
                    if (nx < 0 || ny < 0 || nx >= w || ny >= h || exterior[(size_t)ny * w + nx]) {
                        rim = true;
                        break;
                    }
                }
            }
            if (rim) next[i] = 0;
            else kept++;
        }
    }
    if (kept < 20) return;
    fill.swap(next);
}

/* Drop fill pixels that stick out of a button well as 1px spurs. */
void drop_fill_spurs(std::vector<uint8_t>& fill, const std::vector<uint8_t>& rgba, int w, int h)
{
    if ((int)fill.size() != w * h) return;
    std::vector<uint8_t> wall((size_t)w * h, 0);
    for (int i = 0; i < w * h; i++)
        if (pad_wall(rgba, i) || pad_wall_dim(rgba, i)) wall[(size_t)i] = 1;
    std::vector<uint8_t> next = fill;
    for (int y = 1; y < h - 1; y++) {
        for (int x = 1; x < w - 1; x++) {
            const size_t i = (size_t)y * w + x;
            if (!fill[i]) continue;
            int n = 0;
            bool touches_open = false;
            for (int dy = -1; dy <= 1; dy++) {
                for (int dx = -1; dx <= 1; dx++) {
                    if (!dx && !dy) continue;
                    const size_t j = (size_t)(y + dy) * w + (x + dx);
                    n += fill[j] != 0;
                    if (!fill[j] && !wall[j]) touches_open = true;
                }
            }
            if (touches_open && n <= 3) next[i] = 0;
        }
    }
    fill.swap(next);
}

void clip_dilated_to_interior(std::vector<uint8_t>& fill, const std::vector<uint8_t>& interior,
                              const std::vector<uint8_t>& src, int w, int h)
{
    for (int i = 0; i < w * h; i++) {
        if (!fill[(size_t)i] || interior[(size_t)i]) continue;
        if (!pad_wall(src, i) && !layer_lit(src, i)) fill[(size_t)i] = 0;
    }
}

void erode_fill(std::vector<uint8_t>& fill, int w, int h);

void make_button_mask(const std::vector<uint8_t>& src, int w, int h, float u, float v, PadTex& out)
{
    std::vector<uint8_t> fill;
    if (!flood_fill(src, w, h, (int)(u * w), (int)(v * h), fill)) return;
    dilate_fill(fill, w, h);
    dilate_fill(fill, w, h);
    drop_stray_fill(fill, w, h);
    std::vector<uint8_t> sil;
    silhouette_mask(src, w, h, sil);
    clip_fill_to_mask(fill, sil);
    clip_fill_inside_outline(fill, src, w, h);
    clip_fill_outside_bright_stroke(fill, src, w, h);
    clip_fill_off_outer_rim(fill, src, w, h);
    drop_small_components(fill, w, h, 50);
    mask_from_fill(fill, w, h, out);
}

void make_button_mask_seeds(const std::vector<uint8_t>& src, int w, int h, const float* seeds, int nseed,
                            PadTex& out)
{
    std::vector<uint8_t> fill((size_t)w * h, 0);
    bool any = false;
    for (int s = 0; s < nseed; s++) {
        const float u = seeds[s * 2], v = seeds[s * 2 + 1];
        if (u <= 0.0f && v <= 0.0f) continue;
        std::vector<uint8_t> part;
        if (!flood_fill(src, w, h, (int)(u * w), (int)(v * h), part)) continue;
        for (int i = 0; i < w * h; i++)
            if (part[(size_t)i]) fill[(size_t)i] = 1;
        any = true;
    }
    if (!any) return;
    const std::vector<uint8_t> interior = fill;
    dilate_fill(fill, w, h);
    clip_dilated_to_interior(fill, interior, src, w, h);
    std::vector<uint8_t> sil;
    silhouette_mask(src, w, h, sil);
    clip_fill_to_mask(fill, sil);
    clip_fill_inside_outline(fill, src, w, h);
    clip_fill_outside_bright_stroke(fill, src, w, h);
    clip_fill_off_outer_rim(fill, src, w, h);
    drop_fill_spurs(fill, src, w, h);
    drop_small_components(fill, w, h, 50);
    mask_from_fill(fill, w, h, out);
}

/* Inclusive pixel bounds of one D-pad arm. The center square stays outside
 * every arm: Up ends on the top edge of the Left/Right arms, Down ends on
 * their bottom edge, Left ends on the left edge of the Up/Down arms, and
 * Right ends on their right edge. */
struct DpadArm { int x0, y0, x1, y1; };

void clip_dpad_arms(const std::vector<uint8_t>& fill, int w, int h, const DpadArm* arms, PadTex* masks)
{
    std::vector<uint8_t> part((size_t)w * h, 0);
    const int ids[4] = { 4, 5, 6, 7 };
    for (int a = 0; a < 4; a++) {
        std::fill(part.begin(), part.end(), 0);
        const DpadArm& arm = arms[a];
        for (int y = arm.y0; y <= arm.y1; y++) {
            if (y < 0 || y >= h) continue;
            for (int x = arm.x0; x <= arm.x1; x++) {
                if (x < 0 || x >= w) continue;
                if (fill[(size_t)y * w + x]) part[(size_t)y * w + x] = 1;
            }
        }
        drop_small_components(part, w, h, 50);
        mask_from_fill(part, w, h, masks[ids[a]]);
    }
}

void make_switch_dpad_masks(const std::vector<uint8_t>& src, int w, int h, PadTex* masks)
{
    std::vector<uint8_t> fill;
    if (!flood_fill(src, w, h, (int)(0.3888f * w), (int)(0.5121f * h), fill)) return;
    dilate_fill(fill, w, h);
    std::vector<uint8_t> sil;
    silhouette_mask(src, w, h, sil);
    clip_fill_to_mask(fill, sil);
    clip_fill_inside_outline(fill, src, w, h);
    clip_fill_outside_bright_stroke(fill, src, w, h);
    clip_fill_off_outer_rim(fill, src, w, h);
    drop_small_components(fill, w, h, 50);
    /* pad_switch.png inner corners: L/R top y=694, L/R bottom y=750,
     * U/D left x=703, U/D right x=759. Center square is x=704..758, y=695..749. */
    const DpadArm arms[4] = {
        { 689, 613, 772, 694 }, /* Up */
        { 759, 681, 839, 763 }, /* Right */
        { 689, 750, 772, 832 }, /* Down */
        { 621, 681, 703, 763 }, /* Left */
    };
    clip_dpad_arms(fill, w, h, arms, masks);
}

bool pad_wall_dim(const std::vector<uint8_t>& src, int i)
{
    return src[(size_t)i * 4 + 3] > 30 && src[(size_t)i * 4] > 35;
}

bool flood_fill_dim(const std::vector<uint8_t>& src, int w, int h, int sx, int sy, std::vector<uint8_t>& fill)
{
    if (sx < 0 || sy < 0 || sx >= w || sy >= h) return false;
    if (pad_wall_dim(src, sy * w + sx)) {
        bool found = false;
        for (int r = 1; r <= 14 && !found; r++) {
            for (int dy = -r; dy <= r && !found; dy++) {
                for (int dx = -r; dx <= r; dx++) {
                    const int x = sx + dx, y = sy + dy;
                    if (x < 0 || y < 0 || x >= w || y >= h) continue;
                    if (!pad_wall_dim(src, y * w + x)) {
                        sx = x;
                        sy = y;
                        found = true;
                        break;
                    }
                }
            }
        }
        if (!found) return false;
    }
    fill.assign((size_t)w * h, 0);
    std::vector<int> stack = { sy * w + sx };
    fill[(size_t)sy * w + sx] = 1;
    int n = 0;
    while (!stack.empty()) {
        const int i = stack.back();
        stack.pop_back();
        n++;
        const int x = i % w, y = i / w;
        const int nb[4] = { i - 1, i + 1, i - w, i + w };
        const bool ok[4] = { x > 0, x < w - 1, y > 0, y < h - 1 };
        for (int k = 0; k < 4; k++) {
            if (!ok[k] || fill[(size_t)nb[k]] || pad_wall_dim(src, nb[k])) continue;
            fill[(size_t)nb[k]] = 1;
            stack.push_back(nb[k]);
        }
    }
    return n > 8 && n < w * h / 8;
}

void make_xbox_dpad_masks(const std::vector<uint8_t>& src, int w, int h, PadTex* masks)
{
    /* The inner cross is darker than pad_wall, so a dim wall keeps each arm
     * inside its own rounded well and drops the corner pockets. */
    const float seeds[4][2] = {
        { 0.3974f, 0.5000f }, { 0.4300f, 0.5358f }, { 0.3974f, 0.5720f }, { 0.3660f, 0.5358f },
    };
    const int ids[4] = { 4, 5, 6, 7 };
    std::vector<uint8_t> sil;
    silhouette_mask(src, w, h, sil);
    bool any = false;
    for (int a = 0; a < 4; a++) {
        std::vector<uint8_t> fill;
        if (!flood_fill_dim(src, w, h, (int)(seeds[a][0] * w), (int)(seeds[a][1] * h), fill)) continue;
        clip_fill_to_mask(fill, sil);
        clip_fill_inside_outline(fill, src, w, h);
        clip_fill_outside_bright_stroke(fill, src, w, h);
        clip_fill_off_outer_rim(fill, src, w, h);
        drop_fill_spurs(fill, src, w, h);
        drop_small_components(fill, w, h, 50);
        mask_from_fill(fill, w, h, masks[ids[a]]);
        any = true;
    }
    if (any) return;
    std::vector<uint8_t> fill;
    if (!flood_fill(src, w, h, (int)(0.3974f * w), (int)(0.5358f * h), fill)) return;
    /* pad_xbox.png dish lines: L/R top y=722, L/R bottom y=789,
     * U/D left x=715, U/D right x=782. Center square is x=716..781, y=723..788. */
    const DpadArm arms[4] = {
        { 712, 646, 785, 722 }, /* Up */
        { 782, 719, 859, 792 }, /* Right */
        { 712, 789, 785, 866 }, /* Down */
        { 638, 719, 715, 792 }, /* Left */
    };
    clip_dpad_arms(fill, w, h, arms, masks);
}

bool layer_lit(const std::vector<uint8_t>& src, int i)
{
    const size_t p = (size_t)i * 4;
    return src[p + 3] > 20 && !(src[p] <= 20 && src[p + 1] <= 20 && src[p + 2] <= 20);
}

bool load_layer(const unsigned char* png, size_t n, int expect_w, int expect_h, std::vector<uint8_t>* rgba, int* w, int* h)
{
    if (!png || !n) {
        std::fprintf(stderr, "[overlay] load_layer missing png n=%zu\n", n);
        return false;
    }
    std::vector<uint8_t> file(png, png + n);
    const bool ok = dod3setup::png_rgba(file, rgba, w, h) && *w > 0 && *h > 0;
    if (!ok) {
        std::fprintf(stderr, "[overlay] load_layer decode failed n=%zu ok=0 %dx%d\n", n, w ? *w : 0, h ? *h : 0);
        return false;
    }
    if (*w != expect_w || *h != expect_h)
        std::fprintf(stderr, "[overlay] load_layer size %dx%d differs from sprite %dx%d, drawing with normalized UVs\n",
                     *w, *h, expect_w, expect_h);
    return true;
}

void dilate_mask(std::vector<uint8_t>& fill, int w, int h, int radius)
{
    for (int r = 0; r < radius; r++) dilate_fill(fill, w, h);
}

/* Close 1px gaps, flood the exterior, and mark outline plus enclosed pixels.
 * A cavity much larger than the other enclosed regions is left empty: that is
 * the touchpad inside a lightbar ring, not the lightbar itself. */
void fill_outline(const std::vector<uint8_t>& rgba, int w, int h, std::vector<uint8_t>& fill, bool keep_cavity)
{
    std::vector<uint8_t> wall((size_t)w * h, 0);
    for (int i = 0; i < w * h; i++)
        if (layer_lit(rgba, i)) wall[(size_t)i] = 1;
    std::vector<uint8_t> exterior((size_t)w * h, 0);
    std::vector<int> stack;
    auto push_ext = [&](int x, int y) {
        if (x < 0 || y < 0 || x >= w || y >= h) return;
        const int i = y * w + x;
        if (exterior[(size_t)i] || wall[(size_t)i]) return;
        exterior[(size_t)i] = 1;
        stack.push_back(i);
    };
    for (int x = 0; x < w; x++) {
        push_ext(x, 0);
        push_ext(x, h - 1);
    }
    for (int y = 0; y < h; y++) {
        push_ext(0, y);
        push_ext(w - 1, y);
    }
    while (!stack.empty()) {
        const int i = stack.back();
        stack.pop_back();
        const int x = i % w, y = i / w;
        push_ext(x + 1, y);
        push_ext(x - 1, y);
        push_ext(x, y + 1);
        push_ext(x, y - 1);
    }
    int outline_n = 0, enclosed_n = 0;
    for (int i = 0; i < w * h; i++) {
        if (wall[(size_t)i]) outline_n++;
        else if (!exterior[(size_t)i]) enclosed_n++;
    }
    if (enclosed_n < outline_n) {
        dilate_mask(wall, w, h, 2);
        std::fill(exterior.begin(), exterior.end(), 0);
        stack.clear();
        for (int x = 0; x < w; x++) {
            push_ext(x, 0);
            push_ext(x, h - 1);
        }
        for (int y = 0; y < h; y++) {
            push_ext(0, y);
            push_ext(w - 1, y);
        }
        while (!stack.empty()) {
            const int i = stack.back();
            stack.pop_back();
            const int x = i % w, y = i / w;
            push_ext(x + 1, y);
            push_ext(x - 1, y);
            push_ext(x, y + 1);
            push_ext(x, y - 1);
        }
    }

    std::vector<int> comp((size_t)w * h, -1);
    std::vector<int> area;
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            const int start = y * w + x;
            if (wall[(size_t)start] || exterior[(size_t)start] || comp[(size_t)start] >= 0) continue;
            const int id = (int)area.size();
            int n = 0;
            stack.push_back(start);
            comp[(size_t)start] = id;
            while (!stack.empty()) {
                const int i = stack.back();
                stack.pop_back();
                n++;
                const int cx = i % w, cy = i / w;
                const int nb[4] = { i + 1, i - 1, i + w, i - w };
                const bool ok[4] = { cx + 1 < w, cx > 0, cy + 1 < h, cy > 0 };
                for (int k = 0; k < 4; k++) {
                    if (!ok[k] || wall[(size_t)nb[k]] || exterior[(size_t)nb[k]] || comp[(size_t)nb[k]] >= 0) continue;
                    comp[(size_t)nb[k]] = id;
                    stack.push_back(nb[k]);
                }
            }
            area.push_back(n);
        }
    }

    int cavity = -1;
    if (keep_cavity && area.size() >= 2) {
        int best = 0, second = 0;
        for (int i = 0; i < (int)area.size(); i++) {
            if (area[(size_t)i] > area[(size_t)best]) {
                second = area[(size_t)best];
                best = i;
            } else if (i != best && area[(size_t)i] > second) {
                second = area[(size_t)i];
            }
        }
        if (area[(size_t)best] > second * 3) cavity = best;
    }

    fill.assign((size_t)w * h, 0);
    int filled = 0;
    for (int i = 0; i < w * h; i++) {
        if (wall[(size_t)i]) fill[(size_t)i] = 1;
        else if (!exterior[(size_t)i] && comp[(size_t)i] >= 0 && comp[(size_t)i] != cavity) fill[(size_t)i] = 1;
        if (fill[(size_t)i]) filled++;
    }
    /* Touchpad grit on the DS4 LED layer is lit, so it becomes wall and would
     * stay filled. Keep only fill that connects to the outside edge or to the
     * lightbar band; specks sealed inside the cavity drop out. */
    if (keep_cavity && cavity >= 0) {
        std::vector<uint8_t> keep((size_t)w * h, 0);
        stack.clear();
        auto push_keep = [&](int i) {
            if (i < 0 || i >= w * h || keep[(size_t)i] || !fill[(size_t)i]) return;
            keep[(size_t)i] = 1;
            stack.push_back(i);
        };
        for (int i = 0; i < w * h; i++) {
            if (!fill[(size_t)i]) continue;
            const int x = i % w, y = i / w;
            const bool edge = x == 0 || y == 0 || x == w - 1 || y == h - 1;
            const bool touches_out = edge || (x > 0 && exterior[(size_t)i - 1]) || (x + 1 < w && exterior[(size_t)i + 1]) ||
                                     (y > 0 && exterior[(size_t)i - w]) || (y + 1 < h && exterior[(size_t)i + w]);
            const bool band = !wall[(size_t)i] && comp[(size_t)i] >= 0 && comp[(size_t)i] != cavity;
            if (touches_out || band) push_keep(i);
        }
        while (!stack.empty()) {
            const int i = stack.back();
            stack.pop_back();
            const int x = i % w, y = i / w;
            if (x + 1 < w) push_keep(i + 1);
            if (x > 0) push_keep(i - 1);
            if (y + 1 < h) push_keep(i + w);
            if (y > 0) push_keep(i - w);
        }
        filled = 0;
        for (int i = 0; i < w * h; i++) {
            fill[(size_t)i] = keep[(size_t)i];
            if (fill[(size_t)i]) filled++;
        }
    }
    /* An open stroke never encloses an interior. Thicken it until it survives downscale. */
    if (filled < 8000) dilate_mask(fill, w, h, 5);
}

void texture_from_glow(const std::vector<uint8_t>& fill, int w, int h, PadTex& out, int radius = 3);

void erode_fill(std::vector<uint8_t>& fill, int w, int h);

void erode_fill(std::vector<uint8_t>& fill, int w, int h)
{
    std::vector<uint8_t> next = fill;
    for (int y = 1; y < h - 1; y++) {
        for (int x = 1; x < w - 1; x++) {
            const size_t i = (size_t)y * w + x;
            if (!fill[i]) continue;
            if (!fill[i - 1] || !fill[i + 1] || !fill[i - w] || !fill[i + w]) next[i] = 0;
        }
    }
    fill.swap(next);
}

void texture_from_glow(const std::vector<uint8_t>& fill, int w, int h, PadTex& out, int radius)
{
    std::vector<int> dist((size_t)w * h, 99);
    std::vector<int> stack;
    for (int i = 0; i < w * h; i++) {
        if (!fill[(size_t)i]) continue;
        dist[(size_t)i] = 0;
        stack.push_back(i);
    }
    for (size_t s = 0; s < stack.size(); s++) {
        const int i = stack[s];
        if (dist[(size_t)i] >= radius) continue;
        const int x = i % w, y = i / w;
        const int nb[4] = { i + 1, i - 1, i + w, i - w };
        const bool ok[4] = { x + 1 < w, x > 0, y + 1 < h, y > 0 };
        for (int k = 0; k < 4; k++) {
            if (!ok[k] || dist[(size_t)nb[k]] <= dist[(size_t)i] + 1) continue;
            dist[(size_t)nb[k]] = dist[(size_t)i] + 1;
            stack.push_back(nb[k]);
        }
    }
    std::vector<uint8_t> tex((size_t)w * h * 4, 0);
    for (int i = 0; i < w * h; i++) {
        const int d = dist[(size_t)i];
        if (d > radius) continue;
        const uint8_t a = d == 0 ? 255 : d == 1 ? 190 : d == 2 ? 110 : 48;
        tex[(size_t)i * 4 + 0] = 255;
        tex[(size_t)i * 4 + 1] = 255;
        tex[(size_t)i * 4 + 2] = 255;
        tex[(size_t)i * 4 + 3] = a;
    }
    halve_rgba(tex, w, h);
    store_pad_tex(out, tex, w, h);
}

/* Front views only light the strips that glow on the controller. The DS4 V2
 * front bar is the thin capsule inside the top of the touchpad. The DualSense
 * front bars are the left and right strips; the top curve and the bottom edge
 * of pad_ps5_led.png are the touchpad outline, not the light. */
void trim_front_led(std::vector<uint8_t>& fill, const std::vector<uint8_t>& rgba, int w, int h, int family)
{
    if (family == 3) {
        int x0 = w, y0 = h, x1 = -1, y1 = -1;
        for (int y = 0; y < h; y++) {
            for (int x = 0; x < w; x++) {
                if (!layer_lit(rgba, y * w + x)) continue;
                if (x < x0) x0 = x;
                if (y < y0) y0 = y;
                if (x > x1) x1 = x;
                if (y > y1) y1 = y;
            }
        }
        if (x1 < x0) return;
        const int inset = 26;
        for (int y = 0; y < h; y++) {
            for (int x = 0; x < w; x++) {
                if (x < x0 + inset || x > x1 - inset || y < y0 + inset || y > y1 - inset)
                    fill[(size_t)y * w + x] = 0;
            }
        }
        return;
    }
    if (family != 4) return;
    const int side = 24;
    int y0 = h, y1 = -1;
    for (int y = 0; y < h; y++) {
        int lo = w, hi = -1;
        for (int x = 0; x < w; x++) {
            if (!fill[(size_t)y * w + x]) continue;
            if (x < lo) lo = x;
            if (x > hi) hi = x;
        }
        if (hi < lo) continue;
        if (y < y0) y0 = y;
        y1 = y;
        for (int x = 0; x < w; x++) {
            if (x < lo || x > hi) continue;
            if (x > lo + side && x < hi - side) fill[(size_t)y * w + x] = 0;
        }
    }
    if (y1 < y0) return;
    /* Side strips only. Clear the whole top border, including a few rows below it. */
    const int top = y0 + std::max(22, (y1 - y0) / 8);
    const int bot = y1 - std::max(36, (y1 - y0) / 7);
    for (int y = 0; y < h; y++) {
        if (y >= top && y <= bot) continue;
        for (int x = 0; x < w; x++) fill[(size_t)y * w + x] = 0;
    }
    /* Mirror the left strip onto the right so both lower fades match. */
    const int mid = w / 2;
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < mid; x++)
            fill[(size_t)y * w + (w - 1 - x)] = fill[(size_t)y * w + x];
    }
}

/* DualSense top view: only the curved rim lights. The straight back edge and
 * the touchpad interior stay dark plastic. */
void trim_top_led(std::vector<uint8_t>& fill, int w, int h, int family)
{
    if (family != 4) return;
    int x0 = w, y0 = h, x1 = -1, y1 = -1;
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            if (!fill[(size_t)y * w + x]) continue;
            if (x < x0) x0 = x;
            if (y < y0) y0 = y;
            if (x > x1) x1 = x;
            if (y > y1) y1 = y;
        }
    }
    if (x1 < x0) return;
    const int side = std::max(28, (x1 - x0) / 5);
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            if (x > x0 + side && x < x1 - side) fill[(size_t)y * w + x] = 0;
        }
    }
}

void fill_top_led_band(const std::vector<uint8_t>& rgba, int w, int h, std::vector<uint8_t>& fill)
{
    std::vector<uint8_t> wall((size_t)w * h, 0);
    for (int i = 0; i < w * h; i++)
        if (layer_lit(rgba, i)) wall[(size_t)i] = 1;
    dilate_mask(wall, w, h, 1);
    std::vector<uint8_t> exterior((size_t)w * h, 0);
    std::vector<int> stack;
    auto push_ext = [&](int x, int y) {
        if (x < 0 || y < 0 || x >= w || y >= h) return;
        const size_t i = (size_t)y * w + x;
        if (exterior[i] || wall[i]) return;
        exterior[i] = 1;
        stack.push_back((int)i);
    };
    for (int x = 0; x < w; x++) {
        push_ext(x, 0);
        push_ext(x, h - 1);
    }
    for (int y = 0; y < h; y++) {
        push_ext(0, y);
        push_ext(w - 1, y);
    }
    while (!stack.empty()) {
        const int i = stack.back();
        stack.pop_back();
        push_ext(i % w + 1, i / w);
        push_ext(i % w - 1, i / w);
        push_ext(i % w, i / w + 1);
        push_ext(i % w, i / w - 1);
    }
    int x0 = w, y0 = h, x1 = -1, y1 = -1;
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            if (!wall[(size_t)y * w + x]) continue;
            if (x < x0) x0 = x;
            if (y < y0) y0 = y;
            if (x > x1) x1 = x;
            if (y > y1) y1 = y;
        }
    }
    fill.assign((size_t)w * h, 0);
    if (x1 < x0) return;
    const int cx = (x0 + x1) / 2;
    int cy = (y0 + y1) / 2;
    /* The front slot sits below the body. Seed the cavity there, not in the shell. */
    for (int y = y1 - 8; y > y0 + (y1 - y0) / 2; y--) {
        if (cx < 0 || cx >= w || y < 0 || y >= h) continue;
        if (!wall[(size_t)y * w + cx] && !exterior[(size_t)y * w + cx]) {
            cy = y;
            break;
        }
    }
    std::vector<uint8_t> cavity((size_t)w * h, 0);
    if (!wall[(size_t)cy * w + cx] && !exterior[(size_t)cy * w + cx]) {
        stack.push_back(cy * w + cx);
        cavity[(size_t)cy * w + cx] = 1;
        while (!stack.empty()) {
            const int i = stack.back();
            stack.pop_back();
            const int x = i % w, y = i / w;
            const int nb[4] = { i + 1, i - 1, i + w, i - w };
            const bool ok[4] = { x + 1 < w, x > 0, y + 1 < h, y > 0 };
            for (int k = 0; k < 4; k++) {
                if (!ok[k] || cavity[(size_t)nb[k]] || wall[(size_t)nb[k]] || exterior[(size_t)nb[k]]) continue;
                cavity[(size_t)nb[k]] = 1;
                stack.push_back(nb[k]);
            }
        }
    }
    /* Thin strip in the groove between the slot's two outline curves, only at
     * the lower left and lower right corners. Not the slot interior, and not
     * the outline strokes themselves. */
    int sx0 = w, sy0 = h, sx1 = -1, sy1 = -1;
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            if (!cavity[(size_t)y * w + x]) continue;
            if (x < sx0) sx0 = x;
            if (x > sx1) sx1 = x;
            if (y < sy0) sy0 = y;
            if (y > sy1) sy1 = y;
        }
    }
    fill.assign((size_t)w * h, 0);
    if (sx1 <= sx0 || sy1 <= sy0) return;
    std::vector<uint8_t> grown = cavity;
    dilate_mask(grown, w, h, std::max(8, (sy1 - sy0) / 8));
    const int midy = sy0 + (sy1 - sy0) * 2 / 5;
    const int cap = std::max(36, (sx1 - sx0) / 5);
    for (int y = midy; y <= std::min(h - 1, sy1 + 16); y++) {
        for (int x = std::max(0, sx0 - 18); x <= std::min(w - 1, sx1 + 18); x++) {
            const size_t i = (size_t)y * w + x;
            if (!grown[i] || cavity[i] || exterior[i] || layer_lit(rgba, (int)i)) continue;
            const bool left = x <= sx0 + cap;
            const bool right = x >= sx1 - cap;
            if (left || right) fill[i] = 1;
        }
    }
}

void fade_led_alpha(std::vector<uint8_t>& tex, int w, int h, bool from_top, float portion)
{
    int y0 = h, y1 = -1;
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            if (tex[((size_t)y * w + x) * 4 + 3] < 8) continue;
            if (y < y0) y0 = y;
            if (y > y1) y1 = y;
        }
    }
    if (y1 <= y0) return;
    const int span = std::max(1, y1 - y0);
    const int fade = std::max(2, (int)(span * portion));
    for (int y = y0; y <= y1; y++) {
        float k = 1.0f;
        if (from_top && y < y0 + fade) k = (float)(y - y0) / (float)fade;
        if (!from_top && y > y1 - fade) k = (float)(y1 - y) / (float)fade;
        if (k >= 0.999f) continue;
        if (k < 0.0f) k = 0.0f;
        /* Cosine ease-out, then a second smoothstep, so the tip reaches 0 with no hard cutoff. */
        k = 0.5f - 0.5f * std::cos(3.14159265f * k);
        k = k * k * (3.0f - 2.0f * k);
        for (int x = 0; x < w; x++) {
            uint8_t& a = tex[((size_t)y * w + x) * 4 + 3];
            a = (uint8_t)(a * k + 0.5f);
        }
    }
}

void fade_top_led_caps(PadTex& tex)
{
    uint8_t* px = pad_pixels(tex);
    if (!px) return;
    const int w = tex.w, h = tex.h;
    auto ease = [](float k) {
        if (k < 0.0f) k = 0.0f;
        if (k > 1.0f) k = 1.0f;
        k = 0.5f - 0.5f * std::cos(3.14159265f * k);
        return k * k * (3.0f - 2.0f * k);
    };
    const int mid = w / 2;
    auto fade_side = [&](bool left_side) {
        int x0 = w, x1 = -1, y0 = h, y1 = -1;
        for (int y = 0; y < h; y++) {
            for (int x = 0; x < w; x++) {
                if (px[((size_t)y * w + x) * 4 + 3] < 12) continue;
                if (left_side ? x >= mid : x < mid) continue;
                if (x < x0) x0 = x;
                if (x > x1) x1 = x;
                if (y < y0) y0 = y;
                if (y > y1) y1 = y;
            }
        }
        if (x1 < x0 || y1 < y0) return;
        /* The inward ends of the upper and lower arms are the tips. Fade along
         * the channel from those tips so the arm stays lit in the middle and
         * reaches 0 without a cutoff line. */
        const int ymid = (y0 + y1) / 2;
        std::vector<int> dist((size_t)w * h, 1 << 20);
        std::vector<int> queue;
        auto tip = [&](int x, int y) {
            if (x < 0 || y < 0 || x >= w || y >= h) return;
            if (left_side ? x >= mid : x < mid) return;
            const int i = y * w + x;
            if (px[(size_t)i * 4 + 3] < 12 || dist[(size_t)i] == 0) return;
            dist[(size_t)i] = 0;
            queue.push_back(i);
        };
        int upper_x = left_side ? -1 : w, lower_x = left_side ? -1 : w;
        int upper_y = y0, lower_y = y1;
        for (int y = y0; y <= y1; y++) {
            for (int x = x0; x <= x1; x++) {
                if (px[((size_t)y * w + x) * 4 + 3] < 12) continue;
                if (y <= ymid) {
                    if (left_side ? x > upper_x : x < upper_x) {
                        upper_x = x;
                        upper_y = y;
                    }
                } else if (left_side ? x > lower_x : x < lower_x) {
                    lower_x = x;
                    lower_y = y;
                }
            }
        }
        for (int dy = -2; dy <= 2; dy++)
            for (int dx = -2; dx <= 2; dx++) {
                tip(upper_x + dx, upper_y + dy);
                tip(lower_x + dx, lower_y + dy);
            }
        for (size_t s = 0; s < queue.size(); s++) {
            const int i = queue[s];
            const int x = i % w, y = i / w;
            const int nb[4] = { i - 1, i + 1, i - w, i + w };
            const bool ok[4] = { x > 0, x < w - 1, y > 0, y < h - 1 };
            for (int k = 0; k < 4; k++) {
                if (!ok[k] || dist[(size_t)nb[k]] <= dist[(size_t)i] + 1) continue;
                if (px[(size_t)nb[k] * 4 + 3] < 12) continue;
                if (left_side ? (nb[k] % w) >= mid : (nb[k] % w) < mid) continue;
                dist[(size_t)nb[k]] = dist[(size_t)i] + 1;
                queue.push_back(nb[k]);
            }
        }
        const int fade = std::max(42, (x1 - x0) / 2);
        for (int y = y0; y <= y1; y++) {
            for (int x = x0; x <= x1; x++) {
                const int i = y * w + x;
                uint8_t& a = px[(size_t)i * 4 + 3];
                if (a < 12) continue;
                const int d = dist[(size_t)i];
                if (d >= fade) continue;
                a = (uint8_t)(a * ease((float)d / (float)fade) + 0.5f);
            }
        }
    };
    fade_side(true);
    fade_side(false);
    pad_mark_dirty(tex);
}

void clip_led_to_fill(PadTex& tex, const std::vector<uint8_t>& fill, int src_w, int src_h,
                      const std::vector<uint8_t>* layer = nullptr)
{
    uint8_t* pixels = pad_pixels(tex);
    if (!pixels || fill.empty()) return;
    std::vector<uint8_t> channel = fill;
    /* Keep the glow on the channel fill. A dilate let the halo sit outside the stroke. */
    if (layer && (int)layer->size() >= src_w * src_h * 4) {
        std::vector<uint8_t> exterior((size_t)src_w * src_h, 0);
        std::vector<uint8_t> wall((size_t)src_w * src_h, 0);
        for (int i = 0; i < src_w * src_h; i++)
            if (layer_lit(*layer, i)) wall[(size_t)i] = 1;
        std::vector<int> stack;
        auto push_ext = [&](int x, int y) {
            if (x < 0 || y < 0 || x >= src_w || y >= src_h) return;
            const int i = y * src_w + x;
            if (exterior[(size_t)i] || wall[(size_t)i]) return;
            exterior[(size_t)i] = 1;
            stack.push_back(i);
        };
        for (int x = 0; x < src_w; x++) {
            push_ext(x, 0);
            push_ext(x, src_h - 1);
        }
        for (int y = 0; y < src_h; y++) {
            push_ext(0, y);
            push_ext(src_w - 1, y);
        }
        while (!stack.empty()) {
            const int i = stack.back();
            stack.pop_back();
            push_ext(i % src_w + 1, i / src_w);
            push_ext(i % src_w - 1, i / src_w);
            push_ext(i % src_w, i / src_w + 1);
            push_ext(i % src_w, i / src_w - 1);
        }
        for (int i = 0; i < src_w * src_h; i++)
            if (exterior[(size_t)i]) channel[(size_t)i] = 0;
    }
    const int w = tex.w, h = tex.h;
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            int inside = 0, total = 0;
            if (src_w == w * 2 && src_h == h * 2) {
                for (int dy = 0; dy < 2; dy++) {
                    for (int dx = 0; dx < 2; dx++) {
                        const int sx = std::min(src_w - 1, x * 2 + dx);
                        const int sy = std::min(src_h - 1, y * 2 + dy);
                        inside += channel[(size_t)sy * src_w + sx] ? 1 : 0;
                        total++;
                    }
                }
            } else {
                const int sx = std::min(src_w - 1, x * src_w / std::max(1, w));
                const int sy = std::min(src_h - 1, y * src_h / std::max(1, h));
                inside = channel[(size_t)sy * src_w + sx] ? 1 : 0;
                total = 1;
            }
            uint8_t& a = pixels[((size_t)y * w + x) * 4 + 3];
            if (inside == 0) a = 0;
            else if (inside < total) a = (uint8_t)((int)a * inside / total);
        }
    }
    pad_mark_dirty(tex);
}

void fade_pad_led(PadTex& tex, bool from_top, float portion)
{
    uint8_t* pixels = pad_pixels(tex);
    if (!pixels) return;
    std::vector<uint8_t> px(pixels, pixels + (size_t)tex.w * tex.h * 4);
    fade_led_alpha(px, tex.w, tex.h, from_top, portion);
    memcpy(pixels, px.data(), px.size());
    pad_mark_dirty(tex);
}

void mirror_led_texture(PadTex& tex)
{
    uint8_t* pixels = pad_pixels(tex);
    if (!pixels) return;
    const int w = tex.w, h = tex.h;
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w / 2; x++) {
            unsigned char* left = pixels + ((size_t)y * w + x) * 4;
            unsigned char* right = pixels + ((size_t)y * w + (w - 1 - x)) * 4;
            for (int c = 0; c < 4; c++) right[c] = left[c];
        }
    }
    pad_mark_dirty(tex);
}

void soften_led_alpha(PadTex& tex)
{
    uint8_t* pixels = pad_pixels(tex);
    if (!pixels) return;
    const int w = tex.w, h = tex.h;
    std::vector<uint8_t> src(pixels, pixels + (size_t)w * h * 4);
    for (int y = 1; y < h - 1; y++) {
        for (int x = 1; x < w - 1; x++) {
            int sum = 0;
            for (int dy = -1; dy <= 1; dy++)
                for (int dx = -1; dx <= 1; dx++)
                    sum += src[((size_t)(y + dy) * w + (x + dx)) * 4 + 3];
            pixels[((size_t)y * w + x) * 4 + 3] = (uint8_t)(sum / 9);
        }
    }
    pad_mark_dirty(tex);
}

void texture_from_led_layer(const std::vector<uint8_t>& rgba, int w, int h, PadTex& out, bool front, int family)
{
    std::vector<uint8_t> fill;
    if (!front && family == 4) fill_top_led_band(rgba, w, h, fill);
    else {
        fill_outline(rgba, w, h, fill, true);
        if (front) trim_front_led(fill, rgba, w, h, family);
        else trim_top_led(fill, w, h, family);
    }
    const bool thin = family == 4;
    dilate_mask(fill, w, h, thin ? 0 : (front ? 1 : 2));
    texture_from_glow(fill, w, h, out, thin ? 1 : (front ? 2 : 3));
    if (family == 4 && pad_pixels(out)) {
        soften_led_alpha(out);
        if (front) mirror_led_texture(out);
        if (front) fade_pad_led(out, false, 0.18f);
        else {
            /* Clip first so the later fade is not cut into a hard edge. */
            clip_led_to_fill(out, fill, w, h, &rgba);
            clip_led_to_fill(out, fill, w, h, &rgba);
            uint8_t* led = pad_pixels(out);
            if (led) {
                for (int i = 0; i < out.w * out.h; i++)
                    if (layer_lit(rgba, i)) led[i * 4 + 3] = 0;
            }
        }
    }
}

/* Used when a layer PNG does not decode. The front and top sprites already
 * contain the lightbar outlines, so the glow can be built from those pixels. */
void led_fallback_front(const std::vector<uint8_t>& rgba, int w, int h, int family, PadTex& out)
{
    std::vector<uint8_t> pad;
    if (!flood_fill(rgba, w, h, (int)(kTouchSeed[family][0] * w), (int)(kTouchSeed[family][1] * h), pad)) return;
    int x0 = w, y0 = h, x1 = -1, y1 = -1;
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            if (!pad[(size_t)y * w + x]) continue;
            if (x < x0) x0 = x;
            if (y < y0) y0 = y;
            if (x > x1) x1 = x;
            if (y > y1) y1 = y;
        }
    }
    if (x1 < x0) return;
    std::vector<uint8_t> fill((size_t)w * h, 0);
    if (family == 3) {
        const int band1 = y0 + std::max(8, (y1 - y0) / 4);
        for (int y = y0; y <= band1 && y < h; y++) {
            int lo = w, hi = -1, n = 0;
            for (int x = x0 + 8; x <= x1 - 8; x++) {
                if (!layer_lit(rgba, y * w + x)) continue;
                if (x < lo) lo = x;
                if (x > hi) hi = x;
                n++;
            }
            if (n < (x1 - x0) / 3) continue;
            for (int x = lo; x <= hi; x++) fill[(size_t)y * w + x] = 1;
        }
    } else if (family == 4) {
        std::vector<uint8_t> band = pad;
        dilate_mask(band, w, h, 8);
        const int side = std::max(10, (x1 - x0) / 6);
        const int inset_y = std::max(16, (y1 - y0) / 8);
        const int bot_cut = std::max(36, (y1 - y0) / 7);
        for (int y = y0 + inset_y; y <= y1 - bot_cut; y++) {
            if (y < 0 || y >= h) continue;
            for (int x = 0; x < w; x++) {
                const size_t i = (size_t)y * w + x;
                if (!band[i] || pad[i]) continue;
                if (x <= x0 + side || x >= x1 - side) fill[i] = 1;
            }
        }
    }
    int filled = 0;
    for (uint8_t v : fill) filled += v != 0;
    if (filled < 20) return;
    if (family != 4) dilate_mask(fill, w, h, 1);
    texture_from_glow(fill, w, h, out, 2);
    if (family == 4 && pad_pixels(out)) {
        soften_led_alpha(out);
        mirror_led_texture(out);
        fade_pad_led(out, false, 0.18f);
    }
}

void led_fallback_top(const std::vector<uint8_t>& rgba, int w, int h, int family, PadTex& out)
{
    const float seed_v = family == 3 ? 0.552f : 0.822f;
    std::vector<uint8_t> fill;
    if (!flood_fill(rgba, w, h, w / 2, (int)(seed_v * h), fill)) return;
    if (family == 4) {
        trim_top_led(fill, w, h, family);
        texture_from_glow(fill, w, h, out, 1);
        if (pad_pixels(out)) {
            soften_led_alpha(out);
            fade_pad_led(out, true, 1.0f);
        }
        return;
    }
    dilate_mask(fill, w, h, 2);
    texture_from_glow(fill, w, h, out, 3);
}

void touch_trap_from_layer(const std::vector<uint8_t>& rgba, int w, int h, float* trap)
{
    int y0 = h, y1 = -1;
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            if (!layer_lit(rgba, y * w + x)) continue;
            if (y < y0) y0 = y;
            if (y > y1) y1 = y;
        }
    }
    if (y1 <= y0) {
        trap[0] = trap[1] = trap[2] = trap[3] = trap[4] = trap[5] = 0;
        return;
    }
    auto span = [&](int y, float* left, float* right) {
        int lo = w, hi = -1;
        const int ya = std::clamp(y, 0, h - 1);
        for (int x = 0; x < w; x++) {
            if (!layer_lit(rgba, ya * w + x)) continue;
            if (x < lo) lo = x;
            if (x > hi) hi = x;
        }
        *left = lo < w ? (float)lo : 0.0f;
        *right = hi >= 0 ? (float)(hi + 1) : (float)w;
    };
    const int top_y = y0 + std::max(6, (y1 - y0) / 8);
    const int bot_y = y1 - std::max(10, (y1 - y0) / 6);
    trap[0] = (float)top_y;
    trap[1] = (float)bot_y;
    span(top_y, &trap[2], &trap[3]);
    span(bot_y, &trap[4], &trap[5]);
}

void make_touch_cover(const std::vector<uint8_t>& front, const std::vector<uint8_t>* layer, int w, int h, int family,
                      PadTex& out)
{
    std::vector<uint8_t> pad;
    if (!flood_fill(front, w, h, (int)(kTouchSeed[family][0] * w), (int)(kTouchSeed[family][1] * h), pad)) return;
    std::vector<uint8_t> tex((size_t)w * h * 4, 0);
    for (int i = 0; i < w * h; i++) {
        if (!pad[(size_t)i]) continue;
        tex[(size_t)i * 4 + 0] = 9;
        tex[(size_t)i * 4 + 1] = 9;
        tex[(size_t)i * 4 + 2] = 13;
        tex[(size_t)i * 4 + 3] = 255;
    }
    if (layer) {
        for (int i = 0; i < w * h; i++) {
            const uint8_t a = (*layer)[(size_t)i * 4 + 3];
            if (a < 8) continue;
            /* Keep the layer alpha so the touchpad stroke stays anti-aliased. */
            const int ia = a;
            uint8_t* d = &tex[(size_t)i * 4];
            d[0] = (uint8_t)((236 * ia + d[0] * (255 - ia)) / 255);
            d[1] = (uint8_t)((236 * ia + d[1] * (255 - ia)) / 255);
            d[2] = (uint8_t)((240 * ia + d[2] * (255 - ia)) / 255);
            d[3] = 255;
        }
    }
    out.w = w;
    out.h = h;
    store_pad_tex(out, tex, w, h);
}

void touch_box_from_layer(const std::vector<uint8_t>& rgba, int w, int h, float* box)
{
    int x0 = w, y0 = h, x1 = -1, y1 = -1;
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            if (!layer_lit(rgba, y * w + x)) continue;
            if (x < x0) x0 = x;
            if (y < y0) y0 = y;
            if (x > x1) x1 = x;
            if (y > y1) y1 = y;
        }
    }
    if (x1 < x0) {
        box[0] = box[1] = 0;
        box[2] = (float)w;
        box[3] = (float)h;
        return;
    }
    box[0] = (float)x0;
    box[1] = (float)y0;
    box[2] = (float)(x1 + 1);
    box[3] = (float)(y1 + 1);
}

void flip_rgba_h(std::vector<uint8_t>& rgba, int w, int h)
{
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w / 2; x++) {
            uint8_t* a = &rgba[((size_t)y * w + x) * 4];
            uint8_t* b = &rgba[((size_t)y * w + (w - 1 - x)) * 4];
            for (int c = 0; c < 4; c++) {
                const uint8_t t = a[c];
                a[c] = b[c];
                b[c] = t;
            }
        }
    }
}

bool g_pad_log_bumper[6] = {};
bool g_pad_log_led_front[6] = {};
bool g_pad_log_led_top[6] = {};

bool outline_wall(const std::vector<uint8_t>& src, int i)
{
    const size_t p = (size_t)i * 4;
    const int bright = std::max(src[p], std::max(src[p + 1], src[p + 2]));
    return src[p + 3] > 40 && bright > 70;
}

void dilate_walls(std::vector<uint8_t>& wall, int w, int h)
{
    std::vector<uint8_t> next = wall;
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            if (wall[(size_t)y * w + x]) continue;
            bool hit = false;
            for (int dy = -1; dy <= 1 && !hit; dy++) {
                for (int dx = -1; dx <= 1; dx++) {
                    const int xx = x + dx, yy = y + dy;
                    if (xx < 0 || yy < 0 || xx >= w || yy >= h) continue;
                    if (wall[(size_t)yy * w + xx]) {
                        hit = true;
                        break;
                    }
                }
            }
            if (hit) next[(size_t)y * w + x] = 1;
        }
    }
    wall.swap(next);
}

/* Flood the closed bumper interior. Outline pixels are walls. A fill that
 * reaches the sprite edge leaked through a gap and is rejected. */
bool flood_bumper_interior(const std::vector<uint8_t>& wall, int w, int h, int sx, int sy,
                           std::vector<uint8_t>& fill)
{
    if (sx < 0 || sy < 0 || sx >= w || sy >= h || wall[(size_t)sy * w + sx]) return false;
    fill.assign((size_t)w * h, 0);
    std::vector<int> stack = { sy * w + sx };
    fill[(size_t)sy * w + sx] = 1;
    int n = 0;
    while (!stack.empty()) {
        const int i = stack.back();
        stack.pop_back();
        n++;
        const int x = i % w, y = i / w;
        if (x == 0 || y == 0 || x == w - 1 || y == h - 1) return false;
        const int nb[4] = { i - 1, i + 1, i - w, i + w };
        for (int k = 0; k < 4; k++) {
            if (fill[(size_t)nb[k]] || wall[(size_t)nb[k]]) continue;
            fill[(size_t)nb[k]] = 1;
            stack.push_back(nb[k]);
        }
    }
    return n > 40 && n < w * h / 8;
}

/* Flood one closed chamber from a seed. A seed on the stroke walks to the
 * nearest open pixel. Walls are closed up to twice if a thin gap lets the
 * flood escape. */
bool flood_bumper_chamber(const std::vector<uint8_t>& outline, int w, int h, int sx, int sy,
                          std::vector<uint8_t>& fill)
{
    std::vector<uint8_t> wall = outline;
    for (int close = 0; close <= 2; close++) {
        if (close > 0) dilate_walls(wall, w, h);
        int tx = sx, ty = sy;
        if (tx < 0 || ty < 0 || tx >= w || ty >= h || wall[(size_t)ty * w + tx]) {
            bool found = false;
            for (int r = 1; r <= 16 && !found; r++) {
                for (int dy = -r; dy <= r && !found; dy++) {
                    for (int dx = -r; dx <= r; dx++) {
                        const int x = sx + dx, y = sy + dy;
                        if (x < 1 || y < 1 || x >= w - 1 || y >= h - 1) continue;
                        if (wall[(size_t)y * w + x]) continue;
                        tx = x;
                        ty = y;
                        found = true;
                        break;
                    }
                }
            }
            if (!found) continue;
        }
        if (flood_bumper_interior(wall, w, h, tx, ty, fill)) return true;
    }
    return false;
}

/* Fill every enclosed pocket inside the bumper box. The background is flooded
 * from the box border; a non-stroke pixel the flood cannot reach is interior.
 * A pocket that opens into the controller body stays reachable and is left empty. */
void fill_enclosed_bumper_pockets(const std::vector<uint8_t>& outline, int w, int h,
                                  std::vector<uint8_t>& fill, int margin)
{
    int x0 = w, y0 = h, x1 = -1, y1 = -1;
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            if (!fill[(size_t)y * w + x]) continue;
            if (x < x0) x0 = x;
            if (y < y0) y0 = y;
            if (x > x1) x1 = x;
            if (y > y1) y1 = y;
        }
    }
    if (x1 < x0) return;
    x0 = std::max(0, x0 - margin);
    y0 = std::max(0, y0 - margin);
    x1 = std::min(w - 1, x1 + margin);
    y1 = std::min(h - 1, y1 + margin);

    std::vector<uint8_t> exterior((size_t)w * h, 0);
    std::vector<int> stack;
    auto push_ext = [&](int x, int y) {
        if (x < x0 || y < y0 || x > x1 || y > y1) return;
        const int i = y * w + x;
        if (outline[(size_t)i] || exterior[(size_t)i]) return;
        exterior[(size_t)i] = 1;
        stack.push_back(i);
    };
    for (int x = x0; x <= x1; x++) {
        push_ext(x, y0);
        push_ext(x, y1);
    }
    for (int y = y0; y <= y1; y++) {
        push_ext(x0, y);
        push_ext(x1, y);
    }
    while (!stack.empty()) {
        const int i = stack.back();
        stack.pop_back();
        const int x = i % w, y = i / w;
        push_ext(x - 1, y);
        push_ext(x + 1, y);
        push_ext(x, y - 1);
        push_ext(x, y + 1);
    }
    for (int y = y0; y <= y1; y++) {
        for (int x = x0; x <= x1; x++) {
            const int i = y * w + x;
            if (!outline[(size_t)i] && !exterior[(size_t)i]) fill[(size_t)i] = 1;
        }
    }
}

const unsigned char* pad_bumper_png(int family, size_t* n)
{
    if (n) *n = 0;
    if (!n || family < 1 || family > 5) return nullptr;
    switch (family) {
    case 1: *n = sizeof kPadPng_xbox_bumper; return kPadPng_xbox_bumper;
    case 2: *n = sizeof kPadPng_ps3_bumper; return kPadPng_ps3_bumper;
    case 3: *n = sizeof kPadPng_ps4_bumper; return kPadPng_ps4_bumper;
    case 4: *n = sizeof kPadPng_ps5_bumper; return kPadPng_ps5_bumper;
    case 5: *n = sizeof kPadPng_switch_bumper; return kPadPng_switch_bumper;
    default: return nullptr;
    }
}

void grow_fill_within_walls(std::vector<uint8_t>& fill, const std::vector<uint8_t>& front, int w, int h, int pad)
{
    if ((int)fill.size() != w * h) return;
    int x0 = w, y0 = h, x1 = -1, y1 = -1;
    int seed_n = 0;
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            if (!fill[(size_t)y * w + x]) continue;
            seed_n++;
            if (x < x0) x0 = x;
            if (y < y0) y0 = y;
            if (x > x1) x1 = x;
            if (y > y1) y1 = y;
        }
    }
    if (seed_n < 20 || x1 < x0) return;
    x0 = std::max(0, x0 - pad);
    y0 = std::max(0, y0 - pad);
    x1 = std::min(w - 1, x1 + pad);
    y1 = std::min(h - 1, y1 + pad);
    std::vector<uint8_t> grown = fill;
    std::vector<int> stack;
    for (int y = y0; y <= y1; y++) {
        for (int x = x0; x <= x1; x++) {
            if (fill[(size_t)y * w + x]) stack.push_back(y * w + x);
        }
    }
    int grown_n = seed_n;
    while (!stack.empty()) {
        const int i = stack.back();
        stack.pop_back();
        const int x = i % w, y = i / w;
        const int nb[4] = { i - 1, i + 1, i - w, i + w };
        const bool ok[4] = { x > x0, x < x1, y > y0, y < y1 };
        for (int k = 0; k < 4; k++) {
            if (!ok[k] || grown[(size_t)nb[k]] || pad_wall(front, nb[k])) continue;
            grown[(size_t)nb[k]] = 1;
            stack.push_back(nb[k]);
            grown_n++;
        }
    }
    const int box = (x1 - x0 + 1) * (y1 - y0 + 1);
    if (grown_n > seed_n * 3 || grown_n > box * 3 / 4) return;
    fill.swap(grown);
}

void layer_half_fill(const std::vector<uint8_t>& rgba, int w, int h, bool right, std::vector<uint8_t>& fill)
{
    std::vector<uint8_t> solid;
    fill_outline(rgba, w, h, solid, false);
    fill.assign((size_t)w * h, 0);
    const int mid = w / 2;
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            if (right ? x < mid : x >= mid) continue;
            if (solid[(size_t)y * w + x]) fill[(size_t)y * w + x] = 1;
        }
    }
}

void union_flood(const std::vector<uint8_t>& src, int w, int h, float u, float v, std::vector<uint8_t>& fill)
{
    std::vector<uint8_t> part;
    if (!flood_fill(src, w, h, (int)(u * w), (int)(v * h), part)) return;
    if (fill.size() != part.size()) fill.assign(part.size(), 0);
    for (size_t i = 0; i < part.size(); i++)
        if (part[i]) fill[i] = 1;
}

void mirror_fill_h(const std::vector<uint8_t>& src, int w, int h, std::vector<uint8_t>& dst)
{
    dst.assign((size_t)w * h, 0);
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++)
            dst[(size_t)y * w + x] = src[(size_t)y * w + (w - 1 - x)];
    }
}

void seal_bumper_fill(std::vector<uint8_t>& fill, const std::vector<uint8_t>& front, int w, int h,
                      const std::vector<uint8_t>* outline_clip, int keep_dilate)
{
    if (fill.empty() || (int)fill.size() != w * h) return;
    std::vector<uint8_t> clip = outline_clip && outline_clip->size() == fill.size() ? *outline_clip : fill;
    std::vector<uint8_t> region = clip;
    dilate_mask(region, w, h, keep_dilate + 4);
    std::vector<uint8_t> keep = clip;
    dilate_mask(keep, w, h, keep_dilate);

    int x0 = w, y0 = h, x1 = -1, y1 = -1;
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            if (!region[(size_t)y * w + x]) continue;
            if (x < x0) x0 = x;
            if (y < y0) y0 = y;
            if (x > x1) x1 = x;
            if (y > y1) y1 = y;
        }
    }
    if (x1 < x0) return;
    x0 = std::max(1, x0 - 1);
    y0 = std::max(1, y0 - 1);
    x1 = std::min(w - 2, x1 + 1);
    y1 = std::min(h - 2, y1 + 1);

    std::vector<uint8_t> grown((size_t)w * h, 0);
    std::vector<int> stack;
    for (int y = y0; y <= y1; y++) {
        for (int x = x0; x <= x1; x++) {
            const int i = y * w + x;
            if (!fill[(size_t)i] || !region[(size_t)i] || layer_lit(front, i)) continue;
            grown[(size_t)i] = 1;
            stack.push_back(i);
        }
    }
    while (!stack.empty()) {
        const int i = stack.back();
        stack.pop_back();
        const int x = i % w, y = i / w;
        const int nb[4] = { i - 1, i + 1, i - w, i + w };
        const bool ok[4] = { x > x0, x < x1, y > y0, y < y1 };
        for (int k = 0; k < 4; k++) {
            if (!ok[k] || grown[(size_t)nb[k]] || !region[(size_t)nb[k]] || layer_lit(front, nb[k])) continue;
            grown[(size_t)nb[k]] = 1;
            stack.push_back(nb[k]);
        }
    }
    /* Cover the stroke itself so the redrawn outline hides the seam. */
    const std::vector<uint8_t> chamber = grown;
    for (int y = y0; y <= y1; y++) {
        for (int x = x0; x <= x1; x++) {
            const size_t i = (size_t)y * w + x;
            if (!keep[i] || !layer_lit(front, (int)i)) continue;
            bool touch = false;
            for (int dy = -1; dy <= 1 && !touch; dy++) {
                for (int dx = -1; dx <= 1; dx++) {
                    if (chamber[(size_t)(y + dy) * w + (x + dx)]) {
                        touch = true;
                        break;
                    }
                }
            }
            if (touch) grown[i] = 1;
        }
    }
    for (int i = 0; i < w * h; i++)
        if (grown[(size_t)i] && !keep[(size_t)i]) grown[(size_t)i] = 0;

    for (int x = 0; x < w; x++) {
        int clip_top = h, clip_bot = -1;
        for (int y = 0; y < h; y++) {
            if (!clip[(size_t)y * w + x]) continue;
            if (y < clip_top) clip_top = y;
            if (y > clip_bot) clip_bot = y;
        }
        if (clip_bot < clip_top) {
            for (int y = 0; y < h; y++) grown[(size_t)y * w + x] = 0;
            continue;
        }
        const int band0 = std::max(0, clip_top - 4);
        const int band1 = std::min(h - 1, clip_bot + 3);
        int top = -1, bot = -1;
        for (int y = band0; y <= band1; y++) {
            if (!layer_lit(front, y * w + x)) continue;
            if (top < 0) top = y;
            bot = y;
        }
        if (top < 0 || bot <= top) {
            top = clip_top;
            bot = clip_bot;
        }
        for (int y = 0; y < h; y++)
            if (grown[(size_t)y * w + x] && (y < top || y > bot)) grown[(size_t)y * w + x] = 0;
    }

    clip_fill_outside_bright_stroke(grown, front, w, h);
    std::vector<uint8_t> wall((size_t)w * h, 0);
    for (int i = 0; i < w * h; i++)
        if (pad_wall(front, i)) wall[(size_t)i] = 1;
    std::vector<uint8_t> exterior((size_t)w * h, 0);
    std::vector<int> ext;
    auto push_ext = [&](int x, int y) {
        if (x < 0 || y < 0 || x >= w || y >= h) return;
        const int i = y * w + x;
        if (exterior[(size_t)i] || wall[(size_t)i]) return;
        exterior[(size_t)i] = 1;
        ext.push_back(i);
    };
    for (int x = 0; x < w; x++) {
        push_ext(x, 0);
        push_ext(x, h - 1);
    }
    for (int y = 0; y < h; y++) {
        push_ext(0, y);
        push_ext(w - 1, y);
    }
    while (!ext.empty()) {
        const int i = ext.back();
        ext.pop_back();
        push_ext(i % w + 1, i / w);
        push_ext(i % w - 1, i / w);
        push_ext(i % w, i / w + 1);
        push_ext(i % w, i / w - 1);
    }
    std::vector<uint8_t> next = grown;
    for (int y = 1; y < h - 1; y++) {
        for (int x = 1; x < w - 1; x++) {
            const size_t i = (size_t)y * w + x;
            if (!grown[i] || layer_lit(front, (int)i)) continue;
            bool rim = false;
            for (int dy = -1; dy <= 1 && !rim; dy++)
                for (int dx = -1; dx <= 1; dx++)
                    if (exterior[(size_t)(y + dy) * w + (x + dx)]) rim = true;
            if (rim) next[i] = 0;
        }
    }
    grown.swap(next);
    drop_small_components(grown, w, h, 50);
    int kept = 0;
    for (uint8_t v : grown) kept += v != 0;
    if (kept >= 20) fill.swap(grown);
}

void finish_bumper_fill(std::vector<uint8_t>& fill, const std::vector<uint8_t>& front, int w, int h, int dilate,
                        const std::vector<uint8_t>* outline_clip, PadTex& out,
                        const std::vector<uint8_t>* outline_rgba = nullptr)
{
    if (fill.empty()) return;
    grow_fill_within_walls(fill, front, w, h, 10);
    for (int i = 0; i < dilate; i++) dilate_fill(fill, w, h);
    if (outline_rgba) clip_fill_inside_outline(fill, *outline_rgba, w, h);
    seal_bumper_fill(fill, front, w, h, outline_clip, dilate >= 3 ? 2 : 1);
    clip_fill_inside_outline(fill, front, w, h);
    clip_fill_outside_bright_stroke(fill, front, w, h);
    std::vector<uint8_t> sil;
    silhouette_mask(front, w, h, sil);
    clip_fill_to_mask(fill, sil);
    drop_fill_spurs(fill, front, w, h);
    drop_small_components(fill, w, h, 50);
    mask_from_fill_full(fill, w, h, out);
}

void make_front_bumper_mask(const std::vector<uint8_t>& rgba, int w, int h, const Mark* seeds, int nseed,
                            PadTex& out)
{
    if ((int)rgba.size() < w * h * 4 || w < 3 || h < 3 || !seeds || nseed <= 0) return;
    std::vector<uint8_t> outline((size_t)w * h, 0);
    for (int i = 0; i < w * h; i++)
        if (outline_wall(rgba, i)) outline[(size_t)i] = 1;

    /* A bumper can be split by an inner stroke. Seed every chamber and keep
     * the union, then fill any enclosed pocket those seeds did not reach. */
    std::vector<uint8_t> fill((size_t)w * h, 0);
    bool ok = false;
    for (int s = 0; s < nseed; s++) {
        const int sx = (int)(seeds[s].u * (float)w);
        const int sy = (int)(seeds[s].v * (float)h);
        std::vector<uint8_t> chamber;
        if (!flood_bumper_chamber(outline, w, h, sx, sy, chamber)) continue;
        ok = true;
        for (int i = 0; i < w * h; i++)
            if (chamber[(size_t)i]) fill[(size_t)i] = 1;
    }
    if (!ok) return;
    fill_enclosed_bumper_pockets(outline, w, h, fill, 28);

    /* Put the fill under the stroke so the redrawn outline covers the seam.
     * Only outline pixels that touch the interior are painted. */
    std::vector<uint8_t> under = fill;
    for (int y = 1; y < h - 1; y++) {
        for (int x = 1; x < w - 1; x++) {
            const int i = y * w + x;
            if (!outline[(size_t)i] || fill[(size_t)i]) continue;
            bool touch = false;
            for (int dy = -1; dy <= 1 && !touch; dy++) {
                for (int dx = -1; dx <= 1; dx++) {
                    if (fill[(size_t)(y + dy) * w + (x + dx)]) {
                        touch = true;
                        break;
                    }
                }
            }
            if (touch) under[(size_t)i] = 1;
        }
    }
    mask_from_fill_full(under, w, h, out);
}

/* The DualSense sprite is drawn over the bumper fill. Dark pixels where the
 * L1 divider meets the outer stroke then hide the fill and read as a speck.
 * Keep those pixels in a cover mask and paint them after the sprite. */
void make_ps5_l1_cover(const std::vector<uint8_t>& rgba, int w, int h, const PadTex& mask, PadTex& out)
{
    const uint8_t* mp = nullptr;
    if ((int)mask.cpu.size() >= w * h * 4) mp = mask.cpu.data();
    else if (mask.tex && mask.tex->Pixels) mp = mask.tex->Pixels;
    if (!mp || w < 1 || h < 1 || (int)rgba.size() < w * h * 4) return;
    std::vector<uint8_t> cover((size_t)w * h * 4, 0);
    for (int i = 0; i < w * h; i++) {
        const size_t p = (size_t)i * 4;
        if (mp[p + 3] < 20 || rgba[p + 3] <= 20) continue;
        const int bright = std::max(rgba[p], std::max(rgba[p + 1], rgba[p + 2]));
        if (bright >= 150) continue;
        cover[p] = cover[p + 1] = cover[p + 2] = cover[p + 3] = 255;
    }
    store_pad_tex(out, cover, w, h);
}

/* Close one-pixel gaps in the outline, then fill everything the outside
 * cannot reach. The body stays solid even where the line art is broken. */
void make_body_fill(const std::vector<uint8_t>& rgba, int w, int h, PadTex& out)
{
    if (w < 3 || h < 3 || (int)rgba.size() < w * h * 4) return;
    std::vector<uint8_t> wall((size_t)w * h, 0);
    for (int i = 0; i < w * h; i++) {
        const size_t p = (size_t)i * 4;
        const int bright = std::max(rgba[p], std::max(rgba[p + 1], rgba[p + 2]));
        if (rgba[p + 3] > 40 && bright > 50) wall[(size_t)i] = 1;
    }
    std::vector<uint8_t> closed = wall;
    for (int y = 1; y < h - 1; y++) {
        for (int x = 1; x < w - 1; x++) {
            if (wall[(size_t)y * w + x]) continue;
            int n = 0;
            for (int dy = -1; dy <= 1; dy++)
                for (int dx = -1; dx <= 1; dx++)
                    if (wall[(size_t)(y + dy) * w + (x + dx)]) n++;
            if (n >= 2) closed[(size_t)y * w + x] = 1;
        }
    }
    std::vector<uint8_t> exterior((size_t)w * h, 0);
    std::vector<int> stack;
    auto push_ext = [&](int x, int y) {
        if (x < 0 || y < 0 || x >= w || y >= h) return;
        const int i = y * w + x;
        if (closed[(size_t)i] || exterior[(size_t)i]) return;
        exterior[(size_t)i] = 1;
        stack.push_back(i);
    };
    for (int x = 0; x < w; x++) {
        push_ext(x, 0);
        push_ext(x, h - 1);
    }
    for (int y = 0; y < h; y++) {
        push_ext(0, y);
        push_ext(w - 1, y);
    }
    while (!stack.empty()) {
        const int i = stack.back();
        stack.pop_back();
        push_ext(i % w + 1, i / w);
        push_ext(i % w - 1, i / w);
        push_ext(i % w, i / w + 1);
        push_ext(i % w, i / w - 1);
    }
    std::vector<uint8_t> body((size_t)w * h * 4, 0);
    for (int i = 0; i < w * h; i++) {
        if (exterior[(size_t)i]) continue;
        body[(size_t)i * 4 + 0] = 11;
        body[(size_t)i * 4 + 1] = 11;
        body[(size_t)i * 4 + 2] = 14;
        body[(size_t)i * 4 + 3] = 255;
    }
    store_pad_tex(out, body, w, h);
}

/* DualShock 4 top view: L2 was filling the shell above the inner line.
 * Drop that band so L2 matches R2, and drop leftover corner pixels. */
void trim_ps4_top_l2(const std::vector<uint8_t>& top, int w, int h, PadTex& l2, PadTex& r2)
{
    uint8_t* lp = pad_pixels(l2);
    uint8_t* rp = pad_pixels(r2);
    if (!lp || !rp || l2.w <= 0 || r2.w <= 0) return;
    const int mw = l2.w, mh = l2.h;
    auto stroke_y = [&](int x0, int x1) {
        int best = -1, best_n = 0;
        for (int y = h / 8; y < h / 2; y++) {
            int n = 0;
            for (int x = x0; x < x1; x++) {
                const size_t p = ((size_t)y * w + x) * 4;
                const int bright = std::max(top[p], std::max(top[p + 1], top[p + 2]));
                if (top[p + 3] > 40 && bright > 80) n++;
            }
            if (n > best_n) {
                best_n = n;
                best = y;
            }
        }
        return best;
    };
    const int left_line = stroke_y(w / 12, w / 3);
    const int right_line = stroke_y(w * 2 / 3, w * 11 / 12);
    const int line = left_line > 0 ? left_line : right_line;
    if (line < 0) return;
    /* The inner line sits across the trigger. Only the shell above that line
     * is extra; the chamber below it stays lit. */
    int lit_before = 0;
    for (int i = 0; i < mw * mh; i++) lit_before += lp[i * 4 + 3] > 0;
    std::vector<uint8_t> saved((size_t)mw * mh * 4);
    std::memcpy(saved.data(), lp, saved.size());
    const int cut = std::max(0, (line - 2) * mh / h);
    for (int y = 0; y < cut && y < mh; y++) {
        for (int x = 0; x < mw / 2; x++)
            lp[((size_t)y * mw + x) * 4 + 3] = 0;
    }
    int lit_after = 0;
    for (int i = 0; i < mw * mh; i++) lit_after += lp[i * 4 + 3] > 0;
    if (lit_after < 20 || lit_after * 3 < lit_before) std::memcpy(lp, saved.data(), saved.size());
    /* Keep the two top corners alike: a left pixel survives only if the
     * mirrored right trigger also fills that spot. */
    for (int y = 0; y < mh; y++) {
        for (int x = 0; x < mw / 2; x++) {
            uint8_t* a = &lp[((size_t)y * mw + x) * 4];
            const uint8_t* b = &rp[((size_t)y * mw + (mw - 1 - x)) * 4];
            if (a[3] && !b[3] && y < cut + mh / 12) a[3] = 0;
        }
    }
}

void ensure_pad_masks(int family)
{
    if (family < 1 || family > 5 || g_masks_ready[family]) return;
    g_masks_ready[family] = true;
    int fw = 0, fh = 0;
    pad_texture(family, &fw, &fh);
    size_t n = 0;
    const unsigned char* png = pad_png(family, &n);
    std::vector<uint8_t> file, rgba;
    if (png && n) file.assign(png, png + n);
    if (!file.empty() && dod3setup::png_rgba(file, &rgba, &fw, &fh) && fw > 0) {
        content_uv(rgba, fw, fh, g_front_uv[family]);
        for (int id = 0; id < 16; id++) {
            if (id == 1 || id == 2 || id == 8 || id == 9 || id == 10 || id == 11) continue;
            if ((family == 1 || family == 5) && id >= 4 && id <= 7) continue;
            const Mark m = ctrl_mark(family, id);
            make_button_mask(rgba, fw, fh, m.u, m.v, g_front_mask[family][id]);
        }
        if (family == 1) make_xbox_dpad_masks(rgba, fw, fh, g_front_mask[family]);
        if (family == 5) make_switch_dpad_masks(rgba, fw, fh, g_front_mask[family]);
        if (family == 3 || family == 4)
            make_button_mask(rgba, fw, fh, kTouchSeed[family][0], kTouchSeed[family][1], g_touch_mask[family]);
        bool bumper_ok = false;
        if (family == 4) {
            /* DualSense only: fill every enclosed chamber, including the strip
             * above the inner divider. Other pads keep the earlier bumper fill. */
            const Mark left_bumper[2] = { ctrl_mark(family, 8), ctrl_mark(family, 10) };
            const Mark right_bumper[2] = { ctrl_mark(family, 9), ctrl_mark(family, 11) };
            make_front_bumper_mask(rgba, fw, fh, left_bumper, 2, g_front_mask[family][10]);
            make_front_bumper_mask(rgba, fw, fh, right_bumper, 2, g_front_mask[family][11]);
            make_ps5_l1_cover(rgba, fw, fh, g_front_mask[family][10], g_ps5_l1_cover);
            bumper_ok = pad_pixels(g_front_mask[family][10]) && pad_pixels(g_front_mask[family][11]);
        } else {
            size_t bn = 0;
            std::vector<uint8_t> brgba;
            int bw = 0, bh = 0;
            const unsigned char* bumper_png = pad_bumper_png(family, &bn);
            bumper_ok = bumper_png && bn && load_layer(bumper_png, bn, fw, fh, &brgba, &bw, &bh);
            auto build_bumper_fill = [&](int id, bool right_half, std::vector<uint8_t>& fill, std::vector<uint8_t>& clip) {
                fill.clear();
                clip.clear();
                if (bumper_ok) layer_half_fill(brgba, bw, bh, right_half, fill);
                const Mark m = ctrl_mark(family, id);
                union_flood(rgba, fw, fh, m.u, m.v, fill);
                /* DS4 bumpers have a second chamber above the seed. */
                if (family == 3) union_flood(rgba, fw, fh, m.u, 0.200f, fill);
                /* Clip to the bumper layer, not the front flood, so fill cannot leak
                 * past the white bumper stroke into the body. */
                if (bumper_ok) layer_half_fill(brgba, bw, bh, right_half, clip);
                else clip = fill;
            };
            std::vector<uint8_t> left_fill, right_fill, left_clip, right_clip;
            build_bumper_fill(11, true, right_fill, right_clip);
            build_bumper_fill(10, false, left_fill, left_clip);
            /* DS4 L1 outlines can leave a corner gap that R1 does not.
             * Mirror the clean right bumper onto the left so both corners fill alike. */
            if (family == 3 && !right_fill.empty()) {
                mirror_fill_h(right_fill, fw, fh, left_fill);
                mirror_fill_h(right_clip, fw, fh, left_clip);
            }
            const int bumper_dilate = family == 3 ? 3 : 1;
            std::vector<uint8_t> left_bumper = brgba;
            if (family == 3 && bumper_ok) flip_rgba_h(left_bumper, bw, bh);
            const std::vector<uint8_t>* right_bumper_rgba = bumper_ok ? &brgba : nullptr;
            const std::vector<uint8_t>* left_bumper_rgba = bumper_ok ? (family == 3 ? &left_bumper : &brgba) : nullptr;
            finish_bumper_fill(right_fill, rgba, fw, fh, bumper_dilate, right_clip.empty() ? nullptr : &right_clip,
                               g_front_mask[family][11], right_bumper_rgba);
            /* Finish the clean right chamber first, then mirror that mask onto L1
             * so a left-side corner gap cannot survive the rebuild. */
            if (family == 3 && !right_fill.empty()) {
                mirror_fill_h(right_fill, fw, fh, left_fill);
                clip_fill_inside_outline(left_fill, rgba, fw, fh);
                clip_fill_outside_bright_stroke(left_fill, rgba, fw, fh);
                /* DS4 outlines are not a perfect mirror, so a few L1 corner pixels
                 * can sit outside the flipped R1 mask. Union the left chambers back
                 * in, then clip again so those corners fill without leaving the stroke. */
                const Mark left_mark = ctrl_mark(family, 10);
                union_flood(rgba, fw, fh, left_mark.u, left_mark.v, left_fill);
                union_flood(rgba, fw, fh, left_mark.u, 0.200f, left_fill);
                clip_fill_inside_outline(left_fill, rgba, fw, fh);
                clip_fill_outside_bright_stroke(left_fill, rgba, fw, fh);
                std::vector<uint8_t> sil;
                silhouette_mask(rgba, fw, fh, sil);
                clip_fill_to_mask(left_fill, sil);
                mask_from_fill_full(left_fill, fw, fh, g_front_mask[family][10]);
            } else {
                finish_bumper_fill(left_fill, rgba, fw, fh, bumper_dilate, left_clip.empty() ? nullptr : &left_clip,
                                   g_front_mask[family][10], left_bumper_rgba);
            }
        }
        size_t touch_n = 0;
        std::vector<uint8_t> touch_rgba;
        int twid = 0, thgt = 0;
        const unsigned char* touch_png = pad_touch_png(family, &touch_n);
        const bool touch_ok = touch_png && touch_n && load_layer(touch_png, touch_n, fw, fh, &touch_rgba, &twid, &thgt);
        if (touch_ok) {
            touch_box_from_layer(touch_rgba, twid, thgt, g_touch_box[family]);
            touch_trap_from_layer(touch_rgba, twid, thgt, g_touch_trap[family]);
        }
        if (family == 4)
            make_touch_cover(rgba, touch_ok ? &touch_rgba : nullptr, fw, fh, family, g_touch_cover[family]);
        size_t led_n = 0;
        std::vector<uint8_t> led_rgba;
        int lw = 0, lh = 0;
        const unsigned char* led_png = pad_led_png(family, &led_n);
        const bool led_front_ok = led_png && led_n && load_layer(led_png, led_n, fw, fh, &led_rgba, &lw, &lh);
        if (led_front_ok)
            texture_from_led_layer(led_rgba, lw, lh, g_led_front[family], true, family);
        if ((family == 3 || family == 4) && !pad_pixels(g_led_front[family]))
            led_fallback_front(rgba, fw, fh, family, g_led_front[family]);
        g_pad_log_bumper[family] = bumper_ok;
        g_pad_log_led_front[family] = led_front_ok;
    }
    size_t tn = 0;
    const unsigned char* top = pad_top_png(family, &tn);
    std::vector<uint8_t> tfile, trgba;
    int tw = 0, th = 0;
    if (top && tn) tfile.assign(top, top + tn);
    if (!tfile.empty() && dod3setup::png_rgba(tfile, &trgba, &tw, &th) && tw > 0) {
        /* Top sprites are authored mirrored versus the front view. Flip the
         * pixels before the texture and the shoulder masks are built. Seeds
         * stay on the rendered left/right sides, so L* still lights the left. */
        flip_rgba_h(trgba, tw, th);
        store_pad_tex(g_pad_top[family], trgba, tw, th);
        make_body_fill(trgba, tw, th, g_top_body[family]);
        content_uv(trgba, tw, th, g_top_uv[family]);
        for (int i = 0; i < 4; i++) {
            const float seeds[6] = {
                kTopSeed[family][i][0], kTopSeed[family][i][1],
                kTopSeedB[family][i][0], kTopSeedB[family][i][1],
                kTopSeedC[family][i][0], kTopSeedC[family][i][1],
            };
            make_button_mask_seeds(trgba, tw, th, seeds, 3, g_top_mask[family][i]);
        }
        if (family == 3) trim_ps4_top_l2(trgba, tw, th, g_top_mask[family][0], g_top_mask[family][2]);
        size_t led_n = 0;
        std::vector<uint8_t> led_rgba;
        int lw = 0, lh = 0;
        const unsigned char* led_top_png = pad_led_top_png(family, &led_n);
        const bool led_top_ok = led_top_png && led_n && load_layer(led_top_png, led_n, tw, th, &led_rgba, &lw, &lh);
        if (led_top_ok) {
            flip_rgba_h(led_rgba, lw, lh);
            texture_from_led_layer(led_rgba, lw, lh, g_led_top[family], false, family);
        }
        if ((family == 3 || family == 4) && !pad_pixels(g_led_top[family]))
            led_fallback_top(trgba, tw, th, family, g_led_top[family]);
        g_pad_log_led_top[family] = led_top_ok;
    }
    size_t fn = 0;
    const unsigned char* face = pad_face_png(family, &fn);
    std::vector<uint8_t> ffile, frgba;
    int fw2 = 0, fh2 = 0;
    if (face && fn) ffile.assign(face, face + fn);
    if (!ffile.empty() && dod3setup::png_rgba(ffile, &frgba, &fw2, &fh2) && fw2 > 0) {
        store_pad_tex(g_pad_face[family], frgba, fw2, fh2);
    }
    std::fprintf(stderr,
                 "[overlay] pad masks family %d front %dx%d top %dx%d bumper %d led_front %d led_top %d\n",
                 family, fw, fh, tw, th, g_pad_log_bumper[family] ? 1 : 0, g_pad_log_led_front[family] ? 1 : 0,
                 g_pad_log_led_top[family] ? 1 : 0);
}

void upload_pad_tex(PadTex& t)
{
    if (t.tex || t.cpu.empty() || t.w <= 0 || t.h <= 0) return;
    t.tex = art_texture(t.cpu, t.w, t.h);
    t.cpu.clear();
    t.cpu.shrink_to_fit();
}

void upload_pad_family(int family)
{
    if (family < 1 || family > 5 || g_pad_uploaded[family]) return;
    const auto t0 = std::chrono::steady_clock::now();
    upload_pad_tex(g_pad_tex[family]);
    upload_pad_tex(g_pad_top[family]);
    upload_pad_tex(g_pad_body[family]);
    upload_pad_tex(g_top_body[family]);
    upload_pad_tex(g_pad_face[family]);
    for (int id = 0; id < 16; id++) upload_pad_tex(g_front_mask[family][id]);
    for (int id = 0; id < 4; id++) upload_pad_tex(g_top_mask[family][id]);
    upload_pad_tex(g_touch_mask[family]);
    upload_pad_tex(g_led_front[family]);
    upload_pad_tex(g_led_top[family]);
    upload_pad_tex(g_touch_cover[family]);
    if (family == 4) upload_pad_tex(g_ps5_l1_cover);
    g_pad_uploaded[family] = true;
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    std::fprintf(stderr, "[overlay] pad masks family %d upload %.1f ms\n", family, ms);
}

constexpr uint32_t kMaskCacheFormat = 1;
constexpr uint32_t kMaskAlgoVersion = 4;

uint64_t fnv1a(uint64_t h, const void* data, size_t n)
{
    const auto* p = static_cast<const unsigned char*>(data);
    for (size_t i = 0; i < n; i++) {
        h ^= p[i];
        h *= 1099511628211ull;
    }
    return h;
}

uint64_t pad_source_hash(int family)
{
    uint64_t h = 14695981039346656037ull;
    const uint32_t algo = kMaskAlgoVersion;
    h = fnv1a(h, &algo, sizeof algo);
    auto add = [&](const unsigned char* p, size_t n) {
        const uint32_t len = (uint32_t)n;
        h = fnv1a(h, &len, sizeof len);
        if (p && n) h = fnv1a(h, p, n);
    };
    size_t n = 0;
    const unsigned char* p = pad_png(family, &n);
    add(p, n);
    p = pad_top_png(family, &n);
    add(p, n);
    p = pad_face_png(family, &n);
    add(p, n);
    p = pad_bumper_png(family, &n);
    add(p, n);
    p = pad_touch_png(family, &n);
    add(p, n);
    p = pad_led_png(family, &n);
    add(p, n);
    p = pad_led_top_png(family, &n);
    add(p, n);
    return h;
}

std::filesystem::path overlay_cache_dir()
{
    const char* ini = dod3_settings_path();
    std::filesystem::path base = (ini && *ini) ? std::filesystem::u8path(ini).parent_path() : std::filesystem::path();
    if (base.empty()) base = ".";
    return base / "cache" / "overlay";
}

std::filesystem::path overlay_cache_file(int family)
{
    return overlay_cache_dir() / ("family" + std::to_string(family) + ".bin");
}

void cache_blobs(int family, std::vector<PadTex*>& out)
{
    out.clear();
    out.push_back(&g_pad_tex[family]);
    out.push_back(&g_pad_top[family]);
    out.push_back(&g_pad_body[family]);
    out.push_back(&g_top_body[family]);
    out.push_back(&g_pad_face[family]);
    for (int id = 0; id < 16; id++) out.push_back(&g_front_mask[family][id]);
    for (int id = 0; id < 4; id++) out.push_back(&g_top_mask[family][id]);
    out.push_back(&g_touch_mask[family]);
    out.push_back(&g_led_front[family]);
    out.push_back(&g_led_top[family]);
    out.push_back(&g_touch_cover[family]);
    if (family == 4) out.push_back(&g_ps5_l1_cover);
}

bool write_cache_u32(FILE* f, uint32_t v) { return std::fwrite(&v, 4, 1, f) == 1; }
bool read_cache_u32(FILE* f, uint32_t* v) { return std::fread(v, 4, 1, f) == 1; }

bool load_pad_cache(int family)
{
    const auto t0 = std::chrono::steady_clock::now();
    const std::filesystem::path path = overlay_cache_file(family);
    FILE* f = std::fopen(path.string().c_str(), "rb");
    if (!f) return false;
    char magic[4] = {};
    uint32_t format = 0, algo = 0, count = 0;
    uint64_t hash = 0;
    bool ok = std::fread(magic, 1, 4, f) == 4 && std::memcmp(magic, "D3MK", 4) == 0 &&
              read_cache_u32(f, &format) && read_cache_u32(f, &algo) &&
              std::fread(&hash, 8, 1, f) == 1 && read_cache_u32(f, &count);
    std::vector<PadTex*> blobs;
    cache_blobs(family, blobs);
    ok = ok && format == kMaskCacheFormat && algo == kMaskAlgoVersion && hash == pad_source_hash(family) &&
         count == blobs.size();
    for (uint32_t i = 0; ok && i < count; i++) {
        uint32_t w = 0, h = 0, raw_n = 0, comp_n = 0;
        ok = read_cache_u32(f, &w) && read_cache_u32(f, &h) && read_cache_u32(f, &raw_n) && read_cache_u32(f, &comp_n);
        if (!ok) break;
        if (w == 0 || h == 0) {
            blobs[i]->w = 0;
            blobs[i]->h = 0;
            blobs[i]->cpu.clear();
            blobs[i]->tried = true;
            continue;
        }
        if (raw_n != w * h * 4 || comp_n == 0 || comp_n > raw_n + 1024) {
            ok = false;
            break;
        }
        std::vector<uint8_t> comp(comp_n), raw(raw_n);
        if (std::fread(comp.data(), 1, comp_n, f) != comp_n) {
            ok = false;
            break;
        }
        uLongf dest = raw_n;
        if (uncompress(raw.data(), &dest, comp.data(), comp_n) != Z_OK || dest != raw_n) {
            ok = false;
            break;
        }
        blobs[i]->w = (int)w;
        blobs[i]->h = (int)h;
        blobs[i]->cpu.swap(raw);
        blobs[i]->tried = true;
        blobs[i]->tex = nullptr;
    }
    float uv[20];
    ok = ok && std::fread(uv, sizeof(float), 20, f) == 20;
    std::fclose(f);
    if (!ok) {
        for (PadTex* t : blobs) {
            t->cpu.clear();
            t->w = 0;
            t->h = 0;
            t->tried = false;
            t->tex = nullptr;
        }
        g_masks_ready[family] = false;
        return false;
    }
    std::memcpy(g_front_uv[family], uv, sizeof(float) * 4);
    std::memcpy(g_top_uv[family], uv + 4, sizeof(float) * 4);
    std::memcpy(g_touch_box[family], uv + 8, sizeof(float) * 4);
    std::memcpy(g_touch_trap[family], uv + 12, sizeof(float) * 6);
    g_masks_ready[family] = true;
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    std::fprintf(stderr, "[overlay] mask cache hit family %d %.1f ms\n", family, ms);
    return true;
}

void write_pad_cache(int family)
{
    const auto t0 = std::chrono::steady_clock::now();
    std::error_code ec;
    std::filesystem::create_directories(overlay_cache_dir(), ec);
    const std::filesystem::path path = overlay_cache_file(family);
    const std::filesystem::path tmp = overlay_cache_dir() / ("family" + std::to_string(family) + ".tmp");
    FILE* f = std::fopen(tmp.string().c_str(), "wb");
    if (!f) return;
    std::vector<PadTex*> blobs;
    cache_blobs(family, blobs);
    const uint64_t hash = pad_source_hash(family);
    const uint32_t count = (uint32_t)blobs.size();
    bool ok = std::fwrite("D3MK", 1, 4, f) == 4 && write_cache_u32(f, kMaskCacheFormat) &&
              write_cache_u32(f, kMaskAlgoVersion) && std::fwrite(&hash, 8, 1, f) == 1 && write_cache_u32(f, count);
    for (PadTex* t : blobs) {
        const uint32_t w = t->w > 0 ? (uint32_t)t->w : 0;
        const uint32_t h = t->h > 0 ? (uint32_t)t->h : 0;
        const uint32_t raw_n = (w && h && t->cpu.size() == (size_t)w * h * 4) ? w * h * 4 : 0;
        if (!raw_n) {
            ok = ok && write_cache_u32(f, 0) && write_cache_u32(f, 0) && write_cache_u32(f, 0) && write_cache_u32(f, 0);
            continue;
        }
        uLongf comp_n = compressBound(raw_n);
        std::vector<uint8_t> comp(comp_n);
        if (compress2(comp.data(), &comp_n, t->cpu.data(), raw_n, Z_BEST_SPEED) != Z_OK) {
            ok = false;
            break;
        }
        ok = ok && write_cache_u32(f, w) && write_cache_u32(f, h) && write_cache_u32(f, raw_n) &&
             write_cache_u32(f, (uint32_t)comp_n) && std::fwrite(comp.data(), 1, comp_n, f) == comp_n;
    }
    float uv[20];
    std::memcpy(uv, g_front_uv[family], sizeof(float) * 4);
    std::memcpy(uv + 4, g_top_uv[family], sizeof(float) * 4);
    std::memcpy(uv + 8, g_touch_box[family], sizeof(float) * 4);
    std::memcpy(uv + 12, g_touch_trap[family], sizeof(float) * 6);
    ok = ok && std::fwrite(uv, sizeof(float), 20, f) == 20;
    std::fclose(f);
    if (!ok) {
        std::filesystem::remove(tmp, ec);
        return;
    }
    std::filesystem::remove(path, ec);
    std::filesystem::rename(tmp, path, ec);
    if (ec) {
        std::filesystem::remove(tmp, ec);
        return;
    }
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    std::fprintf(stderr, "[overlay] mask cache write family %d %.1f ms\n", family, ms);
}

void start_pad_assets()
{
    int expected = 0;
    if (!g_pad_cpu_state.compare_exchange_strong(expected, 1)) return;
    g_pad_stop.store(false, std::memory_order_relaxed);
    g_assets_t0 = std::chrono::steady_clock::now();
    std::fprintf(stderr, "[overlay] assets prepare start\n");
    /* The job owns its loop. It reads embedded sprites, writes only CPU
     * buffers, and never touches ImGui or the graphics device. */
    g_pad_worker = std::thread([] {
        g_pad_cpu_build.store(true, std::memory_order_relaxed);
        g_pad_families_done.store(0, std::memory_order_relaxed);
        g_pad_generating.store(false, std::memory_order_relaxed);
        for (int family = 1; family <= 5; family++) {
            if (g_pad_stop.load(std::memory_order_relaxed)) break;
            if (family < 1 || family > 5) continue;
            if (!load_pad_cache(family)) {
                std::fprintf(stderr, "[overlay] mask cache miss family %d\n", family);
                g_pad_generating.store(true, std::memory_order_relaxed);
                decode_pad_front(family);
                ensure_pad_masks(family);
                write_pad_cache(family);
            }
            g_pad_families_done.store(family, std::memory_order_relaxed);
        }
        g_pad_generating.store(false, std::memory_order_relaxed);
        g_pad_cpu_build.store(false, std::memory_order_relaxed);
        g_pad_cpu_state.store(2, std::memory_order_release);
    });
}

bool pad_assets_ready()
{
    if (g_pad_cpu_state.load(std::memory_order_acquire) != 2) return false;
    for (int family = 1; family <= 5; family++)
        if (!g_pad_uploaded[family]) return false;
    return true;
}

void pump_pad_mask_uploads(int prefer)
{
    if (g_pad_cpu_state.load(std::memory_order_acquire) != 2) return;
    if (prefer >= 1 && prefer <= 5) upload_pad_family(prefer);
    for (int family = 1; family <= 5; family++) {
        if (!g_pad_uploaded[family]) upload_pad_family(family);
    }
    if (!g_assets_done_logged && pad_assets_ready()) {
        g_assets_done_logged = true;
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - g_assets_t0).count();
        std::fprintf(stderr, "[overlay] assets prepare done %.1f ms\n", ms);
    }
}

void draw_assets_loading(float s)
{
    char label[64];
    const int done = g_pad_families_done.load(std::memory_order_relaxed);
    if (done > 0 && done < 5)
        std::snprintf(label, sizeof label, "%s %d/5", tr("Caching..."), done);
    else
        std::snprintf(label, sizeof label, "%s", tr("Caching..."));
    const ImVec2 avail = ImGui::GetContentRegionAvail();
    const ImVec2 ts = ImGui::CalcTextSize(label);
    const ImVec2 pos = ImGui::GetCursorPos();
    ImGui::SetCursorPos(ImVec2(pos.x + std::max(0.0f, (avail.x - ts.x) * 0.5f),
                               pos.y + std::max(0.0f, (avail.y - ts.y) * 0.5f)));
    ImGui::TextUnformatted(label);
    (void)s;
}

void draw_mask_uv(ImDrawList* dl, const PadTex& mask, ImVec2 a, ImVec2 b, ImVec2 uv0, ImVec2 uv1, float amount)
{
    if (amount <= 0.02f || !mask.tex) return;
    dl->AddImage(mask.tex->GetTexRef(), a, b, uv0, uv1, IM_COL32(232, 36, 52, (int)(90 + 165 * amount)));
}

/* The launcher's button-prompt style, when the player picked one. Keyboard
 * and Auto leave the diagram to the pad that is plugged in. */
int prompt_family()
{
    const char* p = getenv("DOD3_PROMPTS");
    if (!p || !*p) return 0;
    if (!strcmp(p, "xbox")) return 1;
    if (!strcmp(p, "ps3")) return 2;
    if (!strcmp(p, "ps4")) return 3;
    if (!strcmp(p, "ps5")) return 4;
    if (!strcmp(p, "switch")) return 5;
    return 0;
}

int sdl_family()
{
    SDL_Gamepad* g = pad0();
    if (!g) return 2;   /* PS3, the game's own pad, when nothing is connected */
    switch (SDL_GetGamepadType(g)) {
    case SDL_GAMEPAD_TYPE_PS5: return 4;
    case SDL_GAMEPAD_TYPE_PS4: return 3;
    case SDL_GAMEPAD_TYPE_PS3: return 2;
    case SDL_GAMEPAD_TYPE_XBOX360:
    case SDL_GAMEPAD_TYPE_XBOXONE: return 1;
    case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_PRO:
    case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_LEFT:
    case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_RIGHT:
    case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_PAIR: return 5;
    default: return 2;
    }
}

struct LivePad {
    bool down[16] = {};
    float trig[2] = {};
    float lx = 0, ly = 0, rx = 0, ry = 0;
};

LivePad live_pad()
{
    LivePad s;
    SDL_Gamepad* g = pad0();
    if (!g) return s;
    auto axis = [&](SDL_GamepadAxis a) {
        return std::clamp(SDL_GetGamepadAxis(g, a) / 32767.0f, -1.0f, 1.0f);
    };
    s.lx = axis(SDL_GAMEPAD_AXIS_LEFTX);
    s.ly = axis(SDL_GAMEPAD_AXIS_LEFTY);
    s.rx = axis(SDL_GAMEPAD_AXIS_RIGHTX);
    s.ry = axis(SDL_GAMEPAD_AXIS_RIGHTY);
    s.trig[0] = std::clamp(SDL_GetGamepadAxis(g, SDL_GAMEPAD_AXIS_LEFT_TRIGGER) / 32767.0f, 0.0f, 1.0f);
    s.trig[1] = std::clamp(SDL_GetGamepadAxis(g, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER) / 32767.0f, 0.0f, 1.0f);
    s.down[0] = SDL_GetGamepadButton(g, SDL_GAMEPAD_BUTTON_BACK);
    s.down[1] = SDL_GetGamepadButton(g, SDL_GAMEPAD_BUTTON_LEFT_STICK);
    s.down[2] = SDL_GetGamepadButton(g, SDL_GAMEPAD_BUTTON_RIGHT_STICK);
    s.down[3] = SDL_GetGamepadButton(g, SDL_GAMEPAD_BUTTON_START);
    s.down[4] = SDL_GetGamepadButton(g, SDL_GAMEPAD_BUTTON_DPAD_UP);
    s.down[5] = SDL_GetGamepadButton(g, SDL_GAMEPAD_BUTTON_DPAD_RIGHT);
    s.down[6] = SDL_GetGamepadButton(g, SDL_GAMEPAD_BUTTON_DPAD_DOWN);
    s.down[7] = SDL_GetGamepadButton(g, SDL_GAMEPAD_BUTTON_DPAD_LEFT);
    s.down[8] = s.trig[0] > 0.08f;
    s.down[9] = s.trig[1] > 0.08f;
    s.down[10] = SDL_GetGamepadButton(g, SDL_GAMEPAD_BUTTON_LEFT_SHOULDER);
    s.down[11] = SDL_GetGamepadButton(g, SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER);
    s.down[12] = SDL_GetGamepadButton(g, SDL_GAMEPAD_BUTTON_NORTH);
    s.down[13] = SDL_GetGamepadButton(g, SDL_GAMEPAD_BUTTON_EAST);
    s.down[14] = SDL_GetGamepadButton(g, SDL_GAMEPAD_BUTTON_SOUTH);
    s.down[15] = SDL_GetGamepadButton(g, SDL_GAMEPAD_BUTTON_WEST);
    return s;
}


void draw_glow(ImDrawList* dl, ImVec2 c, float rw, float rh, int id, float amount)
{
    if (amount <= 0.02f) return;
    const int a = (int)(40 + 150 * amount);
    const ImU32 fill = IM_COL32(222, 48, 62, a);
    const ImU32 ring = IM_COL32(255, 220, 224, (int)(80 + 160 * amount));
    const bool box = id == 0 || id == 3;
    if (box) {
        const float rad = std::min(rw, rh) * 0.7f;
        dl->AddRectFilled(c - ImVec2(rw, rh), c + ImVec2(rw, rh), fill, rad);
        dl->AddRect(c - ImVec2(rw, rh), c + ImVec2(rw, rh), ring, rad, 0, 1.6f);
        return;
    }
    dl->AddCircleFilled(c, rw, fill, 28);
    dl->AddCircle(c, rw, ring, 28, 1.6f);
}


void draw_stick(ImDrawList* dl, ImVec2 c, float socket, float cap_r, float x, float y, bool click)
{
    const float len = std::sqrt(x * x + y * y);
    if (len > 1.0f) {
        x /= len;
        y /= len;
    }
    const float travel = std::max(0.0f, socket - cap_r);
    const ImVec2 cap = c + ImVec2(x * travel, y * travel);
    const float cr = cap_r;
    if (click) {
        dl->AddCircleFilled(c, socket * 0.92f, IM_COL32(222, 48, 62, 70), 28);
        dl->AddCircle(c, socket * 0.92f, kCrimson, 28, 2.0f);
    }
    dl->AddCircleFilled(cap, cr, click ? IM_COL32(222, 48, 62, 210) : IM_COL32(236, 236, 240, 200), 24);
    dl->AddCircle(cap, cr, click ? IM_COL32(255, 230, 232, 255) : IM_COL32(255, 255, 255, 230), 24, 1.5f);
    dl->AddCircle(cap, cr * 0.42f, IM_COL32(20, 20, 24, 160), 16, 1.2f);
}

struct LightRgb { int r, g, b; };

LightRgb g_lb_static{ 255, 160, 196 };
LightRgb g_lb_low{ 235, 30, 40 };
LightRgb g_lb_intoner{ 130, 10, 22 };
const LightRgb kLbStaticDefault{ 255, 160, 196 };
const LightRgb kLbLowDefault{ 235, 30, 40 };
const LightRgb kLbIntonerDefault{ 130, 10, 22 };
bool g_lb_on = false;
bool g_lb_blink = false;
bool g_lb_intoner_blink = false;
bool g_lb_loaded = false;
bool g_lb_picker = false;
bool g_lb_picker_open = false;
bool g_lb_cancel = false;
bool g_lb_hexpad = false;
ImGuiID g_lb_circle_id[3] = {};
ImGuiID g_lb_check_id = 0;
ImGuiID g_touch_btn_id = 0;
ImGuiID g_reset_btn_id = 0;
ImGuiID g_chip_left_bottom = 0;
ImGuiID g_chip_right_bottom = 0;
ImGuiWindow* g_chip_window = nullptr;
ImGuiID g_center_focus_prev = 0;
ImGuiID g_lb_preset_id[9] = {};
ImGuiID g_lb_hex_id = 0;
ImGuiID g_lb_hexbtn_id = 0;
ImGuiID g_lb_blink_id = 0;
ImGuiID g_lb_apply_id = 0;
ImGuiID g_lb_cancel_id = 0;
bool g_lb_picker_focus = false;
float g_lb_h = 0, g_lb_s = 0, g_lb_v = 1;
char g_lb_hex[8] = "#FFFFFF";
int g_lb_pick = -1;
LightRgb g_lb_temp{};
LightRgb g_lb_saved{};
bool g_lb_temp_blink = false;
bool g_lb_saved_blink = false;
SDL_JoystickID g_lb_pad = 0;
uint64_t g_lb_led_us = 0;
LightRgb g_lb_sent{ -1, -1, -1 };
LightRgb g_lb_preview{ 0, 80, 255 };

bool parse_rgb(const char* text, LightRgb* out)
{
    if (!text || !*text || !out) return false;
    int r = 0, g = 0, b = 0;
    if (sscanf(text, "%d,%d,%d", &r, &g, &b) != 3) return false;
    out->r = std::clamp(r, 0, 255);
    out->g = std::clamp(g, 0, 255);
    out->b = std::clamp(b, 0, 255);
    return true;
}

void format_rgb(const LightRgb& c, char* buf, size_t n)
{
    snprintf(buf, n, "%d,%d,%d", c.r, c.g, c.b);
}

int g_trig_mode[2] = { 0, 0 };
bool g_trig_loaded = false;
int g_trig_sent[2] = { -1, -1 };

int parse_trig_mode(const char* text)
{
    if (!text || !*text || !strcmp(text, "off") || !strcmp(text, "0")) return 0;
    if (!strcmp(text, "resist") || !strcmp(text, "resistance") || !strcmp(text, "1")) return 1;
    if (!strcmp(text, "vibrate") || !strcmp(text, "vibration") || !strcmp(text, "2")) return 2;
    return 0;
}

const char* trig_mode_key(int mode)
{
    return mode == 1 ? "resist" : mode == 2 ? "vibrate" : "off";
}

void load_triggers()
{
    if (g_trig_loaded) return;
    g_trig_loaded = true;
    g_trig_mode[0] = parse_trig_mode(getenv("DOD3_TRIGGERS_L"));
    g_trig_mode[1] = parse_trig_mode(getenv("DOD3_TRIGGERS_R"));
}

void pack_trigger_effect(uint8_t* effect, int mode)
{
    std::memset(effect, 0, 11);
    if (mode <= 0) {
        effect[0] = 0x05;
        return;
    }
    const int start = mode == 1 ? 2 : 0;
    const int strength = mode == 1 ? 6 : 4;
    uint16_t active = 0;
    uint32_t packed = 0;
    for (int zone = start; zone < 10; zone++) {
        active = (uint16_t)(active | (1u << zone));
        packed |= (uint32_t)((strength - 1) & 7) << (3 * zone);
    }
    effect[0] = mode == 1 ? 0x21 : 0x26;
    effect[1] = (uint8_t)(active & 0xff);
    effect[2] = (uint8_t)(active >> 8);
    effect[3] = (uint8_t)(packed & 0xff);
    effect[4] = (uint8_t)((packed >> 8) & 0xff);
    effect[5] = (uint8_t)((packed >> 16) & 0xff);
    effect[6] = (uint8_t)((packed >> 24) & 0xff);
    if (mode == 2) effect[9] = 18;
}

void apply_trigger_effects()
{
    load_triggers();
    SDL_Gamepad* g = pad0();
    if (!g || SDL_GetGamepadType(g) != SDL_GAMEPAD_TYPE_PS5) return;
    if (g_trig_sent[0] == g_trig_mode[0] && g_trig_sent[1] == g_trig_mode[1]) return;
    uint8_t effect[47] = {};
    /* DualSense flag0: bit 2 right trigger, bit 3 left trigger. */
    effect[0] = 0x04 | 0x08;
    pack_trigger_effect(effect + 10, g_trig_mode[1]);
    pack_trigger_effect(effect + 21, g_trig_mode[0]);
    if (SDL_SendGamepadEffect(g, effect, (int)sizeof effect)) {
        g_trig_sent[0] = g_trig_mode[0];
        g_trig_sent[1] = g_trig_mode[1];
    }
}

void load_lightbar()
{
    if (g_lb_loaded) return;
    g_lb_loaded = true;
    const char* on = getenv("DOD3_LIGHTBAR");
    g_lb_on = on && atoi(on) == 1;
    parse_rgb(getenv("DOD3_LIGHTBAR_STATIC"), &g_lb_static);
    parse_rgb(getenv("DOD3_LIGHTBAR_LOWHP"), &g_lb_low);
    parse_rgb(getenv("DOD3_LIGHTBAR_INTONER"), &g_lb_intoner);
    const char* blink = getenv("DOD3_LIGHTBAR_LOWHP_BLINK");
    g_lb_blink = blink && atoi(blink) == 1;
    const char* intoner_blink = getenv("DOD3_LIGHTBAR_INTONER_BLINK");
    g_lb_intoner_blink = intoner_blink && atoi(intoner_blink) == 1;
}

void save_lightbar_color(const char* key, const LightRgb& c)
{
    char buf[32];
    format_rgb(c, buf, sizeof buf);
    dod3_setenv(key, buf, 1);
    persist_ini(key, buf);
}

bool lightbar_low_hp()
{
    Dod3PlayerVitals v{};
    if (!dod3_player_vitals(&v) || !v.in_play || v.intoner) return false;
    return v.hp > 0 && v.hp_max > 0 && v.hp * 4 <= v.hp_max;
}

LightRgb lightbar_wanted()
{
    load_lightbar();
    Dod3PlayerVitals v{};
    if (dod3_player_vitals(&v) && v.in_play) {
        if (v.intoner) return g_lb_intoner;
        if (v.hp > 0 && v.hp_max > 0 && v.hp * 4 <= v.hp_max) return g_lb_low;   /* 25% or less */
    }
    return g_lb_static;
}

LightRgb lightbar_pulse(LightRgb c)
{
    const float t = (float)(dod3_now_us() % 571000) / 571000.0f;   /* about 1.75 Hz */
    const float k = 0.16f + 0.84f * (0.5f + 0.5f * std::sin(t * 6.2831853f));
    return { (int)(c.r * k + 0.5f), (int)(c.g * k + 0.5f), (int)(c.b * k + 0.5f) };
}

LightRgb lightbar_output(bool* blinking)
{
    load_lightbar();
    if (g_lb_picker) {
        const bool blink = (g_lb_pick == 1 || g_lb_pick == 2) && g_lb_temp_blink;
        if (blinking) *blinking = blink;
        return blink ? lightbar_pulse(g_lb_temp) : g_lb_temp;
    }
    LightRgb want = lightbar_wanted();
    Dod3PlayerVitals v{};
    const bool have = dod3_player_vitals(&v) && v.in_play;
    const bool blink = g_lb_on && ((have && v.intoner && g_lb_intoner_blink) || (g_lb_blink && lightbar_low_hp()));
    if (blinking) *blinking = blink;
    return blink ? lightbar_pulse(want) : want;
}

void lightbar_tick()
{
    bool blinking = false;
    const LightRgb want = lightbar_output(&blinking);
    g_lb_preview = want;
    SDL_Gamepad* g = pad0();
    if (!g) {
        g_lb_pad = 0;
        return;
    }
    const SDL_GamepadType type = SDL_GetGamepadType(g);
    if (type != SDL_GAMEPAD_TYPE_PS4 && type != SDL_GAMEPAD_TYPE_PS5) return;
    if (!g_lb_on && !g_lb_picker) return;
    const uint64_t now = dod3_now_us();
    if (blinking && g_lb_led_us && now - g_lb_led_us < 45000) return;
    const SDL_JoystickID id = SDL_GetGamepadID(g);
    if (!blinking && id == g_lb_pad && want.r == g_lb_sent.r && want.g == g_lb_sent.g && want.b == g_lb_sent.b) return;
    if (SDL_SetGamepadLED(g, (Uint8)want.r, (Uint8)want.g, (Uint8)want.b)) {
        g_lb_pad = id;
        g_lb_sent = want;
        g_lb_led_us = now;
    }
}

void open_light_picker(int which)
{
    load_lightbar();
    g_lb_pick = which;
    g_lb_temp = which == 1 ? g_lb_low : which == 2 ? g_lb_intoner : g_lb_static;
    g_lb_saved = g_lb_temp;
    g_lb_temp_blink = which == 2 ? g_lb_intoner_blink : g_lb_blink;
    g_lb_saved_blink = g_lb_temp_blink;
    g_lb_picker = true;
    g_lb_picker_open = true;
    g_lb_picker_focus = true;
    g_lb_cancel = false;
    g_lb_hexpad = false;
    ImGui::ColorConvertRGBtoHSV(g_lb_temp.r / 255.0f, g_lb_temp.g / 255.0f, g_lb_temp.b / 255.0f, g_lb_h, g_lb_s, g_lb_v);
    snprintf(g_lb_hex, sizeof g_lb_hex, "#%02X%02X%02X", g_lb_temp.r, g_lb_temp.g, g_lb_temp.b);
    g_lb_sent = { -1, -1, -1 };
}

void lightbar_sync_rgb_from_hsv()
{
    float r = 0, g = 0, b = 0;
    ImGui::ColorConvertHSVtoRGB(g_lb_h, g_lb_s, g_lb_v, r, g, b);
    g_lb_temp.r = std::clamp((int)(r * 255.0f + 0.5f), 0, 255);
    g_lb_temp.g = std::clamp((int)(g * 255.0f + 0.5f), 0, 255);
    g_lb_temp.b = std::clamp((int)(b * 255.0f + 0.5f), 0, 255);
    snprintf(g_lb_hex, sizeof g_lb_hex, "#%02X%02X%02X", g_lb_temp.r, g_lb_temp.g, g_lb_temp.b);
    g_lb_sent = { -1, -1, -1 };
}

void lightbar_sync_hsv_from_rgb()
{
    ImGui::ColorConvertRGBtoHSV(g_lb_temp.r / 255.0f, g_lb_temp.g / 255.0f, g_lb_temp.b / 255.0f, g_lb_h, g_lb_s, g_lb_v);
    snprintf(g_lb_hex, sizeof g_lb_hex, "#%02X%02X%02X", g_lb_temp.r, g_lb_temp.g, g_lb_temp.b);
    g_lb_sent = { -1, -1, -1 };
}

void reset_lightbar_defaults()
{
    g_lb_static = kLbStaticDefault;
    g_lb_low = kLbLowDefault;
    g_lb_intoner = kLbIntonerDefault;
    g_lb_blink = false;
    g_lb_intoner_blink = false;
    dod3_setenv("DOD3_LIGHTBAR_STATIC", "255,160,196", 1);
    dod3_setenv("DOD3_LIGHTBAR_LOWHP", "235,30,40", 1);
    dod3_setenv("DOD3_LIGHTBAR_INTONER", "130,10,22", 1);
    dod3_setenv("DOD3_LIGHTBAR_LOWHP_BLINK", "0", 1);
    dod3_setenv("DOD3_LIGHTBAR_INTONER_BLINK", "0", 1);
    persist_ini("DOD3_LIGHTBAR_STATIC", nullptr);
    persist_ini("DOD3_LIGHTBAR_LOWHP", nullptr);
    persist_ini("DOD3_LIGHTBAR_INTONER", nullptr);
    persist_ini("DOD3_LIGHTBAR_LOWHP_BLINK", nullptr);
    persist_ini("DOD3_LIGHTBAR_INTONER_BLINK", nullptr);
    g_lb_sent = { -1, -1, -1 };
}

void close_light_picker(bool apply)
{
    if (apply && g_lb_pick >= 0) {
        LightRgb* dst = g_lb_pick == 1 ? &g_lb_low : g_lb_pick == 2 ? &g_lb_intoner : &g_lb_static;
        *dst = g_lb_temp;
        save_lightbar_color(g_lb_pick == 1 ? "DOD3_LIGHTBAR_LOWHP" : g_lb_pick == 2 ? "DOD3_LIGHTBAR_INTONER" : "DOD3_LIGHTBAR_STATIC",
                            *dst);
        if (g_lb_pick == 1) {
            g_lb_blink = g_lb_temp_blink;
            dod3_setenv("DOD3_LIGHTBAR_LOWHP_BLINK", g_lb_blink ? "1" : "0", 1);
            persist_ini("DOD3_LIGHTBAR_LOWHP_BLINK", g_lb_blink ? "1" : nullptr);
        } else if (g_lb_pick == 2) {
            g_lb_intoner_blink = g_lb_temp_blink;
            dod3_setenv("DOD3_LIGHTBAR_INTONER_BLINK", g_lb_intoner_blink ? "1" : "0", 1);
            persist_ini("DOD3_LIGHTBAR_INTONER_BLINK", g_lb_intoner_blink ? "1" : nullptr);
        }
    } else if (g_lb_pick >= 0) {
        LightRgb* dst = g_lb_pick == 1 ? &g_lb_low : g_lb_pick == 2 ? &g_lb_intoner : &g_lb_static;
        *dst = g_lb_saved;
        if (g_lb_pick == 1) g_lb_blink = g_lb_saved_blink;
        if (g_lb_pick == 2) g_lb_intoner_blink = g_lb_saved_blink;
    }
    g_lb_picker = false;
    g_lb_picker_open = false;
    g_lb_pick = -1;
    g_lb_cancel = false;
    g_lb_hexpad = false;
    g_lb_sent = { -1, -1, -1 };
}

bool parse_hex_rgb(const char* text, LightRgb* out)
{
    if (!text || !out) return false;
    if (*text == '#') text++;
    unsigned v = 0;
    if (sscanf(text, "%x", &v) != 1) return false;
    if (std::strlen(text) < 6) return false;
    out->r = (int)((v >> 16) & 255);
    out->g = (int)((v >> 8) & 255);
    out->b = (int)(v & 255);
    return true;
}

void draw_light_pill(ImDrawList* dl, float cx, float y, float pill_w, float pill_h, float s, bool inside)
{
    auto px = [s](float v) { return v * s; };
    if (!g_edit && !g_lb_on) return;
    const ImVec2 a(cx - pill_w * 0.5f, y);
    const ImVec2 b(cx + pill_w * 0.5f, y + pill_h);
    dl->AddRectFilled(a, b, IM_COL32(18, 16, 22, 230), px(12));
    dl->AddRect(a, b, IM_COL32(255, 255, 255, 28), px(12), 0, 1.2f);
    if (!g_edit) {
        const char* on = tr("Custom lightbar on");
        const ImVec2 ts = ImGui::CalcTextSize(on);
        const float bw = ts.x + px(16);
        const float bh = ts.y + px(6);
        const ImVec2 sa(cx - bw * 0.5f, y + (pill_h - bh) * 0.5f);
        const ImVec2 sb(sa.x + bw, sa.y + bh);
        dl->AddRectFilled(sa, sb, IM_COL32(18, 16, 22, 110), bh * 0.5f);
        dl->AddRect(sa, sb, IM_COL32(255, 255, 255, 36), bh * 0.5f, 0, 1.0f);
        dl->AddText(ImVec2(cx - ts.x * 0.5f, sa.y + (bh - ts.y) * 0.5f), IM_COL32(236, 236, 240, 200), on);
        return;
    }
    const float rad = std::clamp(px(11.0f), px(9.0f), px(15.0f));
    const float gap = rad * 3.0f;
    const float row_y = y + px(8) + rad;
    const char* labels[3] = { tr("Normal"), tr("Low HP"), tr("Intoner") };
    const LightRgb cols[3] = { g_lb_static, g_lb_low, g_lb_intoner };
    const bool circles_on = inside && g_lb_on;
    if (!circles_on) {
        ImGui::BeginDisabled();
        ImGui::PushItemFlag(ImGuiItemFlags_NoNav, true);
    }
    for (int i = 0; i < 3; i++) {
        const ImVec2 at(cx + (float)(i - 1) * gap, row_y);
        ImGui::SetCursorScreenPos(ImVec2(at.x - rad, at.y - rad));
        ImGui::PushID(700 + i);
        const bool pressed = ImGui::InvisibleButton("##lbdot", ImVec2(rad * 2.0f, rad * 2.0f));
        g_lb_circle_id[i] = ImGui::GetItemID();
        const bool hovered = ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled);
        const bool focused = ImGui::IsItemFocused();
        const int dim = circles_on ? 255 : 90;
        dl->AddCircleFilled(at, rad, IM_COL32(cols[i].r, cols[i].g, cols[i].b, dim), 24);
        dl->AddCircle(at, rad, IM_COL32(255, 255, 255, hovered || focused ? 230 : 140), 24, 1.6f);
        if (focused) dl->AddCircle(at, rad + px(3), kCrimson, 24, 2.2f);
        if (hovered && circles_on && !ImGui::IsPopupOpen("##lb_picker")) ImGui::SetTooltip("%s", labels[i]);
        if (focused && !hovered && !ImGui::IsPopupOpen("##lb_picker")) {
            const ImVec2 ts = ImGui::CalcTextSize(labels[i]);
            dl->AddText(ImVec2(at.x - ts.x * 0.5f, at.y - rad - ts.y - px(3)), IM_COL32(255, 236, 238, 255), labels[i]);
        }
        if (pressed && circles_on) open_light_picker(i);
        ImGui::PopID();
    }
    if (!circles_on) {
        ImGui::PopItemFlag();
        ImGui::EndDisabled();
    }
    const char* light = tr("Custom lightbar");
    const float lw = std::min(pill_w - px(16), ImGui::CalcTextSize(light).x + px(46));
    ImGui::SetCursorScreenPos(ImVec2(cx - lw * 0.5f, y + pill_h - ImGui::GetFrameHeight() - px(6)));
    if (ImGui::Checkbox(light, &g_lb_on)) {
        dod3_setenv("DOD3_LIGHTBAR", g_lb_on ? "1" : "0", 1);
        persist_ini("DOD3_LIGHTBAR", g_lb_on ? "1" : nullptr);
        g_lb_sent = { -1, -1, -1 };
        if (!g_lb_on) {
            SDL_Gamepad* pad = pad0();
            if (pad) {
                const SDL_GamepadType type = SDL_GetGamepadType(pad);
                if (type == SDL_GAMEPAD_TYPE_PS4 || type == SDL_GAMEPAD_TYPE_PS5)
                    SDL_SetGamepadLED(pad, 0, 0, 255);
            }
        }
    }
    g_lb_check_id = ImGui::GetItemID();
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("%s", tr("In play: Intoner Mode > low health > normal color; off leaves the controller LED as is"));
    focus_ring();
    if (circles_on && !ImGui::IsPopupOpen("##lb_picker")) {
        const ImGuiID focus = ImGui::GetFocusID();
        ImGuiWindow* window = ImGui::GetCurrentWindow();
        auto move_to = [&](ImGuiID id) {
            if (!id) return;
            ImGuiWindow* dest = window;
            if ((id == g_chip_left_bottom || id == g_chip_right_bottom) && g_chip_window) dest = g_chip_window;
            ImGui::SetFocusID(id, dest);
            ImGui::NavMoveRequestCancel();
        };
        if (focus == g_lb_check_id && ImGui::IsKeyPressed(ImGuiKey_GamepadDpadUp, false))
            move_to(g_lb_circle_id[0]);
        for (int i = 0; i < 3; i++) {
            if (focus != g_lb_circle_id[i]) continue;
            if (ImGui::IsKeyPressed(ImGuiKey_GamepadDpadDown, false)) move_to(g_lb_check_id);
        }
        if (focus == g_lb_check_id && nav_left_pressed())
            move_to(g_chip_left_bottom);
        if (focus == g_lb_check_id && nav_right_pressed())
            move_to(g_chip_right_bottom);
    }
}

void draw_light_picker(float s)
{
    auto px = [s](float v) { return v * s; };
    if (g_lb_picker_open) {
        ImGui::OpenPopup("##lb_picker");
        g_lb_picker_open = false;
    }
    if (!g_lb_picker) return;
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(vp->GetCenter(), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(px(500), 0), ImGuiCond_Appearing);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, px(12));
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, px(10));
    if (!ImGui::BeginPopup("##lb_picker")) {
        ImGui::PopStyleVar(2);
        if (g_lb_picker) close_light_picker(false);
        return;
    }

    const float wheel = px(196);
    const ImVec2 wheel_pos = ImGui::GetCursorScreenPos();
    ImGui::InvisibleButton("##lb_wheel", ImVec2(wheel, wheel));
    const bool wheel_held = ImGui::IsItemActive();
    const ImVec2 center(wheel_pos.x + wheel * 0.5f, wheel_pos.y + wheel * 0.5f);
    const float outer = wheel * 0.48f;
    const float inner = outer - px(16);
    const float tri_r = inner - px(10);
    /* Static equilateral triangle: hue at the top, white at lower left, black at lower right. */
    const ImVec2 hue_v(center.x, center.y - tri_r);
    const ImVec2 white_v(center.x - tri_r * 0.866f, center.y + tri_r * 0.5f);
    const ImVec2 black_v(center.x + tri_r * 0.866f, center.y + tri_r * 0.5f);

    auto apply_sv_point = [&](ImVec2 p) {
        if (!ImTriangleContainsPoint(hue_v, white_v, black_v, p))
            p = ImTriangleClosestPoint(hue_v, white_v, black_v, p);
        float wh = 0, ww = 0, wb = 0;
        ImTriangleBarycentricCoords(hue_v, white_v, black_v, p, wh, ww, wb);
        g_lb_v = std::clamp(1.0f - wb, 0.0001f, 1.0f);
        g_lb_s = std::clamp(wh / g_lb_v, 0.0001f, 1.0f);
        lightbar_sync_rgb_from_hsv();
    };

    if (wheel_held) {
        const ImVec2 m = ImGui::GetIO().MousePos;
        const float dx = m.x - center.x, dy = m.y - center.y;
        const float dist = std::hypot(dx, dy);
        if (dist >= inner - px(4) && dist <= outer + px(6)) {
            float hue = std::atan2(dy, dx) / (2.0f * 3.14159265f);
            if (hue < 0.0f) hue += 1.0f;
            g_lb_h = hue;
            lightbar_sync_rgb_from_hsv();
        } else if (ImTriangleContainsPoint(hue_v, white_v, black_v, m) || dist < inner) {
            apply_sv_point(m);
        }
    }

    if (SDL_Gamepad* pad = pad0()) {
        const float lx = SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_LEFTX) / 32767.0f;
        const float ly = SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_LEFTY) / 32767.0f;
        if (std::hypot(lx, ly) > 0.35f) {
            float hue = std::atan2(ly, lx) / (2.0f * 3.14159265f);
            if (hue < 0.0f) hue += 1.0f;
            g_lb_h = hue;
            lightbar_sync_rgb_from_hsv();
        }
        const float rx = SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_RIGHTX) / 32767.0f;
        const float ry = SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_RIGHTY) / 32767.0f;
        if (std::hypot(rx, ry) > 0.18f) {
            const float vv = 1.0f - std::clamp(g_lb_v, 0.0001f, 1.0f);
            const float uu = std::clamp(g_lb_s, 0.0001f, 1.0f) * g_lb_v;
            const float ww = 1.0f - uu - vv;
            ImVec2 p(uu * hue_v.x + ww * white_v.x + vv * black_v.x, uu * hue_v.y + ww * white_v.y + vv * black_v.y);
            const float dt = ImGui::GetIO().DeltaTime;
            p.x += rx * tri_r * 1.35f * dt;
            p.y += ry * tri_r * 1.35f * dt;
            apply_sv_point(p);
        }
    }

    ImDrawList* wdl = ImGui::GetWindowDrawList();
    for (int i = 0; i < 64; i++) {
        const float a0 = (float)i / 64.0f * 6.2831853f;
        const float a1 = (float)(i + 1) / 64.0f * 6.2831853f;
        float r = 0, g = 0, b = 0;
        ImGui::ColorConvertHSVtoRGB((float)i / 64.0f, 1.0f, 1.0f, r, g, b);
        const ImU32 col = IM_COL32((int)(r * 255), (int)(g * 255), (int)(b * 255), 255);
        wdl->AddTriangleFilled(center,
                               ImVec2(center.x + std::cos(a0) * outer, center.y + std::sin(a0) * outer),
                               ImVec2(center.x + std::cos(a1) * outer, center.y + std::sin(a1) * outer), col);
        wdl->AddTriangleFilled(center,
                               ImVec2(center.x + std::cos(a0) * inner, center.y + std::sin(a0) * inner),
                               ImVec2(center.x + std::cos(a1) * inner, center.y + std::sin(a1) * inner),
                               IM_COL32(18, 16, 22, 255));
    }
    const int steps = 28;
    for (int y = 0; y < steps; y++) {
        for (int x = 0; x < steps - y; x++) {
            auto at = [&](int ix, int iy) {
                const float fx = (float)ix / (float)steps;
                const float fy = (float)iy / (float)steps;
                const float fz = 1.0f - fx - fy;
                return ImVec2(hue_v.x * fz + white_v.x * fx + black_v.x * fy,
                              hue_v.y * fz + white_v.y * fx + black_v.y * fy);
            };
            auto paint = [&](ImVec2 p) {
                float wh = 0, ww = 0, wb = 0;
                ImTriangleBarycentricCoords(hue_v, white_v, black_v, p, wh, ww, wb);
                const float v = std::clamp(1.0f - wb, 0.0f, 1.0f);
                const float sat = v > 0.0001f ? std::clamp(wh / v, 0.0f, 1.0f) : 0.0f;
                float r = 0, g = 0, b = 0;
                ImGui::ColorConvertHSVtoRGB(g_lb_h, sat, v, r, g, b);
                return IM_COL32((int)(r * 255), (int)(g * 255), (int)(b * 255), 255);
            };
            const ImVec2 p00 = at(x, y), p10 = at(x + 1, y), p01 = at(x, y + 1);
            wdl->AddTriangleFilled(p00, p10, p01, paint(ImVec2((p00.x + p10.x + p01.x) / 3.0f, (p00.y + p10.y + p01.y) / 3.0f)));
            if (x + y < steps - 1) {
                const ImVec2 p11 = at(x + 1, y + 1);
                wdl->AddTriangleFilled(p10, p11, p01, paint(ImVec2((p10.x + p11.x + p01.x) / 3.0f, (p10.y + p11.y + p01.y) / 3.0f)));
            }
        }
    }
    const float hue_ang = g_lb_h * 6.2831853f;
    const float mark_r = (inner + outer) * 0.5f;
    const ImVec2 hue_mark(center.x + std::cos(hue_ang) * mark_r, center.y + std::sin(hue_ang) * mark_r);
    wdl->AddCircle(hue_mark, px(6), IM_COL32(255, 255, 255, 255), 16, 2.0f);
    const float vv = 1.0f - std::clamp(g_lb_v, 0.0f, 1.0f);
    const float uu = std::clamp(g_lb_s, 0.0f, 1.0f) * g_lb_v;
    const float ww = std::max(0.0f, 1.0f - uu - vv);
    const ImVec2 sv_mark(uu * hue_v.x + ww * white_v.x + vv * black_v.x, uu * hue_v.y + ww * white_v.y + vv * black_v.y);
    wdl->AddCircle(sv_mark, px(5), IM_COL32(255, 255, 255, 255), 16, 2.0f);
    wdl->AddCircle(sv_mark, px(6.5f), IM_COL32(20, 16, 22, 220), 16, 1.2f);

    ImGui::SameLine();
    ImGui::BeginGroup();
    const LightRgb presets[] = {
        { 0, 80, 255 }, { 220, 32, 48 }, { 255, 196, 64 }, { 0, 210, 220 }, { 40, 190, 110 },
        { 150, 80, 220 }, { 255, 140, 40 }, { 255, 110, 170 }, { 240, 240, 245 },
    };
    for (int i = 0; i < 9; i++) {
        if (i % 3) ImGui::SameLine();
        ImGui::PushID(800 + i);
        const ImVec2 p = ImGui::GetCursorScreenPos();
        const float rad = px(9);
        if (ImGui::InvisibleButton("##preset", ImVec2(rad * 2.0f, rad * 2.0f))) {
            g_lb_temp = presets[i];
            lightbar_sync_hsv_from_rgb();
        }
        g_lb_preset_id[i] = ImGui::GetItemID();
        ImDrawList* pdl = ImGui::GetWindowDrawList();
        const ImVec2 at(p.x + rad, p.y + rad);
        pdl->AddCircleFilled(at, rad, IM_COL32(presets[i].r, presets[i].g, presets[i].b, 255), 20);
        pdl->AddCircle(at, rad, IM_COL32(255, 255, 255, ImGui::IsItemFocused() || ImGui::IsItemHovered() ? 230 : 140), 20, 1.4f);
        if (ImGui::IsItemFocused()) pdl->AddCircle(at, rad + px(2), kCrimson, 20, 2.0f);
        ImGui::PopID();
    }
    ImGui::SetNextItemWidth(px(92));
    if (ImGui::InputText("##lbhex", g_lb_hex, sizeof g_lb_hex, ImGuiInputTextFlags_CharsUppercase)) {
        LightRgb parsed{};
        if (parse_hex_rgb(g_lb_hex, &parsed)) {
            g_lb_temp = parsed;
            lightbar_sync_hsv_from_rgb();
        }
    }
    g_lb_hex_id = ImGui::GetItemID();
    if (ImGui::IsItemActivated() || (ImGui::IsItemFocused() && ImGui::IsKeyPressed(ImGuiKey_GamepadFaceDown)))
        g_lb_hexpad = true;
    focus_ring();
    ImGui::SameLine();
    if (ImGui::Button("HEX", ImVec2(px(42), 0))) g_lb_hexpad = true;
    g_lb_hexbtn_id = ImGui::GetItemID();
    focus_ring();
    g_lb_blink_id = 0;
    if (g_lb_pick == 1 || g_lb_pick == 2) {
        const char* blink_label = g_lb_pick == 2 ? tr("Blink in Intoner Mode") : tr("Blink on low HP");
        if (ImGui::Checkbox(blink_label, &g_lb_temp_blink)) g_lb_sent = { -1, -1, -1 };
        g_lb_blink_id = ImGui::GetItemID();
        focus_ring();
    }
    if (g_lb_hexpad) {
        const char* keys[] = { "0", "1", "2", "3", "4", "5", "6", "7", "8", "9", "A", "B", "C", "D", "E", "F" };
        for (int i = 0; i < 16; i++) {
            if (i % 4) ImGui::SameLine();
            if (ImGui::Button(keys[i], ImVec2(px(28), 0))) {
                size_t n = std::strlen(g_lb_hex);
                if (n < 7) {
                    g_lb_hex[n] = keys[i][0];
                    g_lb_hex[n + 1] = 0;
                }
                LightRgb parsed{};
                if (parse_hex_rgb(g_lb_hex, &parsed)) {
                    g_lb_temp = parsed;
                    lightbar_sync_hsv_from_rgb();
                }
            }
            focus_ring();
        }
        if (ImGui::Button("Del", ImVec2(px(40), 0))) {
            size_t n = std::strlen(g_lb_hex);
            if (n > 1) g_lb_hex[n - 1] = 0;
        }
        focus_ring();
        ImGui::SameLine();
        if (ImGui::Button(tr("OK"), ImVec2(px(40), 0))) g_lb_hexpad = false;
        focus_ring();
    }
    ImGui::EndGroup();
    if (ImGui::Button(tr("Apply"), ImVec2(px(110), 0))) {
        close_light_picker(true);
        ImGui::CloseCurrentPopup();
    }
    g_lb_apply_id = ImGui::GetItemID();
    focus_ring();
    ImGui::SameLine();
    if (ImGui::Button(tr("Cancel"), ImVec2(px(110), 0)) || g_lb_cancel) {
        if (g_lb_hexpad && g_lb_cancel) {
            g_lb_hexpad = false;
            g_lb_cancel = false;
        } else {
            close_light_picker(false);
            ImGui::CloseCurrentPopup();
        }
    }
    g_lb_cancel_id = ImGui::GetItemID();
    focus_ring();
    {
        const ImGuiViewport* clamp_vp = ImGui::GetMainViewport();
        ImVec2 pos = ImGui::GetWindowPos();
        const ImVec2 size = ImGui::GetWindowSize();
        const float top = clamp_vp->Pos.y + 16.0f;
        const float bottom = clamp_vp->Pos.y + clamp_vp->Size.y - 16.0f;
        if (pos.y + size.y > bottom) pos.y = bottom - size.y;
        if (pos.y < top) pos.y = top;
        ImGui::SetWindowPos(pos);
    }

    if (g_lb_picker && !g_lb_hexpad) {
        ImGuiWindow* window = ImGui::GetCurrentWindow();
        if (g_lb_picker_focus && g_lb_apply_id) {
            ImGui::SetFocusID(g_lb_apply_id, window);
            ImGui::NavMoveRequestCancel();
            g_lb_picker_focus = false;
        }
        const ImGuiID focus = ImGui::GetFocusID();
        auto move_to = [&](ImGuiID id) {
            if (!id) return;
            ImGui::SetFocusID(id, window);
            ImGui::NavMoveRequestCancel();
        };
        const bool up = ImGui::IsKeyPressed(ImGuiKey_GamepadDpadUp, false);
        const bool down = ImGui::IsKeyPressed(ImGuiKey_GamepadDpadDown, false);
        const bool left = ImGui::IsKeyPressed(ImGuiKey_GamepadDpadLeft, false);
        const bool right = ImGui::IsKeyPressed(ImGuiKey_GamepadDpadRight, false);
        const bool blink_on = g_lb_blink_id != 0;
        if (focus == g_lb_apply_id) {
            if (right) move_to(g_lb_cancel_id);
            else if (up || down || left) ImGui::NavMoveRequestCancel();
        } else if (focus == g_lb_cancel_id) {
            if (left) move_to(g_lb_apply_id);
            else if (up) move_to(blink_on ? g_lb_blink_id : g_lb_hex_id);
            else if (down || right) ImGui::NavMoveRequestCancel();
        } else if (blink_on && focus == g_lb_blink_id) {
            if (down) move_to(g_lb_cancel_id);
            else if (up) move_to(g_lb_hex_id);
            else if (left || right) ImGui::NavMoveRequestCancel();
        } else if (focus == g_lb_hex_id) {
            if (right) move_to(g_lb_hexbtn_id);
            else if (up) move_to(g_lb_preset_id[6]);
            else if (down) move_to(blink_on ? g_lb_blink_id : g_lb_cancel_id);
            else if (left) ImGui::NavMoveRequestCancel();
        } else if (focus == g_lb_hexbtn_id) {
            if (left) move_to(g_lb_hex_id);
            else if (up) move_to(g_lb_preset_id[8]);
            else if (down) move_to(blink_on ? g_lb_blink_id : g_lb_cancel_id);
            else if (right) ImGui::NavMoveRequestCancel();
        } else {
            for (int i = 0; i < 9; i++) {
                if (focus != g_lb_preset_id[i]) continue;
                const int row = i / 3, col = i % 3;
                if (left) move_to(g_lb_preset_id[row * 3 + std::max(0, col - 1)]);
                else if (right) move_to(g_lb_preset_id[row * 3 + std::min(2, col + 1)]);
                else if (up) move_to(g_lb_preset_id[std::max(0, row - 1) * 3 + col]);
                else if (down) {
                    if (row < 2) move_to(g_lb_preset_id[(row + 1) * 3 + col]);
                    else move_to(col == 2 ? g_lb_hexbtn_id : g_lb_hex_id);
                }
            }
        }
    }
    ImGui::EndPopup();
    ImGui::PopStyleVar(2);
}
bool center_escape_source(ImGuiID id)
{
    return id && (id == g_lb_check_id || id == g_touch_btn_id || id == g_reset_btn_id || id == g_lb_circle_id[0] ||
                  id == g_lb_circle_id[2]);
}

bool nav_step_once(bool left)
{
    static int left_frame = -1, right_frame = -1;
    const int frame = ImGui::GetFrameCount();
    int& slot = left ? left_frame : right_frame;
    if (slot == frame) return false;
    const bool pressed = left ? (g_nav_left_edge || ImGui::IsKeyPressed(ImGuiKey_GamepadDpadLeft, false))
                              : (g_nav_right_edge || ImGui::IsKeyPressed(ImGuiKey_GamepadDpadRight, false));
    if (!pressed) return false;
    slot = frame;
    return true;
}

void intercept_center_escape()
{
    if (!g_edit || g_lb_picker || !g_chip_window) return;
    const ImGuiID focus = ImGui::GetFocusID();
    const ImGuiID src = focus ? focus : g_center_focus_prev;
    const bool left_raw = g_nav_left_edge || ImGui::IsKeyPressed(ImGuiKey_GamepadDpadLeft, false);
    const bool right_raw = g_nav_right_edge || ImGui::IsKeyPressed(ImGuiKey_GamepadDpadRight, false);
    if (!left_raw && !right_raw) return;
    const bool left = left_raw && nav_step_once(true);
    const bool right = right_raw && nav_step_once(false);
    if (!left && !right) return;
    ImGuiID dest = 0;
    ImGuiWindow* dest_window = ImGui::GetCurrentWindow();
    const bool on_row = src == g_lb_circle_id[0] || src == g_lb_circle_id[1] || src == g_lb_circle_id[2];
    if (on_row) {
        const int i = src == g_lb_circle_id[0] ? 0 : src == g_lb_circle_id[1] ? 1 : 2;
        if (left) dest = i > 0 ? g_lb_circle_id[i - 1] : g_chip_left_bottom;
        if (right) dest = i < 2 ? g_lb_circle_id[i + 1] : g_chip_right_bottom;
        if (dest == g_chip_left_bottom || dest == g_chip_right_bottom) dest_window = g_chip_window;
    } else if (right && src == g_chip_left_bottom) {
        dest = g_lb_circle_id[0];
    } else if (left && src == g_chip_right_bottom) {
        dest = g_lb_circle_id[2];
    } else if (left && (src == g_lb_check_id || src == g_touch_btn_id || src == g_reset_btn_id)) {
        dest = g_chip_left_bottom;
        dest_window = g_chip_window;
    } else if (right && (src == g_lb_check_id || src == g_touch_btn_id || src == g_reset_btn_id)) {
        dest = g_chip_right_bottom;
        dest_window = g_chip_window;
    }
    if (!dest) return;
    ImGui::NavMoveRequestCancel();
    ImGui::SetFocusID(dest, dest_window);
}

bool pill_dropdown(const char* id, const char* const* items, int count, int* selected, float width, float s)
{
    auto px = [s](float v) { return v * s; };
    static ImGuiID open_id = 0;
    static float anim = 0.0f;
    ImGui::PushID(id);
    const ImGuiID self = ImGui::GetID("##pill");
    const float h = ImGui::GetFrameHeight();
    const ImVec2 pos = ImGui::GetCursorScreenPos();
    ImGui::InvisibleButton("##pill", ImVec2(width, h));
    const bool pressed = ImGui::IsItemClicked();
    if (pressed) open_id = open_id == self ? 0 : self;
    const bool open = open_id == self;
    anim = open ? std::min(1.0f, anim + ImGui::GetIO().DeltaTime * 8.0f)
                : (open_id == 0 ? std::max(0.0f, anim - ImGui::GetIO().DeltaTime * 8.0f) : anim);
    if (!open && open_id != self && anim <= 0.0f) anim = 0.0f;
    const float row = h;
    const float extra = open || open_id == self ? anim * row * (float)count : 0.0f;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 a = pos;
    const ImVec2 b(pos.x + width, pos.y + h + extra);
    const float round = extra > 1.0f ? px(12) : h * 0.5f;
    dl->AddRectFilled(a, b, IM_COL32(28, 26, 34, 235), round);
    dl->AddRect(a, b, IM_COL32(255, 255, 255, 40), round, 0, 1.2f);
    const char* preview = items[std::clamp(*selected, 0, count - 1)];
    const ImVec2 ts = ImGui::CalcTextSize(preview);
    dl->AddText(ImVec2(a.x + (width - ts.x) * 0.5f, a.y + (h - ts.y) * 0.5f), IM_COL32(236, 236, 240, 255), preview);
    bool changed = false;
    if (extra > row * 0.4f) {
        for (int i = 0; i < count; i++) {
            const ImVec2 ra(a.x + px(4), a.y + h + row * (float)i);
            const ImVec2 rb(b.x - px(4), ra.y + row - px(2));
            if (ra.y + row > b.y + 1.0f) break;
            ImGui::SetCursorScreenPos(ra);
            ImGui::PushID(i);
            if (ImGui::InvisibleButton("##opt", ImVec2(rb.x - ra.x, rb.y - ra.y))) {
                *selected = i;
                changed = true;
                open_id = 0;
            }
            const ImVec2 ots = ImGui::CalcTextSize(items[i]);
            dl->AddText(ImVec2(ra.x + (rb.x - ra.x - ots.x) * 0.5f, ra.y + (rb.y - ra.y - ots.y) * 0.5f),
                        i == *selected ? IM_COL32(255, 220, 224, 255) : IM_COL32(220, 220, 226, 255), items[i]);
            ImGui::PopID();
        }
    }
    ImGui::SetCursorScreenPos(ImVec2(pos.x, pos.y + h));
    ImGui::PopID();
    return changed;
}

void draw_controller(const Fonts& fonts, float s)
{
    auto px = [s](float v) { return v * s; };
    intercept_center_escape();
    ImGui::PushFont(fonts.regular, px(14));
    const int chosen = prompt_family();
    const int shown = chosen ? chosen : sdl_family();
    if (shown != g_family) {
        g_family = shown;
        g_capture = -1;
    }
    const bool inside = g_nav == kNavGamepadActive;
    const bool preview = !inside;
    ImGui::Dummy(ImVec2(0, px(16)));
    ImGui::AlignTextToFramePadding();
    if (preview)
        ImGui::Text("%s: %s", tr("Gamepad"), family_name(g_family));
    else
        ImGui::Text("%s: %s    %s", tr("Gamepad"), family_name(g_family),
                    chosen ? tr("Chosen in settings") : tr("Auto-detected"));
    if (inside) {
        ImGui::SameLine();
        if (!g_edit) ImGui::PushItemFlag(ImGuiItemFlags_NoNav, true);
        ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, ImGui::GetFrameHeight() * 0.5f);
        if (ImGui::Button(g_edit ? tr("Done editing") : tr("Edit bindings"))) {
            if (g_edit) ask_apply();
            else begin_edit();
        }
        ImGui::PopStyleVar();
        if (!g_edit) ImGui::PopItemFlag();
        if (g_edit) focus_ring();
        if (g_edit) {
            ImGui::SameLine();
            const char* styles[] = { tr("Auto"), "PS3", "PS4", "PS5", "Xbox", "Switch" };
            const char* values[] = { "", "ps3", "ps4", "ps5", "xbox", "switch" };
            int style = 0;
            const char* cur = getenv("DOD3_PROMPTS");
            for (int i = 1; i < 6; i++)
                if (cur && !strcmp(cur, values[i])) style = i;
            int picked = style;
            if (pill_dropdown("##prompts", styles, 6, &picked, px(108), s) && picked != style) {
                dod3_setenv("DOD3_PROMPTS", values[picked], 1);
                persist_ini("DOD3_PROMPTS", values[picked][0] ? values[picked] : nullptr);
                dod3_prompts_poll(true);
                g_family = shown_family();
                g_capture = -1;
            }
            focus_ring();
        }
        ImGui::SameLine();
        const char* edit_hint = g_family == 1 ? "Y + \xE2\x86\x91" : g_family == 5 ? "X + \xE2\x86\x91" : "\xE2\x96\xB3 + \xE2\x86\x91";
        ImGui::TextColored(ImVec4(0.72f, 0.70f, 0.74f, 1), "%s", edit_hint);
    }
    g_mode_hint = !inside ? ""
                  : (g_capture >= 0 || g_capture_touch) ? tr("Press a controller button. Esc cancels.")
                  : g_edit ? tr("Select a game button, then press its replacement. The two bindings swap.")
                           : tr("Press buttons on the controller to test them.");

    LivePad live = live_pad();
    if (!inside || g_edit) live = LivePad{};
    dod3pad::Map map = dod3pad::live(g_family);
    if (!inside) ImGui::BeginDisabled();
    const float inset = px(14);
    const float avail = ImGui::GetContentRegionAvail().x;
    /* Preview keeps the entered pad size, but hides the columns and the top view. */
    float col_w = std::clamp(avail * 0.24f, px(168.0f), px(280.0f));
    float mid_w = std::max(px(220.0f), avail - col_w * 2.0f);
    const float body_h = ImGui::GetContentRegionAvail().y;
    const float spacing = ImGui::GetStyle().ItemSpacing.y;
    const float frame_h = ImGui::GetFrameHeight();
    float shoulder_h = std::clamp(body_h * 0.28f, px(88.0f), px(168.0f)) + px(10);
    load_lightbar();
    const bool show_touch = inside && (g_family == 3 || g_family == 4);
    const bool show_reset = inside && g_edit;
    const bool reserve_reset = inside;
    const bool show_light = inside && (g_family == 3 || g_family == 4);
    /* PS4 is the baseline: reserve its lightbar and touch rows on every pad
     * so the side columns share one vertical placement. */
    const bool reserve_touch = inside;
    const bool reserve_light = inside;
    if (!show_touch) g_touch_btn_id = 0;
    if (!show_reset) g_reset_btn_id = 0;
    if (!show_light) {
        g_lb_check_id = 0;
        g_lb_circle_id[0] = g_lb_circle_id[1] = g_lb_circle_id[2] = 0;
    }
    const float stack_gap = px(8);
    /* View and edit share the edit-mode stack height so the pad does not jump. */
    const float pill_h = frame_h * 2.0f + px(18);
    const int stack_n = (reserve_light ? 1 : 0) + (reserve_touch ? 1 : 0) + (reserve_reset ? 1 : 0);
    float stack_h = 0.0f;
    if (stack_n) {
        stack_h = px(10);
        if (reserve_light) stack_h += pill_h;
        if (reserve_touch) stack_h += frame_h;
        if (reserve_reset) stack_h += frame_h;
        stack_h += stack_gap * (float)(stack_n - 1);
    }
    const int dummies = stack_n ? 3 : 2;
    float dia_h = body_h - shoulder_h - stack_h - spacing * (float)dummies;
    if (dia_h < px(120.0f)) {
        shoulder_h = std::max(px(40.0f), shoulder_h - (px(120.0f) - dia_h));
        dia_h = body_h - shoulder_h - stack_h - spacing * (float)dummies;
    }
    dia_h = std::max(px(80.0f), dia_h);
    const ImVec2 shoulder_o = ImGui::GetCursorScreenPos();
    ImGui::Dummy(ImVec2(avail, shoulder_h));
    const ImVec2 area = ImGui::GetCursorScreenPos();
    ImGui::Dummy(ImVec2(avail, dia_h));
    const ImVec2 after_dia = ImGui::GetCursorScreenPos();

    pump_pad_mask_uploads(g_family);
    int tw = 0, th = 0;
    ImTextureData* tex = pad_texture(g_family, &tw, &th);
    const float* fuv = g_front_uv[g_family];
    const float front_u = std::max(0.01f, fuv[2] - fuv[0]);
    const float front_v = std::max(0.01f, fuv[3] - fuv[1]);
    float dw = mid_w, dh = dia_h;
    if (tw > 0 && th > 0) {
        const float aspect = (front_u * (float)tw) / (front_v * (float)th);
        dw = mid_w;
        dh = dw / aspect;
        if (dh > dia_h) {
            dh = dia_h;
            dw = dh * aspect;
        }
    }
    const float pad_x = preview ? area.x + (avail - dw) * 0.5f : area.x + col_w + (mid_w - dw) * 0.5f;
    const ImVec2 img_min(pad_x, area.y + std::max(0.0f, dia_h - dh));
    const ImVec2 img_size(dw, dh);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 front_uv0(fuv[0], fuv[1]), front_uv1(fuv[2], fuv[3]);
    if (g_pad_body[g_family].tex)
        dl->AddImage(g_pad_body[g_family].tex->GetTexRef(), img_min, img_min + img_size, front_uv0, front_uv1,
                     IM_COL32(255, 255, 255, 255));
    if (tex)
        dl->AddImage(tex->GetTexRef(), img_min, img_min + img_size, front_uv0, front_uv1, IM_COL32(236, 236, 240, 255));
    if (g_family == 4 && g_led_front[g_family].tex && (g_lb_on || g_lb_picker)) {
        bool blink = false;
        g_lb_preview = lightbar_output(&blink);
        const LightRgb c = g_lb_preview;
        dl->AddImage(g_led_front[g_family].tex->GetTexRef(), img_min, img_min + img_size, front_uv0, front_uv1,
                     IM_COL32(c.r, c.g, c.b, 255));
        if (g_touch_cover[g_family].tex)
            dl->AddImage(g_touch_cover[g_family].tex->GetTexRef(), img_min, img_min + img_size, front_uv0, front_uv1,
                         IM_COL32(255, 255, 255, 255));
    }

    static const int kLeft[] = { 8, 10, 4, 6, 7, 5, 1, 0 };
    static const int kRight[] = { 9, 11, 12, 13, 14, 15, 2, 3 };
    bool hot[16] = {};
    auto chips = [&](const int* ids, int n, float x, bool right_col) {
        const float gap = 10.0f;
            const float pad_y = px(5);
            const float h = (dia_h - pad_y * 2.0f - px(gap) * (n - 1)) / n;
        const float chip_w = std::max(px(72.0f), col_w - inset - px(22));
        for (int i = 0; i < n; i++) {
            const int id = ids[i];
            const float chip_x = right_col ? x - inset - chip_w : x + inset;
            const ImVec2 pos(chip_x, area.y + pad_y + i * (h + px(gap)));
            char label[64];
            const int phys = sdl_family();
            const bool same = g_family == phys || ((g_family >= 2 && g_family <= 4) && (phys >= 2 && phys <= 4));
            const char* phys_label = same ? dod3pad::label(g_family, map.physical[id]) : dod3pad::label(phys, map.physical[id]);
            if (g_capture == id) snprintf(label, sizeof label, "%s: ...", dod3pad::label(g_family, id));
            else snprintf(label, sizeof label, "%s: %s", dod3pad::label(g_family, id), phys_label);
            ImGui::SetCursorScreenPos(pos);
            ImGui::PushID(100 + id);
            const bool remapped = map.physical[id] != id;
            const bool live_pill = inside && !g_edit && live.down[id];
            const bool lit = remapped || g_capture == id || live_pill;
            if (lit) ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.95f, 0.35f, 0.40f, 1));
            if (live_pill) ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.55f, 0.12f, 0.16f, 0.85f));
            if (inside && g_edit && i == 0 && id == kLeft[0]) take_focus(kController);
            ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, std::min(chip_w, h) * 0.5f);
            ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(px(8), px(4)));
            if (!g_edit) ImGui::PushItemFlag(ImGuiItemFlags_NoNav, true);
            if (ImGui::Button(label, ImVec2(chip_w, h)) && inside && g_edit) {
                g_capture = id;
                g_capture_ready = false;
            }
            if (!g_edit) ImGui::PopItemFlag();
            if (i == n - 1) {
                /* right_col is the column flag. A label named right used to hide it,
                 * so the left bottom chip id stayed 0 and D-pad Left did nothing. */
                if (!right_col) g_chip_left_bottom = ImGui::GetItemID();
                else g_chip_right_bottom = ImGui::GetItemID();
                g_chip_window = ImGui::GetCurrentWindow();
            }
            if (live_pill) ImGui::PopStyleColor();
            if (lit) ImGui::PopStyleColor();
            ImGui::PopStyleVar(2);
            if (inside && g_edit) focus_ring();
            hot[id] = inside && (ImGui::IsItemHovered() || (g_edit && ImGui::IsItemFocused()) || g_capture == id ||
                                 (!g_edit && live.down[id]));
            ImGui::PopID();
        }
    };
    if (!preview) {
        chips(kLeft, 8, area.x, false);
        chips(kRight, 8, area.x + avail, true);
    }
    ImGui::SetCursorScreenPos(after_dia);
    ImGui::Dummy(ImVec2(avail, stack_h));

    if (!preview) {
        const float* tuv = g_top_uv[g_family];
        const float cu = std::max(0.01f, tuv[2] - tuv[0]);
        const float cv = std::max(0.01f, tuv[3] - tuv[1]);
        float twid = img_size.x * 0.62f, thgt = shoulder_h;
        if (g_pad_top[g_family].w > 0 && g_pad_top[g_family].h > 0) {
            thgt = twid * (cv * (float)g_pad_top[g_family].h) / (cu * (float)g_pad_top[g_family].w);
            if (thgt > shoulder_h) {
                thgt = shoulder_h;
                twid = thgt * (cu * (float)g_pad_top[g_family].w) / (cv * (float)g_pad_top[g_family].h);
            }
        }
        const ImVec2 top0(img_min.x + (img_size.x - twid) * 0.5f, shoulder_o.y + px(8) + (shoulder_h - thgt) * 0.5f);
        const ImVec2 top1 = top0 + ImVec2(twid, thgt);
        const ImVec2 uv0(tuv[0], tuv[1]), uv1(tuv[2], tuv[3]);
        if (g_top_body[g_family].tex)
            dl->AddImage(g_top_body[g_family].tex->GetTexRef(), top0, top1, uv0, uv1, IM_COL32(255, 255, 255, 255));
        if (g_pad_top[g_family].tex)
            dl->AddImage(g_pad_top[g_family].tex->GetTexRef(), top0, top1, uv0, uv1, IM_COL32(236, 236, 240, 255));
        if (g_family != 4 && g_led_top[g_family].tex && (g_lb_on || g_lb_picker)) {
            bool blink = false;
            g_lb_preview = lightbar_output(&blink);
            const LightRgb c = g_lb_preview;
            dl->AddImage(g_led_top[g_family].tex->GetTexRef(), top0, top1, uv0, uv1,
                         IM_COL32(c.r, c.g, c.b, 255));
        }
        const int ids[4] = { 8, 10, 9, 11 };   /* L2, L1, R2, R1 */
        for (int i = 0; i < 4; i++) {
            float amount = hot[ids[i]] ? 1.0f : 0.0f;
            if (ids[i] == 8) amount = std::max(amount, live.trig[0]);
            if (ids[i] == 9) amount = std::max(amount, live.trig[1]);
            draw_mask_uv(dl, g_top_mask[g_family][i], top0, top1, uv0, uv1, amount);
        }
        if (g_pad_top[g_family].tex)
            dl->AddImage(g_pad_top[g_family].tex->GetTexRef(), top0, top1, uv0, uv1, IM_COL32(236, 236, 240, 255));
    }

    for (int id = 0; id < 16; id++) {
        if (id == 1 || id == 2 || id == 8 || id == 9 || id == 10 || id == 11) continue;
        draw_mask_uv(dl, g_front_mask[g_family][id], img_min, img_min + img_size, front_uv0, front_uv1,
                     hot[id] ? 1.0f : 0.0f);
    }
    if ((g_family == 3 || g_family == 4) && inside && !g_edit) {
        SDL_Gamepad* gp = pad0();
        if (gp && SDL_GetGamepadButton(gp, SDL_GAMEPAD_BUTTON_TOUCHPAD))
            draw_mask_uv(dl, g_touch_mask[g_family], img_min, img_min + img_size, front_uv0, front_uv1, 1.0f);
    }
    /* Bumper fill stays under the white outline so the wireframe stays sharp. */
    for (int id = 10; id <= 11; id++)
        draw_mask_uv(dl, g_front_mask[g_family][id], img_min, img_min + img_size, front_uv0, front_uv1,
                     hot[id] ? 1.0f : 0.0f);
    if (tex)
        dl->AddImage(tex->GetTexRef(), img_min, img_min + img_size, front_uv0, front_uv1, IM_COL32(236, 236, 240, 255));
    if (g_pad_face[g_family].tex)
        dl->AddImage(g_pad_face[g_family].tex->GetTexRef(), img_min, img_min + img_size, front_uv0, front_uv1,
                     IM_COL32(236, 236, 240, 255));
    /* Cover the DualSense L1 speck after the sprite, without painting the bright stroke. */
    if (g_family == 4 && hot[10])
        draw_mask_uv(dl, g_ps5_l1_cover, img_min, img_min + img_size, front_uv0, front_uv1, 1.0f);
    if ((g_family == 3 || g_family == 4) && inside && !g_edit) {
        if (SDL_Gamepad* gp = pad0()) {
            const int pads = SDL_GetNumGamepadTouchpads(gp);
            for (int p = 0; p < pads; p++) {
                const int fingers = SDL_GetNumGamepadTouchpadFingers(gp, p);
                for (int f = 0; f < fingers && f < 2; f++) {
                    bool down = false;
                    float x = 0, y = 0, pressure = 0;
                    if (!SDL_GetGamepadTouchpadFinger(gp, p, f, &down, &x, &y, &pressure) || !down) continue;
                    const float* box = g_touch_box[g_family];
                    if (box[2] <= box[0] || box[3] <= box[1] || tw <= 0 || th <= 0) continue;
                    const float rad = std::max(3.0f, img_size.x * 0.012f);
                    const float sprite_px = img_size.x > 1.0f ? (front_u * (float)tw) / img_size.x : 1.0f;
                    const float pad = rad * sprite_px + 3.0f;
                    float sx = 0, sy = 0;
                    const float* trap = g_touch_trap[g_family];
                    if ((g_family == 3 || g_family == 4) && trap[1] > trap[0] && trap[3] > trap[2] && trap[5] > trap[4]) {
                        const float fy = std::clamp(y, 0.0f, 1.0f);
                        const float left = trap[2] + (trap[4] - trap[2]) * fy + pad;
                        const float right = trap[3] + (trap[5] - trap[3]) * fy - pad;
                        const float top = trap[0] + pad + (g_family == 3 ? pad * 2.0f : 0.0f);
                        const float bot = trap[1] - pad;
                        sx = left + std::clamp(x, 0.0f, 1.0f) * std::max(1.0f, right - left);
                        sy = top + fy * std::max(1.0f, bot - top);
                        sx = std::clamp(sx, left, std::max(left, right));
                        sy = std::clamp(sy, top, std::max(top, bot));
                    } else {
                        const float left = box[0] + pad, right = box[2] - pad;
                        const float top = box[1] + pad, bot = box[3] - pad;
                        sx = left + std::clamp(x, 0.0f, 1.0f) * std::max(1.0f, right - left);
                        sy = top + std::clamp(y, 0.0f, 1.0f) * std::max(1.0f, bot - top);
                    }
                    const float u = (sx / (float)tw - fuv[0]) / front_u;
                    const float v = (sy / (float)th - fuv[1]) / front_v;
                    const ImVec2 at(img_min.x + u * img_size.x, img_min.y + v * img_size.y);
                    (void)pressure;
                    (void)at;
                }
            }
        }
    }
    const float socket = img_size.x * kStickR[g_family] / front_u;
    const float cap_r = img_size.x * kStickCap[g_family] / front_u;
    for (int id = 1; id <= 2; id++) {
        const Mark m = ctrl_mark(g_family, id);
        const Mark cropped = { (m.u - fuv[0]) / front_u, (m.v - fuv[1]) / front_v, m.hw, m.hh };
        const ImVec2 at = mark_at(img_min, img_size, cropped);
        if (hot[id] && !live.down[id]) draw_glow(dl, at, socket * 0.72f, socket * 0.72f, id, 0.7f);
        draw_stick(dl, at, socket, cap_r, id == 1 ? live.lx : live.rx, id == 1 ? live.ly : live.ry,
                   !g_edit && live.down[id]);
    }
    if (g_family != 4 && g_led_front[g_family].tex && (g_lb_on || g_lb_picker)) {
        bool blink = false;
        g_lb_preview = lightbar_output(&blink);
        const LightRgb c = g_lb_preview;
        dl->AddImage(g_led_front[g_family].tex->GetTexRef(), img_min, img_min + img_size, front_uv0, front_uv1,
                     IM_COL32(c.r, c.g, c.b, 255));
    }

    if (inside && !g_edit && (g_family == 3 || g_family == 4)) {
        static float pet_x = -1, pet_dist = 0;
        static int pet_dir = 0, pet_turns = 0;
        static uint64_t purr_until = 0;
        bool click = false, finger = false;
        float fx = 0;
        if (SDL_Gamepad* gp = pad0()) {
            click = SDL_GetGamepadButton(gp, SDL_GAMEPAD_BUTTON_TOUCHPAD);
            const int pads = SDL_GetNumGamepadTouchpads(gp);
            for (int p = 0; p < pads && !finger; p++) {
                const int fingers = SDL_GetNumGamepadTouchpadFingers(gp, p);
                for (int f = 0; f < fingers; f++) {
                    bool down = false;
                    float x = 0;
                    if (SDL_GetGamepadTouchpadFinger(gp, p, f, &down, &x, nullptr, nullptr) && down) {
                        finger = true;
                        fx = x;
                        break;
                    }
                }
            }
        }
        if (finger && !click) {
            if (pet_x >= 0) {
                const float dx = fx - pet_x;
                pet_dist += std::fabs(dx);
                const int dir = dx > 0.01f ? 1 : dx < -0.01f ? -1 : 0;
                if (dir && pet_dir && dir != pet_dir) pet_turns++;
                if (dir) pet_dir = dir;
            }
            pet_x = fx;
            if (pet_turns >= 2 || pet_dist > 1.4f) purr_until = dod3_now_us() + 2500000;
        } else if (!finger) {
            pet_x = -1;
            pet_dist = 0;
            pet_dir = 0;
            pet_turns = 0;
        }
        const char* bubble = nullptr;
        ImU32 edge = kCrimson;
        static bool click_prev = false, hold_prev = false;
        static int tap_pick = 0, hold_pick = 0;
        static const char* const kOw[] = { "Ow! That hurts!", "Hey, gentle!", "That tickles!", "Easy there!" };
        static const char* const kPurr[] = { "purrr", "mmm", "more pets", "happy pad" };
        if (click && !click_prev) tap_pick = (int)(dod3_now_us() % 4);
        if (!click && dod3_now_us() < purr_until && !hold_prev) hold_pick = (int)((dod3_now_us() / 3) % 4);
        click_prev = click;
        hold_prev = !click && dod3_now_us() < purr_until;
        if (click) bubble = tr(kOw[tap_pick]);
        else if (dod3_now_us() < purr_until) {
            bubble = tr(kPurr[hold_pick]);
            edge = IM_COL32(232, 168, 96, 255);
        }
        if (bubble) {
            const float tu = (kTouchSeed[g_family][0] - fuv[0]) / front_u;
            const float tv = (kTouchSeed[g_family][1] - fuv[1]) / front_v;
            const ImVec2 pad_c(img_min.x + img_size.x * tu, img_min.y + img_size.y * tv);
            const ImVec2 ts = ImGui::CalcTextSize(bubble);
            const ImVec2 a(pad_c.x - ts.x * 0.5f - px(10), pad_c.y - ts.y - px(16));
            const ImVec2 b(pad_c.x + ts.x * 0.5f + px(10), pad_c.y - px(4));
            dl->AddRectFilled(a, b, IM_COL32(28, 16, 20, 230), px(8));
            dl->AddRect(a, b, edge, px(8), 0, 1.6f);
            dl->AddText(ImVec2(a.x + px(10), a.y + px(5)), IM_COL32(255, 236, 238, 255), bubble);
        }
        if (SDL_Gamepad* gp = pad0()) {
            const int pads = SDL_GetNumGamepadTouchpads(gp);
            for (int p = 0; p < pads; p++) {
                const int fingers = SDL_GetNumGamepadTouchpadFingers(gp, p);
                for (int f = 0; f < fingers && f < 2; f++) {
                    bool down = false;
                    float x = 0, y = 0, pressure = 0;
                    if (!SDL_GetGamepadTouchpadFinger(gp, p, f, &down, &x, &y, &pressure) || !down) continue;
                    const float* box = g_touch_box[g_family];
                    if (box[2] <= box[0] || box[3] <= box[1] || tw <= 0 || th <= 0) continue;
                    const float rad = std::max(3.0f, img_size.x * 0.012f);
                    const float sprite_px = img_size.x > 1.0f ? (front_u * (float)tw) / img_size.x : 1.0f;
                    const float pad = rad * sprite_px + 3.0f;
                    float sx = 0, sy = 0;
                    const float* trap = g_touch_trap[g_family];
                    if (trap[1] > trap[0] && trap[3] > trap[2] && trap[5] > trap[4]) {
                        const float fy = std::clamp(y, 0.0f, 1.0f);
                        const float left = trap[2] + (trap[4] - trap[2]) * fy + pad;
                        const float right = trap[3] + (trap[5] - trap[3]) * fy - pad;
                        const float top = trap[0] + pad + (g_family == 3 ? pad * 2.0f : 0.0f);
                        const float bot = trap[1] - pad;
                        sx = left + std::clamp(x, 0.0f, 1.0f) * std::max(1.0f, right - left);
                        sy = top + fy * std::max(1.0f, bot - top);
                    } else {
                        sx = box[0] + pad + std::clamp(x, 0.0f, 1.0f) * std::max(1.0f, box[2] - box[0] - pad * 2.0f);
                        sy = box[1] + pad + std::clamp(y, 0.0f, 1.0f) * std::max(1.0f, box[3] - box[1] - pad * 2.0f);
                    }
                    const float u = (sx / (float)tw - fuv[0]) / front_u;
                    const float v = (sy / (float)th - fuv[1]) / front_v;
                    const ImVec2 at(img_min.x + u * img_size.x, img_min.y + v * img_size.y);
                    const int alpha = (int)(140 + 100 * std::clamp(pressure, 0.0f, 1.0f));
                    dl->AddCircleFilled(at, rad, IM_COL32(255, 236, 238, alpha), 16);
                    dl->AddCircle(at, rad, IM_COL32(222, 48, 62, 255), 16, 1.6f);
                }
            }
        }
    }

    if (g_edit && g_family == 4 && !preview) {
        load_triggers();
        const char* modes[] = { tr("Off"), tr("Resistance"), tr("Vibration") };
        for (int side = 0; side < 2; side++) {
            float amount = 0.0f;
            if (SDL_Gamepad* gp = pad0())
                amount = std::clamp(SDL_GetGamepadAxis(gp, side ? SDL_GAMEPAD_AXIS_RIGHT_TRIGGER : SDL_GAMEPAD_AXIS_LEFT_TRIGGER) / 32767.0f, 0.0f, 1.0f);
            const float bar_w = px(10);
            const float bar_h = px(54);
            const float bar_x = side ? img_min.x + img_size.x - bar_w - px(8) : img_min.x + px(8);
            const float bar_y = img_min.y + img_size.y - bar_h - px(6);
            const ImVec2 ba(bar_x, bar_y);
            const ImVec2 bb(bar_x + bar_w, bar_y + bar_h);
            dl->AddRectFilled(ba, bb, IM_COL32(255, 255, 255, 28), bar_w * 0.5f);
            dl->AddRectFilled(ImVec2(ba.x, bb.y - bar_h * amount), bb, IM_COL32(222, 48, 62, 220), bar_w * 0.5f);
            const float drop_w = px(148);
            const float drop_x = side ? bar_x - drop_w - px(6) : bb.x + px(6);
            ImGui::SetCursorScreenPos(ImVec2(drop_x, bar_y + bar_h - ImGui::GetFrameHeight()));
            int picked = g_trig_mode[side];
            if (pill_dropdown(side ? "##trigr" : "##trigl", modes, 3, &picked, drop_w, s) && picked != g_trig_mode[side]) {
                g_trig_mode[side] = picked;
                const char* key = side ? "DOD3_TRIGGERS_R" : "DOD3_TRIGGERS_L";
                dod3_setenv(key, trig_mode_key(picked), 1);
                persist_ini(key, picked ? trig_mode_key(picked) : nullptr);
                g_trig_sent[side] = -1;
            }
        }
    }

    if (stack_n) {
        const float btn_h = frame_h;
        const float cx = img_min.x + img_size.x * 0.5f;
        const float stack_draw = stack_h - px(10);
        const float content_bottom = ImGui::GetWindowPos().y + ImGui::GetWindowSize().y - px(4);
        float y = after_dia.y;
        if (y + stack_draw > content_bottom) y = content_bottom - stack_draw;
        if (y < area.y) y = area.y;
        if (show_light) {
            const char* touch_label = tr("Touchpad");
            const float pill_w = std::min(mid_w - px(12), std::max(px(240.0f), ImGui::CalcTextSize(touch_label).x + px(120)));
            draw_light_pill(dl, cx, y, pill_w, pill_h, s, inside);
            y += pill_h + stack_gap;
        }
        if (show_touch) {
            const int dup = dod3pad::touch_dup(g_family);
            char label[64];
            if (g_capture_touch) snprintf(label, sizeof label, "%s: ...", tr("Touchpad"));
            else if (dup < 0) snprintf(label, sizeof label, "%s: %s", tr("Touchpad"), tr("Empty"));
            else {
                const int phys = sdl_family();
                const bool same = g_family == phys || ((g_family >= 2 && g_family <= 4) && (phys >= 2 && phys <= 4));
                snprintf(label, sizeof label, "%s: %s", tr("Touchpad"),
                         dod3pad::label(same ? g_family : phys, dup));
            }
            const float tw = std::min(mid_w - px(12), std::max(px(200.0f), ImGui::CalcTextSize(label).x + px(28)));
            ImGui::SetCursorScreenPos(ImVec2(cx - tw * 0.5f, y));
            if (!g_edit) {
                ImGui::BeginDisabled();
                ImGui::PushItemFlag(ImGuiItemFlags_NoNav, true);
            }
            if (ImGui::Button(label, ImVec2(tw, 0)) && g_edit) {
                g_capture_touch = 1;
                g_capture_ready = false;
            }
            g_touch_btn_id = ImGui::GetItemID();
            if (g_edit) focus_ring();
            if (!g_edit) {
                ImGui::PopItemFlag();
                ImGui::EndDisabled();
            }
            y += btn_h + stack_gap;
        }
        if (show_reset) {
            const char* reset = tr("Reset Controller");
            const float rw = std::min(mid_w - px(12), std::max(px(240.0f), ImGui::CalcTextSize(reset).x + px(28)));
            ImGui::SetCursorScreenPos(ImVec2(cx - rw * 0.5f, y));
            if (ImGui::Button(reset, ImVec2(rw, 0))) {
                save_map(g_family, {});
                save_touch(g_family, -1);
                reset_lightbar_defaults();
            }
            g_reset_btn_id = ImGui::GetItemID();
            focus_ring();
        }
        if (g_edit && !g_lb_picker) {
            const ImGuiID focus = ImGui::GetFocusID();
            const bool left_src = focus == g_touch_btn_id || focus == g_reset_btn_id || focus == g_lb_check_id ||
                                  focus == g_lb_circle_id[0];
            const bool right_src = focus == g_touch_btn_id || focus == g_reset_btn_id || focus == g_lb_check_id ||
                                   focus == g_lb_circle_id[2];
            const bool left_press = nav_left_pressed();
            const bool right_press = nav_right_pressed();
            ImGuiID dest = 0;
            if (left_press && left_src) dest = g_chip_left_bottom;
            else if (right_press && right_src) dest = g_chip_right_bottom;
            if (dest) {
                ImGui::NavMoveRequestCancel();
                ImGui::SetFocusID(dest, g_chip_window ? g_chip_window : ImGui::GetCurrentWindow());
            }
        }
        ImGui::SetCursorScreenPos(ImVec2(after_dia.x, after_dia.y + stack_h));
        ImGui::Dummy(ImVec2(0, 0));
    }
    if (g_edit && inside && !g_lb_picker) {
        const ImGuiID live = ImGui::GetFocusID();
        auto left_escape = [&](ImGuiID id) {
            return id && (id == g_lb_check_id || id == g_touch_btn_id || id == g_reset_btn_id || id == g_lb_circle_id[0]);
        };
        auto right_escape = [&](ImGuiID id) {
            return id && (id == g_lb_check_id || id == g_touch_btn_id || id == g_reset_btn_id || id == g_lb_circle_id[2]);
        };
        const bool left_press = nav_left_pressed();
        const bool right_press = nav_right_pressed();
        /* Left used to die here: the bottom-left chip id stayed 0, and ImGui
         * had no Left neighbor. Right still found the opposite column. */
        if (left_press && g_chip_left_bottom && (left_escape(live) || left_escape(g_center_focus_prev))) {
            ImGui::NavMoveRequestCancel();
            ImGui::SetFocusID(g_chip_left_bottom, g_chip_window ? g_chip_window : ImGui::GetCurrentWindow());
        } else if (right_press && g_chip_right_bottom && (right_escape(live) || right_escape(g_center_focus_prev))) {
            ImGui::NavMoveRequestCancel();
            ImGui::SetFocusID(g_chip_right_bottom, g_chip_window ? g_chip_window : ImGui::GetCurrentWindow());
        }
        const ImGuiID now = ImGui::GetFocusID();
        g_center_focus_prev = (left_escape(now) || right_escape(now)) ? now : 0;
    } else {
        g_center_focus_prev = 0;
    }
    if (!inside) ImGui::EndDisabled();
    draw_light_picker(s);
    ImGui::PopFont();

    if ((g_capture >= 0 || g_capture_touch) && g_edit && !g_lb_picker) {
        if (key_named("Esc")) {
            g_capture = -1;
            g_capture_touch = 0;
            return;
        }
        const int src = pad_source_pressed();
        if (src < 0) g_capture_ready = true;
        else if (g_capture_ready) {
            if (g_capture_touch) {
                if (src != 1 && src != 2) save_touch(g_family, src);
            } else {
                map.bind(g_capture, src);
                save_map(g_family, map);
            }
            g_capture = -1;
            g_capture_touch = 0;
        }
    }
}

void draw_actions(const Fonts& fonts, float s)
{
    auto px = [s](float v) { return v * s; };
    ImGui::PushFont(fonts.semibold, px(15));
    ImGui::Indent(px(8));
    ImGui::Dummy(ImVec2(0, px(6)));
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, px(18));
    take_focus(kActions);
    const float action_w = std::max(px(80.0f), ImGui::GetContentRegionAvail().x - px(8));
    if (ImGui::Button(tr("Resume / Close Overlay"), ImVec2(action_w, px(40)))) set_open(false);
    focus_ring();
    ImGui::Spacing();
    ImGui::TextUnformatted(tr("Performance Overlay"));
    const int mode = dod3_overlay_perf_mode();
    if (ImGui::RadioButton(tr("Off"), mode == 0)) {
        dod3_overlay_performance(nullptr);
        persist_ini("DOD3_PERF_OVERLAY", nullptr);
        dod3_setenv("DOD3_PERF_OVERLAY", "0", 1);
    }
    focus_ring();
    ImGui::SameLine();
    if (ImGui::RadioButton(tr("FPS"), mode == 1)) {
        dod3_overlay_performance("fps");
        persist_ini("DOD3_PERF_OVERLAY", "fps");
        dod3_setenv("DOD3_PERF_OVERLAY", "fps", 1);
    }
    focus_ring();
    ImGui::SameLine();
    if (ImGui::RadioButton(trc("perf", "Full"), mode == 2)) {
        dod3_overlay_performance("full");
        persist_ini("DOD3_PERF_OVERLAY", "full");
        dod3_setenv("DOD3_PERF_OVERLAY", "full", 1);
    }
    focus_ring();
    ImGui::Spacing();
    if (dod3_photomode_enabled()) {
        const char* label = dod3_photomode_active() ? tr("Close Photo Mode") : tr("Open Photo Mode");
        if (ImGui::Button(label, ImVec2(action_w, px(36)))) {
            if (dod3_photomode_active()) dod3_photomode_request(false);
            else if (dod3_photomode_available() || dod3_overlay_live()) dod3_photomode_start_from_menu();
            set_open(false);
        }
        focus_ring();
    }
    if (dod3_freecam_enabled()) {
        const char* label = dod3_freecam_active() && !dod3_photomode_active() ? tr("Leave Freecam") : tr("Toggle Freecam");
        if (ImGui::Button(label, ImVec2(action_w, px(36)))) {
            dod3_freecam_request_toggle();
            set_open(false);
        }
        focus_ring();
    }
    ImGui::Spacing();
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.55f, 0.12f, 0.16f, 0.9f));
    if (ImGui::Button(tr("Quit Game"), ImVec2(action_w, px(40)))) dod3_quit();
    focus_ring();
    ImGui::PopStyleColor();
    ImGui::PopStyleVar();
    ImGui::Unindent(px(8));
    ImGui::PopFont();
}

}  // namespace

float dod3_home_overlay_list_scroll()
{
    return g_open.load(std::memory_order_relaxed) ? g_list_scroll : 0.0f;
}

void dod3_home_overlay_poll()
{
    lightbar_tick();
    apply_trigger_effects();
    const bool guide = guide_held();
    const bool south = south_held();
    const bool combo = guide && south;
    const bool home = key_named("Home");
    const bool focused = dod3_kbm_window_focused();
    const OverlayMode mode = overlay_mode();
    const bool use_combo = overlay_combo_active();
    if (mode == kOverlayOff) {
        if (g_open.load()) set_open(false);
    } else if (focused) {
        if (use_combo) {
            if (combo && !g_combo_prev) toggle();
        } else if (guide && !g_guide_prev) {
            toggle();
        }
        if (home && !g_home_prev) toggle();
        const bool overlay_key = overlay_key_held();
        if (overlay_key && !g_overlay_key_prev) toggle();
        g_overlay_key_prev = overlay_key;
    }
    g_guide_prev = guide;
    g_combo_prev = combo;
    g_home_prev = home;

    if (!g_open.load()) {
        g_esc_prev = key_named("Esc");
        g_circle_prev = (pad_bits() & kCircle) != 0;
        return;
    }
    const bool esc = key_named("Esc");
    if (g_lb_picker) {
        if (esc && !g_esc_prev) {
            if (g_lb_hexpad) g_lb_hexpad = false;
            else g_lb_cancel = true;
        }
        g_esc_prev = esc;
        return;
    }
    if (g_apply_ask) {
        if (esc && !g_esc_prev) leave_edit(false);
    } else if (g_exit_ask) {
        if (esc && !g_esc_prev) g_exit_ask = false;
    } else if (g_capture < 0 && esc && !g_esc_prev) {
        set_open(false);
    }
    g_esc_prev = esc;
}

bool dod3_home_overlay_open() { return g_open.load(std::memory_order_relaxed); }

void dod3_home_overlay_begin_frame(const rsx_overlay_frame* f, ImGuiIO& io)
{
    pump_pad_mask_uploads(g_family);
    g_draw_cursor = false;
    if (!g_open.load()) {
        if (g_prev_interactive) dod3_home_overlay_idle(io);
        return;
    }
    io.ConfigFlags &= ~(ImGuiConfigFlags_NoMouse | ImGuiConfigFlags_NoKeyboard);
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableGamepad | ImGuiConfigFlags_NavEnableKeyboard;
    io.ConfigNavCursorVisibleAlways = true;
    io.BackendFlags |= ImGuiBackendFlags_HasGamepad;
    ImGui::SetNavCursorVisible(true);
    overlay_cursor(true);

    const uint16_t b = pad_bits();
    const uint16_t pressed = b & ~g_pad_prev;
    g_pad_prev = b;
    g_pad_pressed = pressed;
    const bool left = (b & kLeft) || key_named("Left");
    const bool right = (b & kRight) || key_named("Right");
    g_nav_left_edge = (pressed & kLeft) || (left && !g_left_prev);
    g_nav_right_edge = (pressed & kRight) || (right && !g_right_prev);
    const bool cross = (b & kCross) != 0;
    const bool circle = (b & kCircle) != 0;
    const bool enter = key_named("Enter");
    const bool space = key_named("Space");
    const bool confirm = (cross && !g_cross_prev) || (enter && !g_enter_prev) || (space && !g_space_prev);
    const bool circle_edge = circle && !g_circle_prev;
    g_circle_prev = circle;

    if (!cross && !enter && !space) g_confirm_hold = false;
    const bool inside = g_nav == kNavCategory || g_nav == kNavGamepadActive;
    const bool modal = g_exit_ask || g_apply_ask;
    load_lightbar();
    const bool feed_nav = g_lb_picker || (inside && g_capture < 0 && !g_confirm_hold && !modal);
    uint16_t nav_bits = (g_nav == kNavGamepadActive) ? pad_dpad() : b;
    if (feed_nav && !g_lb_picker) {
        if (SDL_Gamepad* gp = pad0()) {
            const float lx = SDL_GetGamepadAxis(gp, SDL_GAMEPAD_AXIS_LEFTX) / 32767.0f;
            const float ly = SDL_GetGamepadAxis(gp, SDL_GAMEPAD_AXIS_LEFTY) / 32767.0f;
            if (lx < -0.55f) nav_bits |= kLeft;
            if (lx > 0.55f) nav_bits |= kRight;
            if (ly < -0.55f) nav_bits |= kUp;
            if (ly > 0.55f) nav_bits |= kDown;
        }
    }
    io.AddKeyEvent(ImGuiKey_GamepadDpadUp, feed_nav && (nav_bits & kUp));
    io.AddKeyEvent(ImGuiKey_GamepadDpadDown, feed_nav && (nav_bits & kDown));
    io.AddKeyEvent(ImGuiKey_GamepadDpadLeft, feed_nav && (nav_bits & kLeft));
    io.AddKeyEvent(ImGuiKey_GamepadDpadRight, feed_nav && (nav_bits & kRight));
    io.AddKeyEvent(ImGuiKey_GamepadFaceDown, feed_nav && cross);
    io.AddKeyEvent(ImGuiKey_GamepadFaceRight, false);
    if (g_lb_picker) {
        io.AddKeyEvent(ImGuiKey_GamepadLStickLeft, false);
        io.AddKeyEvent(ImGuiKey_GamepadLStickRight, false);
        io.AddKeyEvent(ImGuiKey_GamepadLStickUp, false);
        io.AddKeyEvent(ImGuiKey_GamepadLStickDown, false);
        io.AddKeyEvent(ImGuiKey_GamepadRStickLeft, false);
        io.AddKeyEvent(ImGuiKey_GamepadRStickRight, false);
        io.AddKeyEvent(ImGuiKey_GamepadRStickUp, false);
        io.AddKeyEvent(ImGuiKey_GamepadRStickDown, false);
    }
    ImGui::SetNavCursorVisible(feed_nav && !(g_nav == kNavGamepadActive && !g_edit && !g_lb_picker));

    if (g_lb_picker) {
        if (circle_edge) {
            if (g_lb_hexpad) g_lb_hexpad = false;
            else g_lb_cancel = true;
        }
    } else if (modal) {
        if ((left && !g_left_prev) || (right && !g_right_prev)) g_exit_choice = 1 - g_exit_choice;
        if (confirm) {
            if (g_apply_ask) leave_edit(g_exit_choice == 0);
            else if (g_exit_choice == 0) {
                g_exit_ask = false;
                leave_edit(false);
                if (g_tab_after_edit >= 0) {
                    const int next = g_tab_after_edit;
                    g_tab_after_edit = -1;
                    request_tab(next);
                } else {
                    g_nav = kNavTabs;
                    g_focus_tab = -1;
                }
            } else {
                g_exit_ask = false;
                g_tab_after_edit = -1;
            }
        }
        if (circle_edge) {
            if (g_apply_ask) leave_edit(false);
            else {
                g_exit_ask = false;
                g_tab_after_edit = -1;
            }
        }
    } else if (g_capture < 0) {
        if (g_nav == kNavTabs) {
            if (pressed & kR1) step_tab(1);
            else if (pressed & kL1) step_tab(-1);
            /* Status stays on the tab bar. Cross and D-pad Down do not enter it. */
            if (confirm) enter_category();
            if (g_tab == kStatus && (pressed & kDown)) {
                /* Passive readout: Down stays on the tab bar. */
            }
            if (circle_edge) set_open(false);
        } else if (circle_edge) {
            if (circle_double()) {
                if (g_nav == kNavGamepadActive && g_edit) {
                    g_exit_ask = true;
                    g_exit_choice = 1;
                    g_confirm_hold = true;
                } else {
                    g_nav = kNavTabs;
                    g_focus_tab = -1;
                }
            }
        }
        if (g_nav == kNavGamepadActive) {
            SDL_Gamepad* gp = pad0();
            const bool tri = gp && SDL_GetGamepadButton(gp, SDL_GAMEPAD_BUTTON_NORTH);
            const bool chord = tri && (pad_dpad() & kUp);
            if (chord && !g_chord_prev) {
                if (g_edit) ask_apply();
                else begin_edit();
            }
            g_chord_prev = chord;
        } else {
            g_chord_prev = false;
        }
    }
    const bool q = key_named("Q") || key_named("LBracket");
    const bool e = key_named("E") || key_named("RBracket");
    if (g_capture < 0 && g_nav == kNavTabs && q && !g_q_prev) step_tab(-1);
    if (g_capture < 0 && g_nav == kNavTabs && e && !g_e_prev) step_tab(1);
    g_q_prev = q;
    g_e_prev = e;
    g_left_prev = left;
    g_right_prev = right;
    g_cross_prev = cross;
    g_enter_prev = enter;
    g_space_prev = space;

    g_list_scroll = 0;
    if (g_tab != kController && !g_exit_ask) {
        if (SDL_Gamepad* gp = pad0()) {
            const int ry = SDL_GetGamepadAxis(gp, SDL_GAMEPAD_AXIS_RIGHTY);
            if (ry > 7000 || ry < -7000) g_list_scroll += (ry / 32767.0f) * 22.0f;
        }
    }
    if (key_named("PageDown")) g_list_scroll += 96.0f;
    if (key_named("PageUp")) g_list_scroll -= 96.0f;

    io.AddKeyEvent(ImGuiKey_UpArrow, feed_nav && key_named("Up"));
    io.AddKeyEvent(ImGuiKey_DownArrow, feed_nav && key_named("Down"));
    io.AddKeyEvent(ImGuiKey_LeftArrow, feed_nav && g_nav != kNavGamepadActive && key_named("Left"));
    io.AddKeyEvent(ImGuiKey_RightArrow, feed_nav && g_nav != kNavGamepadActive && key_named("Right"));
    if (feed_nav && g_nav == kNavGamepadActive) {
        io.AddKeyEvent(ImGuiKey_LeftArrow, key_named("Left"));
        io.AddKeyEvent(ImGuiKey_RightArrow, key_named("Right"));
    }
    io.AddKeyEvent(ImGuiKey_Enter, feed_nav && key_named("Enter"));
    io.AddKeyEvent(ImGuiKey_Space, feed_nav && key_named("Space"));
    feed_key(io, ImGuiKey_Escape, "Esc");
    feed_key(io, ImGuiKey_Tab, "Tab");

    float mx = 0, my = 0;
    bool lmb = false, rmb = false;
    if (overlay_mouse(f, &mx, &my, &lmb, &rmb)) {
        io.AddMousePosEvent(mx, my);
        io.AddMouseButtonEvent(0, lmb);
        io.AddMouseButtonEvent(1, rmb);
        const int wheel = rsx_host_mouse_take_wheel();
        if (wheel) io.AddMouseWheelEvent(0.0f, (float)wheel);
    } else {
        io.AddMouseButtonEvent(0, false);
        io.AddMouseButtonEvent(1, false);
        io.AddMousePosEvent(-FLT_MAX, -FLT_MAX);
    }
    /* The game clips and hides the OS pointer. Draw ImGui's arrow as well, so it stays visible. */
    io.MouseDrawCursor = true;
    g_draw_cursor = true;
    g_prev_interactive = true;
}

void dod3_home_overlay_idle(ImGuiIO& io)
{
    if (!g_prev_interactive) return;
    io.ConfigFlags |= ImGuiConfigFlags_NoMouse | ImGuiConfigFlags_NoKeyboard;
    io.ConfigFlags &= ~(ImGuiConfigFlags_NavEnableGamepad | ImGuiConfigFlags_NavEnableKeyboard);
    io.ConfigNavCursorVisibleAlways = false;
    io.MouseDrawCursor = false;
    overlay_cursor(false);
    io.AddMouseButtonEvent(0, false);
    io.AddMouseButtonEvent(1, false);
    io.AddMousePosEvent(-FLT_MAX, -FLT_MAX);
    g_prev_interactive = false;
    g_pad_prev = 0;
    g_draw_cursor = false;
}

void dod3_home_overlay_draw(const Fonts& fonts, float W, float H, int api)
{
    if (!g_open.load()) return;
    static bool logged_draw = false;
    if (!logged_draw) {
        logged_draw = true;
        std::fprintf(stderr, "[overlay] draw begin\n");
    }
    /* PushFont sizes below are already in pixels. FontScaleMain must stay 1
     * or those sizes are multiplied a second time. */
    ImGui::GetStyle().FontScaleMain = 1.0f;
    /* 720p stays 1:1. Taller windows grow gently so 1440p is not twice the type. */
    float s = H / 720.0f;
    if (s > 1.0f) s = 1.0f + (s - 1.0f) * 0.42f;
    if (s < 0.85f) s = 0.85f;
    auto px = [s](float v) { return v * s; };
    if (pad_assets_ready()) warm_cheats(fonts, s);

    ImGui::SetNextWindowPos(ImVec2(0, 0), ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(W, H), ImGuiCond_Always);
    ImGui::PushFont(fonts.regular, px(15));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(px(36), px(2)));
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(px(12), px(8)));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(px(12), px(10)));
    ImGui::PushStyleVar(ImGuiStyleVar_TabRounding, px(11));
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, px(10));
    ImGui::PushStyleVar(ImGuiStyleVar_TabBarBorderSize, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_TabBarOverlineSize, 0.0f);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.0f, 0.0f, 0.0f, 0.90f));
    ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_Tab, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_TabSelected, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_TabHovered, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_TabSelectedOverline, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_Header, ImVec4(0.77f, 0.12f, 0.18f, 0.45f));
    ImGui::PushStyleColor(ImGuiCol_CheckMark, ImVec4(0.92f, 0.26f, 0.31f, 1));
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(1, 1, 1, 0.09f));
    ImGui::PushStyleColor(ImGuiCol_FrameBg, ImVec4(1, 1, 1, 0.08f));
    ImGui::PushStyleColor(ImGuiCol_NavCursor, ImVec4(0.93f, 0.22f, 0.28f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_NavHighlight, ImVec4(0, 0, 0, 0));

    ImGui::Begin("##home", nullptr,
                 ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
                     ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings);

    const auto now = std::chrono::system_clock::now();
    const time_t clock_t = std::chrono::system_clock::to_time_t(now);
    struct tm tmv {};
#ifdef _WIN32
    localtime_s(&tmv, &clock_t);
#else
    localtime_r(&clock_t, &tmv);
#endif
    char clock[16];
    snprintf(clock, sizeof clock, "%02d:%02d:%02d", tmv.tm_hour, tmv.tm_min, tmv.tm_sec);

    const float title_y = ImGui::GetCursorPosY();
    ImGui::PushFont(fonts.display, px(36));
    const float clock_w = ImGui::CalcTextSize(clock).x;
    ImGui::SetCursorPosX((ImGui::GetWindowWidth() - clock_w) * 0.5f);
    ImGui::TextColored(ImVec4(0.95f, 0.93f, 0.90f, 1), "%s", clock);
    ImGui::PopFont();
    ImGui::PushFont(fonts.regular, px(14));
    const char* close_hint = overlay_close_hint();
    const float hint_w = ImGui::CalcTextSize(close_hint).x;
    ImGui::SetCursorPos(ImVec2(ImGui::GetWindowWidth() - px(36) - hint_w, title_y + px(6)));
    ImGui::TextColored(ImVec4(0.62f, 0.60f, 0.66f, 1), "%s", close_hint);
    ImGui::PopFont();

    ImGui::SetCursorPosY(ImGui::GetCursorPosY() + px(8));
    ImGui::PushFont(fonts.semibold, px(17));
    const char* tabs[kTabs] = { tr("Status"), tr("Achievements"), tr("Cheats"), tr("Controller"), tr("Quick Actions") };
    const float footer = px(28);
    const float pill_w = px(34);
    const float pill_h = px(22);
    const float badge_gap = px(8);
    float tabs_w = 0.0f;
    for (int n = 0; n < kTabs; n++)
        tabs_w += ImGui::CalcTextSize(tabs[kTabOrder[n]]).x + ImGui::GetStyle().FramePadding.x * 2.0f + px(4);
    const bool show_badges = g_nav == kNavTabs;
    const float row_w = tabs_w + (show_badges ? (pill_w + badge_gap) * 2.0f : 0.0f);
    const float row_x = ImGui::GetWindowPos().x + (ImGui::GetWindowWidth() - row_w) * 0.5f;
    const ImVec2 tab_min(row_x, ImGui::GetCursorScreenPos().y);
    float tabs_x = row_x;
    if (show_badges) {
        ImDrawList* tdl = ImGui::GetWindowDrawList();
        const ImVec2 p0(row_x, tab_min.y + px(4));
        tdl->AddRectFilled(p0, p0 + ImVec2(pill_w, pill_h), IM_COL32(255, 255, 255, 22), pill_h * 0.5f);
        tdl->AddRect(p0, p0 + ImVec2(pill_w, pill_h), IM_COL32(220, 220, 226, 180), pill_h * 0.5f, 0, 1.2f);
        const char* left_badge = shoulder_left(shown_family());
        const ImVec2 ts = ImGui::CalcTextSize(left_badge);
        tdl->AddText(p0 + ImVec2((pill_w - ts.x) * 0.5f, (pill_h - ts.y) * 0.5f), IM_COL32(236, 236, 240, 255), left_badge);
        tabs_x += pill_w + badge_gap;
    }
    ImGui::SetCursorScreenPos(ImVec2(tabs_x, tab_min.y));
    float tabs_end = tabs_x + tabs_w;
    /* Keep this id stable while the body swaps from the loading label to the
     * real tabs. Selection lives in g_tab, keyed by tab id. SetSelected is
     * sent only for an explicit request, and only until that tab opens. */
    bool tab_req_opened = false;
    bool tab_shown = false;
    if (ImGui::BeginTabBar("##hometabs", ImGuiTabBarFlags_FittingPolicyScroll | ImGuiTabBarFlags_NoTabListScrollingButtons)) {
        for (int n = 0; n < kTabs; n++) {
            const int i = kTabOrder[n];
            ImGuiTabItemFlags fl = (g_tab_req == i) ? ImGuiTabItemFlags_SetSelected : 0;
            ImGui::PushItemFlag(ImGuiItemFlags_NoNav, true);
            const bool tab_open = ImGui::BeginTabItem(tabs[i], nullptr, fl);
            ImGui::PopItemFlag();
            /* A click chooses the tab by id. ImGui's own fallback is the first
             * submitted tab, which is Cheats, so that fallback must not become
             * our selection. */
            if (ImGui::IsItemClicked() && g_nav == kNavTabs && g_tab != i) request_tab(i);
            {
                const ImVec2 a = ImGui::GetItemRectMin();
                const ImVec2 b = ImGui::GetItemRectMax();
                ImDrawList* tdl = ImGui::GetWindowDrawList();
                const float round = (b.y - a.y) * 0.5f;
                tdl->AddRectFilled(a, b, IM_COL32(18, 18, 22, 230), round);
                if (i == g_tab)
                    tdl->AddRect(a, b, IM_COL32(220, 48, 58, 255), round, 0, px(1.8f));
                const ImVec2 ts = ImGui::CalcTextSize(tabs[i]);
                ImGui::GetForegroundDrawList()->AddText(
                    ImVec2(a.x + (b.x - a.x - ts.x) * 0.5f, a.y + (b.y - a.y - ts.y) * 0.5f),
                    IM_COL32(236, 236, 240, 255), tabs[i]);
            }
            if (tab_open) {
                if (i != g_tab) {
                    ImGui::EndTabItem();
                    continue;
                }
                if (g_tab_req == i) tab_req_opened = true;
                tab_shown = true;
                ImGui::PushFont(fonts.regular, px(15));
                ImGuiWindowFlags body_flags = 0;
                if (i == kController) body_flags |= ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse;
                if (i == kStatus) body_flags |= ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse;
                ImGui::BeginChild("##tabbody", ImVec2(0, -footer), ImGuiChildFlags_None, body_flags);
                if (i == kController && !pad_assets_ready() && g_pad_generating.load(std::memory_order_relaxed)) {
                    draw_assets_loading(s);
                } else if (i == kStatus) {
                    if (g_focus_tab == kStatus) g_focus_tab = -1;
                    if (g_nav == kNavCategory) {
                        g_nav = kNavTabs;
                        g_focus_tab = -1;
                    }
                    ImGui::PushItemFlag(ImGuiItemFlags_NoNav, true);
                    draw_status(fonts, s, api);
                    ImGui::PopItemFlag();
                } else if (i == kAchievements) {
                    if (!g_trophies_started) {
                        g_trophies.start(std::filesystem::path("."));
                        g_trophies_started = true;
                    }
                    g_trophies.reload_unlocks();
                    g_kit.F = fonts;
                    g_kit.s = s;
                    g_kit.W = W;
                    g_kit.H = H;
                    const ImGuiStyle saved_style = ImGui::GetStyle();
                    g_kit.begin_frame();
                    /* begin_frame writes FontScaleMain = height/720 and replaces
                     * the overlay's gentle scale. Put both back so this tab
                     * matches the rest of the panel. */
                    ImGui::GetStyle().FontScaleMain = 1.0f;
                    g_kit.s = s;
                    const float ring_pad = px(8);
                    const ImVec2 body = ImGui::GetCursorScreenPos() + ImVec2(ring_pad, ring_pad);
                    const ImVec2 avail_sz = ImGui::GetContentRegionAvail();
                    const ImVec2 size(std::max(px(40.0f), avail_sz.x - ring_pad * 2.0f),
                                      std::max(px(40.0f), avail_sz.y - ring_pad * 2.0f));
                    g_trophies.draw(g_kit, body, size, g_focus_tab == kAchievements);
                    ImGui::GetStyle() = saved_style;
                    ImGui::GetStyle().FontScaleMain = 1.0f;
                    if (g_focus_tab == kAchievements) g_focus_tab = -1;
                } else if (i == kCheats) draw_cheats(fonts, s);
                else if (i == kController) draw_controller(fonts, s);
                else draw_actions(fonts, s);
                if (g_nav == kNavTabs && !g_exit_ask && i != kStatus && ImGui::IsMouseClicked(0) && ImGui::IsWindowHovered())
                    enter_category();
                if (i != kAchievements && i != kController && g_list_scroll != 0.0f && ImGui::GetScrollMaxY() > 0)
                    ImGui::SetScrollY(std::clamp(ImGui::GetScrollY() + g_list_scroll, 0.0f, ImGui::GetScrollMaxY()));
                ImGui::EndChild();
                ImGui::PushFont(fonts.regular, px(13));
                ImGui::TextColored(ImVec4(0.62f, 0.60f, 0.66f, 1), "%s", nav_footer());
                if (i == kController && g_mode_hint && *g_mode_hint) {
                    const float hint_w = ImGui::CalcTextSize(g_mode_hint).x;
                    ImGui::SameLine(ImGui::GetWindowWidth() - px(36) - hint_w);
                    ImGui::TextColored(ImVec4(0.62f, 0.60f, 0.66f, 1), "%s", g_mode_hint);
                }
                ImGui::PopFont();
                ImGui::PopFont();
                ImGui::EndTabItem();
            }
        }
        ImGui::EndTabBar();
    }
    const ImVec2 tab_max(ImGui::GetWindowPos().x + ImGui::GetWindowWidth() - px(36), ImGui::GetCursorScreenPos().y);
    if (ImGui::IsMouseClicked(0)) {
        const ImVec2 m = ImGui::GetIO().MousePos;
        if (m.y >= tab_min.y && m.y <= tab_min.y + px(42) && m.x >= tab_min.x && m.x <= tab_max.x) {
            if (g_edit) {
                g_exit_ask = true;
                g_exit_choice = 1;
                g_confirm_hold = true;
            } else {
                g_nav = kNavTabs;
            }
            g_focus_tab = -1;
            g_circle_tap_us = 0;
        }
    }
    if (g_nav == kNavTabs) {
        ImDrawList* tdl = ImGui::GetWindowDrawList();
        const ImVec2 p0(tabs_end + badge_gap, tab_min.y + px(4));
        tdl->AddRectFilled(p0, p0 + ImVec2(pill_w, pill_h), IM_COL32(255, 255, 255, 22), pill_h * 0.5f);
        tdl->AddRect(p0, p0 + ImVec2(pill_w, pill_h), IM_COL32(220, 220, 226, 180), pill_h * 0.5f, 0, 1.2f);
        const char* right_badge = shoulder_right(shown_family());
        const ImVec2 ts = ImGui::CalcTextSize(right_badge);
        tdl->AddText(p0 + ImVec2((pill_w - ts.x) * 0.5f, (pill_h - ts.y) * 0.5f), IM_COL32(236, 236, 240, 255), right_badge);
    }
    if (tab_req_opened) g_tab_req = -1;
    else if (!tab_shown) g_tab_req = g_tab;
    ImGui::PopFont();
    ImGui::End();
    if (g_exit_ask || g_apply_ask) {
        ImGui::SetNextWindowPos(ImVec2(0, 0), ImGuiCond_Always);
        ImGui::SetNextWindowSize(ImVec2(W, H), ImGuiCond_Always);
        ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0, 0, 0, 0.55f));
        ImGui::Begin("##modim", nullptr,
                     ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
                         ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoScrollbar |
                         ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoNav);
        ImGui::End();
        ImGui::PopStyleColor();
        const ImVec2 box(px(400), px(140));
        ImGui::SetNextWindowPos(ImVec2((W - box.x) * 0.5f, (H - box.y) * 0.5f), ImGuiCond_Always);
        ImGui::SetNextWindowSize(box, ImGuiCond_Always);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, px(18));
        ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, px(20));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, px(1.5f));
        ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.07f, 0.07f, 0.09f, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0.87f, 0.19f, 0.24f, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.96f, 0.95f, 0.94f, 1.0f));
        ImGui::Begin("##exitpad", nullptr,
                     ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
                         ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoScrollbar);
        ImGui::Dummy(ImVec2(0, px(10)));
        ImGui::PushFont(fonts.semibold, px(18));
        const char* ask = g_apply_ask ? tr("Apply changes?") : tr("Exit Gamepad editing?");
        ImGui::SetCursorPosX((box.x - ImGui::CalcTextSize(ask).x) * 0.5f);
        ImGui::TextUnformatted(ask);
        ImGui::PopFont();
        ImGui::Dummy(ImVec2(0, px(8)));
        const float bw = px(140);
        ImGui::SetCursorPosX((box.x - bw * 2.0f - px(16)) * 0.5f);
        ImGui::PushFont(fonts.semibold, px(16));
        if (g_exit_choice == 0) ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.55f, 0.12f, 0.16f, 0.95f));
        if (g_exit_choice == 0) ImGui::SetKeyboardFocusHere();
        if (ImGui::Button(tr("Yes"), ImVec2(bw, px(40)))) {
            if (g_apply_ask) leave_edit(true);
            else {
                g_exit_ask = false;
                leave_edit(false);
                if (g_tab_after_edit >= 0) {
                    const int next = g_tab_after_edit;
                    g_tab_after_edit = -1;
                    request_tab(next);
                } else {
                    g_nav = kNavTabs;
                    g_focus_tab = -1;
                }
            }
        }
        if (g_exit_choice == 0) {
            const ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
            ImGui::GetWindowDrawList()->AddRect(a - ImVec2(3, 3), b + ImVec2(3, 3), kCrimson, (b.y - a.y) * 0.5f + 3.0f, 0, 2.4f);
        }
        if (g_exit_choice == 0) ImGui::PopStyleColor();
        ImGui::SameLine();
        if (g_exit_choice == 1) ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.55f, 0.12f, 0.16f, 0.95f));
        if (g_exit_choice == 1) ImGui::SetKeyboardFocusHere();
        if (ImGui::Button(tr("No"), ImVec2(bw, px(40)))) {
            if (g_apply_ask) leave_edit(false);
            else {
                g_exit_ask = false;
                g_tab_after_edit = -1;
            }
        }
        if (g_exit_choice == 1) {
            const ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
            ImGui::GetWindowDrawList()->AddRect(a - ImVec2(3, 3), b + ImVec2(3, 3), kCrimson, (b.y - a.y) * 0.5f + 3.0f, 0, 2.4f);
        }
        if (g_exit_choice == 1) ImGui::PopStyleColor();
        ImGui::PopFont();
        ImGui::End();
        ImGui::PopStyleColor(3);
        ImGui::PopStyleVar(3);
    }
    ImGui::PopStyleColor(12);
    ImGui::PopStyleVar(9);
    ImGui::PopFont();
}

#endif

void dod3_home_overlay_shutdown()
{
#ifdef DOD3_HOME_OVERLAY
    join_pad_assets();
#endif
}

#ifndef DOD3_HOME_OVERLAY
bool dod3_home_overlay_open() { return false; }
float dod3_home_overlay_list_scroll() { return 0.0f; }
#endif

