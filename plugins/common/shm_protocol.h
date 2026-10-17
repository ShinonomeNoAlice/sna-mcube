#pragma once

#include <cstdint>
#include <atomic>
#include <cstring>
#include <algorithm>
#include <bit>
#include <concepts>
#include <type_traits>
#include <utility>
#include <windows.h>

namespace sna {
namespace ipc {

#if defined(__cpp_lib_to_underlying) && __cpp_lib_to_underlying >= 202102L
using std::to_underlying;
#else
template <typename Enum>
constexpr auto to_underlying(Enum e) noexcept {
    return static_cast<std::underlying_type_t<Enum>>(e);
}
#endif

static constexpr uint32_t SHM_MAGIC = 0x534E4156; // "SNAV"
static constexpr uint32_t SHM_VERSION = 1;
static constexpr const wchar_t* SHM_MAP_NAME = L"Local\\SnaVstRack_AudioPipe";
static constexpr const wchar_t* SHM_EVENT_AUDIO_READY = L"Local\\SnaVstRack_AudioReady";
static constexpr const wchar_t* SHM_EVENT_BUFFER_NEEDED = L"Local\\SnaVstRack_BufferNeeded";

static constexpr uint32_t SHM_RING_BUFFER_FRAMES = 262144; // 2^18 frames (~170ms at 1536kHz, ~5.9s at 44.1kHz)
static_assert(std::has_single_bit(SHM_RING_BUFFER_FRAMES), "SHM_RING_BUFFER_FRAMES must be a power of 2");
static constexpr uint32_t SHM_CHANNELS = 2; // Stereo interleaved float32

enum class TransportState : uint32_t {
    Stopped = 0,
    Playing = 1,
    Paused = 2,
    PausedReleaseLock = 3
};

inline constexpr TransportState TransportStopped = TransportState::Stopped;
inline constexpr TransportState TransportPlaying = TransportState::Playing;
inline constexpr TransportState TransportPaused = TransportState::Paused;
inline constexpr TransportState TransportPausedReleaseLock = TransportState::PausedReleaseLock;

template <typename T>
concept ShmHeaderMember = std::is_standard_layout_v<T> && (sizeof(T) <= 8);

#pragma pack(push, 8)
struct SnaAudioHeader {
    uint32_t magic;                        // SHM_MAGIC
    uint32_t version;                      // SHM_VERSION
    std::atomic<uint32_t> transportState;  // TransportState (stored via to_underlying)
    std::atomic<uint32_t> clientConnected; // 1 when snavstrackout is connected
    std::atomic<uint32_t> rackRunning;     // 1 when sna-vst-rack is running

    uint32_t inputSampleRate;              // Source rate from musikcube, e.g. 44100
    uint32_t inputChannels;                // Source channels, e.g. 2

    uint32_t dacSampleRate;                // Hardware DAC rate, e.g. 176400 / 1536000
    uint32_t dacChannels;                  // Hardware DAC channels, e.g. 2
    uint32_t dacLatencyFrames;             // Hardware buffer size

    uint32_t ringBufferFrames;             // SHM_RING_BUFFER_FRAMES
    uint32_t ringChannels;                 // SHM_CHANNELS

    std::atomic<uint64_t> writeCursor;     // Monotonic written frame count
    std::atomic<uint64_t> readCursor;      // Monotonic read frame count

    std::atomic<uint32_t> underrunCount;   // Cumulative underrun count
    std::atomic<float> dspLoadPercent;     // Rack DSP load percentage

    std::atomic<uint32_t> clientPid;         // PID of musikcube process
    std::atomic<uint64_t> clientHeartbeatMs; // Timestamp of last client activity
    std::atomic<uint32_t> dacReady;          // 1 when WASAPI DAC is initialised and streaming; 0 during pause re-init
    std::atomic<uint32_t> flushGeneration;   // Incremented on Stop/Seek to signal buffer flush to rack
    std::atomic<float> clientVolume;         // Volume multiplier (0.0 to 1.0) from musikcube
};
#pragma pack(pop)

static_assert(std::is_standard_layout_v<SnaAudioHeader>, "SnaAudioHeader must be standard layout");
static_assert(sizeof(SnaAudioHeader) % 8 == 0, "SnaAudioHeader must be 8-byte aligned");

static constexpr size_t SHM_TOTAL_SIZE = sizeof(SnaAudioHeader) + 
    (static_cast<size_t>(SHM_RING_BUFFER_FRAMES) * SHM_CHANNELS * sizeof(float));

inline float* GetShmAudioData(SnaAudioHeader* header) {
    return reinterpret_cast<float*>(reinterpret_cast<uint8_t*>(header) + sizeof(SnaAudioHeader));
}

inline const float* GetShmAudioData(const SnaAudioHeader* header) {
    return reinterpret_cast<const float*>(reinterpret_cast<const uint8_t*>(header) + sizeof(SnaAudioHeader));
}

inline uint64_t ShmFramesAvailableToWrite(const SnaAudioHeader* header) {
    if (!header) return 0;
    uint64_t w = header->writeCursor.load(std::memory_order_acquire);
    uint64_t r = header->readCursor.load(std::memory_order_acquire);
    if (w < r) return 0;
    uint64_t occupied = w - r;
    return (occupied < header->ringBufferFrames) ? (header->ringBufferFrames - occupied) : 0;
}

inline uint64_t ShmFramesAvailableToRead(const SnaAudioHeader* header) {
    if (!header) return 0;
    uint64_t w = header->writeCursor.load(std::memory_order_acquire);
    uint64_t r = header->readCursor.load(std::memory_order_acquire);
    if (w < r) return 0;
    uint64_t occupied = w - r;
    return (std::min)(occupied, static_cast<uint64_t>(header->ringBufferFrames));
}

inline size_t ShmWrite(SnaAudioHeader* header, const float* srcFrames, size_t frameCount) {
    if (!header || !srcFrames || frameCount == 0) return 0;

    uint64_t available = ShmFramesAvailableToWrite(header);
    size_t toWrite = static_cast<size_t>((std::min)(static_cast<uint64_t>(frameCount), available));
    if (toWrite == 0) return 0;

    float* buffer = GetShmAudioData(header);
    uint32_t ringMask = header->ringBufferFrames - 1;
    uint32_t channels = header->ringChannels;

    uint64_t w = header->writeCursor.load(std::memory_order_relaxed);
    uint32_t startIdx = static_cast<uint32_t>(w & ringMask);

    size_t firstPart = (std::min)(toWrite, static_cast<size_t>(header->ringBufferFrames - startIdx));
    size_t secondPart = toWrite - firstPart;

    std::memcpy(buffer + (startIdx * channels), srcFrames, firstPart * channels * sizeof(float));
    if (secondPart > 0) {
        std::memcpy(buffer, srcFrames + (firstPart * channels), secondPart * channels * sizeof(float));
    }

    header->writeCursor.fetch_add(toWrite, std::memory_order_release);
    return toWrite;
}

inline size_t ShmRead(SnaAudioHeader* header, float* dstFrames, size_t frameCount) {
    if (!header || !dstFrames || frameCount == 0) return 0;

    uint64_t available = ShmFramesAvailableToRead(header);
    size_t toRead = static_cast<size_t>((std::min)(static_cast<uint64_t>(frameCount), available));
    if (toRead == 0) return 0;

    const float* buffer = GetShmAudioData(header);
    uint32_t ringMask = header->ringBufferFrames - 1;
    uint32_t channels = header->ringChannels;

    uint64_t r = header->readCursor.load(std::memory_order_relaxed);
    uint32_t startIdx = static_cast<uint32_t>(r & ringMask);

    size_t firstPart = (std::min)(toRead, static_cast<size_t>(header->ringBufferFrames - startIdx));
    size_t secondPart = toRead - firstPart;

    std::memcpy(dstFrames, buffer + (startIdx * channels), firstPart * channels * sizeof(float));
    if (secondPart > 0) {
        std::memcpy(dstFrames + (firstPart * channels), buffer, secondPart * channels * sizeof(float));
    }

    header->readCursor.fetch_add(toRead, std::memory_order_release);
    return toRead;
}

inline void ShmFlush(SnaAudioHeader* header) {
    if (!header) return;
    uint64_t w = header->writeCursor.load(std::memory_order_acquire);
    header->readCursor.store(w, std::memory_order_release);
}

} // namespace ipc
} // namespace sna
