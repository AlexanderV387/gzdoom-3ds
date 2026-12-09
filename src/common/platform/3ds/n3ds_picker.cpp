/*
** n3ds_picker.cpp
** The game and mod picker, before the engine starts, on the top screen's text console:
** DSDA-Doom 3DS's (the game, the campaign, the add-ons, the load order and the warning
** before playing), with what UZDoom loads besides: PK3/IPK3/ZIP (looked into for their
** kind), PK7 and folders.
**
** 2026 AlexanderV387 (Nintendo 3DS port). GPL v3 (see LICENSE).
*/

#include <3ds.h>
#include <ctype.h>
#include <dirent.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <utility>

#include "m_argv.h"
#include "zstring.h"
#include "version.h"
#include "platform_3ds.h"

bool N3DS_PickerSpanish;
bool N3DS_PickerShown;	// only then do quitting, crashes and errors go back to it

#define T(es, en) (N3DS_PickerSpanish ? (es) : (en))

// How a game or a campaign names its maps: a campaign is shown only for the games naming
// theirs the same way (or always, when that is unknown).
enum
{
	MAPS_UNKNOWN,
	MAPS_EXMY,	// E1M1: Doom, Heretic
	MAPS_MAPXX,	// MAP01: Doom II
	MAPS_HEXEN,	// MAP01 with scripts (BEHAVIOR): Hexen
};

static const struct { const char *file, *name; int maps; const char *extra; } IWads[] =
{
	{ "doom.wad",      "The Ultimate Doom",                     MAPS_EXMY },
	{ "doom1.wad",     "Doom (shareware)",                      MAPS_EXMY },
	{ "doom2.wad",     "Doom II",                               MAPS_MAPXX },
	{ "doom2f.wad",    "Doom II (French)",                      MAPS_MAPXX },
	{ "plutonia.wad",  "Final Doom: The Plutonia Experiment",   MAPS_MAPXX },
	{ "tnt.wad",       "Final Doom: TNT: Evilution",            MAPS_MAPXX },
	{ "freedoom1.wad", "Freedoom: Phase 1",                     MAPS_EXMY },
	{ "freedoom2.wad", "Freedoom: Phase 2",                     MAPS_MAPXX },
	{ "freedm.wad",    "FreeDM",                                MAPS_MAPXX },
	{ "chex.wad",      "Chex Quest",                            MAPS_EXMY },
	{ "chex3.wad",     "Chex Quest 3",                          MAPS_EXMY },
	{ "hacx.wad",      "HACX",                                  MAPS_MAPXX },
	{ "harm1.wad",     "Harmony",                               MAPS_MAPXX },
	{ "rekkrsa.wad",   "REKKR",                                 MAPS_EXMY },
	{ "heretic.wad",   "Heretic",                               MAPS_EXMY },
	{ "heretic1.wad",  "Heretic (shareware)",                   MAPS_EXMY },
	// The remaster's (2025) PWADs on its heretic.wad: the maps as it fixed them, and its
	// new episode.
	{ "heretic.wad",   "Heretic (Enhanced Maps)",               MAPS_EXMY, "heretic_ex.wad" },
	{ "heretic.wad",   "Heretic: Faith Renewed",                MAPS_EXMY, "heretic_fr.wad" },
	{ "hexen.wad",     "Hexen",                                 MAPS_HEXEN },
	// The expansion is a PWAD on top of Hexen.
	{ "hexen.wad",     "Hexen: Deathkings of the Dark Citadel", MAPS_HEXEN, "hexdd.wad" },
	{ "hexen.wad",     "Hexen (Enhanced Maps)",                 MAPS_HEXEN, "hexen_ex.wad" },
	{ "hexen.wad",     "Deathkings (Enhanced Maps)",            MAPS_HEXEN, "hexdd_ex.wad" },
	{ "hexen.wad",     "Hexen: Vestiges of Grandeur",           MAPS_HEXEN, "hexen_vog.wad" },
	{ "strife1.wad",   "Strife",                                MAPS_MAPXX },
};
enum { NUM_IWADS = sizeof(IWads) / sizeof(IWads[0]) };

// The mods of each game in a folder of their own: Doom's in "mods", Heretic's in
// "mods/heretic", Hexen's in "mods/hexen", Strife's in "mods/strife".
#define MAX_MODS 128
#define VISIBLE_ITEMS 9
#define LAST_GAME_FILE N3DS_DATA_DIR "/last-game.txt"

static const char *ModsFolder(const char *iwad)
{
	return !strncasecmp(iwad, "heretic", 7) ? "mods/heretic"
		: !strncasecmp(iwad, "hexen", 5) ? "mods/hexen"
		: !strncasecmp(iwad, "strife", 6) ? "mods/strife"
		: "mods";
}

static bool FileExists(const char *path)
{
	struct stat st;
	return stat(path, &st) == 0;
}

static bool IsPatchFile(const char *name)
{
	const char *dot = strrchr(name, '.');
	return dot != nullptr && (!strcasecmp(dot, ".deh") || !strcasecmp(dot, ".bex"));
}

static bool IsModFile(const char *name)
{
	const char *dot = strrchr(name, '.');
	return dot != nullptr && (!strcasecmp(dot, ".wad") || !strcasecmp(dot, ".deh") || !strcasecmp(dot, ".bex")
		|| !strcasecmp(dot, ".zip") || !strcasecmp(dot, ".pk3") || !strcasecmp(dot, ".ipk3") || !strcasecmp(dot, ".pk7"));
}

static bool IsIwadName(const char *name)
{
	for (auto &iwad : IWads)
		if (!strcasecmp(name, iwad.file) || (iwad.extra && !strcasecmp(name, iwad.extra)))
			return true;
	return false;
}

// A mod's kind, from what is in it: a campaign (maps: one at a time) or an add-on (gameplay,
// graphics, music...: any number, over the campaign).
enum
{
	MOD_CAMPAIGN,
	MOD_GAMEPLAY,
	MOD_SPRITES,
	MOD_TEXTURES,
	MOD_MUSIC,
	MOD_SOUNDS,
	MOD_INTERFACE,
	MOD_OTHER,
	MOD_BROKEN,	// not what its name says (a WAD or a zip only named so): it cannot load
	MOD_KINDS
};

static const char *KindName(int kind)
{
	static const char *const en[MOD_KINDS] = { "Campaign", "Gameplay", "Sprites", "Textures", "Music", "Sounds", "Interface", "Other", "Broken" };
	static const char *const es[MOD_KINDS] = { "Mapas", "Juego", "Sprites", "Texturas", "Musica", "Sonidos", "Interfaz", "Otro", "Roto" };
	return N3DS_PickerSpanish ? es[kind] : en[kind];
}

struct mod_t
{
	char *file;
	int kind;
	int maps;	// a campaign's: MAPS_*
	bool deh;	// a DeHackEd patch, or one in it: changes the game itself
	bool folder;
	char start[5];	// what a file that is not what it says starts with, for the log
};

// The length of a mod's name without its extension (a folder's: all of it).
static size_t BaseLength(const mod_t *mod)
{
	const char *dot = mod->folder ? nullptr : strrchr(mod->file, '.');
	return dot ? (size_t)(dot - mod->file) : strlen(mod->file);
}

static bool IsMapName(const char *name)
{
	return (name[0] == 'M' && name[1] == 'A' && name[2] == 'P' && isdigit((unsigned char)name[3])
			&& isdigit((unsigned char)name[4]) && name[5] == '\0')
		|| (name[0] == 'E' && isdigit((unsigned char)name[1]) && name[2] == 'M'
			&& isdigit((unsigned char)name[3]) && name[4] == '\0');
}

static bool StartsWith(const char *name, const char *prefix)
{
	return strncmp(name, prefix, strlen(prefix)) == 0;
}

// What most of an add-on is, from the counts of its parts.
static int MostOf(const int *counts)
{
	int kind = MOD_OTHER, best = 0;
	for (int i = MOD_GAMEPLAY; i < MOD_OTHER; ++i)
		if (counts[i] > best) best = counts[i], kind = i;
	return kind;
}

// A WAD's kind from its lump names (only its directory is read): maps make a campaign; a
// DeHackEd patch or code (DECORATE, ZSCRIPT), gameplay; otherwise what most of it is. A
// campaign's first map tells how its maps are named.
static int WadKind(const char *path, int *maps, bool *deh, char *start)
{
	struct entry_t { int pos, size; char name[8]; };
	struct { char id[4]; int count, offset; } header;
	int counts[MOD_KINDS] = { 0 };
	bool in_sprites = false, in_flats = false, in_patches = false, campaign = false, code = false;
	bool exmy = false, mapxx = false;
	entry_t *entries = nullptr;

	*maps = MAPS_UNKNOWN;
	*deh = false;
	memset(&header, 0, sizeof(header));

	FILE *file = fopen(path, "rb");
	if (file == nullptr) return MOD_BROKEN;

	if (fread(&header, sizeof(header), 1, file) != 1
		|| (memcmp(header.id, "PWAD", 4) && memcmp(header.id, "IWAD", 4))
		|| header.count <= 0 || header.count > 65536
		|| fseek(file, header.offset, SEEK_SET) != 0
		|| (entries = (entry_t *)malloc(header.count * sizeof(*entries))) == nullptr)
	{
		for (int i = 0; i < 4; ++i) start[i] = isprint((unsigned char)header.id[i]) ? header.id[i] : '.';
		start[4] = '\0';
		fclose(file);
		return MOD_BROKEN;
	}

	// The directory in one read: an entry at a time is slow on the SD card.
	header.count = fread(entries, sizeof(*entries), header.count, file);
	fclose(file);

	for (int i = 0; i < header.count; ++i)
	{
		char name[9];
		memcpy(name, entries[i].name, 8);
		name[8] = '\0';

		if (IsMapName(name))
		{
			if (name[0] == 'E') exmy = true;
			else mapxx = true;

			if (*maps == MAPS_UNKNOWN)
			{
				*maps = name[0] == 'E' ? MAPS_EXMY : MAPS_MAPXX;
				// A map's lumps follow its marker: scripts make it Hexen's, a text map (UDMF)
				// could be any game's.
				for (int j = i + 1; j < header.count && j <= i + 12; ++j)
				{
					if (!strncmp(entries[j].name, "BEHAVIOR", 8)) *maps = MAPS_HEXEN;
					else if (!strncmp(entries[j].name, "TEXTMAP", 8)) *maps = MAPS_UNKNOWN;
					else continue;
					break;
				}
			}
			campaign = true;
		}
		// Map information alone is no campaign: gameplay mods bring it for other ports
		// (Doom 4 Vanilla), with no maps.
		else if (!strcmp(name, "TEXTMAP")) campaign = true;
		else if (!strcmp(name, "S_START") || !strcmp(name, "SS_START")) in_sprites = true;
		else if (!strcmp(name, "S_END") || !strcmp(name, "SS_END")) in_sprites = false;
		else if (!strcmp(name, "F_START") || !strcmp(name, "FF_START")) in_flats = true;
		else if (!strcmp(name, "F_END") || !strcmp(name, "FF_END")) in_flats = false;
		else if (!strcmp(name, "P_START") || !strcmp(name, "PP_START")) in_patches = true;
		else if (!strcmp(name, "P_END") || !strcmp(name, "PP_END")) in_patches = false;
		else if (!strcmp(name, "DEHACKED")) *deh = true;
		else if (!strcmp(name, "DECORATE") || !strcmp(name, "ZSCRIPT")) code = true;
		else if (in_sprites) ++counts[MOD_SPRITES];
		else if (in_flats || in_patches || !strcmp(name, "TEXTURE1") || !strcmp(name, "TEXTURE2") || !strcmp(name, "PNAMES"))
			++counts[MOD_TEXTURES];
		else if (StartsWith(name, "D_") || StartsWith(name, "MUS_")) ++counts[MOD_MUSIC];
		else if (StartsWith(name, "DS") || StartsWith(name, "DP")) ++counts[MOD_SOUNDS];
		else if (StartsWith(name, "ST") || StartsWith(name, "M_") || StartsWith(name, "WI")
			|| StartsWith(name, "FONT") || !strcmp(name, "TITLEPIC") || !strcmp(name, "INTERPIC")
			|| !strcmp(name, "CREDIT") || !strcmp(name, "HELP") || !strcmp(name, "HELP1"))
			++counts[MOD_INTERFACE];
	}
	free(entries);

	// Maps of both namings (E1M8 and MAP07): for every game (Doom 4 Vanilla fixes the boss
	// maps of each).
	if (exmy && mapxx) *maps = MAPS_UNKNOWN;

	if (campaign) return MOD_CAMPAIGN;
	if (*deh || code) return MOD_GAMEPLAY;
	return MostOf(counts);
}

// A path's kind in a PK3 or a folder (lowercase, folders end in '/'). Returns true for maps.
static bool CountPath(const char *path, int *counts, bool *deh, bool *code, int *maps)
{
	const char *base = strrchr(path, '/');
	base = base ? base + 1 : path;
	if (StartsWith(path, "maps/") && *base)
	{
		char name[9] = "";
		for (int i = 0; i < 8 && base[i] && base[i] != '.'; i++) name[i] = toupper((unsigned char)base[i]);
		if (IsMapName(name) && *maps == MAPS_UNKNOWN) *maps = name[0] == 'E' ? MAPS_EXMY : MAPS_MAPXX;
		return true;
	}
	if (!strncmp(base, "dehacked", 8) || IsPatchFile(base)) *deh = true;
	else if (!strncmp(base, "zscript", 7) || !strncmp(base, "decorate", 8) || StartsWith(path, "zscript/")) *code = true;
	else if (StartsWith(path, "sprites/")) ++counts[MOD_SPRITES];
	else if (StartsWith(path, "textures/") || StartsWith(path, "flats/") || StartsWith(path, "patches/") || StartsWith(path, "hires/"))
		++counts[MOD_TEXTURES];
	else if (StartsWith(path, "music/")) ++counts[MOD_MUSIC];
	else if (StartsWith(path, "sounds/")) ++counts[MOD_SOUNDS];
	else if (StartsWith(path, "graphics/") || StartsWith(path, "fonts/")) ++counts[MOD_INTERFACE];
	return false;
}

// A PK3's (a zip's) kind from the names in its central directory, read in one go.
static int ZipKind(const char *path, int *maps, bool *deh, char *start)
{
	*maps = MAPS_UNKNOWN;
	*deh = false;
	FILE *file = fopen(path, "rb");
	if (file == nullptr) return MOD_BROKEN;

	unsigned char head[4] = { 0 };
	const size_t got = fread(head, 1, 4, file);
	for (int i = 0; i < 4; ++i) start[i] = i < (int)got && isprint(head[i]) ? head[i] : '.';
	start[4] = '\0';

	// The end of central directory record, in the last 64 KB (its comment) and 22 bytes.
	long size = 0;
	if (fseek(file, 0, SEEK_END) == 0) size = ftell(file);
	const long tail = size < 65536 + 22 ? size : 65536 + 22;
	unsigned char *buf = tail >= 22 ? (unsigned char *)malloc(tail) : nullptr;
	uint32_t dirSize = 0, dirOffset = 0;
	bool found = false;
	if (buf && fseek(file, size - tail, SEEK_SET) == 0 && fread(buf, 1, tail, file) == (size_t)tail)
	{
		for (long i = tail - 22; i >= 0 && !found; --i)
			if (buf[i] == 'P' && buf[i + 1] == 'K' && buf[i + 2] == 5 && buf[i + 3] == 6)
			{
				dirSize = buf[i + 12] | buf[i + 13] << 8 | buf[i + 14] << 16 | (uint32_t)buf[i + 15] << 24;
				dirOffset = buf[i + 16] | buf[i + 17] << 8 | buf[i + 18] << 16 | (uint32_t)buf[i + 19] << 24;
				found = true;
			}
	}
	free(buf);
	unsigned char *dir = found && dirSize > 0 && dirSize < (16u << 20) && dirOffset < (uint32_t)size ? (unsigned char *)malloc(dirSize) : nullptr;
	if (dir == nullptr || fseek(file, dirOffset, SEEK_SET) != 0 || fread(dir, 1, dirSize, file) != dirSize)
	{
		free(dir);
		fclose(file);
		return MOD_BROKEN;
	}
	fclose(file);

	int counts[MOD_KINDS] = { 0 };
	bool campaign = false, code = false;
	for (uint32_t pos = 0; pos + 46 <= dirSize && dir[pos] == 'P' && dir[pos + 1] == 'K' && dir[pos + 2] == 1 && dir[pos + 3] == 2;)
	{
		const unsigned nameLength = dir[pos + 28] | dir[pos + 29] << 8;
		const unsigned extraLength = dir[pos + 30] | dir[pos + 31] << 8;
		const unsigned commentLength = dir[pos + 32] | dir[pos + 33] << 8;
		if (pos + 46 + nameLength > dirSize) break;
		char name[256];
		const unsigned length = nameLength < sizeof(name) - 1 ? nameLength : sizeof(name) - 1;
		for (unsigned i = 0; i < length; i++) name[i] = tolower(dir[pos + 46 + i]);
		name[length] = '\0';
		if (length > 0 && name[length - 1] != '/') campaign |= CountPath(name, counts, deh, &code, maps);
		pos += 46 + nameLength + extraLength + commentLength;
	}
	free(dir);

	if (campaign) return MOD_CAMPAIGN;
	if (*deh || code) return MOD_GAMEPLAY;
	return MostOf(counts);
}

// A folder's kind from its files, two levels down (maps/MAP01.wad, sprites/x/...).
static void FolderWalk(const char *path, const char *inside, int depth, int *counts, bool *deh, bool *code, int *maps, bool *campaign)
{
	DIR *dir = opendir(path);
	if (dir == nullptr) return;
	while (dirent *entry = readdir(dir))
	{
		if (entry->d_name[0] == '.') continue;
		char full[512], rel[256];
		snprintf(full, sizeof(full), "%s/%s", path, entry->d_name);
		snprintf(rel, sizeof(rel), "%s%s", inside, entry->d_name);
		for (char *c = rel; *c; c++) *c = tolower((unsigned char)*c);
		struct stat st;
		if (stat(full, &st) != 0) continue;
		if (S_ISDIR(st.st_mode))
		{
			if (depth < 2)
			{
				strncat(rel, "/", sizeof(rel) - strlen(rel) - 1);
				FolderWalk(full, rel, depth + 1, counts, deh, code, maps, campaign);
			}
		}
		else *campaign |= CountPath(rel, counts, deh, code, maps);
	}
	closedir(dir);
}

static int FolderKind(const char *path, int *maps, bool *deh)
{
	int counts[MOD_KINDS] = { 0 };
	bool code = false, campaign = false;
	*maps = MAPS_UNKNOWN;
	*deh = false;
	FolderWalk(path, "", 0, counts, deh, &code, maps, &campaign);
	if (campaign) return MOD_CAMPAIGN;
	if (*deh || code) return MOD_GAMEPLAY;
	return MostOf(counts);
}

static int ModKind(const char *folder, mod_t *mod)
{
	char path[300];
	snprintf(path, sizeof(path), N3DS_DATA_DIR "/%s/%s", folder, mod->file);
	mod->maps = MAPS_UNKNOWN;
	mod->deh = false;
	if (mod->folder) return FolderKind(path, &mod->maps, &mod->deh);
	if (IsPatchFile(mod->file)) return mod->deh = true, MOD_GAMEPLAY;
	const char *dot = strrchr(mod->file, '.');
	// A PK7 (7-Zip) is not looked into: an add-on over the campaign.
	if (!strcasecmp(dot, ".pk7")) return MOD_OTHER;
	if (!strcasecmp(dot, ".zip") || !strcasecmp(dot, ".pk3") || !strcasecmp(dot, ".ipk3"))
		return ZipKind(path, &mod->maps, &mod->deh, mod->start);
	return WadKind(path, &mod->maps, &mod->deh, mod->start);
}

static int CompareMods(const void *a, const void *b)
{
	return strcasecmp(((const mod_t *)a)->file, ((const mod_t *)b)->file);
}

static int FindMods(mod_t *mods, const char *folder)
{
	char path[128];
	int count = 0;
	snprintf(path, sizeof(path), N3DS_DATA_DIR "/%s", folder);
	DIR *dir = opendir(path);
	if (dir == nullptr) return 0;

	while (count < MAX_MODS)
	{
		dirent *entry = readdir(dir);
		if (entry == nullptr) break;
		if (entry->d_name[0] == '.' || IsIwadName(entry->d_name)) continue;
		char full[300];
		snprintf(full, sizeof(full), "%s/%s", path, entry->d_name);
		struct stat st;
		if (stat(full, &st) != 0) continue;
		const bool folderMod = S_ISDIR(st.st_mode);
		// The other games' folders (mods/heretic...) are no mods of Doom's.
		if (folderMod && !strcmp(folder, "mods") && (!strcasecmp(entry->d_name, "heretic")
			|| !strcasecmp(entry->d_name, "hexen") || !strcasecmp(entry->d_name, "strife")))
			continue;
		if (!folderMod && !IsModFile(entry->d_name)) continue;
		memset(&mods[count], 0, sizeof(mods[count]));
		mods[count].file = strdup(entry->d_name);
		mods[count++].folder = folderMod;
	}
	closedir(dir);
	qsort(mods, count, sizeof(*mods), CompareMods);

	for (int i = 0; i < count; ++i) mods[i].kind = ModKind(folder, &mods[i]);

	// A WAD with a patch file of its name (D4V.wad and D4V.deh) is the graphics of a gameplay
	// mod: it loads with gameplay, after the campaign. Maps in it are fixes of the game's own
	// (D4V.wad's boss maps), no campaign.
	for (int i = 0; i < count; ++i)
	{
		if (mods[i].kind == MOD_BROKEN || mods[i].folder || IsPatchFile(mods[i].file)) continue;
		const size_t length = BaseLength(&mods[i]);
		for (int j = 0; j < count; ++j)
			if (IsPatchFile(mods[j].file) && BaseLength(&mods[j]) == length && !strncasecmp(mods[i].file, mods[j].file, length))
				mods[i].kind = MOD_GAMEPLAY, mods[i].maps = MAPS_UNKNOWN;
	}
	return count;
}

// After the menu was left with a button that may still be held: wait for every button to be
// released before reading the next one.
static u32 KeysDown(bool *released)
{
	hidScanInput();
	if (!*released)
	{
		*released = hidKeysHeld() == 0;
		return 0;
	}
	return hidKeysDown() | (hidKeysDownRepeat() & (KEY_UP | KEY_DOWN | KEY_CPAD_UP | KEY_CPAD_DOWN));
}

static void Header()
{
	printf("\x1b[2J\n  \x1b[31m%s 3DS\x1b[0m\n", GAMENAME);
}

// A list on the top screen. Returns the chosen item, -1 for B (back) and -2 for START (quit).
static int ChooseItem(const char *title, const char *const *items, int count, int selected, const char *help)
{
	bool released = false;
	int drawn = -1, first = 0, i;

	while (aptMainLoop())
	{
		const u32 down = KeysDown(&released);
		if (down & (KEY_DOWN | KEY_CPAD_DOWN)) selected = (selected + 1) % count;
		if (down & (KEY_UP | KEY_CPAD_UP)) selected = (selected + count - 1) % count;
		if (down & KEY_A) return selected;
		if (down & KEY_B) return -1;
		if (down & KEY_START) return -2;

		if (selected != drawn)
		{
			if (selected < first) first = selected;
			else if (selected >= first + VISIBLE_ITEMS) first = selected - VISIBLE_ITEMS + 1;

			Header();
			printf("\n  %s\n\n", title);
			printf("  %s\n", first > 0 ? "  ..." : "");
			for (i = first; i < count && i < first + VISIBLE_ITEMS; ++i)
				printf(i == selected ? "  \x1b[33m> %.44s\x1b[0m\n\n" : "    %.44s\n\n", items[i]);
			printf("  %s\n", i < count ? "  ..." : "");
			printf("\n  %s\n", help);
			fflush(stdout);
			drawn = selected;
		}
		gspWaitForVBlank();
	}
	return -2;
}

// The add-ons, any number of them: A marks or unmarks one, X/Y move it up or down (the order
// they load in, within their kind). Returns 1 to start, -1 for B (back) and -2 to quit (the
// HOME Menu closing the game).
static int ChooseAddons(const char *title, mod_t **addons, bool *checked, int count)
{
	bool released = false, redraw = true;
	int selected = 0, first = 0, i;

	while (aptMainLoop())
	{
		const u32 down = KeysDown(&released);
		if (down & (KEY_DOWN | KEY_CPAD_DOWN)) selected = (selected + 1) % count, redraw = true;
		if (down & (KEY_UP | KEY_CPAD_UP)) selected = (selected + count - 1) % count, redraw = true;
		if ((down & KEY_A) && addons[selected]->kind != MOD_BROKEN) checked[selected] = !checked[selected], redraw = true;
		if ((down & KEY_X) && selected > 0)
		{
			std::swap(addons[selected], addons[selected - 1]);
			std::swap(checked[selected], checked[selected - 1]);
			--selected, redraw = true;
		}
		if ((down & KEY_Y) && selected < count - 1)
		{
			std::swap(addons[selected], addons[selected + 1]);
			std::swap(checked[selected], checked[selected + 1]);
			++selected, redraw = true;
		}
		if (down & KEY_START) return 1;
		if (down & KEY_B) return -1;

		if (redraw)
		{
			if (selected < first) first = selected;
			else if (selected >= first + VISIBLE_ITEMS) first = selected - VISIBLE_ITEMS + 1;

			Header();
			printf("  %.44s\n  %s\n", title, T("Complementos (los que quieras):", "Add-ons (any number):"));
			printf("  %s\n", first > 0 ? "  ..." : "");
			for (i = first; i < count && i < first + VISIBLE_ITEMS; ++i)
				printf(i == selected ? "  \x1b[33m> [%c] %-9s %.28s%s\x1b[0m\n\n" : "    [%c] %-9s %.28s%s\n\n",
					addons[i]->kind == MOD_BROKEN ? '-' : checked[i] ? 'x' : ' ', KindName(addons[i]->kind),
					addons[i]->file, addons[i]->folder ? "/" : "");
			printf("  %s\n", i < count ? "  ..." : "");
			printf("\n  %s\n  %s\n", T("A: marcar  X/Y: subir/bajar", "A: mark  X/Y: move up/down"),
				T("START: jugar  B: volver", "START: play  B: back"));
			fflush(stdout);
			redraw = false;
		}
		gspWaitForVBlank();
	}
	return -2;
}

// A patch made for another mod is named after it: SD21-BloodPatch.wad for SD21.wad. It loads
// right after that mod, when that one is chosen too (and both are WADs, or both patch files).
static mod_t *ParentOf(const mod_t *mod, mod_t *const *chosen, int count)
{
	for (int i = 0; i < count; ++i)
	{
		const size_t length = BaseLength(chosen[i]);
		if (chosen[i] != mod && !chosen[i]->folder && !mod->folder && length < strlen(mod->file)
			&& !strncasecmp(mod->file, chosen[i]->file, length)
			&& strchr("-_ ", mod->file[length]) != nullptr
			&& IsPatchFile(mod->file) == IsPatchFile(chosen[i]->file))
			return chosen[i];
	}
	return nullptr;
}

// A mod and, after it, the patches made for it.
static void AddWithPatches(mod_t *mod, mod_t *const *chosen, int count, mod_t **order, int *num)
{
	order[(*num)++] = mod;
	for (int i = 0; i < count; ++i)
		if (ParentOf(chosen[i], chosen, count) == mod)
			AddWithPatches(chosen[i], chosen, count, order, num);
}

// A mod's twin: the WAD of a patch file of its name, or the other way.
static mod_t *FindTwin(const mod_t *mod, mod_t *const *list, int count)
{
	if (mod->folder) return nullptr;
	const size_t length = BaseLength(mod);
	for (int i = 0; i < count; ++i)
		if (!list[i]->folder && IsPatchFile(list[i]->file) != IsPatchFile(mod->file) && list[i]->kind != MOD_BROKEN
			&& BaseLength(list[i]) == length && !strncasecmp(list[i]->file, mod->file, length))
			return list[i];
	return nullptr;
}

static bool HasTwin(const mod_t *patch, mod_t *const *chosen, int count)
{
	return FindTwin(patch, chosen, count) != nullptr;
}

// The order the game loads the chosen mods in. Fixes and looks (sprites, textures, sounds,
// the interface) before the campaign: what it brings of its own wins, as their authors ask.
// What is meant to replace (gameplay, music, the rest) after it. DeHackEd patch files last:
// the game reads them after the patches in WADs. First of them, the ones of a chosen WAD of
// their name (D4V.deh of D4V.wad): the others (extra weapons) go over.
static int LoadOrder(mod_t *campaign, mod_t *const *addons, const bool *checked, int count, mod_t **order)
{
	mod_t *chosen[MAX_MODS + 1];
	int num_chosen = 0, num = 0;

	if (campaign != nullptr) chosen[num_chosen++] = campaign;
	for (int i = 0; i < count; ++i)
		if (checked[i]) chosen[num_chosen++] = addons[i];

	for (int pass = 0; pass < 4; ++pass)
	{
		if (pass == 1 && campaign != nullptr) AddWithPatches(campaign, chosen, num_chosen, order, &num);

		for (int i = 0; i < count; ++i)
		{
			const int kind = addons[i]->kind;
			const bool first = kind == MOD_SPRITES || kind == MOD_TEXTURES || kind == MOD_SOUNDS || kind == MOD_INTERFACE;
			const int wanted = !IsPatchFile(addons[i]->file) ? (first ? 0 : 1) : HasTwin(addons[i], chosen, num_chosen) ? 2 : 3;
			if (checked[i] && wanted == pass && ParentOf(addons[i], chosen, num_chosen) == nullptr)
				AddWithPatches(addons[i], chosen, num_chosen, order, &num);
		}
	}
	return num;
}

// A mod with a patch that is not part of another chosen one: a patch made for it
// (SD21-BloodPatch), or the patch file of a WAD (D4V.deh of D4V.wad).
static bool IsLonePatch(const mod_t *mod, mod_t *const *chosen, int count)
{
	return mod->deh && ParentOf(mod, chosen, count) == nullptr && !(IsPatchFile(mod->file) && HasTwin(mod, chosen, count));
}

static bool IsIn(const mod_t *mod, mod_t *const *list, int count)
{
	for (int i = 0; i < count; ++i)
		if (list[i] == mod) return true;
	return false;
}

#define MAX_WARNED 4

// What may not work in the chosen mods, on one screen. A warning, not a block: the picker
// only guesses from the names inside the files.
// - Mods changing the game itself (DeHackEd: weapons, monsters) step on each other: where
//   both change the same, the last one loaded wins. A patch made for another mod goes with it.
// - A piece without the rest of its mod (D4V.deh without D4V.wad: its graphics are missing).
// 1 to play anyway, -1 to go back, -2 when closed.
static int WarnChoice(mod_t *const *order, int count, mod_t *const *all, int num_all)
{
	bool released = false;
	int patches = 0, missing = 0, shown, i;

	for (i = 0; i < count; ++i)
	{
		const mod_t *twin = FindTwin(order[i], all, num_all);
		const mod_t *parent = ParentOf(order[i], all, num_all);
		patches += IsLonePatch(order[i], order, count);
		missing += (twin != nullptr && !IsIn(twin, order, count)) || (parent != nullptr && !IsIn(parent, order, count));
	}
	if (patches < 2 && missing == 0) return 1;

	Header();
	printf("\n  \x1b[33m%s\x1b[0m %s\n", T("Aviso:", "Warning:"), T("puede que estos mods no funcionen.", "these mods may not work."));

	if (missing > 0)
	{
		printf("\n  %s\n", T("Parte de un mod, sin el resto:", "Part of a mod, without the rest of it:"));
		for (i = 0, shown = 0; i < count && shown < MAX_WARNED; ++i)
		{
			const mod_t *twin = FindTwin(order[i], all, num_all);
			const mod_t *parent = ParentOf(order[i], all, num_all);
			const mod_t *needed = twin != nullptr && !IsIn(twin, order, count) ? twin
				: parent != nullptr && !IsIn(parent, order, count) ? parent : nullptr;
			if (needed != nullptr)
			{
				printf("    %.20s: %s %.20s\n", order[i]->file, T("marca", "mark"), needed->file);
				++shown;
			}
		}
	}

	if (patches >= 2)
	{
		// Three or more rarely go together: the animations of one end up with the actions of
		// another (a weapon's frame running a monster's action crashed DSDA-Doom).
		if (patches >= 3)
			printf("\n  %s\n  \x1b[31m%s\x1b[0m\n", T("Todos cambian el juego (DeHackEd):", "All change the game itself (DeHackEd):"),
				T("tantos juntos pueden colgar el juego:", "so many together can crash the game:"));
		else
			printf("\n  %s\n  %s\n", T("Todos cambian el juego (DeHackEd);", "All change the game itself (DeHackEd);"),
				T("donde chocan, gana el ultimo:", "the last one wins where they meet:"));
		for (i = 0, shown = 0; i < count && shown < MAX_WARNED; ++i)
			if (IsLonePatch(order[i], order, count))
			{
				printf("    %-9s %.32s\n", KindName(order[i]->kind), order[i]->file);
				++shown;
			}
	}

	printf("\n  %s\n", T("A: jugar igual  B: volver", "A: play anyway  B: back"));
	fflush(stdout);

	while (aptMainLoop())
	{
		const u32 down = KeysDown(&released);
		if (down & KEY_A) return 1;
		if (down & KEY_B) return -1;
		gspWaitForVBlank();
	}
	return -2;
}

// The chosen WADs whose patch file was chosen too: their own patches are skipped
// (d_dehacked.cpp), as -nodeh would, for them only: a campaign's patch stays.
static const char *SkipDehWads[MAX_MODS];
static int NumSkipDehWads;

bool N3DS_SkipDehLump(const char *wadPath)
{
	if (wadPath == nullptr) return false;
	const char *slash = strrchr(wadPath, '/');
	const char *name = slash != nullptr ? slash + 1 : wadPath;
	for (int i = 0; i < NumSkipDehWads; ++i)
		if (!strcasecmp(name, SkipDehWads[i]))
		{
			char line[300];
			snprintf(line, sizeof(line), "Skipping the DEH lump of %s: its own patch file replaces it\n", name);
			N3DS_Log(line);
			return true;
		}
	return false;
}

// The campaigns for a game (the first item is none), the chosen one selected when it is there.
static void ListCampaigns(int maps, mod_t *const *all, int count, const char *chosen,
	mod_t **campaigns, const char **names, int *num, int *selected)
{
	names[0] = T("Sin campana (el juego mismo)", "No campaign (the game itself)");
	campaigns[0] = nullptr;
	*num = 1;
	*selected = 0;
	for (int i = 0; i < count; ++i)
	{
		if (all[i]->maps != MAPS_UNKNOWN && all[i]->maps != maps) continue;
		if (!strcasecmp(all[i]->file, chosen)) *selected = *num;
		names[*num] = all[i]->file;
		campaigns[(*num)++] = all[i];
	}
}

// The picker's mods: those of the chosen game's folder, loaded again when the game changes to
// one with another folder. The add-ons marked last time stay marked, in the order they had.
static mod_t Mods[MAX_MODS];
static mod_t *AllMods[MAX_MODS], *AllCampaigns[MAX_MODS], *Addons[MAX_MODS];
static bool Checked[MAX_MODS];
static int NumMods, NumAllCampaigns, NumAddons;
static const char *ModsFolderName;
static char LastAddons[MAX_MODS][256];
static int NumLastAddons;

static void LoadMods(const char *folder)
{
	if (ModsFolderName != nullptr && !strcmp(ModsFolderName, folder)) return;
	for (int i = 0; i < NumMods; ++i) free(Mods[i].file);

	ModsFolderName = folder;
	NumMods = FindMods(Mods, folder);
	NumAllCampaigns = NumAddons = 0;

	// The add-ons in last time's order first (marked), then the rest by name.
	for (int i = 0; i < NumMods; ++i)
	{
		AllMods[i] = &Mods[i];
		if (Mods[i].kind == MOD_CAMPAIGN) AllCampaigns[NumAllCampaigns++] = &Mods[i];
	}
	for (int k = 0; k < NumLastAddons; ++k)
		for (int i = 0; i < NumMods; ++i)
			if (Mods[i].kind != MOD_CAMPAIGN && Mods[i].kind != MOD_BROKEN && !strcasecmp(Mods[i].file, LastAddons[k])
				&& !IsIn(&Mods[i], Addons, NumAddons))
			{
				Checked[NumAddons] = true;
				Addons[NumAddons++] = &Mods[i];
			}
	for (int i = 0; i < NumMods; ++i)
		if (Mods[i].kind != MOD_CAMPAIGN && !IsIn(&Mods[i], Addons, NumAddons))
		{
			Checked[NumAddons] = false;
			Addons[NumAddons++] = &Mods[i];
		}
}

static void ShowNoGame()
{
	Header();
	printf("\n  %s\n\n  %s\n  " N3DS_DATA_DIR "/\n\n  %s\n  " N3DS_DATA_DIR "/mods/\n\n  %s\n",
		T("No hay ningun juego.", "No game found."),
		T("Copia un IWAD (doom2.wad, doom.wad,", "Copy an IWAD (doom2.wad, doom.wad,"),
		T("freedoom2.wad...) a esa carpeta. Los mods van en", "freedoom2.wad...) there. Mods go in"),
		T("START: salir", "START: exit"));
	fflush(stdout);
	bool released = false;
	while (aptMainLoop() && (KeysDown(&released) & KEY_START) == 0) gspWaitForVBlank();
}

// Appends the game and the mods to the arguments; false to quit (START, or the HOME Menu
// closing the application).
bool N3DS_PickGame(FArgs *args, FILE *log)
{
	const char *games[NUM_IWADS];
	int game_index[NUM_IWADS];
	const char *campaign_names[MAX_MODS + 1];
	mod_t *campaigns[MAX_MODS + 1];
	mod_t *order[MAX_MODS + 1];
	char last_game[96] = "", chosen[256] = "", line[256];
	int num_games = 0, num_campaigns = 1, game = 0, campaign = 0, step = 0, num_order, i;

	{
		u8 language = CFG_LANGUAGE_EN;
		if (R_SUCCEEDED(cfguInit())) { CFGU_GetSystemLanguage(&language); cfguExit(); }
		N3DS_PickerSpanish = language == CFG_LANGUAGE_ES;
	}

	for (i = 0; i < NUM_IWADS; ++i)
	{
		char path[128];
		snprintf(path, sizeof(path), N3DS_DATA_DIR "/%s", IWads[i].extra != nullptr ? IWads[i].extra : IWads[i].file);
		if (FileExists(path) && (IWads[i].extra == nullptr || FileExists(FStringf(N3DS_DATA_DIR "/%s", IWads[i].file).GetChars())))
		{
			games[num_games] = IWads[i].name;
			game_index[num_games++] = i;
		}
	}

	// The last choice comes first: the game, the campaign, the add-ons.
	if (FILE *file = fopen(LAST_GAME_FILE, "r"))
	{
		if (fgets(last_game, sizeof(last_game), file) != nullptr) last_game[strcspn(last_game, "\r\n")] = '\0';
		if (fgets(chosen, sizeof(chosen), file) != nullptr) chosen[strcspn(chosen, "\r\n")] = '\0';
		while (NumLastAddons < MAX_MODS && fgets(line, sizeof(line), file) != nullptr)
		{
			line[strcspn(line, "\r\n")] = '\0';
			snprintf(LastAddons[NumLastAddons++], sizeof(LastAddons[0]), "%s", line);
		}
		fclose(file);
	}
	for (i = 0; i < num_games; ++i)
		if (!strcmp(games[i], last_game)) game = i;

	if (num_games == 0)
	{
		consoleInit(GFX_TOP, nullptr);
		N3DS_PickerShown = true;
		ShowNoGame();
		return false;
	}

	// The mods of that game: campaigns and add-ons.
	LoadMods(ModsFolder(IWads[game_index[game]].file));
	ListCampaigns(IWads[game_index[game]].maps, AllCampaigns, NumAllCampaigns, chosen, campaigns, campaign_names, &num_campaigns, &campaign);

	if (num_games != 1 || NumMods > 0)
	{
		hidSetRepeatParameters(20, 6);
		consoleInit(GFX_TOP, nullptr);
		N3DS_PickerShown = true;

		// Step by step: the game, the campaign, the add-ons. B goes a step back (where there
		// was a choice).
		for (;;)
		{
			if (step == 0)
			{
				if (num_games > 1)
				{
					game = ChooseItem(T("Elige un juego:", "Choose a game:"), games, num_games, game,
						T("A: elegir  START: salir", "A: choose  START: exit"));
					if (game < 0) return false;
					LoadMods(ModsFolder(IWads[game_index[game]].file));
					ListCampaigns(IWads[game_index[game]].maps, AllCampaigns, NumAllCampaigns, chosen, campaigns, campaign_names, &num_campaigns, &campaign);
				}
				step = 1;
			}

			if (step == 1)
			{
				if (num_campaigns > 1)
				{
					const int choice = ChooseItem(games[game], campaign_names, num_campaigns, campaign,
						NumAddons > 0 ? T("A: siguiente  B: volver  START: salir", "A: next  B: back  START: exit")
							: T("A: jugar  B: volver  START: salir", "A: start  B: back  START: exit"));
					if (choice == -2) return false;
					if (choice == -1)
					{
						if (num_games > 1) step = 0;
						continue;
					}
					campaign = choice;
					snprintf(chosen, sizeof(chosen), "%s", campaign > 0 ? campaigns[campaign]->file : "");
				}
				step = 2;
			}

			if (step == 2)
			{
				char title[96];
				int choice;
				if (NumAddons == 0) break;

				snprintf(title, sizeof(title), "%s%s%s", games[game], campaign > 0 ? " + " : "", campaign > 0 ? campaigns[campaign]->file : "");
				choice = ChooseAddons(title, Addons, Checked, NumAddons);
				if (choice == 1)
				{
					choice = WarnChoice(order, LoadOrder(campaigns[campaign], Addons, Checked, NumAddons, order), AllMods, NumMods);
					if (choice == -1) continue;	// back to the add-ons
				}
				if (choice == -2) return false;
				if (choice == -1)
				{
					step = num_campaigns > 1 ? 1 : num_games > 1 ? 0 : 2;
					continue;
				}
				break;
			}
		}
	}

	if (FILE *file = fopen(LAST_GAME_FILE, "w"))
	{
		fprintf(file, "%s\n%s\n", games[game], campaign > 0 ? campaigns[campaign]->file : "");
		for (i = 0; i < NumAddons; ++i)
			if (Checked[i]) fprintf(file, "%s\n", Addons[i]->file);
		fclose(file);
	}

	// What is played, in the order it loads.
	num_order = LoadOrder(campaigns[campaign], Addons, Checked, NumAddons, order);
	for (i = 0; i < num_order; ++i)
		if (IsPatchFile(order[i]->file) && HasTwin(order[i], order, num_order))
		{
			const size_t length = BaseLength(order[i]);
			for (int k = 0; k < num_order; ++k)
				if (!IsPatchFile(order[k]->file) && !order[k]->folder && BaseLength(order[k]) == length
					&& !strncasecmp(order[k]->file, order[i]->file, length))
					SkipDehWads[NumSkipDehWads++] = order[k]->file;
		}

	const int entry = game_index[game];
	static char iwadPath[300];
	snprintf(iwadPath, sizeof(iwadPath), N3DS_DATA_DIR "/%s", IWads[entry].file);
	args->AppendRawArg("-iwad");
	args->AppendRawArg(iwadPath);
	fprintf(log, "Game: %s (%s)\n", games[game], iwadPath);
	if (IWads[entry].extra != nullptr)
	{
		args->AppendRawArg("-file");
		args->AppendRawArg(FStringf(N3DS_DATA_DIR "/%s", IWads[entry].extra));
	}
	for (i = 0; i < num_order; ++i)
	{
		const FString path = FStringf(N3DS_DATA_DIR "/%s/%s", ModsFolderName, order[i]->file);
		args->AppendRawArg(IsPatchFile(order[i]->file) ? "-deh" : "-file");
		args->AppendRawArg(path);
		fprintf(log, "Mod %d: %s (%s)\n", i + 1, path.GetChars(), KindName(order[i]->kind));
	}
	for (i = 0; i < NumMods; ++i)
		if (Mods[i].kind == MOD_BROKEN)
			fprintf(log, "Mod %s is not what its name says: it starts with \"%s\"\n", Mods[i].file, Mods[i].start);
	return true;
}
