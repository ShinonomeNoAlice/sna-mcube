#include "ThemeEngine.h"
#include <toml.hpp>
#include <filesystem>
#include <sstream>
#include <iomanip>
#include <ranges>
#include <utility>

namespace fs = std::filesystem;

static ColorDef HexToColorDef(const std::string& hex, short ansiFallback) {
    ColorDef c;
    c.ansiIndex = ansiFallback;
    std::string s = hex;
    if (!s.empty() && s[0] == '#') s = s.substr(1);
    if (s.length() == 6) {
        unsigned int r = 0, g = 0, b = 0;
        std::stringstream ss;
        ss << std::hex << s.substr(0, 2); ss >> r; ss.clear();
        ss << std::hex << s.substr(2, 2); ss >> g; ss.clear();
        ss << std::hex << s.substr(4, 2); ss >> b;
        c.r = static_cast<short>((r * 1000) / 255);
        c.g = static_cast<short>((g * 1000) / 255);
        c.b = static_cast<short>((b * 1000) / 255);
    }
    return c;
}

ThemeEngine& ThemeEngine::Instance() {
    static ThemeEngine sInstance;
    return sInstance;
}

ThemeEngine::ThemeEngine() {
    RegisterBuiltinThemes();
}

void ThemeEngine::RegisterBuiltinThemes() {
    using enum ColorRole;

    // Stop-gap single built-in theme: Catppuccin Mocha (Mantle background, Base popups, Red active frame)
    ThemeDefinition mocha;
    mocha.name = "Catppuccin Mocha";
    mocha.author = "Catppuccin";
    mocha.colors[ColorRole::Background] = HexToColorDef("#181825", COLOR_BLACK);      // Mantle
    mocha.colors[ColorRole::PopupBackground] = HexToColorDef("#1e1e2e", COLOR_BLACK); // Base
    mocha.colors[ColorRole::Border] = HexToColorDef("#585b70", COLOR_BLACK + 8);
    mocha.colors[ColorRole::BorderActive] = HexToColorDef("#f38ba8", COLOR_RED);      // Red
    mocha.colors[ColorRole::TextNormal] = HexToColorDef("#cdd6f4", COLOR_WHITE);
    mocha.colors[ColorRole::TextDim] = HexToColorDef("#6c7086", COLOR_BLACK + 8);
    mocha.colors[ColorRole::TextHighlight] = HexToColorDef("#f5e0dc", COLOR_WHITE);
    mocha.colors[ColorRole::SelectionBar] = HexToColorDef("#a6e3a1", COLOR_GREEN);
    mocha.colors[ColorRole::SelectionText] = HexToColorDef("#11111b", COLOR_BLACK);
    mocha.colors[ColorRole::StatusOk] = HexToColorDef("#a6e3a1", COLOR_GREEN);
    mocha.colors[ColorRole::StatusWarning] = HexToColorDef("#f9e2af", COLOR_YELLOW);
    mocha.colors[ColorRole::StatusBypass] = HexToColorDef("#6c7086", COLOR_BLACK + 8);
    mocha.colors[ColorRole::MeterNominal] = HexToColorDef("#a6e3a1", COLOR_GREEN);
    mocha.colors[ColorRole::MeterWarm] = HexToColorDef("#fab387", COLOR_YELLOW);
    mocha.colors[ColorRole::MeterClipISP] = HexToColorDef("#f38ba8", COLOR_RED);
    mocha.colors[ColorRole::MeterPeakHold] = HexToColorDef("#f5e0dc", COLOR_WHITE);
    mocha.colors[ColorRole::HotkeyKey] = HexToColorDef("#89dceb", COLOR_CYAN);
    mocha.colors[ColorRole::HotkeyDesc] = HexToColorDef("#a6adc8", COLOR_WHITE);
    availableThemes[mocha.name] = mocha;
}

static fs::path GetExecutableDir() {
    wchar_t buf[MAX_PATH];
    if (GetModuleFileNameW(nullptr, buf, MAX_PATH) > 0) {
        return fs::path(buf).parent_path();
    }
    return fs::current_path();
}

void ThemeEngine::ScanThemesDirectory() {
    auto exeDir = GetExecutableDir();
    std::vector<std::string> searchPaths = {
        "themes",
        "../themes",
        (exeDir / "themes").string(),
        (exeDir / ".." / "themes").string(),
        (exeDir / ".." / ".." / ".." / ".." / ".." / "themes").string(),
        (exeDir / ".." / ".." / ".." / ".." / ".." / ".." / "themes").string()
    };
    for (const auto& dirPath : searchPaths) {
        if (!fs::exists(dirPath)) continue;
        for (const auto& entry : fs::directory_iterator(dirPath)) {
            if (entry.is_regular_file() && entry.path().extension() == ".toml") {
                try {
                    auto data = toml::parse_file(entry.path().string());
                    std::string name = data["name"].value_or(entry.path().stem().string());
                    ThemeDefinition def;
                    def.name = name;
                    def.author = data["author"].value_or("Custom");

                    auto readColor = [&](const char* key, ColorRole role, short fallbackAnsi, const char* defaultHex) {
                        std::string hex = data[key].value_or(defaultHex);
                        def.colors[role] = HexToColorDef(hex, fallbackAnsi);
                    };

                    readColor("background", ColorRole::Background, COLOR_BLACK, "#000000");
                    readColor("border", ColorRole::Border, COLOR_WHITE, "#767676");
                    readColor("border_active", ColorRole::BorderActive, COLOR_CYAN, "#00ffff");
                    readColor("text_normal", ColorRole::TextNormal, COLOR_WHITE, "#cccccc");
                    readColor("text_dim", ColorRole::TextDim, COLOR_BLACK + 8, "#767676");
                    readColor("text_highlight", ColorRole::TextHighlight, COLOR_WHITE, "#ffffff");
                    readColor("selection_bar", ColorRole::SelectionBar, COLOR_GREEN, "#a6e3a1");
                    readColor("selection_text", ColorRole::SelectionText, COLOR_BLACK, "#000000");
                    readColor("status_ok", ColorRole::StatusOk, COLOR_GREEN, "#a6e3a1");
                    readColor("status_warning", ColorRole::StatusWarning, COLOR_YELLOW, "#f9e2af");
                    readColor("status_bypass", ColorRole::StatusBypass, COLOR_BLACK + 8, "#767676");
                    readColor("meter_nominal", ColorRole::MeterNominal, COLOR_GREEN, "#a6e3a1");
                    readColor("meter_warm", ColorRole::MeterWarm, COLOR_YELLOW, "#fab387");
                    readColor("meter_clip_isp", ColorRole::MeterClipISP, COLOR_RED, "#f38ba8");
                    readColor("meter_peak_hold", ColorRole::MeterPeakHold, COLOR_WHITE, "#ffffff");
                    readColor("hotkey_key", ColorRole::HotkeyKey, COLOR_CYAN, "#89dceb");
                    readColor("hotkey_desc", ColorRole::HotkeyDesc, COLOR_WHITE, "#a6adc8");

                    availableThemes[name] = def;
                } catch (...) {
                    // Ignore malformed theme files
                }
            }
        }
    }
}

void ThemeEngine::Initialize() {
    // Stop-gap: keep only built-in Catppuccin Mocha until flexible ThemeEngine lands
    if (stdscr != nullptr) {
        start_color();
        this->canChangeColors = (can_change_color() == TRUE);
        SetupCursesPalette();
    }
}

void ThemeEngine::SetupCursesPalette() {
    using enum ColorRole;
    auto it = availableThemes.find(currentThemeName);
    if (it == availableThemes.end()) {
        it = availableThemes.begin();
        if (it != availableThemes.end()) currentThemeName = it->first;
    }
    if (it == availableThemes.end()) return;

    const ThemeDefinition& theme = it->second;

    // Palette layout:
    // Color 16: Main Background color (Mantle)
    // Color 17: Popup/Modal Background color (Base)
    // Color 18+: Role foreground colors
    short bgId = COLOR_BLACK;
    auto bgIt = theme.colors.find(Background);
    if (bgIt != theme.colors.end() && this->canChangeColors) {
        bgId = 16;
        init_color(bgId, bgIt->second.r, bgIt->second.g, bgIt->second.b);
    }

    short popupBgId = bgId;
    auto popupBgIt = theme.colors.find(PopupBackground);
    if (popupBgIt != theme.colors.end() && this->canChangeColors) {
        popupBgId = 17;
        init_color(popupBgId, popupBgIt->second.r, popupBgIt->second.g, popupBgIt->second.b);
    }

    short colorOffset = 18;
    short pairIndex = 1;

    for (int r = 0; r < std::to_underlying(Count); ++r) {
        ColorRole role = static_cast<ColorRole>(r);
        auto colIt = theme.colors.find(role);
        if (colIt == theme.colors.end()) continue;

        short fgId = colIt->second.ansiIndex;
        if (this->canChangeColors) {
            fgId = colorOffset++;
            init_color(fgId, colIt->second.r, colIt->second.g, colIt->second.b);
        }

        short mainPair = pairIndex++;
        short modalPair = pairIndex++;
        if (role == SelectionBar) {
            // For SelectionBar, invert: text is foreground, bar color is background
            auto selTextIt = theme.colors.find(SelectionText);
            short selTextId = (selTextIt != theme.colors.end()) ? selTextIt->second.ansiIndex : COLOR_BLACK;
            if (this->canChangeColors && selTextIt != theme.colors.end()) {
                selTextId = colorOffset++;
                init_color(selTextId, selTextIt->second.r, selTextIt->second.g, selTextIt->second.b);
            }
            init_pair(mainPair, selTextId, fgId /* selection bar color as background */);
            init_pair(modalPair, selTextId, fgId);
        } else {
            // Explicit non-negative background ID ensures PDCurses Wingui never accesses rgbs[-1]
            init_pair(mainPair, fgId, bgId);
            init_pair(modalPair, fgId, popupBgId);
        }
        pairMap[r] = mainPair;
        popupPairMap[r] = modalPair;
    }

    // Set stdscr default background to TextNormal pair so entire window has theme background
    short defaultPair = pairMap[std::to_underlying(TextNormal)];
    if (defaultPair > 0) {
        bkgd(COLOR_PAIR(defaultPair) | ' ');
        wbkgd(stdscr, COLOR_PAIR(defaultPair) | ' ');
    }
}

bool ThemeEngine::LoadTheme(const std::string& nameOrPath) {
    if (availableThemes.find(nameOrPath) != availableThemes.end()) {
        SetTheme(nameOrPath);
        return true;
    }
    return false;
}

void ThemeEngine::SetTheme(const std::string& themeName) {
    if (availableThemes.find(themeName) != availableThemes.end()) {
        currentThemeName = themeName;
        SetupCursesPalette();
    }
}

std::vector<std::string> ThemeEngine::GetAvailableThemes() const {
    return availableThemes | std::views::keys | std::ranges::to<std::vector>();
}

chtype ThemeEngine::GetAttr(ColorRole role) const {
    using enum ColorRole;
    int idx = std::to_underlying(role);
    if (idx >= 0 && idx < std::to_underlying(Count)) {
        short pair = modalContext ? popupPairMap[idx] : pairMap[idx];
        return COLOR_PAIR(pair);
    }
    return A_NORMAL;
}

void ThemeEngine::ApplyAttr(WINDOW* win, ColorRole role) {
    wattron(win, GetAttr(role));
}

void ThemeEngine::RemoveAttr(WINDOW* win, ColorRole role) {
    wattroff(win, GetAttr(role));
}
