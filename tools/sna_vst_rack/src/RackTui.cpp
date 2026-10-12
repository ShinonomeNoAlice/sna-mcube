#include "RackTui.h"
#include <clocale>
#include <sstream>
#include <iomanip>
#include <algorithm>
#include <dwmapi.h>

#if defined(PDCURSES_WINGUI) && !defined(PDCURSES_WINCON)
extern "C" bool PDC_bDone;
#endif

RackTui& RackTui::Instance() {
    static RackTui sInstance;
    return sInstance;
}

RackTui::RackTui() {
}

void RackTui::PdcWinguiResizeCallback() {
    RackTui::Instance().OnWindowResized();
}

void RackTui::OnWindowResized() {
    resize_term(0, 0);
    clearok(curscr, TRUE);
    Render();
}

void RackTui::Initialize() {
    setlocale(LC_ALL, ".UTF-8");
#if defined(PDCURSES_WINGUI) && !defined(PDCURSES_WINCON)
    PDC_set_resize_limits(16, 200, 80, 400);
    resize_term(22, 98);
    PDC_set_default_menu_visibility(0);
    PDC_set_preferred_fontface(L"Consolas");
    PDC_set_title("sna-vst-rack");
    PDC_set_window_resized_callback(&RackTui::PdcWinguiResizeCallback);
#endif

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

#if defined(PDCURSES_WINGUI) && !defined(PDCURSES_WINCON)
    // Configure Immersive Dark Mode for window titlebar
    DWORD dwProcId = GetCurrentProcessId();
    HWND cur = GetTopWindow(GetDesktopWindow());
    while (cur) {
        DWORD pid = 0;
        GetWindowThreadProcessId(cur, &pid);
        if (pid == dwProcId) {
            wchar_t buf[256];
            if (GetClassNameW(cur, buf, 256) && wcscmp(buf, L"Curses_App") == 0) {
                BOOL isDarkMode = TRUE;
                DwmSetWindowAttribute(cur, 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &isDarkMode, sizeof(isDarkMode));
                break;
            }
        }
        cur = GetNextWindow(cur, GW_HWNDNEXT);
    }
#endif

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
#if defined(PDCURSES_WINGUI) && !defined(PDCURSES_WINCON)
        if (PDC_bDone) {
            isRunning.store(false);
            break;
        }

        // Pump Win32 message queue so window drag, focus, resize are handled instantly with 0 lag
        MSG msg;
        while (PeekMessage(&msg, NULL, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) {
                isRunning.store(false);
                break;
            }
            TranslateMessage(&msg);
            DispatchMessage(&msg);
        }
        if (!isRunning.load()) break;
#endif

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
            // napms() in PDCurses Wingui keeps the message loop alive during sleep
            napms(static_cast<int>(16 - frameDurationMs));
        }
    }
    timeEndPeriod(1);
}

void RackTui::ProcessInput(int ch) {
    if (ch == KEY_RESIZE) {
        OnWindowResized();
        return;
    }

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
                    const auto& selPreset = presets[modalSelectedIndex];
                    RackAudioEngine::Instance().GetVstChain()->LoadPreset(selPreset);
                    RackAudioEngine::Instance().SetPreOversamplingCount(selPreset.preOversamplingCount);
                    RackAudioEngine::Instance().SetPreHeadroomCount(selPreset.preHeadroomCount);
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
            std::vector<std::string> qModes = { "Very High", "High", "Medium", "Low" };
            std::vector<double> bufOptions = { 5.0, 10.0, 15.0, 20.0, 30.0, 50.0 };
            std::vector<int> settlingOptions = { 0, 50, 100, 200, 300, 500 };
            std::vector<double> headroomOptions = { 0.0, -0.5, -1.0, -1.5, -2.0, -3.0, -4.0, -6.0 };

            if (ch == KEY_UP || ch == 'k') {
                if (modalSelectedIndex > 0) modalSelectedIndex--;
            } else if (ch == KEY_DOWN || ch == 'j') {
                if (modalSelectedIndex < 7) modalSelectedIndex++;
            } else if (modalSelectedIndex == 0) {
                // Output Device
                if (ch == 10 || ch == 13 || ch == ' ') {
                    currentModal = ModalType::DevicePicker;
                    auto devices = RackAudioEngine::Instance().GetAvailableOutputDevices();
                    std::string curId = RackAudioEngine::Instance().GetCurrentDeviceId();
                    modalSelectedIndex = 0;
                    for (size_t i = 0; i < devices.size(); ++i) {
                        if (devices[i].id == curId) {
                            modalSelectedIndex = static_cast<int>(i);
                            break;
                        }
                    }
                }
            } else if (modalSelectedIndex == 1) {
                // Oversampling Mode
                std::string cur = RackAudioEngine::Instance().GetOversamplingMode();
                auto it = std::find(osModes.begin(), osModes.end(), cur);
                int idx = (it != osModes.end()) ? static_cast<int>(std::distance(osModes.begin(), it)) : 0;
                if (ch == 10 || ch == 13 || ch == ' ' || ch == KEY_RIGHT || ch == '+' || ch == '=') {
                    idx = (idx + 1) % static_cast<int>(osModes.size());
                    RackAudioEngine::Instance().SetOversamplingMode(osModes[idx]);
                } else if (ch == KEY_LEFT || ch == '-' || ch == '_') {
                    idx = (idx - 1 + static_cast<int>(osModes.size())) % static_cast<int>(osModes.size());
                    RackAudioEngine::Instance().SetOversamplingMode(osModes[idx]);
                }
            } else if (modalSelectedIndex == 2) {
                // SoXR Quality
                std::string cur = RackAudioEngine::Instance().GetSoxrQuality();
                auto it = std::find(qModes.begin(), qModes.end(), cur);
                int idx = (it != qModes.end()) ? static_cast<int>(std::distance(qModes.begin(), it)) : 0;
                if (ch == 10 || ch == 13 || ch == ' ' || ch == KEY_RIGHT || ch == '+' || ch == '=') {
                    idx = (idx + 1) % static_cast<int>(qModes.size());
                    RackAudioEngine::Instance().SetSoxrQuality(qModes[idx]);
                } else if (ch == KEY_LEFT || ch == '-' || ch == '_') {
                    idx = (idx - 1 + static_cast<int>(qModes.size())) % static_cast<int>(qModes.size());
                    RackAudioEngine::Instance().SetSoxrQuality(qModes[idx]);
                }
            } else if (modalSelectedIndex == 3) {
                // Buffer Duration
                double cur = RackAudioEngine::Instance().GetDacBufferMs();
                int idx = 0;
                double bestDiff = 9999.0;
                for (size_t i = 0; i < bufOptions.size(); ++i) {
                    double d = std::abs(bufOptions[i] - cur);
                    if (d < bestDiff) { bestDiff = d; idx = static_cast<int>(i); }
                }
                if (ch == 10 || ch == 13 || ch == ' ' || ch == KEY_RIGHT || ch == '+' || ch == '=') {
                    idx = (idx + 1) % static_cast<int>(bufOptions.size());
                    RackAudioEngine::Instance().SetDacBufferMs(bufOptions[idx]);
                } else if (ch == KEY_LEFT || ch == '-' || ch == '_') {
                    idx = (idx - 1 + static_cast<int>(bufOptions.size())) % static_cast<int>(bufOptions.size());
                    RackAudioEngine::Instance().SetDacBufferMs(bufOptions[idx]);
                }
            } else if (modalSelectedIndex == 4) {
                // Settling Time
                int cur = RackAudioEngine::Instance().GetDacSettlingMs();
                auto it = std::find(settlingOptions.begin(), settlingOptions.end(), cur);
                int idx = (it != settlingOptions.end()) ? static_cast<int>(std::distance(settlingOptions.begin(), it)) : 0;
                if (ch == 10 || ch == 13 || ch == ' ' || ch == KEY_RIGHT || ch == '+' || ch == '=') {
                    idx = (idx + 1) % static_cast<int>(settlingOptions.size());
                    RackAudioEngine::Instance().SetDacSettlingMs(settlingOptions[idx]);
                } else if (ch == KEY_LEFT || ch == '-' || ch == '_') {
                    idx = (idx - 1 + static_cast<int>(settlingOptions.size())) % static_cast<int>(settlingOptions.size());
                    RackAudioEngine::Instance().SetDacSettlingMs(settlingOptions[idx]);
                }
            } else if (modalSelectedIndex == 5) {
                // Headroom
                double cur = RackAudioEngine::Instance().GetHeadroomDb();
                int idx = 0;
                double bestDiff = 9999.0;
                for (size_t i = 0; i < headroomOptions.size(); ++i) {
                    double d = std::abs(headroomOptions[i] - cur);
                    if (d < bestDiff) { bestDiff = d; idx = static_cast<int>(i); }
                }
                if (ch == 10 || ch == 13 || ch == ' ' || ch == KEY_RIGHT || ch == '+' || ch == '=') {
                    idx = (idx + 1) % static_cast<int>(headroomOptions.size());
                    RackAudioEngine::Instance().SetHeadroomDb(headroomOptions[idx]);
                } else if (ch == KEY_LEFT || ch == '-' || ch == '_') {
                    idx = (idx - 1 + static_cast<int>(headroomOptions.size())) % static_cast<int>(headroomOptions.size());
                    RackAudioEngine::Instance().SetHeadroomDb(headroomOptions[idx]);
                }
            } else if (modalSelectedIndex == 6) {
                // Pre-Oversampling (number of VSTs running at native rate before SoXR)
                int cur = RackAudioEngine::Instance().GetPreOversamplingCount();
                size_t maxCount = RackAudioEngine::Instance().GetVstChain() ? RackAudioEngine::Instance().GetVstChain()->GetPluginCount() : 16;
                if (ch == 10 || ch == 13 || ch == ' ' || ch == KEY_RIGHT || ch == '+' || ch == '=') {
                    if (static_cast<size_t>(cur) < maxCount) RackAudioEngine::Instance().SetPreOversamplingCount(cur + 1);
                    else RackAudioEngine::Instance().SetPreOversamplingCount(0);
                } else if (ch == KEY_LEFT || ch == '-' || ch == '_') {
                    if (cur > 0) RackAudioEngine::Instance().SetPreOversamplingCount(cur - 1);
                    else RackAudioEngine::Instance().SetPreOversamplingCount(static_cast<int>(maxCount));
                }
            } else if (modalSelectedIndex == 7) {
                // Pre-Headroom (slot after which headroom is applied, -1 = default / end)
                int cur = RackAudioEngine::Instance().GetPreHeadroomCount();
                size_t maxCount = RackAudioEngine::Instance().GetVstChain() ? RackAudioEngine::Instance().GetVstChain()->GetPluginCount() : 16;
                if (ch == 10 || ch == 13 || ch == ' ' || ch == KEY_RIGHT || ch == '+' || ch == '=') {
                    if (cur < static_cast<int>(maxCount)) RackAudioEngine::Instance().SetPreHeadroomCount(cur + 1);
                    else RackAudioEngine::Instance().SetPreHeadroomCount(-1);
                } else if (ch == KEY_LEFT || ch == '-' || ch == '_') {
                    if (cur > -1) RackAudioEngine::Instance().SetPreHeadroomCount(cur - 1);
                    else RackAudioEngine::Instance().SetPreHeadroomCount(static_cast<int>(maxCount));
                }
            }
            return;
        } else if (currentModal == ModalType::DevicePicker) {
            auto devices = RackAudioEngine::Instance().GetAvailableOutputDevices();
            if (ch == KEY_UP || ch == 'k') {
                if (modalSelectedIndex > 0) modalSelectedIndex--;
            } else if (ch == KEY_DOWN || ch == 'j') {
                if (modalSelectedIndex + 1 < static_cast<int>(devices.size())) modalSelectedIndex++;
            } else if (ch == 10 || ch == 13 || ch == ' ') {
                if (modalSelectedIndex >= 0 && modalSelectedIndex < static_cast<int>(devices.size())) {
                    RackAudioEngine::Instance().SetDacDeviceId(devices[modalSelectedIndex].id);
                }
                currentModal = ModalType::DacSettings;
                modalSelectedIndex = 0;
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
                    int preOs = RackAudioEngine::Instance().GetPreOversamplingCount();
                    int preHr = RackAudioEngine::Instance().GetPreHeadroomCount();
                    PresetManager::Instance().SaveCurrentAsPreset(textInputBuffer, cfgs, preOs, preHr);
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

    mvwaddwstr(win, startY, startX, L"\u250c");
    mvwaddwstr(win, startY, startX + w - 1, L"\u2510");
    mvwaddwstr(win, startY + h - 1, startX, L"\u2514");
    mvwaddwstr(win, startY + h - 1, startX + w - 1, L"\u2518");

    for (int x = startX + 1; x < startX + w - 1; ++x) {
        mvwaddwstr(win, startY, x, L"\u2500");
        mvwaddwstr(win, startY + h - 1, x, L"\u2500");
    }
    for (int y = startY + 1; y < startY + h - 1; ++y) {
        mvwaddwstr(win, y, startX, L"\u2502");
        mvwaddwstr(win, y, startX + w - 1, L"\u2502");
    }

    if (!title.empty() && w > static_cast<int>(title.length()) + 6) {
        std::string titleStr = " " + title + " ";
        mvwaddstr(win, startY, startX + 3, titleStr.c_str());
    }

    ThemeEngine::Instance().RemoveAttr(win, borderRole);
}

void RackTui::DrawMeter(WINDOW* win, int y, int x, float peakDb, float rmsDb, float ispDb, float peakHoldDb, bool isSelected) {
    const int nominalWidth = 21;
    const int ispWidth = 5;
    const float dbMin = -48.0f;
    const float dbMax = 0.0f;

    int rmsCells = 0;
    if (rmsDb > dbMin) {
        float norm = (std::clamp(rmsDb, dbMin, dbMax) - dbMin) / (dbMax - dbMin);
        rmsCells = static_cast<int>(std::round(norm * nominalWidth));
    }

    int peakCells = 0;
    if (peakDb > dbMin) {
        float norm = (std::clamp(peakDb, dbMin, dbMax) - dbMin) / (dbMax - dbMin);
        peakCells = static_cast<int>(std::round(norm * nominalWidth));
    }
    if (peakCells < rmsCells) peakCells = rmsCells;

    int ispCells = 0;
    if (ispDb > 0.0f) {
        float norm = (std::min)(1.0f, ispDb / 3.0f);
        ispCells = (std::max)(1, static_cast<int>(std::ceil(norm * ispWidth)));
    }

    ThemeEngine::Instance().ApplyAttr(win, ColorRole::Border);
    mvwaddwstr(win, y, x, L"[");
    ThemeEngine::Instance().RemoveAttr(win, ColorRole::Border);

    // Draw nominal zone: RMS = solid, Peak = shaded, remainder = space
    for (int i = 0; i < nominalWidth; ++i) {
        float cellDb = dbMin + (static_cast<float>(i) / nominalWidth) * (dbMax - dbMin);
        ColorRole colRole = (cellDb >= -6.0f) ? ColorRole::MeterWarm : ColorRole::MeterNominal;

        if (i < rmsCells) {
            ThemeEngine::Instance().ApplyAttr(win, colRole);
            waddwstr(win, L"\u2588");
            ThemeEngine::Instance().RemoveAttr(win, colRole);
        } else if (i < peakCells) {
            ThemeEngine::Instance().ApplyAttr(win, colRole);
            waddwstr(win, L"\u2591");
            ThemeEngine::Instance().RemoveAttr(win, colRole);
        } else {
            waddwstr(win, L" ");
        }
    }

    ThemeEngine::Instance().ApplyAttr(win, ColorRole::Border);
    waddwstr(win, L" | ");
    ThemeEngine::Instance().RemoveAttr(win, ColorRole::Border);

    for (int i = 0; i < ispWidth; ++i) {
        if (i < ispCells) {
            ThemeEngine::Instance().ApplyAttr(win, ColorRole::MeterClipISP);
            waddwstr(win, L"\u2588");
            ThemeEngine::Instance().RemoveAttr(win, ColorRole::MeterClipISP);
        } else {
            waddwstr(win, L" ");
        }
    }

    ThemeEngine::Instance().ApplyAttr(win, ColorRole::Border);
    waddwstr(win, L"]");
    ThemeEngine::Instance().RemoveAttr(win, ColorRole::Border);

    if (isSelected) {
        ThemeEngine::Instance().ApplyAttr(win, ColorRole::TextHighlight);
        waddwstr(win, L" <");
        ThemeEngine::Instance().RemoveAttr(win, ColorRole::TextHighlight);
    } else {
        waddwstr(win, L"  ");
    }
}

void RackTui::DrawHeader(int startY, int width) {
    bool connected = RackAudioEngine::Instance().IsConnectedToMusikcube();
    auto transport = RackAudioEngine::Instance().GetTransportState();
    if (connected) {
        ThemeEngine::Instance().ApplyAttr(stdscr, ColorRole::StatusOk);
        mvwaddwstr(stdscr, startY, 1, L"\u25cf ");
        ThemeEngine::Instance().RemoveAttr(stdscr, ColorRole::StatusOk);

        ThemeEngine::Instance().ApplyAttr(stdscr, ColorRole::TextNormal);
        if (transport == sna::ipc::TransportPlaying) {
            wprintw(stdscr, "connected to musikcube [PLAYING] (SHM: %ls)", sna::ipc::SHM_MAP_NAME);
        } else if (transport == sna::ipc::TransportPaused) {
            wprintw(stdscr, "connected to musikcube [PAUSED] (SHM: %ls)", sna::ipc::SHM_MAP_NAME);
        } else {
            wprintw(stdscr, "connected to musikcube [IDLE] (SHM: %ls)", sna::ipc::SHM_MAP_NAME);
        }
        ThemeEngine::Instance().RemoveAttr(stdscr, ColorRole::TextNormal);
    } else {
        ThemeEngine::Instance().ApplyAttr(stdscr, ColorRole::StatusWarning);
        mvwaddwstr(stdscr, startY, 1, L"\u25cb ");
        wprintw(stdscr, "waiting for musikcube... (SHM: %ls)", sna::ipc::SHM_MAP_NAME);
        ThemeEngine::Instance().RemoveAttr(stdscr, ColorRole::StatusWarning);
    }
}

void RackTui::DrawDevicePanel(int& curY, int width) {
    int panelH = 5;
    int panelW = width - 2;
    DrawBox(stdscr, curY, 1, panelH, panelW, "device & destination", ColorRole::Border);

    std::string devName = RackAudioEngine::Instance().GetDacDeviceName();
    uint32_t dacRate = RackAudioEngine::Instance().GetDacSampleRate();
    uint32_t inRate = RackAudioEngine::Instance().GetInputSampleRate();
    std::string fmtName = RackAudioEngine::Instance().GetDacFormatName();
    double bufMs = RackAudioEngine::Instance().GetDacBufferMs();
    int settlingMs = RackAudioEngine::Instance().GetDacSettlingMs();
    double headroomDb = RackAudioEngine::Instance().GetHeadroomDb();
    std::string soxrQ = RackAudioEngine::Instance().GetSoxrQuality();

    int mult = (inRate > 0) ? static_cast<int>(std::round(static_cast<double>(dacRate) / inRate)) : 1;
    std::string multStr = (mult > 1) ? (" (Integer " + std::to_string(mult) + "x)") : "";

    std::string rateStr = std::to_string(dacRate);
    int insertPos = static_cast<int>(rateStr.length()) - 3;
    while (insertPos > 0) {
        rateStr.insert(insertPos, ",");
        insertPos -= 3;
    }

    ThemeEngine::Instance().ApplyAttr(stdscr, ColorRole::TextNormal);
    mvwprintw(stdscr, curY + 1, 3, "Output: %s [WASAPI Exclusive Event-Driven]", devName.c_str());
    mvwprintw(stdscr, curY + 2, 3, "DAC Rate: %s Hz%s | Format: %s | Buffer: %.1f ms",
              rateStr.c_str(), multStr.c_str(), fmtName.c_str(), bufMs);
    mvwprintw(stdscr, curY + 3, 3, "SoXR: %s | Headroom: %.1f dB | Settling: %d ms",
              soxrQ.c_str(), headroomDb, settlingMs);
    ThemeEngine::Instance().RemoveAttr(stdscr, ColorRole::TextNormal);

    curY += panelH;
}

void RackTui::DrawRackPanel(int& curY, int width, int height) {
    auto* chain = RackAudioEngine::Instance().GetVstChain();
    std::string presetName = chain ? chain->GetCurrentPresetName() : "No Preset";
    if (presetName.empty()) presetName = "iem_mastering.toml";

    int panelH = height - curY - 3;
    if (panelH < 6) panelH = 6;
    int panelW = width - 2;

    DrawBox(stdscr, curY, 1, panelH, panelW, "active rack: [" + presetName + "]", ColorRole::Border);

    // Table Header aligned with columns
    ThemeEngine::Instance().ApplyAttr(stdscr, ColorRole::TextDim);
    mvwprintw(stdscr, curY + 1, 2, "   #  STATE  PLUGIN NAME                   PEAK     RMS   LEVEL METER     ( 0dB | ISP )");
    ThemeEngine::Instance().RemoveAttr(stdscr, ColorRole::TextDim);

    size_t count = chain ? chain->GetPluginCount() : 0;
    int rowY = curY + 2;

    for (size_t i = 0; i < count && (rowY < curY + panelH - 1); ++i, ++rowY) {
        auto* plugin = chain->GetPlugin(i);
        if (!plugin) continue;

        bool isSel = (static_cast<int>(i) == selectedPluginIndex);

        // Clear row content between borders
        mvwprintw(stdscr, rowY, 2, "%*s", panelW - 3, "");

        // 1. Marker and Index
        if (isSel) {
            ThemeEngine::Instance().ApplyAttr(stdscr, ColorRole::TextHighlight);
            mvwprintw(stdscr, rowY, 2, "> %2zu", i + 1);
            ThemeEngine::Instance().RemoveAttr(stdscr, ColorRole::TextHighlight);
        } else {
            ThemeEngine::Instance().ApplyAttr(stdscr, ColorRole::TextDim);
            mvwprintw(stdscr, rowY, 2, "  %2zu", i + 1);
            ThemeEngine::Instance().RemoveAttr(stdscr, ColorRole::TextDim);
        }

        // 2. State: [ON ], [BYP], [OFF]
        bool loaded = plugin->IsLoaded();
        bool bypassed = plugin->IsBypassed();
        if (!loaded) {
            ThemeEngine::Instance().ApplyAttr(stdscr, ColorRole::StatusWarning);
            mvwprintw(stdscr, rowY, 8, "[OFF]");
            ThemeEngine::Instance().RemoveAttr(stdscr, ColorRole::StatusWarning);
        } else if (bypassed) {
            ThemeEngine::Instance().ApplyAttr(stdscr, ColorRole::StatusBypass);
            mvwprintw(stdscr, rowY, 8, "[BYP]");
            ThemeEngine::Instance().RemoveAttr(stdscr, ColorRole::StatusBypass);
        } else {
            ThemeEngine::Instance().ApplyAttr(stdscr, ColorRole::StatusOk);
            mvwprintw(stdscr, rowY, 8, "[ON ]");
            ThemeEngine::Instance().RemoveAttr(stdscr, ColorRole::StatusOk);
        }

        // 3. Plugin Name (truncated to 26 chars)
        std::string title = plugin->GetWindowTitle();
        if (title.length() > 26) title = title.substr(0, 23) + "...";
        ColorRole nameRole = isSel ? ColorRole::TextHighlight : ColorRole::TextNormal;
        ThemeEngine::Instance().ApplyAttr(stdscr, nameRole);
        mvwprintw(stdscr, rowY, 15, "%-26s", title.c_str());
        ThemeEngine::Instance().RemoveAttr(stdscr, nameRole);

        // 4. Telemetry: Peak and RMS
        const auto& tele = plugin->GetTelemetry();
        float peak = tele.peakDb.load(std::memory_order_relaxed);
        float rms = tele.rmsDb.load(std::memory_order_relaxed);
        float isp = tele.truePeakIspDb.load(std::memory_order_relaxed);
        float hold = tele.peakHoldDb.load(std::memory_order_relaxed);

        char peakBuf[16], rmsBuf[16];
        if (peak > -90.0f) sprintf_s(peakBuf, "%+5.1f dB", peak); else strcpy_s(peakBuf, "        ");
        if (rms > -90.0f) sprintf_s(rmsBuf, "%+5.1f dB", rms); else strcpy_s(rmsBuf, "       ");

        ThemeEngine::Instance().ApplyAttr(stdscr, isSel ? ColorRole::TextHighlight : ColorRole::TextDim);
        mvwprintw(stdscr, rowY, 43, "%s", peakBuf);
        mvwprintw(stdscr, rowY, 52, "%s", rmsBuf);
        ThemeEngine::Instance().RemoveAttr(stdscr, isSel ? ColorRole::TextHighlight : ColorRole::TextDim);

        // 5. Draw Meter at x=61
        DrawMeter(stdscr, rowY, 61, peak, rms, isp, hold, isSel);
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

    mvwprintw(stdscr, curY, 1, "stream: ");
    ColorRole stateRole = (state == sna::ipc::TransportPlaying) ? ColorRole::StatusOk : ColorRole::StatusWarning;
    ThemeEngine::Instance().ApplyAttr(stdscr, stateRole);
    wprintw(stdscr, "%s", stateStr);
    ThemeEngine::Instance().RemoveAttr(stdscr, stateRole);

    ThemeEngine::Instance().ApplyAttr(stdscr, ColorRole::TextNormal);
    wprintw(stdscr, " (%.1fk -> %.1fk) | DSP: %.1f%% | Underruns: %u | MMCSS: Pro Audio | %d FPS",
            inK, dacK, dsp, underruns, static_cast<int>(std::round(currentFps)));
    ThemeEngine::Instance().RemoveAttr(stdscr, ColorRole::TextNormal);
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
        { "[+]", "move up" },
        { "[-]", "move down" },
        { "[d]", "dac" },
        { "[^Q]", "quit" }
    };

    wmove(stdscr, curY, 1);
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

    // Clear interior
    for (int y = startY + 1; y < startY + modalH - 1; ++y) {
        for (int x = startX + 1; x < startX + modalW - 1; ++x) {
            mvwaddch(stdscr, y, x, ' ');
        }
    }

    DrawBox(stdscr, startY, startX, modalH, modalW, "select preset ([s] save current)", ColorRole::BorderActive);

    for (size_t i = 0; i < presets.size() && (static_cast<int>(i) < modalH - 4); ++i) {
        int rY = startY + 2 + static_cast<int>(i);
        bool isSel = (static_cast<int>(i) == modalSelectedIndex);
        if (isSel) {
            ThemeEngine::Instance().ApplyAttr(stdscr, ColorRole::TextHighlight);
            mvwprintw(stdscr, rY, startX + 3, "> %s", presets[i].name.c_str());
            ThemeEngine::Instance().RemoveAttr(stdscr, ColorRole::TextHighlight);
        } else {
            ThemeEngine::Instance().ApplyAttr(stdscr, ColorRole::TextNormal);
            mvwprintw(stdscr, rY, startX + 3, "  %s", presets[i].name.c_str());
            ThemeEngine::Instance().RemoveAttr(stdscr, ColorRole::TextNormal);
        }
    }
}

void RackTui::RenderThemeModal(int width, int height) {
    auto themes = ThemeEngine::Instance().GetAvailableThemes();
    int modalW = (std::min)(width - 10, 50);
    int modalH = (std::min)(height - 6, static_cast<int>(themes.size()) + 5);
    int startX = (width - modalW) / 2;
    int startY = (height - modalH) / 2;

    // Clear interior
    for (int y = startY + 1; y < startY + modalH - 1; ++y) {
        for (int x = startX + 1; x < startX + modalW - 1; ++x) {
            mvwaddch(stdscr, y, x, ' ');
        }
    }

    DrawBox(stdscr, startY, startX, modalH, modalW, "select theme", ColorRole::BorderActive);

    for (size_t i = 0; i < themes.size() && (static_cast<int>(i) < modalH - 3); ++i) {
        int rY = startY + 2 + static_cast<int>(i);
        bool isSel = (static_cast<int>(i) == modalSelectedIndex);
        if (isSel) {
            ThemeEngine::Instance().ApplyAttr(stdscr, ColorRole::TextHighlight);
            mvwprintw(stdscr, rY, startX + 3, "> %s", themes[i].c_str());
            ThemeEngine::Instance().RemoveAttr(stdscr, ColorRole::TextHighlight);
        } else {
            ThemeEngine::Instance().ApplyAttr(stdscr, ColorRole::TextNormal);
            mvwprintw(stdscr, rY, startX + 3, "  %s", themes[i].c_str());
            ThemeEngine::Instance().RemoveAttr(stdscr, ColorRole::TextNormal);
        }
    }
}

void RackTui::RenderDacModal(int width, int height) {
    int modalW = (std::min)(width - 6, 70);
    int modalH = 16;
    int startX = (width - modalW) / 2;
    int startY = (height - modalH) / 2;

    for (int y = startY + 1; y < startY + modalH - 1; ++y) {
        for (int x = startX + 1; x < startX + modalW - 1; ++x) {
            mvwaddch(stdscr, y, x, ' ');
        }
    }

    DrawBox(stdscr, startY, startX, modalH, modalW, "DAC & WASAPI Exclusive Settings", ColorRole::BorderActive);

    std::string devName = RackAudioEngine::Instance().GetDacDeviceName();
    if (devName.length() > 34) devName = devName.substr(0, 31) + "...";
    std::string osMode = RackAudioEngine::Instance().GetOversamplingMode();
    std::string soxrQ = RackAudioEngine::Instance().GetSoxrQuality();
    double bufMs = RackAudioEngine::Instance().GetDacBufferMs();
    int settlingMs = RackAudioEngine::Instance().GetDacSettlingMs();
    double headroomDb = RackAudioEngine::Instance().GetHeadroomDb();
    int preOsCount = RackAudioEngine::Instance().GetPreOversamplingCount();
    int preHrCount = RackAudioEngine::Instance().GetPreHeadroomCount();

    char bufStr[32], setStr[32], hrStr[32], preOsStr[48], preHrStr[48];
    sprintf_s(bufStr, "%.1f ms", bufMs);
    sprintf_s(setStr, "%d ms", settlingMs);
    sprintf_s(hrStr, "%.1f dB", headroomDb);
    if (preOsCount <= 0) sprintf_s(preOsStr, "None (all post-SoXR)");
    else sprintf_s(preOsStr, "%d plugin(s) at native rate", preOsCount);

    if (preHrCount < 0) sprintf_s(preHrStr, "Default (end of chain)");
    else if (preHrCount == 0) sprintf_s(preHrStr, "Post-SoXR (before all post-VSTs)");
    else sprintf_s(preHrStr, "After slot #%d", preHrCount);

    struct SettingRow {
        const char* label;
        std::string value;
    };

    std::vector<SettingRow> rows = {
        { "Output Device:",    devName },
        { "Oversampling:",     osMode },
        { "SoXR Quality:",     soxrQ },
        { "Buffer Size:",      bufStr },
        { "DAC Settling:",     setStr },
        { "Headroom:",         hrStr },
        { "Pre-Oversampling:", preOsStr },
        { "Pre-Headroom:",     preHrStr }
    };

    for (size_t i = 0; i < rows.size(); ++i) {
        int rY = startY + 2 + static_cast<int>(i);
        bool isSel = (static_cast<int>(i) == modalSelectedIndex);
        if (isSel) {
            ThemeEngine::Instance().ApplyAttr(stdscr, ColorRole::TextHighlight);
            mvwprintw(stdscr, rY, startX + 3, "> %-18s [ %-36s ]", rows[i].label, rows[i].value.c_str());
            ThemeEngine::Instance().RemoveAttr(stdscr, ColorRole::TextHighlight);
        } else {
            ThemeEngine::Instance().ApplyAttr(stdscr, ColorRole::TextNormal);
            mvwprintw(stdscr, rY, startX + 3, "  %-18s [ %-36s ]", rows[i].label, rows[i].value.c_str());
            ThemeEngine::Instance().RemoveAttr(stdscr, ColorRole::TextNormal);
        }
    }

    ThemeEngine::Instance().ApplyAttr(stdscr, ColorRole::TextDim);
    mvwprintw(stdscr, startY + 11, startX + 3, "--------------------------------------------------------------");
    mvwprintw(stdscr, startY + 12, startX + 3, "[Up/Down] Navigate   [Left/Right/Enter] Change Value");
    mvwprintw(stdscr, startY + 13, startX + 3, "[Enter on Device] Open Output Device Picker   [Esc] Close");
    ThemeEngine::Instance().RemoveAttr(stdscr, ColorRole::TextDim);
}

void RackTui::RenderDevicePickerModal(int width, int height) {
    auto devices = RackAudioEngine::Instance().GetAvailableOutputDevices();
    int modalW = (std::min)(width - 6, 72);
    int modalH = (std::min)(height - 4, static_cast<int>(devices.size()) + 6);
    if (modalH < 7) modalH = 7;
    int startX = (width - modalW) / 2;
    int startY = (height - modalH) / 2;

    for (int y = startY + 1; y < startY + modalH - 1; ++y) {
        for (int x = startX + 1; x < startX + modalW - 1; ++x) {
            mvwaddch(stdscr, y, x, ' ');
        }
    }

    DrawBox(stdscr, startY, startX, modalH, modalW, "Select Output Device (WASAPI Exclusive)", ColorRole::BorderActive);

    std::string curDevId = RackAudioEngine::Instance().GetCurrentDeviceId();

    for (size_t i = 0; i < devices.size() && (static_cast<int>(i) < modalH - 4); ++i) {
        int rY = startY + 2 + static_cast<int>(i);
        bool isSel = (static_cast<int>(i) == modalSelectedIndex);
        bool isCurrent = (!curDevId.empty() && devices[i].id == curDevId);

        std::string dName = devices[i].name;
        if (dName.length() > 50) dName = dName.substr(0, 47) + "...";
        if (isCurrent) dName += " (Active)";

        if (isSel) {
            ThemeEngine::Instance().ApplyAttr(stdscr, ColorRole::TextHighlight);
            mvwprintw(stdscr, rY, startX + 3, "> %-60s", dName.c_str());
            ThemeEngine::Instance().RemoveAttr(stdscr, ColorRole::TextHighlight);
        } else {
            ThemeEngine::Instance().ApplyAttr(stdscr, isCurrent ? ColorRole::StatusOk : ColorRole::TextNormal);
            mvwprintw(stdscr, rY, startX + 3, "  %-60s", dName.c_str());
            ThemeEngine::Instance().RemoveAttr(stdscr, isCurrent ? ColorRole::StatusOk : ColorRole::TextNormal);
        }
    }

    ThemeEngine::Instance().ApplyAttr(stdscr, ColorRole::TextDim);
    mvwprintw(stdscr, startY + modalH - 2, startX + 3, "[Enter] Select Device   [Esc] Back");
    ThemeEngine::Instance().RemoveAttr(stdscr, ColorRole::TextDim);
}

void RackTui::RenderSavePresetModal(int width, int height) {
    int modalW = (std::min)(width - 10, 50);
    int modalH = 6;
    int startX = (width - modalW) / 2;
    int startY = (height - modalH) / 2;

    // Clear interior
    for (int y = startY + 1; y < startY + modalH - 1; ++y) {
        for (int x = startX + 1; x < startX + modalW - 1; ++x) {
            mvwaddch(stdscr, y, x, ' ');
        }
    }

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
    curY++; // Blank line
    DrawDevicePanel(curY, w);
    curY++; // Blank line
    DrawRackPanel(curY, w, h);
    DrawStatusLine(h - 2, w);
    DrawHotkeyBar(h - 1, w);

    if (currentModal == ModalType::PresetPicker) {
        RenderPresetModal(w, h);
    } else if (currentModal == ModalType::ThemePicker) {
        RenderThemeModal(w, h);
    } else if (currentModal == ModalType::DacSettings) {
        RenderDacModal(w, h);
    } else if (currentModal == ModalType::DevicePicker) {
        RenderDevicePickerModal(w, h);
    } else if (currentModal == ModalType::SavePresetPrompt) {
        RenderSavePresetModal(w, h);
    }

    wnoutrefresh(stdscr);
    doupdate();
}

