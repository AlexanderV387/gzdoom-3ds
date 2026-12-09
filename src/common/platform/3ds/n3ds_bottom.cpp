/*
** n3ds_bottom.cpp
** The Nintendo 3DS bottom screen: status bar, map, weapon buttons and the on-screen keyboard
** (n3ds-ports/docs/controles-fps.md). Drawn by C3DFrameBuffer::DrawBottom3DS into a 320x240
** 2D drawer of its own (twod points to it meanwhile); touches come from i_input.cpp.
*/

#include <algorithm>
#include <ctype.h>
#include <stdio.h>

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
extern bool GUICapture;
bool AM_DrawBottomMap3DS(int x, int y, int w, int h);	// am_map.cpp

CVAR(Bool, n3ds_hudtop, false, CVAR_ARCHIVE | CVAR_GLOBALCONFIG)	// classic: the status bar stays on top
CVAR(Int, n3ds_hudpos, 0, CVAR_ARCHIVE | CVAR_GLOBALCONFIG)	// on the bottom screen: 0 above the map, 1 below
CVAR(Bool, n3ds_weapons, false, CVAR_ARCHIVE | CVAR_GLOBALCONFIG)	// weapon buttons
CVAR(Int, n3ds_weappos, 0, CVAR_ARCHIVE | CVAR_GLOBALCONFIG)	// 0 row at the bottom, 1 column left, 2 column right
CVAR(Int, n3ds_weapmode, 0, CVAR_ARCHIVE | CVAR_GLOBALCONFIG)	// 0 one button per slot, 1 one per weapon
CVAR(Int, n3ds_cfgver, 0, CVAR_ARCHIVE | CVAR_GLOBALCONFIG)	// one-time changes to older configurations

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

static void Box(const Rect3DS &r, uint32_t border, uint32_t fill)
{
	ClearRect(twod, r.x1, r.y1, r.x2, r.y2, -1, border);
	ClearRect(twod, r.x1 + 1, r.y1 + 1, r.x2 - 1, r.y2 - 1, -1, fill);
}

// A label centered in a rectangle, made smaller if it does not fit.
static void Label(const Rect3DS &r, const char *text, int color = CR_UNTRANSLATED)
{
	FFont *font = NewConsoleFont;
	if (font == nullptr) return;
	const double w = font->StringWidth(text), h = font->GetHeight();
	double sc = 1.0;
	if (w > r.x2 - r.x1 - 4) sc = (r.x2 - r.x1 - 4) / w;
	if (h * sc > r.y2 - r.y1 - 2) sc = (r.y2 - r.y1 - 2) / h;
	DrawText(twod, font, color, (r.x1 + r.x2 - w * sc) / 2, (r.y1 + r.y2 - h * sc) / 2, text,
		DTA_ScaleX, sc, DTA_ScaleY, sc, TAG_DONE);
}

//==========================================================================
//
// Status bar: with the largest view sizes (no status bar on top) it goes to the bottom screen,
// with the map; the top then draws no HUD (d_main.cpp).
//
//==========================================================================

bool N3DS_HudOnBottom()
{
	return gamestate == GS_LEVEL && screenblocks > 10 && !n3ds_hudtop && StatusBar != nullptr;
}

// p_setup.cpp (through am_map.cpp), at every level start.
void N3DS_LevelStart()
{
	// Test 99: the status bar moves to the bottom screen only with the largest view sizes, and
	// configurations from before had the default size (10, status bar on top). Once: 11.
	if (n3ds_cfgver < 1)
	{
		if (screenblocks == 10) screenblocks = 11;
		n3ds_cfgver = 1;
	}
}

//==========================================================================
//
// On-screen keyboard: keys arrive like a PC keyboard's, so cheats and debug keys work.
// HOLD keeps the keys you touch pressed (for combinations); CLOSE hides it.
//
//==========================================================================

enum { K_Normal, K_Shift, K_Ctrl, K_Alt, K_Hold, K_Close };

struct Key3DS
{
	const char *label;
	uint8_t dik;
	char ch, shch;	// the character, without and with shift
	int gui;		// GUI key code (menus), 0: the character's
	int halves;		// width in half keys (28 per row)
	int kind;
};

static const Key3DS Row0[] = {
	{ "Esc", DIK_ESCAPE, 0, 0, GK_ESCAPE, 4, K_Normal },
	{ "F1", DIK_F1, 0, 0, GK_F1, 2, K_Normal }, { "F2", DIK_F2, 0, 0, GK_F2, 2, K_Normal },
	{ "F3", DIK_F3, 0, 0, GK_F3, 2, K_Normal }, { "F4", DIK_F4, 0, 0, GK_F4, 2, K_Normal },
	{ "F5", DIK_F5, 0, 0, GK_F5, 2, K_Normal }, { "F6", DIK_F6, 0, 0, GK_F6, 2, K_Normal },
	{ "F7", DIK_F7, 0, 0, GK_F7, 2, K_Normal }, { "F8", DIK_F8, 0, 0, GK_F8, 2, K_Normal },
	{ "F9", DIK_F9, 0, 0, GK_F9, 2, K_Normal }, { "F10", DIK_F10, 0, 0, GK_F10, 2, K_Normal },
	{ "F11", DIK_F11, 0, 0, GK_F11, 2, K_Normal }, { "F12", DIK_F12, 0, 0, GK_F12, 2, K_Normal },
};
static const Key3DS Row1[] = {
	{ "`", DIK_GRAVE, '`', '~', 0, 2, K_Normal },
	{ "1", DIK_1, '1', '!', 0, 2, K_Normal }, { "2", DIK_2, '2', '@', 0, 2, K_Normal },
	{ "3", DIK_3, '3', '#', 0, 2, K_Normal }, { "4", DIK_4, '4', '$', 0, 2, K_Normal },
	{ "5", DIK_5, '5', '%', 0, 2, K_Normal }, { "6", DIK_6, '6', '^', 0, 2, K_Normal },
	{ "7", DIK_7, '7', '&', 0, 2, K_Normal }, { "8", DIK_8, '8', '*', 0, 2, K_Normal },
	{ "9", DIK_9, '9', '(', 0, 2, K_Normal }, { "0", DIK_0, '0', ')', 0, 2, K_Normal },
	{ "-", DIK_MINUS, '-', '_', 0, 2, K_Normal }, { "=", DIK_EQUALS, '=', '+', 0, 2, K_Normal },
	{ "<-", DIK_BACK, 0, 0, GK_BACKSPACE, 2, K_Normal },
};
static const Key3DS Row2[] = {
	{ "Tab", DIK_TAB, 0, 0, GK_TAB, 2, K_Normal },
	{ "Q", DIK_Q, 'q', 'Q', 0, 2, K_Normal }, { "W", DIK_W, 'w', 'W', 0, 2, K_Normal },
	{ "E", DIK_E, 'e', 'E', 0, 2, K_Normal }, { "R", DIK_R, 'r', 'R', 0, 2, K_Normal },
	{ "T", DIK_T, 't', 'T', 0, 2, K_Normal }, { "Y", DIK_Y, 'y', 'Y', 0, 2, K_Normal },
	{ "U", DIK_U, 'u', 'U', 0, 2, K_Normal }, { "I", DIK_I, 'i', 'I', 0, 2, K_Normal },
	{ "O", DIK_O, 'o', 'O', 0, 2, K_Normal }, { "P", DIK_P, 'p', 'P', 0, 2, K_Normal },
	{ "[", DIK_LBRACKET, '[', '{', 0, 2, K_Normal }, { "]", DIK_RBRACKET, ']', '}', 0, 2, K_Normal },
	{ "\\", DIK_BACKSLASH, '\\', '|', 0, 2, K_Normal },
};
static const Key3DS Row3[] = {
	{ "Ctrl", DIK_LCONTROL, 0, 0, 0, 3, K_Ctrl },
	{ "A", DIK_A, 'a', 'A', 0, 2, K_Normal }, { "S", DIK_S, 's', 'S', 0, 2, K_Normal },
	{ "D", DIK_D, 'd', 'D', 0, 2, K_Normal }, { "F", DIK_F, 'f', 'F', 0, 2, K_Normal },
	{ "G", DIK_G, 'g', 'G', 0, 2, K_Normal }, { "H", DIK_H, 'h', 'H', 0, 2, K_Normal },
	{ "J", DIK_J, 'j', 'J', 0, 2, K_Normal }, { "K", DIK_K, 'k', 'K', 0, 2, K_Normal },
	{ "L", DIK_L, 'l', 'L', 0, 2, K_Normal },
	{ ";", DIK_SEMICOLON, ';', ':', 0, 2, K_Normal }, { "'", DIK_APOSTROPHE, '\'', '"', 0, 2, K_Normal },
	{ "Enter", DIK_RETURN, 0, 0, GK_RETURN, 3, K_Normal },
};
static const Key3DS Row4[] = {
	{ "Shift", DIK_LSHIFT, 0, 0, 0, 4, K_Shift },
	{ "Z", DIK_Z, 'z', 'Z', 0, 2, K_Normal }, { "X", DIK_X, 'x', 'X', 0, 2, K_Normal },
	{ "C", DIK_C, 'c', 'C', 0, 2, K_Normal }, { "V", DIK_V, 'v', 'V', 0, 2, K_Normal },
	{ "B", DIK_B, 'b', 'B', 0, 2, K_Normal }, { "N", DIK_N, 'n', 'N', 0, 2, K_Normal },
	{ "M", DIK_M, 'm', 'M', 0, 2, K_Normal },
	{ ",", DIK_COMMA, ',', '<', 0, 2, K_Normal }, { ".", DIK_PERIOD, '.', '>', 0, 2, K_Normal },
	{ "/", DIK_SLASH, '/', '?', 0, 2, K_Normal },
	{ "Shift", DIK_LSHIFT, 0, 0, 0, 4, K_Shift },
};
static const Key3DS Row5[] = {
	{ "HOLD", 0, 0, 0, 0, 4, K_Hold },
	{ "Alt", DIK_LMENU, 0, 0, 0, 3, K_Alt },
	{ "Space", DIK_SPACE, ' ', ' ', 0, 9, K_Normal },
	{ "<", DIK_LEFT, 0, 0, GK_LEFT, 2, K_Normal }, { "^", DIK_UP, 0, 0, GK_UP, 2, K_Normal },
	{ "v", DIK_DOWN, 0, 0, GK_DOWN, 2, K_Normal }, { ">", DIK_RIGHT, 0, 0, GK_RIGHT, 2, K_Normal },
	{ "CLOSE", 0, 0, 0, 0, 4, K_Close },
};

struct KeyRow3DS { const Key3DS *keys; int count; };
static const KeyRow3DS KeyRows[] = {
	{ Row0, countof(Row0) }, { Row1, countof(Row1) }, { Row2, countof(Row2) },
	{ Row3, countof(Row3) }, { Row4, countof(Row4) }, { Row5, countof(Row5) },
};
static const int NumKeyRows = countof(KeyRows);

static Rect3DS KeyRect(int row, int index)
{
	int halves = 0;
	for (int i = 0; i < index; i++) halves += KeyRows[row].keys[i].halves;
	Rect3DS r;
	r.x1 = halves * 320 / 28;
	r.x2 = (halves + KeyRows[row].keys[index].halves) * 320 / 28;
	r.y1 = row * 40;
	r.y2 = r.y1 + 40;
	return r;
}

static bool KbOpen, KbAuto, KbHold;
static bool KbShift, KbCtrl, KbAlt;
static const Key3DS *KbTouched;	// the key under the finger (without HOLD)
static TArray<const Key3DS *> KbHeld;	// keys kept pressed by HOLD

static int Mods()
{
	return (KbShift ? GKM_SHIFT : 0) | (KbCtrl ? GKM_CTRL : 0) | (KbAlt ? GKM_ALT : 0);
}

// The same events the SDL keyboard sends (i_input.cpp).
static void PostKey(const Key3DS *k, bool down)
{
	event_t ev = {};
	if (!GUICapture)
	{
		if (k->dik == 0) return;
		ev.type = down ? EV_KeyDown : EV_KeyUp;
		ev.data1 = k->dik;
		ev.data2 = (uint8_t)k->ch;
		ev.data3 = Mods();
		D_PostEvent(&ev);
		return;
	}
	ev.type = EV_GUI_Event;
	ev.subtype = down ? EV_GUI_KeyDown : EV_GUI_KeyUp;
	ev.data1 = k->gui ? k->gui : toupper((uint8_t)k->ch);
	ev.data3 = Mods();
	if (ev.data1 != 0) D_PostEvent(&ev);
	if (down && k->ch != 0)
	{
		event_t ch = {};
		ch.type = EV_GUI_Event;
		ch.subtype = EV_GUI_Char;
		ch.data1 = (uint8_t)(KbShift ? k->shch : k->ch);
		ch.data2 = KbAlt;
		D_PostEvent(&ch);
	}
}

static const Key3DS ShiftKey = { "Shift", DIK_LSHIFT, 0, 0, 0, 0, K_Shift };
static const Key3DS CtrlKey = { "Ctrl", DIK_LCONTROL, 0, 0, 0, 0, K_Ctrl };
static const Key3DS AltKey = { "Alt", DIK_LMENU, 0, 0, 0, 0, K_Alt };

static void SetModifier(bool &flag, const Key3DS &key, bool on)
{
	if (flag == on) return;
	if (on) { flag = true; PostKey(&key, true); }
	else { PostKey(&key, false); flag = false; }
}

static void ReleaseModifiers()
{
	SetModifier(KbShift, ShiftKey, false);
	SetModifier(KbCtrl, CtrlKey, false);
	SetModifier(KbAlt, AltKey, false);
}

static void ReleaseAllKeys()
{
	if (KbTouched) { PostKey(KbTouched, false); KbTouched = nullptr; }
	for (auto k : KbHeld) PostKey(k, false);
	KbHeld.Clear();
	ReleaseModifiers();
}

static void OpenKeyboard(bool automatic)
{
	KbOpen = true;
	KbAuto = automatic;
}

static void CloseKeyboard()
{
	ReleaseAllKeys();
	KbOpen = KbAuto = KbHold = false;
}

static void KeyboardDown(int x, int y)
{
	const int row = y / 40;
	if (row < 0 || row >= NumKeyRows) return;
	const Key3DS *k = nullptr;
	for (int i = 0; i < KeyRows[row].count; i++)
	{
		if (KeyRect(row, i).Has(x, y)) { k = &KeyRows[row].keys[i]; break; }
	}
	if (k == nullptr) return;

	switch (k->kind)
	{
	case K_Close: CloseKeyboard(); return;
	case K_Hold:
		KbHold = !KbHold;
		if (!KbHold) ReleaseAllKeys();
		return;
	case K_Shift: SetModifier(KbShift, ShiftKey, !KbShift); return;
	case K_Ctrl: SetModifier(KbCtrl, CtrlKey, !KbCtrl); return;
	case K_Alt: SetModifier(KbAlt, AltKey, !KbAlt); return;
	default: break;
	}

	if (KbHold)
	{
		for (unsigned i = 0; i < KbHeld.Size(); i++)
		{
			if (KbHeld[i] == k)
			{
				PostKey(k, false);
				KbHeld.Delete(i);
				return;
			}
		}
		PostKey(k, true);
		KbHeld.Push(k);
		return;
	}
	PostKey(k, true);
	KbTouched = k;
}

static void KeyboardUp()
{
	if (KbTouched == nullptr) return;
	PostKey(KbTouched, false);
	KbTouched = nullptr;
	ReleaseModifiers();	// without HOLD a modifier lasts for one key
}

static bool KeyDown(const Key3DS *k)
{
	switch (k->kind)
	{
	case K_Shift: return KbShift;
	case K_Ctrl: return KbCtrl;
	case K_Alt: return KbAlt;
	case K_Hold: return KbHold;
	default: break;
	}
	if (k == KbTouched) return true;
	for (auto h : KbHeld) if (h == k) return true;
	return false;
}

static void DrawKeyboard()
{
	ClearRect(twod, 0, 0, 320, 240, -1, 0x000000);
	for (int row = 0; row < NumKeyRows; row++)
	{
		for (int i = 0; i < KeyRows[row].count; i++)
		{
			const Key3DS *k = &KeyRows[row].keys[i];
			Rect3DS r = KeyRect(row, i);
			r.x1 += 1; r.y1 += 1; r.x2 -= 1; r.y2 -= 1;
			const uint32_t fill = KeyDown(k) ? (k->kind == K_Hold ? 0x8a6a10 : 0x707070) : 0x262626;
			Box(r, 0x5a5a5a, fill);
			const char *label = k->label;
			char buf[2] = {};
			if (KbShift && k->shch != 0 && k->ch != ' ')
			{
				buf[0] = k->shch;
				label = buf;
			}
			Label(r, label);
		}
	}
}

// The game asks for text (save name, player name...): the keyboard opens by itself.
static void CheckTextEntry()
{
	static PClass *textEnter = PClass::FindClass("TextEnterMenu");
	const bool asking = textEnter != nullptr && CurrentMenu != nullptr && CurrentMenu->IsKindOf(textEnter);
	if (asking && !KbOpen) OpenKeyboard(true);
	else if (!asking && KbOpen && KbAuto) CloseKeyboard();
}

//==========================================================================
//
// Weapon buttons: one per slot (a slot with several weapons changes between them when touched
// again, like its number key) or one per weapon. The ones you have in white, the others dark
// gray, the one in your hands on gray.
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
		Box(b.r, 0x505050, b.current ? 0x606060 : 0x141414);
		if (b.type == nullptr)
		{
			char num[4];
			snprintf(num, sizeof(num), "%d", b.slot);
			Label(b.r, num, b.owned ? CR_WHITE : CR_DARKGRAY);
			continue;
		}
		AActor *def = GetDefaultByType(b.type);
		FTextureID icon = FSetTextureID(GetInventoryIcon(def, 0));
		FGameTexture *tex = icon.isValid() ? TexMan.GetGameTexture(icon) : nullptr;
		if (tex == nullptr || tex->GetDisplayWidth() <= 0 || tex->GetDisplayHeight() <= 0)
		{
			char num[4];
			snprintf(num, sizeof(num), "%d", b.slot);
			Label(b.r, num, b.owned ? CR_WHITE : CR_DARKGRAY);
			continue;
		}
		const double bw = b.r.x2 - b.r.x1 - 4, bh = b.r.y2 - b.r.y1 - 4;
		const double sc = std::min(bw / tex->GetDisplayWidth(), bh / tex->GetDisplayHeight());
		const double tw = tex->GetDisplayWidth() * sc, th = tex->GetDisplayHeight() * sc;
		DrawTexture(twod, tex, (b.r.x1 + b.r.x2 - tw) / 2, (b.r.y1 + b.r.y2 - th) / 2,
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
// The screen
//
//==========================================================================

static Rect3DS ZoomMinus, ZoomPlus, KbTab;
static bool ZoomShown, TabShown, HudDrawn;

static void DrawZoomButtons(int right, int bottom)
{
	ZoomMinus = { right - 56, bottom - 28, right - 32, bottom - 4 };
	ZoomPlus = { right - 28, bottom - 28, right - 4, bottom - 4 };
	for (const Rect3DS *r : { &ZoomMinus, &ZoomPlus })
	{
		Box(*r, 0x707070, 0x202020);
		ClearRect(twod, r->x1 + 6, r->y1 + 11, r->x2 - 6, r->y1 + 13, -1, 0xffffff);
	}
	ClearRect(twod, ZoomPlus.x1 + 11, ZoomPlus.y1 + 6, ZoomPlus.x1 + 13, ZoomPlus.y2 - 6, -1, 0xffffff);
	ZoomShown = true;
}

// Is anything on the bottom screen? Then a touch does not turn it off (i_input.cpp).
// Called every tic, also while the bottom screen is off: it opens the keyboard for text entry.
bool AM_BottomContent3DS()
{
	CheckTextEntry();
	return KbOpen || (gamestate == GS_LEVEL && (n3ds_bottommap || N3DS_HudOnBottom() || n3ds_weapons));
}

// C3DFrameBuffer::DrawBottom3DS, with twod pointing at the bottom screen's 320x240 drawer.
void AM_DrawBottom3DS()
{
	ZoomShown = TabShown = HudDrawn = false;
	WeapButtons.Clear();
	CheckTextEntry();
	if (KbOpen)
	{
		DrawKeyboard();
		return;
	}

	int left = 0, top = 0, right = 320, bottom = 240;
	if (gamestate == GS_LEVEL)
	{
		// Weapon buttons: a row at the very bottom, or a column beside the map.
		const bool weapons = n3ds_weapons && players[consoleplayer].mo != nullptr;
		if (weapons) GatherWeapons();
		const bool column = n3ds_weappos == 1 || n3ds_weappos == 2;
		if (WeapButtons.Size() > 0 && !column)
		{
			LayoutWeapons(0, bottom - 26, 320, 26, false);
			bottom -= 26;
		}

		// Status bar above or below the map. It draws itself at the bottom of the screen and
		// its vertices are moved to its place; viewactive is cleared meanwhile, the crosshair
		// belongs on top.
		if (N3DS_HudOnBottom())
		{
			StatusBar->SetScale();
			const int hudH = clamp(twod->GetHeight() - StatusBar->GetTopOfStatusbar(), 0, 120);
			const int hudY = n3ds_hudpos == 0 ? top : bottom - hudH;
			if (n3ds_hudpos == 0) top += hudH;
			else bottom -= hudH;

			const unsigned first = twod->mVertices.Size();
			const bool va = viewactive;
			viewactive = false;
			StatusBar->CallDraw(HUD_StatusBar, r_viewpoint.TicFrac);
			viewactive = va;
			const float dy = float(hudY - (twod->GetHeight() - hudH));
			if (dy != 0)
				for (unsigned i = first; i < twod->mVertices.Size(); i++) twod->mVertices[i].y += dy;
			HudDrawn = true;
		}

		if (WeapButtons.Size() > 0 && column)
		{
			if (n3ds_weappos == 1) { LayoutWeapons(0, top, 34, bottom - top, true); left += 34; }
			else { LayoutWeapons(286, top, 34, bottom - top, true); right -= 34; }
		}
		DrawWeapons();

		if (AM_DrawBottomMap3DS(left, top, right - left, bottom - top))
			DrawZoomButtons(right, bottom);
	}

	// The keyboard's tab, in the top left corner of what is left for the map.
	KbTab = { left, top, left + 34, top + 18 };
	Box(KbTab, 0x707070, 0x202020);
	Label(KbTab, "ABC");
	TabShown = true;
}

// After the bottom screen, with twod back on the top one: the status bar's size for the top.
void AM_EndBottom3DS()
{
	if (HudDrawn && StatusBar != nullptr) StatusBar->SetScale();
}

// Touches (i_input.cpp, every tic). True while the bottom screen's controls have it.
bool AM_Touch3DS(bool down, bool held, int x, int y)
{
	static int zoomDir;
	static bool mine;
	static uint64_t next;
	if (!held)
	{
		if (KbOpen) KeyboardUp();
		zoomDir = 0;
		const bool was = mine;
		mine = false;
		return was;
	}
	if (down)
	{
		mine = false;
		zoomDir = 0;
		if (KbOpen)
		{
			KeyboardDown(x, y);
			mine = true;
		}
		else if (TabShown && KbTab.Has(x, y))
		{
			OpenKeyboard(false);
			mine = true;
		}
		else if (ZoomShown && (ZoomMinus.Has(x, y) || ZoomPlus.Has(x, y)))
		{
			zoomDir = ZoomPlus.Has(x, y) ? 1 : -1;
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
	}
	if (zoomDir != 0)
	{
		// One touch zooms a quarter; holding it keeps zooming.
		const uint64_t now = I_msTime();
		if (now >= next)
		{
			const float z = n3ds_bottomzoom * (zoomDir > 0 ? 1.25f : 0.8f);
			n3ds_bottomzoom = clamp(z, 0.03f, 1.6f);
			next = now + (next == 0 ? 400 : 150);
		}
	}
	return mine;
}
