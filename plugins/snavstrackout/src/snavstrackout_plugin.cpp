#include <musikcore/sdk/constants.h>
#include <musikcore/sdk/IPlugin.h>
#include "SnaVstTrackOut.h"

class SnaVstTrackOutPlugin : public musik::core::sdk::IPlugin {
public:
    void Release() override { delete this; }
    const char* Name() override { return "SNA VST Rack Output (Shared Memory)"; }
    const char* Version() override { return MUSIKCUBE_VERSION_WITH_COMMIT_HASH; }
    const char* Author() override { return "ShinonomeNoAlice"; }
    const char* Guid() override { return "9a1e3b52-78d1-4ef4-9d51-c03bfe66a219"; }
    bool Configurable() override { return false; }
    void Configure() override { }
    void Reload() override { }
    int SdkVersion() override { return musik::core::sdk::SdkVersion; }
};

BOOL APIENTRY DllMain(HMODULE /*hModule*/, DWORD /*ul_reason_for_call*/, LPVOID /*lpReserved*/) {
    return TRUE;
}

extern "C" __declspec(dllexport) musik::core::sdk::IPlugin* GetPlugin() {
    return new SnaVstTrackOutPlugin();
}

extern "C" __declspec(dllexport) musik::core::sdk::IOutput* GetAudioOutput() {
    return new SnaVstTrackOut();
}
