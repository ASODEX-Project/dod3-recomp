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
#elif defined(__APPLE__)
#include "rsx_metal_backend.h"
#else
extern "C" int rsx_vulkan_engine_cursor(float* x, float* y, unsigned* buttons);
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
bool g_home_prev = false;
bool g_esc_prev = false;
bool g_circle_prev = false;
uint64_t g_toggle_lock_us = 0;
int g_tab = kStatus;
int g_tab_req = -1;          /* one frame: BeginTabItem selects this tab, then it is cleared */
int g_focus_tab = -1;        /* put focus on that tab's first control */
float g_list_scroll = 0;     /* pixels to move the open list this frame */
bool g_q_prev = false, g_e_prev = false;
bool g_left_prev = false, g_right_prev = false, g_up_prev = false, g_down_prev = false;
bool g_cross_prev = false, g_enter_prev = false, g_space_prev = false;
NavLevel g_nav = kNavTabs;
int g_pad_section = 0;       /* 0 diagram and chips, 1 bindings and reset */
bool g_scroll_section = false;
uint64_t g_circle_tap_us = 0;
bool g_confirm_hold = false;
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
    g_focus_tab = -1;
    g_scroll_section = false;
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

void request_tab(int tab)
{
    g_tab = (tab + kTabs) % kTabs;
    g_tab_req = g_tab;
    g_nav = kNavTabs;
    g_focus_tab = -1;
    g_circle_tap_us = 0;
}

void enter_category()
{
    g_circle_tap_us = 0;
    g_confirm_hold = true;
    if (g_tab == kController) {
        g_nav = kNavGamepadSection;
        g_scroll_section = true;
    } else {
        g_nav = kNavCategory;
        g_focus_tab = g_tab;
    }
}

void enter_gamepad_section()
{
    g_nav = kNavGamepadActive;
    g_focus_tab = kController;
    g_circle_tap_us = 0;
    g_confirm_hold = true;
    g_scroll_section = true;
}

const char* nav_footer()
{
    if (g_circle_tap_us && dod3_now_us() - g_circle_tap_us < 550000) {
        if (g_nav == kNavGamepadActive) return tr("Press Circle again to return to the sections");
        return tr("Press Circle again to return to the tabs");
    }
    if (g_nav == kNavTabs) return tr("L1 / R1: tabs | X: enter | O: close");
    if (g_nav == kNavGamepadSection) return tr("Up / Down: section | X: enter | O: tabs");
    if (g_nav == kNavGamepadActive) return tr("X: remap | O x2: sections");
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
    if (focused) ImGui::SetScrollHereY(0.35f);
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
    ImGui::Text("%s  %s", tr("Battery"), battery_text(bat, sizeof bat));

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
    ImGui::PopFont();
}

void draw_cheats(const Fonts& fonts, float s)
{
    auto px = [s](float v) { return v * s; };
    ImGui::PushFont(fonts.regular, px(13.5f));
    ImGui::TextWrapped("%s", tr("These apply immediately and are saved to dod3.ini. Turning any cheat on marks this session Casual."));
    ImGui::Spacing();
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
    ImGui::PopFont();
}

struct Pt { float x, y; };

/* Normalised (u, v) on each sprite, measured from the wireframe PNGs.
 * Order matches dod3pad buttons: Select, L3, R3, Start, Up, Right, Down, Left,
 * L2, R2, L1, R1, North, East, South, West. */
const Pt kAnchor[6][16] = {
    {},
    {   /* Xbox */
        { 0.332f, 0.469f }, { 0.237f, 0.301f }, { 0.631f, 0.524f }, { 0.410f, 0.474f },
        { 0.367f, 0.471f }, { 0.413f, 0.532f }, { 0.367f, 0.594f }, { 0.320f, 0.532f },
        { 0.264f, 0.054f }, { 0.735f, 0.054f }, { 0.221f, 0.110f }, { 0.775f, 0.117f },
        { 0.759f, 0.203f }, { 0.830f, 0.306f }, { 0.759f, 0.404f }, { 0.691f, 0.306f },
    },
    {   /* PS3 */
        { 0.392f, 0.345f }, { 0.354f, 0.553f }, { 0.646f, 0.553f }, { 0.607f, 0.344f },
        { 0.210f, 0.258f }, { 0.285f, 0.365f }, { 0.226f, 0.451f }, { 0.148f, 0.345f },
        { 0.218f, 0.045f }, { 0.782f, 0.045f }, { 0.238f, 0.145f }, { 0.762f, 0.143f },
        { 0.785f, 0.231f }, { 0.860f, 0.346f }, { 0.785f, 0.455f }, { 0.710f, 0.346f },
    },
    {   /* PS4 */
        { 0.317f, 0.151f }, { 0.343f, 0.512f }, { 0.657f, 0.512f }, { 0.684f, 0.152f },
        { 0.200f, 0.221f }, { 0.264f, 0.300f }, { 0.206f, 0.372f }, { 0.143f, 0.293f },
        { 0.210f, 0.043f }, { 0.789f, 0.043f }, { 0.196f, 0.120f }, { 0.801f, 0.123f },
        { 0.804f, 0.187f }, { 0.871f, 0.297f }, { 0.804f, 0.407f }, { 0.733f, 0.297f },
    },
    {   /* PS5 */
        { 0.300f, 0.179f }, { 0.343f, 0.487f }, { 0.657f, 0.487f }, { 0.710f, 0.184f },
        { 0.196f, 0.230f }, { 0.239f, 0.290f }, { 0.199f, 0.345f }, { 0.157f, 0.286f },
        { 0.218f, 0.043f }, { 0.781f, 0.043f }, { 0.222f, 0.121f }, { 0.780f, 0.122f },
        { 0.807f, 0.180f }, { 0.875f, 0.281f }, { 0.804f, 0.392f }, { 0.736f, 0.286f },
    },
    {   /* Switch */
        { 0.375f, 0.202f }, { 0.226f, 0.306f }, { 0.635f, 0.500f }, { 0.624f, 0.202f },
        { 0.333f, 0.446f }, { 0.391f, 0.508f }, { 0.350f, 0.559f }, { 0.296f, 0.490f },
        { 0.257f, 0.050f }, { 0.742f, 0.050f }, { 0.193f, 0.107f }, { 0.803f, 0.112f },
        { 0.766f, 0.206f }, { 0.838f, 0.306f }, { 0.766f, 0.406f }, { 0.695f, 0.306f },
    },
};

/* Stick socket radius, as a fraction of the sprite width. */
const float kStickR[6] = { 0, 0.035f, 0.039f, 0.034f, 0.034f, 0.038f };

Pt ctrl_anchor(int family, int id)
{
    if (family < 1 || family > 5 || id < 0 || id > 15) return { 0.5f, 0.5f };
    return kAnchor[family][id];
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

void draw_glow(ImDrawList* dl, ImVec2 c, float r, int id, float amount)
{
    if (amount <= 0.02f) return;
    const int a = (int)(40 + 150 * amount);
    const ImU32 fill = IM_COL32(222, 48, 62, a);
    const ImU32 ring = IM_COL32(255, 220, 224, (int)(80 + 160 * amount));
    if (id == 8 || id == 9 || id == 10 || id == 11) {
        dl->AddRectFilled(c - ImVec2(r * 1.7f, r * 0.55f), c + ImVec2(r * 1.7f, r * 0.55f), fill, r * 0.4f);
        dl->AddRect(c - ImVec2(r * 1.7f, r * 0.55f), c + ImVec2(r * 1.7f, r * 0.55f), ring, r * 0.4f, 0, 1.6f);
        return;
    }
    if (id == 0 || id == 3) {
        dl->AddRectFilled(c - ImVec2(r * 0.85f, r * 0.42f), c + ImVec2(r * 0.85f, r * 0.42f), fill, r * 0.3f);
        dl->AddRect(c - ImVec2(r * 0.85f, r * 0.42f), c + ImVec2(r * 0.85f, r * 0.42f), ring, r * 0.3f, 0, 1.5f);
        return;
    }
    dl->AddCircleFilled(c, r, fill, 28);
    dl->AddCircle(c, r, ring, 28, 1.6f);
}

void draw_stick(ImDrawList* dl, ImVec2 c, float socket, float x, float y, bool click)
{
    const float len = std::sqrt(x * x + y * y);
    if (len > 1.0f) {
        x /= len;
        y /= len;
    }
    const float travel = socket * 0.42f;
    const ImVec2 cap = c + ImVec2(x * travel, y * travel);
    const float cr = socket * 0.46f;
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
    ImGui::Text("%s: %s    %s", tr("Gamepad"), family_name(g_family),
                chosen ? tr("Chosen in settings") : tr("Auto-detected"));
    ImGui::Spacing();
    ImGui::TextWrapped("%s", g_capture >= 0 ? tr("Press a controller button. Esc cancels.")
                                            : tr("Select a game button, then press its replacement. The two bindings swap."));
    const ImVec2 diagram0 = ImGui::GetCursorScreenPos();

    const LivePad live = live_pad();
    dod3pad::Map map = dod3pad::live(g_family);
    const float avail = ImGui::GetContentRegionAvail().x;
    const float col_w = std::min(px(230.0f), avail * 0.24f);
    const float mid_w = std::max(px(280.0f), avail - col_w * 2.0f);
    const float dia_h = std::min(px(380.0f), mid_w * 0.78f);
    const ImVec2 area = ImGui::GetCursorScreenPos();
    ImGui::Dummy(ImVec2(avail, dia_h));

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
    const ImVec2 pad_o(area.x + col_w + (mid_w - dw) * 0.5f, area.y + (dia_h - dh) * 0.5f);
    const ImVec2 pad_sz(dw, dh);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    if (tex)
        dl->AddImage(tex->GetTexRef(), pad_o, pad_o + pad_sz, ImVec2(0, 0), ImVec2(1, 1), IM_COL32(236, 236, 240, 255));

    static const int kLeft[] = { 8, 10, 4, 6, 7, 5, 1, 0 };
    static const int kRight[] = { 9, 11, 12, 13, 14, 15, 2, 3 };
    bool hot[16] = {};
    auto chips = [&](const int* ids, int n, float x, bool right) {
        const float gap = 6.0f;
        const float h = (dia_h - px(gap) * (n - 1)) / n;
        for (int i = 0; i < n; i++) {
            const int id = ids[i];
            const ImVec2 pos(x, area.y + i * (h + px(gap)));
            char label[64];
            if (g_capture == id) snprintf(label, sizeof label, "%s: ...", dod3pad::buttons[id]);
            else
                snprintf(label, sizeof label, "%s: %s", dod3pad::buttons[id],
                         dod3pad::label(g_family, map.physical[id]));
            const ImVec2 saved = ImGui::GetCursorScreenPos();
            ImGui::SetCursorScreenPos(pos);
            ImGui::PushID(100 + id);
            const bool remapped = map.physical[id] != id;
            const bool lit = remapped || g_capture == id || live.down[id];
            if (lit) ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.95f, 0.35f, 0.40f, 1));
            if (live.down[id]) ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.55f, 0.12f, 0.16f, 0.85f));
            if (g_nav == kNavGamepadActive && g_pad_section == 0 && i == 0 && id == kLeft[0]) take_focus(kController);
            if (ImGui::Button(label, ImVec2(col_w - px(8), h))) {
                g_pad_section = 0;
                enter_gamepad_section();
                g_capture = id;
                g_capture_ready = false;
            }
            if (ImGui::IsItemClicked()) {
                g_pad_section = 0;
                g_nav = kNavGamepadActive;
            }
            if (live.down[id]) ImGui::PopStyleColor();
            if (lit) ImGui::PopStyleColor();
            focus_ring();
            const bool nav_hot = g_nav == kNavGamepadActive && (ImGui::IsItemHovered() || ImGui::IsItemFocused());
            hot[id] = nav_hot || g_capture == id || live.down[id];
            ImGui::PopID();
            ImGui::SetCursorScreenPos(saved);
        }
    };
    chips(kLeft, 8, area.x, false);
    chips(kRight, 8, area.x + col_w + mid_w + px(8), true);

    const float face_r = pad_sz.x * 0.028f;
    for (int id = 0; id < 16; id++) {
        if (id == 1 || id == 2) continue;
        const Pt a = ctrl_anchor(g_family, id);
        const ImVec2 at = pad_o + ImVec2(a.x * pad_sz.x, a.y * pad_sz.y);
        float amount = hot[id] ? 1.0f : 0.0f;
        if (id == 8) amount = std::max(amount, live.trig[0]);
        if (id == 9) amount = std::max(amount, live.trig[1]);
        const float r = (id >= 12) ? face_r * 1.15f : face_r;
        draw_glow(dl, at, r, id, amount);
        if (id >= 12)
            draw_face_mark(dl, at, face_r * 1.05f, g_family, id, hot[id] ? kCrimson : IM_COL32(236, 236, 240, 240));
    }
    const float socket = pad_sz.x * kStickR[g_family];
    for (int id = 1; id <= 2; id++) {
        const Pt a = ctrl_anchor(g_family, id);
        const ImVec2 at = pad_o + ImVec2(a.x * pad_sz.x, a.y * pad_sz.y);
        if (hot[id] && !live.down[id]) draw_glow(dl, at, socket * 0.7f, id, 0.7f);
        draw_stick(dl, at, socket, id == 1 ? live.lx : live.rx, id == 1 ? live.ly : live.ry, live.down[id]);
    }
    const ImVec2 diagram1(area.x + avail, ImGui::GetCursorScreenPos().y);
    if (g_nav == kNavGamepadSection && g_pad_section == 0)
        dl->AddRect(diagram0 - ImVec2(px(6), px(4)), diagram1 + ImVec2(px(6), px(6)), kCrimson, px(8), 0, px(2.2f));
    if (g_scroll_section && g_pad_section == 0) ImGui::SetScrollHereY(0.0f);

    ImGui::Spacing();
    const ImVec2 bind0 = ImGui::GetCursorScreenPos();
    ImGui::TextUnformatted(tr("Bindings"));
    for (int i = 0; i < 16; i++) {
        ImGui::PushID(200 + i);
        char label[64];
        snprintf(label, sizeof label, "%s: %s", dod3pad::buttons[i], dod3pad::label(g_family, map.physical[i]));
        if (live.down[i]) ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.55f, 0.12f, 0.16f, 0.85f));
        if (g_nav == kNavGamepadActive && g_pad_section == 1 && i == 0) take_focus(kController);
        if (ImGui::Button(label, ImVec2(px(280), 0))) {
            g_pad_section = 1;
            enter_gamepad_section();
            g_capture = i;
            g_capture_ready = false;
        }
        if (ImGui::IsItemClicked()) {
            g_pad_section = 1;
            g_nav = kNavGamepadActive;
        }
        if (live.down[i]) ImGui::PopStyleColor();
        focus_ring();
        if ((i % 2) == 0) ImGui::SameLine();
        ImGui::PopID();
    }
    ImGui::NewLine();
    if (ImGui::Button(tr("Reset Controller"))) save_map(g_family, {});
    if (ImGui::IsItemClicked()) {
        g_pad_section = 1;
        g_nav = kNavGamepadActive;
    }
    focus_ring();
    const ImVec2 bind1(area.x + avail, ImGui::GetCursorScreenPos().y);
    if (g_nav == kNavGamepadSection && g_pad_section == 1)
        dl->AddRect(bind0 - ImVec2(px(6), px(4)), bind1 + ImVec2(px(6), px(6)), kCrimson, px(8), 0, px(2.2f));
    if (g_scroll_section && g_pad_section == 1) ImGui::SetScrollHereY(0.35f);
    g_scroll_section = false;
    ImGui::PopFont();

    if (g_capture >= 0) {
        if (key_named("Esc")) {
            g_capture = -1;
            return;
        }
        const int src = pad_source_pressed();
        if (src < 0) g_capture_ready = true;
        else if (g_capture_ready) {
            map.bind(g_capture, src);
            save_map(g_family, map);
            g_capture = -1;
        }
    }
}

void draw_actions(const Fonts& fonts, float s)
{
    auto px = [s](float v) { return v * s; };
    ImGui::PushFont(fonts.semibold, px(15));
    take_focus(kActions);
    if (ImGui::Button(tr("Resume / Close Overlay"), ImVec2(-1, px(40)))) set_open(false);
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
        if (ImGui::Button(label, ImVec2(-1, px(36)))) {
            if (dod3_photomode_active()) dod3_photomode_request(false);
            else if (dod3_photomode_available() || dod3_overlay_live()) dod3_photomode_start_from_menu();
            set_open(false);
        }
        focus_ring();
    }
    if (dod3_freecam_enabled()) {
        const char* label = dod3_freecam_active() && !dod3_photomode_active() ? tr("Leave Freecam") : tr("Toggle Freecam");
        if (ImGui::Button(label, ImVec2(-1, px(36)))) {
            dod3_freecam_request_toggle();
            set_open(false);
        }
        focus_ring();
    }
    ImGui::Spacing();
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.55f, 0.12f, 0.16f, 0.9f));
    if (ImGui::Button(tr("Quit Game"), ImVec2(-1, px(40)))) dod3_quit();
    focus_ring();
    ImGui::PopStyleColor();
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
    const bool home = key_named("Home");
    const bool focused = dod3_kbm_window_focused();
    if (focused) {
        if (guide && !g_guide_prev) toggle();
        if (home && !g_home_prev) toggle();
    }
    g_guide_prev = guide;
    g_home_prev = home;

    if (!g_open.load()) {
        g_esc_prev = key_named("Esc");
        g_circle_prev = (pad_bits() & kCircle) != 0;
        return;
    }
    const bool esc = key_named("Esc");
    if (g_capture < 0 && esc && !g_esc_prev) set_open(false);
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
    const bool up = (b & kUp) || key_named("Up");
    const bool down = (b & kDown) || key_named("Down");
    const bool cross = (b & kCross) != 0;
    const bool circle = (b & kCircle) != 0;
    const bool enter = key_named("Enter");
    const bool space = key_named("Space");
    const bool confirm = (cross && !g_cross_prev) || (enter && !g_enter_prev) || (space && !g_space_prev);
    const bool circle_edge = circle && !g_circle_prev;
    g_circle_prev = circle;

    if (!cross && !enter && !space) g_confirm_hold = false;
    const bool inside = g_nav == kNavCategory || g_nav == kNavGamepadActive;
    const bool feed_nav = inside && g_capture < 0 && !g_confirm_hold;
    io.AddKeyEvent(ImGuiKey_GamepadDpadUp, feed_nav && (b & kUp));
    io.AddKeyEvent(ImGuiKey_GamepadDpadDown, feed_nav && (b & kDown));
    io.AddKeyEvent(ImGuiKey_GamepadDpadLeft, feed_nav && (b & kLeft));
    io.AddKeyEvent(ImGuiKey_GamepadDpadRight, feed_nav && (b & kRight));
    io.AddKeyEvent(ImGuiKey_GamepadFaceDown, feed_nav && cross);
    io.AddKeyEvent(ImGuiKey_GamepadFaceRight, false);
    ImGui::SetNavCursorVisible(feed_nav);

    if (g_capture < 0) {
        if (g_nav == kNavTabs) {
            if (pressed & kR1) request_tab(g_tab + 1);
            else if (pressed & kL1) request_tab(g_tab - 1);
            if (right && !g_right_prev) request_tab(g_tab + 1);
            if (left && !g_left_prev) request_tab(g_tab - 1);
            if (confirm) enter_category();
            if (circle_edge) set_open(false);
        } else if (g_nav == kNavGamepadSection) {
            if (down && !g_down_prev && g_pad_section == 0) {
                g_pad_section = 1;
                g_scroll_section = true;
            }
            if (up && !g_up_prev && g_pad_section == 1) {
                g_pad_section = 0;
                g_scroll_section = true;
            }
            if (confirm) enter_gamepad_section();
            if (circle_edge) {
                g_nav = kNavTabs;
                g_circle_tap_us = 0;
            }
        } else if (circle_edge) {
            if (circle_double()) {
                if (g_nav == kNavGamepadActive) {
                    g_nav = kNavGamepadSection;
                    g_focus_tab = -1;
                    g_scroll_section = true;
                } else {
                    g_nav = kNavTabs;
                }
            }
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
    g_up_prev = up;
    g_down_prev = down;
    g_cross_prev = cross;
    g_enter_prev = enter;
    g_space_prev = space;

    g_list_scroll = 0;
    if (SDL_Gamepad* gp = pad0()) {
        const int ry = SDL_GetGamepadAxis(gp, SDL_GAMEPAD_AXIS_RIGHTY);
        if (ry > 7000 || ry < -7000) g_list_scroll += (ry / 32767.0f) * 22.0f;
    }
    if (key_named("PageDown")) g_list_scroll += 96.0f;
    if (key_named("PageUp")) g_list_scroll -= 96.0f;

    io.AddKeyEvent(ImGuiKey_UpArrow, feed_nav && key_named("Up"));
    io.AddKeyEvent(ImGuiKey_DownArrow, feed_nav && key_named("Down"));
    io.AddKeyEvent(ImGuiKey_LeftArrow, feed_nav && key_named("Left"));
    io.AddKeyEvent(ImGuiKey_RightArrow, feed_nav && key_named("Right"));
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
    const float s = H / 720.0f;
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
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.035f, 0.035f, 0.05f, 0.94f));
    ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_Tab, ImVec4(1, 1, 1, 0.06f));
    ImGui::PushStyleColor(ImGuiCol_TabSelected, ImVec4(0.77f, 0.12f, 0.18f, 0.92f));
    ImGui::PushStyleColor(ImGuiCol_Header, ImVec4(0.77f, 0.12f, 0.18f, 0.45f));
    ImGui::PushStyleColor(ImGuiCol_CheckMark, ImVec4(0.92f, 0.26f, 0.31f, 1));
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(1, 1, 1, 0.09f));
    ImGui::PushStyleColor(ImGuiCol_FrameBg, ImVec4(1, 1, 1, 0.08f));
    ImGui::PushStyleColor(ImGuiCol_NavCursor, ImVec4(0.93f, 0.22f, 0.28f, 1.0f));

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
    ImGui::SameLine(ImGui::GetWindowWidth() - px(36) - ImGui::CalcTextSize(tr("PS / Home / Esc: close")).x);
    ImGui::TextColored(ImVec4(0.62f, 0.60f, 0.66f, 1), "%s", tr("PS / Home / Esc: close"));
    ImGui::PopFont();

    ImGui::PushFont(fonts.semibold, px(15));
    const char* tabs[kTabs] = { tr("Status"), tr("Achievements"), tr("Cheats"), tr("Controller"), tr("Quick Actions") };
    const float footer = px(28);
    const ImVec2 tab_min = ImGui::GetCursorScreenPos();
    if (ImGui::BeginTabBar("##hometabs")) {
        for (int i = 0; i < kTabs; i++) {
            ImGuiTabItemFlags fl = (g_tab_req == i) ? ImGuiTabItemFlags_SetSelected : 0;
            if (ImGui::BeginTabItem(tabs[i], nullptr, fl)) {
                if (g_tab != i) {
                    g_nav = kNavTabs;
                    g_focus_tab = -1;
                    g_circle_tap_us = 0;
                }
                g_tab = i;
                ImGui::PushFont(fonts.regular, px(15));
                ImGui::BeginChild("##tabbody", ImVec2(0, -footer), ImGuiChildFlags_None);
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
                    g_kit.begin_frame();
                    const ImVec2 body = ImGui::GetCursorScreenPos();
                    const ImVec2 size = ImGui::GetContentRegionAvail();
                    g_trophies.draw(g_kit, body, size, g_focus_tab == kAchievements);
                    if (g_focus_tab == kAchievements) g_focus_tab = -1;
                } else if (i == kCheats) draw_cheats(fonts, s);
                else if (i == kController) draw_controller(fonts, s);
                else draw_actions(fonts, s);
                if (g_nav == kNavTabs && ImGui::IsMouseClicked(0) && ImGui::IsWindowHovered()) enter_category();
                if (i != kAchievements && g_list_scroll != 0.0f && ImGui::GetScrollMaxY() > 0)
                    ImGui::SetScrollY(std::clamp(ImGui::GetScrollY() + g_list_scroll, 0.0f, ImGui::GetScrollMaxY()));
                ImGui::EndChild();
                ImGui::PushFont(fonts.regular, px(13));
                ImGui::TextColored(ImVec4(0.62f, 0.60f, 0.66f, 1), "%s", nav_footer());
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
            g_nav = kNavTabs;
            g_focus_tab = -1;
            g_circle_tap_us = 0;
        }
    }
    if (g_nav == kNavTabs) {
        ImGui::GetWindowDrawList()->AddRect(tab_min - ImVec2(px(6), px(4)),
                                            ImVec2(tab_max.x, tab_min.y + px(36)), kCrimson, px(11), 0, px(2));
    }
    g_tab_req = -1;
    ImGui::PopFont();
    ImGui::End();
    ImGui::PopStyleColor(9);
    ImGui::PopStyleVar(6);
    ImGui::PopFont();
}

#endif

#ifndef DOD3_HOME_OVERLAY
bool dod3_home_overlay_open() { return false; }
float dod3_home_overlay_list_scroll() { return 0.0f; }
#endif

