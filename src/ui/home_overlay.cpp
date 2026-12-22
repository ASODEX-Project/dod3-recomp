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
#elif defined(__APPLE__)
#include "rsx_metal_backend.h"
#else
extern "C" int rsx_vulkan_engine_cursor(float* x, float* y, unsigned* buttons);
#endif
#if defined(__linux__)
#include <dirent.h>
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

#include "pad_sprites.h"

#include <SDL3/SDL.h>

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
#endif
#include <filesystem>
#include <string>
#include <vector>

extern "C" int cellPad_host_kind(uint32_t port);
namespace dod3setup {
bool png_rgba(const std::vector<uint8_t>& file, std::vector<uint8_t>* rgba, int* w, int* h);
}

void dod3_quit();
const char* dod3_settings_path();
void dod3_overlay_perf_stats(float* fps, float* ms, float* worst);
int dod3_overlay_perf_mode();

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
bool g_chord_prev = false;
dod3pad::Map g_edit_snap{};
int g_touch_snap = -1;
int g_capture_touch = 0;     /* 1 while the touchpad pill is waiting for a button */
const char* g_mode_hint = "";
int g_family = 1;
int g_capture = -1;          /* game button waiting for a replacement, or -1 */
bool g_capture_ready = false;
uint16_t g_pad_prev = 0;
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

const char* overlay_close_hint()
{
    if (!overlay_combo_active()) return tr("PS / Home / Esc: close");
    return overlay_cross_glyph() ? tr("PS + × / Esc: close") : tr("PS + X / Esc: close");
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
    fprintf(stderr, "[home] overlay %s\n", on ? "open" : "closed");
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
}

void request_tab(int tab)
{
    if (g_edit) leave_edit(false);
    g_tab = (tab + kTabs) % kTabs;
    g_tab_req = g_tab;
    g_nav = kNavTabs;
    g_focus_tab = -1;
    g_circle_tap_us = 0;
    g_apply_ask = false;
}

void enter_category()
{
    g_circle_tap_us = 0;
    g_confirm_hold = true;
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

void ask_apply()
{
    g_apply_ask = true;
    g_exit_choice = 0;
    g_confirm_hold = true;
    g_capture = -1;
}

const char* nav_footer()
{
    if (g_exit_ask || g_apply_ask) return tr("Left / Right: choose | X: confirm | O: cancel");
    if (g_nav == kNavGamepadActive && g_edit) return tr("X: remap | Triangle + Up: finish | O x2: exit");
    if (g_nav == kNavGamepadActive) return tr("Test the buttons | Triangle + Up: edit | O x2: exit");
    if (g_circle_tap_us && dod3_now_us() - g_circle_tap_us < 550000) {
        if (g_nav == kNavGamepadActive) return tr("Press Circle again to leave the Gamepad category");
        return tr("Press Circle again to return to the tabs");
    }
    if (g_nav == kNavTabs) return tr("L1 / R1: tabs | X: enter | O: close");
    if (g_nav == kNavGamepadActive) return tr("X: remap | O x2: exit");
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
    if (focused) dl->AddRectFilled(a, b, kCrimsonFill, 6.0f);
    dl->AddRect(a - ImVec2(3, 3), b + ImVec2(3, 3), focused ? kCrimson : IM_COL32(255, 255, 255, 80), 7.0f, 0,
                focused ? 2.6f : 1.2f);
    if (focused && g_tab != kController) ImGui::SetScrollHereY(0.35f);
}

void take_focus(int tab)
{
    if (g_focus_tab != tab) return;
    ImGui::SetKeyboardFocusHere();
    g_focus_tab = -1;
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

void draw_status(const Fonts& fonts, float s, int api)
{
    auto px = [s](float v) { return v * s; };
    ImGui::PushFont(fonts.regular, px(14));
    ImGui::Indent(px(8));
    const auto now = std::chrono::system_clock::now();
    const time_t t = std::chrono::system_clock::to_time_t(now);
    struct tm tmv {};
#ifdef _WIN32
    localtime_s(&tmv, &t);
#else
    localtime_r(&t, &tmv);
#endif
    char clock[16];
    snprintf(clock, sizeof clock, "%02d:%02d:%02d", tmv.tm_hour, tmv.tm_min, tmv.tm_sec);
    ImGui::Text("%s  %s", tr("Local time"), clock);

    const int kind = cellPad_host_kind(0);
    char bat[64];
    ImGui::Text("%s  %s", tr("Controller"), family_name(kind));
    battery_text(bat, sizeof bat);
    const char* bat_value = bat;
    if (!strncmp(bat, tr("Battery"), strlen(tr("Battery")))) {
        bat_value = bat + strlen(tr("Battery"));
        while (*bat_value == ' ') bat_value++;
    }
    ImGui::Text("%s  %s", tr("Battery"), bat_value);

    float fps = 0, ms = 0, worst = 0;
    dod3_overlay_perf_stats(&fps, &ms, &worst);
    ImGui::Text("%s  %.0f", tr("FPS"), fps);
    ImGui::Text("%s  %.1f ms", tr("Frame time"), ms);
    ImGui::Text("%s  %.1f ms", tr("Worst frame"), worst);
    ImGui::Text("%s  %s", tr("Renderer"), renderer_name(api));
    ImGui::Text("%s  %s", tr("Upscaler"), upscaler_name(rsx_upscale_mode()));
    ImGui::Text("%s  %s", tr("Port version"), DOD3_VERSION_SHOWN);
    ImGui::Text("%s  BLUS31197 %s", tr("Game version"), DOD3_EBOOT_NAME);
    ImGui::Text("%s  %s", tr("Cheats"), dod3_cheats_any() ? tr("On") : tr("Off"));
    ImGui::Unindent(px(8));
    ImGui::PopFont();
}

void draw_cheats(const Fonts& fonts, float s)
{
    auto px = [s](float v) { return v * s; };
    ImGui::PushFont(fonts.regular, px(13.5f));
    ImGui::Indent(px(8));
    ImGui::TextWrapped("%s", tr("These apply immediately and are saved to dod3.ini. Turning any cheat on marks this session Casual."));
    ImGui::Spacing();
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, px(6));
    for (int i = 0; i < 6; i++) {
        bool on = dod3_cheat_enabled(kCheatKeys[i]);
        ImGui::PushID(i);
        if (i == 0) take_focus(kCheats);
        if (ImGui::Checkbox(tr(kCheatLabels[i]), &on)) apply_cheat(i, on);
        focus_ring();
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.68f, 0.66f, 0.72f, 1));
        ImGui::TextWrapped("%s", tr(kCheatDescs[i]));
        ImGui::PopStyleColor();
        ImGui::Spacing();
        ImGui::PopID();
    }
    ImGui::PopStyleVar();
    ImGui::Unindent(px(8));
    ImGui::PopFont();
}

struct Pt { float x, y; };

/* Centre and half-size on the sprite, in image UV. hw/hh are fractions of
 * image width and height. A circle uses hw as its radius in image widths.
 * Order: Select, L3, R3, Start, Up, Right, Down, Left, L2, R2, L1, R1,
 * North, East, South, West. */
struct Mark { float u, v, hw, hh; };

const Mark kMark[6][16] = {
    {},
    {   /* Xbox */
        { 0.332f, 0.469f, 0.028f, 0.040f }, { 0.237f, 0.301f, 0.055f, 0.055f },
        { 0.631f, 0.524f, 0.055f, 0.055f }, { 0.410f, 0.474f, 0.026f, 0.040f },
        { 0.367f, 0.471f, 0.028f, 0.028f }, { 0.413f, 0.532f, 0.028f, 0.028f },
        { 0.367f, 0.594f, 0.028f, 0.028f }, { 0.320f, 0.532f, 0.028f, 0.028f },
        { 0.255f, 0.038f, 0.055f, 0.022f }, { 0.745f, 0.038f, 0.055f, 0.022f },
        { 0.230f, 0.098f, 0.062f, 0.020f }, { 0.770f, 0.098f, 0.062f, 0.020f },
        { 0.759f, 0.203f, 0.033f, 0.033f }, { 0.830f, 0.306f, 0.033f, 0.033f },
        { 0.759f, 0.404f, 0.033f, 0.033f }, { 0.691f, 0.306f, 0.033f, 0.033f },
    },
    {   /* PS3 */
        { 0.394f, 0.343f, 0.028f, 0.028f }, { 0.354f, 0.553f, 0.062f, 0.062f },
        { 0.646f, 0.553f, 0.062f, 0.062f }, { 0.604f, 0.343f, 0.028f, 0.028f },
        { 0.210f, 0.258f, 0.028f, 0.028f }, { 0.285f, 0.365f, 0.028f, 0.028f },
        { 0.226f, 0.451f, 0.028f, 0.028f }, { 0.148f, 0.345f, 0.028f, 0.028f },
        { 0.215f, 0.040f, 0.050f, 0.024f }, { 0.785f, 0.040f, 0.050f, 0.024f },
        { 0.220f, 0.118f, 0.060f, 0.022f }, { 0.780f, 0.118f, 0.060f, 0.022f },
        { 0.785f, 0.231f, 0.034f, 0.034f }, { 0.860f, 0.346f, 0.034f, 0.034f },
        { 0.785f, 0.455f, 0.034f, 0.034f }, { 0.710f, 0.346f, 0.034f, 0.034f },
    },
    {   /* PS4 */
        { 0.305f, 0.148f, 0.014f, 0.034f }, { 0.343f, 0.512f, 0.068f, 0.068f },
        { 0.657f, 0.512f, 0.068f, 0.068f }, { 0.695f, 0.148f, 0.014f, 0.034f },
        { 0.200f, 0.221f, 0.028f, 0.028f }, { 0.264f, 0.300f, 0.028f, 0.028f },
        { 0.206f, 0.372f, 0.028f, 0.028f }, { 0.143f, 0.293f, 0.028f, 0.028f },
        { 0.200f, 0.032f, 0.050f, 0.018f }, { 0.800f, 0.032f, 0.050f, 0.018f },
        { 0.198f, 0.078f, 0.062f, 0.018f }, { 0.802f, 0.078f, 0.062f, 0.018f },
        { 0.804f, 0.187f, 0.034f, 0.034f }, { 0.871f, 0.297f, 0.034f, 0.034f },
        { 0.804f, 0.407f, 0.034f, 0.034f }, { 0.733f, 0.297f, 0.034f, 0.034f },
    },
    {   /* PS5, measured on pad_ps5.png */
        { 0.270f, 0.135f, 0.012f, 0.033f }, { 0.343f, 0.490f, 0.072f, 0.072f },
        { 0.657f, 0.490f, 0.072f, 0.072f }, { 0.730f, 0.135f, 0.012f, 0.033f },
        { 0.193f, 0.212f, 0.026f, 0.026f }, { 0.244f, 0.285f, 0.026f, 0.026f },
        { 0.193f, 0.358f, 0.026f, 0.026f }, { 0.142f, 0.285f, 0.026f, 0.026f },
        { 0.200f, 0.030f, 0.0475f, 0.015f }, { 0.800f, 0.030f, 0.0475f, 0.015f },
        { 0.195f, 0.062f, 0.0625f, 0.016f }, { 0.805f, 0.062f, 0.0625f, 0.016f },
        { 0.805f, 0.180f, 0.033f, 0.033f }, { 0.875f, 0.285f, 0.033f, 0.033f },
        { 0.805f, 0.390f, 0.033f, 0.033f }, { 0.735f, 0.285f, 0.033f, 0.033f },
    },
    {   /* Switch */
        { 0.358f, 0.212f, 0.028f, 0.028f }, { 0.226f, 0.306f, 0.060f, 0.060f },
        { 0.635f, 0.500f, 0.060f, 0.060f }, { 0.624f, 0.202f, 0.024f, 0.024f },
        { 0.333f, 0.446f, 0.026f, 0.026f }, { 0.391f, 0.508f, 0.026f, 0.026f },
        { 0.350f, 0.559f, 0.026f, 0.026f }, { 0.296f, 0.490f, 0.026f, 0.026f },
        { 0.250f, 0.036f, 0.055f, 0.020f }, { 0.750f, 0.036f, 0.055f, 0.020f },
        { 0.220f, 0.092f, 0.064f, 0.018f }, { 0.780f, 0.092f, 0.064f, 0.018f },
        { 0.766f, 0.206f, 0.034f, 0.034f }, { 0.838f, 0.306f, 0.034f, 0.034f },
        { 0.766f, 0.406f, 0.034f, 0.034f }, { 0.695f, 0.306f, 0.034f, 0.034f },
    },
};

const float kStickR[6] = { 0, 0.062f, 0.070f, 0.068f, 0.072f, 0.068f };
const float kStickCap[6] = { 0, 0.036f, 0.040f, 0.040f, 0.042f, 0.040f };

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
    int w = 0, h = 0;
    bool tried = false;
};
PadTex g_pad_tex[6];

const unsigned char* pad_png(int family, size_t* n)
{
    switch (family) {
    case 1: *n = sizeof kPadPng_xbox; return kPadPng_xbox;
    case 2: *n = sizeof kPadPng_ps3; return kPadPng_ps3;
    case 3: *n = sizeof kPadPng_ps4; return kPadPng_ps4;
    case 4: *n = sizeof kPadPng_ps5; return kPadPng_ps5;
    case 5: *n = sizeof kPadPng_switch; return kPadPng_switch;
    default: *n = 0; return nullptr;
    }
}

ImTextureData* pad_texture(int family, int* w, int* h)
{
    if (family < 1 || family > 5) return nullptr;
    PadTex& t = g_pad_tex[family];
    if (!t.tried) {
        t.tried = true;
        size_t n = 0;
        const unsigned char* png = pad_png(family, &n);
        if (png && n) {
            std::vector<uint8_t> file(png, png + n), rgba;
            if (dod3setup::png_rgba(file, &rgba, &t.w, &t.h) && t.w > 0 && t.h > 0)
                t.tex = art_texture(rgba, t.w, t.h);
        }
    }
    if (w) *w = t.w;
    if (h) *h = t.h;
    return t.tex;
}

PadTex g_ps5_top;
PadTex g_ps5_pad[4];   /* source order: left upper, left lower, right upper, right lower */
bool g_ps5_pads_ready = false;

void make_pad_mask(const std::vector<uint8_t>& src, int w, int h, int sx, int sy, PadTex& out)
{
    std::vector<uint8_t> mask((size_t)w * h * 4, 0);
    std::vector<uint8_t> seen((size_t)w * h);
    std::vector<int> stack = { sy * w + sx };
    seen[(size_t)sy * w + sx] = 1;
    while (!stack.empty()) {
        const int i = stack.back();
        stack.pop_back();
        const int x = i % w, y = i / w;
        mask[(size_t)i * 4 + 0] = 255;
        mask[(size_t)i * 4 + 1] = 255;
        mask[(size_t)i * 4 + 2] = 255;
        mask[(size_t)i * 4 + 3] = 255;
        const int nb[4] = { i - 1, i + 1, i - w, i + w };
        const bool ok[4] = { x > 0, x < w - 1, y > 0, y < h - 1 };
        for (int k = 0; k < 4; k++) {
            if (!ok[k] || seen[(size_t)nb[k]]) continue;
            if (src[(size_t)nb[k] * 4 + 3] > 40) continue;
            seen[(size_t)nb[k]] = 1;
            stack.push_back(nb[k]);
        }
    }
    out.w = w;
    out.h = h;
    out.tex = art_texture(mask, w, h);
    out.tried = true;
}

void ensure_ps5_top()
{
    if (g_ps5_pads_ready) return;
    g_ps5_pads_ready = true;
    std::vector<uint8_t> file(kPadPng_pad_ps5_top_V2, kPadPng_pad_ps5_top_V2 + sizeof kPadPng_pad_ps5_top_V2), rgba;
    if (!dod3setup::png_rgba(file, &rgba, &g_ps5_top.w, &g_ps5_top.h) || g_ps5_top.w <= 0) return;
    g_ps5_top.tex = art_texture(rgba, g_ps5_top.w, g_ps5_top.h);
    g_ps5_top.tried = true;
    /* Unmirrored V2: left upper scoop, left lower dome, right upper scoop, right lower dome. */
    const int seed[4][2] = { { 617, 200 }, { 613, 418 }, { 1686, 200 }, { 1690, 418 } };
    for (int i = 0; i < 4; i++) make_pad_mask(rgba, g_ps5_top.w, g_ps5_top.h, seed[i][0], seed[i][1], g_ps5_pad[i]);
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

const char* face_letter(int family, int id)
{
    if (family == 1) {
        if (id == 12) return "Y";
        if (id == 13) return "B";
        if (id == 14) return "A";
        return "X";
    }
    if (id == 12) return "X";
    if (id == 13) return "A";
    if (id == 14) return "B";
    return "Y";
}

void draw_face_mark(ImDrawList* dl, ImVec2 c, float r, int family, int id, ImU32 col)
{
    if (family == 1 || family == 5) {
        const char* g = face_letter(family, id);
        const float fs = r * 1.15f;
        const ImVec2 ts = ImGui::GetFont()->CalcTextSizeA(fs, FLT_MAX, 0, g);
        dl->AddText(ImGui::GetFont(), fs, c - ts * 0.5f, col, g);
        return;
    }
    const float t = std::max(1.4f, r * 0.12f);
    if (id == 12) {   /* triangle */
        dl->AddTriangle(c + ImVec2(0, -r * 0.55f), c + ImVec2(r * 0.52f, r * 0.40f),
                        c + ImVec2(-r * 0.52f, r * 0.40f), col, t);
    } else if (id == 13) {
        dl->AddCircle(c, r * 0.48f, col, 24, t);
    } else if (id == 14) {
        dl->AddLine(c + ImVec2(-r * 0.38f, -r * 0.38f), c + ImVec2(r * 0.38f, r * 0.38f), col, t);
        dl->AddLine(c + ImVec2(r * 0.38f, -r * 0.38f), c + ImVec2(-r * 0.38f, r * 0.38f), col, t);
    } else {
        dl->AddRect(c - ImVec2(r * 0.40f, r * 0.40f), c + ImVec2(r * 0.40f, r * 0.40f), col, 1.0f, 0, t);
    }
}

void draw_tilted_pill(ImDrawList* dl, ImVec2 c, float hw, float hh, float ang, float amount)
{
    if (amount <= 0.02f) return;
    const float ca = std::cos(ang), sa = std::sin(ang);
    auto rot = [&](float x, float y) { return ImVec2(c.x + x * ca - y * sa, c.y + x * sa + y * ca); };
    ImVec2 pts[16];
    int n = 0;
    const float r = std::min(hw, hh);
    const float ix = std::max(0.0f, hw - r), iy = std::max(0.0f, hh - r);
    const float corners[4][2] = { { ix, -iy }, { ix, iy }, { -ix, iy }, { -ix, -iy } };
    for (int k = 0; k < 4; k++) {
        const float a0 = -1.5707963f + k * 1.5707963f;
        for (int s = 0; s <= 3; s++) {
            const float a = a0 + s * (1.5707963f / 3.0f);
            pts[n++] = rot(corners[k][0] + std::cos(a) * r, corners[k][1] + std::sin(a) * r);
        }
    }
    const int alpha = (int)(40 + 150 * amount);
    dl->AddConvexPolyFilled(pts, n, IM_COL32(222, 48, 62, alpha));
    dl->AddPolyline(pts, n, IM_COL32(255, 220, 224, (int)(80 + 160 * amount)), ImDrawFlags_Closed, 1.6f);
}

void draw_dpad_shield(ImDrawList* dl, ImVec2 c, float r, int id, float amount)
{
    if (amount <= 0.02f) return;
    /* Point toward the D-pad centre: Up points down, Right points left, and so on. */
    const float dir = id == 4 ? 1.5707963f : id == 5 ? 3.14159265f : id == 6 ? -1.5707963f : 0.0f;
    const float ca = std::cos(dir), sa = std::sin(dir);
    auto rot = [&](float x, float y) { return ImVec2(c.x + x * ca - y * sa, c.y + x * sa + y * ca); };
    ImVec2 pts[10];
    pts[0] = rot(r * 1.12f, 0);
    pts[1] = rot(r * 0.50f, r * 0.74f);
    pts[2] = rot(-r * 0.18f, r * 0.92f);
    pts[3] = rot(-r * 0.86f, r * 0.66f);
    pts[4] = rot(-r * 1.12f, r * 0.22f);
    pts[5] = rot(-r * 1.12f, -r * 0.22f);
    pts[6] = rot(-r * 0.86f, -r * 0.66f);
    pts[7] = rot(-r * 0.18f, -r * 0.92f);
    pts[8] = rot(r * 0.50f, -r * 0.74f);
    const int alpha = (int)(40 + 150 * amount);
    dl->AddConvexPolyFilled(pts, 9, IM_COL32(222, 48, 62, alpha));
    dl->AddPolyline(pts, 9, IM_COL32(255, 220, 224, (int)(80 + 160 * amount)), ImDrawFlags_Closed, 1.5f);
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

void shoulder_pad(ImDrawList* dl, ImVec2 a, ImVec2 b, bool dome_top, bool on, float fill)
{
    const ImU32 wire = on ? kCrimson : IM_COL32(220, 220, 226, 230);
    const float w = b.x - a.x, h = b.y - a.y;
    dl->PathClear();
    if (dome_top) {
        dl->PathLineTo(ImVec2(a.x, b.y));
        dl->PathLineTo(ImVec2(a.x, a.y + h * 0.45f));
        dl->PathBezierCubicCurveTo(ImVec2(a.x, a.y), ImVec2(b.x, a.y), ImVec2(b.x, a.y + h * 0.45f));
        dl->PathLineTo(ImVec2(b.x, b.y));
    } else {
        dl->PathLineTo(a);
        dl->PathLineTo(ImVec2(b.x, a.y));
        dl->PathLineTo(ImVec2(b.x, a.y + h * 0.42f));
        dl->PathBezierCubicCurveTo(ImVec2(b.x, b.y), ImVec2(a.x, b.y), ImVec2(a.x, a.y + h * 0.42f));
    }
    if (on || fill > 0.05f) {
        const int alpha = (int)(55 + 150 * std::max(on ? 1.0f : 0.0f, fill));
        dl->PathFillConvex(IM_COL32(222, 48, 62, alpha));
        if (dome_top) {
            dl->PathLineTo(ImVec2(a.x, b.y));
            dl->PathLineTo(ImVec2(a.x, a.y + h * 0.45f));
            dl->PathBezierCubicCurveTo(ImVec2(a.x, a.y), ImVec2(b.x, a.y), ImVec2(b.x, a.y + h * 0.45f));
            dl->PathLineTo(ImVec2(b.x, b.y));
        } else {
            dl->PathLineTo(a);
            dl->PathLineTo(ImVec2(b.x, a.y));
            dl->PathLineTo(ImVec2(b.x, a.y + h * 0.42f));
            dl->PathBezierCubicCurveTo(ImVec2(b.x, b.y), ImVec2(a.x, b.y), ImVec2(a.x, a.y + h * 0.42f));
        }
    }
    dl->PathStroke(wire, on ? 2.0f : 1.4f, ImDrawFlags_Closed);
    (void)w;
}

void draw_shoulders(ImDrawList* dl, ImVec2 o, ImVec2 sz, int family, const bool* hot, const float* trig)
{
    const ImU32 wire = IM_COL32(220, 220, 226, 230);
    auto X = [&](float u) { return o.x + u * sz.x; };
    auto Y = [&](float v) { return o.y + v * sz.y; };
    if (family == 4) {
        /* DualSense top edge: swept shoulders, touchpad ridge, stacked L1/L2 and R1/R2. */
        dl->AddBezierCubic(ImVec2(X(0.02f), Y(0.92f)), ImVec2(X(0.04f), Y(0.28f)), ImVec2(X(0.16f), Y(0.06f)),
                           ImVec2(X(0.30f), Y(0.20f)), wire, 1.6f);
        dl->AddBezierCubic(ImVec2(X(0.70f), Y(0.20f)), ImVec2(X(0.84f), Y(0.06f)), ImVec2(X(0.96f), Y(0.28f)),
                           ImVec2(X(0.98f), Y(0.92f)), wire, 1.6f);
        dl->AddBezierCubic(ImVec2(X(0.30f), Y(0.20f)), ImVec2(X(0.40f), Y(0.34f)), ImVec2(X(0.60f), Y(0.34f)),
                           ImVec2(X(0.70f), Y(0.20f)), wire, 1.5f);
        dl->AddBezierCubic(ImVec2(X(0.34f), Y(0.30f)), ImVec2(X(0.42f), Y(0.18f)), ImVec2(X(0.58f), Y(0.18f)),
                           ImVec2(X(0.66f), Y(0.30f)), wire, 1.3f);
        dl->AddCircle(ImVec2(X(0.22f), Y(0.30f)), sz.y * 0.045f, wire, 10, 1.1f);
        dl->AddCircle(ImVec2(X(0.78f), Y(0.30f)), sz.y * 0.045f, wire, 10, 1.1f);
        /* Face-on top edge: the left shoulder is R1 over R2, the right is L1 over L2. */
        shoulder_pad(dl, ImVec2(X(0.07f), Y(0.36f)), ImVec2(X(0.27f), Y(0.58f)), true, hot[11], 0);
        shoulder_pad(dl, ImVec2(X(0.08f), Y(0.60f)), ImVec2(X(0.26f), Y(0.94f)), false, hot[9], trig[1]);
        shoulder_pad(dl, ImVec2(X(0.73f), Y(0.36f)), ImVec2(X(0.93f), Y(0.58f)), true, hot[10], 0);
        shoulder_pad(dl, ImVec2(X(0.74f), Y(0.60f)), ImVec2(X(0.92f), Y(0.94f)), false, hot[8], trig[0]);
        dl->AddLine(ImVec2(X(0.08f), Y(0.59f)), ImVec2(X(0.26f), Y(0.59f)), wire, 1.2f);
        dl->AddLine(ImVec2(X(0.74f), Y(0.59f)), ImVec2(X(0.92f), Y(0.59f)), wire, 1.2f);
        auto tag = [&](float u, float v, const char* text) {
            const ImVec2 ts = ImGui::CalcTextSize(text);
            dl->AddText(ImVec2(X(u) - ts.x * 0.5f, Y(v) - ts.y * 0.5f), IM_COL32(236, 236, 240, 230), text);
        };
        tag(0.17f, 0.47f, "R1");
        tag(0.17f, 0.76f, "R2");
        tag(0.83f, 0.47f, "L1");
        tag(0.83f, 0.76f, "L2");
        return;
    }
    auto pill = [&](float u0, float v0, float u1, float v1, bool on, float fill) {
        const ImVec2 a(X(u0), Y(v0)), b(X(u1), Y(v1));
        if (on || fill > 0.05f) {
            const int alpha = (int)(50 + 140 * std::max(on ? 1.0f : 0.0f, fill));
            dl->AddRectFilled(a, b, IM_COL32(222, 48, 62, alpha), (b.y - a.y) * 0.45f);
        }
        dl->AddRect(a, b, on ? kCrimson : wire, (b.y - a.y) * 0.45f, 0, on ? 2.0f : 1.4f);
    };
    dl->AddBezierCubic(ImVec2(X(0.04f), Y(0.72f)), ImVec2(X(0.10f), Y(0.18f)), ImVec2(X(0.22f), Y(0.08f)),
                       ImVec2(X(0.34f), Y(0.22f)), wire, 1.5f);
    dl->AddBezierCubic(ImVec2(X(0.66f), Y(0.22f)), ImVec2(X(0.78f), Y(0.08f)), ImVec2(X(0.90f), Y(0.18f)),
                       ImVec2(X(0.96f), Y(0.72f)), wire, 1.5f);
    dl->AddLine(ImVec2(X(0.34f), Y(0.22f)), ImVec2(X(0.66f), Y(0.22f)), wire, 1.5f);
    pill(0.10f, 0.28f, 0.30f, 0.48f, hot[10], 0);
    pill(0.12f, 0.54f, 0.28f, 0.86f, hot[8], trig[0]);
    pill(0.70f, 0.28f, 0.90f, 0.48f, hot[11], 0);
    pill(0.72f, 0.54f, 0.88f, 0.86f, hot[9], trig[1]);
    dl->AddEllipse(ImVec2(X(0.50f), Y(0.58f)), ImVec2(sz.x * 0.035f, sz.y * 0.12f), wire, 0, 0, 1.4f);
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

void draw_controller(const Fonts& fonts, float s)
{
    auto px = [s](float v) { return v * s; };
    ImGui::PushFont(fonts.regular, px(14));
    const int chosen = prompt_family();
    const int shown = chosen ? chosen : sdl_family();
    if (shown != g_family) {
        g_family = shown;
        g_capture = -1;
    }
    const bool inside = g_nav == kNavGamepadActive;
    ImGui::AlignTextToFramePadding();
    ImGui::Text("%s: %s    %s", tr("Gamepad"), family_name(g_family),
                chosen ? tr("Chosen in settings") : tr("Auto-detected"));
    if (inside) {
        ImGui::SameLine();
        if (ImGui::Button(g_edit ? tr("Done editing") : tr("Edit bindings"))) {
            if (g_edit) ask_apply();
            else begin_edit();
        }
        focus_ring();
        ImGui::SameLine();
        ImGui::TextColored(ImVec4(0.72f, 0.70f, 0.74f, 1), "%s", "\xE2\x96\xB3 + \xE2\x86\x91");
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
    const float col_w = std::clamp(avail * 0.24f, px(168.0f), px(280.0f));
    const float mid_w = std::max(px(220.0f), avail - col_w * 2.0f);
    const float body_h = ImGui::GetContentRegionAvail().y;
    const float spacing = ImGui::GetStyle().ItemSpacing.y;
    const float frame_h = ImGui::GetFrameHeight();
    float shoulder_h = g_family == 4 ? std::clamp(body_h * 0.28f, px(88.0f), px(168.0f)) : px(48);
    const bool show_touch = inside && (g_family == 3 || g_family == 4);
    const bool show_reset = inside && g_edit;
    const int stack_n = (show_touch ? 1 : 0) + (show_reset ? 1 : 0);
    const float stack_gap = px(8);
    const float stack_h = stack_n ? stack_n * frame_h + (stack_n - 1) * stack_gap + px(10) : 0.0f;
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

    int tw = 0, th = 0;
    ImTextureData* tex = pad_texture(g_family, &tw, &th);
    float dw = mid_w, dh = dia_h;
    if (tw > 0 && th > 0) {
        const float aspect = (float)tw / (float)th;
        dw = mid_w;
        dh = dw / aspect;
        if (dh > dia_h) {
            dh = dia_h;
            dw = dh * aspect;
        }
    }
    const ImVec2 img_min(area.x + col_w + (mid_w - dw) * 0.5f, area.y + std::max(0.0f, dia_h - dh));
    const ImVec2 img_size(dw, dh);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    if (tex)
        dl->AddImage(tex->GetTexRef(), img_min, img_min + img_size, ImVec2(0, 0), ImVec2(1, 1), IM_COL32(236, 236, 240, 255));

    static const int kLeft[] = { 8, 10, 4, 6, 7, 5, 1, 0 };
    static const int kRight[] = { 9, 11, 12, 13, 14, 15, 2, 3 };
    bool hot[16] = {};
    auto chips = [&](const int* ids, int n, float x, bool right) {
        const float gap = 4.0f;
        const float h = (dia_h - px(gap) * (n - 1)) / n;
        for (int i = 0; i < n; i++) {
            const int id = ids[i];
            const ImVec2 pos(x + (right ? -inset : inset), area.y + i * (h + px(gap)));
            char label[64];
            if (g_capture == id) snprintf(label, sizeof label, "%s: ...", dod3pad::buttons[id]);
            else
                snprintf(label, sizeof label, "%s: %s", dod3pad::buttons[id],
                         dod3pad::label(g_family, map.physical[id]));
            ImGui::SetCursorScreenPos(pos);
            ImGui::PushID(100 + id);
            const bool remapped = map.physical[id] != id;
            const bool live_pill = inside && !g_edit && live.down[id];
            const bool lit = remapped || g_capture == id || live_pill;
            if (lit) ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.95f, 0.35f, 0.40f, 1));
            if (live_pill) ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.55f, 0.12f, 0.16f, 0.85f));
            if (inside && g_edit && i == 0 && id == kLeft[0]) take_focus(kController);
            if (ImGui::Button(label, ImVec2(col_w - inset - px(8), h)) && inside && g_edit) {
                g_capture = id;
                g_capture_ready = false;
            }
            if (live_pill) ImGui::PopStyleColor();
            if (lit) ImGui::PopStyleColor();
            if (inside && g_edit) focus_ring();
            hot[id] = inside && (ImGui::IsItemHovered() || (g_edit && ImGui::IsItemFocused()) || g_capture == id ||
                                 (!g_edit && live.down[id]));
            ImGui::PopID();
        }
    };
    chips(kLeft, 8, area.x, false);
    chips(kRight, 8, area.x + col_w + mid_w + px(8), true);
    ImGui::SetCursorScreenPos(after_dia);
    ImGui::Dummy(ImVec2(avail, stack_h));

    if (g_family == 4) {
        ensure_ps5_top();
        float twid = img_size.x * 0.62f, thgt = shoulder_h;
        if (g_ps5_top.w > 0 && g_ps5_top.h > 0) {
            thgt = twid * (float)g_ps5_top.h / (float)g_ps5_top.w;
            if (thgt > shoulder_h) {
                thgt = shoulder_h;
                twid = thgt * (float)g_ps5_top.w / (float)g_ps5_top.h;
            }
        }
        const ImVec2 top0(img_min.x + (img_size.x - twid) * 0.5f, shoulder_o.y + (shoulder_h - thgt) * 0.5f);
        const ImVec2 top1 = top0 + ImVec2(twid, thgt);
        if (g_ps5_top.tex)
            dl->AddImage(g_ps5_top.tex->GetTexRef(), top0, top1, ImVec2(1, 0), ImVec2(0, 1), IM_COL32(236, 236, 240, 255));
        /* Mirrored: left is L2 over L1, right is R2 over R1. Source pads are the opposite side. */
        const int src_of[4] = { 2, 3, 0, 1 };          /* L2, L1, R2, R1 */
        const int ids[4] = { 8, 10, 9, 11 };
        for (int i = 0; i < 4; i++) {
            float amount = hot[ids[i]] ? 1.0f : 0.0f;
            if (ids[i] == 8) amount = std::max(amount, live.trig[0]);
            if (ids[i] == 9) amount = std::max(amount, live.trig[1]);
            if (amount <= 0.02f || !g_ps5_pad[src_of[i]].tex) continue;
            dl->AddImage(g_ps5_pad[src_of[i]].tex->GetTexRef(), top0, top1, ImVec2(1, 0), ImVec2(0, 1),
                         IM_COL32(222, 48, 62, (int)(80 + 150 * amount)));
        }
    } else {
        draw_shoulders(dl, ImVec2(img_min.x, shoulder_o.y), ImVec2(img_size.x, shoulder_h), g_family, hot, live.trig);
    }

    for (int id = 0; id < 16; id++) {
        if (id == 1 || id == 2 || id == 8 || id == 9 || id == 10 || id == 11) continue;
        const Mark m = ctrl_mark(g_family, id);
        ImVec2 at = mark_at(img_min, img_size, m);
        float amount = hot[id] ? 1.0f : 0.0f;
        if (g_family == 4 && (id == 0 || id == 3)) {
            const float nudge = 2.0f * (img_size.x / 800.0f);
            at.x += id == 0 ? -nudge : nudge;
            const float ang = (id == 0 ? -11.0f : 11.0f) * 3.14159265f / 180.0f;
            draw_tilted_pill(dl, at, m.hw * img_size.x, m.hh * img_size.y, ang, amount);
            continue;
        }
        if (id >= 4 && id <= 7) draw_dpad_shield(dl, at, m.hw * img_size.x * 1.38f, id, amount);
        else draw_glow(dl, at, m.hw * img_size.x, m.hh * img_size.y, id, amount);
        if (id >= 12)
            draw_face_mark(dl, at, m.hw * img_size.x * 0.92f, g_family, id,
                           hot[id] ? kCrimson : IM_COL32(236, 236, 240, 240));
    }
    const float socket = img_size.x * kStickR[g_family];
    const float cap_r = img_size.x * kStickCap[g_family];
    for (int id = 1; id <= 2; id++) {
        const Mark m = ctrl_mark(g_family, id);
        const ImVec2 at = mark_at(img_min, img_size, m);
        if (hot[id] && !live.down[id]) draw_glow(dl, at, socket * 0.72f, socket * 0.72f, id, 0.7f);
        draw_stick(dl, at, socket, cap_r, id == 1 ? live.lx : live.rx, id == 1 ? live.ly : live.ry,
                   !g_edit && live.down[id]);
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
        if (click) bubble = tr("Ow! That hurts!");
        else if (dod3_now_us() < purr_until) {
            bubble = tr("purrr");
            edge = IM_COL32(232, 168, 96, 255);
        }
        if (bubble) {
            const ImVec2 pad_c(img_min.x + img_size.x * 0.50f, img_min.y + img_size.y * 0.20f);
            const ImVec2 ts = ImGui::CalcTextSize(bubble);
            const ImVec2 a(pad_c.x - ts.x * 0.5f - px(10), pad_c.y - ts.y - px(16));
            const ImVec2 b(pad_c.x + ts.x * 0.5f + px(10), pad_c.y - px(4));
            dl->AddRectFilled(a, b, IM_COL32(28, 16, 20, 230), px(8));
            dl->AddRect(a, b, edge, px(8), 0, 1.6f);
            dl->AddText(ImVec2(a.x + px(10), a.y + px(5)), IM_COL32(255, 236, 238, 255), bubble);
        }
    }

    if (stack_n) {
        const float btn_h = frame_h;
        const float cx = img_min.x + img_size.x * 0.5f;
        const float stack_draw = stack_n * btn_h + (stack_n - 1) * stack_gap;
        const float content_bottom = ImGui::GetWindowPos().y + ImGui::GetWindowSize().y - px(4);
        float y = after_dia.y;
        if (y + stack_draw > content_bottom) y = content_bottom - stack_draw;
        if (y < area.y) y = area.y;
        if (show_touch) {
            const int dup = dod3pad::touch_dup(g_family);
            char label[64];
            if (g_capture_touch) snprintf(label, sizeof label, "%s: ...", tr("Touchpad"));
            else if (dup < 0) snprintf(label, sizeof label, "%s: %s", tr("Touchpad"), tr("Empty"));
            else snprintf(label, sizeof label, "%s: %s", tr("Touchpad"), dod3pad::label(g_family, dup));
            const float tw = std::min(mid_w - px(12), std::max(px(200.0f), ImGui::CalcTextSize(label).x + px(28)));
            ImGui::SetCursorScreenPos(ImVec2(cx - tw * 0.5f, y));
            if (!g_edit) ImGui::BeginDisabled();
            if (ImGui::Button(label, ImVec2(tw, 0)) && g_edit) {
                g_capture_touch = 1;
                g_capture_ready = false;
            }
            if (g_edit) focus_ring();
            if (!g_edit) ImGui::EndDisabled();
            y += btn_h + stack_gap;
        }
        if (show_reset) {
            const char* reset = tr("Reset Controller");
            const float rw = std::min(mid_w - px(12), std::max(px(240.0f), ImGui::CalcTextSize(reset).x + px(28)));
            ImGui::SetCursorScreenPos(ImVec2(cx - rw * 0.5f, y));
            if (ImGui::Button(reset, ImVec2(rw, 0))) {
                save_map(g_family, {});
                save_touch(g_family, -1);
            }
            focus_ring();
        }
        ImGui::SetCursorScreenPos(ImVec2(after_dia.x, after_dia.y + stack_h));
        ImGui::Dummy(ImVec2(0, 0));
    }
    if (!inside) ImGui::EndDisabled();
    ImGui::PopFont();

    if ((g_capture >= 0 || g_capture_touch) && g_edit) {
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
    const bool left = (b & kLeft) || key_named("Left");
    const bool right = (b & kRight) || key_named("Right");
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
    const bool feed_nav = inside && g_capture < 0 && !g_confirm_hold && !modal &&
                          (g_nav != kNavGamepadActive || g_edit);
    const uint16_t nav_bits = (g_nav == kNavGamepadActive) ? pad_dpad() : b;
    io.AddKeyEvent(ImGuiKey_GamepadDpadUp, feed_nav && (nav_bits & kUp));
    io.AddKeyEvent(ImGuiKey_GamepadDpadDown, feed_nav && (nav_bits & kDown));
    io.AddKeyEvent(ImGuiKey_GamepadDpadLeft, feed_nav && (nav_bits & kLeft));
    io.AddKeyEvent(ImGuiKey_GamepadDpadRight, feed_nav && (nav_bits & kRight));
    io.AddKeyEvent(ImGuiKey_GamepadFaceDown, feed_nav && cross);
    io.AddKeyEvent(ImGuiKey_GamepadFaceRight, false);
    ImGui::SetNavCursorVisible(feed_nav);

    if (modal) {
        if ((left && !g_left_prev) || (right && !g_right_prev)) g_exit_choice = 1 - g_exit_choice;
        if (confirm) {
            if (g_apply_ask) leave_edit(g_exit_choice == 0);
            else if (g_exit_choice == 0) {
                g_exit_ask = false;
                g_nav = kNavTabs;
                g_focus_tab = -1;
            } else {
                g_exit_ask = false;
            }
        }
        if (circle_edge) {
            if (g_apply_ask) leave_edit(false);
            else g_exit_ask = false;
        }
    } else if (g_capture < 0) {
        if (g_nav == kNavTabs) {
            if (pressed & kR1) request_tab(g_tab + 1);
            else if (pressed & kL1) request_tab(g_tab - 1);
            if (confirm) enter_category();
            if (circle_edge) set_open(false);
        } else if (circle_edge) {
            if (circle_double()) {
                if (g_nav == kNavGamepadActive) {
                    if (g_edit) leave_edit(false);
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
    if (g_capture < 0 && g_nav == kNavTabs && q && !g_q_prev) request_tab(g_tab - 1);
    if (g_capture < 0 && g_nav == kNavTabs && e && !g_e_prev) request_tab(g_tab + 1);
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
    /* PushFont sizes below are already in pixels. FontScaleMain must stay 1
     * or those sizes are multiplied a second time. */
    ImGui::GetStyle().FontScaleMain = 1.0f;
    /* 720p stays 1:1. Taller windows grow gently so 1440p is not twice the type. */
    float s = H / 720.0f;
    if (s > 1.0f) s = 1.0f + (s - 1.0f) * 0.42f;
    if (s < 0.85f) s = 0.85f;
    auto px = [s](float v) { return v * s; };

    ImGui::SetNextWindowPos(ImVec2(0, 0), ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(W, H), ImGuiCond_Always);
    ImGui::PushFont(fonts.regular, px(15));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(px(36), px(22)));
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(px(12), px(8)));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(px(12), px(10)));
    ImGui::PushStyleVar(ImGuiStyleVar_TabRounding, px(11));
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, px(8));
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.035f, 0.035f, 0.05f, 0.94f));
    ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_Tab, ImVec4(1, 1, 1, 0.06f));
    ImGui::PushStyleColor(ImGuiCol_TabSelected, ImVec4(0.77f, 0.12f, 0.18f, 0.92f));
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
    char clock[16], bat[64];
    snprintf(clock, sizeof clock, "%02d:%02d:%02d", tmv.tm_hour, tmv.tm_min, tmv.tm_sec);
    battery_text(bat, sizeof bat);
    const int kind = cellPad_host_kind(0);

    ImGui::PushFont(fonts.display, px(28));
    ImGui::TextUnformatted(trc("overlay", "Home"));
    ImGui::PopFont();
    ImGui::SameLine();
    ImGui::PushFont(fonts.semibold, px(18));
    ImGui::SetCursorPosY(ImGui::GetCursorPosY() + px(8));
    ImGui::TextColored(ImVec4(0.95f, 0.93f, 0.90f, 1), "  %s", clock);
    ImGui::PopFont();
    ImGui::SameLine();
    ImGui::PushFont(fonts.regular, px(14));
    ImGui::SetCursorPosY(ImGui::GetCursorPosY() + px(4));
    ImGui::TextColored(ImVec4(0.72f, 0.70f, 0.74f, 1), "   %s  %s", family_name(kind), bat);
    const char* close_hint = overlay_close_hint();
    ImGui::SameLine(ImGui::GetWindowWidth() - px(36) - ImGui::CalcTextSize(close_hint).x);
    ImGui::TextColored(ImVec4(0.62f, 0.60f, 0.66f, 1), "%s", close_hint);
    ImGui::PopFont();

    ImGui::PushFont(fonts.semibold, px(15));
    const char* tabs[kTabs] = { tr("Status"), tr("Achievements"), tr("Cheats"), tr("Controller"), tr("Quick Actions") };
    const float footer = px(28);
    const ImVec2 tab_min = ImGui::GetCursorScreenPos();
    const float pill_w = px(34);
    const float pill_h = px(22);
    float tabs_x = tab_min.x;
    if (g_nav == kNavTabs) {
        ImDrawList* tdl = ImGui::GetWindowDrawList();
        const ImVec2 p0(tab_min.x, tab_min.y + px(4));
        tdl->AddRectFilled(p0, p0 + ImVec2(pill_w, pill_h), IM_COL32(255, 255, 255, 22), pill_h * 0.5f);
        tdl->AddRect(p0, p0 + ImVec2(pill_w, pill_h), IM_COL32(220, 220, 226, 180), pill_h * 0.5f, 0, 1.2f);
        const ImVec2 ts = ImGui::CalcTextSize("L1");
        tdl->AddText(p0 + ImVec2((pill_w - ts.x) * 0.5f, (pill_h - ts.y) * 0.5f), IM_COL32(236, 236, 240, 255), "L1");
        tabs_x += pill_w + px(8);
        ImGui::SetCursorScreenPos(ImVec2(tabs_x, tab_min.y));
    }
    float tabs_end = tabs_x;
    for (int i = 0; i < kTabs; i++)
        tabs_end += ImGui::CalcTextSize(tabs[i]).x + ImGui::GetStyle().FramePadding.x * 2.0f + px(4);
    if (ImGui::BeginTabBar("##hometabs")) {
        for (int i = 0; i < kTabs; i++) {
            ImGuiTabItemFlags fl = (g_tab_req == i) ? ImGuiTabItemFlags_SetSelected : 0;
            if (ImGui::BeginTabItem(tabs[i], nullptr, fl)) {
                if (g_tab != i) {
                    if (g_edit) leave_edit(false);
                    g_nav = kNavTabs;
                    g_focus_tab = -1;
                    g_circle_tap_us = 0;
                    g_exit_ask = false;
                    g_apply_ask = false;
                }
                g_tab = i;
                ImGui::PushFont(fonts.regular, px(15));
                const ImGuiWindowFlags body_flags = (i == kController)
                    ? ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse
                    : 0;
                ImGui::BeginChild("##tabbody", ImVec2(0, -footer), ImGuiChildFlags_None, body_flags);
                if (i == kStatus) {
                    if (g_focus_tab == kStatus) g_focus_tab = -1;
                    draw_status(fonts, s, api);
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
                if (g_nav == kNavTabs && !g_exit_ask && ImGui::IsMouseClicked(0) && ImGui::IsWindowHovered()) enter_category();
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
            if (g_edit) leave_edit(false);
            g_nav = kNavTabs;
            g_focus_tab = -1;
            g_circle_tap_us = 0;
        }
    }
    if (g_nav == kNavTabs) {
        ImDrawList* tdl = ImGui::GetWindowDrawList();
        const ImVec2 p0(tabs_end + px(8), tab_min.y + px(4));
        tdl->AddRectFilled(p0, p0 + ImVec2(pill_w, pill_h), IM_COL32(255, 255, 255, 22), pill_h * 0.5f);
        tdl->AddRect(p0, p0 + ImVec2(pill_w, pill_h), IM_COL32(220, 220, 226, 180), pill_h * 0.5f, 0, 1.2f);
        const ImVec2 ts = ImGui::CalcTextSize("R1");
        tdl->AddText(p0 + ImVec2((pill_w - ts.x) * 0.5f, (pill_h - ts.y) * 0.5f), IM_COL32(236, 236, 240, 255), "R1");
    }
    g_tab_req = -1;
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
        const ImVec2 box(px(420), px(168));
        ImGui::SetNextWindowPos(ImVec2((W - box.x) * 0.5f, (H - box.y) * 0.5f), ImGuiCond_Always);
        ImGui::SetNextWindowSize(box, ImGuiCond_Always);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, px(12));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, px(1.5f));
        ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.07f, 0.07f, 0.09f, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0.87f, 0.19f, 0.24f, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.96f, 0.95f, 0.94f, 1.0f));
        ImGui::Begin("##exitpad", nullptr,
                     ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
                         ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoScrollbar);
        ImGui::PushFont(fonts.semibold, px(18));
        const char* ask = g_apply_ask ? tr("Apply changes?") : tr("Exit Gamepad category?");
        ImGui::SetCursorPosX((box.x - ImGui::CalcTextSize(ask).x) * 0.5f);
        ImGui::TextUnformatted(ask);
        ImGui::PopFont();
        ImGui::Dummy(ImVec2(0, px(18)));
        const float bw = px(140);
        ImGui::SetCursorPosX((box.x - bw * 2.0f - px(16)) * 0.5f);
        ImGui::PushFont(fonts.semibold, px(16));
        if (g_exit_choice == 0) ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.55f, 0.12f, 0.16f, 0.95f));
        if (g_exit_choice == 0) ImGui::SetKeyboardFocusHere();
        if (ImGui::Button(tr("Yes"), ImVec2(bw, px(40)))) {
            if (g_apply_ask) leave_edit(true);
            else {
                g_exit_ask = false;
                g_nav = kNavTabs;
                g_focus_tab = -1;
            }
        }
        focus_ring();
        if (g_exit_choice == 0) ImGui::PopStyleColor();
        ImGui::SameLine();
        if (g_exit_choice == 1) ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.55f, 0.12f, 0.16f, 0.95f));
        if (g_exit_choice == 1) ImGui::SetKeyboardFocusHere();
        if (ImGui::Button(tr("No"), ImVec2(bw, px(40)))) {
            if (g_apply_ask) leave_edit(false);
            else g_exit_ask = false;
        }
        focus_ring();
        if (g_exit_choice == 1) ImGui::PopStyleColor();
        ImGui::PopFont();
        ImGui::End();
        ImGui::PopStyleColor(3);
        ImGui::PopStyleVar(2);
    }
    ImGui::PopStyleColor(10);
    ImGui::PopStyleVar(7);
    ImGui::PopFont();
}

#endif

#ifndef DOD3_HOME_OVERLAY
bool dod3_home_overlay_open() { return false; }
float dod3_home_overlay_list_scroll() { return 0.0f; }
#endif

