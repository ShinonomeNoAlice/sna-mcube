#include <musikcore/sdk/constants.h>
#include <musikcore/sdk/IPlugin.h>
#include <musikcore/sdk/IPlaybackRemote.h>
#include <musikcore/sdk/IPlaybackService.h>
#include <plugins/common/shm_protocol.h>
#include <windows.h>
#include <atomic>
#include <cmath>
#include <fstream>
#include <filesystem>
#include <cctype>
#include <string>

static HHOOK g_hook = nullptr;
static HMODULE g_hModule = nullptr;
static musik::core::sdk::IPlaybackService* g_playback = nullptr;
static std::atomic<int> g_consecutiveStops{0};
static char g_stopChar = 'X';
static bool g_stopNeedCtrl = true;
static bool g_stopNeedAlt = false;
static bool g_swallowingMediaKey = false;

static void LoadStopHotkey() {
    char* appdata = nullptr;
    size_t len = 0;
    if (_dupenv_s(&appdata, &len, "APPDATA") == 0 && appdata != nullptr) {
        std::filesystem::path p = std::filesystem::path(appdata) / "musikcube" / "hotkeys.json";
        std::ifstream ifs(p);
        if (ifs.is_open()) {
            std::string content((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
            size_t pos = content.find("\"playback_stop\"");
            if (pos != std::string::npos) {
                size_t colon = content.find(':', pos);
                if (colon != std::string::npos) {
                    size_t q1 = content.find('\"', colon);
                    if (q1 != std::string::npos) {
                        size_t q2 = content.find('\"', q1 + 1);
                        if (q2 != std::string::npos) {
                            std::string val = content.substr(q1 + 1, q2 - q1 - 1);
                            if (val.size() >= 2 && val[0] == '^') {
                                g_stopNeedCtrl = true;
                                g_stopNeedAlt = false;
                                g_stopChar = static_cast<char>(toupper(static_cast<unsigned char>(val[1])));
                            } else if (val.size() >= 3 && (val.substr(0, 2) == "M-" || val.substr(0, 2) == "m-")) {
                                g_stopNeedCtrl = false;
                                g_stopNeedAlt = true;
                                g_stopChar = static_cast<char>(toupper(static_cast<unsigned char>(val[2])));
                            }
                        }
                    }
                }
            }
        }
        free(appdata);
    }
}

static void SignalShmReleaseLock() {
    HANDLE hMap = OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, sna::ipc::SHM_MAP_NAME);
    if (hMap) {
        void* view = MapViewOfFile(hMap, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(sna::ipc::SnaAudioHeader));
        if (view) {
            auto* h = reinterpret_cast<sna::ipc::SnaAudioHeader*>(view);
            if (h->magic == sna::ipc::SHM_MAGIC && h->rackRunning.load(std::memory_order_acquire)) {
                h->transportState.store(sna::ipc::to_underlying(sna::ipc::TransportState::PausedReleaseLock), std::memory_order_release);
                HANDLE hAudioReady = OpenEventW(EVENT_MODIFY_STATE, FALSE, sna::ipc::SHM_EVENT_AUDIO_READY);
                if (hAudioReady) {
                    SetEvent(hAudioReady);
                    CloseHandle(hAudioReady);
                }
            }
            UnmapViewOfFile(view);
        }
        CloseHandle(hMap);
    }
}

static void HandleTwoStepStop() {
    if (!g_playback) return;
    int stops = g_consecutiveStops.load();
    if (stops == 0) {
        // ── Stop (1st time): Pause and release WASAPI EM lock (preserving position & queue) ──
        g_consecutiveStops.store(1);
        SignalShmReleaseLock();
        auto state = g_playback->GetPlaybackState();
        if (state == musik::core::sdk::PlaybackState::Playing) {
            g_playback->PauseOrResume();
        }
    } else {
        // ── Stop (2nd time in a row): Actual stop / reset ──────────────────────
        g_consecutiveStops.store(0);
        g_playback->Stop();
    }
}

static LRESULT CALLBACK LowLevelKeyboardProc(int code, WPARAM wParam, LPARAM lParam) {
    if (code == HC_ACTION && g_playback) {
        KBDLLHOOKSTRUCT* p = reinterpret_cast<KBDLLHOOKSTRUCT*>(lParam);
        bool isKeyDown = (wParam == WM_KEYDOWN || wParam == WM_SYSKEYDOWN);
        bool isKeyUp = (wParam == WM_KEYUP || wParam == WM_SYSKEYUP);

        bool isMediaKey = (p->vkCode == VK_MEDIA_PLAY_PAUSE ||
                           p->vkCode == VK_MEDIA_STOP ||
                           p->vkCode == VK_MEDIA_NEXT_TRACK ||
                           p->vkCode == VK_MEDIA_PREV_TRACK);

        // ── Swallowing keyup corresponding to a swallowed keydown ───────────
        if (isKeyUp && isMediaKey && g_swallowingMediaKey) {
            g_swallowingMediaKey = false;
            return 1;
        }

        if (isKeyDown) {
            bool shift = (GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0;
            bool ctrl = (GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0;
            bool alt = (GetAsyncKeyState(VK_MENU) & 0x8000) != 0;

            // ── Hardware media control buttons (global) ─────────────────────
            if (isMediaKey) {
                if (shift) {
                    // Shift held: Swallow from Windows, control musikcube
                    g_swallowingMediaKey = true;
                    switch (p->vkCode) {
                        case VK_MEDIA_PLAY_PAUSE:
                            g_playback->PauseOrResume();
                            return 1;
                        case VK_MEDIA_STOP:
                            HandleTwoStepStop();
                            return 1;
                        case VK_MEDIA_NEXT_TRACK:
                            g_playback->Next();
                            return 1;
                        case VK_MEDIA_PREV_TRACK:
                            g_playback->Previous();
                            return 1;
                    }
                } else {
                    // Non-Shifted media key: Pass directly to Windows (leaves them away from musikcube)
                    g_swallowingMediaKey = false;
                    return CallNextHookEx(g_hook, code, wParam, lParam);
                }
            }

            // ── In-window Stop hotkey (e.g. Ctrl+X) when focused in musikcube ────
            HWND fg = GetForegroundWindow();
            DWORD pid = 0;
            GetWindowThreadProcessId(fg, &pid);
            if (pid == GetCurrentProcessId()) {
                bool matchesCtrl = (!g_stopNeedCtrl && !ctrl) || (g_stopNeedCtrl && ctrl);
                bool matchesAlt = (!g_stopNeedAlt && !alt) || (g_stopNeedAlt && alt);
                DWORD targetVk = static_cast<DWORD>(toupper(static_cast<unsigned char>(g_stopChar)));

                if (matchesCtrl && matchesAlt && !shift && p->vkCode == targetVk) {
                    HandleTwoStepStop();
                    return 1; // Intercept and swallow
                }
            }

            // ── Traditional Ctrl+Alt hotkeys from upstream (optional fallback) ──
            short rctrl = GetAsyncKeyState(VK_RCONTROL) & 0x8000;
            short ralt = GetAsyncKeyState(VK_RMENU) & 0x8000;
            if (rctrl && ralt) {
                switch (p->vkCode) {
                    case VK_F1:
                        g_playback->PauseOrResume();
                        return 1;
                    case VK_F2:
                        HandleTwoStepStop();
                        return 1;
                    case VK_F3:
                    case 'J':
                    case 'j':
                        g_playback->Previous();
                        return 1;
                    case VK_F4:
                    case 'L':
                    case 'l':
                        g_playback->Next();
                        return 1;
                    case VK_F5:
                    case 'K':
                    case 'k': {
                        double delta = std::round(g_playback->GetVolume() * 100.0) > 10.0 ? 0.05 : 0.01;
                        g_playback->SetVolume(g_playback->GetVolume() - delta);
                        return 1;
                    }
                    case VK_F6:
                    case 'I':
                    case 'i': {
                        double delta = std::round(g_playback->GetVolume() * 100.0) >= 10.0 ? 0.05 : 0.01;
                        g_playback->SetVolume(g_playback->GetVolume() + delta);
                        return 1;
                    }
                    case VK_F7:
                    case 'M':
                    case 'm':
                        g_playback->ToggleMute();
                        return 1;
                    case VK_F8:
                        g_playback->ToggleShuffle();
                        return 1;
                }
            }
        }
    }
    return CallNextHookEx(g_hook, code, wParam, lParam);
}

static void installHook() {
    if (!g_hook && g_hModule) {
        g_hook = SetWindowsHookExW(WH_KEYBOARD_LL, LowLevelKeyboardProc, g_hModule, 0);
    }
}

static void removeHook() {
    if (g_hook) {
        UnhookWindowsHookEx(g_hook);
        g_hook = nullptr;
    }
}

class SnaGlobalHotkeysPlugin :
    public musik::core::sdk::IPlugin,
    public musik::core::sdk::IPlaybackRemote
{
public:
    void Release() override {}
    const char* Name() override { return "sna-globalhotkeys"; }
    const char* Version() override { return MUSIKCUBE_VERSION_WITH_COMMIT_HASH; }
    const char* Author() override { return "ShinonomeNoAlice"; }
    const char* Guid() override { return "f7491d90-3bca-4972-881b-53c072e2930a"; }
    bool Configurable() override { return false; }
    void Configure() override { }
    void Reload() override { }
    int SdkVersion() override { return musik::core::sdk::SdkVersion; }

    /* IPlaybackRemote */
    void SetPlaybackService(musik::core::sdk::IPlaybackService* playback) override {
        g_playback = playback;
        if (playback) {
            LoadStopHotkey();
            installHook();
        } else {
            removeHook();
        }
    }

    void OnTrackChanged(musik::core::sdk::ITrack* /*track*/) override {
        g_consecutiveStops.store(0);
    }

    void OnPlaybackStateChanged(musik::core::sdk::PlaybackState state) override {
        if (state == musik::core::sdk::PlaybackState::Playing ||
            state == musik::core::sdk::PlaybackState::Stopped) {
            g_consecutiveStops.store(0);
        }
    }

    void OnPlaybackTimeChanged(double /*time*/) override {}
    void OnVolumeChanged(double /*volume*/) override {}
    void OnModeChanged(musik::core::sdk::RepeatMode /*repeatMode*/, bool /*shuffled*/) override {}
    void OnPlayQueueChanged() override {}
};

static SnaGlobalHotkeysPlugin g_plugin;

BOOL APIENTRY DllMain(HMODULE hModule, DWORD ul_reason_for_call, LPVOID /*lpReserved*/) {
    if (ul_reason_for_call == DLL_PROCESS_ATTACH) {
        g_hModule = hModule;
    } else if (ul_reason_for_call == DLL_PROCESS_DETACH) {
        removeHook();
        g_hModule = nullptr;
    }
    return TRUE;
}

extern "C" __declspec(dllexport) musik::core::sdk::IPlugin* GetPlugin() {
    return &g_plugin;
}

extern "C" __declspec(dllexport) musik::core::sdk::IPlaybackRemote* GetPlaybackRemote() {
    return &g_plugin;
}
