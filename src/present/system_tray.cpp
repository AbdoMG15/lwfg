#include "lfg/present/system_tray.hpp"
#include "lfg/present/app_icon.hpp"

#include <cstring>
#include <unistd.h>
#include <vector>

namespace lfg::present {

namespace {

const char* kSniIntrospectionXml = R"XML(
<node>
  <interface name="org.kde.StatusNotifierItem">
    <property name="Category" type="s" access="read"/>
    <property name="Id" type="s" access="read"/>
    <property name="Title" type="s" access="read"/>
    <property name="Status" type="s" access="read"/>
    <property name="WindowId" type="i" access="read"/>
    <property name="IconName" type="s" access="read"/>
    <property name="IconPixmap" type="a(iiay)" access="read"/>
    <property name="OverlayIconName" type="s" access="read"/>
    <property name="AttentionIconName" type="s" access="read"/>
    <property name="ItemIsMenu" type="b" access="read"/>
    <property name="Menu" type="o" access="read"/>
    <property name="ToolTip" type="(sa(iiay)ss)" access="read"/>
    <method name="ContextMenu">
      <arg name="x" type="i" direction="in"/>
      <arg name="y" type="i" direction="in"/>
    </method>
    <method name="Activate">
      <arg name="x" type="i" direction="in"/>
      <arg name="y" type="i" direction="in"/>
    </method>
    <method name="SecondaryActivate">
      <arg name="x" type="i" direction="in"/>
      <arg name="y" type="i" direction="in"/>
    </method>
    <method name="Scroll">
      <arg name="delta" type="i" direction="in"/>
      <arg name="orientation" type="s" direction="in"/>
    </method>
    <signal name="NewTitle"/>
    <signal name="NewIcon"/>
    <signal name="NewAttentionIcon"/>
    <signal name="NewOverlayIcon"/>
    <signal name="NewToolTip"/>
    <signal name="NewStatus">
      <arg name="status" type="s"/>
    </signal>
  </interface>
</node>
)XML";

const char* kDbusMenuIntrospectionXml = R"XML(
<node>
  <interface name="com.canonical.dbusmenu">
    <property name="Version" type="u" access="read"/>
    <property name="TextDirection" type="s" access="read"/>
    <property name="Status" type="s" access="read"/>
    <property name="IconThemePath" type="as" access="read"/>
    <method name="GetLayout">
      <arg name="parentId" type="i" direction="in"/>
      <arg name="recursionDepth" type="i" direction="in"/>
      <arg name="propertyNames" type="as" direction="in"/>
      <arg name="revision" type="u" direction="out"/>
      <arg name="layout" type="(ia{sv}av)" direction="out"/>
    </method>
    <method name="GetGroupProperties">
      <arg name="ids" type="ai" direction="in"/>
      <arg name="propertyNames" type="as" direction="in"/>
      <arg name="properties" type="a(ia{sv})" direction="out"/>
    </method>
    <method name="GetProperty">
      <arg name="id" type="i" direction="in"/>
      <arg name="name" type="s" direction="in"/>
      <arg name="value" type="v" direction="out"/>
    </method>
    <method name="Event">
      <arg name="id" type="i" direction="in"/>
      <arg name="eventId" type="s" direction="in"/>
      <arg name="data" type="v" direction="in"/>
      <arg name="timestamp" type="u" direction="in"/>
    </method>
    <method name="EventGroup">
      <arg name="events" type="a(isvu)" direction="in"/>
      <arg name="idErrors" type="ai" direction="out"/>
    </method>
    <method name="AboutToShow">
      <arg name="id" type="i" direction="in"/>
      <arg name="needUpdate" type="b" direction="out"/>
    </method>
    <method name="AboutToShowGroup">
      <arg name="ids" type="ai" direction="in"/>
      <arg name="updatesNeeded" type="ai" direction="out"/>
      <arg name="idErrors" type="ai" direction="out"/>
    </method>
    <signal name="ItemsPropertiesUpdated">
      <arg name="updatedProps" type="a(ia{sv})"/>
      <arg name="removedProps" type="a(ias)"/>
    </signal>
    <signal name="LayoutUpdated">
      <arg name="revision" type="u"/>
      <arg name="parent" type="i"/>
    </signal>
  </interface>
</node>
)XML";

void sniMethodCallTrampoline(GDBusConnection*, const gchar*, const gchar*, const gchar*,
                             const gchar* methodName, GVariant* parameters,
                             GDBusMethodInvocation* invocation, gpointer userData) {
    static_cast<SystemTray*>(userData)->onSniMethodCall(methodName, parameters, invocation);
}

GVariant* sniGetPropertyTrampoline(GDBusConnection*, const gchar*, const gchar*, const gchar*,
                                   const gchar* propertyName, GError**, gpointer userData) {
    return static_cast<SystemTray*>(userData)->onSniGetProperty(propertyName);
}

void menuMethodCallTrampoline(GDBusConnection*, const gchar*, const gchar*, const gchar*,
                              const gchar* methodName, GVariant* parameters,
                              GDBusMethodInvocation* invocation, gpointer userData) {
    static_cast<SystemTray*>(userData)->onMenuMethodCall(methodName, parameters, invocation);
}

GVariant* menuGetPropertyTrampoline(GDBusConnection*, const gchar*, const gchar*, const gchar*,
                                    const gchar* propertyName, GError**, gpointer userData) {
    return static_cast<SystemTray*>(userData)->onMenuGetProperty(propertyName);
}

const GDBusInterfaceVTable kSniVTable = {
    sniMethodCallTrampoline,
    sniGetPropertyTrampoline,
    nullptr,
    {nullptr}
};

const GDBusInterfaceVTable kMenuVTable = {
    menuMethodCallTrampoline,
    menuGetPropertyTrampoline,
    nullptr,
    {nullptr}
};

}  // namespace

SystemTray::SystemTray(const TrayState& initial) : state_(initial) {
    GError* err = nullptr;
    dbusConn_ = g_bus_get_sync(G_BUS_TYPE_SESSION, nullptr, &err);
    if (!dbusConn_) {
        if (err) g_error_free(err);
        return;
    }

    sniNodeInfo_ = g_dbus_node_info_new_for_xml(kSniIntrospectionXml, &err);
    if (err) { g_error_free(err); err = nullptr; }

    menuNodeInfo_ = g_dbus_node_info_new_for_xml(kDbusMenuIntrospectionXml, &err);
    if (err) { g_error_free(err); err = nullptr; }

    if (sniNodeInfo_ && sniNodeInfo_->interfaces && sniNodeInfo_->interfaces[0]) {
        sniRegId_ = g_dbus_connection_register_object(
            dbusConn_, "/StatusNotifierItem", sniNodeInfo_->interfaces[0],
            &kSniVTable, this, nullptr, nullptr);
    }

    if (menuNodeInfo_ && menuNodeInfo_->interfaces && menuNodeInfo_->interfaces[0]) {
        menuRegId_ = g_dbus_connection_register_object(
            dbusConn_, "/MenuBar", menuNodeInfo_->interfaces[0],
            &kMenuVTable, this, nullptr, nullptr);
    }

    sniBusName_ = "org.kde.StatusNotifierItem-" + std::to_string(::getpid()) + "-1";
    GVariant* reqRes = g_dbus_connection_call_sync(
        dbusConn_, "org.freedesktop.DBus", "/org/freedesktop/DBus",
        "org.freedesktop.DBus", "RequestName",
        g_variant_new("(su)", sniBusName_.c_str(), 0u),
        G_VARIANT_TYPE("(u)"), G_DBUS_CALL_FLAGS_NONE, 200, nullptr, nullptr);
    if (reqRes) g_variant_unref(reqRes);

    registerWithTrayWatcher();

    watcherSubId_ = g_dbus_connection_signal_subscribe(
        dbusConn_, "org.freedesktop.DBus", "org.freedesktop.DBus", "NameOwnerChanged",
        "/org/freedesktop/DBus", "org.kde.StatusNotifierWatcher",
        G_DBUS_SIGNAL_FLAGS_NONE,
        [](GDBusConnection*, const gchar*, const gchar*, const gchar*, const gchar*,
           GVariant* params, gpointer userData) {
            const gchar* name = nullptr;
            const gchar* oldOwner = nullptr;
            const gchar* newOwner = nullptr;
            g_variant_get(params, "(&s&s&s)", &name, &oldOwner, &newOwner);
            if (newOwner && newOwner[0] != '\0') {
                static_cast<SystemTray*>(userData)->registerWithTrayWatcher();
            }
        },
        this, nullptr);
}

SystemTray::~SystemTray() {
    if (dbusConn_) {
        if (watcherSubId_) g_dbus_connection_signal_unsubscribe(dbusConn_, watcherSubId_);
        if (sniRegId_) g_dbus_connection_unregister_object(dbusConn_, sniRegId_);
        if (menuRegId_) g_dbus_connection_unregister_object(dbusConn_, menuRegId_);
        if (!sniBusName_.empty()) {
            GVariant* rel = g_dbus_connection_call_sync(
                dbusConn_, "org.freedesktop.DBus", "/org/freedesktop/DBus",
                "org.freedesktop.DBus", "ReleaseName",
                g_variant_new("(s)", sniBusName_.c_str()),
                G_VARIANT_TYPE("(u)"), G_DBUS_CALL_FLAGS_NONE, 100, nullptr, nullptr);
            if (rel) g_variant_unref(rel);
        }
        g_object_unref(dbusConn_);
        dbusConn_ = nullptr;
    }
    if (sniNodeInfo_) {
        g_dbus_node_info_unref(sniNodeInfo_);
        sniNodeInfo_ = nullptr;
    }
    if (menuNodeInfo_) {
        g_dbus_node_info_unref(menuNodeInfo_);
        menuNodeInfo_ = nullptr;
    }
}

void SystemTray::registerWithTrayWatcher() {
    if (!dbusConn_ || sniBusName_.empty()) return;
    for (const char* watcher : {"org.kde.StatusNotifierWatcher", "org.freedesktop.StatusNotifierWatcher"}) {
        GVariant* res = g_dbus_connection_call_sync(
            dbusConn_, watcher, "/StatusNotifierWatcher",
            watcher, "RegisterStatusNotifierItem",
            g_variant_new("(s)", sniBusName_.c_str()),
            nullptr, G_DBUS_CALL_FLAGS_NONE, 200, nullptr, nullptr);
        if (res) g_variant_unref(res);
    }
}

void SystemTray::updateState(const TrayState& state, bool shouldEmit) {
    state_ = state;
    if (shouldEmit) emitSignals();
}

TrayCommand SystemTray::takePendingCommand() {
    TrayCommand cmd = pending_;
    pending_ = TrayCommand::None;
    return cmd;
}

void SystemTray::emitSignals() {
    if (!dbusConn_) return;
    menuRevision_++;
    g_dbus_connection_emit_signal(dbusConn_, nullptr, "/StatusNotifierItem",
                                  "org.kde.StatusNotifierItem", "NewToolTip", nullptr, nullptr);
    g_dbus_connection_emit_signal(dbusConn_, nullptr, "/StatusNotifierItem",
                                  "org.kde.StatusNotifierItem", "NewTitle", nullptr, nullptr);
    g_dbus_connection_emit_signal(dbusConn_, nullptr, "/StatusNotifierItem",
                                  "org.kde.StatusNotifierItem", "NewIcon", nullptr, nullptr);
    g_dbus_connection_emit_signal(dbusConn_, nullptr, "/StatusNotifierItem",
                                  "org.kde.StatusNotifierItem", "NewStatus",
                                  g_variant_new("(s)", "Active"), nullptr);
    g_dbus_connection_emit_signal(dbusConn_, nullptr, "/MenuBar",
                                  "com.canonical.dbusmenu", "LayoutUpdated",
                                  g_variant_new("(ui)", menuRevision_, 0), nullptr);
}

void SystemTray::onSniMethodCall(const char* method, GVariant*, GDBusMethodInvocation* invocation) {
    if (std::strcmp(method, "Activate") == 0 || std::strcmp(method, "ContextMenu") == 0) {
        pending_ = TrayCommand::ToggleWindow;
    } else if (std::strcmp(method, "SecondaryActivate") == 0) {
        pending_ = TrayCommand::ToggleGeneration;
    }
    g_dbus_method_invocation_return_value(invocation, nullptr);
}

GVariant* SystemTray::onSniGetProperty(const char* prop) {
    auto buildDuckPixmapArray = []() -> GVariant* {
        GVariantBuilder pixmaps;
        g_variant_builder_init(&pixmaps, G_VARIANT_TYPE("a(iiay)"));
        std::vector<uint8_t> bytes(kAppIconWidth * kAppIconHeight * 4);
        for (size_t i = 0; i < kAppIconWidth * kAppIconHeight; ++i) {
            uint32_t argb = kAppIconArgb[i];
            bytes[i * 4 + 0] = static_cast<uint8_t>((argb >> 24) & 0xFF);
            bytes[i * 4 + 1] = static_cast<uint8_t>((argb >> 16) & 0xFF);
            bytes[i * 4 + 2] = static_cast<uint8_t>((argb >> 8) & 0xFF);
            bytes[i * 4 + 3] = static_cast<uint8_t>(argb & 0xFF);
        }
        GVariant* byteArray = g_variant_new_fixed_array(
            G_VARIANT_TYPE_BYTE, bytes.data(), bytes.size(), sizeof(uint8_t));
        g_variant_builder_add(&pixmaps, "(ii@ay)",
                              static_cast<gint32>(kAppIconWidth),
                              static_cast<gint32>(kAppIconHeight),
                              byteArray);
        return g_variant_builder_end(&pixmaps);
    };

    if (std::strcmp(prop, "Category") == 0) return g_variant_new_string("ApplicationStatus");
    if (std::strcmp(prop, "Id") == 0)       return g_variant_new_string("lfg-linux");
    if (std::strcmp(prop, "Title") == 0) {
        if (state_.generating) {
            std::string t = "LWFG: " + std::to_string(state_.capFps) + " -> " + std::to_string(state_.outFps) + " FPS";
            return g_variant_new_string(t.c_str());
        }
        return g_variant_new_string("LWFG");
    }
    if (std::strcmp(prop, "Status") == 0)          return g_variant_new_string("Active");
    if (std::strcmp(prop, "WindowId") == 0)        return g_variant_new_int32(state_.windowId);
    if (std::strcmp(prop, "IconName") == 0)        return g_variant_new_string("lfg-linux");
    if (std::strcmp(prop, "IconPixmap") == 0)      return buildDuckPixmapArray();
    if (std::strcmp(prop, "OverlayIconName") == 0) return g_variant_new_string(state_.generating ? "media-playback-start" : "");
    if (std::strcmp(prop, "AttentionIconName") == 0) return g_variant_new_string("lfg-linux");
    if (std::strcmp(prop, "ItemIsMenu") == 0)      return g_variant_new_boolean(FALSE);
    if (std::strcmp(prop, "Menu") == 0)            return g_variant_new_object_path("/MenuBar");
    if (std::strcmp(prop, "ToolTip") == 0) {
        std::string modeDesc = state_.adaptive
            ? ("Adaptive (" + std::to_string(state_.targetFps) + " FPS)")
            : (std::to_string(state_.multiplier) + "X");
        std::string sub = state_.generating
            ? ("Active [" + modeDesc + "] | " +
               std::to_string(state_.capFps) + " -> " + std::to_string(state_.outFps) +
               " | Shortcut: " + state_.hotkeyLabel)
            : ("Stopped [" + modeDesc + "] | Shortcut: " + state_.hotkeyLabel + " | Click icon to Show/Hide");
        return g_variant_new("(s@a(iiay)ss)", "lfg-linux", buildDuckPixmapArray(),
                             "LWFG", sub.c_str());
    }
    return nullptr;
}

GVariant* SystemTray::buildMenuLayoutVariant() const {
    auto makeItem = [](int32_t id, const char* label, bool separator = false) -> GVariant* {
        GVariantBuilder props;
        g_variant_builder_init(&props, G_VARIANT_TYPE("a{sv}"));
        if (separator) {
            g_variant_builder_add(&props, "{sv}", "type", g_variant_new_string("separator"));
        } else {
            g_variant_builder_add(&props, "{sv}", "label", g_variant_new_string(label));
            g_variant_builder_add(&props, "{sv}", "enabled", g_variant_new_boolean(TRUE));
            g_variant_builder_add(&props, "{sv}", "visible", g_variant_new_boolean(TRUE));
        }
        GVariantBuilder children;
        g_variant_builder_init(&children, G_VARIANT_TYPE("av"));
        return g_variant_new("(ia{sv}av)", id, &props, &children);
    };

    GVariantBuilder rootProps;
    g_variant_builder_init(&rootProps, G_VARIANT_TYPE("a{sv}"));
    g_variant_builder_add(&rootProps, "{sv}", "children-display", g_variant_new_string("submenu"));

    GVariantBuilder children;
    g_variant_builder_init(&children, G_VARIANT_TYPE("av"));

    std::string showHideText = state_.windowVisible ? "Hide Control Panel to Tray" : "Show Control Panel";
    std::string toggleText = (state_.generating ? "Stop Frame Generation (" : "Start Frame Generation (") + state_.hotkeyLabel + ")";
    std::string modeName = state_.adaptive ? ("Adaptive " + std::to_string(state_.targetFps) + " FPS")
                                           : (std::to_string(state_.multiplier) + "X");
    std::string modeText = "Switch Mode (Current: " + modeName + ")";

    g_variant_builder_add(&children, "v", makeItem(1, showHideText.c_str()));
    g_variant_builder_add(&children, "v", makeItem(2, toggleText.c_str()));
    g_variant_builder_add(&children, "v", makeItem(3, modeText.c_str()));
    g_variant_builder_add(&children, "v", makeItem(4, "Select Target Window"));
    g_variant_builder_add(&children, "v", makeItem(5, "", true));
    g_variant_builder_add(&children, "v", makeItem(6, "Quit LWFG"));

    return g_variant_new("(ia{sv}av)", 0, &rootProps, &children);
}

void SystemTray::onMenuMethodCall(const char* method, GVariant* parameters, GDBusMethodInvocation* invocation) {
    auto handleId = [&](gint32 id) {
        if (id == 1)      pending_ = TrayCommand::ToggleWindow;
        else if (id == 2) pending_ = TrayCommand::ToggleGeneration;
        else if (id == 3) pending_ = TrayCommand::CycleMode;
        else if (id == 4) pending_ = TrayCommand::SelectWindow;
        else if (id == 6) pending_ = TrayCommand::Quit;
    };

    if (std::strcmp(method, "GetLayout") == 0) {
        GVariant* layout = buildMenuLayoutVariant();
        g_dbus_method_invocation_return_value(invocation, g_variant_new("(u@*)", menuRevision_, layout));
    } else if (std::strcmp(method, "GetGroupProperties") == 0) {
        GVariantBuilder b;
        g_variant_builder_init(&b, G_VARIANT_TYPE("a(ia{sv})"));
        g_dbus_method_invocation_return_value(invocation, g_variant_new("(a(ia{sv}))", &b));
    } else if (std::strcmp(method, "GetProperty") == 0) {
        g_dbus_method_invocation_return_value(invocation, g_variant_new("(v)", g_variant_new_string("")));
    } else if (std::strcmp(method, "Event") == 0) {
        gint32 id = 0;
        const gchar* eventId = nullptr;
        GVariant* data = nullptr;
        guint32 timestamp = 0;
        g_variant_get(parameters, "(i&svu)", &id, &eventId, &data, &timestamp);
        if (data) g_variant_unref(data);
        if (eventId && std::strcmp(eventId, "clicked") == 0) handleId(id);
        g_dbus_method_invocation_return_value(invocation, nullptr);
    } else if (std::strcmp(method, "EventGroup") == 0) {
        GVariantIter* iter = nullptr;
        g_variant_get(parameters, "(a(isvu))", &iter);
        gint32 id = 0;
        const gchar* eventId = nullptr;
        GVariant* data = nullptr;
        guint32 timestamp = 0;
        while (g_variant_iter_loop(iter, "(i&svu)", &id, &eventId, &data, &timestamp)) {
            if (eventId && std::strcmp(eventId, "clicked") == 0) handleId(id);
        }
        if (iter) g_variant_iter_free(iter);
        GVariantBuilder errIds;
        g_variant_builder_init(&errIds, G_VARIANT_TYPE("ai"));
        g_dbus_method_invocation_return_value(invocation, g_variant_new("(ai)", &errIds));
    } else if (std::strcmp(method, "AboutToShow") == 0) {
        g_dbus_method_invocation_return_value(invocation, g_variant_new("(b)", FALSE));
    } else if (std::strcmp(method, "AboutToShowGroup") == 0) {
        GVariantBuilder b1, b2;
        g_variant_builder_init(&b1, G_VARIANT_TYPE("ai"));
        g_variant_builder_init(&b2, G_VARIANT_TYPE("ai"));
        g_dbus_method_invocation_return_value(invocation, g_variant_new("(aiai)", &b1, &b2));
    } else {
        g_dbus_method_invocation_return_value(invocation, nullptr);
    }
}

GVariant* SystemTray::onMenuGetProperty(const char* prop) {
    if (std::strcmp(prop, "Version") == 0)       return g_variant_new_uint32(3);
    if (std::strcmp(prop, "TextDirection") == 0) return g_variant_new_string("ltr");
    if (std::strcmp(prop, "Status") == 0)        return g_variant_new_string("normal");
    if (std::strcmp(prop, "IconThemePath") == 0) {
        GVariantBuilder b;
        g_variant_builder_init(&b, G_VARIANT_TYPE("as"));
        return g_variant_new("as", &b);
    }
    return nullptr;
}

}  // namespace lfg::present
