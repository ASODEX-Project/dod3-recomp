/* The in-game Home overlay (src/ui/home_overlay.cpp): an RPCS3-style panel
 * over the present-time ImGui layer. PS / Guide, PS + Cross, or the Home
 * key opens and closes it; the game is paused while it is open. */
#pragma once

#include "ui/overlay_vulkan.h"   /* DOD3_OVERLAY_VK */
#if defined(_WIN32) || defined(__APPLE__) || defined(DOD3_OVERLAY_VK)
#define DOD3_HOME_OVERLAY 1

struct ImGuiIO;
struct rsx_overlay_frame;

namespace dod3setup {
namespace look {
struct Fonts;
}
}  // namespace dod3setup

/* Host-side poll: PS / Guide and Home. Safe to call every present, even when
 * the overlay is closed. Any thread that presents. */
void dod3_home_overlay_poll();

#endif

/* The overlay is open: the game is paused and pad / keys stay with the overlay.
 * Always declared: false where the layer is not built. */
bool dod3_home_overlay_open();
/* Right-stick and Page Up / Page Down motion for the overlay's lists, in pixels this frame. */
float dod3_home_overlay_list_scroll();
/* Join the pad-asset worker. Safe to call when preparation never started. */
void dod3_home_overlay_shutdown();

#ifdef DOD3_HOME_OVERLAY
/* Mouse, keyboard and pad to ImGui while the overlay is open. */
void dod3_home_overlay_begin_frame(const rsx_overlay_frame* f, ImGuiIO& io);
/* Draw the panel. `api` is rsx_overlay_frame::api. */
void dod3_home_overlay_draw(const dod3setup::look::Fonts& fonts, float W, float H, int api);
/* Restore ImGui's no-input flags when the overlay closes. */
void dod3_home_overlay_idle(ImGuiIO& io);

#endif
