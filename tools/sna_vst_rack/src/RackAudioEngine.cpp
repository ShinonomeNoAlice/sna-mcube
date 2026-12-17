#include "RackAudioEngine.h"
#include "PresetManager.h"
#include <format>
#include <expected>
#include <iostream>
#include <cmath>
#include <algorithm>
#include <xmmintrin.h>
#include <pmmintrin.h>
#include <Functiondiscoverykeys_devpkey.h>

#ifndef AUDCLNT_STREAMFLAGS_EVENTCALLBACK
#define AUDCLNT_STREAMFLAGS_EVENTCALLBACK 0x00040000
#endif

#define REFTIMES_PER_SEC 10000000
#define REFTIMES_PER_MILLISEC 10000

static const GUID KSDATAFORMAT_SUBTYPE_IEEE_FLOAT_GUID = 
    { 0x00000003, 0x0000, 0x0010, { 0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71 } };
static const GUID KSDATAFORMAT_SUBTYPE_PCM_GUID = 
    { 0x00000001, 0x0000, 0x0010, { 0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71 } };

namespace sna {
template <typename Smart, typename Pointer = void*>
class OutPtrAdapter {
public:
    explicit OutPtrAdapter(Smart& smart) noexcept : m_smart(smart), m_ptr(nullptr) {}
    ~OutPtrAdapter() {
        if constexpr (std::is_pointer_v<Smart>) {
            m_smart = static_cast<Smart>(m_ptr);
        } else {
            m_smart.reset(static_cast<typename Smart::pointer>(m_ptr));
        }
    }
    OutPtrAdapter(const OutPtrAdapter&) = delete;
    OutPtrAdapter& operator=(const OutPtrAdapter&) = delete;

    operator void**() noexcept { return &m_ptr; }
    template <typename T>
    operator T**() noexcept { return reinterpret_cast<T**>(&m_ptr); }

private:
    Smart& m_smart;
    void* m_ptr;
};

template <typename Smart>
auto out_ptr(Smart& smart) noexcept {
    return OutPtrAdapter<Smart>(smart);
}
} // namespace sna
using sna::out_ptr;

static std::wstring utf8ToUtf16(const std::string& utf8str) {
    if (utf8str.empty()) return std::wstring();
    int size = MultiByteToWideChar(CP_UTF8, 0, &utf8str[0], (int)utf8str.size(), NULL, 0);
    std::wstring utf16str(size, 0);
    MultiByteToWideChar(CP_UTF8, 0, &utf8str[0], (int)utf8str.size(), &utf16str[0], size);
    return utf16str;
}

RackAudioEngine& RackAudioEngine::Instance() {
    static RackAudioEngine sInstance;
    return sInstance;
}

RackAudioEngine::RackAudioEngine() {
    vstChain = std::make_unique<VstChain>();
}

RackAudioEngine::~RackAudioEngine() {
    Stop();
}

bool RackAudioEngine::InitSharedMemory() {
    if (shmHeader && hMapFile) return true;

    hMapFile = OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, sna::ipc::SHM_MAP_NAME);
    bool newlyCreated = false;
    if (!hMapFile) {
        hMapFile = CreateFileMappingW(
            INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0,
            static_cast<DWORD>(sna::ipc::SHM_TOTAL_SIZE), sna::ipc::SHM_MAP_NAME);
        newlyCreated = true;
    }
    if (!hMapFile) return false;

    void* view = MapViewOfFile(hMapFile, FILE_MAP_ALL_ACCESS, 0, 0, sna::ipc::SHM_TOTAL_SIZE);
    if (!view) {
        CloseHandle(hMapFile);
        hMapFile = nullptr;
        return false;
    }

    shmHeader = reinterpret_cast<sna::ipc::SnaAudioHeader*>(view);
    if (newlyCreated || shmHeader->magic != sna::ipc::SHM_MAGIC) {
        memset(view, 0, sna::ipc::SHM_TOTAL_SIZE);
        shmHeader->magic = sna::ipc::SHM_MAGIC;
        shmHeader->version = sna::ipc::SHM_VERSION;
        shmHeader->ringBufferFrames = sna::ipc::SHM_RING_BUFFER_FRAMES;
        shmHeader->ringChannels = sna::ipc::SHM_CHANNELS;
        shmHeader->inputSampleRate = 44100;
        shmHeader->inputChannels = 2;
        shmHeader->writeCursor.store(0, std::memory_order_relaxed);
        shmHeader->readCursor.store(0, std::memory_order_relaxed);
        shmHeader->flushGeneration.store(0, std::memory_order_relaxed);
        shmHeader->clientVolume.store(1.0f, std::memory_order_relaxed);
    } else if (!IsConnectedToMusikcube()) {
        shmHeader->clientConnected.store(0, std::memory_order_relaxed);
        shmHeader->clientPid.store(0, std::memory_order_relaxed);
        shmHeader->transportState.store(sna::ipc::to_underlying(sna::ipc::TransportState::Stopped), std::memory_order_relaxed);
        shmHeader->writeCursor.store(0, std::memory_order_relaxed);
        shmHeader->readCursor.store(0, std::memory_order_relaxed);
        shmHeader->flushGeneration.store(0, std::memory_order_relaxed);
        shmHeader->clientVolume.store(1.0f, std::memory_order_relaxed);
    }

    shmHeader->rackRunning.store(1, std::memory_order_release);
    shmHeader->dacSampleRate = configuredDacRate;

    if (!hAudioReady) {
        hAudioReady = CreateEventW(nullptr, FALSE, FALSE, sna::ipc::SHM_EVENT_AUDIO_READY);
    }
    if (!hBufferNeeded) {
        hBufferNeeded = CreateEventW(nullptr, FALSE, FALSE, sna::ipc::SHM_EVENT_BUFFER_NEEDED);
    }

    return true;
}

void RackAudioEngine::CloseSharedMemory() {
    if (shmHeader) {
        shmHeader->rackRunning.store(0, std::memory_order_release);
        UnmapViewOfFile(shmHeader);
        shmHeader = nullptr;
    }
    if (hMapFile) {
        CloseHandle(hMapFile);
        hMapFile = nullptr;
    }
    if (hAudioReady) {
        CloseHandle(hAudioReady);
        hAudioReady = nullptr;
    }
    if (hBufferNeeded) {
        CloseHandle(hBufferNeeded);
        hBufferNeeded = nullptr;
    }
}

static bool CreateWaveFormatExtensible(DWORD targetRate, TargetFormatType fmt, WAVEFORMATEXTENSIBLE* outWf) {
    if (!outWf) return false;
    memset(outWf, 0, sizeof(WAVEFORMATEXTENSIBLE));
    outWf->Format.cbSize = sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX);
    outWf->Format.nChannels = 2;
    outWf->Format.nSamplesPerSec = targetRate;

    if (fmt == FormatFloat32) {
        outWf->Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
        outWf->Format.wBitsPerSample = 32;
        outWf->Samples.wValidBitsPerSample = 32;
        outWf->SubFormat = KSDATAFORMAT_SUBTYPE_IEEE_FLOAT_GUID;
    } else if (fmt == FormatPCM32) {
        outWf->Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
        outWf->Format.wBitsPerSample = 32;
        outWf->Samples.wValidBitsPerSample = 32;
        outWf->SubFormat = KSDATAFORMAT_SUBTYPE_PCM_GUID;
    } else if (fmt == FormatPCM24In32) {
        outWf->Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
        outWf->Format.wBitsPerSample = 32;
        outWf->Samples.wValidBitsPerSample = 24;
        outWf->SubFormat = KSDATAFORMAT_SUBTYPE_PCM_GUID;
    } else if (fmt == FormatPCM24Packed) {
        outWf->Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
        outWf->Format.wBitsPerSample = 24;
        outWf->Samples.wValidBitsPerSample = 24;
        outWf->SubFormat = KSDATAFORMAT_SUBTYPE_PCM_GUID;
    } else if (fmt == FormatPCM16) {
        outWf->Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
        outWf->Format.wBitsPerSample = 16;
        outWf->Samples.wValidBitsPerSample = 16;
        outWf->SubFormat = KSDATAFORMAT_SUBTYPE_PCM_GUID;
    } else {
        return false;
    }

    outWf->Format.nBlockAlign = (outWf->Format.nChannels * outWf->Format.wBitsPerSample) / 8;
    outWf->Format.nAvgBytesPerSec = outWf->Format.nSamplesPerSec * outWf->Format.nBlockAlign;
    outWf->dwChannelMask = SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT;
    return true;
}

static HRESULT InitializeAudioClientWithAlignment(
    IMMDevice* dev,
    IAudioClient*& client,
    DWORD rate,
    REFERENCE_TIME duration,
    const WAVEFORMATEXTENSIBLE& wf)
{
    if (!dev) return E_POINTER;
    if (!client) {
        HRESULT actHr = dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, out_ptr(client));
        if (FAILED(actHr)) return actHr;
    }

    HRESULT hr = client->Initialize(
        AUDCLNT_SHAREMODE_EXCLUSIVE,
        AUDCLNT_STREAMFLAGS_EVENTCALLBACK,
        duration,
        duration,
        (const WAVEFORMATEX*)&wf,
        nullptr
    );

    if (hr == AUDCLNT_E_BUFFER_SIZE_NOT_ALIGNED) {
        UINT32 alignedFrames = 0;
        if (SUCCEEDED(client->GetBufferSize(&alignedFrames)) && alignedFrames > 0 && rate > 0) {
            REFERENCE_TIME alignedDuration = static_cast<REFERENCE_TIME>((10000000.0 * alignedFrames / rate) + 0.5);
            client->Release();
            client = nullptr;

            if (SUCCEEDED(dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, out_ptr(client)))) {
                hr = client->Initialize(
                    AUDCLNT_SHAREMODE_EXCLUSIVE,
                    AUDCLNT_STREAMFLAGS_EVENTCALLBACK,
                    alignedDuration,
                    alignedDuration,
                    (const WAVEFORMATEX*)&wf,
                    nullptr
                );
            }
        }
    }
    return hr;
}


std::expected<void, std::string> RackAudioEngine::InitWasapiDac(bool acquireLock) {
    std::lock_guard<std::recursive_mutex> lock(dacMutex);
    CloseWasapiDac();

    auto& session = PresetManager::Instance().GetSessionState();
    oversamplingMode = session.oversampling;
    selectedDeviceId = session.dacDeviceId;
    configuredBufferMs = session.dacBufferMs;
    configuredSettlingMs = session.dacSettlingMs;
    configuredHeadroomDb = session.headroomDb;
    headroomMultiplier = static_cast<float>(std::pow(10.0, configuredHeadroomDb / 20.0));
    soxrQuality = session.soxrQuality;

    HRESULT hr = CoCreateInstance(
        __uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
        __uuidof(IMMDeviceEnumerator), out_ptr(enumerator));
    if (FAILED(hr)) {
        return std::unexpected(std::format("CoCreateInstance failed for MMDeviceEnumerator (HRESULT 0x{:08X})", static_cast<unsigned long>(hr)));
    }

    if (!selectedDeviceId.empty()) {
        std::wstring wId = utf8ToUtf16(selectedDeviceId);
        hr = enumerator->GetDevice(wId.c_str(), &device);
        if (SUCCEEDED(hr) && device) {
            DWORD devState = 0;
            if (FAILED(device->GetState(&devState)) || devState != DEVICE_STATE_ACTIVE) {
                LogWarning("Selected audio device is not active/connected (state: " + std::to_string(devState) + "), falling back to default device");
                device->Release();
                device = nullptr;
            }
        }
    }
    if (!device) {
        hr = enumerator->GetDefaultAudioEndpoint(eRender, eMultimedia, &device);
    }
    if (FAILED(hr) || !device) {
        dacDeviceName = "No Audio Device Available";
        activeDeviceId.clear();
        return std::unexpected(std::format("GetDefaultAudioEndpoint failed or no audio device available (HRESULT 0x{:08X})", static_cast<unsigned long>(hr)));
    }

    LPWSTR pActiveId = nullptr;
    if (SUCCEEDED(device->GetId(&pActiveId)) && pActiveId) {
        int sz = WideCharToMultiByte(CP_UTF8, 0, pActiveId, -1, nullptr, 0, nullptr, nullptr);
        if (sz > 0) {
            activeDeviceId.resize(sz - 1);
            WideCharToMultiByte(CP_UTF8, 0, pActiveId, -1, &activeDeviceId[0], sz, nullptr, nullptr);
        }
        CoTaskMemFree(pActiveId);
    }

    IPropertyStore* propStore = nullptr;
    if (SUCCEEDED(device->OpenPropertyStore(STGM_READ, &propStore))) {
        PROPVARIANT pv;
        PropVariantInit(&pv);
        if (SUCCEEDED(propStore->GetValue(PKEY_Device_FriendlyName, &pv))) {
            if (pv.pwszVal) {
                int size = WideCharToMultiByte(CP_UTF8, 0, pv.pwszVal, -1, nullptr, 0, nullptr, nullptr);
                if (size > 0) {
                    std::string s(size - 1, 0);
                    WideCharToMultiByte(CP_UTF8, 0, pv.pwszVal, -1, &s[0], size, nullptr, nullptr);
                    dacDeviceName = s;
                }
            }
            PropVariantClear(&pv);
        }
        propStore->Release();
    }

    // Determine target sample rates to probe (including ultra-high 1536k and 1411.2k)
    uint32_t baseRate = currentInputRate ? currentInputRate : 44100;
    std::vector<DWORD> ratesToTry;

    if (oversamplingMode == "Max (Highest Supported)") {
        ratesToTry = { 1536000UL, 1411200UL, 768000UL, 705600UL, 384000UL, 352800UL, 192000UL, 176400UL, 96000UL, 88200UL, 48000UL, 44100UL };
    } else if (oversamplingMode == "Max (Integer Scaling)") {
        for (DWORD m : { 32, 16, 8, 4, 2, 1 }) {
            ratesToTry.push_back(baseRate * m);
        }
        for (DWORD r : { 192000UL, 96000UL, 48000UL, 44100UL }) {
            ratesToTry.push_back(r);
        }
    } else if (oversamplingMode == "32x") {
        ratesToTry.push_back(baseRate * 32);
        for (DWORD m : { 16, 8, 4, 2, 1 }) ratesToTry.push_back(baseRate * m);
    } else if (oversamplingMode == "16x") {
        ratesToTry.push_back(baseRate * 16);
        for (DWORD m : { 8, 4, 2, 1 }) ratesToTry.push_back(baseRate * m);
    } else if (oversamplingMode == "8x") {
        ratesToTry.push_back(baseRate * 8);
        for (DWORD m : { 4, 2, 1 }) ratesToTry.push_back(baseRate * m);
    } else if (oversamplingMode == "4x") {
        ratesToTry.push_back(baseRate * 4);
        for (DWORD m : { 2, 1 }) ratesToTry.push_back(baseRate * m);
    } else if (oversamplingMode == "2x") {
        ratesToTry.push_back(baseRate * 2);
        ratesToTry.push_back(baseRate);
    } else {
        ratesToTry.push_back(baseRate);
        ratesToTry.push_back(48000UL);
        ratesToTry.push_back(44100UL);
    }

    std::vector<TargetFormatType> formatsToTry = {
        FormatFloat32, FormatPCM32, FormatPCM24In32, FormatPCM24Packed, FormatPCM16
    };

    IAudioClient* probeClient = nullptr;
    hr = device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, out_ptr(probeClient));
    if (FAILED(hr) || !probeClient) {
        std::string err = std::format("Failed to activate IAudioClient (HRESULT 0x{:08X})", static_cast<unsigned long>(hr));
        LogError(err);
        dacDeviceName = "No Audio Device Available";
        return std::unexpected(err);
    }

    REFERENCE_TIME defaultPeriod = 0, minimumPeriod = 0;
    probeClient->GetDevicePeriod(&defaultPeriod, &minimumPeriod);

    std::vector<REFERENCE_TIME> durationCandidates;
    REFERENCE_TIME preferredDuration = static_cast<REFERENCE_TIME>(configuredBufferMs * REFTIMES_PER_MILLISEC);
    if (minimumPeriod > 0 && preferredDuration < minimumPeriod) {
        preferredDuration = minimumPeriod;
    } else if (minimumPeriod == 0 && preferredDuration < defaultPeriod) {
        preferredDuration = defaultPeriod;
    }
    durationCandidates.push_back(preferredDuration);

    for (int mult : { 2, 1, 4, 8, 16 }) {
        REFERENCE_TIME d = defaultPeriod * mult;
        if (d <= 2000000 && std::find(durationCandidates.begin(), durationCandidates.end(), d) == durationCandidates.end()) {
            durationCandidates.push_back(d);
        }
    }
    if (minimumPeriod > 0 && std::find(durationCandidates.begin(), durationCandidates.end(), minimumPeriod) == durationCandidates.end()) {
        durationCandidates.push_back(minimumPeriod);
    }

    DWORD chosenRate = 0;
    TargetFormatType chosenFmt = FormatFloat32;
    WAVEFORMATEXTENSIBLE chosenWf{};
    bool formatFound = false;
    bool deviceInUseDetected = false;

    for (DWORD rate : ratesToTry) {
        for (TargetFormatType fmt : formatsToTry) {
            WAVEFORMATEXTENSIBLE wf{};
            if (!CreateWaveFormatExtensible(rate, fmt, &wf)) continue;

            hr = probeClient->IsFormatSupported(AUDCLNT_SHAREMODE_EXCLUSIVE, (WAVEFORMATEX*)&wf, nullptr);
            if (hr == AUDCLNT_E_DEVICE_IN_USE) {
                deviceInUseDetected = true;
                break;
            }
            if (SUCCEEDED(hr)) {
                if (!acquireLock) {
                    chosenRate = rate;
                    chosenFmt = fmt;
                    chosenWf = wf;
                    formatFound = true;
                    break;
                }
                for (REFERENCE_TIME dur : durationCandidates) {
                    IAudioClient* testClient = nullptr;
                    HRESULT initHr = InitializeAudioClientWithAlignment(device, testClient, rate, dur, wf);
                    if (SUCCEEDED(initHr)) {
                        audioClient = testClient;
                        chosenRate = rate;
                        chosenFmt = fmt;
                        chosenWf = wf;
                        formatFound = true;
                        break;
                    } else if (testClient) {
                        testClient->Release();
                        testClient = nullptr;
                    }
                    if (initHr == AUDCLNT_E_DEVICE_IN_USE) {
                        deviceInUseDetected = true;
                        break;
                    }
                }
                if (formatFound || deviceInUseDetected) break;
            }
        }
        if (formatFound || deviceInUseDetected) break;
    }

    probeClient->Release();
    probeClient = nullptr;

    if (!formatFound || (acquireLock && !audioClient)) {
        std::string err;
        if (deviceInUseDetected) {
            err = "DAC device is in use by another application in Exclusive Mode (AUDCLNT_E_DEVICE_IN_USE): " + dacDeviceName;
        } else {
            err = "Failed to negotiate exclusive mode format with DAC: " + dacDeviceName;
        }
        LogError(err);
        dacDeviceName = "No Audio Device Available";
        return std::unexpected(err);
    }

    configuredDacRate = chosenRate;
    targetFormat = chosenFmt;
    waveFormat = chosenWf;

    if (acquireLock) {
        hr = audioClient->GetBufferSize(&outputBufferFrames);
        if (FAILED(hr)) {
            return std::unexpected(std::format("audioClient->GetBufferSize failed (HRESULT 0x{:08X})", static_cast<unsigned long>(hr)));
        }

        // Cache the exact aligned duration so that resume-from-pause can pass it
        // directly and skip the AUDCLNT_E_BUFFER_SIZE_NOT_ALIGNED two-pass retry.
        cachedBufferDuration = (configuredDacRate > 0)
            ? static_cast<REFERENCE_TIME>((10000000.0 * outputBufferFrames / configuredDacRate) + 0.5)
            : static_cast<REFERENCE_TIME>(configuredBufferMs * REFTIMES_PER_MILLISEC);

        cachedDurationCandidates.clear();
        if (cachedBufferDuration > 0) {
            cachedDurationCandidates.push_back(cachedBufferDuration);
        }
        for (REFERENCE_TIME d : durationCandidates) {
            if (std::find(cachedDurationCandidates.begin(), cachedDurationCandidates.end(), d) == cachedDurationCandidates.end()) {
                cachedDurationCandidates.push_back(d);
            }
        }

        hAudioEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        hr = audioClient->SetEventHandle(hAudioEvent);
        if (FAILED(hr)) {
            return std::unexpected(std::format("audioClient->SetEventHandle failed (HRESULT 0x{:08X})", static_cast<unsigned long>(hr)));
        }

        hr = audioClient->GetService(__uuidof(IAudioRenderClient), out_ptr(renderClient));
        if (FAILED(hr)) {
            return std::unexpected(std::format("audioClient->GetService(IAudioRenderClient) failed (HRESULT 0x{:08X})", static_cast<unsigned long>(hr)));
        }

        // Prefill silence buffer
        BYTE* pData = nullptr;
        if (SUCCEEDED(renderClient->GetBuffer(outputBufferFrames, &pData)) && pData) {
            size_t bytes = outputBufferFrames * waveFormat.Format.nBlockAlign;
            memset(pData, 0, bytes);
            renderClient->ReleaseBuffer(outputBufferFrames, 0);
        }

        hr = audioClient->Start();
        if (FAILED(hr)) {
            std::string err = std::format("audioClient->Start failed (HRESULT 0x{:08X})", static_cast<unsigned long>(hr));
            LogError(err);
            return std::unexpected(err);
        }

        // DAC Settling Time: set frames to be primed with silence asynchronously in audio thread
        if (configuredSettlingMs > 0) {
            settlingFramesRemaining.store((configuredSettlingMs * configuredDacRate) / 1000, std::memory_order_release);
        } else {
            settlingFramesRemaining.store(0, std::memory_order_release);
        }
    } else {
        cachedBufferDuration = preferredDuration;
        cachedDurationCandidates = durationCandidates;
        outputBufferFrames = (configuredDacRate > 0)
            ? static_cast<UINT32>((static_cast<double>(preferredDuration) * configuredDacRate / 10000000.0) + 0.5)
            : 0;
        if (outputBufferFrames == 0 && configuredDacRate > 0) {
            outputBufferFrames = static_cast<UINT32>((configuredBufferMs * configuredDacRate) / 1000.0);
        }
    }

    if (shmHeader) {
        shmHeader->dacSampleRate = configuredDacRate;
        shmHeader->dacLatencyFrames = outputBufferFrames;
        shmHeader->dacChannels = 2;
        shmHeader->dacReady.store(1, std::memory_order_release);
    }

    if (vstChain) {
        int bs = PresetManager::Instance().GetSessionState().vstBlockSize;
        if (bs < 0) bs = 0;
        int activeBs = (bs > 0) ? bs : static_cast<int>(outputBufferFrames);
        vstChain->SetSampleRateAndBlockSize(configuredDacRate, activeBs);
    }

    LogInfo(std::string("InitWasapiDac: ") + (acquireLock ? "Successfully opened DAC '" : "Probed DAC '") +
            dacDeviceName + "' (" + activeDeviceId + ") at " +
            std::to_string(configuredDacRate) + " Hz, " + GetDacFormatName() +
            ", buffer " + std::to_string(outputBufferFrames) + " frames (" +
            std::to_string(configuredBufferMs) + " ms)" +
            (acquireLock ? "" : " [exclusive lock deferred until playback]"));

    if (!activeDeviceId.empty() && selectedDeviceId != activeDeviceId) {
        selectedDeviceId = activeDeviceId;
        PresetManager::Instance().GetSessionState().dacDeviceId = activeDeviceId;
        PresetManager::Instance().SaveSessionState();
    }

    return {};
}

void RackAudioEngine::CloseWasapiDac() {
    if (shmHeader) {
        shmHeader->dacReady.store(0, std::memory_order_release);
        shmHeader->dacLatencyFrames = 0;
    }
    if (audioClient) {
        audioClient->Stop();
        audioClient->Release();
        audioClient = nullptr;
    }
    if (renderClient) {
        renderClient->Release();
        renderClient = nullptr;
    }
    if (device) {
        device->Release();
        device = nullptr;
    }
    if (enumerator) {
        enumerator->Release();
        enumerator = nullptr;
    }
    if (hAudioEvent) {
        CloseHandle(hAudioEvent);
        hAudioEvent = nullptr;
    }
    if (resampler) {
        soxr_delete(resampler);
        resampler = nullptr;
        resamplerInRate = 0;
        resamplerOutRate = 0;
    }
    if (GetTransportState() != sna::ipc::TransportPlaying) {
        resampleInputStaging.clear();
        pausedUnplayedStaging.clear();
    }
    resampleOutputStaging.clear();
    tempResampleOut.clear();
    recentOutputFloats.clear();
    cachedBufferDuration = 0;
    cachedDurationCandidates.clear();
}

bool RackAudioEngine::Start() {
    if (isRunning.load()) return true;

    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    InitSharedMemory();

    // Prevent Windows 10/11 EcoQoS / background power throttling from starving real-time audio on laptops
    PROCESS_POWER_THROTTLING_STATE powerThrottling{};
    powerThrottling.Version = PROCESS_POWER_THROTTLING_CURRENT_VERSION;
    powerThrottling.ControlMask = PROCESS_POWER_THROTTLING_EXECUTION_SPEED;
    powerThrottling.StateMask = 0;
    SetProcessInformation(GetCurrentProcess(), ProcessPowerThrottling, &powerThrottling, sizeof(powerThrottling));

    auto& session = PresetManager::Instance().GetSessionState();
    oversamplingMode = session.oversampling;
    selectedDeviceId = session.dacDeviceId;
    configuredBufferMs = session.dacBufferMs;
    configuredSettlingMs = session.dacSettlingMs;
    configuredHeadroomDb = session.headroomDb;
    headroomMultiplier = static_cast<float>(std::pow(10.0, configuredHeadroomDb / 20.0));
    soxrQuality = session.soxrQuality;
    preOversamplingCount = session.preOversamplingCount;
    preHeadroomCount = session.preHeadroomCount;

    bool shouldLock = (GetTransportState() == sna::ipc::TransportPlaying);
    if (auto initRes = InitWasapiDac(shouldLock); !initRes) {
        if (!selectedDeviceId.empty()) {
            LogWarning(std::format("InitWasapiDac failed on Start() with selected device '{}': {}, falling back to default device", selectedDeviceId, initRes.error()));
            selectedDeviceId.clear();
            PresetManager::Instance().GetSessionState().dacDeviceId.clear();
            PresetManager::Instance().SaveSessionState();
            if (auto fallbackRes = InitWasapiDac(shouldLock); !fallbackRes) {
                LogError(std::format("InitWasapiDac failed on Start() even with default device: {}", fallbackRes.error()));
            }
        } else {
            LogError(std::format("InitWasapiDac failed on Start(): {}", initRes.error()));
        }
    }

    auto applyChainRates = [&]() {
        uint32_t inRate = (shmHeader && shmHeader->inputSampleRate > 0) ? shmHeader->inputSampleRate : 44100;
        int bs = session.vstBlockSize;
        if (bs < 0) bs = 0;
        int activeBs = (bs > 0) ? bs : static_cast<int>(outputBufferFrames);
        size_t total = vstChain->GetPluginCount();
        size_t split = (std::min)(static_cast<size_t>(std::max(0, preOversamplingCount)), total);
        if (split > 0) {
            vstChain->SetSampleRateAndBlockSizeForRange(0, split, static_cast<double>(inRate), activeBs);
        }
        if (split < total) {
            vstChain->SetSampleRateAndBlockSizeForRange(split, total, static_cast<double>(configuredDacRate), activeBs);
        }
    };

    if (session.hasActiveChain) {
        RackPreset activePreset;
        activePreset.name = "Active Session";
        activePreset.plugins = session.activeChain;
        activePreset.preOversamplingCount = preOversamplingCount;
        activePreset.preHeadroomCount = preHeadroomCount;
        activePreset.oversampling = oversamplingMode;
        activePreset.headroomDb = configuredHeadroomDb;
        activePreset.yellowThresholdDb = session.yellowThresholdDb;
        vstChain->LoadPreset(activePreset);
        applyChainRates();
    } else {
        std::string presetPath = PresetManager::Instance().GetDefaultPresetPath();
        if (!presetPath.empty()) {
            auto presetRes = PresetManager::Instance().LoadPreset(presetPath);
            if (presetRes) {
                preOversamplingCount = presetRes->preOversamplingCount;
                preHeadroomCount = presetRes->preHeadroomCount;
                vstChain->LoadPreset(*presetRes);
                applyChainRates();
                SaveActiveChainToSession();
            } else {
                LogError(std::format("Failed to load preset '{}': {}", presetPath, presetRes.error()));
            }
        }
    }

    isRunning.store(true);
    audioThread = std::jthread([this](std::stop_token st) { AudioThreadProc(st); });
    return true;
}

void RackAudioEngine::Stop() {
    if (!isRunning.load()) return;
    isRunning.store(false);

    audioThread.request_stop();
    if (hAudioEvent) {
        SetEvent(hAudioEvent);
    }
    if (audioThread.joinable()) {
        audioThread.join();
    }

    CloseWasapiDac();
    if (vstChain) {
        vstChain->Shutdown();
    }
    CloseSharedMemory();
    CoUninitialize();
}

bool RackAudioEngine::RestartDac() {
    std::lock_guard<std::recursive_mutex> lock(dacMutex);

    if (audioThread.joinable()) {
        isRunning.store(false);
        audioThread.request_stop();
        if (hAudioEvent) {
            SetEvent(hAudioEvent);
        }
        audioThread.join();
    }

    CloseWasapiDac();

    bool wasPlaying = (GetTransportState() == sna::ipc::TransportPlaying);
    auto ok = InitWasapiDac(wasPlaying);
    if (!ok && !selectedDeviceId.empty()) {
        LogWarning(std::format("InitWasapiDac failed for selected device '{}' ({}), falling back to default device", selectedDeviceId, ok.error()));
        selectedDeviceId.clear();
        PresetManager::Instance().GetSessionState().dacDeviceId.clear();
        PresetManager::Instance().SaveSessionState();
        ok = InitWasapiDac(wasPlaying);
    }

    if (ok) {
        if (wasPlaying) {
            settlingFramesRemaining.store(0, std::memory_order_release);
        }
        isRunning.store(true);
        audioThread = std::jthread([this](std::stop_token st) { AudioThreadProc(st); });
    } else {
        LogError(std::format("RestartDac: failed to initialize DAC: {}", ok.error()));
    }
    return ok.has_value();
}

void RackAudioEngine::SetOversamplingMode(const std::string& mode) {
    oversamplingMode = mode;
    PresetManager::Instance().GetSessionState().oversampling = mode;
    PresetManager::Instance().SaveSessionState();
    RestartDac();
}

void RackAudioEngine::SetDacDeviceId(const std::string& id) {
    selectedDeviceId = id;
    PresetManager::Instance().GetSessionState().dacDeviceId = id;
    PresetManager::Instance().SaveSessionState();
    RestartDac();
}

void RackAudioEngine::SetDacBufferMs(double ms) {
    configuredBufferMs = ms;
    PresetManager::Instance().GetSessionState().dacBufferMs = ms;
    PresetManager::Instance().SaveSessionState();
    RestartDac();
}

void RackAudioEngine::SetDacSettlingMs(int ms) {
    configuredSettlingMs = ms;
    PresetManager::Instance().GetSessionState().dacSettlingMs = ms;
    PresetManager::Instance().SaveSessionState();
    if (ms > 0 && configuredDacRate > 0) {
        settlingFramesRemaining.store((ms * configuredDacRate) / 1000, std::memory_order_release);
    } else {
        settlingFramesRemaining.store(0, std::memory_order_release);
    }
}

void RackAudioEngine::SetHeadroomDb(double db) {
    configuredHeadroomDb = db;
    headroomMultiplier = static_cast<float>(std::pow(10.0, db / 20.0));
    PresetManager::Instance().GetSessionState().headroomDb = db;
    PresetManager::Instance().SaveSessionState();
}

void RackAudioEngine::SetSoxrQuality(const std::string& quality) {
    soxrQuality = quality;
    PresetManager::Instance().GetSessionState().soxrQuality = quality;
    PresetManager::Instance().SaveSessionState();
    if (resampler) {
        soxr_delete(resampler);
        resampler = nullptr;
    }
}

void RackAudioEngine::SetPreOversamplingCount(int count) {
    preOversamplingCount = count;
    PresetManager::Instance().GetSessionState().preOversamplingCount = count;
    PresetManager::Instance().SaveSessionState();
    if (vstChain) {
        uint32_t inRate = (shmHeader && shmHeader->inputSampleRate > 0) ? shmHeader->inputSampleRate : 44100;
        int bs = PresetManager::Instance().GetSessionState().vstBlockSize;
        if (bs < 0) bs = 0;
        int activeBs = (bs > 0) ? bs : static_cast<int>(outputBufferFrames);
        size_t total = vstChain->GetPluginCount();
        size_t split = (std::min)(static_cast<size_t>(std::max(0, count)), total);
        if (split > 0) {
            vstChain->SetSampleRateAndBlockSizeForRange(0, split, static_cast<double>(inRate), activeBs);
        }
        if (split < total) {
            vstChain->SetSampleRateAndBlockSizeForRange(split, total, static_cast<double>(configuredDacRate), activeBs);
        }
    }
}

void RackAudioEngine::SetPreHeadroomCount(int count) {
    preHeadroomCount = count;
    PresetManager::Instance().GetSessionState().preHeadroomCount = count;
    PresetManager::Instance().SaveSessionState();
}

void RackAudioEngine::SaveActiveChainToSession() {
    if (!vstChain) return;
    auto& session = PresetManager::Instance().GetSessionState();
    session.preOversamplingCount = preOversamplingCount;
    session.preHeadroomCount = preHeadroomCount;
    session.oversampling = oversamplingMode;
    session.headroomDb = configuredHeadroomDb;
    vstChain->SyncToSessionState();
}

std::vector<DacDeviceInfo> RackAudioEngine::GetAvailableOutputDevices() {
    std::vector<DacDeviceInfo> list;
    IMMDeviceEnumerator* pEnum = nullptr;
    if (SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator), out_ptr(pEnum)))) {
        IMMDeviceCollection* col = nullptr;
        if (SUCCEEDED(pEnum->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, &col))) {
            UINT count = 0;
            col->GetCount(&count);
            for (UINT i = 0; i < count; ++i) {
                IMMDevice* dev = nullptr;
                if (SUCCEEDED(col->Item(i, &dev))) {
                    LPWSTR idPtr = nullptr;
                    std::string dId;
                    if (SUCCEEDED(dev->GetId(&idPtr))) {
                        int size = WideCharToMultiByte(CP_UTF8, 0, idPtr, -1, nullptr, 0, nullptr, nullptr);
                        if (size > 0) {
                            dId.resize(size - 1);
                            WideCharToMultiByte(CP_UTF8, 0, idPtr, -1, &dId[0], size, nullptr, nullptr);
                        }
                        CoTaskMemFree(idPtr);
                    }
                    IPropertyStore* ps = nullptr;
                    std::string dName = "Audio Endpoint";
                    if (SUCCEEDED(dev->OpenPropertyStore(STGM_READ, &ps))) {
                        PROPVARIANT pv;
                        PropVariantInit(&pv);
                        if (SUCCEEDED(ps->GetValue(PKEY_Device_FriendlyName, &pv)) && pv.pwszVal) {
                            int size = WideCharToMultiByte(CP_UTF8, 0, pv.pwszVal, -1, nullptr, 0, nullptr, nullptr);
                            if (size > 0) {
                                dName.resize(size - 1);
                                WideCharToMultiByte(CP_UTF8, 0, pv.pwszVal, -1, &dName[0], size, nullptr, nullptr);
                            }
                            PropVariantClear(&pv);
                        }
                        ps->Release();
                    }
                    list.push_back({ dId, dName });
                    dev->Release();
                }
            }
            col->Release();
        }
        pEnum->Release();
    }
    return list;
}

std::string RackAudioEngine::GetDacFormatName() const {
    switch (targetFormat) {
        case FormatFloat32: return "32-bit Float";
        case FormatPCM32: return "32-bit PCM";
        case FormatPCM24In32: return "24-in-32 PCM";
        case FormatPCM24Packed: return "24-bit Packed";
        case FormatPCM16: return "16-bit PCM";
        default: return "Unknown";
    }
}

sna::ipc::TransportState RackAudioEngine::GetTransportState() const {
    if (!shmHeader || !IsConnectedToMusikcube()) return sna::ipc::TransportStopped;
    return static_cast<sna::ipc::TransportState>(shmHeader->transportState.load(std::memory_order_relaxed));
}

bool RackAudioEngine::IsConnectedToMusikcube() const {
    if (!shmHeader) return false;
    uint32_t pid = shmHeader->clientPid.load(std::memory_order_relaxed);
    if (pid != 0) {
        HANDLE hProc = OpenProcess(SYNCHRONIZE, FALSE, pid);
        if (hProc) {
            DWORD wait = WaitForSingleObject(hProc, 0);
            CloseHandle(hProc);
            if (wait == WAIT_TIMEOUT) {
                return true;
            }
        }
    }
    uint64_t hb = shmHeader->clientHeartbeatMs.load(std::memory_order_relaxed);
    if (hb > 0 && (GetTickCount64() - hb) < 3000) {
        return true;
    }
    return shmHeader->clientConnected.load(std::memory_order_relaxed) != 0;
}

void RackAudioEngine::AudioThreadProc(std::stop_token st) {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);

    std::stop_callback stopCb(st, [this]() {
        if (hAudioEvent) {
            SetEvent(hAudioEvent);
        }
    });

    // Eliminate microcode exceptions on decaying tails, lookahead FIR, and limiter releases
    _MM_SET_FLUSH_ZERO_MODE(_MM_FLUSH_ZERO_ON);
    _MM_SET_DENORMALS_ZERO_MODE(_MM_DENORMALS_ZERO_ON);

    // Protect 10ms hardware buffer against scheduling jitter and DPC preemption
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);

    DWORD taskIndex = 0;
    mmcssHandle = AvSetMmThreadCharacteristicsW(L"Pro Audio", &taskIndex);
    if (mmcssHandle) {
        AvSetMmThreadPriority(mmcssHandle, AVRT_PRIORITY_CRITICAL);
    }

    bool wasapiStopped = (audioClient != nullptr);
    bool wasapiPaused = false;
    bool wasapiLockReleased = (audioClient == nullptr);
    lastSeenFlushGen = shmHeader ? shmHeader->flushGeneration.load(std::memory_order_relaxed) : 0;
    int consecutiveTimeouts = 0;
    int consecutiveGlitches = 0;
    auto lastRenderTimestamp = std::chrono::steady_clock::now();

    // Ensure audio client starts in stopped state if it was primed with silence in InitWasapiDac
    if (audioClient) {
        audioClient->Stop();
        audioClient->Reset();
    }

    while (!st.stop_requested() && isRunning.load()) {
        // ── WASAPI exclusive-mode stop / pause / resume ─────────────────────
        {
            auto ts = GetTransportState();

            if (ts == sna::ipc::TransportStopped) {
                if (!wasapiStopped) {
                    wasapiStopped = true;
                    wasapiPaused = false;
                    if (audioClient) {
                        wasapiLockReleased = false;
                        audioClient->Stop();
                        audioClient->Reset();
                        LogInfo("Stopped WASAPI exclusive stream");
                    }
                }
                if (hAudioReady) {
                    WaitForSingleObject(hAudioReady, 20);
                } else {
                    Sleep(20);
                }
                continue;
            }

            if (ts == sna::ipc::TransportPausedReleaseLock) {
                if (!wasapiLockReleased) {
                    wasapiLockReleased = true;
                    wasapiPaused = false;
                    wasapiStopped = false;
                    if (audioClient) {
                        UINT32 padding = 0;
                        if (SUCCEEDED(audioClient->GetCurrentPadding(&padding)) && padding > 0 && outputBufferFrames > 0) {
                            UINT32 unplayedFrames = padding;
                            if (!recentOutputFloats.empty()) {
                                size_t availableFrames = recentOutputFloats.size() / 2;
                                if (unplayedFrames > availableFrames) {
                                    unplayedFrames = static_cast<UINT32>(availableFrames);
                                }
                                if (unplayedFrames > 0) {
                                    pausedUnplayedStaging.clear();
                                    pausedUnplayedStaging.insert(
                                        pausedUnplayedStaging.end(),
                                        recentOutputFloats.end() - (unplayedFrames * 2),
                                        recentOutputFloats.end()
                                    );
                                    LogInfo("Preserved " + std::to_string(unplayedFrames) + " unplayed frames on release-lock stop");
                                }
                            }
                        }
                        audioClient->Stop();
                        audioClient->Reset();
                        audioClient->Release();
                        audioClient = nullptr;
                    }
                    if (renderClient) {
                        renderClient->Release();
                        renderClient = nullptr;
                    }
                    if (hAudioEvent) {
                        CloseHandle(hAudioEvent);
                        hAudioEvent = nullptr;
                    }
                    outputBufferFrames = 0;
                    recentOutputFloats.clear();
                    if (shmHeader) {
                        shmHeader->dacReady.store(0, std::memory_order_release);
                        shmHeader->dacLatencyFrames = 0;
                    }
                    LogInfo("Released WASAPI exclusive lock on Stop (1st stop)");
                }
                if (hAudioReady) {
                    WaitForSingleObject(hAudioReady, 20);
                } else {
                    Sleep(20);
                }
                continue;
            }

            if (ts == sna::ipc::TransportPaused) {
                if (!wasapiPaused) {
                    wasapiPaused = true;
                    wasapiLockReleased = false;
                    if (audioClient) {
                        audioClient->Stop();
                        LogInfo("Paused WASAPI exclusive stream");
                    }
                }
                if (hAudioReady) {
                    WaitForSingleObject(hAudioReady, 20);
                } else {
                    Sleep(20);
                }
                continue;
            }

            // ts == TransportPlaying:
            if (wasapiLockReleased || !audioClient) {
                // Acquire WASAPI exclusive mode (initial playback or after release-lock stop)
                bool resumeOk = false;
                if (device) {
                    const auto& candidates = !cachedDurationCandidates.empty()
                        ? cachedDurationCandidates
                        : (cachedBufferDuration > 0 ? std::vector<REFERENCE_TIME>{ cachedBufferDuration } : std::vector<REFERENCE_TIME>{ static_cast<REFERENCE_TIME>(configuredBufferMs * REFTIMES_PER_MILLISEC) });

                    for (REFERENCE_TIME dur : candidates) {
                        hAudioEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
                        HRESULT hr = InitializeAudioClientWithAlignment(device, audioClient, configuredDacRate, dur, waveFormat);
                        if (SUCCEEDED(hr) && audioClient) {
                            bool ok = SUCCEEDED(audioClient->SetEventHandle(hAudioEvent));
                            ok = ok && SUCCEEDED(audioClient->GetService(__uuidof(IAudioRenderClient), out_ptr(renderClient)));
                            if (ok) {
                                audioClient->GetBufferSize(&outputBufferFrames);
                                if (configuredSettlingMs > 0) {
                                    settlingFramesRemaining.store((configuredSettlingMs * configuredDacRate) / 1000, std::memory_order_release);
                                }
                                RenderNextBlock(outputBufferFrames);
                                audioClient->Start();
                                if (shmHeader) {
                                    shmHeader->dacLatencyFrames = outputBufferFrames;
                                    shmHeader->dacReady.store(1, std::memory_order_release);
                                }
                                if (hBufferNeeded) {
                                    SetEvent(hBufferNeeded);
                                }
                                resumeOk = true;
                                LogInfo("Acquired WASAPI exclusive lock on playback");
                                break;
                            }
                        }
                        if (audioClient) { audioClient->Release(); audioClient = nullptr; }
                        if (hAudioEvent) { CloseHandle(hAudioEvent); hAudioEvent = nullptr; }
                        renderClient = nullptr;
                    }
                }
                if (!resumeOk) {
                    // Fallback to full negotiation if the probed format/duration could not be initialized directly
                    if (auto fullInit = InitWasapiDac(true); fullInit) {
                        RenderNextBlock(outputBufferFrames);
                        if (shmHeader) {
                            shmHeader->dacLatencyFrames = outputBufferFrames;
                            shmHeader->dacReady.store(1, std::memory_order_release);
                        }
                        if (hBufferNeeded) {
                            SetEvent(hBufferNeeded);
                        }
                        resumeOk = true;
                    }
                }
                if (resumeOk) {
                    wasapiLockReleased = false;
                    wasapiPaused = false;
                    wasapiStopped = false;
                    lastRenderTimestamp = std::chrono::steady_clock::now();
                } else {
                    if (hAudioReady) {
                        WaitForSingleObject(hAudioReady, 20);
                    } else {
                        Sleep(20);
                    }
                    continue;
                }
            } else if (wasapiStopped) {
                // Starting fresh from stop: render initial audio buffer (Buffer 0) and start DAC
                RenderNextBlock(outputBufferFrames);
                if (audioClient) {
                    HRESULT hr = audioClient->Start();
                    if (SUCCEEDED(hr)) {
                        LogInfo("Started WASAPI exclusive stream from stop");
                    } else {
                        LogWarning("audioClient->Start failed from stop (" + std::to_string(hr) + ")");
                    }
                }
                wasapiStopped = false;
                wasapiPaused = false;
                wasapiLockReleased = false;
                lastRenderTimestamp = std::chrono::steady_clock::now();
            } else if (wasapiPaused) {
                // Resumed from pause: restart the audio client directly so
                // playback continues immediately from the exact paused position with
                // zero silence gap, zero skipped audio, and no DAC clock relock delay.
                if (audioClient) {
                    HRESULT hr = audioClient->Start();
                    if (SUCCEEDED(hr)) {
                        LogInfo("Resumed WASAPI exclusive stream");
                    } else {
                        LogWarning("audioClient->Start failed on Resume (" + std::to_string(hr) + ")");
                    }
                }
                wasapiPaused = false;
                wasapiLockReleased = false;
                lastRenderTimestamp = std::chrono::steady_clock::now();
            }
        }
        // ─────────────────────────────────────────────────────────────────────

        if (!audioClient || !renderClient || !hAudioEvent) {
            Sleep(20);
            continue;
        }

        HANDLE waitHandles[2] = { hAudioEvent, hAudioReady };
        DWORD handleCount = (hAudioReady != nullptr) ? 2 : 1;
        DWORD waitRes = WaitForMultipleObjects(handleCount, waitHandles, FALSE, 100);

        if (st.stop_requested() || !isRunning.load()) break;

        auto tsCurrent = GetTransportState();
        if (tsCurrent != sna::ipc::TransportPlaying) {
            // Transport is no longer playing (paused, stopped, etc.): do NOT render
            // a buffer of silence into the DAC or overwrite recentOutputFloats!
            // Continue immediately so the transport state handler at the top of the loop
            // can pause or stop WASAPI cleanly.
            consecutiveTimeouts = 0;
            consecutiveGlitches = 0;
            continue;
        }

        if (waitRes == WAIT_TIMEOUT) {
            consecutiveTimeouts++;
            if (consecutiveTimeouts >= 3) {
                LogWarning("AudioThreadProc: WASAPI event timed out 3 times consecutively, recovering DAC stream...");
                consecutiveTimeouts = 0;
                consecutiveGlitches = 0;
                CloseWasapiDac();
                Sleep(50);
                if (auto recRes = InitWasapiDac(true); recRes) {
                    LogInfo("AudioThreadProc: DAC stream recovered after event timeout");
                    wasapiStopped = false;
                    wasapiPaused = false;
                    wasapiLockReleased = false;
                    lastRenderTimestamp = std::chrono::steady_clock::now();
                } else {
                    LogWarning(std::format("AudioThreadProc: DAC stream recovery failed: {}", recRes.error()));
                    Sleep(250);
                }
            }
            continue;
        }

        if (waitRes != WAIT_OBJECT_0) {
            continue;
        }
        consecutiveTimeouts = 0;

        UINT32 framesNeeded = outputBufferFrames;
        if (framesNeeded == 0) continue;

        auto nowRender = std::chrono::steady_clock::now();
        double elapsedMs = std::chrono::duration<double, std::milli>(nowRender - lastRenderTimestamp).count();
        lastRenderTimestamp = nowRender;
        double expectedPeriodMs = (configuredDacRate > 0)
            ? (static_cast<double>(framesNeeded) * 1000.0 / static_cast<double>(configuredDacRate))
            : configuredBufferMs;
        if (expectedPeriodMs > 0.0 && elapsedMs > expectedPeriodMs * 2.5 && elapsedMs < 2000.0) {
            consecutiveGlitches++;
            static auto lastGlitchLog = std::chrono::steady_clock::time_point{};
            if (nowRender - lastGlitchLog >= std::chrono::seconds(2)) {
                lastGlitchLog = nowRender;
                LogWarning(std::format("AudioThreadProc: WASAPI period stall {:.2f} ms (expected {:.2f} ms, dspLoad {:.1f}%)",
                    elapsedMs, expectedPeriodMs, dspLoadPercent.load(std::memory_order_relaxed)));
            }
        } else {
            consecutiveGlitches = 0;
        }

        if (!RenderNextBlock(framesNeeded) || consecutiveGlitches >= 6) {
            if (consecutiveGlitches >= 6) {
                LogWarning("AudioThreadProc: Detected sustained WASAPI period desync/starvation, resetting DAC stream...");
            } else {
                LogWarning("AudioThreadProc: RenderNextBlock failed, attempting DAC stream recovery...");
            }
            consecutiveGlitches = 0;
            CloseWasapiDac();
            Sleep(50);
            if (auto recRes = InitWasapiDac(true); recRes) {
                LogInfo("AudioThreadProc: DAC stream recovered successfully");
                wasapiStopped = false;
                wasapiPaused = false;
                wasapiLockReleased = false;
                lastRenderTimestamp = std::chrono::steady_clock::now();
            } else {
                LogWarning(std::format("AudioThreadProc: DAC stream recovery failed: {}", recRes.error()));
                Sleep(250);
            }
        }
    }

    if (mmcssHandle) {
        AvRevertMmThreadCharacteristics(mmcssHandle);
        mmcssHandle = nullptr;
    }

    CoUninitialize();
}

bool RackAudioEngine::RenderNextBlock(UINT32 framesNeeded) {
    if (framesNeeded == 0 || !renderClient) return false;

    auto dspStartTime = std::chrono::high_resolution_clock::now();

    // 1. Resample from Shared Memory to configuredDacRate
    uint32_t inRate = (shmHeader && shmHeader->inputSampleRate > 0) ? shmHeader->inputSampleRate : 44100;
    currentInputRate = inRate;
    currentInputChannels = (shmHeader && shmHeader->inputChannels > 0) ? shmHeader->inputChannels : 2;

    if (dspProcessBuffer.size() < framesNeeded * 2) {
        dspProcessBuffer.resize(framesNeeded * 2);
    }
    std::span<float> dspSpan(dspProcessBuffer.data(), framesNeeded * 2);

    uint32_t curFlush = shmHeader ? shmHeader->flushGeneration.load(std::memory_order_acquire) : 0;
    bool flushRequested = (curFlush != lastSeenFlushGen);
    if (flushRequested) {
        lastSeenFlushGen = curFlush;
    }

    auto transportNow = GetTransportState();
    if (transportNow == sna::ipc::TransportStopped || flushRequested) {
        // The plugin's Stop() or seek flushed the ring synchronously; clear
        // all staging and resampler buffers so no stale pre-seek audio plays out.
        resampleInputStaging.clear();
        resampleOutputStaging.clear();
        pausedUnplayedStaging.clear();
        recentOutputFloats.clear();
        if (resampler) {
            soxr_clear(resampler);
        }
        if (vstChain) {
            vstChain->Reset();
        }
    }

    uint32_t settling = settlingFramesRemaining.load(std::memory_order_relaxed);
    if (settling > 0) {
        uint32_t toSettle = (std::min)(framesNeeded, settling);
        settlingFramesRemaining.fetch_sub(toSettle, std::memory_order_relaxed);
        std::ranges::fill(dspSpan, 0.0f);
        if (hBufferNeeded) SetEvent(hBufferNeeded);
    } else {
        size_t takeFromUnplayed = 0;
        if (!pausedUnplayedStaging.empty()) {
            size_t unplayedAvail = pausedUnplayedStaging.size() / 2;
            takeFromUnplayed = (std::min)(unplayedAvail, static_cast<size_t>(framesNeeded));
            std::span<const float> unplayedSpan(pausedUnplayedStaging.data(), takeFromUnplayed * 2);
            std::ranges::copy(unplayedSpan, dspSpan.begin());
            pausedUnplayedStaging.erase(pausedUnplayedStaging.begin(), pausedUnplayedStaging.begin() + (takeFromUnplayed * 2));
        }

        size_t missingFrames = framesNeeded - takeFromUnplayed;
        std::span<float> targetSpan = dspSpan.subspan(takeFromUnplayed * 2, missingFrames * 2);
        float* targetPtr = targetSpan.data();

        if (missingFrames > 0) {
            if (configuredDacRate == inRate) {
                // Native rate: consume any remaining input staging frames first
                size_t takeFromStaging = 0;
                if (!resampleInputStaging.empty()) {
                    size_t availStaging = resampleInputStaging.size() / 2;
                    takeFromStaging = (std::min)(availStaging, missingFrames);
                    std::span<const float> stagingSpan(resampleInputStaging.data(), takeFromStaging * 2);
                    std::ranges::copy(stagingSpan, targetSpan.begin());
                    resampleInputStaging.erase(resampleInputStaging.begin(), resampleInputStaging.begin() + (takeFromStaging * 2));
                }

                size_t stillMissing = missingFrames - takeFromStaging;
                size_t read = 0;
                if (stillMissing > 0 && shmHeader && GetTransportState() == sna::ipc::TransportPlaying) {
                    read = sna::ipc::ShmRead(shmHeader, targetSpan.subspan(takeFromStaging * 2).data(), stillMissing);
                }
                if (takeFromStaging + read < missingFrames) {
                    std::ranges::fill(targetSpan.subspan((takeFromStaging + read) * 2), 0.0f);
                    if (GetTransportState() == sna::ipc::TransportPlaying) {
                        underrunCount.fetch_add(1, std::memory_order_relaxed);
                    }
                }
                if (hBufferNeeded) SetEvent(hBufferNeeded);

                // For native rate, process all plugins with headroom inserted at preHeadroomCount
                if (vstChain) {
                    int bs = PresetManager::Instance().GetSessionState().vstBlockSize;
                    if (bs < 0) bs = 0;
                    size_t totalPlugins = vstChain->GetPluginCount();

                    if (preHeadroomCount < 0) {
                        // Default: Headroom applied after all plugins
                        vstChain->ProcessRange(0, totalPlugins, targetPtr, static_cast<int>(missingFrames), 2, bs);
                        if (headroomMultiplier < 0.999f) {
                            for (size_t i = 0; i < missingFrames * 2; ++i) targetPtr[i] *= headroomMultiplier;
                        }
                    } else if (preHeadroomCount == 0) {
                        // Headroom applied before all plugins
                        if (headroomMultiplier < 0.999f) {
                            for (size_t i = 0; i < missingFrames * 2; ++i) targetPtr[i] *= headroomMultiplier;
                        }
                        vstChain->ProcessRange(0, totalPlugins, targetPtr, static_cast<int>(missingFrames), 2, bs);
                    } else {
                        size_t splitHeadroom = (std::min)(static_cast<size_t>(preHeadroomCount), totalPlugins);
                        vstChain->ProcessRange(0, splitHeadroom, targetPtr, static_cast<int>(missingFrames), 2, bs);
                        if (headroomMultiplier < 0.999f) {
                            for (size_t i = 0; i < missingFrames * 2; ++i) targetPtr[i] *= headroomMultiplier;
                        }
                        if (splitHeadroom < totalPlugins) {
                            vstChain->ProcessRange(splitHeadroom, totalPlugins, targetPtr, static_cast<int>(missingFrames), 2, bs);
                        }
                    }
                } else {
                    if (headroomMultiplier < 0.999f) {
                        for (size_t i = 0; i < missingFrames * 2; ++i) targetPtr[i] *= headroomMultiplier;
                    }
                }
            } else {
                // Need SoXR streaming resampling up to 1536 kHz
                if (!resampler || resamplerInRate != inRate || resamplerOutRate != configuredDacRate) {
                    if (resampler) {
                        soxr_delete(resampler);
                        resampler = nullptr;
                    }
                    unsigned long recipe = SOXR_VHQ;
                    if (soxrQuality == "High") recipe = SOXR_HQ;
                    else if (soxrQuality == "Medium") recipe = SOXR_MQ;
                    else if (soxrQuality == "Low") recipe = SOXR_LQ;

                    soxr_quality_spec_t q_spec = soxr_quality_spec(recipe, 0);
                    soxr_io_spec_t io_spec = soxr_io_spec(SOXR_FLOAT32_I, SOXR_FLOAT32_I);
                    soxr_error_t err = nullptr;
                    resampler = soxr_create(inRate, configuredDacRate, 2, &err, &io_spec, &q_spec, nullptr);
                    if (!resampler || err) {
                        LogError(std::string("soxr_create failed: ") + (err ? soxr_strerror(err) : "unknown error"));
                        resampler = nullptr;
                    }
                    resamplerInRate = inRate;
                    resamplerOutRate = configuredDacRate;
                    resampleOutputStaging.clear();
                }

                if (resampler) {
                    int bs = PresetManager::Instance().GetSessionState().vstBlockSize;
                    if (bs < 0) bs = 0;
                    size_t totalPlugins = vstChain ? vstChain->GetPluginCount() : 0;
                    size_t preOsCount = (std::min)(static_cast<size_t>(std::max(0, preOversamplingCount)), totalPlugins);

                    // While we don't have enough resampled output frames for the DAC, fetch input,
                    // run pre-oversampling VSTs on input frames, and resample
                    while (resampleOutputStaging.size() < missingFrames * 2 && 
                           shmHeader && (GetTransportState() == sna::ipc::TransportPlaying || !resampleInputStaging.empty())) {
                        
                        uint64_t availInShm = (GetTransportState() == sna::ipc::TransportPlaying)
                            ? sna::ipc::ShmFramesAvailableToRead(shmHeader) : 0;
                        if (availInShm == 0 && resampleInputStaging.empty()) {
                            break; // No more input available in ring buffer
                        }

                        size_t outFramesMissing = missingFrames - (resampleOutputStaging.size() / 2);
                        size_t inFramesWanted = static_cast<size_t>(std::ceil(static_cast<double>(outFramesMissing) * inRate / configuredDacRate)) + 256;
                        size_t inToRead = (std::min)(static_cast<size_t>(availInShm), (std::max)(inFramesWanted, (size_t)1024));

                        if (inToRead > 0) {
                            size_t oldInputSamples = resampleInputStaging.size();
                            resampleInputStaging.resize(oldInputSamples + inToRead * 2);
                            size_t actualRead = sna::ipc::ShmRead(shmHeader, resampleInputStaging.data() + oldInputSamples, inToRead);
                            resampleInputStaging.resize(oldInputSamples + actualRead * 2);
                            if (hBufferNeeded) SetEvent(hBufferNeeded);

                            // Apply pre-oversampling VSTs [0, preOsCount) to the freshly read native input frames
                            if (actualRead > 0 && preOsCount > 0 && vstChain) {
                                vstChain->ProcessRange(0, preOsCount, resampleInputStaging.data() + oldInputSamples, static_cast<int>(actualRead), 2, bs);
                            }
                        }

                        size_t inAvailFrames = resampleInputStaging.size() / 2;
                        if (inAvailFrames == 0) break;

                        // Produce output into temporary buffer
                        size_t maxOut = static_cast<size_t>(std::ceil(static_cast<double>(inAvailFrames) * configuredDacRate / inRate)) + 64;
                        if (tempResampleOut.size() < maxOut * 2) {
                            tempResampleOut.resize(maxOut * 2);
                        }

                        size_t idone = 0;
                        size_t odone = 0;
                        soxr_error_t err = soxr_process(
                            resampler,
                            resampleInputStaging.data(), inAvailFrames, &idone,
                            tempResampleOut.data(), maxOut, &odone
                        );

                        if (err) {
                            LogError(std::string("soxr_process error: ") + soxr_strerror(err));
                            break;
                        }

                        if (idone > 0) {
                            resampleInputStaging.erase(resampleInputStaging.begin(), resampleInputStaging.begin() + idone * 2);
                        }
                        if (odone > 0) {
                            resampleOutputStaging.insert(resampleOutputStaging.end(), tempResampleOut.data(), tempResampleOut.data() + odone * 2);
                        }

                        if (idone == 0 && odone == 0) {
                            // SoXR needs more input to produce output
                            if (availInShm == 0) break;
                        }
                    }

                    // Transfer missingFrames to targetPtr
                    size_t readyFrames = resampleOutputStaging.size() / 2;
                    std::span<const float> readySpan(resampleOutputStaging.data(), resampleOutputStaging.size());
                    if (readyFrames >= missingFrames) {
                        std::ranges::copy(readySpan.first(missingFrames * 2), targetSpan.begin());
                        resampleOutputStaging.erase(resampleOutputStaging.begin(), resampleOutputStaging.begin() + missingFrames * 2);
                    } else {
                        // Underrun
                        if (readyFrames > 0) {
                            std::ranges::copy(readySpan.first(readyFrames * 2), targetSpan.begin());
                            resampleOutputStaging.clear();
                        }
                        std::ranges::fill(targetSpan.subspan(readyFrames * 2), 0.0f);
                        if (GetTransportState() == sna::ipc::TransportPlaying) {
                            underrunCount.fetch_add(1, std::memory_order_relaxed);
                        }
                    }
                    if (hBufferNeeded) SetEvent(hBufferNeeded);

                    // Post-oversampling VSTs [preOsCount, totalPlugins) and Headroom Attenuation
                    if (vstChain && preOsCount < totalPlugins) {
                        if (preHeadroomCount < 0) {
                            // Default: Headroom applied after all plugins
                            vstChain->ProcessRange(preOsCount, totalPlugins, targetPtr, static_cast<int>(missingFrames), 2, bs);
                            if (headroomMultiplier < 0.999f) {
                                for (size_t i = 0; i < missingFrames * 2; ++i) targetPtr[i] *= headroomMultiplier;
                            }
                        } else if (preHeadroomCount <= static_cast<int>(preOsCount)) {
                            // Headroom applied immediately after SoXR (before post-oversampling VSTs)
                            if (headroomMultiplier < 0.999f) {
                                for (size_t i = 0; i < missingFrames * 2; ++i) targetPtr[i] *= headroomMultiplier;
                            }
                            vstChain->ProcessRange(preOsCount, totalPlugins, targetPtr, static_cast<int>(missingFrames), 2, bs);
                        } else {
                            // Headroom applied between post-oversampling plugins at preHeadroomCount
                            size_t splitHeadroom = (std::min)(static_cast<size_t>(preHeadroomCount), totalPlugins);
                            vstChain->ProcessRange(preOsCount, splitHeadroom, targetPtr, static_cast<int>(missingFrames), 2, bs);
                            if (headroomMultiplier < 0.999f) {
                                for (size_t i = 0; i < missingFrames * 2; ++i) targetPtr[i] *= headroomMultiplier;
                            }
                            if (splitHeadroom < totalPlugins) {
                                vstChain->ProcessRange(splitHeadroom, totalPlugins, targetPtr, static_cast<int>(missingFrames), 2, bs);
                            }
                        }
                    } else {
                        if (headroomMultiplier < 0.999f) {
                            for (size_t i = 0; i < missingFrames * 2; ++i) targetPtr[i] *= headroomMultiplier;
                        }
                    }
                } else {
                    std::ranges::fill(targetSpan, 0.0f);
                }
            }
        }
    }

    // 3. Compute Master Telemetry (True Peak / ISP overshoot detection)
    float peak = 0.0f;
    float sumSq = 0.0f;
    size_t totalSamples = framesNeeded * 2;
    for (size_t i = 0; i < totalSamples; ++i) {
        float s = std::abs(dspProcessBuffer[i]);
        if (s > peak) peak = s;
        sumSq += s * s;
    }

    float curPeakDb = (peak > 1e-5f) ? (20.0f * std::log10(peak)) : -100.0f;
    float curRmsDb = (totalSamples > 0 && sumSq > 1e-10f) ? (20.0f * std::log10(std::sqrt(sumSq / totalSamples))) : -100.0f;

    auto now = std::chrono::steady_clock::now();
    float dt = std::chrono::duration<float>(now - lastMasterTelemetryTime).count();
    lastMasterTelemetryTime = now;
    if (dt > 1.0f) dt = 0.02f;

    float prevPeak = masterPeakDb.load(std::memory_order_relaxed);
    float decayDb = 15.0f * dt; // 1.5 dB / 100 ms release
    float newPeak = (curPeakDb >= prevPeak) ? curPeakDb : (std::max)(curPeakDb, prevPeak - decayDb);
    masterPeakDb.store(newPeak, std::memory_order_relaxed);
    masterRmsDb.store(curRmsDb, std::memory_order_relaxed);

    if (curPeakDb > 0.0f) {
        masterIspDb.store(curPeakDb, std::memory_order_relaxed);
    } else {
        float prevIsp = masterIspDb.load(std::memory_order_relaxed);
        if (prevIsp > -90.0f) {
            masterIspDb.store((std::max)(-100.0f, prevIsp - (25.0f * dt)), std::memory_order_relaxed);
        }
    }

    float prevHold = masterPeakHoldDb.load(std::memory_order_relaxed);
    if (curPeakDb >= prevHold) {
        masterPeakHoldDb.store(curPeakDb, std::memory_order_relaxed);
        masterPeakHoldTime = now;
    } else {
        auto elapsedHold = std::chrono::duration_cast<std::chrono::milliseconds>(now - masterPeakHoldTime).count();
        if (elapsedHold > 500) {
            masterPeakHoldDb.store((std::max)(newPeak, prevHold - (20.0f * dt)), std::memory_order_relaxed);
        }
    }

    // 4. Format Conversion and Output to WASAPI
    float clientVol = shmHeader ? shmHeader->clientVolume.load(std::memory_order_relaxed) : 1.0f;
    if (clientVol < 0.0f) clientVol = 0.0f;
    if (clientVol > 1.0f) clientVol = 1.0f;

    BYTE* pData = nullptr;
    HRESULT getBufHr = renderClient->GetBuffer(framesNeeded, &pData);
    if (SUCCEEDED(getBufHr) && pData) {
        recentOutputFloats.assign(dspSpan.begin(), dspSpan.end());
        if (clientVol < 0.999f) {
            for (float& f : recentOutputFloats) {
                f *= clientVol;
            }
        }

        size_t bytes = framesNeeded * waveFormat.Format.nBlockAlign;
        std::span<uint8_t> wasapiBytes(pData, bytes);

        if (clientVol <= 0.0001f) {
            // Instant mute: clear buffer immediately (<10ms)
            std::ranges::fill(wasapiBytes, static_cast<uint8_t>(0));
        } else if (targetFormat == FormatFloat32) {
            std::span<float> dst(reinterpret_cast<float*>(pData), totalSamples);
            if (clientVol >= 0.999f) {
                std::ranges::copy(dspSpan, dst.begin());
            } else {
                for (size_t i = 0; i < totalSamples; ++i) {
                    dst[i] = dspSpan[i] * clientVol;
                }
            }
        } else if (targetFormat == FormatPCM32) {
            std::span<int32_t> dst(reinterpret_cast<int32_t*>(pData), totalSamples);
            for (size_t i = 0; i < totalSamples; ++i) {
                double s = dspSpan[i] * clientVol;
                double clamped = (std::clamp)(s, -1.0, 1.0);
                dst[i] = (clamped >= 0.0)
                    ? static_cast<int32_t>(clamped * 2147483647.0)
                    : static_cast<int32_t>(clamped * 2147483648.0);
            }
        } else if (targetFormat == FormatPCM24In32) {
            std::span<int32_t> dst(reinterpret_cast<int32_t*>(pData), totalSamples);
            for (size_t i = 0; i < totalSamples; ++i) {
                double s = dspSpan[i] * clientVol;
                double clamped = (std::clamp)(s, -1.0, 1.0);
                int32_t val32 = (clamped >= 0.0)
                    ? static_cast<int32_t>(clamped * 2147483647.0)
                    : static_cast<int32_t>(clamped * 2147483648.0);
                dst[i] = static_cast<int32_t>(static_cast<uint32_t>(val32) & 0xFFFFFF00u);
            }
        } else if (targetFormat == FormatPCM24Packed) {
            std::span<uint8_t> dst = wasapiBytes;
            for (size_t i = 0; i < totalSamples; ++i) {
                double s = dspSpan[i] * clientVol;
                double clamped = (std::clamp)(s, -1.0, 1.0);
                int32_t val = (clamped >= 0.0)
                    ? static_cast<int32_t>(clamped * 8388607.0)
                    : static_cast<int32_t>(clamped * 8388608.0);
                uint32_t uval = static_cast<uint32_t>(val);
                dst[3 * i]     = static_cast<uint8_t>(uval & 0xFF);
                dst[3 * i + 1] = static_cast<uint8_t>((uval >> 8) & 0xFF);
                dst[3 * i + 2] = static_cast<uint8_t>((uval >> 16) & 0xFF);
            }
        } else if (targetFormat == FormatPCM16) {
            std::span<int16_t> dst(reinterpret_cast<int16_t*>(pData), totalSamples);
            for (size_t i = 0; i < totalSamples; ++i) {
                double s = dspSpan[i] * clientVol;
                double clamped = (std::clamp)(s, -1.0, 1.0);
                dst[i] = (clamped >= 0.0)
                    ? static_cast<int16_t>(clamped * 32767.0)
                    : static_cast<int16_t>(clamped * 32768.0);
            }
        }
        renderClient->ReleaseBuffer(framesNeeded, 0);
    } else {
        LogError("renderClient->GetBuffer failed: " + std::to_string(getBufHr));
        if (getBufHr == AUDCLNT_E_DEVICE_INVALIDATED || getBufHr == AUDCLNT_E_RESOURCES_INVALIDATED) {
            if (shmHeader) {
                shmHeader->dacReady.store(0, std::memory_order_release);
            }
        }
        return false;
    }

    // 5. DSP load telemetry
    auto dspEndTime = std::chrono::high_resolution_clock::now();
    double dspElapsedUs = std::chrono::duration<double, std::micro>(dspEndTime - dspStartTime).count();
    double bufferDurationUs = (static_cast<double>(framesNeeded) / configuredDacRate) * 1000000.0;
    float load = (bufferDurationUs > 0.0) ? static_cast<float>((dspElapsedUs / bufferDurationUs) * 100.0) : 0.0f;
    dspLoadPercent.store(load, std::memory_order_relaxed);
    if (shmHeader) {
        shmHeader->dspLoadPercent.store(load, std::memory_order_relaxed);
        shmHeader->underrunCount.store(underrunCount.load(std::memory_order_relaxed), std::memory_order_relaxed);
    }
    return true;
}
