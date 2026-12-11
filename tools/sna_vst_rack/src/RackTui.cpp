#include "RackTui.h"
#include <clocale>
#include <sstream>
#include <iomanip>
#include <algorithm>
#include <ranges>
#include <array>
#include <format>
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
    mousemask(ALL_MOUSE_EVENTS, NULL);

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

    const auto& session = PresetManager::Instance().GetSessionState();
    if (std::abs(session.headroomDb) > 0.01) {
        lastActiveHeadroomDb = session.headroomDb;
    }
    if (!session.oversampling.empty() && session.oversampling != "No Scaling") {
        lastActiveOversamplingMode = session.oversampling;
    }
    if (session.yellowThresholdDb < -0.01) {
        yellowThresholdDb = session.yellowThresholdDb;
    }

    BuildDisplayRows();
    selectedRowIndex = 1;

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

void RackTui::ShowSavedToast() {
    savedToastUntilMs.store(GetTickCount64() + 5000ULL, std::memory_order_relaxed);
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

void RackTui::BuildDisplayRows() {
    cachedDisplayRows.clear();
    cachedDisplayRows.push_back({ .type = RackDisplayRow::Ingress, .pluginIndex = 0 });

    int preOsCount = RackAudioEngine::Instance().GetPreOversamplingCount();
    int preHrCount = RackAudioEngine::Instance().GetPreHeadroomCount();
    auto* chain = RackAudioEngine::Instance().GetVstChain();
    size_t count = chain ? chain->GetPluginCount() : 0;

    bool soxrEmitted = false;
    bool headroomEmitted = false;

    if (preOsCount == 0) {
        cachedDisplayRows.push_back({ .type = RackDisplayRow::Soxr, .pluginIndex = 0 });
        soxrEmitted = true;
        if (preHrCount == 0) {
            cachedDisplayRows.push_back({ .type = RackDisplayRow::Headroom, .pluginIndex = 0 });
            headroomEmitted = true;
        }
    }

    for (size_t i = 0; i < count; ++i) {
        cachedDisplayRows.push_back({ .type = RackDisplayRow::Plugin, .pluginIndex = i });
        if (!soxrEmitted && (static_cast<int>(i + 1) == preOsCount)) {
            cachedDisplayRows.push_back({ .type = RackDisplayRow::Soxr, .pluginIndex = 0 });
            soxrEmitted = true;
            if (preHrCount == preOsCount) {
                cachedDisplayRows.push_back({ .type = RackDisplayRow::Headroom, .pluginIndex = 0 });
                headroomEmitted = true;
            }
        }
        if (!headroomEmitted && preHrCount > 0 && (static_cast<int>(i + 1) == preHrCount)) {
            cachedDisplayRows.push_back({ .type = RackDisplayRow::Headroom, .pluginIndex = 0 });
            headroomEmitted = true;
        }
    }

    if (!soxrEmitted) {
        cachedDisplayRows.push_back({ .type = RackDisplayRow::Soxr, .pluginIndex = 0 });
        soxrEmitted = true;
    }
    if (!headroomEmitted) {
        cachedDisplayRows.push_back({ .type = RackDisplayRow::Headroom, .pluginIndex = 0 });
        headroomEmitted = true;
    }
}

void RackTui::SyncPipelineStagesFromDisplayRows() {
    auto* chain = RackAudioEngine::Instance().GetVstChain();
    size_t pluginCount = chain ? chain->GetPluginCount() : 0;

    int newPreOs = 0;
    bool foundSoxr = false;
    int newPreHr = 0;
    bool foundHr = false;

    size_t pIdx = 0;
    for (auto& row : cachedDisplayRows) {
        if (row.type == RackDisplayRow::Soxr) {
            foundSoxr = true;
        } else if (row.type == RackDisplayRow::Headroom) {
            foundHr = true;
        } else if (row.type == RackDisplayRow::Plugin) {
            row.pluginIndex = pIdx++;
            if (!foundSoxr) newPreOs++;
            if (!foundHr) newPreHr++;
        }
    }

    if (!foundHr || newPreHr >= static_cast<int>(pluginCount)) {
        newPreHr = -1; // Default: end of chain
    }

    RackAudioEngine::Instance().SetPreOversamplingCount(newPreOs);
    RackAudioEngine::Instance().SetPreHeadroomCount(newPreHr);
}

void RackTui::MoveSelectedRowUp() {
    if (selectedRowIndex <= 1 || selectedRowIndex >= static_cast<int>(cachedDisplayRows.size())) return;
    int targetRow = selectedRowIndex - 1;
    if (targetRow < 1) return; // Cannot swap past Ingress (row 0)

    auto& curItem = cachedDisplayRows[selectedRowIndex];
    auto& targetItem = cachedDisplayRows[targetRow];

    auto* chain = RackAudioEngine::Instance().GetVstChain();
    if (curItem.type == RackDisplayRow::Plugin && targetItem.type == RackDisplayRow::Plugin) {
        if (chain) chain->SwapPlugins(curItem.pluginIndex, targetItem.pluginIndex);
    }

    std::swap(cachedDisplayRows[selectedRowIndex], cachedDisplayRows[targetRow]);
    selectedRowIndex = targetRow;
    SyncPipelineStagesFromDisplayRows();
    RackAudioEngine::Instance().SaveActiveChainToSession();
    if (chain) chain->ResetAllMaxPeaks();
    touchwin(stdscr);
    Render();
}

void RackTui::MoveSelectedRowDown() {
    if (selectedRowIndex < 1 || selectedRowIndex + 1 >= static_cast<int>(cachedDisplayRows.size())) return;
    int targetRow = selectedRowIndex + 1;

    auto& curItem = cachedDisplayRows[selectedRowIndex];
    auto& targetItem = cachedDisplayRows[targetRow];

    auto* chain = RackAudioEngine::Instance().GetVstChain();
    if (curItem.type == RackDisplayRow::Plugin && targetItem.type == RackDisplayRow::Plugin) {
        if (chain) chain->SwapPlugins(curItem.pluginIndex, targetItem.pluginIndex);
    }

    std::swap(cachedDisplayRows[selectedRowIndex], cachedDisplayRows[targetRow]);
    selectedRowIndex = targetRow;
    SyncPipelineStagesFromDisplayRows();
    RackAudioEngine::Instance().SaveActiveChainToSession();
    if (chain) chain->ResetAllMaxPeaks();
    touchwin(stdscr);
    Render();
}

void RackTui::ProcessInput(int ch) {
    if (ch == KEY_RESIZE) {
        OnWindowResized();
        return;
    }

    if (ch == KEY_MOUSE) {
        MEVENT event;
        if (nc_getmouse(&event) == OK) {
            // Mouse wheel scroll
            if (event.bstate & BUTTON4_PRESSED) { // Wheel up
                ProcessInput(KEY_UP);
                return;
            } else if (event.bstate & BUTTON5_PRESSED) { // Wheel down
                ProcessInput(KEY_DOWN);
                return;
            }

            // Click on hotkey bar
            for (const auto& r : activeHotkeyRegions) {
                if (event.y == r.y && event.x >= r.xStart && event.x <= r.xEnd) {
                    ProcessInput(r.actionKey);
                    return;
                }
            }

            // In modal
            if (currentModal != ModalType::None) {
                // Click outside modal closes it (like ESC)
                if (modalBoxH > 0 && modalBoxW > 0 &&
                    (event.y < modalBoxStartY || event.y >= modalBoxStartY + modalBoxH ||
                     event.x < modalBoxStartX || event.x >= modalBoxStartX + modalBoxW)) {
                    ProcessInput(27); // ESC
                    return;
                }

                // Click on modal row
                for (const auto& mr : activeModalRowRegions) {
                    if (event.y == mr.first) {
                        modalSelectedIndex = mr.second;
                        if (event.bstate & BUTTON1_DOUBLE_CLICKED) {
                            ProcessInput(10); // Enter
                        }
                        return;
                    }
                }
                return;
            }

            // In main screen
            for (const auto& pr : activeRackRowRegions) {
                if (event.y == pr.first) {
                    selectedRowIndex = pr.second;
                    if (selectedRowIndex >= 0 && selectedRowIndex < static_cast<int>(cachedDisplayRows.size())) {
                        const auto& row = cachedDisplayRows[selectedRowIndex];
                        if (row.type == RackDisplayRow::Plugin) {
                            if (event.x >= activeStateColStart && event.x <= activeStateColEnd) {
                                auto* chain = RackAudioEngine::Instance().GetVstChain();
                                if (chain) {
                                    chain->ToggleBypass(row.pluginIndex);
                                    RackAudioEngine::Instance().SaveActiveChainToSession();
                                }
                            } else if (event.bstate & BUTTON1_DOUBLE_CLICKED) {
                                auto* chain = RackAudioEngine::Instance().GetVstChain();
                                if (chain) chain->ToggleUi(row.pluginIndex);
                            }
                        } else if (row.type == RackDisplayRow::Soxr) {
                            if (event.x >= activeStateColStart && event.x <= activeStateColEnd) {
                                std::string cur = RackAudioEngine::Instance().GetOversamplingMode();
                                RackAudioEngine::Instance().SetOversamplingMode(cur == "No Scaling" ? "Max (Integer Scaling)" : "No Scaling");
                            } else if (event.bstate & BUTTON1_DOUBLE_CLICKED) {
                                ProcessInput(10); // Enter
                            }
                        } else if (row.type == RackDisplayRow::Headroom) {
                            if (event.x >= activeStateColStart && event.x <= activeStateColEnd) {
                                double hr = RackAudioEngine::Instance().GetHeadroomDb();
                                RackAudioEngine::Instance().SetHeadroomDb(hr < -0.01 ? 0.0 : -1.0);
                            } else if (event.bstate & BUTTON1_DOUBLE_CLICKED) {
                                ProcessInput(10); // Enter
                            }
                        }
                    }
                    return;
                }
            }
        }
        return;
    }

    if (currentModal != ModalType::None) {
        if (ch == 27) { // ESC
            if (currentModal == ModalType::DevicePicker) {
                currentModal = ModalType::Settings;
                modalSelectedIndex = 0;
            } else {
                currentModal = ModalType::None;
                modalSelectedIndex = 0;
                textInputBuffer.clear();
            }
            return;
        }

        if (currentModal == ModalType::PresetPicker) {
            auto presets = PresetManager::Instance().GetAvailablePresets();
            if (presets.empty()) {
                currentModal = ModalType::None;
                return;
            }
            if (ch == 27 || ch == 'p' || ch == 'P') { // ESC or p exits
                currentModal = ModalType::None;
            } else if (ch == KEY_LEFT || ch == KEY_UP || ch == '-' || ch == '_') {
                if (modalSelectedIndex > 0) modalSelectedIndex--;
                else modalSelectedIndex = static_cast<int>(presets.size()) - 1;
            } else if (ch == KEY_RIGHT || ch == KEY_DOWN || ch == '+' || ch == '=') {
                if (modalSelectedIndex + 1 < static_cast<int>(presets.size())) modalSelectedIndex++;
                else modalSelectedIndex = 0;
            } else if (ch == 'l' || ch == 'L' || ch == 10 || ch == 13) { // l or Enter loads
                if (modalSelectedIndex >= 0 && modalSelectedIndex < static_cast<int>(presets.size())) {
                    const auto& selPreset = presets[modalSelectedIndex];
                    RackAudioEngine::Instance().GetVstChain()->LoadPreset(selPreset);
                    RackAudioEngine::Instance().SetPreOversamplingCount(selPreset.preOversamplingCount);
                    RackAudioEngine::Instance().SetPreHeadroomCount(selPreset.preHeadroomCount);
                    if (!selPreset.oversampling.empty()) {
                        RackAudioEngine::Instance().SetOversamplingMode(selPreset.oversampling);
                        if (selPreset.oversampling != "No Scaling") {
                            lastActiveOversamplingMode = selPreset.oversampling;
                        }
                    }
                    RackAudioEngine::Instance().SetHeadroomDb(selPreset.headroomDb);
                    if (std::abs(selPreset.headroomDb) > 0.01) {
                        lastActiveHeadroomDb = selPreset.headroomDb;
                    }
                    if (selPreset.yellowThresholdDb < -0.01) {
                        yellowThresholdDb = selPreset.yellowThresholdDb;
                    }
                    RackAudioEngine::Instance().SaveActiveChainToSession();
                    BuildDisplayRows();
                    selectedRowIndex = 1;
                }
                currentModal = ModalType::None;
            } else if (ch == 's' || ch == 'S') {
                currentModal = ModalType::SavePresetPrompt;
                textInputBuffer = "my_custom_preset";
            } else if (ch == 'u' || ch == 'U') { // Overwrite selected preset with current rack
                if (modalSelectedIndex >= 0 && modalSelectedIndex < static_cast<int>(presets.size())) {
                    const auto& selPreset = presets[modalSelectedIndex];
                    auto* chain = RackAudioEngine::Instance().GetVstChain();
                    std::vector<PluginPresetConfig> cfgs = chain ? chain->CapturePluginConfigs() : std::vector<PluginPresetConfig>{};
                    int preOs = RackAudioEngine::Instance().GetPreOversamplingCount();
                    int preHr = RackAudioEngine::Instance().GetPreHeadroomCount();
                    std::string curOs = RackAudioEngine::Instance().GetOversamplingMode();
                    double curHr = RackAudioEngine::Instance().GetHeadroomDb();
                    PresetManager::Instance().OverwritePreset(selPreset.filePath, selPreset.name, cfgs, preOs, preHr, curOs, curHr, yellowThresholdDb);
                    RackAudioEngine::Instance().SaveActiveChainToSession();
                    ShowSavedToast();
                    currentModal = ModalType::None;
                }
            } else if (ch == 'd' || ch == 'D' || ch == KEY_DC) { // Delete selected preset
                if (modalSelectedIndex >= 0 && modalSelectedIndex < static_cast<int>(presets.size())) {
                    confirmAction = ConfirmAction::DeletePreset;
                    confirmTargetName = presets[modalSelectedIndex].name;
                    confirmTargetPath = presets[modalSelectedIndex].filePath;
                    currentModal = ModalType::ConfirmDeletePrompt;
                }
            }
            return;
        } else if (currentModal == ModalType::PluginManager) {
            if (ch == 27) { // ESC exits
                currentModal = ModalType::None;
            } else if (ch == KEY_UP) {
                if (selectedRowIndex > 1) selectedRowIndex--;
            } else if (ch == KEY_DOWN) {
                if (selectedRowIndex + 1 < static_cast<int>(cachedDisplayRows.size())) selectedRowIndex++;
            } else if (ch == 'e' || ch == 'E') {
                if (selectedRowIndex >= 1 && selectedRowIndex < static_cast<int>(cachedDisplayRows.size())) {
                    const auto& row = cachedDisplayRows[selectedRowIndex];
                    if (row.type == RackDisplayRow::Plugin) {
                        auto* chain = RackAudioEngine::Instance().GetVstChain();
                        auto* p = chain ? chain->GetPlugin(row.pluginIndex) : nullptr;
                        if (p) {
                            currentModal = ModalType::EditWindowName;
                            editingPluginIndex = row.pluginIndex;
                            editingOriginalTitle = p->GetWindowTitle();
                            textInputBuffer = editingOriginalTitle;
                        }
                    }
                }
            } else if (ch == 'a' || ch == 'A') {
                cachedInstalledPlugins = PresetManager::Instance().ScanInstalledPlugins();
                textInputBuffer.clear();
                currentModal = ModalType::AddPluginPicker;
                modalSelectedIndex = 0;
            } else if (ch == 'd' || ch == 'D' || ch == KEY_DC) {
                if (selectedRowIndex >= 1 && selectedRowIndex < static_cast<int>(cachedDisplayRows.size())) {
                    const auto& row = cachedDisplayRows[selectedRowIndex];
                    if (row.type == RackDisplayRow::Plugin) {
                        auto* chain = RackAudioEngine::Instance().GetVstChain();
                        auto* p = chain ? chain->GetPlugin(row.pluginIndex) : nullptr;
                        if (p) {
                            confirmAction = ConfirmAction::RemovePlugin;
                            confirmTargetName = p->GetWindowTitle();
                            confirmTargetPluginIndex = row.pluginIndex;
                            currentModal = ModalType::ConfirmDeletePrompt;
                        }
                    }
                }
            }
            return;
        } else if (currentModal == ModalType::EditWindowName) {
            auto* chain = RackAudioEngine::Instance().GetVstChain();
            auto* p = chain ? chain->GetPlugin(editingPluginIndex) : nullptr;
            if (ch == 27) { // ESC cancel
                if (p) {
                    p->SetWindowTitle(editingOriginalTitle);
                }
                currentModal = ModalType::PluginManager;
                textInputBuffer.clear();
            } else if (ch == 10 || ch == 13) { // Enter confirm
                if (p) {
                    p->SetWindowTitle(textInputBuffer);
                }
                RackAudioEngine::Instance().SaveActiveChainToSession();
                currentModal = ModalType::PluginManager;
                textInputBuffer.clear();
            } else if (ch == KEY_BACKSPACE || ch == 8 || ch == 127) {
                if (!textInputBuffer.empty()) {
                    textInputBuffer.pop_back();
                    if (p) {
                        p->SetWindowTitle(textInputBuffer);
                    }
                }
            } else if (ch >= 32 && ch <= 126) {
                if (textInputBuffer.length() < 64) {
                    textInputBuffer.push_back(static_cast<char>(ch));
                    if (p) {
                        p->SetWindowTitle(textInputBuffer);
                    }
                }
            }
            return;
        } else if (currentModal == ModalType::ThemePicker) {
            auto themes = ThemeEngine::Instance().GetAvailableThemes();
            if (ch == KEY_UP) {
                if (modalSelectedIndex > 0) modalSelectedIndex--;
            } else if (ch == KEY_DOWN) {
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
        } else if (currentModal == ModalType::Settings) {
            std::vector<std::string> qModes = { "Very High", "High", "Medium", "Low" };
            std::vector<double> bufOptions = { 1.0, 2.0, 5.0, 10.0, 15.0, 20.0, 30.0, 50.0 };
            std::vector<int> settlingOptions = { 0, 50, 100, 200, 300, 500, 1000 };
            std::vector<int> blockSizeOptions = { 0, 256, 512, 1024, 2048, 4096 };
            auto themes = ThemeEngine::Instance().GetAvailableThemes();

            const int kTotalSettingsRows = 7;
            if (ch == KEY_UP) {
                if (modalSelectedIndex > 0) modalSelectedIndex--;
            } else if (ch == KEY_DOWN) {
                if (modalSelectedIndex < kTotalSettingsRows - 1) modalSelectedIndex++;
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
            } else if (modalSelectedIndex == 2) {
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
            } else if (modalSelectedIndex == 3) {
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
            } else if (modalSelectedIndex == 4) {
                // VST Block Size
                int cur = PresetManager::Instance().GetSessionState().vstBlockSize;
                if (cur < 0) cur = 0;
                auto it = std::find(blockSizeOptions.begin(), blockSizeOptions.end(), cur);
                int idx = (it != blockSizeOptions.end()) ? static_cast<int>(std::distance(blockSizeOptions.begin(), it)) : 0;
                if (ch == 10 || ch == 13 || ch == ' ' || ch == KEY_RIGHT || ch == '+' || ch == '=') {
                    idx = (idx + 1) % static_cast<int>(blockSizeOptions.size());
                    PresetManager::Instance().GetSessionState().vstBlockSize = blockSizeOptions[idx];
                    PresetManager::Instance().SaveSessionState();
                } else if (ch == KEY_LEFT || ch == '-' || ch == '_') {
                    idx = (idx - 1 + static_cast<int>(blockSizeOptions.size())) % static_cast<int>(blockSizeOptions.size());
                    PresetManager::Instance().GetSessionState().vstBlockSize = blockSizeOptions[idx];
                    PresetManager::Instance().SaveSessionState();
                }
            } else if (modalSelectedIndex == 5) {
                // Theme
                std::string cur = ThemeEngine::Instance().GetCurrentThemeName();
                auto it = std::find(themes.begin(), themes.end(), cur);
                int idx = (it != themes.end()) ? static_cast<int>(std::distance(themes.begin(), it)) : 0;
                if (ch == 10 || ch == 13 || ch == ' ' || ch == KEY_RIGHT || ch == '+' || ch == '=') {
                    idx = (idx + 1) % static_cast<int>(themes.size());
                    ThemeEngine::Instance().SetTheme(themes[idx]);
                    PresetManager::Instance().GetSessionState().theme = themes[idx];
                    PresetManager::Instance().SaveSessionState();
                } else if (ch == KEY_LEFT || ch == '-' || ch == '_') {
                    idx = (idx - 1 + static_cast<int>(themes.size())) % static_cast<int>(themes.size());
                    ThemeEngine::Instance().SetTheme(themes[idx]);
                    PresetManager::Instance().GetSessionState().theme = themes[idx];
                    PresetManager::Instance().SaveSessionState();
                }
            } else if (modalSelectedIndex == 6) {
                // Yellow Meter Zone
                std::vector<double> yellowOptions = { -3.0, -4.0, -4.5, -6.0, -8.0, -10.0, -12.0 };
                double cur = yellowThresholdDb;
                int idx = 0;
                double bestDiff = 9999.0;
                for (size_t i = 0; i < yellowOptions.size(); ++i) {
                    double d = std::abs(yellowOptions[i] - cur);
                    if (d < bestDiff) { bestDiff = d; idx = static_cast<int>(i); }
                }
                if (ch == KEY_RIGHT || ch == '+' || ch == '=') {
                    idx = (idx + 1) % static_cast<int>(yellowOptions.size());
                    yellowThresholdDb = yellowOptions[idx];
                    PresetManager::Instance().GetSessionState().yellowThresholdDb = yellowThresholdDb;
                    PresetManager::Instance().SaveSessionState();
                } else if (ch == KEY_LEFT || ch == '-' || ch == '_') {
                    idx = (idx - 1 + static_cast<int>(yellowOptions.size())) % static_cast<int>(yellowOptions.size());
                    yellowThresholdDb = yellowOptions[idx];
                    PresetManager::Instance().GetSessionState().yellowThresholdDb = yellowThresholdDb;
                    PresetManager::Instance().SaveSessionState();
                } else if (ch == 10 || ch == 13 || ch == ' ' || ch == 'c' || ch == 'C') {
                    currentModal = ModalType::NumericInputPrompt;
                    numericInputTarget = NumericInputTarget::YellowThreshold;
                    textInputBuffer = std::format("{:.1f}", yellowThresholdDb);
                }
            }
            return;
        } else if (currentModal == ModalType::DevicePicker) {
            auto devices = RackAudioEngine::Instance().GetAvailableOutputDevices();
            if (ch == KEY_UP) {
                if (modalSelectedIndex > 0) modalSelectedIndex--;
            } else if (ch == KEY_DOWN) {
                if (modalSelectedIndex + 1 < static_cast<int>(devices.size())) modalSelectedIndex++;
            } else if (ch == 10 || ch == 13 || ch == ' ') {
                if (modalSelectedIndex >= 0 && modalSelectedIndex < static_cast<int>(devices.size())) {
                    RackAudioEngine::Instance().SetDacDeviceId(devices[modalSelectedIndex].id);
                }
                currentModal = ModalType::Settings;
                modalSelectedIndex = 0;
            }
            return;
        } else if (currentModal == ModalType::SavePresetPrompt) {
            if (ch == 10 || ch == 13) {
                if (!textInputBuffer.empty()) {
                    auto* chain = RackAudioEngine::Instance().GetVstChain();
                    std::vector<PluginPresetConfig> cfgs = chain ? chain->CapturePluginConfigs() : std::vector<PluginPresetConfig>{};
                    int preOs = RackAudioEngine::Instance().GetPreOversamplingCount();
                    int preHr = RackAudioEngine::Instance().GetPreHeadroomCount();
                    std::string curOs = RackAudioEngine::Instance().GetOversamplingMode();
                    double curHr = RackAudioEngine::Instance().GetHeadroomDb();
                    PresetManager::Instance().SaveCurrentAsPreset(textInputBuffer, cfgs, preOs, preHr, curOs, curHr, yellowThresholdDb);
                    RackAudioEngine::Instance().SaveActiveChainToSession();
                    ShowSavedToast();
                }
                currentModal = ModalType::None;
                textInputBuffer.clear();
            } else if (ch == KEY_BACKSPACE || ch == 8 || ch == 127) {
                if (!textInputBuffer.empty()) textInputBuffer.pop_back();
            } else if (ch >= 32 && ch <= 126) {
                textInputBuffer.push_back(static_cast<char>(ch));
            }
            return;
        } else if (currentModal == ModalType::SoxrPicker) {
            std::vector<std::string> osModes = {
                "No Scaling", "2x", "4x", "8x", "16x", "32x", "Max (Integer Scaling)", "Max (Highest Supported)"
            };
            if (ch == KEY_UP) {
                if (modalSelectedIndex > 0) modalSelectedIndex--;
            } else if (ch == KEY_DOWN) {
                if (modalSelectedIndex + 1 < static_cast<int>(osModes.size())) modalSelectedIndex++;
            } else if (ch == 10 || ch == 13 || ch == ' ') {
                if (modalSelectedIndex >= 0 && modalSelectedIndex < static_cast<int>(osModes.size())) {
                    RackAudioEngine::Instance().SetOversamplingMode(osModes[modalSelectedIndex]);
                    if (osModes[modalSelectedIndex] != "No Scaling") {
                        lastActiveOversamplingMode = osModes[modalSelectedIndex];
                    }
                }
                currentModal = ModalType::None;
            }
            return;
        } else if (currentModal == ModalType::HeadroomPicker) {
            std::vector<double> headroomOptions = { 0.0, -0.5, -1.0, -1.5, -2.0, -3.0, -4.0, -6.0, -12.0 };
            int totalHeadroomItems = static_cast<int>(headroomOptions.size()) + 1;
            if (ch == 27) { // ESC
                currentModal = ModalType::None;
            } else if (ch == KEY_UP) {
                if (modalSelectedIndex > 0) modalSelectedIndex--;
            } else if (ch == KEY_DOWN) {
                if (modalSelectedIndex + 1 < totalHeadroomItems) modalSelectedIndex++;
            } else if (ch == 'c' || ch == 'C') {
                currentModal = ModalType::NumericInputPrompt;
                numericInputTarget = NumericInputTarget::HeadroomGain;
                textInputBuffer = std::format("{:.1f}", RackAudioEngine::Instance().GetHeadroomDb());
            } else if (ch == 10 || ch == 13 || ch == ' ') {
                if (modalSelectedIndex >= 0 && modalSelectedIndex < static_cast<int>(headroomOptions.size())) {
                    RackAudioEngine::Instance().SetHeadroomDb(headroomOptions[modalSelectedIndex]);
                    if (std::abs(headroomOptions[modalSelectedIndex]) > 0.01) {
                        lastActiveHeadroomDb = headroomOptions[modalSelectedIndex];
                    }
                    currentModal = ModalType::None;
                } else if (modalSelectedIndex == static_cast<int>(headroomOptions.size())) {
                    currentModal = ModalType::NumericInputPrompt;
                    numericInputTarget = NumericInputTarget::HeadroomGain;
                    textInputBuffer = std::format("{:.1f}", RackAudioEngine::Instance().GetHeadroomDb());
                }
            }
            return;
        } else if (currentModal == ModalType::LogViewer) {
            if (ch == KEY_UP) {
                if (logScrollOffset < logMaxScroll) logScrollOffset++;
            } else if (ch == KEY_DOWN) {
                if (logScrollOffset > 0) logScrollOffset--;
            } else if (ch == KEY_PPAGE) { // Page up
                logScrollOffset = (std::min)(logMaxScroll, logScrollOffset + 10);
            } else if (ch == KEY_NPAGE) { // Page down
                logScrollOffset = (std::max)(0, logScrollOffset - 10);
            } else if (ch == KEY_HOME) {
                logScrollOffset = logMaxScroll;
            } else if (ch == KEY_END) {
                logScrollOffset = 0;
            } else if (ch == 'c' || ch == 'C') {
                ClearLogs();
                logScrollOffset = 0;
                logMaxScroll = 0;
            } else if (ch == 27 || ch == '`' || ch == '~' || ch == 10 || ch == 13) {
                currentModal = ModalType::None;
            }
            return;
        } else if (currentModal == ModalType::AddPluginPicker) {
            auto getFiltered = [&]() {
                std::vector<const InstalledPluginInfo*> res;
                if (textInputBuffer.empty()) {
                    for (const auto& p : cachedInstalledPlugins) res.push_back(&p);
                    return res;
                }
                std::string needle = textInputBuffer;
                for (char& c : needle) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
                for (const auto& p : cachedInstalledPlugins) {
                    std::string hayName = p.name;
                    for (char& c : hayName) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
                    std::string hayPath = p.path;
                    for (char& c : hayPath) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
                    if (hayName.find(needle) != std::string::npos || hayPath.find(needle) != std::string::npos) {
                        res.push_back(&p);
                    }
                }
                return res;
            };
            auto filtered = getFiltered();
            int count = static_cast<int>(filtered.size());

            if (ch == KEY_UP) {
                if (modalSelectedIndex > 0) modalSelectedIndex--;
            } else if (ch == KEY_DOWN) {
                if (modalSelectedIndex + 1 < count) modalSelectedIndex++;
            } else if (ch == KEY_PPAGE) {
                modalSelectedIndex = (std::max)(0, modalSelectedIndex - 10);
            } else if (ch == KEY_NPAGE) {
                if (count > 0) modalSelectedIndex = (std::min)(count - 1, modalSelectedIndex + 10);
            } else if (ch == KEY_BACKSPACE || ch == 8 || ch == 127) {
                if (!textInputBuffer.empty()) {
                    textInputBuffer.pop_back();
                    modalSelectedIndex = 0;
                }
            } else if (ch >= 32 && ch <= 126) {
                if (textInputBuffer.length() < 48) {
                    textInputBuffer.push_back(static_cast<char>(ch));
                    modalSelectedIndex = 0;
                }
            } else if (ch == 10 || ch == 13) { // Enter to add
                if (modalSelectedIndex >= 0 && modalSelectedIndex < count) {
                    const auto* pluginInfo = filtered[modalSelectedIndex];
                    auto* chain = RackAudioEngine::Instance().GetVstChain();
                    if (chain) {
                        size_t insertIdx = (std::numeric_limits<size_t>::max)();
                        if (selectedRowIndex >= 1 && selectedRowIndex < static_cast<int>(cachedDisplayRows.size())) {
                            const auto& curRow = cachedDisplayRows[selectedRowIndex];
                            if (curRow.type == RackDisplayRow::Plugin) {
                                insertIdx = curRow.pluginIndex + 1;
                            }
                        }
                        chain->AddPlugin(pluginInfo->path, pluginInfo->name, insertIdx);
                        BuildDisplayRows();
                        RackAudioEngine::Instance().SaveActiveChainToSession();
                    }
                }
                textInputBuffer.clear();
                currentModal = ModalType::None;
            }
            return;
        } else if (currentModal == ModalType::ConfirmDeletePrompt) {
            if (ch == 'y' || ch == 'Y' || ch == 10 || ch == 13) {
                if (confirmAction == ConfirmAction::DeletePreset) {
                    PresetManager::Instance().DeletePreset(confirmTargetPath);
                } else if (confirmAction == ConfirmAction::RemovePlugin) {
                    auto* chain = RackAudioEngine::Instance().GetVstChain();
                    if (chain) {
                        chain->RemovePlugin(confirmTargetPluginIndex);
                        BuildDisplayRows();
                        RackAudioEngine::Instance().SaveActiveChainToSession();
                        if (selectedRowIndex >= static_cast<int>(cachedDisplayRows.size()) && selectedRowIndex > 1) {
                            selectedRowIndex--;
                        }
                    }
                }
                currentModal = ModalType::None;
                confirmAction = ConfirmAction::None;
            } else if (ch == 'n' || ch == 'N' || ch == 27) {
                currentModal = ModalType::None;
                confirmAction = ConfirmAction::None;
            }
            return;
        } else if (currentModal == ModalType::NumericInputPrompt) {
            if (ch == 27) { // ESC
                currentModal = (numericInputTarget == NumericInputTarget::YellowThreshold) ? ModalType::Settings : ModalType::HeadroomPicker;
                textInputBuffer.clear();
            } else if (ch == 10 || ch == 13) {
                try {
                    std::string clean = textInputBuffer;
                    size_t p = clean.find("dB");
                    if (p == std::string::npos) p = clean.find("db");
                    if (p != std::string::npos) clean = clean.substr(0, p);
                    while (!clean.empty() && isspace(clean.back())) clean.pop_back();
                    while (!clean.empty() && isspace(clean.front())) clean.erase(clean.begin());

                    if (!clean.empty()) {
                        double val = std::stod(clean);
                        if (val > 0.0) val = -val;

                        if (numericInputTarget == NumericInputTarget::HeadroomGain) {
                            val = std::clamp(val, -24.0, 0.0);
                            RackAudioEngine::Instance().SetHeadroomDb(val);
                            if (std::abs(val) > 0.01) {
                                lastActiveHeadroomDb = val;
                            }
                        } else if (numericInputTarget == NumericInputTarget::YellowThreshold) {
                            val = std::clamp(val, -24.0, -1.0);
                            yellowThresholdDb = val;
                            PresetManager::Instance().GetSessionState().yellowThresholdDb = val;
                            PresetManager::Instance().SaveSessionState();
                        }
                    }
                } catch (...) {
                }
                currentModal = ModalType::None;
                textInputBuffer.clear();
            } else if (ch == KEY_BACKSPACE || ch == 8 || ch == 127) {
                if (!textInputBuffer.empty()) textInputBuffer.pop_back();
            } else if ((ch >= '0' && ch <= '9') || ch == '-' || ch == '.' || ch == 'd' || ch == 'B' || ch == 'b' || ch == ' ') {
                if (textInputBuffer.length() < 20) {
                    textInputBuffer.push_back(static_cast<char>(ch));
                }
            }
            return;
        }
    }

    auto* chain = RackAudioEngine::Instance().GetVstChain();

    if (ch == 'q' || ch == 'Q' || ch == 17) { // 17 = Ctrl+Q
        isRunning.store(false);
    } else if (ch == KEY_UP) {
        if (selectedRowIndex > 1) selectedRowIndex--;
    } else if (ch == KEY_DOWN) {
        if (selectedRowIndex + 1 < static_cast<int>(cachedDisplayRows.size())) selectedRowIndex++;
    } else if (ch == ' ') {
        if (selectedRowIndex >= 1 && selectedRowIndex < static_cast<int>(cachedDisplayRows.size())) {
            const auto& row = cachedDisplayRows[selectedRowIndex];
            if (row.type == RackDisplayRow::Plugin) {
                if (chain) {
                    chain->ToggleBypass(row.pluginIndex);
                    RackAudioEngine::Instance().SaveActiveChainToSession();
                }
            } else if (row.type == RackDisplayRow::Soxr) {
                std::string cur = RackAudioEngine::Instance().GetOversamplingMode();
                if (cur != "No Scaling") {
                    lastActiveOversamplingMode = cur;
                    RackAudioEngine::Instance().SetOversamplingMode("No Scaling");
                } else {
                    std::string restoreMode = (!lastActiveOversamplingMode.empty() && lastActiveOversamplingMode != "No Scaling") ? lastActiveOversamplingMode : "Max (Integer Scaling)";
                    RackAudioEngine::Instance().SetOversamplingMode(restoreMode);
                }
            } else if (row.type == RackDisplayRow::Headroom) {
                double hr = RackAudioEngine::Instance().GetHeadroomDb();
                if (std::abs(hr) > 0.01) {
                    lastActiveHeadroomDb = hr;
                    RackAudioEngine::Instance().SetHeadroomDb(0.0);
                } else {
                    double restoreDb = (std::abs(lastActiveHeadroomDb) > 0.01) ? lastActiveHeadroomDb : -1.0;
                    RackAudioEngine::Instance().SetHeadroomDb(restoreDb);
                }
            }
        }
    } else if (ch == 10 || ch == 13) { // Enter
        if (selectedRowIndex >= 1 && selectedRowIndex < static_cast<int>(cachedDisplayRows.size())) {
            const auto& row = cachedDisplayRows[selectedRowIndex];
            if (row.type == RackDisplayRow::Plugin && chain) {
                chain->ToggleUi(row.pluginIndex);
            } else if (row.type == RackDisplayRow::Soxr) {
                currentModal = ModalType::SoxrPicker;
                std::vector<std::string> osModes = {
                    "No Scaling", "2x", "4x", "8x", "16x", "32x", "Max (Integer Scaling)", "Max (Highest Supported)"
                };
                std::string cur = RackAudioEngine::Instance().GetOversamplingMode();
                auto it = std::find(osModes.begin(), osModes.end(), cur);
                modalSelectedIndex = (it != osModes.end()) ? static_cast<int>(std::distance(osModes.begin(), it)) : 0;
            } else if (row.type == RackDisplayRow::Headroom) {
                currentModal = ModalType::HeadroomPicker;
                std::vector<double> headroomOptions = { 0.0, -0.5, -1.0, -1.5, -2.0, -3.0, -4.0, -6.0, -12.0 };
                double cur = RackAudioEngine::Instance().GetHeadroomDb();
                modalSelectedIndex = 0;
                double bestDiff = 9999.0;
                for (size_t i = 0; i < headroomOptions.size(); ++i) {
                    double d = std::abs(headroomOptions[i] - cur);
                    if (d < bestDiff) { bestDiff = d; modalSelectedIndex = static_cast<int>(i); }
                }
            }
        }
    } else if (ch == CTL_UP || ch == CTL_PAD8 || ch == '+' || ch == '=') {
        MoveSelectedRowUp();
    } else if (ch == CTL_DOWN || ch == CTL_PAD2 || ch == '-' || ch == '_') {
        MoveSelectedRowDown();
    } else if (ch == 'e' || ch == 'E') {
        currentModal = ModalType::PluginManager;
    } else if (ch == 'p' || ch == 'P') {
        currentModal = ModalType::PresetPicker;
        auto presets = PresetManager::Instance().GetAvailablePresets();
        modalSelectedIndex = 0;
        auto* chain = RackAudioEngine::Instance().GetVstChain();
        std::string curName = chain ? chain->GetCurrentPresetName() : "";
        for (size_t i = 0; i < presets.size(); ++i) {
            if (presets[i].name == curName) {
                modalSelectedIndex = static_cast<int>(i);
                break;
            }
        }
    } else if (ch == 's' || ch == 'S') {
        currentModal = ModalType::Settings;
        modalSelectedIndex = 0;
    } else if (ch == '`' || ch == '~') { // Backtick like musikcube console
        currentModal = ModalType::LogViewer;
        logScrollOffset = 0;
    } else if (ch == 'r' || ch == 'R') {
        if (chain) chain->ResetAllMaxPeaks();
        touchwin(stdscr);
        Render();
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

void RackTui::FillModalBackground(int startY, int startX, int h, int w) {
    ThemeEngine::Instance().ApplyAttr(stdscr, ColorRole::TextNormal);
    for (int y = startY; y < startY + h; ++y) {
        for (int x = startX; x < startX + w; ++x) {
            mvwaddch(stdscr, y, x, ' ');
        }
    }
    ThemeEngine::Instance().RemoveAttr(stdscr, ColorRole::TextNormal);
}

void RackTui::DrawMeter(WINDOW* win, int y, int x, int nominalWidth, int ispWidth, float peakDb, float rmsDb, float ispDb, float peakHoldDb, bool isSelected) {
    if (nominalWidth < 4) nominalWidth = 4;
    if (ispWidth < 2) ispWidth = 2;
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
    mvwaddwstr(win, y, x, L"\u2502");
    ThemeEngine::Instance().RemoveAttr(win, ColorRole::Border);

    // Draw nominal zone: RMS = solid, Peak = shaded, remainder = space
    for (int i = 0; i < nominalWidth; ++i) {
        float cellDb = dbMin + (static_cast<float>(i) / nominalWidth) * (dbMax - dbMin);
        ColorRole colRole = (cellDb >= static_cast<float>(yellowThresholdDb)) ? ColorRole::MeterWarm : ColorRole::MeterNominal;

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
    waddwstr(win, L" \u2502 ");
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
    waddwstr(win, L"\u2502");
    ThemeEngine::Instance().RemoveAttr(win, ColorRole::Border);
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
    activeRackRowRegions.clear();

    auto* chain = RackAudioEngine::Instance().GetVstChain();
    std::string presetName = chain ? chain->GetCurrentPresetName() : "No Preset";
    if (presetName.empty()) presetName = "iem_mastering.toml";

    int panelH = height - curY - 3;
    if (panelH < 6) panelH = 6;
    int panelW = width - 2;
    int endX = panelW - 1;

    ColorRole borderRole = ColorRole::Border;
    std::string titleStr = "active rack: [" + presetName + "]";
    std::string presetHighlightSuffix;

    if (currentModal == ModalType::PluginManager) {
        borderRole = ColorRole::StatusWarning;
        titleStr = "active rack: [" + presetName + "] (plugin mode)";
    } else if (currentModal == ModalType::EditWindowName) {
        borderRole = ColorRole::StatusWarning;
        titleStr = "active rack: [" + presetName + "] (edit window name)";
    } else if (currentModal == ModalType::PresetPicker) {
        borderRole = ColorRole::Border;
        auto presets = PresetManager::Instance().GetAvailablePresets();
        std::string candName = presetName;
        if (!presets.empty()) {
            int idx = std::clamp(modalSelectedIndex, 0, static_cast<int>(presets.size()) - 1);
            candName = presets[idx].name;
        }
        titleStr = "active rack:";
        presetHighlightSuffix = "[ < " + candName + " > ] (preset mode) ";
    }

    DrawBox(stdscr, curY, 1, panelH, panelW, titleStr, borderRole);
    if (!presetHighlightSuffix.empty()) {
        int hlX = 1 + 3 + 1 + static_cast<int>(titleStr.length()) + 1;
        int maxHlLen = (1 + panelW - 3) - hlX;
        if (maxHlLen > 0) {
            ThemeEngine::Instance().ApplyAttr(stdscr, ColorRole::BorderActive);
            mvwaddnstr(stdscr, curY, hlX, presetHighlightSuffix.c_str(), maxHlLen);
            ThemeEngine::Instance().RemoveAttr(stdscr, ColorRole::BorderActive);
        }
    } else if (currentModal == ModalType::None && GetTickCount64() < savedToastUntilMs.load(std::memory_order_relaxed)) {
        // "[Preset name]<space><─><─><─><space>Saved<space><─>..."
        int toastX = 1 + 3 + 1 + static_cast<int>(titleStr.length()) + 1 + 3;
        int maxToastLen = (1 + panelW - 3) - toastX;
        if (maxToastLen >= 7) {
            ThemeEngine::Instance().ApplyAttr(stdscr, ColorRole::StatusOk);
            mvwaddnstr(stdscr, curY, toastX, " Saved ", maxToastLen);
            ThemeEngine::Instance().RemoveAttr(stdscr, ColorRole::StatusOk);
        }
    }

    // Dynamic grid layout with exact alignment:
    // colMarker = 2 (2 chars: "> " or "  ")
    // colIdx    = 4 (2 chars: "%2zu", " -", " #") -> character sits at col 5!
    // colState  = 8 (5 chars: "[ON ]", "[BYP]", "[OFF]", "[---]", "STATE")
    int colMarker = 2;
    int colIdx = 4;
    int colState = 8;
    activeStateColStart = colState;
    activeStateColEnd = colState + 4;

    int colName = colState + 5 + 2; // = 15
    int nameWidth = std::clamp(24 + (width - 98) / 4, 24, 36);

    int colPeak = colName + nameWidth + 2;
    int colRms = colPeak + 8 + 2;
    int colMeter = colRms + 8 + 2;
    int colMax = endX - 11; // 8 chars for max peak + 2 spaces margin before border

    int totalMeterWidth = (colMax - 2) - colMeter;
    if (totalMeterWidth < 14) totalMeterWidth = 14;

    int nominalWidth = ((totalMeterWidth - 5) * 4) / 5;
    int ispWidth = totalMeterWidth - 5 - nominalWidth;
    int meterDividerX = colMeter + 1 + nominalWidth + 1;

    // Table Header aligned mathematically with columns
    mvwprintw(stdscr, curY + 1, 2, "%*s", panelW - 3, "");
    ThemeEngine::Instance().ApplyAttr(stdscr, ColorRole::TextDim);
    mvwprintw(stdscr, curY + 1, colIdx, " #");
    mvwprintw(stdscr, curY + 1, colState, "STATE");
    mvwprintw(stdscr, curY + 1, colName, "PLUGIN NAME");
    mvwprintw(stdscr, curY + 1, colPeak, "PEAK");
    mvwprintw(stdscr, curY + 1, colRms, "RMS");
    mvwprintw(stdscr, curY + 1, colMeter, "LEVEL METER");
    std::wstring threshBuf;
    if (std::abs(yellowThresholdDb - std::round(yellowThresholdDb)) < 0.05) {
        threshBuf = std::format(L"{:.0f}dB", yellowThresholdDb);
    } else {
        threshBuf = std::format(L"{:.1f}dB", yellowThresholdDb);
    }
    std::wstring hStr = std::format(L"( {} \u2502 0dB \u2502 ISP )", threshBuf);
    size_t secondDiv = hStr.rfind(L'\u2502');
    int hX = (secondDiv != std::wstring::npos) ? (meterDividerX - static_cast<int>(secondDiv)) : (meterDividerX - 7);
    if (hX > colMeter + 11 && (hX + static_cast<int>(hStr.length())) < colMax) {
        mvwaddwstr(stdscr, curY + 1, hX, hStr.c_str());
    } else if (meterDividerX - 6 > colMeter + 11 && meterDividerX + 7 < colMax) {
        mvwaddwstr(stdscr, curY + 1, meterDividerX - 6, L"( 0dB \u2502 ISP )");
    }
    mvwprintw(stdscr, curY + 1, colMax, "MAX PEAK");
    ThemeEngine::Instance().RemoveAttr(stdscr, ColorRole::TextDim);

    // Keep cachedDisplayRows up to date
    size_t pluginCountInChain = chain ? chain->GetPluginCount() : 0;
    size_t pluginsInRows = 0;
    for (const auto& r : cachedDisplayRows) {
        if (r.type == RackDisplayRow::Plugin) pluginsInRows++;
    }
    if (cachedDisplayRows.empty() || pluginsInRows != pluginCountInChain) {
        BuildDisplayRows();
    }

    int rowY = curY + 2;
    for (auto [r, dRow] : std::views::enumerate(cachedDisplayRows)) {
        if (rowY >= curY + panelH - 1) break;

        touchline(stdscr, rowY, 1);

        // Clear row content between borders
        mvwprintw(stdscr, rowY, 2, "%*s", panelW - 3, "");

        activeRackRowRegions.push_back({ rowY, static_cast<int>(r) });
        bool isSel = (static_cast<int>(r) == selectedRowIndex);

        if (dRow.type == RackDisplayRow::Plugin) {
            size_t i = dRow.pluginIndex;
            auto* plugin = chain ? chain->GetPlugin(i) : nullptr;
            if (!plugin) {
                ++rowY;
                continue;
            }

            // 1. Marker and Index (Orange index when plugin UI window is open)
            ColorRole markerRole = isSel ? ColorRole::TextHighlight : ColorRole::TextDim;
            ThemeEngine::Instance().ApplyAttr(stdscr, markerRole);
            mvwprintw(stdscr, rowY, colMarker, isSel ? "> " : "  ");
            ThemeEngine::Instance().RemoveAttr(stdscr, markerRole);

            ColorRole idxRole = plugin->GetShowUi() ? ColorRole::MeterWarm : markerRole;
            ThemeEngine::Instance().ApplyAttr(stdscr, idxRole);
            mvwprintw(stdscr, rowY, colIdx, "%2zu", i + 1);
            ThemeEngine::Instance().RemoveAttr(stdscr, idxRole);

            // 2. State: [ON ], [BYP], [OFF]
            bool loaded = plugin->IsLoaded();
            bool bypassed = plugin->IsBypassed();
            if (!loaded) {
                ThemeEngine::Instance().ApplyAttr(stdscr, ColorRole::StatusWarning);
                mvwprintw(stdscr, rowY, colState, "[OFF]");
                ThemeEngine::Instance().RemoveAttr(stdscr, ColorRole::StatusWarning);
            } else if (bypassed) {
                ThemeEngine::Instance().ApplyAttr(stdscr, ColorRole::StatusBypass);
                mvwprintw(stdscr, rowY, colState, "[BYP]");
                ThemeEngine::Instance().RemoveAttr(stdscr, ColorRole::StatusBypass);
            } else {
                ThemeEngine::Instance().ApplyAttr(stdscr, ColorRole::StatusOk);
                mvwprintw(stdscr, rowY, colState, "[ON ]");
                ThemeEngine::Instance().RemoveAttr(stdscr, ColorRole::StatusOk);
            }

            // 3. Plugin Name
            std::string title = plugin->GetWindowTitle();
            bool isEditingThis = (currentModal == ModalType::EditWindowName && isSel);
            if (isEditingThis) {
                title = textInputBuffer + "_";
            }
            if (static_cast<int>(title.length()) > nameWidth) {
                if (isEditingThis) {
                    title = "..." + title.substr(title.length() - nameWidth + 3);
                } else {
                    title = title.substr(0, nameWidth - 3) + "...";
                }
            }
            ColorRole nameRole = isSel ? ColorRole::TextHighlight : ColorRole::TextNormal;
            ThemeEngine::Instance().ApplyAttr(stdscr, nameRole);
            mvwprintw(stdscr, rowY, colName, "%-*s", nameWidth, title.c_str());
            ThemeEngine::Instance().RemoveAttr(stdscr, nameRole);

            // 4. Telemetry: Peak, RMS, Max Peak
            const auto& tele = plugin->GetTelemetry();
            float peak = tele.peakDb.load(std::memory_order_relaxed);
            float rms = tele.rmsDb.load(std::memory_order_relaxed);
            float isp = tele.truePeakIspDb.load(std::memory_order_relaxed);
            float hold = tele.peakHoldDb.load(std::memory_order_relaxed);
            float maxPeak = tele.maxPeakDb.load(std::memory_order_relaxed);

            std::string peakBuf = (peak > -144.0f) ? std::format("{:+5.1f} dB", peak) : " ....   ";
            std::string rmsBuf = (rms > -144.0f) ? std::format("{:+5.1f} dB", rms) : " ....   ";
            std::string maxBuf = (maxPeak > -144.0f) ? std::format("{:+5.1f} dB", maxPeak) : " ....   ";

            ThemeEngine::Instance().ApplyAttr(stdscr, isSel ? ColorRole::TextHighlight : ColorRole::TextDim);
            for (auto [col, buf] : std::views::zip(std::array{ colPeak, colRms }, std::array{ peakBuf, rmsBuf })) {
                mvwprintw(stdscr, rowY, col, "%s", buf.c_str());
            }
            ThemeEngine::Instance().RemoveAttr(stdscr, isSel ? ColorRole::TextHighlight : ColorRole::TextDim);

            // 5. Level Meter
            DrawMeter(stdscr, rowY, colMeter, nominalWidth, ispWidth, peak, rms, isp, hold, isSel);

            // 6. Max Peak
            ColorRole maxRole = (maxPeak > 0.0f) ? ColorRole::MeterClipISP :
                                (isSel ? ColorRole::TextHighlight : ColorRole::TextDim);
            ThemeEngine::Instance().ApplyAttr(stdscr, maxRole);
            mvwprintw(stdscr, rowY, colMax, "%s", maxBuf.c_str());
            ThemeEngine::Instance().RemoveAttr(stdscr, maxRole);

            // 7. Selection end marker
            if (isSel) {
                ThemeEngine::Instance().ApplyAttr(stdscr, ColorRole::TextHighlight);
                mvwprintw(stdscr, rowY, endX - 2, "<");
                ThemeEngine::Instance().RemoveAttr(stdscr, ColorRole::TextHighlight);
            }
        } else {
            // Pipeline structural stage (Ingress, Soxr, Headroom)
            ColorRole stageRole = isSel ? ColorRole::TextHighlight : ColorRole::TextDim;
            ThemeEngine::Instance().ApplyAttr(stdscr, stageRole);
            mvwprintw(stdscr, rowY, colMarker, isSel ? "> " : "  ");
            mvwprintw(stdscr, rowY, colIdx, " -");
            ThemeEngine::Instance().RemoveAttr(stdscr, stageRole);

            if (dRow.type == RackDisplayRow::Ingress) {
                ThemeEngine::Instance().ApplyAttr(stdscr, ColorRole::TextDim);
                mvwprintw(stdscr, rowY, colState, "[---]");
                ThemeEngine::Instance().RemoveAttr(stdscr, ColorRole::TextDim);
            } else if (dRow.type == RackDisplayRow::Soxr) {
                std::string curOs = RackAudioEngine::Instance().GetOversamplingMode();
                bool active = (curOs != "No Scaling");
                ThemeEngine::Instance().ApplyAttr(stdscr, active ? ColorRole::StatusOk : ColorRole::StatusBypass);
                mvwprintw(stdscr, rowY, colState, active ? "[ON ]" : "[BYP]");
                ThemeEngine::Instance().RemoveAttr(stdscr, active ? ColorRole::StatusOk : ColorRole::StatusBypass);
            } else if (dRow.type == RackDisplayRow::Headroom) {
                double hrDb = RackAudioEngine::Instance().GetHeadroomDb();
                bool active = (std::abs(hrDb) > 0.01);
                ThemeEngine::Instance().ApplyAttr(stdscr, active ? ColorRole::StatusOk : ColorRole::StatusBypass);
                mvwprintw(stdscr, rowY, colState, active ? "[ON ]" : "[BYP]");
                ThemeEngine::Instance().RemoveAttr(stdscr, active ? ColorRole::StatusOk : ColorRole::StatusBypass);
            }

            std::string label;
            if (dRow.type == RackDisplayRow::Ingress) {
                label = "--- Sample ingress ---";
            } else if (dRow.type == RackDisplayRow::Soxr) {
                uint32_t dacRate = RackAudioEngine::Instance().GetDacSampleRate();
                uint32_t inRate = RackAudioEngine::Instance().GetInputSampleRate();
                if (dacRate > inRate && inRate > 0) {
                    label = "--- soxr Oversampling (" + std::to_string(dacRate / 1000) + "k) ---";
                } else {
                    label = "--- soxr Oversampling ---";
                }
            } else if (dRow.type == RackDisplayRow::Headroom) {
                double hrDb = RackAudioEngine::Instance().GetHeadroomDb();
                label = std::format("--- Headroom gain ({:.1f} dB) ---", hrDb);
            }

            if (static_cast<int>(label.length()) > nameWidth) {
                label = label.substr(0, nameWidth - 3) + "...";
            }

            ThemeEngine::Instance().ApplyAttr(stdscr, stageRole);
            mvwprintw(stdscr, rowY, colName, "%-*s", nameWidth, label.c_str());
            int dashLen = (colMeter - 2) - colPeak;
            if (dashLen > 0) {
                std::string dashes(dashLen, '-');
                mvwprintw(stdscr, rowY, colPeak, "%s", dashes.c_str());
            }
            mvwprintw(stdscr, rowY, colMax, "   -    ");
            if (isSel) {
                mvwprintw(stdscr, rowY, endX - 2, "<");
            }
            ThemeEngine::Instance().RemoveAttr(stdscr, stageRole);
        }
        ++rowY;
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
    wprintw(stdscr, " (%.1fk -> %.1fk) | DSP: %6.2f%% | Underruns: %u | MMCSS: Pro Audio | %d FPS",
            inK, dacK, dsp, underruns, static_cast<int>(std::round(currentFps)));
    ThemeEngine::Instance().RemoveAttr(stdscr, ColorRole::TextNormal);
}

static int Utf8DisplayWidth(const std::string& str) {
    if (str.empty()) return 0;
    int wlen = MultiByteToWideChar(CP_UTF8, 0, str.c_str(), static_cast<int>(str.length()), nullptr, 0);
    return wlen > 0 ? wlen : static_cast<int>(str.length());
}

void RackTui::DrawHotkeyBar(int curY, int width) {
    activeHotkeyRegions.clear();

    struct HotkeyItem {
        std::string key;
        std::string desc;
        int actionKey;
    };
    std::vector<HotkeyItem> items;

    if (currentModal == ModalType::None) {
        bool isPlugin = false;
        bool isStage = false;
        if (selectedRowIndex >= 1 && selectedRowIndex < static_cast<int>(cachedDisplayRows.size())) {
            if (cachedDisplayRows[selectedRowIndex].type == RackDisplayRow::Plugin) {
                isPlugin = true;
            } else if (cachedDisplayRows[selectedRowIndex].type == RackDisplayRow::Soxr ||
                       cachedDisplayRows[selectedRowIndex].type == RackDisplayRow::Headroom) {
                isStage = true;
            }
        }

        if (isPlugin) {
            items.push_back({ "Space", "bypass", ' ' });
            items.push_back({ "\u21b5", "gui", 10 });
        } else if (isStage) {
            items.push_back({ "Space", "toggle", ' ' });
            items.push_back({ "\u21b5", "configure", 10 });
        }
        items.push_back({ "Ctrl-Up/Dn", "reorder", CTL_UP });
        items.push_back({ "e", "plugins", 'e' });
        items.push_back({ "p", "presets", 'p' });
        items.push_back({ "`", "logs", '`' });
        items.push_back({ "s", "settings", 's' });
        items.push_back({ "r", "reset peak", 'r' });
        items.push_back({ "^Q", "quit", 17 });
    } else if (currentModal == ModalType::PluginManager) {
        bool isPlugin = false;
        if (selectedRowIndex >= 1 && selectedRowIndex < static_cast<int>(cachedDisplayRows.size())) {
            if (cachedDisplayRows[selectedRowIndex].type == RackDisplayRow::Plugin) {
                isPlugin = true;
            }
        }
        items.push_back({ "Up/Down", "navigate", KEY_UP });
        items.push_back({ "a", "add", 'a' });
        if (isPlugin) {
            items.push_back({ "d", "delete", 'd' });
            items.push_back({ "e", "edit window name", 'e' });
        }
        items.push_back({ "Esc", "done", 27 });
    } else if (currentModal == ModalType::EditWindowName) {
        items = {
            { "\u21b5", "confirm", 10 },
            { "Esc", "cancel", 27 }
        };
    } else if (currentModal == ModalType::Settings) {
        items = {
            { "Up/Down", "navigate", KEY_UP },
            { "Left/Right", "change", KEY_LEFT },
            { "\u21b5", "select", 10 },
            { "Esc", "close", 27 }
        };
    } else if (currentModal == ModalType::PresetPicker) {
        items = {
            { "Left/Right", "cycle", KEY_LEFT },
            { "l", "load", 'l' },
            { "s", "save new", 's' },
            { "u", "update", 'u' },
            { "d", "delete", 'd' },
            { "Esc", "done", 27 }
        };
    } else if (currentModal == ModalType::LogViewer) {
        items = {
            { "Up/Down", "scroll", KEY_UP },
            { "PgUp/Dn", "page", KEY_PPAGE },
            { "c", "clear", 'c' },
            { "Esc / `", "close", 27 }
        };
    } else if (currentModal == ModalType::AddPluginPicker) {
        items = {
            { "Up/Down", "navigate", KEY_UP },
            { "\u21b5", "add to chain", 10 },
            { "Esc", "cancel", 27 }
        };
    } else if (currentModal == ModalType::ConfirmDeletePrompt) {
        items = {
            { "y", "confirm", 'y' },
            { "n / Esc", "cancel", 27 }
        };
    } else if (currentModal == ModalType::DevicePicker) {
        items = {
            { "Up/Down", "navigate", KEY_UP },
            { "\u21b5", "select", 10 },
            { "Esc", "back", 27 }
        };
    } else if (currentModal == ModalType::SavePresetPrompt) {
        items = {
            { "\u21b5", "confirm", 10 },
            { "Esc", "cancel", 27 }
        };
    } else if (currentModal == ModalType::ThemePicker ||
               currentModal == ModalType::SoxrPicker ||
               currentModal == ModalType::HeadroomPicker) {
        items = {
            { "Up/Down", "navigate", KEY_UP },
            { "\u21b5", "select", 10 },
            { "Esc", "close", 27 }
        };
    }

    int totalLen = 0;
    for (const auto& it : items) {
        totalLen += Utf8DisplayWidth(it.key) + 2 + Utf8DisplayWidth(it.desc) + 3;
    }

    int startX = (width - totalLen) / 2;
    if (startX < 1) startX = 1;

    mvwprintw(stdscr, curY, 0, "%*s", width, "");

    int curX = startX;
    for (const auto& it : items) {
        int itemStart = curX;

        // Render key chip
        wmove(stdscr, curY, curX);
        ThemeEngine::Instance().ApplyAttr(stdscr, ColorRole::SelectionBar);
        wprintw(stdscr, " %s ", it.key.c_str());
        ThemeEngine::Instance().RemoveAttr(stdscr, ColorRole::SelectionBar);
        curX = getcurx(stdscr);

        // Render description
        wmove(stdscr, curY, curX);
        ThemeEngine::Instance().ApplyAttr(stdscr, ColorRole::HotkeyDesc);
        wprintw(stdscr, " %s  ", it.desc.c_str());
        ThemeEngine::Instance().RemoveAttr(stdscr, ColorRole::HotkeyDesc);
        curX = getcurx(stdscr);

        // Register region for mouse clicks
        activeHotkeyRegions.push_back({ curY, itemStart, curX - 1, it.actionKey });
    }
}

void RackTui::RenderPresetModal(int width, int height) {
    activeModalRowRegions.clear();

    auto presets = PresetManager::Instance().GetAvailablePresets();
    int modalW = (std::min)(width - 10, 60);
    int modalH = (std::min)(height - 6, static_cast<int>(presets.size()) + 6);
    int startX = (width - modalW) / 2;
    int startY = (height - modalH) / 2;

    modalBoxStartX = startX;
    modalBoxStartY = startY;
    modalBoxW = modalW;
    modalBoxH = modalH;

    FillModalBackground(startY, startX, modalH, modalW);

    DrawBox(stdscr, startY, startX, modalH, modalW, " Presets ", ColorRole::BorderActive);

    for (auto [i, preset] : std::views::enumerate(presets)) {
        if (static_cast<int>(i) >= modalH - 4) break;
        int rY = startY + 2 + static_cast<int>(i);
        bool isSel = (static_cast<int>(i) == modalSelectedIndex);
        activeModalRowRegions.push_back({ rY, static_cast<int>(i) });

        if (isSel) {
            ThemeEngine::Instance().ApplyAttr(stdscr, ColorRole::TextHighlight);
            mvwprintw(stdscr, rY, startX + 3, "> %s", preset.name.c_str());
            ThemeEngine::Instance().RemoveAttr(stdscr, ColorRole::TextHighlight);
        } else {
            ThemeEngine::Instance().ApplyAttr(stdscr, ColorRole::TextNormal);
            mvwprintw(stdscr, rY, startX + 3, "  %s", preset.name.c_str());
            ThemeEngine::Instance().RemoveAttr(stdscr, ColorRole::TextNormal);
        }
    }
}

void RackTui::RenderPluginManagerModal(int width, int height) {
    activeModalRowRegions.clear();

    int modalW = (std::min)(width - 10, 56);
    int modalH = 8;
    int startX = (width - modalW) / 2;
    int startY = (height - modalH) / 2;

    modalBoxStartX = startX;
    modalBoxStartY = startY;
    modalBoxW = modalW;
    modalBoxH = modalH;

    FillModalBackground(startY, startX, modalH, modalW);

    DrawBox(stdscr, startY, startX, modalH, modalW, " Plugin Manager ", ColorRole::BorderActive);

    std::string selPluginName = "none";
    bool canDelete = false;
    if (selectedRowIndex >= 1 && selectedRowIndex < static_cast<int>(cachedDisplayRows.size())) {
        const auto& row = cachedDisplayRows[selectedRowIndex];
        if (row.type == RackDisplayRow::Plugin) {
            auto* chain = RackAudioEngine::Instance().GetVstChain();
            auto* p = chain ? chain->GetPlugin(row.pluginIndex) : nullptr;
            if (p) {
                selPluginName = p->GetWindowTitle();
                canDelete = true;
            }
        }
    }

    std::vector<std::string> options = {
        "[a] Add VST3 Plugin to Chain",
        canDelete ? ("[d] Delete '" + (selPluginName.length() > 24 ? selPluginName.substr(0, 21) + "..." : selPluginName) + "'") : "[d] Delete Plugin (select a plugin first)"
    };

    for (auto [i, opt] : std::views::enumerate(options)) {
        int rY = startY + 2 + static_cast<int>(i);
        bool isSel = (static_cast<int>(i) == modalSelectedIndex);
        activeModalRowRegions.push_back({ rY, static_cast<int>(i) });

        if (isSel) {
            ThemeEngine::Instance().ApplyAttr(stdscr, ColorRole::TextHighlight);
            mvwprintw(stdscr, rY, startX + 3, "> %s", opt.c_str());
            ThemeEngine::Instance().RemoveAttr(stdscr, ColorRole::TextHighlight);
        } else {
            bool disabled = (i == 1 && !canDelete);
            ColorRole role = disabled ? ColorRole::TextDim : ColorRole::TextNormal;
            ThemeEngine::Instance().ApplyAttr(stdscr, role);
            mvwprintw(stdscr, rY, startX + 3, "  %s", opt.c_str());
            ThemeEngine::Instance().RemoveAttr(stdscr, role);
        }
    }
}

void RackTui::RenderThemeModal(int width, int height) {
    activeModalRowRegions.clear();

    auto themes = ThemeEngine::Instance().GetAvailableThemes();
    int modalW = (std::min)(width - 10, 50);
    int modalH = (std::min)(height - 6, static_cast<int>(themes.size()) + 5);
    int startX = (width - modalW) / 2;
    int startY = (height - modalH) / 2;

    modalBoxStartX = startX;
    modalBoxStartY = startY;
    modalBoxW = modalW;
    modalBoxH = modalH;

    FillModalBackground(startY, startX, modalH, modalW);

    DrawBox(stdscr, startY, startX, modalH, modalW, "select theme", ColorRole::BorderActive);

    for (auto [i, theme] : std::views::enumerate(themes)) {
        if (static_cast<int>(i) >= modalH - 3) break;
        int rY = startY + 2 + static_cast<int>(i);
        bool isSel = (static_cast<int>(i) == modalSelectedIndex);
        activeModalRowRegions.push_back({ rY, static_cast<int>(i) });

        if (isSel) {
            ThemeEngine::Instance().ApplyAttr(stdscr, ColorRole::TextHighlight);
            mvwprintw(stdscr, rY, startX + 3, "> %s", theme.c_str());
            ThemeEngine::Instance().RemoveAttr(stdscr, ColorRole::TextHighlight);
        } else {
            ThemeEngine::Instance().ApplyAttr(stdscr, ColorRole::TextNormal);
            mvwprintw(stdscr, rY, startX + 3, "  %s", theme.c_str());
            ThemeEngine::Instance().RemoveAttr(stdscr, ColorRole::TextNormal);
        }
    }
}

void RackTui::RenderSettingsModal(int width, int height) {
    activeModalRowRegions.clear();

    int modalW = (std::min)(width - 6, 72);
    int modalH = 16;
    int startX = (width - modalW) / 2;
    int startY = (height - modalH) / 2;

    modalBoxStartX = startX;
    modalBoxStartY = startY;
    modalBoxW = modalW;
    modalBoxH = modalH;

    FillModalBackground(startY, startX, modalH, modalW);

    DrawBox(stdscr, startY, startX, modalH, modalW, "Settings", ColorRole::BorderActive);

    std::string devName = RackAudioEngine::Instance().GetDacDeviceName();
    if (devName.length() > 34) devName = devName.substr(0, 31) + "...";
    std::string soxrQ = RackAudioEngine::Instance().GetSoxrQuality();
    double bufMs = RackAudioEngine::Instance().GetDacBufferMs();
    int settlingMs = RackAudioEngine::Instance().GetDacSettlingMs();
    int blockSize = PresetManager::Instance().GetSessionState().vstBlockSize;
    if (blockSize < 0) blockSize = 0;
    std::string themeName = ThemeEngine::Instance().GetCurrentThemeName();

    std::string bufStr = std::format("{:.1f} ms", bufMs);
    std::string setStr = std::format("{} ms", settlingMs);
    std::string threshStr = std::format("{:.1f} dBFS", yellowThresholdDb);
    std::string bsStr = (blockSize == 0) ? "Passthrough (Auto)" : std::format("{} frames", blockSize);

    struct SettingItem {
        const char* label;
        std::string value;
    };

    struct SettingSection {
        const char* title;
        std::vector<std::pair<int, SettingItem>> items;
    };

    std::vector<SettingSection> sections = {
        {
            "Output & Hardware",
            {
                { 0, { "Output Device:",    devName } },
                { 1, { "Buffer Size:",      bufStr } },
                { 2, { "DAC Settling:",     setStr } }
            }
        },
        {
            "DSP & Pipeline",
            {
                { 3, { "SoXR Quality:",     soxrQ } },
                { 4, { "VST Block Size:",   bsStr } }
            }
        },
        {
            "Appearance & Meters",
            {
                { 5, { "Color Theme:",        themeName } },
                { 6, { "Yellow Meter Zone:",  threshStr } }
            }
        }
    };

    int curR = startY + 1;
    for (const auto& sec : sections) {
        ThemeEngine::Instance().ApplyAttr(stdscr, ColorRole::TextDim);
        mvwprintw(stdscr, curR, startX + 3, "\u2500\u2500 %s ", sec.title);
        int printedLen = static_cast<int>(strlen(sec.title)) + 6;
        for (int x = startX + 3 + printedLen; x < startX + modalW - 3; ++x) {
            mvwaddwstr(stdscr, curR, x, L"\u2500");
        }
        ThemeEngine::Instance().RemoveAttr(stdscr, ColorRole::TextDim);
        curR++;

        for (const auto& kv : sec.items) {
            int idx = kv.first;
            const auto& item = kv.second;
            bool isSel = (idx == modalSelectedIndex);
            activeModalRowRegions.push_back({ curR, idx });

            if (isSel) {
                ThemeEngine::Instance().ApplyAttr(stdscr, ColorRole::TextHighlight);
                mvwprintw(stdscr, curR, startX + 3, "> %-18s [ %-38s ]", item.label, item.value.c_str());
                ThemeEngine::Instance().RemoveAttr(stdscr, ColorRole::TextHighlight);
            } else {
                ThemeEngine::Instance().ApplyAttr(stdscr, ColorRole::TextNormal);
                mvwprintw(stdscr, curR, startX + 3, "  %-18s [ %-38s ]", item.label, item.value.c_str());
                ThemeEngine::Instance().RemoveAttr(stdscr, ColorRole::TextNormal);
            }
            curR++;
        }
    }

    ThemeEngine::Instance().ApplyAttr(stdscr, ColorRole::TextDim);
    std::string hint = "[Up/Down] Nav  [Left/Right] Adjust  [Enter/c] Custom  [Esc] Close";
    int maxHintLen = (std::max)(0, modalW - 6);
    if (static_cast<int>(hint.length()) > maxHintLen) {
        hint.resize(maxHintLen);
    }
    mvwaddnstr(stdscr, startY + modalH - 2, startX + 3, hint.c_str(), maxHintLen);
    ThemeEngine::Instance().RemoveAttr(stdscr, ColorRole::TextDim);
}

void RackTui::RenderDevicePickerModal(int width, int height) {
    activeModalRowRegions.clear();

    auto devices = RackAudioEngine::Instance().GetAvailableOutputDevices();
    int modalW = (std::min)(width - 6, 72);
    int modalH = (std::min)(height - 4, static_cast<int>(devices.size()) + 6);
    if (modalH < 7) modalH = 7;
    int startX = (width - modalW) / 2;
    int startY = (height - modalH) / 2;

    modalBoxStartX = startX;
    modalBoxStartY = startY;
    modalBoxW = modalW;
    modalBoxH = modalH;

    FillModalBackground(startY, startX, modalH, modalW);

    DrawBox(stdscr, startY, startX, modalH, modalW, "Select Output Device (WASAPI Exclusive)", ColorRole::BorderActive);

    std::string curDevId = RackAudioEngine::Instance().GetCurrentDeviceId();

    for (auto [i, dev] : std::views::enumerate(devices)) {
        if (static_cast<int>(i) >= modalH - 4) break;
        int rY = startY + 2 + static_cast<int>(i);
        bool isSel = (static_cast<int>(i) == modalSelectedIndex);
        bool isCurrent = (!curDevId.empty() && dev.id == curDevId);
        activeModalRowRegions.push_back({ rY, static_cast<int>(i) });

        std::string dName = dev.name;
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
    activeModalRowRegions.clear();

    int modalW = (std::min)(width - 10, 50);
    int modalH = 6;
    int startX = (width - modalW) / 2;
    int startY = (height - modalH) / 2;

    modalBoxStartX = startX;
    modalBoxStartY = startY;
    modalBoxW = modalW;
    modalBoxH = modalH;

    FillModalBackground(startY, startX, modalH, modalW);

    DrawBox(stdscr, startY, startX, modalH, modalW, "Save As New Preset", ColorRole::BorderActive);
    mvwprintw(stdscr, startY + 2, startX + 3, "Preset Name: %s_", textInputBuffer.c_str());
    mvwprintw(stdscr, startY + 4, startX + 3, "[Enter] Save   [Esc] Cancel");
}

void RackTui::RenderSoxrModal(int width, int height) {
    activeModalRowRegions.clear();

    std::vector<std::string> osModes = {
        "No Scaling", "2x", "4x", "8x", "16x", "32x", "Max (Integer Scaling)", "Max (Highest Supported)"
    };
    int modalW = (std::min)(width - 10, 48);
    int modalH = (std::min)(height - 6, static_cast<int>(osModes.size()) + 5);
    int startX = (width - modalW) / 2;
    int startY = (height - modalH) / 2;

    modalBoxStartX = startX;
    modalBoxStartY = startY;
    modalBoxW = modalW;
    modalBoxH = modalH;

    FillModalBackground(startY, startX, modalH, modalW);

    DrawBox(stdscr, startY, startX, modalH, modalW, "soxr Oversampling Mode", ColorRole::BorderActive);

    std::string curMode = RackAudioEngine::Instance().GetOversamplingMode();

    for (auto [i, mode] : std::views::enumerate(osModes)) {
        if (static_cast<int>(i) >= modalH - 3) break;
        int rY = startY + 2 + static_cast<int>(i);
        bool isSel = (static_cast<int>(i) == modalSelectedIndex);
        bool isCurrent = (mode == curMode);
        activeModalRowRegions.push_back({ rY, static_cast<int>(i) });

        std::string label = mode;
        if (isCurrent) label += " (Active)";

        if (isSel) {
            ThemeEngine::Instance().ApplyAttr(stdscr, ColorRole::TextHighlight);
            mvwprintw(stdscr, rY, startX + 3, "> %-38s", label.c_str());
            ThemeEngine::Instance().RemoveAttr(stdscr, ColorRole::TextHighlight);
        } else {
            ThemeEngine::Instance().ApplyAttr(stdscr, isCurrent ? ColorRole::StatusOk : ColorRole::TextNormal);
            mvwprintw(stdscr, rY, startX + 3, "  %-38s", label.c_str());
            ThemeEngine::Instance().RemoveAttr(stdscr, isCurrent ? ColorRole::StatusOk : ColorRole::TextNormal);
        }
    }
}

void RackTui::RenderHeadroomModal(int width, int height) {
    activeModalRowRegions.clear();

    std::vector<double> headroomOptions = { 0.0, -0.5, -1.0, -1.5, -2.0, -3.0, -4.0, -6.0, -12.0 };
    int totalItems = static_cast<int>(headroomOptions.size()) + 1;
    int modalW = (std::min)(width - 10, 52);
    int modalH = (std::min)(height - 6, totalItems + 5);
    int startX = (width - modalW) / 2;
    int startY = (height - modalH) / 2;

    modalBoxStartX = startX;
    modalBoxStartY = startY;
    modalBoxW = modalW;
    modalBoxH = modalH;

    FillModalBackground(startY, startX, modalH, modalW);

    DrawBox(stdscr, startY, startX, modalH, modalW, "Headroom Gain", ColorRole::BorderActive);

    double curDb = RackAudioEngine::Instance().GetHeadroomDb();
    bool isCustomActive = true;
    for (double opt : headroomOptions) {
        if (std::abs(opt - curDb) < 0.01) {
            isCustomActive = false;
            break;
        }
    }

    for (auto [i, opt] : std::views::enumerate(headroomOptions)) {
        if (static_cast<int>(i) >= modalH - 4) break;
        int rY = startY + 2 + static_cast<int>(i);
        bool isSel = (static_cast<int>(i) == modalSelectedIndex);
        bool isCurrent = (!isCustomActive && std::abs(opt - curDb) < 0.01);
        activeModalRowRegions.push_back({ rY, static_cast<int>(i) });

        std::string label = (opt == 0.0)
            ? std::format("0.0 dB (Bypass / None){}", isCurrent ? " (Active)" : "")
            : std::format("{:.1f} dB{}", opt, isCurrent ? " (Active)" : "");

        if (isSel) {
            ThemeEngine::Instance().ApplyAttr(stdscr, ColorRole::TextHighlight);
            mvwprintw(stdscr, rY, startX + 3, "> %-42s", label.c_str());
            ThemeEngine::Instance().RemoveAttr(stdscr, ColorRole::TextHighlight);
        } else {
            ThemeEngine::Instance().ApplyAttr(stdscr, isCurrent ? ColorRole::StatusOk : ColorRole::TextNormal);
            mvwprintw(stdscr, rY, startX + 3, "  %-42s", label.c_str());
            ThemeEngine::Instance().RemoveAttr(stdscr, isCurrent ? ColorRole::StatusOk : ColorRole::TextNormal);
        }
    }

    int customIdx = static_cast<int>(headroomOptions.size());
    int customY = startY + 2 + customIdx;
    if (customY < startY + modalH - 2) {
        bool isSel = (customIdx == modalSelectedIndex);
        activeModalRowRegions.push_back({ customY, customIdx });

        std::string customLabel = isCustomActive
            ? std::format("Custom: {:.2f} dB (Active)", curDb)
            : "Custom (Type value)...";

        if (isSel) {
            ThemeEngine::Instance().ApplyAttr(stdscr, ColorRole::TextHighlight);
            mvwprintw(stdscr, customY, startX + 3, "> %-42s", customLabel.c_str());
            ThemeEngine::Instance().RemoveAttr(stdscr, ColorRole::TextHighlight);
        } else {
            ThemeEngine::Instance().ApplyAttr(stdscr, isCustomActive ? ColorRole::StatusOk : ColorRole::TextNormal);
            mvwprintw(stdscr, customY, startX + 3, "  %-42s", customLabel.c_str());
            ThemeEngine::Instance().RemoveAttr(stdscr, isCustomActive ? ColorRole::StatusOk : ColorRole::TextNormal);
        }
    }

    ThemeEngine::Instance().ApplyAttr(stdscr, ColorRole::TextDim);
    mvwprintw(stdscr, startY + modalH - 2, startX + 3, "[↵] Select   [c] Type dB   [Esc] Back");
    ThemeEngine::Instance().RemoveAttr(stdscr, ColorRole::TextDim);
}

void RackTui::RenderLogViewerModal(int width, int height) {
    activeModalRowRegions.clear();

    int modalW = (std::min)(width - 4, 120);
    int modalH = (std::min)(height - 4, 30);
    if (modalH < 8) modalH = 8;
    int startX = (width - modalW) / 2;
    int startY = (height - modalH) / 2;

    modalBoxStartX = startX;
    modalBoxStartY = startY;
    modalBoxW = modalW;
    modalBoxH = modalH;

    FillModalBackground(startY, startX, modalH, modalW);

    DrawBox(stdscr, startY, startX, modalH, modalW, " Console / Logs ", ColorRole::BorderActive);

    auto logs = GetRecentLogs();
    int visibleRows = modalH - 2;
    if (visibleRows <= 0) return;

    struct WrappedLogLine {
        bool isFirstLine = true;
        std::string timestamp;
        std::string level;
        ColorRole levelRole = ColorRole::TextNormal;
        int prefixWidth = 18;
        std::string text;
    };

    std::vector<WrappedLogLine> wrappedLines;
    for (const auto& entry : logs) {
        ColorRole role = ColorRole::TextNormal;
        if (entry.level.find("ERR") != std::string::npos) {
            role = ColorRole::MeterClipISP;
        } else if (entry.level.find("WARN") != std::string::npos) {
            role = ColorRole::StatusWarning;
        } else if (entry.level.find("DBG") != std::string::npos) {
            role = ColorRole::TextDim;
        }

        int prefixWidth = static_cast<int>(entry.timestamp.length()) + 3 + static_cast<int>(entry.level.length()) + 1;
        int msgWidth = (std::max)(12, modalW - 4 - prefixWidth);

        bool firstLine = true;
        size_t paraStart = 0;
        while (paraStart <= entry.message.size()) {
            size_t nlPos = entry.message.find('\n', paraStart);
            std::string para = (nlPos == std::string::npos)
                ? entry.message.substr(paraStart)
                : entry.message.substr(paraStart, nlPos - paraStart);
            if (!para.empty() && para.back() == '\r') para.pop_back();

            if (para.empty()) {
                wrappedLines.push_back({ firstLine, entry.timestamp, entry.level, role, prefixWidth, "" });
                firstLine = false;
            } else {
                size_t pos = 0;
                while (pos < para.size()) {
                    size_t remaining = para.size() - pos;
                    size_t take = remaining;
                    if (remaining > static_cast<size_t>(msgWidth)) {
                        size_t spacePos = para.rfind(' ', pos + static_cast<size_t>(msgWidth));
                        if (spacePos != std::string::npos && spacePos > pos) {
                            take = spacePos - pos;
                        } else {
                            take = static_cast<size_t>(msgWidth);
                        }
                    }
                    std::string chunk = para.substr(pos, take);
                    wrappedLines.push_back({ firstLine, entry.timestamp, entry.level, role, prefixWidth, std::move(chunk) });
                    firstLine = false;
                    pos += take;
                    while (pos < para.size() && para[pos] == ' ') {
                        pos++;
                    }
                }
            }

            if (nlPos == std::string::npos) break;
            paraStart = nlPos + 1;
        }
    }

    int totalLines = static_cast<int>(wrappedLines.size());
    logMaxScroll = (totalLines > visibleRows) ? (totalLines - visibleRows) : 0;
    if (logScrollOffset > logMaxScroll) logScrollOffset = logMaxScroll;

    int startIndex = totalLines - visibleRows - logScrollOffset;
    if (startIndex < 0) startIndex = 0;

    int rY = startY + 1;
    for (int i = startIndex; i < totalLines && (rY < startY + modalH - 1); ++i, ++rY) {
        const auto& line = wrappedLines[i];
        if (line.isFirstLine) {
            ThemeEngine::Instance().ApplyAttr(stdscr, ColorRole::TextDim);
            mvwprintw(stdscr, rY, startX + 2, "[%s] ", line.timestamp.c_str());
            ThemeEngine::Instance().RemoveAttr(stdscr, ColorRole::TextDim);

            ThemeEngine::Instance().ApplyAttr(stdscr, line.levelRole);
            wprintw(stdscr, "%s ", line.level.c_str());
            ThemeEngine::Instance().RemoveAttr(stdscr, line.levelRole);
        } else {
            ThemeEngine::Instance().ApplyAttr(stdscr, ColorRole::TextNormal);
            mvwprintw(stdscr, rY, startX + 2, "%*s", line.prefixWidth, "");
            ThemeEngine::Instance().RemoveAttr(stdscr, ColorRole::TextNormal);
        }

        ThemeEngine::Instance().ApplyAttr(stdscr, ColorRole::TextNormal);
        mvwaddnstr(stdscr, rY, startX + 2 + line.prefixWidth, line.text.c_str(), (std::max)(0, modalW - 4 - line.prefixWidth));
        ThemeEngine::Instance().RemoveAttr(stdscr, ColorRole::TextNormal);
    }
}

void RackTui::RenderAddPluginModal(int width, int height) {
    activeModalRowRegions.clear();

    int modalW = (std::min)(width - 6, 80);
    int modalH = (std::min)(height - 6, 20);
    int startX = (width - modalW) / 2;
    int startY = (height - modalH) / 2;

    modalBoxStartX = startX;
    modalBoxStartY = startY;
    modalBoxW = modalW;
    modalBoxH = modalH;

    FillModalBackground(startY, startX, modalH, modalW);

    DrawBox(stdscr, startY, startX, modalH, modalW, "Add Installed VST3 Plugin", ColorRole::BorderActive);

    if (cachedInstalledPlugins.empty()) {
        ThemeEngine::Instance().ApplyAttr(stdscr, ColorRole::TextDim);
        mvwprintw(stdscr, startY + 3, startX + 4, "No VST3 plugins found in Common Files\\VST3");
        ThemeEngine::Instance().RemoveAttr(stdscr, ColorRole::TextDim);
        return;
    }

    std::vector<const InstalledPluginInfo*> filtered;
    if (textInputBuffer.empty()) {
        for (const auto& p : cachedInstalledPlugins) filtered.push_back(&p);
    } else {
        std::string needle = textInputBuffer;
        for (char& c : needle) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        for (const auto& p : cachedInstalledPlugins) {
            std::string hayName = p.name;
            for (char& c : hayName) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            std::string hayPath = p.path;
            for (char& c : hayPath) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            if (hayName.find(needle) != std::string::npos || hayPath.find(needle) != std::string::npos) {
                filtered.push_back(&p);
            }
        }
    }

    int totalFiltered = static_cast<int>(filtered.size());
    if (modalSelectedIndex >= totalFiltered) {
        modalSelectedIndex = (std::max)(0, totalFiltered - 1);
    }

    // Search bar on startY + 1
    ThemeEngine::Instance().ApplyAttr(stdscr, ColorRole::HotkeyKey);
    mvwprintw(stdscr, startY + 1, startX + 3, "Filter: ");
    ThemeEngine::Instance().RemoveAttr(stdscr, ColorRole::HotkeyKey);
    if (textInputBuffer.empty()) {
        ThemeEngine::Instance().ApplyAttr(stdscr, ColorRole::TextDim);
        wprintw(stdscr, "(type to search...)");
        ThemeEngine::Instance().RemoveAttr(stdscr, ColorRole::TextDim);
    } else {
        ThemeEngine::Instance().ApplyAttr(stdscr, ColorRole::TextHighlight);
        wprintw(stdscr, "%s_", textInputBuffer.c_str());
        ThemeEngine::Instance().RemoveAttr(stdscr, ColorRole::TextHighlight);
    }
    std::string countStr = std::format("({}/{})", totalFiltered, cachedInstalledPlugins.size());
    ThemeEngine::Instance().ApplyAttr(stdscr, ColorRole::TextDim);
    mvwprintw(stdscr, startY + 1, startX + modalW - static_cast<int>(countStr.length()) - 3, "%s", countStr.c_str());
    ThemeEngine::Instance().RemoveAttr(stdscr, ColorRole::TextDim);

    // Subtle divider on startY + 2
    ThemeEngine::Instance().ApplyAttr(stdscr, ColorRole::Border);
    for (int x = startX + 2; x < startX + modalW - 2; ++x) {
        mvwaddwstr(stdscr, startY + 2, x, L"\u2500");
    }
    ThemeEngine::Instance().RemoveAttr(stdscr, ColorRole::Border);

    if (filtered.empty()) {
        ThemeEngine::Instance().ApplyAttr(stdscr, ColorRole::TextDim);
        mvwprintw(stdscr, startY + 4, startX + 4, "No plugins match '%s'", textInputBuffer.c_str());
        ThemeEngine::Instance().RemoveAttr(stdscr, ColorRole::TextDim);
        return;
    }

    int visibleRows = modalH - 4;
    int scrollOffset = 0;
    if (modalSelectedIndex >= visibleRows) {
        scrollOffset = modalSelectedIndex - visibleRows + 1;
    }

    for (int i = 0; i < visibleRows && (i + scrollOffset < totalFiltered); ++i) {
        int idx = i + scrollOffset;
        int rY = startY + 3 + i;
        bool isSel = (idx == modalSelectedIndex);
        activeModalRowRegions.push_back({ rY, idx });

        std::string name = filtered[idx]->name;
        if (static_cast<int>(name.length()) > modalW - 10) {
            name = name.substr(0, modalW - 13) + "...";
        }

        if (isSel) {
            ThemeEngine::Instance().ApplyAttr(stdscr, ColorRole::TextHighlight);
            mvwprintw(stdscr, rY, startX + 3, "> %-*s", modalW - 8, name.c_str());
            ThemeEngine::Instance().RemoveAttr(stdscr, ColorRole::TextHighlight);
        } else {
            ThemeEngine::Instance().ApplyAttr(stdscr, ColorRole::TextNormal);
            mvwprintw(stdscr, rY, startX + 3, "  %-*s", modalW - 8, name.c_str());
            ThemeEngine::Instance().RemoveAttr(stdscr, ColorRole::TextNormal);
        }
    }
}

void RackTui::RenderConfirmDeleteModal(int width, int height) {
    activeModalRowRegions.clear();

    int modalW = 54;
    int modalH = 7;
    int startX = (width - modalW) / 2;
    int startY = (height - modalH) / 2;

    modalBoxStartX = startX;
    modalBoxStartY = startY;
    modalBoxW = modalW;
    modalBoxH = modalH;

    FillModalBackground(startY, startX, modalH, modalW);

    std::string title = (confirmAction == ConfirmAction::DeletePreset) ? "Delete Preset?" : "Remove Plugin?";
    DrawBox(stdscr, startY, startX, modalH, modalW, title, ColorRole::BorderActive);

    std::string prompt;
    if (confirmAction == ConfirmAction::DeletePreset) {
        prompt = "Delete preset '" + confirmTargetName + "'?";
    } else {
        prompt = "Remove '" + confirmTargetName + "' from chain?";
    }
    if (static_cast<int>(prompt.length()) > modalW - 6) {
        prompt = prompt.substr(0, modalW - 9) + "...";
    }

    ThemeEngine::Instance().ApplyAttr(stdscr, ColorRole::TextNormal);
    mvwprintw(stdscr, startY + 2, startX + 4, "%s", prompt.c_str());
    ThemeEngine::Instance().RemoveAttr(stdscr, ColorRole::TextNormal);

    ThemeEngine::Instance().ApplyAttr(stdscr, ColorRole::TextDim);
    mvwprintw(stdscr, startY + 4, startX + 4, "Are you sure? [y] Yes   [n / Esc] Cancel");
    ThemeEngine::Instance().RemoveAttr(stdscr, ColorRole::TextDim);
}

void RackTui::RenderNumericInputModal(int width, int height) {
    activeModalRowRegions.clear();

    int modalW = (std::min)(width - 10, 54);
    int modalH = 8;
    int startX = (width - modalW) / 2;
    int startY = (height - modalH) / 2;

    modalBoxStartX = startX;
    modalBoxStartY = startY;
    modalBoxW = modalW;
    modalBoxH = modalH;

    FillModalBackground(startY, startX, modalH, modalW);

    std::string title = (numericInputTarget == NumericInputTarget::HeadroomGain) ? "Set Headroom Gain" : "Set Yellow Meter Threshold";
    DrawBox(stdscr, startY, startX, modalH, modalW, title, ColorRole::BorderActive);

    ThemeEngine::Instance().ApplyAttr(stdscr, ColorRole::TextNormal);
    if (numericInputTarget == NumericInputTarget::HeadroomGain) {
        mvwprintw(stdscr, startY + 2, startX + 3, "Enter gain in dB (-24.0 to 0.0):");
    } else {
        mvwprintw(stdscr, startY + 2, startX + 3, "Enter yellow threshold in dB (-24.0 to -1.0):");
    }
    ThemeEngine::Instance().RemoveAttr(stdscr, ColorRole::TextNormal);

    ThemeEngine::Instance().ApplyAttr(stdscr, ColorRole::TextHighlight);
    mvwprintw(stdscr, startY + 4, startX + 3, "> [ %-34s ]", textInputBuffer.c_str());
    ThemeEngine::Instance().RemoveAttr(stdscr, ColorRole::TextHighlight);

    ThemeEngine::Instance().ApplyAttr(stdscr, ColorRole::TextDim);
    mvwprintw(stdscr, startY + modalH - 2, startX + 3, "[↵] Apply   [Esc] Cancel");
    ThemeEngine::Instance().RemoveAttr(stdscr, ColorRole::TextDim);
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

    ThemeEngine::Instance().SetModalContext(true);
    if (currentModal == ModalType::ThemePicker) {
        RenderThemeModal(w, h);
    } else if (currentModal == ModalType::Settings) {
        RenderSettingsModal(w, h);
    } else if (currentModal == ModalType::DevicePicker) {
        RenderDevicePickerModal(w, h);
    } else if (currentModal == ModalType::SavePresetPrompt) {
        RenderSavePresetModal(w, h);
    } else if (currentModal == ModalType::SoxrPicker) {
        RenderSoxrModal(w, h);
    } else if (currentModal == ModalType::HeadroomPicker) {
        RenderHeadroomModal(w, h);
    } else if (currentModal == ModalType::LogViewer) {
        RenderLogViewerModal(w, h);
    } else if (currentModal == ModalType::AddPluginPicker) {
        RenderAddPluginModal(w, h);
    } else if (currentModal == ModalType::ConfirmDeletePrompt) {
        RenderConfirmDeleteModal(w, h);
    } else if (currentModal == ModalType::NumericInputPrompt) {
        RenderNumericInputModal(w, h);
    }
    ThemeEngine::Instance().SetModalContext(false);

    wnoutrefresh(stdscr);
    doupdate();
}

