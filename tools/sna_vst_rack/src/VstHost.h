#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <vector>
#include <map>
#include <flat_map>
#include <string>
#include <memory>
#include <atomic>
#include <thread>
#include <mutex>
#include <algorithm>
#include <chrono>
#include <limits>
#include <mdspan>
#include <Windows.h>

#include "public.sdk/source/vst/hosting/module.h"
#include "public.sdk/source/vst/hosting/plugprovider.h"
#include "pluginterfaces/gui/iplugview.h"
#include "pluginterfaces/base/ibstream.h"
#include "pluginterfaces/vst/ivstaudioprocessor.h"
#include "pluginterfaces/vst/ivsteditcontroller.h"
#include "pluginterfaces/vst/ivstcomponent.h"
#include "pluginterfaces/vst/ivstmessage.h"
#include "pluginterfaces/vst/ivstprocesscontext.h"

#include "PresetManager.h"

struct LogEntry {
    std::string timestamp;
    std::string level;
    std::string message;
};

void LogInfo(const std::string& message);
void LogWarning(const std::string& message);
void LogError(const std::string& message);
void LogDebug(const std::string& message);
std::vector<LogEntry> GetRecentLogs();
void ClearLogs();

class VstChain;

constexpr float kSilenceDb = -300.0f;

struct PluginTelemetry {
    std::atomic<float> peakDb{kSilenceDb};
    std::atomic<float> rmsDb{kSilenceDb};
    std::atomic<float> truePeakIspDb{kSilenceDb};
    std::atomic<float> peakHoldDb{kSilenceDb};
    std::atomic<float> maxPeakDb{kSilenceDb};
    std::chrono::steady_clock::time_point peakHoldTime{std::chrono::steady_clock::now()};
};

class VstPlugin {
public:
    VstPlugin(const PluginPresetConfig& config, int orderIndex, VstChain* chain);
    ~VstPlugin();

    bool Load(bool autoFocus = false);
    void Unload();

    void Process(float** inputs, float** outputs, int numSamples, int numChannels);
    void SetSampleRateAndBlockSize(double sampleRate, int blockSize);
    void Reset();

    void CheckUiState(bool showUi, bool autoFocus = false);
    void OnParameterEdit(Steinberg::Vst::ParamID id, Steinberg::Vst::ParamValue value);

    bool IsBypassed() const { return isBypassed.load(); }
    void SetBypassed(bool b);
    void ToggleBypass();

    bool IsAutoloadEnabled() const { return autoloadEnabled; }
    void SetAutoloadEnabled(bool b) { autoloadEnabled = b; }

    bool GetShowUi() const { return showUi; }
    void SetShowUi(bool show);
    void ToggleUi();

    bool GetAutoFocus() const { return autoFocus; }
    HWND GetHwnd() const { return hwnd; }
    VstChain* GetChain() const { return chain; }
    std::string GetPath() const { return dllPath; }
    std::string GetPresetPath() const { return presetPath; }
    std::string GetPresetData() const { return presetData; }
    void SetPresetData(const std::string& d) { presetData = d; }
    std::string GetWindowTitle() const { return customTitle.empty() ? vstName : customTitle; }
    void SetWindowTitle(const std::string& title);
    int GetOrderIndex() const { return orderIndex; }
    void SetOrderIndex(int idx) { orderIndex = idx; }

    bool IsLoaded() const { return isLoaded; }
    void SavePreset(const std::string& path);
    void LoadPreset(const std::string& path);
    std::string SavePresetToMemory();
    bool LoadPresetFromMemory(const std::string& binaryData);
    void SetPresetPath(const std::string& p) { presetPath = p; }
    const PluginTelemetry& GetTelemetry() const { return telemetry; }
    void ResetMaxPeak();

private:
    void SetupProcessing();
    void UpdateTelemetry(float** outputs, int numSamples, int numChannels);

    bool isLoaded = false;
    std::chrono::steady_clock::time_point lastTelemetryTime{std::chrono::steady_clock::now()};

    std::string dllPath;
    std::string presetPath;
    std::string presetData;
    bool showUiDesired = false;
    bool showUi = false;
    bool autoFocus = false;

    VST3::Hosting::Module::Ptr module;
    Steinberg::IPtr<Steinberg::Vst::IComponent> component;
    Steinberg::IPtr<Steinberg::Vst::IAudioProcessor> processor;
    Steinberg::IPtr<Steinberg::Vst::IEditController> controller;
    Steinberg::IPtr<Steinberg::IPlugView> view;

    HWND hwnd = nullptr;
    bool viewAttached = false;
    bool inResize = false;
    std::atomic<bool> isAttachingView{false};

    int initialWidth = 0;
    int initialHeight = 0;
    double initialAspectRatio = 1.0;
    bool isResizableByHost = false;
    friend class PlugFrameHelper;

    double currentSampleRate = 0.0;
    int currentBlockSize = 0;
    int64_t totalSamplesProcessed = 0;
    int64_t streamStartSystemTime = 0;

    std::mutex paramMutex;
    struct ParamChange {
        Steinberg::Vst::ParamID id;
        Steinberg::Vst::ParamValue value;
    };
    std::vector<ParamChange> pendingParamChanges;

    std::mutex outputParamMutex;
    std::flat_map<Steinberg::Vst::ParamID, Steinberg::Vst::ParamValue> latestOutputParams;

    int orderIndex = 0;
    std::string customTitle;
    std::string vstName;
    VstChain* chain = nullptr;
    std::string loadedPresetPath;
    Steinberg::FUID effectId;
    std::atomic<bool> isBypassed{false};
    bool autoloadEnabled = true;

    PluginTelemetry telemetry;

    static LRESULT CALLBACK WindowProc(HWND hwnd, UINT uMsg, WPARAM wParam, LPARAM lParam);
};

class VstChain {
public:
    VstChain();
    ~VstChain();

    void LoadPreset(const RackPreset& preset);
    void Process(float* interleavedBuffer, int numSamples, int numChannels, int targetBlockSize = 0);
    void ProcessRange(size_t startIdx, size_t endIdx, float* interleavedBuffer, int numSamples, int numChannels, int targetBlockSize = 0);
    void SetSampleRateAndBlockSize(double sampleRate, int blockSize);
    void SetSampleRateAndBlockSizeForRange(size_t startIdx, size_t endIdx, double sampleRate, int blockSize);
    void Reset();

    void SwapPlugins(size_t i, size_t j);
    void ToggleBypass(size_t i);
    void ToggleUi(size_t i);
    void ResetAllMaxPeaks();

    bool AddPlugin(const std::string& vst3Path, const std::string& windowTitle = "", size_t insertAt = (std::numeric_limits<size_t>::max)());
    bool RemovePlugin(size_t index);
    std::vector<PluginPresetConfig> CapturePluginConfigs();
    void SyncToSessionState();
    void Shutdown();

    double GetCurrentSampleRate() const { return currentSampleRate; }
    int GetCurrentBlockSize() const { return currentBlockSize; }
    size_t GetPluginCount() const;
    VstPlugin* GetPlugin(size_t index);
    std::string GetCurrentPresetName() const { return currentPresetName; }

    HWND GetMsgHwnd() const { return msgHwnd.load(std::memory_order_acquire); }

private:
    void WatchThread();

    std::string currentPresetName;
    std::vector<std::unique_ptr<VstPlugin>> plugins;

    double currentSampleRate = 44100.0;
    int currentBlockSize = 1024;

    std::mutex chainMutex;
    std::jthread hostThread;
    std::atomic<bool> hostThreadRunning{false};
    std::atomic<DWORD> hostThreadId{0};
    std::atomic<HWND> msgHwnd{nullptr};

    static LRESULT CALLBACK ChainWindowProc(HWND hwnd, UINT uMsg, WPARAM wParam, LPARAM lParam);

    std::vector<float> planarData;
    std::vector<float*> planarChannelPointers;
};
