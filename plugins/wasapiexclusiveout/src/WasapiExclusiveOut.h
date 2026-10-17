//////////////////////////////////////////////////////////////////////////////
//
// Copyright (c) 2004-2023 musikcube team
//
// All rights reserved.
//
// Redistribution and use in source and binary forms, with or without
// modification, are permitted provided that the following conditions are met:
//
//    * Redistributions of source code must retain the above copyright notice,
//      this list of conditions and the following disclaimer.
//
//    * Redistributions in binary form must reproduce the above copyright
//      notice, this list of conditions and the following disclaimer in the
//      documentation and/or other materials provided with the distribution.
//
//    * Neither the name of the author nor the names of other contributors may
//      be used to endorse or promote products derived from this software
//      without specific prior written permission.
//
// THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS"
// AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
// IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
// ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT OWNER OR CONTRIBUTORS BE
// LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR
// CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF
// SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
// INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN
// CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE)
// ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE
// POSSIBILITY OF SUCH DAMAGE.
//
//////////////////////////////////////////////////////////////////////////////

#pragma once

#include <deque>
#include <memory>
#include <mutex>
#include <atomic>
#include <vector>
#include <span>

#include <mmdeviceapi.h>
#include <Audioclient.h>
#include <avrt.h>

#include <musikcore/sdk/IOutput.h>
#include <musikcore/sdk/IDevice.h>

using namespace musik::core::sdk;

class NotificationClient;

class WasapiExclusiveOut : public IOutput {
    public:
        enum TargetFormatType {
            FormatFloat32,
            FormatPCM32,
            FormatPCM24In32,
            FormatPCM24Packed,
            FormatPCM16
        };

        WasapiExclusiveOut();
        ~WasapiExclusiveOut();

        /* IPlugin */
        const char* Name() override { return "WASAPI Exclusive"; };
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

        void OnDeviceChanged() { this->deviceChanged = true; }

        std::span<float> GetResampleSpan() noexcept { return resampleBuffer; }
        std::span<const float> GetResampleSpan() const noexcept { return resampleBuffer; }
        std::span<float> GetStagingSpan() noexcept { return stagingBuffer; }
        std::span<const float> GetStagingSpan() const noexcept { return stagingBuffer; }
        std::span<float> GetStereoSpan() noexcept { return stereoBuffer; }
        std::span<const float> GetStereoSpan() const noexcept { return stereoBuffer; }
        std::span<const uint8_t> GetRecentOutputSpan() const noexcept { return recentOutputBuffer; }

    private:
        enum State {
            StateStopped,
            StatePlaying,
            StatePaused
        };

        bool Configure(IBuffer *buffer);
        bool CheckPreferencesChanged();
        bool InitializeAudioClient();
        HRESULT InitializeAudioClientWithEvent(REFERENCE_TIME duration, DWORD targetRate, WAVEFORMATEX* format);
        HRESULT InitializeAudioClientPolling(REFERENCE_TIME bufferDuration, REFERENCE_TIME periodicity, WAVEFORMATEX* format);
        void Reset();
        IMMDevice* GetPreferredDevice();
        void ConvertAudioData(std::span<const float> chunkSpan, BYTE* data, float vol) const noexcept;

        IMMDeviceEnumerator *enumerator;
        IMMDevice *device;
        IAudioClient *audioClient;
        IAudioClock *audioClock;
        IAudioRenderClient *renderClient;
        NotificationClient *notificationClient;
        UINT32 outputBufferFrames;
        std::atomic<State> state;
        WAVEFORMATEXTENSIBLE waveFormat;
        TargetFormatType targetFormatType;
        double volume;
        double latency;
        int rate;
        int configuredSampleRate;
        int configuredChannels;
        int configuredInputChannels;
        bool pendingReconfig;
        double cachedBufferLength;
        std::string cachedOversampling;
        std::string cachedSoxrPreset;
        double cachedHeadroom;
        int cachedCustomPrecision;
        double cachedCustomPhase;
        double cachedCustomPassband;
        double cachedCustomStopband;
        bool cachedCustomDoublePrec;
        float headroomMultiplier;
        void* resampler;
        std::vector<float> resampleBuffer;
        std::vector<float> resampleFifo;
        std::vector<float> stagingBuffer;
        std::vector<float> stereoBuffer;
        std::vector<uint8_t> recentOutputBuffer;
        std::vector<uint8_t> pausedUnplayedBuffer;
        size_t maxRecentBytes;
        bool deviceChanged;
        HANDLE mmcssHandle;
        HANDLE hAudioEvent;
        std::recursive_mutex stateMutex;
};
