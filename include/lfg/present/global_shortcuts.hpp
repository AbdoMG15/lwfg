#pragma once

#include <gio/gio.h>

#include <memory>
#include <string>

namespace lfg::present {

class GlobalShortcutsPortal {
public:
    explicit GlobalShortcutsPortal(const std::string& toggleHotkeyLabel);
    ~GlobalShortcutsPortal();

    GlobalShortcutsPortal(const GlobalShortcutsPortal&) = delete;
    GlobalShortcutsPortal& operator=(const GlobalShortcutsPortal&) = delete;

    void rebind(const std::string& toggleHotkeyLabel);
    // Returns 0 = none, 1 = toggle, 2 = quit
    int takePendingAction();
    bool isBound() const { return bound_; }

    static std::string toXdgTrigger(const std::string& label);

private:
    struct SharedState;

    void startAsync(const std::string& toggleHotkeyLabel);
    void closeSession();

    static void onCreateSessionDone(GObject* source, GAsyncResult* res, gpointer userData);
    static void onCreateRequestResponse(GDBusConnection* conn, const gchar* sender,
                                        const gchar* objectPath, const gchar* iface,
                                        const gchar* signal, GVariant* params, gpointer userData);
    static void onBindRequestResponse(GDBusConnection* conn, const gchar* sender,
                                      const gchar* objectPath, const gchar* iface,
                                      const gchar* signal, GVariant* params, gpointer userData);
    static void onBindShortcutsDone(GObject* source, GAsyncResult* res, gpointer userData);
    static void onShortcutActivated(GDBusConnection* conn, const gchar* sender,
                                    const gchar* objectPath, const gchar* iface,
                                    const gchar* signal, GVariant* params, gpointer userData);

    void sendBindShortcuts();

    GDBusConnection* bus_ = nullptr;
    GCancellable* cancellable_ = nullptr;
    std::shared_ptr<SharedState> alive_;
    std::string toggleLabel_;
    std::string sessionPath_;
    std::string createReqPath_;
    std::string bindReqPath_;
    guint createRespSubId_ = 0;
    guint bindRespSubId_ = 0;
    guint activatedSubId_ = 0;
    bool bound_ = false;
    int pendingAction_ = 0;
    uint32_t seq_ = 1;
};

}  // namespace lfg::present
