#include "SnaVstTrackOut.h"
#include <musikcore/sdk/constants.h>
#include <chrono>
#include <thread>
#include <cmath>
#include <fstream>
#include <filesystem>

static void LogShm(const std::string& msg) {
    char* appdata = nullptr;
    size_t len = 0;
    if (_dupenv_s(&appdata, &len, "APPDATA") == 0 && appdata != nullptr) {
        std::filesystem::path p = std::filesystem::path(appdata) / "sna-vst-rack" / "snavstrackout_debug.log";
        std::ofstream ofs(p, std::ios::app);
        if (ofs.is_open()) {
            auto now = std::chrono::system_clock::now();
            auto time_t_val = std::chrono::system_clock::to_time_t(now);
            struct tm tm_buf;
            localtime_s(&tm_buf, &time_t_val);
            char timeStr[32];
            strftime(timeStr, sizeof(timeStr), "%H:%M:%S", &tm_buf);
            ofs << "[" << timeStr << "] " << msg << "\n";
        }
        free(appdata);
    }
}

using Lock = std::unique_lock<std::recursive_mutex>;

class SnaShmDevice : public IDevice {
public:
    SnaShmDevice(const std::string& id, const std::string& name) : id(id), name(name) {}
    void Release() override { delete this; }
    const char* Name() const override { return name.c_str(); }
    const char* Id() const override { return id.c_str(); }
private:
    std::string id;
    std::string name;
};

class SnaShmDeviceList : public IDeviceList {
public:
    SnaShmDeviceList() {
        devices.push_back(new SnaShmDevice("sna_vst_rack_shm", "SNA VST Rack (Shared Memory Pipe)"));
    }
    ~SnaShmDeviceList() {
        for (auto d : devices) {
            d->Release();
        }
    }
    void Release() override { delete this; }
    size_t Count() const override { return devices.size(); }
    const IDevice* At(size_t index) const override {
        if (index < devices.size()) return devices[index];
        return nullptr;
    }
private:
    std::vector<IDevice*> devices;
};

SnaVstTrackOut::SnaVstTrackOut() {
    // Lazy connect: do not connect to shared memory on construction.
    // Query instances (used by settings layouts, plugin enumeration, etc.) will never touch shared memory.
}

SnaVstTrackOut::~SnaVstTrackOut() {
    if (this->isPlaying || this->isPaused) {
        Stop();
    }
    DisconnectShm();
}

void SnaVstTrackOut::Release() {
    delete this;
}

bool SnaVstTrackOut::EnsureShmConnected() {
    if (this->header && this->hMapFile) {
        return true;
    }

    this->hMapFile = OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, sna::ipc::SHM_MAP_NAME);
    bool newlyCreated = false;
    if (!this->hMapFile) {
        this->hMapFile = CreateFileMappingW(
            INVALID_HANDLE_VALUE,
            nullptr,
            PAGE_READWRITE,
            0,
            static_cast<DWORD>(sna::ipc::SHM_TOTAL_SIZE),
            sna::ipc::SHM_MAP_NAME
        );
        newlyCreated = true;
    }

    if (!this->hMapFile) {
        return false;
    }

    void* view = MapViewOfFile(this->hMapFile, FILE_MAP_ALL_ACCESS, 0, 0, sna::ipc::SHM_TOTAL_SIZE);
    if (!view) {
        CloseHandle(this->hMapFile);
        this->hMapFile = nullptr;
        return false;
    }

    this->header = reinterpret_cast<sna::ipc::SnaAudioHeader*>(view);

    if (newlyCreated || this->header->magic != sna::ipc::SHM_MAGIC) {
        std::memset(view, 0, sna::ipc::SHM_TOTAL_SIZE);
        this->header->magic = sna::ipc::SHM_MAGIC;
        this->header->version = sna::ipc::SHM_VERSION;
        this->header->ringBufferFrames = sna::ipc::SHM_RING_BUFFER_FRAMES;
        this->header->ringChannels = sna::ipc::SHM_CHANNELS;
        this->header->inputSampleRate = 44100;
        this->header->inputChannels = 2;
        this->header->writeCursor.store(0, std::memory_order_relaxed);
        this->header->readCursor.store(0, std::memory_order_relaxed);
        this->header->flushGeneration.store(0, std::memory_order_relaxed);
    }

    this->header->clientPid.store(GetCurrentProcessId(), std::memory_order_release);
    this->header->clientHeartbeatMs.store(GetTickCount64(), std::memory_order_release);
    this->header->clientConnected.store(1, std::memory_order_release);
    this->header->clientVolume.store(static_cast<float>(this->volume), std::memory_order_release);

    if (!this->hAudioReady) {
        this->hAudioReady = CreateEventW(nullptr, FALSE, FALSE, sna::ipc::SHM_EVENT_AUDIO_READY);
    }
    if (!this->hBufferNeeded) {
        this->hBufferNeeded = CreateEventW(nullptr, FALSE, FALSE, sna::ipc::SHM_EVENT_BUFFER_NEEDED);
    }

    return true;
}

void SnaVstTrackOut::DisconnectShm() {
    Lock lock(this->mutex);
    if (this->header) {
        UnmapViewOfFile(this->header);
        this->header = nullptr;
    }
    if (this->hMapFile) {
        CloseHandle(this->hMapFile);
        this->hMapFile = nullptr;
    }
    if (this->hAudioReady) {
        CloseHandle(this->hAudioReady);
        this->hAudioReady = nullptr;
    }
    if (this->hBufferNeeded) {
        CloseHandle(this->hBufferNeeded);
        this->hBufferNeeded = nullptr;
    }
}

void SnaVstTrackOut::Pause() {
    if (!this->isPlaying && !this->isPaused) {
        return;
    }
    this->isPaused = true;
    Lock lock(this->mutex);
    if (this->header) {
        this->header->clientHeartbeatMs.store(GetTickCount64(), std::memory_order_release);
        this->header->clientConnected.store(1, std::memory_order_release);
        if (this->header->transportState.load(std::memory_order_acquire) != sna::ipc::to_underlying(sna::ipc::TransportState::PausedReleaseLock)) {
            this->header->transportState.store(sna::ipc::to_underlying(sna::ipc::TransportState::Paused), std::memory_order_release);
        }
    }
    if (this->hAudioReady) {
        SetEvent(this->hAudioReady);
    }
}

void SnaVstTrackOut::Resume() {
    this->isPaused = false;
    this->isPlaying = true;
    Lock lock(this->mutex);
    if (this->header) {
        this->header->clientHeartbeatMs.store(GetTickCount64(), std::memory_order_release);
        this->header->clientConnected.store(1, std::memory_order_release);
        this->header->transportState.store(sna::ipc::to_underlying(sna::ipc::TransportState::Playing), std::memory_order_release);
    }
    if (this->hAudioReady) {
        SetEvent(this->hAudioReady);
    }
}

void SnaVstTrackOut::SetVolume(double volume) {
    this->volume = (std::max)(0.0, (std::min)(1.0, volume));
    if (this->header) {
        this->header->clientVolume.store(static_cast<float>(this->volume), std::memory_order_release);
    }
}

double SnaVstTrackOut::GetVolume() {
    return this->volume;
}

void SnaVstTrackOut::Stop() {
    if (!this->isPlaying && !this->isPaused) {
        return;
    }
    this->isPlaying = false;
    this->isPaused = false;
    Lock lock(this->mutex);
    if (this->header) {
        this->header->transportState.store(sna::ipc::to_underlying(sna::ipc::TransportState::Stopped), std::memory_order_release);
        this->header->flushGeneration.fetch_add(1, std::memory_order_release);
        // Flush the ring synchronously so stale audio from the current track never
        // plays into the next one. The rack also clears its resampler staging when
        // it sees TransportStopped, but there is a race window where Play() for the
        // new track sets TransportPlaying before the rack's audio thread iterates —
        // so we must flush here unconditionally.
        sna::ipc::ShmFlush(this->header);
    }
    if (this->hAudioReady) {
        SetEvent(this->hAudioReady);
    }
}

OutputState SnaVstTrackOut::Play(IBuffer *buffer, IBufferProvider *provider) {
    Lock lock(this->mutex);

    if (this->isPaused) {
        return OutputState::InvalidState;
    }

    if (!EnsureShmConnected()) {
        return OutputState::FormatError;
    }

    // If the rack is running but its DAC is not yet ready (re-initialising after
    // an unpause), wait briefly for it to become ready rather than returning InvalidState.
    // Returning a negative error code (InvalidState) causes Player.cpp to fall back
    // to a 1000ms sleep, resulting in severe and inconsistent unpause latency.
    if (this->header->rackRunning.load(std::memory_order_acquire) &&
        !this->header->dacReady.load(std::memory_order_acquire)) {
        auto waitStart = std::chrono::steady_clock::now();
        while (!this->isPaused &&
               this->header->rackRunning.load(std::memory_order_acquire) &&
               !this->header->dacReady.load(std::memory_order_acquire)) {
            if (this->hBufferNeeded) {
                WaitForSingleObject(this->hBufferNeeded, 5);
            } else {
                Sleep(2);
            }
            auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - waitStart).count();
            if (elapsed > 100) {
                break;
            }
        }

        if (this->isPaused) {
            return OutputState::InvalidState;
        }

        if (!this->header->dacReady.load(std::memory_order_acquire)) {
            // Still not ready after waiting: return positive retry duration (5ms)
            // so Player.cpp retries promptly without the 1000ms default fallback.
            return static_cast<OutputState>(5);
        }
    }

    size_t samples = buffer->Samples();
    size_t channels = buffer->Channels();
    if (samples == 0 || channels == 0) {
        provider->OnBufferProcessed(buffer);
        return OutputState::BufferWritten;
    }

    size_t frames = samples / channels;
    const float* src = buffer->BufferPointer();

    static int playCallCount = 0;
    if (++playCallCount <= 5 || playCallCount % 1000 == 0) {
        LogShm("Play() #" + std::to_string(playCallCount) + ": " + std::to_string(frames) + " frames, rate=" + 
               std::to_string(buffer->SampleRate()) + ", ch=" + std::to_string(channels) + 
               ", rackRunning=" + std::to_string(this->header ? this->header->rackRunning.load() : 0));
    }

    // If rack application is not currently active, simulate real-time playback pacing so player doesn't stall
    if (!this->header->rackRunning.load(std::memory_order_acquire)) {
        this->isPlaying = true;
        uint32_t sRate = buffer->SampleRate() ? buffer->SampleRate() : 44100;
        int sleepMs = static_cast<int>((frames * 1000) / sRate);
        if (sleepMs > 0) {
            Sleep(static_cast<DWORD>(sleepMs));
        }
        provider->OnBufferProcessed(buffer);
        return OutputState::BufferWritten;
    }

    // Prepare stereo interleaved buffer
    const float* stereoSrc = src;
    if (channels == 1) {
        if (this->stagingStereo.size() < frames * 2) {
            this->stagingStereo.resize(frames * 2);
        }
        for (size_t i = 0; i < frames; ++i) {
            this->stagingStereo[i * 2] = src[i];
            this->stagingStereo[i * 2 + 1] = src[i];
        }
        stereoSrc = this->stagingStereo.data();
    } else if (channels > 2) {
        // Fold/truncate to stereo
        if (this->stagingStereo.size() < frames * 2) {
            this->stagingStereo.resize(frames * 2);
        }
        for (size_t i = 0; i < frames; ++i) {
            this->stagingStereo[i * 2] = src[i * channels];
            this->stagingStereo[i * 2 + 1] = src[i * channels + 1];
        }
        stereoSrc = this->stagingStereo.data();
    }

    // Apply volume if not 1.0 (only when rack is NOT running).
    // When rack IS running, volume is passed via header->clientVolume so it takes
    // effect immediately at the WASAPI DAC boundary (<20ms) instead of waiting
    // for all pre-buffered audio to drain.
    if (!this->header->rackRunning.load(std::memory_order_acquire)) {
        if (std::abs(this->volume - 1.0) > 0.001) {
            if (stereoSrc != this->stagingStereo.data()) {
                if (this->stagingStereo.size() < frames * 2) {
                    this->stagingStereo.resize(frames * 2);
                }
                std::memcpy(this->stagingStereo.data(), stereoSrc, frames * 2 * sizeof(float));
                stereoSrc = this->stagingStereo.data();
            }
            float vol = static_cast<float>(this->volume);
            float* modifiable = this->stagingStereo.data();
            for (size_t i = 0; i < frames * 2; ++i) {
                modifiable[i] *= vol;
            }
        }
    }

    // Update transport & input format
    this->header->inputSampleRate = buffer->SampleRate();
    this->header->inputChannels = static_cast<uint32_t>(channels);
    this->header->clientPid.store(GetCurrentProcessId(), std::memory_order_release);
    this->header->clientHeartbeatMs.store(GetTickCount64(), std::memory_order_release);
    this->header->clientConnected.store(1, std::memory_order_release);
    this->header->clientVolume.store(static_cast<float>(this->volume), std::memory_order_release);
    if (!this->isPaused) {
        this->header->transportState.store(sna::ipc::to_underlying(sna::ipc::TransportState::Playing), std::memory_order_release);
    }
    this->isPlaying = true;

    // Watermark throttling: limit queued audio in shared memory to ~500ms
    // so our internal buffer remains nimble and responsive while providing
    // a rock-solid cushion against thread-scheduling jitter.
    uint32_t sRate = buffer->SampleRate() ? buffer->SampleRate() : 44100;
    uint64_t maxQueuedFrames = static_cast<uint64_t>(sRate * 500 / 1000); // 500ms watermark
    if (maxQueuedFrames < frames * 2) maxQueuedFrames = frames * 2;

    uint64_t available = sna::ipc::ShmFramesAvailableToWrite(this->header);
    uint64_t currentlyQueued = sna::ipc::ShmFramesAvailableToRead(this->header);

    auto startWait = std::chrono::steady_clock::now();
    while ((available < frames || currentlyQueued + frames > maxQueuedFrames) && 
           this->isPlaying && !this->isPaused) {
        if (!this->header->rackRunning.load(std::memory_order_acquire)) {
            break;
        }
        if (this->hBufferNeeded) {
            WaitForSingleObject(this->hBufferNeeded, 10);
        } else {
            Sleep(2);
        }
        available = sna::ipc::ShmFramesAvailableToWrite(this->header);
        currentlyQueued = sna::ipc::ShmFramesAvailableToRead(this->header);
        auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - startWait).count();
        if (elapsed > 50) {
            break;
        }
    }

    if (this->isPaused) {
        return OutputState::InvalidState;
    }

    if (available < frames || currentlyQueued + frames > maxQueuedFrames) {
        // Return 5ms retry duration so Player.cpp retries promptly without large sleeps
        return static_cast<OutputState>(5);
    }

    size_t written = sna::ipc::ShmWrite(this->header, stereoSrc, frames);
    if (written > 0 && this->hAudioReady) {
        SetEvent(this->hAudioReady);
    }

    lock.unlock();

    provider->OnBufferProcessed(buffer);
    return OutputState::BufferWritten;
}

double SnaVstTrackOut::Latency() {
    // Lock-free read: all fields are atomics or PODs in shared memory.
    // Do NOT lock this->mutex here to prevent deadlocks with Player::queueMutex on UI thread.
    if (!this->header) return 0.0;

    // Return the hardware DAC latency. We intentionally do NOT add the shared memory
    // queue depth here because Player.cpp multiplies Latency() by 250ms to determine
    // thread sleep durations, which previously caused severe 50ms feeder stalls and underruns.
    double dacLatency = 0.0;
    if (this->header->dacSampleRate > 0 && this->header->dacLatencyFrames > 0) {
        dacLatency = static_cast<double>(this->header->dacLatencyFrames) / static_cast<double>(this->header->dacSampleRate);
    }

    return dacLatency;
}

void SnaVstTrackOut::Drain() {
    // NOTE: Do NOT hold the mutex here while sleeping — Play() needs the same
    // mutex to write audio into the ring, so holding it would prevent the ring
    // from ever draining and cause a guaranteed 2-second hang on every track change.
    if (!this->header || !this->isPlaying) return;

    auto start = std::chrono::steady_clock::now();
    while (this->isPlaying && !this->isPaused) {
        uint64_t remaining;
        {
            Lock lock(this->mutex);
            if (!this->header) break;
            remaining = sna::ipc::ShmFramesAvailableToRead(this->header);
        }
        if (remaining == 0) break;

        auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - start).count();
        if (elapsed > 2000) break; // 2s drain timeout

        Sleep(20);
    }
}

IDeviceList* SnaVstTrackOut::GetDeviceList() {
    return new SnaShmDeviceList();
}

bool SnaVstTrackOut::SetDefaultDevice(const char* /*deviceId*/) {
    return true;
}

IDevice* SnaVstTrackOut::GetDefaultDevice() {
    return new SnaShmDevice("sna_vst_rack_shm", "SNA VST Rack (Shared Memory Pipe)");
}

int SnaVstTrackOut::GetDefaultSampleRate() {
    return -1;
}
