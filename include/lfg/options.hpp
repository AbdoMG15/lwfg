#pragma once

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>

namespace lfg {

inline constexpr int kMaxMultiplier = 20;
inline constexpr int kMaxTargetFps = 1000;

struct Options {
    bool validation = false;          // --validation     : enable the Khronos validation layer
    bool nvidia = false;              // --nvidia         : run on the NVIDIA GPU (experimental cross-GPU capture)
    int gpuIndex = -1;                // --gpu N          : select GPU index N (0, 1, ...; -1 = auto)
    bool monitorCapture = false;      // --monitor        : capture a whole monitor instead of one window
    int displayIndex = -1;            // --display N      : force overlay onto monitor index N (-1 = auto)
    int multiplier = 2;               // --multiplier N   : fixed frame generation multiplier (2..20)
    bool adaptive = false;            // --adaptive       : adaptive frame generation mode (aims for targetFps)
    int targetFps = 0;                // --target-fps N   : target FPS in adaptive mode (0 = auto-match monitor Hz or 120, max 1000)
    int flowScale = 100;              // --flow-scale N   : optical flow resolution scale % (25..100, default 100)
    bool performanceMode = false;     // --performance    : LSFG Performance Mode (lighter shader network)
    std::string dllPath = "";         // --dll PATH       : explicit path to Lossless.dll (auto-detected if empty)
    std::string toggleHotkey = "ALT+F9"; // --hotkey KEY  : custom start/stop toggle shortcut (e.g. "Alt+F9", "F8")
    bool showFps = true;              // --no-fps         : disable the on-screen FPS overlay
    bool vsync = false;               // --vsync/--no-vsync: lock presentation to monitor Hz (FIFO) vs uncapped
    bool minimizeToTray = true;       // minimize button sends to system tray (true) or taskbar (false)
    bool openAtStartup = false;       // launch LWFG automatically on desktop login (~/.config/autostart)
    bool autoStart = false;           // --autostart      : immediately open window picker and start on launch
    int runSeconds = 0;               // --seconds N      : auto-exit after N seconds (0 = run until quit)
    int panelWidth = 0;               // persisted Control Panel width (0 = auto-fit monitor)
    int panelHeight = 0;              // persisted Control Panel height (0 = auto-fit monitor)
};

inline std::filesystem::path settingsFilePath() {
    if (const char* home = std::getenv("HOME")) {
        return std::filesystem::path(home) / ".config" / "lfg-linux" / "settings.conf";
    }
    return "/tmp/lfg-settings.conf";
}

inline void saveSettings(const Options& opts) {
    auto path = settingsFilePath();
    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);

    // Atomic staging write (inspired by app_processor / LosslessScaling safe persistence):
    // write to a temporary staging file first, verify stream integrity, and atomically swap.
    auto stagingPath = path;
    stagingPath += ".staging.tmp";
    {
        std::ofstream out(stagingPath, std::ios::trunc);
        if (!out.is_open()) return;

        out << "# LFG Linux persistent settings\n"
            << "gpu_index=" << opts.gpuIndex << "\n"
            << "nvidia=" << (opts.nvidia ? 1 : 0) << "\n"
            << "monitor_capture=" << (opts.monitorCapture ? 1 : 0) << "\n"
            << "display_index=" << opts.displayIndex << "\n"
            << "multiplier=" << std::clamp(opts.multiplier, 2, kMaxMultiplier) << "\n"
            << "adaptive=" << (opts.adaptive ? 1 : 0) << "\n"
            << "target_fps=" << opts.targetFps << "\n"
            << "flow_scale=" << std::clamp(opts.flowScale, 25, 100) << "\n"
            << "performance_mode=" << (opts.performanceMode ? 1 : 0) << "\n"
            << "dll_path=" << opts.dllPath << "\n"
            << "toggle_hotkey=" << opts.toggleHotkey << "\n"
            << "show_fps=" << (opts.showFps ? 1 : 0) << "\n"
            << "vsync=" << (opts.vsync ? 1 : 0) << "\n"
            << "minimize_to_tray=" << (opts.minimizeToTray ? 1 : 0) << "\n"
            << "open_at_startup=" << (opts.openAtStartup ? 1 : 0) << "\n"
            << "panel_width=" << (opts.panelWidth > 0 ? std::clamp(opts.panelWidth, 640, 3840) : 0) << "\n"
            << "panel_height=" << (opts.panelHeight > 0 ? std::clamp(opts.panelHeight, 420, 2160) : 0) << "\n"
            << "# END_LFG_SETTINGS\n";
        out.flush();
        if (out.fail()) {
            out.close();
            std::filesystem::remove(stagingPath, ec);
            return;
        }
    }
    std::filesystem::rename(stagingPath, path, ec);
    if (ec) {
        std::filesystem::copy_file(stagingPath, path, std::filesystem::copy_options::overwrite_existing, ec);
        std::filesystem::remove(stagingPath, ec);
    }
}

inline bool loadSavedSettings(Options& opts) {
    auto migrateLegacyHotkey = [](Options& target) {
        if (!target.toggleHotkey.empty() && target.toggleHotkey != "ALT+F9") return;
        std::filesystem::path legacyPath;
        if (const char* home = std::getenv("HOME"); home && *home) {
            legacyPath = std::filesystem::path(home) / ".config" / "lfg-linux" / "hotkey.conf";
        }
        if (legacyPath.empty()) return;
        std::ifstream hk(legacyPath);
        if (!hk.is_open()) return;
        unsigned int kc = 0, mods = 0;
        std::string label;
        if ((hk >> kc >> mods >> label) && !label.empty()) {
            target.toggleHotkey = label;
        }
    };

    auto path = settingsFilePath();
    std::ifstream in(path);
    if (!in.is_open()) {
        migrateLegacyHotkey(opts);
        return false;
    }

    Options parsed = opts;
    parsed.toggleHotkey.clear();
    int validPairs = 0;
    bool malformedLine = false;
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty() || line[0] == '#') continue;
        size_t eq = line.find('=');
        if (eq == std::string::npos || eq == 0) {
            malformedLine = true;
            break;
        }
        std::string key = line.substr(0, eq);
        std::string val = line.substr(eq + 1);
        if (key == "gpu_index")            { parsed.gpuIndex = std::atoi(val.c_str()); ++validPairs; }
        else if (key == "nvidia")          { parsed.nvidia = (std::atoi(val.c_str()) != 0); ++validPairs; }
        else if (key == "monitor_capture") { parsed.monitorCapture = (std::atoi(val.c_str()) != 0); ++validPairs; }
        else if (key == "display_index")   { parsed.displayIndex = std::atoi(val.c_str()); ++validPairs; }
        else if (key == "multiplier")      { parsed.multiplier = std::clamp(std::atoi(val.c_str()), 2, kMaxMultiplier); ++validPairs; }
        else if (key == "adaptive")        { parsed.adaptive = (std::atoi(val.c_str()) != 0); ++validPairs; }
        else if (key == "target_fps")      { parsed.targetFps = std::clamp(std::atoi(val.c_str()), 0, kMaxTargetFps); ++validPairs; }
        else if (key == "flow_scale")      { parsed.flowScale = std::clamp(std::atoi(val.c_str()), 25, 100); ++validPairs; }
        else if (key == "performance_mode"){ parsed.performanceMode = (std::atoi(val.c_str()) != 0); ++validPairs; }
        else if (key == "dll_path")        { if (!val.empty()) parsed.dllPath = val; ++validPairs; }
        else if (key == "toggle_hotkey")   { if (!val.empty()) parsed.toggleHotkey = val; ++validPairs; }
        else if (key == "show_fps")        { parsed.showFps = (std::atoi(val.c_str()) != 0); ++validPairs; }
        else if (key == "vsync")           { parsed.vsync = (std::atoi(val.c_str()) != 0); ++validPairs; }
        else if (key == "hdr")             { ++validPairs; } // deprecated setting; ignore cleanly
        else if (key == "minimize_to_tray"){ parsed.minimizeToTray = (std::atoi(val.c_str()) != 0); ++validPairs; }
        else if (key == "open_at_startup") { parsed.openAtStartup = (std::atoi(val.c_str()) != 0); ++validPairs; }
        else if (key == "panel_width")     { int v = std::atoi(val.c_str()); parsed.panelWidth = (v > 0) ? std::clamp(v, 640, 3840) : 0; ++validPairs; }
        else if (key == "panel_height")    { int v = std::atoi(val.c_str()); parsed.panelHeight = (v > 0) ? std::clamp(v, 420, 2160) : 0; ++validPairs; }
    }
    in.close();

    // Corruption recovery (mirrors LosslessScaling.dll CorruptedSettingsBackup + CreateSettings):
    if (malformedLine || validPairs == 0) {
        std::error_code ec;
        auto backupPath = path.parent_path() / "CorruptedSettingsBackup.conf";
        std::filesystem::copy_file(path, backupPath, std::filesystem::copy_options::overwrite_existing, ec);
        saveSettings(opts);
        return false;
    }

    if (parsed.toggleHotkey.empty()) {
        parsed.toggleHotkey = opts.toggleHotkey;
        migrateLegacyHotkey(parsed);
    }

    opts = parsed;
    return true;
}

inline std::filesystem::path autostartFilePath() {
    if (const char* xdg = std::getenv("XDG_CONFIG_HOME"); xdg && *xdg) {
        return std::filesystem::path(xdg) / "autostart" / "lfg-linux.desktop";
    }
    if (const char* home = std::getenv("HOME"); home && *home) {
        return std::filesystem::path(home) / ".config" / "autostart" / "lfg-linux.desktop";
    }
    return "/tmp/lfg-linux.desktop";
}

inline bool isOpenAtStartupEnabled() {
    const auto path = autostartFilePath();
    std::error_code ec;
    if (!std::filesystem::is_regular_file(path, ec)) return false;

    std::ifstream in(path);
    if (!in.is_open()) return false;
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line == "Hidden=true" || line == "X-GNOME-Autostart-enabled=false") {
            return false;
        }
    }
    return true;
}

inline bool setOpenAtStartup(bool enabled) {
    const auto path = autostartFilePath();
    std::error_code ec;
    if (!enabled) {
        if (!std::filesystem::exists(path, ec)) return true;
        return std::filesystem::remove(path, ec);
    }

    std::filesystem::create_directories(path.parent_path(), ec);
    if (ec) return false;

    std::string execStr = "lfg";
    auto exePath = std::filesystem::read_symlink("/proc/self/exe", ec);
    if (!ec && !exePath.empty()) {
        execStr = exePath.string();
    }

    std::string iconStr = "lfg-linux";
    if (const char* home = std::getenv("HOME"); home && *home) {
        const auto homePath = std::filesystem::path(home);
        const auto userBin = homePath / ".local" / "bin" / "lwfg";
        std::error_code eqEc;
        if (!exePath.empty() && std::filesystem::exists(userBin, eqEc) &&
            std::filesystem::equivalent(userBin, exePath, eqEc)) {
            execStr = userBin.string();
        }
        const auto userIcon = homePath / ".local" / "share" / "icons" / "hicolor" / "128x128" / "apps" / "lfg-linux.png";
        std::error_code icEc;
        if (std::filesystem::is_regular_file(userIcon, icEc)) {
            iconStr = userIcon.string();
        }
    }

    auto stagingPath = path;
    stagingPath += ".staging.tmp";
    {
        std::ofstream out(stagingPath, std::ios::trunc);
        if (!out.is_open()) return false;
        out << "[Desktop Entry]\n"
            << "Type=Application\n"
            << "Name=LWFG\n"
            << "GenericName=Linux Windowed Frame Generation\n"
            << "Exec=\"" << execStr << "\"\n"
            << "Icon=" << iconStr << "\n"
            << "StartupWMClass=lfg-linux\n"
            << "Terminal=false\n"
            << "Categories=Game;\n"
            << "X-GNOME-Autostart-enabled=true\n";
        out.flush();
        if (out.fail()) {
            out.close();
            std::filesystem::remove(stagingPath, ec);
            return false;
        }
    }
    std::filesystem::rename(stagingPath, path, ec);
    if (ec) {
        std::filesystem::copy_file(stagingPath, path, std::filesystem::copy_options::overwrite_existing, ec);
        std::filesystem::remove(stagingPath, ec);
    }
    return !ec;
}

}  // namespace lfg
