/* c667 (Claude): Skirmish spawn points and random 'Mechs, applied to the arena copy at launch (skirmish_patch_arena).
   From <mission>.skirmish.txt (stage_skirmish_arena.py):
     pzone <offset>   x of one player start point (playerstart / DropTeam1 zones; y at +16, z at +32): all are moved
                      onto spot 0 of your set (team1 in Team battle / Faction warfare, ffa in Free for all), so you
                      start with your team at the map's DropTeam1 points and no bot stands on your spot
                      (the bots take spots 1, 2, ... - skirmish_patch_arena)
     rec <slot> <offset>   the bot's 'Mech record; +0x54 / +0x94 / +0x118 / +0x11c = heatx .data / .contents / .damage /
                      .subsystems (archive number, toc) - rewritten for every bot whose roster slot has no 'Mech chosen
     mech <data> <contents> <damage> <subsystems> <name>   the stock chassis picked from at random */
#include <time.h>
#define SKIRMISH_POOL 64
enum { SKIRMISH_VARIANTS = 512, SKIRMISH_CALLSIGNS = 32 };

struct skirmish_variant {
    uint16_t refs[4];
    char name[48];
};

struct skirmish_faction_pool {
    unsigned count[2], calls;
    uint16_t variant[2][SKIRMISH_VARIANTS];
    char callsign[SKIRMISH_CALLSIGNS][24];
};

static const struct skirmish_variant *skirmish_pick_variant(
        const struct skirmish_faction_pool *pool, const struct skirmish_variant *versions) {
    unsigned tier = pool->count[0] && (!pool->count[1] || (unsigned)rand() % 4 != 0) ? 0 : 1;
    if (!pool->count[tier]) return NULL;
    unsigned start = (unsigned)rand() % pool->count[tier];
    for (unsigned i = 0; i < pool->count[tier]; ++i) {
        unsigned choice = pool->variant[tier][(start + i) % pool->count[tier]];
        if (versions[choice].name[0]) return &versions[choice];
    }
    return NULL;
}
static void skirmish_spawn_patch(const char *sidecar, unsigned char *data, long length, unsigned mode, const unsigned char *side) {
    FILE *f = fopen(sidecar, "rb");
    if (!f) return;
    static long zone[256]; int nzone = 0;
    long rec[SKIRMISH_SLOTS] = {0};
    unsigned pool[SKIRMISH_POOL][4]; char pool_name[SKIRMISH_POOL][24]; int npool = 0;
    float spot0[2][3]; int have0[2] = {0, 0};
    struct skirmish_variant versions[SKIRMISH_VARIANTS] = {0};
    struct skirmish_faction_pool factions[SKIRMISH_FACTIONS] = {0};
    char line[256];
    while (fgets(line, sizeof line, f)) {
        long a, b; unsigned m[4]; char name[24]; float x, y, z; char label[16]; int k;
        if (sscanf(line, "pzone %ld", &a) == 1) { if (nzone < 256) zone[nzone++] = a; }
        else if (sscanf(line, "rec %ld %ld", &a, &b) == 2) { if (a > 0 && a < SKIRMISH_SLOTS) rec[a] = b; }
        else if (sscanf(line, "mech %u %u %u %u %23s", &m[0], &m[1], &m[2], &m[3], name) == 5) {
            if (npool < SKIRMISH_POOL && m[0] < 0x10000 && m[1] < 0x10000 && m[2] < 0x10000 && m[3] < 0x10000) {
                memcpy(pool[npool], m, sizeof m); snprintf(pool_name[npool], sizeof pool_name[npool], "%s", name); npool++; } }
        else if (!strncmp(line, "var ", 4)) {
            unsigned index;
            char tech[12], key[48], display[48];
            if (sscanf(line, "var %u %u %u %u %u %11s %47s %47[^\r\n]",
                       &index, &m[0], &m[1], &m[2], &m[3], tech, key, display) == 8 &&
                index < SKIRMISH_VARIANTS && (m[0] | m[1] | m[2] | m[3]) <= UINT16_MAX) {
                for (unsigned i = 0; i < 4; ++i) versions[index].refs[i] = (uint16_t)m[i];
                snprintf(versions[index].name, sizeof versions[index].name, "%s", display);
            }
        } else if (!strncmp(line, "fpool ", 6)) {
            unsigned index;
            int offset = 0;
            if (sscanf(line, "fpool %u %15s%n", &index, label, &offset) == 2 && index < SKIRMISH_FACTIONS) {
                unsigned tier = !strcmp(label, "pref") ? 0 : 1;
                struct skirmish_faction_pool *faction = &factions[index];
                char *cursor = line + offset, *next;
                while (faction->count[tier] < SKIRMISH_VARIANTS) {
                    long variant = strtol(cursor, &next, 10);
                    if (next == cursor) break;
                    if (variant >= 0 && variant < SKIRMISH_VARIANTS)
                        faction->variant[tier][faction->count[tier]++] = (uint16_t)variant;
                    cursor = next;
                }
            }
        } else if (!strncmp(line, "call ", 5)) {
            unsigned index;
            if (sscanf(line, "call %u %23[^\r\n]", &index, name) == 2 && index < SKIRMISH_FACTIONS &&
                factions[index].calls < SKIRMISH_CALLSIGNS)
                snprintf(factions[index].callsign[factions[index].calls++], sizeof name, "%s", name);
        }
        else if (sscanf(line, "spot %15s %d %f %f %f", label, &k, &x, &y, &z) == 5 && k == 0) {
            int set = !strcmp(label, "team1") ? 0 : !strcmp(label, "ffa") ? 1 : -1;
            if (set >= 0) { spot0[set][0] = x; spot0[set][1] = y; spot0[set][2] = z; have0[set] = 1; } }
    }
    fclose(f);
    /* you: on spot 0 of your set */
    int set = mode == 0 ? 1 : 0, moved = 0;
    if (have0[set])
        for (int i = 0; i < nzone; i++) {
            long p = zone[i];
            if (p <= 0 || p + 36 > length) continue;
            memcpy(data + p, &spot0[set][0], 4);
            memcpy(data + p + 16, &spot0[set][1], 4);
            memcpy(data + p + 32, &spot0[set][2], 4);
            moved++;
        }
    /* bots without a chosen 'Mech: a random stock chassis each launch */
    static int seeded;
    if (!seeded) { srand((unsigned)time(NULL) ^ (unsigned)clock()); seeded = 1; }
    static const unsigned off[4] = { 0x54, 0x94, 0x118, 0x11c };
    unsigned legacy_picks = 0, faction_picks = 0;
    for (unsigned slot = 1; slot < SKIRMISH_SLOTS; ++slot) {
        skirmish_bot_callsign[slot][0] = 0;
        skirmish_bot_chassis[slot][0] = 0;
        if (!side[slot]) continue;
        unsigned faction = mode == 2 ? skirmish_roster.faction[side[slot] != 1]
                                     : (unsigned)rand() % SKIRMISH_FACTIONS;
        if (mode == 3) faction = side[slot] == 1 ? 1 : 0;  /* Steiner Loyalists vs Davion Loyalists */
        const struct skirmish_faction_pool *faction_pool = &factions[faction];
        const char *callsign = faction_pool->calls
            ? faction_pool->callsign[(unsigned)rand() % faction_pool->calls]
            : skirmish_factions[faction].callsign;
        snprintf(skirmish_bot_callsign[slot], sizeof skirmish_bot_callsign[slot],
                 "%s %02u", callsign, slot);

        long r = rec[slot];
        if ((mode == 3 || skirmish_roster.mech[slot] < 0) && r > 0 && r <= length - 0x120) {
            int valid = 1;
            for (unsigned j = 0; j < 4; ++j) {
                uint16_t archive;
                memcpy(&archive, data + r + off[j], sizeof archive);
                if (archive != 9 && archive != 12) valid = 0;
            }
            if (valid) {
                const struct skirmish_variant *variant = skirmish_pick_variant(faction_pool, versions);
                struct skirmish_variant legacy;
                if (!variant && mode != 2 && mode != 3 && npool) {
                    unsigned pick = (unsigned)rand() % (unsigned)npool;
                    for (unsigned j = 0; j < 4; ++j) legacy.refs[j] = (uint16_t)pool[pick][j];
                    snprintf(legacy.name, sizeof legacy.name, "%s", pool_name[pick]);
                    variant = &legacy;
                    ++legacy_picks;
                } else if (variant) {
                    ++faction_picks;
                }
                if (variant) {
                    for (unsigned j = 0; j < 4; ++j) {
                        uint16_t ref[2] = {9, variant->refs[j]};
                        memcpy(data + r + off[j], ref, sizeof ref);
                    }
                    snprintf(skirmish_bot_chassis[slot], sizeof skirmish_bot_chassis[slot],
                             "%s", variant->name);
                }
            }
        }
        skirmish_livery_apply(data, length, r, slot, faction, side[slot], mode);   /* c669/c670: skin, insignia, alignment */
        fprintf(stderr, "[skirmish] bot %u: %s (%s), %s\n", slot,
                skirmish_bot_callsign[slot], skirmish_factions[faction].name,
                skirmish_bot_chassis[slot][0] ? skirmish_bot_chassis[slot] : "arena unit");
    }
    fprintf(stderr, "[skirmish] spawn: %d player starts moved, %u faction loadouts and %u legacy random loadouts\n",
            moved, faction_picks, legacy_picks);
}
