// User settings (smr_settings.toml next to ShootManyRobots.exe). The file is rewritten with
// comments whenever settings are saved (first run, settings menu); unknown or invalid
// values fall back to the defaults below.
#pragma once

#include <cstdint>
#include <string>

#include "input/input.h"

namespace smr
{
    struct Settings
    {
        // [display]
        bool fullscreen = true;
        std::string fullscreenMode = "exclusive"; // exclusive | borderless
        bool vsync = true;
        uint32_t frameRate = 60;               // 30 (original) or 60
        uint32_t windowWidth = 1280;
        uint32_t windowHeight = 720;
        uint32_t renderScale = 0;              // 0 = auto (fit the monitor), 1..3 = 720p..2160p
        std::string antialiasing = "fxaa";     // none | fxaa | fxaa_extreme | smaa
        std::string scaling = "fsr";           // bilinear | cas | fsr
        float sharpness = 0.2f;                // FSR: sharpness reduction (0 = sharpest); CAS: extra sharpness
        int32_t anisotropicFiltering = 16;     // 0 = game default, 1/2/4/8/16
        bool letterbox = true;                 // keep 16:9 with bars on other aspect ratios
        bool showFps = false;

        // [input], [keyboard], [controller]
        input::InputSettings input;
    };

    extern Settings g_settings;

    // Loads the settings file (creating it with defaults if missing). Problems are logged.
    // SMR_SETTINGS overrides the path (used by test runs).
    void LoadSettings(const std::string& defaultPath);
    // Writes g_settings back to the file loaded by LoadSettings.
    void SaveSettings();

    // The resolution scale actually used (resolves 0 = auto against the primary monitor).
    uint32_t EffectiveRenderScale();
}
