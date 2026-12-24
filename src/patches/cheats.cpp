/*
 * Cheats (the launcher's Cheats tab), after the PS3 code list for the
 * Japanese release (NetCheat/Artemis, BLJM61043 1.01; games24.blog.fc2.com),
 * found again in the 1.01 EBOOT by their byte patterns. Those codes rewrite
 * instructions; lifted code is not patched in memory, so here each is the
 * function the code patches, wrapped -- all are reached only through a vtable
 * (one through the script's table of natives), so the function registry
 * replaces them without a re-lift:
 *
 *   DOD3_CHEAT_HEALTH=1   the player's health stays full.
 *   DOD3_CHEAT_INTONER=1  the player's Intoner (blood) gauge stays full.
 *       A pawn's gauges are set through func_0095B0CC (r4 the gauge, 0-6;
 *       r5 the value, which it clamps to the gauge's range and stores at
 *       +0x7EC..+0x80C): gauge 0 is health (soldiers 210, Zero 300 in the
 *       prologue), gauge 5 the blood that fills the Intoner gauge as she
 *       fights. For the player's pawn it is asked for the largest value, so
 *       the game's own clamp makes it the maximum. The codes ("SP gauge does
 *       not decrease", "Intoner gauge max when changed") changed the store
 *       for every pawn, the enemies too; here only the pawn the player's
 *       controller holds (APawn::Controller, whose Pawn is this one): Zero,
 *       or the dragon in the sky.
 *   DOD3_CHEAT_ITEMS=1    items are not used up: RemoveItem(id, count)
 *       (func_00A6C560) takes a count of 0 -- the code nopped the subtraction.
 *       Those are the items carried into a mission; the pause menu's Item
 *       page takes one as it is used. The materials a weapon is upgraded with
 *       are not among them: they are five counts of the save data
 *       (m_iEvolutionBall), and the shop takes one in script alone, with an
 *       `i--` (Sqex03ShopManager.Enhance) -- no function of the game's own in
 *       between. So the script's `i--` (UObject::execSubtractSubtract_Int,
 *       called through GNatives) is wrapped as well: where the variable it
 *       counted down is one of those counts (the VM's GProperty is its
 *       property, GPropAddr where it is), the one is put back, before the
 *       script looks whether any is left. The upgrade's gold is paid as ever.
 *   DOD3_CHEAT_TIME=1     a mission's time limit stands still: its tick
 *       (func_009F3ED8), which takes the frame's time from the limit at +0xD4
 *       and uses it for nothing else, gets 0 -- the code nopped that fsubs.
 *
 * The list's other codes -- jump higher, the camera's pitch limit -- patch
 * functions with direct callers: those would need a re-lift (--insn-patches).
 * DOD3_CHEAT_LOG=1 says what each wrapped call was asked for.
 */
#include "cpu/ppu.h"
#include "cpu/eboot.h"   /* the EBOOT version's addresses */
#include "patches/cheats.h"
#include "patches/song_prompts.h"
#include "ppu_vm_page.h"
#include "cheat_items.h"
#include <atomic>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef DOD3_FN_GAUGE_SET
namespace {

enum { kHealth = 0, kBlood = 5, kGauges = 7 };
/* Where each gauge is kept (the setter's switch). */
const uint32_t kGaugeField[kGauges] = { 0x7EC, 0x7F4, 0x7FC, 0x800, 0x804, 0x808, 0x80C };

std::atomic<unsigned> s_full{ 0 };   /* bit n: the player's gauge n is kept full */
std::atomic<bool> s_items{ false };
std::atomic<bool> s_time{ false };

bool cheat_log()
{
    static int on = -1;
    if (on < 0) on = getenv("DOD3_CHEAT_LOG") ? 1 : 0;
    return on != 0;
}

bool cheat_on(const char* name)
{
    const char* e = getenv(name);
    return e && atoi(e) == 1;
}

bool readable(uint32_t a, uint32_t n)
{
    if (!a || a + n < a) return false;
    for (uint32_t p = a >> 16; p <= (a + n - 1) >> 16; p++)
        if (!(__atomic_load_n(&g_ppu_vm_page[p], __ATOMIC_RELAXED) & PPU_VM_PAGE_RD)) return false;
    return true;
}

/* Is this the pawn the player's controller holds? */
bool player_pawn(uint32_t pawn)
{
    if (!readable(pawn + DOD3_O_PAWN_CONTROLLER, 4)) return false;
    const uint32_t ctl = vm_read32(pawn + DOD3_O_PAWN_CONTROLLER);
    return readable(ctl, DOD3_O_CONTROLLER_PAWN + 4) && vm_read32(ctl) == DOD3_A_PLAYER_CONTROLLER_VTABLE &&
           vm_read32(ctl + DOD3_O_CONTROLLER_PAWN) == pawn;
}

void hook_gauge_set(ppu_context* ctx)
{
    const uint32_t pawn = (uint32_t)ctx->gpr[3];
    const unsigned type = (unsigned)(ctx->gpr[4] & 0xFF);
    const int32_t asked = (int32_t)ctx->gpr[5];
    const unsigned full_bits = s_full.load(std::memory_order_relaxed);
    const bool full = type < kGauges && (full_bits >> type & 1) && player_pawn(pawn);
    if (full) ctx->gpr[5] = 0x7FFFFFFF;
    const bool log = cheat_log() && type < kGauges && readable(pawn + kGaugeField[type], 4);
    const int32_t before = log ? (int32_t)vm_read32(pawn + kGaugeField[type]) : 0;
    DOD3_FN_GAUGE_SET(ctx);
    dod3_drain(ctx);
    if (log) {
        const int32_t after = (int32_t)vm_read32(pawn + kGaugeField[type]);
        if (after != before || full)
            fprintf(stderr, "[cheat] %s %08X gauge %u: %d, asked %d -> %d%s\n", player_pawn(pawn) ? "player" : "pawn",
                    pawn, type, before, asked, after, full ? " (kept full)" : "");
    }
}

void hook_item_remove(ppu_context* ctx)
{
    const bool items = s_items.load(std::memory_order_relaxed);
    if (cheat_log())
        fprintf(stderr, "[cheat] RemoveItem(%08X, %d)%s\n", (uint32_t)ctx->gpr[4], (int32_t)ctx->gpr[5],
                items && (int32_t)ctx->gpr[5] > 0 ? ": none taken" : "");
    if (items && (int32_t)ctx->gpr[5] > 0) ctx->gpr[5] = 0;
    DOD3_FN_ITEM_REMOVE(ctx);
    dod3_drain(ctx);
}

bool material_count(uint32_t prop)
{
    return dod3_material_property(prop, DOD3_O_OBJECT_NAME, DOD3_A_GNAMES, readable,
                                  [](uint32_t a) { return vm_read32(a); },
                                  [](uint32_t a) { return vm_read8(a); });
}

void hook_int_post_decrement(ppu_context* ctx)
{
    DOD3_FN_INT_POST_DECREMENT(ctx);
    dod3_drain(ctx);
    const uint32_t prop = vm_read32(DOD3_A_GPROPERTY), at = vm_read32(DOD3_A_GPROPADDR);
    if (!prop || !material_count(prop) || !readable(at, 4)) return;
    const int32_t left = (int32_t)(vm_read32(at) + 1u);
    vm_write32(at, (uint32_t)left);
    if (cheat_log()) fprintf(stderr, "[cheat] upgrade material at %08X: none taken, %d left\n", at, left);
}

void hook_time_limit_tick(ppu_context* ctx)
{
    if (!s_time.load(std::memory_order_relaxed)) {
        DOD3_FN_TIME_LIMIT_TICK(ctx);
        dod3_drain(ctx);
        return;
    }
    if (cheat_log()) {
        static unsigned n;
        const uint32_t w = vm_read32((uint32_t)ctx->gpr[3] + 0xD4u);
        float left;
        memcpy(&left, &w, 4);
        if (++n % 300 == 1) fprintf(stderr, "[cheat] time limit %08X: %.1f s left, held\n", (uint32_t)ctx->gpr[3], left);
    }
    ctx->fpr[1] = 0.0;
    DOD3_FN_TIME_LIMIT_TICK(ctx);
    dod3_drain(ctx);
}

}  // namespace
#endif

extern "C" void ppu_register_function(uint64_t addr, void (*fn)(ppu_context*));

/* Is any cheat of the launcher's Cheats tab on, Final Song Auto-Play
 * (patches/song_autoplay.cpp) included? RecompLauncher's achievements count a
 * run with one as Casual (kernel/achievements.cpp). The settings, whatever
 * this build does with them. */
namespace {
std::atomic<int> s_song_autoplay{ -1 };

bool env_on(const char* name)
{
    const char* e = getenv(name);
    return e && atoi(e) == 1;
}
}  // namespace

bool dod3_cheat_enabled(const char* key)
{
    if (!key) return false;
#ifdef DOD3_FN_GAUGE_SET
    if (!strcmp(key, "DOD3_CHEAT_HEALTH")) return (s_full.load(std::memory_order_relaxed) >> kHealth) & 1;
    if (!strcmp(key, "DOD3_CHEAT_INTONER")) return (s_full.load(std::memory_order_relaxed) >> kBlood) & 1;
    if (!strcmp(key, "DOD3_CHEAT_ITEMS")) return s_items.load(std::memory_order_relaxed);
    if (!strcmp(key, "DOD3_CHEAT_TIME")) return s_time.load(std::memory_order_relaxed);
#endif
    if (!strcmp(key, "DOD3_SONG_PROMPTS")) return dod3_song_prompts_enabled();
    if (!strcmp(key, "DOD3_SONG_AUTOPLAY")) {
        int v = s_song_autoplay.load(std::memory_order_relaxed);
        if (v < 0) {
            v = env_on("DOD3_SONG_AUTOPLAY") ? 1 : 0;
            s_song_autoplay.store(v, std::memory_order_relaxed);
        }
        return v != 0;
    }
    return env_on(key);
}

void dod3_cheat_set(const char* key, bool on)
{
    if (!key) return;
#ifdef DOD3_FN_GAUGE_SET
    if (!strcmp(key, "DOD3_CHEAT_HEALTH") || !strcmp(key, "DOD3_CHEAT_INTONER")) {
        const unsigned bit = !strcmp(key, "DOD3_CHEAT_HEALTH") ? (1u << kHealth) : (1u << kBlood);
        unsigned cur = s_full.load(std::memory_order_relaxed);
        s_full.store(on ? (cur | bit) : (cur & ~bit), std::memory_order_relaxed);
        return;
    }
    if (!strcmp(key, "DOD3_CHEAT_ITEMS")) {
        s_items.store(on, std::memory_order_relaxed);
        return;
    }
    if (!strcmp(key, "DOD3_CHEAT_TIME")) {
        s_time.store(on, std::memory_order_relaxed);
        return;
    }
#endif
    if (!strcmp(key, "DOD3_SONG_PROMPTS")) {
        dod3_song_prompts_set(on);
        return;
    }
    if (!strcmp(key, "DOD3_SONG_AUTOPLAY")) {
        s_song_autoplay.store(on ? 1 : 0, std::memory_order_relaxed);
        return;
    }
}

bool dod3_song_autoplay_enabled()
{
    return dod3_cheat_enabled("DOD3_SONG_AUTOPLAY");
}

bool dod3_player_vitals(Dod3PlayerVitals* out)
{
    if (!out) return false;
    *out = {};
#ifdef DOD3_FN_GAUGE_SET
    if (!readable(DOD3_A_GWORLD, 4)) return false;
    const uint32_t world = vm_read32(DOD3_A_GWORLD);
    if (!world || !readable(world + 0x50, 4)) return false;
    const uint32_t level = vm_read32(world + 0x50);
    if (!level || !readable(level + 0x3C, 8)) return false;
    const uint32_t actors = vm_read32(level + 0x3C);
    const uint32_t count = vm_read32(level + 0x40);
    if (!actors || count == 0 || count > 8192 || !readable(actors, count * 4)) return false;

    uint32_t pawn = 0;
    for (uint32_t i = 0; i < count; i++) {
        const uint32_t actor = vm_read32(actors + i * 4);
        if (!actor || !readable(actor, 4)) continue;
        if (vm_read32(actor) != DOD3_A_PLAYER_CONTROLLER_VTABLE) continue;
        if (!readable(actor + DOD3_O_CONTROLLER_PAWN, 4)) continue;
        const uint32_t held = vm_read32(actor + DOD3_O_CONTROLLER_PAWN);
        if (player_pawn(held)) {
            pawn = held;
            break;
        }
    }
    if (!pawn || !readable(pawn + kGaugeField[kHealth], 4) || !readable(pawn + 0x102D, 1)) return false;

    const int hp = (int32_t)vm_read32(pawn + kGaugeField[kHealth]);
    static uint32_t peak_pawn = 0;
    static int peak_hp = 0;
    if (pawn != peak_pawn) {
        peak_pawn = pawn;
        peak_hp = hp > 0 ? hp : 0;
    }
    if (hp > peak_hp) peak_hp = hp;

    out->hp = hp;
    out->hp_max = peak_hp;
    out->intoner = vm_read8(pawn + 0x102D) == 1;
    out->in_play = hp > 0 && peak_hp > 0;
    return out->in_play;
#else
    return false;
#endif
}

bool dod3_cheats_any()
{
    return dod3_cheat_enabled("DOD3_CHEAT_HEALTH") || dod3_cheat_enabled("DOD3_CHEAT_INTONER") ||
           dod3_cheat_enabled("DOD3_CHEAT_ITEMS") || dod3_cheat_enabled("DOD3_CHEAT_TIME") ||
           dod3_cheat_enabled("DOD3_SONG_AUTOPLAY") || dod3_cheat_enabled("DOD3_SONG_PROMPTS");
}

bool dod3_keep_post_dec(uint32_t property)
{
#ifdef DOD3_FN_GAUGE_SET
    return s_items.load(std::memory_order_relaxed) && material_count(property);
#else
    (void)property;
    return false;
#endif
}

void dod3_cheats_install()
{
#ifdef DOD3_FN_GAUGE_SET
    unsigned full = 0;
    if (env_on("DOD3_CHEAT_HEALTH")) full |= 1u << kHealth;
    if (env_on("DOD3_CHEAT_INTONER")) full |= 1u << kBlood;
    s_full.store(full, std::memory_order_relaxed);
    s_items.store(env_on("DOD3_CHEAT_ITEMS"), std::memory_order_relaxed);
    s_time.store(env_on("DOD3_CHEAT_TIME"), std::memory_order_relaxed);
    /* always wrap: the Home overlay can turn a cheat on mid-run */
    ppu_register_function(DOD3_A_GAUGE_SET, hook_gauge_set);
    ppu_register_function(DOD3_A_ITEM_REMOVE, hook_item_remove);
    ppu_register_function(DOD3_A_INT_POST_DECREMENT, hook_int_post_decrement);
    ppu_register_function(DOD3_A_TIME_LIMIT_TICK, hook_time_limit_tick);
    if (full || s_items.load() || s_time.load())
        fprintf(stderr, "[cheat] on:%s%s%s%s\n", (full >> kHealth & 1) ? " health" : "",
                (full >> kBlood & 1) ? " intoner gauge" : "", s_items.load() ? " items" : "",
                s_time.load() ? " time limits" : "");
#endif
    s_song_autoplay.store(env_on("DOD3_SONG_AUTOPLAY") ? 1 : 0, std::memory_order_relaxed);
}
