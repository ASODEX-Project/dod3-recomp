/* The launcher's Cheats tab, live while the game runs (src/patches/cheats.cpp). */
#pragma once

/* Is any cheat of the Cheats tab on, Final Song Auto-Play included? */
bool dod3_cheats_any();

/* One of DOD3_CHEAT_* / DOD3_SONG_*. False if the key is unknown or off. */
bool dod3_cheat_enabled(const char* key);

/* Turn one cheat on or off for this run. Does not write dod3.ini. */
void dod3_cheat_set(const char* key, bool on);

bool dod3_song_autoplay_enabled();
