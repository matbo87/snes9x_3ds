
#include <cstring>

#include "snes9x.h"
#include "memmap.h"
#include "3dssettings.h"
#include "3dssound.h"
#include "3dsmsu.h"
#include "3dslcd.h"
#include "3dsui.h"
#include "3dsutils.h"

S9xSettings3DS settings3DS;

u32 settings3dsGetDefaultButtonMapping(int button3ds)
{
    static const u32 defaultButtonMapping[10] = {
      SNES_A_MASK, SNES_B_MASK, SNES_X_MASK, SNES_Y_MASK, SNES_TL_MASK, SNES_TR_MASK, 0, 0, SNES_SELECT_MASK, SNES_START_MASK
    };
    return defaultButtonMapping[button3ds];
}

void settings3dsResetGlobalDefaults() {
    settings3DS.RootDir = "sdmc:/3ds/snes9x_3ds";
    
    memset(settings3DS.defaultDir, 0, sizeof(settings3DS.defaultDir));
    memset(settings3DS.lastSelectedDir, 0, sizeof(settings3DS.lastSelectedDir));
    memset(settings3DS.lastSelectedFilename, 0, sizeof(settings3DS.lastSelectedFilename));
    
    settings3DS.Theme = Setting::Theme::DarkMode;
    settings3DS.Font  = Setting::Font::Tempesta;
    settings3DS.GameThumbnailType = Setting::ThumbnailMode::None;
    settings3DS.SaveStateScreenshots = true;
    settings3DS.ScreenshotFullScreen = false;
    settings3DS.OverwriteSavestatesWithoutAsking = false;
    settings3DS.OverwriteAssetsWithoutAsking = false;
    settings3DS.UpdaterAutoCheck = false;
    memset(settings3DS.UpdaterSkippedTag, 0, sizeof(settings3DS.UpdaterSkippedTag));
    settings3DS.GameScreen = GFX_TOP;
    
    settings3DS.Disable3DSlider = false;
    settings3DS.Intensity3D = Setting::Intensity3D::Standard;
    settings3DS.LogFileEnabled = false;

    settings3DS.ScreenStretch = Setting::ScreenStretch::Aspect_4_3;
    settings3DS.ScreenFilter = Setting::ScreenFilter::Smooth;
    settings3DS.CrtCurvature = Setting::CrtCurvature::Off;
    settings3DS.CrtCurvatureQuality = Setting::CrtCurvatureQuality::Fast;
    settings3DS.Saturation = 0;
    settings3DS.CrtVignette = 0;
    settings3DS.CrtBleed = false;
    settings3dsApplyScreenStretch();
    
    settings3DS.TicksPerFrame = TICKS_PER_FRAME_SNES_NTSC;
    settings3DS.GlobalVolume = 2;
    settings3DS.GlobalMsu1Volume = 5;   // 150%, as GlobalVolume

    settings3DS.GameOverlay = Setting::AssetMode::None;
    settings3DS.GameOverlayAutoFit = false;
    settings3DS.ScanlineIntensity = 0;
    settings3DS.GameScreenBg = Setting::AssetMode::Adaptive;
    settings3DS.GameScreenBgOpacity = OPACITY_STEPS / 2;
    settings3DS.SecondScreenBg = Setting::AssetMode::Adaptive;
    settings3DS.SecondScreenBgOpacity = OPACITY_STEPS / 2;

    settings3DS.ShowFPS = false;

    settings3DS.UseGlobalEmuControlKeys = true;
    settings3DS.UseGlobalBindCirclePad = true;
    settings3DS.UseGlobalButtonMappings = true;
    settings3DS.UseGlobalTurbo = false;
    settings3DS.UseGlobalVolume = false;

    for (int i = 0; i < 10; i++)
      settings3DS.GlobalButtonMapping[i][0] = settings3dsGetDefaultButtonMapping(i);

    settings3DS.GlobalBindCirclePad = true;

    for (int i = 0; i < HOTKEYS_COUNT; ++i)
      settings3DS.ButtonHotkeys[i].SetSingleMapping(0);

    for (int i = 0; i < 8; i++)
      settings3DS.GlobalTurbo[i] = 0;
}

void settings3dsResetGameDefaults() {
    settings3DS.CpuSpeed = 0;
    settings3DS.Framerate = Setting::Framerate::UseRomRegion;
    settings3DS.PaletteFix = 0;
    settings3DS.PaletteDeferBgMask = 0;
    settings3DS.Mode7BilinearFilter = false;

    memset(settings3DS.LayerEnabled, true, sizeof(settings3DS.LayerEnabled));
    settings3DS.LayerSkipVertexBuild = false;

    settings3DS.EnhancedResolution = device3DS.isNew3DS
        ? Setting::EnhancedResolution::Standard
        : Setting::EnhancedResolution::Off;
    settings3DS.RAEnabled = true;
    settings3DS.RAChallengeIndicators = true;
    settings3DS.RAProgressIndicator = true;
    settings3DS.RAEncoreMode = false;
    settings3DS.CropEnabled = false;
    settings3DS.CropTop = 0;
    settings3DS.CropBottom = 0;
    settings3DS.Overscan = false;
    settings3DS.Volume = settings3DS.GlobalVolume;
    settings3DS.Msu1Volume = settings3DS.GlobalMsu1Volume;
    settings3DS.MaxFrameSkips = 1;
    settings3DS.CurrentSaveSlot = 1;
    settings3DS.AutoSavestate = false;
    settings3DS.AudioBuffer = 1;

    // reset controls to global defaults (settings.cfg)
    //
    settings3DS.BindCirclePad = settings3DS.GlobalBindCirclePad;

    for (int i = 0; i < 10; i++) {
        for (int j = 0; j < 4; j++) {
            settings3DS.ButtonMapping[i][j] = settings3DS.GlobalButtonMapping[i][j];
        }
    }
    
    for (int i = 0; i < 8; i++) {
        settings3DS.Turbo[i] = settings3DS.GlobalTurbo[i];
    }

    for (int i = 0; i < HOTKEYS_COUNT; ++i) {
        settings3DS.ButtonHotkeys[i] = settings3DS.GlobalButtonHotkeys[i];
    }
}

void settings3dsApplyScreenStretch() {
    settings3DS.StretchWidth = 256;
    settings3DS.StretchHeight = -1;

    switch (settings3DS.ScreenStretch)
    {
        case Setting::ScreenStretch::None:
            break;

        case Setting::ScreenStretch::Aspect_4_3:
            settings3DS.StretchWidth = 298;
            break;

        case Setting::ScreenStretch::CrtAspect:
            settings3DS.StretchWidth = 292;
            break;

        case Setting::ScreenStretch::Fit_4_3:
            settings3DS.StretchWidth = 320;
            settings3DS.StretchHeight = SCREEN_HEIGHT;
            break;

        case Setting::ScreenStretch::Full:
            settings3DS.StretchWidth = settings3DS.GameScreen == GFX_TOP ? SCREEN_TOP_WIDTH : SCREEN_BOTTOM_WIDTH;
            settings3DS.StretchHeight = SCREEN_HEIGHT;
            break;

        case Setting::ScreenStretch::Fit_8_7:
            settings3DS.StretchWidth = 274;
            settings3DS.StretchHeight = SCREEN_HEIGHT;
            break;
    }
}


bool settings3dsIsImageScaled() {
    return settings3DS.ScreenStretch != Setting::ScreenStretch::None || settings3DS.Overscan ||
        settings3DS.CrtCurvature != Setting::CrtCurvature::Off;
}

// Per-game default for the In-Frame Palette Changes.
// 1 = Enabled, 2 = Disabled (start palette), 3 = Disabled (end palette)
static int settings3dsGetGameDefaultPaletteFix()
{
    const char *name = Memory.ROMName;

    if (device3DS.isNew3DS) 
        return 1;

    if (strcmp(name, "Bahamut Lagoon") == 0 ||
        strcmp(name, "Bahamut Lagoon Eng v3") == 0 ||
        strcmp(name, "GUN HAZARD") == 0)
        return 2;   // dialog / flashing sky palette colours

    if (strncmp(name, "JUDGE DREDD THE MOVIE", 11) == 0 ||
        strcmp(name, "Secret of MANA") == 0 ||
        strcmp(name, "SeikenDensetsu 2") == 0 ||
        strcmp(name, "WILD GUNS") == 0 ||
        strcmp(name, "BATMAN FOREVER") == 0 ||
        strcmp(name, "KIRBY SUPER DELUXE") == 0)
        return 1;

    return 3;
}

void settings3dsUpdate(bool includeGameSettings)
{
    settings3dsApplyScreenStretch();

    if (includeGameSettings)
    {
        if (device3DS.isNew3DS)
            osSetSpeedupEnable(settings3DS.CpuSpeed == 0);

        // Update frame rate
        //
        if (Settings.PAL) {
            settings3DS.TicksPerFrame = settings3DS.Framerate == Setting::Framerate::ForceFps60 ? TICKS_PER_FRAME_SNES_NTSC : TICKS_PER_FRAME_SNES_PAL;
        } else {
            settings3DS.TicksPerFrame = TICKS_PER_FRAME_SNES_NTSC;
        }
        
        snd3dsApplyOutputVolume();
        msu3dsApplyOutputVolume();

        if (settings3DS.PaletteFix == 0)
            settings3DS.PaletteFix = settings3dsGetGameDefaultPaletteFix();

        if (settings3DS.PaletteFix == 1)
            SNESGameFixes.PaletteCommitLine = -2;
        else if (settings3DS.PaletteFix == 2)
            SNESGameFixes.PaletteCommitLine = 1;
        else // 3
            SNESGameFixes.PaletteCommitLine = -1;

        if (settings3DS.UseGlobalButtonMappings) {
            for (int i = 0; i < 10; i++)
                for (int j = 0; j < 4; j++)
                    settings3DS.ButtonMapping[i][j] = settings3DS.GlobalButtonMapping[i][j];
            
            settings3DS.BindCirclePad = settings3DS.GlobalBindCirclePad;
        }

        if (settings3DS.UseGlobalTurbo) {
            for (int i = 0; i < 8; i++) 
                settings3DS.Turbo[i] = settings3DS.GlobalTurbo[i];
        }

        if (settings3DS.UseGlobalEmuControlKeys) {
             for (int i = 0; i < HOTKEYS_COUNT; ++i) 
                settings3DS.ButtonHotkeys[i] = settings3DS.GlobalButtonHotkeys[i];
        }
    }
}

const char *settings3dsGetAppVersion(const char *prefix) {
    static char version[64];

    if (VERSION_MICRO > 0) {
        snprintf(version, sizeof(version), "%s%d.%d.%d", prefix, VERSION_MAJOR, VERSION_MINOR, VERSION_MICRO);
    } else {
        snprintf(version, sizeof(version), "%s%d.%d", prefix, VERSION_MAJOR, VERSION_MINOR);
    }

    return version;
}
