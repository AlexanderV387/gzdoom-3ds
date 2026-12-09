/*
** c3d_hwtexture.cpp
** Textures for the citro3d backend. The engine hands over BGRA images of any
** size; the PICA200 wants power-of-two sizes from 8 to 1024 pixels, stored in
** 8x8 tiles in Morton order. The image is resampled (nearest neighbour, the
** Doom look) to the power-of-two size, so texture coordinates and wrapping
** stay the same as on the desktop.
**
** 2026 AlexanderV387 (Nintendo 3DS port). GPL v3 (see LICENSE).
*/

#include <stdio.h>
#include <string.h>

#include "c3d_backend.h"
#include "c3d_internal.h"
#include "c3d_diag.h"
#include "textures.h"
#include "hw_material.h"
#include "printf.h"
#include "platform_3ds.h"

#include "c_cvars.h"

// Test 104: mipmaps for the world's textures and sprites. Far away, without them, each screen
// pixel picks a texel almost at random: walls look sandy and shimmer, and in stereo 3D each eye
// sees different sand (tiring). The levels are box-filtered here; sampling stays NEAREST, so close
// textures keep their pixels. About a third more texture memory.
CVAR(Bool, c3d_mipmaps, true, CVAR_ARCHIVE | CVAR_GLOBALCONFIG)

namespace C3DRenderer
{

size_t C3DHardwareTexture::AllocatedBytes = 0;

static int TexDimension(int size)
{
	int p = 8;
	while (p < size && p < 1024) p <<= 1;
	return p;
}

// Morton order inside an 8x8 tile: x bits in the even positions, y bits in the odd ones.
static inline unsigned Morton(unsigned x, unsigned y)
{
	return (x & 1) | ((y & 1) << 1) | ((x & 2) << 1) | ((y & 2) << 2) | ((x & 4) << 2) | ((y & 4) << 3);
}

C3DHardwareTexture::~C3DHardwareTexture()
{
	if (mCreated)
	{
		AllocatedBytes -= mTex.size;
		DeferTexDelete(mTex);
	}
}

void C3DHardwareTexture::AllocateBuffer(int w, int h, int texelsize)
{
	mStagingW = w;
	mStagingH = h;
	mStaging.Resize(w * h * 4);
	memset(mStaging.Data(), 0, mStaging.Size());
}

uint8_t *C3DHardwareTexture::MapBuffer()
{
	return mStaging.Data();
}

unsigned int C3DHardwareTexture::CreateTexture(unsigned char *buffer, int w, int h, int texunit, bool mipmap, const char *name)
{
	Diag::TimingBegin(Diag::TC_Texture);
	if (w <= 0 || h <= 0)
	{
		Diag::TimingEnd(Diag::TC_Texture);
		return 0;
	}
	if (buffer == nullptr)
	{
		if (mStaging.Size() >= (unsigned)(w * h * 4)) buffer = mStaging.Data();
	}

	const int pw = TexDimension(w), ph = TexDimension(h);
	const bool mip = mipmap && c3d_mipmaps && pw >= 16 && ph >= 16 && buffer != nullptr;
	if (mCreated && (mTex.width != pw || mTex.height != ph || (mTex.maxLevel > 0) != mip))
	{
		AllocatedBytes -= mTex.size;
		DeferTexDelete(mTex);
		mCreated = false;
	}
	if (!mCreated)
	{
		if (!(mip ? C3D_TexInitMipmap(&mTex, pw, ph, GPU_RGBA8) : C3D_TexInit(&mTex, pw, ph, GPU_RGBA8)))
		{
			Printf("C3D: no memory for a %dx%d texture (%s)\n", pw, ph, name ? name : "");
			Diag::TimingEnd(Diag::TC_Texture);
			return 0;
		}
		mCreated = true;
		AllocatedBytes += mTex.size;
		C3D_TexSetFilter(&mTex, GPU_NEAREST, GPU_NEAREST);
		if (mip) C3D_TexSetFilterMipmap(&mTex, GPU_NEAREST);
	}

	uint32_t *dst = (uint32_t *)mTex.data;
	if (buffer == nullptr)
	{
		memset(dst, 0, mTex.size);
	}
	else
	{
		const uint8_t *src = buffer;
		const unsigned tilesPerRow = pw >> 3;
		static TArray<uint32_t> level;	// level 0 untiled, for the mipmaps
		if (mip) level.Resize(pw * ph);
		for (int y = 0; y < ph; y++)
		{
			// The engine uses OpenGL-style texture coordinates: v = 0 is at the BOTTOM of the image.
			// The PICA200 reads row 0 from memory first, which becomes the TOP of the texture.
			// So we copy the source rows bottom-to-top: destination row 0 (top) gets the last source row.
			// Confirmed by test 31 (geometry Y is correct) and test 32 (this flip fixes the image).
			const int sy = h - 1 - y * h / ph;
			const uint8_t *srow = src + sy * w * 4;
			const unsigned tileRow = (y >> 3) * tilesPerRow;
			for (int x = 0; x < pw; x++)
			{
				const int sx = x * w / pw;
				const uint8_t *p = srow + sx * 4;	// B, G, R, A
				const uint32_t rgba = (uint32_t(p[2]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[0]) << 8) | p[3];
				dst[((tileRow + (x >> 3)) << 6) + Morton(x & 7, y & 7)] = rgba;
				if (mip) level[y * pw + x] = rgba;
			}
		}
		if (mip) WriteMipmaps(level, pw, ph);
	}
	C3D_TexFlush(&mTex);
	Diag::TimingEnd(Diag::TC_Texture);
	return 1;
}

// Each level halves the one before: a 2x2 average, the colors weighted by their alpha so that
// transparent texels (black) do not darken the edges of sprites.
void C3DHardwareTexture::WriteMipmaps(TArray<uint32_t> &level, int w, int h)
{
	for (int l = 1; l <= mTex.maxLevel; l++)
	{
		const int nw = w >> 1, nh = h >> 1;
		uint32_t *dst = (uint32_t *)C3D_TexGetImagePtr(&mTex, mTex.data, l, nullptr);
		const unsigned tilesPerRow = nw >> 3;
		for (int y = 0; y < nh; y++)
		{
			for (int x = 0; x < nw; x++)
			{
				const uint32_t p[4] = { level[2 * y * w + 2 * x], level[2 * y * w + 2 * x + 1],
					level[(2 * y + 1) * w + 2 * x], level[(2 * y + 1) * w + 2 * x + 1] };
				unsigned r = 0, g = 0, b = 0, a = 0;
				for (uint32_t c : p)
				{
					const unsigned ca = c & 0xff;
					r += (c >> 24) * ca; g += ((c >> 16) & 0xff) * ca; b += ((c >> 8) & 0xff) * ca; a += ca;
				}
				uint32_t out = 0;
				if (a > 0)
					out = ((r / a) << 24) | ((g / a) << 16) | ((b / a) << 8) | ((a + 2) / 4);
				level[y * nw + x] = out;	// in place: row y only reads rows 2y and 2y+1
				dst[((unsigned(y >> 3) * tilesPerRow + (x >> 3)) << 6) + Morton(x & 7, y & 7)] = out;
			}
		}
		w = nw;
		h = nh;
	}
}

bool C3DHardwareTexture::BindOrCreate(FTexture *tex, int texunit, int clampmode, int translation, int flags)
{
	if (!mCreated)
	{
		int w, h;
		FTextureBuffer texbuffer;
		if (!tex->isHardwareCanvas())
		{
			texbuffer = tex->CreateTexBuffer(translation, flags | CTF_ProcessData);
			w = texbuffer.mWidth;
			h = texbuffer.mHeight;
		}
		else
		{
			w = tex->GetWidth();
			h = tex->GetHeight();
		}
		// Test 104: mipmaps for what the 3D view uses (as OpenGL: CLAMP_XY and below); 2D has none.
		if (!CreateTexture(texbuffer.mBuffer, w, h, texunit, clampmode <= CLAMP_XY, "BindOrCreate")) return false;
#ifdef __3DS__
		if (Diag::MenuDiag)
		{
			int pw = TexDimension(w), ph = TexDimension(h);
			char buf[256];
			snprintf(buf, sizeof(buf), "[MENU] up %p %dx%d -> %dx%d canvas=%d\n",
				tex, w, h, pw, ph, tex->isHardwareCanvas());
			N3DS_Log(buf);
			N3DS_LogFlush();
		}
#endif
	}
	const bool clampS = clampmode == CLAMP_X || clampmode == CLAMP_XY || clampmode == CLAMP_XY_NOMIP
		|| clampmode == CLAMP_NOFILTER_X || clampmode == CLAMP_NOFILTER_XY;
	const bool clampT = clampmode == CLAMP_Y || clampmode == CLAMP_XY || clampmode == CLAMP_XY_NOMIP
		|| clampmode == CLAMP_NOFILTER_Y || clampmode == CLAMP_NOFILTER_XY;
	C3D_TexSetWrap(&mTex, clampS ? GPU_CLAMP_TO_EDGE : GPU_REPEAT, clampT ? GPU_CLAMP_TO_EDGE : GPU_REPEAT);
	return true;
}

} // namespace C3DRenderer
