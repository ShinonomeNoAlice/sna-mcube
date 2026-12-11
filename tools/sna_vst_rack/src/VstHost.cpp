#include "VstHost.h"
#include "RackTui.h"
#include <iostream>
#include <fstream>
#include <filesystem>
#include <map>
#include <deque>
#include <mutex>
#include <chrono>
#include <cmath>
#include <numbers>
#include <stacktrace>
#include <format>
#include <shlobj.h>
#pragma comment(lib, "dbghelp.lib")

#include "public.sdk/source/vst/hosting/hostclasses.h"
#include "pluginterfaces/vst/ivstparameterchanges.h"
#include "public.sdk/source/vst/vstpresetfile.h"
#include "pluginterfaces/base/istringresult.h"

using namespace Steinberg;
using namespace Steinberg::Vst;

namespace Steinberg {
    DEF_CLASS_IID(IString)
    DEF_CLASS_IID(IStringResult)
}

static std::mutex gModuleCacheMutex;
static std::map<std::string, VST3::Hosting::Module::Ptr> gModuleCache;

static std::mutex gLogMutex;
static std::deque<LogEntry> gRecentLogs;
constexpr size_t kMaxLogEntries = 600;

static std::string GetLogFilePath() {
    char* appdata = nullptr;
    size_t len = 0;
    if (_dupenv_s(&appdata, &len, "APPDATA") == 0 && appdata != nullptr) {
        std::filesystem::path p = std::filesystem::path(appdata) / "sna-vst-rack";
        std::filesystem::create_directories(p);
        free(appdata);
        return (p / "rack_debug.log").string();
    }
    return "rack_debug.log";
}

static void LogToFile(const std::string& prefix, const std::string& message) {
    std::lock_guard<std::mutex> lock(gLogMutex);
    auto now = std::chrono::system_clock::now();
    auto time_t_val = std::chrono::system_clock::to_time_t(now);
    struct tm tm_buf;
    localtime_s(&tm_buf, &time_t_val);
    char timeStr[32];
    strftime(timeStr, sizeof(timeStr), "%H:%M:%S", &tm_buf);

    static std::string logPath = GetLogFilePath();
    std::ofstream ofs(logPath, std::ios::app);
    if (ofs.is_open()) {
        ofs << "[" << timeStr << "]" << prefix << " " << message << "\n";
    }
    OutputDebugStringA((prefix + " " + message + "\n").c_str());

    gRecentLogs.push_back({ timeStr, prefix, message });
    if (gRecentLogs.size() > kMaxLogEntries) {
        gRecentLogs.pop_front();
    }
}

void LogInfo(const std::string& message) { LogToFile("[INFO]", message); }
void LogWarning(const std::string& message) { LogToFile("[WARN]", message); }
void LogError(const std::string& message) { LogToFile("[ERR ]", message); }
void LogDebug(const std::string& message) { LogToFile("[DBG ]", message); }

std::vector<LogEntry> GetRecentLogs() {
    std::lock_guard<std::mutex> lock(gLogMutex);
    return std::vector<LogEntry>(gRecentLogs.begin(), gRecentLogs.end());
}

void ClearLogs() {
    std::lock_guard<std::mutex> lock(gLogMutex);
    gRecentLogs.clear();
}

static std::wstring utf8ToUtf16(const std::string& utf8str) {
    if (utf8str.empty()) return std::wstring();
    int size = MultiByteToWideChar(CP_UTF8, 0, &utf8str[0], (int)utf8str.size(), NULL, 0);
    std::wstring utf16str(size, 0);
    MultiByteToWideChar(CP_UTF8, 0, &utf8str[0], (int)utf8str.size(), &utf16str[0], size);
    return utf16str;
}

class MemoryStreamHelper : public Steinberg::IBStream {
private:
    std::vector<char> data;
    int64_t position = 0;
    uint32_t refCount = 1;
public:
    virtual ~MemoryStreamHelper() {}

    tresult PLUGIN_API queryInterface(const TUID _iid, void** obj) override {
        if (memcmp(_iid, Steinberg::FUnknown::iid, 16) == 0 ||
            memcmp(_iid, Steinberg::IBStream::iid, 16) == 0) {
            addRef();
            *obj = this;
            return kResultOk;
        }
        *obj = nullptr;
        return kNoInterface;
    }
    uint32 PLUGIN_API addRef() override { return ++refCount; }
    uint32 PLUGIN_API release() override {
        if (--refCount == 0) {
            delete this;
            return 0;
        }
        return refCount;
    }

    tresult PLUGIN_API read(void* buffer, int32 numBytes, int32* numBytesRead) override {
        int32 available = (int32)(data.size() - position);
        if (numBytes > available) numBytes = available;
        if (numBytes > 0) {
            memcpy(buffer, data.data() + position, numBytes);
            position += numBytes;
        }
        if (numBytesRead) *numBytesRead = numBytes;
        return kResultTrue;
    }
    tresult PLUGIN_API write(void* buffer, int32 numBytes, int32* numBytesWritten) override {
        if (position + numBytes > (int64_t)data.size()) {
            data.resize((size_t)(position + numBytes));
        }
        if (numBytes > 0) {
            memcpy(data.data() + position, buffer, numBytes);
            position += numBytes;
        }
        if (numBytesWritten) *numBytesWritten = numBytes;
        return kResultTrue;
    }
    tresult PLUGIN_API seek(int64 pos, int32 mode, int64* result) override {
        if (mode == Steinberg::IBStream::kIBSeekSet) position = pos;
        else if (mode == Steinberg::IBStream::kIBSeekCur) position += pos;
        else if (mode == Steinberg::IBStream::kIBSeekEnd) position = data.size() + pos;
        if (position < 0) position = 0;
        if (position > (int64_t)data.size()) position = data.size();
        if (result) *result = position;
        return kResultTrue;
    }
    tresult PLUGIN_API tell(int64* pos) override {
        if (pos) *pos = position;
        return kResultTrue;
    }
    const std::vector<char>& getData() const { return data; }
};

class ComponentHandlerHelper : public Steinberg::Vst::IComponentHandler {
private:
    uint32_t refCount = 1;
    VstPlugin* plugin;
public:
    ComponentHandlerHelper(VstPlugin* p) : plugin(p) {}
    virtual ~ComponentHandlerHelper() {}

    tresult PLUGIN_API queryInterface(const TUID _iid, void** obj) override {
        if (memcmp(_iid, Steinberg::FUnknown::iid, 16) == 0 ||
            memcmp(_iid, Steinberg::Vst::IComponentHandler::iid.toTUID(), 16) == 0) {
            addRef();
            *obj = this;
            return kResultOk;
        }
        *obj = nullptr;
        return kNoInterface;
    }
    uint32 PLUGIN_API addRef() override { return ++refCount; }
    uint32 PLUGIN_API release() override {
        if (--refCount == 0) {
            delete this;
            return 0;
        }
        return refCount;
    }

    tresult PLUGIN_API beginEdit(ParamID /*id*/) override { return kResultOk; }
    tresult PLUGIN_API performEdit(ParamID id, ParamValue value) override;
    tresult PLUGIN_API endEdit(ParamID /*id*/) override { return kResultOk; }
    tresult PLUGIN_API restartComponent(int32 /*flags*/) override { return kResultOk; }
};

class ParamValueQueueHelper : public Steinberg::Vst::IParamValueQueue {
private:
    uint32_t refCount = 1;
    ParamID id;
    ParamValue value;
public:
    ParamValueQueueHelper(ParamID id, ParamValue val) : id(id), value(val) {}
    virtual ~ParamValueQueueHelper() {}

    tresult PLUGIN_API queryInterface(const TUID _iid, void** obj) override {
        if (memcmp(_iid, Steinberg::FUnknown::iid, 16) == 0 ||
            memcmp(_iid, Steinberg::Vst::IParamValueQueue::iid.toTUID(), 16) == 0) {
            addRef();
            *obj = this;
            return kResultOk;
        }
        *obj = nullptr;
        return kNoInterface;
    }
    uint32 PLUGIN_API addRef() override { return ++refCount; }
    uint32 PLUGIN_API release() override {
        if (--refCount == 0) {
            delete this;
            return 0;
        }
        return refCount;
    }

    ParamID PLUGIN_API getParameterId() override { return id; }
    int32 PLUGIN_API getPointCount() override { return 1; }
    tresult PLUGIN_API getPoint(int32 index, int32& sampleOffset, ParamValue& val) override {
        if (index == 0) {
            sampleOffset = 0;
            val = value;
            return kResultTrue;
        }
        return kResultFalse;
    }
    tresult PLUGIN_API addPoint(int32 /*sampleOffset*/, ParamValue val, int32& index) override {
        value = val;
        index = 0;
        return kResultTrue;
    }
};

class ParameterChangesHelper : public Steinberg::Vst::IParameterChanges {
private:
    uint32_t refCount = 1;
    std::vector<Steinberg::IPtr<ParamValueQueueHelper>> queues;
public:
    virtual ~ParameterChangesHelper() {}

    void clear() { queues.clear(); }
    void addChange(ParamID id, ParamValue value) {
        queues.push_back(Steinberg::owned(new ParamValueQueueHelper(id, value)));
    }

    tresult PLUGIN_API queryInterface(const TUID _iid, void** obj) override {
        if (memcmp(_iid, Steinberg::FUnknown::iid, 16) == 0 ||
            memcmp(_iid, Steinberg::Vst::IParameterChanges::iid.toTUID(), 16) == 0) {
            addRef();
            *obj = this;
            return kResultOk;
        }
        *obj = nullptr;
        return kNoInterface;
    }
    uint32 PLUGIN_API addRef() override { return ++refCount; }
    uint32 PLUGIN_API release() override {
        if (--refCount == 0) {
            delete this;
            return 0;
        }
        return refCount;
    }

    int32 PLUGIN_API getParameterCount() override { return (int32)queues.size(); }
    Steinberg::Vst::IParamValueQueue* PLUGIN_API getParameterData(int32 index) override {
        if (index >= 0 && index < (int32)queues.size()) {
            return queues[index].get();
        }
        return nullptr;
    }
    Steinberg::Vst::IParamValueQueue* PLUGIN_API addParameterData(const ParamID& id, int32& index) override {
        for (int i = 0; i < (int)queues.size(); ++i) {
            if (queues[i]->getParameterId() == id) {
                index = i;
                return queues[i].get();
            }
        }
        index = (int32)queues.size();
        auto q = owned(new ParamValueQueueHelper(id, 0.0));
        queues.push_back(q);
        return q.get();
    }
};

class PlugFrameHelper : public Steinberg::IPlugFrame {
private:
    HWND parentHwnd;
    VstPlugin* plugin;
    uint32_t refCount = 1;
public:
    PlugFrameHelper(HWND hwnd, VstPlugin* plugin = nullptr) : parentHwnd(hwnd), plugin(plugin) {}
    virtual ~PlugFrameHelper() {}

    tresult PLUGIN_API queryInterface(const TUID _iid, void** obj) override {
        if (memcmp(_iid, Steinberg::FUnknown::iid, 16) == 0 ||
            memcmp(_iid, Steinberg::IPlugFrame::iid.toTUID(), 16) == 0) {
            addRef();
            *obj = this;
            return kResultOk;
        }
        *obj = nullptr;
        return kNoInterface;
    }
    uint32 PLUGIN_API addRef() override { return ++refCount; }
    uint32 PLUGIN_API release() override {
        if (--refCount == 0) {
            delete this;
            return 0;
        }
        return refCount;
    }

    tresult PLUGIN_API resizeView(IPlugView* view, ViewRect* newSize) override {
        if (!newSize || !parentHwnd) return kInvalidArgument;
        if (plugin && plugin->inResize) return kResultFalse;

        int newWidth = newSize->right - newSize->left;
        int newHeight = newSize->bottom - newSize->top;
        if (newWidth <= 0 || newHeight <= 0) return kInvalidArgument;

        DWORD dwStyle = (DWORD)GetWindowLong(parentHwnd, GWL_STYLE);
        DWORD dwExStyle = (DWORD)GetWindowLong(parentHwnd, GWL_EXSTYLE);

        RECT rw = { 0, 0, newWidth, newHeight };
        AdjustWindowRectEx(&rw, dwStyle, FALSE, dwExStyle);

        if (plugin) {
            plugin->inResize = true;
            plugin->initialWidth = newWidth;
            plugin->initialHeight = newHeight;
            plugin->initialAspectRatio = (newHeight > 0) ? ((double)newWidth / (double)newHeight) : 1.0;
        }

        SetWindowPos(parentHwnd, nullptr, 0, 0, rw.right - rw.left, rw.bottom - rw.top, SWP_NOMOVE | SWP_NOZORDER | SWP_FRAMECHANGED);

        HWND child = GetWindow(parentHwnd, GW_CHILD);
        while (child) {
            SetWindowPos(child, nullptr, 0, 0, newWidth, newHeight, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
            child = GetWindow(child, GW_HWNDNEXT);
        }

        if (view) {
            Steinberg::ViewRect curSize;
            if (view->getSize(&curSize) != kResultTrue ||
                curSize.getWidth() != newWidth || curSize.getHeight() != newHeight) {
                view->onSize(newSize);
            }
        }

        if (plugin) {
            plugin->inResize = false;
        }

        return kResultOk;
    }
};

tresult PLUGIN_API ComponentHandlerHelper::performEdit(ParamID id, ParamValue value) {
    if (plugin) {
        plugin->OnParameterEdit(id, value);
    }
    return kResultOk;
}

VstPlugin::VstPlugin(const PluginPresetConfig& config, int orderIndex, VstChain* chain)
    : dllPath(config.path), presetPath(config.presetPath), presetData(config.presetData), customTitle(config.windowTitle),
      orderIndex(orderIndex), chain(chain), isBypassed(config.bypass), autoloadEnabled(config.autoload) {
    showUiDesired = config.showUi;
}

VstPlugin::~VstPlugin() {
    Unload();
}

void VstPlugin::OnParameterEdit(ParamID id, ParamValue value) {
    std::lock_guard<std::mutex> lock(paramMutex);
    for (auto& change : pendingParamChanges) {
        if (change.id == id) {
            change.value = value;
            return;
        }
    }
    pendingParamChanges.push_back({ id, value });
}

bool VstPlugin::Load(bool autoFocus) {
    isLoaded = false;
    std::string errorStr;
    {
        std::lock_guard<std::mutex> lock(gModuleCacheMutex);
        auto it = gModuleCache.find(dllPath);
        if (it != gModuleCache.end()) {
            module = it->second;
        } else {
            module = VST3::Hosting::Module::create(dllPath, errorStr);
            if (module) {
                gModuleCache[dllPath] = module;
            }
        }
    }

    if (!module) {
        LogError("Failed to load VST module: " + dllPath + " (error: " + errorStr + ")");
        return false;
    }

    const auto& factory = module->getFactory();
    for (auto& classInfo : factory.classInfos()) {
        if (classInfo.category() == kVstAudioEffectClass) {
            effectId = Steinberg::FUID::fromTUID(classInfo.ID().data());
            vstName = classInfo.name();
            component = factory.createInstance<IComponent>(classInfo.ID());
            break;
        }
    }

    if (!component) {
        LogError("No VST audio effect class found in: " + dllPath);
        return false;
    }

    IPtr<HostApplication> hostContext = owned(new HostApplication());
    if (component->initialize(hostContext) != kResultTrue) {
        LogError("Failed to initialize VST component: " + dllPath);
        return false;
    }

    // Activate all audio input and output buses (required for signal flow in VST3)
    int32 numInputBuses = component->getBusCount(MediaTypes::kAudio, BusDirections::kInput);
    for (int32 i = 0; i < numInputBuses; ++i) {
        component->activateBus(MediaTypes::kAudio, BusDirections::kInput, i, true);
    }
    int32 numOutputBuses = component->getBusCount(MediaTypes::kAudio, BusDirections::kOutput);
    for (int32 i = 0; i < numOutputBuses; ++i) {
        component->activateBus(MediaTypes::kAudio, BusDirections::kOutput, i, true);
    }

    if (component->queryInterface(IAudioProcessor::iid, (void**)&processor) != kResultTrue) {
        LogError("Component does not support IAudioProcessor: " + dllPath);
        return false;
    }

    SetupProcessing();

    TUID controllerCID;
    if (component->getControllerClassId(controllerCID) == kResultTrue && FUID(controllerCID).isValid()) {
        controller = factory.createInstance<IEditController>(controllerCID);
        if (controller) {
            controller->initialize(hostContext);
        }
    }

    if (!controller) {
        component->queryInterface(IEditController::iid, (void**)&controller);
    }

    if (controller) {
        Steinberg::IPtr<ComponentHandlerHelper> handler = Steinberg::owned(new ComponentHandlerHelper(this));
        controller->setComponentHandler(handler.get());

        IPtr<MemoryStreamHelper> stream = owned(new MemoryStreamHelper());
        if (component->getState(stream) == kResultTrue) {
            int64_t result = 0;
            stream->seek(0, Steinberg::IBStream::kIBSeekSet, &result);
            controller->setComponentState(stream);
        }

        IPtr<Steinberg::Vst::IConnectionPoint> componentConnection;
        IPtr<Steinberg::Vst::IConnectionPoint> controllerConnection;
        if (component->queryInterface(Steinberg::Vst::IConnectionPoint::iid, (void**)&componentConnection) == kResultTrue &&
            controller->queryInterface(Steinberg::Vst::IConnectionPoint::iid, (void**)&controllerConnection) == kResultTrue) {
            componentConnection->connect(controllerConnection);
            controllerConnection->connect(componentConnection);
        }
    }

    if (!presetData.empty()) {
        std::string rawData = PresetManager::Base64Decode(presetData);
        if (!rawData.empty()) {
            LoadPresetFromMemory(rawData);
            LogInfo("Loaded embedded preset data for: " + GetWindowTitle());
        }
    } else if (!presetPath.empty() && std::filesystem::exists(presetPath)) {
        LoadPreset(presetPath);
    }

    isLoaded = true;
    CheckUiState(showUiDesired, autoFocus);
    return true;
}

void VstPlugin::Unload() {
    if (view) {
        if (viewAttached) {
            view->setFrame(nullptr);
            view->removed();
            viewAttached = false;
        }
        view = nullptr;
    }
    if (hwnd) {
        KillTimer(hwnd, 1);
        DestroyWindow(hwnd);
        hwnd = nullptr;
    }

    if (component && controller) {
        IPtr<Steinberg::Vst::IConnectionPoint> componentConnection;
        IPtr<Steinberg::Vst::IConnectionPoint> controllerConnection;
        if (component->queryInterface(Steinberg::Vst::IConnectionPoint::iid, (void**)&componentConnection) == kResultTrue &&
            controller->queryInterface(Steinberg::Vst::IConnectionPoint::iid, (void**)&controllerConnection) == kResultTrue) {
            componentConnection->disconnect(controllerConnection);
            controllerConnection->disconnect(componentConnection);
        }
    }

    if (processor) {
        processor->setProcessing(false);
        processor = nullptr;
    }
    if (component) {
        component->setActive(false);
        component->terminate();
        component = nullptr;
    }
    if (controller) {
        controller->terminate();
        controller = nullptr;
    }
    module = nullptr;
}

void VstPlugin::SetupProcessing() {
    if (!processor || !component) return;

    this->currentSampleRate = 44100.0;
    this->currentBlockSize = 16384;

    ProcessSetup setup;
    setup.processMode = kRealtime;
    setup.symbolicSampleSize = kSample32;
    setup.maxSamplesPerBlock = this->currentBlockSize;
    setup.sampleRate = this->currentSampleRate;

    processor->setupProcessing(setup);
    component->setActive(true);
    processor->setProcessing(true);
}

void VstPlugin::SetSampleRateAndBlockSize(double sampleRate, int blockSize) {
    if (!processor || !component) return;

    int activeBlockSize = (blockSize > 0) ? blockSize : 1024;
    if (sampleRate == this->currentSampleRate && activeBlockSize == this->currentBlockSize) {
        return;
    }

    if (sampleRate != this->currentSampleRate) {
        totalSamplesProcessed = 0;
        streamStartSystemTime = std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count();
        this->currentSampleRate = sampleRate;
    }

    this->currentBlockSize = activeBlockSize;

    processor->setProcessing(false);
    component->setActive(false);

    ProcessSetup setup;
    setup.processMode = kRealtime;
    setup.symbolicSampleSize = kSample32;
    setup.maxSamplesPerBlock = (std::max)(16384, this->currentBlockSize);
    setup.sampleRate = this->currentSampleRate;

    processor->setupProcessing(setup);
    component->setActive(true);
    processor->setProcessing(true);
}

void VstPlugin::Reset() {
    totalSamplesProcessed = 0;
    streamStartSystemTime = 0;
    if (processor) {
        processor->setProcessing(false);
        processor->setProcessing(true);
    }
}

void VstPlugin::SavePreset(const std::string& path) {
    if (!component) return;
    IPtr<MemoryStreamHelper> stream = owned(new MemoryStreamHelper());
    if (Steinberg::Vst::PresetFile::savePreset(stream, effectId, component, controller)) {
        std::ofstream file(path, std::ios::binary);
        if (file) {
            file.write(stream->getData().data(), stream->getData().size());
            file.close();
            loadedPresetPath = path;
            presetPath = path;
            LogInfo("Preset saved successfully to: " + path);
        } else {
            LogError("Failed to open preset file for writing: " + path);
        }
    } else {
        LogError("Steinberg::Vst::PresetFile::savePreset failed for plugin: " + GetWindowTitle());
    }
}

std::string VstPlugin::SavePresetToMemory() {
    if (!component) return "";
    IPtr<MemoryStreamHelper> stream = owned(new MemoryStreamHelper());
    if (Steinberg::Vst::PresetFile::savePreset(stream, effectId, component, controller)) {
        return std::string(stream->getData().data(), stream->getData().size());
    }
    return "";
}

bool VstPlugin::LoadPresetFromMemory(const std::string& binaryData) {
    if (!component || binaryData.empty()) return false;
    IPtr<MemoryStreamHelper> stream = owned(new MemoryStreamHelper());
    int32_t written = 0;
    stream->write((void*)binaryData.data(), (int32_t)binaryData.size(), &written);
    int64_t pos = 0;
    stream->seek(0, Steinberg::IBStream::kIBSeekSet, &pos);
    return Steinberg::Vst::PresetFile::loadPreset(stream, effectId, component, controller);
}

void VstPlugin::LoadPreset(const std::string& path) {
    if (!component) return;
    std::ifstream file(path, std::ios::binary);
    if (!file) return;

    std::vector<char> buffer((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    file.close();

    IPtr<MemoryStreamHelper> stream = owned(new MemoryStreamHelper());
    if (!buffer.empty()) {
        int32_t written = 0;
        stream->write(buffer.data(), (int32_t)buffer.size(), &written);
    }
    int64_t pos = 0;
    stream->seek(0, Steinberg::IBStream::kIBSeekSet, &pos);

    if (Steinberg::Vst::PresetFile::loadPreset(stream, effectId, component, controller)) {
        loadedPresetPath = path;
    }
}

void VstPlugin::SetBypassed(bool b) {
    isBypassed.store(b);
    PresetManager::Instance().UpdatePluginBypass(dllPath, b);
}

void VstPlugin::ToggleBypass() {
    bool current = isBypassed.load();
    SetBypassed(!current);
}

void VstPlugin::SetWindowTitle(const std::string& title) {
    customTitle = title;
    if (hwnd && IsWindow(hwnd)) {
        std::wstring wTitle = utf8ToUtf16(GetWindowTitle());
        SetWindowTextW(hwnd, wTitle.c_str());
    }
}

void VstPlugin::SetShowUi(bool show) {
    showUiDesired = show;
    CheckUiState(show, false);
}

void VstPlugin::ToggleUi() {
    SetShowUi(!showUi);
}

void VstPlugin::UpdateTelemetry(float** outputs, int numSamples, int numChannels) {
    if (!outputs || numSamples <= 0 || numChannels <= 0) return;

    float peak = 0.0f;
    float sumSq = 0.0f;
    int chCount = (std::min)(numChannels, 2);

    for (int ch = 0; ch < chCount; ++ch) {
        const float* data = outputs[ch];
        if (!data) continue;
        for (int i = 0; i < numSamples; ++i) {
            float val = std::abs(data[i]);
            if (val > peak) peak = val;
            sumSq += val * val;
        }
    }

    float rms = std::sqrt(sumSq / (numSamples * chCount));
    constexpr float kLog10E = std::numbers::log10e_v<float>;
    float curPeakDb = (peak > 1e-15f) ? (20.0f * std::log(peak) * kLog10E) : kSilenceDb;
    float curRmsDb = (rms > 1e-15f) ? (20.0f * std::log(rms) * kLog10E) : kSilenceDb;

    auto now = std::chrono::steady_clock::now();
    float dt = std::chrono::duration<float>(now - lastTelemetryTime).count();
    lastTelemetryTime = now;
    if (dt > 1.0f) dt = 0.02f;

    float prevPeak = telemetry.peakDb.load(std::memory_order_relaxed);
    float decayRate = (std::clamp)(dt * 15.0f, 0.0f, 1.0f);
    float decayedPeak = std::lerp(prevPeak, curPeakDb, decayRate);
    float newPeak = (curPeakDb >= prevPeak) ? curPeakDb : (std::max)(curPeakDb, decayedPeak);
    telemetry.peakDb.store(newPeak, std::memory_order_relaxed);
    telemetry.rmsDb.store(curRmsDb, std::memory_order_relaxed);

    // Track all-time max peak
    float prevMax = telemetry.maxPeakDb.load(std::memory_order_relaxed);
    if (curPeakDb > prevMax) {
        telemetry.maxPeakDb.store(curPeakDb, std::memory_order_relaxed);
    }

    // Inter-Sample Peak overshoot (> 0.0 dBFS)
    if (curPeakDb > 0.0f) {
        telemetry.truePeakIspDb.store(curPeakDb, std::memory_order_relaxed);
    } else {
        float prevIsp = telemetry.truePeakIspDb.load(std::memory_order_relaxed);
        if (prevIsp > -90.0f) {
            float ispDecayRate = (std::clamp)(dt * 25.0f, 0.0f, 1.0f);
            float decayedIsp = std::lerp(prevIsp, kSilenceDb, ispDecayRate);
            telemetry.truePeakIspDb.store((std::max)(kSilenceDb, decayedIsp), std::memory_order_relaxed);
        }
    }

    // Peak-hold dot (holds for 500ms before decaying)
    float prevHold = telemetry.peakHoldDb.load(std::memory_order_relaxed);
    if (curPeakDb >= prevHold) {
        telemetry.peakHoldDb.store(curPeakDb, std::memory_order_relaxed);
        telemetry.peakHoldTime = now;
    } else {
        auto holdElapsed = std::chrono::duration_cast<std::chrono::milliseconds>(now - telemetry.peakHoldTime).count();
        if (holdElapsed > 500) {
            float holdDecayRate = (std::clamp)(dt * 20.0f, 0.0f, 1.0f);
            float decayedHold = std::lerp(prevHold, newPeak, holdDecayRate);
            telemetry.peakHoldDb.store((std::max)(newPeak, decayedHold), std::memory_order_relaxed);
        }
    }
}

void VstPlugin::ResetMaxPeak() {
    telemetry.maxPeakDb.store(kSilenceDb, std::memory_order_relaxed);
    telemetry.peakHoldDb.store(kSilenceDb, std::memory_order_relaxed);
    telemetry.truePeakIspDb.store(kSilenceDb, std::memory_order_relaxed);
}

static int FilterVstException(unsigned int code, struct _EXCEPTION_POINTERS* ep, const char* pluginName) {
    void* faultAddress = nullptr;
    if (ep && ep->ExceptionRecord) {
        faultAddress = ep->ExceptionRecord->ExceptionAddress;
    }

    try {
        auto trace = std::stacktrace::current();
        std::string traceStr = std::to_string(trace);
        std::string msg = std::format(
            "CRASH DETECTED in VST3 plugin '{}': SEH exception code 0x{:08X} at fault address {:p}\nStacktrace:\n{}",
            pluginName ? pluginName : "Unknown", code, faultAddress, traceStr
        );
        LogError(msg);
    } catch (...) {
        LogError("CRASH DETECTED in VST3 plugin: failed to capture stacktrace");
    }

    return EXCEPTION_EXECUTE_HANDLER;
}

static bool SafeVstProcess(Steinberg::Vst::IAudioProcessor* proc, Steinberg::Vst::ProcessData& data, const char* pluginName) {
    __try {
        proc->process(data);
        return true;
    }
    __except (FilterVstException(GetExceptionCode(), GetExceptionInformation(), pluginName)) {
        return false;
    }
}

void VstPlugin::Process(float** inputs, float** outputs, int numSamples, int numChannels) {
    if (!isLoaded || isBypassed.load() || !processor || isAttachingView) {
        if (inputs && outputs && inputs != outputs) {
            for (int c = 0; c < numChannels; ++c) {
                if (inputs[c] && outputs[c]) {
                    memcpy(outputs[c], inputs[c], numSamples * sizeof(float));
                }
            }
        }
        UpdateTelemetry(outputs, numSamples, numChannels);
        return;
    }

    ProcessContext context;
    memset(&context, 0, sizeof(ProcessContext));
    context.sampleRate = this->currentSampleRate;
    context.projectTimeSamples = totalSamplesProcessed;
    context.continousTimeSamples = totalSamplesProcessed;

    auto now = std::chrono::steady_clock::now();
    int64_t osTimeNs = (int64_t)std::chrono::duration_cast<std::chrono::nanoseconds>(now.time_since_epoch()).count();

    if (streamStartSystemTime == 0) {
        streamStartSystemTime = osTimeNs;
    }

    double sRate = (this->currentSampleRate > 0) ? this->currentSampleRate : 44100.0;
    int64_t idealSystemTimeNs = streamStartSystemTime + 
        (int64_t)((double)totalSamplesProcessed * 1000000000.0 / sRate);

    // Asymmetric drift guard:
    // Allow idealSystemTimeNs to lead OS time naturally by up to 2000ms (hardware pre-buffering),
    // but resync if it falls behind by more than 200ms (actual audio starvation / pause / seek).
    // Using 200ms prevents false-positive clock jumps on large (30ms-50ms) hardware buffers.
    if (osTimeNs - idealSystemTimeNs > 200000000LL || idealSystemTimeNs - osTimeNs > 2000000000LL) {
        streamStartSystemTime = osTimeNs - (int64_t)((double)totalSamplesProcessed * 1000000000.0 / sRate);
        idealSystemTimeNs = osTimeNs;
    }

    context.systemTime = idealSystemTimeNs;
    context.tempo = 120.0;
    context.timeSigNumerator = 4;
    context.timeSigDenominator = 4;
    context.projectTimeMusic = (sRate > 0)
        ? ((double)totalSamplesProcessed / sRate * (context.tempo / 60.0))
        : 0.0;
    context.barPositionMusic = std::floor(context.projectTimeMusic / 4.0) * 4.0;
    context.state = ProcessContext::kPlaying |
                    ProcessContext::kSystemTimeValid |
                    ProcessContext::kContTimeValid |
                    ProcessContext::kTempoValid |
                    ProcessContext::kTimeSigValid |
                    ProcessContext::kProjectTimeMusicValid |
                    ProcessContext::kBarPositionValid;

    totalSamplesProcessed += numSamples;

    ProcessData data;
    data.processContext = &context;
    data.numSamples = numSamples;
    data.numInputs = 1;
    data.numOutputs = 1;

    AudioBusBuffers inputBus;
    inputBus.numChannels = numChannels;
    inputBus.silenceFlags = 0;
    inputBus.channelBuffers32 = inputs;
    data.inputs = &inputBus;

    AudioBusBuffers outputBus;
    outputBus.numChannels = numChannels;
    outputBus.silenceFlags = 0;
    outputBus.channelBuffers32 = outputs;
    data.outputs = &outputBus;

    ParameterChangesHelper inputChanges;
    {
        std::lock_guard<std::mutex> lock(paramMutex);
        for (const auto& change : pendingParamChanges) {
            inputChanges.addChange(change.id, change.value);
        }
        pendingParamChanges.clear();
    }
    data.inputParameterChanges = &inputChanges;

    ParameterChangesHelper outputChanges;
    data.outputParameterChanges = &outputChanges;

    bool ok = SafeVstProcess(processor, data, vstName.c_str());
    if (!ok) {
        isBypassed.store(true);
        LogWarning(std::format("VST3 plugin '{}' crashed during process() and has been automatically bypassed.", vstName));
        if (inputs && outputs && inputs != outputs) {
            for (int c = 0; c < numChannels; ++c) {
                if (inputs[c] && outputs[c]) {
                    memcpy(outputs[c], inputs[c], numSamples * sizeof(float));
                }
            }
        }
        UpdateTelemetry(outputs, numSamples, numChannels);
        return;
    }

    if (outputChanges.getParameterCount() > 0) {
        std::lock_guard<std::mutex> lock(outputParamMutex);
        for (int i = 0; i < outputChanges.getParameterCount(); ++i) {
            auto q = outputChanges.getParameterData(i);
            if (q && q->getPointCount() > 0) {
                int32 offset = 0;
                ParamValue val = 0.0;
                if (q->getPoint(q->getPointCount() - 1, offset, val) == kResultTrue) {
                    latestOutputParams[q->getParameterId()] = val;
                }
            }
        }
    }

    UpdateTelemetry(outputs, numSamples, numChannels);
}

void VstPlugin::CheckUiState(bool desiredShowUi, bool desiredAutoFocus) {
    bool showUiChanged = (desiredShowUi != this->showUi);
    bool autoFocusChanged = (desiredAutoFocus != this->autoFocus);

    this->showUi = desiredShowUi;
    this->autoFocus = desiredAutoFocus;

    bool justCreated = false;
    if (desiredShowUi && !hwnd) {
        if (!controller) {
            LogWarning("Cannot open UI for '" + GetWindowTitle() + "': plugin has no IEditController");
            this->showUi = false;
            return;
        }
        isAttachingView = true;
        justCreated = true;

        if (!view) {
            view = controller->createView(ViewType::kEditor);
        }

        if (!view) {
            LogWarning("Cannot open UI for '" + GetWindowTitle() + "': createView(kEditor) returned null");
            this->showUi = false;
            isAttachingView = false;
            return;
        }

        WNDCLASSEX wc = { 0 };
        wc.cbSize = sizeof(WNDCLASSEX);
        wc.lpfnWndProc = VstPlugin::WindowProc;
        wc.hInstance = GetModuleHandle(nullptr);
        wc.lpszClassName = L"SnaVstRack_PluginWindow";
        wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
        RegisterClassEx(&wc);

        std::wstring wTitle = utf8ToUtf16(GetWindowTitle());
        isResizableByHost = (view->canResize() == kResultTrue);

        DWORD dwExStyle = WS_EX_DLGMODALFRAME;
        DWORD dwStyle = WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX | WS_CLIPCHILDREN | WS_CLIPSIBLINGS;
        if (isResizableByHost) {
            dwStyle |= WS_THICKFRAME | WS_MAXIMIZEBOX;
        }

        auto savedState = PresetManager::Instance().GetPluginRuntimeState(dllPath);
        int posX = (savedState.windowX > 0) ? savedState.windowX : CW_USEDEFAULT;
        int posY = (savedState.windowY > 0) ? savedState.windowY : CW_USEDEFAULT;

        hwnd = CreateWindowEx(
            dwExStyle, wc.lpszClassName, wTitle.c_str(),
            dwStyle, posX, posY, 800, 600,
            nullptr, nullptr, wc.hInstance, this);

        if (!hwnd) {
            LogError("Cannot open UI for '" + GetWindowTitle() + "': CreateWindowEx failed (" + std::to_string(GetLastError()) + ")");
            this->showUi = false;
            isAttachingView = false;
            return;
        }

        if (view) {
            Steinberg::IPtr<Steinberg::IPlugFrame> plugFrame = Steinberg::owned(new PlugFrameHelper(hwnd, this));
            view->setFrame(plugFrame.get());
            view->attached((void*)hwnd, Steinberg::kPlatformTypeHWND);

            Steinberg::ViewRect rect;
            tresult sizeResult = view->getSize(&rect);
            int clientW = 800, clientH = 600;
            if (sizeResult == kResultTrue && (rect.right - rect.left > 0) && (rect.bottom - rect.top > 0)) {
                clientW = rect.right - rect.left;
                clientH = rect.bottom - rect.top;
            }

            initialWidth = clientW;
            initialHeight = clientH;
            initialAspectRatio = (initialHeight > 0) ? ((double)initialWidth / (double)initialHeight) : 1.0;

            RECT rw = { 0, 0, clientW, clientH };
            AdjustWindowRectEx(&rw, dwStyle, FALSE, dwExStyle);
            SetWindowPos(hwnd, nullptr, 0, 0, rw.right - rw.left, rw.bottom - rw.top, SWP_NOMOVE | SWP_NOZORDER | SWP_FRAMECHANGED);

            HWND child = GetWindow(hwnd, GW_CHILD);
            while (child) {
                SetWindowPos(child, nullptr, 0, 0, clientW, clientH, SWP_NOMOVE | SWP_NOZORDER);
                child = GetWindow(child, GW_HWNDNEXT);
            }
            viewAttached = true;
        }

        SetTimer(hwnd, 1, 16, nullptr);
        isAttachingView = false;
    }

    if (desiredShowUi && hwnd) {
        if (showUiChanged || autoFocusChanged || justCreated || !IsWindowVisible(hwnd)) {
            if (IsIconic(hwnd)) {
                ShowWindow(hwnd, SW_RESTORE);
            }
            ShowWindow(hwnd, SW_SHOWNA);
            SetWindowPos(hwnd, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
        }
    } else if (!desiredShowUi && hwnd) {
        ShowWindow(hwnd, SW_HIDE);
    }
}

LRESULT CALLBACK VstPlugin::WindowProc(HWND hwnd, UINT uMsg, WPARAM wParam, LPARAM lParam) {
    if (uMsg == WM_NCCREATE) {
        CREATESTRUCT* cs = (CREATESTRUCT*)lParam;
        SetWindowLongPtr(hwnd, GWLP_USERDATA, (LONG_PTR)cs->lpCreateParams);
    }

    VstPlugin* plugin = (VstPlugin*)GetWindowLongPtr(hwnd, GWLP_USERDATA);

    switch (uMsg) {
        case WM_MOVE: {
            if (plugin && plugin->hwnd) {
                RECT r;
                GetWindowRect(plugin->hwnd, &r);
                PresetManager::Instance().UpdatePluginWindowState(
                    plugin->GetPath(), r.left, r.top, r.right - r.left, r.bottom - r.top, plugin->GetShowUi());
            }
            break;
        }
        case WM_CLOSE: {
            if (plugin) {
                RECT r;
                GetWindowRect(hwnd, &r);
                PresetManager::Instance().UpdatePluginWindowState(
                    plugin->GetPath(), r.left, r.top, r.right - r.left, r.bottom - r.top, false);
                plugin->SetShowUi(false);
                ShowWindow(hwnd, SW_HIDE);
                if (plugin->chain) {
                    plugin->chain->SyncToSessionState();
                }
                return 0;
            }
            break;
        }
        case WM_TIMER: {
            if (plugin && plugin->controller) {
                std::flat_map<ParamID, ParamValue> copyParams;
                {
                    std::lock_guard<std::mutex> lock(plugin->outputParamMutex);
                    copyParams = plugin->latestOutputParams;
                    plugin->latestOutputParams.clear();
                }
                for (const auto& kv : copyParams) {
                    plugin->controller->setParamNormalized(kv.first, kv.second);
                }
            }
            break;
        }
        case WM_KEYDOWN: {
            if (wParam == 'S' && (GetKeyState(VK_CONTROL) & 0x8000)) {
                if (plugin) {
                    std::string pPath = plugin->GetPresetPath();
                    if (!pPath.empty()) {
                        plugin->SavePreset(pPath);
                    }
                    if (plugin->chain) {
                        plugin->chain->SyncToSessionState();
                    }
                    RackTui::Instance().ShowSavedToast();
                    LogInfo("Ctrl+S: Saved plugin state for '" + plugin->GetWindowTitle() + "' to active session");
                    return 0;
                }
            }
            break;
        }
        default:
            break;
    }

    return DefWindowProc(hwnd, uMsg, wParam, lParam);
}

// ---------------------------------------------------------------------------
// VstChain
// ---------------------------------------------------------------------------

VstChain::VstChain() {
    hostThreadRunning = true;
    hostThread = std::jthread(&VstChain::WatchThread, this);
    while (msgHwnd.load(std::memory_order_acquire) == nullptr) {
        msgHwnd.wait(nullptr);
    }
}

VstChain::~VstChain() {
    Shutdown();
}

void VstChain::Shutdown() {
    bool expected = true;
    if (hostThreadRunning.compare_exchange_strong(expected, false)) {
        DWORD tid = hostThreadId.load(std::memory_order_acquire);
        if (tid != 0) {
            PostThreadMessage(tid, WM_QUIT, 0, 0);
        }
        if (hostThread.joinable()) {
            hostThread.join();
        }
    } else if (hostThread.joinable()) {
        hostThread.join();
    }
    {
        std::lock_guard<std::mutex> lock(chainMutex);
        plugins.clear();
    }
    {
        std::lock_guard<std::mutex> mlock(gModuleCacheMutex);
        gModuleCache.clear();
    }
}

void VstChain::LoadPreset(const RackPreset& preset) {
    if (hostThreadId != 0 && GetCurrentThreadId() != hostThreadId && msgHwnd) {
        SendMessage(msgHwnd, WM_USER + 103, reinterpret_cast<WPARAM>(&preset), 0);
        return;
    }
    std::lock_guard<std::mutex> lock(chainMutex);
    currentPresetName = preset.name;
    plugins.clear();

    int order = 1;
    for (const auto& config : preset.plugins) {
        auto plugin = std::make_unique<VstPlugin>(config, order++, this);
        plugin->Load(false);
        plugin->SetSampleRateAndBlockSize(currentSampleRate, currentBlockSize);
        plugins.push_back(std::move(plugin));
    }
}

void VstChain::SwapPlugins(size_t i, size_t j) {
    std::lock_guard<std::mutex> lock(chainMutex);
    if (i < plugins.size() && j < plugins.size() && i != j) {
        std::swap(plugins[i], plugins[j]);
        for (size_t idx = 0; idx < plugins.size(); ++idx) {
            plugins[idx]->SetOrderIndex(static_cast<int>(idx + 1));
        }
    }
}

void VstChain::ToggleBypass(size_t i) {
    std::lock_guard<std::mutex> lock(chainMutex);
    if (i < plugins.size() && plugins[i]) {
        plugins[i]->ToggleBypass();
    }
}

void VstChain::ToggleUi(size_t i) {
    if (hostThreadId != 0 && GetCurrentThreadId() != hostThreadId && msgHwnd) {
        SendMessage(msgHwnd, WM_USER + 101, static_cast<WPARAM>(i), 0);
        return;
    }
    std::lock_guard<std::mutex> lock(chainMutex);
    if (i < plugins.size() && plugins[i]) {
        plugins[i]->ToggleUi();
    }
}

void VstChain::ResetAllMaxPeaks() {
    std::lock_guard<std::mutex> lock(chainMutex);
    for (auto& p : plugins) {
        if (p) p->ResetMaxPeak();
    }
}

bool VstChain::AddPlugin(const std::string& vst3Path, const std::string& windowTitle, size_t insertAt) {
    struct AddPluginReq {
        const std::string* path;
        const std::string* title;
        size_t index;
        bool success;
    };
    if (hostThreadId != 0 && GetCurrentThreadId() != hostThreadId && msgHwnd) {
        AddPluginReq req = { &vst3Path, &windowTitle, insertAt, false };
        SendMessage(msgHwnd, WM_USER + 105, reinterpret_cast<WPARAM>(&req), 0);
        return req.success;
    }

    std::lock_guard<std::mutex> lock(chainMutex);
    PluginPresetConfig config;
    config.path = vst3Path;
    config.windowTitle = windowTitle;
    config.bypass = false;
    config.autoload = true;
    config.showUi = false;

    auto newPlugin = std::make_unique<VstPlugin>(config, static_cast<int>(plugins.size() + 1), this);
    if (!newPlugin->Load(false)) {
        LogError("Failed to load plugin: " + vst3Path);
        return false;
    }
    newPlugin->SetSampleRateAndBlockSize(currentSampleRate, currentBlockSize);

    if (insertAt < plugins.size()) {
        plugins.insert(plugins.begin() + insertAt, std::move(newPlugin));
    } else {
        plugins.push_back(std::move(newPlugin));
    }

    for (size_t idx = 0; idx < plugins.size(); ++idx) {
        if (plugins[idx]) {
            plugins[idx]->SetOrderIndex(static_cast<int>(idx + 1));
        }
    }
    LogInfo("Added plugin to chain: " + vst3Path);
    return true;
}

bool VstChain::RemovePlugin(size_t index) {
    if (hostThreadId != 0 && GetCurrentThreadId() != hostThreadId && msgHwnd) {
        BOOL res = (BOOL)SendMessage(msgHwnd, WM_USER + 106, static_cast<WPARAM>(index), 0);
        return res != FALSE;
    }

    std::lock_guard<std::mutex> lock(chainMutex);
    if (index >= plugins.size()) return false;

    std::string removedName = plugins[index]->GetWindowTitle();
    plugins.erase(plugins.begin() + index);

    for (size_t idx = 0; idx < plugins.size(); ++idx) {
        if (plugins[idx]) {
            plugins[idx]->SetOrderIndex(static_cast<int>(idx + 1));
        }
    }
    LogInfo("Removed plugin from chain: " + removedName);
    return true;
}

std::vector<PluginPresetConfig> VstChain::CapturePluginConfigs() {
    if (hostThreadId != 0 && GetCurrentThreadId() != hostThreadId && msgHwnd) {
        std::vector<PluginPresetConfig> outConfigs;
        SendMessage(msgHwnd, WM_USER + 107, reinterpret_cast<WPARAM>(&outConfigs), 0);
        return outConfigs;
    }

    std::lock_guard<std::mutex> lock(chainMutex);
    std::vector<PluginPresetConfig> cfgs;
    cfgs.reserve(plugins.size());
    for (auto& p : plugins) {
        if (!p) continue;
        PluginPresetConfig c;
        c.path = p->GetPath();
        c.presetPath = p->GetPresetPath();
        std::string rawPreset = p->SavePresetToMemory();
        if (!rawPreset.empty()) {
            c.presetData = PresetManager::Base64Encode(rawPreset);
            p->SetPresetData(c.presetData);
        } else {
            c.presetData = p->GetPresetData();
        }
        c.windowTitle = p->GetWindowTitle();
        c.bypass = p->IsBypassed();
        c.autoload = p->IsAutoloadEnabled();
        c.showUi = p->GetShowUi();
        cfgs.push_back(std::move(c));
    }
    return cfgs;
}

void VstChain::SyncToSessionState() {
    auto& session = PresetManager::Instance().GetSessionState();
    session.activeChain = CapturePluginConfigs();
    session.hasActiveChain = true;
    PresetManager::Instance().SaveSessionState();
}

size_t VstChain::GetPluginCount() const {
    return plugins.size();
}

VstPlugin* VstChain::GetPlugin(size_t index) {
    if (index < plugins.size()) {
        return plugins[index].get();
    }
    return nullptr;
}

void VstChain::SetSampleRateAndBlockSize(double sampleRate, int blockSize) {
    SetSampleRateAndBlockSizeForRange(0, plugins.size(), sampleRate, blockSize);
}

void VstChain::SetSampleRateAndBlockSizeForRange(size_t startIdx, size_t endIdx, double sampleRate, int blockSize) {
    int activeBlock = (blockSize > 0) ? blockSize : 1024;
    struct SRRangeReq { size_t start; size_t end; double rate; int bs; };
    if (hostThreadId != 0 && GetCurrentThreadId() != hostThreadId && msgHwnd) {
        SRRangeReq req = { startIdx, endIdx, sampleRate, activeBlock };
        SendMessage(msgHwnd, WM_USER + 104, reinterpret_cast<WPARAM>(&req), 0);
        return;
    }
    std::lock_guard<std::mutex> lock(chainMutex);
    this->currentSampleRate = sampleRate;
    this->currentBlockSize = activeBlock;
    size_t limit = (std::min)(endIdx, plugins.size());
    for (size_t i = startIdx; i < limit; ++i) {
        if (plugins[i]) {
            plugins[i]->SetSampleRateAndBlockSize(sampleRate, activeBlock);
        }
    }
}

void VstChain::Reset() {
    std::lock_guard<std::mutex> lock(chainMutex);
    for (auto& p : plugins) {
        p->Reset();
    }
}

void VstChain::Process(float* interleavedBuffer, int numSamples, int numChannels, int targetBlockSize) {
    ProcessRange(0, plugins.size(), interleavedBuffer, numSamples, numChannels, targetBlockSize);
}

void VstChain::ProcessRange(size_t startIdx, size_t endIdx, float* interleavedBuffer, int numSamples, int numChannels, int targetBlockSize) {
    std::lock_guard<std::mutex> lock(chainMutex);
    if (plugins.empty() || numSamples <= 0 || numChannels <= 0) return;
    if (startIdx >= plugins.size() || startIdx >= endIdx) return;

    size_t limit = (std::min)(endIdx, plugins.size());
    size_t channels = static_cast<size_t>(numChannels);
    size_t samples = static_cast<size_t>(numSamples);

    size_t requiredElements = channels * samples;
    if (planarData.size() < requiredElements) {
        planarData.resize(requiredElements);
    }
    if (planarChannelPointers.size() != channels) {
        planarChannelPointers.resize(channels);
    }

    using Extents2D = std::dextents<size_t, 2>;
    std::mdspan<float, Extents2D, std::layout_right> planarView(planarData.data(), channels, samples);
    std::mdspan<const float, Extents2D, std::layout_right> interleavedView(interleavedBuffer, samples, channels);

    for (size_t c = 0; c < channels; ++c) {
        planarChannelPointers[c] = &planarView[c, 0];
    }

    // De-interleave with std::mdspan
    for (size_t i = 0; i < samples; ++i) {
        for (size_t c = 0; c < channels; ++c) {
            planarView[c, i] = interleavedView[i, c];
        }
    }

    // Process each plugin in [startIdx, limit) sequentially
    for (size_t idx = startIdx; idx < limit; ++idx) {
        auto& plugin = plugins[idx];
        if (!plugin) continue;
        if (targetBlockSize > 0 && numSamples > targetBlockSize) {
            int offset = 0;
            while (offset < numSamples) {
                int chunkSize = (std::min)(targetBlockSize, numSamples - offset);
                for (size_t c = 0; c < channels; ++c) {
                    planarChannelPointers[c] = &planarView[c, static_cast<size_t>(offset)];
                }
                plugin->Process(planarChannelPointers.data(), planarChannelPointers.data(), chunkSize, numChannels);
                offset += chunkSize;
            }
        } else {
            for (size_t c = 0; c < channels; ++c) {
                planarChannelPointers[c] = &planarView[c, 0];
            }
            plugin->Process(planarChannelPointers.data(), planarChannelPointers.data(), numSamples, numChannels);
        }
    }

    // Interleave back with std::mdspan
    std::mdspan<float, Extents2D, std::layout_right> outInterleavedView(interleavedBuffer, samples, channels);
    for (size_t i = 0; i < samples; ++i) {
        for (size_t c = 0; c < channels; ++c) {
            outInterleavedView[i, c] = planarView[c, i];
        }
    }
}

LRESULT CALLBACK VstChain::ChainWindowProc(HWND hwnd, UINT uMsg, WPARAM wParam, LPARAM lParam) {
    if (uMsg == WM_NCCREATE) {
        CREATESTRUCT* cs = reinterpret_cast<CREATESTRUCT*>(lParam);
        SetWindowLongPtr(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
        return DefWindowProc(hwnd, uMsg, wParam, lParam);
    }

    VstChain* chain = reinterpret_cast<VstChain*>(GetWindowLongPtr(hwnd, GWLP_USERDATA));
    if (!chain) return DefWindowProc(hwnd, uMsg, wParam, lParam);

    if (uMsg == (WM_USER + 101)) {
        size_t idx = static_cast<size_t>(wParam);
        std::lock_guard<std::mutex> lock(chain->chainMutex);
        if (idx < chain->plugins.size() && chain->plugins[idx]) {
            chain->plugins[idx]->ToggleUi();
        }
        return 0;
    }
    if (uMsg == (WM_USER + 102)) {
        struct SRReq { double rate; int bs; };
        auto* req = reinterpret_cast<SRReq*>(wParam);
        if (req) {
            std::lock_guard<std::mutex> lock(chain->chainMutex);
            chain->currentSampleRate = req->rate;
            chain->currentBlockSize = req->bs;
            for (auto& p : chain->plugins) {
                p->SetSampleRateAndBlockSize(req->rate, req->bs);
            }
        }
        return 0;
    }
    if (uMsg == (WM_USER + 104)) {
        struct SRRangeReq { size_t start; size_t end; double rate; int bs; };
        auto* req = reinterpret_cast<SRRangeReq*>(wParam);
        if (req) {
            std::lock_guard<std::mutex> lock(chain->chainMutex);
            chain->currentSampleRate = req->rate;
            chain->currentBlockSize = req->bs;
            size_t limit = (std::min)(req->end, chain->plugins.size());
            for (size_t i = req->start; i < limit; ++i) {
                if (chain->plugins[i]) {
                    chain->plugins[i]->SetSampleRateAndBlockSize(req->rate, req->bs);
                }
            }
        }
        return 0;
    }
    if (uMsg == (WM_USER + 103)) {
        const auto* preset = reinterpret_cast<const RackPreset*>(wParam);
        if (preset) {
            std::lock_guard<std::mutex> lock(chain->chainMutex);
            chain->currentPresetName = preset->name;
            chain->plugins.clear();

            int order = 1;
            for (const auto& config : preset->plugins) {
                auto plugin = std::make_unique<VstPlugin>(config, order++, chain);
                plugin->Load(false);
                plugin->SetSampleRateAndBlockSize(chain->currentSampleRate, chain->currentBlockSize);
                chain->plugins.push_back(std::move(plugin));
            }
        }
        return 0;
    }
    if (uMsg == (WM_USER + 105)) {
        struct AddPluginReq {
            const std::string* path;
            const std::string* title;
            size_t index;
            bool success;
        };
        auto* req = reinterpret_cast<AddPluginReq*>(wParam);
        if (req && req->path) {
            std::lock_guard<std::mutex> lock(chain->chainMutex);
            PluginPresetConfig config;
            config.path = *req->path;
            config.windowTitle = req->title ? *req->title : "";
            config.bypass = false;
            config.autoload = true;
            config.showUi = false;

            auto newPlugin = std::make_unique<VstPlugin>(config, static_cast<int>(chain->plugins.size() + 1), chain);
            if (!newPlugin->Load(false)) {
                LogError("Failed to load plugin on host thread: " + config.path);
                req->success = false;
            } else {
                newPlugin->SetSampleRateAndBlockSize(chain->currentSampleRate, chain->currentBlockSize);
                if (req->index < chain->plugins.size()) {
                    chain->plugins.insert(chain->plugins.begin() + req->index, std::move(newPlugin));
                } else {
                    chain->plugins.push_back(std::move(newPlugin));
                }
                for (size_t idx = 0; idx < chain->plugins.size(); ++idx) {
                    if (chain->plugins[idx]) {
                        chain->plugins[idx]->SetOrderIndex(static_cast<int>(idx + 1));
                    }
                }
                req->success = true;
                LogInfo("Added plugin on host thread: " + config.path);
            }
        }
        return 0;
    }
    if (uMsg == (WM_USER + 106)) {
        size_t idx = static_cast<size_t>(wParam);
        std::lock_guard<std::mutex> lock(chain->chainMutex);
        if (idx < chain->plugins.size()) {
            std::string removedName = chain->plugins[idx]->GetWindowTitle();
            chain->plugins.erase(chain->plugins.begin() + idx);
            for (size_t i = 0; i < chain->plugins.size(); ++i) {
                if (chain->plugins[i]) {
                    chain->plugins[i]->SetOrderIndex(static_cast<int>(i + 1));
                }
            }
            LogInfo("Removed plugin on host thread: " + removedName);
            return TRUE;
        }
        return FALSE;
    }
    if (uMsg == (WM_USER + 107)) {
        auto* outCfgs = reinterpret_cast<std::vector<PluginPresetConfig>*>(wParam);
        if (outCfgs) {
            std::lock_guard<std::mutex> lock(chain->chainMutex);
            outCfgs->clear();
            outCfgs->reserve(chain->plugins.size());
            for (auto& p : chain->plugins) {
                if (!p) continue;
                PluginPresetConfig c;
                c.path = p->GetPath();
                c.presetPath = p->GetPresetPath();
                std::string rawPreset = p->SavePresetToMemory();
                if (!rawPreset.empty()) {
                    c.presetData = PresetManager::Base64Encode(rawPreset);
                    p->SetPresetData(c.presetData);
                } else {
                    c.presetData = p->GetPresetData();
                }
                c.windowTitle = p->GetWindowTitle();
                c.bypass = p->IsBypassed();
                c.autoload = p->IsAutoloadEnabled();
                c.showUi = p->GetShowUi();
                outCfgs->push_back(std::move(c));
            }
        }
        return 0;
    }

    return DefWindowProc(hwnd, uMsg, wParam, lParam);
}

void VstChain::WatchThread() {
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    hostThreadId.store(GetCurrentThreadId(), std::memory_order_release);
    hostThreadId.notify_all();

    WNDCLASSEX wc = { 0 };
    wc.cbSize = sizeof(WNDCLASSEX);
    wc.lpfnWndProc = VstChain::ChainWindowProc;
    wc.hInstance = GetModuleHandle(nullptr);
    wc.lpszClassName = L"SnaVstRack_MsgWindow";
    RegisterClassEx(&wc);

    HWND hwnd = CreateWindowEx(0, wc.lpszClassName, L"SnaVstRack_MsgWindow", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, wc.hInstance, this);
    msgHwnd.store(hwnd, std::memory_order_release);
    msgHwnd.notify_all();

    MSG msg;
    // Force message queue creation
    PeekMessage(&msg, nullptr, WM_USER, WM_USER, PM_NOREMOVE);

    while (hostThreadRunning) {
        BOOL bRet = GetMessage(&msg, nullptr, 0, 0);
        if (bRet == 0 || bRet == -1) {
            break;
        }
        TranslateMessage(&msg);
        DispatchMessage(&msg);
    }

    {
        std::lock_guard<std::mutex> lock(chainMutex);
        plugins.clear();
    }

    HWND toDestroy = msgHwnd.exchange(nullptr, std::memory_order_acq_rel);
    if (toDestroy) {
        DestroyWindow(toDestroy);
    }
    CoUninitialize();
}
