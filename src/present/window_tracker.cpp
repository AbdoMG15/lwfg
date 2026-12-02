#include "lfg/present/window_tracker.hpp"
#include "lfg/utils/path_utils.hpp"

#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <thread>

namespace lfg::present {

namespace {

bool isLfgWindow(const std::string& caption, const std::string& cls, const std::string& appId) {
    if (caption == "LWFG" || caption.find("LWFG") != std::string::npos ||
        caption.find("LFG") != std::string::npos || caption.find("Overlay") != std::string::npos) {
        return true;
    }
    if (cls == "lfg" || cls == "LFG" || cls == "lfg-linux" ||
        appId == "lfg" || appId == "lfg-linux") {
        return true;
    }
    return false;
}

// Minimal JSON field extraction helpers for Hyprland / Sway IPC JSON payloads.
size_t findMatchingDelim(const std::string& s, size_t openPos, char openCh, char closeCh) {
    int depth = 0;
    bool inStr = false;
    for (size_t i = openPos; i < s.size(); ++i) {
        char c = s[i];
        if (c == '"' && (i == 0 || s[i - 1] != '\\')) inStr = !inStr;
        if (inStr) continue;
        if (c == openCh) ++depth;
        else if (c == closeCh && --depth == 0) return i;
    }
    return std::string::npos;
}

bool findJsonValueStart(const std::string& obj, const std::string& key, size_t& outPos) {
    const std::string pat = "\"" + key + "\"";
    size_t pos = 0;
    bool inStr = false;
    int objDepth = 0;
    for (size_t i = 0; i < obj.size(); ++i) {
        char c = obj[i];
        if (c == '"' && (i == 0 || obj[i - 1] != '\\')) {
            if (!inStr && objDepth == 1 && obj.compare(i, pat.size(), pat) == 0) {
                pos = i + pat.size();
                while (pos < obj.size() && (obj[pos] == ' ' || obj[pos] == '\t' || obj[pos] == '\n' || obj[pos] == '\r')) ++pos;
                if (pos < obj.size() && obj[pos] == ':') {
                    ++pos;
                    while (pos < obj.size() && (obj[pos] == ' ' || obj[pos] == '\t' || obj[pos] == '\n' || obj[pos] == '\r')) ++pos;
                    outPos = pos;
                    return pos < obj.size();
                }
            }
            inStr = !inStr;
        } else if (!inStr) {
            if (c == '{') ++objDepth;
            else if (c == '}') --objDepth;
        }
    }
    return false;
}

std::string jsonGetString(const std::string& obj, const std::string& key) {
    size_t p = 0;
    if (!findJsonValueStart(obj, key, p) || obj[p] != '"') return {};
    ++p;
    std::string out;
    while (p < obj.size()) {
        char c = obj[p++];
        if (c == '\\' && p < obj.size()) {
            char esc = obj[p++];
            if (esc == 'n') out.push_back('\n');
            else if (esc == 't') out.push_back('\t');
            else out.push_back(esc);
        } else if (c == '"') {
            break;
        } else {
            out.push_back(c);
        }
    }
    return out;
}

bool jsonGetInt(const std::string& obj, const std::string& key, int32_t& outVal) {
    size_t p = 0;
    if (!findJsonValueStart(obj, key, p)) return false;
    char* end = nullptr;
    long v = std::strtol(obj.c_str() + p, &end, 10);
    if (end == obj.c_str() + p) return false;
    outVal = static_cast<int32_t>(v);
    return true;
}

bool jsonGetBool(const std::string& obj, const std::string& key, bool defaultVal = false) {
    size_t p = 0;
    if (!findJsonValueStart(obj, key, p)) return defaultVal;
    if (obj.compare(p, 4, "true") == 0) return true;
    if (obj.compare(p, 5, "false") == 0) return false;
    int32_t iv = 0;
    if (jsonGetInt(obj, key, iv)) return iv != 0;
    return defaultVal;
}

bool jsonGetIntPair(const std::string& obj, const std::string& key, int32_t& a, int32_t& b) {
    size_t p = 0;
    if (!findJsonValueStart(obj, key, p) || obj[p] != '[') return false;
    size_t close = findMatchingDelim(obj, p, '[', ']');
    if (close == std::string::npos) return false;
    std::string arr = obj.substr(p + 1, close - p - 1);
    char* end1 = nullptr;
    long v1 = std::strtol(arr.c_str(), &end1, 10);
    if (end1 == arr.c_str()) return false;
    const char* comma = std::strchr(end1, ',');
    if (!comma) return false;
    char* end2 = nullptr;
    long v2 = std::strtol(comma + 1, &end2, 10);
    if (end2 == comma + 1) return false;
    a = static_cast<int32_t>(v1);
    b = static_cast<int32_t>(v2);
    return true;
}

std::string jsonGetObject(const std::string& obj, const std::string& key) {
    size_t p = 0;
    if (!findJsonValueStart(obj, key, p) || obj[p] != '{') return {};
    size_t close = findMatchingDelim(obj, p, '{', '}');
    if (close == std::string::npos) return {};
    return obj.substr(p, close - p + 1);
}

std::vector<std::string> splitJsonObjectArray(const std::string& arrText) {
    std::vector<std::string> res;
    size_t firstBrk = arrText.find('[');
    if (firstBrk == std::string::npos) return res;
    size_t lastBrk = findMatchingDelim(arrText, firstBrk, '[', ']');
    if (lastBrk == std::string::npos) return res;
    size_t i = firstBrk + 1;
    while (i < lastBrk) {
        if (arrText[i] == '{') {
            size_t close = findMatchingDelim(arrText, i, '{', '}');
            if (close == std::string::npos) break;
            res.push_back(arrText.substr(i, close - i + 1));
            i = close + 1;
        } else {
            ++i;
        }
    }
    return res;
}

std::string queryUnixStreamSocket(const std::string& sockPath, const char* req, size_t reqLen) {
    int fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) return {};

    struct timeval tv{};
    tv.tv_sec = 0;
    tv.tv_usec = 120000;
    ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    ::setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    if (sockPath.size() >= sizeof(addr.sun_path)) {
        ::close(fd);
        return {};
    }
    std::snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", sockPath.c_str());
    if (::connect(fd, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) != 0) {
        ::close(fd);
        return {};
    }

    size_t sent = 0;
    while (sent < reqLen) {
        ssize_t n = ::write(fd, req + sent, reqLen - sent);
        if (n <= 0) { ::close(fd); return {}; }
        sent += static_cast<size_t>(n);
    }

    std::string out;
    char buf[4096];
    while (true) {
        ssize_t n = ::read(fd, buf, sizeof(buf));
        if (n <= 0) break;
        out.append(buf, static_cast<size_t>(n));
    }
    ::close(fd);
    return out;
}

std::string hyprSocketPath() {
    const char* sig = std::getenv("HYPRLAND_INSTANCE_SIGNATURE");
    if (!sig || sig[0] == '\0') return {};
    if (const char* xdg = std::getenv("XDG_RUNTIME_DIR"); xdg && xdg[0] != '\0') {
        std::string p = (std::filesystem::path(xdg) / "hypr" / sig / ".socket.sock").string();
        if (::access(p.c_str(), F_OK) == 0) return p;
    }
    std::string legacy = std::string("/tmp/hypr/") + sig + "/.socket.sock";
    if (::access(legacy.c_str(), F_OK) == 0) return legacy;
    return {};
}

ActiveWindowDesc parseHyprClient(const std::string& obj) {
    ActiveWindowDesc w;
    w.resourceClass = jsonGetString(obj, "class");
    w.appId = w.resourceClass;
    w.title = jsonGetString(obj, "title");
    jsonGetIntPair(obj, "at", w.x, w.y);
    jsonGetIntPair(obj, "size", w.width, w.height);
    return w;
}

std::optional<ActiveWindowDesc> queryActiveHyprland() {
    const std::string sock = hyprSocketPath();
    if (sock.empty()) return std::nullopt;

    const std::string activeJson = queryUnixStreamSocket(sock, "j/activewindow", 14);
    if (!activeJson.empty() && activeJson.find('{') != std::string::npos) {
        ActiveWindowDesc aw = parseHyprClient(activeJson);
        if (!aw.title.empty() || !aw.resourceClass.empty()) {
            if (!isLfgWindow(aw.title, aw.resourceClass, aw.appId)) {
                return aw;
            }
        }
    }

    const std::string clientsJson = queryUnixStreamSocket(sock, "j/clients", 9);
    for (const auto& obj : splitJsonObjectArray(clientsJson)) {
        if (!jsonGetBool(obj, "mapped", true) || jsonGetBool(obj, "hidden", false)) continue;
        ActiveWindowDesc w = parseHyprClient(obj);
        if (w.width <= 0 || w.height <= 0) continue;
        if (!isLfgWindow(w.title, w.resourceClass, w.appId)) {
            return w;
        }
    }
    return std::nullopt;
}

std::string querySwayTree() {
    const char* sock = std::getenv("SWAYSOCK");
    if (!sock || sock[0] == '\0') return {};

    int fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) return {};

    struct timeval tv{};
    tv.tv_sec = 0;
    tv.tv_usec = 120000;
    ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    ::setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    if (std::strlen(sock) >= sizeof(addr.sun_path)) { ::close(fd); return {}; }
    std::snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", sock);
    if (::connect(fd, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) != 0) {
        ::close(fd);
        return {};
    }

    char hdr[14] = {'i','3','-','i','p','c', 0,0,0,0, 4,0,0,0};
    if (::write(fd, hdr, sizeof(hdr)) != sizeof(hdr)) {
        ::close(fd);
        return {};
    }

    char replyHdr[14]{};
    size_t got = 0;
    while (got < sizeof(replyHdr)) {
        ssize_t n = ::read(fd, replyHdr + got, sizeof(replyHdr) - got);
        if (n <= 0) { ::close(fd); return {}; }
        got += static_cast<size_t>(n);
    }
    uint32_t payloadLen = 0;
    std::memcpy(&payloadLen, replyHdr + 6, 4);
    if (payloadLen == 0 || payloadLen > 8u * 1024u * 1024u) {
        ::close(fd);
        return {};
    }

    std::string payload(payloadLen, '\0');
    size_t readBytes = 0;
    while (readBytes < payloadLen) {
        ssize_t n = ::read(fd, payload.data() + readBytes, payloadLen - readBytes);
        if (n <= 0) break;
        readBytes += static_cast<size_t>(n);
    }
    ::close(fd);
    payload.resize(readBytes);
    return payload;
}

void collectSwayLeafWindows(const std::string& json, std::vector<ActiveWindowDesc>& out,
                            std::optional<ActiveWindowDesc>& focusedOut) {
    auto scanArray = [&](const std::string& key) {
        size_t p = 0;
        if (!findJsonValueStart(json, key, p) || json[p] != '[') return;
        size_t close = findMatchingDelim(json, p, '[', ']');
        if (close == std::string::npos) return;
        for (const auto& child : splitJsonObjectArray(json.substr(p, close - p + 1))) {
            collectSwayLeafWindows(child, out, focusedOut);
        }
    };

    const std::string rectObj = jsonGetObject(json, "rect");
    const std::string appId = jsonGetString(json, "app_id");
    const std::string wpObj = jsonGetObject(json, "window_properties");
    const std::string winCls = !wpObj.empty() ? jsonGetString(wpObj, "class") : appId;
    const std::string name = jsonGetString(json, "name");
    const bool visible = jsonGetBool(json, "visible", false);
    const bool focused = jsonGetBool(json, "focused", false);

    if (!rectObj.empty() && (!appId.empty() || !winCls.empty())) {
        ActiveWindowDesc d;
        d.appId = !appId.empty() ? appId : winCls;
        d.resourceClass = winCls;
        d.title = name;
        jsonGetInt(rectObj, "x", d.x);
        jsonGetInt(rectObj, "y", d.y);
        jsonGetInt(rectObj, "width", d.width);
        jsonGetInt(rectObj, "height", d.height);
        if (d.width > 0 && d.height > 0 && !isLfgWindow(d.title, d.resourceClass, d.appId)) {
            if (focused && !focusedOut.has_value()) focusedOut = d;
            if (visible) out.push_back(d);
        }
    }
    scanArray("nodes");
    scanArray("floating_nodes");
}

std::optional<ActiveWindowDesc> queryActiveSway() {
    const std::string tree = querySwayTree();
    if (tree.empty()) return std::nullopt;
    std::vector<ActiveWindowDesc> visible;
    std::optional<ActiveWindowDesc> focused;
    collectSwayLeafWindows(tree, visible, focused);
    if (focused.has_value()) return focused;
    if (!visible.empty()) return visible.front();
    return std::nullopt;
}

const char* kActiveWinIntrospectionXml =
    "<node>"
    "  <interface name='org.lfg.ActiveWindow'>"
    "    <method name='Report'>"
    "      <arg type='s' name='appId' direction='in'/>"
    "      <arg type='s' name='resClass' direction='in'/>"
    "      <arg type='s' name='title' direction='in'/>"
    "      <arg type='i' name='x' direction='in'/>"
    "      <arg type='i' name='y' direction='in'/>"
    "      <arg type='i' name='w' direction='in'/>"
    "      <arg type='i' name='h' direction='in'/>"
    "    </method>"
    "  </interface>"
    "</node>";

struct ActiveWinReplyState {
    bool received = false;
    ActiveWindowDesc desc;
};

void onActiveWinMethodCall(GDBusConnection*, const gchar*, const gchar*, const gchar*,
                           const gchar* methodName, GVariant* parameters,
                           GDBusMethodInvocation* invocation, gpointer userData) {
    auto* state = static_cast<ActiveWinReplyState*>(userData);
    if (state && std::strcmp(methodName, "Report") == 0) {
        const gchar* appId = nullptr;
        const gchar* resClass = nullptr;
        const gchar* title = nullptr;
        gint32 x = 0, y = 0, w = 0, h = 0;
        g_variant_get(parameters, "(&s&s&siiii)", &appId, &resClass, &title, &x, &y, &w, &h);
        state->desc.appId = appId ? appId : "";
        state->desc.resourceClass = resClass ? resClass : "";
        state->desc.title = title ? title : "";
        state->desc.x = x;
        state->desc.y = y;
        state->desc.width = w;
        state->desc.height = h;
        state->received = true;
    }
    g_dbus_method_invocation_return_value(invocation, nullptr);
}

const GDBusInterfaceVTable kActiveWinVTable = {
    onActiveWinMethodCall, nullptr, nullptr, {nullptr}
};

std::optional<ActiveWindowDesc> queryActiveKde(GDBusConnection* bus) {
    if (!bus) return std::nullopt;
    const gchar* uniqueName = g_dbus_connection_get_unique_name(bus);
    if (!uniqueName || uniqueName[0] == '\0') return std::nullopt;

    GError* err = nullptr;
    GDBusNodeInfo* nodeInfo = g_dbus_node_info_new_for_xml(kActiveWinIntrospectionXml, &err);
    if (!nodeInfo) {
        if (err) g_error_free(err);
        return std::nullopt;
    }

    ActiveWinReplyState state{};
    guint regId = g_dbus_connection_register_object(
        bus, "/org/lfg/ActiveWindow", nodeInfo->interfaces[0],
        &kActiveWinVTable, &state, nullptr, &err);
    if (regId == 0) {
        if (err) g_error_free(err);
        g_dbus_node_info_unref(nodeInfo);
        return std::nullopt;
    }

    const std::string jsPath =
        (lfg::utils::runtimeDirPath() / ("active_win_" + std::to_string(::getpid()) + ".js")).string();
    const std::string pluginName = "lfg_active_win_" + std::to_string(::getpid());
    const std::string safeBus = lfg::utils::escapeJsString(uniqueName);
    {
        std::ofstream js(jsPath, std::ios::trunc);
        if (!js.is_open()) {
            g_dbus_connection_unregister_object(bus, regId);
            g_dbus_node_info_unref(nodeInfo);
            return std::nullopt;
        }
        js << "(function() {\n"
           << "    function isCandidate(w) {\n"
           << "        if (!w) return false;\n"
           << "        if (w.deleted || w.minimized || w.specialWindow || w.desktopWindow || w.dock || w.toolbar || w.menu || w.popupWindow || w.tooltip || w.notification || w.onScreenDisplay) return false;\n"
           << "        var cap = String(w.caption || '');\n"
           << "        var cls = String(w.resourceClass || '');\n"
           << "        var df  = String(w.desktopFileName || '');\n"
           << "        if (cap.length === 0 && cls.length === 0 && df.length === 0) return false;\n"
           << "        if (cap === 'LWFG' || cap.indexOf('LWFG') !== -1 || cap.indexOf('LFG Frame Generation') !== -1 || cap.indexOf('LFG Overlay') !== -1) return false;\n"
           << "        if (cls === 'lfg' || cls === 'LFG' || cls === 'lfg-linux' || df === 'lfg' || df === 'lfg-linux') return false;\n"
           << "        return true;\n"
           << "    }\n"
           << "    var target = workspace.activeWindow;\n"
           << "    if (!isCandidate(target)) {\n"
           << "        target = null;\n"
           << "        var order = workspace.stackingOrder;\n"
           << "        if (order && order.length) {\n"
           << "            for (var i = order.length - 1; i >= 0; --i) {\n"
           << "                if (isCandidate(order[i])) { target = order[i]; break; }\n"
           << "            }\n"
           << "        }\n"
           << "    }\n"
           << "    if (target) {\n"
           << "        var df = String(target.desktopFileName || '');\n"
           << "        var rc = String(target.resourceClass || '');\n"
           << "        var appId = (df.length > 0) ? df : rc;\n"
           << "        var title = String(target.caption || '');\n"
           << "        var g = target.clientGeometry || target.frameGeometry;\n"
           << "        var x = g ? Math.round(g.x) : 0;\n"
           << "        var y = g ? Math.round(g.y) : 0;\n"
           << "        var w = g ? Math.round(g.width) : 0;\n"
           << "        var h = g ? Math.round(g.height) : 0;\n"
           << "        callDBus('" << safeBus << "', '/org/lfg/ActiveWindow', 'org.lfg.ActiveWindow', 'Report', appId, rc, title, x, y, w, h);\n"
           << "    } else {\n"
           << "        callDBus('" << safeBus << "', '/org/lfg/ActiveWindow', 'org.lfg.ActiveWindow', 'Report', '', '', '', 0, 0, 0, 0);\n"
           << "    }\n"
           << "})();\n";
    }

    GVariant* unloadReply = g_dbus_connection_call_sync(
        bus, "org.kde.KWin", "/Scripting", "org.kde.kwin.Scripting", "unloadScript",
        g_variant_new("(s)", pluginName.c_str()), nullptr, G_DBUS_CALL_FLAGS_NONE, 300, nullptr, nullptr);
    if (unloadReply) g_variant_unref(unloadReply);

    GVariant* loadReply = g_dbus_connection_call_sync(
        bus, "org.kde.KWin", "/Scripting", "org.kde.kwin.Scripting", "loadScript",
        g_variant_new("(ss)", jsPath.c_str(), pluginName.c_str()),
        G_VARIANT_TYPE("(i)"), G_DBUS_CALL_FLAGS_NONE, 600, nullptr, &err);
    if (!loadReply) {
        if (err) g_error_free(err);
        std::remove(jsPath.c_str());
        g_dbus_connection_unregister_object(bus, regId);
        g_dbus_node_info_unref(nodeInfo);
        return std::nullopt;
    }

    gint32 scriptId = -1;
    g_variant_get(loadReply, "(i)", &scriptId);
    g_variant_unref(loadReply);

    std::string paths[2] = {
        "/Scripting/Script" + std::to_string(scriptId),
        "/" + std::to_string(scriptId)
    };
    for (const auto& sp : paths) {
        GVariant* r = g_dbus_connection_call_sync(
            bus, "org.kde.KWin", sp.c_str(), "org.kde.kwin.Script", "run",
            nullptr, nullptr, G_DBUS_CALL_FLAGS_NONE, 400, nullptr, nullptr);
        if (r) { g_variant_unref(r); break; }
    }

    auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(160);
    while (!state.received && std::chrono::steady_clock::now() < deadline) {
        while (g_main_context_iteration(nullptr, FALSE)) {}
        if (!state.received) std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }

    GVariant* unloadAfter = g_dbus_connection_call_sync(
        bus, "org.kde.KWin", "/Scripting", "org.kde.kwin.Scripting", "unloadScript",
        g_variant_new("(s)", pluginName.c_str()), nullptr, G_DBUS_CALL_FLAGS_NONE, 300, nullptr, nullptr);
    if (unloadAfter) g_variant_unref(unloadAfter);

    std::remove(jsPath.c_str());
    g_dbus_connection_unregister_object(bus, regId);
    g_dbus_node_info_unref(nodeInfo);

    if (state.received && (!state.desc.appId.empty() || !state.desc.title.empty())) {
        return state.desc;
    }
    return std::nullopt;
}

const char* kTargetInfoIntrospectionXml = R"XML(
<node>
  <interface name="org.lfg.TargetInfo">
    <method name="ReportRect">
      <arg name="x" type="i" direction="in"/>
      <arg name="y" type="i" direction="in"/>
      <arg name="w" type="i" direction="in"/>
      <arg name="h" type="i" direction="in"/>
      <arg name="isMax" type="i" direction="in"/>
    </method>
  </interface>
</node>
)XML";

void targetInfoMethodCall(GDBusConnection*, const gchar*, const gchar*, const gchar*,
                          const gchar* methodName, GVariant* parameters,
                          GDBusMethodInvocation* invocation, gpointer userData) {
    auto* out = static_cast<WindowPlacement*>(userData);
    if (out && std::strcmp(methodName, "ReportRect") == 0) {
        gint32 rx = 0, ry = 0, rw = 0, rh = 0, isMax = 0;
        g_variant_get(parameters, "(iiiii)", &rx, &ry, &rw, &rh, &isMax);
        out->received = true;
        out->isMaximized = (isMax != 0);
        out->x = rx;
        out->y = ry;
    }
    g_dbus_method_invocation_return_value(invocation, nullptr);
}

const GDBusInterfaceVTable kTargetInfoVTable = {
    targetInfoMethodCall, nullptr, nullptr, {nullptr}
};

WindowPlacement matchBySize(const std::vector<ActiveWindowDesc>& candidates,
                            const MonitorRect& mon, uint32_t capW, uint32_t capH) {
    int bestErr = 1000000;
    const ActiveWindowDesc* best = nullptr;
    for (const auto& c : candidates) {
        const int dw = std::abs(c.width - static_cast<int>(capW));
        const int dh = std::abs(c.height - static_cast<int>(capH));
        if (dw <= 48 && dh <= 96) {
            int err = dw + dh;
            if (err < bestErr) {
                bestErr = err;
                best = &c;
            }
        }
    }
    if (!best) return {};
    WindowPlacement wp;
    wp.received = true;
    wp.x = best->x;
    wp.y = best->y;
    wp.isMaximized = (best->width >= static_cast<int>(mon.width) - 64 &&
                      best->height >= static_cast<int>(mon.height) - 128);
    return wp;
}

}  // namespace

std::optional<ActiveWindowDesc> queryActiveDesktopWindow(GDBusConnection* bus) {
    if (auto hypr = queryActiveHyprland()) return hypr;
    if (auto sway = queryActiveSway()) return sway;
    return queryActiveKde(bus);
}

WindowPlacement queryOrAlignTargetWindow(const std::vector<MonitorRect>& monitors,
                                         const MonitorRect& mon,
                                         int preferredDisplay,
                                         uint32_t capW, uint32_t capH,
                                         bool centerIfFloating,
                                         GDBusConnection* existingBus) {
    if (!hyprSocketPath().empty()) {
        const std::string sock = hyprSocketPath();
        const std::string clientsJson = queryUnixStreamSocket(sock, "j/clients", 9);
        std::vector<ActiveWindowDesc> wins;
        for (const auto& obj : splitJsonObjectArray(clientsJson)) {
            if (!jsonGetBool(obj, "mapped", true) || jsonGetBool(obj, "hidden", false)) continue;
            ActiveWindowDesc w = parseHyprClient(obj);
            if (!isLfgWindow(w.title, w.resourceClass, w.appId)) wins.push_back(std::move(w));
        }
        WindowPlacement wp = matchBySize(wins, mon, capW, capH);
        if (wp.received) return wp;
    }

    if (const char* swaySock = std::getenv("SWAYSOCK"); swaySock && swaySock[0] != '\0') {
        const std::string tree = querySwayTree();
        if (!tree.empty()) {
            std::vector<ActiveWindowDesc> wins;
            std::optional<ActiveWindowDesc> unused;
            collectSwayLeafWindows(tree, wins, unused);
            WindowPlacement wp = matchBySize(wins, mon, capW, capH);
            if (wp.received) return wp;
        }
    }

    WindowPlacement placement{};
    GDBusConnection* bus = existingBus;
    bool unrefBus = false;
    if (!bus) {
        GError* err = nullptr;
        bus = g_bus_get_sync(G_BUS_TYPE_SESSION, nullptr, &err);
        if (!bus) {
            if (err) g_error_free(err);
            return placement;
        }
        unrefBus = true;
    }

    const char* uniqueBusName = g_dbus_connection_get_unique_name(bus);
    GError* err = nullptr;
    GDBusNodeInfo* nodeInfo = g_dbus_node_info_new_for_xml(kTargetInfoIntrospectionXml, &err);
    if (err) { g_error_free(err); err = nullptr; }

    guint regId = 0;
    if (nodeInfo && nodeInfo->interfaces && nodeInfo->interfaces[0] && uniqueBusName) {
        regId = g_dbus_connection_register_object(
            bus, "/LfgTargetInfo", nodeInfo->interfaces[0], &kTargetInfoVTable, &placement, nullptr, nullptr);
    }

    const std::string jsPath =
        (lfg::utils::runtimeDirPath() / ("center_win_" + std::to_string(::getpid()) + ".js")).string();
    const std::string safeBus = uniqueBusName ? lfg::utils::escapeJsString(uniqueBusName) : std::string{};
    {
        std::ofstream out(jsPath, std::ios::trunc);
        if (!out.is_open()) {
            if (regId) g_dbus_connection_unregister_object(bus, regId);
            if (nodeInfo) g_dbus_node_info_unref(nodeInfo);
            if (unrefBus) g_object_unref(bus);
            return placement;
        }
        out << "const mons = [\n";
        for (const auto& m : monitors) {
            out << "    { x: " << m.x << ", y: " << m.y
                << ", width: " << m.width << ", height: " << m.height << " },\n";
        }
        out << "];\n"
            << "const wins = workspace.stackingOrder;\n"
            << "for (let i = wins.length - 1; i >= 0; --i) {\n"
            << "    const w = wins[i];\n"
            << "    if (!w || w.specialWindow || w.minimized) continue;\n"
            << "    const cap = String(w.caption || '');\n"
            << "    const cls = String(w.resourceClass || '');\n"
            << "    const df  = String(w.desktopFileName || '');\n"
            << "    if (cap === 'LWFG' || cap.indexOf('LWFG') !== -1 || cap.indexOf('LFG') !== -1 || cap.indexOf('Overlay') !== -1) continue;\n"
            << "    if (cls === 'lfg' || cls === 'LFG' || cls === 'lfg-linux' || df === 'lfg' || df === 'lfg-linux') continue;\n"
            << "    const fg = w.frameGeometry;\n"
            << "    const cg = w.clientGeometry ? w.clientGeometry : fg;\n"
            << "    const fw = Math.round(fg.width);\n"
            << "    const fh = Math.round(fg.height);\n"
            << "    const cw = Math.round(cg.width);\n"
            << "    const ch = Math.round(cg.height);\n"
            << "    const errClient = Math.abs(cw - " << capW << ") + Math.abs(ch - " << capH << ");\n"
            << "    const errFrame  = Math.abs(fw - " << capW << ") + Math.abs(fh - " << capH << ");\n"
            << "    const matchClient = (Math.abs(cw - " << capW << ") <= 24 && Math.abs(ch - " << capH << ") <= 24);\n"
            << "    const matchFrame  = (Math.abs(fw - " << capW << ") <= 48 && Math.abs(fh - " << capH << ") <= 96);\n"
            << "    if (!matchClient && !matchFrame) continue;\n"
            << "    const useClient = (errClient <= errFrame);\n"
            << "    let targetMon = { x: " << mon.x << ", y: " << mon.y
            << ", width: " << mon.width << ", height: " << mon.height << " };\n"
            << "    if (" << preferredDisplay << " < 0 && mons.length > 0) {\n"
            << "        const wcx = Math.round(cg.x + cw / 2);\n"
            << "        const wcy = Math.round(cg.y + ch / 2);\n"
            << "        for (let m = 0; m < mons.length; ++m) {\n"
            << "            if (wcx >= mons[m].x && wcx < mons[m].x + mons[m].width &&\n"
            << "                wcy >= mons[m].y && wcy < mons[m].y + mons[m].height) {\n"
            << "                targetMon = mons[m]; break;\n"
            << "            }\n"
            << "        }\n"
            << "    }\n"
            << "    const isMax = Boolean(w.fullScreen) ||\n"
            << "                  (w.maximizeMode !== undefined && w.maximizeMode !== 0) ||\n"
            << "                  (fw >= targetMon.width - 64 && fh >= targetMon.height - 128);\n"
            << "    if (" << (centerIfFloating ? "true" : "false") << " && !isMax) {\n"
            << "        const offX = useClient ? Math.round(cg.x - fg.x) : 0;\n"
            << "        const offY = useClient ? Math.round(cg.y - fg.y) : 0;\n"
            << "        const targetX = targetMon.x + Math.round((targetMon.width - " << capW << ") / 2) - offX;\n"
            << "        const targetY = targetMon.y + Math.round((targetMon.height - " << capH << ") / 2) - offY;\n"
            << "        w.frameGeometry = { x: targetX, y: targetY, width: fw, height: fh };\n"
            << "    }\n"
            << "    const fg2 = w.frameGeometry;\n"
            << "    const cg2 = w.clientGeometry ? w.clientGeometry : fg2;\n"
            << "    const rx = Math.round(useClient ? cg2.x : fg2.x);\n"
            << "    const ry = Math.round(useClient ? cg2.y : fg2.y);\n";
        if (!safeBus.empty() && regId != 0) {
            out << "    try {\n"
                << "        callDBus('" << safeBus << "', '/LfgTargetInfo', 'org.lfg.TargetInfo',\n"
                << "                 'ReportRect', rx, ry, " << capW << ", " << capH << ", isMax ? 1 : 0);\n"
                << "    } catch (e) {}\n";
        }
        out << "    break;\n}\n";
    }

    const std::string pluginName = "lfg_center_target_" + std::to_string(::getpid());
    GVariant* unloadRes = g_dbus_connection_call_sync(
        bus, "org.kde.KWin", "/Scripting", "org.kde.kwin.Scripting", "unloadScript",
        g_variant_new("(s)", pluginName.c_str()), nullptr, G_DBUS_CALL_FLAGS_NONE, 200, nullptr, nullptr);
    if (unloadRes) g_variant_unref(unloadRes);

    GVariant* loadRes = g_dbus_connection_call_sync(
        bus, "org.kde.KWin", "/Scripting", "org.kde.kwin.Scripting", "loadScript",
        g_variant_new("(ss)", jsPath.c_str(), pluginName.c_str()), G_VARIANT_TYPE("(i)"),
        G_DBUS_CALL_FLAGS_NONE, 300, nullptr, nullptr);
    if (loadRes) {
        gint32 scriptId = -1;
        g_variant_get(loadRes, "(i)", &scriptId);
        g_variant_unref(loadRes);

        if (scriptId >= 0) {
            std::string scriptObj = "/Scripting/Script" + std::to_string(scriptId);
            GVariant* runRes = g_dbus_connection_call_sync(
                bus, "org.kde.KWin", scriptObj.c_str(), "org.kde.kwin.Script", "run",
                nullptr, nullptr, G_DBUS_CALL_FLAGS_NONE, 300, nullptr, nullptr);
            if (runRes) g_variant_unref(runRes);

            for (int waitMs = 0; waitMs < 35 && !placement.received; ++waitMs) {
                while (g_main_context_iteration(nullptr, FALSE)) {}
                if (!placement.received) ::usleep(1000);
            }

            GVariant* stopRes = g_dbus_connection_call_sync(
                bus, "org.kde.KWin", "/Scripting", "org.kde.kwin.Scripting", "unloadScript",
                g_variant_new("(s)", pluginName.c_str()), nullptr, G_DBUS_CALL_FLAGS_NONE, 200, nullptr, nullptr);
            if (stopRes) g_variant_unref(stopRes);
        }
    }

    if (regId) g_dbus_connection_unregister_object(bus, regId);
    if (nodeInfo) g_dbus_node_info_unref(nodeInfo);
    if (unrefBus) g_object_unref(bus);
    ::unlink(jsPath.c_str());
    return placement;
}

}  // namespace lfg::present
