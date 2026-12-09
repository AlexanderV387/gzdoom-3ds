/*
** c3d_framebuffer.cpp
** The citro3d backend's frame buffer: the top screen as a citro3d render
** target, the shader program, and the engine's hardware resources.
**
** 2026 AlexanderV387 (Nintendo 3DS port). GPL v3 (see LICENSE).
*/

#include <stdio.h>
#include <string.h>

#include "c3d_backend.h"
#include "c3d_internal.h"
#include "c3d_diag.h"
#include "c3d_main_shbin.h"
#include "c3d_simpletri_shbin.h"
#include "platform_3ds.h"
#include "d_main.h"

#include "flatvertices.h"
#include "hw_skydome.h"
#include "hw_viewpointbuffer.h"
#include "hw_lightbuffer.h"
#include "hw_bonebuffer.h"
#include "hw_material.h"
#include "hw_cvars.h"
#include "hwrenderer/data/hw_vrmodes.h"
#include "v_draw.h"
#include "printf.h"
#include "engineerrors.h"
#include "platform_3ds.h"
#include "c_cvars.h"
#include <c3d/renderqueue.h>

#ifndef GX_BUFFER_DIM
#define GX_BUFFER_DIM(row, col) (((row) << 4) | (col))
#endif

EXTERN_CVAR(Bool, vid_vsync)
CVAR(Int, c3d_wipeorient, 5, CVAR_ARCHIVE|CVAR_GLOBALCONFIG)	// 5 = correct (test 86); 9 = cycle all (diagnostic)
// Test 86: with c3d_wipeorient 9 the wipe shows the start screen with each orientation in turn
// (wipe.cpp); this holds the one the current draw uses (-1: none).
int g_wipeDiagOrient3DS = -1;

// Split the frame's command list after the main 3D view, so the GPU starts drawing the
// scene while the CPU builds the HUD and the next tic. Without it the GPU only gets the
// whole frame at C3D_FrameEnd and the next frame waits for it (gu ~4-5 ms a frame).
CVAR(Bool, c3d_framesplit, true, CVAR_ARCHIVE|CVAR_GLOBALCONFIG)
void C3DSplitFrameAfterScene()
{
	if (!c3d_framesplit) return;
	// The GPU reads vertices, indices and textures from linear memory: write back the CPU
	// cache first, as C3D_FrameEnd does for the whole frame.
	extern u32 __ctru_linear_heap;
	extern u32 __ctru_linear_heap_size;
	GSPGPU_FlushDataCache((void *)__ctru_linear_heap, __ctru_linear_heap_size);
	C3D_FrameSplit(0);	// no-op outside a frame
}

void Draw2D(F2DDrawer *drawer, FRenderState &state);

namespace C3DRenderer
{

ShaderUniforms Uniforms;

static C3DFrameBuffer *TheFrameBuffer;
static C3DRenderState *TheRenderState;
static DVLB_s *ShaderDVLB;
static shaderProgram_s ShaderProgram;

// Test 26: minimal shader from 3ds-examples/graphics/gpu/simple_tri.
static DVLB_s *g_SimpletriDVLB;
static shaderProgram_s g_SimpletriProgram;
static int g_SimpletriUniform_projection;
static C3D_Mtx g_SimpletriProjection;
static float *g_SimpletriVertices;

C3DFrameBuffer *Get()
{
	return TheFrameBuffer;
}

static TArray<void *> PendingLinear;
static TArray<C3D_Tex> PendingTextures;

void DeferLinearFree(void *ptr)
{
	if (TheFrameBuffer == nullptr) linearFree(ptr);
	else PendingLinear.Push(ptr);
}

void DeferTexDelete(const C3D_Tex &tex)
{
	if (TheFrameBuffer == nullptr) { C3D_Tex t = tex; C3D_TexDelete(&t); }
	else PendingTextures.Push(tex);
}

void RunDeferredFrees()
{
	for (void *p : PendingLinear) linearFree(p);
	PendingLinear.Clear();
	for (auto &t : PendingTextures) C3D_TexDelete(&t);
	PendingTextures.Clear();
}

// The top screen: 400x240, stored turned 90 degrees as 240x400.
#define DISPLAY_TRANSFER_FLAGS \
	(GX_TRANSFER_FLIP_VERT(0) | GX_TRANSFER_OUT_TILED(0) | GX_TRANSFER_RAW_COPY(0) | \
	GX_TRANSFER_IN_FORMAT(GX_TRANSFER_FMT_RGBA8) | GX_TRANSFER_OUT_FORMAT(GX_TRANSFER_FMT_RGB8) | \
	GX_TRANSFER_SCALING(GX_TRANSFER_SCALE_NO))

// Test 92: OPTIONS -> 3DS -> 800px mode (test 95: switched between two frames, no restart). The top screen in its wide mode,
// 800x240 with pixels half as wide as tall. The engine is told the screen is 800x480 (square
// pixels, the same 5:3 shape) and the viewport and scissor halve its heights on the way to the
// 240x800 frame buffer (c3d_renderstate.cpp). Not on the original 2DS, nor with stereo 3D.
} // namespace C3DRenderer (the wide mode's settings are global: c3d_backend.h declares them)
CVAR(Bool, c3d_wide, false, CVAR_ARCHIVE | CVAR_GLOBALCONFIG)
bool g_c3dWide3DS = false;
int g_c3dFbRows3DS = 400;	// the frame buffer's long side: 400, or 800 in the wide mode
bool g_c3dBottom3DS = false;	// test 95: true while the bottom screen is drawn (320x240, never wide)

// Test 102: stereo 3D with the slider. The scene is drawn once per eye (VRMode, hw_vrmodes.cpp),
// the right eye into a target of its own; the 2D (HUD, menus) is the same in both. Not in the
// 800px mode (the screen cannot do both). Each eye costs a whole scene: about half the speed.
// Test 103: off by default; it and the 800px mode turn each other off in the menu (Exclusive3DS).
CVAR(Bool, c3d_stereo, false, CVAR_ARCHIVE | CVAR_GLOBALCONFIG)
float g_c3dStereo3DS = 0;
void AM_DrawBottom3DS();	// am_map.cpp: the bottom screen's map and status bar
void AM_EndBottom3DS();
void N3DS_FrameTick3DS();	// n3ds_bottom.cpp: the bottom screen's frame counter
extern bool g_n3dsBottomOff;	// i_input.cpp: the bottom screen's backlight is off

// Test 101: no tearing. citro3d asks for the new picture as soon as the GPU is done
// (gfxScreenSwapBuffers), and the screen takes it at its next vblank; until then the other
// buffer is still on the screen. Copying a newer frame into it before that vblank (frames under
// 16.7 ms, vsync off) shows half of each picture: the occasional flicker of the bottom screen's
// status bar and of the top HUD. These are the vblank counts when the last swaps were asked for.
CVAR(Bool, c3d_tearfree, true, CVAR_ARCHIVE | CVAR_GLOBALCONFIG)
static u32 TopSwapMark3DS, BottomSwapMark3DS;
namespace C3DRenderer
{

static bool StartWide3DS()
{
	g_c3dWide3DS = c3d_wide;
	g_c3dFbRows3DS = g_c3dWide3DS ? 800 : 400;
	return g_c3dWide3DS;
}

// Test 95: the menu switch takes effect between two frames. The old target is deleted (that
// waits for the GPU), the screen mode changes and a target of the new size takes its place;
// DFrameBuffer::Update then sees the new client size and resizes the engine (2D, UI scale).
// Test 95: the bottom screen, drawn at the end of every other frame (30 per second are enough
// there) into the same citro3d frame. The map is drawn by a 2D drawer of its own (twod points to
// it meanwhile) and the render state is told it is on the 320x240 screen (g_c3dBottom3DS).
void C3DFrameBuffer::DrawBottom3DS()
{
	static bool drewLast;
	N3DS_FrameTick3DS();
	if (!mBottom || g_n3dsBottomOff) return;
	// At most every other frame (30 a second are enough there), and never before the screen took
	// the last picture (test 101): the previous frame's GPU work, and with it its swap, is done.
	if (drewLast)
	{
		drewLast = false;
		BottomSwapMark3DS = C3D_FrameCounter(1);
		return;
	}
	if (c3d_tearfree && C3D_FrameCounter(1) == BottomSwapMark3DS) return;
	drewLast = true;
	static F2DDrawer bottom2d;
	F2DDrawer *top2d = twod;
	twod = &bottom2d;
	bottom2d.Begin(320, 240);
	AM_DrawBottom3DS();
	bottom2d.End();
	twod = top2d;
	AM_EndBottom3DS();
	static bool logged;
	if (!logged && bottom2d.mData.Size() > 0)
	{
		// Test 96 diagnostic: the first bottom map that has anything in it.
		logged = true;
		char buf[128];
		snprintf(buf, sizeof(buf), "[BOTTOM] first map: %u commands, %u vertices\n", bottom2d.mData.Size(), bottom2d.mVertices.Size());
		N3DS_Log(buf);
	}

	const bool wide = g_c3dWide3DS;
	const int rows = g_c3dFbRows3DS;
	g_c3dBottom3DS = true;
	g_c3dWide3DS = false;
	g_c3dFbRows3DS = 320;
	C3D_RenderTargetClear(mBottom, C3D_CLEAR_ALL, 0x000000ff, 0);
	C3D_FrameDrawOn(mBottom);
	TheRenderState->ResetDeviceState();
	::Draw2D(&bottom2d, *TheRenderState, 0, 0, 320, 240);
	bottom2d.Clear();
	g_c3dBottom3DS = false;
	g_c3dWide3DS = wide;
	g_c3dFbRows3DS = rows;
	C3D_FrameDrawOn(mTop);
	TheRenderState->ResetDeviceState();
}

// Test 102: at the start of every frame. The slider and the settings decide whether this frame
// is stereo; the right eye's target is made the first time it is needed.
void C3DFrameBuffer::StartStereo3DS()
{
	mRightEye = mStereoFrame = false;
	const float slider = osGet3DSliderState();
	bool want = c3d_stereo && !g_c3dWide3DS && slider > 0.01f;
	static bool failed;
	if (want && mTopRight == nullptr && !failed)
	{
		mTopRight = C3D_RenderTargetCreate(240, 400, GPU_RB_RGBA8, GPU_RB_DEPTH24_STENCIL8);
		if (mTopRight != nullptr) C3D_RenderTargetSetOutput(mTopRight, GFX_TOP, GFX_RIGHT, DISPLAY_TRANSFER_FLAGS);
		failed = mTopRight == nullptr;
		N3DS_Log(failed ? "[3D] no memory for the right eye\n" : "[3D] right eye ready\n");
	}
	want = want && mTopRight != nullptr;
	g_c3dStereo3DS = want ? slider : 0.f;
	if (gfxIs3D() != want) gfxSet3D(want);
}

void C3DFrameBuffer::FirstEye()
{
	mRightEye = false;
}

// The engine's eye loop (RenderViewpoint): after the left eye, the right one.
void C3DFrameBuffer::NextEye(int eyecount)
{
	if (mTopRight == nullptr || mFrameBlocked || !mFrameStarted) return;
	ClearIfPending();
	mRightEye = true;
	mStereoFrame = true;
	C3D_RenderTargetClear(mTopRight, C3D_CLEAR_ALL, 0x000000ff, 0);
	C3D_FrameDrawOn(mTopRight);
	TheRenderState->ResetDeviceState();
}

bool C3DFrameBuffer::ApplyWide3DS()
{
	if (c3d_wide == g_c3dWide3DS) return false;
	C3D_RenderTargetDelete(mTop);
	g_c3dWide3DS = c3d_wide;
	g_c3dFbRows3DS = g_c3dWide3DS ? 800 : 400;
	if (g_c3dWide3DS) gfxSet3D(false);	// test 102: the wide mode cannot be stereo
	gfxSetWide(g_c3dWide3DS);
	mTop = C3D_RenderTargetCreate(240, g_c3dFbRows3DS, GPU_RB_RGBA8, GPU_RB_DEPTH24_STENCIL8);
	C3D_RenderTargetSetOutput(mTop, GFX_TOP, GFX_LEFT, DISPLAY_TRANSFER_FLAGS);
	N3DS_Log(g_c3dWide3DS ? "[WIDE] switched to 800 px\n" : "[WIDE] switched to 400 px\n");
	return true;
}

C3DFrameBuffer::C3DFrameBuffer() : DFrameBuffer(StartWide3DS() ? 800 : 400, g_c3dWide3DS ? 480 : 240)
{
	TheFrameBuffer = this;
	gfxSetWide(g_c3dWide3DS);
	// One buffer holds the commands of a whole frame. The default (256 KB) overflowed with the
	// OPTIONS menu, where every character is a draw with its own state (test 36).
	C3D_Init(4 * C3D_DEFAULT_CMDBUF_SIZE);
	mTop = C3D_RenderTargetCreate(240, g_c3dFbRows3DS, GPU_RB_RGBA8, GPU_RB_DEPTH24_STENCIL8);
	C3D_RenderTargetSetOutput(mTop, GFX_TOP, GFX_LEFT, DISPLAY_TRANSFER_FLAGS);
	// Test 95: the bottom screen, 320x240 (a 240x320 frame buffer, turned like the top one).
	mBottom = C3D_RenderTargetCreate(240, 320, GPU_RB_RGBA8, GPU_RB_DEPTH24_STENCIL8);
	if (mBottom) C3D_RenderTargetSetOutput(mBottom, GFX_BOTTOM, GFX_LEFT, DISPLAY_TRANSFER_FLAGS);

	ShaderDVLB = DVLB_ParseFile((u32 *)c3d_main_shbin, c3d_main_shbin_size);
	shaderProgramInit(&ShaderProgram);
	shaderProgramSetVsh(&ShaderProgram, &ShaderDVLB->DVLE[0]);
	C3D_BindProgram(&ShaderProgram);
	Uniforms.mvp = shaderInstanceGetUniformLocation(ShaderProgram.vertexShader, "mvp");
	Uniforms.colorscale = shaderInstanceGetUniformLocation(ShaderProgram.vertexShader, "colorscale");
	Uniforms.colormul = shaderInstanceGetUniformLocation(ShaderProgram.vertexShader, "colormul");
	Uniforms.texmat = shaderInstanceGetUniformLocation(ShaderProgram.vertexShader, "texmat");

	TheRenderState = new C3DRenderState;
}

C3DFrameBuffer::~C3DFrameBuffer()
{
	delete TheRenderState;
	TheRenderState = nullptr;
	if (mFrameStarted)
	{
#ifdef __3DS__
		N3DS_Log("[EXIT] FB ~before C3D_FrameEnd"); N3DS_LogFlush();
#endif
		C3D_FrameEnd(0);
#ifdef __3DS__
		N3DS_Log("[EXIT] FB ~after C3D_FrameEnd"); N3DS_LogFlush();
#endif
	}
#ifdef __3DS__
	N3DS_Log("[EXIT] FB ~before C3D_RenderTargetDelete"); N3DS_LogFlush();
#endif
	C3D_RenderTargetDelete(mTop);
	if (mBottom) C3D_RenderTargetDelete(mBottom);
	if (mTopRight) C3D_RenderTargetDelete(mTopRight);
#ifdef __3DS__
	N3DS_Log("[EXIT] FB ~after C3D_RenderTargetDelete"); N3DS_LogFlush();
#endif
	shaderProgramFree(&ShaderProgram);
	DVLB_Free(ShaderDVLB);
	if (g_SimpletriDVLB != nullptr)
	{
		shaderProgramFree(&g_SimpletriProgram);
		DVLB_Free(g_SimpletriDVLB);
		g_SimpletriDVLB = nullptr;
	}
#ifdef __3DS__
	N3DS_Log("[EXIT] FB ~before C3D_Fini"); N3DS_LogFlush();
#endif
	C3D_Fini();
	TheFrameBuffer = nullptr;
}

void C3DFrameBuffer::InitializeState()
{
	mPipelineNbr = 1;
	mPipelineType = 0;
	hwcaps = RFL_NO_CLIP_PLANES;
	vendorstring = "Nintendo";

	SetViewportRects(nullptr);

	mVertexData = new FFlatVertexBuffer(GetWidth(), GetHeight(), mPipelineNbr);
	mSkyData = new FSkyVertexBuffer;
	mViewpoints = new HWViewpointBuffer(mPipelineNbr);
	mLights = new FLightBuffer(mPipelineNbr);
	mBones = new BoneBuffer(mPipelineNbr);

	Printf("C3D: backend ready, %u KB of linear memory free (T+%lld ms)\n",
		(unsigned)(linearSpaceFree() / 1024), N3DS_ElapsedMs());
	Diag::Init();
	Diag::Line("engine shader: DVLE=%d mvp=%d colorscale=%d colormul=%d texmat=%d",
		ShaderDVLB->numDVLE, Uniforms.mvp, Uniforms.colorscale, Uniforms.colormul, Uniforms.texmat);
}

void C3DFrameBuffer::ScreenBegin()
{
	if (mFrameStarted || mFrameBlocked) return;

	if (gameloop_abort)
	{
		char buf[128];
		snprintf(buf, sizeof(buf), "[EXIT] f%d:SB_enter mFrameStarted=%d mFrameBlocked=%d\n", Diag::FrameN(), mFrameStarted, mFrameBlocked);
		N3DS_Log(buf);
		N3DS_LogFlush();
	}

	// The previous frame's GPU work must have finished. A healthy GPU needs far less than a
	// frame for it; waiting up to 120 vblanks (2 s) tells a slow frame from a hung GPU. Once
	// the hang is reported, one retry per frame is enough.
#ifdef __3DS__
	Diag::TimingBegin(Diag::TC_GPUWait);
#endif
	if (gameloop_abort)
	{
		char buf[128];
		snprintf(buf, sizeof(buf), "[EXIT] f%d:FB_before\n", Diag::FrameN());
		N3DS_Log(buf);
		N3DS_LogFlush();
	}
	// Test 54: read vid_vsync every frame; log mode change
	static int prevVsync = -1;
	bool wantVsync = !gameloop_abort && vid_vsync;
	if (prevVsync < 0 || (int)wantVsync != prevVsync)
	{
		char buf[128];
		snprintf(buf, sizeof(buf), "[VS] mode=%s\n", wantVsync ? "on" : "off");
		N3DS_Log(buf);
		prevVsync = wantVsync;
	}
	u32 fbFlags = gameloop_abort ? C3D_FRAME_NONBLOCK : (wantVsync ? (C3D_FRAME_SYNCDRAW | C3D_FRAME_NONBLOCK) : C3D_FRAME_NONBLOCK);
	bool ok = C3D_FrameBegin(fbFlags);
	if (gameloop_abort)
	{
		char buf[128];
		snprintf(buf, sizeof(buf), "[EXIT] f%d:FB_after\n", Diag::FrameN());
		N3DS_Log(buf);
		N3DS_LogFlush();
	}
	int retries = 0;
	// Test 85: the previous frame's GPU work is usually done within a few ms. Waiting a whole
	// vblank per retry (up to 16.7 ms) made the frame wait far longer than the GPU needed
	// ("gu" ~4 ms a frame). Poll every 0.25 ms instead; 8000 polls are still the 2 s that
	// tell a slow frame from a hung GPU.
	const int maxRetries = Diag::HangReported() ? 1 : 8000;
	while (!ok && retries < maxRetries)
	{
		if (gameloop_abort)
		{
			char buf[128];
			snprintf(buf, sizeof(buf), "[EXIT] f%d:FB_fail r=%d\n", Diag::FrameN(), retries + 1);
			N3DS_Log(buf);
			N3DS_LogFlush();
			snprintf(buf, sizeof(buf), "[EXIT] f%d:VBlank_before\n", Diag::FrameN());
			N3DS_Log(buf);
			N3DS_LogFlush();
		}
		if (gameloop_abort) gspWaitForVBlank();
		else svcSleepThread(250000);	// 0.25 ms
		if (gameloop_abort)
		{
			char buf[128];
			snprintf(buf, sizeof(buf), "[EXIT] f%d:VBlank_after\n", Diag::FrameN());
			N3DS_Log(buf);
			N3DS_LogFlush();
		}
		retries++;
		ok = C3D_FrameBegin(fbFlags);
	}
	Diag::FrameBegun(ok, retries);
#ifdef __3DS__
	Diag::TimingEnd(Diag::TC_GPUWait);
#endif
	if (!ok)
	{
		if (gameloop_abort)
		{
			char buf[128];
			snprintf(buf, sizeof(buf), "[EXIT] f%d:FB_fail final r=%d\n", Diag::FrameN(), retries);
			N3DS_Log(buf);
			N3DS_LogFlush();
		}
		mFrameBlocked = true;	// this frame draws nothing; Update() clears it for the next one
		return;
	}
	RunDeferredFrees();
	TopSwapMark3DS = C3D_FrameCounter(0);	// the last frame's swap has been asked for (test 101)
	mClearPending = true;	// cleared by the first draw (ClearIfPending)
	StartStereo3DS();
	C3D_FrameDrawOn(mTop);
	mFrameStarted = true;

	if (gameloop_abort)
	{
		char buf[128];
		snprintf(buf, sizeof(buf), "[EXIT] f%d:SB_ok\n", Diag::FrameN());
		N3DS_Log(buf);
		N3DS_LogFlush();
	}
}

// Test 89 diagnostic: what the last frames before a wipe did (draws, cleared), printed by
// WipeStartScreen to find where the black frame between levels comes from.
struct FrameNote3DS { int frame; int draws; bool cleared; bool started; };
static FrameNote3DS FrameRing3DS[8];
static int FrameRingPos3DS = 0, FrameDraws3DS = 0;
static bool FrameCleared3DS = false;

static void NoteFrame3DS(bool started)
{
	FrameRing3DS[FrameRingPos3DS++ & 7] = { Diag::FrameN(), FrameDraws3DS, FrameCleared3DS, started };
	FrameDraws3DS = 0;
	FrameCleared3DS = false;
}

void C3DFrameBuffer::ClearIfPending()
{
	FrameDraws3DS++;
	if (!mClearPending || !mFrameStarted) return;
	mClearPending = false;
	FrameCleared3DS = true;
	C3D_RenderTargetClear(mTop, C3D_CLEAR_ALL, 0x000000ff, 0);
}

void C3DFrameBuffer::BeginFrame()
{
	SetViewportRects(nullptr);
	mViewpoints->Clear();
	TheRenderState->BeginFrame();
	ScreenBegin();
}

void C3DFrameBuffer::Draw2D()
{
	ScreenBegin();
	if (mFrameBlocked || Diag::Triangle) return;
	Diag::Timing2DDrawsWindow++;
	::Draw2D(twod, *TheRenderState);
}

FTexture *C3DFrameBuffer::WipeStartScreen()
{
	{
		// Test 89 diagnostic: the frames before this capture, and four pixels of what is captured.
		FString notes;
		for (int i = 0; i < 8; i++)
		{
			const auto &n = FrameRing3DS[(FrameRingPos3DS + i) & 7];
			notes.AppendFormat(" f%d:d%d%s%s", n.frame, n.draws, n.cleared ? "C" : "", n.started ? "" : "(no frame)");
		}
		u32 px[4] = {};
		if (mTop->frameBuf.colorBuf)
		{
			u32 *cb = (u32 *)mTop->frameBuf.colorBuf;
			GSPGPU_InvalidateDataCache(cb, 240 * 400 * 4);
			px[0] = cb[0]; px[1] = cb[240 * 100 + 64]; px[2] = cb[240 * 200 + 128]; px[3] = cb[240 * 300 + 192];
		}
		char buf[640];	// N3DS_Log: Printf(PRINT_LOG) does not reach the 3DS log
		snprintf(buf, sizeof(buf), "[WIPE] start: frame %d started=%d clearPending=%d draws so far=%d px=%08x %08x %08x %08x; last frames:%s\n",
			Diag::FrameN(), mFrameStarted, mClearPending, FrameDraws3DS, (unsigned)px[0], (unsigned)px[1], (unsigned)px[2], (unsigned)px[3], notes.GetChars());
		N3DS_Log(buf);
	}
	auto tex = new FWrapperTexture(GetClientWidth(), GetClientHeight(), 1);
	if (tex->GetSystemTexture()->CreateTexture(nullptr, 256, g_c3dFbRows3DS == 800 ? 1024 : 512, 0, false, "WipeStartScreen") == 0)
	{
		delete tex;
		return nullptr;
	}

	auto hwtex = static_cast<C3DHardwareTexture *>(tex->GetSystemTexture());
	hwtex->SetIsScreenCopy(true);

	int orient = c3d_wipeorient;
	Printf(PRINT_LOG, "[WIPE] Orientation: %d\n", orient);

	C3D_Tex *dst_tex = hwtex->GetTex();
	if (dst_tex && mTop->frameBuf.colorBuf)
	{
		C3D_SyncTextureCopy((u32*)mTop->frameBuf.colorBuf, GX_BUFFER_DIM(480, 0), (u32*)dst_tex->data, GX_BUFFER_DIM(480, 32), 7680 * (g_c3dFbRows3DS / 8), 8);
		Printf(PRINT_LOG, "[WIPE] StartScreen copy done\n");
	}

	return tex;
}

FTexture *C3DFrameBuffer::WipeEndScreen()
{
	// Test 88: the new screen with its 2D (status bar, HUD) drawn, as the GL backend's
	// Flush() does; without it the status bar appeared only after the melt.
	Draw2D();
	twod->Clear();
	auto tex = new FWrapperTexture(GetClientWidth(), GetClientHeight(), 1);
	if (tex->GetSystemTexture()->CreateTexture(nullptr, 256, g_c3dFbRows3DS == 800 ? 1024 : 512, 0, false, "WipeEndScreen") == 0)
	{
		delete tex;
		return nullptr;
	}

	auto hwtex = static_cast<C3DHardwareTexture *>(tex->GetSystemTexture());
	hwtex->SetIsScreenCopy(true);

	int orient = c3d_wipeorient;
	Printf(PRINT_LOG, "[WIPE] Orientation: %d\n", orient);

	C3D_Tex *dst_tex = hwtex->GetTex();
	if (dst_tex && mTop->frameBuf.colorBuf)
	{
		C3D_SyncTextureCopy((u32*)mTop->frameBuf.colorBuf, GX_BUFFER_DIM(480, 0), (u32*)dst_tex->data, GX_BUFFER_DIM(480, 32), 7680 * (g_c3dFbRows3DS / 8), 8);
		Printf(PRINT_LOG, "[WIPE] EndScreen copy done\n");
	}

	return tex;
}

// c3d-triangle.txt: one red triangle in clip space, with nothing of the engine's: if this shows,
// the shader, the vertex loader, the combiners and the frame output work.
static float *TriangleVertices;

// Test 28: common GPU state setup for all variants.
static void SetupCommonGPUState()
{
	C3D_SetViewport(0, 0, 240, 400);
	C3D_SetScissor(GPU_SCISSOR_DISABLE, 0, 0, 0, 0);
	C3D_DepthTest(false, GPU_ALWAYS, GPU_WRITE_COLOR);
	C3D_AlphaTest(false, GPU_ALWAYS, 0);
	C3D_StencilTest(false, GPU_ALWAYS, 0, 0, 0);
	C3D_CullFace(GPU_CULL_NONE);
	C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_ONE, GPU_ZERO, GPU_ONE, GPU_ZERO);
	for (int i = 0; i < 6; i++)
	{
		C3D_TexEnv *env = C3D_GetTexEnv(i);
		C3D_TexEnvInit(env);
		if (i == 0) C3D_TexEnvSrc(env, C3D_Both, GPU_PRIMARY_COLOR, GPU_PRIMARY_COLOR, GPU_PRIMARY_COLOR);
	}
}

// Test 28: set engine shader uniforms (identity matrix, neutral color scale/mul, identity texmat).
static void SetEngineUniforms(int u_mvp, int u_colorscale, int u_colormul, int u_texmat)
{
	C3D_FVec *m = C3D_FVUnifWritePtr(GPU_VERTEX_SHADER, u_mvp, 4);
	m[0] = FVec4_New(1, 0, 0, 0);
	m[1] = FVec4_New(0, 1, 0, 0);
	m[2] = FVec4_New(0, 0, 1, 0);
	m[3] = FVec4_New(0, 0, 0, 1);
	*C3D_FVUnifWritePtr(GPU_VERTEX_SHADER, u_colorscale, 1) = FVec4_New(1, 1, 1, 1);
	*C3D_FVUnifWritePtr(GPU_VERTEX_SHADER, u_colormul, 1) = FVec4_New(1, 1, 1, 1);
	C3D_FVec *t = C3D_FVUnifWritePtr(GPU_VERTEX_SHADER, u_texmat, 2);
	t[0] = FVec4_New(1, 0, 0, 0);
	t[1] = FVec4_New(0, 1, 0, 0);
}

static void DrawTestTriangle()
{
	if (Diag::MinimalShader)
	{
		// --- Minimal shader path (simple_tri) ---
		if (g_SimpletriDVLB == nullptr)
		{
			g_SimpletriDVLB = DVLB_ParseFile((u32 *)c3d_simpletri_shbin, c3d_simpletri_shbin_size);
			shaderProgramInit(&g_SimpletriProgram);
			shaderProgramSetVsh(&g_SimpletriProgram, &g_SimpletriDVLB->DVLE[0]);
			C3D_BindProgram(&g_SimpletriProgram);
			g_SimpletriUniform_projection = shaderInstanceGetUniformLocation(g_SimpletriProgram.vertexShader, "projection");
			Mtx_OrthoTilt(&g_SimpletriProjection, 0, 400, 0, 240, 0, 1, true);
			Diag::Line("simpletri shader: DVLE=%d projection=%d",
				g_SimpletriDVLB->numDVLE, g_SimpletriUniform_projection);

			// Vertices: {x, y, z} for simple_tri (screen coords)
			static const float v[] = {
				200.f, 200.f, 0.5f,
				100.f,  40.f, 0.5f,
				300.f,  40.f, 0.5f,
			};
			g_SimpletriVertices = (float *)linearAlloc(sizeof(v));
			memcpy(g_SimpletriVertices, v, sizeof(v));
			GSPGPU_FlushDataCache(g_SimpletriVertices, sizeof(v));
		}

		C3D_BindProgram(&g_SimpletriProgram);
		C3D_SetViewport(0, 0, 240, 400);
		C3D_SetScissor(GPU_SCISSOR_DISABLE, 0, 0, 0, 0);
		C3D_DepthTest(false, GPU_ALWAYS, GPU_WRITE_COLOR);
		C3D_AlphaTest(false, GPU_ALWAYS, 0);
		C3D_StencilTest(false, GPU_ALWAYS, 0, 0, 0);
		C3D_CullFace(GPU_CULL_NONE);
		C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_ONE, GPU_ZERO, GPU_ONE, GPU_ZERO);
		for (int i = 0; i < 6; i++)
		{
			C3D_TexEnv *env = C3D_GetTexEnv(i);
			C3D_TexEnvInit(env);
			if (i == 0) C3D_TexEnvSrc(env, C3D_Both, GPU_PRIMARY_COLOR, GPU_PRIMARY_COLOR, GPU_PRIMARY_COLOR);
		}

		C3D_FVUnifMtx4x4(GPU_VERTEX_SHADER, g_SimpletriUniform_projection, &g_SimpletriProjection);

		C3D_AttrInfo *ai = C3D_GetAttrInfo();
		AttrInfo_Init(ai);
		AttrInfo_AddLoader(ai, 0, GPU_FLOAT, 3);			// v0: position
		C3D_FixedAttribSet(AttrInfo_AddFixed(ai, 1), 1, 0, 0, 1);	// v1: red
		C3D_BufInfo *bi = C3D_GetBufInfo();
		BufInfo_Init(bi);
		BufInfo_Add(bi, g_SimpletriVertices, 3 * sizeof(float), 1, 0x0);
		C3D_DrawArrays(GPU_TRIANGLES, 0, 3);
		Diag::Draw(false, true);
		return;
	}

	// --- Engine shader path (unchanged) ---
	if (TriangleVertices == nullptr)
	{
		static const float v[9] = { -0.5f, -0.5f, -0.5f,  0.5f, -0.5f, -0.5f,  0.f, 0.5f, -0.5f };
		TriangleVertices = (float *)linearAlloc(sizeof(v));
		memcpy(TriangleVertices, v, sizeof(v));
		GSPGPU_FlushDataCache(TriangleVertices, sizeof(v));
	}
	C3D_SetViewport(0, 0, 240, 400);
	C3D_SetScissor(GPU_SCISSOR_DISABLE, 0, 0, 0, 0);
	C3D_DepthTest(false, GPU_ALWAYS, GPU_WRITE_COLOR);
	C3D_AlphaTest(false, GPU_ALWAYS, 0);
	C3D_StencilTest(false, GPU_ALWAYS, 0, 0, 0);
	C3D_CullFace(GPU_CULL_NONE);
	C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_ONE, GPU_ZERO, GPU_ONE, GPU_ZERO);
	for (int i = 0; i < 6; i++)
	{
		C3D_TexEnv *env = C3D_GetTexEnv(i);
		C3D_TexEnvInit(env);
		if (i == 0) C3D_TexEnvSrc(env, C3D_Both, GPU_PRIMARY_COLOR, GPU_PRIMARY_COLOR, GPU_PRIMARY_COLOR);
	}

	C3D_FVec *m = C3D_FVUnifWritePtr(GPU_VERTEX_SHADER, Uniforms.mvp, 4);
	m[0] = FVec4_New(1, 0, 0, 0);
	m[1] = FVec4_New(0, 1, 0, 0);
	m[2] = FVec4_New(0, 0, 1, 0);
	m[3] = FVec4_New(0, 0, 0, 1);
	*C3D_FVUnifWritePtr(GPU_VERTEX_SHADER, Uniforms.colorscale, 1) = FVec4_New(1, 1, 1, 1);
	*C3D_FVUnifWritePtr(GPU_VERTEX_SHADER, Uniforms.colormul, 1) = FVec4_New(1, 1, 1, 1);
	C3D_FVec *t = C3D_FVUnifWritePtr(GPU_VERTEX_SHADER, Uniforms.texmat, 2);
	t[0] = FVec4_New(1, 0, 0, 0);
	t[1] = FVec4_New(0, 1, 0, 0);

	C3D_AttrInfo *ai = C3D_GetAttrInfo();
	AttrInfo_Init(ai);
	AttrInfo_AddLoader(ai, 0, GPU_FLOAT, 3);			// v0: position
	C3D_FixedAttribSet(AttrInfo_AddFixed(ai, 1), 0, 0, 0, 0);	// v1: texture coordinates
	C3D_FixedAttribSet(AttrInfo_AddFixed(ai, 2), 1, 0, 0, 1);	// v2: red
	C3D_BufInfo *bi = C3D_GetBufInfo();
	BufInfo_Init(bi);
	BufInfo_Add(bi, TriangleVertices, 3 * sizeof(float), 1, 0x0);
	C3D_DrawArrays(GPU_TRIANGLES, 0, 3);
	Diag::Draw(false, true);
}

void C3DFrameBuffer::Update()
{
	ScreenBegin();
	if (mFrameBlocked)
	{
		// No frame could be started: drop this frame's 2D and try again on the next one.
		if (gameloop_abort)
		{
			char buf[128];
			snprintf(buf, sizeof(buf), "[EXIT] f%d:blk_clear\n", Diag::FrameN());
			N3DS_Log(buf);
			N3DS_LogFlush();
		}
		twod->Clear();
		if (gameloop_abort)
		{
			char buf[128];
			snprintf(buf, sizeof(buf), "[EXIT] f%d:blk_reset\n", Diag::FrameN());
			N3DS_Log(buf);
			N3DS_LogFlush();
		}
		TheRenderState->ResetDeviceState();
		if (gameloop_abort)
		{
			char buf[128];
			snprintf(buf, sizeof(buf), "[EXIT] f%d:blk_begin\n", Diag::FrameN());
			N3DS_Log(buf);
			N3DS_LogFlush();
		}
		TheRenderState->BeginFrame();
		if (gameloop_abort)
		{
			char buf[128];
			snprintf(buf, sizeof(buf), "[EXIT] f%d:blk_diag\n", Diag::FrameN());
			N3DS_Log(buf);
			N3DS_LogFlush();
		}
		Diag::FrameDone(false);
		if (gameloop_abort)
		{
			char buf[128];
			snprintf(buf, sizeof(buf), "[EXIT] f%d:blk_super\n", Diag::FrameN());
			N3DS_Log(buf);
			N3DS_LogFlush();
		}
		Super::Update();
		mFrameBlocked = false;
		if (gameloop_abort)
		{
			char buf[128];
			snprintf(buf, sizeof(buf), "[EXIT] f%d:upd_end\n", Diag::FrameN());
			N3DS_Log(buf);
			N3DS_LogFlush();
		}
		return;
	}
	if (Diag::Triangle) { ClearIfPending(); DrawTestTriangle(); }
	else
	{
		if (mStereoFrame && !mFrameBlocked)
		{
			// Test 102: the right eye gets the same 2D first; the left one is drawn on last.
			mRightEye = true;
			C3D_FrameDrawOn(mTopRight);
			TheRenderState->ResetDeviceState();
			::Draw2D(twod, *TheRenderState);
			mRightEye = false;
			C3D_FrameDrawOn(mTop);
			TheRenderState->ResetDeviceState();
		}
		Draw2D();	// everything 2D still pending (menus, HUD, console, title)
	}
	mStereoFrame = false;
	twod->Clear();
	DrawBottom3DS();	// test 95
#ifdef __3DS__
	Diag::TimingBegin(Diag::TC_FrameEnd);
#endif
	// Test 101: the top screen's last picture must be on the screen before this one is copied
	// over the other buffer. Faster than 60 frames a second this waits for the vblank (the
	// screen shows no more than 60); slower frames never wait, unlike vsync.
	// With vsync on, C3D_FrameBegin has waited already.
	if (c3d_tearfree && !vid_vsync && !gameloop_abort && C3D_FrameCounter(0) == TopSwapMark3DS) gspWaitForVBlank0();
	C3D_FrameEnd(0);
#ifdef __3DS__
	Diag::TimingEnd(Diag::TC_FrameEnd);
#endif
	mFrameStarted = false;
	Diag::FrameDone(true);
	NoteFrame3DS(true);
	bool resized = ApplyWide3DS();	// test 95: only here, with no frame open
	TheRenderState->ResetDeviceState();
	TheRenderState->BeginFrame();
	Super::Update();
	if (resized) SetViewportRects(nullptr);	// the 3D view's rectangle for the new size
	if (gameloop_abort)
	{
		char buf[128];
		snprintf(buf, sizeof(buf), "[EXIT] f%d:upd_end\n", Diag::FrameN());
		N3DS_Log(buf);
		N3DS_LogFlush();
	}
}

IHardwareTexture *C3DFrameBuffer::CreateHardwareTexture(int numchannels)
{
	return new C3DHardwareTexture(numchannels);
}

void C3DFrameBuffer::PrecacheMaterial(FMaterial *mat, int translation)
{
	if (mat->Source()->GetUseType() == ETextureType::SWCanvas) return;
	MaterialLayerInfo *layer;
	auto base = static_cast<C3DHardwareTexture *>(mat->GetLayer(0, translation, &layer));
	if (base) base->BindOrCreate(layer->layerTexture, 0, CLAMP_NONE, translation, layer->scaleFlags & ~CTF_Indexed);
}

IVertexBuffer *C3DFrameBuffer::CreateVertexBuffer()
{
	return new C3DVertexBuffer;
}

IIndexBuffer *C3DFrameBuffer::CreateIndexBuffer()
{
	return new C3DIndexBuffer;
}

IDataBuffer *C3DFrameBuffer::CreateDataBuffer(int bindingpoint, bool ssbo, bool needsresize)
{
	return new C3DDataBuffer(bindingpoint);
}

FRenderState *C3DFrameBuffer::RenderState()
{
	return TheRenderState;
}

} // namespace C3DRenderer

//==========================================================================
//
// The video interface
//
//==========================================================================

class C3DVideo : public IVideo
{
public:
	DFrameBuffer *CreateFrameBuffer() override
	{
		return new C3DRenderer::C3DFrameBuffer;
	}
};

IVideo *C3D_CreateVideo()
{
	return new C3DVideo;
}
