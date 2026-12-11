#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#ifdef MOUSE_MOVED
#undef MOUSE_MOVED
#endif
#include <curses.h>

#include "RackAudioEngine.h"
#include "PresetManager.h"
#include "ThemeEngine.h"

#include <string>
#include <vector>
#include <atomic>
#include <filesystem>

enum class ModalType {
    None,
    PresetPicker,
    PluginManager,
    EditWindowName,
    ThemePicker,
    Settings,
    DevicePicker,
    SavePresetPrompt,
    SoxrPicker,
    HeadroomPicker,
    LogViewer,
    AddPluginPicker,
    ConfirmDeletePrompt,
    NumericInputPrompt
};

struct RackDisplayRow {
    enum Type { Ingress, Soxr, Headroom, Plugin } type;
    size_t pluginIndex = 0;
};

struct ClickableRegion {
    int y = 0;
    int xStart = 0;
    int xEnd = 0;
    int actionKey = 0;
};

class RackTui {
public:
    static RackTui& Instance();

    void Initialize();
    void Run();
    void Shutdown();
    void ShowSavedToast();
    void OnWindowResized();
    static void PdcWinguiResizeCallback();

private:
    RackTui();
    ~RackTui() = default;

    void ProcessInput(int ch);
    void Render();

    void DrawHeader(int startY, int width);
    void DrawDevicePanel(int& curY, int width);
    void DrawRackPanel(int& curY, int width, int height);
    void DrawStatusLine(int curY, int width);
    void DrawHotkeyBar(int curY, int width);

    void DrawMeter(WINDOW* win, int y, int x, int nominalWidth, int ispWidth,
                   float peakDb, float rmsDb, float ispDb, float peakHoldDb, bool isSelected);

    void RenderPresetModal(int width, int height);
    void RenderPluginManagerModal(int width, int height);
    void RenderThemeModal(int width, int height);
    void RenderSettingsModal(int width, int height);
    void RenderDevicePickerModal(int width, int height);
    void RenderSavePresetModal(int width, int height);
    void RenderSoxrModal(int width, int height);
    void RenderHeadroomModal(int width, int height);
    void RenderLogViewerModal(int width, int height);
    void RenderAddPluginModal(int width, int height);
    void RenderConfirmDeleteModal(int width, int height);
    void RenderNumericInputModal(int width, int height);

    void DrawBox(WINDOW* win, int startY, int startX, int h, int w, const std::string& title, ColorRole borderRole);
    void FillModalBackground(int startY, int startX, int h, int w);

    void BuildDisplayRows();
    void SyncPipelineStagesFromDisplayRows();
    void MoveSelectedRowUp();
    void MoveSelectedRowDown();

    std::atomic<bool> isRunning{false};
    int selectedRowIndex = 1;

    ModalType currentModal = ModalType::None;
    int modalSelectedIndex = 0;
    std::string textInputBuffer;
    size_t editingPluginIndex = 0;
    std::string editingOriginalTitle;

    // Log viewer scroll state
    int logScrollOffset = 0;
    int logMaxScroll = 0;

    // Add plugin picker data cache
    std::vector<InstalledPluginInfo> cachedInstalledPlugins;

    // Confirm prompt state
    enum class ConfirmAction { None, DeletePreset, RemovePlugin } confirmAction = ConfirmAction::None;
    std::string confirmTargetName;
    std::string confirmTargetPath;
    size_t confirmTargetPluginIndex = 0;

    enum class NumericInputTarget { None, HeadroomGain, YellowThreshold } numericInputTarget = NumericInputTarget::None;

    std::atomic<uint64_t> savedToastUntilMs{0};
    double lastActiveHeadroomDb = -1.0;
    std::string lastActiveOversamplingMode = "Max (Integer Scaling)";
    double yellowThresholdDb = -6.0;

    std::vector<RackDisplayRow> cachedDisplayRows;
    std::vector<ClickableRegion> activeHotkeyRegions;
    std::vector<std::pair<int, int>> activeRackRowRegions; // y -> displayRow index
    int activeStateColStart = 0;
    int activeStateColEnd = 0;
    std::vector<std::pair<int, int>> activeModalRowRegions; // y -> modal index
    int modalBoxStartY = 0, modalBoxStartX = 0, modalBoxH = 0, modalBoxW = 0;

    double currentFps = 60.0;
    std::chrono::steady_clock::time_point lastFrameTime;
    uint32_t frameCount = 0;
    std::chrono::steady_clock::time_point fpsTimerStart;
};
