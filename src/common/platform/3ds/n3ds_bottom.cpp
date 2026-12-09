/*
** n3ds_bottom.cpp
** The Nintendo 3DS bottom screen: status bar, map, weapon buttons and the on-screen keyboard
** (n3ds-ports/docs/controles-fps.md). Drawn by C3DFrameBuffer::DrawBottom3DS into a 320x240
** 2D drawer of its own (twod points to it meanwhile); touches come from i_input.cpp.
*/

#include <algorithm>
#include <ctype.h>
#include <stdio.h>

#include "c_bind.h"
#include "c_console.h"
#include "c_cvars.h"
#include "cmdlib.h"
#include "c_dispatch.h"
#include "d_event.h"
#include "d_gui.h"
#include "d_player.h"
#include "dikeys.h"
#include "doomstat.h"
#include "g_game.h"
#include "g_levellocals.h"
#include "i_time.h"
#include "menu.h"
#include "r_utility.h"
#include "sbar.h"
#include "texturemanager.h"
#include "v_draw.h"
#include "v_font.h"
#include "v_video.h"

EXTERN_CVAR(Int, screenblocks)
EXTERN_CVAR(Bool, n3ds_bottommap)
EXTERN_CVAR(Float, n3ds_bottomzoom)
EXTERN_CVAR(Bool, freelook)
int N3DS_CirclePad2();	// i_input.cpp
void N3DS_Log(const char *text);	// platform_3ds.h
extern bool GUICapture;
extern int paused;
bool AM_DrawBottomMap3DS(int x, int y, int w, int h);	// am_map.cpp

CVAR(Bool, n3ds_hudtop, false, CVAR_ARCHIVE | CVAR_GLOBALCONFIG)	// classic: the status bar stays on top
CVAR(Int, n3ds_hudpos, 0, CVAR_ARCHIVE | CVAR_GLOBALCONFIG)	// on the bottom screen: 0 above the map, 1 below
CVAR(Bool, n3ds_weapons, false, CVAR_ARCHIVE | CVAR_GLOBALCONFIG)	// weapon buttons
CVAR(Int, n3ds_weappos, 0, CVAR_ARCHIVE | CVAR_GLOBALCONFIG)	// 0 row at the bottom, 1 column left, 2 column right
CVAR(Int, n3ds_weapmode, 0, CVAR_ARCHIVE | CVAR_GLOBALCONFIG)	// 0 one button per slot, 1 one per weapon
CVAR(Int, n3ds_cfgver, 0, CVAR_ARCHIVE | CVAR_GLOBALCONFIG)	// one-time changes to older configurations

// Test 101, as in DSDA-Doom: turning with the touch screen, how to run, and a frame counter.
CVAR(Bool, n3ds_touchturn, false, CVAR_ARCHIVE | CVAR_GLOBALCONFIG)
CUSTOM_CVAR(Int, n3ds_touchspeed, 4, CVAR_ARCHIVE | CVAR_GLOBALCONFIG)
{
	if (self < 1) self = 1;
	else if (self > 10) self = 10;
}
CVAR(Int, n3ds_runmode, 0, CVAR_ARCHIVE | CVAR_GLOBALCONFIG)	// 0 hold the button, 1 press once, 2 Circle Pad pushed
CVAR(Bool, n3ds_bottomfps, false, CVAR_ARCHIVE | CVAR_GLOBALCONFIG)	// frame counter on the bottom screen

// Test 102: aiming with the gyroscope (off by default; a button held pauses it).
CVAR(Bool, n3ds_gyro, false, CVAR_ARCHIVE | CVAR_GLOBALCONFIG)
CUSTOM_CVAR(Int, n3ds_gyrospeed, 4, CVAR_ARCHIVE | CVAR_GLOBALCONFIG)
{
	if (self < 1) self = 1;
	else if (self > 10) self = 10;
}
CVAR(Bool, n3ds_gyroinvx, false, CVAR_ARCHIVE | CVAR_GLOBALCONFIG)
CVAR(Bool, n3ds_gyroinvy, true, CVAR_ARCHIVE | CVAR_GLOBALCONFIG)
static bool GyroPaused;
static void Cmd_GyroPauseOn(FCommandLine &, int) { GyroPaused = true; }
static void Cmd_GyroPauseOff(FCommandLine &, int) { GyroPaused = false; }
static FConsoleCommand GyroPauseOnRef("+n3ds_gyropause", Cmd_GyroPauseOn);
static FConsoleCommand GyroPauseOffRef("-n3ds_gyropause", Cmd_GyroPauseOff);

// "Restore the default buttons": every binding back to the engine's defaults.
CCMD(n3ds_resetbinds)
{
	C_UnbindAll();
	AddCommandString("binddefaults");
}

CCMD(n3ds_weapreset)
{
	n3ds_weapons = false;
	n3ds_weappos = 0;
	n3ds_weapmode = 0;
}

struct Rect3DS
{
	int x1 = 0, y1 = 0, x2 = 0, y2 = 0;
	bool Has(int x, int y) const { return x >= x1 && x < x2 && y >= y1 && y < y2; }
};

// The same look as the other ports' bottom screens (DSDA-Doom's n3ds_dsda.c): black, dark,
// gray and white, filled rectangles and a 5x7 font.
enum : uint32_t { UI_Black = 0x000000, UI_Dark = 0x303030, UI_Gray = 0x808080, UI_White = 0xffffff };

static void FillRect(int x, int y, int w, int h, uint32_t color)
{
	if (w > 0 && h > 0) ClearRect(twod, x, y, x + w, y + h, -1, color);
}

// 5x7 letters: the rows' 5 low bits, the leftmost pixel the highest.
static const struct { char ch; uint8_t rows[7]; } Font5x7[] =
{
	{'0', {0x0E,0x11,0x13,0x15,0x19,0x11,0x0E}}, {'1', {0x04,0x0C,0x04,0x04,0x04,0x04,0x0E}},
	{'2', {0x0E,0x11,0x01,0x02,0x04,0x08,0x1F}}, {'3', {0x1F,0x02,0x04,0x02,0x01,0x11,0x0E}},
	{'4', {0x02,0x06,0x0A,0x12,0x1F,0x02,0x02}}, {'5', {0x1F,0x10,0x1E,0x01,0x01,0x11,0x0E}},
	{'6', {0x06,0x08,0x10,0x1E,0x11,0x11,0x0E}}, {'7', {0x1F,0x01,0x02,0x04,0x08,0x08,0x08}},
	{'8', {0x0E,0x11,0x11,0x0E,0x11,0x11,0x0E}}, {'9', {0x0E,0x11,0x11,0x0F,0x01,0x02,0x0C}},
	{'A', {0x0E,0x11,0x11,0x11,0x1F,0x11,0x11}}, {'B', {0x1E,0x11,0x11,0x1E,0x11,0x11,0x1E}},
	{'C', {0x0E,0x11,0x10,0x10,0x10,0x11,0x0E}}, {'D', {0x1C,0x12,0x11,0x11,0x11,0x12,0x1C}},
	{'E', {0x1F,0x10,0x10,0x1E,0x10,0x10,0x1F}}, {'F', {0x1F,0x10,0x10,0x1E,0x10,0x10,0x10}},
	{'G', {0x0E,0x11,0x10,0x17,0x11,0x11,0x0F}}, {'H', {0x11,0x11,0x11,0x1F,0x11,0x11,0x11}},
	{'I', {0x0E,0x04,0x04,0x04,0x04,0x04,0x0E}}, {'J', {0x07,0x02,0x02,0x02,0x02,0x12,0x0C}},
	{'K', {0x11,0x12,0x14,0x18,0x14,0x12,0x11}}, {'L', {0x10,0x10,0x10,0x10,0x10,0x10,0x1F}},
	{'M', {0x11,0x1B,0x15,0x15,0x11,0x11,0x11}}, {'N', {0x11,0x11,0x19,0x15,0x13,0x11,0x11}},
	{'O', {0x0E,0x11,0x11,0x11,0x11,0x11,0x0E}}, {'P', {0x1E,0x11,0x11,0x1E,0x10,0x10,0x10}},
	{'Q', {0x0E,0x11,0x11,0x11,0x15,0x12,0x0D}}, {'R', {0x1E,0x11,0x11,0x1E,0x14,0x12,0x11}},
	{'S', {0x0F,0x10,0x10,0x0E,0x01,0x01,0x1E}}, {'T', {0x1F,0x04,0x04,0x04,0x04,0x04,0x04}},
	{'U', {0x11,0x11,0x11,0x11,0x11,0x11,0x0E}}, {'V', {0x11,0x11,0x11,0x11,0x11,0x0A,0x04}},
	{'W', {0x11,0x11,0x11,0x15,0x15,0x15,0x0A}}, {'X', {0x11,0x11,0x0A,0x04,0x0A,0x11,0x11}},
	{'Y', {0x11,0x11,0x11,0x0A,0x04,0x04,0x04}}, {'Z', {0x1F,0x01,0x02,0x04,0x08,0x10,0x1F}},
	{'-', {0x00,0x00,0x00,0x1F,0x00,0x00,0x00}}, {'.', {0x00,0x00,0x00,0x00,0x00,0x0C,0x0C}},
	{'_', {0x00,0x00,0x00,0x00,0x00,0x00,0x1F}},
};

// One character; each row's runs of pixels are one rectangle.
static void DrawChar5x7(int x, int y, char ch, int scale, uint32_t color)
{
	for (auto &glyph : Font5x7)
	{
		if (glyph.ch != ch) continue;
		for (int row = 0; row < 7; row++)
		{
			for (int col = 0; col < 5; )
			{
				if (!(glyph.rows[row] & (0x10 >> col))) { col++; continue; }
				int end = col;
				while (end < 5 && (glyph.rows[row] & (0x10 >> end))) end++;
				FillRect(x + col * scale, y + row * scale, (end - col) * scale, scale, color);
				col = end;
			}
		}
		return;
	}
}

static void DrawText5x7(int x, int y, const char *text, int scale, uint32_t color)
{
	for (; *text != '\0'; text++, x += 6 * scale)
		DrawChar5x7(x, y, *text, scale, color);
}

//==========================================================================
//
// Running (G_BuildTiccmd): while the button is held; pressed once, until the player stops after
// moving; or also with the Circle Pad pushed to its edge. The same as DSDA-Doom.
//
//==========================================================================

bool N3DS_Running(bool runButton, bool moving)
{
	static bool wasHeld, toggled, hasMoved;
	const bool pressed = runButton && !wasHeld;
	wasHeld = runButton;
	const int pad2 = N3DS_CirclePad2();
	switch (n3ds_runmode)
	{
	case 1:
		moving = moving || pad2 >= 30 * 30;
		if (pressed)
		{
			toggled = !toggled;
			hasMoved = false;
		}
		if (toggled && moving) hasMoved = true;
		else if (toggled && hasMoved && !moving) toggled = false;	// stopping stops running
		return toggled;
	case 2:
		return runButton || pad2 >= 140 * 140;
	default:
		return runButton;
	}
}

//==========================================================================
//
// Frame counter (top right of the bottom screen): frames per second in white and, in yellow,
// the slowest frame of that second in milliseconds. Counted every frame
// (C3DFrameBuffer::DrawBottom3DS), shown on the frames that draw the bottom screen.
//
//==========================================================================

static int CounterFps, CounterWorst;

void N3DS_FrameTick3DS()
{
	static uint64_t start, last;
	static int frames, worst;
	const uint64_t now = I_msTime();
	if (start == 0) start = last = now;
	worst = std::max(worst, int(now - last));
	last = now;
	frames++;
	if (now - start >= 1000)
	{
		CounterFps = int((frames * 1000 + (now - start) / 2) / (now - start));
		CounterWorst = worst;
		frames = worst = 0;
		start = now;
	}
}

static void DrawFrameCounter()
{
	char buf[16];
	FillRect(320 - 94, 2, 92, 14, UI_Black);
	snprintf(buf, sizeof(buf), "%d", std::min(CounterFps, 999));
	DrawText5x7(320 - 91, 4, buf, 2, UI_White);
	snprintf(buf, sizeof(buf), "%d", std::min(CounterWorst, 999));
	DrawText5x7(320 - 46, 4, buf, 2, 0xffe060);
}

//==========================================================================
//
// Status bar: with the largest view sizes (no status bar on top) it goes to the bottom screen,
// with the map; the top then draws no HUD (d_main.cpp).
//
//==========================================================================

bool N3DS_HudOnBottom()
{
	return gamestate == GS_LEVEL && !n3ds_hudtop && StatusBar != nullptr;
}

// Test 102: no screen sizes on the 3DS. The view fills the top screen and the status bar is on the
// bottom one (size 11), or the classic status bar on top (size 10). Kept so every tic: the size
// keys (- and =, also on the on-screen keyboard) would change it.
static void KeepScreenSize()
{
	const int want = n3ds_hudtop ? 10 : 11;
	if (screenblocks != want) screenblocks = want;
}

// p_setup.cpp (through am_map.cpp), at every level start.
void N3DS_LevelStart()
{
	// Test 99: the status bar moves to the bottom screen only with the largest view sizes, and
	// configurations from before had the default size (10, status bar on top). Once: 11.
	if (n3ds_cfgver < 1) n3ds_cfgver = 1;
	KeepScreenSize();
}

//==========================================================================
//
// On-screen keyboard, as in DSDA-Doom: each key reaches the game as a PC key press (names,
// cheats, the console). It opens when the game asks for text and with the map's keyboard button.
//
//==========================================================================

enum { KEY_W = 28, KEY_H = 30, KEY_PITCH_X = 31, KEY_PITCH_Y = 34, KEYS_X = 6, KEYS_Y = 50 };

struct VKey3DS
{
	int x, y, w;	// in keys
	uint8_t dik;	// 0: close
	char ch;		// the character, 0 for none
	int gui;		// GUI key code (menus), 0: the character's
	const char *label;
};

static TArray<VKey3DS> VKeys;
static int PressedKey = -1;	// being touched, drawn lit
static bool KbOpen, KbAuto;

static void SetUpKeys()
{
	static const char *const rows[] = { "1234567890", "QWERTYUIOP", "ASDFGHJKL-", "ZXCVBNM." };
	static const uint8_t diks[4][10] = {
		{ DIK_1, DIK_2, DIK_3, DIK_4, DIK_5, DIK_6, DIK_7, DIK_8, DIK_9, DIK_0 },
		{ DIK_Q, DIK_W, DIK_E, DIK_R, DIK_T, DIK_Y, DIK_U, DIK_I, DIK_O, DIK_P },
		{ DIK_A, DIK_S, DIK_D, DIK_F, DIK_G, DIK_H, DIK_J, DIK_K, DIK_L, DIK_MINUS },
		{ DIK_Z, DIK_X, DIK_C, DIK_V, DIK_B, DIK_N, DIK_M, DIK_PERIOD, 0, 0 },
	};
	static char labels[40][2];
	int n = 0;
	for (int row = 0; row < 4; row++)
	{
		for (int i = 0; rows[row][i] != '\0'; i++, n++)
		{
			labels[n][0] = rows[row][i];
			VKeys.Push({ i, row, 1, diks[row][i], rows[row][i], 0, labels[n] });
		}
	}
	VKeys.Push({ 8, 3, 2, DIK_BACK, 0, GK_BACKSPACE, "DEL" });
	VKeys.Push({ 0, 4, 3, 0, 0, 0, "CLOSE" });
	VKeys.Push({ 3, 4, 4, DIK_SPACE, ' ', 0, "SPACE" });
	VKeys.Push({ 7, 4, 3, DIK_RETURN, 0, GK_RETURN, "ENTER" });
}

static Rect3DS VKeyRect(const VKey3DS &k)
{
	Rect3DS r;
	r.x1 = KEYS_X + k.x * KEY_PITCH_X;
	r.y1 = KEYS_Y + k.y * KEY_PITCH_Y;
	r.x2 = r.x1 + k.w * KEY_PITCH_X - (KEY_PITCH_X - KEY_W);
	r.y2 = r.y1 + KEY_H;
	return r;
}

// A press and its release, the same events the SDL keyboard sends (i_input.cpp).
static void PostKey(const VKey3DS &k)
{
	event_t ev = {};
	if (!GUICapture)
	{
		ev.type = EV_KeyDown;
		ev.data1 = k.dik;
		ev.data2 = (uint8_t)tolower((uint8_t)k.ch);
		D_PostEvent(&ev);
		ev.type = EV_KeyUp;
		D_PostEvent(&ev);
		return;
	}
	ev.type = EV_GUI_Event;
	ev.subtype = EV_GUI_KeyDown;
	ev.data1 = k.gui ? k.gui : toupper((uint8_t)k.ch);
	D_PostEvent(&ev);
	if (k.ch != 0)
	{
		event_t ch = {};
		ch.type = EV_GUI_Event;
		ch.subtype = EV_GUI_Char;
		ch.data1 = (uint8_t)k.ch;	// as it is shown: capitals
		D_PostEvent(&ch);
	}
	ev.subtype = EV_GUI_KeyUp;
	D_PostEvent(&ev);
}

static void DrawKeyboard()
{
	if (VKeys.Size() == 0) SetUpKeys();
	FillRect(0, 0, 320, 240, UI_Black);
	DrawText5x7(10, 14, "KEYBOARD", 2, UI_Gray);
	for (unsigned i = 0; i < VKeys.Size(); i++)
	{
		const VKey3DS &k = VKeys[i];
		const Rect3DS r = VKeyRect(k);
		const int w = r.x2 - r.x1;
		const int len = (int)strlen(k.label);
		const int scale = len == 1 ? 2 : 1;
		const bool lit = (int)i == PressedKey;
		FillRect(r.x1, r.y1, w, KEY_H, lit ? UI_White : UI_Gray);
		FillRect(r.x1 + 1, r.y1 + 1, w - 2, KEY_H - 2, lit ? UI_Gray : UI_Dark);
		DrawText5x7(r.x1 + (w - len * 6 * scale + scale) / 2, r.y1 + (KEY_H - 7 * scale) / 2, k.label, scale, UI_White);
	}
}

static void UpdateKeyboard(int x, int y, bool touching, bool pressed)
{
	if (VKeys.Size() == 0) SetUpKeys();
	if (!touching)
	{
		PressedKey = -1;
		return;
	}
	if (!pressed) return;
	PressedKey = -1;
	for (unsigned i = 0; i < VKeys.Size(); i++)
	{
		if (!VKeyRect(VKeys[i]).Has(x, y)) continue;
		PressedKey = i;
		if (VKeys[i].dik == 0) KbOpen = KbAuto = false;
		else PostKey(VKeys[i]);
		break;
	}
}

// The game asks for text (save name, player name...): the keyboard opens by itself, and closes
// when it is done.
static void CheckTextEntry()
{
	static PClass *textEnter = PClass::FindClass("TextEnterMenu");
	static bool wasAsking;
	const bool asking = textEnter != nullptr && CurrentMenu != nullptr && CurrentMenu->IsKindOf(textEnter);
	if (asking == wasAsking) return;	// only on changes: CLOSE still closes it meanwhile
	wasAsking = asking;
	if (asking && !KbOpen) KbOpen = KbAuto = true;
	else if (!asking && KbOpen && KbAuto) KbOpen = KbAuto = false;
}

//==========================================================================
//
// Weapon buttons: one per slot (a slot with several weapons changes between them when touched
// again, like its number key) or one per weapon. The ones you have in white, the others dark,
// the one in your hands on gray (as in DSDA-Doom).
//
//==========================================================================

struct WeapButton3DS
{
	Rect3DS r;
	int slot;
	PClassActor *type;	// per weapon
	bool owned, current;
};
static TArray<WeapButton3DS> WeapButtons;

static void GatherWeapons()
{
	WeapButtons.Clear();
	player_t *p = &players[consoleplayer];
	if (p->mo == nullptr) return;
	const PClass *ready = p->ReadyWeapon != nullptr ? p->ReadyWeapon->GetClass() : nullptr;
	static const int order[] = { 1, 2, 3, 4, 5, 6, 7, 8, 9, 0 };
	for (int slot : order)
	{
		const int n = p->weapons.SlotSize(slot);
		WeapButton3DS slotButton = {};
		slotButton.slot = slot;
		for (int i = 0; i < n; i++)
		{
			PClassActor *type = p->weapons.GetWeapon(slot, i);
			if (type == nullptr) continue;
			const bool owned = p->mo->FindInventory(type) != nullptr;
			const bool current = type == ready;
			if (n3ds_weapmode == 1)
			{
				WeapButton3DS b = {};
				b.slot = slot;
				b.type = type;
				b.owned = owned;
				b.current = current;
				WeapButtons.Push(b);
			}
			slotButton.owned |= owned;
			slotButton.current |= current;
		}
		if (n3ds_weapmode != 1 && n > 0) WeapButtons.Push(slotButton);
	}
}

static void LayoutWeapons(int x, int y, int w, int h, bool column)
{
	const int n = WeapButtons.Size();
	for (int i = 0; i < n; i++)
	{
		Rect3DS &r = WeapButtons[i].r;
		if (column)
		{
			r.x1 = x; r.x2 = x + w;
			r.y1 = y + i * h / n; r.y2 = y + (i + 1) * h / n;
		}
		else
		{
			r.y1 = y; r.y2 = y + h;
			r.x1 = x + i * w / n; r.x2 = x + (i + 1) * w / n;
		}
	}
}

static void DrawWeapons()
{
	for (auto &b : WeapButtons)
	{
		// A gray frame with 2 pixels of space around it, as in DSDA-Doom.
		const int x = b.r.x1 + 2, y = b.r.y1 + 2, w = b.r.x2 - b.r.x1 - 4, h = b.r.y2 - b.r.y1 - 4;
		FillRect(x, y, w, h, UI_Gray);
		FillRect(x + 2, y + 2, w - 4, h - 4, b.current ? UI_Gray : UI_Black);

		FGameTexture *tex = nullptr;
		if (b.type != nullptr)
		{
			FTextureID icon = FSetTextureID(GetInventoryIcon(GetDefaultByType(b.type), 0));
			if (icon.isValid()) tex = TexMan.GetGameTexture(icon);
			if (tex != nullptr && (tex->GetDisplayWidth() <= 0 || tex->GetDisplayHeight() <= 0)) tex = nullptr;
		}
		if (tex == nullptr)
		{
			char digit[2] = { char('0' + b.slot), 0 };
			DrawText5x7(x + (w - 10) / 2, y + (h - 14) / 2, digit, 2,
				b.current ? UI_Black : b.owned ? UI_White : UI_Dark);
			continue;
		}
		const double bw = w - 6, bh = h - 6;
		const double sc = std::min(bw / tex->GetDisplayWidth(), bh / tex->GetDisplayHeight());
		const double tw = tex->GetDisplayWidth() * sc, th = tex->GetDisplayHeight() * sc;
		DrawTexture(twod, tex, x + (w - tw) / 2, y + (h - th) / 2,
			DTA_DestWidthF, tw, DTA_DestHeightF, th, DTA_LeftOffset, 0, DTA_TopOffset, 0,
			DTA_ColorOverlay, b.owned ? 0 : 0xc0000000, TAG_DONE);
	}
}

static void PressWeapon(const WeapButton3DS &b)
{
	FString cmd;
	if (b.type == nullptr) cmd.Format("slot %d", b.slot);
	else if (b.owned) cmd.Format("use %s", b.type->TypeName.GetChars());
	else return;
	AddCommandString(cmd.GetChars());
}

//==========================================================================
//
// The map's buttons, on its left as in DSDA-Doom: the keyboard at the top, zoom "+" above "-"
// at the bottom.
//
//==========================================================================

enum { BUTTON_SIZE = 24 };
static Rect3DS KbButton, ZoomPlus, ZoomMinus;
static bool KbButtonShown, ZoomShown, HudDrawn;

static void DrawButtonFrame(const Rect3DS &r)
{
	FillRect(r.x1, r.y1, BUTTON_SIZE, BUTTON_SIZE, UI_Gray);
	FillRect(r.x1 + 2, r.y1 + 2, BUTTON_SIZE - 4, BUTTON_SIZE - 4, UI_Black);
}

static Rect3DS ButtonAt(int x, int y)
{
	Rect3DS r;
	r.x1 = x; r.y1 = y; r.x2 = x + BUTTON_SIZE; r.y2 = y + BUTTON_SIZE;
	return r;
}

// A small keyboard: three rows of keys and the space bar.
static void DrawKeyboardButton(int x, int y)
{
	KbButton = ButtonAt(x, y);
	DrawButtonFrame(KbButton);
	for (int row = 0; row < 3; row++)
		for (int key = 0; key < 4 - (row == 2); key++)
			FillRect(x + 5 + row + key * 4, y + 5 + row * 4, 2, 2, UI_White);
	FillRect(x + 8, y + 17, 8, 2, UI_White);
	KbButtonShown = true;
}

static void DrawZoomButtons(int x, int bottom)
{
	const int center = BUTTON_SIZE / 2;
	ZoomMinus = ButtonAt(x, bottom - BUTTON_SIZE - 4);
	ZoomPlus = ButtonAt(x, ZoomMinus.y1 - BUTTON_SIZE - 4);
	DrawButtonFrame(ZoomPlus);
	FillRect(x + 5, ZoomPlus.y1 + center - 1, BUTTON_SIZE - 10, 2, UI_White);
	FillRect(x + center - 1, ZoomPlus.y1 + 5, 2, BUTTON_SIZE - 10, UI_White);
	DrawButtonFrame(ZoomMinus);
	FillRect(x + 5, ZoomMinus.y1 + center - 1, BUTTON_SIZE - 10, 2, UI_White);
	ZoomShown = true;
}

static bool NearButton(const Rect3DS &r, int x, int y)
{
	return x >= r.x1 - 4 && x < r.x2 + 4 && y >= r.y1 - 2 && y < r.y2 + 2;
}

//==========================================================================
//
// The screen
//
//==========================================================================

// Called every tic, also while the bottom screen is off: it opens the keyboard for text entry.
// Is anything on the bottom screen? Then a touch does not turn it off (i_input.cpp).
// Test 104 diagnostic: the status bar sometimes shows a stretched red and yellow shape over the
// armor (test 103 video). Every status bar quad is checked against its picture's size: one far
// bigger, or with texture coordinates out of range, is logged. Nothing logged while the shape
// shows means the 2D data is right and the GPU draws something else.
static void CheckHudQuads(unsigned firstVertex, int hudH)
{
	static int logged;
	if (logged >= 20 || hudH <= 0) return;
	const float scale = hudH / 32.f;	// the status bar is 32 high
	for (auto &cmd : twod->mData)
	{
		if (cmd.mVertIndex < (int)firstVertex || cmd.mTexture == nullptr || cmd.mType != F2DDrawer::DrawTypeTriangles || (cmd.mVertCount & 3) != 0)
			continue;
		const float tw = cmd.mTexture->GetDisplayWidth() * scale, th = cmd.mTexture->GetDisplayHeight() * scale;
		for (int q = 0; q < cmd.mVertCount; q += 4)
		{
			const auto *v = &twod->mVertices[cmd.mVertIndex + q];
			float x1 = v[0].x, x2 = v[0].x, y1 = v[0].y, y2 = v[0].y, u1 = v[0].u, u2 = v[0].u, v1 = v[0].v, v2 = v[0].v;
			for (int k = 1; k < 4; k++)
			{
				x1 = std::min(x1, v[k].x); x2 = std::max(x2, v[k].x);
				y1 = std::min(y1, v[k].y); y2 = std::max(y2, v[k].y);
				u1 = std::min(u1, v[k].u); u2 = std::max(u2, v[k].u);
				v1 = std::min(v1, v[k].v); v2 = std::max(v2, v[k].v);
			}
			// Test 105: a fill that repeats its texture (the border's flat: uv past 1) is no
			// fault; a stretched quad is one, or one whose uv start below 0. Each texture once.
			const bool tiled = u2 - u1 > 1.05f || v2 - v1 > 1.05f;
			const bool big = !tiled && (x2 - x1 > tw * 1.6f + 3 || y2 - y1 > th * 1.6f + 3);
			const bool uv = u1 < -0.05f || v1 < -0.05f;
			if (!big && !uv) continue;
			static TArray<FString> seen;
			const FString name = cmd.mTexture->GetName();
			bool again = false;
			for (auto &n : seen) if (n.Compare(name) == 0) again = true;
			if (again) continue;
			seen.Push(name);
			char buf[200];
			snprintf(buf, sizeof(buf), "[HUDQ] %s %.0fx%.0f at %.0f,%.0f-%.0f,%.0f uv %.2f-%.2f,%.2f-%.2f\n",
				cmd.mTexture->GetName().GetChars(), tw, th, x1, y1, x2, y2, u1, u2, v1, v2);
			N3DS_Log(buf);
			if (++logged >= 20) return;
		}
	}
}

bool AM_BottomContent3DS()
{
	KeepScreenSize();
	CheckTextEntry();
	return KbOpen || n3ds_bottomfps || (gamestate == GS_LEVEL && (n3ds_bottommap || N3DS_HudOnBottom() || n3ds_weapons));
}

// C3DFrameBuffer::DrawBottom3DS, with twod pointing at the bottom screen's 320x240 drawer.
void AM_DrawBottom3DS()
{
	KbButtonShown = ZoomShown = HudDrawn = false;
	WeapButtons.Clear();
	CheckTextEntry();
	if (KbOpen)
	{
		DrawKeyboard();
		if (n3ds_bottomfps) DrawFrameCounter();
		for (auto &cmd : twod->mData) cmd.mFlags &= ~F2DDrawer::DTF_Scissor;
		return;
	}

	FillRect(0, 0, 320, 240, UI_Black);

	int left = 0, top = 0, right = 320, bottom = 240;
	int hudH = 0, hudY = 0;
	if (gamestate == GS_LEVEL)
	{
		// Weapon buttons: a row at the very bottom (24 high, as in DSDA-Doom) or a column.
		if (n3ds_weapons && players[consoleplayer].mo != nullptr) GatherWeapons();
		const bool column = n3ds_weappos == 1 || n3ds_weappos == 2;
		if (WeapButtons.Size() > 0 && !column)
		{
			LayoutWeapons(0, bottom - 24, 320, 24, false);
			bottom -= 24;
		}

		// The status bar's place, above or below the map; it is drawn last.
		if (N3DS_HudOnBottom())
		{
			StatusBar->SetScale();
			hudH = clamp(twod->GetHeight() - StatusBar->GetTopOfStatusbar(), 0, 120);
			hudY = n3ds_hudpos == 0 ? top : bottom - hudH;
			if (n3ds_hudpos == 0) top += hudH;
			else bottom -= hudH;
		}

		if (WeapButtons.Size() > 0 && column)
		{
			if (n3ds_weappos == 1) { LayoutWeapons(0, top, 36, bottom - top, true); left += 36; }
			else { LayoutWeapons(284, top, 36, bottom - top, true); right -= 36; }
		}
		DrawWeapons();

		// As in DSDA-Doom, no map where there is no room for its three buttons.
		if (bottom - top >= 3 * BUTTON_SIZE + 16 && AM_DrawBottomMap3DS(left, top, right - left, bottom - top))
			DrawZoomButtons(left + 4, bottom);
	}
	DrawKeyboardButton(left + 4, top + 4);

	if (hudH > 0)
	{
		// The status bar draws itself at the bottom of the screen; its vertices move to its
		// place. viewactive is cleared meanwhile: the crosshair belongs on top.
		const unsigned first = twod->mVertices.Size();
		const bool va = viewactive;
		viewactive = false;
		StatusBar->CallDraw(HUD_StatusBar, r_viewpoint.TicFrac);
		viewactive = va;
		const float dy = float(hudY - (twod->GetHeight() - hudH));
		if (dy != 0)
			for (unsigned i = first; i < twod->mVertices.Size(); i++) twod->mVertices[i].y += dy;
		HudDrawn = true;
		CheckHudQuads(first, hudH);
	}
	if (n3ds_bottomfps) DrawFrameCounter();

	// Test 100: no clipping rectangles here. The 2D renderer turns them into screen coordinates
	// with the top screen's size (ScreenToWindowX/Y); in the 800px mode the status bar's
	// background (STBAR, which touches the screen's edge) was clipped away entirely.
	for (auto &cmd : twod->mData) cmd.mFlags &= ~F2DDrawer::DTF_Scissor;
}

// After the bottom screen, with twod back on the top one: the status bar's size for the top.
void AM_EndBottom3DS()
{
	if (HudDrawn && StatusBar != nullptr) StatusBar->SetScale();
}

// Touch turning (DSDA-Doom): only in the game itself, as a mouse would.
static bool TouchTurnAllowed()
{
	return n3ds_touchturn && gamestate == GS_LEVEL && menuactive == MENU_Off && !automapactive &&
		ConsoleState == c_up && !paused;
}

// A slide of one pixel turns as a mouse moving 1.6 * speed (speed 4: half a turn across the
// screen). Up and down look only with free look.
static void TouchTurn(int dx, int dy)
{
	const float k = 1.6f * n3ds_touchspeed;
	event_t ev = {};
	ev.type = EV_Mouse;
	ev.x = dx * k;
	ev.y = freelook ? -dy * k : 0.f;
	if (ev.x != 0 || ev.y != 0) D_PostEvent(&ev);
}

// The gyroscope (i_input.cpp, every frame): degrees a second around the console's vertical
// axis (turning) and its left-right axis (looking up and down, with free look). Speed 4 turns
// the view twice as far as the console. A small dead zone hides the sensor's drift.
bool N3DS_GyroWanted()
{
	return n3ds_gyro && gamestate == GS_LEVEL;
}

void N3DS_GyroTurn(float yawDps, float pitchDps, float dt)
{
	static float yawLeft, pitchLeft;
	if (GyroPaused || gamestate != GS_LEVEL || menuactive != MENU_Off || automapactive ||
		ConsoleState != c_up || paused)
	{
		yawLeft = pitchLeft = 0;
		return;
	}
	const float deadZone = 2.f;
	auto dead = [=](float v) { return fabsf(v) <= deadZone ? 0.f : v - copysignf(deadZone, v); };
	const float k = 0.5f * n3ds_gyrospeed * dt * (65536.f / 360.f);	// to 1/65536 turns
	yawLeft += dead(yawDps) * k * (n3ds_gyroinvx ? -1 : 1);
	pitchLeft += dead(pitchDps) * k * (n3ds_gyroinvy ? -1 : 1);
	const int yaw = int(yawLeft), pitch = int(pitchLeft);
	yawLeft -= yaw;
	pitchLeft -= pitch;
	if (yaw != 0) G_AddViewAngle(-yaw, true);	// turning the console left turns left
	if (pitch != 0 && freelook) G_AddViewPitch(pitch, true);
}

// Touches (i_input.cpp, every tic). True while the bottom screen's controls have it.
bool AM_Touch3DS(bool down, bool held, int x, int y)
{
	static int zoomDir;
	static bool mine, turning;
	static int lastX, lastY;
	static uint64_t next;
	if (KbOpen)
	{
		UpdateKeyboard(x, y, held, down);
		mine = held;
		return true;
	}
	if (!held)
	{
		zoomDir = 0;
		turning = false;
		const bool was = mine;
		mine = false;
		return was;
	}
	if (down)
	{
		mine = turning = false;
		zoomDir = 0;
		if (KbButtonShown && NearButton(KbButton, x, y))
		{
			KbOpen = true;
			KbAuto = false;
			mine = true;
		}
		else if (ZoomShown && (NearButton(ZoomPlus, x, y) || NearButton(ZoomMinus, x, y)))
		{
			zoomDir = NearButton(ZoomPlus, x, y) ? 1 : -1;
			next = 0;
			mine = true;
		}
		else
		{
			for (auto &b : WeapButtons)
			{
				if (b.r.Has(x, y))
				{
					PressWeapon(b);
					mine = true;
					break;
				}
			}
		}
		if (!mine && TouchTurnAllowed()) turning = mine = true;
		lastX = x;
		lastY = y;
	}
	else if (turning)
	{
		if (TouchTurnAllowed()) TouchTurn(x - lastX, y - lastY);
		lastX = x;
		lastY = y;
	}
	if (zoomDir != 0)
	{
		// A tap zooms by a quarter; holding the button zooms on (as in DSDA-Doom).
		const uint64_t now = I_msTime();
		if (now >= next)
		{
			const float z = n3ds_bottomzoom * (next == 0 ? (zoomDir > 0 ? 1.25f : 0.8f) : (zoomDir > 0 ? 1.04f : 1 / 1.04f));
			n3ds_bottomzoom = clamp(z, 0.03f, 1.6f);
			next = now + (next == 0 ? 300 : 30);
		}
	}
	return mine;
}
