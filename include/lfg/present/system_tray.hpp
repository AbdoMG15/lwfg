#pragma once

#include <gio/gio.h>

#include <cstdint>
#include <string>

namespace lfg::present {

enum class TrayCommand {
    None,
    ToggleWindow,
    ToggleGeneration,
    CycleMode,
    SelectWindow,
    Quit,
};

struct TrayState {
    bool windowVisible = true;
    bool generating = false;
    bool adaptive = false;
    int multiplier = 2;
    int targetFps = 120;
    int capFps = 0;
    int outFps = 0;
    std::string hotkeyLabel = "ALT+F9";
    int32_t windowId = 0;
};

class SystemTray {
public:
    explicit SystemTray(const TrayState& initial);
    ~SystemTray();

    SystemTray(const SystemTray&) = delete;
    SystemTray& operator=(const SystemTray&) = delete;

    void updateState(const TrayState& state, bool emitSignals);
    TrayCommand takePendingCommand();

    void onSniMethodCall(const char* method, GVariant* parameters, GDBusMethodInvocation* invocation);
    GVariant* onSniGetProperty(const char* property);
    void onMenuMethodCall(const char* method, GVariant* parameters, GDBusMethodInvocation* invocation);
    GVariant* onMenuGetProperty(const char* property);
    void registerWithTrayWatcher();

private:
    void emitSignals();
    GVariant* buildMenuLayoutVariant() const;

    GDBusConnection* dbusConn_ = nullptr;
    GDBusNodeInfo* sniNodeInfo_ = nullptr;
    GDBusNodeInfo* menuNodeInfo_ = nullptr;
    guint sniRegId_ = 0;
    guint menuRegId_ = 0;
    guint watcherSubId_ = 0;
    std::string sniBusName_;
    uint32_t menuRevision_ = 1;
    TrayState state_;
    TrayCommand pending_ = TrayCommand::None;
};

}  // namespace lfg::present
