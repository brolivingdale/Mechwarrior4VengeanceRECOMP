/* The menu and the eventual mission launcher read the same local roster. */
enum {
    SKIRMISH_READ_MODE = 1040,
    SKIRMISH_WRITE_MODE,
    SKIRMISH_READ_SKIN,
    SKIRMISH_WRITE_SKIN,
    SKIRMISH_ARM_ARENA,
    SKIRMISH_DISARM_ARENA,
    SKIRMISH_READ_MECH,   /* c663: per-slot mech (index in the shell mech list, -1 = arena default) */
    SKIRMISH_WRITE_MECH,
    SKIRMISH_READ_TEAM,   /* c663: per-slot team (0 = team 1, 1 = team 2) */
    SKIRMISH_WRITE_TEAM,
    SKIRMISH_READ_MAP,    /* c664: selected arena (index in the screen's map list) */
    SKIRMISH_WRITE_MAP,
    SKIRMISH_READ_ALLIES,   /* c665: bots on your side (0-30) */
    SKIRMISH_WRITE_ALLIES,
    SKIRMISH_READ_ENEMIES,  /* c665: bots against you (1-31, allies + enemies <= 31) */
    SKIRMISH_WRITE_ENEMIES,
    SKIRMISH_READ_FACTION,  /* c665: (0 = your faction / 1 = the enemy's, out / value) */
    SKIRMISH_WRITE_FACTION,
    SKIRMISH_SLOTS = 32,
    SKIRMISH_MODES = 4,
    SKIRMISH_SKINS = 5
};

static const struct {
    const char *name;
    const char *callsign;
} skirmish_factions[] = {
#define SKIRMISH_FACTION(name, callsign) {name, callsign},
#include "skirmish_factions.def"
#undef SKIRMISH_FACTION
};
enum { SKIRMISH_FACTIONS = sizeof skirmish_factions / sizeof skirmish_factions[0] };
static char skirmish_bot_callsign[SKIRMISH_SLOTS][32];
static char skirmish_bot_chassis[SKIRMISH_SLOTS][48];
enum { SKIRMISH_SCORE_ROWS = 8, SKIRMISH_SCORE_DESCRIPTOR = 0x20 };

static struct {
    unsigned mode;
    unsigned skin[SKIRMISH_SLOTS];
    int mech[SKIRMISH_SLOTS];
    unsigned team[SKIRMISH_SLOTS];
    unsigned map, conquest_map;
    unsigned allies, enemies, faction[2];
    int ready;
} skirmish_roster;
static int skirmish_arena_armed;
static unsigned skirmish_arm_count;   /* c664: every launch makes a fresh patched arena */
/* c665: score board. side of every slot in the running battle (0 = not in it, 1 = yours, 2..6 = others; slot 0 = you),
   points: every destroyed 'Mech of the other side = 1 point (SetEventFlag "SKDEADnn" from the arena's main script). */
static int skirmish_conquest_next = -1;
static unsigned char skirmish_side[SKIRMISH_SLOTS];
static unsigned skirmish_alive[2];
static uint32_t skirmish_destroyed;
static int skirmish_hud_on;
static uint32_t skirmish_native_widget, skirmish_native_rows;
static uint32_t skirmish_native_labels[SKIRMISH_SCORE_ROWS];
static unsigned skirmish_score_slots[SKIRMISH_SCORE_ROWS];
static int skirmish_native_drawing;
static void skirmish_hud_off(void) { skirmish_hud_on = 0; }

void host_skirmish_score_widget(uint32_t widget, int destroying) {
    if (destroying) {
        if (widget == skirmish_native_widget) skirmish_native_widget = 0;
    } else if (skirmish_arena_armed) {
        skirmish_native_widget = widget;
    }
}

int host_skirmish_score_value(CPU *C, int deaths) {
    if (!skirmish_native_drawing || C->ecx != skirmish_native_widget) return 0;
    int32_t team = (int32_t)R32(C->esp + 4);
    if (team < -8 || team >= 0) return 0;
    unsigned slot = skirmish_score_slots[team + 8];
    C->eax = deaths && ((skirmish_destroyed >> slot) & 1u);
    C->esp += 8;
    return 1;
}

void host_skirmish_score_text(CPU *C) {
    if (!skirmish_native_drawing) return;
    uint32_t caller = R32(C->esp), text = R32(C->esp + 4);
    if (caller < 0x673910u || caller >= 0x674960u || !text) return;
    const char *label = (const char *)GP(text);
    if (skirmish_roster.mode == 3 && !strcasecmp(label, "Player")) {
        static uint32_t header;
        if (!header) header = rtdata_alloc(48);
        snprintf((char *)GP(header), 48, "STEINER CONQUEST");
        W32(C->esp + 4, header);
        return;
    }
    if (strcasecmp(label, "Ping")) return;

    static uint32_t empty;
    if (!empty) empty = rtdata_alloc(1);
    W32(C->esp + 4, empty);
}

int host_skirmish_score_label(CPU *C) {
    if (!skirmish_native_drawing) return 0;
    for (unsigned side = 0; side < SKIRMISH_SCORE_ROWS; ++side) {
        if (C->ecx != skirmish_native_rows + side * SKIRMISH_SCORE_DESCRIPTOR) continue;
        C->eax = skirmish_native_labels[side];
        C->esp += 4;
        return 1;
    }
    return 0;
}

int host_skirmish_conquest_mode(void) {
    return skirmish_arena_armed && skirmish_roster.mode == 3;
}

int host_skirmish_arena_armed(void) {
    return skirmish_arena_armed;
}

/* Keep the integrated implementation dormant until Skirmish is ready for release. */
int host_skirmish_enabled(void) {
    return 0;
}

static int skirmish_shell_callback(uint32_t id, uint32_t args) {
    /* back in the menus (the same shell ids salvage.inc uses to see a mission end): no score board */
    if (id == 8 || id == 18 || id == 19 || id == 83 || id == 86 || id == 903) skirmish_hud_off();
    if (id == 1059) {
        uint32_t out = R32(args + 4);
        if (out) W32(out, host_skirmish_enabled());
        return 1;
    }
    if (id == 1058) {   /* c670: Instant Action screen asks "back from a Skirmish battle?" (armed until the main menu) */
        uint32_t out = R32(args + 4);
        if (out) W32(out, (uint32_t)skirmish_arena_armed);
        return 1;
    }
    if (id < SKIRMISH_READ_MODE || id > SKIRMISH_WRITE_FACTION) return 0;
    const char *enabled = getenv("MW4X64_SKIRMISH_LOCAL");
    if (!host_skirmish_enabled() || !enabled || strcmp(enabled, "1")) return 0;
    if (!skirmish_roster.ready) {
        for (unsigned i = 0; i < SKIRMISH_SLOTS; i++) {
            skirmish_roster.mech[i] = -1;
            skirmish_roster.team[i] = i < 16 ? 0 : 1;
        }
        skirmish_roster.allies = 7;
        skirmish_roster.enemies = 8;
        skirmish_roster.faction[0] = 0;
        skirmish_roster.faction[1] = 1;
        skirmish_roster.ready = 1;
    }
    if (id == SKIRMISH_ARM_ARENA || id == SKIRMISH_DISARM_ARENA) {
        skirmish_arena_armed = id == SKIRMISH_ARM_ARENA && skirmish_roster.mode < SKIRMISH_MODES;
        skirmish_hud_off();
        if (id == SKIRMISH_ARM_ARENA) {
            ++skirmish_arm_count;
            fprintf(stderr, "[skirmish] Launch requested: mode=%u map=%u arena=%s\n",
                    skirmish_roster.mode,
                    skirmish_roster.mode == 3 ? skirmish_roster.conquest_map : skirmish_roster.map, skirmish_arena_armed ? "armed" : "inactive");
        }
        return 1;
    }
    uint32_t first = R32(args + 4);
    if (!first) return 1;

    if (id == SKIRMISH_READ_MODE) {
        W32(first, skirmish_roster.mode);
        return 1;
    }
    if (id == SKIRMISH_READ_MAP) {
        W32(first, skirmish_roster.mode == 3 ? skirmish_roster.conquest_map : skirmish_roster.map);
        return 1;
    }
    if (id == SKIRMISH_READ_ALLIES || id == SKIRMISH_READ_ENEMIES) {
        W32(first, id == SKIRMISH_READ_ALLIES ? skirmish_roster.allies : skirmish_roster.enemies);
        return 1;
    }

    unsigned index = R32(first);
    if (id == SKIRMISH_WRITE_MODE) {
        if (index < SKIRMISH_MODES) skirmish_roster.mode = index;
        return 1;
    }
    if (id == SKIRMISH_WRITE_MAP) {
        if (index < 64) {
            if (skirmish_roster.mode == 3) skirmish_roster.conquest_map = index;
            else skirmish_roster.map = index;
        }
        return 1;
    }
    if (id == SKIRMISH_WRITE_ALLIES) {
        if (index < SKIRMISH_SLOTS - 1) skirmish_roster.allies = index;
        return 1;
    }
    if (id == SKIRMISH_WRITE_ENEMIES) {
        if (index >= 1 && index < SKIRMISH_SLOTS) skirmish_roster.enemies = index;
        return 1;
    }
    if (id == SKIRMISH_READ_FACTION || id == SKIRMISH_WRITE_FACTION) {
        uint32_t value = R32(args + 8);
        if (!value || index > 1) return 1;
        if (id == SKIRMISH_READ_FACTION) W32(value, skirmish_roster.faction[index]);
        else if (R32(value) < SKIRMISH_FACTIONS) skirmish_roster.faction[index] = R32(value);
        return 1;
    }

    uint32_t second = R32(args + 8);
    if (!second || index >= SKIRMISH_SLOTS) return 1;
    if (id == SKIRMISH_READ_SKIN) {
        W32(second, skirmish_roster.skin[index]);
    } else if (id == SKIRMISH_WRITE_SKIN) {
        unsigned value = R32(second);
        if (value < SKIRMISH_SKINS) skirmish_roster.skin[index] = value;
    } else if (id == SKIRMISH_READ_MECH) {
        W32(second, (uint32_t)skirmish_roster.mech[index]);
    } else if (id == SKIRMISH_WRITE_MECH) {
        int value = (int)R32(second);
        if (value >= -1 && value < 4096) skirmish_roster.mech[index] = value;
    } else if (id == SKIRMISH_READ_TEAM) {
        W32(second, skirmish_roster.team[index]);
    } else if (id == SKIRMISH_WRITE_TEAM) {
        unsigned value = R32(second);
        if (value < 2 && index > 0) skirmish_roster.team[index] = value;
    }
    return 1;
}

/* c664: the staged arena <mission>.mw4 is copied to <mission>.armed.mw4 with this launch's roster written in:
   each bot's alignment digit in the main script (1 = your team, 2 = the other team; Free for all 2..6 = five
   sides) and its spawn point (your team around your drop zone, the other team across the map, Free for all on a
   ring). Offsets and points come from <mission>.skirmish.txt (stage_skirmish_arena.py). Any problem -> the staged
   arena is used unchanged (its defaults: slots 1-15 with you, 16-31 against you). */
static int skirmish_replace_ext(const char *path, const char *ext, char out[1024]) {
    size_t n = strlen(path);
    if (n < 4 || strcasecmp(path + n - 4, ".mw4")) return 0;
    return snprintf(out, 1024, "%.*s%s", (int)(n - 4), path, ext) < 1024;
}

#include "skirmish_livery.inc"  /* c669: faction skin + insignia per bot */
#include "skirmish_orders.inc"  /* c669: lancemate commands for the allies */
#include "skirmish_spawn.inc"   /* c667: player start + random bot 'Mechs at launch */
static int skirmish_patch_arena(const char *staged, const char *sidecar, const char *out) {
    FILE *f = fopen(sidecar, "rb");
    if (!f) return 0;
    long align_at[SKIRMISH_SLOTS] = {0}, pos_at[SKIRMISH_SLOTS] = {0}, size = -1;
    float spot[3][SKIRMISH_SLOTS][3];
    int have_spot[3][SKIRMISH_SLOTS] = {{0}};
    unsigned conquest_enemies = 0;
    int conquest_next = -1;
    char line[256];
    while (fgets(line, sizeof line, f)) {
        long a, b; int k; float x, y, z; char label[16];
        if (sscanf(line, "size %ld", &a) == 1) size = a;
        else if (sscanf(line, "conquest %u", &conquest_enemies) == 1) continue;
        else if (sscanf(line, "conquest_next %d", &conquest_next) == 1) continue;
        else if (sscanf(line, "align %ld %ld", &a, &b) == 2 && a > 0 && a < SKIRMISH_SLOTS) align_at[a] = b;
        else if (sscanf(line, "pos %ld %ld", &a, &b) == 2 && a > 0 && a < SKIRMISH_SLOTS) pos_at[a] = b;
        else if (sscanf(line, "spot %15s %d %f %f %f", label, &k, &x, &y, &z) == 5 && k >= 0 && k < SKIRMISH_SLOTS) {
            int set = !strcmp(label, "team1") ? 0 : !strcmp(label, "team2") ? 1 : !strcmp(label, "ffa") ? 2 : -1;
            if (set >= 0) { spot[set][k][0] = x; spot[set][k][1] = y; spot[set][k][2] = z; have_spot[set][k] = 1; }
        }
    }
    fclose(f);
    f = fopen(staged, "rb");
    if (!f) return 0;
    fseek(f, 0, SEEK_END);
    long length = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (length != size || length <= 0) { fclose(f); fprintf(stderr, "[skirmish] %s does not match its .skirmish.txt\n", staged); return 0; }
    unsigned char *data = malloc((size_t)length);
    if (!data) { fclose(f); return 0; }
    size_t got = fread(data, 1, (size_t)length, f);
    fclose(f);
    if (got != (size_t)length) { free(data); return 0; }
    /* c665: slots 1..allies on your side, the next 'enemies' slots against you, the rest not in the battle
       (Free for all: no allies, the opponents on five sides) */
    unsigned mode = skirmish_roster.mode, used[3] = {1, 0, 1}, sides[7] = {0};   /* c667: team1 / ffa spot 0 is yours */
    unsigned allies = mode == 0 ? 0 : skirmish_roster.allies, enemies = skirmish_roster.enemies;
    if (mode == 3 && conquest_enemies) {
        allies = 2;
        enemies = conquest_enemies;
    }
    if (allies > SKIRMISH_SLOTS - 2) allies = SKIRMISH_SLOTS - 2;
    if (enemies < 1) enemies = 1;
    if (allies + enemies > SKIRMISH_SLOTS - 1) enemies = SKIRMISH_SLOTS - 1 - allies;
    unsigned char side[SKIRMISH_SLOTS] = {1};
    for (unsigned slot = 1; slot < SKIRMISH_SLOTS; slot++) {
        unsigned digit = slot <= allies ? 1 : slot <= allies + enemies ? (mode == 0 ? 2 + (slot - allies) % 5 : 2) : 0;
        unsigned set = digit == 1 ? 0 : mode == 0 ? 2 : 1;
        long a = align_at[slot], p = pos_at[slot];
        if (a <= 0 || a >= length || data[a] < '0' || data[a] > '9' || p <= 0 || p + 36 > length ||
            (digit && (used[set] >= SKIRMISH_SLOTS || !have_spot[set][used[set]]))) {
            free(data);
            fprintf(stderr, "[skirmish] %s: slot %u entry missing in .skirmish.txt\n", staged, slot);
            return 0;
        }
        data[a] = (unsigned char)('0' + digit);
        side[slot] = (unsigned char)digit;
        sides[digit]++;
        if (!digit) continue;
        float *xyz = spot[set][used[set]++];
        memcpy(data + p, &xyz[0], 4);
        memcpy(data + p + 16, &xyz[1], 4);
        memcpy(data + p + 32, &xyz[2], 4);
    }
    skirmish_spawn_patch(sidecar, data, length, mode, side);   /* c667 */
    f = fopen(out, "wb");
    int ok = f && fwrite(data, 1, (size_t)length, f) == (size_t)length;
    if (f && fclose(f)) ok = 0;
    free(data);
    if (!ok) { remove(out); return 0; }
    skirmish_conquest_next = mode == 3 && conquest_next >= 0 && conquest_next < 64 ? conquest_next : -1;
    memcpy(skirmish_side, side, sizeof side);
    if (mode == 0)
        fprintf(stderr, "[skirmish] arena %s: free for all, sides of %u/%u/%u/%u/%u bots\n", out,
                sides[2], sides[3], sides[4], sides[5], sides[6]);
    else
        fprintf(stderr, "[skirmish] arena %s: %s, %u bots with you, %u against you, %u not in the battle\n", out,
                mode == 1 ? "team battle" : mode == 3 ? "conquest" : "faction warfare", sides[1], sides[2], sides[0]);
    return 1;
}

int host_skirmish_mission_path(const char *staged, char out[1024]) {
    static char made_from[1024];
    static unsigned made_for = 0;
    static int made_ok = 0;
    FILE *probe = fopen(staged, "rb");
    if (!probe) return 0;
    fclose(probe);
    char sidecar[1024], armed[1024];
    if (!skirmish_replace_ext(staged, ".skirmish.txt", sidecar) || !skirmish_replace_ext(staged, ".armed.mw4", armed) ||
        strlen(staged) >= 1024) return 0;
    if (made_for != skirmish_arm_count || strcmp(made_from, staged)) {
        made_ok = skirmish_patch_arena(staged, sidecar, armed);
        if (!made_ok) {
            fprintf(stderr, "[skirmish] using %s unchanged (default teams)\n", staged);
            for (unsigned slot = 0; slot < SKIRMISH_SLOTS; slot++) skirmish_side[slot] = slot < 16 ? 1 : 2;
        }
        made_for = skirmish_arm_count;
        strcpy(made_from, staged);
    }
    strcpy(out, made_ok ? armed : staged);
    return 1;
}

/* c665: score board. The arena's main script calls SetEventFlag("SKSTART") when the battle begins and
   SetEventFlag("SKDEADnn") once for every destroyed 'Mech (nn = roster slot, 00 = you); evflags.inc hands every
   flag name here first. Count survivors by side, regardless of who fired the final shot. */

int host_skirmish_event(const char *flag) {
    if (strncmp(flag, "SK", 2) || !skirmish_arena_armed) return 0;
    if (host_skirmish_conquest_mode() && !strcmp(flag, "SKCQWIN")) {
        if (skirmish_conquest_next >= 0)
            skirmish_roster.conquest_map = (unsigned)skirmish_conquest_next;
        return 1;
    }
    if (!strcmp(flag, "SKEND")) {
        skirmish_hud_off();
        fprintf(stderr, "[skirmish] battle ended; score HUD cleared\n");
        return 1;
    }
    if (!strcmp(flag, "SKSTART")) {
        if (skirmish_hud_on) return 1;
        skirmish_destroyed = 0;
        skirmish_alive[0] = 1;
        skirmish_alive[1] = 0;
        for (unsigned slot = 1; slot < SKIRMISH_SLOTS; slot++) {
            unsigned side = skirmish_side[slot];
            if (side) skirmish_alive[side != 1]++;
        }
        skirmish_hud_on = 1;
        fprintf(stderr, "[skirmish] battle started: %u allied (including you), %u opponents\n",
                skirmish_alive[0], skirmish_alive[1]);
        return 1;
    }
    if (!strncmp(flag, "SKDEAD", 6) && flag[6] >= '0' && flag[6] <= '3' && flag[7] >= '0' && flag[7] <= '9' && !flag[8]) {
        unsigned slot = (unsigned)(flag[6] - '0') * 10u + (unsigned)(flag[7] - '0');
        if (slot >= SKIRMISH_SLOTS) return 1;
        unsigned side = slot ? skirmish_side[slot] : 1;
        uint32_t bit = UINT32_C(1) << slot;
        if (!skirmish_hud_on || !side || (skirmish_destroyed & bit)) return 1;
        skirmish_destroyed |= bit;
        if (skirmish_alive[side != 1]) skirmish_alive[side != 1]--;
        fprintf(stderr, "[skirmish] slot %u destroyed: %u allied, %u opponents remaining\n",
                slot, skirmish_alive[0], skirmish_alive[1]);
        return 1;
    }
    return 0;
}

/* The game owns the score widget and its lifetime. Use paged
   team descriptors using the native row constructor, then let the native
   renderer lay out the panel and text. Negative team IDs use its team path
   and bypass its per-player ping display. */
void host_skirmish_hud_frame(CPU *C) {
#ifdef _WIN32
    extern int r_skirmish_score_page(void);
    int page = r_skirmish_score_page();
    if (page < 0) return;
    uint32_t widget = skirmish_native_widget;
    if (!skirmish_hud_on || !skirmish_arena_armed || !widget ||
        R32(widget) != 0x772884u || skirmish_native_drawing) return;

    unsigned roster[SKIRMISH_SLOTS] = {0}, roster_count = 1;
    for (unsigned slot = 1; slot < SKIRMISH_SLOTS; ++slot)
        if (skirmish_side[slot]) roster[roster_count++] = slot;
    unsigned pages = (roster_count + SKIRMISH_SCORE_ROWS - 1) / SKIRMISH_SCORE_ROWS;
    unsigned current = (unsigned)page % pages;
    unsigned first = current * SKIRMISH_SCORE_ROWS;
    unsigned shown = roster_count - first;
    if (shown > SKIRMISH_SCORE_ROWS) shown = SKIRMISH_SCORE_ROWS;

    if (!skirmish_native_rows) {
        skirmish_native_rows = rtdata_alloc(SKIRMISH_SCORE_ROWS * SKIRMISH_SCORE_DESCRIPTOR);
        for (unsigned row = 0; row < SKIRMISH_SCORE_ROWS; ++row) {
            uint32_t descriptor = skirmish_native_rows + row * SKIRMISH_SCORE_DESCRIPTOR;
            W32(descriptor + 4, 0x2bu);
            W32(descriptor + 8, (uint32_t)(-8 + (int)row));
            skirmish_native_labels[row] = rtdata_alloc(72);
        }
    }

    CPU saved = *C;
    for (unsigned row = 0; row < shown; ++row) {
        unsigned slot = roster[first + row];
        skirmish_score_slots[row] = slot;
        const char *callsign = slot ? skirmish_bot_callsign[slot] : "YOU";
        const char *chassis = skirmish_bot_chassis[slot];
        char *label = (char *)GP(skirmish_native_labels[row]);
        if (!slot && pages > 1) snprintf(label, 72, "YOU  [%u/%u]", current + 1, pages);
        else if (!row && pages > 1) snprintf(label, 72, "[%u/%u] %s  %s", current + 1, pages, callsign, chassis);
        else snprintf(label, 72, "%s  %s", callsign, chassis);
        *C = saved;
        C->ecx = widget;
        gpush(C, skirmish_native_rows + row * SKIRMISH_SCORE_DESCRIPTOR);
        guest_call(C, 0x673300u);
    }
    uint32_t begin = R32(widget + 0x50u), end = R32(widget + 0x54u);
    if (!begin || end < begin || end - begin < shown * 24u || end - begin > SKIRMISH_SCORE_ROWS * 24u) {
        *C = saved;
        return;
    }
    W32(widget + 0x54u, begin + shown * 24u);
    *C = saved;
    C->ecx = widget;
    skirmish_native_drawing = 1;
    guest_call(C, 0x673910u);
    skirmish_native_drawing = 0;
    W32(widget + 0x54u, end);
    *C = saved;
#else
    (void)C;
#endif
}
