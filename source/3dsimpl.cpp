//=============================================================================
// Contains all the hooks and interfaces between the emulator interface
// and the main emulator core.
//=============================================================================

#include <algorithm>
#include <array>
#include <math.h>
#include <unistd.h>
#include <string.h>
#include <stdio.h>
#include <sys/stat.h>
#include <dirent.h>

#include "memmap.h"
#include "apu.h"
#include "gfx.h"
#include "snapshot.h"
#include "cheats.h"
#include "soundux.h"

#include "3dsutils.h"
#include "3dslog.h"
#include "3dsra.h"
#include "3dsra_ui.h"
#include "3dsfiles.h"
#include "3dsgpu.h"
#include "3dssound.h"
#include "3dsmenu.h"
#include "3dsui.h"
#include "3dsui_notif.h"
#include "3dsui_img.h"
#include "3dsinput.h"
#include "3dsmsu.h"
#include "3dsimpl.h"
#include "3dssave.h"
#include "3dsimpl_tilecache.h"
#include "3dsimpl_gpu.h"

// Compiled shaders
#include "shader_tiles_shbin.h"
#include "shader_mode7_shbin.h"
#include "shader_screen_shbin.h"

S9xScreenshot screenshot = {0};
bool skipNextFpsUpdate = false;

extern SCheatData Cheat;

typedef Result (*GSP_CacheCallback)(const void* addr, u32 size);

typedef struct {
    int sx0;
    int sy0;
    int sx1;
    int sy1;
    int sWidth;
    int sHeight;	// (stretched-)height before crop
    int cHeight;	// cropped (stretched-)height
    float tx0;
    float ty0;
    float tx1;
    float ty1;
} GameScreenViewport;

void setDepthBufferByTex(C3D_RenderTarget* target, C3D_Tex* depthTex)
{
	C3D_FrameBufDepth(&target->frameBuf, depthTex->data, GPU_RB_DEPTH24_STENCIL8);
	target->ownsDepth = true;
}

bool impl3dsInitialize()
{
	log3dsWrite("load up and initialize shaders");
    gpu3dsLoadShader(SPROGRAM_SCREEN, (u32 *)shader_screen_shbin, shader_screen_shbin_size, 0);
	gpu3dsLoadShader(SPROGRAM_TILES, (u32 *)shader_tiles_shbin, shader_tiles_shbin_size, 6);
	gpu3dsLoadShader(SPROGRAM_MODE7, (u32 *)shader_mode7_shbin, shader_mode7_shbin_size, 3);

	if (!gpu3dsInitializeShaderUniformLocations()) {
		return false;
	}
	
    // Create all the necessary ingame textures
    //
	// Main screen requires 8-bit alpha, otherwise alpha blending will not work well
	// Mode7 texture requires 16x16 as a minimum
	//
	log3dsWrite("allocate textures:");

	u32 defaultTextureParams = GPU_TEXTURE_MAG_FILTER(GPU_NEAREST) | GPU_TEXTURE_MIN_FILTER(GPU_NEAREST) | GPU_TEXTURE_WRAP_S(GPU_CLAMP_TO_BORDER) | GPU_TEXTURE_WRAP_T(GPU_CLAMP_TO_BORDER);
	u32 mode7Tile0TextureParams = GPU_TEXTURE_MAG_FILTER(GPU_NEAREST) | GPU_TEXTURE_MIN_FILTER(GPU_NEAREST) | GPU_TEXTURE_WRAP_S(GPU_REPEAT) | GPU_TEXTURE_WRAP_T(GPU_REPEAT);
	
	// Reorder with care (see libctru's vramAlloc bank load-balancing)
	const SGPUTextureConfig vramTexConfig[] = {
		{ defaultTextureParams, SNES_DEPTH, GPU_RGBA8, 512, 256 },
		{ mode7Tile0TextureParams, SNES_MODE7_TILE_0, GPU_RGBA5551, 16, 16 },
		{ defaultTextureParams, SNES_MODE7_FULL, GPU_RGBA5551, 1024, 1024 },
		{ defaultTextureParams, SNES_MAIN, GPU_RGBA8, 512, 256 },
		{ defaultTextureParams, SNES_SUB, GPU_RGBA8, 512, 256 }
	};

    const int totalVramTextures = static_cast<int>(sizeof(vramTexConfig) / sizeof(vramTexConfig[0]));

	for (int i = 0; i < totalVramTextures; i++) 
	{
		SGPU_TEXTURE_ID id = vramTexConfig[i].id;
		SGPUTexture *texture = &GPU3DS.textures[id];

		bool cpuAtlas = id == SNES_MODE7_FULL && !device3DS.isReal3DS;
		bool allocated = cpuAtlas ? gpu3dsAllocLinearTexture(texture, &vramTexConfig[i])
			: gpu3dsAllocVramTextureAndTarget(texture, &vramTexConfig[i]);
		if (!allocated) {
        	log3dsWrite("Unable to allocate vram texture %s", gpu3dsTextureIDToString(id));

        	return false;
		}

		log3dsWrite("ingame texture \"%s\" dim: %dx%d, size:%.2fkb, format: %s",
			gpu3dsTextureIDToString(texture->id),
			texture->tex.width, texture->tex.height,
			(float)texture->tex.size / 1024,
			gpu3dsTexColorToString(texture->tex.fmt)
		);
	}

	// Share one depth/stencil buffer across the main + sub screen targets.
	// Improves performance in games like Axelay and F-Zero
	setDepthBufferByTex(GPU3DS.textures[SNES_MAIN].target, &GPU3DS.textures[SNES_DEPTH].tex);
	setDepthBufferByTex(GPU3DS.textures[SNES_SUB].target, &GPU3DS.textures[SNES_DEPTH].tex);

	gpu3dsInitChromaTarget();

	const SGPUTextureConfig lramTexConfig[] = {
		{ defaultTextureParams, SNES_TILE_CACHE, GPU_RGBA5551, 1024, 1024 },
		{ defaultTextureParams, SNES_MODE7_TILE_CACHE, GPU_RGBA5551, 128, 128 }
	};

	const int totalLramTextures = static_cast<int>(sizeof(lramTexConfig) / sizeof(lramTexConfig[0]));

	for (int i = 0; i < totalLramTextures; i++) 
	{
		SGPU_TEXTURE_ID id = lramTexConfig[i].id;
		SGPUTexture *texture = &GPU3DS.textures[id];

		if (!gpu3dsAllocLinearTexture(&GPU3DS.textures[id], &lramTexConfig[i])) {
        	log3dsWrite("Unable to allocate linear ram texture %s", gpu3dsTextureIDToString(id));

        	return false;
		}

		log3dsWrite("ingame linear ram texture \"%s\" dim: %dx%d, size:%.2fkb, format: %s",
			gpu3dsTextureIDToString(texture->id),
			texture->tex.width, texture->tex.height,
			(float)texture->tex.size / 1024,
			gpu3dsTexColorToString(texture->tex.fmt)
		);
	}

	if (!cache3dsAllocTileCacheBanks()) {
		log3dsWrite("Unable to allocate second tile cache bank");

		return false;
	}

	log3dsWrite("allocate vbos:");

	// windowLR, backdrop, fixed color color math, brightness
	int vbo_scene_rect_size = (int)gpu3dsGetNextPowerOf2(sizeof(SRectVertex) * MAX_VERTICES_RECT * 2);

	//  bg0-bg3, obj, sub screen color math
	int vbo_scene_tile_size = (int)gpu3dsGetNextPowerOf2(sizeof(STileVertex) * MAX_VERTICES * 2);

	// bg0-bg1
	int vbo_scene_mode7_line_size = (int)gpu3dsGetNextPowerOf2(sizeof(SMode7LineVertex) * MAX_VERTICES_MODE7_LINE * 2);

	// mode 7 full texture + tile0 = MAX_VERTICES_MODE7_TILE
	int vbo_mode7_tile_size = (int)gpu3dsGetNextPowerOf2(sizeof(SMode7TileVertex) * MAX_VERTICES_MODE7_TILE * 2);

	// background, cover, bezel, ingame, splash, etc.
	int vbo_screen_size = (int)gpu3dsGetNextPowerOf2(sizeof(SQuadVertex) * MAX_VERTICES_QUAD * 2);

	// Not double-buffered: the sharp bilinear strip is rebuilt only when the mapping changes.
	int vbo_screen_strip_size = sizeof(SScreenStripVertex) * MAX_VERTICES_SCREEN_STRIP;
	
	SVertexListInfo listInfos[] = {
		{ VBO_SCENE_RECT, vbo_scene_rect_size, sizeof(SRectVertex), 2, { {GPU_SHORT, 2}, {GPU_UNSIGNED_BYTE, 4} } },
		{ VBO_SCENE_TILE, vbo_scene_tile_size, sizeof(STileVertex), 2, { {GPU_SHORT, 3}, {GPU_SHORT, 2} } },
		{ VBO_SCENE_MODE7_LINE, vbo_scene_mode7_line_size, sizeof(SMode7LineVertex), 2, { {GPU_SHORT, 2}, {GPU_FLOAT, 2} } },
		{ VBO_MODE7_TILE, vbo_mode7_tile_size, sizeof(SMode7TileVertex), 1, { {GPU_SHORT, 4} } },
		{ VBO_SCREEN, vbo_screen_size, sizeof(SQuadVertex), 4, { {GPU_FLOAT, 4}, {GPU_FLOAT, 2}, {GPU_UNSIGNED_BYTE, 4}, {GPU_UNSIGNED_BYTE, 4} } },
		{ VBO_SCREEN_STRIP, vbo_screen_strip_size, sizeof(SScreenStripVertex), 3, { {GPU_SHORT, 2}, {GPU_FLOAT, 4}, {GPU_UNSIGNED_BYTE, 4} } },
	};

	bool listAllocated;
	
	for (int i = 0; i < VBO_COUNT; i++) 
	{
		listAllocated = gpu3dsAllocVertexList(&listInfos[i]);

		if (settings3DS.LogFileEnabled) {
			SGPU_VBO_ID id = listInfos[i].id;

			int stride = 0;
				for (int j = 0; j < listInfos[i].totalAttributes; j++) {
				int bytes = listInfos[i].attrFormat[j].format == GPU_FLOAT || listInfos[i].attrFormat[j].format == GPU_BYTE 
				? listInfos[i].attrFormat[j].format + 1 
				: listInfos[i].attrFormat[j].format;

				stride += bytes * listInfos[i].attrFormat[j].count;
			}
			
			log3dsWrite("[%s] size: %.2fkb, vertex size: %dbytes, stride: %d, total attributes: %d",
				gpu3dsVboIDToString(id),
				(float)listInfos[i].sizeInBytes / 1024,
				listInfos[i].vertexSize,
				stride,
				GPU3DS.vertices[id].attrInfo.attrCount
			);
		}

		if (!listAllocated)
			break;
	}

	// if any list has been failed to initialize
    if (!listAllocated)
    {
        log3dsWrite("Unable to allocate all vbos");

        return false;
    }

	log3dsWrite("allocate ibo and layer sections");

	gpu3dsResetState();
	gpu3dsInitLayers();
	
	log3dsWrite("-- initialize SNES core --");

	Settings = SSettings{}; 

	Settings.Paused = false;
    Settings.BGLayering = TRUE;
    Settings.SoundBufferSize = 0;
    Settings.CyclesPercentage = 100;
    Settings.APUEnabled = Settings.NextAPUEnabled = TRUE;
    Settings.H_Max = SNES_CYCLES_PER_SCANLINE;
    Settings.SkipFrames = 0;
    Settings.ShutdownMaster = TRUE;
    Settings.FrameTimePAL = 20000;
    Settings.FrameTimeNTSC = 16667;
    Settings.FrameTime = Settings.FrameTimeNTSC;
    Settings.DisableSampleCaching = FALSE;
    Settings.DisableMasterVolume = FALSE;
    Settings.Mouse = FALSE;
    Settings.SuperScope = FALSE;
    Settings.MultiPlayer5 = FALSE;
    Settings.ControllerOption = SNES_JOYPAD;
    Settings.SupportHiRes = FALSE;
    Settings.NetPlay = FALSE;
	Settings.NoPatch = TRUE;
    Settings.ServerName [0] = 0;
    Settings.ThreadSound = FALSE;
    Settings.AutoSaveDelay = 3600;       // SRAM auto-save delay in frames (~60 seconds at 60fps)
#ifdef _NETPLAY_SUPPORT
    Settings.Port = NP_DEFAULT_PORT;
#endif
    Settings.ApplyCheats = TRUE;
    Settings.TurboMode = FALSE;
    Settings.TurboSkipFrames = 15;

    Settings.Transparency = FALSE;
    Settings.SixteenBit = TRUE;
    Settings.HBlankStart = (256 * Settings.H_Max) / SNES_HCOUNTER_MAX;

    // Sound related settings.
    Settings.DisableSoundEcho = FALSE;
    Settings.SixteenBitSound = TRUE;
    Settings.SoundPlaybackRate = SND3DS_SAMPLE_RATE;
    Settings.Stereo = TRUE;
    Settings.SoundBufferSize = 0;
    Settings.APUEnabled = Settings.NextAPUEnabled = TRUE;
    Settings.InterpolatedSound = TRUE;
    Settings.AltSampleDecode = 0;
    Settings.SoundEnvelopeHeightReading = 1;

    if(!Memory.Init())
    {
        log3dsWrite("Unable to initialize memory");
        
		return false;
    }

	log3dsWrite("Memory initialized");

    if(!S9xInitAPU())
    {
        log3dsWrite("Unable to initialize APU");

        return false;
    }

	log3dsWrite("APU initialized");

    if(!S9xGraphicsInit())
    {
        log3dsWrite("Unable to initialize graphics");

        return false;
    }

	log3dsWrite("S9xGraphics initialized");

    if(!S9xInitSound (7, Settings.Stereo, Settings.SoundBufferSize))
    {
        log3dsWrite("Unable to initialize sound");

        return false;
    }

	log3dsWrite("S9xSound initialized");

    so.playback_rate = Settings.SoundPlaybackRate;
    so.stereo = Settings.Stereo;
    so.sixteen_bit = Settings.SixteenBitSound;
    so.buffer_size = 32768;
    so.encoded = FALSE;

    return true;
}

//---------------------------------------------------------
// Finalizes and frees up any resources.
//---------------------------------------------------------
void impl3dsFinalize()
{
	log3dsWrite("dealloc vbos");
    for (int i = 0; i < VBO_COUNT; i++) {
        gpu3dsDeallocVertexList(&GPU3DS.vertices[i]);
    }

	log3dsWrite("dealloc ibo");
	gpu3dsDeallocLayers();

	log3dsWrite("destroy textures");
	cache3dsDeallocTileCacheBanks();
    for (int i = 0; i < TEX_COUNT; i++) {
        gpu3dsDestroyTexture(&GPU3DS.textures[i]);
    }

	log3dsWrite("S9xGraphicsDeinit");
    S9xGraphicsDeinit();

	log3dsWrite("S9xDeinitAPU");
    S9xDeinitAPU();
    
	log3dsWrite("Memory.Deinit");
    Memory.Deinit();
}


//---------------------------------------------------------
// Mix sound samples into a temporary buffer.
//
// This gives time for the sound generation to execute
// from the 2nd core before copying it to the actual
// output buffer.
//---------------------------------------------------------
void impl3dsGenerateSoundSamples()
{
	S9xSetAPUDSPReplay ();
	S9xMixSamplesIntoTempBuffer(SND3DS_SAMPLES_PER_LOOP * 2);
}


//---------------------------------------------------------
// Mix sound samples into a temporary buffer.
//
// This gives time for the sound generation to execute
// from the 2nd core before copying it to the actual
// output buffer.
//---------------------------------------------------------
void impl3dsOutputSoundSamples(short *leftSamples, short *rightSamples)
{
	S9xApplyMasterVolumeOnTempBufferIntoLeftRightBuffers(
		leftSamples, rightSamples, SND3DS_SAMPLES_PER_LOOP * 2);

}

void impl3dsUpdateUiAssets() {
    const struct UiAssetConfig {
        SGPU_TEXTURE_ID id;
        int settingValue;
        const char* folderName;
    } assets[] = {
        { UI_OVERLAY,   static_cast<int>(settings3DS.GameOverlay),      OVERLAYS_DIR },
        { UI_BG_GAME,   static_cast<int>(settings3DS.GameScreenBg),     GAME_SCREEN_BG_DIR },
        { UI_BG_SECOND, static_cast<int>(settings3DS.SecondScreenBg),   SECOND_SCREEN_BG_DIR }
    };

    char fileName[PATH_MAX];

    for (const auto& asset : assets) {
        Setting::AssetMode mode = static_cast<Setting::AssetMode>(asset.settingValue);
        bool externalAssetActive = false;

        if (mode == Setting::AssetMode::Adaptive || mode == Setting::AssetMode::CustomOnly) {
            file3dsGetRelatedPath(Memory.ROMFilename, fileName, sizeof(fileName), ".png", asset.folderName, true);    
			
            if (file3dsGetFileInfo(fileName).exists)
                externalAssetActive = img3dsLoadAsset(asset.id, fileName);
        }

        if (!externalAssetActive) {
            // load default asset
            img3dsLoadAsset(asset.id);
        }
    }
}

void impl3dsLoadCheats()
{
    char path[PATH_MAX];
    file3dsGetRelatedPath(Memory.ROMFilename, path, sizeof(path), ".chx", CHEATS_DIR, true);
    if (file3dsGetFileInfo(path).exists)
        S9xLoadCheatTextFile(path);
    S9xInitCheatData();
    S9xApplyCheats();
}

void impl3dsReloadCheats()
{
    if (!session3DS.isRomLoaded)
        return;

    S9xRemoveCheats();
    impl3dsLoadCheats();
    session3DS.cheatsDirty = false;
}

static void impl3dsCacheRomAssetInfo(const char *romFilePath)
{
    static const struct { const char *ext; const char *folderName; } assets[] = {
        { ".png", GAME_SCREEN_BG_DIR },
        { ".png", SECOND_SCREEN_BG_DIR },
        { ".chx", CHEATS_DIR },
    };

    char path[PATH_MAX];
    for (const auto& asset : assets) {
        file3dsGetRelatedPath(romFilePath, path, sizeof(path), asset.ext, asset.folderName, true);
        file3dsGetFileInfo(path);
    }
}

//---------------------------------------------------------
// This is called when a ROM needs to be loaded and the
// emulator engine initialized.
//---------------------------------------------------------
bool impl3dsLoadROM(char *romFilePath)
{
    ra3dsUnloadGame();
    ra3dsCloseBadgeCache(); // drop the previous game's badge cache handle

    impl3dsCacheRomAssetInfo(romFilePath);
    bool loaded = Memory.LoadROM(romFilePath);

    if(loaded) {
        log3dsWrite("ROM loaded: %s", romFilePath);

        char path[PATH_MAX];
        sav3dsGetSRAMPath(path, sizeof(path));

        Memory.LoadSRAM (path);

        // ensure controller is always set to player 1 when rom has loaded
        Settings.SwapJoypads = 0;
        cache3dsInit();
        gpu3dsInitializeMode7Vertexes();
    }

    return loaded;
}


//---------------------------------------------------------
// This is called when the user chooses to reset the
// console
//---------------------------------------------------------
void impl3dsResetConsole()
{
	S9xReset();
	ra3dsReset();
	gpu3dsInitializeMode7Vertexes();
}

// applies the provided cache operation (flush or invalidate) to the correct memory.
static void impl3dsApplyCacheOp(gfxScreen_t screen, bool isStereo, bool isWide, GSP_CacheCallback cacheOp)
{
    u16 w, h;
    u8* fb = gfxGetFramebuffer(screen, GFX_LEFT, &w, &h);

    u32 bpp = 0;
    switch (gfxGetScreenFormat(screen)) 
    {
        case GSP_RGBA8_OES:   bpp = 4; break;
        case GSP_BGR8_OES:    bpp = 3; break;
        default:              bpp = 2; break;
    }

    u32 dataSize = w * h * bpp;

    if (screen == GFX_TOP && isWide) {
        dataSize *= 2; 
    }

    cacheOp(fb, dataSize);

    if (screen == GFX_TOP && isStereo && !isWide) {
        u8* fbRight = gfxGetFramebuffer(screen, GFX_RIGHT, &w, &h);
        cacheOp(fbRight, dataSize);
    }
}

void impl3dsFlushScreen(gfxScreen_t screen, bool isTopStereo, bool isWide) 
{
    impl3dsApplyCacheOp(screen, isTopStereo, isWide, GSPGPU_FlushDataCache);
}

void impl3dsInvalidateScreen(gfxScreen_t screen, bool isTopStereo, bool isWide)
{
    impl3dsApplyCacheOp(screen, isTopStereo, isWide, GSPGPU_InvalidateDataCache);
}

// Fill both top-screen framebuffers with black.
// Clears the full 800px on wide/3D-capable models.
void impl3dsClearTopFramebuffers()
{
    u32 bpp = 0;
    switch (gfxGetScreenFormat(GFX_TOP))
    {
        case GSP_RGBA8_OES:   bpp = 4; break;
        case GSP_BGR8_OES:    bpp = 3; break;
        default:              bpp = 2; break;
    }

    // O2DS has no wide/3D, so only 400px is used
    bool hasSecondHalf = gpu3dsIsWideAvailable() || gpu3dsIs3DAvailable();
    u32 height = hasSecondHalf ? (SCREEN_TOP_WIDTH * 2) : SCREEN_TOP_WIDTH;
    u32 dataSize = SCREEN_HEIGHT * height * bpp;

    // clear both double-buffered pages
    for (int page = 0; page < 2; page++) {
        u8 *fb = gfxGetFramebuffer(GFX_TOP, GFX_LEFT, NULL, NULL);
        memset(fb, 0, dataSize);
        GSPGPU_FlushDataCache(fb, dataSize);
        gfxScreenSwapBuffers(GFX_TOP, false);
    }
}

static const u64 PAUSE_ANIMATION_DURATION_MS = 180;
static const float PAUSE_ANIMATION_Y_OFFSET = 4.0f;
static u64 pauseAnimationStartedAt = 0;   // 0 = not started; osGetTime() is never 0

static float impl3dsGetPauseAnimationProgress(bool paused) {
	u64 now = osGetTime();

	if (!paused) {
		pauseAnimationStartedAt = 0;
		return 1.0f;
	}

	if (!pauseAnimationStartedAt)
		pauseAnimationStartedAt = now;

	u64 elapsed = now - pauseAnimationStartedAt;
	if (elapsed >= PAUSE_ANIMATION_DURATION_MS)
		return 1.0f;

	return ui3dsSmoothstep((float)elapsed / PAUSE_ANIMATION_DURATION_MS);
}

bool impl3dsPauseAnimationRunning() {
	return pauseAnimationStartedAt && osGetTime() - pauseAnimationStartedAt < PAUSE_ANIMATION_DURATION_MS;
}

// Enhanced Resolution on is horizontal 2x prescale; the strip adds vertical 2x prescale
static const float SHARP_BILINEAR_PRESCALE = 2.0f;

// Inverse perspective projection of an untilted spherical tube with a 4:3 face.
static float impl3dsCrtSampleScale(float u, float v, float strength)
{
	const float radius = 2.0f;
	const float distance = 1.5f;
	// Fit the projected vertical diameter to the viewport.
	const float fit = 0.9714492f;
	float p = fit * sqrtf(u * u + (0.75f * v) * (0.75f * v));
	float scale = fit;

	if (p != 0.0f) {
		float rd = radius * distance;
		float tanHalfAngle = p * distance / (rd + sqrtf(rd * rd - p * p * distance * (distance + 2.0f * radius)));
		scale *= (2.0f * radius) * atanf(tanHalfAngle) / p;
	}

	return 1.0f + strength * (scale - 1.0f);
}

static float impl3dsStripTextureY(float src, int first, int end, bool sharpBilinear)
{
	if (sharpBilinear) {
		float edge = floorf(src + 0.5f);
		float offset = (src - edge) * SHARP_BILINEAR_PRESCALE;
		src = edge + std::min(std::max(offset, -0.5f), 0.5f);
	}
	// Outer rows stay flat to avoid border bleed.
	return std::min(std::max(src, first + 0.5f), end - 0.5f);
}

// Keep edge samples inside the image and preserve integer-scale alignment.
static float impl3dsScreenInset(int texels, int pixels)
{
	if (pixels % texels == 0)
		return 0.0f;
	return std::max(0.0f, 0.5f - 0.5f * texels / pixels);
}

static u32 impl3dsSaturationAlpha(int saturation)
{
	return u32(saturation * 0.1f * 255.0f + 0.5f);
}

// Use shorter segments where the sides bend most.
static const float curveFastBreaks[] = { -1.0f, -0.72f, -0.30f, 0.30f, 0.72f, 1.0f };
static const int CURVE_FAST_SEGMENTS = sizeof(curveFastBreaks) / sizeof(curveFastBreaks[0]) - 1;

// The strip persists across frames. A zero count selects the plain quad.
static int impl3dsBuildScreenStrip(const GameScreenViewport &vp, int srcY0, int srcY1, bool sharpBilinear)
{
	using Setting::CrtCurvature;
	CrtCurvature preset = settings3DS.CrtCurvature;
	bool curved = preset != CrtCurvature::Off;
	int scanlines = settings3DS.ScanlineIntensity;
	int vignette = curved ? settings3DS.CrtVignette : 0;
	// Wide mode keeps viewport coordinates in 400px space on an 800px framebuffer.
	int physicalPerUnit = (settings3DS.GameScreen == GFX_TOP && GPU3DS.topMode == TOP_MODE_WIDE) ? 2 : 1;

	int newKey[] = { vp.sx0, vp.sy0, vp.sx1, vp.sy1, srcY0, srcY1, GPU3DSExt.renderWidth, physicalPerUnit,
		static_cast<int>(preset), sharpBilinear, scanlines, vignette, static_cast<int>(settings3DS.CrtCurvatureQuality) };
	static decltype(newKey) key{};
	static int builtCount = 0;
	if (memcmp(key, newKey, sizeof(key)) == 0)
		return builtCount;
	memcpy(key, newKey, sizeof(key));
	builtCount = 0;

	int rows = vp.sy1 - vp.sy0;
	int width = vp.sx1 - vp.sx0;
	float srcPerRow = static_cast<float>(srcY1 - srcY0) / rows;
	bool fast = curved && settings3DS.CrtCurvatureQuality == Setting::CrtCurvatureQuality::Fast;
	int segments = STRIP_SEGMENTS_FLAT;
	if (curved)
		segments = fast ? CURVE_FAST_SEGMENTS : STRIP_SEGMENTS_CURVED;
	int rowVertices = (segments + 1) * 2;
	int count = rows * rowVertices + (rows - 1) * 2;
	if ((!curved && !scanlines && srcPerRow >= 1.0f) || count > MAX_VERTICES_SCREEN_STRIP)
		return 0;

	float insetX = impl3dsScreenInset(GPU3DSExt.renderWidth, width * physicalPerUnit);
	float tx0 = insetX;
	float tx1 = GPU3DSExt.renderWidth - insetX;
	float insetY = impl3dsScreenInset(srcY1 - srcY0, rows);
	float flatTyPerRow = (srcY1 - srcY0 - 2.0f * insetY) / rows;

	static const float curvatureStrength[] = { 0.0f, 0.5f, 1.0f, 2.0f };
	float strength = curvatureStrength[static_cast<int>(preset)];
	const C3D_Tex &mask = GPU3DS.textures[UI_CRT_MASK].tex;
	// The outermost mask texel is transparent so clamped samples stay outside the aperture.
	float maskSpanX = 1.0f - 1.0f / mask.width;
	float maskSpanY = 1.0f - 1.0f / mask.height;
	float vignetteCorner = vignette * 0.1f;

	SScreenStripVertex *v = (SScreenStripVertex *) GPU3DS.vertices[VBO_SCREEN_STRIP].data;
	for (int r = 0; r < rows; r++) {
		float yCenter = (r + 0.5f) / rows - 0.5f;
		float flatTy = 0.0f;
		int margin = 0;
		if (curved) {
			// Two fixed-point steps toward u * scale(u) = 0.5, then two pixels of slack for texel clamping.
			float side = 0.5f / impl3dsCrtSampleScale(0.5f, yCenter, strength);
			side = 0.5f / impl3dsCrtSampleScale(side, yCenter, strength);
			margin = std::max(0, int((0.5f - side) * width) - 2);
		} else {
			flatTy = impl3dsStripTextureY(srcY0 + insetY + (r + 0.5f) * flatTyPerRow, srcY0, srcY1, sharpBilinear);
		}

		s16 y0 = vp.sy0 + r;
		s16 y1 = y0 + 1;
		// Minimum brightness multiplier for gap rows.
		u32 rowAlpha = u32((r & 1) ? 221 - 17 * scanlines : 255) << 24;

		SScreenStripVertex *join = v;
		if (r > 0)
			v += 2;

		// Bottom/top pairs keep the winding of gpu3dsAddQuadVertexes.
		int span = width - 2 * margin;
		for (int k = 0; k <= segments; k++) {
			int offset = fast ? int(lroundf(span * 0.5f * (1.0f + curveFastBreaks[k])))
				: (span * k + segments / 2) / segments;
			s16 x = vp.sx0 + margin + offset;
			float tx, ty;
			STexCoord2f maskCoord = {};
			float brightness = 1.0f;
			if (curved) {
				float u = float(x - vp.sx0) / width - 0.5f;
				float scale = impl3dsCrtSampleScale(u, yCenter, strength);
				float tubeX = 2.0f * u * scale;
				float tubeY = 2.0f * yCenter * scale;
				tx = tx0 + (tx1 - tx0) * (0.5f + u * scale);
				tx = std::min(std::max(tx, 0.5f), GPU3DSExt.renderWidth - 0.5f);
				ty = impl3dsStripTextureY(srcY0 + (0.5f + yCenter * scale) * (srcY1 - srcY0), srcY0, srcY1, sharpBilinear);
				maskCoord = { fabsf(tubeX) * maskSpanX, fabsf(tubeY) * maskSpanY };
				if (vignette) {
					// Squared distance on the 4:3 tube face is 1 at the corners.
					float distSq = (16.0f * tubeX * tubeX + 9.0f * tubeY * tubeY) / 25.0f;
					brightness *= std::max(1.0f - vignetteCorner * distSq, 0.0f);
				}
			} else {
				tx = tx0 + (tx1 - tx0) * (x - vp.sx0) / width;
				ty = flatTy;
			}
			u32 color = u32(brightness * 255.0f + 0.5f) * 0x010101u | rowAlpha;
			v[0] = { x, y1, {tx, ty}, maskCoord, color };
			v[1] = { x, y0, {tx, ty}, maskCoord, color };
			v += 2;
		}
		// Duplicate the actual endpoints so the row join has zero area.
		if (r > 0) {
			join[0] = join[-1];
			join[1] = join[2];
		}
	}

	builtCount = count;
	return count;
}

// Clear the tile overhang so bleed taps past the picture read black.
static void impl3dsClearMainFringe(SVertexList *list)
{
	float w = GPU3DSExt.renderWidth;
	float h = PPU.ScreenHeight;

	gpu3dsSetDefaultRenderState(SPROGRAM_SCREEN, false);
	GPU3DS.currentRenderState.target = TARGET_SNES_MAIN;
	GPU3DS.currentRenderState.textureEnv = TEX_ENV_REPLACE_COLOR;
	gpu3dsApplyRenderState(&GPU3DS.currentRenderState);

	// The screen shader only gets a projection for screen targets.
	C3D_FVUnifMtx4x4(GPU_VERTEX_SHADER, GPU3DS.shaderULocs[ULOC_PROJECTION], &GPU3DS.textures[SNES_MAIN].projection);
	gpu3dsAddQuadRect(w, 0, w + 8, h + 8, 0, 0, 0, 0xff);
	gpu3dsAddQuadRect(0, h, w, h + 8, 0, 0, 0, 0xff);
	gpu3dsDraw(list, NULL, list->count);
}

// Reuse SNES_SUB for chroma after composing SNES_MAIN.
// Bleed: three linear taps give a 1-3-4-4-3-1 kernel offset half a SNES pixel left, so colour trails to the right.
static void impl3dsDrawScreenChroma(SVertexList *list, int saturation, bool bleed)
{
	float w = GPU3DSExt.renderWidth;
	float h = PPU.ScreenHeight;
	float px = w / SNES_WIDTH;
	SGPUTexture *mainTex = &GPU3DS.textures[SNES_MAIN];

	gpu3dsSetDefaultRenderState(SPROGRAM_SCREEN, false);
	GPU3DS.currentRenderState.target = TARGET_SNES_SUB;
	GPU3DS.currentRenderState.textureBind = SNES_MAIN;
	gpu3dsApplyRenderState(&GPU3DS.currentRenderState);
	gpu3dsDrawOnChromaTarget();

	// Set directly, outside the render state.
	C3D_FVUnifMtx4x4(GPU_VERTEX_SHADER, GPU3DS.shaderULocs[ULOC_PROJECTION], &GPU3DS.textures[SNES_SUB].projection);
	C3D_TexSetFilter(&mainTex->tex, GPU_LINEAR, GPU_NEAREST);
	C3D_TexBind(0, &mainTex->tex);
	gpu3dsSetTextureEnvironmentChromaSplit(impl3dsSaturationAlpha(saturation));

	// These blend alphas give final tap weights of about 1/2, 1/4, 1/4.
	const float offsets[] = { -0.5f, -2.25f, 1.25f };
	const u32 blendAlphas[] = { 0xFF, 0x55, 0x40 };
	for (int i = 0; i < (bleed ? 3 : 1); i++) {
		GPU3DS.currentRenderState.alphaBlending = i ? ALPHA_BLENDING_ENABLED : ALPHA_BLENDING_DISABLED;
		float d = bleed ? offsets[i] * px : 0.0f;
		// The 256-wide chroma viewport halves SNES_SUB's 512-wide projection.
		gpu3dsAddSimpleQuadVertexes(0, 0, SNES_WIDTH * 2, h, d, 0, w + d, h, 0, 0xFFFFFF00 | blendAlphas[i]);
		gpu3dsDraw(list, NULL, list->count);
	}

	// Invalidate cached state after overriding the target, filter and combiner.
	gpu3dsInvalidateTextureBind();
	GPU3DS.appliedRenderState.target = TARGET_UNSET;
	GPU3DS.appliedRenderState.textureEnv = TEX_ENV_UNSET;
}

static void impl3dsSceneRenderEye(bool firstFrame, bool paused, float pauseProgress, SVertexList *list,
	const GameScreenViewport &gameScreenViewport, bool drawBackground, int stripCount, int saturation, bool bleed, float xOffset,
	bool drawOverlays = true) {

	gpu3dsSetDefaultRenderState(SPROGRAM_SCREEN, false);

	// draw the area behind the game screen
	if (drawBackground) {
		img3dsDrawBackground(UI_BG_GAME, paused, xOffset);
	}

	bool curved = stripCount > 0 && settings3DS.CrtCurvature != Setting::CrtCurvature::Off;

	// With an overlay, fill around the curved picture with black instead of the background.
	if (curved && drawBackground && drawOverlays && img3dsIsGameOverlayActive()) {
		gpu3dsAddQuadRect(gameScreenViewport.sx0, gameScreenViewport.sy0,
			gameScreenViewport.sx1, gameScreenViewport.sy1, 0, 0, 0, 0xff);
		GPU3DS.currentRenderState.textureEnv = TEX_ENV_REPLACE_COLOR;
		gpu3dsDraw(list, NULL, list->count);
	}

	bool chroma = saturation > 0 || bleed;
	bool shaded = curved || (stripCount > 0 && settings3DS.ScanlineIntensity > 0);
	GPU3DS.currentRenderState.textureEnv = shaded || chroma ? TEX_ENV_SCREEN_COLOR : TEX_ENV_REPLACE_TEXTURE0;
	if (chroma) {
		gpu3dsSetScreenColorChroma(true);
		gpu3dsBindChromaTexture();
	}
	GPU3DS.currentRenderState.textureBind = SNES_MAIN;

	if (stripCount > 0) {
		if (curved) {
			gpu3dsBindTexture(UI_CRT_MASK, 1);
			GPU3DS.currentRenderState.alphaBlending = ALPHA_BLENDING_ENABLED;
		}
		gpu3dsDraw(&GPU3DS.vertices[VBO_SCREEN_STRIP], NULL, stripCount, 0);
		if (curved) {
			gpu3dsBindTexture(TEX_UNSET, 1);
			GPU3DS.currentRenderState.alphaBlending = ALPHA_BLENDING_DISABLED;
		}
	} else {
		gpu3dsAddSimpleQuadVertexes(
			gameScreenViewport.sx0, gameScreenViewport.sy0, gameScreenViewport.sx1, gameScreenViewport.sy1,
			gameScreenViewport.tx0, gameScreenViewport.ty0,
			gameScreenViewport.tx1, gameScreenViewport.ty1, 0, 0xFFFFFFFF);

		gpu3dsDraw(list, NULL, list->count);
	}
	if (chroma) {
		gpu3dsBindTexture(TEX_UNSET, 2);
		gpu3dsSetScreenColorChroma(false);
	}
	GPU3DS.currentRenderState.textureEnv = TEX_ENV_REPLACE_TEXTURE0;

	if (!curved && gameScreenViewport.cHeight == SNES_HEIGHT_EXTENDED) {
		// mask the bottom pixel row for games with extended height by drawing a 1px black bar
    	// without this, game background would be visible below the 239px game screen
		gpu3dsAddQuadRect(gameScreenViewport.sx0, 239, gameScreenViewport.sx1, 240, 0, 0, 0, 0xff);
		GPU3DS.currentRenderState.textureEnv = TEX_ENV_REPLACE_COLOR;
		gpu3dsDraw(list, NULL, list->count);
	}

	if (drawOverlays) {
		img3dsDrawGameOverlay(UI_OVERLAY, gameScreenViewport.sWidth, gameScreenViewport.cHeight);

		if (paused) {
			img3dsDrawPause(UI_PAUSE, pauseProgress, PAUSE_ANIMATION_Y_OFFSET * (1.0f - pauseProgress));
		}

		notif3dsDraw(UI_NOTIF_MSG);
		notif3dsDrawRich();
		notif3dsDrawIndicators();
		notif3dsDraw(UI_NOTIF_FPS);   // last: overlays the toast corner rather than moving it
	}
}

void impl3dsSceneRender(bool firstFrame, bool paused, const ScreenshotRegion* screenshotRegion) {
	SVertexList *list = &GPU3DS.vertices[VBO_SCREEN];
    GameScreenViewport gameScreenViewport = {0};
	// A screenshot render must not reset the menu's pause animation.
	float pauseProgress = screenshotRegion ? 1.0f : impl3dsGetPauseAnimationProgress(paused);

    if (screenshotRegion) {
		gameScreenViewport.sWidth = screenshotRegion->width;
		gameScreenViewport.sHeight = screenshotRegion->height;
		gameScreenViewport.cHeight = screenshotRegion->height;
		gameScreenViewport.sx0 = screenshotRegion->x;
		gameScreenViewport.sy0 = screenshotRegion->y;
        gameScreenViewport.sx1 = gameScreenViewport.sx0 + gameScreenViewport.sWidth;
        gameScreenViewport.sy1 = gameScreenViewport.sy0 + gameScreenViewport.cHeight;
        gameScreenViewport.tx0 = 0.0f;
        gameScreenViewport.ty0 = 0.0f;
        gameScreenViewport.tx1 = static_cast<float>(GPU3DSExt.renderWidth);
        gameScreenViewport.ty1 = static_cast<float>(PPU.ScreenHeight);

        GPU3DS.activeSide = GFX_LEFT;
        // Capture the game before CRT effects and overlays.
        impl3dsSceneRenderEye(firstFrame, paused, pauseProgress, list, gameScreenViewport, false, 0, 0, false, 0.0f, false);
		
        return;
    }

	gameScreenViewport.sWidth = settings3DS.StretchWidth;
	gameScreenViewport.sHeight = settings3DS.StretchHeight == -1 ? PPU.ScreenHeight : settings3DS.StretchHeight;

	// avoid vertical 239->240 stretch for games with SNES_HEIGHT_EXTENDED
	if (PPU.ScreenHeight >= SNES_HEIGHT_EXTENDED) {
		switch (settings3DS.ScreenStretch) {
			case Setting::ScreenStretch::Fit_8_7:
				gameScreenViewport.sWidth = SNES_WIDTH;
				gameScreenViewport.sHeight = SNES_HEIGHT_EXTENDED;
				break;
			case Setting::ScreenStretch::Fit_4_3:
			case Setting::ScreenStretch::Full:
				gameScreenViewport.sHeight = SNES_HEIGHT_EXTENDED;
				break;
			default:
				break;
		}
	}

	int cropTopSource = settings3DS.CropTop;
	int cropBottomSource = settings3DS.CropBottom;
    int cropTopPx, cropBottomPx;
    
	if (gameScreenViewport.sHeight != PPU.ScreenHeight) {
		// in stretched-height mode, quantize source scanlines to output pixels to keep top/bottom rounding consistent
		int topEdgePx = (cropTopSource * gameScreenViewport.sHeight + PPU.ScreenHeight / 2) / PPU.ScreenHeight;
        int bottomEdgePx = ((PPU.ScreenHeight - cropBottomSource) * gameScreenViewport.sHeight + PPU.ScreenHeight / 2) / PPU.ScreenHeight;
        cropTopPx = topEdgePx;
        cropBottomPx = gameScreenViewport.sHeight - bottomEdgePx;
    } else {
    	cropTopPx = cropTopSource;
    	cropBottomPx = cropBottomSource;
	}

	int cHeight = gameScreenViewport.sHeight - cropTopPx - cropBottomPx;
	bool overscanActive = settings3DS.Overscan && (cHeight < SCREEN_HEIGHT);
	if (overscanActive) {
		if (gameScreenViewport.sWidth < settings3DS.GameScreenWidth) {
			int sWidth = (gameScreenViewport.sWidth * SCREEN_HEIGHT + cHeight / 2) / cHeight;
			gameScreenViewport.sWidth = sWidth;
		}
		gameScreenViewport.cHeight = SCREEN_HEIGHT;
	} else {
    	gameScreenViewport.cHeight = cHeight;
	}

    gameScreenViewport.sx0 = (settings3DS.GameScreenWidth - gameScreenViewport.sWidth) / 2;
    gameScreenViewport.sy0 = (SCREEN_HEIGHT - gameScreenViewport.cHeight) / 2;
    gameScreenViewport.sx1 = gameScreenViewport.sx0 + gameScreenViewport.sWidth;
    gameScreenViewport.sy1 = gameScreenViewport.sy0 + gameScreenViewport.cHeight;
	
	// Same inset as the flat strip, so toggling scanlines doesn't shift the picture.
	int physicalPerUnit = (settings3DS.GameScreen == GFX_TOP && GPU3DS.topMode == TOP_MODE_WIDE) ? 2 : 1;
	int srcHeight = PPU.ScreenHeight - cropTopSource - cropBottomSource;
	float insetX = impl3dsScreenInset(GPU3DSExt.renderWidth, gameScreenViewport.sWidth * physicalPerUnit);
	float insetY = impl3dsScreenInset(srcHeight, gameScreenViewport.cHeight);
	gameScreenViewport.tx0 = insetX;
	gameScreenViewport.tx1 = static_cast<float>(GPU3DSExt.renderWidth) - insetX;
	gameScreenViewport.ty0 = static_cast<float>(cropTopSource) + insetY;
	gameScreenViewport.ty1 = static_cast<float>(PPU.ScreenHeight - cropBottomSource) - insetY;

	bool isFullScreen = gameScreenViewport.sWidth >= settings3DS.GameScreenWidth && gameScreenViewport.cHeight >= SCREEN_HEIGHT;
	bool drawBackground = !isFullScreen;
	float iod = gpu3dsGetIOD();
	bool renderRightEye = iod != 0.0f;

	bool curved = settings3DS.CrtCurvature != Setting::CrtCurvature::Off;

	int stripCount = 0;
	bool sharpBilinear = settings3dsIsImageScaled() && settings3DS.ScreenFilter == Setting::ScreenFilter::Smooth && GPU3DSExt.renderWidth == 512;
	if (curved || sharpBilinear || settings3DS.ScanlineIntensity > 0) {
		stripCount = impl3dsBuildScreenStrip(gameScreenViewport, cropTopSource, PPU.ScreenHeight - cropBottomSource, sharpBilinear);
	}

	if (drawBackground || curved) {
		gpu3dsClearScreen(settings3DS.GameScreen, renderRightEye);
	}

	if (settings3DS.CrtBleed)
		impl3dsClearMainFringe(list);
	if (settings3DS.Saturation > 0 || settings3DS.CrtBleed)
		impl3dsDrawScreenChroma(list, settings3DS.Saturation, settings3DS.CrtBleed);

	GPU3DS.activeSide = GFX_LEFT;
	impl3dsSceneRenderEye(firstFrame, paused, pauseProgress, list, gameScreenViewport, drawBackground,
		stripCount, settings3DS.Saturation, settings3DS.CrtBleed, -iod);

	if (renderRightEye) {
		GPU3DS.activeSide = GFX_RIGHT;
		GPU3DS.appliedRenderState.target = TARGET_UNSET;

		impl3dsSceneRenderEye(firstFrame, paused, pauseProgress, list, gameScreenViewport, drawBackground,
			stripCount, settings3DS.Saturation, settings3DS.CrtBleed, iod);

		GPU3DS.activeSide = GFX_LEFT;
	}
}

//---------------------------------------------------------
// Executes one frame.
//---------------------------------------------------------

#define SD_WRITE_FAIL_NOTIF_LIMIT 3

// Whether the previous iteration emulated a frame that still needs drawing.
static bool pendingSnesDraw = false;

bool impl3dsHasPendingSnesDraw() {
	return pendingSnesDraw;
}

// Capturing Mode 7 can overwrite the game texture with nearest filtering.
static bool snesScreenNeedsRedraw = false;

// The layer list still holds the frame on screen here, so a screenshot re-renders it.
static void impl3dsScanInput() {
	input3dsScanInputForEmulation();
	// Capture before the next frame resets the layer list.
	if (screenshot.pending)
		sav3dsTakeScreenshot();
}

static void impl3dsRepaintFrame() {
	static bool toastWasVisible = false;
	notif3dsTick();
	bool toastVisible = notif3dsIsToastVisible();
	// Repaint once after the last toast hides to erase it.
	bool repaint = toastVisible || toastWasVisible || snesScreenNeedsRedraw;
	toastWasVisible = toastVisible;
	if (!repaint)
		return;
	notif3dsSync();

	bool redrawSnesScreen = snesScreenNeedsRedraw;
	snesScreenNeedsRedraw = false;
	gpu3dsFrameBegin(0, redrawSnesScreen);
		if (redrawSnesScreen)
			gpu3dsDrawSnesScreen();
		impl3dsSceneRender(false);
	gpu3dsFrameEnd();
}

void impl3dsRunOneFrame(bool firstFrame, bool skipDrawingFrame)
{
	static bool lastSubmitDrew = false;

	if (firstFrame)
		pendingSnesDraw = false;

	sav3dsProcessSaveCompletion(false);

	if (session3DS.sdWriteFailPending &&
		session3DS.sdWriteFailNotifCount < SD_WRITE_FAIL_NOTIF_LIMIT) {
		session3DS.sdWriteFailPending = false;
		session3DS.sdWriteFailNotifCount++;
		notif3dsTrigger(Notif::Misc, Notif::Type::Error, 3000, "Writing to SD card failed!");
	}

	notif3dsTick();
	notif3dsSync();

	// Draw the previous frame before resetting its layer list and PPU.
	if (gpu3dsFrameBegin(0, pendingSnesDraw) && lastSubmitDrew)
		t3dsSampleGpuDrawingTime();
	lastSubmitDrew = firstFrame || pendingSnesDraw;
		if (pendingSnesDraw) {
			t3dsStartTimer(TIMER_DRAW_SNES_SCREEN);
			gpu3dsDrawSnesScreen();
			t3dsStopTimer(TIMER_DRAW_SNES_SCREEN);
			snesScreenNeedsRedraw = false;
		}

		if (firstFrame || pendingSnesDraw) {
			t3dsStartTimer(TIMER_DRAW_SCENE);
			impl3dsSceneRender(firstFrame);
			t3dsStopTimer(TIMER_DRAW_SCENE);
		}
	gpu3dsFrameEnd();

	// Keep the CPU-heavy achievement check after GPU submission.
	ra3dsDoFrame();

	if (firstFrame)
		Memory.ApplySpeedHackPatches();

	impl3dsScanInput();

	if (input3dsIsFrameAdvanceActive()) {
		snd3dsStopPlaying();
		while (!input3dsShouldRunFrame() && session3DS.emulatorState == EMUSTATE_EMULATE) {
			if (!aptMainLoop())
				return;
			// Save jobs can finish while emulation is paused.
			sav3dsProcessSaveCompletion(false);
			impl3dsRepaintFrame();
			gpu3dsWaitForVBlank(settings3DS.GameScreen);
			impl3dsScanInput();
		}
		if (session3DS.emulatorState != EMUSTATE_EMULATE)
			return;
		if (!input3dsIsFrameAdvanceActive())
			snd3dsStartPlaying();
		skipDrawingFrame = false;
	}

	IPPU.RenderThisFrame = !skipDrawingFrame;
	pendingSnesDraw = !skipDrawingFrame;

	if (!skipDrawingFrame || firstFrame)
		gpu3dsPrepareSnesScreenForNextFrame();

	t3dsStartTimer(TIMER_S9X_MAIN_LOOP);
	if (!Settings.SA1)
		S9xMainLoop();
	else
		S9xMainLoopWithSA1();
	t3dsStopTimer(TIMER_S9X_MAIN_LOOP);

	msu3dsEmulatedFrame();

	ra3dsDrainEvents();
}


void impl3dsSaveCheats()
{
    if (!session3DS.cheatsDirty || !session3DS.isRomLoaded) return;

    char path[PATH_MAX];
    file3dsGetRelatedPath(Memory.ROMFilename, path, sizeof(path), ".chx", CHEATS_DIR, true);

    // Only deleting the last cheat leaves a dirty, empty list.
    if (Cheat.num_cheats == 0) {
        if (remove(path) == 0)
            file3dsSetFileInfo(path, { false, 0 });
    } else {
        S9xSaveCheatTextFile(path);
    }

    session3DS.cheatsDirty = false;
}

void impl3dsSwapJoypads() {
    Settings.SwapJoypads = Settings.SwapJoypads ? false : true;
    notif3dsTrigger(Notif::ControllerSwapped, Notif::Type::Info);
}

static ScreenshotRegion impl3dsGetScreenshotRegion(float scale, bool centered) {
	ScreenshotRegion screenshotRegion;
	screenshotRegion.scale = scale;
	screenshotRegion.width = SNES_WIDTH * scale;
	screenshotRegion.height = PPU.ScreenHeight * scale;

	if (centered) {
        screenshotRegion.x = (settings3DS.GameScreenWidth - screenshotRegion.width) / 2;
		screenshotRegion.y = (SCREEN_HEIGHT - screenshotRegion.height) / 2;
	} else {
        screenshotRegion.x = settings3DS.GameScreenWidth - screenshotRegion.width;
		screenshotRegion.y = SCREEN_HEIGHT - screenshotRegion.height;
	}
	return screenshotRegion;
}

void impl3dsPrepareScreenshot(float scale, bool centered) {
	if (screenshot.pending) return;

	screenshot.region = impl3dsGetScreenshotRegion(scale, centered);
	screenshot.pending = true;
}

static void impl3dsReadBackScreenshotFrame(const ScreenshotRegion& screenshotRegion) {
	GPU3DS.screenshotScale = screenshotRegion.scale;
	gpu3dsFrameBegin(0, true);
	// Wait for the pending swap so capture cannot draw into the visible buffer.
	if (gspIsPresentPending(settings3DS.GameScreen))
		gpu3dsWaitForVBlank(settings3DS.GameScreen);

	if (settings3DS.Mode7BilinearFilter) {
		gpu3dsDrawSnesScreen();
		snesScreenNeedsRedraw = true;
	}

	impl3dsSceneRender(true, false, &screenshotRegion);
	gpu3dsFrameEnd();
	GPU3DS.screenshotScale = 0.0f;
	// SNES_MAIN may still have the screenshot filter.
	gpu3dsInvalidateTextureBind();

	gpu3dsWaitForRenderQueue();

    // Undo the buffer swap that C3D_FrameEnd performed internally
    // so gfxGetFramebuffer returns the buffer the GPU just wrote to.
    gfxScreenSwapBuffers(settings3DS.GameScreen, gpu3dsGetIOD() != 0.0f);

    impl3dsInvalidateScreen(settings3DS.GameScreen, false, gfxIsWide());
}

static void impl3dsFinishScreenshot() {
	menu3dsSetScreenDirty();
    skipNextFpsUpdate = true;
}

void impl3dsCaptureScreenshot(u8* pixels, int* width, int* height) {
	// Preserve the region selected by a pending hotkey capture.
	impl3dsPrepareScreenshot();
	const ScreenshotRegion screenshotRegion = screenshot.region;
	screenshot.pending = false;

	impl3dsReadBackScreenshotFrame(screenshotRegion);

	img3dsCaptureScreenRegion(pixels, screenshotRegion.width, screenshotRegion.height, screenshotRegion.x, screenshotRegion.y, settings3DS.GameScreen, gfxIsWide());
	impl3dsFinishScreenshot();

	*width = screenshotRegion.width;
	*height = screenshotRegion.height;
}

bool impl3dsCaptureThumbnail(u16* pixels, size_t pixelsCapacity, int* width, int* height) {
	const ScreenshotRegion screenshotRegion = impl3dsGetScreenshotRegion(0.5f, true);
	if ((size_t)screenshotRegion.width * screenshotRegion.height * sizeof(u16) > pixelsCapacity) {
		return false;
	}

	impl3dsReadBackScreenshotFrame(screenshotRegion);
	img3dsCaptureScreenRegionRgb565(pixels, screenshotRegion.width, screenshotRegion.height, screenshotRegion.x, screenshotRegion.y, settings3DS.GameScreen, gfxIsWide());
	impl3dsFinishScreenshot();

	*width = screenshotRegion.width;
	*height = screenshotRegion.height;
	return true;
}

//=============================================================================
// Snes9x related functions
//=============================================================================
void _splitpath (const char *path, char *drive, char *dir, char *fname, char *ext)
{
	*drive = 0;

	const char	*slash = strrchr(path, SLASH_CHAR),
				*dot   = strrchr(path, '.');

	if (dot && slash && dot < slash)
		dot = NULL;

	if (!slash)
	{
		*dir = 0;

		strcpy(fname, path);

		if (dot)
		{
			fname[dot - path] = 0;
			strcpy(ext, dot + 1);
		}
		else
			*ext = 0;
	}
	else
	{
		strcpy(dir, path);
		dir[slash - path] = 0;

		strcpy(fname, slash + 1);

		if (dot)
		{
			fname[dot - slash - 1] = 0;
			strcpy(ext, dot + 1);
		}
		else
			*ext = 0;
	}
}

void _makepath (char *path, const char *, const char *dir, const char *fname, const char *ext)
{
	if (dir && *dir)
	{
		strcpy(path, dir);
		strcat(path, SLASH_STR);
	}
	else
		*path = 0;

	strcat(path, fname);

	if (ext && *ext)
	{
		strcat(path, ".");
		strcat(path, ext);
	}
}

void S9xMessage (int type, int number, const char *message)
{
	//printf("%s\n", message);
}

bool8 S9xInitUpdate (void)
{
	return (TRUE);
}

bool8 S9xDeinitUpdate (int width, int height, bool8 sixteen_bit)
{
	return (TRUE);
}



void S9xAutoSaveSRAM (void)
{
    CPU.SRAMModified = false;

    // generate silence instead of stopping NDSP
    snd3DS.generateSilence = true;

	char path[PATH_MAX];
	sav3dsGetSRAMPath(path, sizeof(path));

	// SaveSRAM also returns FALSE when the cart has nothing to save.
	if (!Memory.SaveSRAM (path) && Memory.PrepareSRAMSave ()) {
		log3dsWrite("SRAM save failed: %s", path);
		// Mark SRAM dirty so the next save retries.
		CPU.SRAMModified = TRUE;
		session3DS.sdWriteFailPending = true;
	}

    // instead of starting NDSP, we continue to mix 
    snd3DS.generateSilence = false;
}

void S9xGenerateSound ()
{
}


void S9xExit (void)
{

}

void S9xSetPalette (void)
{
	return;
}


bool8 S9xOpenSoundDevice(int mode, bool8 stereo, int buffer_size)
{
	return (TRUE);
}

const char * S9xGetFilenameInc (const char *ex)
{
	static char	s[PATH_MAX + 1];
	char		drive[_MAX_DRIVE + 1], dir[_MAX_DIR + 1], fname[_MAX_FNAME + 1], ext[_MAX_EXT + 1];

	unsigned int	i = 0;
	struct stat		buf;

	_splitpath(Memory.ROMFilename, drive, dir, fname, ext);

	do {
		#pragma GCC diagnostic push
		#pragma GCC diagnostic ignored "-Wformat-truncation"
		int written = snprintf(s, sizeof(s), "%s/%s.%03u%s", dir, fname, i++, ex);
		#pragma GCC diagnostic pop
		if (written < 0 || (size_t) written >= sizeof(s)) {
			s[0] = '\0';
			break;
		}
	}
	while (stat(s, &buf) == 0 && i < 1000);

	return (s);
}


bool8 S9xReadMousePosition (int which1_0_to_1, int &x, int &y, uint32 &buttons)
{
	return FALSE;
}

bool8 S9xReadSuperScopePosition (int &x, int &y, uint32 &buttons)
{
	return FALSE;
}

bool JustifierOffscreen()
{
	return 0;
}

void JustifierButtons(uint32& justifiers)
{

}

char * osd_GetPackDir(void)
{

    return NULL;
}

const char *S9xBasename (const char *f)
{
    const char *p;
    if ((p = strrchr (f, '/')) != NULL || (p = strrchr (f, '\\')) != NULL)
	return (p + 1);

    return (f);
}


bool8 S9xOpenSnapshotFile (const char *filename, STREAM *file)
{
    if ((*file = file3dsOpen(filename, "rb")))
    {
        return (TRUE);
    }

    return (FALSE);
}

void S9xCloseSnapshotFile (STREAM file)
{
	file3dsClose(file);
}

void S9xParseArg (char **argv, int &index, int argc)
{

}

void S9xExtraUsage ()
{

}

void S9xGraphicsMode ()
{

}
void S9xTextMode ()
{

}
void S9xSyncSpeed (void)
{
}

uint32 prevConsoleJoyPad = 0;
u32 prevConsoleButtonPressed[10];
u32 buttons3dsPressed[10];

uint32 S9xReadJoypad (int which1_0_to_4)
{
    if (which1_0_to_4 != 0) {
        return 0;
    }

	u32 keysHeld3ds = input3dsGetCurrentKeysHeld();
    u32 consoleJoyPad = 0;

    if (keysHeld3ds & (settings3DS.BindCirclePad == 1 ? KEY_UP : KEY_DUP)) consoleJoyPad |= SNES_UP_MASK;
    if (keysHeld3ds & (settings3DS.BindCirclePad == 1 ? KEY_DOWN : KEY_DDOWN)) consoleJoyPad |= SNES_DOWN_MASK;
    if (keysHeld3ds & (settings3DS.BindCirclePad == 1 ? KEY_LEFT : KEY_DLEFT)) consoleJoyPad |= SNES_LEFT_MASK;
    if (keysHeld3ds & (settings3DS.BindCirclePad == 1 ? KEY_RIGHT : KEY_DRIGHT)) consoleJoyPad |= SNES_RIGHT_MASK;

	#define SET_CONSOLE_JOYPAD(i, mask, buttonMapping) 				\
		buttons3dsPressed[i] = (keysHeld3ds & mask);				\
		if (keysHeld3ds & mask) 									\
			consoleJoyPad |= 										\
				buttonMapping[i][0] |								\
				buttonMapping[i][1] |								\
				buttonMapping[i][2] |								\
				buttonMapping[i][3];								\

	if (settings3DS.UseGlobalButtonMappings)
	{
		SET_CONSOLE_JOYPAD(BTN3DS_L, KEY_L, settings3DS.GlobalButtonMapping)
		SET_CONSOLE_JOYPAD(BTN3DS_R, KEY_R, settings3DS.GlobalButtonMapping)
		SET_CONSOLE_JOYPAD(BTN3DS_A, KEY_A, settings3DS.GlobalButtonMapping)
		SET_CONSOLE_JOYPAD(BTN3DS_B, KEY_B, settings3DS.GlobalButtonMapping)
		SET_CONSOLE_JOYPAD(BTN3DS_X, KEY_X, settings3DS.GlobalButtonMapping)
		SET_CONSOLE_JOYPAD(BTN3DS_Y, KEY_Y, settings3DS.GlobalButtonMapping)
		SET_CONSOLE_JOYPAD(BTN3DS_SELECT, KEY_SELECT, settings3DS.GlobalButtonMapping);
		SET_CONSOLE_JOYPAD(BTN3DS_START, KEY_START, settings3DS.GlobalButtonMapping);
		SET_CONSOLE_JOYPAD(BTN3DS_ZL, KEY_ZL, settings3DS.GlobalButtonMapping)
		SET_CONSOLE_JOYPAD(BTN3DS_ZR, KEY_ZR, settings3DS.GlobalButtonMapping)
	}
	else
	{
		SET_CONSOLE_JOYPAD(BTN3DS_L, KEY_L, settings3DS.ButtonMapping)
		SET_CONSOLE_JOYPAD(BTN3DS_R, KEY_R, settings3DS.ButtonMapping)
		SET_CONSOLE_JOYPAD(BTN3DS_A, KEY_A, settings3DS.ButtonMapping)
		SET_CONSOLE_JOYPAD(BTN3DS_B, KEY_B, settings3DS.ButtonMapping)
		SET_CONSOLE_JOYPAD(BTN3DS_X, KEY_X, settings3DS.ButtonMapping)
		SET_CONSOLE_JOYPAD(BTN3DS_Y, KEY_Y, settings3DS.ButtonMapping)
		SET_CONSOLE_JOYPAD(BTN3DS_SELECT, KEY_SELECT, settings3DS.ButtonMapping);
		SET_CONSOLE_JOYPAD(BTN3DS_START, KEY_START, settings3DS.ButtonMapping);
		SET_CONSOLE_JOYPAD(BTN3DS_ZL, KEY_ZL, settings3DS.ButtonMapping)
		SET_CONSOLE_JOYPAD(BTN3DS_ZR, KEY_ZR, settings3DS.ButtonMapping)
	}


    // Handle turbo / rapid fire buttons.
    //
    std::array<int, 8> turbo = settings3DS.Turbo;
    if (settings3DS.UseGlobalTurbo)
        turbo = settings3DS.GlobalTurbo;

    #define HANDLE_TURBO(i, buttonMapping) 										\
		if (settings3DS.Turbo[i] && buttons3dsPressed[i]) { 		\
			if (!prevConsoleButtonPressed[i]) 						\
			{ 														\
				prevConsoleButtonPressed[i] = 9 - turbo[i];  		\
			} 														\
			else 													\
			{ 														\
				prevConsoleButtonPressed[i]--; 						\
				consoleJoyPad &= ~(									\
				buttonMapping[i][0] |								\
				buttonMapping[i][1] |								\
				buttonMapping[i][2] |								\
				buttonMapping[i][3]									\
				); \
			} \
		} \


	if (settings3DS.UseGlobalButtonMappings)
	{
		HANDLE_TURBO(BTN3DS_A, settings3DS.GlobalButtonMapping);
		HANDLE_TURBO(BTN3DS_B, settings3DS.GlobalButtonMapping);
		HANDLE_TURBO(BTN3DS_X, settings3DS.GlobalButtonMapping);
		HANDLE_TURBO(BTN3DS_Y, settings3DS.GlobalButtonMapping);
		HANDLE_TURBO(BTN3DS_L, settings3DS.GlobalButtonMapping);
		HANDLE_TURBO(BTN3DS_R, settings3DS.GlobalButtonMapping);
		HANDLE_TURBO(BTN3DS_ZL, settings3DS.GlobalButtonMapping);
		HANDLE_TURBO(BTN3DS_ZR, settings3DS.GlobalButtonMapping);
	}
	else
	{
		HANDLE_TURBO(BTN3DS_A, settings3DS.ButtonMapping);
		HANDLE_TURBO(BTN3DS_B, settings3DS.ButtonMapping);
		HANDLE_TURBO(BTN3DS_X, settings3DS.ButtonMapping);
		HANDLE_TURBO(BTN3DS_Y, settings3DS.ButtonMapping);
		HANDLE_TURBO(BTN3DS_L, settings3DS.ButtonMapping);
		HANDLE_TURBO(BTN3DS_R, settings3DS.ButtonMapping);
		HANDLE_TURBO(BTN3DS_ZL, settings3DS.ButtonMapping);
		HANDLE_TURBO(BTN3DS_ZR, settings3DS.ButtonMapping);
	}

    prevConsoleJoyPad = consoleJoyPad;

    return consoleJoyPad;
}
