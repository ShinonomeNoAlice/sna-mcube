#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#ifdef MOUSE_MOVED
#undef MOUSE_MOVED
#endif
#include <curses.h>

#include <string>
#include <vector>
#include <flat_map>

enum class ColorRole : int {
    Background = 0,
    Border = 1,
    BorderActive = 2,
    TextNormal = 3,
    TextDim = 4,
    TextHighlight = 5,
    SelectionBar = 6,
    SelectionText = 7,
    StatusOk = 8,
    StatusWarning = 9,
    StatusBypass = 10,
    MeterNominal = 11,
    MeterWarm = 12,
    MeterClipISP = 13,
    MeterPeakHold = 14,
    HotkeyKey = 15,
    HotkeyDesc = 16,
    PopupBackground = 17,
    Count = 18
};

struct ColorDef {
    short r = 0; // 0..1000
    short g = 0;
    short b = 0;
    short ansiIndex = 0; // 0..15 fallback
};

struct ThemeDefinition {
    std::string name;
    std::string author;
    std::flat_map<ColorRole, ColorDef> colors;
};

class ThemeEngine {
public:
    static ThemeEngine& Instance();

    void Initialize();
    bool LoadTheme(const std::string& nameOrPath);
    void SetTheme(const std::string& themeName);
    std::string GetCurrentThemeName() const { return currentThemeName; }
    std::vector<std::string> GetAvailableThemes() const;

    chtype GetAttr(ColorRole role) const;
    void ApplyAttr(WINDOW* win, ColorRole role);
    void RemoveAttr(WINDOW* win, ColorRole role);
    void SetModalContext(bool active) { modalContext = active; }

private:
    ThemeEngine();
    ~ThemeEngine() = default;

    void RegisterBuiltinThemes();
    void ScanThemesDirectory();
    void SetupCursesPalette();

    std::string currentThemeName = "Catppuccin Mocha";
    std::flat_map<std::string, ThemeDefinition> availableThemes;
    short pairMap[static_cast<int>(ColorRole::Count)] = {0};
    short popupPairMap[static_cast<int>(ColorRole::Count)] = {0};
    bool modalContext = false;
    bool canChangeColors = false;
};
