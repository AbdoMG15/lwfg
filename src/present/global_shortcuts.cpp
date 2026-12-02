#include "lfg/present/global_shortcuts.hpp"

#include <cctype>
#include <cstdlib>
#include <cstring>
#include <unistd.h>
#include <vector>

namespace lfg::present {

struct GlobalShortcutsPortal::SharedState {
    GlobalShortcutsPortal* owner = nullptr;
};

namespace {

std::string sanitizeSenderForObjectPath(const char* uniqueName) {
    if (!uniqueName || uniqueName[0] == '\0') return "";
    std::string out = (uniqueName[0] == ':') ? std::string(uniqueName + 1) : std::string(uniqueName);
    for (char& c : out) {
        if (c == '.' || c == '-') c = '_';
    }
    return out;
}

std::string upperCopy(std::string s) {
    for (char& c : s) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    return s;
}

}  // namespace

std::string GlobalShortcutsPortal::toXdgTrigger(const std::string& label) {
    if (label.empty()) return {};
    std::string up = upperCopy(label);
    std::string out;
    size_t pos = 0;
    while (pos < up.size()) {
        size_t plus = up.find('+', pos);
        std::string tok = (plus == std::string::npos) ? up.substr(pos) : up.substr(pos, plus - pos);
        if (tok == "CTRL" || tok == "CONTROL") out += "<Control>";
        else if (tok == "ALT") out += "<Alt>";
        else if (tok == "SHIFT") out += "<Shift>";
        else if (tok == "SUPER" || tok == "META") out += "<Super>";
        else if (tok == "INS" || tok == "INSERT") out += "Insert";
        else if (tok == "DEL" || tok == "DELETE") out += "Delete";
        else if (tok == "HOME") out += "Home";
        else if (tok == "END") out += "End";
        else if (tok == "PGUP") out += "Page_Up";
        else if (tok == "PGDN") out += "Page_Down";
        else if (tok == "SPACE") out += "space";
        else if (tok.size() == 1 && tok[0] >= 'A' && tok[0] <= 'Z') {
            out.push_back(static_cast<char>(tok[0] - 'A' + 'a'));
        } else if (tok.rfind("KC", 0) == 0) {
            return {};
        } else {
            out += tok;
        }
        if (plus == std::string::npos) break;
        pos = plus + 1;
    }
    return out;
}

GlobalShortcutsPortal::GlobalShortcutsPortal(const std::string& toggleHotkeyLabel)
    : alive_(std::make_shared<SharedState>(SharedState{this})),
      toggleLabel_(toggleHotkeyLabel) {
    const char* wlDisp = std::getenv("WAYLAND_DISPLAY");
    if (!wlDisp || wlDisp[0] == '\0') return;

    GError* err = nullptr;
    bus_ = g_bus_get_sync(G_BUS_TYPE_SESSION, nullptr, &err);
    if (!bus_) {
        if (err) g_error_free(err);
        return;
    }
    startAsync(toggleHotkeyLabel);
}

GlobalShortcutsPortal::~GlobalShortcutsPortal() {
    if (alive_) alive_->owner = nullptr;
    closeSession();
    if (bus_) {
        g_object_unref(bus_);
        bus_ = nullptr;
    }
}

void GlobalShortcutsPortal::closeSession() {
    if (cancellable_) {
        g_cancellable_cancel(cancellable_);
        g_object_unref(cancellable_);
        cancellable_ = nullptr;
    }
    if (bus_) {
        if (createRespSubId_) {
            g_dbus_connection_signal_unsubscribe(bus_, createRespSubId_);
            createRespSubId_ = 0;
        }
        if (bindRespSubId_) {
            g_dbus_connection_signal_unsubscribe(bus_, bindRespSubId_);
            bindRespSubId_ = 0;
        }
        if (activatedSubId_) {
            g_dbus_connection_signal_unsubscribe(bus_, activatedSubId_);
            activatedSubId_ = 0;
        }
        if (!sessionPath_.empty()) {
            GVariant* r = g_dbus_connection_call_sync(
                bus_,
                "org.freedesktop.portal.Desktop",
                sessionPath_.c_str(),
                "org.freedesktop.portal.Session",
                "Close",
                nullptr, nullptr, G_DBUS_CALL_FLAGS_NONE, 100, nullptr, nullptr);
            if (r) g_variant_unref(r);
        }
    }
    sessionPath_.clear();
    createReqPath_.clear();
    bindReqPath_.clear();
    bound_ = false;
}

void GlobalShortcutsPortal::rebind(const std::string& toggleHotkeyLabel) {
    toggleLabel_ = toggleHotkeyLabel;
    if (!bus_) return;
    closeSession();
    startAsync(toggleHotkeyLabel);
}

int GlobalShortcutsPortal::takePendingAction() {
    int a = pendingAction_;
    pendingAction_ = 0;
    return a;
}

void GlobalShortcutsPortal::startAsync(const std::string& toggleHotkeyLabel) {
    if (!bus_) return;
    toggleLabel_ = toggleHotkeyLabel;
    cancellable_ = g_cancellable_new();

    const std::string sender = sanitizeSenderForObjectPath(g_dbus_connection_get_unique_name(bus_));
    if (sender.empty()) return;

    const uint32_t s = seq_++;
    const std::string handleTok = "lfg_gs_" + std::to_string(::getpid()) + "_" + std::to_string(s);
    const std::string sessTok = "lfg_gs_sess_" + std::to_string(::getpid()) + "_" + std::to_string(s);
    createReqPath_ = "/org/freedesktop/portal/desktop/request/" + sender + "/" + handleTok;

    auto* weakRef = new std::weak_ptr<SharedState>(alive_);
    createRespSubId_ = g_dbus_connection_signal_subscribe(
        bus_,
        "org.freedesktop.portal.Desktop",
        "org.freedesktop.portal.Request",
        "Response",
        createReqPath_.c_str(),
        nullptr,
        G_DBUS_SIGNAL_FLAGS_NONE,
        onCreateRequestResponse,
        weakRef,
        [](gpointer data) { delete static_cast<std::weak_ptr<SharedState>*>(data); });

    GVariantBuilder opts;
    g_variant_builder_init(&opts, G_VARIANT_TYPE("a{sv}"));
    g_variant_builder_add(&opts, "{sv}", "handle_token", g_variant_new_string(handleTok.c_str()));
    g_variant_builder_add(&opts, "{sv}", "session_handle_token", g_variant_new_string(sessTok.c_str()));

    auto* callWeak = new std::weak_ptr<SharedState>(alive_);
    g_dbus_connection_call(
        bus_,
        "org.freedesktop.portal.Desktop",
        "/org/freedesktop/portal/desktop",
        "org.freedesktop.portal.GlobalShortcuts",
        "CreateSession",
        g_variant_new("(a{sv})", &opts),
        G_VARIANT_TYPE("(o)"),
        G_DBUS_CALL_FLAGS_NONE,
        2000,
        cancellable_,
        onCreateSessionDone,
        callWeak);
}

void GlobalShortcutsPortal::onCreateSessionDone(GObject* source, GAsyncResult* res, gpointer userData) {
    auto* weakPtr = static_cast<std::weak_ptr<SharedState>*>(userData);
    auto guard = weakPtr->lock();
    delete weakPtr;

    GError* err = nullptr;
    GVariant* reply = g_dbus_connection_call_finish(G_DBUS_CONNECTION(source), res, &err);
    if (reply) {
        g_variant_unref(reply);
    } else if (err) {
        g_error_free(err);
    }
    (void)guard;
}

void GlobalShortcutsPortal::onCreateRequestResponse(GDBusConnection*, const gchar*, const gchar*,
                                                    const gchar*, const gchar*, GVariant* params,
                                                    gpointer userData) {
    auto* weakPtr = static_cast<std::weak_ptr<SharedState>*>(userData);
    auto guard = weakPtr->lock();
    if (!guard || !guard->owner) return;
    GlobalShortcutsPortal* self = guard->owner;

    if (self->createRespSubId_ && self->bus_) {
        g_dbus_connection_signal_unsubscribe(self->bus_, self->createRespSubId_);
        self->createRespSubId_ = 0;
    }

    guint32 code = 1;
    GVariant* results = nullptr;
    g_variant_get(params, "(u@a{sv})", &code, &results);
    if (code == 0 && results) {
        const gchar* sessHandle = nullptr;
        if (g_variant_lookup(results, "session_handle", "&s", &sessHandle) && sessHandle && *sessHandle) {
            self->sessionPath_ = sessHandle;
            self->sendBindShortcuts();
        }
    }
    if (results) g_variant_unref(results);
}

void GlobalShortcutsPortal::sendBindShortcuts() {
    if (!bus_ || sessionPath_.empty()) return;

    auto* actWeak = new std::weak_ptr<SharedState>(alive_);
    activatedSubId_ = g_dbus_connection_signal_subscribe(
        bus_,
        "org.freedesktop.portal.Desktop",
        "org.freedesktop.portal.GlobalShortcuts",
        "Activated",
        "/org/freedesktop/portal/desktop",
        nullptr,
        G_DBUS_SIGNAL_FLAGS_NONE,
        onShortcutActivated,
        actWeak,
        [](gpointer data) { delete static_cast<std::weak_ptr<SharedState>*>(data); });

    const std::string sender = sanitizeSenderForObjectPath(g_dbus_connection_get_unique_name(bus_));
    const uint32_t s = seq_++;
    const std::string handleTok = "lfg_gs_bind_" + std::to_string(::getpid()) + "_" + std::to_string(s);
    bindReqPath_ = "/org/freedesktop/portal/desktop/request/" + sender + "/" + handleTok;

    auto* bindRespWeak = new std::weak_ptr<SharedState>(alive_);
    bindRespSubId_ = g_dbus_connection_signal_subscribe(
        bus_,
        "org.freedesktop.portal.Desktop",
        "org.freedesktop.portal.Request",
        "Response",
        bindReqPath_.c_str(),
        nullptr,
        G_DBUS_SIGNAL_FLAGS_NONE,
        onBindRequestResponse,
        bindRespWeak,
        [](gpointer data) { delete static_cast<std::weak_ptr<SharedState>*>(data); });

    GVariantBuilder shortcuts;
    g_variant_builder_init(&shortcuts, G_VARIANT_TYPE("a(sa{sv})"));
    {
        GVariantBuilder props;
        g_variant_builder_init(&props, G_VARIANT_TYPE("a{sv}"));
        g_variant_builder_add(&props, "{sv}", "description",
                              g_variant_new_string("Start / Stop Frame Generation"));
        const std::string trig = toXdgTrigger(toggleLabel_);
        if (!trig.empty()) {
            g_variant_builder_add(&props, "{sv}", "preferred_trigger", g_variant_new_string(trig.c_str()));
        }
        g_variant_builder_add(&shortcuts, "(sa{sv})", "toggle_fg", &props);
    }
    {
        GVariantBuilder props;
        g_variant_builder_init(&props, G_VARIANT_TYPE("a{sv}"));
        g_variant_builder_add(&props, "{sv}", "description", g_variant_new_string("Quit LWFG"));
        g_variant_builder_add(&props, "{sv}", "preferred_trigger", g_variant_new_string("<Alt>F12"));
        g_variant_builder_add(&shortcuts, "(sa{sv})", "quit_fg", &props);
    }

    GVariantBuilder opts;
    g_variant_builder_init(&opts, G_VARIANT_TYPE("a{sv}"));
    g_variant_builder_add(&opts, "{sv}", "handle_token", g_variant_new_string(handleTok.c_str()));

    auto* callWeak = new std::weak_ptr<SharedState>(alive_);
    g_dbus_connection_call(
        bus_,
        "org.freedesktop.portal.Desktop",
        "/org/freedesktop/portal/desktop",
        "org.freedesktop.portal.GlobalShortcuts",
        "BindShortcuts",
        g_variant_new("(oa(sa{sv})sa{sv})", sessionPath_.c_str(), &shortcuts, "", &opts),
        G_VARIANT_TYPE("(o)"),
        G_DBUS_CALL_FLAGS_NONE,
        3000,
        cancellable_,
        onBindShortcutsDone,
        callWeak);
}

void GlobalShortcutsPortal::onBindShortcutsDone(GObject* source, GAsyncResult* res, gpointer userData) {
    auto* weakPtr = static_cast<std::weak_ptr<SharedState>*>(userData);
    auto guard = weakPtr->lock();
    delete weakPtr;

    GError* err = nullptr;
    GVariant* reply = g_dbus_connection_call_finish(G_DBUS_CONNECTION(source), res, &err);
    if (reply) {
        g_variant_unref(reply);
    } else if (err) {
        g_error_free(err);
    }
    (void)guard;
}

void GlobalShortcutsPortal::onBindRequestResponse(GDBusConnection*, const gchar*, const gchar*,
                                                  const gchar*, const gchar*, GVariant* params,
                                                  gpointer userData) {
    auto* weakPtr = static_cast<std::weak_ptr<SharedState>*>(userData);
    auto guard = weakPtr->lock();
    if (!guard || !guard->owner) return;
    GlobalShortcutsPortal* self = guard->owner;

    if (self->bindRespSubId_ && self->bus_) {
        g_dbus_connection_signal_unsubscribe(self->bus_, self->bindRespSubId_);
        self->bindRespSubId_ = 0;
    }

    guint32 code = 1;
    GVariant* results = nullptr;
    g_variant_get(params, "(u@a{sv})", &code, &results);
    if (results) g_variant_unref(results);
    if (code == 0) {
        self->bound_ = true;
    }
}

void GlobalShortcutsPortal::onShortcutActivated(GDBusConnection*, const gchar*, const gchar*,
                                                const gchar*, const gchar*, GVariant* params,
                                                gpointer userData) {
    auto* weakPtr = static_cast<std::weak_ptr<SharedState>*>(userData);
    auto guard = weakPtr->lock();
    if (!guard || !guard->owner) return;
    GlobalShortcutsPortal* self = guard->owner;

    const gchar* sessHandle = nullptr;
    const gchar* shortcutId = nullptr;
    guint64 timestamp = 0;
    GVariant* opts = nullptr;
    g_variant_get(params, "(&o&st@a{sv})", &sessHandle, &shortcutId, &timestamp, &opts);
    if (opts) g_variant_unref(opts);

    if (sessHandle && self->sessionPath_ == sessHandle && shortcutId) {
        if (std::strcmp(shortcutId, "toggle_fg") == 0) {
            self->pendingAction_ = 1;
        } else if (std::strcmp(shortcutId, "quit_fg") == 0) {
            self->pendingAction_ = 2;
        }
    }
}

}  // namespace lfg::present
