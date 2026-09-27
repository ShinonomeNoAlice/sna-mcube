#include "RackTui.h"
#include <sstream>
#include <iomanip>
#include <algorithm>

RackTui& RackTui::Instance() {
    static RackTui sInstance;
    return sInstance;
}

RackTui::RackTui() {
}

void RackTui::Initialize() {
    WINDOW* scr = initscr();
    if (!scr) {
        isRunning.store(false);
        return;
    }
    cbreak();
    noecho();
    keypad(stdscr, TRUE);
    curs_set(0);
    nodelay(stdscr, TRUE);

    ThemeEngine::Instance().Initialize();

    std::string savedTheme = PresetManager::Instance().GetSessionState().theme;
    if (!savedTheme.empty()) {
        ThemeEngine::Instance().SetTheme(savedTheme);
    }

    lastFrameTime = std::chrono::steady_clock::now();
    fpsTimerStart = lastFrameTime;
    frameCount = 0;
    isRunning.store(true);
}

void RackTui::Shutdown() {
    isRunning.store(false);
    if (stdscr) {
        endwin();
    }
}

void RackTui::Run() {
    if (!isRunning.load() || !stdscr) return;
    timeBeginPeriod(1);
    while (isRunning.load()) {
        auto now = std::chrono::steady_clock::now();
        frameCount++;
        auto fpsElapsed = std::chrono::duration_cast<std::chrono::milliseconds>(now - fpsTimerStart).count();
        if (fpsElapsed >= 500) {
            currentFps = (frameCount * 1000.0) / fpsElapsed;
            frameCount = 0;
            fpsTimerStart = now;
        }

        int ch = wgetch(stdscr);
        while (ch != ERR) {
            ProcessInput(ch);
            ch = wgetch(stdscr);
        }

        Render();

        auto frameEnd = std::chrono::steady_clock::now();
        auto frameDurationMs = std::chrono::duration_cast<std::chrono::milliseconds>(frameEnd - now).count();
        if (frameDurationMs < 16) {
            Sleep(static_cast<DWORD>(16 - frameDurationMs));
        }
    }
    timeEndPeriod(1);
}

void RackTui::ProcessInput(int ch) {
    if (currentModal != ModalType::None) {
        if (ch == 27) { // ESC
            currentModal = ModalType::None;
            modalSelectedIndex = 0;
            textInputBuffer.clear();
            return;
        }

        if (currentModal == ModalType::PresetPicker) {
            auto presets = PresetManager::Instance().GetAvailablePresets();
            if (ch == KEY_UP || ch == 'k') {
                if (modalSelectedIndex > 0) modalSelectedIndex--;
            } else if (ch == KEY_DOWN || ch == 'j') {
                if (modalSelectedIndex + 1 < static_cast<int>(presets.size())) modalSelectedIndex++;
            } else if (ch == 10 || ch == 13) { // Enter
                if (modalSelectedIndex >= 0 && modalSelectedIndex < static_cast<int>(presets.size())) {
                    RackAudioEngine::Instance().GetVstChain()->LoadPreset(presets[modalSelectedIndex]);
                }
                currentModal = ModalType::None;
            } else if (ch == 's' || ch == 'S') {
                currentModal = ModalType::SavePresetPrompt;
                textInputBuffer = "my_custom_preset";
            }
            return;
        } else if (currentModal == ModalType::ThemePicker) {
            auto themes = ThemeEngine::Instance().GetAvailableThemes();
            if (ch == KEY_UP || ch == 'k') {
                if (modalSelectedIndex > 0) modalSelectedIndex--;
            } else if (ch == KEY_DOWN || ch == 'j') {
                if (modalSelectedIndex + 1 < static_cast<int>(themes.size())) modalSelectedIndex++;
            } else if (ch == 10 || ch == 13) {
                if (modalSelectedIndex >= 0 && modalSelectedIndex < static_cast<int>(themes.size())) {
                    ThemeEngine::Instance().SetTheme(themes[modalSelectedIndex]);
                    PresetManager::Instance().GetSessionState().theme = themes[modalSelectedIndex];
                    PresetManager::Instance().SaveSessionState();
                }
                currentModal = ModalType::None;
            }
            return;
        } else if (currentModal == ModalType::DacSettings) {
            std::vector<std::string> osModes = {
                "No Scaling", "2x", "4x", "8x", "16x", "32x", "Max (Integer Scaling)", "Max (Highest Supported)"
            };
            if (ch == KEY_UP || ch == 'k') {
                if (modalSelectedIndex > 0) modalSelectedIndex--;
            } else if (ch == KEY_DOWN || ch == 'j') {
                if (modalSelectedIndex + 1 < static_cast<int>(osModes.size())) modalSelectedIndex++;
            } else if (ch == 10 || ch == 13) {
                if (modalSelectedIndex >= 0 && modalSelectedIndex < static_cast<int>(osModes.size())) {
                    RackAudioEngine::Instance().SetOversamplingMode(osModes[modalSelectedIndex]);
                }
                currentModal = ModalType::None;
            }
            return;
        } else if (currentModal == ModalType::SavePresetPrompt) {
            if (ch == 10 || ch == 13) {
                if (!textInputBuffer.empty()) {
                    auto* chain = RackAudioEngine::Instance().GetVstChain();
                    std::vector<PluginPresetConfig> cfgs;
                    for (size_t i = 0; i < chain->GetPluginCount(); ++i) {
                        auto* p = chain->GetPlugin(i);
                        if (!p) continue;
                        PluginPresetConfig c;
                        c.path = p->GetPath();
                        c.presetPath = p->GetPresetPath();
                        c.windowTitle = p->GetWindowTitle();
                        c.bypass = p->IsBypassed();
                        c.autoload = p->IsAutoloadEnabled();
                        c.showUi = p->GetShowUi();
                        cfgs.push_back(c);
                    }
                    PresetManager::Instance().SaveCurrentAsPreset(textInputBuffer, cfgs);
                }
                currentModal = ModalType::None;
                textInputBuffer.clear();
            } else if (ch == KEY_BACKSPACE || ch == 8 || ch == 127) {
                if (!textInputBuffer.empty()) textInputBuffer.pop_back();
            } else if (ch >= 32 && ch <= 126) {
                textInputBuffer.push_back(static_cast<char>(ch));
            }
            return;
        }
    }

    auto* chain = RackAudioEngine::Instance().GetVstChain();
    size_t count = chain ? chain->GetPluginCount() : 0;

    if (ch == 'q' || ch == 'Q' || ch == 17) { // 17 = Ctrl+Q
        isRunning.store(false);
    } else if (ch == KEY_UP || ch == 'k') {
        if (selectedPluginIndex > 0) selectedPluginIndex--;
    } else if (ch == KEY_DOWN || ch == 'j') {
        if (count > 0 && selectedPluginIndex + 1 < static_cast<int>(count)) selectedPluginIndex++;
    } else if (ch == ' ') {
        if (chain && selectedPluginIndex >= 0 && selectedPluginIndex < static_cast<int>(count)) {
            chain->ToggleBypass(selectedPluginIndex);
        }
    } else if (ch == 10 || ch == 13) { // Enter
        if (chain && selectedPluginIndex >= 0 && selectedPluginIndex < static_cast<int>(count)) {
            chain->ToggleUi(selectedPluginIndex);
        }
    } else if (ch == '+' || ch == '=') {
        if (chain && selectedPluginIndex > 0) {
            chain->SwapPlugins(selectedPluginIndex, selectedPluginIndex - 1);
            selectedPluginIndex--;
        }
    } else if (ch == '-' || ch == '_') {
        if (chain && count > 0 && selectedPluginIndex + 1 < static_cast<int>(count)) {
            chain->SwapPlugins(selectedPluginIndex, selectedPluginIndex + 1);
            selectedPluginIndex++;
        }
    } else if (ch == 'p' || ch == 'P') {
        currentModal = ModalType::PresetPicker;
        modalSelectedIndex = 0;
    } else if (ch == 't' || ch == 'T') {
        currentModal = ModalType::ThemePicker;
        modalSelectedIndex = 0;
    } else if (ch == 'd' || ch == 'D') {
        currentModal = ModalType::DacSettings;
        modalSelectedIndex = 0;
    }
}

void RackTui::DrawBox(WINDOW* win, int startY, int startX, int h, int w, const std::string& title, ColorRole borderRole) {
    ThemeEngine::Instance().ApplyAttr(win, borderRole);

    // Box corners and lines (ASCII / Unicode safe)
    mvwaddch(win, startY, startX, ACS_ULCORNER);
    mvwaddch(win, startY, startX + w - 1, ACS_URCORNER);
    mvwaddch(win, startY + h - 1, startX, ACS_LLCORNER);
    mvwaddch(win, startY + h - 1, startX + w - 1, ACS_LRCORNER);

    for (int x = startX + 1; x < startX + w - 1; ++x) {
        mvwaddch(win, startY, x, ACS_HLINE);
        mvwaddch(win, startY + h - 1, x, ACS_HLINE);
    }
    for (int y = startY + 1; y < startY + h - 1; ++y) {
        mvwaddch(win, y, startX, ACS_VLINE);
        mvwaddch(win, y, startX + w - 1, ACS_VLINE);
    }

    if (!title.empty() && w > static_cast<int>(title.length()) + 4) {
        mvwprintw(win, startY, startX + 2, " %s ", title.c_str());
    }

    ThemeEngine::Instance().RemoveAttr(win, borderRole);
}

void RackTui::DrawMeter(WINDOW* win, int y, int x, float peakDb, float /*rmsDb*/, float ispDb, float peakHoldDb, int totalWidth, bool isSelected) {
    if (totalWidth < 12) return;

    // 80% nominal zone, 20% ISP zone
    int ispWidth = (std::max)(3, totalWidth / 5);
    int nominalWidth = totalWidth - ispWidth - 3; // 3 chars for " | "

    // Map -48.0 dBFS .. 0.0 dBFS into [0..nominalWidth]
    float norm = (std::min)(1.0f, (std::max)(0.0f, (peakDb + 48.0f) / 48.0f));
    int filledNominal = static_cast<int>(std::round(norm * nominalWidth));

    // Map 0.0 dBFS .. +3.0 dBFS into [0..ispWidth]
    int filledIsp = 0;
    if (ispDb > 0.0f) {
        float ispNorm = (std::min)(1.0f, ispDb / 3.0f);
        filledIsp = static_cast<int>(std::ceil(ispNorm * ispWidth));
    }

    // Peak hold indicator position
    int holdPos = -1;
    if (peakHoldDb > -48.0f) {
        if (peakHoldDb <= 0.0f) {
            float holdNorm = (peakHoldDb + 48.0f) / 48.0f;
            holdPos = static_cast<int>(std::round(holdNorm * nominalWidth));
            if (holdPos >= nominalWidth) holdPos = nominalWidth - 1;
        } else {
            float holdIspNorm = (std::min)(1.0f, peakHoldDb / 3.0f);
            holdPos = nominalWidth + 3 + static_cast<int>(std::round(holdIspNorm * ispWidth));
            if (holdPos >= totalWidth) holdPos = totalWidth - 1;
        }
    }

    wmove(win, y, x);
    waddch(win, '[');

    // Draw Nominal segment
    for (int i = 0; i < nominalWidth; ++i) {
        if (i < filledNominal) {
            // Check if warm (-6 to 0 dBFS) or nominal (< -6 dBFS)
            float dbAtCell = -48.0f + (static_cast<float>(i) / nominalWidth) * 48.0f;
            if (dbAtCell >= -6.0f) {
                ThemeEngine::Instance().ApplyAttr(win, ColorRole::MeterWarm);
                waddch(win, ACS_BLOCK);
                ThemeEngine::Instance().RemoveAttr(win, ColorRole::MeterWarm);
            } else {
                ThemeEngine::Instance().ApplyAttr(win, ColorRole::MeterNominal);
                waddch(win, ACS_BLOCK);
                ThemeEngine::Instance().RemoveAttr(win, ColorRole::MeterNominal);
            }
        } else if (i == holdPos) {
            ThemeEngine::Instance().ApplyAttr(win, ColorRole::MeterPeakHold);
            waddch(win, ACS_VLINE);
            ThemeEngine::Instance().RemoveAttr(win, ColorRole::MeterPeakHold);
        } else {
            ThemeEngine::Instance().ApplyAttr(win, ColorRole::TextDim);
            waddch(win, ACS_BOARD);
            ThemeEngine::Instance().RemoveAttr(win, ColorRole::TextDim);
        }
    }

    // Separator " | "
    ThemeEngine::Instance().ApplyAttr(win, ColorRole::Border);
    waddstr(win, " | ");
    ThemeEngine::Instance().RemoveAttr(win, ColorRole::Border);

    // Draw ISP clip warning segment
    for (int i = 0; i < ispWidth; ++i) {
        int cellPos = nominalWidth + 3 + i;
        if (i < filledIsp) {
            ThemeEngine::Instance().ApplyAttr(win, ColorRole::MeterClipISP);
            waddch(win, ACS_BLOCK);
            ThemeEngine::Instance().RemoveAttr(win, ColorRole::MeterClipISP);
        } else if (cellPos == holdPos) {
            ThemeEngine::Instance().ApplyAttr(win, ColorRole::MeterClipISP);
            waddch(win, ACS_VLINE);
            ThemeEngine::Instance().RemoveAttr(win, ColorRole::MeterClipISP);
        } else {
            ThemeEngine::Instance().ApplyAttr(win, ColorRole::TextDim);
            waddch(win, ACS_BOARD);
            ThemeEngine::Instance().RemoveAttr(win, ColorRole::TextDim);
        }
    }

    waddch(win, ']');
    if (isSelected && ispDb > 0.0f) {
        ThemeEngine::Instance().ApplyAttr(win, ColorRole::MeterClipISP);
        waddstr(win, " < ISP CLIP");
        ThemeEngine::Instance().RemoveAttr(win, ColorRole::MeterClipISP);
    }
}

void RackTui::DrawHeader(int startY, int width) {
    wmove(stdscr, startY, 1);
    bool connected = RackAudioEngine::Instance().IsConnectedToMusikcube();
    if (connected) {
        ThemeEngine::Instance().ApplyAttr(stdscr, ColorRole::StatusOk);
        wprintw(stdscr, " connected to musikcube (SHM: %ls)", sna::ipc::SHM_MAP_NAME);
        ThemeEngine::Instance().RemoveAttr(stdscr, ColorRole::StatusOk);
    } else {
        ThemeEngine::Instance().ApplyAttr(stdscr, ColorRole::StatusWarning);
        wprintw(stdscr, " waiting for musikcube... (SHM: %ls)", sna::ipc::SHM_MAP_NAME);
        ThemeEngine::Instance().RemoveAttr(stdscr, ColorRole::StatusWarning);
    }
}

void RackTui::DrawDevicePanel(int& curY, int width) {
    int panelH = 4;
    int panelW = width - 2;
    DrawBox(stdscr, curY, 1, panelH, panelW, "device & destination", ColorRole::Border);

    std::string devName = RackAudioEngine::Instance().GetDacDeviceName();
    uint32_t dacRate = RackAudioEngine::Instance().GetDacSampleRate();
    uint32_t inRate = RackAudioEngine::Instance().GetInputSampleRate();
    std::string fmtName = RackAudioEngine::Instance().GetDacFormatName();
    double bufMs = RackAudioEngine::Instance().GetDacBufferMs();

    int mult = (inRate > 0) ? static_cast<int>(std::round(static_cast<double>(dacRate) / inRate)) : 1;
    std::string multStr = (mult > 1) ? (" (" + std::to_string(mult) + "x integer)") : "";

    mvwprintw(stdscr, curY + 1, 3, "Output: %s [WASAPI Exclusive Event-Driven]", devName.c_str());
    mvwprintw(stdscr, curY + 2, 3, "DAC Rate: %u Hz%s | Format: %s | Buffer: %.1f ms",
              dacRate, multStr.c_str(), fmtName.c_str(), bufMs);

    curY += panelH;
}

void RackTui::DrawRackPanel(int& curY, int width, int height) {
    auto* chain = RackAudioEngine::Instance().GetVstChain();
    std::string presetName = chain ? chain->GetCurrentPresetName() : "No Preset";
    if (presetName.empty()) presetName = "active_chain.toml";

    int panelH = height - curY - 3;
    if (panelH < 6) panelH = 6;
    int panelW = width - 2;

    DrawBox(stdscr, curY, 1, panelH, panelW, "active rack: [" + presetName + "]", ColorRole::Border);

    // Table Header
    mvwprintw(stdscr, curY + 1, 3, "  #   STATE  PLUGIN NAME                      PEAK    RMS     LEVEL METER (0dB | +3dB ISP)");

    size_t count = chain ? chain->GetPluginCount() : 0;
    int rowY = curY + 2;

    int meterX = 63;
    int meterWidth = (panelW - 4 > meterX + 12) ? (panelW - 4 - meterX) : 25;
    if (meterWidth > 35) meterWidth = 35;

    for (size_t i = 0; i < count && (rowY < curY + panelH - 1); ++i, ++rowY) {
        auto* plugin = chain->GetPlugin(i);
        if (!plugin) continue;

        bool isSel = (static_cast<int>(i) == selectedPluginIndex);
        if (isSel) {
            ThemeEngine::Instance().ApplyAttr(stdscr, ColorRole::SelectionBar);
            // Draw highlight background across line
            for (int col = 2; col < panelW; ++col) {
                mvwaddch(stdscr, rowY, col, ' ');
            }
        }

        mvwprintw(stdscr, rowY, 3, "%s%2zu", isSel ? "> " : "  ", i + 1);

        bool loaded = plugin->IsLoaded();
        bool bypassed = plugin->IsBypassed();
        if (!loaded) {
            if (!isSel) ThemeEngine::Instance().ApplyAttr(stdscr, ColorRole::StatusWarning);
            wprintw(stdscr, "   [OFF]");
            if (!isSel) ThemeEngine::Instance().RemoveAttr(stdscr, ColorRole::StatusWarning);
        } else if (bypassed) {
            if (!isSel) ThemeEngine::Instance().ApplyAttr(stdscr, ColorRole::StatusBypass);
            wprintw(stdscr, "   [BYP]");
            if (!isSel) ThemeEngine::Instance().RemoveAttr(stdscr, ColorRole::StatusBypass);
        } else {
            if (!isSel) ThemeEngine::Instance().ApplyAttr(stdscr, ColorRole::StatusOk);
            wprintw(stdscr, "   [ON ]");
            if (!isSel) ThemeEngine::Instance().RemoveAttr(stdscr, ColorRole::StatusOk);
        }

        // Plugin title (truncated to 28 chars)
        std::string title = plugin->GetWindowTitle();
        if (title.length() > 28) title = title.substr(0, 25) + "...";
        mvwprintw(stdscr, rowY, 16, "%-28s", title.c_str());

        const auto& tele = plugin->GetTelemetry();
        float peak = tele.peakDb.load(std::memory_order_relaxed);
        float rms = tele.rmsDb.load(std::memory_order_relaxed);
        float isp = tele.truePeakIspDb.load(std::memory_order_relaxed);
        float hold = tele.peakHoldDb.load(std::memory_order_relaxed);

        char peakBuf[16], rmsBuf[16];
        if (peak > -90.0f) sprintf_s(peakBuf, "%+5.1f dB", peak); else strcpy_s(peakBuf, "   -inf  ");
        if (rms > -90.0f) sprintf_s(rmsBuf, "%+5.1f dB", rms); else strcpy_s(rmsBuf, "   -inf  ");

        mvwprintw(stdscr, rowY, 46, "%s %s ", peakBuf, rmsBuf);

        if (isSel) {
            ThemeEngine::Instance().RemoveAttr(stdscr, ColorRole::SelectionBar);
        }

        // Meter drawing
        DrawMeter(stdscr, rowY, meterX, peak, rms, isp, hold, meterWidth, isSel);
    }

    curY += panelH;
}

void RackTui::DrawStatusLine(int curY, int width) {
    auto state = RackAudioEngine::Instance().GetTransportState();
    const char* stateStr = (state == sna::ipc::TransportPlaying) ? "PLAYING" :
                          ((state == sna::ipc::TransportPaused) ? "PAUSED" : "STOPPED");

    uint32_t inRate = RackAudioEngine::Instance().GetInputSampleRate();
    uint32_t dacRate = RackAudioEngine::Instance().GetDacSampleRate();
    float dsp = RackAudioEngine::Instance().GetDspLoadPercent();
    uint32_t underruns = RackAudioEngine::Instance().GetUnderrunCount();

    double inK = inRate / 1000.0;
    double dacK = dacRate / 1000.0;

    mvwprintw(stdscr, curY, 2, "stream: %s (%.1fk -> %.1fk) | DSP: %.1f%% | Underruns: %u | MMCSS: Pro Audio | %d FPS",
              stateStr, inK, dacK, dsp, underruns, static_cast<int>(std::round(currentFps)));
}

void RackTui::DrawHotkeyBar(int curY, int width) {
    struct HotkeyItem {
        const char* key;
        const char* desc;
    };
    std::vector<HotkeyItem> items = {
        { "[Space]", "bypass" },
        { "[Enter]", "gui" },
        { "[p]", "presets" },
        { "[t]", "themes" },
        { "[+]", "up" },
        { "[-]", "down" },
        { "[d]", "dac" },
        { "[^Q]", "quit" }
    };

    wmove(stdscr, curY, 2);
    for (const auto& item : items) {
        ThemeEngine::Instance().ApplyAttr(stdscr, ColorRole::HotkeyKey);
        wprintw(stdscr, "%s", item.key);
        ThemeEngine::Instance().RemoveAttr(stdscr, ColorRole::HotkeyKey);

        ThemeEngine::Instance().ApplyAttr(stdscr, ColorRole::HotkeyDesc);
        wprintw(stdscr, " %s  ", item.desc);
        ThemeEngine::Instance().RemoveAttr(stdscr, ColorRole::HotkeyDesc);
    }
}

void RackTui::RenderPresetModal(int width, int height) {
    auto presets = PresetManager::Instance().GetAvailablePresets();
    int modalW = (std::min)(width - 10, 60);
    int modalH = (std::min)(height - 6, static_cast<int>(presets.size()) + 6);
    int startX = (width - modalW) / 2;
    int startY = (height - modalH) / 2;

    DrawBox(stdscr, startY, startX, modalH, modalW, "select preset ([s] save current)", ColorRole::BorderActive);

    for (size_t i = 0; i < presets.size() && (static_cast<int>(i) < modalH - 4); ++i) {
        int rY = startY + 2 + static_cast<int>(i);
        bool isSel = (static_cast<int>(i) == modalSelectedIndex);
        if (isSel) {
            ThemeEngine::Instance().ApplyAttr(stdscr, ColorRole::SelectionBar);
            for (int x = startX + 2; x < startX + modalW - 2; ++x) mvwaddch(stdscr, rY, x, ' ');
        }
        mvwprintw(stdscr, rY, startX + 3, "%s %s", isSel ? ">" : " ", presets[i].name.c_str());
        if (isSel) {
            ThemeEngine::Instance().RemoveAttr(stdscr, ColorRole::SelectionBar);
        }
    }
}

void RackTui::RenderThemeModal(int width, int height) {
    auto themes = ThemeEngine::Instance().GetAvailableThemes();
    int modalW = (std::min)(width - 10, 50);
    int modalH = (std::min)(height - 6, static_cast<int>(themes.size()) + 5);
    int startX = (width - modalW) / 2;
    int startY = (height - modalH) / 2;

    DrawBox(stdscr, startY, startX, modalH, modalW, "select theme", ColorRole::BorderActive);

    for (size_t i = 0; i < themes.size() && (static_cast<int>(i) < modalH - 3); ++i) {
        int rY = startY + 2 + static_cast<int>(i);
        bool isSel = (static_cast<int>(i) == modalSelectedIndex);
        if (isSel) {
            ThemeEngine::Instance().ApplyAttr(stdscr, ColorRole::SelectionBar);
            for (int x = startX + 2; x < startX + modalW - 2; ++x) mvwaddch(stdscr, rY, x, ' ');
        }
        mvwprintw(stdscr, rY, startX + 3, "%s %s", isSel ? ">" : " ", themes[i].c_str());
        if (isSel) {
            ThemeEngine::Instance().RemoveAttr(stdscr, ColorRole::SelectionBar);
        }
    }
}

void RackTui::RenderDacModal(int width, int height) {
    std::vector<std::string> osModes = {
        "No Scaling", "2x", "4x", "8x", "16x", "32x", "Max (Integer Scaling)", "Max (Highest Supported)"
    };
    int modalW = (std::min)(width - 10, 56);
    int modalH = static_cast<int>(osModes.size()) + 5;
    int startX = (width - modalW) / 2;
    int startY = (height - modalH) / 2;

    DrawBox(stdscr, startY, startX, modalH, modalW, "DAC Oversampling Mode", ColorRole::BorderActive);

    for (size_t i = 0; i < osModes.size(); ++i) {
        int rY = startY + 2 + static_cast<int>(i);
        bool isSel = (static_cast<int>(i) == modalSelectedIndex);
        if (isSel) {
            ThemeEngine::Instance().ApplyAttr(stdscr, ColorRole::SelectionBar);
            for (int x = startX + 2; x < startX + modalW - 2; ++x) mvwaddch(stdscr, rY, x, ' ');
        }
        mvwprintw(stdscr, rY, startX + 3, "%s %s", isSel ? ">" : " ", osModes[i].c_str());
        if (isSel) {
            ThemeEngine::Instance().RemoveAttr(stdscr, ColorRole::SelectionBar);
        }
    }
}

void RackTui::RenderSavePresetModal(int width, int height) {
    int modalW = (std::min)(width - 10, 50);
    int modalH = 6;
    int startX = (width - modalW) / 2;
    int startY = (height - modalH) / 2;

    DrawBox(stdscr, startY, startX, modalH, modalW, "Save As New Preset", ColorRole::BorderActive);
    mvwprintw(stdscr, startY + 2, startX + 3, "Preset Name: %s_", textInputBuffer.c_str());
    mvwprintw(stdscr, startY + 4, startX + 3, "[Enter] Save   [Esc] Cancel");
}

void RackTui::Render() {
    int w = 0, h = 0;
    getmaxyx(stdscr, h, w);

    werase(stdscr);

    int curY = 0;
    DrawHeader(curY++, w);
    DrawDevicePanel(curY, w);
    DrawRackPanel(curY, w, h);
    DrawStatusLine(h - 2, w);
    DrawHotkeyBar(h - 1, w);

    if (currentModal == ModalType::PresetPicker) {
        RenderPresetModal(w, h);
    } else if (currentModal == ModalType::ThemePicker) {
        RenderThemeModal(w, h);
    } else if (currentModal == ModalType::DacSettings) {
        RenderDacModal(w, h);
    } else if (currentModal == ModalType::SavePresetPrompt) {
        RenderSavePresetModal(w, h);
    }

    wnoutrefresh(stdscr);
    doupdate();
}
