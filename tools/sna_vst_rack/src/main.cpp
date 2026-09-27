#include <windows.h>
#include <iostream>
#include "RackAudioEngine.h"
#include "PresetManager.h"
#include "RackTui.h"

int main(int argc, char* argv[]) {
    // Enable UTF-8 console output for crisp Unicode characters and boxes
    SetConsoleOutputCP(CP_UTF8);
    SetConsoleCP(CP_UTF8);

    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "--help" || arg == "-h" || arg == "/?") {
            std::cout << "sna-vst-rack: Standalone VST3 Effects Rack & Ultra-High Sample Rate Engine\n"
                      << "Usage: sna_vst_rack.exe [options] [preset.toml]\n\n"
                      << "Options:\n"
                      << "  -h, --help       Show this help message\n"
                      << "  -v, --version    Show version information\n";
            return 0;
        } else if (arg == "--version" || arg == "-v") {
            std::cout << "sna-vst-rack version 1.0.0 (x64)\n";
            return 0;
        }
    }

    CoInitializeEx(nullptr, COINIT_MULTITHREADED);

    PresetManager::Instance().Initialize();

    if (argc > 1 && argv[1] != nullptr && argv[1][0] != '-') {
        PresetManager::Instance().GetSessionState().lastPresetPath = argv[1];
    }

    if (!RackAudioEngine::Instance().Start()) {
        std::cerr << "Failed to start RackAudioEngine.\n";
    }

    RackTui::Instance().Initialize();
    RackTui::Instance().Run();

    RackTui::Instance().Shutdown();
    RackAudioEngine::Instance().Stop();
    PresetManager::Instance().SaveSessionState();

    CoUninitialize();
    return 0;
}
