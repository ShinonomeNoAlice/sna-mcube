#pragma once

#include <musikcore/sdk/IOutput.h>
#include <musikcore/sdk/IDevice.h>
#include <plugins/common/shm_protocol.h>
#include <mutex>
#include <atomic>
#include <vector>
#include <string>

using namespace musik::core::sdk;

class SnaVstTrackOut : public IOutput {
public:
    SnaVstTrackOut();
    ~SnaVstTrackOut();

    /* IPlugin */
    const char* Name() override { return "SNA VST Rack (Shared Memory)"; }
    void Release() override;

    /* IOutput */
    void Pause() override;
    void Resume() override;
    void SetVolume(double volume) override;
    double GetVolume() override;
    void Stop() override;
    OutputState Play(IBuffer *buffer, IBufferProvider *provider) override;
    double Latency() override;
    void Drain() override;
    IDeviceList* GetDeviceList() override;
    bool SetDefaultDevice(const char* deviceId) override;
    IDevice* GetDefaultDevice() override;
    int GetDefaultSampleRate() override;

private:
    bool EnsureShmConnected();
    void DisconnectShm();

    HANDLE hMapFile = nullptr;
    sna::ipc::SnaAudioHeader* header = nullptr;
    HANDLE hAudioReady = nullptr;
    HANDLE hBufferNeeded = nullptr;

    std::recursive_mutex mutex;
    std::atomic<bool> isPlaying{false};
    std::atomic<bool> isPaused{false};
    double volume = 1.0;
    std::vector<float> stagingStereo;
};
