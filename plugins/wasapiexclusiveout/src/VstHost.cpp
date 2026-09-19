#include "VstHost.h"
#include <iostream>
#include <fstream>
#include <filesystem>
#include <map>
#include <mutex>
#include <chrono>
#include "toml.hpp"

using namespace Steinberg;
using namespace Steinberg::Vst;

#include "public.sdk/source/vst/hosting/hostclasses.h"
#include "pluginterfaces/vst/ivstparameterchanges.h"
#include "public.sdk/source/vst/vstpresetfile.h"
#include "pluginterfaces/base/istringresult.h"

namespace Steinberg {
    DEF_CLASS_IID (IString)
    DEF_CLASS_IID (IStringResult)
}

// Global static VST module cache to keep VST DLLs loaded in memory,
// avoiding expensive disk access/unloading on every track change.
static std::mutex gModuleCacheMutex;
static std::map<std::string, VST3::Hosting::Module::Ptr> gModuleCache;


// Helper to convert std::string to std::wstring
static std::wstring utf8ToUtf16(const std::string& utf8str) {
    if (utf8str.empty()) return std::wstring();
    int size = MultiByteToWideChar(CP_UTF8, 0, &utf8str[0], (int)utf8str.size(), NULL, 0);
    std::wstring utf16str(size, 0);
    MultiByteToWideChar(CP_UTF8, 0, &utf8str[0], (int)utf8str.size(), &utf16str[0], size);
    return utf16str;
}

// Simple in-memory implementation of IBStream for VST3 component-to-controller state sync
class MemoryStreamHelper : public Steinberg::IBStream {
private:
    std::vector<char> data;
    int64_t position = 0;
    uint32_t refCount = 1;
public:
    virtual ~MemoryStreamHelper() {}

    // Implement FUnknown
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

    tresult PLUGIN_API beginEdit(ParamID id) override {
        return kResultOk;
    }
    tresult PLUGIN_API performEdit(ParamID id, ParamValue value) override;
    tresult PLUGIN_API endEdit(ParamID id) override {
        return kResultOk;
    }
    tresult PLUGIN_API restartComponent(int32 flags) override {
        return kResultOk;
    }
};

class ParamValueQueueHelper : public Steinberg::Vst::IParamValueQueue {
private:
    ParamID id;
    ParamValue value;
    uint32_t refCount = 1;
public:
    ParamValueQueueHelper(ParamID id, ParamValue value) : id(id), value(value) {}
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
    tresult PLUGIN_API addPoint(int32 sampleOffset, ParamValue val, int32& index) override {
        value = val;
        index = 0;
        return kResultTrue;
    }
};

class ParameterChangesHelper : public Steinberg::Vst::IParameterChanges {
private:
    std::vector<IPtr<ParamValueQueueHelper>> queues;
    uint32_t refCount = 1;
public:
    ParameterChangesHelper() {}
    virtual ~ParameterChangesHelper() {}
    
    void addChange(ParamID id, ParamValue value) {
        queues.push_back(owned(new ParamValueQueueHelper(id, value)));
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

        if (plugin) plugin->inResize = true;

        SetWindowPos(parentHwnd, nullptr, 0, 0, rw.right - rw.left, rw.bottom - rw.top, SWP_NOMOVE | SWP_NOZORDER | SWP_FRAMECHANGED);

        // Reposition and size child windows to match new client area
        HWND child = GetWindow(parentHwnd, GW_CHILD);
        while (child) {
            SetWindowPos(child, nullptr, 0, 0, newWidth, newHeight, SWP_NOMOVE | SWP_NOZORDER);
            child = GetWindow(child, GW_HWNDNEXT);
        }

        if (view) {
            Steinberg::ViewRect curSize;
            if (view->getSize(&curSize) == kResultTrue &&
                (curSize.getWidth() != newWidth || curSize.getHeight() != newHeight)) {
                view->onSize(newSize);
            }
        }

        if (plugin) {
            plugin->initialWidth = newWidth;
            plugin->initialHeight = newHeight;
            plugin->initialAspectRatio = (newHeight > 0) ? ((double)newWidth / (double)newHeight) : 1.0;
            plugin->inResize = false;
        }

        return kResultOk;
    }
};

// ---------------------------------------------------------
// VstPlugin
// ---------------------------------------------------------

VstPlugin::VstPlugin(const std::string& path, const std::string& presetPath, bool showUi, int orderIndex, const std::string& customTitle, VstChain* chain)
    : dllPath(path), presetPath(presetPath), showUiDesired(showUi), orderIndex(orderIndex), customTitle(customTitle), chain(chain) {
    LogDebug("VstPlugin constructor for path: " + path + ", orderIndex: " + std::to_string(orderIndex) + ", customTitle: " + customTitle);
}

VstPlugin::~VstPlugin() {
    LogDebug("VstPlugin destructor");
    Unload();
}

tresult PLUGIN_API ComponentHandlerHelper::performEdit(ParamID id, ParamValue value) {
    if (plugin) {
        plugin->OnParameterEdit(id, value);
    }
    return kResultOk;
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
    LogDebug("VstPlugin::Load() start: " + dllPath);
    std::string errorStr;
    // Check cache first to keep DLL loaded and prevent heavy disk I/O on track changes
    {
        std::lock_guard<std::mutex> lock(gModuleCacheMutex);
        auto it = gModuleCache.find(dllPath);
        if (it != gModuleCache.end()) {
            module = it->second;
            LogDebug("VST Module retrieved from cache: " + dllPath);
        } else {
            module = VST3::Hosting::Module::create(dllPath, errorStr);
            if (module) {
                gModuleCache[dllPath] = module;
                LogDebug("VST Module loaded and cached: " + dllPath);
            }
        }
    }
    
    if (!module) {
        LogDebug("Failed to load VST3 module: " + errorStr);
        return false;
    }
    LogDebug("VST3 module loaded successfully");

    auto classInfos = module->getFactory().classInfos();
    bool found = false;
    for (const auto& info : classInfos) {
        LogDebug("Class category found: " + info.category() + ", name: " + info.name());
        if (info.category() == kVstAudioEffectClass) {
            this->effectId = FUID::fromTUID(info.ID().data());
            vstName = info.name();
            found = true;
            break;
        }
    }

    if (!found) {
        LogDebug("No audio effect class found in VST3 module");
        return false;
    }

    component = module->getFactory().createInstance<IComponent>(VST3::UID(this->effectId.toTUID()));
    if (!component) {
        LogDebug("Failed to create IComponent instance");
        return false;
    }
    LogDebug("IComponent instance created");

    if (component->queryInterface(IAudioProcessor::iid, (void**)&processor) != kResultTrue) {
        processor = nullptr;
        LogDebug("Failed to query IAudioProcessor");
    } else {
        LogDebug("IAudioProcessor queried successfully");
    }

    TUID controllerClassId;
    memset(controllerClassId, 0, sizeof(TUID));
    if (component->getControllerClassId(controllerClassId) == kResultTrue) {
        VST3::UID controllerId(controllerClassId);
        controller = module->getFactory().createInstance<IEditController>(controllerId);
    }

    if (!controller) {
        if (component->queryInterface(IEditController::iid, (void**)&controller) != kResultTrue) {
            controller = nullptr;
            LogDebug("Failed to query IEditController (optional)");
        } else {
            LogDebug("IEditController queried successfully from component");
        }
    } else {
        LogDebug("IEditController created successfully via class ID");
    }

    // Initialize component
    LogDebug("Initializing component...");
    IPtr<HostApplication> hostContext = owned(new HostApplication());
    if (component->initialize(hostContext) != kResultTrue) {
        LogDebug("Component initialization failed");
        return false;
    }
    LogDebug("Component initialized");
    
    // Activate all audio input and output buses (required for signal flow in VST3)
    int32 numInputBuses = component->getBusCount(MediaTypes::kAudio, BusDirections::kInput);
    for (int32 i = 0; i < numInputBuses; ++i) {
        component->activateBus(MediaTypes::kAudio, BusDirections::kInput, i, true);
    }
    int32 numOutputBuses = component->getBusCount(MediaTypes::kAudio, BusDirections::kOutput);
    for (int32 i = 0; i < numOutputBuses; ++i) {
        component->activateBus(MediaTypes::kAudio, BusDirections::kOutput, i, true);
    }
    LogDebug("Buses activated");
    
    if (controller) {
        LogDebug("Initializing controller...");
        controller->initialize(hostContext);
        
        IPtr<ComponentHandlerHelper> handler = owned(new ComponentHandlerHelper(this));
        controller->setComponentHandler(handler);
        LogDebug("Component handler set on controller");

        // Sync component state to controller
        IPtr<MemoryStreamHelper> stateStream = owned(new MemoryStreamHelper());
        if (component->getState(stateStream) == kResultTrue) {
            int64_t resultPos = 0;
            stateStream->seek(0, Steinberg::IBStream::kIBSeekSet, &resultPos);
            controller->setComponentState(stateStream);
            LogDebug("Synced component state to controller");
        } else {
            controller->setComponentState(nullptr);
        }

        // Establish connection between DSP (component) and UI (controller)
        IPtr<IConnectionPoint> componentConnection;
        IPtr<IConnectionPoint> controllerConnection;
        if (component->queryInterface(IConnectionPoint::iid, (void**)&componentConnection) == kResultTrue &&
            controller->queryInterface(IConnectionPoint::iid, (void**)&controllerConnection) == kResultTrue) {
            componentConnection->connect(controllerConnection);
            controllerConnection->connect(componentConnection);
            LogDebug("DSP and UI ConnectionPoints connected");
        }

        LogDebug("Controller initialized");
    }

    SetupProcessing();
    
    if (presetPath.empty() && chain && autoloadEnabled) {
        std::filesystem::path tomlPath(chain->GetConfigPath());
        std::filesystem::path tomlDir = tomlPath.parent_path();
        std::string filename = "plugin_" + std::to_string(orderIndex) + ".vstpreset";
        presetPath = (tomlDir / filename).string();
        LogDebug("Auto-mapped empty preset path to: " + presetPath);
    }
    
    if (!presetPath.empty() && std::filesystem::exists(presetPath)) {
        LoadPreset(presetPath);
    }
    
    CheckUiState(showUiDesired, autoFocus);

    LogDebug("VstPlugin::Load() succeeded");
    return true;
}

void VstPlugin::Unload() {
    LogDebug("VstPlugin::Unload() start");
    if (!presetPath.empty() && autoloadEnabled) {
        SavePreset(presetPath);
    }
    CheckUiState(false);

    if (component && controller) {
        IPtr<IConnectionPoint> componentConnection;
        IPtr<IConnectionPoint> controllerConnection;
        if (component->queryInterface(IConnectionPoint::iid, (void**)&componentConnection) == kResultTrue &&
            controller->queryInterface(IConnectionPoint::iid, (void**)&controllerConnection) == kResultTrue) {
            componentConnection->disconnect(controllerConnection);
            controllerConnection->disconnect(componentConnection);
            LogDebug("DSP and UI ConnectionPoints disconnected");
        }
    }

    if (processor) {
        LogDebug("Deactivating processor...");
        processor->setProcessing(false);
        processor = nullptr;
    }
    if (component) {
        LogDebug("Terminating component...");
        component->setActive(false);
        component->terminate();
        component = nullptr;
    }
    if (controller) {
        LogDebug("Terminating controller...");
        controller->terminate();
        controller = nullptr;
    }
    module = nullptr;
    LogDebug("VstPlugin::Unload() finished");
}

void VstPlugin::SetupProcessing() {
    LogDebug("VstPlugin::SetupProcessing() start");
    if (!processor || !component) {
        LogDebug("No processor or component present, skipping SetupProcessing");
        return;
    }
    
    this->currentSampleRate = 44100.0;
    this->currentBlockSize = 16384;
    
    ProcessSetup setup;
    setup.processMode = kRealtime;
    setup.symbolicSampleSize = kSample32;
    setup.maxSamplesPerBlock = this->currentBlockSize;
    setup.sampleRate = this->currentSampleRate;
    
    LogDebug("Setting setupProcessing on processor...");
    processor->setupProcessing(setup);
    LogDebug("Activating component...");
    component->setActive(true);
    LogDebug("Setting processing true on processor...");
    processor->setProcessing(true);
    LogDebug("VstPlugin::SetupProcessing() finished");
}

void VstPlugin::SetSampleRateAndBlockSize(double sampleRate, int blockSize) {
    if (!processor || !component) return;
    
    int activeBlockSize = (blockSize > 0) ? blockSize : 1024;

    if (sampleRate == this->currentSampleRate && activeBlockSize == this->currentBlockSize) {
        return;
    }
    
    LogDebug("VstPlugin::SetSampleRateAndBlockSize(" + std::to_string(sampleRate) + ", " + std::to_string(activeBlockSize) + ") start");
    
    // Reset sample timing counter and anchor timestamp ONLY on sample rate change.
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
    setup.maxSamplesPerBlock = this->currentBlockSize;
    setup.sampleRate = this->currentSampleRate;
    
    processor->setupProcessing(setup);
    component->setActive(true);
    processor->setProcessing(true);
    LogDebug("VstPlugin::SetSampleRateAndBlockSize() finished (maxSamplesPerBlock=" + std::to_string(this->currentBlockSize) + ")");
}

void VstPlugin::SavePreset(const std::string& path) {
    LogDebug("VstPlugin::SavePreset(" + path + ") start");
    if (!component) return;
    
    IPtr<MemoryStreamHelper> stream = owned(new MemoryStreamHelper());
    if (Steinberg::Vst::PresetFile::savePreset(stream, effectId, component, controller)) {
        std::ofstream file(path, std::ios::binary);
        if (file) {
            file.write(stream->getData().data(), stream->getData().size());
            file.close();
            LogDebug("Preset saved successfully to: " + path);
        } else {
            LogDebug("Failed to open preset file for writing: " + path);
        }
    } else {
        LogDebug("Failed to save preset to stream");
    }
}

void VstPlugin::LoadPreset(const std::string& path) {
    LogDebug("VstPlugin::LoadPreset(" + path + ") start");
    if (!component) return;
    
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        LogDebug("Failed to open preset file for reading: " + path);
        return;
    }
    std::vector<char> buffer((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    file.close();

    IPtr<MemoryStreamHelper> stream = owned(new MemoryStreamHelper());
    if (buffer.size() > 0) {
        int32_t written = 0;
        stream->write(buffer.data(), (int32_t)buffer.size(), &written);
    }
    int64_t pos = 0;
    stream->seek(0, Steinberg::IBStream::kIBSeekSet, &pos);

    if (Steinberg::Vst::PresetFile::loadPreset(stream, effectId, component, controller)) {
        loadedPresetPath = path;
        LogDebug("Preset loaded successfully from: " + path);
    } else {
        LogDebug("Failed to load preset from: " + path);
    }
}

void VstPlugin::Process(float** inputs, float** outputs, int numSamples, int numChannels) {
    if (!processor || isAttachingView) {
        if (inputs && outputs && inputs != outputs) {
            for (int c = 0; c < numChannels; ++c) {
                if (inputs[c] && outputs[c]) {
                    memcpy(outputs[c], inputs[c], numSamples * sizeof(float));
                }
            }
        }
        return;
    }
    
    // Construct a stable and monotonic ProcessContext to feed visualizers/meters/clocks
    // with reliable timing info, preventing visual stutter or timing anomalies.
    ProcessContext context;
    memset(&context, 0, sizeof(context));
    context.sampleRate = currentSampleRate;
    context.projectTimeSamples = totalSamplesProcessed;
    
    // Calculate idealized system time based on audio stream timeline
    int64_t idealSystemTimeNs = streamStartSystemTime + 
        (int64_t)((double)totalSamplesProcessed * 1000000000.0 / currentSampleRate);
    
    // Check OS time to prevent long-term drift (e.g. if paused or stalled)
    auto now = std::chrono::steady_clock::now();
    int64_t osTimeNs = (int64_t)std::chrono::duration_cast<std::chrono::nanoseconds>(now.time_since_epoch()).count();
    
    // If idealized stream time drifts from OS time by more than 50ms BEHIND (starving), 
    // or more than 2000ms AHEAD (huge buffer anomaly), resync the stream anchor.
    // Audio is naturally pre-buffered, so idealSystemTimeNs will ALWAYS be ahead of osTimeNs 
    // by the hardware buffer duration.
    if (osTimeNs - idealSystemTimeNs > 50000000 || idealSystemTimeNs - osTimeNs > 2000000000) {
        streamStartSystemTime = osTimeNs - (int64_t)((double)totalSamplesProcessed * 1000000000.0 / currentSampleRate);
        idealSystemTimeNs = osTimeNs;
    }
    
    context.systemTime = idealSystemTimeNs;
    
    context.state = ProcessContext::kPlaying | ProcessContext::kSystemTimeValid | ProcessContext::kContTimeValid | ProcessContext::kProjectTimeMusicValid;
    context.continousTimeSamples = totalSamplesProcessed;
    
    // Provide default friendly musical info (120 BPM, 4/4 time signature)
    context.tempo = 120.0;
    context.timeSigNumerator = 4;
    context.timeSigDenominator = 4;
    context.projectTimeMusic = (currentSampleRate > 0)
        ? ((double)totalSamplesProcessed / currentSampleRate * (context.tempo / 60.0))
        : 0.0;
    context.barPositionMusic = std::floor(context.projectTimeMusic / 4.0) * 4.0;
    context.state |= ProcessContext::kTempoValid | ProcessContext::kTimeSigValid | ProcessContext::kProjectTimeMusicValid | ProcessContext::kBarPositionValid;

    // Monotonically advance the audio sample counter
    totalSamplesProcessed += numSamples;
    
    ProcessData data;
    data.processMode = kRealtime;
    data.symbolicSampleSize = kSample32;
    data.numInputs = 1;
    data.numOutputs = 1;
    data.numSamples = numSamples;
    data.processContext = &context;
    
    AudioBusBuffers inBus;
    inBus.numChannels = numChannels;
    inBus.silenceFlags = 0;
    inBus.channelBuffers32 = inputs;
    
    AudioBusBuffers outBus;
    outBus.numChannels = numChannels;
    outBus.silenceFlags = 0;
    outBus.channelBuffers32 = outputs;
    
    data.inputs = &inBus;
    data.outputs = &outBus;
    
    IPtr<ParameterChangesHelper> paramChanges = nullptr;
    {
        std::lock_guard<std::mutex> lock(paramMutex);
        if (!pendingParamChanges.empty()) {
            paramChanges = owned(new ParameterChangesHelper());
            for (const auto& change : pendingParamChanges) {
                paramChanges->addChange(change.id, change.value);
            }
            pendingParamChanges.clear();
        }
    }
    data.inputParameterChanges = paramChanges ? paramChanges.get() : nullptr;
    
    // Allocate and assign output parameter changes to collect meters/LED levels
    IPtr<ParameterChangesHelper> outParamChanges = owned(new ParameterChangesHelper());
    data.outputParameterChanges = outParamChanges.get();
    
    processor->process(data);
    
    // Queue output parameter changes to UI thread safely without blocking audio thread
    int32 numOutChanges = outParamChanges->getParameterCount();
    if (numOutChanges > 0) {
        std::unique_lock<std::mutex> lock(outputParamMutex, std::defer_lock);
        if (lock.try_lock()) {
            for (int32 i = 0; i < numOutChanges; ++i) {
                if (auto* queue = outParamChanges->getParameterData(i)) {
                    int32 numPoints = queue->getPointCount();
                    if (numPoints > 0) {
                        int32 sampleOffset = 0;
                        ParamValue val = 0.0;
                        if (queue->getPoint(numPoints - 1, sampleOffset, val) == kResultTrue) {
                            latestOutputParams[queue->getParameterId()] = val;
                        }
                    }
                }
            }
        }
    }
}

void VstPlugin::CheckUiState(bool desiredShowUi, bool desiredAutoFocus) {
    bool showUiChanged = (desiredShowUi != this->showUi);
    bool autoFocusChanged = (desiredAutoFocus != this->autoFocus);
    bool justCreated = false;

    this->showUi = desiredShowUi;
    this->autoFocus = desiredAutoFocus;

    LogDebug("VstPlugin::CheckUiState(showUi=" + std::to_string(desiredShowUi) + 
             ", autoFocus=" + std::to_string(desiredAutoFocus) + ") start");

    if (desiredShowUi && !hwnd && controller) {
        justCreated = true;
        isAttachingView = true;
        LogDebug("Attempting to obtain IPlugView on UI thread...");
        Steinberg::IPlugView* rawView = controller->createView(Steinberg::Vst::ViewType::kEditor);
        if (rawView) {
            view = IPtr<Steinberg::IPlugView>(rawView, false);
            LogDebug("IPlugView created via createView() on UI thread");
        } else {
            LogDebug("createView() failed on UI thread, falling back to queryInterface...");
            Steinberg::IPlugView* queriedView = nullptr;
            if (controller->queryInterface(Steinberg::IPlugView::iid, (void**)&queriedView) == kResultTrue) {
                view = IPtr<Steinberg::IPlugView>(queriedView, false);
                LogDebug("IPlugView obtained via queryInterface on UI thread");
            }
        }

        if (!view) {
            LogDebug("IPlugView not supported by this controller.");
            return;
        }

        // Use a unique class name per-instance to prevent conflicts when hosting multiple plugins
        std::wstring className = L"VstHostWindow_" + std::to_wstring((uintptr_t)this);

        WNDCLASS wc = { 0 };
        wc.lpfnWndProc = WindowProc;
        wc.hInstance = GetModuleHandle(nullptr);
        wc.lpszClassName = className.c_str();
        RegisterClass(&wc);

        std::wstring wTitle;
        if (!customTitle.empty()) {
            wTitle = utf8ToUtf16(customTitle);
        } else {
            char indexStr[16];
            sprintf_s(indexStr, "%02d", orderIndex);
            std::string autoTitle = std::string(indexStr) + " - " + (vstName.empty() ? "VST3 Plugin" : vstName);
            wTitle = utf8ToUtf16(autoTitle);
        }

        isResizableByHost = (view->canResize() == kResultTrue);

        DWORD dwExStyle = WS_EX_DLGMODALFRAME;
        DWORD dwStyle = WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX | WS_CLIPCHILDREN | WS_CLIPSIBLINGS;
        if (isResizableByHost) {
            dwStyle |= WS_THICKFRAME | WS_MAXIMIZEBOX;
        }

        hwnd = CreateWindowEx(
            dwExStyle, wc.lpszClassName, wTitle.c_str(),
            dwStyle, CW_USEDEFAULT, CW_USEDEFAULT, 800, 600,
            nullptr, nullptr, wc.hInstance, this);
            
        SendMessage(hwnd, WM_SETICON, ICON_SMALL, (LPARAM)nullptr);
        SendMessage(hwnd, WM_SETICON, ICON_BIG, (LPARAM)nullptr);
        SetWindowPos(hwnd, nullptr, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_FRAMECHANGED);
            
        LogDebug("Window created, attaching view...");
        if (view) {
            // Create and set the plug frame helper before attaching so VSTGUI can query host properties
            Steinberg::IPtr<Steinberg::IPlugFrame> plugFrame = Steinberg::owned(new PlugFrameHelper(hwnd, this));
            view->setFrame(plugFrame.get());

            // 1. Attach the view first. This loads the XML, parses sizes, and sets up VSTGUI.
            view->attached((void*)hwnd, Steinberg::kPlatformTypeHWND);
            
            // Re-check canResize after attach in case plugin initialized it during attached()
            bool canResizeAfter = (view->canResize() == kResultTrue);
            if (canResizeAfter != isResizableByHost) {
                isResizableByHost = canResizeAfter;
                dwStyle = WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX | WS_CLIPCHILDREN | WS_CLIPSIBLINGS;
                if (isResizableByHost) {
                    dwStyle |= WS_THICKFRAME | WS_MAXIMIZEBOX;
                }
                SetWindowLongPtr(hwnd, GWL_STYLE, dwStyle);
                SetWindowPos(hwnd, nullptr, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_FRAMECHANGED);
            }

            // 2. Query the size now that VSTGUI is initialized and knows its size.
            Steinberg::ViewRect rect;
            tresult sizeResult = view->getSize(&rect);
            LogDebug("view->getSize() result: " + std::to_string(sizeResult) + 
                     ", rect: L=" + std::to_string(rect.left) + 
                     ", T=" + std::to_string(rect.top) + 
                     ", R=" + std::to_string(rect.right) + 
                     ", B=" + std::to_string(rect.bottom));
                     
            int clientW = 920;
            int clientH = 270;
            if (sizeResult == kResultTrue && (rect.right - rect.left > 0) && (rect.bottom - rect.top > 0)) {
                clientW = rect.right - rect.left;
                clientH = rect.bottom - rect.top;
            } else {
                LogDebug("getSize returned invalid/zero size, applying 920x270 fallback size");
            }
            
            initialWidth = clientW;
            initialHeight = clientH;
            initialAspectRatio = (initialHeight > 0) ? ((double)initialWidth / (double)initialHeight) : 1.0;

            RECT rw = { 0, 0, clientW, clientH };
            AdjustWindowRectEx(&rw, dwStyle, FALSE, dwExStyle);
            LogDebug("Resizing window to: " + std::to_string(rw.right - rw.left) + "x" + std::to_string(rw.bottom - rw.top));
            SetWindowPos(hwnd, nullptr, 0, 0, rw.right - rw.left, rw.bottom - rw.top, SWP_NOMOVE | SWP_NOZORDER | SWP_FRAMECHANGED);

            HWND child = GetWindow(hwnd, GW_CHILD);
            while (child) {
                SetWindowPos(child, nullptr, 0, 0, clientW, clientH, SWP_NOMOVE | SWP_NOZORDER);
                child = GetWindow(child, GW_HWNDNEXT);
            }
            
            // 3. Enable WM_SIZE and WM_SIZING forwarding now that initial sizing is complete.
            viewAttached = true;
            LogDebug("View attached");
        }

        // Trigger WM_TIMER every 15ms (~66 FPS) to update VU meters and correlation indicators
        SetTimer(hwnd, 1, 15, nullptr);
        isAttachingView = false;
    }
    
    if (desiredShowUi && hwnd) {
        if (showUiChanged || autoFocusChanged || justCreated) {
            if (desiredAutoFocus) {
                ShowWindow(hwnd, SW_SHOWNORMAL);
                
                DWORD dwCurrentThread = GetCurrentThreadId();
                HWND hFgWnd = GetForegroundWindow();
                DWORD dwFGThread = hFgWnd ? GetWindowThreadProcessId(hFgWnd, NULL) : 0;
                if (dwFGThread != 0 && dwFGThread != dwCurrentThread) {
                    AttachThreadInput(dwCurrentThread, dwFGThread, TRUE);
                    SetForegroundWindow(hwnd);
                    BringWindowToTop(hwnd);
                    SetWindowPos(hwnd, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW);
                    AttachThreadInput(dwCurrentThread, dwFGThread, FALSE);
                } else {
                    SetForegroundWindow(hwnd);
                    BringWindowToTop(hwnd);
                    SetWindowPos(hwnd, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW);
                }

                if (view) {
                    view->onFocus(true);
                }
            } else {
                // Show window without stealing keyboard focus or forcing foreground activation
                ShowWindow(hwnd, SW_SHOWNA);
                SetWindowPos(hwnd, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
            }
        }
    } else if (!desiredShowUi && hwnd) {
        LogDebug("Closing UI window...");
        DestroyWindow(hwnd);
        hwnd = nullptr;
    }
}

LRESULT CALLBACK VstPlugin::WindowProc(HWND hwnd, UINT uMsg, WPARAM wParam, LPARAM lParam) {
    if (uMsg == WM_NCCREATE) {
        CREATESTRUCT* cs = (CREATESTRUCT*)lParam;
        SetWindowLongPtr(hwnd, GWLP_USERDATA, (LONG_PTR)cs->lpCreateParams);
    }
    
    if (uMsg == WM_NCLBUTTONDOWN) {
        switch (wParam) {
            case HTMINBUTTON:
                ShowWindow(hwnd, SW_MINIMIZE);
                return 0;
            case HTMAXBUTTON: {
                VstPlugin* plugin = (VstPlugin*)GetWindowLongPtr(hwnd, GWLP_USERDATA);
                if (plugin && plugin->isResizableByHost) {
                    if (IsZoomed(hwnd)) {
                        ShowWindow(hwnd, SW_RESTORE);
                    } else {
                        ShowWindow(hwnd, SW_MAXIMIZE);
                    }
                }
                return 0;
            }
            case HTCLOSE:
                DestroyWindow(hwnd);
                return 0;
            case HTSYSMENU:
                return 0;
        }
    }

    if (uMsg == WM_NCRBUTTONDOWN) {
        return 0;
    }

    if (uMsg == WM_NCLBUTTONDBLCLK) {
        if (wParam == HTSYSMENU) {
            DestroyWindow(hwnd);
            return 0;
        }
        if (wParam == HTCAPTION) {
            VstPlugin* plugin = (VstPlugin*)GetWindowLongPtr(hwnd, GWLP_USERDATA);
            if (plugin && plugin->isResizableByHost) {
                if (IsZoomed(hwnd)) {
                    ShowWindow(hwnd, SW_RESTORE);
                } else {
                    ShowWindow(hwnd, SW_MAXIMIZE);
                }
            }
            return 0;
        }
    }

    if (uMsg == WM_SYSCOMMAND) {
        WPARAM cmd = (wParam & 0xFFF0);
        if (cmd == SC_MINIMIZE) {
            ShowWindow(hwnd, SW_MINIMIZE);
            return 0;
        }
        if (cmd == SC_MAXIMIZE) {
            VstPlugin* plugin = (VstPlugin*)GetWindowLongPtr(hwnd, GWLP_USERDATA);
            if (plugin && plugin->isResizableByHost) {
                ShowWindow(hwnd, SW_MAXIMIZE);
            }
            return 0;
        }
        if (cmd == SC_RESTORE) {
            ShowWindow(hwnd, SW_RESTORE);
            return 0;
        }
        if (cmd == SC_CLOSE) {
            DestroyWindow(hwnd);
            return 0;
        }
        if (cmd == SC_KEYMENU || cmd == SC_MOUSEMENU) {
            return 0;
        }
    }
    
    if (uMsg == WM_SETFOCUS) {
        VstPlugin* plugin = (VstPlugin*)GetWindowLongPtr(hwnd, GWLP_USERDATA);
        if (plugin && plugin->view) {
            plugin->view->onFocus(true);
        }
        return 0;
    }

    if (uMsg == WM_KILLFOCUS) {
        VstPlugin* plugin = (VstPlugin*)GetWindowLongPtr(hwnd, GWLP_USERDATA);
        if (plugin && plugin->view) {
            plugin->view->onFocus(false);
        }
        return 0;
    }

    if (uMsg == WM_ACTIVATE) {
        VstPlugin* plugin = (VstPlugin*)GetWindowLongPtr(hwnd, GWLP_USERDATA);
        if (plugin && plugin->view) {
            bool active = (LOWORD(wParam) != WA_INACTIVE);
            plugin->view->onFocus(active ? true : false);
        }
        return 0;
    }

    if (uMsg == WM_MOUSEACTIVATE) {
        VstPlugin* plugin = (VstPlugin*)GetWindowLongPtr(hwnd, GWLP_USERDATA);
        if (plugin && plugin->view) {
            plugin->view->onFocus(true);
        }
        return MA_ACTIVATE;
    }

    if (uMsg == WM_ERASEBKGND) {
        return 1;
    }

    if (uMsg == WM_PAINT) {
        PAINTSTRUCT ps;
        BeginPaint(hwnd, &ps);
        EndPaint(hwnd, &ps);
        return 0;
    }

    if (uMsg == WM_GETMINMAXINFO) {
        VstPlugin* plugin = (VstPlugin*)GetWindowLongPtr(hwnd, GWLP_USERDATA);
        if (plugin && plugin->view && plugin->viewAttached) {
            MINMAXINFO* mmi = (MINMAXINFO*)lParam;
            DWORD dwStyle = (DWORD)GetWindowLong(hwnd, GWL_STYLE);
            DWORD dwExStyle = (DWORD)GetWindowLong(hwnd, GWL_EXSTYLE);

            int minClientW = plugin->initialWidth;
            int minClientH = plugin->initialHeight;

            Steinberg::ViewRect testMin(0, 0, 100, 100);
            if (plugin->view->checkSizeConstraint(&testMin) == kResultTrue) {
                if (testMin.getWidth() > 0 && testMin.getHeight() > 0) {
                    minClientW = testMin.getWidth();
                    minClientH = testMin.getHeight();
                }
            }

            RECT rcMin = { 0, 0, minClientW, minClientH };
            AdjustWindowRectEx(&rcMin, dwStyle, FALSE, dwExStyle);

            mmi->ptMinTrackSize.x = rcMin.right - rcMin.left;
            mmi->ptMinTrackSize.y = rcMin.bottom - rcMin.top;

            if (!plugin->isResizableByHost) {
                Steinberg::ViewRect cur;
                int maxW = plugin->initialWidth;
                int maxH = plugin->initialHeight;
                if (plugin->view->getSize(&cur) == kResultTrue && cur.getWidth() > 0 && cur.getHeight() > 0) {
                    maxW = cur.getWidth();
                    maxH = cur.getHeight();
                }
                RECT rcMax = { 0, 0, maxW, maxH };
                AdjustWindowRectEx(&rcMax, dwStyle, FALSE, dwExStyle);
                mmi->ptMaxTrackSize.x = rcMax.right - rcMax.left;
                mmi->ptMaxTrackSize.y = rcMax.bottom - rcMax.top;
            }
            return 0;
        }
    }

    if (uMsg == WM_SIZING) {
        VstPlugin* plugin = (VstPlugin*)GetWindowLongPtr(hwnd, GWLP_USERDATA);
        if (plugin && plugin->view && plugin->viewAttached) {
            if (plugin->inResize) return TRUE;
            plugin->inResize = true;
            LPRECT prc = (LPRECT)lParam;

            DWORD dwStyle = (DWORD)GetWindowLong(hwnd, GWL_STYLE);
            DWORD dwExStyle = (DWORD)GetWindowLong(hwnd, GWL_EXSTYLE);

            RECT rcBorders = { 0, 0, 0, 0 };
            AdjustWindowRectEx(&rcBorders, dwStyle, FALSE, dwExStyle);
            int borderW = rcBorders.right - rcBorders.left;
            int borderH = rcBorders.bottom - rcBorders.top;

            int clientWidth = (prc->right - prc->left) - borderW;
            int clientHeight = (prc->bottom - prc->top) - borderH;

            if (!plugin->isResizableByHost) {
                // If not resizable by host, keep dimensions fixed to current size
                Steinberg::ViewRect cur;
                if (plugin->view->getSize(&cur) == kResultTrue && cur.getWidth() > 0 && cur.getHeight() > 0) {
                    clientWidth = cur.getWidth();
                    clientHeight = cur.getHeight();
                } else {
                    clientWidth = plugin->initialWidth;
                    clientHeight = plugin->initialHeight;
                }
            } else {
                Steinberg::ViewRect rect(0, 0, clientWidth, clientHeight);
                if (plugin->view->checkSizeConstraint(&rect) == kResultTrue) {
                    clientWidth = rect.getWidth();
                    clientHeight = rect.getHeight();
                } else {
                    // checkSizeConstraint returned false: enforce aspect ratio lock and min size
                    double ar = plugin->initialAspectRatio > 0.0 ? plugin->initialAspectRatio : 1.0;
                    if (clientWidth < plugin->initialWidth) clientWidth = plugin->initialWidth;
                    if (clientHeight < plugin->initialHeight) clientHeight = plugin->initialHeight;

                    switch (wParam) {
                        case WMSZ_LEFT:
                        case WMSZ_RIGHT:
                            clientHeight = (int)std::round(clientWidth / ar);
                            break;
                        case WMSZ_TOP:
                        case WMSZ_BOTTOM:
                            clientWidth = (int)std::round(clientHeight * ar);
                            break;
                        case WMSZ_TOPLEFT:
                        case WMSZ_BOTTOMLEFT:
                        case WMSZ_TOPRIGHT:
                        case WMSZ_BOTTOMRIGHT:
                        default: {
                            if (clientWidth / ar > clientHeight) {
                                clientHeight = (int)std::round(clientWidth / ar);
                            } else {
                                clientWidth = (int)std::round(clientHeight * ar);
                            }
                            break;
                        }
                    }
                }
            }

            int dragWidth = clientWidth + borderW;
            int dragHeight = clientHeight + borderH;

            switch (wParam) {
                case WMSZ_LEFT:
                case WMSZ_TOPLEFT:
                case WMSZ_BOTTOMLEFT:
                    prc->left = prc->right - dragWidth;
                    break;
                case WMSZ_RIGHT:
                case WMSZ_TOPRIGHT:
                case WMSZ_BOTTOMRIGHT:
                default:
                    prc->right = prc->left + dragWidth;
                    break;
            }
            switch (wParam) {
                case WMSZ_TOP:
                case WMSZ_TOPLEFT:
                case WMSZ_TOPRIGHT:
                    prc->top = prc->bottom - dragHeight;
                    break;
                case WMSZ_BOTTOM:
                case WMSZ_BOTTOMLEFT:
                case WMSZ_BOTTOMRIGHT:
                default:
                    prc->bottom = prc->top + dragHeight;
                    break;
            }

            plugin->inResize = false;
            return TRUE;
        }
    }
    
    if (uMsg == WM_SIZE) {
        VstPlugin* plugin = (VstPlugin*)GetWindowLongPtr(hwnd, GWLP_USERDATA);
        if (plugin && plugin->view && plugin->viewAttached) {
            if (!plugin->inResize) {
                plugin->inResize = true;
                int width = LOWORD(lParam);
                int height = HIWORD(lParam);
                if (width > 0 && height > 0) {
                    Steinberg::ViewRect rect(0, 0, width, height);
                    plugin->view->onSize(&rect);

                    HWND child = GetWindow(hwnd, GW_CHILD);
                    while (child) {
                        SetWindowPos(child, nullptr, 0, 0, width, height, SWP_NOMOVE | SWP_NOZORDER);
                        child = GetWindow(child, GW_HWNDNEXT);
                    }
                }
                plugin->inResize = false;
            }
        }
    }

    if (uMsg == WM_TIMER && wParam == 1) {
        VstPlugin* plugin = (VstPlugin*)GetWindowLongPtr(hwnd, GWLP_USERDATA);
        if (plugin) {
            if (plugin->controller) {
                std::map<Steinberg::Vst::ParamID, Steinberg::Vst::ParamValue> changes;
                {
                    std::unique_lock<std::mutex> lock(plugin->outputParamMutex, std::defer_lock);
                    if (lock.try_lock()) {
                        changes = plugin->latestOutputParams;
                        plugin->latestOutputParams.clear();
                    }
                }
                for (const auto& change : changes) {
                    plugin->controller->setParamNormalized(change.first, change.second);
                }
            }
        }
        return 0;
    }

    if (uMsg == WM_CLOSE) {
        VstPlugin* plugin = (VstPlugin*)GetWindowLongPtr(hwnd, GWLP_USERDATA);
        if (plugin) {
            if (plugin->GetChain()) {
                plugin->GetChain()->UpdatePluginShowUi(plugin, false);
            } else {
                plugin->SetShowUi(false);
            }
        }
        DestroyWindow(hwnd);
        return 0;
    }
    if (uMsg == WM_DESTROY) {
        VstPlugin* plugin = (VstPlugin*)GetWindowLongPtr(hwnd, GWLP_USERDATA);
        if (plugin) {
            LogDebug("WM_DESTROY received. Removing view...");
            if (plugin->GetChain()) {
                plugin->GetChain()->UpdatePluginShowUi(plugin, false);
            } else {
                plugin->SetShowUi(false);
            }
            plugin->viewAttached = false;
            if (plugin->view) {
                plugin->view->setFrame(nullptr);
                plugin->view->removed();
                plugin->view = nullptr; // Release the COM reference
            }
            
            KillTimer(hwnd, 1);
            plugin->hwnd = nullptr;
            
            std::wstring className = L"VstHostWindow_" + std::to_wstring((uintptr_t)plugin);
            UnregisterClass(className.c_str(), GetModuleHandle(nullptr));
        }
        return 0;
    }
    return DefWindowProc(hwnd, uMsg, wParam, lParam);
}


// ---------------------------------------------------------
// VstChain
// ---------------------------------------------------------

LRESULT CALLBACK VstChain::ChainWindowProc(HWND hwnd, UINT uMsg, WPARAM wParam, LPARAM lParam) {
    if (uMsg == WM_NCCREATE) {
        CREATESTRUCT* cs = (CREATESTRUCT*)lParam;
        SetWindowLongPtr(hwnd, GWLP_USERDATA, (LONG_PTR)cs->lpCreateParams);
        return TRUE;
    }

    VstChain* chain = (VstChain*)GetWindowLongPtr(hwnd, GWLP_USERDATA);

    if (uMsg == (WM_USER + 103)) {
        SampleRateChangeRequest* req = (SampleRateChangeRequest*)wParam;
        if (req && chain) {
            LogDebug("Sample rate / block size update dispatched to WatchThread via msgHwnd");
            chain->SetSampleRateAndBlockSize(req->sampleRate, req->blockSize);
            if (req->completionEvent) {
                SetEvent(req->completionEvent);
            }
        }
        return 0;
    }

    if (uMsg == (WM_USER + 101)) {
        if (chain) {
            LogDebug("Initial config load triggered via msgHwnd!");
            chain->ReloadConfig();
        }
        return 0;
    }

    return DefWindowProc(hwnd, uMsg, wParam, lParam);
}

VstChain::VstChain(const std::string& tomlConfigPath) : configPath(tomlConfigPath) {
    LogDebug("VstChain constructor for path: " + tomlConfigPath);
    hostThreadRunning = true;
    hostThread = std::thread(&VstChain::WatchThread, this);
    
    // Wait for hostThreadId and msgHwnd to be populated by the newly spawned thread
    while (hostThreadId == 0 || msgHwnd == nullptr) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    
    // Trigger the initial TOML config load on the STA thread via message-only HWND
    PostMessageW(msgHwnd, WM_USER + 101, 0, 0);
}

VstChain::~VstChain() {
    LogDebug("VstChain destructor start");
    hostThreadRunning = false;
    if (hostThreadId != 0) {
        PostThreadMessageW(hostThreadId, WM_QUIT, 0, 0);
    }
    if (hostThread.joinable()) {
        hostThread.join();
    }
    LogDebug("VstChain destructor finish");
}

void VstChain::SavePluginState(VstPlugin* plugin) {
    LogDebug("VstChain::SavePluginState() start");
    if (!plugin) return;
    
    // Determine the preset path
    std::string presetPath = plugin->GetPresetPath();
    if (presetPath.empty()) {
        // Generate a default path next to the TOML file
        std::filesystem::path tomlPath(configPath);
        std::filesystem::path tomlDir = tomlPath.parent_path();
        std::string filename = "plugin_" + std::to_string(plugin->GetOrderIndex()) + ".vstpreset";
        presetPath = (tomlDir / filename).string();
        plugin->SetPresetPath(presetPath);
    }
    
    // Save preset to file
    plugin->SavePreset(presetPath);
    plugin->SetLoadedPresetPath(presetPath);
    
    // Update the TOML config file
    try {
        LogInfo("[VST] Reading TOML to update preset path (" + configPath + ")...");
        toml::table config = toml::parse_file(configPath);
        auto chain = config["chain"].as_array();
        if (chain && (plugin->GetOrderIndex() - 1) < (int)chain->size()) {
            auto& node = (*chain)[plugin->GetOrderIndex() - 1];
            auto& tbl = *node.as_table();
            tbl.insert_or_assign("preset", presetPath);
            
            std::ofstream ofs(configPath);
            if (ofs) {
                ofs << config;
                ofs.close();
                LogInfo("[VST] TOML config (" + configPath + ") updated with new preset path: " + presetPath);
            }
        }
    } catch (const std::exception& e) {
        LogError("[VST] Failed to update TOML config (" + configPath + "): " + std::string(e.what()));
    }
}

void VstChain::UpdatePluginShowUi(VstPlugin* plugin, bool showUi) {
    if (!plugin) return;
    plugin->SetShowUi(showUi);
    try {
        if (!configPath.empty() && std::filesystem::exists(configPath)) {
            toml::table config = toml::parse_file(configPath);
            auto chain = config["chain"].as_array();
            if (chain) {
                bool updated = false;
                for (auto&& node : *chain) {
                    if (auto tbl = node.as_table()) {
                        std::string path = (*tbl)["path"].value_or<std::string>("");
                        if (path == plugin->GetPath()) {
                            bool currentShowUi = (*tbl)["show_ui"].value_or<bool>(true);
                            if (currentShowUi != showUi) {
                                tbl->insert_or_assign("show_ui", showUi);
                                updated = true;
                            }
                            break;
                        }
                    }
                }
                if (updated) {
                    std::ofstream ofs(configPath);
                    if (ofs) {
                        ofs << config;
                        ofs.close();
                        LogInfo("[VST] TOML config updated show_ui=" + std::to_string(showUi) + " for " + plugin->GetPath());
                    }
                }
            }
        }
    } catch (const std::exception& e) {
        LogError("[VST] Failed to update show_ui in TOML: " + std::string(e.what()));
    }
}

void VstChain::ReloadConfig() {
    LogDebug("VstChain::ReloadConfig() start");

    if (configPath.empty()) {
        LogWarning("[VST] Config path is empty, clearing plugins");
        std::lock_guard<std::mutex> lock(chainMutex);
        plugins.clear();
        return;
    }

    if (!std::filesystem::exists(configPath)) {
        LogInfo("[VST] Config file does not exist, clearing plugins: " + configPath);
        std::lock_guard<std::mutex> lock(chainMutex);
        plugins.clear();
        return;
    }

    try {
        LogInfo("[VST] Parsing TOML file: " + configPath);
        toml::table config = toml::parse_file(configPath);
        auto chain = config["chain"].as_array();
        
        if (chain) {
            size_t newSize = chain->size();
            LogInfo("[VST] Found chain array in " + configPath + ", count: " + std::to_string(newSize));
            
            std::vector<std::unique_ptr<VstPlugin>> newPlugins;
            
            for (size_t i = 0; i < newSize; ++i) {
                auto& node = (*chain)[i];
                auto& tbl = *node.as_table();
                std::string path = tbl["path"].value_or<std::string>("");
                std::string preset = tbl["preset"].value_or<std::string>("");
                bool showUi = tbl["show_ui"].value_or<bool>(false);
                bool bypass = tbl["bypass"].value_or<bool>(false);
                bool autoload = tbl["autoload"].value_or<bool>(true);
                bool globalAutoFocus = ::prefs ? ::prefs->GetBool("vst_auto_focus", false) : false;
                bool autoFocus = tbl["auto_focus"].value_or(globalAutoFocus);
                std::string windowTitle = tbl["window_title"].value_or<std::string>("");
                
                // If an existing plugin at index matches the dll path, reuse it!
                if (i < plugins.size() && plugins[i] && plugins[i]->GetPath() == path) {
                    std::unique_ptr<VstPlugin> p = std::move(plugins[i]);
                    
                    if (p->IsAutoloadEnabled() != autoload) {
                        LogInfo("[VST] Delta update: autoload changed to " + std::to_string(autoload) + " for " + path);
                        p->SetAutoloadEnabled(autoload);
                    }
                    
                    if (p->IsBypassed() != bypass) {
                        LogInfo("[VST] Delta update: bypass changed to " + std::to_string(bypass) + " for " + path);
                        p->SetBypassed(bypass);
                    }
                    
                    // Reload preset if its path has changed
                    if (p->GetPresetPath() != preset) {
                        LogInfo("[VST] Delta update: preset path changed to " + preset + " for " + path);
                        p->SetPresetPath(preset);
                        p->LoadPreset(preset);
                    }
                    
                    if (p->GetShowUi() != showUi || p->GetAutoFocus() != autoFocus || (showUi && p->GetHwnd() == nullptr)) {
                        LogInfo("[VST] Delta update: UI state changed (showUi=" + std::to_string(showUi) + ", autoFocus=" + std::to_string(autoFocus) + ") for " + path);
                        p->CheckUiState(showUi, autoFocus);
                    }
                    
                    newPlugins.push_back(std::move(p));
                } else {
                    LogInfo("[VST] Delta reload: Instantiating new plugin at index " + std::to_string(i) + ": " + path);
                    auto p = std::make_unique<VstPlugin>(path, preset, showUi, (int)(i + 1), windowTitle, this);
                    p->SetAutoloadEnabled(autoload);
                    p->SetBypassed(bypass);
                    if (p->Load(autoFocus)) {
                        p->SetSampleRateAndBlockSize(currentSampleRate, currentBlockSize);
                        newPlugins.push_back(std::move(p));
                        LogInfo("[VST] New plugin added to chain: " + path);
                    } else {
                        LogError("[VST] Plugin load failed: " + path);
                    }
                }
            }
            
            // Remaining old plugins are automatically cleaned up when old plugins vector is replaced
            {
                std::lock_guard<std::mutex> lock(chainMutex);
                plugins = std::move(newPlugins);
            }
            LogInfo("[VST] Config delta reload finished successfully for " + configPath);
        } else {
            LogWarning("[VST] No chain array found in TOML (" + configPath + "), clearing plugins");
            std::lock_guard<std::mutex> lock(chainMutex);
            plugins.clear();
        }
    } catch (const std::exception& e) {
        LogError("[VST] Exception caught during TOML parse/load (" + configPath + "): " + std::string(e.what()));
    }
    LogDebug("VstChain::ReloadConfig() finish");
}

void VstChain::WatchThread() {
    LogDebug("VstChain::WatchThread() start");
    hostThreadId = GetCurrentThreadId();

    HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    bool shouldUninit = SUCCEEDED(hr) || hr == S_FALSE;
    LogDebug("CoInitializeEx (APARTMENTTHREADED) called, result: " + std::to_string(hr));

    // Create message-only window for receiving thread-safe commands even during modal move/resize loops
    WNDCLASSW wcMsg = { 0 };
    wcMsg.lpfnWndProc = VstChain::ChainWindowProc;
    wcMsg.hInstance = GetModuleHandle(nullptr);
    wcMsg.lpszClassName = L"VstChainMsgWindow";
    RegisterClassW(&wcMsg);

    this->msgHwnd = CreateWindowExW(0, L"VstChainMsgWindow", nullptr, 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, GetModuleHandle(nullptr), this);

    // Force creation of the message queue for this thread
    MSG msg;
    PeekMessage(&msg, nullptr, WM_USER, WM_USER, PM_NOREMOVE);

    WIN32_FILE_ATTRIBUTE_DATA lastData;
    ZeroMemory(&lastData, sizeof(lastData));
    std::wstring wConfigPath = utf8ToUtf16(configPath);
    GetFileAttributesExW(wConfigPath.c_str(), GetFileExInfoStandard, &lastData);

    UINT_PTR timerId = SetTimer(nullptr, 0, 500, nullptr);

    while (hostThreadRunning) {
        BOOL bRet = GetMessage(&msg, nullptr, 0, 0);
        if (bRet == -1) {
            break;
        }
        else if (bRet == 0) {
            break;
        }

        if (msg.message == WM_TIMER && msg.hwnd == nullptr && msg.wParam == timerId) {
            WIN32_FILE_ATTRIBUTE_DATA newData;
            if (GetFileAttributesExW(wConfigPath.c_str(), GetFileExInfoStandard, &newData)) {
                if (CompareFileTime(&lastData.ftLastWriteTime, &newData.ftLastWriteTime) != 0) {
                    LogDebug("Config file change detected!");
                    lastData = newData;
                    ReloadConfig();
                }
            }
        }
        else {
            if (msg.message == WM_KEYDOWN) {
                bool ctrlPressed = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
                if (ctrlPressed && (msg.wParam == 'S' || msg.wParam == 'L')) {
                    HWND targetHwnd = msg.hwnd;
                    VstPlugin* plugin = nullptr;
                    while (targetHwnd != nullptr) {
                        wchar_t clsName[256];
                        GetClassNameW(targetHwnd, clsName, 256);
                        if (wcsncmp(clsName, L"VstHostWindow_", 14) == 0) {
                            plugin = (VstPlugin*)GetWindowLongPtrW(targetHwnd, GWLP_USERDATA);
                            break;
                        }
                        targetHwnd = GetParent(targetHwnd);
                    }
                    if (plugin) {
                        if (msg.wParam == 'S') {
                            LogDebug("Ctrl+S detected on plugin window, saving preset...");
                            SavePluginState(plugin);
                        } else if (msg.wParam == 'L') {
                            LogDebug("Ctrl+L detected on plugin window, loading preset...");
                            std::string pPath = plugin->GetPresetPath();
                            if (!pPath.empty()) {
                                plugin->LoadPreset(pPath);
                            }
                        }
                    }
                }
            }
            TranslateMessage(&msg);
            DispatchMessage(&msg);
        }
    }

    KillTimer(nullptr, timerId);

    if (this->msgHwnd) {
        DestroyWindow(this->msgHwnd);
        this->msgHwnd = nullptr;
    }

    // Clear plugins under lock before CoUninitialize
    {
        std::lock_guard<std::mutex> lock(chainMutex);
        LogDebug("Clearing plugins inside WatchThread exit...");
        plugins.clear();
    }

    if (shouldUninit) {
        CoUninitialize();
        LogDebug("CoUninitialize called");
    }
    LogDebug("VstChain::WatchThread() exit");
}

void VstChain::SetSampleRateAndBlockSize(double sampleRate, int blockSize) {
    if (hostThreadId != 0 && GetCurrentThreadId() != hostThreadId) {
        if (this->msgHwnd) {
            SampleRateChangeRequest req;
            req.sampleRate = sampleRate;
            req.blockSize = blockSize;
            req.completionEvent = CreateEvent(nullptr, FALSE, FALSE, nullptr);
            
            if (req.completionEvent) {
                PostMessageW(this->msgHwnd, WM_USER + 103, (WPARAM)&req, 0);
                WaitForSingleObject(req.completionEvent, 5000);
                CloseHandle(req.completionEvent);
            }
        }
        return;
    }

    std::lock_guard<std::mutex> lock(chainMutex);
    currentSampleRate = sampleRate;
    int neededBlock = blockSize * 2;
    if (neededBlock > currentBlockSize) currentBlockSize = neededBlock;
    if (currentBlockSize < 16384) currentBlockSize = 16384;
    for (auto& p : plugins) {
        p->SetSampleRateAndBlockSize(sampleRate, blockSize);
    }
}

void VstChain::Process(float* interleavedBuffer, int numSamples, int numChannels, int targetBlockSize) {
    if (numChannels == 0 || numSamples == 0) return;

    std::vector<VstPlugin*> activePlugins;
    {
        std::lock_guard<std::mutex> lock(chainMutex);
        if (plugins.empty()) return;
        activePlugins.reserve(plugins.size());
        for (auto& p : plugins) {
            if (p && !p->IsBypassed()) {
                activePlugins.push_back(p.get());
            }
        }
    }
    
    if (activePlugins.empty()) return;
    
    if (planarChannels.size() != numChannels) {
        planarChannels.resize(numChannels);
        planarChannelPointers.resize(numChannels);
    }
    for (int c = 0; c < numChannels; ++c) {
        size_t targetCapacity = (size_t)numSamples > 16384 ? (size_t)numSamples : 16384;
        if (planarChannels[c].capacity() < targetCapacity) {
            planarChannels[c].reserve(targetCapacity);
        }
        if (planarChannels[c].size() < (size_t)numSamples) {
            planarChannels[c].resize(numSamples);
        }
    }
    
    // De-interleave
    for (int s = 0; s < numSamples; ++s) {
        for (int c = 0; c < numChannels; ++c) {
            planarChannels[c][s] = interleavedBuffer[s * numChannels + c];
        }
    }
    
    // Process chain
    for (VstPlugin* p : activePlugins) {
        if (targetBlockSize > 0 && numSamples > targetBlockSize) {
            int offset = 0;
            while (offset < numSamples) {
                int chunkSize = (numSamples - offset > targetBlockSize) ? targetBlockSize : (numSamples - offset);
                for (int c = 0; c < numChannels; ++c) {
                    planarChannelPointers[c] = planarChannels[c].data() + offset;
                }
                p->Process(planarChannelPointers.data(), planarChannelPointers.data(), chunkSize, numChannels);
                offset += chunkSize;
            }
        } else {
            for (int c = 0; c < numChannels; ++c) {
                planarChannelPointers[c] = planarChannels[c].data();
            }
            p->Process(planarChannelPointers.data(), planarChannelPointers.data(), numSamples, numChannels);
        }
    }
    
    // Re-interleave
    for (int s = 0; s < numSamples; ++s) {
        for (int c = 0; c < numChannels; ++c) {
            interleavedBuffer[s * numChannels + c] = planarChannels[c][s];
        }
    }
}

void VstPlugin::Reset() {
    if (processor) {
        processor->setProcessing(false);
        processor->setProcessing(true);
    }
    totalSamplesProcessed = 0;
    streamStartSystemTime = (int64_t)std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}

void VstChain::Reset() {
    std::lock_guard<std::mutex> lock(chainMutex);
    for (auto& p : plugins) {
        if (p) p->Reset();
    }
}
