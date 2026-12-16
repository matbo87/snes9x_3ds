#ifndef _3DSSETTINGS_H_
#define _3DSSETTINGS_H_

#include <stdio.h>
#include <array>
#include <limits.h>
#include <3ds.h>

#ifndef VERSION_MAJOR
#define VERSION_MAJOR 0
#endif

#ifndef VERSION_MINOR
#define VERSION_MINOR 0
#endif

#ifndef VERSION_MICRO
#define VERSION_MICRO 0
#endif

#define SCREEN_TOP_WIDTH        400
#define SCREEN_BOTTOM_WIDTH     320
#define SCREEN_HEIGHT           240

#define SAVESLOTS_MAX   5

#define HOTKEY_OPEN_MENU            0
#define HOTKEY_FAST_FORWARD_TOGGLE  1
#define HOTKEY_SWAP_CONTROLLERS     2
#define HOTKEY_SCREENSHOT           3
#define HOTKEY_QUICK_SAVE           4
#define HOTKEY_QUICK_LOAD           5
#define HOTKEY_SAVE_SLOT_NEXT       6
#define HOTKEY_SAVE_SLOT_PREV       7
#define HOTKEY_FAST_FORWARD_HOLD    8
#define HOTKEY_ENABLE               9
#define HOTKEY_FRAME_ADVANCE_TOGGLE 10
#define HOTKEYS_COUNT               11

#define OPACITY_STEPS               17
#define SCANLINE_INTENSITY_MAX      8   // 33% minimum multiplier on gap rows
#define SATURATION_MAX              8   // c + 0.8 * (c - luma)
#define CRT_VIGNETTE_MAX            8   // 80% darker at the corners

#define MENU_ENTRY_CONTEXT_MENU     -2
#define MENU_CONTINUE_GAME          -3
#define MENU_ENTRY_ITEM_INFO        -4
#define MENU_ENTRY_OPEN_FOLDER      -5
#define MENU_ENTER_SUBPAGE          -100

namespace Setting {
    enum class CrtCurvature { Off, Mild, Standard, Strong };
    enum class CrtCurvatureQuality { Fast, High };

    enum class ScreenFilter {
        Sharp,      // GPU_NEAREST
        Smooth,     // GPU_LINEAR; sharp bilinear with Enhanced Resolution
    };

    enum class ScreenStretch {
        None,                  // 1:1 Native (256x224, 256x240)
        Aspect_4_3,            // Stretch width only to 298
        CrtAspect,             // Stretch width only to 292 (8:7 PAR)
        Fit_4_3,               // 4:3 Fit: Stretch to 320 x 240
        Fit_8_7,               // 8:7 Fit: Stretched when 224 lines, No Stretch when 240 lines (e.g. Super Mario Kart PAL)
        Full = 6,              // Fullscreen: Stretch to GameScreenWidth x 240
    };

    enum class ThumbnailMode {
        // Values are stored in the config; append only.
        None,
        CoverPAL,
        Title,
        Gameplay,
        CoverUS,
        CoverJapan,
        Count
    };

    enum class AssetMode {
        None,
        Default,       // Built-in
        Adaptive,      // Custom, else Default
        CustomOnly,    // Custom or nothing
    };

    enum class Theme {
        DarkMode,
        RetroArch,
        Original,
    };

    enum class Font {
        Tempesta,
        Ronda,
    };

    enum class Framerate {
        UseRomRegion,
        ForceFps60,
    };

    enum class Intensity3D {
        Standard,
        Medium,
        High,
    };

    enum class EnhancedResolution {
        Off,         // native 256px render
        Standard,    // 512px internal render (keeps 3D)
        Wide,        // 512px internal render + wide 800px screen (disables 3D)
    };
}

template <int Count>
struct ButtonMapping {
    std::array<u32, Count> MappingBitmasks;

    bool operator==(const ButtonMapping& other) const {
        return this->MappingBitmasks == other.MappingBitmasks;
    }

    bool IsHeld(u32 held3dsButtons) const {
        for (u32 mapping : MappingBitmasks) {
            if (mapping != 0 && (mapping & held3dsButtons) == mapping) {
                return true;
            }
        }

        return false;
    }

    void SetSingleMapping(u32 mapping) {
        SetDoubleMapping(mapping, 0);
    }

    void SetDoubleMapping(u32 mapping0, u32 mapping1) {
        if (Count > 0) {
            MappingBitmasks[0] = mapping0;
        }
        if (Count > 1) {
            MappingBitmasks[1] = mapping1;
        }
        if (Count > 2) {
            for (size_t i = 2; i < MappingBitmasks.size(); ++i) {
                MappingBitmasks[i] = 0;
            }
        }
    }
};

typedef struct {

    // --- GENERAL ---
    Setting::Theme Theme;
    Setting::Font Font;
    Setting::ThumbnailMode GameThumbnailType;
    gfxScreen_t GameScreen;
    bool Disable3DSlider;
    Setting::Intensity3D Intensity3D;
    bool LogFileEnabled;    // Write logs to sdmc:/3ds/snes9x_3ds/debug_<APP_VERSION>_session.log
    int CurrentSaveSlot;    // remember last used save slot (1 - 5)

    // --- FILE MENU ---
    char defaultDir[PATH_MAX];
    char lastSelectedDir[PATH_MAX];
    char lastSelectedFilename[NAME_MAX + 1];

    // --- RETROACHIEVEMENTS ---
    char RAUsername[32];
    char RAToken[64];

    // --- ONLINE UPDATER ---
    bool UpdaterAutoCheck;      // check for an emulator update at start
    char UpdaterSkippedTag[32]; // declined at start; not offered there again

    // --- OSD & VIDEO ---
    Setting::AssetMode  GameOverlay;
    bool                GameOverlayAutoFit;
    int                 ScanlineIntensity;      // 0 disables scanlines.
    Setting::AssetMode  GameScreenBg;
    int                 GameScreenBgOpacity;    // OPACITY_STEPS = maximum opacity
    Setting::AssetMode  SecondScreenBg;
    int                 SecondScreenBgOpacity;

    bool                ShowFPS;

    Setting::ScreenStretch ScreenStretch;
    Setting::ScreenFilter ScreenFilter;         // Unscaled output always uses nearest sampling.
    Setting::CrtCurvature CrtCurvature;
    Setting::CrtCurvatureQuality CrtCurvatureQuality;
    int                 Saturation;
    int                 CrtVignette;            // Curved picture only.
    bool                CrtBleed;               // composite colour bleed
    bool                CropEnabled;            // master toggle for the per-game crop/overscan settings
    int                 CropTop;                // top crop value in scanlines
    int                 CropBottom;             // bottom crop value in scanlines
    bool                Overscan;               // zoom (cropped) ingame screen to fit height

    // --- GAME-SPECIFIC ---
    int                 CpuSpeed;               // New 3DS: 0 = full, 1 = reduced (no speedup, no L2)

    int                 MaxFrameSkips;          // 0 - disable,
                                                // 1 - enable (max 1 consecutive skipped frame)
                                                // 2 - enable (max 2 consecutive skipped frames)
                                                // 3 - enable (max 3 consecutive skipped frames)
                                                // 4 - enable (max 4 consecutive skipped frames)


    Setting::Framerate  Framerate;              // 0 - Default based on Game region
                                                // 1 - Force 60 FPS

    int                 PaletteFix;             // Palette In-Frame Changes
                                                //   1 - Enabled - Default.
                                                //   2 - Disabled - Style 1.
                                                //   3 - Disabled - Style 2.

    u8                  PaletteDeferBgMask;     // Advanced: skip re-rendering these BG layers on mid-frame
                                                // palette changes (bit i = LAYER_BGi). 0 - render all.

    bool                Mode7BilinearFilter;    // Bilinear filter for the Mode 7 background
                                                // texture. Default false; opt-in because it
                                                // changes the characteristic Mode 7 look.

    Setting::EnhancedResolution EnhancedResolution;  // Off / Standard (512px render) / 2x Screen (512px + wide)

    bool                RAEnabled;              // Enable RetroAchievements
    bool                RAChallengeIndicators;  // Game-screen badges for primed challenges
    bool                RAProgressIndicator;    // Game-screen badge + value for measured progress
    bool                RAEncoreMode;           // Re-attempt unlocked achievements

    int                 Volume;                 // 0: 100%, 1: 125%, 2: 150%, 3: 175%, 4: 200%
    int                 GlobalVolume;
    int                 Msu1Volume;             // 0: 25% ... 3: 100% ... 7: 200%
    int                 GlobalMsu1Volume;

    int                 AudioBuffer;            // wavebuf depth: 0=Low(4), 1=Normal(8), 2=High(16)

    bool                AutoSavestate;          // Automatically save the the current state when the emulator is closed or the game is changed
    bool                SaveStateScreenshots;   // Store a thumbnail in each slot savestate
    bool                ScreenshotFullScreen;   // Capture the whole game screen instead of the SNES image
    bool                OverwriteSavestatesWithoutAsking;   // Opt-in: skip confirmation dialog
    bool                OverwriteAssetsWithoutAsking;       // Opt-in: skip confirmation dialog
    
    // --- CONTROLS ---
    std::array<::ButtonMapping<1>, HOTKEYS_COUNT> ButtonHotkeys;
    std::array<::ButtonMapping<1>, HOTKEYS_COUNT> GlobalButtonHotkeys;

    bool      BindCirclePad;                    // Use Circle Pad as D-Pad for gaming
    bool      GlobalBindCirclePad;

    std::array<std::array<int, 4>, 10> ButtonMapping;
    std::array<std::array<int, 4>, 10> GlobalButtonMapping;

    std::array<int, 8>   Turbo;                 // Turbo buttons: 0 - No turbo, 1 - Release/Press every alt frame.
                                                // Indexes: 0 - A, 1 - B, 2 - X, 3 - Y, 4 - L, 5 - R
    std::array<int, 8>   GlobalTurbo;

    bool      UseGlobalEmuControlKeys;          // Use global emulator control keys for all games
    bool      UseGlobalBindCirclePad;           // Use Circle Pad as D-Pad
    bool      UseGlobalButtonMappings;          // Use global button mappings for all games
    bool      UseGlobalTurbo;
    bool      UseGlobalVolume;

    // --- RUNTIME / CALCULATED ---
    // Not saved to config
    const char           *RootDir;

    gfxScreen_t         SecondScreen;
    int                 GameScreenWidth;
    int                 SecondScreenWidth;

    int                 StretchWidth;
    int                 StretchHeight;
    long                TicksPerFrame;

    bool                LayerEnabled[8];       // Debug: per-layer enable toggle, index = LAYER_ID
                                               // (BG0-3, OBJ, Backdrop, Color Math, Brightness).
                                               // All true by default.
    bool                LayerSkipVertexBuild;  // Debug: disabled layers also skip vertex building

} S9xSettings3DS;

extern S9xSettings3DS settings3DS;

void settings3dsResetGlobalDefaults();
u32 settings3dsGetDefaultButtonMapping(int button3ds);
void settings3dsResetGameDefaults();
void settings3dsUpdate(bool includeGameSettings);
bool settingsSave(bool includeGameSettings);
void settings3dsApplyScreenLayout();
void settings3dsApplyScreenStretch();
bool settings3dsIsImageScaled();

const char *settings3dsGetAppVersion(const char *prefix);

#endif
