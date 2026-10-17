#include <musikcore/sdk/constants.h>
#include <musikcore/sdk/IPlugin.h>
#include "SnaVstTrackOut.h"

class SnaVstTrackOutPlugin : public musik::core::sdk::IPlugin {
public:
    void Release() override { delete this; }
    const char* Name() override { return "SNA VST Rack (Shared Memory)"; }
    const char* Version() override { return MUSIKCUBE_VERSION_WITH_COMMIT_HASH; }
    const char* Author() override { return "ShinonomeNoAlice"; }
    const char* Guid() override { return "9a1e3b52-78d1-4ef4-9d51-c03bfe66a219"; }
    bool Configurable() override { return false; }
    void Configure() override { }
    void Reload() override { }
    int SdkVersion() override { return musik::core::sdk::SdkVersion; }
};

static HMODULE g_hModule = nullptr;

BOOL APIENTRY DllMain(HMODULE hModule, DWORD ul_reason_for_call, LPVOID /*lpReserved*/) {
    if (ul_reason_for_call == DLL_PROCESS_ATTACH) {
        g_hModule = hModule;
    } else if (ul_reason_for_call == DLL_PROCESS_DETACH) {
        HANDLE hMap = OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, sna::ipc::SHM_MAP_NAME);
        if (hMap) {
            void* view = MapViewOfFile(hMap, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(sna::ipc::SnaAudioHeader));
            if (view) {
                auto* h = reinterpret_cast<sna::ipc::SnaAudioHeader*>(view);
                if (h->magic == sna::ipc::SHM_MAGIC) {
                    if (h->clientPid.load(std::memory_order_relaxed) == GetCurrentProcessId()) {
                        h->clientConnected.store(0, std::memory_order_release);
                        h->clientPid.store(0, std::memory_order_release);
                        h->transportState.store(sna::ipc::to_underlying(sna::ipc::TransportState::Stopped), std::memory_order_release);
                    }
                }
                UnmapViewOfFile(view);
            }
            CloseHandle(hMap);
        }
    }
    return TRUE;
}

extern "C" __declspec(dllexport) musik::core::sdk::IPlugin* GetPlugin() {
    HANDLE hMap = OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, sna::ipc::SHM_MAP_NAME);
    if (hMap) {
        void* view = MapViewOfFile(hMap, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(sna::ipc::SnaAudioHeader));
        if (view) {
            auto* h = reinterpret_cast<sna::ipc::SnaAudioHeader*>(view);
            if (h->magic == sna::ipc::SHM_MAGIC) {
                h->clientPid.store(GetCurrentProcessId(), std::memory_order_release);
                h->clientHeartbeatMs.store(GetTickCount64(), std::memory_order_release);
                h->clientConnected.store(1, std::memory_order_release);
            }
            UnmapViewOfFile(view);
        }
        CloseHandle(hMap);
    }
    return new SnaVstTrackOutPlugin();
}

extern "C" __declspec(dllexport) musik::core::sdk::IOutput* GetAudioOutput() {
    return new SnaVstTrackOut();
}
