
#ifndef _3DSGPU_H_
#define _3DSGPU_H_

#include <3ds.h>
#include <citro3d.h>
#include <tex3ds.h>
#include "gfx.h"
#include "3dslog.h"

#define BW_STENCIL      32
#define BW_TEX_BIND     5
#define BW_TARGET       3
#define BW_ALPHA_BLEND  4
#define BW_TEX_ENV      4
#define BW_ALPHA_TEST   4
#define BW_TEX_OFFSET   2
#define BW_DEPTH_TEST   2
#define BW_SHADER       2
#define BW_TEX_REPEAT   2

#define PACKED_MASK(width, offset) (((1ULL << (width)) - 1ULL) << (offset))

#define OFF_STENCIL      0
#define OFF_TEX_BIND     (OFF_STENCIL + BW_STENCIL)
#define OFF_TARGET       (OFF_TEX_BIND + BW_TEX_BIND)
#define OFF_ALPHA_BLEND  (OFF_TARGET + BW_TARGET)
#define OFF_TEX_ENV      (OFF_ALPHA_BLEND + BW_ALPHA_BLEND)
#define OFF_ALPHA_TEST   (OFF_TEX_ENV + BW_TEX_ENV)
#define OFF_TEX_OFFSET   (OFF_ALPHA_TEST + BW_ALPHA_TEST)
#define OFF_DEPTH_TEST   (OFF_TEX_OFFSET + BW_TEX_OFFSET)
#define OFF_SHADER       (OFF_DEPTH_TEST + BW_DEPTH_TEST)
#define OFF_TEX_REPEAT   (OFF_SHADER + BW_SHADER)

#define PACKED_MASK_STENCIL      PACKED_MASK(BW_STENCIL,     OFF_STENCIL)
#define PACKED_MASK_TEX_BIND     PACKED_MASK(BW_TEX_BIND,    OFF_TEX_BIND)
#define PACKED_MASK_TARGET       PACKED_MASK(BW_TARGET,      OFF_TARGET)
#define PACKED_MASK_ALPHA_BLEND  PACKED_MASK(BW_ALPHA_BLEND, OFF_ALPHA_BLEND)
#define PACKED_MASK_TEX_ENV      PACKED_MASK(BW_TEX_ENV,     OFF_TEX_ENV)
#define PACKED_MASK_ALPHA_TEST   PACKED_MASK(BW_ALPHA_TEST,  OFF_ALPHA_TEST)
#define PACKED_MASK_TEX_OFFSET   PACKED_MASK(BW_TEX_OFFSET,  OFF_TEX_OFFSET)
#define PACKED_MASK_DEPTH_TEST   PACKED_MASK(BW_DEPTH_TEST,  OFF_DEPTH_TEST)
#define PACKED_MASK_SHADER       PACKED_MASK(BW_SHADER,      OFF_SHADER)
#define PACKED_MASK_TEX_REPEAT   PACKED_MASK(BW_TEX_REPEAT,  OFF_TEX_REPEAT)


#define DISPLAY_TRANSFER_FMT GX_TRANSFER_FMT_RGB8

#define DISPLAY_TRANSFER_FLAGS \
	(GX_TRANSFER_FLIP_VERT(0) | GX_TRANSFER_OUT_TILED(0) | GX_TRANSFER_RAW_COPY(0) | \
	GX_TRANSFER_IN_FORMAT(DISPLAY_TRANSFER_FMT) | GX_TRANSFER_OUT_FORMAT(DISPLAY_TRANSFER_FMT) | \
	GX_TRANSFER_SCALING(GX_TRANSFER_SCALE_NO))

#define IOD_MAX_PIXELS 8.0f

#define STENCIL_TEST_DISABLED 16
#define STENCIL_TEST_ENABLED_WINDOWING_DISABLED 1

#define SCREEN_TARGET_COUNT  3

typedef enum {
    SCREEN_TARGET_LEFT,
    SCREEN_TARGET_RIGHT,
    SCREEN_TARGET_BOTTOM
} SCREEN_TARGET;

typedef enum { 
    SPROGRAM_SCREEN, 
    SPROGRAM_TILES, 
    SPROGRAM_MODE7, 
    SPROGRAM_COUNT,
} SGPU_SHADER_PROGRAM;

typedef enum { 
    ULOC_PROJECTION,
    ULOC_TEX_SCALE,
    ULOC_TEX_OFFSET,
    ULOC_UPDATE_FRAME,
    ULOC_CHROMA_SCALE,
    ULOC_COUNT
} SGPU_SHADER_ULOC;

typedef enum
{
    TARGET_SNES_MAIN,    
	TARGET_SNES_SUB,
	TARGET_SNES_DEPTH,
	TARGET_SNES_MODE7_FULL,
    TARGET_SNES_MODE7_TILE_0,
	TARGET_SCREEN_GAME,
    TARGET_SCREEN_SECOND,
    TARGET_COUNT,
} SGPU_TARGET_ID;

typedef enum
{
    // --- Ingame Textures ---
    SNES_MAIN,
    SNES_SUB,
	SNES_DEPTH,
	SNES_MODE7_FULL,
	SNES_MODE7_TILE_0,
	SNES_TILE_CACHE,
    SNES_MODE7_TILE_CACHE,
    
    // --- UI Textures ---
    UI_OVERLAY,
    UI_BG_GAME,
    UI_BG_SECOND,
    UI_SPLASH,
    UI_PAUSE,        // pause prompt, baked text (romfs gfx/pause.t3x)
    UI_CRT_MASK,
    UI_NOTIF_MSG,
    UI_NOTIF_FPS,
    UI_NOTIF_RICH,           // rich toast: two text lines
    UI_NOTIF_RICH_BADGE,     // rich toast: 64x64 thumbnail, drawn scaled to 48x48
    UI_RA_INDICATOR_TEXT,    // RA indicators: progress value + overflow count
    UI_RA_PROGRESS_BADGE,    // RA progress indicator: 64x64 badge
    UI_RA_CHALLENGE_BADGE,   // RA challenge indicator: atlas of 64x64 badges

    TEX_COUNT,
} SGPU_TEXTURE_ID;

typedef enum 
{
    TEX_ENV_REPLACE_COLOR,
    TEX_ENV_REPLACE_TEXTURE0,
    TEX_ENV_REPLACE_TEXTURE0_COLOR_ALPHA,
    TEX_ENV_REPLACE_TEXTURE0_VERTEX_ALPHA,
    TEX_ENV_MODE7_HIGH_PRIORITY,
    TEX_ENV_BLEND_COLOR_TEXTURE0,
    TEX_ENV_MODULATE_COLOR,
    TEX_ENV_SCREEN_COLOR,
    TEX_ENV_UNSET,
} SGPU_TEX_ENV;

typedef enum 
{
    ALPHA_TEST_DISABLED,
    ALPHA_TEST_NE_ZERO,
    ALPHA_TEST_GTE_1_0,
    ALPHA_TEST_LT_1_0,
    ALPHA_TEST_UNSET,
} SGPU_ALPHA_TEST;

typedef enum 
{
    ALPHA_BLENDING_DISABLED,
    ALPHA_BLENDING_ENABLED,
    ALPHA_BLENDING_KEEP_DEST_ALPHA,
    ALPHA_BLENDING_ADD,
    ALPHA_BLENDING_ADD_DIV2,
    ALPHA_BLENDING_SUB,
    ALPHA_BLENDING_SUB_DIV2,
    ALPHA_BLENDING_UNSET,
} SGPU_ALPHA_BLENDINGMODE;

typedef enum {
    SGPU_STATE_DISABLED,
    SGPU_STATE_ENABLED,
    SGPU_STATE_UNSET,
} SGPU_STATE;

// Modes 5/6: which second sample the main/sub blend averages
typedef enum {
    TEX_OFFSET_NONE,
    TEX_OFFSET_COLUMN,
    TEX_OFFSET_ROW,
    TEX_OFFSET_UNSET,
} SGPU_TEX_OFFSET;

typedef enum {
    TOP_MODE_2D   = 0,
    TOP_MODE_3D   = 1,
    TOP_MODE_WIDE = 2,
} SGPU_TOP_MODE;

typedef enum
{
    VBO_SCENE_RECT,
    VBO_SCENE_TILE,
    VBO_SCENE_MODE7_LINE,
    VBO_MODE7_TILE,
    VBO_SCREEN,
    VBO_SCREEN_STRIP,
    VBO_COUNT,
} SGPU_VBO_ID;

typedef struct
{   
    u32                     param;
    SGPU_TEXTURE_ID         id;
    GPU_TEXCOLOR            fmt;
    u16                     width;
    u16                     height;
} SGPUTextureConfig;

typedef struct
{
	C3D_Mtx                 projection;
    C3D_Tex                 tex;
    C3D_RenderTarget        *target;
    SGPU_TEXTURE_ID         id;

    float                   scale[4];
} SGPUTexture;

typedef struct {
	DVLB_s 				*dvlb;
	shaderProgram_s 	shaderProgram;
} SGPUShader;

typedef struct
{
  GPU_FORMATS format;
  int count;
} AttrInfoFormat;

typedef struct
{
    SGPU_VBO_ID         id;
    int                 sizeInBytes;
    int                 vertexSize;
    int                 totalAttributes;
    AttrInfoFormat      attrFormat[4];
} SVertexListInfo;

typedef struct
{
    C3D_AttrInfo        attrInfo;

    void                *data;
    void                *data_base;
    
    u32                 sizeInBytes;
    u32                 vertexSize;
    int                 count;
    int                 from;
    
    GPU_Primitive_t     primitive;
    SGPU_VBO_ID         id;
    bool                flip;
} SVertexList;

typedef union {
    struct {
        u32 stencilTest;
        SGPU_TEXTURE_ID textureBind : BW_TEX_BIND; // max enum value = 127
        SGPU_TARGET_ID target : BW_TARGET;

        SGPU_ALPHA_BLENDINGMODE alphaBlending : BW_ALPHA_BLEND;
        SGPU_TEX_ENV textureEnv : BW_TEX_ENV; // max enum value = 7

        SGPU_ALPHA_TEST alphaTest : BW_ALPHA_TEST;
        SGPU_TEX_OFFSET textureOffset : BW_TEX_OFFSET;
        SGPU_STATE depthTest : BW_DEPTH_TEST;

        SGPU_SHADER_PROGRAM shader : BW_SHADER;
        SGPU_STATE textureRepeat : BW_TEX_REPEAT; // Mode 7 map wraps around
        u32 _padding : 4;
    };
    u64 packed;
} SGPURenderState;

_Static_assert(sizeof(SGPURenderState) == 8, "SGPURenderState is not 64-bits!");

typedef struct
{
    SGPUTexture                 textures[TEX_COUNT];
    SVertexList                 vertices[VBO_COUNT];
    SGPUShader                  shaders[SPROGRAM_COUNT];

    SGPURenderState             currentRenderState;
    SGPURenderState             appliedRenderState;

    C3D_Mtx                     projectionTopScreen;
    C3D_Mtx                     projectionBottomScreen;

    C3D_RenderTarget            *screenTargets[SCREEN_TARGET_COUNT];
    SGPU_VBO_ID                 currentVboId;

    u32                         currentRenderTargetDim;
    u32                         currentTextureDim;

    u32                         vramTotal;
    u32                         linearMemTotal;

    s8                          shaderULocs[ULOC_COUNT];


    SGPU_TOP_MODE               topMode;
    gfx3dSide_t                 activeSide;
} SGPU3DS;

extern SGPU3DS GPU3DS;

// Explicitly naming these for context
static const SGPU_TEXTURE_ID UI_TEXTURE_START = UI_OVERLAY;
static const SGPU_TEXTURE_ID TEX_UNSET = TEX_COUNT;
static const SGPU_SHADER_PROGRAM SPROGRAM_UNSET = SPROGRAM_COUNT;
static const SGPU_TARGET_ID TARGET_UNSET = TARGET_COUNT;

bool gpu3dsInitialize();
void gpu3dsFinalize();

bool gpu3dsAllocVertexList(SVertexListInfo *info);
void gpu3dsDeallocVertexList(SVertexList *list);

bool gpu3dsAllocVramTextureAndTarget(SGPUTexture *texture, const SGPUTextureConfig *config);
bool gpu3dsAllocLinearTexture(SGPUTexture *texture, const SGPUTextureConfig *config);

void gpu3dsClearTexture(SGPUTexture *texture, u32 color = 0);
void gpu3dsDestroyTexture(SGPUTexture *texture);

int gpu3dsGetPixelSize(GPU_TEXCOLOR pixelFormat);
size_t gpu3dsGetFmtSize(GPU_TEXCOLOR pixelFormat); 
u8 gpu3dsGetFrameBufferFmt(GPU_TEXCOLOR pixelFormat, bool isDepthBuffer = false);
s8 gpu3dsGetTransferFmt(GPU_TEXCOLOR pixelFormat);

u32 gpu3dsGetNextPowerOf2(u32 v);

void gpu3dsCopyVRAMTilesIntoMode7TileVertexes(uint8 *VRAM);
void gpu3dsIncrementMode7UpdateFrameCount();

void gpu3dsResetState();

bool gpu3dsInitializeShaderUniformLocations();

void gpu3dsLoadShader(SGPU_SHADER_PROGRAM shaderIndex, u32 *shaderBinary, int size, int geometryShaderStride);

void gpu3dsSetRenderTargetToFrameBuffer(SGPU_TARGET_ID targetId);
void gpu3dsSetRenderTargetToTexture(SGPU_TARGET_ID textureId);

void gpu3dsPrepareListForNextFrame(SVertexList *list, bool swap = false);

void gpu3dsEnableAlphaTestNotEqualsZero();
void gpu3dsEnableAlphaTestGreaterThanEqualsOne();
void gpu3dsEnableAlphaTestLessThanOne();
void gpu3dsDisableAlphaTest();

void gpu3dsEnableDepthTest();
void gpu3dsDisableDepthTest();

void gpu3dsEnableStencilTest(GPU_TESTFUNC func, u8 ref, u8 input_mask);
void gpu3dsDisableStencilTest();

void gpu3dsSetTextureEnvironmentReplaceColor();
void gpu3dsSetTextureEnvironmentReplaceTexture0();
void gpu3dsSetTextureEnvironmentReplaceTexture0WithColorAlpha();
void gpu3dsSetTextureEnvironmentReplaceTexture0WithVertexAlpha();
void gpu3dsSetTextureEnvironmentMode7HighPriority();
void gpu3dsSetTextureEnvironmentBlendColorOnTexture();
void gpu3dsSetTextureEnvironmentModulateColor();
void gpu3dsSetTextureEnvironmentScreenColor();
void gpu3dsInitChromaTarget();
void gpu3dsDrawOnChromaTarget();
void gpu3dsBindChromaTexture();
void gpu3dsSetScreenColorChroma(bool enabled);
void gpu3dsSetTextureEnvironmentChromaSplit(u32 saturationAlpha);

void gpu3dsBindTexture(SGPU_TEXTURE_ID textureId, int unit = 0);

void gpu3dsEnableAlphaBlending();
void gpu3dsEnableAdditiveBlending();
void gpu3dsEnableSubtractiveBlending();
void gpu3dsEnableAdditiveDiv2Blending();
void gpu3dsEnableSubtractiveDiv2Blending();
void gpu3dsDisableAlphaBlending();
void gpu3dsDisableAlphaBlendingKeepDestAlpha();

void gpu3dsSetDefaultRenderState(SGPU_SHADER_PROGRAM shader, bool isSecondScreen = false);
void gpu3dsSetFragmentOperations(SGPURenderState *state, u64 diff);
void gpu3dsSetShaderAndUniforms(SGPURenderState *state, u64 diff, bool targetUpdated, bool textureUpdated);



static inline void gpu3dsWaitForVBlank(gfxScreen_t screen) {
    if (screen == GFX_TOP)
        gspWaitForVBlank0();
    else
        gspWaitForVBlank1();
}

// Preserve an already-signaled vblank; gspWaitForVBlank0/1 clear it first.
static inline void gpu3dsWaitForVBlankBanked(gfxScreen_t screen) {
    gspWaitForEvent(screen == GFX_TOP ? GSPGPU_EVENT_VBlank0 : GSPGPU_EVENT_VBlank1, false);
}

static inline void gpu3dsApplyRenderState(SGPURenderState *state)
{
    u64 diff = GPU3DS.appliedRenderState.packed ^ state->packed;
    if (!diff) return;
    
    bool targetUpdated = diff & PACKED_MASK_TARGET;
    
    if (targetUpdated) {
        if (state->target == TARGET_SCREEN_GAME || state->target == TARGET_SCREEN_SECOND) {
            gpu3dsSetRenderTargetToFrameBuffer(state->target);
        } else {
            gpu3dsSetRenderTargetToTexture(state->target);
        }
    }

    // update texture + environment
    bool textureUpdated = diff & PACKED_MASK_TEX_BIND;

    if (textureUpdated || (diff & PACKED_MASK_TEX_REPEAT)) {
        gpu3dsBindTexture(state->textureBind);
    }

    if (diff & PACKED_MASK_TEX_ENV) {
        switch (state->textureEnv)
        {
            case TEX_ENV_REPLACE_TEXTURE0:
                gpu3dsSetTextureEnvironmentReplaceTexture0();
                break;
            case TEX_ENV_BLEND_COLOR_TEXTURE0:
                gpu3dsSetTextureEnvironmentBlendColorOnTexture();
                break;
            case TEX_ENV_REPLACE_TEXTURE0_COLOR_ALPHA:
                gpu3dsSetTextureEnvironmentReplaceTexture0WithColorAlpha();
                break;
            case TEX_ENV_REPLACE_TEXTURE0_VERTEX_ALPHA:
                gpu3dsSetTextureEnvironmentReplaceTexture0WithVertexAlpha();
                break;
            case TEX_ENV_MODE7_HIGH_PRIORITY:
                gpu3dsSetTextureEnvironmentMode7HighPriority();
                break;
            case TEX_ENV_MODULATE_COLOR:
                gpu3dsSetTextureEnvironmentModulateColor();
                break;
            case TEX_ENV_SCREEN_COLOR:
                gpu3dsSetTextureEnvironmentScreenColor();
                break;
            default:
                gpu3dsSetTextureEnvironmentReplaceColor();
                break;
        }
    }

    gpu3dsSetFragmentOperations(state, diff);
    gpu3dsSetShaderAndUniforms(state, diff, targetUpdated, textureUpdated);

    GPU3DS.appliedRenderState = *state;
}

static inline void gpu3dsSetAttributeBuffers(SVertexList *list)
{
    if (GPU3DS.currentVboId != list->id)
    {
	    C3D_SetAttrInfo(&list->attrInfo);

	    C3D_BufInfo *bufInfo = C3D_GetBufInfo();
	    BufInfo_Init(bufInfo);
	    BufInfo_Add(bufInfo, list->data, list->vertexSize, list->attrInfo.attrCount, list->attrInfo.permutation);
	    GPU3DS.currentVboId = list->id;
    }
}

void gpu3dsDraw(SVertexList *list, const void* indices, int count, int from = -1);
bool gpu3dsFrameBegin(u8 flags = 0, bool ingame = false, bool isSecondScreen = false);
void gpu3dsFrameEnd(u8 flags = 0);
bool gpu3dsIsRenderQueueDone();
void gpu3dsWaitForRenderQueue();
void gpu3dsInvalidateTextureBind();
// Textures used by the submitted frame.
bool gpu3dsSubmissionUsesTexture(SGPU_TEXTURE_ID textureId);
// Written only by gpu3dsFrameEnd; inline reads keep the per-decode gate cheap.
extern u32 gpu3dsSubmittedFrameCount;
static inline u32 gpu3dsSubmissionCount()
{
    return gpu3dsSubmittedFrameCount;
}
bool gpu3dsFrameBeginSucceeded();
bool gpu3dsClearScreen(gfxScreen_t screen, bool isTopStereo = false);

float gpu3dsGetIOD();
float gpu3dsGetIODBase();
bool gpu3dsIs3DAvailable();
bool gpu3dsIsWideAvailable();
bool gpu3dsSetTopMode(); // Returns true if the applied gfx state changed

const char* gpu3dsTextureIDToString(SGPU_TEXTURE_ID id);
const char* gpu3dsTexColorToString(GPU_TEXCOLOR color);
const char* gpu3dsVboIDToString(SGPU_VBO_ID id);


#endif
