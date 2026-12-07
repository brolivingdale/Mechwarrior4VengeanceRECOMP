/* c669 (Claude): faction skin + insignia for every Skirmish bot, written into the armed arena copy at launch.
   A 'Mech record (as its .instance) keeps: +0x120 Skin (one SkinsTable.tbl code char, '_' = none), +0x124 TeamDecal and
   +0x128 PilotDecal (stockdecals\decal_NN.tga) - read by the record loader at 0x66e600 (MW4.exe), names "Skin",
   "TeamDecal", "PilotDecal". Values per faction: skirmish_livery.def. A bot whose roster skin is set on the Skirmish
   screen (Desert / Arctic / Plains / Swamp) wears that camo instead; row choice 0 ("Faction") = the faction's camo.
   c670: the insignia only in Faction warfare (mode 2; your own: stage_skirmish.py SetTeamDecal / SetPilotDecal);
   +0x58 = the record's starting alignment (1 friendly, 2 enemy, 3.. teams): every arena bot was copied from an enemy
   (2), so allies spawned hostile until the main script's SetAlignment - now it starts as its alignment digit. */
static const struct { const char *name; char skin; int decal; } skirmish_livery[] = {
#define SKIRMISH_LIVERY(name, skin, decal) {name, skin, decal},
#include "skirmish_livery.def"
#undef SKIRMISH_LIVERY
};
static const char skirmish_roster_camo[SKIRMISH_SKINS] = { 0, 'j', 't', 'b', 'c' };   /* Faction, Desert, Arctic, Plains, Swamp */

static void skirmish_livery_apply(unsigned char *data, long length, long rec, unsigned slot, unsigned faction,
                                  unsigned alignment, unsigned mode) {
    if (rec <= 0 || rec > length - 0x12c || slot >= SKIRMISH_SLOTS || faction >= SKIRMISH_FACTIONS) return;
    if (alignment) { uint32_t a = alignment; memcpy(data + rec + 0x58, &a, 4); }
    int found = -1;
    for (unsigned i = 0; i < sizeof skirmish_livery / sizeof skirmish_livery[0]; ++i)
        if (!strcmp(skirmish_livery[i].name, skirmish_factions[faction].name)) { found = (int)i; break; }
    char skin = found >= 0 ? skirmish_livery[found].skin : 0;
    unsigned chosen = mode == 3 ? 0 : skirmish_roster.skin[slot];
    if (chosen > 0 && chosen < SKIRMISH_SKINS) skin = skirmish_roster_camo[chosen];
    if (skin) data[rec + 0x120] = (unsigned char)skin;
    if ((mode == 2 || mode == 3) && found >= 0 && skirmish_livery[found].decal >= 0 && skirmish_livery[found].decal < 64) {
        int32_t decal = skirmish_livery[found].decal;
        memcpy(data + rec + 0x124, &decal, 4);
        memcpy(data + rec + 0x128, &decal, 4);
    }
    fprintf(stderr, "[skirmish] livery slot %u: %s skin '%c'%s insignia %d alignment %u\n", slot,
            skirmish_factions[faction].name, skin ? skin : '_', chosen ? " (chosen on the screen)" : "",
            (mode == 2 || mode == 3) && found >= 0 ? skirmish_livery[found].decal : -1, alignment);
}
