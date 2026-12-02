#pragma once

#include <gio/gio.h>

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace lfg::present {

struct MonitorRect {
    int32_t x = 0;
    int32_t y = 0;
    uint32_t width = 0;
    uint32_t height = 0;
};

struct ActiveWindowDesc {
    std::string appId;
    std::string resourceClass;
    std::string title;
    int32_t x = 0;
    int32_t y = 0;
    int32_t width = 0;
    int32_t height = 0;
};

struct WindowPlacement {
    bool received = false;
    bool isMaximized = false;
    int32_t x = 0;
    int32_t y = 0;
};

std::optional<ActiveWindowDesc> queryActiveDesktopWindow(GDBusConnection* bus);

WindowPlacement queryOrAlignTargetWindow(const std::vector<MonitorRect>& monitors,
                                         const MonitorRect& mon,
                                         int preferredDisplay,
                                         uint32_t capW, uint32_t capH,
                                         bool centerIfFloating,
                                         GDBusConnection* bus = nullptr);

}  // namespace lfg::present
