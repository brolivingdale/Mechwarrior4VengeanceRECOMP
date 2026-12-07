/* c669 (Claude): lancemate commands for the Skirmish allies (every mode with bots on your side).
   The player's lancemate keys all end in 0x5a92b0 (thiscall, one argument: 9 / 10 / 11 = lancemate 1 / 2 / 3,
   12 = all, 13 attack my target, 14 defend my target, 15 form on me, 16 hold fire, 17 go to my nav point, 18 stop,
   19 shut down, 20 attack nearest threat, 21 repair) - gen_patches.py c669 calls host_skirmish_order_key at its entry.
   Lancemate n = the n-th ally still standing (slot order); a command goes to the chosen one, then the choice goes back
   to all. The arena's main script asks GetEventFlag("SKORDER") every tick (evflags.inc hands every SKO... read here);
   when it reads TRUE it reads the order as four bits ("SKOB0".."SKOB3") and, for every ally slot nn whose "SKOnn" reads
   TRUE, puts it in the bot's memory (SetMemoryInteger: 1 = order, 0 = batch number); the bot brain acts on a new batch
   (stage_skirmish_arena.py MECH_BRAIN). Two orders before the script reads them: the last one wins. */
static const char *const skirmish_order_name[] = { "", "attack my target", "defend my target", "form on me",
    "hold fire", "go to my nav point", "stop", "shut down", "attack nearest threat", "repair" };
static unsigned skirmish_order_sel, skirmish_order_for = ~0u;
static unsigned char skirmish_order_new[SKIRMISH_SLOTS], skirmish_order_out[SKIRMISH_SLOTS];
static unsigned skirmish_order_code, skirmish_order_sent;
static int skirmish_order_pending;

void host_skirmish_order_key(CPU *C) {
    if (!skirmish_arena_armed || !skirmish_hud_on) return;
    if (skirmish_order_for != skirmish_arm_count) {          /* a new battle: nothing chosen, nothing pending */
        skirmish_order_for = skirmish_arm_count;
        skirmish_order_sel = 0;
        skirmish_order_pending = 0;
        memset(skirmish_order_new, 0, sizeof skirmish_order_new);
        memset(skirmish_order_out, 0, sizeof skirmish_order_out);
    }
    unsigned code = R32(C->esp + 4);
    if (code >= 9 && code <= 12) {
        skirmish_order_sel = code == 12 ? 0 : code - 8;
        fprintf(stderr, "[skirmish] orders: %s chosen\n", code == 12 ? "all lancemates" :
                code == 9 ? "lancemate 1" : code == 10 ? "lancemate 2" : "lancemate 3");
        return;
    }
    if (code < 13 || code > 21) return;
    unsigned order = code - 12, n = 0, given = 0;
    if (skirmish_order_pending && skirmish_order_code != order)   /* the last order not read yet: this one replaces it */
        memset(skirmish_order_new, 0, sizeof skirmish_order_new);
    char list[160]; size_t used = 0; list[0] = 0;
    for (unsigned slot = 1; slot < SKIRMISH_SLOTS; ++slot) {
        if (skirmish_side[slot] != 1 || ((skirmish_destroyed >> slot) & 1u)) continue;
        ++n;
        if (skirmish_order_sel && n != skirmish_order_sel) continue;
        skirmish_order_new[slot] = 1;
        ++given;
        if (used + 8 < sizeof list) used += (size_t)snprintf(list + used, sizeof list - used, " %u", slot);
    }
    if (given) {
        skirmish_order_code = order;
        skirmish_order_pending = 1;
    }
    fprintf(stderr, "[skirmish] orders: \"%s\" to %s: %u bot(s)%s\n", skirmish_order_name[order],
            skirmish_order_sel ? "one lancemate" : "all allies", given, given ? list : " (no ally standing there)");
    skirmish_order_sel = 0;
}

/* GetEventFlag answers for the arena's main script; 1 = handled (value in *value) */
int host_skirmish_query(const char *flag, int *value) {
    if (strncmp(flag, "SKO", 3) || !skirmish_arena_armed) return 0;
    *value = 0;
    if (!strcmp(flag, "SKORDER")) {
        if (skirmish_order_pending && skirmish_order_for == skirmish_arm_count) {
            memcpy(skirmish_order_out, skirmish_order_new, sizeof skirmish_order_out);
            memset(skirmish_order_new, 0, sizeof skirmish_order_new);
            skirmish_order_sent = skirmish_order_code;
            skirmish_order_pending = 0;
            *value = 1;
        }
        return 1;
    }
    if (flag[3] == 'B' && flag[4] >= '0' && flag[4] <= '3' && !flag[5])
        *value = (int)((skirmish_order_sent >> (flag[4] - '0')) & 1u);
    else if (flag[3] >= '0' && flag[3] <= '3' && flag[4] >= '0' && flag[4] <= '9' && !flag[5]) {
        unsigned slot = (unsigned)(flag[3] - '0') * 10u + (unsigned)(flag[4] - '0');
        if (slot < SKIRMISH_SLOTS) *value = skirmish_order_out[slot];
    }
    return 1;
}
