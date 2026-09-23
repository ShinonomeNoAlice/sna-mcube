//////////////////////////////////////////////////////////////////////////////
//
// Copyright (c) 2004-2023 musikcube team
// Copyright (c) 2026 ShinonomeNoAlice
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

#include "WasapiExclusiveOut.h"
#include <soxr.h>
#include <cmath>
#include <musikcore/sdk/constants.h>
#include <musikcore/sdk/IPreferences.h>
#include <musikcore/sdk/ISchema.h>
#include <musikcore/sdk/IDebug.h>
#include "VstHost.h"
#include <AudioSessionTypes.h>
#include <Functiondiscoverykeys_devpkey.h>
#include <iostream>
#include <chrono>
#include <thread>
#include <algorithm>
#include <vector>
#include <cstdint>
#include <timeapi.h>
#include <mmsystem.h>
#include <fstream>
#include <string>

#define PREF_DEVICE_ID "device_id"
#define PREF_ENDPOINT_ROUTING "enable_audio_endpoint_routing"
#define PREF_BUFFER_LENGTH_SECONDS "buffer_length_seconds"
#define PREF_DAC_SETTLING_MS "dac_settling_ms"
#define PREF_RELEASE_ON_PAUSE "release_device_on_pause"
#define PREF_ENABLE_TRACE_LOGGING "enable_trace_logging"
#define PREF_HEADROOM_DB "headroom_db"
#define PREF_SOXR_OVERSAMPLING "soxr_oversampling"
#define PREF_SOXR_PRESET "soxr_preset"
#define PREF_SOXR_CUSTOM_PRECISION "soxr_custom_precision_bits"
#define PREF_SOXR_CUSTOM_PHASE "soxr_custom_phase_response_pct"
#define PREF_SOXR_CUSTOM_PASSBAND_END "soxr_custom_passband_end"
#define PREF_SOXR_CUSTOM_STOPBAND_BEGIN "soxr_custom_stopband_begin"
#define PREF_SOXR_CUSTOM_DOUBLE_PRECISION "soxr_custom_double_precision"
#define PREF_VST_ENABLED "vst_enabled"
#define PREF_VST_BLOCK_SIZE "vst_block_size"
#define PREF_VST_AUTO_FOCUS "vst_auto_focus"


using Lock = std::unique_lock<std::recursive_mutex>;
musik::core::sdk::IPreferences* prefs = nullptr;
musik::core::sdk::IDebug* debug = nullptr;

extern "C" __declspec(dllexport) void SetDebug(musik::core::sdk::IDebug* debug) {
    ::debug = debug;
}

static bool traceLoggingEnabled() {
    return ::prefs && prefs->GetBool(PREF_ENABLE_TRACE_LOGGING, false);
}

static std::string GetLogPath() {
    char* appdata = nullptr;
    size_t len = 0;
    if (_dupenv_s(&appdata, &len, "APPDATA") == 0 && appdata != nullptr) {
        std::string logPath = std::string(appdata) + "\\musikcube\\wasapiexclusive_debug.txt";
        free(appdata);
        return logPath;
    }
    return "";
}

void LogInfo(const std::string& message) {
    if (::debug) {
        ::debug->Info("WasapiExclusiveOut", message.c_str());
    }
    if (traceLoggingEnabled()) {
        std::string path = GetLogPath();
        if (path.size() > 0) {
            std::ofstream log(path, std::ios::app);
            if (log) {
                log << "[INFO] " << message << std::endl;
            }
        }
    }
}

void LogWarning(const std::string& message) {
    if (::debug) {
        ::debug->Warning("WasapiExclusiveOut", message.c_str());
    }
    if (traceLoggingEnabled()) {
        std::string path = GetLogPath();
        if (path.size() > 0) {
            std::ofstream log(path, std::ios::app);
            if (log) {
                log << "[WARNING] " << message << std::endl;
            }
        }
    }
}

void LogError(const std::string& message) {
    if (::debug) {
        ::debug->Error("WasapiExclusiveOut", message.c_str());
    }
    std::string path = GetLogPath();
    if (path.size() > 0) {
        std::ofstream log(path, std::ios::app);
        if (log) {
            log << "[ERROR] " << message << std::endl;
        }
    }
}

void LogDebug(const std::string& message) {
    if (traceLoggingEnabled()) {
        std::string path = GetLogPath();
        if (path.size() > 0) {
            std::ofstream log(path, std::ios::app);
            if (log) {
                log << "[DEBUG] " << message << std::endl;
            }
        }
    }
}

static inline std::string HresultToString(HRESULT hr) {
    switch (hr) {
        case S_OK: return "0x00000000 (S_OK)";
        case S_FALSE: return "0x00000001 (S_FALSE)";
        case AUDCLNT_E_NOT_INITIALIZED: return "0x88890001 (AUDCLNT_E_NOT_INITIALIZED)";
        case AUDCLNT_E_ALREADY_INITIALIZED: return "0x88890002 (AUDCLNT_E_ALREADY_INITIALIZED)";
        case AUDCLNT_E_WRONG_ENDPOINT_TYPE: return "0x88890003 (AUDCLNT_E_WRONG_ENDPOINT_TYPE)";
        case AUDCLNT_E_DEVICE_INVALIDATED: return "0x88890004 (AUDCLNT_E_DEVICE_INVALIDATED)";
        case AUDCLNT_E_NOT_STOPPED: return "0x88890005 (AUDCLNT_E_NOT_STOPPED)";
        case AUDCLNT_E_BUFFER_TOO_LARGE: return "0x88890006 (AUDCLNT_E_BUFFER_TOO_LARGE)";
        case AUDCLNT_E_OUT_OF_ORDER: return "0x88890007 (AUDCLNT_E_OUT_OF_ORDER)";
        case AUDCLNT_E_UNSUPPORTED_FORMAT: return "0x88890008 (AUDCLNT_E_UNSUPPORTED_FORMAT)";
        case AUDCLNT_E_INVALID_SIZE: return "0x88890009 (AUDCLNT_E_INVALID_SIZE)";
        case AUDCLNT_E_DEVICE_IN_USE: return "0x8889000A (AUDCLNT_E_DEVICE_IN_USE)";
        case AUDCLNT_E_BUFFER_OPERATION_PENDING: return "0x8889000B (AUDCLNT_E_BUFFER_OPERATION_PENDING)";
        case AUDCLNT_E_THREAD_NOT_REGISTERED: return "0x8889000C (AUDCLNT_E_THREAD_NOT_REGISTERED)";
        case AUDCLNT_E_EXCLUSIVE_MODE_NOT_ALLOWED: return "0x8889000E (AUDCLNT_E_EXCLUSIVE_MODE_NOT_ALLOWED)";
        case AUDCLNT_E_ENDPOINT_CREATE_FAILED: return "0x8889000F (AUDCLNT_E_ENDPOINT_CREATE_FAILED)";
        case AUDCLNT_E_SERVICE_NOT_RUNNING: return "0x88890010 (AUDCLNT_E_SERVICE_NOT_RUNNING)";
        case AUDCLNT_E_EVENTHANDLE_NOT_SET: return "0x88890011 (AUDCLNT_E_EVENTHANDLE_NOT_SET)";
        case AUDCLNT_E_EXCLUSIVE_MODE_ONLY: return "0x88890012 (AUDCLNT_E_EXCLUSIVE_MODE_ONLY)";
        case AUDCLNT_E_BUFDURATION_PERIOD_NOT_EQUAL: return "0x88890013 (AUDCLNT_E_BUFDURATION_PERIOD_NOT_EQUAL)";
        case AUDCLNT_E_EVENTHANDLE_NOT_EXPECTED: return "0x88890014 (AUDCLNT_E_EVENTHANDLE_NOT_EXPECTED)";
        case AUDCLNT_E_BUFFER_ERROR: return "0x88890018 (AUDCLNT_E_BUFFER_ERROR)";
        case AUDCLNT_E_BUFFER_SIZE_NOT_ALIGNED: return "0x88890019 (AUDCLNT_E_BUFFER_SIZE_NOT_ALIGNED)";
        case E_INVALIDARG: return "0x80070057 (E_INVALIDARG)";
        case E_POINTER: return "0x80004003 (E_POINTER)";
        case E_OUTOFMEMORY: return "0x8007000E (E_OUTOFMEMORY)";
        case E_FAIL: return "0x80004005 (E_FAIL)";
        default: {
            char buf[32];
            sprintf_s(buf, "0x%08X", hr);
            return std::string(buf);
        }
    }
}

static inline std::string GuidToString(GUID guid) {
    char buf[64];
    sprintf_s(buf, "%08X-%04X-%04X-%02X%02X-%02X%02X%02X%02X%02X%02X",
        guid.Data1, guid.Data2, guid.Data3,
        guid.Data4[0], guid.Data4[1], guid.Data4[2], guid.Data4[3],
        guid.Data4[4], guid.Data4[5], guid.Data4[6], guid.Data4[7]);
    return std::string(buf);
}

static inline std::string SubFormatToString(GUID guid) {
    if (guid == KSDATAFORMAT_SUBTYPE_PCM) return "PCM";
    if (guid == KSDATAFORMAT_SUBTYPE_IEEE_FLOAT) return "IEEE Float";
    return GuidToString(guid);
}

static inline std::string FormatHns(REFERENCE_TIME hns) {
    char buf[64];
    sprintf_s(buf, "%lld hns (%.1f ms)", (long long)hns, hns / 10000.0);
    return std::string(buf);
}

static inline std::string FormatTypeName(WasapiExclusiveOut::TargetFormatType type) {
    switch (type) {
        case WasapiExclusiveOut::FormatFloat32: return "IEEE Float 32";
        case WasapiExclusiveOut::FormatPCM32: return "PCM 32";
        case WasapiExclusiveOut::FormatPCM24In32: return "PCM 24-in-32";
        case WasapiExclusiveOut::FormatPCM24Packed: return "PCM 24 Packed";
        case WasapiExclusiveOut::FormatPCM16: return "PCM 16";
        default: return "Unknown";
    }
}

static inline std::string utf16to8(const wchar_t* utf16) {
    if (!utf16) return "";
    int size = WideCharToMultiByte(CP_UTF8, 0, utf16, -1, 0, 0, 0, 0);
    if (size <= 0) return "";
    
    std::string utf8str(size, 0);
    WideCharToMultiByte(CP_UTF8, 0, utf16, -1, &utf8str[0], size, 0, 0);
    utf8str.resize(size - 1); // remove the null terminator that std::string handles
    
    return utf8str;
}

static std::string getDeviceId() {
    return getPreferenceString<std::string>(prefs, PREF_DEVICE_ID, "");
}

static std::string getVstConfigPath() {
    std::string path = "";
    char* appdata = nullptr;
    size_t len = 0;
    if (_dupenv_s(&appdata, &len, "APPDATA") == 0 && appdata != nullptr) {
        path = std::string(appdata) + "\\musikcube\\wasapiexclusive_vst.toml";
        free(appdata);
    }
    return path;
}

class WasapiExclusiveDevice : public musik::core::sdk::IDevice {
    public:
        WasapiExclusiveDevice(const std::string& id, const std::string& name) {
            this->id = id;
            this->name = name;
        }

        virtual void Release() override { delete this; }
        virtual const char* Name() const override { return name.c_str(); }
        virtual const char* Id() const override { return id.c_str(); }

    private:
        std::string name, id;
};

class WasapiExclusiveDeviceList : public musik::core::sdk::IDeviceList {
    public:
        virtual void Release() override { delete this; }
        virtual size_t Count() const override { return devices.size(); }
        virtual const IDevice* At(size_t index) const override { return &devices.at(index); }

        void Add(const std::string& id, const std::string& name) {
            devices.push_back(WasapiExclusiveDevice(id, name));
        }

    private:
        std::vector<WasapiExclusiveDevice> devices;
};

extern "C" __declspec(dllexport) void SetPreferences(musik::core::sdk::IPreferences* prefs) {
    ::prefs = prefs;
}

extern "C" __declspec(dllexport) musik::core::sdk::ISchema* GetSchema() {
    auto schema = new TSchema<>();
    // 1. Trace logging on top
    schema->AddBool(PREF_ENABLE_TRACE_LOGGING, false);

    // 2. Separator
    schema->AddEnum("---", { "---" }, "---");

    // 3. Standard WASAPI settings
    schema->AddBool(PREF_ENDPOINT_ROUTING, false);
    schema->AddDouble(PREF_BUFFER_LENGTH_SECONDS, 1.0, 2, 0.05, 5.0);
    schema->AddDouble(PREF_HEADROOM_DB, 0.0, 1, -12.0, 0.0);
    schema->AddInt(PREF_DAC_SETTLING_MS, 0, 0, 5000);
    schema->AddBool(PREF_RELEASE_ON_PAUSE, false);

    // 4. Separator
    schema->AddEnum("---", { "---" }, "---");

    // 5. Soxr general settings
    schema->AddEnum(PREF_SOXR_OVERSAMPLING, { "No Scaling", "2x", "4x", "8x", "16x", "Max (Integer Scaling)", "Max (Highest Supported)" }, "No Scaling");
    schema->AddEnum(PREF_SOXR_PRESET, { "Quick", "Low", "Medium", "High (Default)", "Very High", "Custom" }, "High (Default)");

    // 6. Custom Separator
    schema->AddEnum("--- Custom soxr settings (\"Custom\" preset) ---", { "---" }, "---");

    // 7. Soxr custom settings
    schema->AddInt(PREF_SOXR_CUSTOM_PRECISION, 20, 12, 32);
    schema->AddDouble(PREF_SOXR_CUSTOM_PHASE, 50.0, 1, 0.0, 100.0);
    schema->AddDouble(PREF_SOXR_CUSTOM_PASSBAND_END, 0.913, 3, 0.5, 0.99);
    schema->AddDouble(PREF_SOXR_CUSTOM_STOPBAND_BEGIN, 1.0, 3, 1.0, 1.2);
    schema->AddBool(PREF_SOXR_CUSTOM_DOUBLE_PRECISION, false);

    // 8. VST Host Settings
    schema->AddEnum("--- VST3 Host ---", { "---" }, "---");
    schema->AddBool(PREF_VST_ENABLED, true);
    schema->AddEnum(PREF_VST_BLOCK_SIZE, { "512", "1024", "2048", "4096", "Passthrough" }, "1024");
    schema->AddBool(PREF_VST_AUTO_FOCUS, false);

    return schema;
}

static bool audioRoutingEnabled() {
    return ::prefs && prefs->GetBool(PREF_ENDPOINT_ROUTING, false);
}

class NotificationClient : public IMMNotificationClient {
    public:
        NotificationClient(WasapiExclusiveOut* owner)
        : count(1)
        , owner(owner)
        , enumerator(nullptr) {
        }

        ~NotificationClient() {
            if (this->enumerator) {
                this->enumerator->Release();
                this->enumerator = nullptr;
            }
        }

        /* IUnknown methods -- AddRef, Release, and QueryInterface */

        ULONG STDMETHODCALLTYPE AddRef() {
            return InterlockedIncrement(&this->count);
        }

        ULONG STDMETHODCALLTYPE Release() {
            ULONG newCount = InterlockedDecrement(&this->count);
            if (0 == newCount) {
                delete this;
            }
            return newCount;
        }

        HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, VOID **ppvInterface) {
            if (IID_IUnknown == riid) {
                this->AddRef();
                *ppvInterface = (IUnknown*)this;
            }
            else if (__uuidof(IMMNotificationClient) == riid) {
                this->AddRef();
                *ppvInterface = (IMMNotificationClient*)this;
            }
            else {
                *ppvInterface = nullptr;
                return E_NOINTERFACE;
            }
            return S_OK;
        }

        /* Callback methods for device-event notifications. */

        HRESULT STDMETHODCALLTYPE OnDefaultDeviceChanged(
            EDataFlow flow, ERole role,
            LPCWSTR pwstrDeviceId)
        {
            if (audioRoutingEnabled()) {
                if (flow == eRender && role == eMultimedia) {
                    if (this->lastDeviceId != std::wstring(pwstrDeviceId)) {
                        owner->OnDeviceChanged();
                        this->lastDeviceId = std::wstring(pwstrDeviceId);
                    }
                }
            }

            return S_OK;
        }

        HRESULT STDMETHODCALLTYPE OnDeviceAdded(LPCWSTR pwstrDeviceId) {
            return S_OK;
        }

        HRESULT STDMETHODCALLTYPE OnDeviceRemoved(LPCWSTR pwstrDeviceId) {
            return S_OK;
        }

        HRESULT STDMETHODCALLTYPE OnDeviceStateChanged(LPCWSTR pwstrDeviceId, DWORD dwNewState) {
            return S_OK;
        }

        HRESULT STDMETHODCALLTYPE OnPropertyValueChanged(LPCWSTR pwstrDeviceId, const PROPERTYKEY key){
            return S_OK;
        }

    private:
        LONG count;
        IMMDeviceEnumerator *enumerator;
        WasapiExclusiveOut* owner;
        std::wstring lastDeviceId;
};

WasapiExclusiveOut::WasapiExclusiveOut()
: enumerator(nullptr)
, device(nullptr)
, audioClient(nullptr)
, renderClient(nullptr)
, audioClock(nullptr)
, notificationClient(nullptr)
, outputBufferFrames(0)
, state(StateStopped)
, latency(0)
, configuredSampleRate(0)
, configuredChannels(0)
, configuredInputChannels(0)
, pendingReconfig(false)
, cachedBufferLength(0.0)
, cachedOversampling("")
, cachedSoxrPreset("")
, cachedHeadroom(0.0)
, cachedCustomPrecision(0)
, cachedCustomPhase(0.0)
, cachedCustomPassband(0.0)
, cachedCustomStopband(0.0)
, cachedCustomDoublePrec(false)
, cachedVstEnabled(true)
, cachedVstBlockSize("1024")
, resampler(nullptr)
, deviceChanged(false)
, mmcssHandle(nullptr)
, hAudioEvent(nullptr)
, volume(1.0f)
, headroomMultiplier(1.0f)
, maxRecentBytes(0) {
    ZeroMemory(&waveFormat, sizeof(WAVEFORMATEXTENSIBLE));
    timeBeginPeriod(1);
}

WasapiExclusiveOut::~WasapiExclusiveOut() {
    if (this->mmcssHandle) {
        AvRevertMmThreadCharacteristics(this->mmcssHandle);
        this->mmcssHandle = nullptr;
    }
    timeEndPeriod(1);
}

void WasapiExclusiveOut::Release() {
    this->Reset();

    if (this->enumerator) {
        if (this->notificationClient) {
            this->enumerator->UnregisterEndpointNotificationCallback(this->notificationClient);
            this->notificationClient->Release();
            this->notificationClient = nullptr;
        }

        this->enumerator->Release();
        this->enumerator = nullptr;
    }

    delete this;
}

void WasapiExclusiveOut::Pause() {
    this->state = StatePaused;
    if (this->hAudioEvent) {
        SetEvent(this->hAudioEvent);
    }

    Lock lock(this->stateMutex);

    if (this->audioClient) {
        this->audioClient->Stop();
        if (::prefs && prefs->GetBool(PREF_RELEASE_ON_PAUSE, false)) {
            UINT32 unplayedFrames = 0;
            if (this->audioClient->GetCurrentPadding(&unplayedFrames) == S_OK && unplayedFrames > 0) {
                size_t bytesPerFrame = this->waveFormat.Format.nBlockAlign;
                if (bytesPerFrame > 0) {
                    size_t availableFrames = this->recentOutputBuffer.size() / bytesPerFrame;
                    if (unplayedFrames > availableFrames) {
                        unplayedFrames = (UINT32)availableFrames;
                    }
                    size_t unplayedBytes = (size_t)unplayedFrames * bytesPerFrame;
                    if (unplayedBytes > 0) {
                        this->pausedUnplayedBuffer.assign(
                            this->recentOutputBuffer.end() - unplayedBytes,
                            this->recentOutputBuffer.end()
                        );
                        LogInfo("[WASAPI] Preserved " + std::to_string(unplayedFrames) + 
                                " unplayed frames (" + std::to_string(unplayedBytes) + " bytes) on Pause");
                    }
                }
            }

            LogInfo("release_device_on_pause is enabled. Releasing exclusive lock on Pause.");
            this->Reset();
        }
    }
}

void WasapiExclusiveOut::Resume() {
    this->state = StatePlaying;

    Lock lock(this->stateMutex);

    if (this->pendingReconfig || this->CheckPreferencesChanged()) {
        this->pendingReconfig = true;
        LogInfo("[WASAPI] Preference change detected prior to Resume. Resetting audio client for clean renegotiation.");
        this->Reset();
    }
    else if (this->audioClient) {
        this->audioClient->Start();
    }
}

void WasapiExclusiveOut::SetVolume(double volume) {
    Lock lock(this->stateMutex);
    this->volume = volume;
}

double WasapiExclusiveOut::GetVolume() {
    return this->volume;
}

void WasapiExclusiveOut::Stop() {
    this->state = StateStopped;
    if (this->hAudioEvent) {
        SetEvent(this->hAudioEvent);
    }

    Lock lock(this->stateMutex);
    this->Reset();
    this->pausedUnplayedBuffer.clear();
    if (this->vstChain) {
        this->vstChain->Reset();
    }
}

void WasapiExclusiveOut::Drain() {
    {
        Lock lock(this->stateMutex);
        if (this->hAudioEvent && this->renderClient && !this->stagingBuffer.empty() && this->state == StatePlaying) {
            UINT32 currentChannels = this->configuredChannels;
            if (currentChannels > 0 && this->outputBufferFrames > 0) {
                size_t framesInStaging = this->stagingBuffer.size() / currentChannels;
                if (framesInStaging > 0 && framesInStaging < this->outputBufferFrames) {
                    size_t neededSamples = (size_t)(this->outputBufferFrames - framesInStaging) * currentChannels;
                    this->stagingBuffer.insert(this->stagingBuffer.end(), neededSamples, 0.0f);
                    
                    DWORD waitRes = WaitForSingleObject(this->hAudioEvent, 200);
                    if (waitRes == WAIT_OBJECT_0) {
                        BYTE* data = nullptr;
                        if (SUCCEEDED(this->renderClient->GetBuffer(this->outputBufferFrames, &data))) {
                            float* chunkSrc = this->stagingBuffer.data();
                            UINT32 chunkSize = this->outputBufferFrames;
                            UINT32 chunkSamples = chunkSize * currentChannels;
                            bool vstEnabled = ::prefs && prefs->GetBool(PREF_VST_ENABLED, true);
                            if (vstEnabled && this->vstChain) {
                                this->vstChain->Process(chunkSrc, chunkSize, currentChannels, 0);
                            }
                            float vol = (float)this->volume * this->headroomMultiplier;
                            if (this->targetFormatType == FormatFloat32) {
                                float* dst = (float*) data;
                                for (UINT32 i = 0; i < chunkSamples; ++i) dst[i] = chunkSrc[i] * vol;
                            }
                            else if (this->targetFormatType == FormatPCM32) {
                                int32_t* dst = (int32_t*) data;
                                for (UINT32 i = 0; i < chunkSamples; ++i) {
                                    double s = (double)chunkSrc[i] * (double)vol;
                                    if (s > 1.0) s = 1.0; else if (s < -1.0) s = -1.0;
                                    dst[i] = (int32_t)(s * 2147483647.0);
                                }
                            }
                            else if (this->targetFormatType == FormatPCM24In32) {
                                int32_t* dst = (int32_t*) data;
                                for (UINT32 i = 0; i < chunkSamples; ++i) {
                                    double s = (double)chunkSrc[i] * (double)vol;
                                    if (s > 1.0) s = 1.0; else if (s < -1.0) s = -1.0;
                                    dst[i] = ((int32_t)(s * 8388607.0)) << 8;
                                }
                            }
                            else if (this->targetFormatType == FormatPCM24Packed) {
                                uint8_t* dst = (uint8_t*) data;
                                for (UINT32 i = 0; i < chunkSamples; ++i) {
                                    double s = (double)chunkSrc[i] * (double)vol;
                                    if (s > 1.0) s = 1.0; else if (s < -1.0) s = -1.0;
                                    int32_t val = (int32_t)(s * 8388607.0);
                                    dst[3 * i] = val & 0xFF;
                                    dst[3 * i + 1] = (val >> 8) & 0xFF;
                                    dst[3 * i + 2] = (val >> 16) & 0xFF;
                                }
                            }
                            else if (this->targetFormatType == FormatPCM16) {
                                int16_t* dst = (int16_t*) data;
                                for (UINT32 i = 0; i < chunkSamples; ++i) {
                                    double s = (double)chunkSrc[i] * (double)vol;
                                    if (s > 1.0) s = 1.0; else if (s < -1.0) s = -1.0;
                                    dst[i] = (int16_t)(s * 32767.0);
                                }
                            }
                            this->renderClient->ReleaseBuffer(this->outputBufferFrames, 0);
                        }
                    }
                    this->stagingBuffer.clear();
                }
            }
        }
    }

    int sleepMs = (int) (round(this->Latency()) * 1000.0f);

    while (this->state != StateStopped && sleepMs > 0) {
        Sleep(50);
        if (this->state == StatePlaying) {
            sleepMs -= 50;
        }
    }
}

OutputState WasapiExclusiveOut::Play(IBuffer *buffer, IBufferProvider *provider) {
    Lock lock(this->stateMutex);

    if (!this->mmcssHandle) {
        DWORD taskIndex = 0;
        this->mmcssHandle = AvSetMmThreadCharacteristicsW(L"Pro Audio", &taskIndex);
        if (this->mmcssHandle) {
            LogInfo("[MMCSS] Audio playback thread priority elevated to 'Pro Audio'");
        }
    }

    if (this->state == StatePaused) {
        return OutputState::InvalidState;
    }

    if (this->deviceChanged) {
        this->Reset();
        this->deviceChanged = false;
        return OutputState::FormatError;
    }

    if (!this->Configure(buffer)) {
        this->Reset();
        return OutputState::FormatError;
    }

    float* src = buffer->BufferPointer();
    UINT32 samples = (UINT32)buffer->Samples();
    UINT32 framesToWrite = samples / (UINT32)buffer->Channels();

    // Calculate how many frames we expect to output from resampling
    UINT32 expectedOutputFrames = framesToWrite;
    if (this->resampler) {
        expectedOutputFrames = (UINT32)((double)framesToWrite * (double)this->configuredSampleRate / (double)buffer->SampleRate()) + 16;
    }

    // Step 1: Unconditionally resample and upmix the entire buffer
    if (this->resampler) {
        UINT32 inputFrames = framesToWrite;
        UINT32 maxOutputFrames = expectedOutputFrames;
        UINT32 channels = (UINT32)buffer->Channels();
        UINT32 neededSize = maxOutputFrames * channels;
        
        if (this->resampleBuffer.size() < neededSize) {
            this->resampleBuffer.resize(neededSize);
        }
        
        size_t idone = 0;
        size_t odone = 0;
        soxr_error_t err = soxr_process(
            (soxr_t)this->resampler,
            buffer->BufferPointer(),
            inputFrames,
            &idone,
            this->resampleBuffer.data(),
            maxOutputFrames,
            &odone
        );
        if (err) {
            LogError("soxr_process failed: " + std::string(soxr_strerror(err)));
            return OutputState::FormatError;
        }
        
        src = this->resampleBuffer.data();
        framesToWrite = (UINT32)odone;
        samples = framesToWrite * channels;
    }
    
    UINT32 inChannels = (UINT32)buffer->Channels();
    UINT32 outChannels = (UINT32)this->configuredChannels;
    UINT32 currentChannels = inChannels;

    if (outChannels == 2 && inChannels == 1) {
        UINT32 neededSize = framesToWrite * 2;
        if (this->stereoBuffer.size() < neededSize) {
            this->stereoBuffer.resize(neededSize);
        }
        float* dstStereo = this->stereoBuffer.data();
        for (UINT32 f = 0; f < framesToWrite; ++f) {
            float s = src[f];
            dstStereo[2 * f] = s;
            dstStereo[2 * f + 1] = s;
        }
        src = this->stereoBuffer.data();
        currentChannels = 2;
        samples = framesToWrite * 2;
    }

    // Step 2: Initialize VST configuration
    bool vstEnabled = ::prefs && prefs->GetBool(PREF_VST_ENABLED, true);
    if (vstEnabled) {
        if (!this->vstChain) {
            std::string tomlPath = getVstConfigPath();
            this->vstChain = std::make_unique<VstChain>(tomlPath);
        }
    } else {
        if (this->vstChain) {
            this->vstChain.reset();
        }
    }

    int activeBlockSize = 1024;
    if (::prefs) {
        std::string bsStr = getPreferenceString<std::string>(prefs, PREF_VST_BLOCK_SIZE, "1024");
        if (bsStr == "512") activeBlockSize = 512;
        else if (bsStr == "1024") activeBlockSize = 1024;
        else if (bsStr == "2048") activeBlockSize = 2048;
        else if (bsStr == "4096") activeBlockSize = 4096;
        else if (bsStr == "Passthrough") activeBlockSize = (int)framesToWrite;
    }
    if (activeBlockSize <= 0) activeBlockSize = 1024;

    if (vstEnabled && (this->vstChain->GetCurrentSampleRate() != this->configuredSampleRate || this->vstChain->GetCurrentBlockSize() != activeBlockSize)) {
        this->vstChain->SetSampleRateAndBlockSize(this->configuredSampleRate, activeBlockSize);
    }

    // Step 2.5: If we have preserved unplayed frames from a pause with release_device_on_pause,
    // write them to the hardware buffer first before processing incoming buffers.
    if (!this->pausedUnplayedBuffer.empty()) {
        size_t bytesPerFrame = this->waveFormat.Format.nBlockAlign;
        if (bytesPerFrame > 0) {
            size_t totalUnplayedFrames = this->pausedUnplayedBuffer.size() / bytesPerFrame;
            size_t offset = 0;

            if (this->hAudioEvent) {
                while (offset < totalUnplayedFrames && this->state == StatePlaying) {
                    DWORD waitRes = WaitForSingleObject(this->hAudioEvent, 200);
                    if (waitRes != WAIT_OBJECT_0 || this->state != StatePlaying) {
                        break;
                    }

                    BYTE* data = nullptr;
                    HRESULT hr = this->renderClient->GetBuffer(this->outputBufferFrames, &data);
                    if (FAILED(hr)) {
                        LogError("Step 2.5 Event GetBuffer failed: " + HresultToString(hr));
                        return OutputState::FormatError;
                    }

                    size_t framesRemaining = totalUnplayedFrames - offset;
                    size_t framesToCopy = (framesRemaining < this->outputBufferFrames) ? framesRemaining : this->outputBufferFrames;
                    size_t bytesToCopy = framesToCopy * bytesPerFrame;
                    memcpy(data, this->pausedUnplayedBuffer.data() + (offset * bytesPerFrame), bytesToCopy);
                    if (framesToCopy < this->outputBufferFrames) {
                        ZeroMemory(data + bytesToCopy, (this->outputBufferFrames - framesToCopy) * bytesPerFrame);
                    }

                    this->recentOutputBuffer.insert(this->recentOutputBuffer.end(), (const uint8_t*)data, (const uint8_t*)data + (this->outputBufferFrames * bytesPerFrame));
                    if (this->maxRecentBytes > 0 && this->recentOutputBuffer.size() > this->maxRecentBytes) {
                        size_t excessFrames = (this->recentOutputBuffer.size() - this->maxRecentBytes) / bytesPerFrame;
                        size_t excessBytes = excessFrames * bytesPerFrame;
                        if (excessBytes > 0) {
                            this->recentOutputBuffer.erase(this->recentOutputBuffer.begin(), this->recentOutputBuffer.begin() + excessBytes);
                        }
                    }

                    this->renderClient->ReleaseBuffer(this->outputBufferFrames, 0);
                    offset += framesToCopy;
                }
            } else {
                while (offset < totalUnplayedFrames && this->state == StatePlaying) {
                    UINT32 chunkSize = (UINT32)(totalUnplayedFrames - offset);
                    if (chunkSize > (UINT32)activeBlockSize) {
                        chunkSize = (UINT32)activeBlockSize;
                    }

                    while (this->state == StatePlaying) {
                        UINT32 padding = 0;
                        if (this->audioClient->GetCurrentPadding(&padding) != S_OK) {
                            return OutputState::FormatError;
                        }
                        UINT32 available = (this->outputBufferFrames - padding);
                        if (available >= chunkSize) {
                            break;
                        }
                        Sleep(1);
                    }

                    if (this->state != StatePlaying) {
                        break;
                    }

                    BYTE* data = nullptr;
                    HRESULT hr = this->renderClient->GetBuffer(chunkSize, &data);
                    if (FAILED(hr)) {
                        LogError("Step 2.5 GetBuffer failed: " + HresultToString(hr));
                        return OutputState::FormatError;
                    }
                    size_t bytesToCopy = (size_t)chunkSize * bytesPerFrame;
                    memcpy(data, this->pausedUnplayedBuffer.data() + (offset * bytesPerFrame), bytesToCopy);

                    this->recentOutputBuffer.insert(this->recentOutputBuffer.end(), (const uint8_t*)data, (const uint8_t*)data + bytesToCopy);
                    if (this->maxRecentBytes > 0 && this->recentOutputBuffer.size() > this->maxRecentBytes) {
                        size_t excessFrames = (this->recentOutputBuffer.size() - this->maxRecentBytes) / bytesPerFrame;
                        size_t excessBytes = excessFrames * bytesPerFrame;
                        if (excessBytes > 0) {
                            this->recentOutputBuffer.erase(this->recentOutputBuffer.begin(), this->recentOutputBuffer.begin() + excessBytes);
                        }
                    }

                    this->renderClient->ReleaseBuffer(chunkSize, 0);

                    offset += chunkSize;
                }
            }

            if (offset >= totalUnplayedFrames) {
                this->pausedUnplayedBuffer.clear();
            } else {
                this->pausedUnplayedBuffer.erase(
                    this->pausedUnplayedBuffer.begin(),
                    this->pausedUnplayedBuffer.begin() + (offset * bytesPerFrame)
                );
            }
        }
    }

    // Step 3: Write audio paced by hardware DAC
    if (this->hAudioEvent) {
        // Event-driven mode: buffer incoming audio in stagingBuffer and write in packets of outputBufferFrames
        size_t newSamples = (size_t)framesToWrite * currentChannels;
        this->stagingBuffer.insert(this->stagingBuffer.end(), src, src + newSamples);

        size_t availableFrames = this->stagingBuffer.size() / currentChannels;
        while (availableFrames >= this->outputBufferFrames && this->state == StatePlaying) {
            DWORD waitRes = WaitForSingleObject(this->hAudioEvent, 200);
            if (waitRes != WAIT_OBJECT_0 || this->state != StatePlaying) {
                break;
            }

            BYTE *data = nullptr;
            HRESULT hr = this->renderClient->GetBuffer(this->outputBufferFrames, &data);
            if (FAILED(hr)) {
                LogError("Event-driven GetBuffer failed: " + HresultToString(hr));
                return OutputState::FormatError;
            }

            float* chunkSrc = this->stagingBuffer.data();
            UINT32 chunkSize = this->outputBufferFrames;
            UINT32 chunkSamples = chunkSize * currentChannels;

            if (vstEnabled && this->vstChain) {
                this->vstChain->Process(chunkSrc, chunkSize, currentChannels, 0);
            }

            float vol = (float)this->volume * this->headroomMultiplier;

            if (this->targetFormatType == FormatFloat32) {
                float* dst = (float*) data;
                for (UINT32 i = 0; i < chunkSamples; ++i) dst[i] = chunkSrc[i] * vol;
            }
            else if (this->targetFormatType == FormatPCM32) {
                int32_t* dst = (int32_t*) data;
                for (UINT32 i = 0; i < chunkSamples; ++i) {
                    double s = (double)chunkSrc[i] * (double)vol;
                    if (s > 1.0) s = 1.0; else if (s < -1.0) s = -1.0;
                    dst[i] = (int32_t)(s * 2147483647.0);
                }
            }
            else if (this->targetFormatType == FormatPCM24In32) {
                int32_t* dst = (int32_t*) data;
                for (UINT32 i = 0; i < chunkSamples; ++i) {
                    double s = (double)chunkSrc[i] * (double)vol;
                    if (s > 1.0) s = 1.0; else if (s < -1.0) s = -1.0;
                    dst[i] = ((int32_t)(s * 8388607.0)) << 8;
                }
            }
            else if (this->targetFormatType == FormatPCM24Packed) {
                uint8_t* dst = (uint8_t*) data;
                for (UINT32 i = 0; i < chunkSamples; ++i) {
                    double s = (double)chunkSrc[i] * (double)vol;
                    if (s > 1.0) s = 1.0; else if (s < -1.0) s = -1.0;
                    int32_t val = (int32_t)(s * 8388607.0);
                    dst[3 * i] = val & 0xFF;
                    dst[3 * i + 1] = (val >> 8) & 0xFF;
                    dst[3 * i + 2] = (val >> 16) & 0xFF;
                }
            }
            else if (this->targetFormatType == FormatPCM16) {
                int16_t* dst = (int16_t*) data;
                for (UINT32 i = 0; i < chunkSamples; ++i) {
                    double s = (double)chunkSrc[i] * (double)vol;
                    if (s > 1.0) s = 1.0; else if (s < -1.0) s = -1.0;
                    dst[i] = (int16_t)(s * 32767.0);
                }
            }

            size_t bytesPerFrame = this->waveFormat.Format.nBlockAlign;
            size_t bytesWritten = (size_t)chunkSize * bytesPerFrame;
            this->recentOutputBuffer.insert(this->recentOutputBuffer.end(), (const uint8_t*)data, (const uint8_t*)data + bytesWritten);
            if (this->maxRecentBytes > 0 && this->recentOutputBuffer.size() > this->maxRecentBytes && bytesPerFrame > 0) {
                size_t excessFrames = (this->recentOutputBuffer.size() - this->maxRecentBytes) / bytesPerFrame;
                size_t excessBytes = excessFrames * bytesPerFrame;
                if (excessBytes > 0) {
                    this->recentOutputBuffer.erase(this->recentOutputBuffer.begin(), this->recentOutputBuffer.begin() + excessBytes);
                }
            }

            this->renderClient->ReleaseBuffer(chunkSize, 0);

            this->stagingBuffer.erase(this->stagingBuffer.begin(), this->stagingBuffer.begin() + chunkSamples);
            availableFrames -= chunkSize;
        }

        if (this->state != StatePlaying) {
            return OutputState::InvalidState;
        }

        provider->OnBufferProcessed(buffer);
        return OutputState::BufferWritten;
    }
    else {
        // Polling mode: Loop and process chunks paced by hardware DAC
        UINT32 offsetFrames = 0;
        while (offsetFrames < framesToWrite && this->state == StatePlaying) {
            UINT32 chunkSize = framesToWrite - offsetFrames;
            if (chunkSize > (UINT32)activeBlockSize) chunkSize = (UINT32)activeBlockSize;

            // Block thread until DAC has space for chunkSize frames
            while (this->state == StatePlaying) {
                UINT32 frameOffset = 0;
                if (this->audioClient->GetCurrentPadding(&frameOffset) != S_OK) {
                    return OutputState::FormatError;
                }
                UINT32 availableFrames = (this->outputBufferFrames - frameOffset);
                if (availableFrames >= chunkSize) {
                    break;
                }
                Sleep(1);
            }

            if (this->state != StatePlaying) {
                break;
            }

            float* chunkSrc = src + (offsetFrames * currentChannels);
            UINT32 chunkSamples = chunkSize * currentChannels;

            if (vstEnabled && this->vstChain) {
                this->vstChain->Process(chunkSrc, chunkSize, currentChannels, 0); // targetBlockSize=0 disables internal chunking
            }

            BYTE *data = nullptr;
            if (this->renderClient->GetBuffer(chunkSize, &data) == S_OK) {
                float vol = (float)this->volume * this->headroomMultiplier;

                if (this->targetFormatType == FormatFloat32) {
                    float* dst = (float*) data;
                    for (UINT32 i = 0; i < chunkSamples; ++i) dst[i] = chunkSrc[i] * vol;
                }
                else if (this->targetFormatType == FormatPCM32) {
                    int32_t* dst = (int32_t*) data;
                    for (UINT32 i = 0; i < chunkSamples; ++i) {
                        double s = (double)chunkSrc[i] * (double)vol;
                        if (s > 1.0) s = 1.0; else if (s < -1.0) s = -1.0;
                        dst[i] = (int32_t)(s * 2147483647.0);
                    }
                }
                else if (this->targetFormatType == FormatPCM24In32) {
                    int32_t* dst = (int32_t*) data;
                    for (UINT32 i = 0; i < chunkSamples; ++i) {
                        double s = (double)chunkSrc[i] * (double)vol;
                        if (s > 1.0) s = 1.0; else if (s < -1.0) s = -1.0;
                        dst[i] = ((int32_t)(s * 8388607.0)) << 8;
                    }
                }
                else if (this->targetFormatType == FormatPCM24Packed) {
                    uint8_t* dst = (uint8_t*) data;
                    for (UINT32 i = 0; i < chunkSamples; ++i) {
                        double s = (double)chunkSrc[i] * (double)vol;
                        if (s > 1.0) s = 1.0; else if (s < -1.0) s = -1.0;
                        int32_t val = (int32_t)(s * 8388607.0);
                        dst[3 * i] = val & 0xFF;
                        dst[3 * i + 1] = (val >> 8) & 0xFF;
                        dst[3 * i + 2] = (val >> 16) & 0xFF;
                    }
                }
                else if (this->targetFormatType == FormatPCM16) {
                    int16_t* dst = (int16_t*) data;
                    for (UINT32 i = 0; i < chunkSamples; ++i) {
                        double s = (double)chunkSrc[i] * (double)vol;
                        if (s > 1.0) s = 1.0; else if (s < -1.0) s = -1.0;
                        dst[i] = (int16_t)(s * 32767.0);
                    }
                }

                size_t bytesPerFrame = this->waveFormat.Format.nBlockAlign;
                size_t bytesWritten = (size_t)chunkSize * bytesPerFrame;
                this->recentOutputBuffer.insert(this->recentOutputBuffer.end(), (const uint8_t*)data, (const uint8_t*)data + bytesWritten);
                if (this->maxRecentBytes > 0 && this->recentOutputBuffer.size() > this->maxRecentBytes && bytesPerFrame > 0) {
                    size_t excessFrames = (this->recentOutputBuffer.size() - this->maxRecentBytes) / bytesPerFrame;
                    size_t excessBytes = excessFrames * bytesPerFrame;
                    if (excessBytes > 0) {
                        this->recentOutputBuffer.erase(this->recentOutputBuffer.begin(), this->recentOutputBuffer.begin() + excessBytes);
                    }
                }

                this->renderClient->ReleaseBuffer(chunkSize, 0);
            }
            
            offsetFrames += chunkSize;
        }

        if (offsetFrames < framesToWrite) {
            return OutputState::InvalidState;
        }

        provider->OnBufferProcessed(buffer);
        return OutputState::BufferWritten;
    }
}

void WasapiExclusiveOut::Reset() {
    Lock lock(this->stateMutex);

    if (this->resampler) {
        soxr_delete((soxr_t)this->resampler);
        this->resampler = nullptr;
    }
    this->stagingBuffer.clear();
    this->resampleBuffer.clear();
    this->resampleFifo.clear();
    this->vstBlockBuffer.clear();
    this->stereoBuffer.clear();
    this->recentOutputBuffer.clear();

    if (this->audioClock) {
        this->audioClock->Release();
    }

    if (this->renderClient) {
        this->renderClient->Release();
    }

    if (this->audioClient) {
        this->audioClient->Reset();
        this->audioClient->Stop();
        this->audioClient->Release();
    }

    if (this->device) {
        this->device->Release();
    }

    if (this->hAudioEvent) {
        CloseHandle(this->hAudioEvent);
        this->hAudioEvent = nullptr;
    }

    this->audioClock = nullptr;
    this->renderClient = nullptr;
    this->audioClient = nullptr;
    this->device = nullptr;

    this->latency = 0;
}

double WasapiExclusiveOut::Latency() {
    return this->latency;
}

bool WasapiExclusiveOut::SetDefaultDevice(const char* deviceId) {
    return setDefaultDevice<IPreferences, WasapiExclusiveDevice, IOutput>(prefs, this, PREF_DEVICE_ID, deviceId);
}

IDevice* WasapiExclusiveOut::GetDefaultDevice() {
    return findDeviceById<WasapiExclusiveDevice, IOutput>(this, getDeviceId());
}

IDeviceList* WasapiExclusiveOut::GetDeviceList() {
    WasapiExclusiveDeviceList* result = new WasapiExclusiveDeviceList();
    IMMDeviceEnumerator *deviceEnumerator = nullptr;
    IMMDeviceCollection *deviceCollection = nullptr;

    HRESULT hrCo = CoInitializeEx(nullptr, COINIT_MULTITHREADED);

    HRESULT hr = CoCreateInstance(
        __uuidof(MMDeviceEnumerator),
        NULL,
        CLSCTX_ALL,
        __uuidof(IMMDeviceEnumerator),
        (void**) &deviceEnumerator);

    if (hr == S_OK) {
        hr = deviceEnumerator->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, &deviceCollection);
        if (hr == S_OK) {
            UINT deviceCount = 0;
            if (deviceCollection->GetCount(&deviceCount) == S_OK) {
                for (UINT i = 0; i < deviceCount; i++) {
                    IMMDevice* device = nullptr;
                    LPWSTR deviceIdPtr;
                    std::string deviceId, deviceName;

                    hr = deviceCollection->Item(i, &device);
                    if (hr == S_OK) {
                        if (device->GetId(&deviceIdPtr) == S_OK) {
                            deviceId = utf16to8(deviceIdPtr);
                            CoTaskMemFree(deviceIdPtr);
                        }

                        IPropertyStore *propertyStore;
                        if (device->OpenPropertyStore(STGM_READ, &propertyStore) == S_OK) {
                            PROPVARIANT friendlyName;
                            PropVariantInit(&friendlyName);

                            if (propertyStore->GetValue(PKEY_Device_FriendlyName, &friendlyName) == S_OK) {
                                deviceName = utf16to8(friendlyName.pwszVal);
                                PropVariantClear(&friendlyName);
                            }

                            propertyStore->Release();
                        }

                        if (deviceId.size() || deviceName.size()) {
                            result->Add(deviceId, deviceName);
                        }

                        device->Release();
                    }
                }
            }

            deviceCollection->Release();
        }

        deviceEnumerator->Release();
    }

    if (SUCCEEDED(hrCo)) {
        CoUninitialize();
    }

    return result;
}

IMMDevice* WasapiExclusiveOut::GetPreferredDevice() {
    IMMDevice* result = nullptr;

    std::string storedDeviceId = getDeviceId();
    if (storedDeviceId.size() > 0) {
        IMMDeviceCollection *deviceCollection = nullptr;

        if (this->enumerator) {
            HRESULT hr = this->enumerator->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, &deviceCollection);
            if (hr == S_OK) {
                UINT deviceCount = 0;
                if (deviceCollection->GetCount(&deviceCount) == S_OK) {
                    for (UINT i = 0; i < deviceCount; i++) {
                        IMMDevice* device = nullptr;
                        LPWSTR deviceIdPtr;

                        hr = deviceCollection->Item(i, &device);
                        if (hr == S_OK) {
                            if (device->GetId(&deviceIdPtr) == S_OK) {
                                if (storedDeviceId == utf16to8(deviceIdPtr)) {
                                    result = device;
                                }

                                CoTaskMemFree(deviceIdPtr);

                                if (result == device) { /* found it! */
                                    goto found_or_done;
                                }
                            }

                            device->Release();
                        }
                    }
                }
found_or_done:
                deviceCollection->Release();
            }
        }
    }

    return result;
}

int WasapiExclusiveOut::GetDefaultSampleRate() {
    return -1;
}

bool WasapiExclusiveOut::InitializeAudioClient() {
    /* assumes stateMutex is locked */
    LogDebug("InitializeAudioClient() start");

    // Initialize COM on the current thread for IAudioClient activation.
    // NOTE: We do not call CoUninitialize() in Reset() because Reset() is frequently called
    // from different thread contexts (e.g. Stop() from the main UI thread, or state transitions)
    // than the playback thread where InitializeAudioClient() was invoked. Uninitializing COM
    // on a thread that we did not explicitly initialize, or doing so prematurely for a host thread,
    // can break the host's apartment state. Instead, we let the host thread manage its own
    // COM thread lifecycle when the thread exits.
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);

    HRESULT result = S_FALSE;

    if (!this->audioClient) {
        if (!this->enumerator) {
            result = CoCreateInstance(
                __uuidof(MMDeviceEnumerator),
                NULL,
                CLSCTX_ALL,
                __uuidof(IMMDeviceEnumerator),
                (void**)&this->enumerator);

            if (result != S_OK) {
                LogDebug("CoCreateInstance MMDeviceEnumerator failed, HRESULT=" + std::to_string(result));
                return false;
            }

            if (audioRoutingEnabled()) {
                this->notificationClient = new NotificationClient(this);

                if ((result = this->enumerator->RegisterEndpointNotificationCallback(this->notificationClient)) != S_OK) {
                    LogDebug("RegisterEndpointNotificationCallback failed, HRESULT=" + std::to_string(result));
                    return false;
                }
            }
        }
    }

    if (!this->device) {
        bool preferredDeviceOk = false;

        IMMDevice* preferredDevice = this->GetPreferredDevice();
        if (preferredDevice) {
            LPWSTR idPtr = nullptr;
            preferredDevice->GetId(&idPtr);
            if (idPtr) {
                LogDebug("Preferred device selected by ID: " + utf16to8(idPtr));
                CoTaskMemFree(idPtr);
            }
            if ((result = preferredDevice->Activate(__uuidof(IAudioClient), CLSCTX_ALL, NULL, (void**)&this->audioClient)) == S_OK) {
                preferredDeviceOk = true;
                this->device = preferredDevice;
                LogDebug("Activated IAudioClient on preferred device successfully");
            } else {
                LogDebug("IAudioClient activation on preferred device failed, HRESULT=" + std::to_string(result));
            }
        }

        if (!preferredDeviceOk) {
            if (preferredDevice) {
                preferredDevice->Release();
            }

            if ((result = this->enumerator->GetDefaultAudioEndpoint(eRender, eMultimedia, &this->device)) != S_OK) {
                LogDebug("GetDefaultAudioEndpoint failed, HRESULT=" + std::to_string(result));
                return false;
            }
            LogDebug("Fallback to default audio endpoint selected");

            if ((result = this->device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, NULL, (void**)&this->audioClient)) != S_OK) {
                LogDebug("IAudioClient activation on default device failed, HRESULT=" + std::to_string(result));
                return false;
            }
            LogDebug("Activated IAudioClient on default device successfully");
        }
    }

    return true;
}

HRESULT WasapiExclusiveOut::InitializeAudioClientWithEvent(
    REFERENCE_TIME duration,
    DWORD targetRate,
    WAVEFORMATEX* format) 
{
    if (this->hAudioEvent) {
        CloseHandle(this->hAudioEvent);
        this->hAudioEvent = nullptr;
    }

    if (!this->device) {
        return E_POINTER;
    }

    if (this->audioClient) {
        this->audioClient->Release();
        this->audioClient = nullptr;
    }

    HRESULT hr = this->device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, NULL, (void**)&this->audioClient);
    if (FAILED(hr)) {
        LogWarning("[Init] IAudioClient activation failed: " + HresultToString(hr));
        return hr;
    }

    // In Exclusive Mode with EVENTCALLBACK, bufferDuration and periodicity must match
    hr = this->audioClient->Initialize(
        AUDCLNT_SHAREMODE_EXCLUSIVE,
        AUDCLNT_STREAMFLAGS_EVENTCALLBACK,
        duration,
        duration,
        format,
        NULL
    );

    if (hr == AUDCLNT_E_BUFFER_SIZE_NOT_ALIGNED) {
        UINT32 alignedFrames = 0;
        HRESULT alignHr = this->audioClient->GetBufferSize(&alignedFrames);
        if (SUCCEEDED(alignHr) && alignedFrames > 0 && targetRate > 0) {
            REFERENCE_TIME alignedDuration = (REFERENCE_TIME)((10000000.0 * alignedFrames / targetRate) + 0.5);
            LogDebug("[Init] Buffer size not aligned. Aligned frames: " + std::to_string(alignedFrames) + 
                     ", Aligned duration: " + FormatHns(alignedDuration));

            this->audioClient->Release();
            this->audioClient = nullptr;

            hr = this->device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, NULL, (void**)&this->audioClient);
            if (SUCCEEDED(hr)) {
                hr = this->audioClient->Initialize(
                    AUDCLNT_SHAREMODE_EXCLUSIVE,
                    AUDCLNT_STREAMFLAGS_EVENTCALLBACK,
                    alignedDuration,
                    alignedDuration,
                    format,
                    NULL
                );
            }
        }
    }

    if (FAILED(hr)) {
        if (this->audioClient) {
            this->audioClient->Release();
            this->audioClient = nullptr;
        }
        return hr;
    }

    this->hAudioEvent = CreateEventEx(NULL, NULL, 0, EVENT_MODIFY_STATE | SYNCHRONIZE);
    if (!this->hAudioEvent) {
        HRESULT errHr = HRESULT_FROM_WIN32(GetLastError());
        LogError("[Init] CreateEventEx failed: " + HresultToString(errHr));
        this->audioClient->Release();
        this->audioClient = nullptr;
        return errHr;
    }

    hr = this->audioClient->SetEventHandle(this->hAudioEvent);
    if (FAILED(hr)) {
        LogError("[Init] SetEventHandle failed: " + HresultToString(hr));
        CloseHandle(this->hAudioEvent);
        this->hAudioEvent = nullptr;
        this->audioClient->Release();
        this->audioClient = nullptr;
        return hr;
    }

    LogInfo("[Init] Event-driven WASAPI Exclusive initialized successfully");
    return S_OK;
}

HRESULT WasapiExclusiveOut::InitializeAudioClientPolling(
    REFERENCE_TIME bufferDuration,
    REFERENCE_TIME periodicity,
    WAVEFORMATEX* format)
{
    if (this->hAudioEvent) {
        CloseHandle(this->hAudioEvent);
        this->hAudioEvent = nullptr;
    }

    if (!this->device) {
        return E_POINTER;
    }

    if (this->audioClient) {
        this->audioClient->Release();
        this->audioClient = nullptr;
    }

    HRESULT hr = this->device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, NULL, (void**)&this->audioClient);
    if (FAILED(hr)) {
        LogWarning("[Init] IAudioClient activation failed: " + HresultToString(hr));
        return hr;
    }

    hr = this->audioClient->Initialize(
        AUDCLNT_SHAREMODE_EXCLUSIVE,
        0,
        bufferDuration,
        periodicity,
        format,
        NULL
    );

    if (FAILED(hr)) {
        this->audioClient->Release();
        this->audioClient = nullptr;
        return hr;
    }

    LogInfo("[Init] Polling WASAPI Exclusive initialized successfully");
    return S_OK;
}

bool WasapiExclusiveOut::CheckPreferencesChanged() {
    std::string currentOversampling = getPreferenceString<std::string>(prefs, PREF_SOXR_OVERSAMPLING, "No Scaling");
    std::string currentPreset = getPreferenceString<std::string>(prefs, PREF_SOXR_PRESET, "High (Default)");
    double currentHeadroom = prefs ? prefs->GetDouble(PREF_HEADROOM_DB, 0.0) : 0.0;
    double currentBufferLength = prefs ? prefs->GetDouble(PREF_BUFFER_LENGTH_SECONDS, 1.0) : 1.0;
    int customPrecision = prefs ? prefs->GetInt(PREF_SOXR_CUSTOM_PRECISION, 20) : 20;
    double customPhase = prefs ? prefs->GetDouble(PREF_SOXR_CUSTOM_PHASE, 50.0) : 50.0;
    double customPassband = prefs ? prefs->GetDouble(PREF_SOXR_CUSTOM_PASSBAND_END, 0.913) : 0.913;
    double customStopband = prefs ? prefs->GetDouble(PREF_SOXR_CUSTOM_STOPBAND_BEGIN, 1.0) : 1.0;
    bool customDoublePrec = prefs ? prefs->GetBool(PREF_SOXR_CUSTOM_DOUBLE_PRECISION, false) : false;
    bool currentVstEnabled = prefs ? prefs->GetBool(PREF_VST_ENABLED, true) : true;
    std::string currentVstBlockSize = getPreferenceString<std::string>(prefs, PREF_VST_BLOCK_SIZE, "1024");

    if (this->cachedOversampling != currentOversampling ||
        this->cachedSoxrPreset != currentPreset ||
        this->cachedHeadroom != currentHeadroom ||
        this->cachedBufferLength != currentBufferLength ||
        this->cachedCustomPrecision != customPrecision ||
        this->cachedCustomPhase != customPhase ||
        this->cachedCustomPassband != customPassband ||
        this->cachedCustomStopband != customStopband ||
        this->cachedCustomDoublePrec != customDoublePrec ||
        this->cachedVstEnabled != currentVstEnabled ||
        this->cachedVstBlockSize != currentVstBlockSize)
    {
        this->cachedOversampling = currentOversampling;
        this->cachedSoxrPreset = currentPreset;
        this->cachedHeadroom = currentHeadroom;
        this->cachedBufferLength = currentBufferLength;
        this->cachedCustomPrecision = customPrecision;
        this->cachedCustomPhase = customPhase;
        this->cachedCustomPassband = customPassband;
        this->cachedCustomStopband = customStopband;
        this->cachedCustomDoublePrec = customDoublePrec;
        this->cachedVstEnabled = currentVstEnabled;
        this->cachedVstBlockSize = currentVstBlockSize;
        return true;
    }
    return false;
}

bool WasapiExclusiveOut::Configure(IBuffer *buffer) {
    /* assumes stateMutex is locked */
    LogDebug("Configure called: nChannels=" + std::to_string(buffer->Channels()) + 
             ", nSamplesPerSec=" + std::to_string(buffer->SampleRate()));

    if (this->CheckPreferencesChanged()) {
        this->pendingReconfig = true;
    }

    if (this->audioClient &&
        this->configuredInputChannels == buffer->Channels() &&
        this->rate == buffer->SampleRate() &&
        !this->pendingReconfig)
    {
        LogDebug("Configure early return (already configured and prefs unchanged)");
        return true;
    }

    // Cache the previous configuration to check if we can perform a quick initialize on seek/re-route
    WAVEFORMATEXTENSIBLE cachedWf = this->waveFormat;
    TargetFormatType cachedFormatType = this->targetFormatType;
    int cachedInputRate = this->rate;
    int cachedConfiguredRate = this->configuredSampleRate;
    int cachedConfiguredChannels = this->configuredChannels;
    bool canUseCache = (!this->pendingReconfig &&
                        cachedInputRate == buffer->SampleRate() && 
                        cachedWf.Format.nChannels == this->configuredChannels && 
                        cachedWf.Format.nSamplesPerSec > 0 &&
                        cachedConfiguredChannels > 0);

    this->Reset();
    this->pendingReconfig = false;
    this->InitializeAudioClient();

    if (!this->audioClient) {
        LogError("Configure: audioClient is null, failing");
        return false;
    }

    int mixFormatSampleRate = 48000;
    WAVEFORMATEX* mixFormat = nullptr;
    if (this->audioClient->GetMixFormat(&mixFormat) == S_OK) {
        mixFormatSampleRate = mixFormat->nSamplesPerSec;
        std::string subfmtStr = "PCM";
        WORD validBits = mixFormat->wBitsPerSample;

        if (mixFormat->wFormatTag == WAVE_FORMAT_EXTENSIBLE) {
            WAVEFORMATEXTENSIBLE* mixExt = (WAVEFORMATEXTENSIBLE*)mixFormat;
            subfmtStr = SubFormatToString(mixExt->SubFormat);
            validBits = mixExt->Samples.wValidBitsPerSample;
        }

        std::string paramsStr = std::to_string(mixFormat->nSamplesPerSec) + " Hz, " +
                                std::to_string(mixFormat->nChannels) + " ch, " +
                                std::to_string(mixFormat->wBitsPerSample) + "-bit (" +
                                subfmtStr + ", Valid: " + std::to_string(validBits) + "-bit)";

        LogInfo("[Device] Windows Shared Mix Format: " + paramsStr);

        HRESULT testHr = this->audioClient->IsFormatSupported(
            AUDCLNT_SHAREMODE_EXCLUSIVE,
            mixFormat,
            NULL
        );

        if (testHr == S_OK) {
            LogInfo("[Device] Exclusive Mode permits Shared Mix Format parameters. (params: " + paramsStr + ")");
        } else if (testHr == AUDCLNT_E_EXCLUSIVE_MODE_NOT_ALLOWED) {
            LogError("[Device] Exclusive Mode permission denied by Windows (AUDCLNT_E_EXCLUSIVE_MODE_NOT_ALLOWED). 'Allow applications to take exclusive control of this device' is disabled in Sound Control Panel.");
        } else if (testHr == AUDCLNT_E_UNSUPPORTED_FORMAT) {
            LogInfo("[Device] Shared Mix Format parameters (" + paramsStr + ") are not directly supported in Exclusive Mode. Format negotiation will determine hardware supported rate/format.");
        } else if (testHr == AUDCLNT_E_DEVICE_IN_USE) {
            LogError("[Device] Exclusive Mode device is currently in use by another application (AUDCLNT_E_DEVICE_IN_USE).");
        } else {
            LogWarning("[Device] Exclusive Mode format query for Shared Mix Format returned: " + HresultToString(testHr));
        }

        CoTaskMemFree(mixFormat);
    }

    // Determine channels to try (prefer input channel count, fallback to 2 channels if mono rejected by stereo DAC)
    std::vector<WORD> channelsToTry;
    channelsToTry.push_back((WORD)buffer->Channels());
    if (buffer->Channels() != 2) {
        channelsToTry.push_back(2);
    }

    // Rationale for querying device period (timing and periodicity):
    // WASAPI exclusive mode expects the buffer duration and update intervals to align closely
    // with the hardware's internal packet size. We query defaultPeriod and minimumPeriod as
    // baseline constraints so we can ensure the timing candidates we evaluate match the device's
    // hardware interrupts, preventing buffer timing misalignment, clicks, or dropouts.
    REFERENCE_TIME defaultPeriod = 0;
    REFERENCE_TIME minimumPeriod = 0;
    HRESULT result = this->audioClient->GetDevicePeriod(&defaultPeriod, &minimumPeriod);
    if (result != S_OK) {
        LogError("[Device] GetDevicePeriod failed: " + HresultToString(result));
        return false;
    }
    LogInfo("[Device] Hardware Device Period: Default = " + FormatHns(defaultPeriod) + 
            ", Minimum = " + FormatHns(minimumPeriod));

    WAVEFORMATEXTENSIBLE &wf = this->waveFormat;

    struct FormatTarget {
        WORD bitsPerSample;
        WORD validBitsPerSample;
        GUID subFormat;
        TargetFormatType formatType;
        const char* name;
    };

    FormatTarget targets[] = {
        { 32, 32, KSDATAFORMAT_SUBTYPE_IEEE_FLOAT, FormatFloat32, "IEEE Float 32" },
        { 32, 32, KSDATAFORMAT_SUBTYPE_PCM, FormatPCM32, "PCM 32" },
        { 32, 24, KSDATAFORMAT_SUBTYPE_PCM, FormatPCM24In32, "PCM 24-in-32" },
        { 24, 24, KSDATAFORMAT_SUBTYPE_PCM, FormatPCM24Packed, "PCM 24 Packed" },
        { 16, 16, KSDATAFORMAT_SUBTYPE_PCM, FormatPCM16, "PCM 16" }
    };

    double bufferLengthSeconds = ::prefs->GetDouble(PREF_BUFFER_LENGTH_SECONDS, 1.0);
    REFERENCE_TIME preferredDuration = REFERENCE_TIME (1000.0 * 1000.0 * 10.0 * bufferLengthSeconds);
    if (preferredDuration > 2000000) {
        preferredDuration = 2000000;
    }
    if (preferredDuration < defaultPeriod) {
        preferredDuration = defaultPeriod;
    }

    std::vector<REFERENCE_TIME> durationCandidates;
    durationCandidates.push_back(preferredDuration);
    for (int mult : {16, 8, 4, 2, 1}) {
        REFERENCE_TIME d = defaultPeriod * mult;
        if (d <= 2000000 && std::find(durationCandidates.begin(), durationCandidates.end(), d) == durationCandidates.end()) {
            durationCandidates.push_back(d);
        }
    }
    if (minimumPeriod != defaultPeriod && std::find(durationCandidates.begin(), durationCandidates.end(), minimumPeriod) == durationCandidates.end()) {
        durationCandidates.push_back(minimumPeriod);
    }

    std::vector<REFERENCE_TIME> eventDurationCandidates;
    for (int mult : { 2, 1, 4, 8, 16 }) {
        REFERENCE_TIME d = defaultPeriod * mult;
        if (d <= 2000000 && std::find(eventDurationCandidates.begin(), eventDurationCandidates.end(), d) == eventDurationCandidates.end()) {
            eventDurationCandidates.push_back(d);
        }
    }
    if (minimumPeriod != defaultPeriod && std::find(eventDurationCandidates.begin(), eventDurationCandidates.end(), minimumPeriod) == eventDurationCandidates.end()) {
        eventDurationCandidates.push_back(minimumPeriod);
    }
    if (std::find(eventDurationCandidates.begin(), eventDurationCandidates.end(), preferredDuration) == eventDurationCandidates.end()) {
        eventDurationCandidates.push_back(preferredDuration);
    }

    // Determine target sample rates to try
    std::string oversampling = getPreferenceString<std::string>(prefs, PREF_SOXR_OVERSAMPLING, "No Scaling");
    DWORD nativeRate = buffer->SampleRate();
    std::vector<DWORD> ratesToTry;

    if (oversampling == "Max (Highest Supported)") {
        std::vector<DWORD> highRates = {
            768000UL, 705600UL, 384000UL, 352800UL, 192000UL, 176400UL, 96000UL, 88200UL, 48000UL, 44100UL
        };
        for (DWORD r : highRates) {
            ratesToTry.push_back(r);
        }
        ratesToTry.push_back(nativeRate);
        ratesToTry.push_back((DWORD)mixFormatSampleRate);
    }
    else if (oversampling == "Max (Integer Scaling)") {
        std::vector<DWORD> multiples = { 16, 8, 4, 2, 1 };
        for (DWORD m : multiples) {
            ratesToTry.push_back(nativeRate * m);
        }
        ratesToTry.push_back((DWORD)mixFormatSampleRate);
        for (DWORD r : { 192000UL, 96000UL, 48000UL, 44100UL }) {
            ratesToTry.push_back(r);
        }
    }
    else {
        int mult = 1;
        if (oversampling == "2x") mult = 2;
        else if (oversampling == "4x") mult = 4;
        else if (oversampling == "8x") mult = 8;
        else if (oversampling == "16x") mult = 16;

        if (mult > 1) {
            ratesToTry.push_back(nativeRate * mult);
            for (int m = mult / 2; m >= 1; m /= 2) {
                ratesToTry.push_back(nativeRate * m);
            }
            ratesToTry.push_back((DWORD)mixFormatSampleRate);
            for (DWORD r : { 192000UL, 96000UL, 48000UL, 44100UL }) {
                ratesToTry.push_back(r);
            }
        }
        else {
            ratesToTry.push_back(nativeRate);
            ratesToTry.push_back((DWORD)mixFormatSampleRate);
            for (DWORD r : { 48000UL, 44100UL, 96000UL, 192000UL }) {
                if (std::find(ratesToTry.begin(), ratesToTry.end(), r) == ratesToTry.end()) {
                    ratesToTry.push_back(r);
                }
            }
        }
    }

    // De-duplicate ratesToTry while preserving order
    std::vector<DWORD> uniqueRates;
    for (DWORD r : ratesToTry) {
        if (std::find(uniqueRates.begin(), uniqueRates.end(), r) == uniqueRates.end()) {
            uniqueRates.push_back(r);
        }
    }
    ratesToTry = uniqueRates;

    bool rateChanged = true;
    bool initialized = false;

    if (canUseCache) {
        LogInfo("[Init] Attempting quick initialization with cached format (" + 
                std::to_string(cachedConfiguredRate) + " Hz, " + FormatTypeName(cachedFormatType) + ", " +
                std::to_string(cachedConfiguredChannels) + " ch)...");
        this->waveFormat = cachedWf;
        this->targetFormatType = cachedFormatType;
        this->configuredChannels = cachedConfiguredChannels;

        // Try Event-driven mode first across duration candidates
        for (REFERENCE_TIME dur : eventDurationCandidates) {
            result = this->InitializeAudioClientWithEvent(
                dur,
                cachedConfiguredRate,
                (WAVEFORMATEX *) &this->waveFormat
            );

            if (result == S_OK) {
                initialized = true;
                this->configuredSampleRate = cachedConfiguredRate;
                rateChanged = false; // Same configured rate, no clock change
                LogInfo("[Init] Quick initialization succeeded (Event-driven): " + std::to_string(this->configuredSampleRate) + 
                        " Hz, " + FormatTypeName(this->targetFormatType) + ", " + std::to_string(this->configuredChannels) + " ch");
                break;
            }
        }

        // Fallback to polling mode if event mode failed for all duration candidates
        if (!initialized) {
            for (REFERENCE_TIME dur : durationCandidates) {
                result = this->InitializeAudioClientPolling(
                    dur,
                    defaultPeriod,
                    (WAVEFORMATEX *) &this->waveFormat
                );

                if (result == S_OK) {
                    initialized = true;
                    this->configuredSampleRate = cachedConfiguredRate;
                    rateChanged = false; // Same configured rate, no clock change
                    LogInfo("[Init] Quick initialization succeeded (Polling): " + std::to_string(this->configuredSampleRate) + 
                            " Hz, " + FormatTypeName(this->targetFormatType) + ", " + std::to_string(this->configuredChannels) + " ch");
                    break;
                }
            }
        }

        if (!initialized) {
            LogWarning("[Init] Quick initialization failed. Falling back to full format negotiation.");
            this->Reset();
            this->InitializeAudioClient();
        }
    }

    if (!initialized) {
        for (DWORD targetRate : ratesToTry) {
            bool formatFoundForRate = false;
            const FormatTarget* selectedTarget = nullptr;
            
            for (WORD channelCount : channelsToTry) {
                DWORD speakerConfig = 0;
                switch (channelCount) {
                    case 1: speakerConfig = KSAUDIO_SPEAKER_MONO; break;
                    case 2: speakerConfig = KSAUDIO_SPEAKER_STEREO; break;
                    case 4: speakerConfig = KSAUDIO_SPEAKER_QUAD; break;
                    case 5: speakerConfig = (SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT | SPEAKER_FRONT_CENTER | SPEAKER_BACK_LEFT | SPEAKER_BACK_RIGHT); break;
                    case 6: speakerConfig = KSAUDIO_SPEAKER_5POINT1; break;
                    case 8: speakerConfig = KSAUDIO_SPEAKER_7POINT1_SURROUND; break;
                }

                for (const auto& target : targets) {
                    ZeroMemory(&wf, sizeof(WAVEFORMATEXTENSIBLE));
                    wf.Format.cbSize = sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX);
                    wf.Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
                    wf.Format.nChannels = channelCount;
                    wf.Format.wBitsPerSample = target.bitsPerSample;
                    wf.Format.nSamplesPerSec = targetRate;
                    wf.Samples.wValidBitsPerSample = target.validBitsPerSample;
                    wf.Format.nBlockAlign = (wf.Format.wBitsPerSample / 8) * wf.Format.nChannels;
                    wf.Format.nAvgBytesPerSec = wf.Format.nSamplesPerSec * wf.Format.nBlockAlign;
                    wf.dwChannelMask = speakerConfig;
                    wf.SubFormat = target.subFormat;

                    result = this->audioClient->IsFormatSupported(
                        AUDCLNT_SHAREMODE_EXCLUSIVE,
                        (WAVEFORMATEX *) &wf,
                        NULL
                    );

                    if (result == S_OK) {
                        // Verify format support with trial test Initialize
                        IAudioClient* testClient = nullptr;
                        if (this->device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, NULL, (void**)&testClient) == S_OK) {
                            HRESULT initHr = testClient->Initialize(
                                AUDCLNT_SHAREMODE_EXCLUSIVE,
                                AUDCLNT_STREAMFLAGS_EVENTCALLBACK,
                                defaultPeriod,
                                defaultPeriod,
                                (WAVEFORMATEX*)&wf,
                                NULL
                            );

                            if (initHr == AUDCLNT_E_BUFFER_SIZE_NOT_ALIGNED) {
                                UINT32 alignedFrames = 0;
                                if (testClient->GetBufferSize(&alignedFrames) == S_OK) {
                                    REFERENCE_TIME alignedDuration = (REFERENCE_TIME)((10000000.0 * alignedFrames / targetRate) + 0.5);
                                    testClient->Release();
                                    testClient = nullptr;

                                    if (this->device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, NULL, (void**)&testClient) == S_OK) {
                                        initHr = testClient->Initialize(
                                            AUDCLNT_SHAREMODE_EXCLUSIVE,
                                            AUDCLNT_STREAMFLAGS_EVENTCALLBACK,
                                            alignedDuration,
                                            alignedDuration,
                                            (WAVEFORMATEX*)&wf,
                                            NULL
                                        );
                                    }
                                }
                            }

                            if (FAILED(initHr)) {
                                if (testClient) {
                                    testClient->Release();
                                    testClient = nullptr;
                                }
                                if (this->device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, NULL, (void**)&testClient) == S_OK) {
                                    initHr = testClient->Initialize(
                                        AUDCLNT_SHAREMODE_EXCLUSIVE,
                                        0,
                                        defaultPeriod,
                                        defaultPeriod,
                                        (WAVEFORMATEX*)&wf,
                                        NULL
                                    );
                                }
                            }

                            if (testClient) {
                                testClient->Release();
                                testClient = nullptr;
                            }
                            
                            if (initHr == S_OK) {
                                this->targetFormatType = target.formatType;
                                this->configuredChannels = channelCount;
                                formatFoundForRate = true;
                                selectedTarget = &target;
                                LogInfo("[Format] Verified format support: " + std::string(target.name) + 
                                        " at " + std::to_string(targetRate) + " Hz (" + std::to_string(channelCount) + " ch)");
                                break;
                            } else {
                                LogInfo("[Format] IsFormatSupported returned S_OK for " + std::string(target.name) + 
                                        " at " + std::to_string(targetRate) + " Hz (" + std::to_string(channelCount) + " ch), but trial Initialize failed: " + HresultToString(initHr));
                            }
                        }
                    }
                }
                if (formatFoundForRate) {
                    break;
                }
            }

            if (formatFoundForRate && selectedTarget) {
                // Try Event-driven mode first across duration candidates
                for (REFERENCE_TIME dur : eventDurationCandidates) {
                    result = this->InitializeAudioClientWithEvent(
                        dur,
                        targetRate,
                        (WAVEFORMATEX *) &wf
                    );

                    if (result == S_OK) {
                        initialized = true;
                        this->configuredSampleRate = targetRate;
                        LogInfo("[Init] IAudioClient initialized (Event-driven): " + std::to_string(targetRate) + " Hz, " +
                                std::string(selectedTarget->name) + " | Buffer: " + FormatHns(dur));
                        break;
                    }
                }

                // If Event-driven failed for all candidates, fall back to Polling mode
                if (!initialized) {
                    for (REFERENCE_TIME dur : durationCandidates) {
                        result = this->InitializeAudioClientPolling(
                            dur,
                            defaultPeriod,
                            (WAVEFORMATEX *) &wf
                        );

                        if (result == S_OK) {
                            initialized = true;
                            this->configuredSampleRate = targetRate;
                            LogInfo("[Init] IAudioClient initialized (Polling): " + std::to_string(targetRate) + " Hz, " +
                                    std::string(selectedTarget->name) + " | Buffer: " + FormatHns(dur) + ", Period: " + FormatHns(defaultPeriod));
                            break;
                        }
                    }
                }
            }

            if (initialized) {
                rateChanged = (cachedConfiguredRate != this->configuredSampleRate);
                break;
            }
        }
    }

    if (!initialized) {
        LogError("[Init] Failed to initialize IAudioClient with any target sample rate and format");
        return false;
    }

    if (rateChanged || cachedInputRate != (int)buffer->SampleRate() || cachedFormatType != this->targetFormatType || cachedConfiguredChannels != this->configuredChannels) {
        this->pausedUnplayedBuffer.clear();
        this->recentOutputBuffer.clear();
        this->stagingBuffer.clear();
    }

    if ((result = this->audioClient->GetBufferSize(&this->outputBufferFrames)) != S_OK) {
        return false;
    }

    this->latency = (float) outputBufferFrames / (float) this->configuredSampleRate;
    this->maxRecentBytes = (size_t)this->outputBufferFrames * this->waveFormat.Format.nBlockAlign * 2;
    if (this->maxRecentBytes > 0) {
        this->recentOutputBuffer.reserve(this->maxRecentBytes + (this->waveFormat.Format.nBlockAlign * 4096));
    }

    if ((result = this->audioClient->GetService(__uuidof(IAudioRenderClient), (void**) &this->renderClient)) != S_OK) {
        return false;
    }

    if ((result = this->audioClient->GetService(__uuidof(IAudioClock), (void**) &this->audioClock)) != S_OK) {
        return false;
    }

    // 1. Create or reset soxr resampler
    if (this->resampler) {
        soxr_delete((soxr_t)this->resampler);
        this->resampler = nullptr;
    }

    if (this->configuredSampleRate != buffer->SampleRate()) {
        soxr_io_spec_t io_spec = soxr_io_spec(SOXR_FLOAT32_I, SOXR_FLOAT32_I);
        
        // Build quality spec based on preset vs custom settings
        std::string preset = getPreferenceString<std::string>(prefs, PREF_SOXR_PRESET, "High (Default)");
        unsigned long recipe = SOXR_HQ;
        unsigned long flags = SOXR_HI_PREC_CLOCK;
        std::string debugQualityName = preset;

        if (preset == "Quick") {
            recipe = SOXR_QQ;
        }
        else if (preset == "Low") {
            recipe = SOXR_LQ;
        }
        else if (preset == "Medium") {
            recipe = SOXR_MQ;
        }
        else if (preset == "High (Default)") {
            recipe = SOXR_HQ;
        }
        else if (preset == "Very High") {
            recipe = SOXR_VHQ;
        }

        bool doublePrec = prefs ? prefs->GetBool(PREF_SOXR_CUSTOM_DOUBLE_PRECISION, false) : false;
        if (preset == "Custom") {
            if (doublePrec) {
                flags |= SOXR_DOUBLE_PRECISION;
            }
        }

        soxr_quality_spec_t q_spec = soxr_quality_spec(recipe, flags);

        if (preset == "Custom") {
            q_spec.precision = prefs ? (double)prefs->GetInt(PREF_SOXR_CUSTOM_PRECISION, 20) : 20.0;
            q_spec.phase_response = prefs ? prefs->GetDouble(PREF_SOXR_CUSTOM_PHASE, 50.0) : 50.0;
            q_spec.passband_end = prefs ? prefs->GetDouble(PREF_SOXR_CUSTOM_PASSBAND_END, 0.913) : 0.913;
            q_spec.stopband_begin = prefs ? prefs->GetDouble(PREF_SOXR_CUSTOM_STOPBAND_BEGIN, 1.0) : 1.0;

            char buf[256];
            sprintf_s(buf, "Custom (Precision: %.0f bits, Phase: %.1f%%, Passband End: %.3f, Stopband Begin: %.3f, DoublePrec: %s)",
                q_spec.precision, q_spec.phase_response, q_spec.passband_end, q_spec.stopband_begin,
                (doublePrec ? "Yes" : "No"));
            debugQualityName = buf;
        }
        soxr_error_t err;
        this->resampler = soxr_create(
            buffer->SampleRate(),
            this->configuredSampleRate,
            buffer->Channels(),
            &err,
            &io_spec,
            &q_spec,
            NULL
        );
        if (err) {
            LogError("[Resampler] Failed to create soxr resampler: " + std::string(soxr_strerror(err)));
            return false;
        }
        LogInfo("[Resampler] Created soxr resampler: " + std::to_string(buffer->SampleRate()) + 
                " Hz -> " + std::to_string(this->configuredSampleRate) + " Hz (Preset: " + debugQualityName + ")");

        // Pre-allocate the resample buffer to avoid heap allocations/zero-initialization overhead
        // in the real-time playback loop (Play()). We estimate the output size based on the resample ratio,
        // and add a generous safety margin (+ 256 frames).
        UINT32 inputFrames = buffer->Samples() / buffer->Channels();
        UINT32 expectedOutputFrames = (UINT32)((double)inputFrames * (double)this->configuredSampleRate / (double)buffer->SampleRate()) + 256;
        this->resampleBuffer.resize(expectedOutputFrames * buffer->Channels());
    }

    this->rate = buffer->SampleRate();
    this->configuredInputChannels = buffer->Channels();

    double headroomDb = 0.0;
    if (::prefs) {
        headroomDb = ::prefs->GetDouble(PREF_HEADROOM_DB, 0.0);
    }
    this->headroomMultiplier = (float)std::pow(10.0, headroomDb / 20.0);

    // 2. Instantiate and configure VST host BEFORE starting the hardware audio client.
    // Loading VST plugins, restoring plugin states, and configuring sample rate can take
    // hundreds of milliseconds or even seconds (especially on cold start). If audioClient
    // was already running, the hardware buffer would completely underflow during VST load,
    // causing severe audio dropouts, desynchronization, or slowed playback on the first track.
    bool vstEnabled = ::prefs && prefs->GetBool(PREF_VST_ENABLED, true);
    if (vstEnabled) {
        if (!this->vstChain) {
            std::string tomlPath = getVstConfigPath();
            LogInfo("[VST] Instantiating VstChain from " + tomlPath);
            this->vstChain = std::make_unique<VstChain>(tomlPath);
        }
        int activeBlockSize = 1024;
        if (::prefs) {
            std::string bsStr = getPreferenceString<std::string>(prefs, PREF_VST_BLOCK_SIZE, "1024");
            if (bsStr == "512") activeBlockSize = 512;
            else if (bsStr == "1024") activeBlockSize = 1024;
            else if (bsStr == "2048") activeBlockSize = 2048;
            else if (bsStr == "4096") activeBlockSize = 4096;
            else if (bsStr == "Passthrough") {
                UINT32 inputFrames = buffer->Samples() / buffer->Channels();
                if (this->configuredSampleRate != buffer->SampleRate()) {
                    activeBlockSize = (int)((double)inputFrames * (double)this->configuredSampleRate / (double)buffer->SampleRate());
                } else {
                    activeBlockSize = (int)inputFrames;
                }
            }
        }
        if (activeBlockSize <= 0) activeBlockSize = 1024;

        if (this->vstChain->GetCurrentSampleRate() != this->configuredSampleRate || 
            this->vstChain->GetCurrentBlockSize() != activeBlockSize) 
        {
            this->vstChain->SetSampleRateAndBlockSize(this->configuredSampleRate, activeBlockSize);
        }
    } else {
        if (this->vstChain) {
            this->vstChain.reset();
        }
    }

    // 3. Prefill initial silence packet before starting hardware stream in event mode.
    // Per Microsoft WASAPI specification, exclusive event-driven rendering streams MUST
    // prefill the buffer before calling IAudioClient::Start(), otherwise the hardware
    // loops uninitialized memory or fails to signal the event callback.
    if (this->hAudioEvent) {
        BYTE* pData = nullptr;
        if (SUCCEEDED(this->renderClient->GetBuffer(this->outputBufferFrames, &pData))) {
            ZeroMemory(pData, (size_t)this->outputBufferFrames * this->waveFormat.Format.nBlockAlign);
            this->renderClient->ReleaseBuffer(this->outputBufferFrames, 0);
            LogInfo("[Init] Prefilled initial silence packet (" + std::to_string(this->outputBufferFrames) + " frames)");
        }
    }

    if ((result = this->audioClient->Start()) != S_OK) {
        LogError("[Init] audioClient->Start failed: " + HresultToString(result));
        return false;
    }

    this->state = StatePlaying;
    this->SetVolume(this->volume);

    // 4. Write silence to let the DAC clock settle.
    // Rationale: When sample rates or formats change, the hardware DAC clock must re-lock to the new frequency.
    // If audio playback begins immediately, this re-locking process often produces an audible click, pop,
    // or brief hardware-induced stutter. Writing a short period of silence allows the DAC to stabilize.
    int settlingMs = ::prefs ? ::prefs->GetInt(PREF_DAC_SETTLING_MS, 0) : 0;
    if (settlingMs > 0 && rateChanged) {
        LogInfo("[DAC] Settling clock for " + std::to_string(settlingMs) + " ms at " + std::to_string(this->configuredSampleRate) + " Hz...");
        UINT32 silenceFramesNeeded = (UINT32)(this->configuredSampleRate * (settlingMs / 1000.0));
        UINT32 silenceFramesWritten = this->hAudioEvent ? this->outputBufferFrames : 0;

        if (this->hAudioEvent) {
            while (silenceFramesWritten < silenceFramesNeeded && this->state == StatePlaying) {
                DWORD waitRes = WaitForSingleObject(this->hAudioEvent, 200);
                if (waitRes != WAIT_OBJECT_0 || this->state != StatePlaying) {
                    break;
                }
                BYTE* data = nullptr;
                if (SUCCEEDED(this->renderClient->GetBuffer(this->outputBufferFrames, &data))) {
                    ZeroMemory(data, (size_t)this->outputBufferFrames * this->waveFormat.Format.nBlockAlign);
                    this->renderClient->ReleaseBuffer(this->outputBufferFrames, 0);
                    silenceFramesWritten += this->outputBufferFrames;
                } else {
                    break;
                }
            }
        } else {
            // Polling mode settling with timeout guard
            int maxIter = (settlingMs / 10) + 20;
            while (silenceFramesWritten < silenceFramesNeeded && --maxIter > 0 && this->state == StatePlaying) {
                UINT32 padding = 0;
                if (this->audioClient->GetCurrentPadding(&padding) == S_OK) {
                    UINT32 available = this->outputBufferFrames - padding;
                    if (available > 0) {
                        UINT32 toWrite = (std::min)(available, silenceFramesNeeded - silenceFramesWritten);
                        BYTE* data = nullptr;
                        if (this->renderClient->GetBuffer(toWrite, &data) == S_OK) {
                            ZeroMemory(data, (size_t)toWrite * this->waveFormat.Format.nBlockAlign);
                            this->renderClient->ReleaseBuffer(toWrite, 0);
                            silenceFramesWritten += toWrite;
                        }
                    }
                }
                Sleep(10);
            }
        }
        LogInfo("[DAC] Settling completed: wrote " + std::to_string(silenceFramesWritten) + " silence frames");
    }

    return true;
}
