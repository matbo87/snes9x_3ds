#include "copyright.h"


#include "snes9x.h"

#include "memmap.h"
#include "ppu.h"
#include "cpuexec.h"
#include "gfx.h"
#include "apu.h"
#include "cheats.h"
#include "cliphw.h"

#include <3ds.h>
#include "3dstimer.h"
#include "3dsgpu.h"
#include "3dsimpl_tilecache.h"
#include "3dsimpl_gpu.h"
#include "3dssettings.h"


extern uint8 Depths[8][4];
extern uint8 BGSizes [2];
extern struct SBG BG;

extern struct SLineData LineData[240];
extern struct SLineMatrixData LineMatrixData [240];

bool WindowingEnabled[241];

#define ON_MAIN(N) \
(GFX.r212c & (1 << (N)) && \
 !(PPU.BG_Forced & (1 << (N))))

#define SUB_OR_ADD(N) \
(GFX.r2131 & (1 << (N)))

#define ON_SUB(N) \
((GFX.r2130 & 0x30) != 0x30 && \
 (GFX.r2130 & 2) && \
 (GFX.r212d & (1 << N)) && \
 !(PPU.BG_Forced & (1 << (N))))

#define ON_SUB_PSEUDO(N) \
 ((GFX.r212d & (1 << N)))

#define ON_SUB_HIRES(N) \
((GFX.r212d & (1 << N)) && \
 !(PPU.BG_Forced & (1 << (N))))

#define ANYTHING_ON_SUB \
((GFX.r2130 & 0x30) != 0x30 && \
 (GFX.r2130 & 2) && \
 (GFX.r212d & 0x1f))

#define ADD_OR_SUB_ON_ANYTHING \
(GFX.r2131 & 0x3f)

#define LAYER_BUILD_ENABLED(N) \
(settings3DS.LayerEnabled[N] || !settings3DS.LayerSkipVertexBuild)

#define ALPHA_ZERO 					0x6000 
#define ALPHA_0_5 					0x2000 
#define ALPHA_1_0 					0x4000

#define M7 19

#define CLIP_10_BIT_SIGNED(a) \
	((a) & ((1 << 10) - 1)) + (((((a) & (1 << 13)) ^ (1 << 13)) - (1 << 13)) >> 3)

// 1.0f / 256.0f
#define INV_M7_SCALE 0.00390625

int16 layerVerticesCount[5];

// used to build up section state that gets stored for later via gpu3dsCommitLayerSection
SGPURenderState renderState;

DrawableVerticalSection drawableVerticalSections[4][241];
u16 drawableSectionCount[4] = { 0, 0, 0, 0 };


#define HDMA_PALETTE_VARIANT_CACHE_PROBES 16

typedef struct
{
	uint32 tilePalKey;
	uint32 paletteFrame;
	uint16 texturePos;
	uint16 generation;
} SHDMAPaletteVariantCacheEntry;

// In-frame BG palette variant cache for HDMA CGRAM updates.
// This handles per-scanline palette changes without 2-slot collisions.
static SHDMAPaletteVariantCacheEntry hdmaPaletteVariantCache[HDMA_PALETTE_VARIANT_CACHE_SIZE];

static uint32 hdmaPaletteVariantCacheFrameId = 0xffffffff;
static uint16 hdmaPaletteVariantTexturePos = MAX_TEXTURE_HASH_POSITIONS;
static uint16 hdmaPaletteVariantCacheGeneration = 1;

inline void __attribute__((always_inline)) S9xResetHdmaPaletteVariantCache()
{
	if (hdmaPaletteVariantCacheFrameId == ICPU.Frame)
		return;

	hdmaPaletteVariantCacheGeneration++;
	if (hdmaPaletteVariantCacheGeneration == 0)
	{
		// uint16 wrapped (~65k frames): memset once so gen 0 entries don't alias gen 1.
		memset(hdmaPaletteVariantCache, 0, sizeof(hdmaPaletteVariantCache));
		hdmaPaletteVariantCacheGeneration = 1;
	}
	hdmaPaletteVariantTexturePos = MAX_TEXTURE_HASH_POSITIONS;
	hdmaPaletteVariantCacheFrameId = ICPU.Frame;
}

inline uint16 __attribute__((always_inline)) S9xGetNextHdmaPaletteVariantTexturePos()
{
	uint16 texturePos = hdmaPaletteVariantTexturePos;
	hdmaPaletteVariantTexturePos++;
	if (hdmaPaletteVariantTexturePos >= MAX_TEXTURE_POSITIONS)
		hdmaPaletteVariantTexturePos = MAX_TEXTURE_HASH_POSITIONS;
	return texturePos;
}

// BG-level precheck: 
// check if the variant gate can possibly fire for ANY tile in this BG draw call
inline bool __attribute__((always_inline)) S9xVariantPossibleForBg(bool directColourMode, int paletteShift, int paletteMask, int startPalette)
{
	if (SNESGameFixes.PaletteCommitLine != -2 || directColourMode || !IPPU.HDMAAnyCGRAMTouched)
		return false;

	if (paletteShift == 2)
	{
		const int paletteBank = (startPalette >> 5) & 0x3;
		// Conservative BG-level precheck: any HDMA-touched sub-palette in this bank runs the path.
		// S9xUseHdmaPaletteVariantPath then checks the tile's actual sub-palette
		return IPPU.HDMAPalette4BGMask[paletteBank] != 0;
	}

	if (paletteShift == 4)
	{
		// pal ranges 0..15 so palette16Index covers all 16 windows;
		// any non-zero HDMA mask means some tile could trigger.
		return IPPU.HDMAPalette16Mask != 0;
	}

	return paletteShift == 0;
}


inline bool __attribute__((always_inline)) S9xUseHdmaPaletteVariantPath(int paletteShift, int startPalette, uint8 pal)
{
	if (paletteShift == 2)
	{
		const int paletteBank = (startPalette >> 5) & 0x3;
		return (IPPU.HDMAPalette4BGMask[paletteBank] & (1 << (pal & 0xF))) != 0;
	}

	if (paletteShift == 4)
	{
		const int palette16Index = ((startPalette >> 4) + (pal & 0xF)) & 0xF;
		return (IPPU.HDMAPalette16Mask & (1 << palette16Index)) != 0;
	}

	return true;
}

inline uint8 __attribute__((always_inline)) S9xGetHdmaPaletteVariantKey(int paletteShift, int startPalette, uint8 pal)
{
	if (paletteShift == 2)
		return (((startPalette >> 5) & 0x3) << 4) | (pal & 0xF);
	if (paletteShift == 4)
		return 0x40 | (pal & 0xF);
	return 0x50;
}

inline int __attribute__((always_inline)) S9xGetHdmaPaletteVariantTexturePos(
	uint32 tileAddrDiv8,
	uint8 tilePalVariantKey,
	int paletteShift,
	uint32 paletteFrameValue,
	uint8 *pCache,
	uint16 *screenColors)
{
	S9xResetHdmaPaletteVariantCache();

	// tile + palette -> palette state -> bucket number
	//
	// tile's address into the upper bits (13 bits), palette-variant key into the low 7 bits;
	// XOR id with palette content stamp;
	// shift-XOR, multiply by an odd constant, shift-XOR again
	const uint32 tilePalKey = ((tileAddrDiv8 & 0x1FFF) << 7) | (tilePalVariantKey & 0x7F);
	uint32 hash = tilePalKey ^ paletteFrameValue;
	hash ^= hash >> 16;
	hash *= 0x7feb352d;
	hash ^= hash >> 15;

	// Linear probing: start at the hashed bucket and walk forward,
	// looking for our entry or the first free slot. 
	// The 16-probe cap is a heuristic tuned against HDMA-heavy test games, where most exit in ~1 probe
	int insertIndex = -1;
	for (int probe = 0; probe < HDMA_PALETTE_VARIANT_CACHE_PROBES; probe++)
	{
		const int idx = (hash + probe) & (HDMA_PALETTE_VARIANT_CACHE_SIZE - 1);
		SHDMAPaletteVariantCacheEntry *entry = &hdmaPaletteVariantCache[idx];

		// slot is empty -> decode
		if (entry->generation != hdmaPaletteVariantCacheGeneration)
		{
			insertIndex = idx;
			break;
		}

		// cache hit
		if (entry->tilePalKey == tilePalKey && entry->paletteFrame == paletteFrameValue)
			return entry->texturePos;
	}

	uint16 texturePos = S9xGetNextHdmaPaletteVariantTexturePos();
	cache3dsCacheSnesTileToTexturePosition(pCache, screenColors, texturePos);

	if (insertIndex >= 0)
	{
		SHDMAPaletteVariantCacheEntry *entry = &hdmaPaletteVariantCache[insertIndex];
		entry->tilePalKey = tilePalKey;
		entry->paletteFrame = paletteFrameValue;
		entry->texturePos = texturePos;
		entry->generation = hdmaPaletteVariantCacheGeneration;
	}

	return texturePos;
}

inline void __attribute__((always_inline)) S9xAddVerticalSection(VERTICAL_SECTION_ID id, u16 idx, u16 y0, u16 y1, DrawableSectionValue value, DrawableSectionRenderState state) {
	DrawableVerticalSection *section = &drawableVerticalSections[id][idx];

	section->startY = y0;
	section->endY = y1;
	section->value = value;
	section->state = state;
}

//-----------------------------------------------------------
// Update and commit the sub/main backdrop
// minor performance improvement by merging sections with same color to reduce draw calls
//-----------------------------------------------------------

// The SNES doesn't halve over the sub backdrop, so it needs its own pass unless it's black.
inline bool S9xSubBackdropMarked() {
	if (!(GFX.r2131 & 0x40) || !(GFX.r2130 & 2) || PPU.BGMode == 5 || PPU.BGMode == 6 || GFX.Pseudo)
		return false;

	for (int i = 0; i < IPPU.FixedColorSections.Count; i++) {
		if (IPPU.FixedColorSections.Section[i].Value != 0xff)
			return true;
	}

	return false;
}

inline void S9xUpdateBackdropSections(bool fixedColor, bool onSub, int depth) {
	VerticalSections *verticalSections = fixedColor ? &IPPU.FixedColorSections : &IPPU.BackdropColorSections;

	if (!verticalSections->Count)
		return;

	VERTICAL_SECTION_ID id = onSub ? VS_BACKDROP_SUB : VS_BACKDROP_MAIN;

	u16 count = drawableSectionCount[id];

	DrawableVerticalSection *prevSection = count > 0
		? &drawableVerticalSections[id][count - 1]
		: NULL;

	bool skipBackdropValue = !fixedColor && (GFX.r2130 & 0xc0) == 0xc0;
	bool marked = onSub && S9xSubBackdropMarked();

	if (marked)
		depth = ALPHA_1_0;

	DrawableSectionValue value;
	DrawableSectionRenderState state;

	value.v2 = (u32)depth;
	state.alphaBlending = ALPHA_BLENDING_DISABLED;
	state.textureEnv = TEX_ENV_REPLACE_COLOR;

	for (int i = 0; i < verticalSections->Count; i++)
	{
		VerticalSection *section = &verticalSections->Section[i];

		if (!fixedColor)
		{
			// BackdropColorSections: RGB5551 -> RGBA8
			u32 raw = !skipBackdropValue ? section->Value : 0;
			value.color = raw ?
				((raw & (0x1F << 11)) << 16) |
				((raw & (0x1F << 6)) << 13) |
				((raw & (0x1F << 1)) << 10) | 0xFF : 0xFF;
		}
		else
		{
			// FixedColorSections: already RGBA8
			// Transparent fix: clear subscreen backdrop when fixed color is default black.
			// Prevents ugly dark tint with div/2 blending.
			// (Chrono Trigger Leene Square, Secret of Mana grass)
			// A marked backdrop is never halved, and must not fall into the halved pass.
			if (section->Value == 0xff && !marked)
			{
				value.color = 0;
				value.v2 = depth & 0xfff;
			}
			else
			{
				value.color = section->Value;
				value.v2 = (u32)depth;
			}
		}

		if (prevSection && value.packed == prevSection->value.packed) {
			prevSection->endY = section->EndY;
		} else
		{
			S9xAddVerticalSection(id, drawableSectionCount[id]++,  section->StartY, section->EndY, value, state);
			prevSection = &drawableVerticalSections[id][drawableSectionCount[id] - 1];
		}
	}
}

void S9xCommitBackdropSections() {
	// when the backdrop layer is toggled off, repaint the whole target black.
	// A full-screen fill guarantees no stale pixels remain.
	// A fully blanked frame has no sections, so it needs the fill here.
	bool blankedWithBackdropOff = !settings3DS.LayerEnabled[LAYER_BACKDROP] && !drawableSectionCount[VS_BACKDROP_MAIN];

	if (!LAYER_BUILD_ENABLED(LAYER_BACKDROP) || blankedWithBackdropOff) {
		for (int i = VS_BACKDROP_SUB; i <= VS_BACKDROP_MAIN; i++) {
			bool sub = i == VS_BACKDROP_SUB;
			gpu3dsAddRectangleVertexes(0, 0, GPU3DSExt.renderWidth, PPU.ScreenHeight, 0xFF);
			gpu3dsCommitLayerSection(VBO_SCENE_RECT, LAYER_BACKDROP, &renderState, sub);
			drawableSectionCount[i] = 0;
		}
		return;
	}

	for (int i = VS_BACKDROP_SUB; i <= VS_BACKDROP_MAIN; i++) {
		if (!drawableSectionCount[i])
			continue;

		bool sub = i == VS_BACKDROP_SUB;

		for (int j = 0; j < drawableSectionCount[i]; j++)
		{
			DrawableVerticalSection *section = &drawableVerticalSections[i][j];

			gpu3dsAddRectangleVertexes(0, section->startY + (int)section->value.v2, GPU3DSExt.renderWidth, section->endY + 1 + (int)section->value.v2, section->value.color);
		}

		gpu3dsCommitLayerSection(VBO_SCENE_RECT, LAYER_BACKDROP, &renderState, sub);

		drawableSectionCount[i] = 0;
	}
}


//-------------------------------------------------------------------
// Convert tile to 8-bit.
//-------------------------------------------------------------------
uint8 S9xConvertTileTo8Bit (uint8 *pCache, uint32 TileAddr)
{
    //printf ("Tile Addr: %04x\n", TileAddr);
    uint8 *tp = &Memory.VRAM[TileAddr];
    uint32 *p = (uint32 *) pCache;
    uint32 non_zero = 0;
    uint8 line;

    switch (BG.BitShift)
    {
    case 8:
		for (line = 8; line != 0; line--, tp += 2)
		{
			uint32 p1 = 0;
			uint32 p2 = 0;
			uint8 pix;

			if ((pix = *(tp + 0)))
			{
				p1 |= odd_high[0][pix >> 4];
				p2 |= odd_low[0][pix & 0xf];
			}
			if ((pix = *(tp + 1)))
			{
				p1 |= even_high[0][pix >> 4];
				p2 |= even_low[0][pix & 0xf];
			}
			if ((pix = *(tp + 16)))
			{
				p1 |= odd_high[1][pix >> 4];
				p2 |= odd_low[1][pix & 0xf];
			}
			if ((pix = *(tp + 17)))
			{
				p1 |= even_high[1][pix >> 4];
				p2 |= even_low[1][pix & 0xf];
			}
			if ((pix = *(tp + 32)))
			{
				p1 |= odd_high[2][pix >> 4];
				p2 |= odd_low[2][pix & 0xf];
			}
			if ((pix = *(tp + 33)))
			{
				p1 |= even_high[2][pix >> 4];
				p2 |= even_low[2][pix & 0xf];
			}
			if ((pix = *(tp + 48)))
			{
				p1 |= odd_high[3][pix >> 4];
				p2 |= odd_low[3][pix & 0xf];
			}
			if ((pix = *(tp + 49)))
			{
				p1 |= even_high[3][pix >> 4];
				p2 |= even_low[3][pix & 0xf];
			}
			*p++ = p1;
			*p++ = p2;
			non_zero |= p1 | p2;
		}
		break;

    case 4:
		for (line = 8; line != 0; line--, tp += 2)
		{
			uint32 p1 = 0;
			uint32 p2 = 0;
			uint8 pix;
			if ((pix = *(tp + 0)))
			{
				p1 |= odd_high[0][pix >> 4];
				p2 |= odd_low[0][pix & 0xf];
			}
			if ((pix = *(tp + 1)))
			{
				p1 |= even_high[0][pix >> 4];
				p2 |= even_low[0][pix & 0xf];
			}
			if ((pix = *(tp + 16)))
			{
				p1 |= odd_high[1][pix >> 4];
				p2 |= odd_low[1][pix & 0xf];
			}
			if ((pix = *(tp + 17)))
			{
				p1 |= even_high[1][pix >> 4];
				p2 |= even_low[1][pix & 0xf];
			}
			*p++ = p1;
			*p++ = p2;
			non_zero |= p1 | p2;
		}
		break;

    case 2:
		for (line = 8; line != 0; line--, tp += 2)
		{
			uint32 p1 = 0;
			uint32 p2 = 0;
			uint8 pix;
			if ((pix = *(tp + 0)))
			{
				p1 |= odd_high[0][pix >> 4];
				p2 |= odd_low[0][pix & 0xf];
			}
			if ((pix = *(tp + 1)))
			{
				p1 |= even_high[0][pix >> 4];
				p2 |= even_low[0][pix & 0xf];
			}
			*p++ = p1;
			*p++ = p2;
			non_zero |= p1 | p2;
		}
		break;
    }
    return (non_zero ? TRUE : BLANK_TILE);
}



uint8 stencilFunc[128][4]
{
    { GPU_ALWAYS,   0x00, 0x00 },    // 212e/f:0 | W1 Inv:0 Ena:0 | W2 Inv:0 Ena:0 | Logic = OR   (idx: 0)
    { GPU_ALWAYS,   0x00, 0x00 },    // 212e/f:0 | W1 Inv:0 Ena:0 | W2 Inv:0 Ena:0 | Logic = AND  (idx: 1)
    { GPU_ALWAYS,   0x00, 0x00 },    // 212e/f:0 | W1 Inv:0 Ena:0 | W2 Inv:0 Ena:0 | Logic = XOR  (idx: 2)
    { GPU_ALWAYS,   0x00, 0x00 },    // 212e/f:0 | W1 Inv:0 Ena:0 | W2 Inv:0 Ena:0 | Logic = XNOR (idx: 3)
    { GPU_ALWAYS,   0x00, 0x00 },    // 212e/f:0 | W1 Inv:1 Ena:0 | W2 Inv:0 Ena:0 | Logic = OR   (idx: 4)
    { GPU_ALWAYS,   0x00, 0x00 },    // 212e/f:0 | W1 Inv:1 Ena:0 | W2 Inv:0 Ena:0 | Logic = AND  (idx: 5)
    { GPU_ALWAYS,   0x00, 0x00 },    // 212e/f:0 | W1 Inv:1 Ena:0 | W2 Inv:0 Ena:0 | Logic = XOR  (idx: 6)
    { GPU_ALWAYS,   0x00, 0x00 },    // 212e/f:0 | W1 Inv:1 Ena:0 | W2 Inv:0 Ena:0 | Logic = XNOR (idx: 7)
    { GPU_ALWAYS,   0x00, 0x00 },    // 212e/f:0 | W1 Inv:0 Ena:1 | W2 Inv:0 Ena:0 | Logic = OR   (idx: 8)
    { GPU_ALWAYS,   0x00, 0x00 },    // 212e/f:0 | W1 Inv:0 Ena:1 | W2 Inv:0 Ena:0 | Logic = AND  (idx: 9)
    { GPU_ALWAYS,   0x00, 0x00 },    // 212e/f:0 | W1 Inv:0 Ena:1 | W2 Inv:0 Ena:0 | Logic = XOR  (idx: 10)
    { GPU_ALWAYS,   0x00, 0x00 },    // 212e/f:0 | W1 Inv:0 Ena:1 | W2 Inv:0 Ena:0 | Logic = XNOR (idx: 11)
    { GPU_ALWAYS,   0x00, 0x00 },    // 212e/f:0 | W1 Inv:1 Ena:1 | W2 Inv:0 Ena:0 | Logic = OR   (idx: 12)
    { GPU_ALWAYS,   0x00, 0x00 },    // 212e/f:0 | W1 Inv:1 Ena:1 | W2 Inv:0 Ena:0 | Logic = AND  (idx: 13)
    { GPU_ALWAYS,   0x00, 0x00 },    // 212e/f:0 | W1 Inv:1 Ena:1 | W2 Inv:0 Ena:0 | Logic = XOR  (idx: 14)
    { GPU_ALWAYS,   0x00, 0x00 },    // 212e/f:0 | W1 Inv:1 Ena:1 | W2 Inv:0 Ena:0 | Logic = XNOR (idx: 15)
    { GPU_ALWAYS,   0x00, 0x00 },    // 212e/f:0 | W1 Inv:0 Ena:0 | W2 Inv:1 Ena:0 | Logic = OR   (idx: 16)
    { GPU_ALWAYS,   0x00, 0x00 },    // 212e/f:0 | W1 Inv:0 Ena:0 | W2 Inv:1 Ena:0 | Logic = AND  (idx: 17)
    { GPU_ALWAYS,   0x00, 0x00 },    // 212e/f:0 | W1 Inv:0 Ena:0 | W2 Inv:1 Ena:0 | Logic = XOR  (idx: 18)
    { GPU_ALWAYS,   0x00, 0x00 },    // 212e/f:0 | W1 Inv:0 Ena:0 | W2 Inv:1 Ena:0 | Logic = XNOR (idx: 19)
    { GPU_ALWAYS,   0x00, 0x00 },    // 212e/f:0 | W1 Inv:1 Ena:0 | W2 Inv:1 Ena:0 | Logic = OR   (idx: 20)
    { GPU_ALWAYS,   0x00, 0x00 },    // 212e/f:0 | W1 Inv:1 Ena:0 | W2 Inv:1 Ena:0 | Logic = AND  (idx: 21)
    { GPU_ALWAYS,   0x00, 0x00 },    // 212e/f:0 | W1 Inv:1 Ena:0 | W2 Inv:1 Ena:0 | Logic = XOR  (idx: 22)
    { GPU_ALWAYS,   0x00, 0x00 },    // 212e/f:0 | W1 Inv:1 Ena:0 | W2 Inv:1 Ena:0 | Logic = XNOR (idx: 23)
    { GPU_ALWAYS,   0x00, 0x00 },    // 212e/f:0 | W1 Inv:0 Ena:1 | W2 Inv:1 Ena:0 | Logic = OR   (idx: 24)
    { GPU_ALWAYS,   0x00, 0x00 },    // 212e/f:0 | W1 Inv:0 Ena:1 | W2 Inv:1 Ena:0 | Logic = AND  (idx: 25)
    { GPU_ALWAYS,   0x00, 0x00 },    // 212e/f:0 | W1 Inv:0 Ena:1 | W2 Inv:1 Ena:0 | Logic = XOR  (idx: 26)
    { GPU_ALWAYS,   0x00, 0x00 },    // 212e/f:0 | W1 Inv:0 Ena:1 | W2 Inv:1 Ena:0 | Logic = XNOR (idx: 27)
    { GPU_ALWAYS,   0x00, 0x00 },    // 212e/f:0 | W1 Inv:1 Ena:1 | W2 Inv:1 Ena:0 | Logic = OR   (idx: 28)
    { GPU_ALWAYS,   0x00, 0x00 },    // 212e/f:0 | W1 Inv:1 Ena:1 | W2 Inv:1 Ena:0 | Logic = AND  (idx: 29)
    { GPU_ALWAYS,   0x00, 0x00 },    // 212e/f:0 | W1 Inv:1 Ena:1 | W2 Inv:1 Ena:0 | Logic = XOR  (idx: 30)
    { GPU_ALWAYS,   0x00, 0x00 },    // 212e/f:0 | W1 Inv:1 Ena:1 | W2 Inv:1 Ena:0 | Logic = XNOR (idx: 31)
    { GPU_ALWAYS,   0x00, 0x00 },    // 212e/f:0 | W1 Inv:0 Ena:0 | W2 Inv:0 Ena:1 | Logic = OR   (idx: 32)
    { GPU_ALWAYS,   0x00, 0x00 },    // 212e/f:0 | W1 Inv:0 Ena:0 | W2 Inv:0 Ena:1 | Logic = AND  (idx: 33)
    { GPU_ALWAYS,   0x00, 0x00 },    // 212e/f:0 | W1 Inv:0 Ena:0 | W2 Inv:0 Ena:1 | Logic = XOR  (idx: 34)
    { GPU_ALWAYS,   0x00, 0x00 },    // 212e/f:0 | W1 Inv:0 Ena:0 | W2 Inv:0 Ena:1 | Logic = XNOR (idx: 35)
    { GPU_ALWAYS,   0x00, 0x00 },    // 212e/f:0 | W1 Inv:1 Ena:0 | W2 Inv:0 Ena:1 | Logic = OR   (idx: 36)
    { GPU_ALWAYS,   0x00, 0x00 },    // 212e/f:0 | W1 Inv:1 Ena:0 | W2 Inv:0 Ena:1 | Logic = AND  (idx: 37)
    { GPU_ALWAYS,   0x00, 0x00 },    // 212e/f:0 | W1 Inv:1 Ena:0 | W2 Inv:0 Ena:1 | Logic = XOR  (idx: 38)
    { GPU_ALWAYS,   0x00, 0x00 },    // 212e/f:0 | W1 Inv:1 Ena:0 | W2 Inv:0 Ena:1 | Logic = XNOR (idx: 39)
    { GPU_ALWAYS,   0x00, 0x00 },    // 212e/f:0 | W1 Inv:0 Ena:1 | W2 Inv:0 Ena:1 | Logic = OR   (idx: 40)
    { GPU_ALWAYS,   0x00, 0x00 },    // 212e/f:0 | W1 Inv:0 Ena:1 | W2 Inv:0 Ena:1 | Logic = AND  (idx: 41)
    { GPU_ALWAYS,   0x00, 0x00 },    // 212e/f:0 | W1 Inv:0 Ena:1 | W2 Inv:0 Ena:1 | Logic = XOR  (idx: 42)
    { GPU_ALWAYS,   0x00, 0x00 },    // 212e/f:0 | W1 Inv:0 Ena:1 | W2 Inv:0 Ena:1 | Logic = XNOR (idx: 43)
    { GPU_ALWAYS,   0x00, 0x00 },    // 212e/f:0 | W1 Inv:1 Ena:1 | W2 Inv:0 Ena:1 | Logic = OR   (idx: 44)
    { GPU_ALWAYS,   0x00, 0x00 },    // 212e/f:0 | W1 Inv:1 Ena:1 | W2 Inv:0 Ena:1 | Logic = AND  (idx: 45)
    { GPU_ALWAYS,   0x00, 0x00 },    // 212e/f:0 | W1 Inv:1 Ena:1 | W2 Inv:0 Ena:1 | Logic = XOR  (idx: 46)
    { GPU_ALWAYS,   0x00, 0x00 },    // 212e/f:0 | W1 Inv:1 Ena:1 | W2 Inv:0 Ena:1 | Logic = XNOR (idx: 47)
    { GPU_ALWAYS,   0x00, 0x00 },    // 212e/f:0 | W1 Inv:0 Ena:0 | W2 Inv:1 Ena:1 | Logic = OR   (idx: 48)
    { GPU_ALWAYS,   0x00, 0x00 },    // 212e/f:0 | W1 Inv:0 Ena:0 | W2 Inv:1 Ena:1 | Logic = AND  (idx: 49)
    { GPU_ALWAYS,   0x00, 0x00 },    // 212e/f:0 | W1 Inv:0 Ena:0 | W2 Inv:1 Ena:1 | Logic = XOR  (idx: 50)
    { GPU_ALWAYS,   0x00, 0x00 },    // 212e/f:0 | W1 Inv:0 Ena:0 | W2 Inv:1 Ena:1 | Logic = XNOR (idx: 51)
    { GPU_ALWAYS,   0x00, 0x00 },    // 212e/f:0 | W1 Inv:1 Ena:0 | W2 Inv:1 Ena:1 | Logic = OR   (idx: 52)
    { GPU_ALWAYS,   0x00, 0x00 },    // 212e/f:0 | W1 Inv:1 Ena:0 | W2 Inv:1 Ena:1 | Logic = AND  (idx: 53)
    { GPU_ALWAYS,   0x00, 0x00 },    // 212e/f:0 | W1 Inv:1 Ena:0 | W2 Inv:1 Ena:1 | Logic = XOR  (idx: 54)
    { GPU_ALWAYS,   0x00, 0x00 },    // 212e/f:0 | W1 Inv:1 Ena:0 | W2 Inv:1 Ena:1 | Logic = XNOR (idx: 55)
    { GPU_ALWAYS,   0x00, 0x00 },    // 212e/f:0 | W1 Inv:0 Ena:1 | W2 Inv:1 Ena:1 | Logic = OR   (idx: 56)
    { GPU_ALWAYS,   0x00, 0x00 },    // 212e/f:0 | W1 Inv:0 Ena:1 | W2 Inv:1 Ena:1 | Logic = AND  (idx: 57)
    { GPU_ALWAYS,   0x00, 0x00 },    // 212e/f:0 | W1 Inv:0 Ena:1 | W2 Inv:1 Ena:1 | Logic = XOR  (idx: 58)
    { GPU_ALWAYS,   0x00, 0x00 },    // 212e/f:0 | W1 Inv:0 Ena:1 | W2 Inv:1 Ena:1 | Logic = XNOR (idx: 59)
    { GPU_ALWAYS,   0x00, 0x00 },    // 212e/f:0 | W1 Inv:1 Ena:1 | W2 Inv:1 Ena:1 | Logic = OR   (idx: 60)
    { GPU_ALWAYS,   0x00, 0x00 },    // 212e/f:0 | W1 Inv:1 Ena:1 | W2 Inv:1 Ena:1 | Logic = AND  (idx: 61)
    { GPU_ALWAYS,   0x00, 0x00 },    // 212e/f:0 | W1 Inv:1 Ena:1 | W2 Inv:1 Ena:1 | Logic = XOR  (idx: 62)
    { GPU_ALWAYS,   0x00, 0x00 },    // 212e/f:0 | W1 Inv:1 Ena:1 | W2 Inv:1 Ena:1 | Logic = XNOR (idx: 63)
    { GPU_ALWAYS,   0x00, 0x00 },    // 212e/f:1 | W1 Inv:0 Ena:0 | W2 Inv:0 Ena:0 | Logic = OR   (idx: 64)
    { GPU_ALWAYS,   0x00, 0x00 },    // 212e/f:1 | W1 Inv:0 Ena:0 | W2 Inv:0 Ena:0 | Logic = AND  (idx: 65)
    { GPU_ALWAYS,   0x00, 0x00 },    // 212e/f:1 | W1 Inv:0 Ena:0 | W2 Inv:0 Ena:0 | Logic = XOR  (idx: 66)
    { GPU_ALWAYS,   0x00, 0x00 },    // 212e/f:1 | W1 Inv:0 Ena:0 | W2 Inv:0 Ena:0 | Logic = XNOR (idx: 67)
    { GPU_ALWAYS,   0x00, 0x00 },    // 212e/f:1 | W1 Inv:1 Ena:0 | W2 Inv:0 Ena:0 | Logic = OR   (idx: 68)
    { GPU_ALWAYS,   0x00, 0x00 },    // 212e/f:1 | W1 Inv:1 Ena:0 | W2 Inv:0 Ena:0 | Logic = AND  (idx: 69)
    { GPU_ALWAYS,   0x00, 0x00 },    // 212e/f:1 | W1 Inv:1 Ena:0 | W2 Inv:0 Ena:0 | Logic = XOR  (idx: 70)
    { GPU_ALWAYS,   0x00, 0x00 },    // 212e/f:1 | W1 Inv:1 Ena:0 | W2 Inv:0 Ena:0 | Logic = XNOR (idx: 71)
    { GPU_EQUAL,    0x00, 0x01 },    // 212e/f:1 | W1 Inv:0 Ena:1 | W2 Inv:0 Ena:0 | Logic = OR   (idx: 72)
    { GPU_EQUAL,    0x00, 0x01 },    // 212e/f:1 | W1 Inv:0 Ena:1 | W2 Inv:0 Ena:0 | Logic = AND  (idx: 73)
    { GPU_EQUAL,    0x00, 0x01 },    // 212e/f:1 | W1 Inv:0 Ena:1 | W2 Inv:0 Ena:0 | Logic = XOR  (idx: 74)
    { GPU_EQUAL,    0x00, 0x01 },    // 212e/f:1 | W1 Inv:0 Ena:1 | W2 Inv:0 Ena:0 | Logic = XNOR (idx: 75)
    { GPU_EQUAL,    0x01, 0x01 },    // 212e/f:1 | W1 Inv:1 Ena:1 | W2 Inv:0 Ena:0 | Logic = OR   (idx: 76)
    { GPU_EQUAL,    0x01, 0x01 },    // 212e/f:1 | W1 Inv:1 Ena:1 | W2 Inv:0 Ena:0 | Logic = AND  (idx: 77)
    { GPU_EQUAL,    0x01, 0x01 },    // 212e/f:1 | W1 Inv:1 Ena:1 | W2 Inv:0 Ena:0 | Logic = XOR  (idx: 78)
    { GPU_EQUAL,    0x01, 0x01 },    // 212e/f:1 | W1 Inv:1 Ena:1 | W2 Inv:0 Ena:0 | Logic = XNOR (idx: 79)
    { GPU_ALWAYS,   0x00, 0x00 },    // 212e/f:1 | W1 Inv:0 Ena:0 | W2 Inv:1 Ena:0 | Logic = OR   (idx: 80)
    { GPU_ALWAYS,   0x00, 0x00 },    // 212e/f:1 | W1 Inv:0 Ena:0 | W2 Inv:1 Ena:0 | Logic = AND  (idx: 81)
    { GPU_ALWAYS,   0x00, 0x00 },    // 212e/f:1 | W1 Inv:0 Ena:0 | W2 Inv:1 Ena:0 | Logic = XOR  (idx: 82)
    { GPU_ALWAYS,   0x00, 0x00 },    // 212e/f:1 | W1 Inv:0 Ena:0 | W2 Inv:1 Ena:0 | Logic = XNOR (idx: 83)
    { GPU_ALWAYS,   0x00, 0x00 },    // 212e/f:1 | W1 Inv:1 Ena:0 | W2 Inv:1 Ena:0 | Logic = OR   (idx: 84)
    { GPU_ALWAYS,   0x00, 0x00 },    // 212e/f:1 | W1 Inv:1 Ena:0 | W2 Inv:1 Ena:0 | Logic = AND  (idx: 85)
    { GPU_ALWAYS,   0x00, 0x00 },    // 212e/f:1 | W1 Inv:1 Ena:0 | W2 Inv:1 Ena:0 | Logic = XOR  (idx: 86)
    { GPU_ALWAYS,   0x00, 0x00 },    // 212e/f:1 | W1 Inv:1 Ena:0 | W2 Inv:1 Ena:0 | Logic = XNOR (idx: 87)
    { GPU_EQUAL,    0x00, 0x01 },    // 212e/f:1 | W1 Inv:0 Ena:1 | W2 Inv:1 Ena:0 | Logic = OR   (idx: 88)
    { GPU_EQUAL,    0x00, 0x01 },    // 212e/f:1 | W1 Inv:0 Ena:1 | W2 Inv:1 Ena:0 | Logic = AND  (idx: 89)
    { GPU_EQUAL,    0x00, 0x01 },    // 212e/f:1 | W1 Inv:0 Ena:1 | W2 Inv:1 Ena:0 | Logic = XOR  (idx: 90)
    { GPU_EQUAL,    0x00, 0x01 },    // 212e/f:1 | W1 Inv:0 Ena:1 | W2 Inv:1 Ena:0 | Logic = XNOR (idx: 91)
    { GPU_EQUAL,    0x01, 0x01 },    // 212e/f:1 | W1 Inv:1 Ena:1 | W2 Inv:1 Ena:0 | Logic = OR   (idx: 92)
    { GPU_EQUAL,    0x01, 0x01 },    // 212e/f:1 | W1 Inv:1 Ena:1 | W2 Inv:1 Ena:0 | Logic = AND  (idx: 93)
    { GPU_EQUAL,    0x01, 0x01 },    // 212e/f:1 | W1 Inv:1 Ena:1 | W2 Inv:1 Ena:0 | Logic = XOR  (idx: 94)
    { GPU_EQUAL,    0x01, 0x01 },    // 212e/f:1 | W1 Inv:1 Ena:1 | W2 Inv:1 Ena:0 | Logic = XNOR (idx: 95)
    { GPU_EQUAL,    0x00, 0x02 },    // 212e/f:1 | W1 Inv:0 Ena:0 | W2 Inv:0 Ena:1 | Logic = OR   (idx: 96)
    { GPU_EQUAL,    0x00, 0x02 },    // 212e/f:1 | W1 Inv:0 Ena:0 | W2 Inv:0 Ena:1 | Logic = AND  (idx: 97)
    { GPU_EQUAL,    0x00, 0x02 },    // 212e/f:1 | W1 Inv:0 Ena:0 | W2 Inv:0 Ena:1 | Logic = XOR  (idx: 98)
    { GPU_EQUAL,    0x00, 0x02 },    // 212e/f:1 | W1 Inv:0 Ena:0 | W2 Inv:0 Ena:1 | Logic = XNOR (idx: 99)
    { GPU_EQUAL,    0x00, 0x02 },    // 212e/f:1 | W1 Inv:1 Ena:0 | W2 Inv:0 Ena:1 | Logic = OR   (idx: 100)
    { GPU_EQUAL,    0x00, 0x02 },    // 212e/f:1 | W1 Inv:1 Ena:0 | W2 Inv:0 Ena:1 | Logic = AND  (idx: 101)
    { GPU_EQUAL,    0x00, 0x02 },    // 212e/f:1 | W1 Inv:1 Ena:0 | W2 Inv:0 Ena:1 | Logic = XOR  (idx: 102)
    { GPU_EQUAL,    0x00, 0x02 },    // 212e/f:1 | W1 Inv:1 Ena:0 | W2 Inv:0 Ena:1 | Logic = XNOR (idx: 103)
    { GPU_EQUAL,    0x00, 0x03 },    // 212e/f:1 | W1 Inv:0 Ena:1 | W2 Inv:0 Ena:1 | Logic = OR   (idx: 104)
    { GPU_NOTEQUAL, 0x03, 0x03 },    // 212e/f:1 | W1 Inv:0 Ena:1 | W2 Inv:0 Ena:1 | Logic = AND  (idx: 105)
    { GPU_NOTEQUAL, 0x04, 0x04 },    // 212e/f:1 | W1 Inv:0 Ena:1 | W2 Inv:0 Ena:1 | Logic = XOR  (idx: 106)
    { GPU_NOTEQUAL, 0x00, 0x04 },    // 212e/f:1 | W1 Inv:0 Ena:1 | W2 Inv:0 Ena:1 | Logic = XNOR (idx: 107)
    { GPU_EQUAL,    0x01, 0x03 },    // 212e/f:1 | W1 Inv:1 Ena:1 | W2 Inv:0 Ena:1 | Logic = OR   (idx: 108)
    { GPU_NOTEQUAL, 0x02, 0x03 },    // 212e/f:1 | W1 Inv:1 Ena:1 | W2 Inv:0 Ena:1 | Logic = AND  (idx: 109)
    { GPU_NOTEQUAL, 0x00, 0x04 },    // 212e/f:1 | W1 Inv:1 Ena:1 | W2 Inv:0 Ena:1 | Logic = XOR  (idx: 110)
    { GPU_NOTEQUAL, 0x04, 0x04 },    // 212e/f:1 | W1 Inv:1 Ena:1 | W2 Inv:0 Ena:1 | Logic = XNOR (idx: 111)
    { GPU_EQUAL,    0x02, 0x02 },    // 212e/f:1 | W1 Inv:0 Ena:0 | W2 Inv:1 Ena:1 | Logic = OR   (idx: 112)
    { GPU_EQUAL,    0x02, 0x02 },    // 212e/f:1 | W1 Inv:0 Ena:0 | W2 Inv:1 Ena:1 | Logic = AND  (idx: 113)
    { GPU_EQUAL,    0x02, 0x02 },    // 212e/f:1 | W1 Inv:0 Ena:0 | W2 Inv:1 Ena:1 | Logic = XOR  (idx: 114)
    { GPU_EQUAL,    0x02, 0x02 },    // 212e/f:1 | W1 Inv:0 Ena:0 | W2 Inv:1 Ena:1 | Logic = XNOR (idx: 115)
    { GPU_EQUAL,    0x02, 0x02 },    // 212e/f:1 | W1 Inv:1 Ena:0 | W2 Inv:1 Ena:1 | Logic = OR   (idx: 116)
    { GPU_EQUAL,    0x02, 0x02 },    // 212e/f:1 | W1 Inv:1 Ena:0 | W2 Inv:1 Ena:1 | Logic = AND  (idx: 117)
    { GPU_EQUAL,    0x02, 0x02 },    // 212e/f:1 | W1 Inv:1 Ena:0 | W2 Inv:1 Ena:1 | Logic = XOR  (idx: 118)
    { GPU_EQUAL,    0x02, 0x02 },    // 212e/f:1 | W1 Inv:1 Ena:0 | W2 Inv:1 Ena:1 | Logic = XNOR (idx: 119)
    { GPU_EQUAL,    0x02, 0x03 },    // 212e/f:1 | W1 Inv:0 Ena:1 | W2 Inv:1 Ena:1 | Logic = OR   (idx: 120)
    { GPU_NOTEQUAL, 0x01, 0x03 },    // 212e/f:1 | W1 Inv:0 Ena:1 | W2 Inv:1 Ena:1 | Logic = AND  (idx: 121)
    { GPU_NOTEQUAL, 0x00, 0x04 },    // 212e/f:1 | W1 Inv:0 Ena:1 | W2 Inv:1 Ena:1 | Logic = XOR  (idx: 122)
    { GPU_NOTEQUAL, 0x04, 0x04 },    // 212e/f:1 | W1 Inv:0 Ena:1 | W2 Inv:1 Ena:1 | Logic = XNOR (idx: 123)
    { GPU_EQUAL,    0x03, 0x03 },    // 212e/f:1 | W1 Inv:1 Ena:1 | W2 Inv:1 Ena:1 | Logic = OR   (idx: 124)
    { GPU_NOTEQUAL, 0x00, 0x03 },    // 212e/f:1 | W1 Inv:1 Ena:1 | W2 Inv:1 Ena:1 | Logic = AND  (idx: 125)
    { GPU_NOTEQUAL, 0x04, 0x04 },    // 212e/f:1 | W1 Inv:1 Ena:1 | W2 Inv:1 Ena:1 | Logic = XOR  (idx: 126)
    { GPU_NOTEQUAL, 0x00, 0x04 },    // 212e/f:1 | W1 Inv:1 Ena:1 | W2 Inv:1 Ena:1 | Logic = XNOR (idx: 127)

};


// Based on the original enumeration:
//    GPU_NEVER    - 0
//    GPU_ALWAYS   - 1
//    GPU_EQUAL    - 2
//    GPU_NOTEQUAL - 3
//
GPU_TESTFUNC inverseFunction[] = { GPU_ALWAYS, GPU_NEVER, GPU_NOTEQUAL, GPU_EQUAL };
const char *funcName[] = { "NVR", "ALW", "EQ ", "NEQ" };

inline u32 S9xComputeAndEnableStencilFunction(int layer, int subscreen)
{
	// Modes 5/6: the main/sub blend replaces the interleaved columns, so $2130 must not mask it.
	if (layer == LAYER_BACKDROP && subscreen == 1 && (PPU.BGMode == 5 || PPU.BGMode == 6))
		return (u32)STENCIL_TEST_DISABLED;

	if (!IPPU.WindowingEnabled)
	{
		if (layer != LAYER_BACKDROP || PPU.BGMode == 5 || PPU.BGMode == 6)
			return (u32)STENCIL_TEST_DISABLED;
		
		if (subscreen == 0 && ((GFX.r2130 & 0xc0) == 0x80 || (GFX.r2130 & 0xc0) == 00))
			return (u32)STENCIL_TEST_ENABLED_WINDOWING_DISABLED;
		
		if (subscreen == 1 && ((GFX.r2130 & 0x30) == 0x10 || (GFX.r2130 & 0x30) == 0x30))
			return (u32)STENCIL_TEST_ENABLED_WINDOWING_DISABLED;
			
		return (u32)STENCIL_TEST_DISABLED;
	}
	
	uint8 windowMaskEnableFlag = (layer == LAYER_BACKDROP) ? 1 : ((Memory.FillRAM[0x212e + subscreen] >> layer) & 1);
	uint32 windowLogic = (uint32)Memory.FillRAM[0x212a] + ((uint32)Memory.FillRAM[0x212b] << 8); 
	windowLogic = (windowLogic >> (layer * 2)) & 0x3;

	uint32 windowEnableInv = (uint32)Memory.FillRAM[0x2123] + ((uint32)Memory.FillRAM[0x2124] << 8) + ((uint32)Memory.FillRAM[0x2125] << 16);
	windowEnableInv = (windowEnableInv >> (layer * 4)) & 0xF;

	int idx = windowMaskEnableFlag << 6 | windowEnableInv << 2 | windowLogic;
	GPU_TESTFUNC func = (GPU_TESTFUNC)stencilFunc[idx][0];

	if (layer == LAYER_BACKDROP)
	{
		if (subscreen == 1)
		{
			switch (GFX.r2130 & 0x30)
			{
				case 0x00:  // never prevent color math 
					func = GPU_ALWAYS;
					break;
				case 0x10:  // prevent color math outside window
					func = inverseFunction[func];
					break;
				case 0x20:  // prevent color math inside window (no change to the original mask)
					break;
				case 0x30: // always prevent color math
					func = GPU_NEVER;
					break;
			}
		}
		else 
		{
			// clip to black
			//
			switch (GFX.r2130 & 0xc0)
			{
				case 0x00:  // never clear to black
					func = GPU_NEVER;
					break;
				case 0x40:  // clear to black outside window (no change to the original mask)
					break;
				case 0x80:  // clear to black inside window 
					func = inverseFunction[func];
					break;
				case 0xc0: // always clear to black
					func = GPU_ALWAYS;
					break;
			}
		}
	}

	if (func == GPU_ALWAYS)
		return (u32)STENCIL_TEST_DISABLED;
		
	u8 ref = stencilFunc[idx][1] << 5;
	u8 inputMask = stencilFunc[idx][2] << 5;
	u8 writeMask = 0;

	return (true | ((func & 7) << 4) | (writeMask << 8) | (ref << 16) | (inputMask << 24));
}


inline void __attribute__((always_inline)) S9xCommitLayerSection(bool reuseVertices, int layer, bool sub) {
	renderState.textureBind = SNES_TILE_CACHE;
	renderState.stencilTest = S9xComputeAndEnableStencilFunction(layer, sub);
	renderState.alphaTest = ALPHA_TEST_NE_ZERO;

	gpu3dsCommitLayerSection(VBO_SCENE_TILE, (LAYER_ID)layer, &renderState, sub, reuseVertices);
}

// highPriority: EXTBG BG2 pass that keeps only pixels with the priority bit set
inline void __attribute__((always_inline)) S9xCommitMode7LayerSection(bool reuseVertices, int layer, bool sub, SGPU_TEXTURE_ID texture, bool highPriority) {
	renderState.textureBind = texture;
	renderState.textureRepeat = PPU.Mode7Repeat == 0 ? SGPU_STATE_ENABLED : SGPU_STATE_DISABLED;
	renderState.stencilTest = S9xComputeAndEnableStencilFunction(layer, sub);
	renderState.alphaTest = ALPHA_TEST_NE_ZERO;
	renderState.textureEnv = highPriority ? TEX_ENV_MODE7_HIGH_PRIORITY : TEX_ENV_REPLACE_TEXTURE0_COLOR_ALPHA;

	gpu3dsCommitLayerSection(VBO_SCENE_MODE7_LINE, (LAYER_ID)layer, &renderState, sub, reuseVertices);
	renderState.textureEnv = TEX_ENV_REPLACE_TEXTURE0_COLOR_ALPHA;
}

//-------------------------------------------------------------------
// Draw a full tile 8xh tile using 3D hardware
//-------------------------------------------------------------------
inline void __attribute__((always_inline)) S9xDrawBGFullTileHardwareInline (
    int tileSize, int tileShift, int paletteShift, int paletteMask, int startPalette, bool directColourMode,
	bool variantPossible,
	int prio, int depth0, int depth1,
	int32 snesTile, int32 screenX, int32 screenY,
	int32 startLine, int32 height, bool stretchedTy)
{
    uint32 TileAddr = BG.TileAddress + ((snesTile & 0x3ff) << tileShift);

	// Bug fix: overflow in Dragon Ball Budoten 3 
	// (this was accidentally removed while optimizing for this 3DS port)
	TileAddr &= 0xff00ffff;		// hope the compiler generates a BIC instruction.

    uint32 TileNumber = TileAddr >> tileShift;
	uint32 tileAddrDiv8 = TileAddr >> 3;
    uint8 *pCache = &BG.Buffer[TileNumber << 6];
	
    if (!BG.Buffered [TileNumber])
    {
	    BG.Buffered[TileNumber] = S9xConvertTileTo8Bit (pCache, TileAddr);
        if (BG.Buffered [TileNumber] == BLANK_TILE)
            return;

		GFX.VRAMPaletteFrame[tileAddrDiv8][0] = 0;
		GFX.VRAMPaletteFrame[tileAddrDiv8][1] = 0;
		GFX.VRAMPaletteFrame[tileAddrDiv8][2] = 0;
		GFX.VRAMPaletteFrame[tileAddrDiv8][3] = 0;
		GFX.VRAMPaletteFrame[tileAddrDiv8][4] = 0;
		GFX.VRAMPaletteFrame[tileAddrDiv8][5] = 0;
		GFX.VRAMPaletteFrame[tileAddrDiv8][6] = 0;
		GFX.VRAMPaletteFrame[tileAddrDiv8][7] = 0;
    }

    if (BG.Buffered [TileNumber] == BLANK_TILE)
	    return;

	uint8 pal = (snesTile >> 10) & paletteMask;
	int texturePos = cache3dsGetTexturePositionFast(tileAddrDiv8, pal);

    uint32 *paletteFrame;
    uint16 *screenColors;

    if (directColourMode)
    {
        if (IPPU.DirectColourMapsNeedRebuild)
            S9xBuildDirectColourMaps ();
				
		paletteFrame = GFX.PaletteFrame;
		screenColors = DirectColourMaps[pal];	
    }
	else 
	{
		if (paletteShift == 2)
        {
            paletteFrame = GFX.PaletteFrame4BG[startPalette >> 5];
        }
        else if (paletteShift == 0)
        {
            paletteFrame = GFX.PaletteFrame256;
            pal = 0;
        }
        else
        {
            paletteFrame = GFX.PaletteFrame;
        }

		screenColors = &IPPU.ScreenColors[(pal << paletteShift) + startPalette];
	}

	if (variantPossible && S9xUseHdmaPaletteVariantPath(paletteShift, startPalette, pal))
    {
		texturePos = S9xGetHdmaPaletteVariantTexturePos(
			tileAddrDiv8,
			S9xGetHdmaPaletteVariantKey(paletteShift, startPalette, pal),
			paletteShift,
			paletteFrame[pal],
			pCache,
			screenColors);
    }
    else if (GFX.VRAMPaletteFrame[tileAddrDiv8][pal] != paletteFrame[pal])
    {
        texturePos = cacheGetSwapTexturePositionForAltFrameFast(tileAddrDiv8, pal);
        GFX.VRAMPaletteFrame[tileAddrDiv8][pal] = paletteFrame[pal];
        cache3dsCacheSnesTileToTexturePosition(pCache, screenColors, texturePos);
    }


	// Render tile
	//
	int hiShift = GPU3DSExt.render2x.enabled ? 1 : 0;
	int x0 = screenX << hiShift;
	int y0 = screenY + (prio == 0 ? depth0 : depth1);
	int x1 = x0 + (8 << hiShift);
	int y1 = y0 + height;

	int tx0 = 0;
	int ty0 = startLine >> 3;
	int tx1 = 8;
	int ty1 = stretchedTy ? (ty0 + 1) : (ty0 + height); // // +1: nearest-neighbour floors all rows to ty0

	gpu3dsAddTileVertexes(
		x0, y0, x1, y1,
		tx0, ty0,
		tx1, ty1, (snesTile & (H_FLIP | V_FLIP)) + texturePos);
}


//-------------------------------------------------------------------
// Draw a hi-res full tile 8xh tile using 3D hardware
//-------------------------------------------------------------------
inline void __attribute__((always_inline)) S9xDrawHiresBGFullTileHardwareInline (
    int tileSize, int tileShift, int paletteShift, int paletteMask, int startPalette, bool directColourMode,
	bool variantPossible,
	int prio, int depth0, int depth1,
	int32 snesTile, int32 screenX, int32 screenY,
	int32 startLine, int32 height, bool stretchedTy)
{
    uint32 TileAddr = BG.TileAddress + ((snesTile & 0x3ff) << tileShift);

	// Bug fix: overflow in Dragon Ball Budoten 3 
	// (this was accidentally removed while optimizing for this 3DS port)
	TileAddr &= 0xff00ffff;		// hope the compiler generates a BIC instruction.

    uint32 TileNumber = TileAddr >> tileShift;
	uint32 tileAddrDiv8 = TileAddr >> 3;
    uint8 *pCache = &BG.Buffer[TileNumber << 6];

    if (!BG.Buffered [TileNumber])
    {
	    BG.Buffered[TileNumber] = S9xConvertTileTo8Bit (pCache, TileAddr);
        if (BG.Buffered [TileNumber] == BLANK_TILE)
            return;

		GFX.VRAMPaletteFrame[tileAddrDiv8][0] = 0;
		GFX.VRAMPaletteFrame[tileAddrDiv8][1] = 0;
		GFX.VRAMPaletteFrame[tileAddrDiv8][2] = 0;
		GFX.VRAMPaletteFrame[tileAddrDiv8][3] = 0;
		GFX.VRAMPaletteFrame[tileAddrDiv8][4] = 0;
		GFX.VRAMPaletteFrame[tileAddrDiv8][5] = 0;
		GFX.VRAMPaletteFrame[tileAddrDiv8][6] = 0;
		GFX.VRAMPaletteFrame[tileAddrDiv8][7] = 0;
    }

    if (BG.Buffered [TileNumber] == BLANK_TILE)
	    return;
		
	uint8 pal = (snesTile >> 10) & paletteMask;
	int texturePos = cache3dsGetTexturePositionFast(tileAddrDiv8, pal);
    
    uint32 *paletteFrame;
    uint16 *screenColors;
	
	if (directColourMode)
    {
        if (IPPU.DirectColourMapsNeedRebuild)
            S9xBuildDirectColourMaps ();
			
		// GFX.ScreenColors = DirectColourMaps [pal];
        screenColors = DirectColourMaps[pal];
        paletteFrame = GFX.PaletteFrame;
	}
	else 
	{
		if (paletteShift == 2)
        {
            paletteFrame = GFX.PaletteFrame4BG[startPalette >> 5];
        }
        else if (paletteShift == 0)
        {
            paletteFrame = GFX.PaletteFrame256;
            pal = 0;
        }
        else
        {
            paletteFrame = GFX.PaletteFrame;
        }

		screenColors = &IPPU.ScreenColors[(pal << paletteShift) + startPalette];
	}

	if (variantPossible && S9xUseHdmaPaletteVariantPath(paletteShift, startPalette, pal))
    {
		texturePos = S9xGetHdmaPaletteVariantTexturePos(
			tileAddrDiv8,
			S9xGetHdmaPaletteVariantKey(paletteShift, startPalette, pal),
			paletteShift,
			paletteFrame[pal],
			pCache,
			screenColors);
    }
    else if (GFX.VRAMPaletteFrame[tileAddrDiv8][pal] != paletteFrame[pal])
    {
        texturePos = cacheGetSwapTexturePositionForAltFrameFast(tileAddrDiv8, pal);
        GFX.VRAMPaletteFrame[tileAddrDiv8][pal] = paletteFrame[pal];
        cache3dsCacheSnesTileToTexturePosition(pCache, screenColors, texturePos);
    }

	bool fullWidth = GPU3DSExt.render2x.enabled;
	int x0 = fullWidth ? screenX : (screenX >> 1);
	int y0 = screenY + (prio == 0 ? depth0 : depth1);

	int x1 = x0 + (fullWidth ? 8 : 4);
	int y1 = y0 + height;

	int tx0 = 0;
	int ty0 = startLine >> 3;
	int tx1 = fullWidth ? 8 : 7;
	int ty1 = stretchedTy ? (ty0 + 1) : (ty0 + height);

	if (IPPU.Interlace && !stretchedTy)
		ty1 = ty1 + height - 1;

	gpu3dsAddTileVertexes(
		x0, y0, x1, y1,
		tx0, ty0,
		tx1, ty1, (snesTile & (H_FLIP | V_FLIP)) + texturePos);	
}



#define MOSAIC_GATE(bg) \
    (PPU.Mosaic > 1 && PPU.BGMosaic[bg])

void S9xDrawBackgroundMosaicHardware(
    int tileSize, int tileShift, int bitShift,
    int paletteShift, int paletteMask, int startPalette,
    bool directColourMode, bool hires, bool interlace,
    uint32 BGMode, uint32 bg, bool sub, int depth0, int depth1);


//-------------------------------------------------------------------
// Draw offset-per-tile background.
//-------------------------------------------------------------------

inline void __attribute__((always_inline)) S9xDrawOffsetBackgroundHardwarePriority0Inline (
    int tileSize, int tileShift, int bitShift, int paletteShift, int paletteMask, int startPalette, bool directColourMode,
	uint32 BGMode, uint32 bg, bool sub, int depth0, int depth1, bool hires = false)
{
    const bool variantPossible = S9xVariantPossibleForBg(directColourMode, paletteShift, paletteMask, startPalette);
    uint32 Tile;
    uint16 *SC0;
    uint16 *SC1;
    uint16 *SC2;
    uint16 *SC3;
    uint16 *BPS0;
    uint16 *BPS1;
    uint16 *BPS2;
    uint16 *BPS3;
    //uint32 Width;
    int VOffsetOffset = BGMode == 4 ? 0 : 32;

	// Note: We draw subscreens first, then the main screen.
	// So if the subscreen has already been drawn, and we are drawing the main screen,
	// we simply just redraw the same vertices that we have saved.
	//
	if (layerVerticesCount[bg] > 0)
	{
		S9xCommitLayerSection(true, bg, sub);

		return;
	}

    if (MOSAIC_GATE(bg)) {
        S9xDrawBackgroundMosaicHardware(
            tileSize, tileShift, bitShift, paletteShift, paletteMask, startPalette, directColourMode, hires, IPPU.Interlace,
            BGMode, bg, sub, depth0, depth1);
        return;
    }

    GFX.PixSize = 1;

    BG.TileSize = tileSize;
    BG.BitShift = bitShift;
    BG.TileShift = tileShift;
    BG.TileAddress = PPU.BG[bg].NameBase << 1;
    BG.NameSelect = 0;
    BG.Buffer = IPPU.TileCache [Depths [BGMode][bg]];
    BG.Buffered = IPPU.TileCached [Depths [BGMode][bg]];
    BG.PaletteShift = paletteShift;
    BG.PaletteMask = paletteMask;
    BG.DirectColourMode = directColourMode;
	//BG.Depth = depth;
	//printf ("mode:%d depth: %d\n", PPU.BGMode, BG.Depth);
	
	//BG.DrawTileCount[bg] = 0;
	
    BPS0 = (uint16 *) &Memory.VRAM[PPU.BG[2].SCBase << 1];
	
    if (PPU.BG[2].SCSize & 1)
		BPS1 = BPS0 + 1024;
    else
		BPS1 = BPS0;
	
    if (PPU.BG[2].SCSize & 2)
		BPS2 = BPS1 + 1024;
    else
		BPS2 = BPS0;
	
    if (PPU.BG[2].SCSize & 1)
		BPS3 = BPS2 + 1024;
    else
		BPS3 = BPS2;
    
    SC0 = (uint16 *) &Memory.VRAM[PPU.BG[bg].SCBase << 1];
	
    if (PPU.BG[bg].SCSize & 1)
		SC1 = SC0 + 1024;
    else
		SC1 = SC0;
	
	if(((uint8*)SC1-Memory.VRAM)>=0x10000)
		SC1-=0x08000;


    if (PPU.BG[bg].SCSize & 2)
		SC2 = SC1 + 1024;
    else
		SC2 = SC0;

	if(((uint8*)SC2-Memory.VRAM)>=0x10000)
		SC2-=0x08000;


    if (PPU.BG[bg].SCSize & 1)
		SC3 = SC2 + 1024;
    else
		SC3 = SC2;
	
	if(((uint8*)SC3-Memory.VRAM)>=0x10000)
		SC3-=0x08000;


    
    int OffsetMask;
    int OffsetShift;
    int OffsetEnableMask = 1 << (bg + 13);
	
    if (tileSize == 16)
    {
		// Hi-res tilemap entries are always 8 lo-res pixels wide, BGSize only affects the height.
		OffsetMask = hires ? 0x1ff : 0x3ff;
		OffsetShift = 4;
    }
    else
    {
		OffsetMask = 0x1ff;
		OffsetShift = 3;
    }

	// Optimized version of the offset per tile renderer
	//
	for (uint32 OY = LayerRender.startY[bg]; OY <= GFX.EndY; )
    {
		// Do a check to find out how many scanlines
		// that the BGnVOFS, BGnHOFS, BG2VOFS, BG2HOS
		// remains constant
		//
		int TotalLines = 1;
		for (; TotalLines < PPU.ScreenHeight - 1; TotalLines++)
		{
			uint32 y = OY + (uint32)TotalLines - 1;
			if (y >= GFX.EndY)
				break;
			if (!(LineData [y].BG[bg].VOffset == LineData [y + 1].BG[bg].VOffset &&
				LineData [y].BG[bg].HOffset == LineData [y + 1].BG[bg].HOffset &&
				LineData [y].BG[2].VOffset == LineData [y + 1].BG[2].VOffset && 
				LineData [y].BG[2].HOffset == LineData [y + 1].BG[2].HOffset))
				break;
		}
		
		// For those lines, draw the tiles column by column 
		// (from the left to the right of the screen)
		//
			for (int Left = 0; Left <= 256; Left += 8)	// Bug fix: It should be Left <= 256 instead of Left < 256
			{
				for (uint32 Y = OY; Y < OY + (uint32)TotalLines; )
				{
				uint32 VOff = LineData [Y].BG[2].VOffset - 1;
		//		uint32 VOff = LineData [Y].BG[2].VOffset;
				uint32 HOff = LineData [Y].BG[2].HOffset;

				int VirtAlign;
				int ScreenLine = VOff >> 3;
				int t1;
				int t2;
				uint16 *s0;
				uint16 *s1;
				uint16 *s2;
				
				if (ScreenLine & 0x20)
					s1 = BPS2, s2 = BPS3;
				else
					s1 = BPS0, s2 = BPS1;
				
				
				s1 += (ScreenLine & 0x1f) << 5;
				s2 += (ScreenLine & 0x1f) << 5;
				
				if(BGMode != 4)
				{
					if((ScreenLine & 0x1f) == 0x1f)
					{
						if(ScreenLine & 0x20)
							VOffsetOffset = BPS0 - BPS2 - 0x1f*32;
						else
							VOffsetOffset = BPS2 - BPS0 - 0x1f*32;
					}
					else
					{
						VOffsetOffset = 32;
					}
				}
				
				//for (int clip = 0; clip < clipcount; clip++)
			
				uint32 VOffset;
				uint32 HOffset;
				//added:
				uint32 LineHOffset=LineData [Y].BG[bg].HOffset;
				
				uint32 Offset;
				uint32 HPos;
				uint32 Quot;
				uint16 *t;
				uint32 Quot2;
				uint32 VCellOffset;
				uint32 HCellOffset;
				uint16 *b1;
				uint16 *b2;
				uint32 Lines;
				
				//int sX = Left;
				bool8 left_hand_edge = (Left == 0);
				//Width = Right - Left;
				
				//while (Left < Right) 
				{
					if (left_hand_edge)
					{
						// The SNES offset-per-tile background mode has a
						// hardware limitation that the offsets cannot be set
						// for the tile at the left-hand edge of the screen.
						VOffset = LineData [Y].BG[bg].VOffset;

						//MKendora; use temp var to reduce memory accesses
						//HOffset = LineData [Y].BG[bg].HOffset;

						HOffset = LineHOffset;
						//End MK

						left_hand_edge = FALSE;
					}
					else
					{
						// All subsequent offset tile data is shifted left by one,
						// hence the - 1 below.

						// BG3's fine scroll doesn't affect which column is looked up.
						Quot2 = (((HOff & ~7) + Left - 1) & OffsetMask) >> 3;
						
						if (Quot2 > 31)
							s0 = s2 + (Quot2 & 0x1f);
						else
							s0 = s1 + Quot2;
						
						HCellOffset = READ_2BYTES (s0);
						
						if (BGMode == 4)
						{
							VOffset = LineData [Y].BG[bg].VOffset;
							
							//MKendora another mem access hack
							//HOffset = LineData [Y].BG[bg].HOffset;
							HOffset=LineHOffset;
							//end MK

							if ((HCellOffset & OffsetEnableMask))
							{
								if (HCellOffset & 0x8000)
									VOffset = HCellOffset + 1;
								else
									HOffset = HCellOffset;
							}
						}
						else
						{
							VCellOffset = READ_2BYTES (s0 + VOffsetOffset);
							if ((VCellOffset & OffsetEnableMask))
								VOffset = VCellOffset + 1;
							else
								VOffset = LineData [Y].BG[bg].VOffset;

							//MKendora Strike Gunner fix
							if ((HCellOffset & OffsetEnableMask))
							{
								//HOffset= HCellOffset;
								
								HOffset = (HCellOffset & ~7)|(LineHOffset&7);
								//HOffset |= LineData [Y].BG[bg].HOffset&7;
							}
							else
								HOffset=LineHOffset;
								//HOffset = LineData [Y].BG[bg].HOffset - 
								//Settings.StrikeGunnerOffsetHack;
							//HOffset &= (~7);
							//end MK
						}
					}
					// Hi-res interlace: every screen line covers two tile rows.
					// Always show the even one, otherwise one-row scrolls flicker.
					uint32 srcY = (hires && IPPU.Interlace) ? (Y << 1) + 2 - (VOffset & 1) : Y;

					VirtAlign = ((srcY + VOffset) & 7) << 3;
					Lines = 8 - (VirtAlign >> 3);
					if (hires && IPPU.Interlace)
						Lines = (Lines + 1) >> 1;
					//printf ("    L=%d\n", Lines);
					if (Y + Lines >= OY + TotalLines)
						Lines = OY + TotalLines - Y;
					ScreenLine = (VOffset + srcY) >> OffsetShift;
					
					if (((VOffset + srcY) & 15) > 7)
					{
						t1 = 16;
						t2 = 0;
					}
					else
					{
						t1 = 0;
						t2 = 16;
					}
					
					if (ScreenLine & 0x20)
						b1 = SC2, b2 = SC3;
					else
						b1 = SC0, b2 = SC1;
					
					b1 += (ScreenLine & 0x1f) << 5;
					b2 += (ScreenLine & 0x1f) << 5;
					
					HPos = (HOffset + Left) & OffsetMask;
					
					Quot = HPos >> 3;
					
					if (tileSize == 8 || hires)
					{
						if (Quot > 31)
							t = b2 + (Quot & 0x1f);
						else
							t = b1 + Quot;
					}
					else
					{
						if (Quot > 63)
							t = b2 + ((Quot >> 1) & 0x1f);
						else
							t = b1 + (Quot >> 1);
					}
					
					Offset = HPos & 7;
					
					int sX = Left - Offset;

					// Don't display anything beyond the right edge
					// (the hi-res prefilter's 1px main shift needs one more column).
					if (sX >= (hires ? 257 : 256))
						break;

					Tile = READ_2BYTES(t);

					int tpriority = (Tile & 0x2000) >> 13;

					if (hires)
					{
						int flip = (Tile & H_FLIP) ? 1 : 0;
						if (tileSize == 16)
							Tile += (Tile & V_FLIP) ? t2 : t1;

						for (int half = 0; half < 2; half++)
							S9xDrawHiresBGFullTileHardwareInline(
								tileSize, tileShift, paletteShift, paletteMask, startPalette, directColourMode,
								variantPossible,
								tpriority, depth0, depth1,
								Tile + (half ^ flip), (sX + half * 4) * 2, Y,
								VirtAlign, Lines, false);

						Y += Lines;
						continue;
					}

					int32 modifiedTile;

					if (tileSize == 8) {
						modifiedTile = Tile;
					} else {
						if (!(Tile & (V_FLIP | H_FLIP))) {
							modifiedTile = Tile + t1 + (Quot & 1);
						} else if (Tile & H_FLIP) {
							modifiedTile = (Tile & V_FLIP) 
								? Tile + t2 + 1 - (Quot & 1)
								: Tile + t1 + 1 - (Quot & 1);
						} else {
							modifiedTile = Tile + t2 + (Quot & 1);
						}
					}

					S9xDrawBGFullTileHardwareInline(
						tileSize, tileShift, paletteShift, paletteMask, startPalette, directColourMode,
						variantPossible,
						tpriority, depth0, depth1,
						modifiedTile, sX, Y,
						VirtAlign, Lines, false);
				}

				// Proceed to the tile below, in the same column.
				//
				Y += Lines;
			}
		}
		OY += TotalLines;
    }

	layerVerticesCount[bg] = GPU3DS.vertices[VBO_SCENE_TILE].count;

	if (layerVerticesCount[bg] > 0)
		S9xCommitLayerSection(false, bg, sub);
}


//-------------------------------------------------------------------
// 4-color offset-per tile BGs, priority 0
//-------------------------------------------------------------------

void S9xDrawOffsetBackgroundHardwarePriority0Inline_4Color_8x8
    (uint32 BGMode, uint32 bg, bool sub, int depth0, int depth1)
{
    S9xDrawOffsetBackgroundHardwarePriority0Inline(
        8,              // tileSize
        4,              // tileShift
		2,				// bitShift
        2,              // paletteShift
        7,              // paletteMask
        0,              // startPalette
        FALSE,          // directColourMode
        BGMode, bg, sub, depth0, depth1);
}

void S9xDrawOffsetBackgroundHardwarePriority0Inline_4Color_16x16
    (uint32 BGMode, uint32 bg, bool sub, int depth0, int depth1)
{
    S9xDrawOffsetBackgroundHardwarePriority0Inline(
        16,             // tileSize
        4,              // tileShift
		2,				// bitShift
        2,              // paletteShift
        7,              // paletteMask
        0,              // startPalette
        FALSE,          // directColourMode
        BGMode, bg, sub, depth0, depth1);
}

void S9xDrawOffsetBackgroundHardwarePriority0Inline_4Color
    (uint32 BGMode, uint32 bg, bool sub, int depth0, int depth1)
{
    if (BGSizes [PPU.BG[bg].BGSize] == 8)
    {
        S9xDrawOffsetBackgroundHardwarePriority0Inline_4Color_8x8(
            BGMode, bg, sub, depth0, depth1);
    }
    else
    {
        S9xDrawOffsetBackgroundHardwarePriority0Inline_4Color_16x16(
            BGMode, bg, sub, depth0, depth1);
    }
}

//-------------------------------------------------------------------
// 16-color offset-per tile BGs, priority 0
//-------------------------------------------------------------------

void S9xDrawOffsetBackgroundHardwarePriority0Inline_16Color_8x8
    (uint32 BGMode, uint32 bg, bool sub, int depth0, int depth1)
{
    S9xDrawOffsetBackgroundHardwarePriority0Inline(
        8,              // tileSize
        5,              // tileShift
		4,				// bitShift
        4,              // paletteShift
        7,              // paletteMask
        0,              // startPalette
        FALSE,          // directColourMode
        BGMode, bg, sub, depth0, depth1);
}

void S9xDrawOffsetBackgroundHardwarePriority0Inline_16Color_16x16
    (uint32 BGMode, uint32 bg, bool sub, int depth0, int depth1)
{
    S9xDrawOffsetBackgroundHardwarePriority0Inline(
        16,             // tileSize
        5,              // tileShift
		4,				// bitShift
        4,              // paletteShift
        7,              // paletteMask
        0,              // startPalette
        FALSE,          // directColourMode
        BGMode, bg, sub, depth0, depth1);
}

void S9xDrawOffsetBackgroundHardwarePriority0Inline_16Color
    (uint32 BGMode, uint32 bg, bool sub, int depth0, int depth1)
{
    if (BGSizes [PPU.BG[bg].BGSize] == 8)
    {
        S9xDrawOffsetBackgroundHardwarePriority0Inline_16Color_8x8(
            BGMode, bg, sub, depth0, depth1);
    }
    else
    {
        S9xDrawOffsetBackgroundHardwarePriority0Inline_16Color_16x16(
            BGMode, bg, sub, depth0, depth1);
    }
}

// Mode 6
void S9xDrawHiresOffsetBackgroundHardwarePriority0Inline_16Color
    (uint32 BGMode, uint32 bg, bool sub, int depth0, int depth1)
{
    if (BGSizes [PPU.BG[bg].BGSize] == 8)
        S9xDrawOffsetBackgroundHardwarePriority0Inline(
            8, 5, 4, 4, 7, 0, FALSE,
            BGMode, bg, sub, depth0, depth1, true);
    else
        S9xDrawOffsetBackgroundHardwarePriority0Inline(
            16, 5, 4, 4, 7, 0, FALSE,
            BGMode, bg, sub, depth0, depth1, true);
}


//-------------------------------------------------------------------
// 256-color offset-per tile BGs, priority 0
//-------------------------------------------------------------------

void S9xDrawOffsetBackgroundHardwarePriority0Inline_256NormalColor_8x8
    (uint32 BGMode, uint32 bg, bool sub, int depth0, int depth1)
{
    S9xDrawOffsetBackgroundHardwarePriority0Inline(
        8,              // tileSize
        6,              // tileShift
		8,				// bitShift
        0,              // paletteShift
        0,              // paletteMask
        0,              // startPalette
        FALSE,          // directColourMode
        BGMode, bg, sub, depth0, depth1);
}

void S9xDrawOffsetBackgroundHardwarePriority0Inline_256NormalColor_16x16
    (uint32 BGMode, uint32 bg, bool sub, int depth0, int depth1)
{
    S9xDrawOffsetBackgroundHardwarePriority0Inline(
        16,             // tileSize
        6,              // tileShift
		8,				// bitShift
        0,              // paletteShift
        0,              // paletteMask
        0,              // startPalette
        FALSE,          // directColourMode
        BGMode, bg, sub, depth0, depth1);
}

void S9xDrawOffsetBackgroundHardwarePriority0Inline_256DirectColor_8x8
    (uint32 BGMode, uint32 bg, bool sub, int depth0, int depth1)
{
    S9xDrawOffsetBackgroundHardwarePriority0Inline(
        8,              // tileSize
        6,              // tileShift
		8,				// bitShift
        0,              // paletteShift
        0,              // paletteMask
        0,              // startPalette
        TRUE,          // directColourMode
        BGMode, bg, sub, depth0, depth1);
}

void S9xDrawOffsetBackgroundHardwarePriority0Inline_256DirectColor_16x16
    (uint32 BGMode, uint32 bg, bool sub, int depth0, int depth1)
{
    S9xDrawOffsetBackgroundHardwarePriority0Inline(
        16,             // tileSize
        6,              // tileShift
		8,				// bitShift
        0,              // paletteShift
        0,              // paletteMask
        0,              // startPalette
        TRUE,          // directColourMode
        BGMode, bg, sub, depth0, depth1);
}

void S9xDrawOffsetBackgroundHardwarePriority0Inline_256Color
    (uint32 BGMode, uint32 bg, bool sub, int depth0, int depth1)
{
    if (BGSizes [PPU.BG[bg].BGSize] == 8)
    {
        if (!(GFX.r2130 & 1))
            S9xDrawOffsetBackgroundHardwarePriority0Inline_256NormalColor_8x8(
                BGMode, bg, sub, depth0, depth1);
        else
            S9xDrawOffsetBackgroundHardwarePriority0Inline_256DirectColor_8x8(
                BGMode, bg, sub, depth0, depth1);
    }
    else
    {
        if (!(GFX.r2130 & 1))
            S9xDrawOffsetBackgroundHardwarePriority0Inline_256NormalColor_16x16(
                BGMode, bg, sub, depth0, depth1);
        else
            S9xDrawOffsetBackgroundHardwarePriority0Inline_256DirectColor_16x16(
                BGMode, bg, sub, depth0, depth1);
    }
}


//-------------------------------------------------------------------
// Draw non-offset-per-tile backgrounds
//-------------------------------------------------------------------
inline void __attribute__((always_inline)) S9xDrawBackgroundHardwarePriority0Inline (
    int tileSize, int tileShift, int bitShift, int paletteShift, int paletteMask, int startPalette, bool directColourMode,
    uint32 BGMode, uint32 bg, bool sub, int depth0, int depth1)
{
    const bool variantPossible = S9xVariantPossibleForBg(directColourMode, paletteShift, paletteMask, startPalette);
    GFX.PixSize = 1;

	//printf ("BG%d Y=%d-%d W1:%d-%d W2:%d-%d\n", bg, GFX.StartY, GFX.EndY, PPU.Window1Left, PPU.Window1Right, PPU.Window2Left, PPU.Window2Right);

	// Note: We draw subscreens first, then the main screen.
	// So if the subscreen has already been drawn, and we are drawing the main screen,
	// we simply just redraw the same vertices that we have saved.
	//
	if (layerVerticesCount[bg] > 0)
	{
		S9xCommitLayerSection(true, bg, sub);

		return;
	}

    if (MOSAIC_GATE(bg)) {
        S9xDrawBackgroundMosaicHardware(
            tileSize, tileShift, bitShift, paletteShift, paletteMask, startPalette, directColourMode, false, false,
            BGMode, bg, sub, depth0, depth1);
        return;
    }

    BG.TileSize = tileSize;
    BG.BitShift = bitShift;
    BG.TileShift = tileShift;
    BG.TileAddress = PPU.BG[bg].NameBase << 1;
    BG.NameSelect = 0;
    BG.Buffer = IPPU.TileCache [Depths [BGMode][bg]];
    BG.Buffered = IPPU.TileCached [Depths [BGMode][bg]];
    BG.PaletteShift = paletteShift;
    BG.PaletteMask = paletteMask;
    BG.DirectColourMode = directColourMode;
	//BG.Depth = depth;

	//BG.DrawTileCount[bg] = 0;


    uint32 Tile;
    uint16 *SC0;
    uint16 *SC1;
    uint16 *SC2;
    uint16 *SC3;

    if (BGMode == 0)
		BG.StartPalette = startPalette;
    else BG.StartPalette = 0;

    SC0 = (uint16 *) &Memory.VRAM[PPU.BG[bg].SCBase << 1];

	
    if (PPU.BG[bg].SCSize & 1)
		SC1 = SC0 + 1024;
    else
		SC1 = SC0;

	if(SC1>=(unsigned short*)(Memory.VRAM+0x10000))
		SC1=(uint16*)&Memory.VRAM[((uint8*)SC1-&Memory.VRAM[0])%0x10000];

    if (PPU.BG[bg].SCSize & 2)
		SC2 = SC1 + 1024;
    else
		SC2 = SC0;

	if(((uint8*)SC2-Memory.VRAM)>=0x10000)
		SC2-=0x08000;

    if (PPU.BG[bg].SCSize & 1)
		SC3 = SC2 + 1024;
    else
		SC3 = SC2;

	if(((uint8*)SC3-Memory.VRAM)>=0x10000)
		SC3-=0x08000;

    int Lines;
    int OffsetMask;
    int OffsetShift;

    if (tileSize == 16)
    {
		OffsetMask = 0x3ff;
		OffsetShift = 4;
    }
    else
    {
		OffsetMask = 0x1ff;
		OffsetShift = 3;
    }

    for (uint32 Y = LayerRender.startY[bg]; Y <= GFX.EndY; Y += Lines)
    {
		uint32 VOffset = LineData [Y].BG[bg].VOffset;
		uint32 HOffset = LineData [Y].BG[bg].HOffset;

		int VirtAlign = (Y + VOffset) & 7;

		// scroll-cancellation case: VOffset varies per scanline but (VOffset+Y) stays constant,
		// so every row shows the same source tile-row. Draw that row once stretched down the
		// run (stretchedTy=true) and lift the 8-line cap so the whole run can be one tile.
		bool stretchedTy = false;
		for (Lines = 1; ; Lines++)
		{
			if (Y + Lines > GFX.EndY) break;
			if (!stretchedTy && Lines >= 8 - VirtAlign) break;
			uint32 nextV = LineData [Y + Lines].BG[bg].VOffset;
			uint32 nextH = LineData [Y + Lines].BG[bg].HOffset;
			if (HOffset != nextH) break;
			if (VOffset == nextV) {
				if (stretchedTy) break;
				continue;
			}
			if (VOffset + Y != nextV + (Y + Lines)) break;
			if (Lines > 1 && !stretchedTy) break;
			stretchedTy = true;
		}

		if (Y + Lines > GFX.EndY)
			Lines = GFX.EndY + 1 - Y;

		//if (GFX.EndY - GFX.StartY < 10)
		//printf ("bg:%d Y/L:%3d/%3d OFS:%d,%d\n", bg, Y, Lines, HOffset, VOffset);

		VirtAlign <<= 3;

		uint32 ScreenLine = (VOffset + Y) >> OffsetShift;
		uint32 t1;
		uint32 t2;
		if (((VOffset + Y) & 15) > 7)
		{
			t1 = 16;
			t2 = 0;
		}
		else
		{
			t1 = 0;
			t2 = 16;
		}
		uint16 *b1;
		uint16 *b2;

		if (ScreenLine & 0x20)
			b1 = SC2, b2 = SC3;
		else
			b1 = SC0, b2 = SC1;

		b1 += (ScreenLine & 0x1f) << 5;
		b2 += (ScreenLine & 0x1f) << 5;

		//int clipcount = GFX.pCurrentClip->Count [bg];
		//if (!clipcount)
		//	clipcount = 1;
		//for (int clip = 0; clip < clipcount; clip++)
			{
				uint32 Left;

			//if (!GFX.pCurrentClip->Count [bg])
				{
					Left = 0;
				}


			uint32 HPos = (HOffset + Left) & OffsetMask;

			uint32 Quot = HPos >> 3;

			uint16 *t;
			if (tileSize == 8)
			{
				if (Quot > 31)
					t = b2 + (Quot & 0x1f);
				else
					t = b1 + Quot;
			}
			else
			{
				if (Quot > 63)
					t = b2 + ((Quot >> 1) & 0x1f);
				else
					t = b1 + (Quot >> 1);
			}

			// screen coordinates of the tile.
			int sX = 0 - (HPos & 7);
			int sY = Y;


			int tilesToDraw = sX == 0 ? 32 : 33;

			// Middle, unclipped tiles
			//Count = Width - Count;
			//int Middle = Count >> 3;
			//Count &= 7;

			//for (int C = Middle; C > 0; s += 8 * GFX.PixSize, Quot++, C--)
			for (int tno = 0; tno < tilesToDraw; tno++, sX += 8, Quot++)
			{
				Tile = READ_2BYTES(t);

				int tpriority = (Tile & 0x2000) >> 13;
				//if (tpriority == priority)
				{
					int32 modifiedTile;
					
					if (tileSize == 8) {
						modifiedTile = Tile;
					} else {
						if (Tile & H_FLIP) {
							modifiedTile = (Tile & V_FLIP)
								? Tile + t2 + 1 - (Quot & 1)
								: Tile + t1 + 1 - (Quot & 1);
						} else {
							modifiedTile = (Tile & V_FLIP)
								? Tile + t2 + (Quot & 1)
								: Tile + t1 + (Quot & 1);
						}
					}

					S9xDrawBGFullTileHardwareInline(
						tileSize, tileShift, paletteShift, paletteMask, startPalette, directColourMode,
						variantPossible,
						tpriority, depth0, depth1,
						modifiedTile, sX, sY, VirtAlign, Lines, stretchedTy);
				}

				if (tileSize == 8)
				{
					t++;
					if (Quot == 31)
						t = b2;
					else
						if (Quot == 63)
							t = b1;
				}
				else
				{
					t += Quot & 1;
					if (Quot == 63)
						t = b2;
					else
						if (Quot == 127)
							t = b1;
				}
			}

		}
    }

	layerVerticesCount[bg] = GPU3DS.vertices[VBO_SCENE_TILE].count;
	
	if (layerVerticesCount[bg] > 0)
		S9xCommitLayerSection(false, bg, sub);
}


//-------------------------------------------------------------------
// 4-color BGs, priority 0
//-------------------------------------------------------------------

void S9xDrawBackgroundHardwarePriority0Inline_4Color_8x8
    (uint32 BGMode, uint32 bg, bool sub, int depth0, int depth1)
{
    S9xDrawBackgroundHardwarePriority0Inline(
        8,              // tileSize
        4,              // tileShift
		2,				// bitShift
        2,              // paletteShift
        7,              // paletteMask
        0,              // startPalette
        FALSE,          // directColourMode
        BGMode, bg, sub, depth0, depth1);
}

void S9xDrawBackgroundHardwarePriority0Inline_4Color_16x16
    (uint32 BGMode, uint32 bg, bool sub, int depth0, int depth1)
{
    S9xDrawBackgroundHardwarePriority0Inline(
        16,             // tileSize
        4,              // tileShift
		2,				// bitShift
        2,              // paletteShift
        7,              // paletteMask
        0,              // startPalette
        FALSE,          // directColourMode
        BGMode, bg, sub, depth0, depth1);
}

void S9xDrawBackgroundHardwarePriority0Inline_Mode0_4Color_8x8
    (uint32 BGMode, uint32 bg, bool sub, int depth0, int depth1)
{
    S9xDrawBackgroundHardwarePriority0Inline(
        8,              // tileSize
        4,              // tileShift
		2,				// bitShift
        2,              // paletteShift
        7,              // paletteMask
        bg << 5,        // startPalette
        FALSE,          // directColourMode
        BGMode, bg, sub, depth0, depth1);
}

void S9xDrawBackgroundHardwarePriority0Inline_Mode0_4Color_16x16
    (uint32 BGMode, uint32 bg, bool sub, int depth0, int depth1)
{
    S9xDrawBackgroundHardwarePriority0Inline(
        16,             // tileSize
        4,              // tileShift
		2,				// bitShift
        2,              // paletteShift
        7,              // paletteMask
        bg << 5,        // startPalette
        FALSE,          // directColourMode
        BGMode, bg, sub, depth0, depth1);
}


void S9xDrawBackgroundHardwarePriority0Inline_4Color
    (uint32 BGMode, uint32 bg, bool sub, int depth0, int depth1)
{
    if (BGMode != 0)
    {
        if (BGSizes [PPU.BG[bg].BGSize] == 8)
            S9xDrawBackgroundHardwarePriority0Inline_4Color_8x8(
                BGMode, bg, sub, depth0, depth1);
        else
            S9xDrawBackgroundHardwarePriority0Inline_4Color_16x16(
                BGMode, bg, sub, depth0, depth1);
    }
    else
    {
        if (BGSizes [PPU.BG[bg].BGSize] == 8)
            S9xDrawBackgroundHardwarePriority0Inline_Mode0_4Color_8x8(
                BGMode, bg, sub, depth0, depth1);
        else
            S9xDrawBackgroundHardwarePriority0Inline_Mode0_4Color_16x16(
                BGMode, bg, sub, depth0, depth1);
    }
}



//-------------------------------------------------------------------
// 16-color BGs, priority 0
//-------------------------------------------------------------------

void S9xDrawBackgroundHardwarePriority0Inline_16Color_8x8
    (uint32 BGMode, uint32 bg, bool sub, int depth0, int depth1)
{
    S9xDrawBackgroundHardwarePriority0Inline(
        8,              // tileSize
        5,              // tileShift
		4,				// bitShift
        4,              // paletteShift
        7,              // paletteMask
        0,              // startPalette
        FALSE,          // directColourMode
        BGMode, bg, sub, depth0, depth1);
}

void S9xDrawBackgroundHardwarePriority0Inline_16Color_16x16
    (uint32 BGMode, uint32 bg, bool sub, int depth0, int depth1)
{
    S9xDrawBackgroundHardwarePriority0Inline(
        16,             // tileSize
        5,              // tileShift
		4,				// bitShift
        4,              // paletteShift
        7,              // paletteMask
        0,              // startPalette
        FALSE,          // directColourMode
        BGMode, bg, sub, depth0, depth1);
}

void S9xDrawBackgroundHardwarePriority0Inline_16Color
    (uint32 BGMode, uint32 bg, bool sub, int depth0, int depth1)
{
    if (BGSizes [PPU.BG[bg].BGSize] == 8)
    {
        S9xDrawBackgroundHardwarePriority0Inline_16Color_8x8(
            BGMode, bg, sub, depth0, depth1);
    }
    else
    {
        S9xDrawBackgroundHardwarePriority0Inline_16Color_16x16(
            BGMode, bg, sub, depth0, depth1);
    }
}



//-------------------------------------------------------------------
// 256-color BGs, priority 0
//-------------------------------------------------------------------

void S9xDrawBackgroundHardwarePriority0Inline_256NormalColor_8x8
    (uint32 BGMode, uint32 bg, bool sub, int depth0, int depth1)
{
    S9xDrawBackgroundHardwarePriority0Inline(
        8,              // tileSize
        6,              // tileShift
		8,				// bitShift
        0,              // paletteShift
        0,              // paletteMask
        0,              // startPalette
        FALSE,          // directColourMode
        BGMode, bg, sub, depth0, depth1);
}

void S9xDrawBackgroundHardwarePriority0Inline_256NormalColor_16x16
    (uint32 BGMode, uint32 bg, bool sub, int depth0, int depth1)
{
    S9xDrawBackgroundHardwarePriority0Inline(
        16,             // tileSize
        6,              // tileShift
		8,				// bitShift
        0,              // paletteShift
        0,              // paletteMask
        0,              // startPalette
        FALSE,          // directColourMode
        BGMode, bg, sub, depth0, depth1);
}

void S9xDrawBackgroundHardwarePriority0Inline_256DirectColor_8x8
    (uint32 BGMode, uint32 bg, bool sub, int depth0, int depth1)
{
    S9xDrawBackgroundHardwarePriority0Inline(
        8,              // tileSize
        6,              // tileShift
		8,				// bitShift
        0,              // paletteShift
        0,              // paletteMask
        0,              // startPalette
        TRUE,          // directColourMode
        BGMode, bg, sub, depth0, depth1);
}

void S9xDrawBackgroundHardwarePriority0Inline_256DirectColor_16x16
    (uint32 BGMode, uint32 bg, bool sub, int depth0, int depth1)
{
    S9xDrawBackgroundHardwarePriority0Inline(
        16,             // tileSize
        6,              // tileShift
		8,				// bitShift
        0,              // paletteShift
        0,              // paletteMask
        0,              // startPalette
        TRUE,          // directColourMode
        BGMode, bg, sub, depth0, depth1);
}

void S9xDrawBackgroundHardwarePriority0Inline_256Color
    (uint32 BGMode, uint32 bg, bool sub, int depth0, int depth1)
{
    if (BGSizes [PPU.BG[bg].BGSize] == 8)
    {
        if (!(GFX.r2130 & 1))
            S9xDrawBackgroundHardwarePriority0Inline_256NormalColor_8x8(
                BGMode, bg, sub, depth0, depth1);
        else
            S9xDrawBackgroundHardwarePriority0Inline_256DirectColor_8x8(
                BGMode, bg, sub, depth0, depth1);
    }
    else
    {
        if (!(GFX.r2130 & 1))
            S9xDrawBackgroundHardwarePriority0Inline_256NormalColor_16x16(
                BGMode, bg, sub, depth0, depth1);
        else
            S9xDrawBackgroundHardwarePriority0Inline_256DirectColor_16x16(
                BGMode, bg, sub, depth0, depth1);
    }
}


// Offset-per-tile lookup (modes 2/4/6) for one tile column.
// Column 0 can't have offsets, column n uses BG3 entry n - 1.
//-------------------------------------------------------------------
static void S9xGetTileOffsets(uint32 BGMode, uint32 bg, int Y, int column, uint32 &VOffset, uint32 &HOffset)
{
    int col = (LineData [Y].BG[2].HOffset >> 3) + column - 1;
    int row = (LineData [Y].BG[2].VOffset - 1) >> 3;
    int size = PPU.BG[2].SCSize;

    auto entry = [&](int r) -> uint32 {
        uint32 addr = PPU.BG[2].SCBase + ((r & 0x1f) << 5) + (col & 0x1f);
        if ((col & 0x20) && (size & 1)) addr += 0x400;
        if ((r & 0x20) && (size & 2)) addr += (size & 1) ? 0x800 : 0x400;
        return READ_2BYTES(&Memory.VRAM[(addr & 0x7fff) << 1]);
    };

    uint32 enableMask = 0x2000 << bg;
    uint32 HCell = entry(row);
    uint32 VCell = 0;

    // Mode 4 has a single entry per column, bit 15 selects the direction.
    if (BGMode != 4)
        VCell = entry(row + 1);
    else if (HCell & 0x8000) {
        VCell = HCell;
        HCell = 0;
    }

    if (VCell & enableMask)
        VOffset = VCell + 1;
    if (HCell & enableMask)
        HOffset = (HCell & ~7) | (HOffset & 7);
}


// Called via MOSAIC_GATE, for all modes except Mode 7.
//
// One quad per S×S block with a single-texel UV span.
// GPU texture sampler replicates the source pixel across the block.
//-------------------------------------------------------------------
void S9xDrawBackgroundMosaicHardware(
    int tileSize, int tileShift, int bitShift,
    int paletteShift, int paletteMask, int startPalette,
    bool directColourMode, bool hires, bool interlace,
    uint32 BGMode, uint32 bg, bool sub, int depth0, int depth1)
{
    int S = PPU.Mosaic;

    BG.TileSize = tileSize;
    BG.BitShift = bitShift;
    BG.TileShift = tileShift;
    BG.TileAddress = PPU.BG[bg].NameBase << 1;
    BG.NameSelect = 0;
    BG.Buffer = IPPU.TileCache [Depths [BGMode][bg]];
    BG.Buffered = IPPU.TileCached [Depths [BGMode][bg]];
    BG.PaletteShift = paletteShift;
    BG.PaletteMask = paletteMask;
    BG.DirectColourMode = directColourMode;
    BG.StartPalette = startPalette;

    uint16 *SC0 = (uint16 *) &Memory.VRAM[PPU.BG[bg].SCBase << 1];
    uint16 *SC1 = (PPU.BG[bg].SCSize & 1) ? SC0 + 1024 : SC0;
    if (((uint8 *)SC1 - Memory.VRAM) >= 0x10000) SC1 -= 0x08000;
    uint16 *SC2 = (PPU.BG[bg].SCSize & 2) ? SC1 + 1024 : SC0;
    if (((uint8 *)SC2 - Memory.VRAM) >= 0x10000) SC2 -= 0x08000;
    uint16 *SC3 = (PPU.BG[bg].SCSize & 1) ? SC2 + 1024 : SC2;
    if (((uint8 *)SC3 - Memory.VRAM) >= 0x10000) SC3 -= 0x08000;

    bool hiresInterlace = interlace && hires;
    bool offsetPerTile = BGMode == 2 || BGMode == 4 || BGMode == 6;

	int OffsetMask  = (hires || tileSize == 16) ? 0x3ff : 0x1ff;
    int OffsetShift = (tileSize == 16) ? 4 : 3;
    int QuotSplit   = (hires || tileSize == 16) ? 63 : 31;

    int YStart = (int)LayerRender.startY[bg];
    int YEnd   = (int)GFX.EndY + 1;
    int MosaicOffset = YStart % S;
    int FirstBlockH = S - MosaicOffset;
	int hiShift = GPU3DSExt.render2x.enabled ? 1 : 0;

    for (int Y = YStart; Y < YEnd; )
    {
        bool firstBlock = Y == YStart;
        int blockH = firstBlock ? FirstBlockH : S;
        if (Y + blockH > YEnd)
            blockH = YEnd - Y;

        uint32 VOffset = LineData [Y].BG[bg].VOffset + (hiresInterlace ? 1 : 0);
        uint32 HOffset = LineData [Y].BG[bg].HOffset;
        int MosaicBaseY = firstBlock ? (Y - MosaicOffset) : Y;

        uint32 MosaicLine = VOffset + (hiresInterlace
            ? ((uint32)MosaicBaseY << 1)
            : (uint32)MosaicBaseY);
        uint32 ScreenLine = MosaicLine >> OffsetShift;
        uint32 Rem16      = MosaicLine & 15;

        uint16 *b1 = (ScreenLine & 0x20) ? SC2 : SC0;
        uint16 *b2 = (ScreenLine & 0x20) ? SC3 : SC1;
        b1 += (ScreenLine & 0x1f) << 5;
        b2 += (ScreenLine & 0x1f) << 5;

        int outBlockW = S;
        for (int X = 0; X < 256; X += outBlockW)
        {
            uint32 tileHOffset = HOffset;

            // Every column can have its own offsets, so the row changes within the line.
            if (offsetPerTile) {
                uint32 tileVOffset = LineData [Y].BG[bg].VOffset;
                int column = (X + (HOffset & 7)) >> 3;
                if (column > 0)
                    S9xGetTileOffsets(BGMode, bg, Y, column, tileVOffset, tileHOffset);

                MosaicLine = tileVOffset + (hiresInterlace ? (MosaicBaseY << 1) + 1 : MosaicBaseY);
                ScreenLine = MosaicLine >> OffsetShift;
                Rem16      = MosaicLine & 15;
                b1 = ((ScreenLine & 0x20) ? SC2 : SC0) + ((ScreenLine & 0x1f) << 5);
                b2 = ((ScreenLine & 0x20) ? SC3 : SC1) + ((ScreenLine & 0x1f) << 5);
            }

            // In hires mode we render to 256-wide output while sampling from
            // 512-wide source coordinates.
            int sourceX = hires ? (X << 1) : X;
            uint32 HPos = ((tileHOffset << (hires ? 1 : 0)) + sourceX) & OffsetMask;
            uint32 Quot = HPos >> 3;

            uint16 *t;
            if (tileSize == 8 && !hires) {
                // Non-hires 8x8: direct tile column lookup.
                t = (Quot > 31) ? b2 + (Quot & 0x1f) : b1 + Quot;
            } else {
                // 16x16 or hires 8x8: two SNES tiles per tilemap entry.
                t = (Quot > (uint32)QuotSplit) ? b2 + ((Quot >> 1) & 0x1f)
                                               : b1 + (Quot >> 1);
            }
            uint32 Tile = READ_2BYTES(t);
            int tpriority = (Tile & 0x2000) >> 13;

            uint32 modifiedTile;
            if (tileSize == 16) {
                // 16x16 sub-tile selection
                int t1 = (Rem16 > 7) ? 16 : 0;
                int t2 = (Rem16 > 7) ?  0 : 16;
                if (Tile & H_FLIP)
                    modifiedTile = Tile + ((Tile & V_FLIP) ? t2 : t1) + 1 - (Quot & 1);
                else
                    modifiedTile = Tile + ((Tile & V_FLIP) ? t2 : t1) + (Quot & 1);
            } else if (hires) {
                // Hires 8x8: even/odd half via adjacent tile index.
                if (Tile & H_FLIP)
                    modifiedTile = Tile + (1 - (Quot & 1));
                else
                    modifiedTile = Tile + (Quot & 1);
            } else {
                // Non-hires 8x8: single tile, no sub-selection.
                modifiedTile = Tile;
            }

            uint32 TileAddr = BG.TileAddress + ((modifiedTile & 0x3ff) << tileShift);
            TileAddr &= 0xff00ffff;

            uint32 TileNumber = TileAddr >> tileShift;
            uint32 tileAddrDiv8 = TileAddr >> 3;
            uint8 *pCache = &BG.Buffer[TileNumber << 6];

            if (!BG.Buffered[TileNumber])
            {
                BG.Buffered[TileNumber] = S9xConvertTileTo8Bit(pCache, TileAddr);
                if (BG.Buffered[TileNumber] == BLANK_TILE)
                    continue;
                GFX.VRAMPaletteFrame[tileAddrDiv8][0] = 0;
                GFX.VRAMPaletteFrame[tileAddrDiv8][1] = 0;
                GFX.VRAMPaletteFrame[tileAddrDiv8][2] = 0;
                GFX.VRAMPaletteFrame[tileAddrDiv8][3] = 0;
                GFX.VRAMPaletteFrame[tileAddrDiv8][4] = 0;
                GFX.VRAMPaletteFrame[tileAddrDiv8][5] = 0;
                GFX.VRAMPaletteFrame[tileAddrDiv8][6] = 0;
                GFX.VRAMPaletteFrame[tileAddrDiv8][7] = 0;
            }

            if (BG.Buffered[TileNumber] == BLANK_TILE)
                continue;

            uint8 pal = (modifiedTile >> 10) & paletteMask;
            int texturePos = cache3dsGetTexturePositionFast(tileAddrDiv8, pal);

            uint32 *paletteFrame;
            uint16 *screenColors;
            if (directColourMode)
            {
                if (IPPU.DirectColourMapsNeedRebuild)
                    S9xBuildDirectColourMaps();
                paletteFrame = GFX.PaletteFrame;
                screenColors = DirectColourMaps[pal];
            }
            else
            {
                if (paletteShift == 2)
                    paletteFrame = GFX.PaletteFrame4BG[startPalette >> 5];
                else if (paletteShift == 0) {
                    paletteFrame = GFX.PaletteFrame256;
                    pal = 0;
                }
                else
                    paletteFrame = GFX.PaletteFrame;
                screenColors = &IPPU.ScreenColors[(pal << paletteShift) + startPalette];
            }

            if (GFX.VRAMPaletteFrame[tileAddrDiv8][pal] != paletteFrame[pal])
            {
                texturePos = cacheGetSwapTexturePositionForAltFrameFast(tileAddrDiv8, pal);
                GFX.VRAMPaletteFrame[tileAddrDiv8][pal] = paletteFrame[pal];
                cache3dsCacheSnesTileToTexturePosition(pCache, screenColors, texturePos);
            }

            // Single-texel UV span: tx in [0..7] within the tile, ty likewise.
            int tx = HPos & 7;
            int ty = MosaicLine & 7;

            int blockW = (X + outBlockW > 256) ? (256 - X) : outBlockW;

            int yDepth = (tpriority == 0 ? depth0 : depth1);
            int x0 = X << hiShift;
            int y0 = Y + yDepth;
            int x1 = (X + blockW) << hiShift;
            int y1 = Y + blockH + yDepth;

            gpu3dsAddTileVertexes(
                x0, y0, x1, y1,
                tx, ty,
                tx + 1, ty + 1,
                (modifiedTile & (H_FLIP | V_FLIP)) + texturePos);
        }

        Y += blockH;
    }

    layerVerticesCount[bg] = GPU3DS.vertices[VBO_SCENE_TILE].count;

    if (layerVerticesCount[bg] > 0)
        S9xCommitLayerSection(false, bg, sub);
}


//-------------------------------------------------------------------
// Draw hires backgrounds
//-------------------------------------------------------------------
inline void __attribute__((always_inline)) S9xDrawHiresBackgroundHardwarePriority0Inline (
    int tileSize, int tileShift, int bitShift, int paletteShift, int paletteMask, int startPalette, bool directColourMode,
    uint32 BGMode, uint32 bg, bool sub, int depth0, int depth1)
{
    const bool variantPossible = S9xVariantPossibleForBg(directColourMode, paletteShift, paletteMask, startPalette);
    GFX.PixSize = 1;

 	// Note: We draw subscreens first, then the main screen.
	// So if the subscreen has already been drawn, and we are drawing the main screen,
	// we simply just redraw the same vertices that we have saved.
	//
	if (layerVerticesCount[bg] > 0)
	{
		S9xCommitLayerSection(true, bg, sub);

		return;
	}

    if (MOSAIC_GATE(bg)) {
        S9xDrawBackgroundMosaicHardware(
            tileSize, tileShift, bitShift, paletteShift, paletteMask, startPalette, directColourMode, true, IPPU.Interlace,
            BGMode, bg, sub, depth0, depth1);
        return;
    }

	//printf ("BG%d Y=%d-%d W1:%d-%d W2:%d-%d\n", bg, GFX.StartY, GFX.EndY, PPU.Window1Left, PPU.Window1Right, PPU.Window2Left, PPU.Window2Right);

    BG.TileSize = tileSize;
    BG.BitShift = bitShift;
    BG.TileShift = tileShift;
    BG.TileAddress = PPU.BG[bg].NameBase << 1;
    BG.NameSelect = 0;
    BG.Buffer = IPPU.TileCache [Depths [BGMode][bg]];
    BG.Buffered = IPPU.TileCached [Depths [BGMode][bg]];
    BG.PaletteShift = paletteShift;
    BG.PaletteMask = paletteMask;
    BG.DirectColourMode = directColourMode;
	//BG.Depth = depth;

	//BG.DrawTileCount[bg] = 0;

    uint32 Tile;
    uint16 *SC0;
    uint16 *SC1;
    uint16 *SC2;
    uint16 *SC3;
    //uint8 depths [2] = {Z1, Z2};

    BG.StartPalette = 0;
	
    SC0 = (uint16 *) &Memory.VRAM[PPU.BG[bg].SCBase << 1];
	
    if ((PPU.BG[bg].SCSize & 1))
		SC1 = SC0 + 1024;
    else
		SC1 = SC0;
	
	if((SC1-(unsigned short*)Memory.VRAM)>0x10000)
		SC1=(uint16*)&Memory.VRAM[(((uint8*)SC1)-Memory.VRAM)%0x10000];
	
    if ((PPU.BG[bg].SCSize & 2))
		SC2 = SC1 + 1024;
    else SC2 = SC0;
	
	if(((uint8*)SC2-Memory.VRAM)>=0x10000)
		SC2-=0x08000;

    if ((PPU.BG[bg].SCSize & 1))
		SC3 = SC2 + 1024;
    else
		SC3 = SC2;
    
	if(((uint8*)SC3-Memory.VRAM)>=0x10000)
		SC3-=0x08000;

	
	
    int Lines;
    int VOffsetShift;
	
    if (tileSize == 16)
    {
		VOffsetShift = 4;
    }
    else
    {
		VOffsetShift = 3;
    }

    int endy = IPPU.Interlace ? 1 + (GFX.EndY << 1) : GFX.EndY;
	
    for (int Y = IPPU.Interlace ? LayerRender.startY[bg] << 1 : LayerRender.startY[bg]; Y <= endy; Y += Lines)
    {
		int y = IPPU.Interlace ? (Y >> 1) : Y;
		uint32 VOffset = LineData [y].BG[bg].VOffset;
		uint32 HOffset = LineData [y].BG[bg].HOffset;
		// Interlace: each screen line covers source rows Y + 1 and Y + 2.
		// Always show the even one, otherwise one-row scrolls flicker.
		int srcY = IPPU.Interlace ? Y + 2 - (VOffset & 1) : Y;
		int VirtAlign = (srcY + VOffset) & 7;

		// Scroll-cancellation extension is gated off in interlace mode.
		// Each logical scanline serves two screen-Y values there, 
		// so the per-screen-pixel pattern can't map to a single source row.
		bool stretchedTy = false;
		for (Lines = 1; ; Lines++)
		{
			if (Y + Lines > endy) break;
			if (!stretchedTy && Lines >= 8 - VirtAlign) break;
			uint32 nextV = LineData [y + Lines].BG[bg].VOffset;
			uint32 nextH = LineData [y + Lines].BG[bg].HOffset;
			if (HOffset != nextH) break;
			if (VOffset == nextV) {
				if (stretchedTy) break;
				continue;
			}
			if (IPPU.Interlace) break;
			if (VOffset + y != nextV + (y + Lines)) break;
			if (Lines > 1 && !stretchedTy) break;
			stretchedTy = true;
		}

		// Keep Y on whole screen lines (two source rows each).
		if (IPPU.Interlace)
			Lines = (Lines + 1) & ~1;

		HOffset <<= 1;
		if (Y + Lines > endy)
			Lines = endy + 1 - Y;
		VirtAlign <<= 3;
		
		int ScreenLine = (VOffset + srcY) >> VOffsetShift;
		int t1;
		int t2;
		if (((VOffset + srcY) & 15) > 7)
		{
			t1 = 16;
			t2 = 0;
		}
		else
		{
			t1 = 0;
			t2 = 16;
		}
		uint16 *b1;
		uint16 *b2;
		
		if (ScreenLine & 0x20)
			b1 = SC2, b2 = SC3;
		else
			b1 = SC0, b2 = SC1;
		
		b1 += (ScreenLine & 0x1f) << 5;
		b2 += (ScreenLine & 0x1f) << 5;

		//int clipcount = GFX.pCurrentClip->Count [bg];
		//if (!clipcount)
		//	clipcount = 1;
		//for (int clip = 0; clip < clipcount; clip++)
			{
				uint32 Left;

			//if (!GFX.pCurrentClip->Count [bg])
				{
					Left = 0;
				}
			/*else
			{
				Left = GFX.pCurrentClip->Left [clip][bg];
				Right = GFX.pCurrentClip->Right [clip][bg];

				if (Right <= Left)
					continue;
			}*/

			uint32 HPos = (HOffset + Left * GFX.PixSize) & 0x3ff;
			
			uint32 Quot = HPos >> 3;
			
			uint16 *t;
			if (Quot > 63)
				t = b2 + ((Quot >> 1) & 0x1f);
			else
				t = b1 + (Quot >> 1);
				

			// screen coordinates of the tile.
			int sX = 0 - (HPos & 7);
			int sY = Y;
			int actualLines = Lines;
			if (IPPU.Interlace)
			{
				sY = sY >> 1;
				actualLines = (actualLines + 1) >> 1;
			}

			// The prefilter's 1px main shift needs one more tile to cover the right edge.
			int tilesToDraw = sX != 0 ? 66 : (GPU3DSExt.render2x.hiresPrefilter ? 65 : 64);

			for (int tno = 0; tno < tilesToDraw; tno++, sX += 8, Quot++)
			{
				Tile = READ_2BYTES(t);

				int tpriority = (Tile & 0x2000) >> 13;
				int32 modifiedTile;

				if (tileSize == 8) {
					modifiedTile = Tile + ((Tile & H_FLIP) 
						? (1 - (Quot & 1)) 
						: (Quot & 1));
				} else {				
					if (!(Tile & (V_FLIP | H_FLIP))) {
						modifiedTile = Tile + t1 + (Quot & 1);
					} else if (Tile & H_FLIP) {
						modifiedTile = (Tile & V_FLIP)
							? Tile + t2 + 1 - (Quot & 1)
							: Tile + t1 + 1 - (Quot & 1);
					} else {
						modifiedTile = Tile + t2 + (Quot & 1);
					}
				}

				S9xDrawHiresBGFullTileHardwareInline(
					tileSize, tileShift, paletteShift, paletteMask, startPalette, directColourMode,
					variantPossible,
					tpriority, depth0, depth1,
					modifiedTile, sX, sY, VirtAlign, actualLines, stretchedTy);
				
				t += Quot & 1;
				if (Quot == 63)
					t = b2;
				else
					if (Quot == 127)
						t = b1;
			}
		}
    }

	layerVerticesCount[bg] = GPU3DS.vertices[VBO_SCENE_TILE].count;

	if (layerVerticesCount[bg] > 0)
		S9xCommitLayerSection(false, bg, sub);
}




//-------------------------------------------------------------------
// 4-color BGs, priority 0
//-------------------------------------------------------------------

void S9xDrawHiresBackgroundHardwarePriority0Inline_4Color_8x8
    (uint32 BGMode, uint32 bg, bool sub, int depth0, int depth1)
{
    S9xDrawHiresBackgroundHardwarePriority0Inline(
        8,              // tileSize
        4,              // tileShift
		2,				// bitShift
        2,              // paletteShift
        7,              // paletteMask
        0,              // startPalette
        FALSE,          // directColourMode
        BGMode, bg, sub, depth0, depth1);
}

void S9xDrawHiresBackgroundHardwarePriority0Inline_4Color_16x16
    (uint32 BGMode, uint32 bg, bool sub, int depth0, int depth1)
{
    S9xDrawHiresBackgroundHardwarePriority0Inline(
        16,             // tileSize
        4,              // tileShift
		2,				// bitShift
        2,              // paletteShift
        7,              // paletteMask
        0,              // startPalette
        FALSE,          // directColourMode
        BGMode, bg, sub, depth0, depth1);
}

void S9xDrawHiresBackgroundHardwarePriority0Inline_Mode0_4Color_8x8
    (uint32 BGMode, uint32 bg, bool sub, int depth0, int depth1)
{
    S9xDrawHiresBackgroundHardwarePriority0Inline(
        8,              // tileSize
        4,              // tileShift
		2,				// bitShift
        2,              // paletteShift
        7,              // paletteMask
        bg << 5,        // startPalette
        FALSE,          // directColourMode
        BGMode, bg, sub, depth0, depth1);
}

void S9xDrawHiresBackgroundHardwarePriority0Inline_Mode0_4Color_16x16
    (uint32 BGMode, uint32 bg, bool sub, int depth0, int depth1)
{
    S9xDrawHiresBackgroundHardwarePriority0Inline(
        16,             // tileSize
        4,              // tileShift
		2,				// bitShift
        2,              // paletteShift
        7,              // paletteMask
        bg << 5,        // startPalette
        FALSE,          // directColourMode
        BGMode, bg, sub, depth0, depth1);
}


void S9xDrawHiresBackgroundHardwarePriority0Inline_4Color
    (uint32 BGMode, uint32 bg, bool sub, int depth0, int depth1)
{
    if (BGMode != 0)
    {
        if (BGSizes [PPU.BG[bg].BGSize] == 8)
            S9xDrawHiresBackgroundHardwarePriority0Inline_4Color_8x8(
                BGMode, bg, sub, depth0, depth1);
        else
            S9xDrawHiresBackgroundHardwarePriority0Inline_4Color_16x16(
                BGMode, bg, sub, depth0, depth1);
    }
    else
    {
        if (BGSizes [PPU.BG[bg].BGSize] == 8)
            S9xDrawHiresBackgroundHardwarePriority0Inline_Mode0_4Color_8x8(
                BGMode, bg, sub, depth0, depth1);
        else
            S9xDrawHiresBackgroundHardwarePriority0Inline_Mode0_4Color_16x16(
                BGMode, bg, sub, depth0, depth1);
    }
}


//-------------------------------------------------------------------
// 16-color Hires BGs, priority 0
//-------------------------------------------------------------------

void S9xDrawHiresBackgroundHardwarePriority0Inline_16Color_8x8
    (uint32 BGMode, uint32 bg, bool sub, int depth0, int depth1)
{
    S9xDrawHiresBackgroundHardwarePriority0Inline(
        8,              // tileSize
        5,              // tileShift
		4,				// bitShift
        4,              // paletteShift
        7,              // paletteMask
        0,              // startPalette
        FALSE,          // directColourMode
        BGMode, bg, sub, depth0, depth1);
}

void S9xDrawHiresBackgroundHardwarePriority0Inline_16Color_16x16
    (uint32 BGMode, uint32 bg, bool sub, int depth0, int depth1)
{
    S9xDrawHiresBackgroundHardwarePriority0Inline(
        16,             // tileSize
        5,              // tileShift
		4,				// bitShift
        4,              // paletteShift
        7,              // paletteMask
        0,              // startPalette
        FALSE,          // directColourMode
        BGMode, bg, sub, depth0, depth1);
}

void S9xDrawHiresBackgroundHardwarePriority0Inline_16Color
    (uint32 BGMode, uint32 bg, bool sub, int depth0, int depth1)
{
    if (BGSizes [PPU.BG[bg].BGSize] == 8)
    {
        S9xDrawHiresBackgroundHardwarePriority0Inline_16Color_8x8(
            BGMode, bg, sub, depth0, depth1);
    }
    else
    {
        S9xDrawHiresBackgroundHardwarePriority0Inline_16Color_16x16(
            BGMode, bg, sub, depth0, depth1);
    }
}




inline void __attribute__((always_inline)) S9xDrawOBJTileHardware2 (
	bool sub, int depth, 
	uint32 snesTile,
	int screenX, int screenY, uint32 textureYOffset, int height)
{
    uint32 TileAddr = BG.TileAddress + ((snesTile & 0x1ff) << 5);

	// OBJ tiles can be name-selected.
	if ((snesTile & 0x1ff) >= 256)
		TileAddr += BG.NameSelect;
	TileAddr &= 0xffff;

    uint32 TileNumber = TileAddr >> 5;
	uint32 tileAddrDiv8 = TileAddr >> 3;
    uint8 *pCache = &BG.Buffer[TileNumber << 6];

    if (!BG.Buffered [TileNumber])
    {
	    BG.Buffered[TileNumber] = S9xConvertTileTo8Bit (pCache, TileAddr);
        if (BG.Buffered [TileNumber] == BLANK_TILE)
            return;

        GFX.VRAMPaletteFrame[tileAddrDiv8][8] = 0;
        GFX.VRAMPaletteFrame[tileAddrDiv8][9] = 0;
        GFX.VRAMPaletteFrame[tileAddrDiv8][10] = 0;
        GFX.VRAMPaletteFrame[tileAddrDiv8][11] = 0;
        GFX.VRAMPaletteFrame[tileAddrDiv8][12] = 0;
        GFX.VRAMPaletteFrame[tileAddrDiv8][13] = 0;
        GFX.VRAMPaletteFrame[tileAddrDiv8][14] = 0;
        GFX.VRAMPaletteFrame[tileAddrDiv8][15] = 0;
    }

    if (BG.Buffered [TileNumber] == BLANK_TILE)
	    return;

    uint8 pal = (snesTile >> 10) & 7;
    int texturePos = cache3dsGetTexturePositionFast(tileAddrDiv8, pal + 8);

	if (GFX.VRAMPaletteFrame[tileAddrDiv8][pal + 8] != GFX.PaletteFrame[pal + 8])
    {
        texturePos = cacheGetSwapTexturePositionForAltFrameFast(tileAddrDiv8, pal + 8);
        GFX.VRAMPaletteFrame[tileAddrDiv8][pal + 8] = GFX.PaletteFrame[pal + 8];

        uint16 *screenColors = &IPPU.ScreenColors[(pal << 4) + 128];
        cache3dsCacheSnesTileToTexturePosition(pCache, screenColors, texturePos);
    }

	// Render tile
	//
	// Remove the test for sub screen (fixed Mickey mouse transparency problem when Mickey's
	// talking to the wizard)
	//
	// Modes 5/6 need it for the main/sub blend.
	if (pal < 4 && PPU.BGMode != 5 && PPU.BGMode != 6)
		depth = depth & 0xfff;		// remove the alpha.

	// at full 512px, texels are stretched 1->2px via nearest
	int hiShift = GPU3DSExt.render2x.enabled ? 1 : 0;
	int x0 = screenX << hiShift;
	int y0 = screenY + depth;

	int x1 = x0 + (8 << hiShift);
	int y1 = y0 + height;

	int tx0 = 0;
	int ty0 = textureYOffset;
	int tx1 = tx0 + 8;
	int ty1 = ty0 + height;

	gpu3dsAddTileVertexes(
		x0, y0, x1, y1,
		tx0, ty0,
		tx1, ty1, (snesTile & (V_FLIP | H_FLIP)) + texturePos);
}


typedef struct 
{
	int		Height;
	int		Y;
	int		StartLine;
	bool	Clipped;	// loses tiles to a per-line limit
} SOBJList;

SOBJList OBJList[128];

// PPU limit. Tiles are fetched from the last sprite backwards, so the first sprites lose theirs.
#define OBJ_TILES_PER_LINE	34

// Per line: sprite cut by the tile limit (-1 = none) and the tiles it keeps.
// Positions count from FirstSprite; lower ones get no tiles.
static int8 OBJCutPos[SNES_HEIGHT_EXTENDED];
static int8 OBJCutTiles[SNES_HEIGHT_EXTENDED];

// Per line: last sprite within the 32-sprite limit.
static int8 OBJLastPos[SNES_HEIGHT_EXTENDED];

static inline int S9xGetOBJTilesOnLine (int pos, int Y, int widthInTiles)
{
	if (pos > OBJLastPos[Y]) return 0;
	if (pos > OBJCutPos[Y]) return widthInTiles;
	return pos == OBJCutPos[Y] ? OBJCutTiles[Y] : 0;
}


//-------------------------------------------------------------------
// Draw the OBJ layers using 3D hardware.
//-------------------------------------------------------------------
void S9xDrawOBJSHardware (bool8 sub, int depth = 0, int priority = 0)
{
	// Note: We draw subscreens first, then the main screen.
	// So if the subscreen has already been drawn, and we are drawing the main screen,
	// we simply just redraw the same vertices that we have saved.
	//
	if (layerVerticesCount[LAYER_OBJ] > 0)
	{
		S9xCommitLayerSection(true, LAYER_OBJ, sub);

		return;
	}
	
#ifdef MK_DEBUG_RTO
	if(Settings.BGLayering) fprintf(stderr, "Entering DrawOBJS() for %d-%d\n", GFX.StartY, GFX.EndY);
#endif
	CHECK_SOUND();

	//printf ("--------------------\n");

	BG.BitShift = 4;
	BG.TileShift = 5;
	BG.TileAddress = PPU.OBJNameBase;
	BG.StartPalette = 128;
	BG.PaletteShift = 4;
	BG.PaletteMask = 7;
	BG.Buffer = IPPU.TileCache [TILE_4BIT];
	BG.Buffered = IPPU.TileCached [TILE_4BIT];
	BG.NameSelect = PPU.OBJNameSelect;
	BG.DirectColourMode = FALSE;
	BG.Depth = depth;

	GFX.PixSize = 1;
	
	// Wonder what is the best value for this to get the optimal performance? 
	if (PPU.PriorityDrawFromSprite >= 0 && GFX.EndY - LayerRender.startY[LAYER_OBJ] >= 16)
	{
		//printf ("Fast OBJ draw %d\n", PPU.PriorityDrawFromSprite);
		// Clear all heights
		for (int i = 0; i < 128;)
		{
			OBJList[i++].Height = 0;
			OBJList[i++].Height = 0;
			OBJList[i++].Height = 0;
			OBJList[i++].Height = 0;
			OBJList[i++].Height = 0;
			OBJList[i++].Height = 0;
			OBJList[i++].Height = 0;
			OBJList[i++].Height = 0;
		}

		int FirstSprite = PPU.PriorityDrawFromSprite;

		for(uint32 Y=LayerRender.startY[LAYER_OBJ]; Y<=GFX.EndY; Y++)
		{
			for (int I = GFX.OBJLines[Y].OBJCount - 1; I >= 0; I --)
			{
				int S = GFX.OBJLines[Y].OBJ[I].Sprite;
				if (S < 0) continue;

				if (OBJList[S].Height == 0)
				{
					OBJList[S].Y = Y;
					OBJList[S].StartLine = GFX.OBJLines[Y].OBJ[I].Line;
					OBJList[S].Clipped = false;
				}

				// The 32-sprite limit can skip some of a sprite's lines.
				int height = Y - OBJList[S].Y;
				if (OBJList[S].Height != height)
					OBJList[S].Clipped = true;
				OBJList[S].Height = height + 1;
			}

			int objCount = GFX.OBJLines[Y].OBJCount;
			OBJLastPos[Y] = objCount < 32 ? 127 : (GFX.OBJLines[Y].OBJ[objCount - 1].Sprite - FirstSprite) & 0x7F;
			OBJCutPos[Y] = -1;
			if (GFX.OBJLines[Y].Tiles >= 0) continue;

			int tilesLeft = OBJ_TILES_PER_LINE;
			for (int I = GFX.OBJLines[Y].OBJCount - 1; I >= 0; I --)
			{
				int S = GFX.OBJLines[Y].OBJ[I].Sprite;
				if (S < 0) continue;

				int visibleTiles = GFX.OBJVisibleTiles[S];
				if (tilesLeft < visibleTiles)
				{
					if (OBJCutPos[Y] < 0)
					{
						OBJCutPos[Y] = (S - FirstSprite) & 0x7F;
						OBJCutTiles[Y] = tilesLeft;
						tilesLeft = 0;
					}
					OBJList[S].Clipped = true;
				}
				else
					tilesLeft -= visibleTiles;
			}
		}

		int StartDrawingSprite = (FirstSprite - 1) & 0x7F;
		int S = StartDrawingSprite;
		do {
			if (OBJList[S].Height)
			{
				int Height = OBJList[S].Height;
				int Y = OBJList[S].Y;
				int StartLine = OBJList[S].StartLine;
				
				int priorityOffset = (PPU.OBJ[S].Priority + 1) * 3 * 256 + depth;
				bool isVFlipped = PPU.OBJ[S].VFlip;
				bool isHFlipped = PPU.OBJ[S].HFlip;
				int objWidth = GFX.OBJWidths[S];
				int objPos = (S - FirstSprite) & 0x7F;

				while (Height > 0)
				{
					int BaseTile = (((StartLine<<1) + (PPU.OBJ[S].Name&0xf0))&0xf0) | (PPU.OBJ[S].Name&0x100) | (PPU.OBJ[S].Palette << 10);
					int TileX = PPU.OBJ[S].Name & 0x0f;
					int TileLine = (StartLine&7);
					int TileInc = 1;
					int TileHeight = 8 - TileLine;
					if (isVFlipped)
					{
						TileHeight = TileLine + 1;
						TileLine = 7 - TileLine;
						BaseTile |= V_FLIP;
					}
					
					if (TileHeight > Height)
						TileHeight = Height;

					int tiles = objWidth >> 3;
					if (OBJList[S].Clipped)
					{
						// Split where the tile count changes.
						tiles = S9xGetOBJTilesOnLine(objPos, Y, objWidth >> 3);
						int lines = 1;
						while (lines < TileHeight && S9xGetOBJTilesOnLine(objPos, Y + lines, objWidth >> 3) == tiles)
							lines++;
						TileHeight = lines;
					}

					if (isHFlipped)
					{
						TileX = (TileX + (objWidth >> 3) - 1) & 0x0f;
						BaseTile |= H_FLIP;
						TileInc = -1;
					}

					int X=PPU.OBJ[S].HPos;
					X = (X == -256) ? 256 : X;

					//if (!clipcount)
					{
						// No clipping at all.
						//
						for (; X<=256 && X<PPU.OBJ[S].HPos+objWidth; X += 8)
						{
							// Offscreen tiles on the left don't count.
							if (X > -8 && --tiles < 0) break;
							S9xDrawOBJTileHardware2 (sub, priorityOffset, BaseTile|TileX, X, Y, TileLine, TileHeight);
							TileX=(TileX+TileInc) & 0x0f;

						}
					}
					Height -= TileHeight;
					Y += TileHeight;

					if (isVFlipped)
					{
						// 16x32 sprites flip as two 16x16 halves.
						StartLine -= TileHeight;
						if (StartLine < 0)
							StartLine += objWidth * 2;
					}
					else
						StartLine += TileHeight;
				}
			}

			S = (S-1) & 0x7F;
		} while (S != StartDrawingSprite);
	}
	else
	{
		int priorityDepthOffset = depth + 768; // Pre-calculate (1 * 3 * 256 + depth)

		for(uint32 Y=LayerRender.startY[LAYER_OBJ]; Y<=GFX.EndY; Y++)
		{
			const auto& objLine = GFX.OBJLines[Y];
			int tilesLeft = OBJ_TILES_PER_LINE;

				for (int I = objLine.OBJCount - 1; I >= 0; I --)
			{
				const auto& obj = GFX.OBJLines[Y].OBJ[I];

				int S = obj.Sprite;
				if (S < 0) continue;

				if (tilesLeft <= 0) break;
				int tiles = tilesLeft;
				tilesLeft -= GFX.OBJVisibleTiles[S];

				SOBJ ppuObj = PPU.OBJ[S];
				int BaseTile = (((obj.Line<<1) + (ppuObj.Name&0xf0))&0xf0) | (ppuObj.Name&0x100) | (ppuObj.Palette << 10);
				int TileX = ppuObj.Name & 0x0f;
				int TileLine = obj.Line & 7;
				bool isHFlipped = ppuObj.HFlip;
				int TileInc = isHFlipped ? -1 : 1;
				if (isHFlipped)
				{
					TileX = (TileX + (GFX.OBJWidths[S] >> 3) - 1) & 0x0f;
					BaseTile |= H_FLIP;
				}
		
				int X = (ppuObj.HPos == -256) ? 256 : ppuObj.HPos;
				int endX = X + GFX.OBJWidths[S];
		
				while (X <= 256 && X < endX)
				{
					if (X > -8 && --tiles < 0) break;

					S9xDrawOBJTileHardware2(sub, 
						priorityDepthOffset + ppuObj.Priority * 768, 
						BaseTile | TileX, X, Y, TileLine, 1);
		
					TileX = (TileX + TileInc) & 0x0f;
					X += 8;
				}
			}
		}
	}

	layerVerticesCount[LAYER_OBJ] = GPU3DS.vertices[VBO_SCENE_TILE].count;

	if (layerVerticesCount[LAYER_OBJ] > 0)
		S9xCommitLayerSection(false, LAYER_OBJ, sub);
}


//---------------------------------------------------------------------------
// Update one of the 256 mode 7 tiles with the latest texture.
// (uses a 256 color palette)
//---------------------------------------------------------------------------
void S9xPrepareMode7UpdateCharTile(int tileNumber)
{
	uint8 *charMap = &Memory.VRAM[1];	
	cache3dsCacheSnesTileToMode7TexturePosition( 
		&charMap[tileNumber * 128], GFX.ScreenColors, tileNumber, &IPPU.Mode7CharPaletteMask[tileNumber]); 
}


//---------------------------------------------------------------------------
// Update one of the 256 mode 7 tiles with the latest texture.
// (uses a 128 color palette)
//---------------------------------------------------------------------------
void S9xPrepareMode7ExtBGUpdateCharTile(int tileNumber)
{
	uint8 *charMap = &Memory.VRAM[1];	
	cache3dsCacheSnesTileToMode7TexturePosition( \
		&charMap[tileNumber * 128], GFX.ScreenColors128, tileNumber, &IPPU.Mode7CharPaletteMask[tileNumber]); \
}

//---------------------------------------------------------------------------
// Check to see if it is necessary to update the tile to the
// full texture.
//---------------------------------------------------------------------------

// Returns one bit per group of 8 colours that changed since the tiles were last cached.
// Colours restored before the next Mode 7 section must not trigger a tilemap scan.
static uint32 S9xMode7UpdateCachedColors()
{
	static uint16 cachedColors[256];
	uint32 changedGroups = 0;

	for (int group = 0; group < 32; group++)
	{
		uint16 *colors = &IPPU.ScreenColors[group * 8];
		uint16 *cached = &cachedColors[group * 8];

		if (memcmp(cached, colors, 8 * sizeof(uint16)) != 0)
		{
			memcpy(cached, colors, 8 * sizeof(uint16));
			changedGroups |= 1u << group;
		}
	}

	return changedGroups;
}

// Char-used gate: which tile numbers the tilemap references, 
// so the palette-dirty pass can skip the 16384-cell scan 
// when only off-plane chars changed (e.g. SMK static track)
void S9xPrepareMode7CheckAndMarkPaletteChangedTiles(uint32 changedGroups)
{
	for (int c = 0; c < 256; c++)
	{
		if (changedGroups & IPPU.Mode7CharPaletteMask[c])
		{
			IPPU.Mode7CharDirtyFlag[c] = 2;

			// Always dirty, but scan now only if the char is on the map.
			// Off-map chars re-cache later via REGISTER_2118,
			// repeated tile 0 in S9xMode7UpdateRepeatedTile0.
			if (!IPPU.Mode7CharUsedValid || IPPU.Mode7CharUsed[c])
				IPPU.Mode7CharDirtyFlagCount = 1;
		}
	}
}

static void S9xMode7BuildColorsRGBA4(uint16 *dest, const uint16 *colors, bool extbg)
{
	if (!extbg)
	{
		for (int i = 0; i < 256; i++)
			dest[i] = GFX.ScreenRGB555toRGBA4[colors[i]];
		return;
	}

	// Prepare the 128 color palette by duplicate colors from 0-127 to 128-255
	//
	// Low priority (set the alpha to 0xe, and make use of the inprecise
	// floating point math to achieve the same alpha translucency)
	//
	for (int i = 0; i < 128; i++)
		dest[i] = GFX.ScreenRGB555toRGBA4[colors[i]] & 0xfffe;
	// High priority
	for (int i = 0; i < 128; i++)
		dest[i + 128] = GFX.ScreenRGB555toRGBA4[IPPU.ScreenColors[i]];
	// 0x80 is BG2 colour 0 with the priority bit: transparent
	dest[128] = 0;
}

void S9xPrepareMode7CheckAndUpdateCharTiles()
{
	uint8 *tileMap = &Memory.VRAM[0];
	uint8 *charDirtyFlag = IPPU.Mode7CharDirtyFlag;

	//register int tileNumber;
	int tileNumber;
	uint8 charFlag;

	// Clear first to drop stale entries
	for (int c = 0; c < 256; c++)
		IPPU.Mode7CharUsed[c] = false;

	#define CACHE_MODE7_TILE \
			tileNumber = tileMap[i * 2]; \
			IPPU.Mode7CharUsed[tileNumber] = true; \
			charFlag = charDirtyFlag[tileNumber]; \
			if (charFlag) \
			{  \
				gpu3dsSetMode7TileModified(i, tileNumber); \
				if (charFlag == 2) \
				{ \
					S9xPrepareMode7UpdateCharTile(tileNumber); \
					charDirtyFlag[tileNumber] = 1; \
				} \
			} \
			i++; 

	#define CACHE_MODE7_EXTBG_TILE \
			tileNumber = tileMap[i * 2]; \
			IPPU.Mode7CharUsed[tileNumber] = true; \
			charFlag = charDirtyFlag[tileNumber]; \
			if (charFlag) \
			{  \
				gpu3dsSetMode7TileModified(i, tileNumber); \
				if (charFlag == 2) \
				{ \
					S9xPrepareMode7ExtBGUpdateCharTile(tileNumber); \
					charDirtyFlag[tileNumber] = 1; \
				} \
			} \
			i++; 

	// Bug fix: The logic for the test was previously wrong.
	// This fixes some of the mode 7 tile problems in Secret of Mana.
	//
	//if (!Memory.FillRAM [0x2133] & 0x40)
	if (!IPPU.Mode7EXTBGFlag)
	{
		// Normal BG with 256 colours
		//
		for (int i = 0; i < 16384; )
		{
			CACHE_MODE7_TILE
			CACHE_MODE7_TILE
			CACHE_MODE7_TILE
			CACHE_MODE7_TILE
			
			CACHE_MODE7_TILE
			CACHE_MODE7_TILE
			CACHE_MODE7_TILE
			CACHE_MODE7_TILE

			CACHE_MODE7_TILE
			CACHE_MODE7_TILE
			CACHE_MODE7_TILE
			CACHE_MODE7_TILE

			CACHE_MODE7_TILE
			CACHE_MODE7_TILE
			CACHE_MODE7_TILE
			CACHE_MODE7_TILE
		}
	}
	else
	{
		S9xMode7BuildColorsRGBA4(GFX.ScreenColors128, GFX.ScreenColors, IPPU.Mode7EXTBGFlag == MODE7_FORMAT_EXTBG);

		// Ext BG with 128 colours, or BG1 with 256 colours in a split frame
		//
		for (int i = 0; i < 16384; )
		{
			CACHE_MODE7_EXTBG_TILE
			CACHE_MODE7_EXTBG_TILE
			CACHE_MODE7_EXTBG_TILE
			CACHE_MODE7_EXTBG_TILE
			
			CACHE_MODE7_EXTBG_TILE
			CACHE_MODE7_EXTBG_TILE
			CACHE_MODE7_EXTBG_TILE
			CACHE_MODE7_EXTBG_TILE

			CACHE_MODE7_EXTBG_TILE
			CACHE_MODE7_EXTBG_TILE
			CACHE_MODE7_EXTBG_TILE
			CACHE_MODE7_EXTBG_TILE

			CACHE_MODE7_EXTBG_TILE
			CACHE_MODE7_EXTBG_TILE
			CACHE_MODE7_EXTBG_TILE
			CACHE_MODE7_EXTBG_TILE

		}
	}

	IPPU.Mode7CharUsedValid = true;
}


// BG1 on its own uses the normal 256 colour plane
inline bool S9xMode7NeedsExtBG()
{
	return (Memory.FillRAM [0x2133] & 0x40) && ((GFX.r212c | GFX.r212d) & 3) != 1;
}

uint32 Mode7DeferredTilemap[16384 / 32];
bool   Mode7HasDeferredTilemap = false;

static void S9xApplyMode7DeferredTilemap()
{
	for (int w = 0; w < 16384 / 32; w++)
	{
		uint32 bits = Mode7DeferredTilemap[w];
		Mode7DeferredTilemap[w] = 0;

		for (; bits; bits &= bits - 1)
		{
			int i = (w << 5) + __builtin_ctz(bits);
			gpu3dsSetMode7TileModified(i, Memory.VRAM[i * 2]);
		}
	}
	Mode7HasDeferredTilemap = false;
}

// A split frame switches EXTBG between two drawn Mode 7 areas (Magic Boy intro).
// The areas share the chars but not the palette, so each later area gets its own tile set.
static struct
{
	uint8  area;                // tile set of the current area, 0 = the normal one
	uint8  extbgBit;            // $2133 bit 6 of the current area
	bool   split;               // EXTBG switched in this frame, or in the previous one until the first prepare
	uint16 colors[MODE7_TILE_SETS][256];
} Mode7Areas;

// Points the atlas cells under the current section to the tile set of its area.
// If two areas show the same cell, the lower one wins.
static void S9xMode7AssignAreaCells()
{
	int prevRow = -1, prevX = 0, prevA = 0;

	for (int Y = GFX.StartY; Y <= (int)GFX.EndY; Y++)
	{
		struct SLineMatrixData *p = &LineMatrixData [Y];

		int HOffset = ((int) LineData [Y].BG[0].HOffset << M7) >> M7;
		int VOffset = ((int) LineData [Y].BG[0].VOffset << M7) >> M7;
		int CentreX = ((int) p->CentreX << M7) >> M7;
		int CentreY = ((int) p->CentreY << M7) >> M7;

		int yy = Y + CLIP_10_BIT_SIGNED(VOffset - CentreY);
		int xx = CLIP_10_BIT_SIGNED(HOffset - CentreX);
		int a = p->MatrixA;
		int c = p->MatrixC;

		// the GPU samples at pixel centers
		int x = a * xx + p->MatrixB * yy + (CentreX << 8) + (a >> 1);
		int y = c * xx + p->MatrixD * yy + (CentreY << 8) + (c >> 1);

		// unrotated: lines within the same tile row touch the same cells
		int row = c == 0 ? (y >> 11) & 0xffff : -1;
		if (row >= 0 && row == prevRow && x == prevX && a == prevA)
			continue;
		prevRow = row;
		prevX = x;
		prevA = a;

		int prevCell = -1;
		for (int i = 0; i < 256; i++, x += a, y += c)
		{
			if (PPU.Mode7Repeat && ((x | y) & ~0x3ffff))
				continue;

			int cell = ((y >> 4) & 0x3f80) | ((x >> 11) & 0x7f);
			if (cell == prevCell)
				continue;
			prevCell = cell;

			gpu3dsSetMode7TileModified(cell, Mode7Areas.area * 256 + Memory.VRAM[cell * 2]);

			// back to the normal tile set in the next frame
			Mode7DeferredTilemap[cell >> 5] |= 1u << (cell & 31);
		}
	}
	Mode7HasDeferredTilemap = true;
}

static void S9xMode7UpdateArea()
{
	uint16 *cachedColors = Mode7Areas.colors[Mode7Areas.area];
	uint16 colors[256];
	S9xMode7BuildColorsRGBA4(colors, IPPU.ScreenColors, S9xMode7NeedsExtBG());

	if (memcmp(cachedColors, colors, sizeof(colors)) != 0)
	{
		uint32 paletteMask;
		memcpy(cachedColors, colors, sizeof(colors));
		for (int c = 0; c < 256; c++)
			cache3dsCacheSnesTileToMode7TexturePosition(&Memory.VRAM[1 + c * 128], colors, Mode7Areas.area * 256 + c, &paletteMask);
	}

	S9xMode7AssignAreaCells();
}

//---------------------------------------------------------------------------
// Prepare the Mode 7 texture. This will be done only once in a single frame,
// or again if BG2 is switched on mid-frame.
//---------------------------------------------------------------------------
void S9xPrepareMode7()
{
	// A second call in the same frame must not pick up writes meant for the next one.
	if (Mode7HasDeferredTilemap && !IPPU.Mode7Prepared)
		S9xApplyMode7DeferredTilemap();

	// BG2 never uses direct colour. With both BGs on, BG1 only shows where the priority bit is clear.
	bool needsExtBG = S9xMode7NeedsExtBG();
	uint8 extbg = needsExtBG ? MODE7_FORMAT_EXTBG : Mode7Areas.split ? MODE7_FORMAT_BG1_RGBA4 : MODE7_FORMAT_BG1;
	uint8 directColour = (GFX.r2130 & 1) && (!needsExtBG || (GFX.r212c | GFX.r212d) & 1);

	uint32 changedGroups = S9xMode7UpdateCachedColors();

	// Re-cache all tiles when the colour source changes
	//
	if (extbg != IPPU.Mode7EXTBGFlag || directColour != IPPU.Mode7DirectColourFlag)
	{
		IPPU.Mode7EXTBGFlag = extbg;
		IPPU.Mode7DirectColourFlag = directColour;
		changedGroups = 0xffffffff;
	}

	// Prepare the palette
	//
    if (directColour) 
    { 
		if (IPPU.DirectColourMapsNeedRebuild)
		{ 
			S9xBuildDirectColourMaps ();
			changedGroups = 0xffffffff;
		} 
		GFX.ScreenColors = DirectColourMaps [0]; 
    } 
    else 
	{
		GFX.ScreenColors = IPPU.ScreenColors;
	}

	// If any of the palette colours in a palette group have changed, 
	// then we must refresh all tiles having those colours in that group.
	//
	if (changedGroups)
	{
		// EXTBG pixels 0x80-0xff use colours 0-127, but the char masks record them as groups 16-31
		if (IPPU.Mode7EXTBGFlag)
			changedGroups |= changedGroups << 16;

		S9xPrepareMode7CheckAndMarkPaletteChangedTiles(changedGroups);
	}

	// If any of the characters are updated due to palette changes,
	// or due to change in the bitmaps, then cache the new characters and
	// update the entire map.
	//
	if (IPPU.Mode7CharDirtyFlagCount)
	{
		// chars may have changed: decode the other tile sets again
		memset(Mode7Areas.colors, 0, sizeof(Mode7Areas.colors));

		S9xPrepareMode7CheckAndUpdateCharTiles();

		for (int i = 0; i < 256; )
		{
			uint8 f1, f2, f3, f4;
	
			// We are loading the flags this way to force GCC
			// to re-arrange instructions to avoid the 3-cycle latency.
			//
			#define UPDATE_CHAR_FLAG \
				f1 = IPPU.Mode7CharDirtyFlag[i];   \
				f2 = IPPU.Mode7CharDirtyFlag[i+1]; \
				f3 = IPPU.Mode7CharDirtyFlag[i+2]; \
				f4 = IPPU.Mode7CharDirtyFlag[i+3]; \
				if (f1 == 1) { IPPU.Mode7CharDirtyFlag[i] = 0; }   \
				if (f2 == 1) { IPPU.Mode7CharDirtyFlag[i+1] = 0; } \
				if (f3 == 1) { IPPU.Mode7CharDirtyFlag[i+2] = 0; } \
				if (f4 == 1) { IPPU.Mode7CharDirtyFlag[i+3] = 0; } \
				i += 4; 
	
			UPDATE_CHAR_FLAG
			UPDATE_CHAR_FLAG
			UPDATE_CHAR_FLAG
			UPDATE_CHAR_FLAG
	
		}
	
		IPPU.Mode7CharDirtyFlagCount = 0;
	}
}

// Repeated tile 0 may not be on the map, so the map scan can miss it (SMK Bowser Castle).
// Checked for every section, since $211A can change mid-frame.
static void S9xMode7UpdateRepeatedTile0()
{
	if (PPU.Mode7Repeat != 3 || IPPU.Mode7CharDirtyFlag[0] != 2)
		return;

	if (!IPPU.Mode7EXTBGFlag)
		S9xPrepareMode7UpdateCharTile(0);
	else
	{
		S9xMode7BuildColorsRGBA4(GFX.ScreenColors128, GFX.ScreenColors, IPPU.Mode7EXTBGFlag == MODE7_FORMAT_EXTBG);
		S9xPrepareMode7ExtBGUpdateCharTile(0);
	}

	// decoded, but map cells using it are still marked by the next scan
	IPPU.Mode7CharDirtyFlag[0] = 1;
	GPU3DSExt.mode7Tile0Outdated = true;
}

static void S9xUpdateMode7(bool visible)
{
	uint8 extbgBit = Memory.FillRAM [0x2133] & 0x40;

	if (!IPPU.Mode7Prepared)
	{
		S9xPrepareMode7();
		IPPU.Mode7Prepared = 1;
		Mode7Areas.area = 0;
		Mode7Areas.split = false;
	}

	if (!visible)
		return;

	if (!IPPU.Mode7Drawn)
		Mode7Areas.extbgBit = extbgBit;
	else if (extbgBit != Mode7Areas.extbgBit)
	{
		Mode7Areas.extbgBit = extbgBit;
		Mode7Areas.split = true;

		// All areas share the atlas format. If it doesn't fit yet, split from the next frame on.
		if (IPPU.Mode7EXTBGFlag != MODE7_FORMAT_BG1 && Mode7Areas.area < MODE7_TILE_SETS - 1)
			Mode7Areas.area++;
	}

	if (Mode7Areas.area)
		S9xMode7UpdateArea();
	else if (IPPU.Mode7EXTBGFlag != MODE7_FORMAT_EXTBG && S9xMode7NeedsExtBG())
		S9xPrepareMode7();

	S9xMode7UpdateRepeatedTile0();
}

//---------------------------------------------------------------------------
// Draws the Mode 7 background.
//---------------------------------------------------------------------------
void S9xDrawBackgroundMode7Hardware(int bg, bool8 sub, int depth, bool highPriority)
{
	int hiShift = GPU3DSExt.render2x.enabled ? 1 : 0;

	for (int Y = (int)LayerRender.startY[bg]; Y <= (int)GFX.EndY; Y++)
	{
		struct SLineMatrixData *p = &LineMatrixData [Y];

		int HOffset = ((int) LineData [Y].BG[0].HOffset << M7) >> M7; 
		int VOffset = ((int) LineData [Y].BG[0].VOffset << M7) >> M7; 
	
		int CentreX = ((int) p->CentreX << M7) >> M7; 
		int CentreY = ((int) p->CentreY << M7) >> M7; 

		int Left = 0;
		int Right = 256;
		int m7Left = Left;
		int m7Right = Right;

		// Bug fix: The mode 7 flipping problem.
		//
		int yy = Y;
		if (PPU.Mode7VFlip) 
			yy = 255 - Y; 
		if (PPU.Mode7HFlip) 
		{
			m7Left = 255 - m7Left;
			m7Right = 255 - m7Right;
		}

		// Bug fix: Used the original CLIP_10_BIT_SIGNED from Snes9x
		// This fixes the intro for Super Chase HQ.
		yy = yy + CLIP_10_BIT_SIGNED(VOffset - CentreY);
		int xx0 = m7Left + CLIP_10_BIT_SIGNED(HOffset - CentreX);
		int xx1 = m7Right + CLIP_10_BIT_SIGNED(HOffset - CentreX);

		int BB = p->MatrixB * yy + (CentreX << 8); 
		int DD = p->MatrixD * yy + (CentreY << 8); 

		int AA0 = p->MatrixA * xx0; 
		int CC0 = p->MatrixC * xx0; 
		int AA1 = p->MatrixA * xx1; 
		int CC1 = p->MatrixC * xx1;
		
    	float tx0 = (float)(AA0 + BB) * INV_M7_SCALE;
		float ty0 = (float)(CC0 + DD) * INV_M7_SCALE;
		float tx1 = (float)(AA1 + BB) * INV_M7_SCALE;
		float ty1 = (float)(CC1 + DD) * INV_M7_SCALE;

		// using -16384 for the geometry shader to detect mode 7
		gpu3dsAddMode7LineVertexes(Left << hiShift, Y+depth, Right << hiShift, -16384, tx0, ty0, tx1, ty1);
	}

	layerVerticesCount[bg] = GPU3DS.vertices[VBO_SCENE_MODE7_LINE].count;

	if (layerVerticesCount[bg] > 0)
		S9xCommitMode7LayerSection(false, bg, sub, SNES_MODE7_FULL, highPriority);
}

//---------------------------------------------------------------------------
// Draws the Mode 7 background (with repeat tile0)
//---------------------------------------------------------------------------
void S9xDrawBackgroundMode7HardwareRepeatTile0(int bg, bool8 sub, int depth, bool highPriority)
{
	bool verticesUpdated = false;
	int hiShift = GPU3DSExt.render2x.enabled ? 1 : 0;
	
	for (int Y = (int)LayerRender.startY[bg]; Y <= (int)GFX.EndY; Y++)
	{
		struct SLineMatrixData *p = &LineMatrixData [Y];

		int HOffset = ((int) LineData [Y].BG[0].HOffset << M7) >> M7; 
		int VOffset = ((int) LineData [Y].BG[0].VOffset << M7) >> M7; 
	
		int CentreX = ((int) p->CentreX << M7) >> M7; 
		int CentreY = ((int) p->CentreY << M7) >> M7; 
		
		uint32 Left = 0;
		uint32 Right = 256;
 
		int yy = Y;

		// Bug fix: Used the original CLIP_10_BIT_SIGNED from Snes9x
		// This fixes the intro for Super Chase HQ.
		yy = yy + CLIP_10_BIT_SIGNED(VOffset - CentreY);
		int xx0 = Left + CLIP_10_BIT_SIGNED(HOffset - CentreX);
		int xx1 = Right + CLIP_10_BIT_SIGNED(HOffset - CentreX);

		int BB = p->MatrixB * yy + (CentreX << 8); 
		int DD = p->MatrixD * yy + (CentreY << 8); 

		int AA0 = p->MatrixA * xx0; 
		int CC0 = p->MatrixC * xx0; 
		int AA1 = p->MatrixA * xx1; 
		int CC1 = p->MatrixC * xx1;

    	float tx0 = (float)(AA0 + BB) * INV_M7_SCALE;
		float ty0 = (float)(CC0 + DD) * INV_M7_SCALE;
		float tx1 = (float)(AA1 + BB) * INV_M7_SCALE;
		float ty1 = (float)(CC1 + DD) * INV_M7_SCALE;

		// This is used for repeating tile 0.
		// So the texture is completely within the 0-1024 boundary,
		// the tile 0 will not show up anyway, so we will skip drawing 
		// tile 0.
		//
		bool withinTexture = true;
		if (tx0 < 0 || tx0 > 1024) withinTexture = false;
		else if (ty0 < 0 || ty0 > 1024) withinTexture = false;
		else if (tx1 < 0 || tx1 > 1024) withinTexture = false;
		else if (ty1 < 0 || ty1 > 1024) withinTexture = false;

		if (!withinTexture)
		{
			// using -16384 for the geometry shader to detect mode 7
			gpu3dsAddMode7LineVertexes(Left << hiShift, Y+depth, Right << hiShift, -16384, tx0, ty0, tx1, ty1);

			verticesUpdated = true;
		}
	}

	if (verticesUpdated)
		S9xCommitMode7LayerSection(false, bg, sub, SNES_MODE7_TILE_0, highPriority);
}


//---------------------------------------------------------------------------
// Renders the screen from GFX.StartY to GFX.EndY
//---------------------------------------------------------------------------

void S9xRenderScreenHardware (bool8 sub)
{
	GFX.pCurrentClip = &IPPU.Clip[sub ? 1 : 0];

	bool8 bgEnabled[5];
	
	int bgAlpha[6]; // including backdrop alpha
	bool isMode5or6 = PPU.BGMode == 5 || PPU.BGMode == 6;

    if (!isMode5or6 && !GFX.Pseudo) {
        int alpha = (GFX.r2131 & 0x40) ? ALPHA_0_5 : ALPHA_1_0;
        
        for (int i = 0; i < 6; i++) {
            bgAlpha[i] = SUB_OR_ADD(i) ? alpha : ALPHA_ZERO;
        }
    } else {
        for (int i = 0; i < 6; i++) {
            bgAlpha[i] = ALPHA_0_5;
        }
    }
	
    if (!sub) {
        for (int i = 0; i < 5; i++) {
			// also set bgEnabled[i] to false if the previous subscreen call resulted in zero tiles
            bgEnabled[i] = ON_MAIN(i) && layerVerticesCount[i] != 0 && LAYER_BUILD_ENABLED(i);
        }
    } else {
        if (!isMode5or6) {
            for (int i = 0; i < 5; i++) {
                bgEnabled[i] = (GFX.Pseudo ? ON_SUB_PSEUDO(i) : ON_SUB(i)) && LAYER_BUILD_ENABLED(i);
            }
        } else {
            for (int i = 0; i < 5; i++) {
                bgEnabled[i] = ON_SUB_HIRES(i) && LAYER_BUILD_ENABLED(i);
            }
        }
    }

	#define DRAW_4COLOR_BG_INLINE(bg, p, d0, d1) \
		if (bgEnabled[bg] && LayerRender.shouldRenderThisSegment[bg]) \
			S9xDrawBackgroundHardwarePriority0Inline_4Color (PPU.BGMode, bg, sub, d0 * 256 + bgAlpha[bg], d1 * 256 + bgAlpha[bg]); \

	#define DRAW_16COLOR_BG_INLINE(bg, p, d0, d1) \
		if (bgEnabled[bg] && LayerRender.shouldRenderThisSegment[bg]) \
			S9xDrawBackgroundHardwarePriority0Inline_16Color (PPU.BGMode, bg, sub, d0 * 256 + bgAlpha[bg], d1 * 256 + bgAlpha[bg]); \

	#define DRAW_256COLOR_BG_INLINE(bg, p, d0, d1) \
		if (bgEnabled[bg] && LayerRender.shouldRenderThisSegment[bg]) \
			S9xDrawBackgroundHardwarePriority0Inline_256Color (PPU.BGMode, bg, sub, d0 * 256 + bgAlpha[bg], d1 * 256 + bgAlpha[bg]); \

	#define DRAW_4COLOR_OFFSET_BG_INLINE(bg, p, d0, d1) \
		if (bgEnabled[bg] && LayerRender.shouldRenderThisSegment[bg]) \
			S9xDrawOffsetBackgroundHardwarePriority0Inline_4Color (PPU.BGMode, bg, sub, d0 * 256 + bgAlpha[bg], d1 * 256 + bgAlpha[bg]); \

	#define DRAW_16COLOR_OFFSET_BG_INLINE(bg, p, d0, d1) \
		if (bgEnabled[bg] && LayerRender.shouldRenderThisSegment[bg]) \
			S9xDrawOffsetBackgroundHardwarePriority0Inline_16Color (PPU.BGMode, bg, sub, d0 * 256 + bgAlpha[bg], d1 * 256 + bgAlpha[bg]); \

	#define DRAW_256COLOR_OFFSET_BG_INLINE(bg, p, d0, d1) \
		if (bgEnabled[bg] && LayerRender.shouldRenderThisSegment[bg]) \
			S9xDrawOffsetBackgroundHardwarePriority0Inline_256Color (PPU.BGMode, bg, sub, d0 * 256 + bgAlpha[bg], d1 * 256 + bgAlpha[bg]); \

	#define DRAW_16COLOR_HIRES_OFFSET_BG_INLINE(bg, p, d0, d1) \
		if (bgEnabled[bg] && LayerRender.shouldRenderThisSegment[bg]) \
			S9xDrawHiresOffsetBackgroundHardwarePriority0Inline_16Color (PPU.BGMode, bg, sub, d0 * 256 + bgAlpha[bg], d1 * 256 + bgAlpha[bg]); \

	#define DRAW_4COLOR_HIRES_BG_INLINE(bg, p, d0, d1) \
		if (bgEnabled[bg] && LayerRender.shouldRenderThisSegment[bg]) \
			S9xDrawHiresBackgroundHardwarePriority0Inline_4Color (PPU.BGMode, bg, sub, d0 * 256 + bgAlpha[bg], d1 * 256 + bgAlpha[bg]); \

	#define DRAW_16COLOR_HIRES_BG_INLINE(bg, p, d0, d1) \
		if (bgEnabled[bg] && LayerRender.shouldRenderThisSegment[bg]) \
			S9xDrawHiresBackgroundHardwarePriority0Inline_16Color (PPU.BGMode, bg, sub, d0 * 256 + bgAlpha[bg], d1 * 256 + bgAlpha[bg]); \

	if (LAYER_BUILD_ENABLED(LAYER_BACKDROP))
		S9xUpdateBackdropSections(!isMode5or6 && sub, sub, bgAlpha[LAYER_BACKDROP]);
	renderState.textureEnv = TEX_ENV_REPLACE_TEXTURE0_COLOR_ALPHA;
	renderState.textureOffset = TEX_OFFSET_NONE;

	if (bgEnabled[LAYER_OBJ] && LayerRender.shouldRenderThisSegment[LAYER_OBJ]) {
		S9xDrawOBJSHardware(sub, bgAlpha[LAYER_OBJ], 0);
	}

	// At 256px, textureOffset interleaves main/sub into a 512->256 box downsample.
	// With the prefilter it shifts the main screen 1px left instead,
	// so the main/sub blend averages adjacent columns before the downscale.
	SGPU_TEX_OFFSET hiresOffset = TEX_OFFSET_NONE;
	if (IPPU.Interlace && GPU3DSExt.render2x.enabled) {
		// A line covers two source rows: main draws the even one, sub the odd one below it.
		if (sub) hiresOffset = TEX_OFFSET_ROW;
	}
	else if (!sub && (!GPU3DSExt.render2x.enabled || GPU3DSExt.render2x.hiresPrefilter))
		hiresOffset = TEX_OFFSET_COLUMN;

    switch (PPU.BGMode) {
        case 0:
			DRAW_4COLOR_BG_INLINE(0, 0, 8, 11);
			DRAW_4COLOR_BG_INLINE(1, 0, 7, 10);
			DRAW_4COLOR_BG_INLINE(2, 0, 2, 5);
			DRAW_4COLOR_BG_INLINE(3, 0, 1, 4);

            break;
		case 1:
			DRAW_16COLOR_BG_INLINE(0, 0, 8, 11);
			DRAW_16COLOR_BG_INLINE(1, 0, 7, 10);
			DRAW_4COLOR_BG_INLINE(2, 0, 2, (PPU.BG3Priority ? 13 : 5));

			break;
        case 2:
			DRAW_16COLOR_OFFSET_BG_INLINE(0, 0, 5, 11);
			DRAW_16COLOR_OFFSET_BG_INLINE(1, 0, 2, 8);
            break;
        case 3:
			DRAW_256COLOR_BG_INLINE(0, 0, 5, 11);
			DRAW_16COLOR_BG_INLINE(1, 0, 2, 8);
            break;
        case 4:
			DRAW_256COLOR_OFFSET_BG_INLINE(0, 0, 5, 11);
			DRAW_4COLOR_OFFSET_BG_INLINE(1, 0, 2, 8);
            break;
        case 5:
			renderState.textureOffset = (MOSAIC_GATE(0) || MOSAIC_GATE(1)) ? TEX_OFFSET_NONE : hiresOffset;
			DRAW_16COLOR_HIRES_BG_INLINE(0, 0, 5, 11);
			DRAW_4COLOR_HIRES_BG_INLINE(1, 0, 2, 8);
            break;
        case 6:
			renderState.textureOffset = MOSAIC_GATE(0) ? TEX_OFFSET_NONE : hiresOffset;
			DRAW_16COLOR_HIRES_OFFSET_BG_INLINE(0, 0, 5, 11);
            break;

        case 7:
			#define DRAW_M7BG(bg, d, highPriority, tile0) \
				if (bgEnabled[bg] && LayerRender.shouldRenderThisSegment[bg]) \
				{ \
					int depth = bgAlpha[bg] + d*256; \
					/* the high priority pass would cover low priority pixels inside the map */ \
					if (tile0 && !highPriority) \
						S9xDrawBackgroundMode7HardwareRepeatTile0(bg, sub, depth, highPriority); \
					S9xDrawBackgroundMode7Hardware(bg, sub, depth, highPriority); \
				} \

			bool isTile0 = PPU.Mode7Repeat == 3;
            if (IPPU.Mode7EXTBGFlag && (Memory.FillRAM [0x2133] & 0x40)) {
                DRAW_M7BG(1, 2, 0, isTile0);
                DRAW_M7BG(1, 8, 1, isTile0);
            }

			DRAW_M7BG(0, 5, 0, isTile0);
        
			break;
    }
}

// ********************************************************************************************

//-----------------------------------------------------------
// Update and commit color math sections
// minor performance improvement by merging sections with same value and render state to reduce draw calls
//-----------------------------------------------------------

// Clip to main screen to black before color math
inline void S9xUpdateClipToBlackSections() {
	if ((GFX.r2130 & 0xc0) == 0) 
		return;

	u32 stencilValue = S9xComputeAndEnableStencilFunction(LAYER_BACKDROP, 0);

	if (!IPPU.WindowingEnabled && stencilValue == STENCIL_TEST_ENABLED_WINDOWING_DISABLED)
		return;

	DrawableSectionRenderState state;
	DrawableSectionValue value;

	value.color = 0xff;
	value.v2 = stencilValue;
	
	state.alphaBlending = ALPHA_BLENDING_KEEP_DEST_ALPHA;
	state.textureEnv = TEX_ENV_REPLACE_COLOR;
		
	VERTICAL_SECTION_ID id = VS_CLIP_TO_BLACK;
	u16 count = drawableSectionCount[id];
	
	DrawableVerticalSection *prevSection = count > 0
		? &drawableVerticalSections[id][count - 1]
		: NULL;

	bool extendSection = prevSection && prevSection->value.v2 == stencilValue;

	if (extendSection) 
		prevSection->endY = GFX.EndY;
	else
		S9xAddVerticalSection(id, drawableSectionCount[id]++, GFX.StartY, GFX.EndY, value, state);
}

inline void S9xUpdateColorMathSections()
{
	if ((GFX.r2130 & 0x30) == 0x30 && PPU.BGMode != 5 && PPU.BGMode != 6 && !GFX.Pseudo)
		return;

	u32 stencilValue = S9xComputeAndEnableStencilFunction(LAYER_BACKDROP, 1);

	if (!IPPU.WindowingEnabled && stencilValue == STENCIL_TEST_ENABLED_WINDOWING_DISABLED)
		return;

	bool modeHiRes = PPU.BGMode == 5 || PPU.BGMode == 6 || GFX.Pseudo;
	bool modeSub = (GFX.r2130 & 2) && (ANYTHING_ON_SUB || ADD_OR_SUB_ON_ANYTHING);
	int fixedColorFrom = 0;

	DrawableSectionValue value;
	DrawableSectionRenderState state;

	value.v2 = stencilValue;

	if (modeHiRes || modeSub)
	{
		state.textureEnv = TEX_ENV_REPLACE_TEXTURE0;
		// unused as a colour here: nonzero if the sub backdrop needs its own pass
		value.color = S9xSubBackdropMarked();
	}
	else
	{
		// Check if any fixed color section has actual color math
		bool colorMathEnabled = false;
		for (int i = fixedColorFrom; i < IPPU.FixedColorSections.Count; i++)
		{
			u32 color = IPPU.FixedColorSections.Section[i].Value;

			if (color != 0xff) {
				colorMathEnabled = true;
				fixedColorFrom = i;
				value.color = color;
				break;
			}
		}
		if (!colorMathEnabled)
			return;

		state.textureEnv = TEX_ENV_REPLACE_COLOR;
	}
	
	// set blending mode
	//
	// For hi-res modes, we will always do add / 2 blending
	// NOTE: This is not the SNES doing any blending, but
	// we are actually emulating the TV doing the blending 
	// of both main/sub screens!
	if (modeHiRes)
		state.alphaBlending = ALPHA_BLENDING_ADD_DIV2;
	else if (GFX.r2131 & 0x80) 
	{
		// We have to render the subscreen as long either of the
		// 212D and 2131 registers are set for any BGs.
		// This fixes Zelda's prologue's where the room is supposed to
		// be dark.
		if (GFX.r2131 & 0x40)
			state.alphaBlending = ALPHA_BLENDING_SUB_DIV2;
		else
			state.alphaBlending = ALPHA_BLENDING_SUB;
	} 
	else 
	{
		if (GFX.r2131 & 0x40)
			state.alphaBlending = ALPHA_BLENDING_ADD_DIV2;			
		else
			state.alphaBlending = ALPHA_BLENDING_ADD;
	}

	VERTICAL_SECTION_ID id = VS_COLOR_MATH;
	u16 count = drawableSectionCount[id];

	DrawableVerticalSection *prevSection = count > 0
		? &drawableVerticalSections[id][count - 1]
		: NULL;

	bool extendSection = prevSection 
		&& prevSection->value.packed == value.packed 
		&& prevSection->state.packed == state.packed;
			
	// hires/sub color math
	if (state.textureEnv == TEX_ENV_REPLACE_TEXTURE0) {

		if (extendSection)
			prevSection->endY = GFX.EndY;
		else
			S9xAddVerticalSection(id, drawableSectionCount[id]++, GFX.StartY, GFX.EndY, value, state);
	}
	else
	{
		for (int i = fixedColorFrom; i < IPPU.FixedColorSections.Count; i++)
		{
			VerticalSection *section = &IPPU.FixedColorSections.Section[i];

			uint32 color = section->Value;

			if (color == 0xff) {
				extendSection = false;
				prevSection = NULL;

				continue;
			}

			// we only need to compare color value for upcoming sections
			if (i != fixedColorFrom) {
				extendSection = prevSection != NULL && color == prevSection->value.color;
			}

			if (extendSection) {
				prevSection->endY = section->EndY;
			} else {
				value.color = color;
				S9xAddVerticalSection(id, drawableSectionCount[id]++, section->StartY, section->EndY, value, state);
				prevSection = &drawableVerticalSections[id][drawableSectionCount[id] - 1];				
			}
		}
	}
}

void S9xCommitClipToBlackAndColorMathSections() {
	u32 batchStencilTest;
	SGPU_ALPHA_BLENDINGMODE batchAlphaBlending;
	int renderWidth = GPU3DSExt.renderWidth;

	for (int i = VS_CLIP_TO_BLACK; i <= VS_COLOR_MATH; i++) {
		if (!drawableSectionCount[i])
			continue;
		
		renderState.alphaTest = i == VS_CLIP_TO_BLACK ? ALPHA_TEST_DISABLED : ALPHA_TEST_NE_ZERO;

		for (int j = 0; j < drawableSectionCount[i]; j++) {
			DrawableVerticalSection *section = &drawableVerticalSections[i][j];

			renderState.textureEnv = (SGPU_TEX_ENV)section->state.textureEnv;
			
			// hires/sub color math
			if (renderState.textureEnv == TEX_ENV_REPLACE_TEXTURE0) {
				gpu3dsAddTileVertexes(0, section->startY, renderWidth, section->endY + 1,
					0, section->startY, renderWidth, section->endY + 1, 0);

				renderState.textureBind = SNES_SUB;
				renderState.stencilTest = section->value.v2;
				renderState.alphaBlending = (SGPU_ALPHA_BLENDINGMODE)section->state.alphaBlending;

				if (!section->value.color) {
					gpu3dsCommitLayerSection(VBO_SCENE_TILE, LAYER_COLOR_MATH, &renderState);
				} else {
					// sub layers: halved
					renderState.alphaTest = ALPHA_TEST_LT_1_0;
					gpu3dsCommitLayerSection(VBO_SCENE_TILE, LAYER_COLOR_MATH, &renderState);

					// sub backdrop: unhalved, as two blends weighted by the main alpha (0.5)
					for (int k = 0; k < 2; k++)
						gpu3dsAddTileVertexes(0, section->startY, renderWidth, section->endY + 1,
							0, section->startY, renderWidth, section->endY + 1, 0);

					renderState.alphaTest = ALPHA_TEST_GTE_1_0;
					renderState.alphaBlending = renderState.alphaBlending == ALPHA_BLENDING_SUB_DIV2
						? ALPHA_BLENDING_SUB
						: ALPHA_BLENDING_ADD;
					gpu3dsCommitLayerSection(VBO_SCENE_TILE, LAYER_COLOR_MATH, &renderState);

					renderState.alphaTest = ALPHA_TEST_NE_ZERO;
				}
			}
			else
			{				
				// Batching for VS_CLIP_TO_BLACK is redundant but harmless since S9xUpdateClipToBlackLayerSections()
				// already ensures minimal sections. Kept for code uniformity.
				// for VS_COLOR_MATH we still can batch sections with different color but same render state properties
				bool startBatching = j == 0 || section->value.v2 != batchStencilTest 
					|| section->state.alphaBlending != batchAlphaBlending;

				if (startBatching) {
					// commit previous batch
					if (j != 0) {
						renderState.stencilTest = batchStencilTest;
						renderState.alphaBlending = batchAlphaBlending;
						gpu3dsCommitLayerSection(VBO_SCENE_RECT, LAYER_COLOR_MATH, &renderState);
					}
					
					// start new batch
					batchStencilTest = section->value.v2;
					batchAlphaBlending = (SGPU_ALPHA_BLENDINGMODE)section->state.alphaBlending;
				}
			
				gpu3dsAddRectangleVertexes(0, section->startY, GPU3DSExt.renderWidth, section->endY + 1, section->value.color);

				// commit last batch
				bool isLastBatch = j >= drawableSectionCount[i] - 1
					|| drawableVerticalSections[i][j + 1].state.textureEnv == TEX_ENV_REPLACE_TEXTURE0;
				
				if (isLastBatch) {
					renderState.stencilTest = batchStencilTest;
					renderState.alphaBlending = batchAlphaBlending;

					gpu3dsCommitLayerSection(VBO_SCENE_RECT, LAYER_COLOR_MATH, &renderState);
				}
			}
		}

		drawableSectionCount[i] = 0;
	}
}

//-----------------------------------------------------------
// Render brightness / forced blanking.
// Improves performance slightly.
//-----------------------------------------------------------
void S9xCommitBrightnessSection(VerticalSections *verticalSections)
{
	if (!verticalSections->Count || !LAYER_BUILD_ENABLED(LAYER_BRIGHTNESS))
		return;
	
	bool hasVertexes = false;
	for (int i = 0; i < verticalSections->Count; i++)
	{
		if (verticalSections->Section[i].Value == 0xF)
			continue;

		int32 alpha = 0xF - verticalSections->Section[i].Value;
		alpha |= alpha << 4;

		gpu3dsAddRectangleVertexes(
			0, verticalSections->Section[i].StartY,
			GPU3DSExt.renderWidth, verticalSections->Section[i].EndY + 1, alpha);
		hasVertexes = true;
	}

	if (hasVertexes) {
		renderState.alphaBlending = ALPHA_BLENDING_ENABLED;
		gpu3dsCommitLayerSection(VBO_SCENE_RECT, LAYER_BRIGHTNESS, &renderState);
	}
}

//-----------------------------------------------------------
// Draws the windows on the stencils.
//-----------------------------------------------------------
void S9xCommitWindowLRSection(VerticalSections *verticalSections)
{
	if (!verticalSections->Count) 
		return;

	int stencilEndX[10];
	int stencilMask[10];

	bool windowingEverEnabled = false;
	int hiShift = GPU3DSExt.render2x.enabled ? 1 : 0;
	
	for (int i = 0; i < verticalSections->Count; i++)
	{
		int startY = verticalSections->Section[i].StartY;

		if (!WindowingEnabled[startY])
			continue;

		WindowingEnabled[startY] = false;
		windowingEverEnabled = true;

		int endY = verticalSections->Section[i].EndY;

		int w1Left = verticalSections->Section[i].V1;
		int w1Right = verticalSections->Section[i].V2;
		int w2Left = verticalSections->Section[i].V3;
		int w2Right = verticalSections->Section[i].V4;

		ComputeClipWindowsForStenciling (w1Left, w1Right, w2Left, w2Right, stencilEndX, stencilMask);

		int startX = 0;
		for (int s = 0; s < 10; s++)
		{
			int endX = stencilEndX[s];
			int mask = stencilMask[s];
			gpu3dsAddRectangleVertexes(startX << hiShift, startY, endX << hiShift, endY + 1, (mask << 29));

			startX = endX;
			if (startX >= 256)
				break;
		}
	}

	if (windowingEverEnabled)
		gpu3dsCommitLayerSection(VBO_SCENE_RECT, LAYER_WINDOW_LR, &renderState);
}

// Checks if the current scanline range (GFX.StartY..GFX.EndY) is fully or partially covered by brightness=0 sections
// Returns false if the entire range is black (skip rendering)
// Trims GFX.StartY/EndY by black sections at the leading and trailing edge
bool S9xTrimBlackScanlines(VerticalSections *brightnessSections)
{
	for (int i = 0; i < brightnessSections->Count; i++)
	{
		VerticalSection *section = &brightnessSections->Section[i];

		if (section->Value != 0)
			continue;
		if (section->EndY < (int16)GFX.StartY)
			continue;
		if (section->StartY > (int16)GFX.EndY)
			break;

		// full coverage → skip entire section
		if (section->StartY <= (int16)GFX.StartY && section->EndY >= (int16)GFX.EndY)
			return false;

		// trim leading black scanlines, then look for a trailing black section
		if (section->StartY <= (int16)GFX.StartY) {
			GFX.StartY = section->EndY + 1;
			continue;
		}

		// trim trailing black scanlines
		if (section->EndY >= (int16)GFX.EndY)
			GFX.EndY = section->StartY - 1;

		// trailing trim done, or a gap in the middle: don't optimize, render it
		break;
	}

	return true;
}


// Computes the conservative static palette-16 footprint for a BG:
// all windows the BG's dispatch params can address.
static uint16 S9xComputeBgPalette16UsedMask(int bg)
{
    int paletteShift;
    int paletteMask = 7;
    int startPalette = 0;
    bool directColour = false;

    switch (PPU.BGMode)
    {
        case 0:
            paletteShift = 2;
            startPalette = bg << 5;
            break;
        case 1:
            if (bg == 2) { paletteShift = 2; }
            else if (bg < 2) { paletteShift = 4; }
            else return 0;
            break;
        case 2:
            if (bg < 2) { paletteShift = 4; }
            else return 0;
            break;
        case 3:
            if (bg == 0) {
                paletteShift = 0;
                directColour = (GFX.r2130 & 1) != 0;
            } else if (bg == 1) {
                paletteShift = 4;
            } else return 0;
            break;
        case 4:
            if (bg == 0) {
                paletteShift = 0;
                directColour = (GFX.r2130 & 1) != 0;
            } else if (bg == 1) {
                paletteShift = 2;
            } else return 0;
            break;
        case 5:
            if (bg == 0) { paletteShift = 4; }
            else if (bg == 1) { paletteShift = 2; }
            else return 0;
            break;
        case 6:
            if (bg == 0) { paletteShift = 4; }
            else return 0;
            break;
        case 7:
        default:
            // Mode 7 / unknown: conservative — always render.
            return 0xFFFFu;
    }

    if (directColour || paletteShift == 0)
        return 0xFFFFu;

    uint16 mask = 0;
    if (paletteShift == 4)
    {
        const int base = (startPalette >> 4) & 0xF;
        for (int p = 0; p <= paletteMask; p++)
            mask |= (uint16)(1u << ((base + p) & 0xF));
    }
    else // paletteShift == 2
    {
        for (int p = 0; p <= paletteMask; p++)
            mask |= (uint16)(1u << (((startPalette + (p << 2)) >> 4) & 0xF));
    }
    return mask;
}


//-----------------------------------------------------------
// Updates the screen using the 3D hardware.
//-----------------------------------------------------------

void S9xFlushDeferredLayers ()
{
    for (int i = 0; i < 5; i++) {
        if (LayerRender.startY[i] < (uint32)IPPU.CurrentLine) {
            S9xUpdateScreenHardware();
            return;
        }
    }
}

void S9xUpdateScreenHardware ()
{	
	t3dsStartTimer(TIMER_S9X_UPDATE_SCREEN);

    GFX.S = GFX.Screen;
    GFX.r2131 = Memory.FillRAM [0x2131];
    GFX.r212c = Memory.FillRAM [0x212c];
    GFX.r212d = Memory.FillRAM [0x212d];
    GFX.r2130 = Memory.FillRAM [0x2130];
	
    GFX.Pseudo = (Memory.FillRAM [0x2133] & 8);

	GPU3DSExt.renderWidth = GPU3DSExt.render2x.enabled ? 512 : 256;

	GFX.StartY = IPPU.PreviousLine;
	GFX.EndY = IPPU.CurrentLine - 1;
	IPPU.PreviousLine = IPPU.CurrentLine;

	layerVerticesCount[LAYER_BG0] = -1;
	layerVerticesCount[LAYER_BG1] = -1;
	layerVerticesCount[LAYER_BG2] = -1;
	layerVerticesCount[LAYER_BG3] = -1;
	layerVerticesCount[LAYER_OBJ] = -1;

	bool isLastSection = GFX.EndY >= (uint32)(PPU.ScreenHeight - 1);
    if (isLastSection)
		GFX.EndY = PPU.ScreenHeight - 1;

	const uint32 preTrimStartY = GFX.StartY;
	const uint32 preTrimEndY = GFX.EndY;

	// Per-frame reset of layer cursors
	if (LayerRender.resetFrame != ICPU.Frame) {
		for (int i = 0; i < 5; i++)
			LayerRender.startY[i] = 0;
		LayerRender.resetFrame = ICPU.Frame;
	}

	// Per-layer deferral gate. Only REGISTER_2122 sets allowDefer, so every
	// other flush force-renders all layers -- deferred ranges catch up before
	// non-palette PPU state (e.g. BG scroll $210D..$2114) takes effect.
	const bool forceAllLayers = !LayerRender.allowDefer || isLastSection;
	const uint16 changedMask = LayerRender.changedPalette16Mask;
	bool anyLayerDeferred = false;
	for (int i = 0; i < 5; i++) {
		if (forceAllLayers) {
			LayerRender.shouldRenderThisSegment[i] = true;
		} else {
			const uint16 used = (i == LAYER_OBJ) ? 0xff00u : S9xComputeBgPalette16UsedMask(i);
			LayerRender.shouldRenderThisSegment[i] = (changedMask & used) != 0;

			// The used-mask is a conservative over-estimate: it keeps rendering a
			// BG segment for CGRAM entries the layer never actually samples, so the
			// draw cannot be deferred. Detecting per-BG which segments are genuinely
			// safe to defer has not proven cheap and reliable enough to use here, so
			// this is a manual per-game override of the deferral gate.
			if (settings3DS.PaletteDeferBgMask & (1 << i))
				LayerRender.shouldRenderThisSegment[i] = false;
		}

    	if (LayerRender.startY[i] < preTrimStartY)
        	anyLayerDeferred = true;
	}
	LayerRender.changedPalette16Mask = 0;

    if (IPPU.OBJChanged)
		S9xSetupOBJ ();

	S9xCommitVerticalSection(&IPPU.BrightnessSections);

	// XXX: Check ForceBlank? Or anything else?
	PPU.RangeTimeOver |= GFX.OBJLines[GFX.EndY].RTOFlags;


	// anyLayerDeferred forces a render even if S9xTrimBlackScanlines would
	// veto this segment, so trim-skipped ranges still flush deferred catch-up.
	bool RenderThisSection = anyLayerDeferred ? true : S9xTrimBlackScanlines(&IPPU.BrightnessSections);

	// Draws start at the cursors, not GFX.StartY: move them past leading black lines.
	if (!anyLayerDeferred && RenderThisSection) {
		for (int i = 0; i < 5; i++)
			LayerRender.startY[i] = GFX.StartY;
	}

	// set render state to default
	renderState = GPU3DS.currentRenderState;
	renderState.textureEnv = TEX_ENV_REPLACE_COLOR;
	renderState.stencilTest = STENCIL_TEST_DISABLED;
	renderState.alphaTest = ALPHA_TEST_DISABLED;
	renderState.alphaBlending = ALPHA_BLENDING_DISABLED;
	renderState.textureOffset = TEX_OFFSET_NONE;
	
	if (PPU.BGMode == 7)
		S9xUpdateMode7(RenderThisSection);
	
	// Vertical sections
	// We commit the current values to create a new section up
	// till the current rendered line - 1.
	//
	S9xCommitVerticalSection(&IPPU.BackdropColorSections);
	S9xCommitVerticalSection(&IPPU.FixedColorSections);
	S9xCommitVerticalSection(&IPPU.WindowLRSections);

	uint8 windowEnableMask = Memory.FillRAM[0x212e] | Memory.FillRAM[0x212f] | 0x20;

	IPPU.WindowingEnabled = false;

	for (int layer = 0; layer < 6; layer++)
	{

		if ((PPU.ClipWindow1Enable[layer] || PPU.ClipWindow2Enable[layer]) &&
			((windowEnableMask >> layer) & 1) )
		{
			IPPU.WindowingEnabled = true;

			break;
		}
	}

	if (RenderThisSection)
	{
		if (PPU.BGMode == 7)
			IPPU.Mode7Drawn = 1;

		VerticalSections *windowLRSections = &IPPU.WindowLRSections;
		// Tag all overlapping WindowLR sections for the current scanline range.
		// We do this only when the range will actually be rendered.
		// Black-trimmed sections don't need window stencil setup and can skip those draw calls.
		for (int i = 0; i < windowLRSections->Count; i++) {
			VerticalSection *section = &windowLRSections->Section[i];

			if (section->EndY < (int16)preTrimStartY)
				continue;
			if (section->StartY > (int16)preTrimEndY)
				break;

			WindowingEnabled[section->StartY] = IPPU.WindowingEnabled;
		}

		if (ANYTHING_ON_SUB || (GFX.r2130 & 2) || PPU.BGMode == 5 || PPU.BGMode == 6 || GFX.Pseudo)
		{
			S9xRenderScreenHardware (TRUE);	
		}
		
		// Render the main screen.
		//
		S9xRenderScreenHardware (FALSE);

		if (LAYER_BUILD_ENABLED(LAYER_COLOR_MATH)) {
			S9xUpdateClipToBlackSections();
			S9xUpdateColorMathSections();
		}
	}

	S9xResetVerticalSection(&IPPU.BackdropColorSections);
	S9xResetVerticalSection(&IPPU.FixedColorSections);

	if (isLastSection) {
		// default state
		renderState.textureEnv = TEX_ENV_REPLACE_COLOR;
		renderState.stencilTest = STENCIL_TEST_DISABLED;
		renderState.alphaTest = ALPHA_TEST_DISABLED;
		renderState.alphaBlending = ALPHA_BLENDING_DISABLED;
		
		S9xCommitWindowLRSection(&IPPU.WindowLRSections);
		S9xCommitBackdropSections();
		S9xCommitBrightnessSection(&IPPU.BrightnessSections);

		S9xCommitClipToBlackAndColorMathSections();
	}

	// Skipped black sections have no deferred layers, so advance all cursors.
	for (int i = 0; i < 5; i++) {
		if (LayerRender.shouldRenderThisSegment[i] || !RenderThisSection)
			LayerRender.startY[i] = preTrimEndY + 1;
	}

	t3dsStopTimer(TIMER_S9X_UPDATE_SCREEN);
}
