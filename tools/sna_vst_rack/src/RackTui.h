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

enum class ModalType {
    None,
    PresetPicker,
    ThemePicker,
    DacSettings,
    DevicePicker,
    SavePresetPrompt
};

class RackTui {
public:
    static RackTui& Instance();

    void Initialize();
    void Run();
    void Shutdown();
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

    void DrawMeter(WINDOW* win, int y, int x, float peakDb, float rmsDb, float ispDb, float peakHoldDb, bool isSelected);

    void RenderPresetModal(int width, int height);
    void RenderThemeModal(int width, int height);
    void RenderDacModal(int width, int height);
    void RenderDevicePickerModal(int width, int height);
    void RenderSavePresetModal(int width, int height);

    void DrawBox(WINDOW* win, int startY, int startX, int h, int w, const std::string& title, ColorRole borderRole);

    std::atomic<bool> isRunning{false};
    int selectedPluginIndex = 0;

    ModalType currentModal = ModalType::None;
    int modalSelectedIndex = 0;
    std::string textInputBuffer;

    double currentFps = 60.0;
    std::chrono::steady_clock::time_point lastFrameTime;
    uint32_t frameCount = 0;
    std::chrono::steady_clock::time_point fpsTimerStart;
};
