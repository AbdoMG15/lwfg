#include "lfg/present/control_panel.hpp"
#include "lfg/present/app_icon.hpp"
#include "lfg/present/bitmap_font.hpp"
#include "lfg/options.hpp"
#include "lfg/utils/path_utils.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <unistd.h>
#include <xcb/randr.h>

#ifndef LFG_VERSION_STRING
#define LFG_VERSION_STRING "0.2.0"
#endif

namespace lfg::present {

namespace {

xcb_atom_t internAtom(xcb_connection_t* c, const char* name) {
    xcb_intern_atom_cookie_t cookie = xcb_intern_atom(c, 0, static_cast<uint16_t>(std::strlen(name)), name);
    xcb_generic_error_t* err = nullptr;
    xcb_intern_atom_reply_t* reply = xcb_intern_atom_reply(c, cookie, &err);
    if (err) { free(err); return static_cast<xcb_atom_t>(XCB_ATOM_NONE); }
    xcb_atom_t atom = reply ? reply->atom : static_cast<xcb_atom_t>(XCB_ATOM_NONE);
    free(reply);
    return atom;
}

std::string toUpper(std::string s) {
    for (char& c : s) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    return s;
}

std::string runCommandReadLine(const std::string& cmd) {
    FILE* pipe = ::popen(cmd.c_str(), "r");
    if (!pipe) return {};
    char buf[4096]{};
    std::string out;
    if (std::fgets(buf, sizeof(buf), pipe)) {
        out = buf;
    }
    int rc = ::pclose(pipe);
    if (rc != 0) return {};
    return lfg::utils::sanitizePathInput(out);
}

std::string readClipboardText() {
    const char* cmds[] = {
        "wl-paste --no-newline 2>/dev/null",
        "xclip -o -selection clipboard 2>/dev/null",
        "xsel -ob 2>/dev/null",
        "xclip -o 2>/dev/null",
        "xsel -o 2>/dev/null",
    };
    for (const char* cmd : cmds) {
        std::string res = runCommandReadLine(cmd);
        if (!res.empty()) return res;
    }
    return {};
}

std::string shellQuoteSingle(const std::string& s) {
    std::string out = "'";
    for (char c : s) {
        if (c == '\'') out += "'\\''";
        else out.push_back(c);
    }
    out.push_back('\'');
    return out;
}

std::string openNativeLosslessDialog(bool chooseFolder, const std::string& currentPath) {
    std::filesystem::path startDir;
    std::error_code ec;
    if (!currentPath.empty()) {
        std::filesystem::path cp(currentPath);
        if (std::filesystem::is_directory(cp, ec)) {
            startDir = cp;
        } else if (cp.has_parent_path() && std::filesystem::is_directory(cp.parent_path(), ec)) {
            startDir = cp.parent_path();
        }
    }
    if (startDir.empty()) {
        if (const char* home = std::getenv("HOME"); home && *home) {
            std::filesystem::path h(home);
            auto steamCommon1 = h / ".local" / "share" / "Steam" / "steamapps" / "common";
            auto steamCommon2 = h / ".steam" / "steam" / "steamapps" / "common";
            if (std::filesystem::is_directory(steamCommon1, ec)) startDir = steamCommon1;
            else if (std::filesystem::is_directory(steamCommon2, ec)) startDir = steamCommon2;
            else startDir = h;
        } else {
            startDir = "/";
        }
    }

    const std::string qStart = shellQuoteSingle(startDir.string());
    const std::string qStartSlash = shellQuoteSingle(startDir.string() + "/");

    if (chooseFolder) {
        std::string cmds[] = {
            "command -v kdialog >/dev/null 2>&1 && kdialog --title 'Select Lossless Scaling Folder' --getexistingdirectory " + qStart + " 2>/dev/null",
            "command -v zenity >/dev/null 2>&1 && zenity --file-selection --directory --title='Select Lossless Scaling Folder' --filename=" + qStartSlash + " 2>/dev/null",
            "command -v yad >/dev/null 2>&1 && yad --file --directory --title='Select Lossless Scaling Folder' --filename=" + qStartSlash + " 2>/dev/null",
        };
        for (const auto& cmd : cmds) {
            std::string picked = runCommandReadLine(cmd);
            if (!picked.empty()) return picked;
        }
    } else {
        std::string cmds[] = {
            "command -v kdialog >/dev/null 2>&1 && kdialog --title 'Select Lossless.dll' --getopenfilename " + qStart + " 'Lossless.dll (Lossless.dll *.dll *.DLL)|All Files (*)' 2>/dev/null",
            "command -v zenity >/dev/null 2>&1 && zenity --file-selection --title='Select Lossless.dll' --file-filter='Lossless.dll | Lossless.dll *.dll *.DLL' --file-filter='All files | *' --filename=" + qStartSlash + " 2>/dev/null",
            "command -v yad >/dev/null 2>&1 && yad --file --title='Select Lossless.dll' --filename=" + qStartSlash + " 2>/dev/null",
        };
        for (const auto& cmd : cmds) {
            std::string picked = runCommandReadLine(cmd);
            if (!picked.empty()) return picked;
        }
    }
    return {};
}

struct PanelLayout {
    int scale;
    int fontScale;
    int minW, minH;
    int W, H;
    int contentX, contentW, colGap;
    int headerH, topGap;
    int statusY, statusH;
    int cardsTop, footerGap, footerH;
    int leftX, leftW;
    int rightX, rightW;
    int cardHeaderH, cardPad;
    int rowH, rowGap, mainCardH;
    int setPad, setRowGap, setCardGap;

    int s(int v1, int v2, int v3) const {
        if (scale <= 1) return v1;
        if (scale == 2) return v2;
        return v3;
    }
};

PanelLayout computePanelLayout(int rawW, int rawH, int uiScale) {
    PanelLayout l{};
    l.scale = std::clamp(uiScale, 1, 3);
    l.fontScale = l.scale;

    l.colGap      = l.s(16, 18, 28);
    l.leftW       = l.s(336, 450, 676);
    l.rightW      = l.s(336, 450, 676);
    l.contentW    = l.leftW + l.colGap + l.rightW; // 688 / 918 / 1380

    l.headerH     = l.s(48, 60, 90);
    l.topGap      = l.s(10, 12, 18);
    l.statusY     = l.headerH + l.topGap;
    l.statusH     = l.s(32, 40, 60);
    const int cardsGap = l.s(12, 16, 24);
    l.cardsTop    = l.statusY + l.statusH + cardsGap;

    l.cardHeaderH = l.s(26, 34, 50);
    l.cardPad     = l.s(14, 18, 26);
    l.rowH        = l.s(30, 38, 56);
    l.rowGap      = l.s(10, 12, 18);
    l.mainCardH   = l.cardHeaderH + 2 * l.cardPad + 5 * l.rowH + 4 * l.rowGap; // 244 / 308 / 454

    l.setPad      = l.s(12, 14, 20);
    l.setRowGap   = l.s(10, 10, 16);
    l.setCardGap  = l.s(12, 14, 22);
    const int setTopH = l.cardHeaderH + 2 * l.setPad + 3 * l.rowH + 2 * l.setRowGap;
    const int setBotH = l.cardHeaderH + 2 * l.setPad + 3 * l.rowH + 2 * l.setRowGap;
    const int cardsBlockH = std::max(l.mainCardH, setTopH + l.setCardGap + setBotH);

    l.footerGap   = l.s(12, 16, 24);
    l.footerH     = l.s(26, 32, 48);
    const int outerMarginX = l.s(20, 24, 32);

    l.minW = l.contentW + 2 * outerMarginX;                         // 728 / 966 / 1444
    l.minH = l.cardsTop + cardsBlockH + l.footerGap + l.footerH;    // 472 / 586 / 866
    l.minH = std::max(l.minH, l.s(472, 586, 866));

    l.W = std::max(l.minW, rawW);
    l.H = std::max(l.minH, rawH);
    l.contentX = std::max(outerMarginX, (l.W - l.contentW) / 2);
    l.leftX = l.contentX;
    l.rightX = l.leftX + l.leftW + l.colGap;
    return l;
}

struct MonitorBounds {
    int16_t x = 0;
    int16_t y = 0;
    int w = 1920;
    int h = 1080;
};

MonitorBounds detectActiveMonitorBounds(xcb_connection_t* conn, xcb_screen_t* screen) {
    MonitorBounds best{};
    if (!screen) return best;
    best.w = static_cast<int>(screen->width_in_pixels);
    best.h = static_cast<int>(screen->height_in_pixels);

    int16_t ptrX = -1, ptrY = -1;
    bool havePtr = false;
    {
        xcb_generic_error_t* err = nullptr;
        auto* qp = xcb_query_pointer_reply(conn, xcb_query_pointer(conn, screen->root), &err);
        if (err) free(err);
        if (qp) {
            ptrX = qp->root_x;
            ptrY = qp->root_y;
            havePtr = true;
            free(qp);
        }
    }

    xcb_generic_error_t* resErr = nullptr;
    auto* res = xcb_randr_get_screen_resources_current_reply(
        conn, xcb_randr_get_screen_resources_current(conn, screen->root), &resErr);
    if (resErr) free(resErr);
    if (!res) return best;

    int numCrtcs = xcb_randr_get_screen_resources_current_crtcs_length(res);
    xcb_randr_crtc_t* crtcs = xcb_randr_get_screen_resources_current_crtcs(res);
    MonitorBounds firstActive{};
    bool haveFirst = false;

    for (int i = 0; i < numCrtcs; ++i) {
        xcb_generic_error_t* cErr = nullptr;
        auto* ci = xcb_randr_get_crtc_info_reply(
            conn, xcb_randr_get_crtc_info(conn, crtcs[i], XCB_CURRENT_TIME), &cErr);
        if (cErr) free(cErr);
        if (!ci) continue;
        if (ci->width > 0 && ci->height > 0) {
            MonitorBounds mb{ci->x, ci->y, static_cast<int>(ci->width), static_cast<int>(ci->height)};
            if (!haveFirst) {
                firstActive = mb;
                haveFirst = true;
            }
            if (havePtr && ptrX >= mb.x && ptrX < mb.x + mb.w &&
                ptrY >= mb.y && ptrY < mb.y + mb.h) {
                free(ci);
                free(res);
                return mb;
            }
        }
        free(ci);
    }
    free(res);
    return haveFirst ? firstActive : best;
}

}  // namespace

void ControlPanel::initScreenMetrics(int requestedWidth, int requestedHeight,
                                     int16_t& outWinX, int16_t& outWinY) {
    MonitorBounds mon = detectActiveMonitorBounds(conn_, screen_);
    const int monW = std::max(640, mon.w);
    const int monH = std::max(480, mon.h);

    if (monH < 900 || monW < 960) {
        uiScale_ = 1;
    } else if (monH >= 1900 && monW >= 1450) {
        uiScale_ = 3;
    } else {
        uiScale_ = 2;
    }

    const PanelLayout base = computePanelLayout(0, 0, uiScale_);
    minWinW_ = static_cast<uint16_t>(base.minW);
    minWinH_ = static_cast<uint16_t>(base.minH);

    // Default initial window size fitted cleanly to active monitor resolution (~54% span)
    const int fitW = std::max<int>(minWinW_ + 24, std::min<int>(std::max<int>(minWinW_, monW - 80), monW * 54 / 100));
    const int fitH = std::max<int>(minWinH_ + 20, std::min<int>(std::max<int>(minWinH_, monH - 80), monH * 54 / 100));

    int targetW = (requestedWidth > 0) ? requestedWidth : fitW;
    int targetH = (requestedHeight > 0) ? requestedHeight : fitH;
    winW_ = static_cast<uint16_t>(std::clamp<int>(targetW, minWinW_, std::max<int>(minWinW_, monW)));
    winH_ = static_cast<uint16_t>(std::clamp<int>(targetH, minWinH_, std::max<int>(minWinH_, monH)));

    outWinX = static_cast<int16_t>(mon.x + std::max(0, (monW - static_cast<int>(winW_)) / 2));
    outWinY = static_cast<int16_t>(mon.y + std::max(0, (monH - static_cast<int>(winH_)) / 2));
}

ControlPanel::ControlPanel(int initialDisplay, int initialMultiplier, bool initialAdaptive, int initialTargetFps,
                           bool initialShowFps, const std::string& initialHotkey,
                           const std::string& initialGpuLabel,
                           int initialWidth, int initialHeight,
                           int initialFlowScale, bool initialPerformanceMode,
                           const std::string& initialDllPath,
                           bool initialVsync,
                           bool initialMinimizeToTray,
                           bool initialOpenAtStartup)
    : displayIndex_(initialDisplay),
      multiplier_(std::clamp(initialMultiplier, 2, kMaxMultiplier)),
      adaptive_(initialAdaptive),
      targetFps_(initialTargetFps > 0 ? std::clamp(initialTargetFps, 30, kMaxTargetFps) : 120),
      flowScale_(std::clamp(initialFlowScale, 25, 100)),
      performanceMode_(initialPerformanceMode),
      dllPath_(initialDllPath),
      dllEditBuffer_(initialDllPath),
      gpuLabel_(initialGpuLabel),
      showFps_(initialShowFps),
      vsync_(initialVsync),
      minimizeToTray_(initialMinimizeToTray),
      openAtStartup_(initialOpenAtStartup) {
    int screenNum = 0;
    conn_ = xcb_connect(nullptr, &screenNum);
    if (!conn_ || xcb_connection_has_error(conn_)) {
        conn_ = nullptr;
        return;
    }

    const xcb_setup_t* setup = xcb_get_setup(conn_);
    xcb_screen_iterator_t iter = xcb_setup_roots_iterator(setup);
    for (int i = 0; i < screenNum; ++i) xcb_screen_next(&iter);
    screen_ = iter.data;

    int16_t winX = 60;
    int16_t winY = 60;
    initScreenMetrics(initialWidth, initialHeight, winX, winY);

    window_ = xcb_generate_id(conn_);
    uint32_t mask = XCB_CW_BACK_PIXEL | XCB_CW_EVENT_MASK;
    uint32_t values[] = {
        0x0A1214,
        XCB_EVENT_MASK_EXPOSURE | XCB_EVENT_MASK_BUTTON_PRESS | XCB_EVENT_MASK_BUTTON_RELEASE |
            XCB_EVENT_MASK_KEY_PRESS | XCB_EVENT_MASK_KEY_RELEASE | XCB_EVENT_MASK_STRUCTURE_NOTIFY |
            XCB_EVENT_MASK_PROPERTY_CHANGE | XCB_EVENT_MASK_POINTER_MOTION | XCB_EVENT_MASK_LEAVE_WINDOW
    };
    xcb_create_window(conn_, XCB_COPY_FROM_PARENT, window_, screen_->root,
                      winX, winY, winW_, winH_, 0, XCB_WINDOW_CLASS_INPUT_OUTPUT,
                      screen_->root_visual, mask, values);

    const char* title = "LWFG";
    xcb_change_property(conn_, XCB_PROP_MODE_REPLACE, window_, XCB_ATOM_WM_NAME,
                        XCB_ATOM_STRING, 8, static_cast<uint32_t>(std::strlen(title)), title);
    xcb_atom_t netWmName = internAtom(conn_, "_NET_WM_NAME");
    xcb_atom_t utf8Str = internAtom(conn_, "UTF8_STRING");
    if (netWmName != XCB_ATOM_NONE && utf8Str != XCB_ATOM_NONE) {
        xcb_change_property(conn_, XCB_PROP_MODE_REPLACE, window_, netWmName,
                            utf8Str, 8, static_cast<uint32_t>(std::strlen(title)), title);
    }

    // Set ICCCM WM_CLASS so desktop environments (KDE, GNOME, Hyprland, etc.) match lfg-linux.desktop
    const char wmClass[] = "lfg-linux\0lfg-linux\0";
    xcb_change_property(conn_, XCB_PROP_MODE_REPLACE, window_, XCB_ATOM_WM_CLASS,
                        XCB_ATOM_STRING, 8, sizeof(wmClass) - 1, wmClass);

    // Set _NET_WM_ICON (32x32 + 64x64 nearest-neighbor ARGB) so titlebar, Alt+Tab, and dock show the duck logo
    xcb_atom_t netWmIcon = internAtom(conn_, "_NET_WM_ICON");
    if (netWmIcon != XCB_ATOM_NONE) {
        std::vector<uint32_t> iconData;
        iconData.reserve(2 + 32 * 32 + 2 + 64 * 64);
        iconData.push_back(kAppIconWidth);
        iconData.push_back(kAppIconHeight);
        for (size_t i = 0; i < kAppIconWidth * kAppIconHeight; ++i) {
            iconData.push_back(kAppIconArgb[i]);
        }
        iconData.push_back(64);
        iconData.push_back(64);
        for (uint32_t y = 0; y < 64; ++y) {
            for (uint32_t x = 0; x < 64; ++x) {
                iconData.push_back(kAppIconArgb[(y / 2) * kAppIconWidth + (x / 2)]);
            }
        }
        xcb_change_property(conn_, XCB_PROP_MODE_REPLACE, window_, netWmIcon,
                            XCB_ATOM_CARDINAL, 32, static_cast<uint32_t>(iconData.size()), iconData.data());
    }

    // Set ICCCM WM_NORMAL_HINTS with PMinSize so the window manager allows smooth resizing.
    struct WmSizeHints {
        uint32_t flags;
        int32_t x, y, width, height;
        int32_t minWidth, minHeight;
        int32_t maxWidth, maxHeight;
        int32_t widthInc, heightInc;
        int32_t minAspectNum, minAspectDen;
        int32_t maxAspectNum, maxAspectDen;
        int32_t baseWidth, baseHeight;
        uint32_t winGravity;
    } hints{};
    hints.flags = (1u << 4) | (1u << 8); // PMinSize | PBaseSize
    hints.minWidth = minWinW_;
    hints.minHeight = minWinH_;
    hints.baseWidth = winW_;
    hints.baseHeight = winH_;
    xcb_change_property(conn_, XCB_PROP_MODE_REPLACE, window_, XCB_ATOM_WM_NORMAL_HINTS,
                        XCB_ATOM_WM_SIZE_HINTS, 32, sizeof(hints) / 4, &hints);

    xcb_atom_t wmProtocols = internAtom(conn_, "WM_PROTOCOLS");
    wmDeleteWindow_ = internAtom(conn_, "WM_DELETE_WINDOW");
    wmStateAtom_ = internAtom(conn_, "WM_STATE");
    netWmStateAtom_ = internAtom(conn_, "_NET_WM_STATE");
    netWmStateHiddenAtom_ = internAtom(conn_, "_NET_WM_STATE_HIDDEN");
    netWmStateSkipTaskbarAtom_ = internAtom(conn_, "_NET_WM_STATE_SKIP_TASKBAR");
    netWmStateSkipPagerAtom_ = internAtom(conn_, "_NET_WM_STATE_SKIP_PAGER");
    netActiveWindowAtom_ = internAtom(conn_, "_NET_ACTIVE_WINDOW");
    if (wmProtocols != XCB_ATOM_NONE && wmDeleteWindow_ != XCB_ATOM_NONE) {
        xcb_change_property(conn_, XCB_PROP_MODE_REPLACE, window_, wmProtocols,
                            XCB_ATOM_ATOM, 32, 1, &wmDeleteWindow_);
    }

    gc_ = xcb_generate_id(conn_);
    uint32_t gcVal = 0xFFFFFF;
    xcb_create_gc(conn_, gc_, window_, XCB_GC_FOREGROUND, &gcVal);
    recreateBackbuffer();

    toggleKeycode_ = findKeycode(0xFFC6, 75); // F9
    toggleMods_ = XCB_MOD_MASK_1;             // Alt
    hotkeyLabel_ = "ALT+F9";

    if (!initialHotkey.empty()) {
        applyHotkeyString(initialHotkey);
    }

    setupGlobalHotkeys(screen_->root);
    rebuildButtons();

    TrayState initTray{};
    initTray.windowVisible = true;
    initTray.generating = generating_;
    initTray.adaptive = adaptive_;
    initTray.multiplier = multiplier_;
    initTray.targetFps = targetFps_;
    initTray.capFps = capFps_;
    initTray.outFps = outFps_;
    initTray.hotkeyLabel = hotkeyLabel_;
    initTray.windowId = static_cast<int32_t>(window_);
    tray_ = std::make_unique<SystemTray>(initTray);
    globalShortcuts_ = std::make_unique<GlobalShortcutsPortal>(hotkeyLabel_);

    xcb_map_window(conn_, window_);
    windowVisible_ = true;
    xcb_flush(conn_);
}

ControlPanel::~ControlPanel() {
    globalShortcuts_.reset();
    tray_.reset();
    if (conn_) {
        if (screen_) xcb_ungrab_key(conn_, XCB_GRAB_ANY, screen_->root, XCB_MOD_MASK_ANY);
        if (backbuf_) xcb_free_pixmap(conn_, backbuf_);
        if (gc_) xcb_free_gc(conn_, gc_);
        if (window_) xcb_destroy_window(conn_, window_);
        xcb_disconnect(conn_);
    }
}

void ControlPanel::syncTrayState(bool emitSignals) {
    if (!tray_) return;
    TrayState ts{};
    ts.windowVisible = windowVisible_;
    ts.generating = generating_;
    ts.adaptive = adaptive_;
    ts.multiplier = multiplier_;
    ts.targetFps = targetFps_;
    ts.capFps = capFps_;
    ts.outFps = outFps_;
    ts.hotkeyLabel = hotkeyLabel_;
    ts.windowId = static_cast<int32_t>(window_);
    tray_->updateState(ts, emitSignals);
}

void ControlPanel::recreateBackbuffer() {
    if (!conn_ || !screen_ || !window_) return;
    if (backbuf_ && backbufW_ == winW_ && backbufH_ == winH_) return;
    if (backbuf_) {
        xcb_free_pixmap(conn_, backbuf_);
        backbuf_ = 0;
    }
    backbuf_ = xcb_generate_id(conn_);
    xcb_create_pixmap(conn_, screen_->root_depth, backbuf_, window_, winW_, winH_);
    backbufW_ = winW_;
    backbufH_ = winH_;
}

void ControlPanel::setSkipTaskbar(bool skip) {
    if (!conn_ || !window_ || netWmStateAtom_ == XCB_ATOM_NONE || netWmStateSkipTaskbarAtom_ == XCB_ATOM_NONE) return;

    if (screen_) {
        xcb_client_message_event_t ev{};
        ev.response_type = XCB_CLIENT_MESSAGE;
        ev.format = 32;
        ev.window = window_;
        ev.type = netWmStateAtom_;
        ev.data.data32[0] = skip ? 1 : 0; // 1 = _NET_WM_STATE_ADD, 0 = _NET_WM_STATE_REMOVE
        ev.data.data32[1] = netWmStateSkipTaskbarAtom_;
        ev.data.data32[2] = (netWmStateSkipPagerAtom_ != XCB_ATOM_NONE) ? netWmStateSkipPagerAtom_ : static_cast<xcb_atom_t>(XCB_ATOM_NONE);
        ev.data.data32[3] = 1; // source: regular application
        ev.data.data32[4] = 0;
        xcb_send_event(conn_, 0, screen_->root,
                       XCB_EVENT_MASK_SUBSTRUCTURE_REDIRECT | XCB_EVENT_MASK_SUBSTRUCTURE_NOTIFY,
                       reinterpret_cast<const char*>(&ev));

        if (skip && netWmStateHiddenAtom_ != XCB_ATOM_NONE) {
            xcb_client_message_event_t remHidden{};
            remHidden.response_type = XCB_CLIENT_MESSAGE;
            remHidden.format = 32;
            remHidden.window = window_;
            remHidden.type = netWmStateAtom_;
            remHidden.data.data32[0] = 0; // 0 = _NET_WM_STATE_REMOVE
            remHidden.data.data32[1] = netWmStateHiddenAtom_;
            remHidden.data.data32[2] = XCB_ATOM_NONE;
            remHidden.data.data32[3] = 1;
            remHidden.data.data32[4] = 0;
            xcb_send_event(conn_, 0, screen_->root,
                           XCB_EVENT_MASK_SUBSTRUCTURE_REDIRECT | XCB_EVENT_MASK_SUBSTRUCTURE_NOTIFY,
                           reinterpret_cast<const char*>(&remHidden));
        }
    }

    auto cookie = xcb_get_property(conn_, 0, window_, netWmStateAtom_, XCB_ATOM_ATOM, 0, 32);
    auto* reply = xcb_get_property_reply(conn_, cookie, nullptr);
    std::vector<xcb_atom_t> atoms;
    if (reply) {
        int len = xcb_get_property_value_length(reply) / static_cast<int>(sizeof(xcb_atom_t));
        const auto* cur = static_cast<const xcb_atom_t*>(xcb_get_property_value(reply));
        for (int i = 0; i < len; ++i) {
            if (cur[i] != netWmStateSkipTaskbarAtom_ &&
                cur[i] != netWmStateSkipPagerAtom_ &&
                cur[i] != netWmStateHiddenAtom_) {
                atoms.push_back(cur[i]);
            }
        }
        free(reply);
    }
    if (skip) {
        atoms.push_back(netWmStateSkipTaskbarAtom_);
        if (netWmStateSkipPagerAtom_ != XCB_ATOM_NONE) {
            atoms.push_back(netWmStateSkipPagerAtom_);
        }
    }
    if (atoms.empty()) {
        xcb_delete_property(conn_, window_, netWmStateAtom_);
    } else {
        xcb_change_property(conn_, XCB_PROP_MODE_REPLACE, window_, netWmStateAtom_,
                            XCB_ATOM_ATOM, 32, static_cast<uint32_t>(atoms.size()), atoms.data());
    }
    xcb_flush(conn_);
}

void ControlPanel::showFromTray() {
    if (!conn_ || !window_) return;
    windowVisible_ = true;
    setSkipTaskbar(false);
    xcb_map_window(conn_, window_);
    if (screen_ && netActiveWindowAtom_ != XCB_ATOM_NONE) {
        xcb_client_message_event_t ev{};
        ev.response_type = XCB_CLIENT_MESSAGE;
        ev.format = 32;
        ev.window = window_;
        ev.type = netActiveWindowAtom_;
        ev.data.data32[0] = 2; // source indication: pager / user action
        ev.data.data32[1] = XCB_CURRENT_TIME;
        ev.data.data32[2] = XCB_WINDOW_NONE;
        xcb_send_event(conn_, 0, screen_->root,
                       XCB_EVENT_MASK_SUBSTRUCTURE_REDIRECT | XCB_EVENT_MASK_SUBSTRUCTURE_NOTIFY,
                       reinterpret_cast<const char*>(&ev));
    }
    uint32_t stackMode = XCB_STACK_MODE_ABOVE;
    xcb_configure_window(conn_, window_, XCB_CONFIG_WINDOW_STACK_MODE, &stackMode);
    draw();
    xcb_flush(conn_);
    syncTrayState(true);
}

void ControlPanel::hideToTray() {
    if (!conn_ || !window_) return;
    hoverIndex_ = -1;
    draggingFlowSlider_ = false;
    flowSliderDirty_ = false;
    windowVisible_ = false;
    setSkipTaskbar(true);
    xcb_unmap_window(conn_, window_);
    if (screen_) {
        // Send ICCCM synthetic UnmapNotify to root window so WM transitions window to WithdrawnState and drops taskbar icon
        xcb_unmap_notify_event_t ev{};
        ev.response_type = XCB_UNMAP_NOTIFY;
        ev.event = screen_->root;
        ev.window = window_;
        ev.from_configure = 0;
        xcb_send_event(conn_, 0, screen_->root,
                       XCB_EVENT_MASK_SUBSTRUCTURE_REDIRECT | XCB_EVENT_MASK_SUBSTRUCTURE_NOTIFY,
                       reinterpret_cast<const char*>(&ev));
    }
    if (wmStateAtom_ != XCB_ATOM_NONE) {
        xcb_delete_property(conn_, window_, wmStateAtom_);
    }
    xcb_flush(conn_);
    syncTrayState(true);
    std::fprintf(stderr, "[lfg] Control Panel minimized to System Tray (hidden from screen and taskbar)\n");
}

bool ControlPanel::isWindowMinimizedByWM() const {
    if (!conn_ || !window_) return false;
    if (netWmStateAtom_ != XCB_ATOM_NONE && netWmStateHiddenAtom_ != XCB_ATOM_NONE) {
        auto ck = xcb_get_property(conn_, 0, window_, netWmStateAtom_, XCB_ATOM_ATOM, 0, 32);
        if (auto* r = xcb_get_property_reply(conn_, ck, nullptr)) {
            const auto* atoms = static_cast<const xcb_atom_t*>(xcb_get_property_value(r));
            int n = xcb_get_property_value_length(r) / static_cast<int>(sizeof(xcb_atom_t));
            for (int i = 0; i < n; ++i) {
                if (atoms[i] == netWmStateHiddenAtom_) {
                    free(r);
                    return true;
                }
            }
            free(r);
        }
    }
    if (wmStateAtom_ != XCB_ATOM_NONE) {
        auto ck = xcb_get_property(conn_, 0, window_, wmStateAtom_, wmStateAtom_, 0, 2);
        if (auto* r = xcb_get_property_reply(conn_, ck, nullptr)) {
            if (xcb_get_property_value_length(r) >= 4) {
                const auto* data = static_cast<const uint32_t*>(xcb_get_property_value(r));
                if (data[0] == 3u) { // IconicState (3) in ICCCM
                    free(r);
                    return true;
                }
            }
            free(r);
        }
    }
    return false;
}

void ControlPanel::toggleTrayWindow() {
    if (windowVisible_ && !isWindowMinimizedByWM()) hideToTray();
    else showFromTray();
}

xcb_keycode_t ControlPanel::findKeycode(uint32_t keysym, xcb_keycode_t fallbackEvdev) {
    const xcb_setup_t* setup = xcb_get_setup(conn_);
    xcb_keycode_t minKc = setup->min_keycode;
    xcb_keycode_t maxKc = setup->max_keycode;
    int count = maxKc - minKc + 1;

    xcb_get_keyboard_mapping_cookie_t cookie = xcb_get_keyboard_mapping(conn_, minKc, static_cast<uint8_t>(count));
    xcb_get_keyboard_mapping_reply_t* reply = xcb_get_keyboard_mapping_reply(conn_, cookie, nullptr);
    if (!reply) return fallbackEvdev;

    xcb_keysym_t* syms = xcb_get_keyboard_mapping_keysyms(reply);
    int symsPerKc = reply->keysyms_per_keycode;
    xcb_keycode_t found = fallbackEvdev;

    for (int i = 0; i < count; ++i) {
        for (int k = 0; k < symsPerKc; ++k) {
            if (syms[i * symsPerKc + k] == keysym) {
                found = static_cast<xcb_keycode_t>(minKc + i);
                free(reply);
                return found;
            }
        }
    }
    free(reply);
    return found;
}

uint32_t ControlPanel::keycodeToKeysym(xcb_keycode_t kc) const {
    return keycodeToKeysymWithState(kc, 0);
}

uint32_t ControlPanel::keycodeToKeysymWithState(xcb_keycode_t kc, uint16_t state) const {
    if (!conn_) return 0;
    xcb_get_keyboard_mapping_cookie_t cookie = xcb_get_keyboard_mapping(conn_, kc, 1);
    xcb_get_keyboard_mapping_reply_t* reply = xcb_get_keyboard_mapping_reply(conn_, cookie, nullptr);
    if (!reply) return 0;
    xcb_keysym_t* syms = xcb_get_keyboard_mapping_keysyms(reply);
    uint32_t sym = 0;
    if (reply->keysyms_per_keycode > 0) {
        const bool shifted = (state & XCB_MOD_MASK_SHIFT) != 0;
        if (shifted && reply->keysyms_per_keycode > 1 && syms[1] != 0) {
            sym = syms[1];
        } else {
            sym = syms[0];
        }
    }
    free(reply);
    return sym;
}

std::string ControlPanel::keysymToName(uint32_t sym) {
    if (sym >= 0xFFBE && sym <= 0xFFC9) {
        return "F" + std::to_string(sym - 0xFFBE + 1);
    }
    if (sym >= 'a' && sym <= 'z') {
        return std::string(1, static_cast<char>(sym - 'a' + 'A'));
    }
    if (sym >= 'A' && sym <= 'Z') {
        return std::string(1, static_cast<char>(sym));
    }
    if (sym >= '0' && sym <= '9') {
        return std::string(1, static_cast<char>(sym));
    }
    switch (sym) {
        case 0xFF63: return "INS";
        case 0xFFFF: return "DEL";
        case 0xFF50: return "HOME";
        case 0xFF57: return "END";
        case 0xFF55: return "PGUP";
        case 0xFF56: return "PGDN";
        case 0xFF09: return "TAB";
        case 0x0020: return "SPACE";
        default:     return "KEY";
    }
}

uint32_t ControlPanel::nameToKeysym(const std::string& rawName) {
    std::string name = toUpper(rawName);
    if (name.size() >= 2 && name[0] == 'F') {
        int fn = std::atoi(name.c_str() + 1);
        if (fn >= 1 && fn <= 12) return 0xFFBE + static_cast<uint32_t>(fn - 1);
    }
    if (name.size() == 1) {
        char c = name[0];
        if (c >= 'A' && c <= 'Z') return static_cast<uint32_t>(c - 'A' + 'a');
        if (c >= '0' && c <= '9') return static_cast<uint32_t>(c);
    }
    if (name == "INS" || name == "INSERT") return 0xFF63;
    if (name == "DEL" || name == "DELETE") return 0xFFFF;
    if (name == "HOME") return 0xFF50;
    if (name == "END")  return 0xFF57;
    if (name == "PGUP") return 0xFF55;
    if (name == "PGDN") return 0xFF56;
    if (name == "SPACE") return 0x0020;
    return 0;
}

void ControlPanel::applyHotkeyString(const std::string& spec) {
    std::string up = toUpper(spec);
    uint16_t mods = 0;
    size_t pos = 0;
    while (true) {
        size_t plus = up.find('+', pos);
        if (plus == std::string::npos) {
            std::string keyPart = up.substr(pos);
            uint32_t sym = nameToKeysym(keyPart);
            if (sym != 0) {
                toggleKeycode_ = findKeycode(sym, toggleKeycode_);
                toggleMods_ = mods;
                std::string label;
                if (mods & XCB_MOD_MASK_CONTROL) label += "CTRL+";
                if (mods & XCB_MOD_MASK_1)       label += "ALT+";
                if (mods & XCB_MOD_MASK_SHIFT)   label += "SHIFT+";
                label += keysymToName(sym);
                hotkeyLabel_ = label;
            }
            break;
        }
        std::string modToken = up.substr(pos, plus - pos);
        if (modToken == "ALT")                    mods |= XCB_MOD_MASK_1;
        else if (modToken == "CTRL" || modToken == "CONTROL") mods |= XCB_MOD_MASK_CONTROL;
        else if (modToken == "SHIFT")             mods |= XCB_MOD_MASK_SHIFT;
        else if (modToken == "SUPER" || modToken == "META")   mods |= XCB_MOD_MASK_4;
        pos = plus + 1;
    }
}

void ControlPanel::setupGlobalHotkeys(xcb_window_t root) {
    if (!conn_ || !screen_) return;
    xcb_ungrab_key(conn_, XCB_GRAB_ANY, root, XCB_MOD_MASK_ANY);

    keyF12_ = findKeycode(0xFFC9, 96);

    const uint16_t extraMods[] = {
        0,
        XCB_MOD_MASK_LOCK,
        XCB_MOD_MASK_2,
        static_cast<uint16_t>(XCB_MOD_MASK_LOCK | XCB_MOD_MASK_2)
    };

    for (uint16_t extra : extraMods) {
        uint16_t modToggle = static_cast<uint16_t>(toggleMods_ | extra);
        xcb_grab_key(conn_, 0, root, modToggle, toggleKeycode_, XCB_GRAB_MODE_ASYNC, XCB_GRAB_MODE_ASYNC);

        uint16_t modQuit = static_cast<uint16_t>(XCB_MOD_MASK_1 | extra);
        xcb_grab_key(conn_, 0, root, modQuit, keyF12_, XCB_GRAB_MODE_ASYNC, XCB_GRAB_MODE_ASYNC);
    }
    xcb_flush(conn_);
}

void ControlPanel::rebuildButtons() {
    buttons_.clear();
    cards_.clear();
    rowLabels_.clear();
    flowSliderW_ = 0;
    flowSliderH_ = 0;
    spinRowY_ = 0;
    spinRowH_ = 0;

    const PanelLayout l = computePanelLayout(winW_, winH_, uiScale_);
    const int contentX = l.contentX;
    const int headerH = l.headerH;

    // Top Header Bar (Fixed-size controls): [Icon + LWFG]  [MAIN] [SETTINGS]   ...   [START (ALT+F9)]
    const int tabsX = contentX + l.s(104, 140, 210);
    const int tabH = l.s(28, 36, 54);
    const int tabY = (headerH - tabH) / 2;
    const int wTabMain = l.s(72, 86, 128);
    const int wTabSet = l.s(104, 162, 240);
    const int tabGap = l.s(8, 10, 14);

    const int wStartBtn = l.s(166, 224, 336);
    const int startBtnH = l.s(30, 38, 56);
    const int startX = contentX + l.contentW - wStartBtn;
    const int startY = (headerH - startBtnH) / 2;

    buttons_.push_back({static_cast<int16_t>(tabsX), static_cast<int16_t>(tabY),
                        static_cast<uint16_t>(wTabMain), static_cast<uint16_t>(tabH),
                        "MAIN",
                        !settingsTab_ ? 0x0F766Eu : 0x15252Au,
                        !settingsTab_ ? 0x2DD4BFu : 0x243D45u,
                        ControlAction::SwitchTabMain, !settingsTab_,
                        "MAIN FRAME GENERATION & DISPLAY CONTROLS",
                        ButtonStyle::Tab});

    std::string setTabLabel = !lsfgActive_ ? "SETTINGS (!)" : "SETTINGS";
    uint32_t setTabBg = settingsTab_ ? 0x0F766Eu : (!lsfgActive_ ? 0x3D1E20u : 0x15252Au);
    uint32_t setTabBorder = settingsTab_ ? 0x2DD4BFu : (!lsfgActive_ ? 0xF85149u : 0x243D45u);
    buttons_.push_back({static_cast<int16_t>(tabsX + wTabMain + tabGap), static_cast<int16_t>(tabY),
                        static_cast<uint16_t>(wTabSet), static_cast<uint16_t>(tabH),
                        setTabLabel, setTabBg, setTabBorder,
                        ControlAction::SwitchTabSettings, settingsTab_,
                        "WINDOW MINIMIZE, HOTKEY, AND LOSSLESS.DLL SETTINGS",
                        ButtonStyle::Tab});

    std::string startStopLabel = (generating_ ? "STOP (" : "START (") + hotkeyLabel_ + ")";
    uint32_t startStopColor = generating_ ? 0xC2410Cu : 0x0F766Eu;
    uint32_t startStopBorder = generating_ ? 0xFF8200u : 0x2DD4BFu;
    buttons_.push_back({static_cast<int16_t>(startX), static_cast<int16_t>(startY),
                        static_cast<uint16_t>(wStartBtn), static_cast<uint16_t>(startBtnH),
                        startStopLabel, startStopColor, startStopBorder, ControlAction::Toggle, true,
                        "START OR STOP FRAME GENERATION (" + hotkeyLabel_ + ")",
                        ButtonStyle::Primary});

    if (settingsTab_) {
        const int cardW = l.contentW;
        const int innerW = cardW - 2 * l.cardPad;
        const int setPad = l.setPad;
        const int setRowH = l.rowH;
        const int setGapY = l.setRowGap;
        const int topCardH = l.cardHeaderH + 2 * setPad + 3 * setRowH + 2 * setGapY;
        const int botCardY = l.cardsTop + topCardH + l.setCardGap;
        const int botCardH = l.cardHeaderH + 2 * setPad + 3 * setRowH + 2 * setGapY;

        cards_.push_back({static_cast<int16_t>(contentX), static_cast<int16_t>(l.cardsTop),
                          static_cast<uint16_t>(cardW), static_cast<uint16_t>(topCardH),
                          "WINDOW & SHORTCUTS"});
        cards_.push_back({static_cast<int16_t>(contentX), static_cast<int16_t>(botCardY),
                          static_cast<uint16_t>(cardW), static_cast<uint16_t>(botCardH),
                          "LOSSLESS SCALING FILES"});

        const int lblX = contentX + l.cardPad;
        const int rightEdge = contentX + cardW - l.cardPad;
        const int lblW = l.s(240, 280, 420);

        // Top Card Row 0: MINIMIZE BUTTON switch
        const int16_t sy0 = static_cast<int16_t>(l.cardsTop + l.cardHeaderH + setPad);
        rowLabels_.push_back({static_cast<int16_t>(lblX), sy0,
                              static_cast<uint16_t>(lblW), static_cast<uint16_t>(setRowH),
                              "MINIMIZE BUTTON"});
        const int minBtnW = l.s(118, 152, 226);
        buttons_.push_back({static_cast<int16_t>(rightEdge - minBtnW), sy0,
                            static_cast<uint16_t>(minBtnW), static_cast<uint16_t>(setRowH),
                            minimizeToTray_ ? "TRAY" : "TASKBAR",
                            minimizeToTray_ ? 0x123338u : 0x111E23u,
                            minimizeToTray_ ? 0x2DD4BFu : 0x264049u,
                            ControlAction::ToggleMinimizeToTray, minimizeToTray_,
                            minimizeToTray_
                                ? "MINIMIZE TO SYSTEM TRAY: HIDES WINDOW TO TRAY (CLICK TO SWITCH TO TASKBAR)"
                                : "MINIMIZE TO TASKBAR: KEEPS WINDOW IN TASKBAR (CLICK TO SWITCH TO TRAY)",
                            ButtonStyle::ToggleSwitch});

        // Top Card Row 1: OPEN WITH STARTUP toggle switch
        const int16_t sy1 = static_cast<int16_t>(sy0 + setRowH + setGapY);
        const int startupSwW = l.s(94, 124, 186);
        rowLabels_.push_back({static_cast<int16_t>(lblX), sy1,
                              static_cast<uint16_t>(lblW), static_cast<uint16_t>(setRowH),
                              "OPEN WITH STARTUP"});
        buttons_.push_back({static_cast<int16_t>(rightEdge - startupSwW), sy1,
                            static_cast<uint16_t>(startupSwW), static_cast<uint16_t>(setRowH),
                            openAtStartup_ ? "ON" : "OFF",
                            openAtStartup_ ? 0x123338u : 0x111E23u,
                            openAtStartup_ ? 0x2DD4BFu : 0x264049u,
                            ControlAction::ToggleOpenAtStartup, openAtStartup_,
                            "START LWFG AUTOMATICALLY WHEN YOU LOG IN",
                            ButtonStyle::ToggleSwitch});

        // Top Card Row 2: START / STOP KEY button
        const int16_t sy2 = static_cast<int16_t>(sy1 + setRowH + setGapY);
        rowLabels_.push_back({static_cast<int16_t>(lblX), sy2,
                              static_cast<uint16_t>(lblW), static_cast<uint16_t>(setRowH),
                              "START / STOP KEY"});
        const int hkBtnW = l.s(180, 312, 468);
        std::string bindLabel = waitingForHotkey_
            ? "PRESS KEY... (ESC CANCEL)"
            : hotkeyLabel_;
        buttons_.push_back({static_cast<int16_t>(rightEdge - hkBtnW), sy2,
                            static_cast<uint16_t>(hkBtnW), static_cast<uint16_t>(setRowH),
                            bindLabel,
                            waitingForHotkey_ ? 0xC26200u : 0x15252Au,
                            waitingForHotkey_ ? 0xFFA133u : 0x14B8A6u,
                            ControlAction::RebindHotkey, waitingForHotkey_,
                            "CLICK THEN PRESS ANY KEY COMBINATION TO CHANGE START/STOP SHORTCUT",
                            ButtonStyle::Standard});

        // Bottom Card: Status + Auto-Detect, Path Box, 4x Fixed Action Buttons
        const int16_t by0 = static_cast<int16_t>(botCardY + l.cardHeaderH + setPad);
        const int autoBtnW = l.s(166, 236, 354);
        rowLabels_.push_back({static_cast<int16_t>(lblX), by0,
                              static_cast<uint16_t>(innerW - autoBtnW - l.s(12, 16, 24)), static_cast<uint16_t>(setRowH),
                              lsfgActive_ ? "STATUS: FOUND (LSFG 3.1)" : "STATUS: NOT FOUND"});
        buttons_.push_back({static_cast<int16_t>(rightEdge - autoBtnW), by0,
                            static_cast<uint16_t>(autoBtnW), static_cast<uint16_t>(setRowH),
                            "AUTO-DETECT STEAM", 0x0F766Eu, 0x2DD4BFu,
                            ControlAction::AutoDetectDllPath, false,
                            "AUTOMATICALLY SEARCH STEAM LIBRARIES FOR LOSSLESS SCALING FILES",
                            ButtonStyle::Standard});

        const int16_t by1 = static_cast<int16_t>(by0 + setRowH + setGapY);
        uint32_t pathBg = editingDllPath_ ? 0x070E10u : 0x0A1417u;
        uint32_t pathBorder = editingDllPath_ ? 0xFF8200u : (lsfgActive_ ? 0x14B8A6u : 0xF85149u);
        buttons_.push_back({static_cast<int16_t>(lblX), by1,
                            static_cast<uint16_t>(innerW), static_cast<uint16_t>(setRowH),
                            dllPath_, pathBg, pathBorder, ControlAction::EditDllPath, editingDllPath_,
                            "CLICK TO TYPE LOSSLESS SCALING LOCATION MANUALLY (ENTER APPLY, ESC CANCEL)",
                            ButtonStyle::PathBox});

        const int16_t by2 = static_cast<int16_t>(by1 + setRowH + setGapY);
        const int bGap = l.s(9, 12, 18);
        const int bW = (innerW - 3 * bGap) / 4;
        const int bWLast = innerW - 3 * (bW + bGap);
        uint32_t applyBg = editingDllPath_ ? 0xC26200u : 0x0F766Eu;
        uint32_t applyBorder = editingDllPath_ ? 0xFFA133u : 0x2DD4BFu;

        buttons_.push_back({static_cast<int16_t>(lblX), by2,
                            static_cast<uint16_t>(bW), static_cast<uint16_t>(setRowH),
                            "BROWSE FOLDER...", 0x15252Au, 0x14B8A6u, ControlAction::BrowseDllFolder, false,
                            "SELECT THE LOSSLESS SCALING FOLDER USING FILE DIALOG", ButtonStyle::Standard});
        buttons_.push_back({static_cast<int16_t>(lblX + bW + bGap), by2,
                            static_cast<uint16_t>(bW), static_cast<uint16_t>(setRowH),
                            "BROWSE DLL...", 0x15252Au, 0x14B8A6u, ControlAction::BrowseDllFile, false,
                            "SELECT LOSSLESS.DLL USING FILE DIALOG", ButtonStyle::Standard});
        buttons_.push_back({static_cast<int16_t>(lblX + 2 * (bW + bGap)), by2,
                            static_cast<uint16_t>(bW), static_cast<uint16_t>(setRowH),
                            "PASTE PATH", 0x182A30u, 0x2A4750u, ControlAction::PasteDllPath, false,
                            "PASTE LOSSLESS SCALING PATH FROM CLIPBOARD", ButtonStyle::Standard});
        buttons_.push_back({static_cast<int16_t>(lblX + 3 * (bW + bGap)), by2,
                            static_cast<uint16_t>(bWLast), static_cast<uint16_t>(setRowH),
                            "APPLY PATH", applyBg, applyBorder, ControlAction::ApplyDllPath, editingDllPath_,
                            "APPLY AND VERIFY THE MANUAL LOSSLESS SCALING LOCATION", ButtonStyle::Standard});
        return;
    }

    // --- MAIN TAB: Fixed-Size 2-Column Section Cards scaled to screen ---
    cards_.push_back({static_cast<int16_t>(l.leftX), static_cast<int16_t>(l.cardsTop),
                      static_cast<uint16_t>(l.leftW), static_cast<uint16_t>(l.mainCardH),
                      "FRAME GENERATION"});
    cards_.push_back({static_cast<int16_t>(l.rightX), static_cast<int16_t>(l.cardsTop),
                      static_cast<uint16_t>(l.rightW), static_cast<uint16_t>(l.mainCardH),
                      "DISPLAY & CAPTURE"});

    auto cardRowY = [&](int idx) -> int16_t {
        return static_cast<int16_t>(l.cardsTop + l.cardHeaderH + l.cardPad + idx * (l.rowH + l.rowGap));
    };

    const int lLblX = l.leftX + l.cardPad;
    const int lRightEdge = l.leftX + l.leftW - l.cardPad;
    const int lLblW = l.s(124, 200, 300);

    // Left Row 0: MODE ([ FIXED ] + [ ADAPTIVE ])
    const int16_t ly0 = cardRowY(0);
    rowLabels_.push_back({static_cast<int16_t>(lLblX), ly0,
                          static_cast<uint16_t>(lLblW), static_cast<uint16_t>(l.rowH), "MODE"});
    const int wFixed = l.s(78, 92, 138);
    const int wAdapt = l.s(86, 128, 192);
    const int modeGap = l.s(6, 8, 12);
    const int modeX = lRightEdge - (wFixed + modeGap + wAdapt);
    buttons_.push_back({static_cast<int16_t>(modeX), ly0,
                        static_cast<uint16_t>(wFixed), static_cast<uint16_t>(l.rowH),
                        "FIXED",
                        !adaptive_ ? 0x0F766Eu : 0x15252Au,
                        !adaptive_ ? 0x2DD4BFu : 0x223B42u,
                        ControlAction::SetModeFixed, !adaptive_,
                        "FIXED MULTIPLIER FRAME GENERATION (2X .. 20X)",
                        ButtonStyle::Standard});
    buttons_.push_back({static_cast<int16_t>(modeX + wFixed + modeGap), ly0,
                        static_cast<uint16_t>(wAdapt), static_cast<uint16_t>(l.rowH),
                        "ADAPTIVE",
                        adaptive_ ? 0xC26200u : 0x15252Au,
                        adaptive_ ? 0xFFA133u : 0x223B42u,
                        ControlAction::SetModeAdaptive, adaptive_,
                        "ADAPTIVE MODE: DYNAMICALLY PACE MULTIPLIER TO TARGET FPS",
                        ButtonStyle::Standard});

    // Left Row 1: Unified Raising Spinbox
    const int16_t ly1 = cardRowY(1);
    spinRowY_ = ly1;
    spinRowH_ = static_cast<uint16_t>(l.rowH);
    const int spinBtnW = l.s(32, 42, 62);
    const int spinValW = l.s(76, 96, 144);
    const int spinX = lRightEdge - (2 * spinBtnW + spinValW);
    const uint32_t spinAccent = adaptive_ ? 0xFFA133u : 0x2DD4BFu;

    if (!adaptive_) {
        rowLabels_.push_back({static_cast<int16_t>(lLblX), ly1,
                              static_cast<uint16_t>(lLblW), static_cast<uint16_t>(l.rowH), "MULTIPLIER"});
        buttons_.push_back({static_cast<int16_t>(spinX), ly1,
                            static_cast<uint16_t>(spinBtnW), static_cast<uint16_t>(l.rowH),
                            "-", 0x122228u, 0x243F49u,
                            ControlAction::MultiplierDown, false,
                            "DECREASE FRAME GENERATION MULTIPLIER (2X .. 20X; OR SCROLL)",
                            ButtonStyle::SpinButton});
        buttons_.push_back({static_cast<int16_t>(spinX + spinBtnW), ly1,
                            static_cast<uint16_t>(spinValW), static_cast<uint16_t>(l.rowH),
                            std::to_string(multiplier_) + "X", 0x162A32u, spinAccent,
                            ControlAction::CycleMode, true,
                            "MULTIPLIER (SCROLL TO ADJUST 2X..20X, CLICK TO CYCLE PRESETS)",
                            ButtonStyle::SpinValue});
        buttons_.push_back({static_cast<int16_t>(spinX + spinBtnW + spinValW), ly1,
                            static_cast<uint16_t>(spinBtnW), static_cast<uint16_t>(l.rowH),
                            "+", 0x122228u, 0x243F49u,
                            ControlAction::MultiplierUp, false,
                            "INCREASE FRAME GENERATION MULTIPLIER (2X .. 20X; OR SCROLL)",
                            ButtonStyle::SpinButton});
    } else {
        rowLabels_.push_back({static_cast<int16_t>(lLblX), ly1,
                              static_cast<uint16_t>(lLblW), static_cast<uint16_t>(l.rowH), "TARGET FPS"});
        buttons_.push_back({static_cast<int16_t>(spinX), ly1,
                            static_cast<uint16_t>(spinBtnW), static_cast<uint16_t>(l.rowH),
                            "-", 0x122228u, 0x243F49u,
                            ControlAction::TargetFpsDown, false,
                            "DECREASE ADAPTIVE TARGET FPS (OR SCROLL WHEEL)",
                            ButtonStyle::SpinButton});
        buttons_.push_back({static_cast<int16_t>(spinX + spinBtnW), ly1,
                            static_cast<uint16_t>(spinValW), static_cast<uint16_t>(l.rowH),
                            std::to_string(targetFps_), 0x162A32u, spinAccent,
                            ControlAction::CycleTargetFps, true,
                            "CLICK TO CYCLE TARGET FPS PRESETS (60 / 120 / 144 / 240 / 360 / 500)",
                            ButtonStyle::SpinValue});
        buttons_.push_back({static_cast<int16_t>(spinX + spinBtnW + spinValW), ly1,
                            static_cast<uint16_t>(spinBtnW), static_cast<uint16_t>(l.rowH),
                            "+", 0x122228u, 0x243F49u,
                            ControlAction::TargetFpsUp, false,
                            "INCREASE ADAPTIVE TARGET FPS (OR SCROLL WHEEL)",
                            ButtonStyle::SpinButton});
    }

    // Left Row 2: FLOW SCALE
    const int16_t ly2 = cardRowY(2);
    rowLabels_.push_back({static_cast<int16_t>(lLblX), ly2,
                          static_cast<uint16_t>(lLblW), static_cast<uint16_t>(l.rowH), "FLOW SCALE"});
    const int fBtnW = l.s(28, 38, 56);
    const int fSliderW = l.s(106, 138, 208);
    const int fGap = l.s(4, 6, 9);
    const int fStartX = lRightEdge - (2 * fBtnW + fSliderW + 2 * fGap);
    flowSliderX_ = static_cast<int16_t>(fStartX + fBtnW + fGap);
    flowSliderY_ = ly2;
    flowSliderW_ = static_cast<uint16_t>(fSliderW);
    flowSliderH_ = static_cast<uint16_t>(l.rowH);

    buttons_.push_back({static_cast<int16_t>(fStartX), ly2,
                        static_cast<uint16_t>(fBtnW), static_cast<uint16_t>(l.rowH),
                        "-", 0x15252Au, 0x14B8A6u, ControlAction::FlowScaleDown, false,
                        "LOWER OPTICAL FLOW SCALE BY 5%", ButtonStyle::Standard});
    buttons_.push_back({flowSliderX_, ly2,
                        flowSliderW_, flowSliderH_,
                        std::to_string(flowScale_) + "%", 0x0B1518u, 0x14B8A6u,
                        ControlAction::FlowScaleChanged, true,
                        "DRAG OR SCROLL TO ADJUST FLOW SCALE (25% .. 100%)",
                        ButtonStyle::FlowSlider});
    buttons_.push_back({static_cast<int16_t>(fStartX + fBtnW + fGap + fSliderW + fGap), ly2,
                        static_cast<uint16_t>(fBtnW), static_cast<uint16_t>(l.rowH),
                        "+", 0x15252Au, 0x14B8A6u, ControlAction::FlowScaleUp, false,
                        "RAISE OPTICAL FLOW SCALE BY 5%", ButtonStyle::Standard});

    // Left Row 3: PERFORMANCE switch
    const int16_t ly3 = cardRowY(3);
    const int swW = l.s(94, 124, 186);
    rowLabels_.push_back({static_cast<int16_t>(lLblX), ly3,
                          static_cast<uint16_t>(lLblW), static_cast<uint16_t>(l.rowH), "PERFORMANCE MODE"});
    buttons_.push_back({static_cast<int16_t>(lRightEdge - swW), ly3,
                        static_cast<uint16_t>(swW), static_cast<uint16_t>(l.rowH),
                        performanceMode_ ? "ON" : "OFF",
                        performanceMode_ ? 0x123338u : 0x111E23u,
                        performanceMode_ ? 0xFFA133u : 0x264049u,
                        ControlAction::TogglePerformanceMode, performanceMode_,
                        "TOGGLE LSFG PERFORMANCE MODE (LIGHTER SHADER NETWORK)",
                        ButtonStyle::ToggleSwitch});

    // Right Card Controls (DISPLAY & CAPTURE)
    const int rLblX = l.rightX + l.cardPad;
    const int rRightEdge = l.rightX + l.rightW - l.cardPad;
    const int rLblW = l.s(112, 132, 198);

    // Right Row 0: VSYNC switch
    const int16_t ry0 = cardRowY(0);
    rowLabels_.push_back({static_cast<int16_t>(rLblX), ry0,
                          static_cast<uint16_t>(rLblW), static_cast<uint16_t>(l.rowH), "VSYNC"});
    buttons_.push_back({static_cast<int16_t>(rRightEdge - swW), ry0,
                        static_cast<uint16_t>(swW), static_cast<uint16_t>(l.rowH),
                        vsync_ ? "ON" : "OFF",
                        vsync_ ? 0x123338u : 0x111E23u,
                        vsync_ ? 0x2DD4BFu : 0x264049u,
                        ControlAction::ToggleVsync, vsync_,
                        vsync_ ? "VSYNC ON (FIFO): LOCKS FPS TO MONITOR HZ"
                               : "VSYNC OFF (IMMEDIATE): LOW-LATENCY UNCAPPED PRESENTATION",
                        ButtonStyle::ToggleSwitch});

    // Right Row 1: DRAW FPS switch
    const int16_t ry1 = cardRowY(1);
    rowLabels_.push_back({static_cast<int16_t>(rLblX), ry1,
                          static_cast<uint16_t>(rLblW), static_cast<uint16_t>(l.rowH), "DRAW FPS"});
    buttons_.push_back({static_cast<int16_t>(rRightEdge - swW), ry1,
                        static_cast<uint16_t>(swW), static_cast<uint16_t>(l.rowH),
                        showFps_ ? "ON" : "OFF",
                        showFps_ ? 0x123338u : 0x111E23u,
                        showFps_ ? 0x2DD4BFu : 0x264049u,
                        ControlAction::ToggleFps, showFps_,
                        "TOGGLE ON-SCREEN FPS COUNTER OVERLAY",
                        ButtonStyle::ToggleSwitch});

    // Right Row 2: GPU selector
    const int16_t ry2 = cardRowY(2);
    const int gpuBtnW = l.s(176, 260, 390);
    rowLabels_.push_back({static_cast<int16_t>(rLblX), ry2,
                          static_cast<uint16_t>(rLblW), static_cast<uint16_t>(l.rowH), "GPU"});
    bool isNvidia = (gpuLabel_.find("NVIDIA") != std::string::npos);
    buttons_.push_back({static_cast<int16_t>(rRightEdge - gpuBtnW), ry2,
                        static_cast<uint16_t>(gpuBtnW), static_cast<uint16_t>(l.rowH),
                        gpuLabel_,
                        isNvidia ? 0x0F766Eu : 0x134E5Eu,
                        isNvidia ? 0x2DD4BFu : 0x14B8A6u,
                        ControlAction::CycleGpu, false,
                        "CLICK TO SWITCH VULKAN COMPUTE / RENDER GPU DEVICE",
                        ButtonStyle::Standard});

    // Right Row 3: DISPLAY selector
    const int16_t ry3 = cardRowY(3);
    const int dispBtnW = l.s(124, 156, 234);
    rowLabels_.push_back({static_cast<int16_t>(rLblX), ry3,
                          static_cast<uint16_t>(rLblW), static_cast<uint16_t>(l.rowH), "DISPLAY"});
    std::string dispLabel = (displayIndex_ >= 0) ? ("DISP " + std::to_string(displayIndex_)) : "AUTO";
    buttons_.push_back({static_cast<int16_t>(rRightEdge - dispBtnW), ry3,
                        static_cast<uint16_t>(dispBtnW), static_cast<uint16_t>(l.rowH),
                        dispLabel, 0x15252Au, 0x2A4750u,
                        ControlAction::CycleDisplay, false,
                        "SELECT TARGET DISPLAY FOR OVERLAY PRESENTATION",
                        ButtonStyle::Standard});

    // Right Row 4: CAPTURE button
    const int16_t ry4 = cardRowY(4);
    const int capBtnW = l.s(140, 200, 300);
    rowLabels_.push_back({static_cast<int16_t>(rLblX), ry4,
                          static_cast<uint16_t>(rLblW), static_cast<uint16_t>(l.rowH), "CAPTURE"});
    buttons_.push_back({static_cast<int16_t>(rRightEdge - capBtnW), ry4,
                        static_cast<uint16_t>(capBtnW), static_cast<uint16_t>(l.rowH),
                        "SELECT WINDOW", 0x182A30u, 0x2A4750u,
                        ControlAction::SelectWindow, false,
                        "OPEN WINDOW PICKER TO MANUALLY CHOOSE TARGET WINDOW",
                        ButtonStyle::Standard});
}

void ControlPanel::setGenerating(bool active) {
    if (generating_ != active) {
        generating_ = active;
        if (!generating_) { capFps_ = 0; outFps_ = 0; }
        rebuildButtons();
        draw();
        syncTrayState(true);
    }
}

void ControlPanel::setFps(int capFps, int outFps) {
    if (capFps_ != capFps || outFps_ != outFps) {
        capFps_ = capFps;
        outFps_ = outFps;
        draw();
        syncTrayState(false);
    }
}

void ControlPanel::setDisplayMode(int displayIndex) {
    displayIndex_ = displayIndex;
    rebuildButtons();
    draw();
}

void ControlPanel::setMode(bool adaptive, int multiplier) {
    adaptive_ = adaptive;
    multiplier_ = std::clamp(multiplier, 2, kMaxMultiplier);
    rebuildButtons();
    draw();
    syncTrayState(true);
}

void ControlPanel::setTargetFps(int targetFps) {
    targetFps_ = std::clamp(targetFps, 30, kMaxTargetFps);
    rebuildButtons();
    draw();
    syncTrayState(true);
}

void ControlPanel::setFlowScale(int flowScale) {
    flowScale_ = std::clamp(flowScale, 25, 100);
    rebuildButtons();
    draw();
    syncTrayState(true);
}

void ControlPanel::setPerformanceMode(bool perf) {
    performanceMode_ = perf;
    rebuildButtons();
    draw();
    syncTrayState(true);
}

void ControlPanel::setLsfgActive(bool active) {
    lsfgActive_ = active;
    rebuildButtons();
    draw();
}

void ControlPanel::setDllPath(const std::string& dllPath) {
    dllPath_ = dllPath;
    if (!editingDllPath_) {
        dllEditBuffer_ = dllPath;
    }
    rebuildButtons();
    draw();
}

bool ControlPanel::updateFlowScaleFromMouseX(int16_t mx) {
    if (flowSliderW_ <= 12) return false;
    int left = static_cast<int>(flowSliderX_) + 6;
    int span = std::max(1, static_cast<int>(flowSliderW_) - 12);
    double ratio = std::clamp(static_cast<double>(mx - left) / static_cast<double>(span), 0.0, 1.0);
    int rawScale = static_cast<int>(std::lround(25.0 + ratio * 75.0));
    int snapped = std::clamp(((rawScale + 2) / 5) * 5, 25, 100);
    if (snapped != flowScale_) {
        flowScale_ = snapped;
        configChanged_ = true;
        rebuildButtons();
        draw();
        syncTrayState(true);
        return true;
    }
    return false;
}

void ControlPanel::setGpuLabel(const std::string& gpuLabel) {
    gpuLabel_ = gpuLabel;
    rebuildButtons();
    draw();
}

void ControlPanel::setStatusNotice(const std::string& notice) {
    statusNotice_ = notice;
    draw();
}

void ControlPanel::setShowFps(bool show) {
    showFps_ = show;
    rebuildButtons();
    draw();
}

void ControlPanel::setVsync(bool enabled) {
    if (vsync_ != enabled) {
        vsync_ = enabled;
        rebuildButtons();
        draw();
    }
}

void ControlPanel::setMinimizeToTray(bool enabled) {
    if (minimizeToTray_ != enabled) {
        minimizeToTray_ = enabled;
        rebuildButtons();
        draw();
    }
}

void ControlPanel::setOpenAtStartup(bool enabled) {
    if (openAtStartup_ != enabled) {
        openAtStartup_ = enabled;
        rebuildButtons();
        draw();
    }
}

void ControlPanel::fillRect(int16_t x, int16_t y, uint16_t w, uint16_t h, uint32_t rgb) {
    if (!conn_ || !windowVisible_ || w == 0 || h == 0) return;
    xcb_drawable_t dst = backbuf_ ? backbuf_ : window_;
    xcb_change_gc(conn_, gc_, XCB_GC_FOREGROUND, &rgb);
    xcb_rectangle_t r{x, y, w, h};
    xcb_poly_fill_rectangle(conn_, dst, gc_, 1, &r);
}

void ControlPanel::drawRectBorder(int16_t x, int16_t y, uint16_t w, uint16_t h, uint32_t rgb) {
    if (!conn_ || !windowVisible_ || w < 2 || h < 2) return;
    xcb_drawable_t dst = backbuf_ ? backbuf_ : window_;
    xcb_change_gc(conn_, gc_, XCB_GC_FOREGROUND, &rgb);
    xcb_rectangle_t rects[4] = {
        {x, y, w, 1},
        {x, static_cast<int16_t>(y + h - 1), w, 1},
        {x, y, 1, h},
        {static_cast<int16_t>(x + w - 1), y, 1, h},
    };
    xcb_poly_fill_rectangle(conn_, dst, gc_, 4, rects);
}

void ControlPanel::drawText(int16_t x, int16_t y, const std::string& text, uint32_t rgb, int scale) {
    if (!conn_ || !windowVisible_ || text.empty() || scale <= 0) return;
    xcb_drawable_t dst = backbuf_ ? backbuf_ : window_;
    xcb_change_gc(conn_, gc_, XCB_GC_FOREGROUND, &rgb);
    std::vector<xcb_rectangle_t> rects;
    rects.reserve(text.size() * 20);

    int16_t cursorX = x;
    for (char c : text) {
        const uint8_t* rows = glyph5x7Full(c);
        for (int gy = 0; gy < 7; ++gy) {
            uint8_t bits = rows[gy];
            for (int gx = 0; gx < 5; ++gx) {
                if ((bits >> (4 - gx)) & 1) {
                    rects.push_back(xcb_rectangle_t{
                        static_cast<int16_t>(cursorX + gx * scale),
                        static_cast<int16_t>(y + gy * scale),
                        static_cast<uint16_t>(scale),
                        static_cast<uint16_t>(scale)
                    });
                }
            }
        }
        cursorX = static_cast<int16_t>(cursorX + 6 * scale);
    }
    if (!rects.empty()) {
        xcb_poly_fill_rectangle(conn_, dst, gc_, static_cast<uint32_t>(rects.size()), rects.data());
    }
}

void ControlPanel::draw() {
    if (!conn_ || !windowVisible_) return;
    recreateBackbuffer();

    const PanelLayout l = computePanelLayout(winW_, winH_, uiScale_);
    const int W = l.W;
    const int H = l.H;
    const int contentX = l.contentX;
    const int contentW = l.contentW;
    const int headerH = l.headerH;
    const int statusY = l.statusY;
    const int statusH = l.statusH;
    const int footerH = l.footerH;
    const int fs = l.fontScale;

    // Background & Top Header Bar
    fillRect(0, 0, static_cast<uint16_t>(W), static_cast<uint16_t>(H), 0x0A1214);
    fillRect(0, 0, static_cast<uint16_t>(W), static_cast<uint16_t>(headerH), 0x101C20);
    fillRect(0, static_cast<int16_t>(headerH - 2), static_cast<uint16_t>(W), 2,
             generating_ ? 0x14B8A6 : 0xFF8200);

    // Duck Logo + Title ("LWFG") aligned with contentX
    const int iconSize = l.s(30, 38, 56);
    const int iconX = contentX;
    const int iconY = (headerH - iconSize) / 2;
    for (int iy = 0; iy < iconSize; ++iy) {
        uint32_t srcY = (static_cast<uint32_t>(iy) * kAppIconHeight) / static_cast<uint32_t>(iconSize);
        for (int ix = 0; ix < iconSize; ++ix) {
            uint32_t srcX = (static_cast<uint32_t>(ix) * kAppIconWidth) / static_cast<uint32_t>(iconSize);
            uint32_t argb = kAppIconArgb[srcY * kAppIconWidth + srcX];
            if (((argb >> 24) & 0xFF) >= 128) {
                fillRect(static_cast<int16_t>(iconX + ix), static_cast<int16_t>(iconY + iy),
                         1, 1, argb & 0x00FFFFFFu);
            }
        }
    }

    const int titleScale = l.s(2, 3, 4);
    const int titleLeft = contentX + iconSize + l.s(8, 12, 18);
    const int titleY = (headerH - 7 * titleScale) / 2;
    drawText(static_cast<int16_t>(titleLeft), static_cast<int16_t>(titleY), "LWFG", 0x2DD4BF, titleScale);

    // Compact Status & Telemetry Strip
    fillRect(static_cast<int16_t>(contentX), static_cast<int16_t>(statusY),
             static_cast<uint16_t>(contentW), static_cast<uint16_t>(statusH), 0x101C20);
    uint32_t statusAccent = 0xFF8200;
    std::string statusMain;
    uint32_t statusColor = 0xFFA133;
    if (waitingForHotkey_) {
        statusAccent = 0xFF8200;
        statusColor = 0xFFB357;
        statusMain = "PRESS NEW SHORTCUT (ESC CANCEL)";
    } else if (editingDllPath_) {
        statusAccent = 0x14B8A6;
        statusColor = 0x2DD4BF;
        statusMain = "TYPE PATH + ENTER (CTRL+V PASTE)";
    } else if (!statusNotice_.empty()) {
        const bool isSuccess = (statusNotice_.find("LOADED") != std::string::npos ||
                                statusNotice_.find("ENABLED") != std::string::npos ||
                                statusNotice_.find("DISABLED") != std::string::npos ||
                                statusNotice_.find("MINIMIZE") != std::string::npos);
        statusAccent = isSuccess ? 0x14B8A6 : 0xF85149;
        statusColor = isSuccess ? 0x2DD4BF : 0xFF7B72;
        statusMain = statusNotice_;
    } else if (!lsfgActive_) {
        statusAccent = 0xF85149;
        statusColor = 0xFF7B72;
        statusMain = settingsTab_
            ? "SELECT OR TYPE LOSSLESS.DLL LOCATION"
            : "SET LOSSLESS SCALING PATH IN SETTINGS";
    } else if (generating_) {
        statusAccent = 0x14B8A6;
        statusColor = 0x2DD4BF;
        char buf[64];
        std::snprintf(buf, sizeof(buf), "ACTIVE  |  FPS: %3d -> %3d", capFps_, outFps_);
        statusMain = buf;
    } else {
        statusAccent = 0xFF8200;
        statusColor = 0xFFA133;
        statusMain = "READY - PRESS " + hotkeyLabel_ + " OR START";
    }
    drawRectBorder(static_cast<int16_t>(contentX), static_cast<int16_t>(statusY),
                   static_cast<uint16_t>(contentW), static_cast<uint16_t>(statusH), 0x223B42);
    fillRect(static_cast<int16_t>(contentX), static_cast<int16_t>(statusY),
             static_cast<uint16_t>(l.s(4, 5, 7)), static_cast<uint16_t>(statusH), statusAccent);

    // Badge pill on right side of status strip
    const char* lsfgPrefix = lsfgActive_ ? "LSFG 3.1 | " : "STEAM LSFG REQ | ";
    std::string badgeStr = adaptive_
        ? (std::string(lsfgPrefix) + "ADAPT " + std::to_string(targetFps_))
        : (std::string(lsfgPrefix) + std::to_string(multiplier_) + "X");
    int badgeTextW = std::max(0, static_cast<int>(badgeStr.size()) * 6 * fs - fs);
    int badgePadX = l.s(8, 12, 18);
    int badgeW = badgeTextW + 2 * badgePadX;
    int badgeH = l.s(19, 26, 38);
    int badgeX = contentX + contentW - badgeW - l.s(8, 10, 14);
    int badgeY = statusY + (statusH - badgeH) / 2;
    {
        uint32_t badgeBg = adaptive_ ? 0x6B3400 : ((multiplier_ >= 4) ? 0x6B3400 : ((multiplier_ == 3) ? 0x0E4F63 : 0x0F524C));
        uint32_t badgeBorder = adaptive_ ? 0xFF8200 : ((multiplier_ >= 4) ? 0xFF8200 : ((multiplier_ == 3) ? 0x38BDF8 : 0x2DD4BF));
        fillRect(static_cast<int16_t>(badgeX), static_cast<int16_t>(badgeY),
                 static_cast<uint16_t>(badgeW), static_cast<uint16_t>(badgeH), badgeBg);
        drawRectBorder(static_cast<int16_t>(badgeX), static_cast<int16_t>(badgeY),
                       static_cast<uint16_t>(badgeW), static_cast<uint16_t>(badgeH), badgeBorder);
        int16_t badgeTextY = static_cast<int16_t>(badgeY + (badgeH - 7 * fs) / 2);
        drawText(static_cast<int16_t>(badgeX + badgePadX), badgeTextY, badgeStr, 0xFFFFFF, fs);
    }

    const int statusTextX = contentX + l.s(14, 18, 26);
    const int maxStatusPx = std::max(80, badgeX - statusTextX - l.s(12, 14, 20));
    std::string fittedStatus = fitTextToWidth(statusMain, maxStatusPx, fs);
    int statusTextY = statusY + (statusH - 7 * fs) / 2;
    drawText(static_cast<int16_t>(statusTextX), static_cast<int16_t>(statusTextY),
             fittedStatus, statusColor, fs);

    // Lossless Scaling-style Section Cards
    for (const auto& card : cards_) {
        fillRect(card.x, card.y, card.w, card.h, 0x0E191Du);
        fillRect(card.x, card.y, card.w, static_cast<uint16_t>(l.cardHeaderH), 0x132329u);
        fillRect(card.x, card.y, static_cast<uint16_t>(l.s(3, 4, 6)), static_cast<uint16_t>(l.cardHeaderH), 0x14B8A6u);
        fillRect(card.x, static_cast<int16_t>(card.y + l.cardHeaderH - 1), card.w, 1, 0x203740u);
        drawRectBorder(card.x, card.y, card.w, card.h, 0x203740u);

        std::string fittedTitle = fitTextToWidth(card.title, std::max(40, static_cast<int>(card.w) - l.s(20, 28, 40)), fs);
        int16_t titleYCard = static_cast<int16_t>(card.y + (l.cardHeaderH - 7 * fs) / 2);
        drawText(static_cast<int16_t>(card.x + l.s(11, 14, 20)), titleYCard, fittedTitle, 0x2DD4BFu, fs);
    }

    // Left-aligned Row Labels inside Cards (uniform fontScale)
    for (const auto& rl : rowLabels_) {
        std::string fittedLbl = fitTextToWidth(rl.text, std::max(24, static_cast<int>(rl.w)), fs);
        uint32_t lblColor = 0xA8C5CCu;
        if (rl.text.rfind("STATUS: FOUND", 0) == 0) lblColor = 0x2DD4BFu;
        else if (rl.text.rfind("STATUS: NOT FOUND", 0) == 0) lblColor = 0xFF7B72u;
        int16_t ly = static_cast<int16_t>(rl.y + (static_cast<int>(rl.h) - 7 * fs) / 2);
        drawText(rl.x, ly, fittedLbl, lblColor, fs);
    }

    // Controls: Tabs, Primary Action, Spinbox, Sliders, Toggle Switches, Path Box
    for (size_t i = 0; i < buttons_.size(); ++i) {
        const auto& b = buttons_[i];
        bool hovered = (static_cast<int>(i) == hoverIndex_);
        uint32_t fill = hovered ? lightenColor(b.bgColor, 18) : b.bgColor;
        uint32_t border = hovered ? lightenColor(b.borderColor, 40) : b.borderColor;

        if (b.style == ButtonStyle::PathBox) {
            fillRect(b.x, b.y, b.w, b.h, editingDllPath_ ? 0x070E10u : fill);
            drawRectBorder(b.x, b.y, b.w, b.h, editingDllPath_ ? 0xFF8200u : border);
            if (editingDllPath_ && b.w > 4 && b.h > 4) {
                fillRect(static_cast<int16_t>(b.x + 1), static_cast<int16_t>(b.y + b.h - 3),
                         static_cast<uint16_t>(b.w - 2), 2, 0xFF8200u);
            }

            const int boxPadX = l.s(8, 12, 16);
            const int maxBoxPx = std::max(40, static_cast<int>(b.w) - 2 * boxPadX);
            std::string displayPath;
            uint32_t pathTextColor = 0xE6F4F1u;

            if (editingDllPath_) {
                displayPath = "EDIT: " + dllEditBuffer_ + "_";
                pathTextColor = 0xFFB357u;
            } else if (!dllPath_.empty()) {
                displayPath = "LOCATION: " + dllPath_;
                pathTextColor = lsfgActive_ ? 0xE6F4F1u : 0xFF7B72u;
            } else {
                displayPath = "LOCATION: NOT SET - CLICK TO TYPE OR CLICK BROWSE BELOW";
                pathTextColor = 0x8BAEB5u;
            }

            int fullPx = std::max(0, static_cast<int>(displayPath.size()) * 6 * fs - fs);
            if (fullPx <= maxBoxPx) {
                int16_t ty = static_cast<int16_t>(b.y + (static_cast<int>(b.h) - 7 * fs) / 2);
                drawText(static_cast<int16_t>(b.x + boxPadX), ty, displayPath, pathTextColor, fs);
            } else {
                const int pathScale = std::max(1, fs - 1);
                const size_t charsPerLine = std::max<size_t>(10, static_cast<size_t>(maxBoxPx / (6 * pathScale)));
                if (displayPath.size() <= charsPerLine || static_cast<int>(b.h) < 18 * pathScale + 6) {
                    std::string singleLine = displayPath;
                    if (singleLine.size() > charsPerLine) {
                        singleLine = ".." + singleLine.substr(singleLine.size() - (charsPerLine - 2));
                    }
                    int16_t ty = static_cast<int16_t>(b.y + (static_cast<int>(b.h) - 7 * pathScale) / 2);
                    drawText(static_cast<int16_t>(b.x + boxPadX), ty, singleLine, pathTextColor, pathScale);
                } else {
                    std::string textToShow = displayPath;
                    const size_t maxTwoLines = charsPerLine * 2;
                    if (textToShow.size() > maxTwoLines) {
                        textToShow = ".." + textToShow.substr(textToShow.size() - (maxTwoLines - 2));
                    }
                    std::string line1 = textToShow.substr(0, charsPerLine);
                    std::string line2 = textToShow.substr(charsPerLine);
                    const int lineGap = 3 * pathScale;
                    const int twoLineH = 14 * pathScale + lineGap;
                    int16_t topY = static_cast<int16_t>(b.y + std::max(3, (static_cast<int>(b.h) - twoLineH) / 2));
                    drawText(static_cast<int16_t>(b.x + boxPadX), topY, line1, pathTextColor, pathScale);
                    drawText(static_cast<int16_t>(b.x + boxPadX), static_cast<int16_t>(topY + 7 * pathScale + lineGap),
                             line2, pathTextColor, pathScale);
                }
            }
            continue;
        }

        if (b.style == ButtonStyle::FlowSlider) {
            fillRect(b.x, b.y, b.w, b.h, 0x0B1518);
            const int trackPad = l.s(3, 4, 6);
            const int innerW = std::max(12, static_cast<int>(b.w) - 2 * trackPad);
            const int innerH = std::max(6, static_cast<int>(b.h) - 2 * trackPad);
            const double norm = std::clamp((flowScale_ - 25.0) / 75.0, 0.0, 1.0);
            const int fillW = std::clamp(static_cast<int>(std::lround(innerW * (0.08 + 0.92 * norm))), l.s(8, 10, 14), innerW);
            const uint32_t barColor = (hovered || draggingFlowSlider_) ? 0x14B8A6 : 0x0F766E;
            fillRect(static_cast<int16_t>(b.x + trackPad), static_cast<int16_t>(b.y + trackPad),
                     static_cast<uint16_t>(fillW), static_cast<uint16_t>(innerH), barColor);
            fillRect(static_cast<int16_t>(b.x + trackPad), static_cast<int16_t>(b.y + trackPad),
                     static_cast<uint16_t>(fillW), 1, 0x2DD4BF);
            const int knobW = std::min(l.s(7, 10, 14), fillW);
            const int knobX = static_cast<int>(b.x) + trackPad + fillW - knobW;
            fillRect(static_cast<int16_t>(knobX), static_cast<int16_t>(b.y + trackPad),
                     static_cast<uint16_t>(knobW), static_cast<uint16_t>(innerH),
                     (hovered || draggingFlowSlider_) ? 0xFFA133 : 0xFF8200);
            drawRectBorder(b.x, b.y, b.w, b.h, (hovered || draggingFlowSlider_) ? 0x2DD4BF : border);

            int lblW = std::max(0, static_cast<int>(b.label.size()) * 6 * fs - fs);
            int16_t tx = static_cast<int16_t>(b.x + std::max(4, (static_cast<int>(b.w) - lblW) / 2));
            int16_t ty = static_cast<int16_t>(b.y + (static_cast<int>(b.h) - 7 * fs) / 2);
            drawText(tx, ty, b.label, 0xFFFFFF, fs);
            continue;
        }

        if (b.style == ButtonStyle::ToggleSwitch) {
            fillRect(b.x, b.y, b.w, b.h, fill);
            drawRectBorder(b.x, b.y, b.w, b.h, border);

            const int pillW = l.s(34, 46, 68);
            const int pillH = l.s(16, 22, 32);
            const int pillX = static_cast<int>(b.x) + l.s(8, 10, 14);
            const int pillY = static_cast<int>(b.y) + (static_cast<int>(b.h) - pillH) / 2;
            const uint32_t pillBg = b.activeHighlight ? 0x0F766Eu : 0x1B2E35u;
            const uint32_t pillBorder = b.activeHighlight ? b.borderColor : 0x35535Du;
            fillRect(static_cast<int16_t>(pillX), static_cast<int16_t>(pillY),
                     static_cast<uint16_t>(pillW), static_cast<uint16_t>(pillH), pillBg);
            drawRectBorder(static_cast<int16_t>(pillX), static_cast<int16_t>(pillY),
                           static_cast<uint16_t>(pillW), static_cast<uint16_t>(pillH), pillBorder);

            const int knobPad = l.s(2, 3, 4);
            const int knobW = l.s(12, 16, 24);
            const int knobH = pillH - 2 * knobPad;
            const int knobX = b.activeHighlight ? (pillX + pillW - knobW - knobPad) : (pillX + knobPad);
            const int knobY = pillY + knobPad;
            fillRect(static_cast<int16_t>(knobX), static_cast<int16_t>(knobY),
                     static_cast<uint16_t>(knobW), static_cast<uint16_t>(knobH),
                     b.activeHighlight ? b.borderColor : 0x8BAEB5u);

            const int textAreaX = pillX + pillW + l.s(8, 10, 14);
            const int textAreaW = std::max(20, static_cast<int>(b.x + b.w) - textAreaX - l.s(6, 8, 12));
            std::string fitted = fitTextToWidth(b.label, textAreaW, fs);
            int16_t ty = static_cast<int16_t>(b.y + (static_cast<int>(b.h) - 7 * fs) / 2);
            drawText(static_cast<int16_t>(textAreaX), ty, fitted,
                     (b.activeHighlight || hovered) ? 0xFFFFFFu : 0xB8D1D8u, fs);
            continue;
        }

        if (b.style == ButtonStyle::SpinButton || b.style == ButtonStyle::SpinValue) {
            fillRect(b.x, b.y, b.w, b.h, fill);
            if (b.w > 2 && b.h > 4) {
                fillRect(static_cast<int16_t>(b.x + 1), static_cast<int16_t>(b.y + 1),
                         static_cast<uint16_t>(b.w - 2), 1, lightenColor(fill, 24));
            }
            drawRectBorder(b.x, b.y, b.w, b.h, border);
            if (b.style == ButtonStyle::SpinValue && b.w > 4 && b.h > 4) {
                fillRect(static_cast<int16_t>(b.x + 1), static_cast<int16_t>(b.y + b.h - 3),
                         static_cast<uint16_t>(b.w - 2), 2, border);
            }
            // Match exact font scale of surrounding buttons & labels
            int spinScale = fs;
            int maxLblPx = std::max(8, static_cast<int>(b.w) - l.s(6, 10, 14));
            while (spinScale > 1 && static_cast<int>(b.label.size()) * 6 * spinScale - spinScale > maxLblPx) {
                spinScale--;
            }
            std::string fitted = fitTextToWidth(b.label, maxLblPx, spinScale);
            int tw = std::max(0, static_cast<int>(fitted.size()) * 6 * spinScale - spinScale);
            int16_t tx = static_cast<int16_t>(b.x + std::max(2, (static_cast<int>(b.w) - tw) / 2));
            int16_t ty = static_cast<int16_t>(b.y + (static_cast<int>(b.h) - 7 * spinScale) / 2);
            drawText(tx, ty, fitted, (b.style == ButtonStyle::SpinValue || hovered) ? 0xFFFFFFu : 0xD6E8EEu, spinScale);
            continue;
        }

        // Standard / Tab / Primary Buttons (uniform fontScale)
        fillRect(b.x, b.y, b.w, b.h, fill);
        if (b.w > 2 && b.h > 4) {
            fillRect(static_cast<int16_t>(b.x + 1), static_cast<int16_t>(b.y + 1),
                     static_cast<uint16_t>(b.w - 2), 1, lightenColor(fill, 18));
        }
        drawRectBorder(b.x, b.y, b.w, b.h, border);
        if ((b.activeHighlight || b.style == ButtonStyle::Tab) && b.activeHighlight && b.w > 4 && b.h > 4) {
            fillRect(static_cast<int16_t>(b.x + 1), static_cast<int16_t>(b.y + b.h - 3),
                     static_cast<uint16_t>(b.w - 2), 2, border);
        }

        int maxLabelPx = std::max(8, static_cast<int>(b.w) - l.s(10, 14, 20));
        std::string fittedLabel = fitTextToWidth(b.label, maxLabelPx, fs);
        int textWidth = std::max(0, static_cast<int>(fittedLabel.size()) * 6 * fs - fs);
        int16_t tx = static_cast<int16_t>(b.x + std::max(l.s(4, 6, 9), (static_cast<int>(b.w) - textWidth) / 2));
        int16_t ty = static_cast<int16_t>(b.y + (static_cast<int>(b.h) - 7 * fs) / 2);
        uint32_t textColor = (b.activeHighlight || hovered) ? 0xFFFFFF : 0xE6F4F1;
        drawText(tx, ty, fittedLabel, textColor, fs);
    }

    // Clean Footer Bar with version and dynamic hover tooltips
    int footerY = H - footerH;
    fillRect(0, static_cast<int16_t>(footerY), static_cast<uint16_t>(W), static_cast<uint16_t>(footerH), 0x0C1619);
    fillRect(0, static_cast<int16_t>(footerY), static_cast<uint16_t>(W), 1, 0x1F363D);
    int footerTextY = footerY + (footerH - 7 * fs) / 2;

    const std::string versionStr = std::string("version ") + LFG_VERSION_STRING;
    int versionW = std::max(0, static_cast<int>(versionStr.size()) * 6 * fs - fs);

    if (hoverIndex_ >= 0 && hoverIndex_ < static_cast<int>(buttons_.size()) &&
        !buttons_[hoverIndex_].tooltip.empty()) {
        int availTooltipW = std::max(50, contentW - versionW - l.s(16, 20, 28));
        std::string fittedTip = fitTextToWidth(buttons_[hoverIndex_].tooltip, availTooltipW, fs);
        drawText(static_cast<int16_t>(contentX), static_cast<int16_t>(footerTextY), fittedTip, 0x5EEAD4, fs);
    }

    int versionX = contentX + contentW - versionW;
    drawText(static_cast<int16_t>(versionX), static_cast<int16_t>(footerTextY), versionStr, 0xFFA133, fs);

    if (backbuf_) {
        xcb_copy_area(conn_, backbuf_, window_, gc_, 0, 0, 0, 0, winW_, winH_);
    }
    xcb_flush(conn_);
}

ControlAction ControlPanel::pollEvents() {
    while (g_main_context_iteration(nullptr, FALSE)) {}

    if (tray_) {
        const TrayCommand cmd = tray_->takePendingCommand();
        if (cmd == TrayCommand::ToggleWindow)     toggleTrayWindow();
        else if (cmd == TrayCommand::ToggleGeneration) return ControlAction::Toggle;
        else if (cmd == TrayCommand::CycleMode)        return ControlAction::CycleMode;
        else if (cmd == TrayCommand::SelectWindow)     { showFromTray(); return ControlAction::SelectWindow; }
        else if (cmd == TrayCommand::Quit)             return ControlAction::Quit;
    }

    if (globalShortcuts_) {
        const int gsAct = globalShortcuts_->takePendingAction();
        if (gsAct == 1) {
            const auto now = std::chrono::steady_clock::now();
            if (lastToggleActivation_.time_since_epoch().count() == 0 ||
                now - lastToggleActivation_ > std::chrono::milliseconds(220)) {
                lastToggleActivation_ = now;
                statusNotice_.clear();
                return ControlAction::Toggle;
            }
        } else if (gsAct == 2) {
            return ControlAction::Quit;
        }
    }

    if (!conn_) return ControlAction::None;

    ControlAction result = ControlAction::None;
    while (xcb_generic_event_t* ev = xcb_poll_for_event(conn_)) {
        uint8_t type = ev->response_type & ~0x80;
        switch (type) {
            case XCB_EXPOSE: {
                auto* ex = reinterpret_cast<xcb_expose_event_t*>(ev);
                if (ex->count == 0 && windowVisible_) {
                    draw();
                }
                break;
            }
            case XCB_MAP_NOTIFY: {
                auto* mn = reinterpret_cast<xcb_map_notify_event_t*>(ev);
                if (mn->window == window_) {
                    if (windowVisible_) {
                        draw();
                    } else {
                        hideToTray();
                    }
                }
                break;
            }
            case XCB_CONFIGURE_NOTIFY: {
                auto* cfg = reinterpret_cast<xcb_configure_notify_event_t*>(ev);
                uint16_t newW = std::max<uint16_t>(minWinW_, cfg->width);
                uint16_t newH = std::max<uint16_t>(minWinH_, cfg->height);
                if (newW != winW_ || newH != winH_) {
                    winW_ = newW;
                    winH_ = newH;
                    configChanged_ = true;
                    recreateBackbuffer();
                    rebuildButtons();
                    draw();
                }
                break;
            }
            case XCB_MOTION_NOTIFY: {
                auto* mn = reinterpret_cast<xcb_motion_notify_event_t*>(ev);
                if (draggingFlowSlider_) {
                    if ((mn->state & XCB_BUTTON_MASK_1) == 0) {
                        draggingFlowSlider_ = false;
                        draw();
                        if (flowSliderDirty_) {
                            flowSliderDirty_ = false;
                            result = ControlAction::FlowScaleChanged;
                        }
                    } else if (updateFlowScaleFromMouseX(mn->event_x)) {
                        flowSliderDirty_ = true;
                    }
                }
                int newHover = -1;
                for (size_t i = 0; i < buttons_.size(); ++i) {
                    const auto& b = buttons_[i];
                    if (mn->event_x >= b.x && mn->event_x < b.x + b.w &&
                        mn->event_y >= b.y && mn->event_y < b.y + b.h) {
                        newHover = static_cast<int>(i);
                        break;
                    }
                }
                if (newHover != hoverIndex_) {
                    hoverIndex_ = newHover;
                    draw();
                }
                break;
            }
            case XCB_LEAVE_NOTIFY: {
                if (hoverIndex_ != -1) {
                    hoverIndex_ = -1;
                    draw();
                }
                break;
            }
            case XCB_BUTTON_RELEASE: {
                auto* br = reinterpret_cast<xcb_button_release_event_t*>(ev);
                if (br->detail == 1 && draggingFlowSlider_) {
                    draggingFlowSlider_ = false;
                    draw();
                    if (flowSliderDirty_) {
                        flowSliderDirty_ = false;
                        result = ControlAction::FlowScaleChanged;
                    }
                }
                break;
            }
            case XCB_BUTTON_PRESS: {
                auto* bp = reinterpret_cast<xcb_button_press_event_t*>(ev);
                if (bp->detail == 1) {
                    statusNotice_.clear();
                    bool clickedPathBox = false;
                    for (const auto& b : buttons_) {
                        if (bp->event_x >= b.x && bp->event_x < b.x + b.w &&
                            bp->event_y >= b.y && bp->event_y < b.y + b.h) {
                            if (b.action == ControlAction::SwitchTabMain) {
                                settingsTab_ = false;
                                waitingForHotkey_ = false;
                                editingDllPath_ = false;
                                rebuildButtons();
                                draw();
                            } else if (b.action == ControlAction::SwitchTabSettings) {
                                settingsTab_ = true;
                                waitingForHotkey_ = false;
                                editingDllPath_ = false;
                                dllEditBuffer_ = dllPath_;
                                rebuildButtons();
                                draw();
                            } else if (b.action == ControlAction::RebindHotkey) {
                                editingDllPath_ = false;
                                waitingForHotkey_ = !waitingForHotkey_;
                                rebuildButtons();
                                draw();
                            } else if (b.action == ControlAction::EditDllPath) {
                                clickedPathBox = true;
                                waitingForHotkey_ = false;
                                if (!editingDllPath_) {
                                    editingDllPath_ = true;
                                    dllEditBuffer_ = dllPath_;
                                }
                                rebuildButtons();
                                draw();
                            } else if (b.action == ControlAction::BrowseDllFolder ||
                                       b.action == ControlAction::BrowseDllFile) {
                                waitingForHotkey_ = false;
                                editingDllPath_ = false;
                                statusNotice_ = "OPENING FILE DIALOG...";
                                draw();
                                std::string picked = openNativeLosslessDialog(
                                    b.action == ControlAction::BrowseDllFolder,
                                    dllPath_);
                                statusNotice_.clear();
                                if (!picked.empty()) {
                                    dllPath_ = picked;
                                    dllEditBuffer_ = picked;
                                    configChanged_ = true;
                                    result = ControlAction::DllPathChanged;
                                }
                                rebuildButtons();
                                draw();
                            } else if (b.action == ControlAction::PasteDllPath) {
                                waitingForHotkey_ = false;
                                editingDllPath_ = false;
                                std::string pasted = readClipboardText();
                                if (!pasted.empty()) {
                                    dllPath_ = pasted;
                                    dllEditBuffer_ = pasted;
                                    configChanged_ = true;
                                    result = ControlAction::DllPathChanged;
                                } else {
                                    statusNotice_ = "CLIPBOARD EMPTY - INSTALL XCLIP/WL-CLIPBOARD OR TYPE PATH";
                                }
                                rebuildButtons();
                                draw();
                            } else if (b.action == ControlAction::ApplyDllPath) {
                                waitingForHotkey_ = false;
                                if (editingDllPath_) {
                                    dllPath_ = lfg::utils::sanitizePathInput(dllEditBuffer_);
                                    dllEditBuffer_ = dllPath_;
                                    editingDllPath_ = false;
                                }
                                configChanged_ = true;
                                result = ControlAction::DllPathChanged;
                                rebuildButtons();
                                draw();
                            } else if (b.action == ControlAction::AutoDetectDllPath) {
                                waitingForHotkey_ = false;
                                editingDllPath_ = false;
                                result = ControlAction::AutoDetectDllPath;
                                rebuildButtons();
                                draw();
                            } else if (b.action == ControlAction::MinimizeToTray) {
                                waitingForHotkey_ = false;
                                editingDllPath_ = false;
                                hideToTray();
                            } else if (b.action == ControlAction::FlowScaleChanged) {
                                waitingForHotkey_ = false;
                                editingDllPath_ = false;
                                draggingFlowSlider_ = true;
                                if (updateFlowScaleFromMouseX(bp->event_x)) {
                                    flowSliderDirty_ = true;
                                }
                                draw();
                            } else {
                                waitingForHotkey_ = false;
                                editingDllPath_ = false;
                                result = b.action;
                            }
                            break;
                        }
                    }
                    if (!clickedPathBox && editingDllPath_ && result != ControlAction::DllPathChanged) {
                        editingDllPath_ = false;
                        rebuildButtons();
                        draw();
                    }
                } else if (bp->detail == 4 || bp->detail == 5) {
                    if (!settingsTab_) {
                        const bool up = (bp->detail == 4);
                        if (bp->event_y >= flowSliderY_ && bp->event_y < flowSliderY_ + flowSliderH_) {
                            result = up ? ControlAction::FlowScaleUp : ControlAction::FlowScaleDown;
                        } else if (bp->event_y >= spinRowY_ && bp->event_y < spinRowY_ + spinRowH_) {
                            if (adaptive_) result = up ? ControlAction::TargetFpsUp : ControlAction::TargetFpsDown;
                            else result = up ? ControlAction::MultiplierUp : ControlAction::MultiplierDown;
                        } else {
                            result = adaptive_
                                ? (up ? ControlAction::TargetFpsUp : ControlAction::TargetFpsDown)
                                : (up ? ControlAction::MultiplierUp : ControlAction::MultiplierDown);
                        }
                    }
                }
                break;
            }
            case XCB_KEY_PRESS: {
                auto* kp = reinterpret_cast<xcb_key_press_event_t*>(ev);
                uint32_t sym = keycodeToKeysym(kp->detail);

                if (editingDllPath_) {
                    // Modifier keys alone do nothing
                    if (sym >= 0xFFE1 && sym <= 0xFFEE) break;
                    if (sym == 0xFF1B) { // Escape cancels editing
                        editingDllPath_ = false;
                        dllEditBuffer_ = dllPath_;
                        rebuildButtons();
                        draw();
                        break;
                    }
                    if (sym == 0xFF0D || sym == 0xFF8D) { // Return / KP_Enter applies path
                        dllPath_ = lfg::utils::sanitizePathInput(dllEditBuffer_);
                        dllEditBuffer_ = dllPath_;
                        editingDllPath_ = false;
                        configChanged_ = true;
                        result = ControlAction::DllPathChanged;
                        rebuildButtons();
                        draw();
                        break;
                    }
                    uint16_t cleanMods = kp->state &
                        (XCB_MOD_MASK_SHIFT | XCB_MOD_MASK_CONTROL | XCB_MOD_MASK_1 | XCB_MOD_MASK_4);
                    if (sym == 0xFF08 || sym == 0xFFFF) { // BackSpace or Delete
                        if (cleanMods & XCB_MOD_MASK_CONTROL) {
                            dllEditBuffer_.clear();
                        } else if (!dllEditBuffer_.empty()) {
                            dllEditBuffer_.pop_back();
                        }
                        draw();
                        break;
                    }
                    if ((cleanMods & XCB_MOD_MASK_CONTROL) && (sym == 'v' || sym == 'V')) {
                        std::string pasted = readClipboardText();
                        if (!pasted.empty()) {
                            dllEditBuffer_ = pasted;
                            draw();
                        }
                        break;
                    }
                    if ((cleanMods & XCB_MOD_MASK_CONTROL) && (sym == 'u' || sym == 'U')) {
                        dllEditBuffer_.clear();
                        draw();
                        break;
                    }
                    uint32_t typedSym = keycodeToKeysymWithState(kp->detail, kp->state);
                    if (typedSym >= 0x20 && typedSym <= 0x7E &&
                        !(cleanMods & (XCB_MOD_MASK_CONTROL | XCB_MOD_MASK_1 | XCB_MOD_MASK_4))) {
                        char ch = static_cast<char>(typedSym);
                        if ((kp->state & XCB_MOD_MASK_LOCK) && ch >= 'a' && ch <= 'z') {
                            ch = static_cast<char>(ch - 'a' + 'A');
                        }
                        dllEditBuffer_.push_back(ch);
                        draw();
                    }
                    break;
                }

                if (waitingForHotkey_) {
                    if (sym >= 0xFFE1 && sym <= 0xFFEE) break;
                    if (sym == 0xFF1B) {
                        waitingForHotkey_ = false;
                        rebuildButtons();
                        draw();
                        break;
                    }

                    uint16_t cleanMods = kp->state &
                        (XCB_MOD_MASK_SHIFT | XCB_MOD_MASK_CONTROL | XCB_MOD_MASK_1 | XCB_MOD_MASK_4);
                    toggleKeycode_ = kp->detail;
                    toggleMods_ = cleanMods;

                    std::string newLabel;
                    if (cleanMods & XCB_MOD_MASK_CONTROL) newLabel += "CTRL+";
                    if (cleanMods & XCB_MOD_MASK_1)       newLabel += "ALT+";
                    if (cleanMods & XCB_MOD_MASK_SHIFT)   newLabel += "SHIFT+";
                    if (cleanMods & XCB_MOD_MASK_4)       newLabel += "SUPER+";
                    std::string keyName = keysymToName(sym);
                    if (keyName == "KEY") keyName = "KC" + std::to_string(kp->detail);
                    newLabel += keyName;

                    hotkeyLabel_ = newLabel;
                    waitingForHotkey_ = false;
                    configChanged_ = true;
                    setupGlobalHotkeys(screen_->root);
                    if (globalShortcuts_) globalShortcuts_->rebind(hotkeyLabel_);
                    rebuildButtons();
                    draw();
                    syncTrayState(true);
                    std::fprintf(stderr, "[lfg] Start/Stop shortcut changed to: %s\n", hotkeyLabel_.c_str());
                    break;
                }

                uint16_t cleanMods = kp->state &
                    (XCB_MOD_MASK_SHIFT | XCB_MOD_MASK_CONTROL | XCB_MOD_MASK_1 | XCB_MOD_MASK_4);
                if (kp->detail == toggleKeycode_ && cleanMods == toggleMods_) {
                    const uint32_t dtRelease = kp->time - lastHotkeyReleaseTime_;
                    const uint32_t dtPress   = kp->time - lastHotkeyPressTime_;
                    if (isHotkeyHeld_ && dtPress > 400u) {
                        isHotkeyHeld_ = false;
                    }
                    if (!isHotkeyHeld_ &&
                        (lastHotkeyReleaseTime_ == 0 || dtRelease > 25u) &&
                        (lastHotkeyPressTime_ == 0 || dtPress > 220u)) {
                        const auto now = std::chrono::steady_clock::now();
                        isHotkeyHeld_ = true;
                        lastHotkeyPressTime_ = kp->time;
                        if (lastToggleActivation_.time_since_epoch().count() == 0 ||
                            now - lastToggleActivation_ > std::chrono::milliseconds(220)) {
                            lastToggleActivation_ = now;
                            statusNotice_.clear();
                            result = ControlAction::Toggle;
                        }
                    }
                } else if (kp->detail == keyF12_ && (cleanMods & XCB_MOD_MASK_1)) {
                    result = ControlAction::Quit;
                }
                break;
            }
            case XCB_KEY_RELEASE: {
                auto* kr = reinterpret_cast<xcb_key_release_event_t*>(ev);
                if (kr->detail == toggleKeycode_) {
                    isHotkeyHeld_ = false;
                    lastHotkeyReleaseTime_ = kr->time;
                }
                break;
            }
            case XCB_UNMAP_NOTIFY: {
                auto* un = reinterpret_cast<xcb_unmap_notify_event_t*>(ev);
                if (un->window == window_ && windowVisible_ && minimizeToTray_) {
                    // Window manager unmapped the window (e.g. titlebar Minimize button clicked with Minimize->Tray enabled)
                    hideToTray();
                }
                break;
            }
            case XCB_PROPERTY_NOTIFY: {
                auto* pn = reinterpret_cast<xcb_property_notify_event_t*>(ev);
                if (pn->atom == netWmStateAtom_ || pn->atom == wmStateAtom_) {
                    if (windowVisible_ && minimizeToTray_ && isWindowMinimizedByWM()) {
                        hideToTray();
                    }
                }
                break;
            }
            case XCB_CLIENT_MESSAGE: {
                auto* cm = reinterpret_cast<xcb_client_message_event_t*>(ev);
                if (cm->data.data32[0] == wmDeleteWindow_) {
                    // Clicking the window Close (X) button exits the program entirely
                    result = ControlAction::Quit;
                }
                break;
            }
            default:
                break;
        }
        free(ev);
        if (result != ControlAction::None) break;
    }
    return result;
}

}  // namespace lfg::present
