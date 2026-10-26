#include "PresetManager.h"
#include <toml.hpp>
#include <nlohmann/json.hpp>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <expected>
#include <format>
#include <windows.h>

void LogError(const std::string& message);

namespace fs = std::filesystem;
using json = nlohmann::json;

PresetManager& PresetManager::Instance() {
    static PresetManager sInstance;
    return sInstance;
}

PresetManager::~PresetManager() {
    SaveSessionState();
}

static fs::path GetExecutableDir() {
    wchar_t buf[MAX_PATH];
    if (GetModuleFileNameW(nullptr, buf, MAX_PATH) > 0) {
        return fs::path(buf).parent_path();
    }
    return fs::current_path();
}

std::string PresetManager::GetSessionStateFilePath() const {
    char* appdata = nullptr;
    size_t len = 0;
    if (_dupenv_s(&appdata, &len, "APPDATA") == 0 && appdata != nullptr) {
        fs::path p = fs::path(appdata) / "sna-vst-rack";
        fs::create_directories(p);
        free(appdata);
        return (p / "session_state.json").string();
    }
    return "session_state.json";
}

std::string PresetManager::GetPresetsDirPath() const {
    auto exeDir = GetExecutableDir();
    std::vector<fs::path> candidates = {
        fs::current_path() / "presets",
        exeDir / "presets",
        exeDir / ".." / "presets",
        exeDir / ".." / ".." / ".." / ".." / ".." / "presets",
        exeDir / ".." / ".." / ".." / ".." / ".." / ".." / "presets"
    };
    for (const auto& c : candidates) {
        if (fs::exists(c)) return c.string();
    }

    char* appdata = nullptr;
    size_t len = 0;
    if (_dupenv_s(&appdata, &len, "APPDATA") == 0 && appdata != nullptr) {
        fs::path p = fs::path(appdata) / "sna-vst-rack" / "presets";
        fs::create_directories(p);
        free(appdata);
        return p.string();
    }
    return "presets";
}

std::string PresetManager::GetDefaultPresetPath() const {
    if (!sessionState.lastPresetPath.empty() && fs::exists(sessionState.lastPresetPath)) {
        return sessionState.lastPresetPath;
    }
    std::string presetsDir = GetPresetsDirPath();
    fs::path pIem = fs::path(presetsDir) / "iem_mastering.toml";
    if (fs::exists(pIem)) return pIem.string();
    fs::path pDef = fs::path(presetsDir) / "default.toml";
    if (fs::exists(pDef)) return pDef.string();
    return "";
}

void PresetManager::Initialize() {
    auto res = LoadSessionState();
    if (!res && fs::exists(GetSessionStateFilePath())) {
        LogError(std::format("Failed to load session state: {}", res.error()));
    }
    GetAvailablePresets();
}

std::expected<void, std::string> PresetManager::LoadSessionState() {
    std::string path = GetSessionStateFilePath();
    if (!fs::exists(path)) {
        return std::unexpected(std::format("Session state file does not exist: {}", path));
    }

    try {
        std::ifstream file(path);
        if (!file.is_open()) {
            return std::unexpected(std::format("Failed to open session state file: {}", path));
        }

        json j;
        file >> j;

        if (j.contains("last_preset")) sessionState.lastPresetPath = j["last_preset"].get<std::string>();
        if (j.contains("theme")) sessionState.theme = j["theme"].get<std::string>();
        if (j.contains("oversampling")) sessionState.oversampling = j["oversampling"].get<std::string>();
        if (j.contains("dac_device_id")) sessionState.dacDeviceId = j["dac_device_id"].get<std::string>();
        if (j.contains("dac_buffer_ms")) sessionState.dacBufferMs = j["dac_buffer_ms"].get<double>();
        if (j.contains("dac_settling_ms")) sessionState.dacSettlingMs = j["dac_settling_ms"].get<int>();
        if (j.contains("headroom_db")) sessionState.headroomDb = j["headroom_db"].get<double>();
        if (j.contains("yellow_threshold_db")) sessionState.yellowThresholdDb = j["yellow_threshold_db"].get<double>();
        if (j.contains("soxr_quality")) sessionState.soxrQuality = j["soxr_quality"].get<std::string>();
        if (j.contains("vst_block_size")) sessionState.vstBlockSize = j["vst_block_size"].get<int>();
        if (j.contains("pre_oversampling_count")) sessionState.preOversamplingCount = j["pre_oversampling_count"].get<int>();
        if (j.contains("pre_headroom_count")) sessionState.preHeadroomCount = j["pre_headroom_count"].get<int>();
        if (j.contains("deleted_presets") && j["deleted_presets"].is_array()) {
            sessionState.deletedPresets = j["deleted_presets"].get<std::vector<std::string>>();
        }
        if (j.contains("active_chain") && j["active_chain"].is_array()) {
            sessionState.hasActiveChain = true;
            sessionState.activeChain.clear();
            for (const auto& item : j["active_chain"]) {
                if (!item.is_object()) continue;
                PluginPresetConfig c;
                if (item.contains("path") && item["path"].is_string()) c.path = item["path"].get<std::string>();
                if (item.contains("preset") && item["preset"].is_string()) c.presetPath = item["preset"].get<std::string>();
                if (item.contains("preset_data") && item["preset_data"].is_string()) c.presetData = item["preset_data"].get<std::string>();
                if (item.contains("window_title") && item["window_title"].is_string()) c.windowTitle = item["window_title"].get<std::string>();
                if (item.contains("bypass") && item["bypass"].is_boolean()) c.bypass = item["bypass"].get<bool>();
                if (item.contains("autoload") && item["autoload"].is_boolean()) c.autoload = item["autoload"].get<bool>();
                if (item.contains("show_ui") && item["show_ui"].is_boolean()) c.showUi = item["show_ui"].get<bool>();
                if (!c.path.empty()) {
                    sessionState.activeChain.push_back(std::move(c));
                }
            }
        }

        if (j.contains("plugins") && j["plugins"].is_object()) {
            for (auto& [key, val] : j["plugins"].items()) {
                PluginRuntimeState st;
                st.path = key;
                if (val.contains("bypass")) st.bypass = val["bypass"].get<bool>();
                if (val.contains("show_ui")) st.showUi = val["show_ui"].get<bool>();
                if (val.contains("x")) st.windowX = val["x"].get<int>();
                if (val.contains("y")) st.windowY = val["y"].get<int>();
                if (val.contains("w")) st.windowW = val["w"].get<int>();
                if (val.contains("h")) st.windowH = val["h"].get<int>();
                sessionState.pluginStates[key] = st;
            }
        }
        return {};
    } catch (const std::exception& e) {
        return std::unexpected(std::format("Failed to parse session state: {}", e.what()));
    } catch (...) {
        return std::unexpected(std::format("Unknown error parsing session state: {}", path));
    }
}

void PresetManager::SaveSessionState() {
    std::string path = GetSessionStateFilePath();
    try {
        json j;
        j["last_preset"] = sessionState.lastPresetPath;
        j["theme"] = sessionState.theme;
        j["oversampling"] = sessionState.oversampling;
        j["dac_device_id"] = sessionState.dacDeviceId;
        j["dac_buffer_ms"] = sessionState.dacBufferMs;
        j["dac_settling_ms"] = sessionState.dacSettlingMs;
        j["headroom_db"] = sessionState.headroomDb;
        j["yellow_threshold_db"] = sessionState.yellowThresholdDb;
        j["soxr_quality"] = sessionState.soxrQuality;
        j["vst_block_size"] = sessionState.vstBlockSize;
        j["pre_oversampling_count"] = sessionState.preOversamplingCount;
        j["pre_headroom_count"] = sessionState.preHeadroomCount;
        j["deleted_presets"] = sessionState.deletedPresets;

        if (sessionState.hasActiveChain) {
            json chainArr = json::array();
            for (const auto& c : sessionState.activeChain) {
                json item;
                item["path"] = c.path;
                if (!c.presetPath.empty()) item["preset"] = c.presetPath;
                if (!c.presetData.empty()) item["preset_data"] = c.presetData;
                if (!c.windowTitle.empty()) item["window_title"] = c.windowTitle;
                item["bypass"] = c.bypass;
                item["autoload"] = c.autoload;
                item["show_ui"] = c.showUi;
                chainArr.push_back(std::move(item));
            }
            j["active_chain"] = std::move(chainArr);
        }

        json pluginsObj = json::object();
        for (const auto& [key, st] : sessionState.pluginStates) {
            json p;
            p["bypass"] = st.bypass;
            p["show_ui"] = st.showUi;
            p["x"] = st.windowX;
            p["y"] = st.windowY;
            p["w"] = st.windowW;
            p["h"] = st.windowH;
            pluginsObj[key] = p;
        }
        j["plugins"] = pluginsObj;

        std::ofstream file(path);
        if (file.is_open()) {
            file << j.dump(4);
        }
    } catch (...) {
        // Ignore file save failures
    }
}

static const std::string kB64Chars =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZ"
    "abcdefghijklmnopqrstuvwxyz"
    "0123456789+/";

std::string PresetManager::Base64Encode(const std::string& in) {
    std::string out;
    int val = 0, valb = -6;
    for (unsigned char c : in) {
        val = (val << 8) + c;
        valb += 8;
        while (valb >= 0) {
            out.push_back(kB64Chars[(val >> valb) & 0x3F]);
            valb -= 6;
        }
    }
    if (valb > -6) out.push_back(kB64Chars[((val << 8) >> (valb + 8)) & 0x3F]);
    while (out.size() % 4) out.push_back('=');
    return out;
}

std::string PresetManager::Base64Decode(const std::string& in) {
    std::string out;
    std::vector<int> T(256, -1);
    for (int i = 0; i < 64; i++) T[kB64Chars[i]] = i;

    int val = 0, valb = -8;
    for (unsigned char c : in) {
        if (T[c] == -1) break;
        val = (val << 6) + T[c];
        valb += 6;
        if (valb >= 0) {
            out.push_back(char((val >> valb) & 0xFF));
            valb -= 8;
        }
    }
    return out;
}

std::expected<RackPreset, std::string> PresetManager::LoadPreset(const std::string& path) {
    if (!fs::exists(path)) {
        return std::unexpected(std::format("Preset file does not exist: {}", path));
    }

    RackPreset preset;
    preset.filePath = path;

    try {
        auto tomlData = toml::parse_file(path);
        preset.name = tomlData["name"].value_or(fs::path(path).stem().string());
        preset.description = tomlData["description"].value_or("");
        preset.preOversamplingCount = static_cast<int>(tomlData["pre_oversampling_count"].value_or(0));
        preset.preHeadroomCount = static_cast<int>(tomlData["pre_headroom_count"].value_or(-1));
        preset.oversampling = tomlData["oversampling"].value_or("Max (Integer Scaling)");
        preset.headroomDb = tomlData["headroom_db"].value_or(0.0);
        preset.yellowThresholdDb = tomlData["yellow_threshold_db"].value_or(-6.0);

        auto chainArray = tomlData["chain"].as_array();
        if (chainArray) {
            for (const auto& elem : *chainArray) {
                const auto* tbl = elem.as_table();
                if (!tbl) continue;

                PluginPresetConfig p;
                p.path = (*tbl)["path"].value_or("");
                p.presetPath = (*tbl)["preset"].value_or("");
                p.presetData = (*tbl)["preset_data"].value_or("");
                p.windowTitle = (*tbl)["window_title"].value_or("");
                p.autoload = (*tbl)["autoload"].value_or(true);
                p.bypass = (*tbl)["bypass"].value_or(false);
                p.showUi = (*tbl)["show_ui"].value_or(false);

                if (!p.path.empty()) {
                    preset.plugins.push_back(p);
                }
            }
        }

        sessionState.lastPresetPath = path;
        return preset;
    } catch (const std::exception& e) {
        return std::unexpected(std::format("Error parsing TOML preset '{}': {}", path, e.what()));
    } catch (...) {
        return std::unexpected(std::format("Unknown error parsing TOML preset '{}'", path));
    }
}

static bool WritePresetFile(const std::string& targetPath, const std::string& name, const std::vector<PluginPresetConfig>& plugins, int preOversamplingCount, int preHeadroomCount, const std::string& oversampling, double headroomDb, double yellowThresholdDb) {
    try {
        std::ofstream file(targetPath);
        if (!file.is_open()) return false;

        file << "# sna-vst-rack Preset File\n";
        file << "name = \"" << name << "\"\n";
        file << "description = \"User saved preset\"\n";
        file << "pre_oversampling_count = " << preOversamplingCount << "\n";
        file << "pre_headroom_count = " << preHeadroomCount << "\n";
        file << "oversampling = \"" << oversampling << "\"\n";
        file << "headroom_db = " << headroomDb << "\n";
        file << "yellow_threshold_db = " << yellowThresholdDb << "\n\n";

        for (const auto& p : plugins) {
            file << "[[chain]]\n";
            file << "autoload = " << (p.autoload ? "true" : "false") << "\n";
            file << "bypass = " << (p.bypass ? "true" : "false") << "\n";
            file << "path = '" << p.path << "'\n";
            if (!p.presetPath.empty()) {
                file << "preset = '" << p.presetPath << "'\n";
            }
            if (!p.presetData.empty()) {
                file << "preset_data = '''\n" << p.presetData << "\n'''\n";
            }
            if (!p.windowTitle.empty()) {
                file << "window_title = '" << p.windowTitle << "'\n";
            }
            file << "show_ui = " << (p.showUi ? "true" : "false") << "\n\n";
        }
        return true;
    } catch (...) {
        return false;
    }
}

bool PresetManager::SaveCurrentAsPreset(const std::string& name, const std::vector<PluginPresetConfig>& plugins, int preOversamplingCount, int preHeadroomCount, const std::string& oversampling, double headroomDb, double yellowThresholdDb) {
    std::string safeName = name;
    if (safeName.empty()) safeName = "preset_custom";
    if (safeName.find(".toml") == std::string::npos) {
        safeName += ".toml";
    }

    // If saving a preset with a previously deleted name, remove from deletedPresets
    std::string stem = fs::path(safeName).stem().string();
    std::erase_if(sessionState.deletedPresets, [&](const std::string& d) {
        return _stricmp(d.c_str(), stem.c_str()) == 0 || _stricmp(d.c_str(), safeName.c_str()) == 0;
    });

    fs::path targetDir = GetPresetsDirPath();
    fs::create_directories(targetDir);
    fs::path targetPath = targetDir / safeName;

    if (WritePresetFile(targetPath.string(), name, plugins, preOversamplingCount, preHeadroomCount, oversampling, headroomDb, yellowThresholdDb)) {
        sessionState.lastPresetPath = targetPath.string();
        sessionState.preOversamplingCount = preOversamplingCount;
        sessionState.preHeadroomCount = preHeadroomCount;
        sessionState.oversampling = oversampling;
        sessionState.headroomDb = headroomDb;
        sessionState.yellowThresholdDb = yellowThresholdDb;
        SaveSessionState();
        return true;
    }
    return false;
}

bool PresetManager::OverwritePreset(const std::string& filePath, const std::string& name, const std::vector<PluginPresetConfig>& plugins, int preOversamplingCount, int preHeadroomCount, const std::string& oversampling, double headroomDb, double yellowThresholdDb) {
    if (filePath.empty()) return false;
    std::string finalName = name;
    if (finalName.empty()) {
        finalName = fs::path(filePath).stem().string();
    }
    if (WritePresetFile(filePath, finalName, plugins, preOversamplingCount, preHeadroomCount, oversampling, headroomDb, yellowThresholdDb)) {
        sessionState.lastPresetPath = filePath;
        sessionState.preOversamplingCount = preOversamplingCount;
        sessionState.preHeadroomCount = preHeadroomCount;
        sessionState.oversampling = oversampling;
        sessionState.headroomDb = headroomDb;
        sessionState.yellowThresholdDb = yellowThresholdDb;
        SaveSessionState();
        return true;
    }
    return false;
}

bool PresetManager::DeletePreset(const std::string& filePath) {
    if (filePath.empty()) return false;
    std::string filename = fs::path(filePath).filename().string();
    std::string stem = fs::path(filePath).stem().string();

    if (std::find(sessionState.deletedPresets.begin(), sessionState.deletedPresets.end(), stem) == sessionState.deletedPresets.end()) {
        sessionState.deletedPresets.push_back(stem);
    }
    if (std::find(sessionState.deletedPresets.begin(), sessionState.deletedPresets.end(), filename) == sessionState.deletedPresets.end()) {
        sessionState.deletedPresets.push_back(filename);
    }

    std::error_code ec;
    bool res = fs::remove(filePath, ec);

    auto exeDir = GetExecutableDir();
    std::vector<fs::path> candidateDirs = {
        fs::current_path() / "presets",
        exeDir / "presets",
        exeDir / ".." / "presets",
        exeDir / ".." / ".." / ".." / ".." / ".." / "presets",
        exeDir / ".." / ".." / ".." / ".." / ".." / ".." / "presets",
        fs::path(GetPresetsDirPath())
    };
    for (const auto& dir : candidateDirs) {
        fs::path p = dir / filename;
        if (fs::exists(p, ec)) {
            fs::remove(p, ec);
        }
    }

    if (sessionState.lastPresetPath == filePath) {
        sessionState.lastPresetPath = GetDefaultPresetPath();
    }
    SaveSessionState();
    return true;
}

std::generator<InstalledPluginInfo> PresetManager::EnumerateInstalledPlugins() {
    std::vector<fs::path> searchDirs;

    // 1. Program Files\Common Files\VST3
    char* progFiles = nullptr;
    size_t len = 0;
    if (_dupenv_s(&progFiles, &len, "ProgramFiles") == 0 && progFiles != nullptr) {
        searchDirs.push_back(fs::path(progFiles) / "Common Files" / "VST3");
        free(progFiles);
    }
    // 2. LocalAppData\Programs\Common\VST3
    char* localApp = nullptr;
    if (_dupenv_s(&localApp, &len, "LOCALAPPDATA") == 0 && localApp != nullptr) {
        searchDirs.push_back(fs::path(localApp) / "Programs" / "Common" / "VST3");
        free(localApp);
    }

    std::flat_set<std::string> seenPaths;
    for (const auto& baseDir : searchDirs) {
        std::error_code ec;
        if (!fs::exists(baseDir, ec) || !fs::is_directory(baseDir, ec)) continue;

        for (const auto& entry : fs::recursive_directory_iterator(baseDir, fs::directory_options::skip_permission_denied, ec)) {
            if (ec) break;
            const auto& p = entry.path();
            if (entry.is_regular_file(ec) && p.extension() == ".vst3") {
                std::string fullStr = p.string();
                if (seenPaths.insert(fullStr).second) {
                    co_yield InstalledPluginInfo{ p.stem().string(), fullStr };
                }
            } else if (entry.is_directory(ec) && p.extension() == ".vst3") {
                // Bundle style VST3 directory (e.g. Plugin.vst3/Contents/x86_64-win/Plugin.vst3)
                fs::path dllPath = p / "Contents" / "x86_64-win" / (p.stem().string() + ".vst3");
                std::string targetStr;
                if (fs::exists(dllPath, ec)) {
                    targetStr = dllPath.string();
                } else {
                    targetStr = p.string();
                }
                if (seenPaths.insert(targetStr).second) {
                    co_yield InstalledPluginInfo{ p.stem().string(), targetStr };
                }
            }
        }
    }
}

std::vector<InstalledPluginInfo> PresetManager::ScanInstalledPlugins() {
    std::vector<InstalledPluginInfo> found;
    for (auto&& info : EnumerateInstalledPlugins()) {
        found.push_back(std::move(info));
    }
    std::ranges::sort(found);
    return found;
}

void PresetManager::UpdatePluginWindowState(const std::string& path, int x, int y, int w, int h, bool showUi) {
    auto& st = sessionState.pluginStates[path];
    st.path = path;
    st.windowX = x;
    st.windowY = y;
    st.windowW = w;
    st.windowH = h;
    st.showUi = showUi;
    SaveSessionState();
}

void PresetManager::UpdatePluginBypass(const std::string& path, bool bypass) {
    auto& st = sessionState.pluginStates[path];
    st.path = path;
    st.bypass = bypass;
    SaveSessionState();
}

PluginRuntimeState PresetManager::GetPluginRuntimeState(const std::string& path) {
    auto it = sessionState.pluginStates.find(path);
    if (it != sessionState.pluginStates.end()) {
        return it->second;
    }
    PluginRuntimeState st;
    st.path = path;
    return st;
}

std::vector<RackPreset> PresetManager::GetAvailablePresets() {
    cachedPresets.clear();
    auto exeDir = GetExecutableDir();
    std::vector<fs::path> candidateDirs = {
        fs::current_path() / "presets",
        exeDir / "presets",
        exeDir / ".." / "presets",
        exeDir / ".." / ".." / ".." / ".." / ".." / "presets",
        exeDir / ".." / ".." / ".." / ".." / ".." / ".." / "presets",
        fs::path(GetPresetsDirPath())
    };

    // Deduplicate valid directories by canonical path
    std::vector<fs::path> uniqueDirs;
    for (const auto& dirPath : candidateDirs) {
        std::error_code ec;
        if (fs::exists(dirPath, ec) && fs::is_directory(dirPath, ec)) {
            fs::path canon = fs::canonical(dirPath, ec);
            if (!ec) {
                if (std::find(uniqueDirs.begin(), uniqueDirs.end(), canon) == uniqueDirs.end()) {
                    uniqueDirs.push_back(canon);
                }
            }
        }
    }

    std::vector<fs::path> checkedFilePaths;
    std::vector<std::string> seenPresetNames;

    // Also check APPDATA wasapiexclusive_vst.toml
    char* appdata = nullptr;
    size_t len = 0;
    if (_dupenv_s(&appdata, &len, "APPDATA") == 0 && appdata != nullptr) {
        fs::path mcToml = fs::path(appdata) / "musikcube" / "wasapiexclusive_vst.toml";
        std::error_code ec;
        if (fs::exists(mcToml, ec)) {
            bool isDel = false;
            for (const auto& d : sessionState.deletedPresets) {
                if (_stricmp(d.c_str(), "wasapiexclusive_vst") == 0 || _stricmp(d.c_str(), "wasapiexclusive_vst.toml") == 0) {
                    isDel = true;
                    break;
                }
            }
            if (!isDel) {
                fs::path canon = fs::canonical(mcToml, ec);
                if (!ec) {
                    checkedFilePaths.push_back(canon);
                    if (auto res = LoadPreset(canon.string()); res) {
                        RackPreset p = std::move(*res);
                        p.name = "wasapiexclusive_vst (Legacy Musikcube)";
                        seenPresetNames.push_back(p.name);
                        cachedPresets.push_back(std::move(p));
                    }
                }
            }
        }
        free(appdata);
    }

    for (const auto& dir : uniqueDirs) {
        std::error_code ec;
        for (const auto& entry : fs::directory_iterator(dir, ec)) {
            if (entry.is_regular_file(ec) && entry.path().extension() == ".toml") {
                std::string fname = entry.path().filename().string();
                std::string stem = entry.path().stem().string();
                bool isDel = false;
                for (const auto& d : sessionState.deletedPresets) {
                    if (_stricmp(d.c_str(), stem.c_str()) == 0 || _stricmp(d.c_str(), fname.c_str()) == 0) {
                        isDel = true;
                        break;
                    }
                }
                if (isDel) continue;

                fs::path canonFile = fs::canonical(entry.path(), ec);
                if (ec) canonFile = entry.path();

                if (std::find(checkedFilePaths.begin(), checkedFilePaths.end(), canonFile) == checkedFilePaths.end()) {
                    checkedFilePaths.push_back(canonFile);

                    if (auto res = LoadPreset(canonFile.string()); res && !res->name.empty()) {
                        RackPreset preset = std::move(*res);
                        bool nameDel = false;
                        for (const auto& d : sessionState.deletedPresets) {
                            if (_stricmp(d.c_str(), preset.name.c_str()) == 0) {
                                nameDel = true;
                                break;
                            }
                        }
                        if (nameDel) continue;

                        // Avoid duplicate preset names if copies exist under different directory structures
                        if (std::find(seenPresetNames.begin(), seenPresetNames.end(), preset.name) == seenPresetNames.end()) {
                            seenPresetNames.push_back(preset.name);
                            cachedPresets.push_back(std::move(preset));
                        }
                    }
                }
            }
        }
    }

    return cachedPresets;
}
