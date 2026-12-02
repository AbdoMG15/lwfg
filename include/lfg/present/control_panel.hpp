#pragma once

#include "lfg/present/global_shortcuts.hpp"
#include "lfg/present/system_tray.hpp"

#include <xcb/xcb.h>

#include <chrono>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace lfg::present {

enum class ControlAction {
    None,
    Start,
    Stop,
    Toggle,
    CycleMode,
    SetModeFixed,
    MultiplierDown,
    MultiplierUp,
    SetMode2X,
    SetMode3X,
    SetMode4X,
    SetModeAdaptive,
    TargetFpsDown,
    CycleTargetFps,
    TargetFpsUp,
    FlowScaleDown,
    FlowScaleUp,
    FlowScaleChanged,
    TogglePerformanceMode,
    CycleGpu,
    SelectWindow,
    CycleDisplay,
    ToggleFps,
    ToggleVsync,
    ToggleMinimizeToTray,
    ToggleOpenAtStartup,
    RebindHotkey,
    SwitchTabMain,
    SwitchTabSettings,
    EditDllPath,
    BrowseDllFolder,
    BrowseDllFile,
    PasteDllPath,
    ApplyDllPath,
    DllPathChanged,
    AutoDetectDllPath,
    MinimizeToTray,
    Quit,
};

class ControlPanel {
public:
    ControlPanel(int initialDisplay, int initialMultiplier, bool initialAdaptive, int initialTargetFps,
                 bool initialShowFps, const std::string& initialHotkey = "",
                 const std::string& initialGpuLabel = "[0] AUTO",
                 int initialWidth = 0, int initialHeight = 0,
                 int initialFlowScale = 100, bool initialPerformanceMode = false,
                 const std::string& initialDllPath = "",
                 bool initialVsync = false,
                 bool initialMinimizeToTray = true,
                 bool initialOpenAtStartup = false);
    ~ControlPanel();

    ControlPanel(const ControlPanel&) = delete;
    ControlPanel& operator=(const ControlPanel&) = delete;

    ControlAction pollEvents();

    void showFromTray();
    void hideToTray();
    void toggleTrayWindow();
    bool isWindowVisible() const { return windowVisible_; }

    void setGenerating(bool active);
    void setFps(int capFps, int outFps);
    void setDisplayMode(int displayIndex);
    void setMode(bool adaptive, int multiplier);
    void setTargetFps(int targetFps);
    void setFlowScale(int flowScale);
    int flowScale() const { return flowScale_; }
    void setPerformanceMode(bool perf);
    bool performanceMode() const { return performanceMode_; }
    void setLsfgActive(bool active);
    void setDllPath(const std::string& dllPath);
    const std::string& dllPath() const { return dllPath_; }
    void setGpuLabel(const std::string& gpuLabel);
    void setStatusNotice(const std::string& notice);
    void setShowFps(bool show);
    void setVsync(bool enabled);
    bool vsync() const { return vsync_; }
    void setMinimizeToTray(bool enabled);
    bool minimizeToTray() const { return minimizeToTray_; }
    void setOpenAtStartup(bool enabled);
    bool openAtStartup() const { return openAtStartup_; }
    void draw();

    const std::string& hotkeyLabel() const { return hotkeyLabel_; }
    int windowWidth() const { return static_cast<int>(winW_); }
    int windowHeight() const { return static_cast<int>(winH_); }
    int minWindowWidth() const { return static_cast<int>(minWinW_); }
    int minWindowHeight() const { return static_cast<int>(minWinH_); }
    int uiScale() const { return uiScale_; }
    bool consumeConfigChanged() {
        bool changed = configChanged_;
        configChanged_ = false;
        return changed;
    }

private:
    enum class ButtonStyle : uint8_t {
        Standard,
        ToggleSwitch,
        SpinButton,
        SpinValue,
        Tab,
        Primary,
        PathBox,
        FlowSlider,
    };

    struct SectionCard {
        int16_t x, y;
        uint16_t w, h;
        std::string title;
    };

    struct RowLabel {
        int16_t x, y;
        uint16_t w, h;
        std::string text;
    };

    struct Button {
        int16_t x, y;
        uint16_t w, h;
        std::string label;
        uint32_t bgColor;
        uint32_t borderColor;
        ControlAction action;
        bool activeHighlight = false;
        std::string tooltip;
        ButtonStyle style = ButtonStyle::Standard;
    };

    void syncTrayState(bool emitSignals);

    void setupGlobalHotkeys(xcb_window_t root);
    void applyHotkeyString(const std::string& spec);

    xcb_keycode_t findKeycode(uint32_t keysym, xcb_keycode_t fallbackEvdev);
    uint32_t keycodeToKeysym(xcb_keycode_t kc) const;
    uint32_t keycodeToKeysymWithState(xcb_keycode_t kc, uint16_t state) const;
    static std::string keysymToName(uint32_t sym);
    static uint32_t nameToKeysym(const std::string& name);

    void initScreenMetrics(int requestedWidth, int requestedHeight,
                           int16_t& outWinX, int16_t& outWinY);
    void recreateBackbuffer();
    void fillRect(int16_t x, int16_t y, uint16_t w, uint16_t h, uint32_t rgb);
    void drawRectBorder(int16_t x, int16_t y, uint16_t w, uint16_t h, uint32_t rgb);
    void drawText(int16_t x, int16_t y, const std::string& text, uint32_t rgb, int scale = 2);
    void rebuildButtons();
    bool updateFlowScaleFromMouseX(int16_t mx);
    bool isWindowMinimizedByWM() const;
    void setSkipTaskbar(bool skip);

    xcb_connection_t* conn_ = nullptr;
    xcb_screen_t* screen_ = nullptr;
    xcb_window_t window_ = 0;
    xcb_pixmap_t backbuf_ = 0;
    xcb_gcontext_t gc_ = 0;
    xcb_atom_t wmDeleteWindow_ = XCB_ATOM_NONE;
    xcb_atom_t wmStateAtom_ = XCB_ATOM_NONE;
    xcb_atom_t netWmStateAtom_ = XCB_ATOM_NONE;
    xcb_atom_t netWmStateHiddenAtom_ = XCB_ATOM_NONE;
    xcb_atom_t netWmStateSkipTaskbarAtom_ = XCB_ATOM_NONE;
    xcb_atom_t netWmStateSkipPagerAtom_ = XCB_ATOM_NONE;
    xcb_atom_t netActiveWindowAtom_ = XCB_ATOM_NONE;
    bool windowVisible_ = true;
    uint16_t winW_ = 1036;
    uint16_t winH_ = 583;
    uint16_t minWinW_ = 966;
    uint16_t minWinH_ = 538;
    int uiScale_ = 2;
    uint16_t backbufW_ = 0;
    uint16_t backbufH_ = 0;
    int hoverIndex_ = -1;
    bool configChanged_ = false;
    bool draggingFlowSlider_ = false;
    bool flowSliderDirty_ = false;
    bool settingsTab_ = false;
    bool editingDllPath_ = false;

    std::unique_ptr<SystemTray> tray_;
    std::unique_ptr<GlobalShortcutsPortal> globalShortcuts_;
    std::chrono::steady_clock::time_point lastToggleActivation_{};

    xcb_keycode_t toggleKeycode_ = 75;              // default F9
    uint16_t toggleMods_ = XCB_MOD_MASK_1;          // default Alt (Mod1)
    std::string hotkeyLabel_ = "ALT+F9";
    bool waitingForHotkey_ = false;
    bool isHotkeyHeld_ = false;
    uint32_t lastHotkeyPressTime_ = 0;
    uint32_t lastHotkeyReleaseTime_ = 0;

    xcb_keycode_t keyF12_ = 96;

    bool generating_ = false;
    int capFps_ = 0;
    int outFps_ = 0;
    int displayIndex_ = -1;
    int multiplier_ = 2;
    bool adaptive_ = false;
    int targetFps_ = 120;
    int flowScale_ = 100;
    bool performanceMode_ = false;
    bool lsfgActive_ = false;
    std::string dllPath_;
    std::string dllEditBuffer_;
    int16_t flowSliderX_ = 0;
    int16_t flowSliderY_ = 0;
    uint16_t flowSliderW_ = 0;
    uint16_t flowSliderH_ = 0;
    int16_t spinRowY_ = 0;
    uint16_t spinRowH_ = 0;
    std::string gpuLabel_ = "[0] AUTO";
    std::string statusNotice_;
    bool showFps_ = true;
    bool vsync_ = false;
    bool minimizeToTray_ = true;
    bool openAtStartup_ = false;

    std::vector<SectionCard> cards_;
    std::vector<RowLabel> rowLabels_;
    std::vector<Button> buttons_;
};

}  // namespace lfg::present
