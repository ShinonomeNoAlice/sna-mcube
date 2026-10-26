#pragma once

#include <string>
#include <vector>
#include <flat_map>
#include <flat_set>
#include <compare>
#include <generator>
#include <expected>

struct PluginPresetConfig {
    std::string path;
    std::string presetPath;
    std::string presetData; // Base64-encoded .vstpreset binary blob embedded in TOML
    std::string windowTitle;
    bool bypass = false;
    bool autoload = true;
    bool showUi = false;
};

struct RackPreset {
    std::string name;
    std::string description;
    std::string filePath;
    std::vector<PluginPresetConfig> plugins;
    int preOversamplingCount = 0; // Number of leading plugins running at input sample rate before SoXR
    int preHeadroomCount = -1;    // Index after which headroom is applied (-1 = before all post-oversampling plugins, or after N plugins)
    std::string oversampling = "Max (Integer Scaling)";
    double headroomDb = 0.0;
    double yellowThresholdDb = -6.0;
};

struct InstalledPluginInfo {
    std::string name;
    std::string path;
    auto operator<=>(const InstalledPluginInfo&) const = default;
};

struct PluginRuntimeState {
    std::string path;
    bool bypass = false;
    bool showUi = false;
    int windowX = 100;
    int windowY = 100;
    int windowW = 800;
    int windowH = 600;
};

struct SessionState {
    std::string lastPresetPath = "presets/iem_mastering.toml";
    std::string theme = "Catppuccin Mocha";
    std::string oversampling = "Max (Integer Scaling)";
    std::string dacDeviceId = "";
    double dacBufferMs = 20.0;
    int dacSettlingMs = 0;
    double headroomDb = 0.0;
    double yellowThresholdDb = -6.0;
    std::string soxrQuality = "Very High";
    int vstBlockSize = 1024;
    int preOversamplingCount = 0;
    int preHeadroomCount = -1;
    bool hasActiveChain = false;
    std::vector<PluginPresetConfig> activeChain;
    std::vector<std::string> deletedPresets;
    std::flat_map<std::string, PluginRuntimeState> pluginStates;
};

class PresetManager {
public:
    static PresetManager& Instance();

    void Initialize();
    std::expected<RackPreset, std::string> LoadPreset(const std::string& path);
    bool SaveCurrentAsPreset(const std::string& name, const std::vector<PluginPresetConfig>& plugins, int preOversamplingCount = 0, int preHeadroomCount = -1, const std::string& oversampling = "Max (Integer Scaling)", double headroomDb = 0.0, double yellowThresholdDb = -6.0);
    bool OverwritePreset(const std::string& filePath, const std::string& name, const std::vector<PluginPresetConfig>& plugins, int preOversamplingCount = 0, int preHeadroomCount = -1, const std::string& oversampling = "Max (Integer Scaling)", double headroomDb = 0.0, double yellowThresholdDb = -6.0);
    bool DeletePreset(const std::string& filePath);

    std::generator<InstalledPluginInfo> EnumerateInstalledPlugins();
    std::vector<InstalledPluginInfo> ScanInstalledPlugins();

    static std::string Base64Encode(const std::string& in);
    static std::string Base64Decode(const std::string& in);

    std::expected<void, std::string> LoadSessionState();
    void SaveSessionState();

    void UpdatePluginWindowState(const std::string& path, int x, int y, int w, int h, bool showUi);
    void UpdatePluginBypass(const std::string& path, bool bypass);
    PluginRuntimeState GetPluginRuntimeState(const std::string& path);

    std::vector<RackPreset> GetAvailablePresets();
    SessionState& GetSessionState() { return sessionState; }

    std::string GetDefaultPresetPath() const;

private:
    PresetManager() = default;
    ~PresetManager();

    std::string GetSessionStateFilePath() const;
    std::string GetPresetsDirPath() const;

    SessionState sessionState;
    std::vector<RackPreset> cachedPresets;
};
