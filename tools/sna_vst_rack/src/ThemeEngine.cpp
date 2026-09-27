#include "ThemeEngine.h"
#include <toml.hpp>
#include <filesystem>
#include <sstream>
#include <iomanip>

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
    // 0. Dark Modern (default, matching polished ASCII mock)
    ThemeDefinition darkModern;
    darkModern.name = "Dark Modern";
    darkModern.author = "sna-vst-rack";
    darkModern.colors[ColorRole::Background] = HexToColorDef("#151a21", COLOR_BLACK);
    darkModern.colors[ColorRole::Border] = HexToColorDef("#3e4756", COLOR_WHITE);
    darkModern.colors[ColorRole::BorderActive] = HexToColorDef("#56b6c2", COLOR_CYAN);
    darkModern.colors[ColorRole::TextNormal] = HexToColorDef("#c8d0e0", COLOR_WHITE);
    darkModern.colors[ColorRole::TextDim] = HexToColorDef("#5c6779", COLOR_BLACK + 8);
    darkModern.colors[ColorRole::TextHighlight] = HexToColorDef("#ffffff", COLOR_WHITE);
    darkModern.colors[ColorRole::SelectionBar] = HexToColorDef("#98c379", COLOR_GREEN);
    darkModern.colors[ColorRole::SelectionText] = HexToColorDef("#ffffff", COLOR_WHITE);
    darkModern.colors[ColorRole::StatusOk] = HexToColorDef("#98c379", COLOR_GREEN);
    darkModern.colors[ColorRole::StatusWarning] = HexToColorDef("#e5c07b", COLOR_YELLOW);
    darkModern.colors[ColorRole::StatusBypass] = HexToColorDef("#5c6779", COLOR_BLACK + 8);
    darkModern.colors[ColorRole::MeterNominal] = HexToColorDef("#98c379", COLOR_GREEN);
    darkModern.colors[ColorRole::MeterWarm] = HexToColorDef("#e5c07b", COLOR_YELLOW);
    darkModern.colors[ColorRole::MeterClipISP] = HexToColorDef("#e06c75", COLOR_RED);
    darkModern.colors[ColorRole::MeterPeakHold] = HexToColorDef("#ffffff", COLOR_WHITE);
    darkModern.colors[ColorRole::HotkeyKey] = HexToColorDef("#56b6c2", COLOR_CYAN);
    darkModern.colors[ColorRole::HotkeyDesc] = HexToColorDef("#abb2bf", COLOR_WHITE);
    availableThemes[darkModern.name] = darkModern;

    // 1. Catppuccin Mocha
    ThemeDefinition mocha;
    mocha.name = "Catppuccin Mocha";
    mocha.author = "Catppuccin";
    mocha.colors[ColorRole::Background] = HexToColorDef("#1e1e2e", COLOR_BLACK);
    mocha.colors[ColorRole::Border] = HexToColorDef("#585b70", COLOR_BLACK + 8);
    mocha.colors[ColorRole::BorderActive] = HexToColorDef("#89b4fa", COLOR_BLUE);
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

    // 2. Musikcube Default
    ThemeDefinition def;
    def.name = "Musikcube Default";
    def.author = "musikcube";
    def.colors[ColorRole::Background] = HexToColorDef("#000000", COLOR_BLACK);
    def.colors[ColorRole::Border] = HexToColorDef("#767676", COLOR_WHITE);
    def.colors[ColorRole::BorderActive] = HexToColorDef("#00ffff", COLOR_CYAN);
    def.colors[ColorRole::TextNormal] = HexToColorDef("#cccccc", COLOR_WHITE);
    def.colors[ColorRole::TextDim] = HexToColorDef("#767676", COLOR_BLACK + 8);
    def.colors[ColorRole::TextHighlight] = HexToColorDef("#ffffff", COLOR_WHITE);
    def.colors[ColorRole::SelectionBar] = HexToColorDef("#73d216", COLOR_GREEN);
    def.colors[ColorRole::SelectionText] = HexToColorDef("#000000", COLOR_BLACK);
    def.colors[ColorRole::StatusOk] = HexToColorDef("#73d216", COLOR_GREEN);
    def.colors[ColorRole::StatusWarning] = HexToColorDef("#edd400", COLOR_YELLOW);
    def.colors[ColorRole::StatusBypass] = HexToColorDef("#767676", COLOR_BLACK + 8);
    def.colors[ColorRole::MeterNominal] = HexToColorDef("#4e9a06", COLOR_GREEN);
    def.colors[ColorRole::MeterWarm] = HexToColorDef("#f57900", COLOR_YELLOW);
    def.colors[ColorRole::MeterClipISP] = HexToColorDef("#cc0000", COLOR_RED);
    def.colors[ColorRole::MeterPeakHold] = HexToColorDef("#ffffff", COLOR_WHITE);
    def.colors[ColorRole::HotkeyKey] = HexToColorDef("#34e2e2", COLOR_CYAN);
    def.colors[ColorRole::HotkeyDesc] = HexToColorDef("#888a85", COLOR_WHITE);
    availableThemes[def.name] = def;

    // 3. Nord
    ThemeDefinition nord;
    nord.name = "Nord";
    nord.author = "Arctic Ice Studio";
    nord.colors[ColorRole::Background] = HexToColorDef("#2e3440", COLOR_BLACK);
    nord.colors[ColorRole::Border] = HexToColorDef("#4c566a", COLOR_BLACK + 8);
    nord.colors[ColorRole::BorderActive] = HexToColorDef("#88c0d0", COLOR_CYAN);
    nord.colors[ColorRole::TextNormal] = HexToColorDef("#d8dee9", COLOR_WHITE);
    nord.colors[ColorRole::TextDim] = HexToColorDef("#4c566a", COLOR_BLACK + 8);
    nord.colors[ColorRole::TextHighlight] = HexToColorDef("#eceff4", COLOR_WHITE);
    nord.colors[ColorRole::SelectionBar] = HexToColorDef("#a3be8c", COLOR_GREEN);
    nord.colors[ColorRole::SelectionText] = HexToColorDef("#2e3440", COLOR_BLACK);
    nord.colors[ColorRole::StatusOk] = HexToColorDef("#a3be8c", COLOR_GREEN);
    nord.colors[ColorRole::StatusWarning] = HexToColorDef("#ebcb8b", COLOR_YELLOW);
    nord.colors[ColorRole::StatusBypass] = HexToColorDef("#4c566a", COLOR_BLACK + 8);
    nord.colors[ColorRole::MeterNominal] = HexToColorDef("#a3be8c", COLOR_GREEN);
    nord.colors[ColorRole::MeterWarm] = HexToColorDef("#ebcb8b", COLOR_YELLOW);
    nord.colors[ColorRole::MeterClipISP] = HexToColorDef("#bf616a", COLOR_RED);
    nord.colors[ColorRole::MeterPeakHold] = HexToColorDef("#eceff4", COLOR_WHITE);
    nord.colors[ColorRole::HotkeyKey] = HexToColorDef("#81a1c1", COLOR_CYAN);
    nord.colors[ColorRole::HotkeyDesc] = HexToColorDef("#e5e9f0", COLOR_WHITE);
    availableThemes[nord.name] = nord;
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
    ScanThemesDirectory();
    if (stdscr != nullptr) {
        if (!has_colors()) {
            start_color();
        }
        this->canChangeColors = (can_change_color() == TRUE);
        SetupCursesPalette();
    }
}

void ThemeEngine::SetupCursesPalette() {
    auto it = availableThemes.find(currentThemeName);
    if (it == availableThemes.end()) {
        it = availableThemes.begin();
        if (it != availableThemes.end()) currentThemeName = it->first;
    }
    if (it == availableThemes.end()) return;

    const ThemeDefinition& theme = it->second;

    // Palette layout:
    // Color 16: Background color
    // Color 17 + r: Role foreground colors
    // Color 17 + Count: Selection text color
    short bgId = COLOR_BLACK;
    auto bgIt = theme.colors.find(ColorRole::Background);
    if (bgIt != theme.colors.end()) {
        if (this->canChangeColors) {
            bgId = 16;
            init_color(bgId, bgIt->second.r, bgIt->second.g, bgIt->second.b);
        }
    }

    short colorOffset = 17;
    short pairIndex = 1;

    for (int r = 0; r < static_cast<int>(ColorRole::Count); ++r) {
        ColorRole role = static_cast<ColorRole>(r);
        auto colIt = theme.colors.find(role);
        if (colIt == theme.colors.end()) continue;

        short fgId = colIt->second.ansiIndex;
        if (this->canChangeColors) {
            fgId = colorOffset++;
            init_color(fgId, colIt->second.r, colIt->second.g, colIt->second.b);
        }

        short p = pairIndex++;
        if (role == ColorRole::SelectionBar) {
            // For SelectionBar, invert: text is foreground, bar color is background
            auto selTextIt = theme.colors.find(ColorRole::SelectionText);
            short selTextId = (selTextIt != theme.colors.end()) ? selTextIt->second.ansiIndex : COLOR_BLACK;
            if (this->canChangeColors && selTextIt != theme.colors.end()) {
                selTextId = colorOffset++;
                init_color(selTextId, selTextIt->second.r, selTextIt->second.g, selTextIt->second.b);
            }
            init_pair(p, selTextId, fgId /* selection bar color as background */);
        } else {
            // Explicit non-negative background ID ensures PDCurses Wingui never accesses rgbs[-1]
            init_pair(p, fgId, bgId);
        }
        pairMap[r] = p;
    }

    // Set stdscr default background to TextNormal pair so entire window has theme background
    short defaultPair = pairMap[static_cast<int>(ColorRole::TextNormal)];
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
    std::vector<std::string> list;
    for (const auto& kv : availableThemes) {
        list.push_back(kv.first);
    }
    return list;
}

chtype ThemeEngine::GetAttr(ColorRole role) const {
    int idx = static_cast<int>(role);
    if (idx >= 0 && idx < static_cast<int>(ColorRole::Count)) {
        return COLOR_PAIR(pairMap[idx]);
    }
    return A_NORMAL;
}

void ThemeEngine::ApplyAttr(WINDOW* win, ColorRole role) {
    wattron(win, GetAttr(role));
}

void ThemeEngine::RemoveAttr(WINDOW* win, ColorRole role) {
    wattroff(win, GetAttr(role));
}
