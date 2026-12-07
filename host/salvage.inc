/* c587: salvage redesign (user): ALL salvage of a won mission (the mod's dynamic salvage AND mission-script rewards) is
   held and picked on the wrap-up screen in the game's own Mech Salvage / Weapon-Component lists (cm_wrapup.script c587,
   class s_SalvLists: TAKE column, picture of the selected item, allowance line). What is not taken goes to STORAGE.
   Tonnage: every won mission adds tons_per_mission to the operation's allowance; items taken (on the wrap-up or later
   from storage) use it, items put back into storage give it back. The STORAGE screen (MechBay "STORAGE" button ->
   Content\ShellScriptsX\MechBay\claude_storage.script) moves items between storage and your inventory. Storage and the
   allowance are cleared when the operation changes (mission -> operation: mw4x\cl_salvage.ini [ops]).
   Capture: DS 0x8bb77b (host_salv_capture, mission won) + gen_patches.py c587 at the ABL calls addweaponsalvage 0x5d10e6,
   addcomponentsalvage 0x5d1016, addmechinstancesalvage 0x5d0f4a (host_salv_script: held as "this mission", kept when the
   mission is won, dropped at the next mission start). Off: Options > Video "Salvage tonnage limit" (stock salvage).
   Inventory: weapons 0x5ed590 / components 0x5ed4c0 add (name, n) on [career+0x18]; 0x5ed860(id) removes one (the black
   market's own removal); mechs 0x661a70 (career, name, 1) add, list [career+0x44] (records: +0x20 state, 2 = in use,
   +0x24 mech id) walked with the game's iterator (0x47b9d0 / 0x47bad0 / 0x47ba70) and 0x47aab0 removes one record.
   Item ids / mech ids (pictures, removal): mw4x\cl_salvage_ids.txt (kind, name, id; made by the c587 apply).
   Shell callbacks: 1010 wrap-up lists, 1011 toggle, 1002 commit, 1012 storage lists, 1013 take, 1014 put back, 1015 mode
   (1000 / 1001 = the c579 panel, kept for that script). State: mw4x\claude_salvage_state.txt. */
/* c589 (user): "the tonnage limit should apply to our full inventory" / "Everything you own" / "grows in each operation, the
   storage limit is double the current inventory tonnage limit ... after winning the next mission the salvage that was not taken
   from the previous mission is gone" / "make sure both campaigns have their own storage and capacity".
   Inventory cap = (what you owned when the limit first ran for this campaign) + start_tons + tons_per_operation for every
   operation after the first (cl_salvage.ini). Owned = every mech record in the career ([career+0x44] list: head +0x50,
   node +0x10 next / +0xc record; record +0x10 instance name, +0x24 mech id) + every free weapon / component in the
   inventory ([career+0x18] +0x10 list: head mgr+0x1c, node +0x18 item id, +0xc record, record +0x1c count). Mounted
   weapons are part of the mech's tonnage. Storage (2x the cap) = the last won mission's leftovers + items put back; it is
   gone when the next mission is won. State per campaign (0x8b876a = 1 Vengeance): claude_salvage_state_v.txt / _bk.txt.
   Shell callbacks added: 1016 (op, value) STORAGE screen return target (op 0 set, 1 get), 1017 campaign screen line
   (on, owned, cap, storage, storage cap). 1012 gained (storage used, storage cap). */
#include <ctype.h>
#define SV_MAX 256
enum { SVF_STORE = 1, SVF_MARK = 2, SVF_OWNED = 4, SVF_SCRIPT = 8, SVF_OVERFLOW = 16, SVF_BATTLEFIELD = 32, SVF_BARE_MECH = 64, SVF_TRANSFERRED = 128 };
typedef struct { char name[64]; int kind, custom, flag, id; float tons; } SvItem;   /* kind 0 weapon, 1 component, 2 mech */
static SvItem sv_it[SV_MAX]; static int sv_n, sv_loaded, sv_cfg_done;
static int sv_enabled = 1, sv_budget = 40, sv_allow = 0;
static int sv_start = 120, sv_perop = 50, sv_basev = -1, sv_opn = 1;   /* c589 */
static char sv_op[64] = "";
static int sv_on(void) { static int v = -1; if (v < 0) { const char *e = getenv("MW4X64_SALVAGESEL"); v = !(e && *e == '0'); } return v; }
static int sv_active(void) { extern int host_salvage_tonnage(void); return sv_on() && sv_enabled && host_salvage_tonnage(); }
static void sv_trim(char *s) { size_t n = strlen(s); while (n && (s[n-1] == '\r' || s[n-1] == '\n' || s[n-1] == ' ' || s[n-1] == '\t')) s[--n] = 0; }
static void sv_cfg(void) {
    if (sv_cfg_done) return; sv_cfg_done = 1;
    FILE *f = fopen(host_path("C:\\MW4\\mw4x\\cl_salvage.ini"), "r"); char l[256], sec[32] = "";
    if (f) { while (fgets(l, sizeof l, f)) { sv_trim(l); char *s = l; while (*s == ' ') s++;
            if (*s == '[') { snprintf(sec, sizeof sec, "%s", s); continue; }
            char *eq = strchr(s, '='); if (!eq || strcasecmp(sec, "[salvage]")) continue; *eq = 0;
            if (!strcasecmp(s, "enabled")) sv_enabled = atoi(eq + 1);
            else if (!strcasecmp(s, "tons_per_mission")) sv_budget = atoi(eq + 1);
            else if (!strcasecmp(s, "start_tons")) sv_start = atoi(eq + 1);
            else if (!strcasecmp(s, "tons_per_operation")) sv_perop = atoi(eq + 1); }
        fclose(f); }
    fprintf(stderr, "[salvage] selection %s: inventory cap = owned at start + %d t + %d t per later operation, storage 2x the cap (mw4x\\cl_salvage.ini)\n", sv_enabled ? "on" : "off", sv_start, sv_perop);
}
static void sv_mission_op(const char *m, char *out, size_t cap) {   /* [ops] mission=operation, else the mission name */
    snprintf(out, cap, "%s", m);
    FILE *f = fopen(host_path("C:\\MW4\\mw4x\\cl_salvage.ini"), "r"); char l[256], sec[32] = "";
    if (!f) return;
    while (fgets(l, sizeof l, f)) { sv_trim(l); char *s = l; while (*s == ' ') s++;
        if (*s == '[') { snprintf(sec, sizeof sec, "%s", s); continue; }
        char *eq = strchr(s, '='); if (!eq || strcasecmp(sec, "[ops]")) continue; *eq = 0;
        if (!strcasecmp(s, m)) { snprintf(out, cap, "%s", eq + 1); break; } }
    fclose(f);
}
static void sv_base(const char *n, char *out, size_t cap) {   /* "osiris3" -> "osiris" */
    snprintf(out, cap, "%s", n); size_t k = strlen(out); while (k && (isdigit((unsigned char)out[k-1]) || out[k-1] == '_' || out[k-1] == ' ')) out[--k] = 0; }
/* c589: the two tables are read once into memory (the owned-tonnage walk looks up hundreds of items) */
typedef struct { char kind, name[63]; float v; } SvRow;
static SvRow *sv_rows[2]; static int sv_nrows[2], sv_rows_done[2];
static void sv_rows_load(int t, const char *file) {
    if (sv_rows_done[t]) return; sv_rows_done[t] = 1;
    FILE *f = fopen(host_path(file), "r"); char l[256]; int cap = 0; if (!f) return;
    while (fgets(l, sizeof l, f)) { sv_trim(l); char *a = strtok(l, "\t"), *b = strtok(NULL, "\t"), *c = strtok(NULL, "\t");
        if (!a || !b || !c) continue;
        int k = !strcasecmp(a, "weapon") ? 0 : !strcasecmp(a, "component") ? 1 : !strcasecmp(a, "mech") ? 2 : -1; if (k < 0) continue;
        if (sv_nrows[t] >= cap) { cap = cap ? cap * 2 : 512; sv_rows[t] = realloc(sv_rows[t], (size_t)cap * sizeof(SvRow)); }
        SvRow *r = &sv_rows[t][sv_nrows[t]++]; r->kind = (char)k; snprintf(r->name, sizeof r->name, "%s", b); r->v = (float)atof(c); }
    fclose(f);
}
static int sv_table(const char *file, const char *name, int kind, float *val) {   /* "kind<TAB>name<TAB>value" lookup, exact then base name */
    if (kind < 0 || kind > 2) return 0;
    int t = strstr(file, "_ids") ? 1 : 0; sv_rows_load(t, file);
    char base[64]; sv_base(name, base, sizeof base);
    for (int pass = 0; pass < 2; pass++) {
        const char *want = pass ? base : name; if (pass && !strcasecmp(base, name)) break;
        for (int i = 0; i < sv_nrows[t]; i++) if (sv_rows[t][i].kind == kind && !strcasecmp(sv_rows[t][i].name, want)) { *val = sv_rows[t][i].v; return 1; }
    }
    return 0;
}
/* item / mech id -> name (cl_salvage_ids.txt); kind 2 = mech, else weapon or component (*kind_out) */
static const char *sv_idname(int kind, int id, int *kind_out) {
    sv_rows_load(1, "C:\\MW4\\mw4x\\cl_salvage_ids.txt");
    for (int i = 0; i < sv_nrows[1]; i++) { SvRow *r = &sv_rows[1][i];
        if ((int)r->v != id) continue;
        if (kind == 2 ? r->kind == 2 : r->kind != 2) { if (kind_out) *kind_out = r->kind; return r->name; } }
    return NULL;
}
static int sv_is_heat_sink(const char *name, int kind) {
    return kind == 1 && (!strcasecmp(name, "HeatSink") || !strcasecmp(name, "Heat Sink"));
}
static float sv_tons(const char *name, int kind) {
    if (sv_is_heat_sink(name, kind)) return 0;
    float t = -1; if (!sv_table("C:\\MW4\\mw4x\\cl_salvage_tons.txt", name, kind, &t)) t = kind == 2 ? 50.0f : 1.0f;
    if (t < 0.5f) t = 0.5f; return t;
}
static int sv_id(const char *name, int kind) { float v; return sv_table("C:\\MW4\\mw4x\\cl_salvage_ids.txt", name, kind, &v) ? (int)v : -1; }
static int sv_mode(void) { return R32(0x8b876au) == 1u ? 1 : 0; }   /* c589: 1 Vengeance, 0 Black Knight */
/* The native campaign serializer (0x660510) builds its pilot directory from
   the active player object at manager + 0x0c, and its name at player + 0xa4.
   Keep storage alongside that profile, outside Games so it is not a save row. */
static uint32_t sv_campaign(void);
static void sv_reset_owner_runtime(void);
static char sv_state_path[1024];
static unsigned sv_owner_generation, sv_storage_rows_generation;

static int sv_state_file(char *path, size_t cap) {
    if (!sv_campaign()) return 0;
    uint32_t manager = R32(R32(0x822cccu)) ^ R32(0x822cc8u);
    uint32_t player = R32(manager + 0x0cu) ^ 0x85739531u;
    if (player < 0x10000u) return 0;
    char pilot[257];
    evf_gstr(R32(player + 0xa4u), pilot, sizeof pilot);
    size_t len = strlen(pilot);
    if (!len || len >= sizeof pilot - 1 || pilot[len - 1] == '.' || pilot[len - 1] == ' ')
        return 0;
    for (size_t i = 0; i < len; ++i) {
        unsigned char ch = (unsigned char)pilot[i];
        if (ch < 32 || strchr("<>:\"/\\|?*", ch)) return 0;
    }
    char directory[384];
    snprintf(directory, sizeof directory, "C:\\MW4\\Resource\\%s\\%s",
             sv_mode() ? "PilotsV" : "Pilotsx", pilot);
    const char *resolved = host_path(directory);
    struct stat st;
    if (stat(resolved, &st) || !S_ISDIR(st.st_mode)) return 0;
    int written = snprintf(path, cap, "%s/salvage_storage.txt", resolved);
    return written >= 0 && (size_t)written < cap;
}

static void sv_forget_owner(void) {
    sv_loaded = 0;
    sv_state_path[0] = 0;
    sv_n = 0;
    sv_op[0] = 0;
    sv_allow = 0;
    sv_basev = -1;
    sv_opn = 1;
    ++sv_owner_generation;
    sv_storage_rows_generation = 0;
    sv_reset_owner_runtime();
}

static int sv_save(void) {
    char path[1024], temporary[1040];
    if (!sv_loaded || !sv_state_file(path, sizeof path) || strcasecmp(path, sv_state_path)) return 0;
    snprintf(temporary, sizeof temporary, "%s.tmp", path);
    FILE *f = fopen(temporary, "w");
    if (!f) {
        fprintf(stderr, "[salvage] could not open temporary storage state\n");
        return 0;
    }
    fprintf(f, "op\t%s\nallow\t%d\nbase\t%d\nopn\t%d\n", sv_op, sv_allow, sv_basev, sv_opn);
    for (int i = 0; i < sv_n; i++) fprintf(f, "item2\t%d\t%d\t%d\t%g\t%d\t%s\n", sv_it[i].kind, sv_it[i].custom, sv_it[i].flag, sv_it[i].tons, sv_it[i].id, sv_it[i].name);
    int written = fflush(f) == 0 && !ferror(f);
    if (fclose(f) != 0) written = 0;
#ifdef _WIN32
    extern int host_replace_storage_file(const char *source, const char *target);
    if (written) written = host_replace_storage_file(temporary, path);
#else
    if (written) written = rename(temporary, path) == 0;
#endif
    if (!written) {
        fprintf(stderr, "[salvage] could not replace storage state; retaining the previous file\n");
        remove(temporary);
    }
    return written;
}
static int sv_load(void) {
    char path[1024];
    if (!sv_state_file(path, sizeof path)) {
        if (sv_loaded) sv_forget_owner();
        return 0;
    }
    if (sv_loaded && !strcasecmp(sv_state_path, path)) return 1;
    sv_forget_owner();
    memcpy(sv_state_path, path, strlen(path) + 1);
    sv_loaded = 1;
    /* The legacy campaign-wide files have no owner information. */
    FILE *f = fopen(path, "r");
    char l[256];
    if (!f) return 1;
    while (fgets(l, sizeof l, f)) { sv_trim(l);
        if (!strncmp(l, "op\t", 3)) { snprintf(sv_op, sizeof sv_op, "%s", l + 3); continue; }
        if (!strncmp(l, "base\t", 5)) { sv_basev = atoi(l + 5); continue; }
        if (!strncmp(l, "opn\t", 4)) { sv_opn = atoi(l + 4); if (sv_opn < 1) sv_opn = 1; continue; }
        if (!strncmp(l, "allow\t", 6)) { sv_allow = atoi(l + 6); continue; }
        if (sv_n >= SV_MAX) continue;
        SvItem *it = &sv_it[sv_n]; char nm[64] = ""; float tn = 1; memset(it, 0, sizeof *it);
        if (!strncmp(l, "item2\t", 6) && sscanf(l + 6, "%d\t%d\t%d\t%f\t%d\t%63[^\n]", &it->kind, &it->custom, &it->flag, &tn, &it->id, nm) == 6) { }
        else if (!strncmp(l, "item\t", 5) && sscanf(l + 5, "%d\t%d\t%d\t%f\t%63[^\n]", &it->kind, &it->custom, &it->flag, &tn, nm) == 5) {   /* c579 state: room = storage */
            it->flag = (it->flag & 1) ? SVF_STORE : 0; it->id = sv_id(nm, it->kind); }
        else continue;
        float current_tons;
        it->tons = sv_is_heat_sink(nm, it->kind) ? 0 : sv_table("C:\\MW4\\mw4x\\cl_salvage_tons.txt", nm, it->kind, &current_tons) ? current_tons : tn;
        if (it->id < 0) it->id = sv_id(nm, it->kind);
        if (it->kind == 2 && (it->flag & SVF_BARE_MECH) && tn > 0 && tn <= 200)
            it->tons = tn;
        snprintf(it->name, sizeof it->name, "%s", nm); sv_n++; }
    fclose(f);
    return 1;
}
static uint32_t sv_campaign(void) {   /* career (campaign status) object, as DS / the ABL salvage functions get it */
    uint32_t p = R32(0x822cccu); if (!p) return 0;
    uint32_t m = R32(p) ^ R32(0x822cc8u); if (!m) return 0;
    uint32_t c = R32(m + 0x34u) ^ 0x85739531u; return (c == 0 || c == 0x85739531u) ? 0 : c;
}
/* call a thiscall game function with a string and optionally a count, the string placed in guest stack scratch */
static void sv_call(CPU *C, uint32_t fn, uint32_t self, const char *s, int with_count) {
    CPU sv = *C;
    C->esp = (C->esp - 0x200u) & ~15u; uint32_t g = C->esp; snprintf((char *)GP(g), 0x100, "%s", s);
    C->esp -= 0x20u;
    if (with_count) { C->esp -= 4; W32(C->esp, 1); }
    C->esp -= 4; W32(C->esp, g); C->ecx = self; guest_call(C, fn);
    *C = sv;
}
/* the career's mech records: ids into out[] (max n), or remove the first free record with mech id rm (returns 1) */
static int sv_mechs(CPU *C, uint32_t camp, int *out, int n, int rm) {
    CPU sv = *C; int cnt = 0, removed = 0; uint32_t hit = 0, list = camp + 0x44u;
    C->esp = (C->esp - 0x400u) & ~15u; uint32_t it = C->esp + 0x200u; memset(GP(it), 0, 0x40);
    C->esp -= 0x20u; C->esp -= 4; W32(C->esp, list); C->ecx = it; guest_call(C, 0x47b9d0u);
    W32(it, 0x760920u);
    for (int guard = 0; guard < 4096; guard++) {
        C->esp = it - 0x40u; C->ecx = it; guest_call(C, 0x47bad0u); uint32_t e = C->eax; if (e < 0x10000u) break;
        int mid = (int)R32(e + 0x24u), st = (int)R32(e + 0x20u);
        if (rm >= 0) { if (st != 2 && mid == rm) { if (hit) { hit = 0; break; } hit = e; } }
        else if (cnt < n) out[cnt++] = mid;
    }
    C->esp = it - 0x40u; C->ecx = it; guest_call(C, 0x47ba70u);
    if (hit) { C->esp = it - 0x40u; C->esp -= 4; W32(C->esp, hit); C->ecx = list; guest_call(C, 0x47aab0u); removed = 1; }
    *C = sv; return rm >= 0 ? removed : cnt;
}
static void sv_logf(const char *fmt, ...);
/* Use the same live inventory list that supplies the Storage UI. */
static int sv_free_count(uint32_t manager, int id) {
    if (manager < 0x10000u || id < 0) return 0;
    for (uint32_t node = R32(manager + 0x1cu), guard = 0;
         node >= 0x10000u && guard < 4096; node = R32(node + 0x10u), ++guard) {
        if ((int)R32(node + 0x18u) != id) continue;
        uint32_t record = R32(node + 0xcu);
        if (record >= 0x10000u) return (int)R32(record + 0x1cu);
    }
    return 0;
}
/* Remember the current session's verified transfers across shell rebuilds.
   A campaign load starts a new inventory context. */
typedef struct { SvItem item; int original, expected; } SvTransfer;
static SvTransfer sv_transfers[SV_MAX];
static int sv_transfer_count;
static uint32_t sv_transfer_career;
static int sv_transfer_mode, sv_check_rebuild, sv_reapplying;

static void sv_remember_transfer(uint32_t career, const SvItem *item, int before, int after) {
    if (sv_reapplying) return;
    if (career != sv_transfer_career || sv_mode() != sv_transfer_mode) {
        sv_transfer_count = 0;
        sv_transfer_career = career;
        sv_transfer_mode = sv_mode();
    }
    for (int i = 0; i < sv_transfer_count; ++i) {
        SvTransfer *entry = &sv_transfers[i];
        if (entry->item.id != item->id || (entry->item.kind == 2) != (item->kind == 2)) continue;
        if (entry->expected != before) entry->original = before;
        entry->expected = after;
        return;
    }
    if (sv_transfer_count < SV_MAX)
        sv_transfers[sv_transfer_count++] = (SvTransfer){*item, before, after};
}
/* Registry IDs for imported variants may differ from the saved record's ID.
   Native awards name records with the requested template plus a serial. */
static int sv_award_name_matches(const char *record, const char *template_name) {
    const unsigned char *a = (const unsigned char *)record;
    const unsigned char *b = (const unsigned char *)template_name;
    while (*b) {
        if (!isalnum(*b)) { ++b; continue; }
        while (*a && !isalnum(*a)) ++a;
        if (tolower(*a) != tolower(*b)) return 0;
        ++a;
        ++b;
    }
    while (*a && !isalnum(*a)) ++a;
    while (isdigit(*a)) ++a;
    return *a == 0;
}
static int sv_chassis_count(uint32_t career, const SvItem *item) {
    int count = 0;
    for (uint32_t node = R32(career + 0x50u), guard = 0;
         node >= 0x10000u && guard < 1024; node = R32(node + 0x10u), ++guard) {
        uint32_t record = R32(node + 0xcu);
        if (record < 0x10000u) continue;
        char instance[64] = "";
        uint32_t name = R32(record + 0x10u);
        if (name >= 0x10000u) evf_gstr(name, instance, sizeof instance);
        if ((int)R32(record + 0x24u) == item->id ||
            (instance[0] && sv_award_name_matches(instance, item->name))) ++count;
    }
    return count;
}
/* Native item names can resolve to another registry ID. Compare the
   whole free-stock snapshot around exactly one native grant. */
enum { SV_NATIVE_ID_LIMIT = 4096 };
static void sv_stock_snapshot(uint32_t manager, int *counts) {
    memset(counts, 0, SV_NATIVE_ID_LIMIT * sizeof *counts);
    for (uint32_t node = R32(manager + 0x1cu), guard = 0;
         node >= 0x10000u && guard < 4096; node = R32(node + 0x10u), ++guard) {
        uint32_t id = R32(node + 0x18u), record = R32(node + 0xcu);
        if (id < SV_NATIVE_ID_LIMIT && record >= 0x10000u)
            counts[id] = (int)R32(record + 0x1cu);
    }
}
int sv_bare_loadout_active;
static int sv_batch_transfer;
uint32_t sv_bare_loadout_failed_record;
/* The armor serializer writes nine zone values from +0x180. Keep the
   component and owner's cached mass synchronized with those values. */
static float sv_bare_armor_reduction(uint32_t model, int apply) {
    if (model < 0x10000u) return -1;
    for (uint32_t node = R32(model + 0x34cu), count = 0;
         node >= 0x10000u && count < 1024; node = R32(node + 4u), ++count) {
        uint32_t armor = R32(node);
        if (armor < 0x10000u || R32(armor) != 0x769784u || R32(armor + 0xc4u) != model) continue;
        uint32_t points_per_ton = R32(armor + 0x17cu);
        float armor_mass = RF32(armor + 0x1b0u), mech_mass = RF32(model + 0x3b8u);
        if (!points_per_ton || points_per_ton > 1000 || !(armor_mass >= 0 && armor_mass <= mech_mass && mech_mass <= 200)) return -1;
        float points[9], removed = 0;
        for (unsigned zone = 0; zone < 9; ++zone) {
            float current = RF32(armor + 0x180u + 4u * zone);
            if (!(current >= 0 && current <= 10000)) return -1;
            points[zone] = current > 1.0f ? 1.0f : current;
            removed += current - points[zone];
        }
        float reduction = removed / points_per_ton;
        if (reduction > armor_mass + 0.001f) return -1;
        if (apply) {
            for (unsigned zone = 0; zone < 9; ++zone)
                WF32(armor + 0x180u + 4u * zone, points[zone]);
            WF32(armor + 0x1b0u, armor_mass - reduction);
            WF32(model + 0x3b8u, mech_mass - reduction);
        }
        return reduction;
    }
    return -1;
}

void sv_minimize_bare_armor(uint32_t model) {
    if (sv_bare_loadout_active) sv_bare_armor_reduction(model, 1);
}

static int sv_award_bare_mech(CPU *C, uint32_t camp, const char *name);

/* award one item; for a mech the new record's id is noted (exact id for a later "put back") */
static int sv_award(CPU *C, uint32_t camp, SvItem *it) {
    if (it->kind == 2) {
        if (it->id < 0) return 0;
        int before = sv_chassis_count(camp, it);
        /* -1 is the native sentinel for the registry's default variant.
           Zero overrides both fields with an invalid handle. */
        W32(0x8da368u, it->custom > 0 ? (uint32_t)it->custom : UINT32_MAX);
        if (it->flag & SVF_BARE_MECH) {
            W32(0x8da368u, UINT32_MAX);
            const char *chassis = sv_idname(2, it->id, NULL);
            if (!chassis || !sv_award_bare_mech(C, camp, chassis)) {
                W32(0x8da368u, UINT32_MAX);
                return 0;
            }
        } else
            sv_call(C, 0x661a70u, camp, it->name, 1);
        W32(0x8da368u, UINT32_MAX);
        int after = sv_chassis_count(camp, it);
        sv_logf("mech %s (id %d): roster %d -> %d", it->name, it->id, before, after);
        if (after != before + 1) return 0;
        sv_remember_transfer(camp, it, before, after);
        return 1;
    }
    uint32_t mgr = R32(camp + 0x18u);
    if (mgr < 0x10000u || it->id < 0) return 0;
    int before[SV_NATIVE_ID_LIMIT], after[SV_NATIVE_ID_LIMIT];
    sv_stock_snapshot(mgr, before);
    sv_call(C, it->kind == 1 ? 0x5ed4c0u : 0x5ed590u, mgr, it->name, 1);
    sv_stock_snapshot(mgr, after);
    int granted = -1;
    for (int id = 0; id < SV_NATIVE_ID_LIMIT; ++id) {
        if (before[id] == after[id]) continue;
        if (granted >= 0 || after[id] != before[id] + 1) {
            sv_logf("ambiguous inventory change when granting %s", it->name);
            return 0;
        }
        granted = id;
    }
    if (granted < 0) {
        sv_logf("native registry did not add %s (expected id %d)", it->name, it->id);
        return 0;
    }
    if (granted != it->id)
        sv_logf("native registry granted %s as id %d (table id %d)", it->name, granted, it->id);
    it->id = granted;
    sv_remember_transfer(camp, it, before[granted], after[granted]);
    return 1;
}
/* take one item back out of the inventory (the black market's removal); 0 = not there (mounted / sold), -1 = no id */
static int sv_unaward(CPU *C, uint32_t camp, SvItem *it) {
    if (it->id < 0) return -1;
    if (it->kind == 2) return sv_mechs(C, camp, NULL, 0, it->id);
    uint32_t mgr = R32(camp + 0x18u); if (!mgr) return -1;
    int before = sv_free_count(mgr, it->id);
    if (before <= 0) return 0;
    CPU saved = *C;
    C->esp = (C->esp - 0x200u) & ~15u;
    C->esp -= 4;
    W32(C->esp, (uint32_t)it->id);
    C->ecx = mgr;
    guest_call(C, 0x5ed860u);
    *C = saved;
    int after = sv_free_count(mgr, it->id);
    sv_logf("Store %s (native id %d): free stock %d -> %d", it->name, it->id, before, after);
    if (after != before - 1) return 0;
    sv_remember_transfer(camp, it, before, after);
    return 1;
}
static void sv_logf(const char *fmt, ...) {
    char b[400]; va_list ap; va_start(ap, fmt); vsnprintf(b, sizeof b, fmt, ap); va_end(ap);
    fprintf(stderr, "[salvage] %s\n", b);
}
static int sv_inmission;   /* c587b: set at VerifyLaunchData (14), cleared at GetCampaignResults (83) / campaign screen (8) / load (86) */
static int sv_pending(const SvItem *it) { return !(it->flag & (SVF_STORE | SVF_OWNED | SVF_SCRIPT)); }
static void sv_recover_debrief(void) {
    int recovered = 0;
    for (int i = 0; i < sv_n; ++i) {
        SvItem *item = &sv_it[i];
        if (!sv_pending(item)) continue;
        item->flag = SVF_STORE | (item->flag & SVF_BATTLEFIELD);
        ++recovered;
    }
    if (recovered) {
        sv_logf("recovered %d unclaimed debrief item(s) into storage", recovered);
        sv_save();
    }
}
static int sv_used(void) { float t = 0; for (int i = 0; i < sv_n; i++) if ((sv_it[i].flag & SVF_OWNED) || (sv_pending(&sv_it[i]) && (sv_it[i].flag & SVF_MARK))) t += sv_it[i].tons; return (int)(t + 0.5f); }
static int sv_tonsi(const SvItem *it) { int t = (int)(it->tons + 0.5f); return t < 1 ? 1 : t; }
/* c589: everything owned, in tons (logit: one line per item) */
static float sv_mech_tons(uint32_t rec, char *nm, size_t cap) {
    int mid = (int)R32(rec + 0x24u); float t = -1; char inst[64] = "";
    uint32_t sp = R32(rec + 0x10u); if (sp >= 0x10000u) evf_gstr(sp, inst, sizeof inst);
    if (inst[0] && sv_table("C:\\MW4\\mw4x\\cl_salvage_tons.txt", inst, 2, &t)) { snprintf(nm, cap, "%s", inst); return t; }
    const char *n = sv_idname(2, mid, NULL);
    if (n) { char b[64]; snprintf(b, sizeof b, "%s", n); if (!strncasecmp(b, "import_", 7)) memmove(b, b + 7, strlen(b + 7) + 1);
        for (char *q = b; *q; q++) if (*q == '_') *q = ' ';
        snprintf(nm, cap, "%s/%s", inst, b);
        if (sv_table("C:\\MW4\\mw4x\\cl_salvage_tons.txt", b, 2, &t) || sv_table("C:\\MW4\\mw4x\\cl_salvage_tons.txt", n, 2, &t)) return t; }
    else snprintf(nm, cap, "%s/id %d", inst, mid);
    return 50.0f;
}
static float sv_owned(uint32_t camp, int logit) {
    if (!camp) return 0;
    float t = 0, tm = 0, ti = 0; int nm = 0, ni = 0;
    for (uint32_t nd = R32(camp + 0x50u), g = 0; nd >= 0x10000u && g < 1024; nd = R32(nd + 0x10u), g++) {
        uint32_t rec = R32(nd + 0xcu); if (rec < 0x10000u) continue;
        char n[96]; float mt = sv_mech_tons(rec, n, sizeof n); tm += mt; nm++;
        if (logit) sv_logf("  owned mech %s (id %d): %.0f t", n, (int)R32(rec + 0x24u), mt); }
    uint32_t mgr = R32(camp + 0x18u);
    if (mgr >= 0x10000u) for (uint32_t nd = R32(mgr + 0x1cu), g = 0; nd >= 0x10000u && g < 4096; nd = R32(nd + 0x10u), g++) {
        uint32_t rec = R32(nd + 0xcu); if (rec < 0x10000u) continue;
        int c = (int)R32(rec + 0x1cu), iid = (int)R32(nd + 0x18u); if (c <= 0 || c > 999) continue;
        int k = 0; const char *n = sv_idname(0, iid, &k); float it = n ? sv_tons(n, k) : 1.0f;
        ti += it * c; ni += c;
        if (logit) sv_logf("  owned %s x%d: %.1f t", n ? n : "?", c, it * c); }
    t = tm + ti;
    if (logit) sv_logf("owned: %d mech(s) %.0f t + %d weapon(s) / component(s) %.0f t = %.0f t", nm, tm, ni, ti, t);
    return t;
}
static int sv_cap(uint32_t camp) {
    if (sv_basev < 0 && camp) { sv_basev = (int)(sv_owned(camp, 1) + 0.5f); sv_logf("inventory limit starts at what you own now: %d t (+%d t, +%d t per later operation)", sv_basev, sv_start, sv_perop); sv_save(); }
    return (sv_basev < 0 ? 0 : sv_basev) + sv_start + sv_perop * (sv_opn - 1);
}
static float sv_marked(void) { float t = 0; for (int i = 0; i < sv_n; i++) if (sv_pending(&sv_it[i]) && (sv_it[i].flag & SVF_MARK)) t += sv_it[i].tons; return t; }
static float sv_stored(void) { float t = 0; for (int i = 0; i < sv_n; i++) if (sv_it[i].flag & SVF_STORE) t += sv_it[i].tons; return t; }
static void sv_add(int kind, const char *name, int custom, int flag) {
    if (sv_n >= SV_MAX || !name[0]) return;
    SvItem *it = &sv_it[sv_n]; memset(it, 0, sizeof *it);
    snprintf(it->name, sizeof it->name, "%s", name); for (char *q = it->name; *q; q++) *q = (char)tolower((unsigned char)*q);
    it->kind = kind; it->custom = custom; it->flag = flag; it->tons = sv_tons(it->name, kind); it->id = kind == 2 ? sv_id(it->name, 2) : sv_id(it->name, kind);
    sv_n++;
}
static void sv_drop(int mask) { int k = 0; for (int i = 0; i < sv_n; i++) { if (sv_it[i].flag & mask) continue; sv_it[k++] = sv_it[i]; } sv_n = k; }
/* Mirror stock ABL purges in the records owned by Storage. Weapon
   clears preserve components. Only known battlefield chassis are candidates
   for the non-mission-mech purge. */
static void sv_abl_inventory_purge(uint32_t handler) {
    if (!sv_inmission || !sv_campaign()) return;
    sv_cfg();
    if (!sv_load()) return;
    int weapon = handler == 0x5d1660u;
    int keep = 0, removed = 0;
    for (int i = 0; i < sv_n; ++i) {
        SvItem *item = &sv_it[i];
        int matches = weapon ? item->kind == 0 :
            item->kind == 2 && (item->flag & SVF_BATTLEFIELD);
        if (matches && !(item->flag & SVF_OWNED)) ++removed;
        else sv_it[keep++] = *item;
    }
    sv_n = keep;
    // The native purge changes inventory legitimately. Old transfer replays
    // must not restore entries that the script just removed.
    keep = 0;
    for (int i = 0; i < sv_transfer_count; ++i) {
        SvTransfer *entry = &sv_transfers[i];
        if (weapon ? entry->item.kind == 0 : entry->item.kind == 2) continue;
        sv_transfers[keep++] = *entry;
    }
    sv_transfer_count = keep;
    if (removed) {
        sv_logf("ABL inventory purge removed %d queued or stored salvage entries", removed);
        sv_save();
    }
}
static int sv_won_done;
static void sv_reset_owner_runtime(void) {
    sv_transfer_count = 0;
    sv_transfer_career = 0;
    sv_check_rebuild = 0;
    sv_won_done = 0;
}
/* gen_patches.py c587: mission-script salvage (ABL) - held as "this mission" while the selection is on */
int host_salv_script(CPU *C, int kind, uint32_t name, uint32_t count) {
    (void)C; if (!sv_inmission || !sv_active() || !sv_campaign() || name < 0x10000u) return 0;   /* c587b: only during a mission (campaign start gives the starting inventory the same way) */
    sv_cfg(); if (!sv_load()) return 0;
    char n[64]; evf_gstr(name, n, sizeof n); if (!n[0]) return 0;
    int c = (int)count;
    if (c < 1 || c > SV_MAX - sv_n) return 0;
    int first = sv_n;
    for (int i = 0; i < c; i++) sv_add(kind, n, 0, sv_won_done ? 0 : SVF_SCRIPT);
    if (!sv_save()) {
        sv_n = first;
        sv_logf("scripted salvage was not saved; using the native award for %s x%d", n, c);
        return 0;
    }
    sv_logf("mission script salvage held: %s x%d (%s)", n, c, kind == 2 ? "mech" : kind == 1 ? "component" : "weapon");
    return 1;
}
static void sv_won(int from_result);
/* gen_patches.py: 0x8bb77b, DS award loop start (mission won) */
void host_salv_capture(CPU *C, uint32_t camp) {
    (void)camp;
    if (!sv_on()) return; sv_cfg(); if (!sv_enabled) return;
    if (!sv_active()) { sv_logf("salvage tonnage limit off (Options > Video): stock salvage, everything awarded"); return; }
    if (!sv_load()) return;
    SvItem previous[SV_MAX];
    int previous_n = sv_n, previous_allow = sv_allow, previous_opn = sv_opn, previous_won = sv_won_done;
    char previous_op[sizeof sv_op];
    memcpy(previous, sv_it, (size_t)sv_n * sizeof *sv_it);
    memcpy(previous_op, sv_op, sizeof sv_op);
    sv_won(0);
    uint32_t n = R32(0x8c0190u); if (n > 256) n = 256;
    int first = sv_n, got = 0;
    for (uint32_t i = 0; i < n; i++) {
        uint32_t np = R32(0x8c05acu + 4u * i); if (np < 0x10000u) continue;
        char nm[64]; evf_gstr(np, nm, sizeof nm); if (!nm[0]) continue;
        sv_add((int)R32(0x8c09acu + 4u * i), nm, (int)R32(0x8d9800u + 4u * i), SVF_BATTLEFIELD); got++;
    }
    if (sv_n - first != got || !sv_save()) {
        memcpy(sv_it, previous, (size_t)previous_n * sizeof *sv_it);
        memcpy(sv_op, previous_op, sizeof sv_op);
        sv_n = previous_n;
        sv_allow = previous_allow;
        sv_opn = previous_opn;
        sv_won_done = previous_won;
        sv_logf("battlefield salvage was not saved; native awards remain enabled");
        return;
    }
    W32(0x8c0190u, 0);   /* Native awards are suppressed only after the ledger has the full batch. */
    int pend = 0; for (int i = 0; i < sv_n; i++) pend += sv_pending(&sv_it[i]);
    sv_logf("mission %s (operation %s): %d item(s) to pick (%d from the battlefield)", evf_mission, sv_op, pend, got);
}
/* c587c: a won mission (DS capture, or the campaign result read after GetCampaignResults when DS did not run - missions
   with no battlefield salvage never reach 0x8bb77b): operation check, allowance, this mission's script rewards -> pick */
static void sv_won(int from_result) {
    if (sv_won_done) return; sv_won_done = 1;
    char op[64]; sv_mission_op(evf_mission, op, sizeof op);
    if (strcasecmp(op, sv_op)) {   /* c589: a new operation raises the inventory cap */
        if (sv_op[0]) sv_opn++;
        sv_logf("operation %s -> %s (operation #%d)", sv_op[0] ? sv_op : "?", op, sv_opn);
        snprintf(sv_op, sizeof sv_op, "%s", op); sv_allow = 0;
    }
    /* Keep ordinary storage. Only last mission's overflow expires on a win. */
    int before = sv_n;
    sv_drop(SVF_OVERFLOW);
    if (before != sv_n) sv_logf("%d overflow salvage item(s) expired", before - sv_n);
    sv_drop(SVF_OWNED);
    for (int i = 0; i < sv_n; i++) sv_it[i].flag &= ~SVF_MARK;
    int sc = 0; for (int i = 0; i < sv_n; i++) if (sv_it[i].flag & SVF_SCRIPT) { sv_it[i].flag = 0; sc++; }   /* this mission's script rewards */
    sv_allow += sv_budget;
    if (from_result) { sv_logf("mission %s won (operation %s): %d script reward(s) to pick", evf_mission, sv_op, sc); sv_save(); }
}
static void sv_setstr(CPU *C, uint32_t slot, const char *s) {
    uint32_t old = R32(slot);
    if (old) { CPU sv = *C; C->esp -= 4; W32(C->esp, old); guest_call(C, 0x407530u); *C = sv; W32(slot, 0); }
    CPU sv = *C; C->esp -= 4; W32(C->esp, 0); C->esp -= 4; W32(C->esp, 0x80); guest_call(C, 0x406f80u); uint32_t p = C->eax; *C = sv;
    if (p) { snprintf((char *)GP(p), 0x80, "%s", s); W32(slot, p); }
}
static int sv_icon(const SvItem *it) { return it->id < 0 ? -1 : it->kind == 2 ? 1000 + it->id : it->id; }
/* fill script arrays (name / tons / flag / icon) with the items idx[0..n) */
static void sv_fill(CPU *C, uint32_t aN, uint32_t aT, uint32_t aF, uint32_t aI, const int *idx, int n) {
    for (int i = 0; i < n; i++) { SvItem *it = &sv_it[idx[i]];
        if (aN) sv_setstr(C, aN + 4u * i, it->name);
        if (aT) W32(aT + 4u * i, (uint32_t)sv_tonsi(it));
        if (aF) W32(aF + 4u * i, sv_is_heat_sink(it->name, it->kind) ? 4u : (uint32_t)(it->flag & SVF_MARK));
        if (aI) W32(aI + 4u * i, (uint32_t)sv_icon(it)); }
}
static void sv_fill_storage(CPU *C, const SvItem *items, uint32_t names, uint32_t tons, uint32_t icons,
                            const int *indices, const int *quantities, int count) {
    static const char *category[] = {"Weapon", "Component", "Mech"};
    for (int row = 0; row < count; ++row) {
        const SvItem *item = &items[indices ? indices[row] : row];
        char name[96], weight[32];
        const char *label = item->name;
        if (item->kind == 2) {
            const char *chassis = sv_idname(2, item->id, NULL);
            if (chassis && ((indices && (item->flag & SVF_BARE_MECH)) ||
                            !strncasecmp(label, "MP3.1 Import", 12)))
                label = chassis;
            if (!strncasecmp(label, "Import_mp31_", 12)) label += 12;
            else if (!strncasecmp(label, "Import_", 7)) label += 7;
        }
        snprintf(name, sizeof name, "%s: %s",
                 (unsigned)item->kind < 3 ? category[item->kind] : "Item", label);
        snprintf(weight, sizeof weight, "%g t%s", (double)item->tons, (item->flag & SVF_OVERFLOW) ? "*" : "");
        if (quantities && quantities[row] > 1) {
            size_t length = strlen(name);
            snprintf(name + length, sizeof name - length, " x%d", quantities[row]);
        }
        if (names) sv_setstr(C, names + 4u * row, name);
        if (tons) sv_setstr(C, tons + 4u * row, weight);
        if (icons) W32(icons + 4u * row, (uint32_t)sv_icon(item));
    }
}
/* Build the transfer list from the current save's free inventory. The
   salvage sidecar can outlive a save and cannot establish ownership. */
static SvItem sv_available[64];
static int sv_available_quantity[64];
static uint32_t sv_available_mech[64];

static uint32_t sv_market_call(CPU *C, uint32_t scratch, uint32_t fn,
                               uint32_t self, int argc, const uint32_t *args) {
    C->ecx = self;
    C->esp = scratch;
    for (int i = argc; i > 0; --i) {
        C->esp -= 4;
        W32(C->esp, args[i - 1]);
    }
    guest_call(C, fn);
    return C->eax;
}

/* The Market creates a scenario registry if slot 5 is empty and tears
   it down on exit. Storage can borrow an existing registry or own one
   for the duration of the native loadout read. */
static uint32_t sv_open_loadout_scope(CPU *C, uint32_t stack, uint32_t context) {
    if (R32(context + 0x14u) != 0x85739531u || R32(0x82321cu)) return 0;
    uint32_t size = 0x1c18u;
    uint32_t allocation = sv_market_call(C, stack, 0x46d2e0u, 0, 1, &size);
    if (allocation < 0x10000u) return 0;
    uint32_t scenario = sv_market_call(C, stack, 0x531180u, allocation, 0, NULL);
    uint32_t registration[] = {scenario, 5};
    sv_market_call(C, stack, 0x52dca0u, 0, 2, registration);
    return scenario;
}

static void sv_close_loadout_scope(CPU *C, uint32_t stack, uint32_t scenario) {
    if (!scenario) return;
    uint32_t release = 1, slot = 5;
    sv_market_call(C, stack, 0x5316f0u, scenario, 1, &release);
    sv_market_call(C, stack, 0x52dc80u, 0, 1, &slot);
}

static int sv_award_bare_mech(CPU *C, uint32_t camp, const char *name) {
    CPU saved = *C;
    uint32_t stack = (C->esp - 0x500u) & ~15u;
    uint32_t scenario = 0;
    if (R32(0x823218u) < 0x10000u) {
        uint32_t global = R32(0x822cccu);
        uint32_t context = global >= 0x10000u ? R32(global) ^ R32(0x822cc8u) : 0;
        if (context >= 0x10000u) {
            uint32_t rules = R32(context + 0xcu) ^ 0x85739531u;
            if (rules >= 0x10000u && rules != 0x85739531u)
                scenario = sv_open_loadout_scope(C, stack, context);
        }
        if (!scenario || R32(0x823218u) < 0x10000u) {
            sv_close_loadout_scope(C, stack, scenario);
            *C = saved;
            sv_logf("Take bare mech %s: campaign loadout scope unavailable", name);
            return 0;
        }
    }
    C->esp = stack;
    sv_bare_loadout_failed_record = 0;
    sv_bare_loadout_active = sv_batch_transfer ? 2 : 1;
    sv_call(C, 0x661d00u, camp, name, 0);
    sv_bare_loadout_active = 0;
    uint32_t failed_record = sv_bare_loadout_failed_record;
    if (failed_record) {
        sv_market_call(C, stack, 0x47aab0u, camp + 0x44u, 1, &failed_record);
        sv_logf("Take bare mech %s: native loadout unavailable, provisional record removed", name);
    }
    sv_close_loadout_scope(C, stack, scenario);
    *C = saved;
    return !failed_record;
}

/* Mirror native weapon removal: subtract the weapon model's base
   weight and its extra full tons of ammunition. */
static float sv_stripped_mass(CPU *C, uint32_t stack, uint32_t model,
                              const uint32_t *weapons, uint32_t count) {
    float armor = sv_bare_armor_reduction(model, 0);
    float original = RF32(model + 0x3b8u);
    if (!(armor >= 0 && original > 0 && original <= 200)) return 0;
    float mass = original - armor;
    for (uint32_t i = 0; i < count; ++i) {
        uint32_t weapon = weapons[i], wrapper = weapon + 0x78u;
        uint32_t vtable = R32(wrapper);
        if (vtable < 0x10000u) return 0;
        uint32_t getter = R32(vtable + 4u);
        if (getter < 0x10000u) return 0;
        uint32_t definition = sv_market_call(C, stack, getter, wrapper, 0, NULL);
        if (definition < 0x10000u) return 0;
        float weight = RF32(definition + 0x1cu);
        if (!(weight >= 0 && weight <= original)) return 0;
        mass -= weight;
        if ((int32_t)R32(definition + 0x40u) > 0) {
            uint32_t ammo = R32(weapon + 0x1acu);
            int rounds = (int)sv_market_call(C, stack, 0x572e90u, 0, 1, &ammo);
            int per_ton = (int)sv_market_call(C, stack, 0x63cc70u, weapon, 0, NULL);
            if (rounds > 0 && per_ton <= 0) return 0;
            if (rounds > 0) mass -= rounds / per_ton - 1;
        }
    }
    return mass > 0 && mass <= original ? mass : 0;
}

/* Match the Market trade's return of mounted weapons. Remove the exact
   record selected by the player, never another mech of the same chassis. */
static int sv_store_mech(CPU *C, uint32_t camp, uint32_t record, SvItem *item, float room) {
    uint32_t manager = R32(camp + 0x18u);
    uint32_t global = R32(0x822cccu);
    uint32_t weapon_class = R32(0x847ba8u);
    uint32_t registry = R32(0x823218u);
    if (record < 0x10000u || manager < 0x10000u || global < 0x10000u ||
        weapon_class < 0x10000u ||
        R32(record + 0x20u) == 2u || sv_id(item->name, 2) < 0) {
        sv_logf("Store mech %s refused: record %08x, inventory %08x, context %08x, class %08x, registry %08x",
                item->name, record, manager, global, weapon_class, registry);
        return 0;
    }
    uint32_t context = R32(global) ^ R32(0x822cc8u);
    uint32_t rules = context >= 0x10000u ? R32(context + 0xcu) ^ 0x85739531u : 0;
    if (rules < 0x10000u || rules == 0x85739531u) {
        sv_logf("Store mech %s: campaign rules unavailable", item->name);
        return 0;
    }

    int count = 0, present = 0;
    for (uint32_t node = R32(camp + 0x50u); node >= 0x10000u && count < 1024; node = R32(node + 0x10u)) {
        ++count;
        present |= R32(node + 0xcu) == record;
    }
    if (!present || count <= 1 || count >= 1024) return 0;

    CPU saved = *C;
    uint32_t stack = (C->esp - 0x500u) & ~15u;
    uint32_t scenario = 0;
    if (registry < 0x10000u) {
        scenario = sv_open_loadout_scope(C, stack, context);
        registry = R32(0x823218u);
        if (!scenario || registry < 0x10000u) {
            sv_logf("Store mech %s: campaign loadout scope unavailable", item->name);
            sv_close_loadout_scope(C, stack, scenario);
            *C = saved;
            return 0;
        }
    }
    uint32_t handle = stack + 0x100u, wrapper = stack + 0x120u;
    uint32_t filter = stack + 0x140u, iterator = stack + 0x160u;
    W32(handle, R32(record + 0x18u));
    uint32_t wrap_args[] = {handle, 1};
    sv_market_call(C, stack, 0x536d10u, wrapper, 2, wrap_args);
    uint32_t mode = sv_market_call(C, stack, 0x5339d0u, registry, 0, NULL);
    if (mode < 0x10000u) {
        sv_market_call(C, stack, 0x536f80u, wrapper, 0, NULL);
        sv_close_loadout_scope(C, stack, scenario);
        *C = saved;
        return 0;
    }
    W32(filter, R8(mode));
    W16(filter + 2u, R16(mode + 2u));
    uint32_t resolve_args[] = {wrapper, filter, 1};
    uint32_t model = sv_market_call(C, stack, 0x53ea30u, 0, 3, resolve_args);
    if (model < 0x10000u) {
        sv_logf("Store mech %s: native loadout lookup returned %08x", item->name, model);
        sv_market_call(C, stack, 0x536f80u, wrapper, 0, NULL);
        sv_close_loadout_scope(C, stack, scenario);
        *C = saved;
        return 0;
    }
    W32(iterator, 0x76bf4cu);
    W32(iterator + 8u, R32(model + 0x34cu));
    uint32_t weapons[128], quantity = 0;
    for (uint32_t part = sv_market_call(C, stack, 0x470ef0u, iterator, 0, NULL);
         part && quantity < 128;
         part = sv_market_call(C, stack, 0x470ef0u, iterator, 0, NULL)) {
        uint32_t type = R32(part + 4u);
        if (type >= 0x10000u && (sv_market_call(C, stack, 0x47a040u, type, 1, &weapon_class) & 0xffu))
            weapons[quantity++] = part;
    }
    float stripped = quantity < 128 ? sv_stripped_mass(C, stack, model, weapons, quantity) : 0;
    if (stripped > 0) item->tons = stripped;
    if (quantity == 128 || item->tons > room) {
        sv_market_call(C, stack, 0x536f80u, wrapper, 0, NULL);
        sv_close_loadout_scope(C, stack, scenario);
        *C = saved;
        return 0;
    }
    for (uint32_t i = 0; i < quantity; ++i) {
        /* The stock trade obtains a name from the mounted slot code.
           Mods can reuse that code. Inventory is keyed by the weapon
           definition's ID, so the stored name must come from that ID. */
        uint32_t wrapper = weapons[i] + 0x78u;
        uint32_t getter = R32(R32(wrapper) + 4u);
        uint32_t definition = sv_market_call(C, stack, getter, wrapper, 0, NULL);
        int id = definition >= 0x10000u ? (int)R32(definition + 0x2cu) : -1;
        const char *name = id >= 0 ? sv_idname(0, id, NULL) : NULL;
        uint32_t shown = stack + 0x200u;
        if (name) {
            snprintf((char *)GP(shown), 64, "%s", name);
        } else {
            uint32_t query[] = {R32(weapons[i] + 0x16cu), 0};
            shown = sv_market_call(C, stack, 0x5906d0u, rules, 2, query);
            sv_logf("Store mech %s: weapon ID %d has no registered label", item->name, id);
        }
        uint32_t grant[] = {weapons[i], shown, 0};
        sv_market_call(C, stack, 0x5ed660u, manager, 3, grant);
    }
    sv_market_call(C, stack, 0x47aab0u, camp + 0x44u, 1, &record);
    sv_market_call(C, stack, 0x536f80u, wrapper, 0, NULL);
    sv_close_loadout_scope(C, stack, scenario);
    *C = saved;
    for (uint32_t node = R32(camp + 0x50u), guard = 0;
         node >= 0x10000u && guard < 1024; node = R32(node + 0x10u), ++guard)
        if (R32(node + 0xcu) == record) return 0;
    for (int i = 0; i < sv_transfer_count; ++i) {
        SvTransfer *entry = &sv_transfers[i];
        if (entry->item.kind == 2 && (entry->item.id == item->id || !strcasecmp(entry->item.name, item->name)))
            entry->original = entry->expected = sv_chassis_count(camp, &entry->item);
    }
    sv_logf("Stored bare %s and returned %u weapons via Market inventory rules", item->name, quantity);
    return 1;
}
static int sv_available_count(uint32_t camp) {
    int count = 0;
    if (!camp) return 0;
    /* List owned chassis for reference. Whole-mech transfers need a serialized build. */
    for (uint32_t node = R32(camp + 0x50u), guard = 0;
         node >= 0x10000u && guard < 1024 && count < 64;
         node = R32(node + 0x10u), ++guard) {
        uint32_t record = R32(node + 0xcu);
        if (record < 0x10000u) continue;
        SvItem *item = &sv_available[count];
        sv_available_mech[count] = record;
        sv_available_quantity[count++] = 1;
        *item = (SvItem){.kind = 2, .id = (int)R32(record + 0x24u)};
        char label[96], instance[64] = "";
        item->tons = sv_mech_tons(record, label, sizeof label);
        uint32_t name = R32(record + 0x10u);
        if (name >= 0x10000u) evf_gstr(name, instance, sizeof instance);
        if (!sv_idname(2, item->id, NULL)) {
            snprintf(item->name, sizeof item->name, "%.44s (unknown chassis)", label);
        } else {
            snprintf(item->name, sizeof item->name, "%s", instance);
            item->flag = SVF_BARE_MECH;
        }
    }
    uint32_t manager = R32(camp + 0x18u);
    if (manager < 0x10000u) return count;
    for (int category = 1; category >= 0; --category) {
        for (uint32_t node = R32(manager + 0x1cu), guard = 0;
             node >= 0x10000u && guard < 4096 && count < 64;
             node = R32(node + 0x10u), ++guard) {
            uint32_t record = R32(node + 0xcu);
            if (record < 0x10000u) continue;
            int quantity = (int)R32(record + 0x1cu);
            if (quantity <= 0 || quantity > 999) continue;
            int kind = -1, id = (int)R32(node + 0x18u);
            const char *name = sv_idname(0, id, &kind);
            if (!name || kind != category || sv_is_heat_sink(name, kind)) continue;
            sv_available_quantity[count] = quantity;
            SvItem *item = &sv_available[count++];
            *item = (SvItem){.kind = kind, .id = id, .tons = sv_tons(name, kind)};
            snprintf(item->name, sizeof item->name, "%s", name);
        }
    }
    return count;
}
static int sv_pick(int what, int *idx, int max) {   /* 0 pending mechs, 1 pending weapons/components, 2 storage, 3 owned (this operation) */
    int n = 0;
    if (what == 1) {
        for (int kind = 0; kind <= 1; ++kind)
            for (int i = 0; i < sv_n && n < max; ++i)
                if (sv_it[i].kind == kind && sv_pending(&sv_it[i])) idx[n++] = i;
        return n;
    }
    if (what == 2 || what == 3) {
        int flag = what == 2 ? SVF_STORE : SVF_OWNED;
        for (int kind = 2; kind >= 0; --kind)
            for (int i = 0; i < sv_n && n < max; ++i)
                if (sv_it[i].kind == kind && (sv_it[i].flag & flag) && !sv_is_heat_sink(sv_it[i].name, kind)) idx[n++] = i;
        return n;
    }
    for (int i = 0; i < sv_n && n < max; i++) { SvItem *it = &sv_it[i]; int ok = 0;
        if (what == 0) ok = sv_pending(it) && it->kind == 2; else if (what == 1) ok = sv_pending(it) && it->kind != 2;
        else if (what == 2) ok = (it->flag & SVF_STORE) != 0; else ok = (it->flag & SVF_OWNED) != 0;
        if (ok && (what != 2 || !sv_is_heat_sink(it->name, it->kind))) idx[n++] = i; }
    return n;
}

/* Equipment stacks share a registered ID, unit weight and overflow state.
   A mech is always its own row. */
static int sv_same_storage_stack(const SvItem *a, const SvItem *b) {
    return a == b || (a->kind != 2 && a->kind == b->kind && a->id == b->id &&
        (a->id >= 0 || !strcasecmp(a->name, b->name)) && a->tons == b->tons &&
        ((a->flag ^ b->flag) & SVF_OVERFLOW) == 0);
}

static int sv_storage_rows(int *rows, int *quantities) {
    int entries[SV_MAX];
    int count = sv_pick(2, entries, SV_MAX);
    int visible = 0;
    for (int i = 0; i < count; ++i) {
        int row = 0;
        while (row < visible && !sv_same_storage_stack(&sv_it[rows[row]], &sv_it[entries[i]]))
            ++row;
        if (row < visible) {
            if (quantities) ++quantities[row];
        } else if (visible < 64) {
            rows[visible++] = entries[i];
            if (quantities) quantities[row] = 1;
        }
    }
    return visible;
}

/* gen_patches.py: 0x8abd81 (shell callback hook); args = guest array {id, arg pointers...} */
/* c582: campaign trace (user: "sometimes after completing a mission the game returns me to the first mission ... I can still load my
   latest save" - the save written then is a brand-new campaign). Every campaign shell callback is logged with the campaign object
   and the career status object, to mw4x\cl_campaign_trace.txt and the console ("[camptrace]"); the mission result (83) is read
   back at the next callback. MW4X64_CAMPTRACE=0 = off. */
static void ct_log(CPU *C, uint32_t id, uint32_t args) {
    static int on = -1; if (on < 0) { const char *e = getenv("MW4X64_CAMPTRACE"); on = !(e && *e == '0'); }
    if (!on) return;
    static const struct { uint32_t id; const char *n; } T[] = { {8, "InitCampaignScreen"}, {9, "StartCampaignMission"}, {12, "InitCampaignMechLab"},
        {13, "CampaignSelectPilot"}, {14, "VerifyLaunchData"}, {18, "CreateNewPilot"}, {19, "SelectPilot"}, {34, "CampaignSetMission"},
        {79, "GetPlayerStatus"}, {83, "GetCampaignResults"}, {85, "CampaignGetGames"}, {86, "CampaignLoadGame"}, {87, "LoadMissionName"},
        {90, "CampaignPlayIntro"}, {91, "CampaignPlayEnd"}, {903, "SetCampaignMode"}, {904, "GetCampaignMode"} };
    static uint32_t res83; static uint32_t last_id = 0xffffffffu;
    const char *nm = NULL; for (size_t i = 0; i < sizeof T / sizeof T[0]; i++) if (T[i].id == id) nm = T[i].n;
    char extra[200]; extra[0] = 0;
    if (res83) { snprintf(extra, sizeof extra, " | mission result read back: %d (0 fail, 1 success)", (int)R32(res83)); res83 = 0; }
    if (!nm) { if (extra[0]) { fprintf(stderr, "[camptrace]%s\n", extra); } return; }
    if (id == 904u && last_id == 904u) return;   /* polled every frame by some screens */
    last_id = id;
    if (id == 83u) res83 = R32(args + 4);
    uint32_t camp = R32(0x8475d4u), cs = sv_campaign();
    char a1[80] = ""; if (id == 86u || id == 87u) { uint32_t p = R32(args + 4); if (p > 0x10000u) { uint32_t sp = R32(p); if (sp > 0x10000u) evf_gstr(sp, a1, sizeof a1); } }
    if (id == 903u) { uint32_t p = R32(args + 4); if (p > 0x10000u) snprintf(a1, sizeof a1, "mode -> %d", (int)R32(p)); }
    char line[512]; snprintf(line, sizeof line, "%s (%u) campaign %08x career %08x mission %s%s%s%s", nm, id, camp, cs, evf_mission, a1[0] ? " [" : "", a1, a1[0] ? "]" : "");
    fprintf(stderr, "[camptrace] %s%s\n", line, extra);
    FILE *f = fopen(host_path("C:\\MW4\\mw4x\\cl_campaign_trace.txt"), "a");
    if (f) { time_t t = time(NULL); char ts[32]; strftime(ts, sizeof ts, "%Y-%m-%d %H:%M:%S", localtime(&t)); fprintf(f, "%s  %s%s\n", ts, line, extra); fclose(f); }
    (void)C;
}
/* Use the same serializer and arguments as the stock MechLab exit.
   Its native archive contains the campaign, salvage, Market and mech table. */
static void sv_save_campaign(CPU *C, uint32_t career) {
    if (!career || career != sv_campaign()) return;
    uint32_t save_slot = R32(career + 0x5cu);
    if (!save_slot || R32(career + 0x18u) < 0x10000u) {
        sv_logf("campaign save unavailable for current transfer");
        return;
    }
    CPU saved = *C;
    C->esp = (C->esp - 0x80u) & ~15u;
    C->esp -= 4; W32(C->esp, 0);
    C->esp -= 4; W32(C->esp, 0);
    C->esp -= 4; W32(C->esp, save_slot);
    C->ecx = career;
    sv_logf("calling native campaign serializer after salvage update");
    guest_call(C, 0x660510u);
    *C = saved;
    sv_logf("native campaign serializer returned after salvage update");
}

static void sv_after_shell_rebuild(CPU *C, uint32_t career) {
    if (!sv_load() || !career || career != sv_transfer_career || sv_mode() != sv_transfer_mode) return;
    uint32_t manager = R32(career + 0x18u);
    if (manager < 0x10000u) return;
    sv_reapplying = 1;
    for (int i = 0; i < sv_transfer_count; ++i) {
        SvTransfer *entry = &sv_transfers[i];
        int count = entry->item.kind == 2 ? sv_chassis_count(career, &entry->item) : sv_free_count(manager, entry->item.id);
        if (count != entry->original || count == entry->expected) continue;
        sv_logf("restoring verified %s stock after shell init: %d -> %d",
                entry->item.name, count, entry->expected);
        while (count < entry->expected && sv_award(C, career, &entry->item)) ++count;
        while (entry->item.kind != 2 && count > entry->expected && sv_unaward(C, career, &entry->item) == 1) --count;
    }
    sv_reapplying = 0;
}

int host_shell_cb(CPU *C, uint32_t args) {
    uint32_t id = R32(args);
    if (skirmish_shell_callback(id, args)) return 1;
    ct_log(C, id, args);
    if (id == 18u || id == 19u || id == 86u || id == 903u) {
        sv_forget_owner();
        sv_inmission = 0;
    }
    if (id == 1020u) {
        sv_after_shell_rebuild(C, sv_campaign());
        sv_check_rebuild = 0;
        return 1;
    }
    if (sv_check_rebuild && id != 12u) {
        sv_check_rebuild = 0;
        sv_after_shell_rebuild(C, sv_campaign());
    }
    if ((id == 8u || id == 12u) && sv_transfer_count > 0)
        sv_check_rebuild = 1;
    if (id == 1007u || id == 1008u) {   /* c595: FPS limit slider (modopts.inc): 1007 (int *pos, int *fps), 1008 (int *pos -> int *fps) */
        extern void host_fps_slider_get(int *pos, int *fps); extern int host_fps_slider_set(int pos);
        uint32_t ap = R32(args + 4), af = R32(args + 8); int pos = 0, fps = 0;
        if (id == 1007u) host_fps_slider_get(&pos, &fps); else { pos = ap ? (int)R32(ap) : 0; fps = host_fps_slider_set(pos); }
        if (ap && id == 1007u) W32(ap, (uint32_t)pos);
        if (af) W32(af, (uint32_t)fps);
        return 1;
    }
    if (id == 1060u || id == 1061u) {
        extern int host_modopt_get(int);
        uint32_t output = R32(args + 4u);
        int enabled = id == 1061u && !sv_mode() ? 1 : host_modopt_get(13);
        if (output) W32(output, (uint32_t)enabled);
        return 1;
    }
    if (id == 1021u || id == 1022u) {
        extern int host_modopt_get(int);
        for (int index = 0; index < 2; ++index) {
            uint32_t output = R32(args + 4u + 4u * index);
            if (output) W32(output, (uint32_t)host_modopt_get((id == 1021u ? 9 : 11) + index));
        }
        return 1;
    }
    if (id == 1009u) {   /* c601: Enhanced effects row: 1009 (int *value) */
        extern int host_modopt_get(int i); uint32_t a = R32(args + 4); if (a) W32(a, (uint32_t)host_modopt_get(8)); return 1; }
    if (id == 1003u || id == 1004u || id == 1006u) {   /* c584: main menu mod options (modopts.inc, in imports.c); c585: 1006 = all eight */
        extern int host_modopt_get(int i); extern void host_modopt_set(int i, int v);
        if (id == 1003u || id == 1006u) { int n = id == 1006u ? 8 : 5; for (int i = 0; i < n; i++) { uint32_t a = R32(args + 4 + 4u * i); if (a) W32(a, (uint32_t)host_modopt_get(i)); } }
        else { uint32_t ai = R32(args + 4), av = R32(args + 8); if (ai && av) host_modopt_set((int)R32(ai), (int)R32(av)); }
        return 1;
    }
    { static uint32_t r83; static int r83_wait; static unsigned result_owner;
      if (r83_wait && id != 83u) {
          r83_wait = 0;
          if (sv_load() && result_owner == sv_owner_generation && r83) {
              if (R32(r83) == 1u && sv_active()) { sv_cfg(); sv_won(1); }
              else { int old = sv_n; sv_drop(SVF_SCRIPT); if (old != sv_n) sv_save(); }
          }
      }
      if (id == 83u && sv_load()) {
          r83 = R32(args + 4); r83_wait = 1; result_owner = sv_owner_generation;
      } }
    if (id == 83u || id == 8u || id == 86u) sv_inmission = 0;
    if (id == 14u || id == 9u) {
        sv_cfg();
        if (sv_load()) {
            if (id == 14u) {
                sv_inmission = 1;
                sv_won_done = 0;
                /* A won mission can leave its saved picks behind if the debrief never closes.
                   Move them to storage before the next mission begins, even if storage is full. */
                sv_recover_debrief();
            }
            int old = sv_n; sv_drop(SVF_SCRIPT); if (old != sv_n) sv_save();
        } else sv_inmission = 0;
        return 0;
    }
    if (id == 1016u) {   /* c589: STORAGE screen return target (0 MechLab, 1 campaign map): (op, value) op 0 set, 1 get */
        static int ret; uint32_t a0 = R32(args + 4), a1 = R32(args + 8);
        int op = a0 ? (int)R32(a0) : 0; if (op == 0) { if (a1) ret = (int)R32(a1); } else if (a1) W32(a1, (uint32_t)ret);
        return 1;
    }
    if (id < 1000u || id > 1019u || (id > 1002u && id < 1010u)) return 0;
    sv_cfg();
    int has_owner = sv_load();
    static int idx[SV_MAX];
    uint32_t camp = has_owner ? sv_campaign() : 0;
    if (id == 1017u) {   /* c589: campaign screen line: (on, owned, cap, storage, storage cap) */
        uint32_t a[5]; for (int i = 0; i < 5; i++) a[i] = R32(args + 4 + 4u * i);
        int on = sv_active() && camp, cap = on ? sv_cap(camp) : 0;
        if (a[0]) W32(a[0], (uint32_t)on);
        if (on) { if (a[1]) W32(a[1], (uint32_t)sv_owned(camp, 0)); if (a[2]) W32(a[2], (uint32_t)cap); if (a[3]) W32(a[3], (uint32_t)sv_stored()); if (a[4]) W32(a[4], (uint32_t)(2 * cap)); }
        return 1;
    }
    if (id == 1015u) { uint32_t a = R32(args + 4); if (a) W32(a, (uint32_t)(has_owner && sv_active() ? 1 : 0)); return 1; }
    if (id <= 1011u && !sv_active()) return 1;
    if (id == 1000u) {   /* c579 panel: this mission's items */
        uint32_t aN = R32(args + 4), aT = R32(args + 8), aF = R32(args + 12), aC = R32(args + 16), aB = R32(args + 20), aU = R32(args + 24);
        int n = 0; for (int i = 0; i < sv_n && n < 64; i++) if (sv_pending(&sv_it[i])) idx[n++] = i;
        sv_fill(C, aN, aT, 0, 0, idx, n);
        for (int i = 0; i < n; i++) if (aF) W32(aF + 4u * i, (sv_it[idx[i]].flag & SVF_MARK) ? 2u : 0u);
        if (aC) W32(aC, (uint32_t)n); if (aB) W32(aB, (uint32_t)sv_cap(camp)); if (aU) W32(aU, (uint32_t)(sv_owned(camp, 0) + sv_marked()));
        return 1;
    }
    if (id == 1010u) {   /* wrap-up: szM[], nMT[], nMF[], nMI[], nMN, szC[], nCT[], nCF[], nCI[], nCN, nAllow, nUsed */
        uint32_t a[12]; for (int i = 0; i < 12; i++) a[i] = R32(args + 4 + 4u * i);
        int nm = sv_pick(0, idx, 22); sv_fill(C, a[0], a[1], a[2], a[3], idx, nm); if (a[4]) W32(a[4], (uint32_t)nm);
        int nc = sv_pick(1, idx, 60); sv_fill(C, 0, a[6], a[7], a[8], idx, nc);
        if (a[5]) for (int row = 0; row < nc; ++row) {
            const SvItem *item = &sv_it[idx[row]];
            char label[96];
            snprintf(label, sizeof label, "%s: %s", item->kind == 1 ? "Component" : "Weapon", item->name);
            sv_setstr(C, a[5] + 4u * row, label);
        } if (a[9]) W32(a[9], (uint32_t)nc);
        { static int logged; if (!logged && camp) { logged = 1; sv_owned(camp, 1); } }
        if (a[10]) W32(a[10], (uint32_t)sv_cap(camp)); if (a[11]) W32(a[11], (uint32_t)(sv_owned(camp, 0) + sv_marked()));
        return 1;
    }
    if (id == 1001u || id == 1011u) {   /* toggle: 1001 (row, used, ok) over this mission's items; 1011 (list 0 mechs / 1 others, row, used, ok) */
        int list = -1, row, ok = 1; uint32_t aU, aO;
        if (id == 1001u) { row = (int)R32(R32(args + 4)); aU = R32(args + 8); aO = R32(args + 12); }
        else { list = (int)R32(R32(args + 4)); row = (int)R32(R32(args + 8)); aU = R32(args + 12); aO = R32(args + 16); }
        int n; if (list < 0) { n = 0; for (int i = 0; i < sv_n; i++) if (sv_pending(&sv_it[i])) idx[n++] = i; } else n = sv_pick(list ? 1 : 0, idx, list ? 60 : 22);
        if (row >= 0 && row < n) { SvItem *it = &sv_it[idx[row]];
            if (sv_is_heat_sink(it->name, it->kind)) {
                // Infinite supply. This reward cannot be left in Storage.
            } else if (it->flag & SVF_MARK) it->flag &= ~SVF_MARK;
            else if (sv_owned(camp, 0) + sv_marked() + it->tons <= sv_cap(camp)) it->flag |= SVF_MARK;
            else ok = 0; }
        if (aU) W32(aU, (uint32_t)(sv_owned(camp, 0) + sv_marked())); if (aO) W32(aO, (uint32_t)ok);
        return 1;
    }
    if (id == 1002u) {   /* wrap-up closed: marked items into the inventory, the rest into storage */
        if (!camp) { sv_logf("commit: no campaign object - nothing awarded, the items stay"); return 1; }
        sv_logf("debrief close: committing salvage for %s", evf_mission);
        int taken = 0, stored = 0, overflow = 0, heat_sinks = 0, scap = 2 * sv_cap(camp);
        float regular = 0;
        for (int i = 0; i < sv_n; ++i)
            if ((sv_it[i].flag & (SVF_STORE | SVF_OVERFLOW)) == SVF_STORE) regular += sv_it[i].tons;
        for (int i = 0; i < sv_n; ++i) {
            SvItem *item = &sv_it[i];
            if (!sv_pending(item)) continue;
            /* Heat sinks are already available in unlimited supply in MechLab. */
            if (sv_is_heat_sink(item->name, item->kind)) {
                item->flag = SVF_OWNED;
                ++heat_sinks;
                continue;
            }
            if (item->flag & SVF_MARK)
                sv_logf("debrief close: awarding item %d (%s, kind %d)", i, item->name, item->kind);
            if ((item->flag & SVF_MARK) && sv_award(C, camp, item)) {
                item->flag = SVF_OWNED | (item->flag & SVF_BATTLEFIELD);
                ++taken;
            } else if (regular + item->tons <= scap) {
                item->flag = SVF_STORE | (item->flag & SVF_BATTLEFIELD);
                regular += item->tons;
                ++stored;
            } else {
                item->flag = SVF_STORE | SVF_OVERFLOW | (item->flag & SVF_BATTLEFIELD);
                ++overflow;
            }
        }
        sv_logf("commit: %d taken, %d stored, %d overflow until next mission win", taken, stored, overflow);
        if (taken || stored || overflow || heat_sinks) {
            if (taken) sv_save_campaign(C, camp);
            sv_logf("debrief close: writing salvage ledger");
            sv_save();
        }
        sv_logf("debrief close: returning to the shell");
        return 1;
    }
    if (id == 1012u || id == 1018u) {   /* storage: szS[], nST[], nSI[], nSN, szT[], nTT[], nTI[], nTN, nAllow, nUsed, nSUsed, nSCap (c589) */
        if (has_owner && !sv_inmission) sv_recover_debrief();
        uint32_t a[12]; for (int i = 0; i < 12; i++) a[i] = R32(args + 4 + 4u * i);
        sv_storage_rows_generation = has_owner ? sv_owner_generation : 0;
        int quantities[64];
        int ns = id == 1018u ? sv_storage_rows(idx, quantities) : sv_pick(2, idx, 64);
        if (id == 1018u) sv_fill_storage(C, sv_it, a[0], a[1], a[2], idx, quantities, ns);
        else sv_fill(C, a[0], a[1], 0, a[2], idx, ns); if (a[3]) W32(a[3], (uint32_t)ns);
        int nt = sv_pick(3, idx, 64);
        if (id == 1018u) { nt = sv_available_count(camp); sv_fill_storage(C, sv_available, a[4], a[5], a[6], NULL, sv_available_quantity, nt); }
        else sv_fill(C, a[4], a[5], 0, a[6], idx, nt); if (a[7]) W32(a[7], (uint32_t)nt);
        int cap = sv_cap(camp);
        if (a[8]) W32(a[8], (uint32_t)cap); if (a[9]) W32(a[9], (uint32_t)sv_owned(camp, 0));
        if (a[10]) W32(a[10], (uint32_t)sv_stored()); if (a[11]) W32(a[11], (uint32_t)(2 * cap));
        return 1;
    }
    if (id == 1019u) {
        uint32_t a[7];
        for (int i = 0; i < 7; ++i) a[i] = R32(args + 4 + 4u * i);
        int direction = a[0] ? (int)R32(a[0]) : -1;
        int moved = 0, requested = 0;
        if (camp && sv_storage_rows_generation == sv_owner_generation && direction >= 0 && direction <= 6) {
            int store = direction == 1 || direction == 4 || direction == 6;
            int stack = direction == 5 || direction == 6;
            int single = stack || direction == 3 || direction == 4;
            int count = store ? sv_available_count(camp) : sv_storage_rows(idx, NULL);
            int selected = a[store ? 4 : 3] ? (int)R32(a[store ? 4 : 3]) : -1;
            uint32_t marks = a[store ? 2 : 1];
            int has_marks = 0;
            if (direction != 2 && !single && marks)
                for (int row = 0; row < count; ++row) has_marks |= R32(marks + 4u * row) == 1u;
            int cap = sv_cap(camp);
            int stack_entry = -1;
            if (direction == 5 && selected >= 0 && selected < count)
                stack_entry = idx[selected];
            SvItem stack_key = {0};
            if (stack_entry >= 0) stack_key = sv_it[stack_entry];
            int targets[SV_MAX];
            if (!store && has_marks) {
                int target_count = 0;
                int all_entries[SV_MAX];
                int all_count = sv_pick(2, all_entries, SV_MAX);
                for (int i = 0; i < all_count; ++i) {
                    for (int row = 0; row < count; ++row) {
                        if (R32(marks + 4u * row) != 1u) continue;
                        if (!sv_same_storage_stack(&sv_it[idx[row]], &sv_it[all_entries[i]])) continue;
                        targets[target_count++] = all_entries[i];
                        break;
                    }
                }
                count = target_count;
            } else if (direction == 2 || direction == 5) {
                count = sv_pick(2, idx, SV_MAX);
            }
            sv_batch_transfer = 1;
            for (int row = 0; row < count; ++row) {
                SvItem *item = store ? &sv_available[row] : &sv_it[has_marks ? targets[row] : idx[row]];
                if (direction == 5 && (stack_entry < 0 || (idx[row] != stack_entry && !sv_same_storage_stack(&stack_key, item)))) continue;
                if (store ? (has_marks ? R32(marks + 4u * row) != 1u : row != selected) :
                            (!has_marks && direction != 2 && direction != 5 && row != selected)) continue;
                if (store && (direction == 6 || has_marks) && item->kind != 2) {
                    int available = sv_available_quantity[row];
                    requested += available;
                    for (int unit = 0; unit < available && sv_n < SV_MAX && sv_stored() + item->tons <= 2 * cap; ++unit) {
                        if (sv_unaward(C, camp, item) != 1) break;
                        sv_it[sv_n] = *item;
                        sv_it[sv_n++].flag = SVF_STORE;
                        ++moved;
                    }
                    continue;
                }
                ++requested;
                if (store) {
                    float room = 2 * cap - sv_stored();
                    if (sv_n == SV_MAX || room < 0) continue;
                    if (item->kind == 2) {
                        if (!(item->flag & SVF_BARE_MECH)) continue;
                        SvItem chassis = *item;
                        const char *template_name = sv_idname(2, chassis.id, NULL);
                        if (!template_name) continue;
                        snprintf(chassis.name, sizeof chassis.name, "%s", template_name);
                        if (!sv_store_mech(C, camp, sv_available_mech[row], &chassis, room)) continue;
                        sv_it[sv_n++] = chassis;
                        sv_it[sv_n - 1].flag = SVF_STORE | SVF_BARE_MECH;
                    } else {
                        if (item->tons > room || sv_unaward(C, camp, item) != 1) continue;
                        sv_it[sv_n] = *item;
                        sv_it[sv_n++].flag = SVF_STORE;
                    }
                } else {
                    if (sv_owned(camp, 0) + item->tons > cap || !sv_award(C, camp, item)) continue;
                    /* Keep indices stable until the entire batch has run. */
                    item->flag = SVF_TRANSFERRED;
                }
                ++moved;
            }
            sv_batch_transfer = 0;
            sv_logf("Storage %s: %d of %d transferred through career %08x, manager %08x",
                    store ? "Store" : "Take", moved, requested, camp, R32(camp + 0x18u));
            if (moved) {
                if (!store) sv_drop(SVF_TRANSFERRED);
                sv_save_campaign(C, camp);
                sv_save();
            }
        }
        if (a[5]) W32(a[5], (uint32_t)moved);
        if (a[6]) W32(a[6], (uint32_t)requested);
        return 1;
    }
    if (id == 1013u || id == 1014u) {   /* (row, used, ok): 1013 storage -> inventory, 1014 inventory -> storage. ok 1 done, 0 refused, -1 failed */
        int row = (int)R32(R32(args + 4)); uint32_t aU = R32(args + 8), aO = R32(args + 12); int ok = -1;
        if (sv_storage_rows_generation != sv_owner_generation) camp = 0;
        int n = id == 1013u ? sv_pick(2, idx, 64) : sv_available_count(camp);
        if (camp && id == 1013u && row == -1) {
            int cap = sv_cap(camp);
            ok = 0;
            n = sv_pick(2, idx, SV_MAX);
            for (int i = 0; i < n; ++i) {
                SvItem *item = &sv_it[idx[i]];
                if (sv_owned(camp, 0) + item->tons <= cap && sv_award(C, camp, item)) {
                    item->flag = SVF_OWNED | (item->flag & SVF_BATTLEFIELD);
                    ok = 1;
                }
            }
            if (ok) sv_save();
        } else if (camp && row >= 0 && row < n) { SvItem *it = id == 1013u ? &sv_it[idx[row]] : &sv_available[row];
            if (id == 1013u) {
                if (sv_owned(camp, 0) + it->tons > sv_cap(camp)) ok = 0;
                else if (sv_award(C, camp, it)) { it->flag = SVF_OWNED | (it->flag & SVF_BATTLEFIELD); ok = 1; sv_logf("storage -> inventory: %s", it->name); }
            } else {
                if (it->kind == 2 || sv_stored() + it->tons > 2 * sv_cap(camp) || sv_n >= SV_MAX) ok = -3;
                else {
                    ok = sv_unaward(C, camp, it);
                    if (ok == 1) {
                        sv_it[sv_n] = *it;
                        sv_it[sv_n++].flag = SVF_STORE;
                        sv_logf("inventory -> storage: %s", it->name);
                    }
                }
            }
            sv_save(); }
        if (aU) W32(aU, (uint32_t)sv_owned(camp, 0)); if (aO) W32(aO, (uint32_t)ok);
        return 1;
    }
    return 1;
}
