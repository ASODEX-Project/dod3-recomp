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

std::atomic<bool> g_open{ false };
bool g_guide_prev = false;
bool g_home_prev = false;
bool g_esc_prev = false;
bool g_circle_prev = false;
uint64_t g_toggle_lock_us = 0;
int g_tab = kStatus;
int g_tab_req = -1;          /* one frame: BeginTabItem selects this tab, then it is cleared */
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
        if (ImGui::Checkbox(tr(kCheatLabels[i]), &on)) apply_cheat(i, on);
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.68f, 0.66f, 0.72f, 1));
        ImGui::TextWrapped("%s", tr(kCheatDescs[i]));
        ImGui::PopStyleColor();
        ImGui::Spacing();
        ImGui::PopID();
    }
    ImGui::PopFont();
}

void draw_controller(const Fonts& fonts, float s)
{
    auto px = [s](float v) { return v * s; };
    ImGui::PushFont(fonts.regular, px(13.5f));
    const int live = cellPad_host_kind(0);
    ImGui::Text("%s  %s", tr("Active controller"), family_name(live));
    ImGui::Spacing();
    for (int i = 1; i <= 5; i++) {
        if (i > 1) ImGui::SameLine();
        if (ImGui::RadioButton(dod3pad::names[i], g_family == i)) {
            g_family = i;
            g_capture = -1;
        }
    }
    ImGui::Spacing();
    ImGui::TextWrapped("%s", g_capture >= 0 ? tr("Press a controller button. Esc or Circle cancels.")
                                            : tr("Select a game button, then press its replacement. The two bindings swap."));
    dod3pad::Map map = dod3pad::live(g_family);
    if (ImGui::BeginTable("##remap", 2, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp)) {
        ImGui::TableSetupColumn(tr("Game button"));
        ImGui::TableSetupColumn(tr("Controller button"));
        ImGui::TableHeadersRow();
        for (int i = 0; i < 16; i++) {
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            ImGui::PushID(i);
            const bool sel = g_capture == i;
            if (ImGui::Selectable(dod3pad::label(g_family, i), sel, ImGuiSelectableFlags_SpanAllColumns)) {
                g_capture = i;
                g_capture_ready = false;
            }
            ImGui::TableSetColumnIndex(1);
            ImGui::TextUnformatted(dod3pad::label(g_family, map.physical[i]));
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
    if (ImGui::Button(tr("Reset Controller"))) save_map(g_family, {});
    ImGui::PopFont();

    if (g_capture >= 0) {
        if (key_named("Esc") || (pad_bits() & kCircle)) {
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
    if (ImGui::Button(tr("Resume / Close Overlay"), ImVec2(-1, px(40)))) set_open(false);
    ImGui::Spacing();
    ImGui::TextUnformatted(tr("Performance Overlay"));
    const int mode = dod3_overlay_perf_mode();
    if (ImGui::RadioButton(tr("Off"), mode == 0)) {
        dod3_overlay_performance(nullptr);
        persist_ini("DOD3_PERF_OVERLAY", nullptr);
        dod3_setenv("DOD3_PERF_OVERLAY", "0", 1);
    }
    ImGui::SameLine();
    if (ImGui::RadioButton(tr("FPS"), mode == 1)) {
        dod3_overlay_performance("fps");
        persist_ini("DOD3_PERF_OVERLAY", "fps");
        dod3_setenv("DOD3_PERF_OVERLAY", "fps", 1);
    }
    ImGui::SameLine();
    if (ImGui::RadioButton(trc("perf", "Full"), mode == 2)) {
        dod3_overlay_performance("full");
        persist_ini("DOD3_PERF_OVERLAY", "full");
        dod3_setenv("DOD3_PERF_OVERLAY", "full", 1);
    }
    ImGui::Spacing();
    if (dod3_photomode_enabled()) {
        const char* label = dod3_photomode_active() ? tr("Close Photo Mode") : tr("Open Photo Mode");
        if (ImGui::Button(label, ImVec2(-1, px(36)))) {
            if (dod3_photomode_active()) dod3_photomode_request(false);
            else if (dod3_photomode_available() || dod3_overlay_live()) dod3_photomode_start_from_menu();
            set_open(false);
        }
    }
    if (dod3_freecam_enabled()) {
        const char* label = dod3_freecam_active() && !dod3_photomode_active() ? tr("Leave Freecam") : tr("Toggle Freecam");
        if (ImGui::Button(label, ImVec2(-1, px(36)))) {
            dod3_freecam_request_toggle();
            set_open(false);
        }
    }
    ImGui::Spacing();
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.55f, 0.12f, 0.16f, 0.9f));
    if (ImGui::Button(tr("Quit Game"), ImVec2(-1, px(40)))) dod3_quit();
    ImGui::PopStyleColor();
    ImGui::PopFont();
}

}  // namespace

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
    const bool circle = (pad_bits() & kCircle) != 0;
    if (g_capture < 0) {
        if ((esc && !g_esc_prev) || (circle && !g_circle_prev)) set_open(false);
    }
    g_esc_prev = esc;
    g_circle_prev = circle;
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
    io.BackendFlags |= ImGuiBackendFlags_HasGamepad;

    const uint16_t b = pad_bits();
    const uint16_t changed = b ^ g_pad_prev, pressed = b & ~g_pad_prev;
    g_pad_prev = b;
    io.AddKeyEvent(ImGuiKey_GamepadDpadUp, (b & kUp) != 0);
    io.AddKeyEvent(ImGuiKey_GamepadDpadDown, (b & kDown) != 0);
    io.AddKeyEvent(ImGuiKey_GamepadDpadLeft, (b & kLeft) != 0);
    io.AddKeyEvent(ImGuiKey_GamepadDpadRight, (b & kRight) != 0);
    io.AddKeyEvent(ImGuiKey_GamepadFaceDown, (b & kCross) != 0);
    io.AddKeyEvent(ImGuiKey_GamepadFaceRight, (b & kCircle) != 0);
    /* L1 / R1 are the tab bumpers, not ImGui navigation. A remap capture keeps them. */
    if (g_capture < 0 && (pressed & (kL1 | kR1))) {
        g_tab = (g_tab + ((pressed & kR1) ? 1 : kTabs - 1)) % kTabs;
        g_tab_req = g_tab;
    }

    feed_key(io, ImGuiKey_UpArrow, "Up");
    feed_key(io, ImGuiKey_DownArrow, "Down");
    feed_key(io, ImGuiKey_LeftArrow, "Left");
    feed_key(io, ImGuiKey_RightArrow, "Right");
    feed_key(io, ImGuiKey_Enter, "Enter");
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
    io.MouseDrawCursor = g_draw_cursor;
    g_prev_interactive = true;
}

void dod3_home_overlay_idle(ImGuiIO& io)
{
    if (!g_prev_interactive) return;
    io.ConfigFlags |= ImGuiConfigFlags_NoMouse | ImGuiConfigFlags_NoKeyboard;
    io.ConfigFlags &= ~(ImGuiConfigFlags_NavEnableGamepad | ImGuiConfigFlags_NavEnableKeyboard);
    io.MouseDrawCursor = false;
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
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.035f, 0.035f, 0.05f, 0.94f));
    ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_Tab, ImVec4(1, 1, 1, 0.06f));
    ImGui::PushStyleColor(ImGuiCol_TabSelected, ImVec4(0.77f, 0.12f, 0.18f, 0.92f));
    ImGui::PushStyleColor(ImGuiCol_Header, ImVec4(0.77f, 0.12f, 0.18f, 0.45f));
    ImGui::PushStyleColor(ImGuiCol_CheckMark, ImVec4(0.92f, 0.26f, 0.31f, 1));
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(1, 1, 1, 0.09f));
    ImGui::PushStyleColor(ImGuiCol_FrameBg, ImVec4(1, 1, 1, 0.08f));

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
    ImGui::SameLine(ImGui::GetWindowWidth() - px(36) - ImGui::CalcTextSize(tr("PS / Home / Circle: close")).x);
    ImGui::TextColored(ImVec4(0.62f, 0.60f, 0.66f, 1), "%s", tr("PS / Home / Circle: close"));
    ImGui::PopFont();

    ImGui::PushFont(fonts.semibold, px(15));
    const char* tabs[kTabs] = { tr("Status"), tr("Achievements"), tr("Cheats"), tr("Controller"), tr("Quick Actions") };
    const float footer = px(28);
    if (ImGui::BeginTabBar("##hometabs")) {
        for (int i = 0; i < kTabs; i++) {
            ImGuiTabItemFlags fl = (g_tab_req == i) ? ImGuiTabItemFlags_SetSelected : 0;
            if (ImGui::BeginTabItem(tabs[i], nullptr, fl)) {
                g_tab = i;
                ImGui::PushFont(fonts.regular, px(15));
                ImGui::BeginChild("##tabbody", ImVec2(0, -footer), ImGuiChildFlags_None);
                if (i == kStatus) draw_status(fonts, s, api);
                else if (i == kAchievements) {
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
                    g_trophies.draw(g_kit, body, size, false);
                } else if (i == kCheats) draw_cheats(fonts, s);
                else if (i == kController) draw_controller(fonts, s);
                else draw_actions(fonts, s);
                ImGui::EndChild();
                ImGui::PushFont(fonts.regular, px(13));
                ImGui::TextColored(ImVec4(0.62f, 0.60f, 0.66f, 1), "%s", tr("L1 / R1: switch tabs"));
                ImGui::PopFont();
                ImGui::PopFont();
                ImGui::EndTabItem();
            }
        }
        ImGui::EndTabBar();
    }
    g_tab_req = -1;
    ImGui::PopFont();
    ImGui::End();
    ImGui::PopStyleColor(8);
    ImGui::PopStyleVar(5);
    ImGui::PopFont();
}

#endif

#ifndef DOD3_HOME_OVERLAY
bool dod3_home_overlay_open() { return false; }
#endif

