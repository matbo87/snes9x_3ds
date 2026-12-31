#include <3ds.h>
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <ctime>
#include <vector>
#include <string.h>
#include <stdio.h>

#include "snes9x.h"
#include "memmap.h"
#include "3dsgpu.h"
#include "3dsfiles.h"
#include "3dsimpl.h"
#include "3dssettings.h"
#include "3dslog.h"
#include "3dslcd.h"
#include "3dsutils.h"

SGPU3DS GPU3DS;

// Internal citro3d queue APIs; IsDone is added by patches/citro3d.patch.
extern "C" void C3Di_RenderQueueWaitDone(void);
extern "C" bool C3Di_RenderQueueIsDone(void);

// One bit per texture id.
static_assert(TEX_UNSET < 32, "texture usage mask needs a wider type");
static u32  texturesUsedThisFrame = 0;
static u32  texturesUsedBySubmittedFrame = 0;
u32 gpu3dsSubmittedFrameCount = 0;
static bool frameBeginSucceeded = false;
static bool citro3dInitialized = false;

bool gpu3dsIsRenderQueueDone()
{
    return C3Di_RenderQueueIsDone();
}

void gpu3dsWaitForRenderQueue()
{
    if (citro3dInitialized)
        C3Di_RenderQueueWaitDone();
}

void gpu3dsInvalidateTextureBind()
{
    // Binding caches the texture id, so invalidate it when the address changes.
    GPU3DS.appliedRenderState.textureBind = TEX_UNSET;
}

bool gpu3dsSubmissionUsesTexture(SGPU_TEXTURE_ID textureId)
{
    return (texturesUsedBySubmittedFrame & (1u << textureId)) != 0;
}

bool gpu3dsFrameBeginSucceeded()
{
    return frameBeginSucceeded;
}

static const u8 colorFmtSizes[] = {2,1,0,0,0}; // from citro3d framebuffer.c

static SGPU_TOP_MODE gpu3dsGetTopMode()
{
    if (settings3DS.GameScreen != GFX_TOP)
        return TOP_MODE_2D;

    if (settings3DS.EnhancedResolution == Setting::EnhancedResolution::Wide && gpu3dsIsWideAvailable())
        return TOP_MODE_WIDE;

    if (!settings3DS.Disable3DSlider && gpu3dsIs3DAvailable())
        return TOP_MODE_3D;

    return TOP_MODE_2D;
}


//---------------------------------------------------------
// Returns the inter-ocular distance in pixels based on
// the 3D slider position. Returns 0 when slider is off.
//---------------------------------------------------------
float gpu3dsGetIOD()
{
    if (GPU3DS.topMode != TOP_MODE_3D)
        return 0.0f;

    return osGet3DSliderState() * gpu3dsGetIODBase();
}

float gpu3dsGetIODBase()
{
    if (settings3DS.Intensity3D == Setting::Intensity3D::High) {
        return IOD_MAX_PIXELS;
    }

    if (settings3DS.Intensity3D == Setting::Intensity3D::Medium) {
        return 5.0f;
    }

    return 3.0f;
}

bool gpu3dsIs3DAvailable()
{
    return device3DS.model != CFG_MODEL_2DS
        && device3DS.model != CFG_MODEL_N2DSXL;
}

bool gpu3dsIsWideAvailable()
{
    return device3DS.isReal3DS && device3DS.model != CFG_MODEL_2DS;
}

void gpu3dsEnableDepthTest()
{
    C3D_DepthTest(true, GPU_GEQUAL, GPU_WRITE_ALL);
}

void gpu3dsDisableDepthTest()
{
    C3D_DepthTest(false, GPU_ALWAYS, GPU_WRITE_ALL);
}


void gpu3dsEnableStencilTest(GPU_TESTFUNC func, u8 ref, u8 input_mask)
{
    C3D_StencilTest(true, func, ref, input_mask, 0);
}

void gpu3dsDisableStencilTest()
{
    C3D_StencilTest(false, GPU_ALWAYS, 0, 0, 0);
}


#define TEX_ENV_STAGES 6
static int texEnvStagesInUse = TEX_ENV_STAGES;

// Every environment ends with this, passing the number of stages it set.
static void gpu3dsClearTextureEnvFrom(int first)
{
	for (int i = first; i < texEnvStagesInUse; i++)
		C3D_TexEnvInit(C3D_GetTexEnv(i));
	texEnvStagesInUse = first;
}

void gpu3dsSetTextureEnvironmentReplaceColor()
{
    C3D_TexEnv* env = C3D_GetTexEnv(0);
    C3D_TexEnvInit(env);
    C3D_TexEnvSrc(env, C3D_Both, GPU_PRIMARY_COLOR);
    C3D_TexEnvFunc(env, C3D_Both, GPU_REPLACE);

	gpu3dsClearTextureEnvFrom(1);
}

// render solid UI shapes and textured text in a single GPU draw call
void gpu3dsSetTextureEnvironmentModulateColor() {
    C3D_TexEnv* env = C3D_GetTexEnv(0);
    C3D_TexEnvInit(env);

    C3D_TexEnvSrc(env, C3D_Both, GPU_TEXTURE0, GPU_PRIMARY_COLOR, GPU_PRIMARY_COLOR);
    C3D_TexEnvOpRgb(env, GPU_TEVOP_RGB_SRC_COLOR, GPU_TEVOP_RGB_SRC_COLOR, GPU_TEVOP_RGB_SRC_COLOR);
    C3D_TexEnvOpAlpha(env, GPU_TEVOP_A_SRC_ALPHA, GPU_TEVOP_A_SRC_ALPHA, GPU_TEVOP_A_SRC_ALPHA);
    C3D_TexEnvFunc(env, C3D_Both, GPU_MODULATE);

    gpu3dsClearTextureEnvFrom(1);
}

void gpu3dsSetTextureEnvironmentBlendColorOnTexture() {
    C3D_TexEnv* env = C3D_GetTexEnv(0);
    C3D_TexEnvInit(env);
    C3D_TexEnvOpRgb(env, GPU_TEVOP_RGB_SRC_COLOR, GPU_TEVOP_RGB_SRC_COLOR, GPU_TEVOP_RGB_ONE_MINUS_SRC_ALPHA);
    C3D_TexEnvSrc(env, C3D_RGB, GPU_TEXTURE0);
    C3D_TexEnvFunc(env, C3D_RGB, GPU_INTERPOLATE);
    C3D_TexEnvSrc(env, C3D_Alpha, GPU_TEXTURE0);
    C3D_TexEnvFunc(env, C3D_Alpha, GPU_REPLACE);

	gpu3dsClearTextureEnvFrom(1);
}

void gpu3dsSetTextureEnvironmentReplaceTexture0()
{
    C3D_TexEnv* env = C3D_GetTexEnv(0);
    C3D_TexEnvInit(env);
    C3D_TexEnvSrc(env, C3D_Both, GPU_TEXTURE0, GPU_TEXTURE0, GPU_TEXTURE0);
    C3D_TexEnvFunc(env, C3D_Both, GPU_REPLACE);

	gpu3dsClearTextureEnvFrom(1);
}

static C3D_TexEnv* gpu3dsScreenColorStage(int id, GPU_TEVSRC s1, GPU_TEVSRC s2, GPU_TEVSRC s3, GPU_COMBINEFUNC func)
{
    C3D_TexEnv* env = C3D_GetTexEnv(id);
    C3D_TexEnvInit(env);
    C3D_TexEnvSrc(env, C3D_RGB, s1, s2, s3);
    C3D_TexEnvFunc(env, C3D_RGB, func);
    return env;
}

// When enabled, the screen env adds the saturated chroma from unit 2.
static bool screenColorChroma = false;

// Chroma, 256 wide at any render width. Shares SNES_SUB's memory, which is free after compose.
static C3D_Tex chromaTex;
static C3D_RenderTarget *chromaTarget = NULL;

// h = c/2 + 1/2, so DOT3's (h - 1/2) term is c/2.
static void gpu3dsScreenColorHalfOffset(int id, GPU_TEVSRC src)
{
    C3D_TexEnv* env = gpu3dsScreenColorStage(id, src, GPU_CONSTANT, GPU_CONSTANT, GPU_MULTIPLY_ADD);
    C3D_TexEnvColor(env, 0xFF808080);
}

// RGB = p * lerp(b, 1, p) with p = vertex.rgb * c (vignette) and b = vertex.a (scanline row),
// so bright pixels fill the scanline gap. Output alpha comes from the CRT mask.
// Chroma variant: c = luma + (1 + s) * C, with s already in texture 2.
void gpu3dsSetTextureEnvironmentScreenColor()
{
    C3D_TexEnv* env;
    int next;

    if (screenColorChroma) {
        // 0: h
        gpu3dsScreenColorHalfOffset(0, GPU_TEXTURE0);

        // 1: luma/2 of the sharp picture (k = 1/2 + w/4)
        env = gpu3dsScreenColorStage(1, GPU_PREVIOUS, GPU_CONSTANT, GPU_PREVIOUS, GPU_DOT3_RGB);
        C3D_TexEnvColor(env, 0xFF87A592);

        // 2: 2 * (luma/2 + f - 1/2) = luma + (1 + s) * C
        env = gpu3dsScreenColorStage(2, GPU_PREVIOUS, GPU_TEXTURE2, GPU_PREVIOUS, GPU_ADD_SIGNED);
        C3D_TexEnvScale(env, C3D_RGB, GPU_TEVSCALE_2);
        next = 3;
    } else {
        // 0: c
        gpu3dsScreenColorStage(0, GPU_TEXTURE0, GPU_TEXTURE0, GPU_TEXTURE0, GPU_REPLACE);
        next = 1;
    }

    // alpha = mask
    env = C3D_GetTexEnv(0);
    C3D_TexEnvSrc(env, C3D_Alpha, GPU_TEXTURE1);
    C3D_TexEnvFunc(env, C3D_Alpha, GPU_REPLACE);

    // p, kept in the combiner buffer for two stages later
    gpu3dsScreenColorStage(next, GPU_PREVIOUS, GPU_PRIMARY_COLOR, GPU_PREVIOUS, GPU_MODULATE);
    C3D_TexEnvBufUpdate(C3D_RGB, BIT(next));

    // b * p
    env = gpu3dsScreenColorStage(next + 1, GPU_PREVIOUS, GPU_PRIMARY_COLOR, GPU_PREVIOUS, GPU_MODULATE);
    C3D_TexEnvOpRgb(env, GPU_TEVOP_RGB_SRC_COLOR, GPU_TEVOP_RGB_SRC_ALPHA);

    // p * p + b * p * (1 - p) = p * lerp(b, 1, p)
    gpu3dsScreenColorStage(next + 2, GPU_PREVIOUS_BUFFER, GPU_PREVIOUS, GPU_PREVIOUS_BUFFER, GPU_INTERPOLATE);

    gpu3dsClearTextureEnvFrom(next + 3);
}

static GPU_TEXTURE_FILTER_PARAM gpu3dsScreenFilter()
{
    return settings3dsIsImageScaled() && settings3DS.ScreenFilter == Setting::ScreenFilter::Smooth
        ? GPU_LINEAR : GPU_NEAREST;
}

void gpu3dsInitChromaTarget()
{
    chromaTex = GPU3DS.textures[SNES_SUB].tex;
    chromaTex.width = 256;
    chromaTarget = C3D_RenderTargetCreateFromTex(&chromaTex, GPU_TEXFACE_2D, 0, -1);
}

void gpu3dsDrawOnChromaTarget()
{
    C3D_FrameDrawOn(chromaTarget);
}

// Unit 2 reuses SNES_MAIN's texcoords, scaled from the render width to the chroma width.
void gpu3dsBindChromaTexture()
{
    GPU_TEXTURE_FILTER_PARAM filter = gpu3dsScreenFilter();
    C3D_TexSetFilter(&chromaTex, filter, filter);
    C3D_TexBind(2, &chromaTex);
    C3D_FVUnifSet(GPU_VERTEX_SHADER, GPU3DS.shaderULocs[ULOC_CHROMA_SCALE], 1.0f / GPU3DSExt.renderWidth, 1.0f / 256, 0, 0);
}

void gpu3dsSetScreenColorChroma(bool enabled)
{
    if (screenColorChroma == enabled)
        return;
    screenColorChroma = enabled;
    if (GPU3DS.appliedRenderState.textureEnv == TEX_ENV_SCREEN_COLOR)
        gpu3dsSetTextureEnvironmentScreenColor();
}

// Outside the render state: RGB = f = 1/2 + (1 + s) * C/2 of the tap, s = saturationAlpha / 255;
// alpha = vertex alpha (blend weight). Chroma is linear, so blending taps averages C.
void gpu3dsSetTextureEnvironmentChromaSplit(u32 saturationAlpha)
{
    // 0: h, alpha = blend weight
    gpu3dsScreenColorHalfOffset(0, GPU_TEXTURE0);
    C3D_TexEnv* env = C3D_GetTexEnv(0);
    C3D_TexEnvSrc(env, C3D_Alpha, GPU_PRIMARY_COLOR);
    C3D_TexEnvFunc(env, C3D_Alpha, GPU_REPLACE);

    // 1: luma
    env = gpu3dsScreenColorStage(1, GPU_PREVIOUS, GPU_CONSTANT, GPU_PREVIOUS, GPU_DOT3_RGB);
    C3D_TexEnvColor(env, 0xFF8ECAA6);

    // 2: C' = (c + 1 - luma) / 2 = C/2 + 1/2, kept in the combiner buffer
    env = gpu3dsScreenColorStage(2, GPU_TEXTURE0, GPU_PREVIOUS, GPU_CONSTANT, GPU_INTERPOLATE);
    C3D_TexEnvOpRgb(env, GPU_TEVOP_RGB_SRC_COLOR, GPU_TEVOP_RGB_ONE_MINUS_SRC_COLOR, GPU_TEVOP_RGB_SRC_COLOR);
    C3D_TexEnvColor(env, 0xFF808080);
    C3D_TexEnvBufUpdate(C3D_RGB, BIT(2));

    // 3: e = lerp(1/2, C', s)
    env = gpu3dsScreenColorStage(3, GPU_PREVIOUS, GPU_CONSTANT, GPU_CONSTANT, GPU_INTERPOLATE);
    C3D_TexEnvOpRgb(env, GPU_TEVOP_RGB_SRC_COLOR, GPU_TEVOP_RGB_SRC_COLOR, GPU_TEVOP_RGB_SRC_ALPHA);
    C3D_TexEnvColor(env, saturationAlpha << 24 | 0x808080);

    // 4: f = C' + e - 1/2
    gpu3dsScreenColorStage(4, GPU_PREVIOUS_BUFFER, GPU_PREVIOUS, GPU_PREVIOUS, GPU_ADD_SIGNED);

    gpu3dsClearTextureEnvFrom(5);
}

void gpu3dsSetTextureEnvironmentReplaceTexture0WithColorAlpha()
{
    C3D_TexEnv* env = C3D_GetTexEnv(0);
    C3D_TexEnvInit(env);
    C3D_TexEnvSrc(env, C3D_RGB, GPU_TEXTURE0, GPU_TEXTURE0, GPU_TEXTURE0);
    C3D_TexEnvSrc(env, C3D_Alpha, GPU_TEXTURE0);
	C3D_TexEnvFunc(env, C3D_RGB, GPU_REPLACE);
	C3D_TexEnvFunc(env, C3D_Alpha, GPU_MODULATE);

	gpu3dsClearTextureEnvFrom(1);
}

// EXTBG BG2 high priority: texel alpha 0xFF (high) / 0xEE (low) becomes a 1/0 mask,
// scaled by the vertex alpha. Needs ALPHA_TEST_NE_ZERO.
void gpu3dsSetTextureEnvironmentMode7HighPriority()
{
    C3D_TexEnv* env = C3D_GetTexEnv(0);
    C3D_TexEnvInit(env);
    C3D_TexEnvSrc(env, C3D_RGB, GPU_TEXTURE0);
    C3D_TexEnvFunc(env, C3D_RGB, GPU_REPLACE);
    C3D_TexEnvSrc(env, C3D_Alpha, GPU_TEXTURE0, GPU_CONSTANT);
    C3D_TexEnvFunc(env, C3D_Alpha, GPU_SUBTRACT);
    C3D_TexEnvColor(env, 0xEE000000);
    C3D_TexEnvScale(env, C3D_Alpha, GPU_TEVSCALE_4);

    env = C3D_GetTexEnv(1);
    C3D_TexEnvInit(env);
    C3D_TexEnvSrc(env, C3D_Both, GPU_PREVIOUS);
    C3D_TexEnvFunc(env, C3D_Both, GPU_REPLACE);
    C3D_TexEnvScale(env, C3D_Alpha, GPU_TEVSCALE_4);

    env = C3D_GetTexEnv(2);
    C3D_TexEnvInit(env);
    C3D_TexEnvSrc(env, C3D_RGB, GPU_PREVIOUS);
    C3D_TexEnvFunc(env, C3D_RGB, GPU_REPLACE);
    C3D_TexEnvSrc(env, C3D_Alpha, GPU_PREVIOUS, GPU_PRIMARY_COLOR);
    C3D_TexEnvFunc(env, C3D_Alpha, GPU_MODULATE);

	gpu3dsClearTextureEnvFrom(3);
}

void gpu3dsSetTextureEnvironmentReplaceTexture0WithVertexAlpha()
{
    C3D_TexEnv* env = C3D_GetTexEnv(0);
    C3D_TexEnvInit(env);
    C3D_TexEnvSrc(env, C3D_RGB, GPU_TEXTURE0);
    C3D_TexEnvSrc(env, C3D_Alpha, GPU_PRIMARY_COLOR);
    C3D_TexEnvFunc(env, C3D_RGB, GPU_REPLACE);
    C3D_TexEnvFunc(env, C3D_Alpha, GPU_REPLACE);

	gpu3dsClearTextureEnvFrom(1);
}


bool gpu3dsAllocVertexList(SVertexListInfo *info)
{
    SVertexList *list = &GPU3DS.vertices[info->id];

    if (list == NULL)
        return false;

    list->id = info->id;
    if (list->id == VBO_SCREEN)
        list->primitive = GPU_TRIANGLES;
    else if (list->id == VBO_SCREEN_STRIP)
        list->primitive = GPU_TRIANGLE_STRIP;
    else
        list->primitive = GPU_GEOMETRY_PRIM;
    
    AttrInfo_Init(&list->attrInfo);
    
    for (int i = 0; i < info->totalAttributes; i++) {
        AttrInfo_AddLoader(&list->attrInfo, i, info->attrFormat[i].format, info->attrFormat[i].count);
    }
    
    list->data_base = linearAlloc(info->sizeInBytes);
    list->data = list->data_base;
    list->vertexSize = info->vertexSize;
    list->sizeInBytes = info->sizeInBytes;
    list->count = 0;
    list->from = 0;
    list->flip = 1;

    return true;
}

void gpu3dsDeallocVertexList(SVertexList *list)
{
    if (list == nullptr)
        return;

    linearFree(list->data_base);
}

void gpu3dsPrepareListForNextFrame(SVertexList *list, bool swap)
{
    if (swap) {
        if (list->flip)
            list->data = (void *)((u32)(list->data_base) + list->sizeInBytes / 2);
        else
            list->data = list->data_base;
            
        list->flip = 1 - list->flip;
    }

    list->count = 0;
    list->from = 0;
}

void gpu3dsSetDefaultRenderState(SGPU_SHADER_PROGRAM shader, bool isSecondScreen) {
	GPU3DS.currentRenderState.shader = shader;
	GPU3DS.currentRenderState.depthTest = SGPU_STATE_DISABLED;
	GPU3DS.currentRenderState.stencilTest = STENCIL_TEST_DISABLED;
	GPU3DS.currentRenderState.alphaTest = ALPHA_TEST_DISABLED;
	GPU3DS.currentRenderState.alphaBlending = ALPHA_BLENDING_DISABLED;

	if (shader == SPROGRAM_TILES) {
		GPU3DS.currentRenderState.target = TARGET_SNES_MAIN;
		GPU3DS.currentRenderState.textureEnv = TEX_ENV_REPLACE_COLOR;
	} else {
		GPU3DS.currentRenderState.target = isSecondScreen ? TARGET_SCREEN_SECOND : TARGET_SCREEN_GAME;
		GPU3DS.currentRenderState.textureEnv = TEX_ENV_REPLACE_TEXTURE0;
	}
}

void gpu3dsSetFragmentOperations(SGPURenderState *state, u64 diff) {
    // stencil test
    //
    if (diff & PACKED_MASK_STENCIL) {
        switch (state->stencilTest)
        {
            case STENCIL_TEST_DISABLED:
                gpu3dsDisableStencilTest();
                break;
            case STENCIL_TEST_ENABLED_WINDOWING_DISABLED:
                gpu3dsEnableStencilTest(GPU_NEVER, 0, 0);
                break;
            default:
                GPU_TESTFUNC func = (GPU_TESTFUNC)((state->stencilTest >> 4) & 7);
                int ref = (state->stencilTest >> 16) & 0xFF;
                int inputMask = (state->stencilTest >> 24) & 0xFF;
                gpu3dsEnableStencilTest(func, ref, inputMask);
                break;
        }
    }

    // depth test
    //
    if (diff & PACKED_MASK_DEPTH_TEST) {
        if (state->depthTest)
            gpu3dsEnableDepthTest();
        else
            gpu3dsDisableDepthTest();
    }

    // alpha test
    //
    if (diff & PACKED_MASK_ALPHA_TEST) {
        switch (state->alphaTest)
        {
            case ALPHA_TEST_DISABLED:
                gpu3dsDisableAlphaTest();
                break;
            case ALPHA_TEST_NE_ZERO:
                gpu3dsEnableAlphaTestNotEqualsZero();
                break;
            case ALPHA_TEST_LT_1_0:
                gpu3dsEnableAlphaTestLessThanOne();
                break;
            default:
                gpu3dsEnableAlphaTestGreaterThanEqualsOne();
                break;
        }
    }

    // alpha blending
    //
    if (diff & PACKED_MASK_ALPHA_BLEND) {
        switch (state->alphaBlending)
        {
            case ALPHA_BLENDING_ENABLED:
                gpu3dsEnableAlphaBlending();
                break;
            case ALPHA_BLENDING_KEEP_DEST_ALPHA:
                gpu3dsDisableAlphaBlendingKeepDestAlpha();
                break;
            case ALPHA_BLENDING_ADD:
                gpu3dsEnableAdditiveBlending();
                break;
            case ALPHA_BLENDING_ADD_DIV2:
                gpu3dsEnableAdditiveDiv2Blending();
                break;
            case ALPHA_BLENDING_SUB:
                gpu3dsEnableSubtractiveBlending();
                break;
            case ALPHA_BLENDING_SUB_DIV2:
                gpu3dsEnableSubtractiveDiv2Blending();
                break;
            default:
                gpu3dsDisableAlphaBlending();
                break;
        }
    }
}

void gpu3dsSetShaderAndUniforms(SGPURenderState *state, u64 diff, bool targetUpdated, bool textureUpdated) {
    bool shaderUpdated = diff & PACKED_MASK_SHADER;

    if (shaderUpdated) {
        C3D_BindProgram(&GPU3DS.shaders[state->shader].shaderProgram);
        GPU3DS.currentRenderTargetDim = 0;
        GPU3DS.currentTextureDim = 0;
        GPU3DS.currentVboId = VBO_COUNT;
    }

    // set projection
    if (targetUpdated || shaderUpdated)
    {
        if (state->target == TARGET_SCREEN_GAME || state->target == TARGET_SCREEN_SECOND) {
            gfxScreen_t screen = state->target == TARGET_SCREEN_GAME ? settings3DS.GameScreen : settings3DS.SecondScreen;
            C3D_Mtx projection = (screen == GFX_TOP) ? GPU3DS.projectionTopScreen : GPU3DS.projectionBottomScreen;
            C3D_FVUnifMtx4x4(GPU_VERTEX_SHADER, GPU3DS.shaderULocs[ULOC_PROJECTION], &projection);
        } else {
            SGPUTexture *targetFromTex = &GPU3DS.textures[(SGPU_TEXTURE_ID)state->target];

            if (targetFromTex->tex.dim != GPU3DS.currentRenderTargetDim) {
                C3D_FVUnifMtx4x4(GPU_GEOMETRY_SHADER, GPU3DS.shaderULocs[ULOC_PROJECTION], &targetFromTex->projection);
                GPU3DS.currentRenderTargetDim = targetFromTex->tex.dim;
            }
        }
    }

    // set textureScale
    if (textureUpdated)
    {
        SGPUTexture *texture = &GPU3DS.textures[state->textureBind];
        GPU_SHADER_TYPE shaderType = state->shader != SPROGRAM_SCREEN ? GPU_GEOMETRY_SHADER : GPU_VERTEX_SHADER;

        if (GPU3DS.currentTextureDim != texture->tex.dim) {
            C3D_FVUnifSet(shaderType, GPU3DS.shaderULocs[ULOC_TEX_SCALE], texture->scale[3], texture->scale[2], texture->scale[1], texture->scale[0]);
            GPU3DS.currentTextureDim = texture->tex.dim;
        }
    }

    // Re-upload on shader switch: register 5 is also the screen shader's chromaScale.
    if (state->shader == SPROGRAM_TILES && (shaderUpdated || (diff & PACKED_MASK_TEX_OFFSET))) {
        // x: texcoord offset at 256px. y: position offset for the prefilter,
        // since a texcoord offset would sample past the tile at 512px.
        // z: texcoord offset to the second row in interlace.
        bool column = state->textureOffset == TEX_OFFSET_COLUMN;
        bool shiftPosition = column && GPU3DSExt.render2x.hiresPrefilter;
        C3D_FVUnifSet(GPU_VERTEX_SHADER, GPU3DS.shaderULocs[ULOC_TEX_OFFSET],
            column && !shiftPosition ? 1.0f : 0.0f, shiftPosition ? -1.0f : 0.0f,
            state->textureOffset == TEX_OFFSET_ROW ? 1.0f : 0.0f, 0.0f);
    }

    if (shaderUpdated && state->shader == SPROGRAM_MODE7) {
        float updateFrame[4] = {(float)GPU3DSExt.mode7FrameCount, 0.0f, 0.0f, 0.0f}; // wzyx
        C3D_FVUnifSet(GPU_VERTEX_SHADER, GPU3DS.shaderULocs[ULOC_UPDATE_FRAME], updateFrame[3], updateFrame[2], updateFrame[1], updateFrame[0]);
    }
}


void gpu3dsDraw(SVertexList *list, const void* indices, int count, int from) {
    t3dsStartTimer(TIMER_DRAW);
    gpu3dsApplyRenderState(&GPU3DS.currentRenderState);
    gpu3dsSetAttributeBuffers(list);

    if (indices != NULL) {
        C3D_DrawElements(list->primitive, count, C3D_UNSIGNED_SHORT, indices);
    } else if (from >= 0) {
        C3D_DrawArrays(list->primitive, from, count);
    } else {
        C3D_DrawArrays(list->primitive, list->from, list->count);

        list->from += list->count;
        list->count = 0;
    }

    if (count > 0)
        texturesUsedThisFrame |= 1u << GPU3DS.currentRenderState.textureBind;

    t3dsStopTimer(TIMER_DRAW);
}

bool gpu3dsFrameBegin(u8 flags, bool ingame, bool isSecondScreen)
{
    t3dsStartTimer(TIMER_GPU_WAIT);
    if (!C3D_FrameBegin(flags)) {
        t3dsStopTimer(TIMER_GPU_WAIT);
        frameBeginSucceeded = false;
        return false;
    }
    t3dsStopTimer(TIMER_GPU_WAIT);

    // Successful begin retires the previous submission: nothing is in flight.
    frameBeginSucceeded = true;
    texturesUsedBySubmittedFrame = 0;
    texturesUsedThisFrame = 0;

    // invalidate so next gpu3dsApplyRenderState re-applies the target
    GPU3DS.appliedRenderState.target = TARGET_UNSET;
    GPU3DS.currentVboId = VBO_COUNT;
    
	gpu3dsPrepareListForNextFrame(&GPU3DS.vertices[VBO_SCREEN]);
	gpu3dsSetDefaultRenderState(ingame ? SPROGRAM_TILES : SPROGRAM_SCREEN, isSecondScreen);

    return true;
}

void gpu3dsFrameEnd(u8 flags)
{
    t3dsStartTimer(TIMER_FLUSH);
    C3D_FrameEnd(flags);
    texturesUsedBySubmittedFrame = texturesUsedThisFrame;
    gpu3dsSubmittedFrameCount++;
    t3dsStopTimer(TIMER_FLUSH);
}

bool gpu3dsSetTopMode()
{
    bool fromWide = gfxIsWide();
    bool from3D = gfxIs3D();

    GPU3DS.topMode = gpu3dsGetTopMode();
    bool changed = false;

    bool toWide = (GPU3DS.topMode == TOP_MODE_WIDE);
    if (gfxIsWide() != toWide) {
        gfxSetWide(toWide);
        GPU3DS.screenTargets[SCREEN_TARGET_LEFT]->frameBuf.height = toWide ? SCREEN_TOP_WIDTH * 2 : SCREEN_TOP_WIDTH;
        changed = true;
    }

    if (!toWide) {
        bool to3D = (GPU3DS.topMode == TOP_MODE_3D);
        if (gfxIs3D() != to3D) {
            gfxSet3D(to3D);
            changed = true;
        }
    }

    // Clear the old frame so it can't flash under the new mode.
    // Only needed when leaving wide, or going 3D -> 2D
    if (changed && ((fromWide && !toWide) || (from3D && GPU3DS.topMode == TOP_MODE_2D))) {
        impl3dsClearTopFramebuffers();
    }

    return changed;
}

bool gpu3dsClearScreen(gfxScreen_t screen, bool isTopStereo) {
	SCREEN_TARGET targetId = screen == GFX_TOP ? SCREEN_TARGET_LEFT : SCREEN_TARGET_BOTTOM;

	if (!C3D_FrameDrawOn(GPU3DS.screenTargets[targetId])) {
		return false;
	}

	C3D_RenderTargetClear(GPU3DS.screenTargets[targetId], C3D_CLEAR_COLOR, 0, 0);

	if (isTopStereo && screen != GFX_BOTTOM) {
		C3D_RenderTargetClear(GPU3DS.screenTargets[SCREEN_TARGET_RIGHT], C3D_CLEAR_COLOR, 0, 0);
		C3D_FrameDrawOn(GPU3DS.screenTargets[SCREEN_TARGET_RIGHT]); // sets target->used flag
	}

    // invalidate so next gpu3dsApplyRenderState re-applies the target
    GPU3DS.appliedRenderState.target = TARGET_UNSET;

	return true;
}

bool gpu3dsInitialize()
{
    memset(&GPU3DS, 0, sizeof(GPU3DS)); // wipe everything to 0/NULL/false

	vramFree(vramAlloc(0)); // vramInit()
    GPU3DS.vramTotal = vramSpaceFree();
    GPU3DS.linearMemTotal = linearSpaceFree();
	log3dsWrite("linear memory total: %dkb vram total: %dkb,", GPU3DS.linearMemTotal / 1024, GPU3DS.vramTotal / 1024);


    // Increased buffer size to 1MB for screens with heavy effects (multiple wavy backgrounds and line-by-line windows).
    citro3dInitialized = C3D_Init(C3D_DEFAULT_CMDBUF_SIZE * 4);
    if (!citro3dInitialized)
        return false;
    C3D_CullFace(GPU_CULL_NONE);

    log3dsWrite("C3D_Init v");

    GPU_COLORBUF colorBufFmt = (GPU_COLORBUF)gpu3dsGetTransferFmt((GPU_TEXCOLOR)DISPLAY_TRANSFER_FMT);

    // no depth buffer needed for screen targets
    // Allocate the top-left target at the full 800px wide-mode height
    GPU3DS.screenTargets[SCREEN_TARGET_LEFT] = C3D_RenderTargetCreate(SCREEN_HEIGHT, SCREEN_TOP_WIDTH * 2, colorBufFmt, -1);
    // initial viewport height is 400 (non-wide)
    GPU3DS.screenTargets[SCREEN_TARGET_LEFT]->frameBuf.height = SCREEN_TOP_WIDTH;
    C3D_RenderTargetSetOutput(GPU3DS.screenTargets[SCREEN_TARGET_LEFT], GFX_TOP, GFX_LEFT, DISPLAY_TRANSFER_FLAGS);

    GPU3DS.screenTargets[SCREEN_TARGET_RIGHT] = C3D_RenderTargetCreate(SCREEN_HEIGHT, SCREEN_TOP_WIDTH, colorBufFmt, -1);
    // Save ~281KB of VRAM (240x400 RGB8):
    // 3D mode and wide mode never run together, so the right eye can reuse the second half
    // of LEFT's 800px buffer (which only wide mode uses) instead of getting its own.
    // Free RIGHT's buffer and clear ownsColor so it isn't freed twice on delete
    {
        C3D_RenderTarget *right = GPU3DS.screenTargets[SCREEN_TARGET_RIGHT];
        if (right->ownsColor && right->frameBuf.colorBuf) {
            vramFree(right->frameBuf.colorBuf);
        }
        right->ownsColor = false;
        u32 offset = C3D_CalcColorBufSize(SCREEN_HEIGHT, SCREEN_TOP_WIDTH, colorBufFmt);
        right->frameBuf.colorBuf = (u8 *)GPU3DS.screenTargets[SCREEN_TARGET_LEFT]->frameBuf.colorBuf + offset;
    }
    C3D_RenderTargetSetOutput(GPU3DS.screenTargets[SCREEN_TARGET_RIGHT], GFX_TOP, GFX_RIGHT, DISPLAY_TRANSFER_FLAGS);

    GPU3DS.screenTargets[SCREEN_TARGET_BOTTOM] = C3D_RenderTargetCreate(SCREEN_HEIGHT, SCREEN_BOTTOM_WIDTH, colorBufFmt, -1);
    C3D_RenderTargetSetOutput(GPU3DS.screenTargets[SCREEN_TARGET_BOTTOM], GFX_BOTTOM, GFX_LEFT, DISPLAY_TRANSFER_FLAGS);

    log3dsWrite("C3D_RenderTargetSetOutput v");
    
    // Initialize the projection matrix for the top / bottom
    // screens
    //
    Mtx_OrthoTilt(&GPU3DS.projectionTopScreen, 0.0f, 400.0f, 240.0f, 0.0f, 0.0f, 1.0f, true);
    Mtx_OrthoTilt(&GPU3DS.projectionBottomScreen, 0.0f, 320.0f, 240.0f, 0.0f, 0.0f, 1.0f, true);

    // Initialize all shaders to empty
    //
    for (int i = 0; i < SPROGRAM_COUNT; i++)
    {
        GPU3DS.shaders[i].dvlb = NULL;
    }

    return true;
}


void gpu3dsFinalize()
{
	log3dsWrite("Free up all shaders' DVLB");
    for (int i = 0; i < SPROGRAM_COUNT; i++)
    {
        if (GPU3DS.shaders[i].dvlb)
            DVLB_Free(GPU3DS.shaders[i].dvlb);
    }

	log3dsWrite("delete the render targets");
    
    for (int i = 0; i < SCREEN_TARGET_COUNT; i++)
    {
        if (GPU3DS.screenTargets[i])
            C3D_RenderTargetDelete(GPU3DS.screenTargets[i]);
    }

	log3dsWrite("C3D_Fini");
	C3D_Fini();
    citro3dInitialized = false;

	log3dsWrite("gfxExit");
	gfxExit();
}

void gpu3dsEnableAlphaTestNotEqualsZero()
{
    C3D_AlphaTest(true, GPU_NOTEQUAL, 0x00);
}

void gpu3dsEnableAlphaTestGreaterThanEqualsOne()
{
    C3D_AlphaTest(true, GPU_GEQUAL, 0xf0);
}

void gpu3dsEnableAlphaTestLessThanOne()
{
    C3D_AlphaTest(true, GPU_LESS, 0xf0);
}

void gpu3dsDisableAlphaTest()
{
    C3D_AlphaTest(false, GPU_NOTEQUAL, 0x00);
}

u32 gpu3dsGetNextPowerOf2(u32 v) {
    v--;
    v |= v >> 1;
    v |= v >> 2;
    v |= v >> 4;
    v |= v >> 8;
    v |= v >> 16;

    v++;

    const u32 min = 8;

    return (!v || v >= min ? v : min);
}

int gpu3dsGetPixelSize(GPU_TEXCOLOR pixelFormat)
{
    if (pixelFormat == GPU_RGBA8)
        return 4;
    if (pixelFormat == GPU_RGB8)
        return 3;
    if (pixelFormat == GPU_RGBA5551)
        return 2;
    if (pixelFormat == GPU_RGB565)
        return 2;
    if (pixelFormat == GPU_RGBA4)
        return 2;
    return 0;
}

// Return bits per pixel
size_t gpu3dsGetFmtSize(GPU_TEXCOLOR fmt)
{
	switch (fmt)
	{
		case GPU_RGBA8:
			return 32;
		case GPU_RGB8:
			return 24;
		case GPU_RGBA5551:
		case GPU_RGB565:
		case GPU_RGBA4:
		case GPU_LA8:
		case GPU_HILO8:
			return 16;
		case GPU_L8:
		case GPU_A8:
		case GPU_LA4:
		case GPU_ETC1A4:
			return 8;
		case GPU_L4:
		case GPU_A4:
		case GPU_ETC1:
			return 4;
		default:
			return 0;
	}
}

s8 gpu3dsGetTransferFmt(GPU_TEXCOLOR fmt)
{
    switch (fmt)
    {
        case GPU_RGBA8:
            return GX_TRANSFER_FMT_RGBA8;

        case GPU_RGB8:
            return GX_TRANSFER_FMT_RGB8;

        case GPU_RGBA5551:
            return GX_TRANSFER_FMT_RGB5A1;

        case GPU_RGB565:
            return GX_TRANSFER_FMT_RGB565;

        case GPU_RGBA4:
            return GX_TRANSFER_FMT_RGBA4;

        // unsupported Formats
        // ETC1, L8, A8, etc. cannot be used in hardware transfers
        default:
            return -1;
    }
}

u8 gpu3dsGetFrameBufferFmt(GPU_TEXCOLOR fmt, bool isDepthBuffer)
{
    size_t bitsPerPixel = gpu3dsGetFmtSize(fmt);

    if (isDepthBuffer)
    {
        GPU_DEPTHBUF depthFmt;

        switch (bitsPerPixel)
        {
            case 16:
                depthFmt = GPU_RB_DEPTH16;
                break;
            case 24:
                depthFmt = GPU_RB_DEPTH24;
                break;
            default:
                depthFmt = GPU_RB_DEPTH24_STENCIL8;
        }

        return (u8)depthFmt;
    }

    GPU_COLORBUF colorFmt;

    if (bitsPerPixel == 16)
    {
        switch (fmt)
        {
            case GPU_RGBA5551:
                colorFmt = GPU_RB_RGBA5551;
                break;
            case GPU_RGB565:
                colorFmt = GPU_RB_RGB565;
                break;
            default:
                colorFmt = GPU_RB_RGBA4;
        }
    } 
    else if (bitsPerPixel == 24)
        colorFmt = GPU_RB_RGB8;
    else 
        colorFmt = GPU_RB_RGBA8;
    
    return (u8)colorFmt;
}

bool gpu3dsAllocVramTextureAndTarget(SGPUTexture *texture, const SGPUTextureConfig *config)
{
    texture->id = config->id;
    u32 w_pow2 = gpu3dsGetNextPowerOf2(config->width);
    u32 h_pow2 = gpu3dsGetNextPowerOf2(config->height);

    if (!C3D_TexInitVRAM(&texture->tex, w_pow2, h_pow2, config->fmt)) {
        return false;
    }

    texture->tex.param = config->param;

    texture->scale[3] = 1.0f / config->width;  // x
    texture->scale[2] = 1.0f / config->height; // y
    texture->scale[1] = 0; // z
    texture->scale[0] = 0; // w

    // (citra only?) fixes broken mode7 texture on f-zero start screen 
    // (and probably other games)
    gpu3dsClearTexture(texture, 0);

    // 3DS does not allow rendering to a viewport whose width > 512.
    const u32 maxViewportWidth = 512;
    
    u32 vpWidth = w_pow2 > maxViewportWidth ? maxViewportWidth : w_pow2;
    u32 vpHeight = h_pow2 > maxViewportWidth ? maxViewportWidth : h_pow2;

	// bubble2k's orthographic implementation had some adjustments for 0xA and 0xB (see 3dsmatrix.cpp in older versions)
    // which seem required for the shader logic in shader_tiles and shader_mode7
	// We do this here as well to match the projection matrix
    float near = 0.0f;
    float far = 1.0f;
    Mtx_Ortho(&texture->projection, 0.0f, vpWidth, 0.0f, vpHeight, near, far, true);
    texture->projection.m[8] = near / (far - near);
    texture->projection.m[9] = 1 / (near - far);

    bool createTargetFromTex = w_pow2 <= maxViewportWidth && h_pow2 <= maxViewportWidth;

    if (createTargetFromTex) {       
        texture->target = C3D_RenderTargetCreateFromTex(&texture->tex, GPU_TEXFACE_2D, 0, -1);
    }
    else {
        // for our 1024x1024 texture we need to temporarily shrink dimensions to force 512 stride configuration
        // we could also create a custom render target via C3D_RenderTargetCreate but we rather save vram here
        u16 textureWidth = texture->tex.width;
        u16 textureHeight = texture->tex.height;

        texture->tex.width = vpWidth;
        texture->tex.height = vpHeight;

        texture->target = C3D_RenderTargetCreateFromTex(&texture->tex, GPU_TEXFACE_2D, 0, -1);

        texture->tex.width = textureWidth;
        texture->tex.height = textureHeight;
    }

    return texture->target != NULL;
}

bool gpu3dsAllocLinearTexture(SGPUTexture *texture, const SGPUTextureConfig *config)
{
    texture->id = config->id;
    u32 w_pow2 = gpu3dsGetNextPowerOf2(config->width);
    u32 h_pow2 = gpu3dsGetNextPowerOf2(config->height);

    if (!C3D_TexInit(&texture->tex, w_pow2, h_pow2, config->fmt)) {
        return false;
    }

    texture->tex.param = config->param;

    texture->scale[3] = 1.0f / config->width;  // x
    texture->scale[2] = 1.0f / config->height; // y
    texture->scale[1] = 0; // z
    texture->scale[0] = 0; // w

    memset(C3D_Tex2DGetImagePtr(&texture->tex, 0, NULL), 0, texture->tex.size);

    return true;
}

void gpu3dsClearTexture(SGPUTexture *texture, u32 color) {
    if (texture == nullptr)
        return;

    void *texImage = C3D_Tex2DGetImagePtr(&texture->tex, 0, NULL);

    C3D_SyncMemoryFill(
        (u32 *)texImage, color, (u32 *)((u8 *)texImage + texture->tex.size), 
        BIT(0) | (colorFmtSizes[texture->tex.fmt] << 8), NULL, 0, NULL, 0);
}

void gpu3dsDestroyTexture(SGPUTexture *texture)
{
    if (texture == NULL) {
        return;
    }

    if (texture->target != NULL) {
   	    C3D_RenderTargetDelete(texture->target);
    }
    
    if (texture->tex.data != NULL) {
        C3D_TexDelete(&texture->tex);
    }
}

bool gpu3dsInitializeShaderUniformLocations()
{

    // used by shader_screen (v), shader_tiles (g), shader_mode7 (g)
    GPU3DS.shaderULocs[ULOC_PROJECTION] = shaderInstanceGetUniformLocation(GPU3DS.shaders[SPROGRAM_SCREEN].shaderProgram.vertexShader, "projection");
    GPU3DS.shaderULocs[ULOC_TEX_SCALE] = shaderInstanceGetUniformLocation(GPU3DS.shaders[SPROGRAM_SCREEN].shaderProgram.vertexShader, "textureScale");
    
    // used by shader_tiles (v)
    GPU3DS.shaderULocs[ULOC_TEX_OFFSET] = shaderInstanceGetUniformLocation(GPU3DS.shaders[SPROGRAM_TILES].shaderProgram.vertexShader, "textureOffset");
    
    // used by shader_mode7 (v)
    GPU3DS.shaderULocs[ULOC_UPDATE_FRAME] = shaderInstanceGetUniformLocation(GPU3DS.shaders[SPROGRAM_MODE7].shaderProgram.vertexShader, "updateFrame");

    GPU3DS.shaderULocs[ULOC_CHROMA_SCALE] = shaderInstanceGetUniformLocation(GPU3DS.shaders[SPROGRAM_SCREEN].shaderProgram.vertexShader, "chromaScale");

	bool uLocsInvalid = false;

    for (int i = 0; i < ULOC_COUNT; i++) {
        if (GPU3DS.shaderULocs[i] == -1) {
            uLocsInvalid = true;
            break;
        }
    }
    
    return !uLocsInvalid;
}

void gpu3dsLoadShader(SGPU_SHADER_PROGRAM shaderIndex, u32 *shaderBinary,
    int size, int geometryShaderStride)
{
	GPU3DS.shaders[shaderIndex].dvlb = DVLB_ParseFile((u32 *)shaderBinary, size);

	shaderProgramInit(&GPU3DS.shaders[shaderIndex].shaderProgram);
	shaderProgramSetVsh(&GPU3DS.shaders[shaderIndex].shaderProgram,
        &GPU3DS.shaders[shaderIndex].dvlb->DVLE[0]);

	if (geometryShaderStride)
    {
		shaderProgramSetGsh(&GPU3DS.shaders[shaderIndex].shaderProgram,
			&GPU3DS.shaders[shaderIndex].dvlb->DVLE[1], geometryShaderStride);
    }
}

void gpu3dsEnableAlphaBlending()
{
    C3D_AlphaBlend(
        GPU_BLEND_ADD,
        GPU_BLEND_ADD,
        GPU_SRC_ALPHA, GPU_ONE_MINUS_SRC_ALPHA,
        GPU_ONE, GPU_ZERO
    );
}

void gpu3dsDisableAlphaBlending()
{
    C3D_AlphaBlend(
        GPU_BLEND_ADD,
        GPU_BLEND_ADD,
        GPU_ONE, GPU_ZERO,
        GPU_ONE, GPU_ZERO
    );
}

void gpu3dsDisableAlphaBlendingKeepDestAlpha()
{
    C3D_AlphaBlend(
        GPU_BLEND_ADD,
        GPU_BLEND_ADD,
        GPU_ONE, GPU_ZERO,
        GPU_ZERO, GPU_ONE
    );
}

// Keeps the dest alpha, so the same pixels can be blended more than once.
void gpu3dsEnableAdditiveBlending()
{
    C3D_AlphaBlend(
        GPU_BLEND_ADD,
        GPU_BLEND_ADD,
        GPU_DST_ALPHA, GPU_ONE,
        GPU_ZERO, GPU_ONE
    );
}

// Keeps the dest alpha, like additive blending.
void gpu3dsEnableSubtractiveBlending()
{
	C3D_AlphaBlend(
        GPU_BLEND_REVERSE_SUBTRACT,
        GPU_BLEND_ADD,
        GPU_DST_ALPHA, GPU_ONE,
        GPU_ZERO, GPU_ONE
    );
}

void gpu3dsEnableAdditiveDiv2Blending()
{
    C3D_BlendingColor(0xFF000000);
    C3D_AlphaBlend(
        GPU_BLEND_ADD,
        GPU_BLEND_ADD,
        GPU_DST_ALPHA, GPU_ONE_MINUS_DST_ALPHA,
        GPU_ONE, GPU_ZERO
    );
}

void gpu3dsEnableSubtractiveDiv2Blending()
{
    C3D_BlendingColor(0xFF000000);
    C3D_AlphaBlend(
        GPU_BLEND_REVERSE_SUBTRACT,
        GPU_BLEND_ADD,
        GPU_DST_ALPHA, GPU_ONE_MINUS_DST_ALPHA,
        GPU_ONE, GPU_ZERO
    );
}

void gpu3dsResetState()
{
    gpu3dsResetLayerSectionLimits(&GPU3DSExt.layerList);

    GPU3DS.currentRenderTargetDim = 0;
    GPU3DS.currentTextureDim = 0;
    GPU3DS.currentVboId = VBO_COUNT;

    // Set current to known defaults
    GPU3DS.currentRenderState.packed = 0;
    GPU3DS.currentRenderState.textureBind = TEX_UNSET;
    GPU3DS.currentRenderState.textureEnv = TEX_ENV_UNSET;
    GPU3DS.currentRenderState.alphaTest = ALPHA_TEST_UNSET;
    GPU3DS.currentRenderState.alphaBlending = ALPHA_BLENDING_UNSET;
    GPU3DS.currentRenderState.shader = SPROGRAM_UNSET;
    GPU3DS.currentRenderState.target = TARGET_UNSET;
    GPU3DS.currentRenderState.depthTest = SGPU_STATE_UNSET;
    GPU3DS.currentRenderState.textureOffset = TEX_OFFSET_UNSET;
    GPU3DS.currentRenderState.textureRepeat = SGPU_STATE_UNSET;
    
    // Set applied to same values so no spurious diffs occur before first frame
    GPU3DS.appliedRenderState = GPU3DS.currentRenderState;

	texEnvStagesInUse = TEX_ENV_STAGES;
	gpu3dsClearTextureEnvFrom(1);
}

void gpu3dsSetRenderTargetToFrameBuffer(SGPU_TARGET_ID targetId)
{
    gfxScreen_t screen = targetId == TARGET_SCREEN_GAME ? settings3DS.GameScreen : settings3DS.SecondScreen;
    SCREEN_TARGET screenTarget;

    if (screen == GFX_TOP)
        screenTarget = GPU3DS.activeSide == GFX_RIGHT ? SCREEN_TARGET_RIGHT : SCREEN_TARGET_LEFT;
    else
        screenTarget = SCREEN_TARGET_BOTTOM;

    C3D_FrameDrawOn(GPU3DS.screenTargets[screenTarget]);
}

void gpu3dsSetRenderTargetToTexture(SGPU_TARGET_ID target)
{
    SGPUTexture *texture = &GPU3DS.textures[target];

    C3D_FrameDrawOn(texture->target);
}

// Explicitly unbind units above 0 after use. The render state tracks only unit 0.
void gpu3dsBindTexture(SGPU_TEXTURE_ID textureId, int unit)
{
    if (textureId == TEX_UNSET) {
        C3D_TexBind(unit, NULL);
        return;
    }

    SGPUTexture *texture = &GPU3DS.textures[textureId];
    
    if (textureId == SNES_MAIN)
    {
        GPU_TEXTURE_FILTER_PARAM filter = gpu3dsScreenFilter();

	    C3D_TexSetFilter(&texture->tex, filter, filter);
    }
    else if  (textureId == SNES_MODE7_FULL)
    {
        // Stored per section: $211A can change mid-frame, and sections are drawn after the frame.
        GPU_TEXTURE_WRAP_PARAM wrap = GPU3DS.currentRenderState.textureRepeat == SGPU_STATE_ENABLED ? GPU_REPEAT : GPU_CLAMP_TO_BORDER;
        C3D_TexSetWrap(&texture->tex, wrap, wrap);

        GPU_TEXTURE_FILTER_PARAM m7filter = settings3DS.Mode7BilinearFilter ? GPU_LINEAR : GPU_NEAREST;

        C3D_TexSetFilter(&texture->tex, m7filter, m7filter);
    }

    C3D_TexBind(unit, &texture->tex);
}

const char* gpu3dsTextureIDToString(SGPU_TEXTURE_ID id) {
    switch (id) {
        case SNES_MAIN:                 return "main";
        case SNES_SUB:                  return "sub";
        case SNES_DEPTH:                return "depth";
        case SNES_MODE7_FULL:           return "m7 full";
        case SNES_MODE7_TILE_0:         return "m7 zero";
        case SNES_TILE_CACHE:           return "tile cache";
        case SNES_MODE7_TILE_CACHE:     return "m7 tile cache";
        case UI_OVERLAY:                return "overlay";
        case UI_BG_GAME:                return "bg game";
        case UI_BG_SECOND:              return "bg second";
        case UI_SPLASH:                 return "splash";
        case UI_PAUSE:                  return "pause";
        case UI_NOTIF_MSG:              return "notif msg";
        case UI_NOTIF_FPS:              return "notif fps";
        case UI_NOTIF_RICH:             return "notif rich";
        case UI_NOTIF_RICH_BADGE:       return "notif rich badge";
        case UI_RA_INDICATOR_TEXT:      return "ra indicator text";
        case UI_RA_PROGRESS_BADGE:      return "ra progress badge";
        case UI_RA_CHALLENGE_BADGE:     return "ra challenge badge";
        case UI_CRT_MASK:               return "crt mask";
        default:                        return "invalid";
    }
}

const char* gpu3dsTexColorToString(GPU_TEXCOLOR color) {
    switch (color) {
        case GPU_RGBA8:     return "GPU_RGBA8";
        case GPU_RGB8:      return "GPU_RGB8";
        case GPU_RGBA5551:  return "GPU_RGBA5551";
        case GPU_RGB565:    return "GPU_RGB565";
        case GPU_RGBA4:     return "GPU_RGBA4";
        case GPU_A8:        return "GPU_A8";
        case GPU_ETC1:      return "GPU_ETC1";
        case GPU_ETC1A4:    return "GPU_ETC1A4";
        default:            return "unknown";
    }
}

const char* gpu3dsVboIDToString(SGPU_VBO_ID id) {
    switch (id) {
        case VBO_SCENE_RECT:      return "vbo rect";
        case VBO_SCENE_TILE:      return "vbo tile";
        case VBO_SCENE_MODE7_LINE:return "vbo m7 line";
        case VBO_MODE7_TILE:      return "vbo m7 tile";
        case VBO_SCREEN:          return "vbo screen";
        case VBO_SCREEN_STRIP:    return "vbo screen strip";
        default:                  return "invalid";
    }
}
