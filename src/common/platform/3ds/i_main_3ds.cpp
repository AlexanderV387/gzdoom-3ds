/*
** i_main_3ds.cpp
** The Nintendo 3DS port's entry point: New 3DS speed, the SD card folder, the
** log, the game and mods from the SD card (with a picker), then the engine.
**
** 2026 AlexanderV387 (Nintendo 3DS port). GPL v3 (see LICENSE).
*/

#define SDL_MAIN_HANDLED
#include <SDL2/SDL.h>
#include <3ds.h>
#include <signal.h>

#include <dirent.h>
#include <locale.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <sys/iosupport.h>
#include <sys/stat.h>
#include <unistd.h>
#include <algorithm>
#include <cstdlib>

#include "cmdlib.h"
#include "engineerrors.h"
#include "i_interface.h"
#include "i_system.h"
#include "m_argv.h"
#include "printf.h"
#include "version.h"
#include "zstring.h"
#include "platform_3ds.h"

// The test build's number and commit, written by platform/3ds/build-test.sh: every log says
// which code it comes from.
#if __has_include("n3ds_testinfo.h")
#include "n3ds_testinfo.h"
#else
#define N3DS_TEST_ID "dev build (not made with build-test.sh)"
#endif

extern const char *const BACKEND = "3DS";

FString sys_ostype = "Nintendo 3DS";
FArgs *Args;

int GameMain();
void I_StartupJoysticks();

// More memory for the application on the New 3DS (124 MB mode), set in the CIA's metadata;
// the 3DSX gets it from the Homebrew Launcher.
u32 __stacksize__ = 1024 * 1024;

static FILE *LogFile;
static u64 g_StartTick;
static aptHookCookie g_AptHookCookie;

void N3DS_BottomLightApt(bool leaving);	// i_input.cpp

static void N3DS_AtexitCallback()
{
	N3DS_BottomLightApt(true);
	if (FILE *f = fopen(N3DS_DATA_DIR "/log.txt", "a"))
	{
		fputs("[EXIT] atexit callback\n", f);
		fflush(f);
		fsync(fileno(f));
		fclose(f);
	}
}

static void N3DS_AptHookCallback(APT_HookType hookType, void *param)
{
	switch (hookType)
	{
		case APTHOOK_ONSUSPEND:
			N3DS_Log("[APT] suspend\n");
			N3DS_LogFlush();
			N3DS_BottomLightApt(true);
			break;
		case APTHOOK_ONRESTORE:
			N3DS_Log("[APT] restore\n");
			N3DS_LogFlush();
			N3DS_BottomLightApt(false);
			break;
		case APTHOOK_ONSLEEP:
			N3DS_BottomLightApt(true);
			break;
		case APTHOOK_ONWAKEUP:
			N3DS_BottomLightApt(false);
			break;
		case APTHOOK_ONEXIT:
			N3DS_BottomLightApt(true);
			// Log may already be closed by main(); reopen in append mode
			if (FILE *f = fopen(N3DS_DATA_DIR "/log.txt", "a"))
			{
				fputs("[APT] exit\n", f);
				fflush(f);
				fsync(fileno(f));
				fclose(f);
			}
			break;
		default:
			break;
	}
}

void N3DS_Log(const char *text)
{
	if (LogFile == nullptr) return;
	fputs(text, LogFile);
}

long long N3DS_ElapsedMs()
{
	u64 now = svcGetSystemTick();
	return (long long)((now - g_StartTick) / (SYSCLOCK_ARM11 / 1000));
}

// fflush only hands the text to the FS service; fsync (FSFILE_Flush) puts it on the SD card.
// Without it the last lines of the log can be lost when the console is switched off.
void N3DS_LogFlush()
{
	if (LogFile == nullptr) return;
	fflush(LogFile);
	// Once the game is closing, the ~80 [EXIT] marks would each wait for the SD card; the
	// file is closed, and so written, at the end of main. exit-diag.txt in the data folder
	// brings the fsync back to find where a close stops.
	extern volatile sig_atomic_t gameloop_abort;
	static int exitDiag = -1;
	if (gameloop_abort)
	{
		if (exitDiag < 0) { struct stat st; exitDiag = stat(N3DS_DATA_DIR "/exit-diag.txt", &st) == 0; }
		if (!exitDiag) return;
	}
	fsync(fileno(LogFile));
}

static bool PickerSpanish;
static bool PickerShown;	// only then do quitting, crashes and errors go back to it
#define PICKER_T(es, en) (PickerSpanish ? (es) : (en))

void N3DS_FatalError(const char *message)
{
	if (LogFile)
	{
		fprintf(LogFile, "\nFATAL: %s\n", message);
		N3DS_LogMemory("fatal");
	}
	if (FILE *f = fopen(N3DS_DATA_DIR "/fatal.log", "w"))
	{
		fputs(message, f);
		fclose(f);
	}

	if (LogFile)
	{
		fflush(LogFile);
		fsync(fileno(LogFile));
	}

	// Test 107: the error on the top screen until START, as DSDA-Doom. The system's error
	// dialog (errorDisp, an applet the HOME Menu starts) brought the HOME Menu down
	// (svcBreak in "menu", Luma's screen) after a failed start with mods.
	N3DS_BottomLightApt(true);
	u16 width, height;
	if (gfxGetFramebuffer(GFX_TOP, GFX_LEFT, &width, &height) == nullptr) gfxInitDefault();
	for (int i = 0; i < 3; i++) gspWaitForVBlank();	// the GPU's last copies to the screens first
	gfxSet3D(false);
	gfxSetWide(false);
	consoleInit(GFX_TOP, nullptr);

	// The message without the engine's color codes, as much as fits on the screen.
	FString shown;
	for (const char *c = message ? message : ""; *c && shown.Len() < 1000; c++)
	{
		if (*c == 0x1c)
		{
			c++;
			if (*c == '[') while (c[1] && *c != ']') c++;
			if (!*c) break;
		}
		else if (*c != '\r') shown += *c;
	}
	const bool installed = !envIsHomebrew() && PickerShown;
	printf("\x1b[2J\n  \x1b[31m%s 3DS: %s\x1b[0m\n\n%s\n\n  %s\n  %s\n", GAMENAME, PICKER_T("error", "error"), shown.GetChars(),
		PICKER_T("(tambien en log.txt y fatal.log)", "(also in log.txt and fatal.log)"),
		installed ? PICKER_T("START: volver al selector", "START: back to the picker") : PICKER_T("START: salir", "START: exit"));
	fflush(stdout);
	while (!aptShouldClose())
	{
		hidScanInput();
		if (hidKeysDown() & KEY_START) break;
		gspWaitForVBlank();
	}
	if (!aptShouldClose() && installed) aptSetChainloaderToSelf();
	exit(1);
}

FString I_DetectOS()
{
	return "Nintendo 3DS";
}

// Test 105: the game and mod picker, on the top screen's text console before the engine
// starts (as DSDA-Doom's). The IWADs come from N3DS_DATA_DIR, the mods from its "mods"
// folder: WADs, PK3/PK7/ZIP, DeHackEd patches and folders. Marked mods load from the top of
// the list down, and X/Y change that order. The choice is kept in iwad.txt and mods.txt
// (one mod a line, "+" loaded, "-" not). Nothing to choose: straight into the game.
static const struct { const char *file, *name; } IWadNames[] = {
	{ "doom2.wad", "Doom II" }, { "doom.wad", "The Ultimate Doom" },
	{ "plutonia.wad", "Final Doom: Plutonia" }, { "tnt.wad", "Final Doom: TNT Evilution" },
	{ "doom2f.wad", "Doom II (French)" }, { "freedoom2.wad", "Freedoom: Phase 2" },
	{ "freedoom1.wad", "Freedoom: Phase 1" }, { "doom1.wad", "Doom (shareware)" },
	{ "freedm.wad", "FreeDM" }, { "heretic.wad", "Heretic" }, { "heretic1.wad", "Heretic (shareware)" },
	{ "hexen.wad", "Hexen" }, { "strife1.wad", "Strife" }, { "chex3.wad", "Chex Quest 3" },
	{ "chex.wad", "Chex Quest" }, { "harm1.wad", "Harmony" }, { "hacx.wad", "HACX" },
	{ "rekkrsa.wad", "REKKR" },
};

struct N3DSMod
{
	FString name;
	bool on = false;
	bool folder = false;
	bool patch = false;
	long long size = 0;
};

static const int PickerRows = 16;
static const long long PickerWarnBytes = 40ll << 20;	// more than this, and big maps may not fit

static bool IsModName(const char *name, bool &patch)
{
	const char *dot = strrchr(name, '.');
	patch = false;
	if (dot == nullptr) return false;
	if (!strcasecmp(dot, ".deh") || !strcasecmp(dot, ".bex")) return patch = true;
	return !strcasecmp(dot, ".wad") || !strcasecmp(dot, ".pk3") || !strcasecmp(dot, ".pk7")
		|| !strcasecmp(dot, ".zip") || !strcasecmp(dot, ".ipk3");
}

// The mods in the order mods.txt keeps, then the new ones by name (not loaded).
static void FindMods(TArray<N3DSMod> &mods)
{
	TArray<N3DSMod> found;
	if (DIR *dir = opendir(N3DS_DATA_DIR "/mods"))
	{
		while (dirent *entry = readdir(dir))
		{
			if (entry->d_name[0] == '.') continue;
			N3DSMod mod;
			mod.name = entry->d_name;
			struct stat st;
			if (stat(FStringf(N3DS_DATA_DIR "/mods/%s", entry->d_name).GetChars(), &st) != 0) continue;
			mod.folder = S_ISDIR(st.st_mode);
			if (!mod.folder && !IsModName(entry->d_name, mod.patch)) continue;
			bool iwad = false;	// a game left in mods/ is not a mod (AddGameArguments says so)
			for (auto &known : IWadNames) if (!strcasecmp(entry->d_name, known.file)) iwad = true;
			if (iwad) continue;
			mod.size = mod.folder ? 0 : (long long)st.st_size;
			found.Push(mod);
		}
		closedir(dir);
	}
	// By name without the extension (as DSDA-Doom): a mod before the patches named after it
	// (SD21.wad, then SD21-BloodPatch.wad) and a WAD before its own .deh (D4V.wad, D4V.deh).
	std::sort(found.begin(), found.end(), [](const N3DSMod &a, const N3DSMod &b)
	{
		const char *da = a.folder ? nullptr : strrchr(a.name.GetChars(), '.');
		const char *db = b.folder ? nullptr : strrchr(b.name.GetChars(), '.');
		const FString ka = da ? FString(a.name.GetChars(), da - a.name.GetChars()) : a.name;
		const FString kb = db ? FString(b.name.GetChars(), db - b.name.GetChars()) : b.name;
		const int c = ka.CompareNoCase(kb);
		if (c != 0) return c < 0;
		if (a.patch != b.patch) return b.patch;
		return a.name.CompareNoCase(b.name) < 0;
	});
	if (FILE *f = fopen(N3DS_DATA_DIR "/mods.txt", "r"))
	{
		char line[300];
		while (fgets(line, sizeof(line), f))
		{
			line[strcspn(line, "\r\n")] = 0;
			if ((line[0] != '+' && line[0] != '-') || !line[1]) continue;
			for (unsigned i = 0; i < found.Size(); i++)
			{
				if (found[i].name.CompareNoCase(line + 1) == 0)
				{
					found[i].on = line[0] == '+';
					mods.Push(found[i]);
					found.Delete(i);
					break;
				}
			}
		}
		fclose(f);
	}
	for (auto &mod : found) mods.Push(mod);
}

static void SaveChoice(const char *iwad, const TArray<N3DSMod> &mods)
{
	if (FILE *f = fopen(N3DS_DATA_DIR "/iwad.txt", "w")) { fprintf(f, "%s\n", iwad); fclose(f); }
	if (FILE *f = fopen(N3DS_DATA_DIR "/mods.txt", "w"))
	{
		for (auto &mod : mods) fprintf(f, "%c%s\n", mod.on ? '+' : '-', mod.name.GetChars());
		fclose(f);
	}
}

static u32 PickerKeys(bool &released)
{
	hidScanInput();
	if (!released) { released = hidKeysHeld() == 0; return 0; }
	return hidKeysDown() | (hidKeysDownRepeat() & (KEY_UP | KEY_DOWN | KEY_CPAD_UP | KEY_CPAD_DOWN));
}

static void PickerHeader(const char *subtitle)
{
	printf("\x1b[2J\n  \x1b[31m%s 3DS\x1b[0m  %s\n\n", GAMENAME, subtitle);
}

// Returns the chosen game, or -1 when the system closes the application.
static int PickGame(const TArray<int> &games, int selected)
{
	bool released = false, redraw = true;
	const int count = games.Size();
	while (aptMainLoop())
	{
		const u32 down = PickerKeys(released);
		if (down & (KEY_DOWN | KEY_CPAD_DOWN)) selected = (selected + 1) % count, redraw = true;
		if (down & (KEY_UP | KEY_CPAD_UP)) selected = (selected + count - 1) % count, redraw = true;
		if (down & (KEY_A | KEY_START)) return selected;
		if (redraw)
		{
			PickerHeader("");
			printf("  %s\n\n", PICKER_T("Elige el juego:", "Choose the game:"));
			for (int i = 0; i < count; i++)
				printf(i == selected ? "  \x1b[33m> %.44s\x1b[0m\n" : "    %.44s\n", IWadNames[games[i]].name);
			printf("\n  %s\n", PICKER_T("A: elegir", "A: choose"));
			fflush(stdout);
			redraw = false;
		}
		gspWaitForVBlank();
	}
	return -1;
}

// 1 to play, 0 back to the games, -1 when the system closes the application.
static int PickMods(const char *game, TArray<N3DSMod> &mods, bool canGoBack)
{
	bool released = false, redraw = true;
	const int count = mods.Size();
	int selected = 0, first = 0;
	while (aptMainLoop())
	{
		const u32 down = PickerKeys(released);
		if (down & (KEY_DOWN | KEY_CPAD_DOWN)) selected = (selected + 1) % count, redraw = true;
		if (down & (KEY_UP | KEY_CPAD_UP)) selected = (selected + count - 1) % count, redraw = true;
		if (down & KEY_A) mods[selected].on = !mods[selected].on, redraw = true;
		if ((down & KEY_X) && selected > 0) std::swap(mods[selected], mods[selected - 1]), selected--, redraw = true;
		if ((down & KEY_Y) && selected < count - 1) std::swap(mods[selected], mods[selected + 1]), selected++, redraw = true;
		if (down & KEY_SELECT) { for (auto &mod : mods) mod.on = false; redraw = true; }
		if (down & KEY_START) return 1;
		if ((down & KEY_B) && canGoBack) return 0;
		if (redraw)
		{
			if (selected < first) first = selected;
			else if (selected >= first + PickerRows) first = selected - PickerRows + 1;
			int marked = 0;
			long long bytes = 0;
			for (auto &mod : mods) if (mod.on) marked++, bytes += mod.size;

			PickerHeader(game);
			printf("  %s\n", PICKER_T("Mods (cargan de arriba abajo):", "Mods (they load from the top down):"));
			printf("  %s\n", first > 0 ? "  ..." : "");
			for (int i = first; i < count && i < first + PickerRows; i++)
			{
				char size[16];
				if (mods[i].folder) snprintf(size, sizeof(size), "%s", PICKER_T("carpeta", "folder"));
				else snprintf(size, sizeof(size), "%.1f MB", mods[i].size / 1048576.0);
				printf(i == selected ? "  \x1b[33m> [%c] %-31.31s %8s\x1b[0m\n" : "    [%c] %-31.31s %8s\n",
					mods[i].on ? 'x' : ' ', mods[i].name.GetChars(), size);
			}
			for (int i = count - first; i < PickerRows; i++) printf("\n");
			printf("  %s\n", first + PickerRows < count ? "  ..." : "");
			printf("  %s %d (%.1f MB)\n", PICKER_T("Marcados:", "Marked:"), marked, bytes / 1048576.0);
			printf("  \x1b[31m%s\x1b[0m\n", bytes > PickerWarnBytes
				? PICKER_T("Mods grandes: puede faltar memoria", "Big mods: memory may run out") : "");
			printf("  %s\n", PICKER_T("A: marcar  X/Y: subir/bajar  SELECT: ninguno", "A: mark  X/Y: move up/down  SELECT: none"));
			printf("  %s\n", canGoBack ? PICKER_T("START: jugar  B: juegos", "START: play  B: games") : PICKER_T("START: jugar", "START: play"));
			fflush(stdout);
			redraw = false;
		}
		gspWaitForVBlank();
	}
	return -1;
}

// Test 106: what may not work in the chosen mods, on one screen before playing (as DSDA-Doom).
// A warning, not a block: it only guesses from the names. A mod's twin is the WAD of a patch
// file of its name or the other way (D4V.wad, D4V.deh); its parent, a mod of the same kind
// whose name starts its own and a "-", "_" or space (SD21.wad for SD21-BloodPatch.wad).
static FString ModBase(const N3DSMod &mod)
{
	const char *dot = mod.folder ? nullptr : strrchr(mod.name.GetChars(), '.');
	return dot ? FString(mod.name.GetChars(), dot - mod.name.GetChars()) : mod.name;
}

static int TwinOf(const TArray<N3DSMod> &mods, int i)
{
	if (mods[i].folder) return -1;
	for (unsigned j = 0; j < mods.Size(); j++)
		if ((int)j != i && !mods[j].folder && mods[j].patch != mods[i].patch && ModBase(mods[j]).CompareNoCase(ModBase(mods[i])) == 0)
			return j;
	return -1;
}

static int ParentOf(const TArray<N3DSMod> &mods, int i)
{
	const char *name = mods[i].name.GetChars();
	for (unsigned j = 0; j < mods.Size(); j++)
	{
		const FString base = ModBase(mods[j]);
		const size_t length = base.Len();
		if ((int)j != i && !mods[j].folder && mods[j].patch == mods[i].patch && length < strlen(name)
			&& !strncasecmp(name, base.GetChars(), length) && strchr("-_ ", name[length]) != nullptr)
			return j;
	}
	return -1;
}

// A WAD with a DEHACKED lump changes the game itself, as a patch file does.
static bool WadHasDehacked(const char *path)
{
	FILE *f = fopen(path, "rb");
	if (f == nullptr) return false;
	unsigned char head[12];
	bool found = false;
	if (fread(head, 1, 12, f) == 12 && (!memcmp(head, "PWAD", 4) || !memcmp(head, "IWAD", 4)))
	{
		const uint32_t count = head[4] | head[5] << 8 | head[6] << 16 | (uint32_t)head[7] << 24;
		const uint32_t offset = head[8] | head[9] << 8 | head[10] << 16 | (uint32_t)head[11] << 24;
		char entry[16];
		if (count < 100000 && fseek(f, offset, SEEK_SET) == 0)
			for (uint32_t i = 0; i < count && fread(entry, 1, 16, f) == 16 && !found; i++)
				found = !strncasecmp(entry + 8, "DEHACKED", 8);
	}
	fclose(f);
	return found;
}

static bool ChangesGame(const N3DSMod &mod)
{
	if (mod.patch) return true;
	const char *dot = strrchr(mod.name.GetChars(), '.');
	return !mod.folder && dot && !strcasecmp(dot, ".wad")
		&& WadHasDehacked(FStringf(N3DS_DATA_DIR "/mods/%s", mod.name.GetChars()).GetChars());
}

// 1 to play, 0 back to the mods, -1 when the system closes the application.
static int WarnChoice(const TArray<N3DSMod> &mods)
{
	const int MaxShown = 4;
	TArray<int> lone, missing;
	for (unsigned i = 0; i < mods.Size(); i++)
	{
		if (!mods[i].on) continue;
		const int twin = TwinOf(mods, i), parent = ParentOf(mods, i);
		if ((twin >= 0 && !mods[twin].on) || (parent >= 0 && !mods[parent].on)) missing.Push(i);
		const bool ownPatch = mods[i].patch && twin >= 0 && mods[twin].on;
		if (!ownPatch && (parent < 0 || !mods[parent].on) && ChangesGame(mods[i])) lone.Push(i);
	}
	if (lone.Size() < 2 && missing.Size() == 0) return 1;

	PickerHeader("");
	printf("  \x1b[33m%s\x1b[0m\n", PICKER_T("Aviso: puede que estos mods no funcionen.", "Warning: these mods may not work."));
	if (missing.Size() > 0)
	{
		printf("\n  %s\n", PICKER_T("Parte de un mod, sin el resto:", "Part of a mod, without the rest of it:"));
		for (unsigned k = 0; k < missing.Size() && (int)k < MaxShown; k++)
		{
			const int i = missing[k], twin = TwinOf(mods, i), parent = ParentOf(mods, i);
			const int needed = twin >= 0 && !mods[twin].on ? twin : parent;
			printf("    %.18s: %s %.18s\n", mods[i].name.GetChars(), PICKER_T("marca", "mark"), mods[needed].name.GetChars());
		}
	}
	if (lone.Size() >= 2)
	{
		// Three or more rarely go together: in DSDA-Doom a weapon's frame running a monster's
		// action crashed the game.
		if (lone.Size() >= 3)
			printf("\n  %s\n  \x1b[31m%s\x1b[0m\n", PICKER_T("Todos cambian el juego (DeHackEd):", "All change the game itself (DeHackEd):"),
				PICKER_T("tantos juntos pueden colgar el juego:", "so many together can crash the game:"));
		else
			printf("\n  %s\n  %s\n", PICKER_T("Los dos cambian el juego (DeHackEd);", "Both change the game itself (DeHackEd);"),
				PICKER_T("donde chocan, gana el ultimo:", "the last one wins where they meet:"));
		for (unsigned k = 0; k < lone.Size() && (int)k < MaxShown; k++) printf("    %.44s\n", mods[lone[k]].name.GetChars());
	}
	printf("\n  %s\n", PICKER_T("A: jugar igual  B: volver", "A: play anyway  B: back"));
	fflush(stdout);

	bool released = false;
	while (aptMainLoop())
	{
		const u32 down = PickerKeys(released);
		if (down & KEY_A) return 1;
		if (down & KEY_B) return 0;
		gspWaitForVBlank();
	}
	return -1;
}

static void PickerLanguage()
{
	u8 language = CFG_LANGUAGE_EN;
	if (R_SUCCEEDED(cfguInit())) { CFGU_GetSystemLanguage(&language); cfguExit(); }
	PickerSpanish = language == CFG_LANGUAGE_ES;
}

// Test 106: crashes (a CPU exception: a bad pointer, often mods that do not go together) end on
// a screen of ours, not on Luma's with the console to turn off (as DSDA-Doom). Nothing is
// mended: the process ends, and the installed title starts again in the picker.
extern "C" void __appExit(void);
static u8 CrashStack[0x4000] __attribute__((aligned(8)));

[[noreturn]] static void CrashExit()
{
	// Services closed as at any exit, but the heap is not given back: the other threads (sound,
	// GPU events) still run on it until the process ends.
	__appExit();
	svcExitProcess();
	for (;;) {}
}

static void __attribute__((target("arm"), noreturn)) CrashHandler(ERRF_ExceptionInfo *excep, CpuRegisters *regs)
{
	static volatile int crashing = 0;
	static const char *const kinds[] = { "prefetch abort", "data abort", "undefined instruction", "VFP exception" };
	const char *kind = (unsigned)excep->type < 4 ? kinds[(unsigned)excep->type] : "exception";
	if (crashing) CrashExit();	// a crash in here, or in another thread meanwhile
	crashing = 1;

	// The log, straight to its file: the C library's buffers may be what broke.
	if (LogFile != nullptr)
	{
		char line[200];
		const int length = snprintf(line, sizeof(line), "\nCRASH: %s at %08lX (from %08lX), address %08lX\n",
			kind, (unsigned long)regs->pc, (unsigned long)regs->lr, (unsigned long)excep->far);
		write(fileno(LogFile), line, length);
		fsync(fileno(LogFile));
	}
	N3DS_BottomLightApt(true);

	for (int i = 0; i < 3; i++) gspWaitForVBlank();	// the GPU's last copies to the screens first
	gfxSet3D(false);
	gfxSetWide(false);
	consoleInit(GFX_TOP, nullptr);
	const bool installed = !envIsHomebrew() && PickerShown;
	printf("\x1b[2J\n  \x1b[31m%s 3DS\x1b[0m\n\n  %s\n\n  %s\n  %s\n\n  (%s, %08lX)\n\n  %s\n", GAMENAME,
		PICKER_T("El juego se cerro por un fallo.", "The game crashed."),
		PICKER_T("Lo mas probable: mods que no van juntos", "Most likely, mods that do not go together"),
		PICKER_T("(el aviso antes de jugar dice cuales).", "(the warning before playing lists them)."),
		kind, (unsigned long)regs->pc,
		installed ? PICKER_T("START: volver al selector", "START: back to the picker") : PICKER_T("START: salir", "START: exit"));
	fflush(stdout);

	while (!aptShouldClose())
	{
		hidScanInput();
		if (hidKeysDown() & KEY_START) break;
		gspWaitForVBlank();
	}
	if (!aptShouldClose() && installed) aptSetChainloaderToSelf();
	CrashExit();
}

// After the picker the top screen is the engine's again, and stdout writes nowhere.
static ssize_t N3DS_NullWrite(struct _reent *r, void *fd, const char *ptr, size_t len) { return len; }
static const devoptab_t N3DS_NullTab = { "null", 0, nullptr, nullptr, N3DS_NullWrite };

static void AddGameArguments()
{
	PickerLanguage();
	TArray<int> games;
	struct stat st;
	for (int i = 0; i < (int)countof(IWadNames); i++)
		if (stat(FStringf(N3DS_DATA_DIR "/%s", IWadNames[i].file).GetChars(), &st) == 0) games.Push(i);
	if (games.Size() == 0)
	{
		// A game left in a folder of the data folder instead of in it: where, for the message.
		static const char *const folders[] = { "mods", "doom", "doom2", "wads", "iwads", "data" };
		for (const char *folder : folders)
			for (auto &known : IWadNames)
				if (stat(FStringf(N3DS_DATA_DIR "/%s/%s", folder, known.file).GetChars(), &st) == 0)
					N3DS_FatalError(FStringf("%s is in " N3DS_DATA_DIR "/%s/\n\nMove it to " N3DS_DATA_DIR "/ (the folder itself).",
						known.file, folder).GetChars());
		N3DS_FatalError("No game found.\n\nCopy an IWAD (doom2.wad, doom.wad, freedoom2.wad...) to sdmc:/3ds/gzdoom/");
	}
	int game = 0;
	if (FILE *chosen = fopen(N3DS_DATA_DIR "/iwad.txt", "r"))
	{
		char name[256] = "";
		if (fgets(name, sizeof(name), chosen))
		{
			name[strcspn(name, "\r\n")] = 0;
			for (unsigned i = 0; i < games.Size(); i++)
				if (!strcasecmp(name, IWadNames[games[i]].file)) game = i;
		}
		fclose(chosen);
	}
	TArray<N3DSMod> mods;
	FindMods(mods);

	if (games.Size() > 1 || mods.Size() > 0)
	{
		PickerShown = true;
		hidSetRepeatParameters(20, 6);
		consoleInit(GFX_TOP, nullptr);
		bool chooseGame = games.Size() > 1;
		for (;;)
		{
			if (chooseGame)
			{
				game = PickGame(games, game);
				if (game < 0) exit(0);
			}
			if (mods.Size() == 0) break;
			const int result = PickMods(IWadNames[games[game]].name, mods, games.Size() > 1);
			if (result < 0) exit(0);
			chooseGame = result == 0;
			if (result == 0) continue;
			const int warned = WarnChoice(mods);
			if (warned < 0) exit(0);
			if (warned > 0) break;
		}
		printf("\x1b[2J");
		fflush(stdout);
		devoptab_list[STD_OUT] = &N3DS_NullTab;
		devoptab_list[STD_ERR] = &N3DS_NullTab;
		gfxSetScreenFormat(GFX_TOP, GSP_BGR8_OES);
		gfxSetDoubleBuffering(GFX_TOP, true);
		SaveChoice(IWadNames[games[game]].file, mods);
	}

	static char iwadPath[512];
	snprintf(iwadPath, sizeof(iwadPath), N3DS_DATA_DIR "/%s", IWadNames[games[game]].file);
	Args->AppendRawArg("-iwad");
	Args->AppendRawArg(iwadPath);
	fprintf(LogFile, "IWAD: %s\n", iwadPath);

	for (auto &mod : mods)
	{
		if (!mod.on) continue;
		const FString path = FStringf(N3DS_DATA_DIR "/mods/%s", mod.name.GetChars());
		Args->AppendRawArg(mod.patch ? "-deh" : "-file");
		Args->AppendRawArg(path);
		fprintf(LogFile, "%s: %s%s\n", mod.patch ? "Patch" : "Mod", path.GetChars(), mod.folder ? " (folder)" : "");
	}
}

int main(int argc, char **argv)
{
	atexit(N3DS_AtexitCallback);
	threadOnException(CrashHandler, CrashStack + sizeof(CrashStack), WRITE_DATA_TO_HANDLER_STACK);
	osSetSpeedupEnable(true);	// New 3DS: 804 MHz and the L2 cache
	Result g_RomfsInitRc = romfsInit();
	mkdir("sdmc:/3ds", 0777);
	mkdir(N3DS_DATA_DIR, 0777);

	LogFile = fopen(N3DS_DATA_DIR "/log.txt", "w");
	if (LogFile) setvbuf(LogFile, nullptr, _IOLBF, 4096);	// line by line: a crash keeps the log
	fprintf(LogFile, "%s %s for Nintendo 3DS (%s)\n", GAMENAME, GetVersionString(), __DATE__);
	fprintf(LogFile, "Test: %s\n", N3DS_TEST_ID);
	N3DS_LogFlush();

	g_StartTick = svcGetSystemTick();

	N3DS_LogMemory("start");
	fprintf(LogFile, "T+0 ms: start\n");
	gfxInitDefault();

	aptHook(&g_AptHookCookie, N3DS_AptHookCallback, NULL);

	setlocale(LC_ALL, "C");
	if (SDL_Init(0) < 0)
	{
		N3DS_FatalError(SDL_GetError());
	}

	// Azahar calls with argc=0 and argv=(null); FArgs::CheckParm skips position 0,
	// so -iwad added later lands there and is invisible. Provide a minimal argv[0].
	if (argc < 1 || argv == nullptr || argv[0] == nullptr)
	{
		static char progname[] = "uzdoom";
		static char *fake_argv[1] = { progname };
		argv = fake_argv;
		argc = 1;
	}
	Args = new FArgs(argc, argv);
	AddGameArguments();

	// The engine's own data (gzdoom.pk3 and game_support.pk3): in the RomFS (the CIA's, or the
	// one inside the 3DSX), else in the SD card's data folder.
	struct stat st;
	bool pk3_ok = (stat("romfs:/data/" BASEWAD, &st) == 0);
	progdir = pk3_ok ? "romfs:/data/" : N3DS_DATA_DIR "/data/";
	fprintf(LogFile, "Engine data: %s\n", progdir.GetChars());
	fflush(LogFile);

	I_StartupJoysticks();

	fprintf(LogFile, "T+%lld ms: GameMain start\n", N3DS_ElapsedMs());
	fflush(LogFile);

	const int result = GameMain();

	// Test 106: quitting the installed title starts it again in the picker (as DSDA-Doom); a
	// .3dsx goes back to the Homebrew Launcher, and HOME closes either.
	if (!aptShouldClose() && !envIsHomebrew() && PickerShown) aptSetChainloaderToSelf();

	N3DS_Log("[EXIT] after GameMain"); N3DS_LogFlush();
	fprintf(LogFile, "T+%lld ms: GameMain exit %d\n", N3DS_ElapsedMs(), result);
	N3DS_LogFlush();

	SDL_Quit();
	N3DS_Log("[EXIT] after SDL_Quit"); N3DS_LogFlush();

	gfxExit();
	N3DS_Log("[EXIT] after gfxExit"); N3DS_LogFlush();

	#if 0
	romfsExit();
	N3DS_Log("[EXIT] after romfsExit"); N3DS_LogFlush();
	#endif

	if (LogFile) fclose(LogFile);
	LogFile = nullptr;

	N3DS_Log("[EXIT] log closed, before return"); N3DS_LogFlush();
	return result;
}
