#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <mmdeviceapi.h>
#include <Audioclient.h>
#include <avrt.h>

#include <plugins/common/shm_protocol.h>
#include "VstHost.h"
#include <soxr.h>

#include <atomic>
#include <thread>
#include <vector>
#include <string>
#include <memory>
#include <mutex>
#include <span>
#include <expected>

enum TargetFormatType {
    FormatFloat32,
    FormatPCM32,
    FormatPCM24In32,
    FormatPCM24Packed,
    FormatPCM16
};

struct DacDeviceInfo {
    std::string id;
    std::string name;
};

class RackAudioEngine {
public:
    static RackAudioEngine& Instance();

    bool Start();
    void Stop();
    bool RestartDac();

    void SetOversamplingMode(const std::string& mode);
    std::string GetOversamplingMode() const { return oversamplingMode; }

    std::vector<DacDeviceInfo> GetAvailableOutputDevices();
    void SetDacDeviceId(const std::string& id);
    std::string GetCurrentDeviceId() const { return !activeDeviceId.empty() ? activeDeviceId : selectedDeviceId; }

    std::string GetDacDeviceName() const { return dacDeviceName; }
    uint32_t GetDacSampleRate() const { return configuredDacRate; }
    std::string GetDacFormatName() const;
    double GetDacBufferMs() const { return configuredBufferMs; }
    void SetDacBufferMs(double ms);

    int GetDacSettlingMs() const { return configuredSettlingMs; }
    void SetDacSettlingMs(int ms);

    double GetHeadroomDb() const { return configuredHeadroomDb; }
    void SetHeadroomDb(double db);

    std::string GetSoxrQuality() const { return soxrQuality; }
    void SetSoxrQuality(const std::string& quality);

    int GetPreOversamplingCount() const { return preOversamplingCount; }
    void SetPreOversamplingCount(int count);

    int GetPreHeadroomCount() const { return preHeadroomCount; }
    void SetPreHeadroomCount(int count);

    uint32_t GetInputSampleRate() const { return currentInputRate; }
    uint32_t GetInputChannels() const { return currentInputChannels; }
    sna::ipc::TransportState GetTransportState() const;
    bool IsConnectedToMusikcube() const;

    float GetDspLoadPercent() const { return dspLoadPercent.load(std::memory_order_relaxed); }
    uint32_t GetUnderrunCount() const { return underrunCount.load(std::memory_order_relaxed); }

    float GetMasterPeakDb() const { return masterPeakDb.load(std::memory_order_relaxed); }
    float GetMasterRmsDb() const { return masterRmsDb.load(std::memory_order_relaxed); }
    float GetMasterIspDb() const { return masterIspDb.load(std::memory_order_relaxed); }
    float GetMasterPeakHoldDb() const { return masterPeakHoldDb.load(std::memory_order_relaxed); }

    std::span<const float> GetRecentOutputSpan() const { return recentOutputFloats; }
    std::span<float> GetDspProcessBufferSpan() { return dspProcessBuffer; }

    VstChain* GetVstChain() { return vstChain.get(); }
    void SaveActiveChainToSession();

private:
    RackAudioEngine();
    ~RackAudioEngine();

    bool InitSharedMemory();
    void CloseSharedMemory();

    std::expected<void, std::string> InitWasapiDac(bool acquireLock = true);
    void CloseWasapiDac();

    void AudioThreadProc(std::stop_token st);
    bool RenderNextBlock(UINT32 framesNeeded);

    std::atomic<bool> isRunning{false};
    std::jthread audioThread;
    uint32_t lastSeenFlushGen = 0;

    // Shared Memory IPC
    HANDLE hMapFile = nullptr;
    sna::ipc::SnaAudioHeader* shmHeader = nullptr;
    HANDLE hAudioReady = nullptr;
    HANDLE hBufferNeeded = nullptr;

    // WASAPI DAC
    IMMDeviceEnumerator* enumerator = nullptr;
    IMMDevice* device = nullptr;
    IAudioClient* audioClient = nullptr;
    IAudioRenderClient* renderClient = nullptr;
    HANDLE hAudioEvent = nullptr;
    HANDLE mmcssHandle = nullptr;

    std::string selectedDeviceId;
    std::string activeDeviceId;
    std::string dacDeviceName = "Default Output Device";
    std::string oversamplingMode = "Max (Integer Scaling)";

    uint32_t configuredDacRate = 44100;
    REFERENCE_TIME cachedBufferDuration = 0; // Exact aligned duration cached after InitWasapiDac
    std::vector<REFERENCE_TIME> cachedDurationCandidates;
    TargetFormatType targetFormat = FormatFloat32;
    WAVEFORMATEXTENSIBLE waveFormat{};
    UINT32 outputBufferFrames = 0;
    double configuredBufferMs = 20.0;
    int configuredSettlingMs = 0;
    std::atomic<uint32_t> settlingFramesRemaining{0};
    double configuredHeadroomDb = 0.0;
    float headroomMultiplier = 1.0f;
    std::string soxrQuality = "Very High";
    int preOversamplingCount = 0;
    int preHeadroomCount = -1;

    uint32_t currentInputRate = 44100;
    uint32_t currentInputChannels = 2;

    // SoXR Resampler
    soxr_t resampler = nullptr;
    uint32_t resamplerInRate = 0;
    uint32_t resamplerOutRate = 0;
    std::vector<float> resampleInputStaging;
    std::vector<float> resampleOutputStaging;
    std::vector<float> tempResampleOut;
    std::vector<float> dspProcessBuffer;
    std::vector<uint8_t> dacOutputStaging;
    std::vector<float> recentOutputFloats;
    std::vector<float> pausedUnplayedStaging;

    std::unique_ptr<VstChain> vstChain;

    // Telemetry
    std::atomic<float> dspLoadPercent{0.0f};
    std::atomic<uint32_t> underrunCount{0};
    std::atomic<float> masterPeakDb{-100.0f};
    std::atomic<float> masterRmsDb{-100.0f};
    std::atomic<float> masterIspDb{-100.0f};
    std::atomic<float> masterPeakHoldDb{-100.0f};
    std::chrono::steady_clock::time_point masterPeakHoldTime{std::chrono::steady_clock::now()};
    std::chrono::steady_clock::time_point lastMasterTelemetryTime{std::chrono::steady_clock::now()};

    std::recursive_mutex dacMutex;
};
