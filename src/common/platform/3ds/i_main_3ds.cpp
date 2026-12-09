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

extern bool N3DS_PickerSpanish, N3DS_PickerShown;	// n3ds_picker.cpp
bool N3DS_PickGame(FArgs *args, FILE *log);
#define PICKER_T(es, en) (N3DS_PickerSpanish ? (es) : (en))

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
	const bool installed = !envIsHomebrew() && N3DS_PickerShown;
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
	const bool installed = !envIsHomebrew() && N3DS_PickerShown;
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

// Test 108: the game and the mods from the picker (n3ds_picker.cpp, DSDA-Doom's), then the top
// screen back to the engine.
static void AddGameArguments()
{
	const bool play = N3DS_PickGame(Args, LogFile);
	if (N3DS_PickerShown)
	{
		printf("\x1b[2J");
		fflush(stdout);
		devoptab_list[STD_OUT] = &N3DS_NullTab;
		devoptab_list[STD_ERR] = &N3DS_NullTab;
		gfxSetScreenFormat(GFX_TOP, GSP_BGR8_OES);
		gfxSetDoubleBuffering(GFX_TOP, true);
	}
	if (!play) exit(0);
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
	if (!aptShouldClose() && !envIsHomebrew() && N3DS_PickerShown) aptSetChainloaderToSelf();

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
