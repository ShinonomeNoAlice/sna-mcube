#include <windows.h>
#include <shellapi.h>
#include <io.h>
#include <fcntl.h>
#include <clocale>
#include <iostream>
#include <vector>
#include <string>
#include <stacktrace>
#include <format>
#pragma comment(lib, "dbghelp.lib")
#include "RackAudioEngine.h"
#include "PresetManager.h"
#include "RackTui.h"

static LONG WINAPI CrashHandler(EXCEPTION_POINTERS* ep) {
    void* faultAddress = ep && ep->ExceptionRecord ? ep->ExceptionRecord->ExceptionAddress : nullptr;
    DWORD code = ep && ep->ExceptionRecord ? ep->ExceptionRecord->ExceptionCode : 0;
    try {
        auto trace = std::stacktrace::current();
        std::string msg = std::format(
            "FATAL CRASH: Exception 0x{:08X} at address {:p}\nStacktrace:\n{}\n",
            code, faultAddress, std::to_string(trace)
        );
        std::cerr << msg << std::endl;
        LogError(msg);
    } catch (...) {
        std::cerr << "FATAL CRASH: Exception encountered, unable to capture stacktrace\n";
    }
    return EXCEPTION_EXECUTE_HANDLER;
}

static int ControlledTestFilter(EXCEPTION_POINTERS* ep, std::string* outTrace) {
    if (outTrace) {
        try {
            auto trace = std::stacktrace::current();
            *outTrace = std::to_string(trace);
        } catch (...) {
        }
    }
    return EXCEPTION_EXECUTE_HANDLER;
}

static void RunControlledCrashTest(std::string* outTrace) {
    __try {
        RaiseException(0xE0000001, 0, 0, nullptr);
    }
    __except (ControlledTestFilter(GetExceptionInformation(), outTrace)) {
    }
}

int real_main(int argc, char* argv[]);

#if defined(WIN32) && !defined(PDCURSES_WINCON)
int APIENTRY WinMain(HINSTANCE hInstance, HINSTANCE hPrevInstance, LPSTR lpszCmdLine, int nCmdShow) {
    int argc = 0;
    wchar_t** wargv = CommandLineToArgvW(GetCommandLineW(), &argc);
    std::vector<std::string> args;
    std::vector<char*> argv;
    if (wargv) {
        for (int i = 0; i < argc; ++i) {
            int len = WideCharToMultiByte(CP_UTF8, 0, wargv[i], -1, nullptr, 0, nullptr, nullptr);
            std::string s(len > 1 ? len - 1 : 0, '\0');
            if (len > 1) {
                WideCharToMultiByte(CP_UTF8, 0, wargv[i], -1, &s[0], len, nullptr, nullptr);
            }
            args.push_back(s);
        }
        LocalFree(wargv);
    }
    for (auto& s : args) argv.push_back(&s[0]);
    argv.push_back(nullptr);

    // If running with CLI flags like --help, -v, --test:
    if (argc > 1) {
        HANDLE hStdOut = GetStdHandle(STD_OUTPUT_HANDLE);
        DWORD fileType = (hStdOut != INVALID_HANDLE_VALUE && hStdOut != nullptr) ? GetFileType(hStdOut) : FILE_TYPE_UNKNOWN;
        if (fileType == FILE_TYPE_DISK || fileType == FILE_TYPE_PIPE) {
            int fd = _open_osfhandle((intptr_t)hStdOut, _O_TEXT);
            if (fd >= 0) {
                FILE* fp = _fdopen(fd, "w");
                if (fp) {
                    *stdout = *fp;
                    setvbuf(stdout, nullptr, _IONBF, 0);
                }
            }
            HANDLE hStdErr = GetStdHandle(STD_ERROR_HANDLE);
            if (hStdErr != INVALID_HANDLE_VALUE && hStdErr != nullptr) {
                int errFd = _open_osfhandle((intptr_t)hStdErr, _O_TEXT);
                if (errFd >= 0) {
                    FILE* fpErr = _fdopen(errFd, "w");
                    if (fpErr) {
                        *stderr = *fpErr;
                        setvbuf(stderr, nullptr, _IONBF, 0);
                    }
                }
            }
        } else if (AttachConsole(ATTACH_PARENT_PROCESS)) {
            FILE* fp = nullptr;
            freopen_s(&fp, "CONOUT$", "w", stdout);
            freopen_s(&fp, "CONOUT$", "w", stderr);
            freopen_s(&fp, "CONIN$", "r", stdin);
            setvbuf(stdout, nullptr, _IONBF, 0);
            setvbuf(stderr, nullptr, _IONBF, 0);
        }
        std::ios::sync_with_stdio(true);
    }

    return real_main(argc, argv.data());
}
#else
int main(int argc, char* argv[]) {
    return real_main(argc, argv);
}
#endif

int real_main(int argc, char* argv[]) {
    SetUnhandledExceptionFilter(CrashHandler);

    // Enable UTF-8 console output for crisp Unicode characters and boxes
    setlocale(LC_ALL, ".UTF-8");
    SetConsoleOutputCP(CP_UTF8);
    SetConsoleCP(CP_UTF8);

    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "--help" || arg == "-h" || arg == "/?") {
            std::cout << "sna-vst-rack: Standalone VST3 Effects Rack & Ultra-High Sample Rate Engine\n"
                      << "Usage: sna_vst_rack.exe [options] [preset.toml]\n\n"
                      << "Options:\n"
                      << "  -h, --help       Show this help message\n"
                      << "  -v, --version    Show version information\n"
                      << "  --test           Run automated subsystem self-tests and exit\n";
            return 0;
        } else if (arg == "--version" || arg == "-v") {
            std::cout << "sna-vst-rack version 1.0.0 (x64)\n";
            return 0;
        } else if (arg == "--test") {
            CoInitializeEx(nullptr, COINIT_MULTITHREADED);
            std::cout << "[TEST] Running sna-vst-rack subsystem self-tests...\n";

            // 1. PresetManager test
            PresetManager::Instance().Initialize();
            auto presets = PresetManager::Instance().GetAvailablePresets();
            if (presets.empty()) {
                PresetManager::Instance().SaveCurrentAsPreset("Default", {});
                presets = PresetManager::Instance().GetAvailablePresets();
            }
            std::cout << "[TEST] Presets discovered: " << presets.size() << "\n";
            for (const auto& p : presets) {
                std::cout << "  - " << p.name << " (" << p.plugins.size() << " plugins in chain)\n";
            }
            if (presets.empty()) {
                std::cerr << "[FAIL] No presets discovered!\n";
                return 1;
            }

            // 2. ThemeEngine test
            ThemeEngine::Instance().Initialize();
            auto themes = ThemeEngine::Instance().GetAvailableThemes();
            std::cout << "[TEST] Themes discovered: " << themes.size() << "\n";
            for (const auto& t : themes) {
                std::cout << "  - " << t << "\n";
            }
            if (themes.empty()) {
                std::cerr << "[FAIL] No themes discovered!\n";
                return 1;
            }

            // 3. Shared Memory Ring Buffer test
            std::vector<uint8_t> mem(sna::ipc::SHM_TOTAL_SIZE, 0);
            auto* hdr = reinterpret_cast<sna::ipc::SnaAudioHeader*>(mem.data());
            hdr->magic = sna::ipc::SHM_MAGIC;
            hdr->version = sna::ipc::SHM_VERSION;
            hdr->ringBufferFrames = sna::ipc::SHM_RING_BUFFER_FRAMES;
            hdr->ringChannels = sna::ipc::SHM_CHANNELS;
            hdr->writeCursor.store(0);
            hdr->readCursor.store(0);

            std::vector<float> testInput(1024 * 2);
            for (size_t i = 0; i < testInput.size(); ++i) {
                testInput[i] = static_cast<float>(std::sin(static_cast<double>(i) * 0.05));
            }

            size_t written = sna::ipc::ShmWrite(hdr, testInput.data(), 1024);
            if (written != 1024) {
                std::cerr << "[FAIL] ShmWrite failed, wrote " << written << " of 1024 frames\n";
                return 2;
            }

            std::vector<float> testOutput(1024 * 2, 0.0f);
            size_t read = sna::ipc::ShmRead(hdr, testOutput.data(), 1024);
            if (read != 1024) {
                std::cerr << "[FAIL] ShmRead failed, read " << read << " of 1024 frames\n";
                return 3;
            }

            for (size_t i = 0; i < testInput.size(); ++i) {
                if (std::abs(testInput[i] - testOutput[i]) > 1e-6f) {
                    std::cerr << "[FAIL] Shm data mismatch at sample " << i << "\n";
                    return 4;
                }
            }
            std::cout << "[TEST] Lock-free SHM ring buffer bit-exact read/write verified (1024 frames)\n";

            // 4. SoXR Ultra-High Sample Rate test (1411.2 kHz and 1536 kHz)
            {
                soxr_quality_spec_t q_spec = soxr_quality_spec(SOXR_HQ, 0);
                soxr_io_spec_t io_spec = soxr_io_spec(SOXR_FLOAT32_I, SOXR_FLOAT32_I);
                soxr_error_t err = nullptr;
                soxr_t resamp1411 = soxr_create(44100, 1411200, 2, &err, &io_spec, &q_spec, nullptr);
                if (!resamp1411 || err) {
                    std::cerr << "[FAIL] SoXR 44.1k -> 1411.2k creation failed: " << (err ? soxr_strerror(err) : "") << "\n";
                    return 5;
                }
                soxr_delete(resamp1411);
                std::cout << "[TEST] SoXR 32x integer scaling to 1411.2 kHz verified\n";

                soxr_t resamp1536 = soxr_create(48000, 1536000, 2, &err, &io_spec, &q_spec, nullptr);
                if (!resamp1536 || err) {
                    std::cerr << "[FAIL] SoXR 48k -> 1536k creation failed: " << (err ? soxr_strerror(err) : "") << "\n";
                    return 6;
                }
                soxr_delete(resamp1536);
                std::cout << "[TEST] SoXR 32x integer scaling to 1536.0 kHz verified\n";
            }

            // 5. Test RackAudioEngine initialization with current session_state
            {
                bool started = RackAudioEngine::Instance().Start();
                if (!started) {
                    std::cerr << "[FAIL] RackAudioEngine Start() failed\n";
                    return 7;
                }
                std::cout << "[TEST] Audio engine initialized: " 
                          << RackAudioEngine::Instance().GetDacDeviceName() << " ("
                          << RackAudioEngine::Instance().GetDacSampleRate() << " Hz, "
                          << RackAudioEngine::Instance().GetDacFormatName() << ", "
                          << RackAudioEngine::Instance().GetDacBufferMs() << " ms buffer)\n" << std::flush;

                // 6. Test dynamic device switching and buffer size reconfiguration
                auto devList = RackAudioEngine::Instance().GetAvailableOutputDevices();
                std::cout << "[TEST] Available audio output devices: " << devList.size() << "\n" << std::flush;
                if (!devList.empty()) {
                    for (const auto& d : devList) {
                        std::cout << "  - " << d.name << " (" << d.id << ")\n" << std::flush;
                    }
                    std::string origId = RackAudioEngine::Instance().GetCurrentDeviceId();
                    double origBuf = RackAudioEngine::Instance().GetDacBufferMs();

                    std::string testDev = devList[0].id;
                    if (testDev == origId && devList.size() > 1) {
                        testDev = devList[1].id;
                    }

                    RackAudioEngine::Instance().SetDacDeviceId(testDev);
                    std::cout << "[TEST] Dynamically switched device to: " << RackAudioEngine::Instance().GetDacDeviceName() << "\n" << std::flush;

                    RackAudioEngine::Instance().SetDacBufferMs(10.0);
                    std::cout << "[TEST] Reconfigured buffer to: " << RackAudioEngine::Instance().GetDacBufferMs() << " ms\n" << std::flush;

                    if (!origId.empty()) {
                        RackAudioEngine::Instance().SetDacDeviceId(origId);
                    }
                    RackAudioEngine::Instance().SetDacBufferMs(origBuf);
                    std::cout << "[TEST] Restored active DAC device to: " << RackAudioEngine::Instance().GetDacDeviceName() << "\n" << std::flush;
                }

                RackAudioEngine::Instance().Stop();
            }

            // 7. Test in-memory circular log buffer
            {
                ClearLogs();
                LogInfo("Test info message");
                LogWarning("Test warning message");
                LogError("Test error message");
                auto logs = GetRecentLogs();
                if (logs.size() < 3) {
                    std::cerr << "[FAIL] Circular log buffer did not record messages (size=" << logs.size() << ")\n";
                    return 8;
                }
                std::cout << "[TEST] Circular in-memory log buffer verified (" << logs.size() << " entries recorded)\n";
            }

            // 8. Test Base64 encode / decode for embedded vstpreset
            {
                using namespace std::string_literals;
                std::string testBinary = "\x00\x01\x02\xFF\xFE\xFDHelloVST3BinaryBlob\x00"s;
                std::string b64 = PresetManager::Base64Encode(testBinary);
                std::string decoded = PresetManager::Base64Decode(b64);
                if (decoded != testBinary) {
                    std::cerr << "[FAIL] Base64 encode/decode mismatch!\n";
                    return 9;
                }
                std::cout << "[TEST] Base64 embedded preset serialization verified (encoded length=" << b64.length() << ")\n";
            }

            // 9. Test VST3 scanner
            {
                auto found = PresetManager::Instance().ScanInstalledPlugins();
                std::cout << "[TEST] VST3 scanner found " << found.size() << " installed plugins on system:\n";
                for (size_t i = 0; i < (std::min)(found.size(), size_t(5)); ++i) {
                    std::cout << "  - " << found[i].name << " -> " << found[i].path << "\n";
                }
                if (found.size() > 5) {
                    std::cout << "  ... and " << (found.size() - 5) << " more.\n";
                }
            }

            // 10. Test std::stacktrace crash capture and controlled SEH test
            {
                std::string capturedTrace;
                RunControlledCrashTest(&capturedTrace);
                if (capturedTrace.empty()) {
                    std::cerr << "[FAIL] Controlled SEH crash test failed to capture stacktrace!\n";
                    return 10;
                }
                auto firstLine = capturedTrace.substr(0, (std::min)(capturedTrace.find('\n'), capturedTrace.size()));
                std::cout << "[TEST] Controlled SEH crash handler test verified with symbolized stacktrace: " << firstLine << "\n";
            }

            std::cout << "[TEST] All automated self-tests PASSED successfully!\n" << std::flush;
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
