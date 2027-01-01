/* The launcher's Cheats tab, live while the game runs (src/patches/cheats.cpp). */
#pragma once

/* Is any cheat of the Cheats tab on, Final Song Auto-Play included? */
bool dod3_cheats_any();

/* One of DOD3_CHEAT_* / DOD3_SONG_*. False if the key is unknown or off. */
bool dod3_cheat_enabled(const char* key);

/* Turn one cheat on or off for this run. Does not write dod3.ini. */
void dod3_cheat_set(const char* key, bool on);

bool dod3_song_autoplay_enabled();

/* Live player vitals for the Home overlay lightbar. `in_play` is true when a
 * player pawn is present and its health is above 0. `hp_max` is the highest
 * health seen for that pawn this session (the gauge maximum is computed by
 * the game, not stored as a plain field). `intoner` is the pawn mode byte
 * at +0x102D, which gauge_drain.cpp already treats as Intoner Mode. */
struct Dod3PlayerVitals {
    bool in_play;
    int hp;
    int hp_max;
    bool intoner;
};
bool dod3_player_vitals(Dod3PlayerVitals* out);
