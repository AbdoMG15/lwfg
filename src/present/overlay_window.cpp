#include "lfg/present/overlay_window.hpp"
#include "lfg/present/bitmap_font.hpp"
#include "lfg/present/window_tracker.hpp"

#include <gio/gio.h>
#include <vulkan/vulkan_wayland.h>
#include <vulkan/vulkan_xcb.h>
#include <wayland-client.h>
#include <xcb/randr.h>
#include <xcb/shape.h>

#include "viewporter-client-protocol.h"
#include "xdg-output-unstable-v1-client-protocol.h"

// wlr-layer-shell's zwlr_layer_shell_v1_get_layer_surface takes a parameter literally named
// `namespace`, which is a reserved C++ keyword.
#define namespace namespace_
#include "wlr-layer-shell-unstable-v1-client-protocol.h"
#undef namespace

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <stdexcept>
#include <string>
#include <vector>

namespace lfg::present {

namespace {

xcb_atom_t internAtom(xcb_connection_t* c, const char* name) {
    xcb_intern_atom_cookie_t cookie = xcb_intern_atom(c, 0, static_cast<uint16_t>(std::strlen(name)), name);
    xcb_generic_error_t* err = nullptr;
    xcb_intern_atom_reply_t* reply = xcb_intern_atom_reply(c, cookie, &err);
    if (err) {
        free(err);
        return static_cast<xcb_atom_t>(XCB_ATOM_NONE);
    }
    xcb_atom_t atom = reply ? reply->atom : static_cast<xcb_atom_t>(XCB_ATOM_NONE);
    free(reply);
    return atom;
}

const char* vkFormatName(VkFormat fmt) {
    switch (fmt) {
        case VK_FORMAT_B8G8R8A8_UNORM:           return "B8G8R8A8_UNORM";
        case VK_FORMAT_R8G8B8A8_UNORM:           return "R8G8B8A8_UNORM";
        case VK_FORMAT_B8G8R8A8_SRGB:            return "B8G8R8A8_SRGB";
        case VK_FORMAT_R8G8B8A8_SRGB:            return "R8G8B8A8_SRGB";
        default:                                 return "OTHER";
    }
}

uint32_t packHudColor32(VkFormat fmt, uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
    const bool isRgbOrder = (fmt == VK_FORMAT_R8G8B8A8_UNORM || fmt == VK_FORMAT_R8G8B8A8_SRGB);
    if (isRgbOrder) {
        return (static_cast<uint32_t>(a) << 24) | (static_cast<uint32_t>(b) << 16) |
               (static_cast<uint32_t>(g) << 8) | static_cast<uint32_t>(r);
    }
    return (static_cast<uint32_t>(a) << 24) | (static_cast<uint32_t>(r) << 16) |
           (static_cast<uint32_t>(g) << 8) | static_cast<uint32_t>(b);
}

std::vector<MonitorRect> toMonitorRects(const std::vector<TargetRect>& rects) {
    std::vector<MonitorRect> out;
    out.reserve(rects.size());
    for (const auto& r : rects) {
        out.push_back(MonitorRect{r.x, r.y, r.width, r.height});
    }
    return out;
}

void onWlOutputName(void*, wl_output*, const char*) {}
void onWlOutputDescription(void*, wl_output*, const char*) {}
void onXdgOutputName(void*, zxdg_output_v1*, const char*) {}
void onXdgOutputDescription(void*, zxdg_output_v1*, const char*) {}

}  // namespace

// --- Wayland static listeners ---

void OverlayWindow::onWlRegistryGlobal(void* data, wl_registry* reg, uint32_t name,
                                         const char* interface, uint32_t version) {
    auto* self = static_cast<OverlayWindow*>(data);
    if (std::strcmp(interface, wl_compositor_interface.name) == 0) {
        self->wlCompositor_ = static_cast<wl_compositor*>(
            wl_registry_bind(reg, name, &wl_compositor_interface, std::min(version, 4u)));
    } else if (std::strcmp(interface, zwlr_layer_shell_v1_interface.name) == 0) {
        self->wlLayerShell_ = static_cast<zwlr_layer_shell_v1*>(
            wl_registry_bind(reg, name, &zwlr_layer_shell_v1_interface, std::min(version, 4u)));
    } else if (std::strcmp(interface, wp_viewporter_interface.name) == 0) {
        self->wlViewporter_ = static_cast<wp_viewporter*>(
            wl_registry_bind(reg, name, &wp_viewporter_interface, 1u));
    } else if (std::strcmp(interface, zxdg_output_manager_v1_interface.name) == 0) {
        self->wlXdgOutMgr_ = static_cast<zxdg_output_manager_v1*>(
            wl_registry_bind(reg, name, &zxdg_output_manager_v1_interface, std::min(version, 3u)));
    } else if (std::strcmp(interface, wl_output_interface.name) == 0) {
        auto* out = new WaylandOutput();
        out->globalName = name;
        out->wlOutput = static_cast<wl_output*>(
            wl_registry_bind(reg, name, &wl_output_interface, std::min(version, 4u)));
        static const wl_output_listener kOutListener = []() {
            wl_output_listener l{};
            l.geometry = &OverlayWindow::onWlOutputGeometry;
            l.mode = &OverlayWindow::onWlOutputMode;
            l.done = &OverlayWindow::onWlOutputDone;
            l.scale = &OverlayWindow::onWlOutputScale;
#ifdef WL_OUTPUT_NAME_SINCE_VERSION
            l.name = &onWlOutputName;
#endif
#ifdef WL_OUTPUT_DESCRIPTION_SINCE_VERSION
            l.description = &onWlOutputDescription;
#endif
            return l;
        }();
        wl_output_add_listener(out->wlOutput, &kOutListener, out);
        self->wlOutputs_.push_back(out);
    }
}

void OverlayWindow::onWlRegistryRemove(void*, wl_registry*, uint32_t) {}

void OverlayWindow::onWlOutputGeometry(void* data, wl_output*, int32_t x, int32_t y,
                                       int32_t, int32_t, int32_t, const char*, const char*, int32_t) {
    auto* out = static_cast<WaylandOutput*>(data);
    out->wlX = x;
    out->wlY = y;
}

void OverlayWindow::onWlOutputMode(void* data, wl_output*, uint32_t flags,
                                   int32_t width, int32_t height, int32_t refresh) {
    auto* out = static_cast<WaylandOutput*>(data);
    if ((flags & WL_OUTPUT_MODE_CURRENT) || out->modeWidth == 0) {
        out->modeWidth = width;
        out->modeHeight = height;
        out->refreshMhz = refresh;
    }
}

void OverlayWindow::onWlOutputDone(void*, wl_output*) {}

void OverlayWindow::onWlOutputScale(void* data, wl_output*, int32_t factor) {
    auto* out = static_cast<WaylandOutput*>(data);
    out->scale = std::max(1, factor);
}

void OverlayWindow::onXdgOutputPos(void* data, zxdg_output_v1*, int32_t x, int32_t y) {
    auto* out = static_cast<WaylandOutput*>(data);
    out->xdgX = x;
    out->xdgY = y;
    out->hasXdgPos = true;
}

void OverlayWindow::onXdgOutputSize(void* data, zxdg_output_v1*, int32_t width, int32_t height) {
    auto* out = static_cast<WaylandOutput*>(data);
    out->xdgWidth = width;
    out->xdgHeight = height;
    out->hasXdgSize = true;
}

void OverlayWindow::onXdgOutputDone(void*, zxdg_output_v1*) {}

void OverlayWindow::onLayerConfigure(void* data, zwlr_layer_surface_v1* surface,
                                     uint32_t serial, uint32_t, uint32_t) {
    auto* self = static_cast<OverlayWindow*>(data);
    zwlr_layer_surface_v1_ack_configure(surface, serial);
    self->wlConfigured_ = true;
}

void OverlayWindow::onLayerClosed(void* data, zwlr_layer_surface_v1*) {
    auto* self = static_cast<OverlayWindow*>(data);
    self->wlClosed_ = true;
}

// --- Construction / Destruction ---

OverlayWindow::OverlayWindow(VulkanContext& vk, const TargetRect& rect, int preferredDisplay,
                             bool showFps, bool vsync)
    : vk_(vk), preferredDisplay_(preferredDisplay), vsync_(vsync), showFps_(showFps) {
    const char* forceX11 = std::getenv("LFG_FORCE_X11");
    const bool allowWayland = !(forceX11 && std::strcmp(forceX11, "1") == 0);

    if (allowWayland && initWayland(rect, preferredDisplay)) {
        useWayland_ = true;
        createWaylandSurface();
        createSurfaceAndSwapchain();
        // On Wayland, a newly mapped surface only becomes visible when vkQueuePresentKHR submits a buffer.
        mapped_ = false;
    } else {
        cleanupWayland();
        connection_ = xcb_connect(nullptr, &screenNumber_);
        if (!connection_ || xcb_connection_has_error(connection_)) {
            throw std::runtime_error("Neither Wayland layer-shell nor X11 display is available for overlay");
        }
        createXcbWindow(rect, preferredDisplay);
        createSurfaceAndSwapchain();
    }

    createPresentResources();
}

OverlayWindow::~OverlayWindow() {
    if (vk_.device() != VK_NULL_HANDLE) {
        vkDeviceWaitIdle(vk_.device());
        destroyPresentResources();
        destroySwapchain();
        if (surface_) {
            vkDestroySurfaceKHR(vk_.instance(), surface_, nullptr);
            surface_ = VK_NULL_HANDLE;
        }
    }
    if (useWayland_) {
        cleanupWayland();
    }
    if (connection_) {
        xcb_disconnect(connection_);
        connection_ = nullptr;
    }
}

std::vector<const char*> OverlayWindow::requiredInstanceExtensions() {
    return {VK_KHR_XCB_SURFACE_EXTENSION_NAME, VK_KHR_WAYLAND_SURFACE_EXTENSION_NAME};
}

// --- Wayland lifecycle ---

void OverlayWindow::setupWaylandXdgOutputs() {
    if (!wlXdgOutMgr_) return;
    static const zxdg_output_v1_listener kXdgListener = []() {
        zxdg_output_v1_listener l{};
        l.logical_position = &OverlayWindow::onXdgOutputPos;
        l.logical_size = &OverlayWindow::onXdgOutputSize;
        l.done = &OverlayWindow::onXdgOutputDone;
#ifdef ZXDG_OUTPUT_V1_NAME_SINCE_VERSION
        l.name = &onXdgOutputName;
#endif
#ifdef ZXDG_OUTPUT_V1_DESCRIPTION_SINCE_VERSION
        l.description = &onXdgOutputDescription;
#endif
        return l;
    }();
    for (WaylandOutput* out : wlOutputs_) {
        if (!out->xdgOutput && out->wlOutput) {
            out->xdgOutput = zxdg_output_manager_v1_get_xdg_output(wlXdgOutMgr_, out->wlOutput);
            zxdg_output_v1_add_listener(out->xdgOutput, &kXdgListener, out);
        }
    }
    wl_display_roundtrip(wlDisplay_);
}

TargetRect OverlayWindow::selectWaylandMonitor(const TargetRect& requested, int preferredDisplay) {
    monitors_.clear();
    monitorPhysExtents_.clear();
    monitorHz_.clear();

    for (const WaylandOutput* out : wlOutputs_) {
        if (out->modeWidth <= 0 || out->modeHeight <= 0) continue;
        const uint32_t physW = static_cast<uint32_t>(out->modeWidth);
        const uint32_t physH = static_cast<uint32_t>(out->modeHeight);
        const int32_t logX = out->hasXdgPos ? out->xdgX : out->wlX;
        const int32_t logY = out->hasXdgPos ? out->xdgY : out->wlY;
        const uint32_t logW = (out->hasXdgSize && out->xdgWidth > 0)
                                  ? static_cast<uint32_t>(out->xdgWidth)
                                  : std::max(1u, physW / static_cast<uint32_t>(std::max(1, out->scale)));
        const uint32_t logH = (out->hasXdgSize && out->xdgHeight > 0)
                                  ? static_cast<uint32_t>(out->xdgHeight)
                                  : std::max(1u, physH / static_cast<uint32_t>(std::max(1, out->scale)));
        monitors_.push_back(TargetRect{logX, logY, logW, logH});
        monitorPhysExtents_.push_back(VkExtent2D{physW, physH});
        monitorHz_.push_back(out->refreshMhz > 0 ? static_cast<double>(out->refreshMhz) / 1000.0 : 0.0);
    }

    const char* forcedHz = std::getenv("LFG_REFRESH_HZ");
    auto pick = [&](size_t i) -> TargetRect {
        selectedMonitorIdx_ = i;
        refreshHz_ = (i < monitorHz_.size()) ? monitorHz_[i] : 0.0;
        if (forcedHz) refreshHz_ = std::max(0.0, std::atof(forcedHz));
        std::fprintf(stderr, "[overlay] display refresh rate: %.2f Hz%s (Wayland)\n", refreshHz_,
                     forcedHz ? " (LFG_REFRESH_HZ override)" : (refreshHz_ > 0.0 ? "" : " (unknown)"));
        return monitors_[i];
    };

    if (monitors_.empty()) {
        monitors_.push_back(TargetRect{0, 0, 1920, 1080});
        monitorPhysExtents_.push_back(VkExtent2D{1920, 1080});
        monitorHz_.push_back(0.0);
        return pick(0);
    }

    std::fprintf(stderr, "[overlay] detected %zu Wayland display(s):\n", monitors_.size());
    for (size_t i = 0; i < monitors_.size(); ++i) {
        std::fprintf(stderr, "  [%zu] logical=%ux%u+%d+%d physical=%ux%u @ %.2f Hz\n",
                     i, monitors_[i].width, monitors_[i].height, monitors_[i].x, monitors_[i].y,
                     monitorPhysExtents_[i].width, monitorPhysExtents_[i].height, monitorHz_[i]);
    }

    if (preferredDisplay >= 0 && static_cast<size_t>(preferredDisplay) < monitors_.size()) {
        std::fprintf(stderr, "[overlay] using display [%d]\n", preferredDisplay);
        return pick(static_cast<size_t>(preferredDisplay));
    }

    if (requested.width > 0 && requested.height > 0) {
        int32_t cx = requested.x + static_cast<int32_t>(requested.width) / 2;
        int32_t cy = requested.y + static_cast<int32_t>(requested.height) / 2;
        for (size_t i = 0; i < monitors_.size(); ++i) {
            const auto& m = monitors_[i];
            if (cx >= m.x && cx < m.x + static_cast<int32_t>(m.width) &&
                cy >= m.y && cy < m.y + static_cast<int32_t>(m.height)) {
                return pick(i);
            }
        }
    }

    return pick(0);
}

bool OverlayWindow::initWayland(const TargetRect& requested, int preferredDisplay) {
    wlDisplay_ = wl_display_connect(nullptr);
    if (!wlDisplay_) return false;

    wlRegistry_ = wl_display_get_registry(wlDisplay_);
    if (!wlRegistry_) return false;

    static const wl_registry_listener kRegListener = {
        &OverlayWindow::onWlRegistryGlobal,
        &OverlayWindow::onWlRegistryRemove
    };
    wl_registry_add_listener(wlRegistry_, &kRegListener, this);
    wl_display_roundtrip(wlDisplay_);
    wl_display_roundtrip(wlDisplay_);

    if (!wlCompositor_ || !wlLayerShell_ || wlOutputs_.empty()) {
        std::fprintf(stderr, "[overlay] Wayland layer-shell unavailable — falling back to XWayland/X11\n");
        return false;
    }

    setupWaylandXdgOutputs();
    monitorRect_ = selectWaylandMonitor(requested, preferredDisplay);
    swapchainExtent_ = (selectedMonitorIdx_ < monitorPhysExtents_.size())
                           ? monitorPhysExtents_[selectedMonitorIdx_]
                           : VkExtent2D{monitorRect_.width, monitorRect_.height};
    return true;
}

void OverlayWindow::createWaylandSurface() {
    if (!wlDisplay_ || !wlCompositor_ || !wlLayerShell_) return;
    if (wlSurface_) return;

    wlClosed_ = false;
    wlConfigured_ = false;
    wlSurface_ = wl_compositor_create_surface(wlCompositor_);

    wl_region* emptyRegion = wl_compositor_create_region(wlCompositor_);
    wl_surface_set_input_region(wlSurface_, emptyRegion);
    wl_region_destroy(emptyRegion);

    wl_output* targetOut = nullptr;
    size_t validOutIdx = 0;
    for (WaylandOutput* out : wlOutputs_) {
        if (out->modeWidth <= 0 || out->modeHeight <= 0) continue;
        if (validOutIdx == selectedMonitorIdx_) {
            targetOut = out->wlOutput;
            break;
        }
        ++validOutIdx;
    }

    wlLayerSurface_ = zwlr_layer_shell_v1_get_layer_surface(
        wlLayerShell_, wlSurface_, targetOut, ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY, "lfg-overlay");
    zwlr_layer_surface_v1_set_anchor(
        wlLayerSurface_,
        ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP | ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM |
            ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT | ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT);
    zwlr_layer_surface_v1_set_exclusive_zone(wlLayerSurface_, -1);
    zwlr_layer_surface_v1_set_keyboard_interactivity(
        wlLayerSurface_, ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_NONE);
    zwlr_layer_surface_v1_set_size(wlLayerSurface_, 0, 0);

    static const zwlr_layer_surface_v1_listener kLayerListener = {
        &OverlayWindow::onLayerConfigure,
        &OverlayWindow::onLayerClosed
    };
    zwlr_layer_surface_v1_add_listener(wlLayerSurface_, &kLayerListener, this);

    if (wlViewporter_ && monitorRect_.width > 0 && monitorRect_.height > 0) {
        wlViewport_ = wp_viewporter_get_viewport(wlViewporter_, wlSurface_);
        wp_viewport_set_destination(wlViewport_,
                                    static_cast<int32_t>(monitorRect_.width),
                                    static_cast<int32_t>(monitorRect_.height));
    }

    wl_surface_commit(wlSurface_);
    wl_display_roundtrip(wlDisplay_);
}

void OverlayWindow::destroyWaylandSurface() {
    if (wlViewport_) {
        wp_viewport_destroy(wlViewport_);
        wlViewport_ = nullptr;
    }
    if (wlLayerSurface_) {
        zwlr_layer_surface_v1_destroy(wlLayerSurface_);
        wlLayerSurface_ = nullptr;
    }
    if (wlSurface_) {
        wl_surface_destroy(wlSurface_);
        wlSurface_ = nullptr;
    }
    wlConfigured_ = false;
    wlClosed_ = false;
}

void OverlayWindow::cleanupWayland() {
    destroyWaylandSurface();
    for (WaylandOutput* out : wlOutputs_) {
        if (out->xdgOutput) zxdg_output_v1_destroy(out->xdgOutput);
        if (out->wlOutput) wl_output_destroy(out->wlOutput);
        delete out;
    }
    wlOutputs_.clear();
    if (wlXdgOutMgr_) {
        zxdg_output_manager_v1_destroy(wlXdgOutMgr_);
        wlXdgOutMgr_ = nullptr;
    }
    if (wlViewporter_) {
        wp_viewporter_destroy(wlViewporter_);
        wlViewporter_ = nullptr;
    }
    if (wlLayerShell_) {
        zwlr_layer_shell_v1_destroy(wlLayerShell_);
        wlLayerShell_ = nullptr;
    }
    if (wlCompositor_) {
        wl_compositor_destroy(wlCompositor_);
        wlCompositor_ = nullptr;
    }
    if (wlRegistry_) {
        wl_registry_destroy(wlRegistry_);
        wlRegistry_ = nullptr;
    }
    if (wlDisplay_) {
        wl_display_disconnect(wlDisplay_);
        wlDisplay_ = nullptr;
    }
    useWayland_ = false;
}

// --- Show / Hide / Configuration ---

void OverlayWindow::show() {
    if (useWayland_) {
        if (wlClosed_ || !wlSurface_ || surface_ == VK_NULL_HANDLE || swapchain_ == VK_NULL_HANDLE) {
            if (surface_ != VK_NULL_HANDLE || swapchain_ != VK_NULL_HANDLE) {
                waitForIdle();
                vkDeviceWaitIdle(vk_.device());
                destroySwapchain();
                if (surface_) {
                    vkDestroySurfaceKHR(vk_.instance(), surface_, nullptr);
                    surface_ = VK_NULL_HANDLE;
                }
            }
            destroyWaylandSurface();
            createWaylandSurface();
            createSurfaceAndSwapchain();
        }
        mapped_ = true;
        return;
    }
    if (!connection_ || !window_ || mapped_) return;
    makeClickThroughAndBorderless();
    xcb_map_window(connection_, window_);
    uint32_t stackMode = XCB_STACK_MODE_ABOVE;
    xcb_configure_window(connection_, window_, XCB_CONFIG_WINDOW_STACK_MODE, &stackMode);
    xcb_flush(connection_);
    mapped_ = true;
}

void OverlayWindow::hide() {
    if (useWayland_) {
        if (!mapped_ && !wlSurface_) return;
        if (vk_.device() != VK_NULL_HANDLE) {
            waitForIdle();
            vkDeviceWaitIdle(vk_.device());
            destroySwapchain();
            if (surface_) {
                vkDestroySurfaceKHR(vk_.instance(), surface_, nullptr);
                surface_ = VK_NULL_HANDLE;
            }
        }
        destroyWaylandSurface();
        if (wlDisplay_) wl_display_flush(wlDisplay_);
        mapped_ = false;
        return;
    }
    if (!connection_ || !window_ || !mapped_) return;
    xcb_unmap_window(connection_, window_);
    xcb_flush(connection_);
    mapped_ = false;
}

void OverlayWindow::setPreferredDisplay(int displayIndex, const TargetRect& fallbackRect) {
    preferredDisplay_ = displayIndex;
    if (useWayland_) {
        const size_t prevIdx = selectedMonitorIdx_;
        TargetRect rect = selectWaylandMonitor(fallbackRect, preferredDisplay_);
        const VkExtent2D newExtent = (selectedMonitorIdx_ < monitorPhysExtents_.size())
                                         ? monitorPhysExtents_[selectedMonitorIdx_]
                                         : VkExtent2D{rect.width, rect.height};
        if (prevIdx != selectedMonitorIdx_ || monitorRect_.x != rect.x || monitorRect_.y != rect.y ||
            swapchainExtent_.width != newExtent.width || swapchainExtent_.height != newExtent.height) {
            monitorRect_ = rect;
            swapchainExtent_ = newExtent;
            if (vk_.device() != VK_NULL_HANDLE) {
                waitForIdle();
                vkDeviceWaitIdle(vk_.device());
                destroySwapchain();
                if (surface_) {
                    vkDestroySurfaceKHR(vk_.instance(), surface_, nullptr);
                    surface_ = VK_NULL_HANDLE;
                }
            }
            destroyWaylandSurface();
            if (mapped_) {
                createWaylandSurface();
                createSurfaceAndSwapchain();
            }
        }
        return;
    }

    TargetRect rect = resolveTargetMonitor(fallbackRect, preferredDisplay_);
    monitorRect_ = rect;
    updateTargetRect(rect);
    if (swapchainExtent_.width != rect.width || swapchainExtent_.height != rect.height) {
        swapchainExtent_ = {rect.width, rect.height};
        recreateSwapchain();
    }
}

void OverlayWindow::setVsync(bool enabled) {
    if (vsync_ == enabled) return;
    vsync_ = enabled;
    if (surface_ != VK_NULL_HANDLE) {
        recreateSwapchain();
    }
}

// --- Window tracking & alignment ---

void OverlayWindow::alignWindowedTarget(uint32_t capWidth, uint32_t capHeight) {
    hasTargetPos_ = false;
    syncTargetPosition(capWidth, capHeight, true);
}

void OverlayWindow::pollWindowPosition(uint32_t capWidth, uint32_t capHeight) {
    syncTargetPosition(capWidth, capHeight, false);
}

void OverlayWindow::syncTargetPosition(uint32_t capWidth, uint32_t capHeight, bool centerIfFloating) {
    if (capWidth == 0 || capHeight == 0) return;

    const bool fitsMonitor = (capWidth < swapchainExtent_.width || capHeight < swapchainExtent_.height ||
                              capWidth < monitorRect_.width || capHeight < monitorRect_.height);
    if (fitsMonitor || (preferredDisplay_ < 0 && monitors_.size() > 1)) {
        const auto monRects = toMonitorRects(monitors_);
        const MonitorRect curMon{monitorRect_.x, monitorRect_.y, monitorRect_.width, monitorRect_.height};
        const double scaleX = (monitorRect_.width > 0 && swapchainExtent_.width > 0)
                                  ? static_cast<double>(swapchainExtent_.width) / static_cast<double>(monitorRect_.width)
                                  : 1.0;
        const double scaleY = (monitorRect_.height > 0 && swapchainExtent_.height > 0)
                                  ? static_cast<double>(swapchainExtent_.height) / static_cast<double>(monitorRect_.height)
                                  : 1.0;
        const uint32_t logicalCapW = static_cast<uint32_t>(std::lround(static_cast<double>(capWidth) / scaleX));
        const uint32_t logicalCapH = static_cast<uint32_t>(std::lround(static_cast<double>(capHeight) / scaleY));

        WindowPlacement placement = queryOrAlignTargetWindow(
            monRects, curMon, preferredDisplay_,
            (scaleX > 1.01) ? logicalCapW : capWidth,
            (scaleY > 1.01) ? logicalCapH : capHeight,
            centerIfFloating);
        if (placement.received) {
            if (preferredDisplay_ < 0 && monitors_.size() > 1) {
                const int32_t wcx = placement.x + static_cast<int32_t>(logicalCapW) / 2;
                const int32_t wcy = placement.y + static_cast<int32_t>(logicalCapH) / 2;
                for (size_t i = 0; i < monitors_.size(); ++i) {
                    const auto& m = monitors_[i];
                    if (wcx >= m.x && wcx < m.x + static_cast<int32_t>(m.width) &&
                        wcy >= m.y && wcy < m.y + static_cast<int32_t>(m.height)) {
                        if (monitorRect_.x != m.x || monitorRect_.y != m.y ||
                            monitorRect_.width != m.width || monitorRect_.height != m.height) {
                            setPreferredDisplay(static_cast<int>(i), m);
                            preferredDisplay_ = -1;
                        }
                        break;
                    }
                }
            }
            if (capWidth >= swapchainExtent_.width && capHeight >= swapchainExtent_.height) {
                hasTargetPos_ = false;
                return;
            }
            const double curScaleX =
                (monitorRect_.width > 0 && swapchainExtent_.width > 0)
                    ? static_cast<double>(swapchainExtent_.width) / static_cast<double>(monitorRect_.width)
                    : 1.0;
            const double curScaleY =
                (monitorRect_.height > 0 && swapchainExtent_.height > 0)
                    ? static_cast<double>(swapchainExtent_.height) / static_cast<double>(monitorRect_.height)
                    : 1.0;
            targetDstX_ = static_cast<int32_t>(std::lround(static_cast<double>(placement.x - monitorRect_.x) * curScaleX));
            targetDstY_ = static_cast<int32_t>(std::lround(static_cast<double>(placement.y - monitorRect_.y) * curScaleY));
            hasTargetPos_ = true;
            if (centerIfFloating) {
                std::fprintf(stderr, "[overlay] aligned to target window at +%d+%d (%s)\n",
                             targetDstX_, targetDstY_, placement.isMaximized ? "maximized - preserved" : "centered");
            }
            return;
        }
    }

    if (capWidth >= monitorRect_.width && capHeight >= monitorRect_.height) return;
    if (useWayland_ || !connection_) return;

    const bool likelyMaximized =
        (capWidth >= monitorRect_.width - 64 && capHeight >= monitorRect_.height - 128);
    const xcb_setup_t* setup = xcb_get_setup(connection_);
    xcb_screen_iterator_t screenIter = xcb_setup_roots_iterator(setup);
    for (int i = 0; i < screenNumber_; ++i) xcb_screen_next(&screenIter);
    xcb_screen_t* screen = screenIter.data;

    if (likelyMaximized) {
        int32_t workX = monitorRect_.x;
        int32_t workY = monitorRect_.y;
        int32_t workW = static_cast<int32_t>(monitorRect_.width);
        xcb_atom_t netWorkArea = internAtom(connection_, "_NET_WORKAREA");
        if (netWorkArea != XCB_ATOM_NONE) {
            xcb_get_property_cookie_t waCookie =
                xcb_get_property(connection_, 0, screen->root, netWorkArea, XCB_ATOM_CARDINAL, 0, 4);
            xcb_get_property_reply_t* waReply = xcb_get_property_reply(connection_, waCookie, nullptr);
            if (waReply) {
                if (xcb_get_property_value_length(waReply) >= static_cast<int>(4 * sizeof(uint32_t))) {
                    const auto* wa = static_cast<const uint32_t*>(xcb_get_property_value(waReply));
                    int32_t wx = static_cast<int32_t>(wa[0]);
                    int32_t wy = static_cast<int32_t>(wa[1]);
                    int32_t ww = static_cast<int32_t>(wa[2]);
                    if (wx >= monitorRect_.x && wx < monitorRect_.x + static_cast<int32_t>(monitorRect_.width) &&
                        wy >= monitorRect_.y && wy < monitorRect_.y + static_cast<int32_t>(monitorRect_.height)) {
                        workX = wx;
                        workY = wy;
                        workW = ww;
                    }
                }
                free(waReply);
            }
        }
        targetDstX_ = (workX - monitorRect_.x) + std::max(0, (workW - static_cast<int32_t>(capWidth)) / 2);
        targetDstY_ = (workY - monitorRect_.y);
        hasTargetPos_ = true;
        return;
    }

    xcb_query_tree_cookie_t treeCookie = xcb_query_tree(connection_, screen->root);
    xcb_query_tree_reply_t* tree = xcb_query_tree_reply(connection_, treeCookie, nullptr);
    if (!tree) return;

    xcb_window_t* children = xcb_query_tree_children(tree);
    int len = xcb_query_tree_children_length(tree);

    for (int i = len - 1; i >= 0; --i) {
        xcb_window_t w = children[i];
        if (w == window_) continue;

        xcb_get_window_attributes_cookie_t attrCookie = xcb_get_window_attributes(connection_, w);
        xcb_get_geometry_cookie_t geomCookie = xcb_get_geometry(connection_, w);
        xcb_get_window_attributes_reply_t* attr = xcb_get_window_attributes_reply(connection_, attrCookie, nullptr);
        xcb_get_geometry_reply_t* geom = xcb_get_geometry_reply(connection_, geomCookie, nullptr);

        if (attr && geom && attr->map_state == XCB_MAP_STATE_VIEWABLE && !attr->override_redirect) {
            int dw = std::abs(static_cast<int>(geom->width) - static_cast<int>(capWidth));
            int dh = std::abs(static_cast<int>(geom->height) - static_cast<int>(capHeight));
            if (dw <= 48 && dh <= 96 && !(geom->width == 540 && geom->height == 680)) {
                int32_t newX = geom->x;
                int32_t newY = geom->y;
                if (centerIfFloating) {
                    newX = monitorRect_.x + (static_cast<int32_t>(monitorRect_.width) - geom->width) / 2;
                    newY = monitorRect_.y + (static_cast<int32_t>(monitorRect_.height) - geom->height) / 2;
                    uint32_t vals[2] = {static_cast<uint32_t>(newX), static_cast<uint32_t>(newY)};
                    xcb_configure_window(connection_, w, XCB_CONFIG_WINDOW_X | XCB_CONFIG_WINDOW_Y, vals);
                }
                targetDstX_ = newX - monitorRect_.x;
                targetDstY_ = newY - monitorRect_.y;
                hasTargetPos_ = true;
                free(attr);
                free(geom);
                break;
            }
        }
        if (attr) free(attr);
        if (geom) free(geom);
    }

    free(tree);
    xcb_flush(connection_);
}

// --- XCB fallback backend ---

TargetRect OverlayWindow::resolveTargetMonitor(const TargetRect& requested, int preferredDisplay) {
    const xcb_setup_t* setup = xcb_get_setup(connection_);
    xcb_screen_iterator_t screenIter = xcb_setup_roots_iterator(setup);
    for (int i = 0; i < screenNumber_; ++i) xcb_screen_next(&screenIter);
    xcb_screen_t* screen = screenIter.data;

    monitors_.clear();
    monitorPhysExtents_.clear();
    monitorHz_.clear();
    xcb_randr_get_screen_resources_current_cookie_t resCookie =
        xcb_randr_get_screen_resources_current(connection_, screen->root);
    xcb_randr_get_screen_resources_current_reply_t* resReply =
        xcb_randr_get_screen_resources_current_reply(connection_, resCookie, nullptr);

    if (resReply) {
        int numCrtcs = xcb_randr_get_screen_resources_current_crtcs_length(resReply);
        xcb_randr_crtc_t* crtcs = xcb_randr_get_screen_resources_current_crtcs(resReply);
        const int numModes = xcb_randr_get_screen_resources_current_modes_length(resReply);
        const xcb_randr_mode_info_t* modes = xcb_randr_get_screen_resources_current_modes(resReply);
        auto modeRefreshHz = [&](xcb_randr_mode_t id) -> double {
            for (int m = 0; m < numModes; ++m) {
                if (modes[m].id != id) continue;
                double vtotal = modes[m].vtotal;
                if (modes[m].mode_flags & XCB_RANDR_MODE_FLAG_DOUBLE_SCAN) vtotal *= 2.0;
                if (modes[m].mode_flags & XCB_RANDR_MODE_FLAG_INTERLACE) vtotal /= 2.0;
                if (modes[m].htotal == 0 || vtotal <= 0.0) return 0.0;
                return static_cast<double>(modes[m].dot_clock) / (static_cast<double>(modes[m].htotal) * vtotal);
            }
            return 0.0;
        };
        for (int i = 0; i < numCrtcs; ++i) {
            xcb_randr_get_crtc_info_cookie_t crtcCookie =
                xcb_randr_get_crtc_info(connection_, crtcs[i], resReply->config_timestamp);
            xcb_randr_get_crtc_info_reply_t* crtc =
                xcb_randr_get_crtc_info_reply(connection_, crtcCookie, nullptr);
            if (crtc) {
                if (crtc->width > 0 && crtc->height > 0 &&
                    xcb_randr_get_crtc_info_outputs_length(crtc) > 0) {
                    monitors_.push_back(TargetRect{crtc->x, crtc->y, crtc->width, crtc->height});
                    monitorPhysExtents_.push_back(VkExtent2D{crtc->width, crtc->height});
                    monitorHz_.push_back(modeRefreshHz(crtc->mode));
                }
                free(crtc);
            }
        }
        free(resReply);
    }

    const char* forcedHz = std::getenv("LFG_REFRESH_HZ");
    auto pick = [&](size_t i) -> TargetRect {
        selectedMonitorIdx_ = i;
        refreshHz_ = (i < monitorHz_.size()) ? monitorHz_[i] : 0.0;
        if (forcedHz) refreshHz_ = std::max(0.0, std::atof(forcedHz));
        std::fprintf(stderr, "[overlay] display refresh rate: %.2f Hz%s (XCB)\n", refreshHz_,
                     forcedHz ? " (LFG_REFRESH_HZ override)" : (refreshHz_ > 0.0 ? "" : " (unknown)"));
        return monitors_[i];
    };

    if (monitors_.empty()) {
        monitors_.push_back(TargetRect{0, 0, screen->width_in_pixels, screen->height_in_pixels});
        monitorPhysExtents_.push_back(VkExtent2D{screen->width_in_pixels, screen->height_in_pixels});
        monitorHz_.push_back(0.0);
        return pick(0);
    }

    if (preferredDisplay >= 0 && static_cast<size_t>(preferredDisplay) < monitors_.size()) {
        return pick(static_cast<size_t>(preferredDisplay));
    }

    if (requested.width > 0 && requested.height > 0) {
        int32_t cx = requested.x + static_cast<int32_t>(requested.width) / 2;
        int32_t cy = requested.y + static_cast<int32_t>(requested.height) / 2;
        for (size_t i = 0; i < monitors_.size(); ++i) {
            const auto& m = monitors_[i];
            if (cx >= m.x && cx < m.x + static_cast<int32_t>(m.width) &&
                cy >= m.y && cy < m.y + static_cast<int32_t>(m.height)) {
                return pick(i);
            }
        }
    }

    xcb_query_pointer_cookie_t ptrCookie = xcb_query_pointer(connection_, screen->root);
    xcb_query_pointer_reply_t* ptrReply = xcb_query_pointer_reply(connection_, ptrCookie, nullptr);
    if (ptrReply) {
        int32_t px = ptrReply->root_x;
        int32_t py = ptrReply->root_y;
        free(ptrReply);
        for (size_t i = 0; i < monitors_.size(); ++i) {
            const auto& m = monitors_[i];
            if (px >= m.x && px < m.x + static_cast<int32_t>(m.width) &&
                py >= m.y && py < m.y + static_cast<int32_t>(m.height)) {
                return pick(i);
            }
        }
    }

    return pick(0);
}

void OverlayWindow::createXcbWindow(const TargetRect& requested, int preferredDisplay) {
    const xcb_setup_t* setup = xcb_get_setup(connection_);
    xcb_screen_iterator_t screenIter = xcb_setup_roots_iterator(setup);
    for (int i = 0; i < screenNumber_; ++i) xcb_screen_next(&screenIter);
    xcb_screen_t* screen = screenIter.data;

    TargetRect rect = resolveTargetMonitor(requested, preferredDisplay);
    monitorRect_ = rect;

    window_ = xcb_generate_id(connection_);
    uint32_t valueMask = XCB_CW_BACK_PIXEL | XCB_CW_BORDER_PIXEL | XCB_CW_OVERRIDE_REDIRECT |
                         XCB_CW_EVENT_MASK | XCB_CW_COLORMAP;
    uint32_t values[] = {
        screen->black_pixel, 0, 1, XCB_EVENT_MASK_STRUCTURE_NOTIFY, screen->default_colormap,
    };
    xcb_create_window(connection_, screen->root_depth, window_, screen->root, static_cast<int16_t>(rect.x),
                      static_cast<int16_t>(rect.y), static_cast<uint16_t>(rect.width),
                      static_cast<uint16_t>(rect.height), 0, XCB_WINDOW_CLASS_INPUT_OUTPUT,
                      screen->root_visual, valueMask, values);

    swapchainExtent_ = {rect.width, rect.height};
    makeClickThroughAndBorderless();
    xcb_flush(connection_);
    mapped_ = false;
}

void OverlayWindow::makeClickThroughAndBorderless() {
    if (useWayland_ || !connection_) return;
    xcb_atom_t netWmState = internAtom(connection_, "_NET_WM_STATE");
    xcb_atom_t stateAbove = internAtom(connection_, "_NET_WM_STATE_ABOVE");
    xcb_atom_t stateSkipTaskbar = internAtom(connection_, "_NET_WM_STATE_SKIP_TASKBAR");
    xcb_atom_t stateSkipPager = internAtom(connection_, "_NET_WM_STATE_SKIP_PAGER");
    xcb_atom_t states[] = {stateAbove, stateSkipTaskbar, stateSkipPager};
    xcb_change_property(connection_, XCB_PROP_MODE_REPLACE, window_, netWmState, XCB_ATOM_ATOM, 32,
                        3, states);

    xcb_atom_t netWmWindowType = internAtom(connection_, "_NET_WM_WINDOW_TYPE");
    xcb_atom_t typeUtility = internAtom(connection_, "_NET_WM_WINDOW_TYPE_UTILITY");
    xcb_change_property(connection_, XCB_PROP_MODE_REPLACE, window_, netWmWindowType, XCB_ATOM_ATOM,
                        32, 1, &typeUtility);

    const char* overlayTitle = "LFG Overlay";
    xcb_change_property(connection_, XCB_PROP_MODE_REPLACE, window_, XCB_ATOM_WM_NAME,
                        XCB_ATOM_STRING, 8, static_cast<uint32_t>(std::strlen(overlayTitle)), overlayTitle);
    xcb_atom_t netWmName = internAtom(connection_, "_NET_WM_NAME");
    xcb_atom_t utf8String = internAtom(connection_, "UTF8_STRING");
    if (netWmName != XCB_ATOM_NONE && utf8String != XCB_ATOM_NONE) {
        xcb_change_property(connection_, XCB_PROP_MODE_REPLACE, window_, netWmName,
                            utf8String, 8, static_cast<uint32_t>(std::strlen(overlayTitle)), overlayTitle);
    }
    const char wmClass[] = "lfg\0LFG\0";
    xcb_change_property(connection_, XCB_PROP_MODE_REPLACE, window_, XCB_ATOM_WM_CLASS,
                        XCB_ATOM_STRING, 8, sizeof(wmClass) - 1, wmClass);

    xcb_atom_t netWmWindowOpacity = internAtom(connection_, "_NET_WM_WINDOW_OPACITY");
    if (netWmWindowOpacity != XCB_ATOM_NONE) {
        uint32_t opacity = 0xFEFFFFFFu;
        xcb_change_property(connection_, XCB_PROP_MODE_REPLACE, window_, netWmWindowOpacity,
                            XCB_ATOM_CARDINAL, 32, 1, &opacity);
    }

    const xcb_query_extension_reply_t* shapeExt = xcb_get_extension_data(connection_, &xcb_shape_id);
    if (shapeExt && shapeExt->present) {
        xcb_shape_rectangles(connection_, XCB_SHAPE_SO_SET, XCB_SHAPE_SK_INPUT, XCB_CLIP_ORDERING_UNSORTED,
                             window_, 0, 0, 0, nullptr);
    }
}

void OverlayWindow::updateTargetRect(const TargetRect& rect) {
    if (useWayland_ || !connection_ || !window_) return;
    uint32_t values[] = {static_cast<uint32_t>(rect.x), static_cast<uint32_t>(rect.y), rect.width, rect.height};
    xcb_configure_window(connection_, window_,
                         XCB_CONFIG_WINDOW_X | XCB_CONFIG_WINDOW_Y | XCB_CONFIG_WINDOW_WIDTH |
                             XCB_CONFIG_WINDOW_HEIGHT,
                         values);
    xcb_flush(connection_);
}

// --- Present 2-slot ring & lock-free HUD ---

void OverlayWindow::createPresentResources() {
    const VkDeviceSize hudSize = static_cast<VkDeviceSize>(kHudWidth) * kHudHeight * sizeof(uint32_t);

    VkFenceCreateInfo fenceInfo{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    fenceInfo.flags = VK_FENCE_CREATE_SIGNALED_BIT;

    VkCommandBufferAllocateInfo cmdAlloc{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    cmdAlloc.commandPool = vk_.graphicsCommandPool();
    cmdAlloc.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cmdAlloc.commandBufferCount = 1;

    VkBufferCreateInfo bufInfo{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bufInfo.size = hudSize;
    bufInfo.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    bufInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;

    for (auto& slot : presentSlots_) {
        VK_CHECK(vkAllocateCommandBuffers(vk_.device(), &cmdAlloc, &slot.cmd));
        VK_CHECK(vkCreateFence(vk_.device(), &fenceInfo, nullptr, &slot.fence));

        VK_CHECK(vkCreateBuffer(vk_.device(), &bufInfo, nullptr, &slot.hudBuffer));
        VkMemoryRequirements memReqs;
        vkGetBufferMemoryRequirements(vk_.device(), slot.hudBuffer, &memReqs);
        VkMemoryAllocateInfo allocInfo{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        allocInfo.allocationSize = memReqs.size;
        allocInfo.memoryTypeIndex = vk_.findMemoryType(
            memReqs.memoryTypeBits,
            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        VK_CHECK(vkAllocateMemory(vk_.device(), &allocInfo, nullptr, &slot.hudMemory));
        VK_CHECK(vkBindBufferMemory(vk_.device(), slot.hudBuffer, slot.hudMemory, 0));
        VK_CHECK(vkMapMemory(vk_.device(), slot.hudMemory, 0, hudSize, 0, &slot.hudMapped));

        renderHudBitmap(slot, 0, 0);
    }
}

void OverlayWindow::destroyPresentResources() {
    for (auto& slot : presentSlots_) {
        if (slot.hudMemory) {
            if (slot.hudMapped) {
                vkUnmapMemory(vk_.device(), slot.hudMemory);
                slot.hudMapped = nullptr;
            }
            vkFreeMemory(vk_.device(), slot.hudMemory, nullptr);
            slot.hudMemory = VK_NULL_HANDLE;
        }
        if (slot.hudBuffer) {
            vkDestroyBuffer(vk_.device(), slot.hudBuffer, nullptr);
            slot.hudBuffer = VK_NULL_HANDLE;
        }
        if (slot.fence) {
            vkDestroyFence(vk_.device(), slot.fence, nullptr);
            slot.fence = VK_NULL_HANDLE;
        }
        slot.cmd = VK_NULL_HANDLE;
        slot.hudCopies.clear();
    }
}

void OverlayWindow::renderHudBitmap(PresentSlot& slot, int capFps, int outFps) {
    if (!slot.hudMapped) return;
    if (slot.renderedCapFps == capFps && slot.renderedOutFps == outFps &&
        slot.hudFormat == swapchainFormat_ && !slot.hudCopies.empty()) {
        return;
    }
    slot.renderedCapFps = capFps;
    slot.renderedOutFps = outFps;
    slot.hudFormat = swapchainFormat_;

    constexpr uint32_t bpp = sizeof(uint32_t);
    auto* px32 = static_cast<uint32_t*>(slot.hudMapped);

    auto getPx = [&](uint32_t idx) -> uint32_t {
        return px32[idx];
    };
    auto setPx = [&](uint32_t idx, uint32_t val) {
        px32[idx] = val;
    };

    std::memset(slot.hudMapped, 0, static_cast<size_t>(kHudWidth) * kHudHeight * bpp);
    slot.hudCopies.clear();

    const uint32_t shadowColor = packHudColor32(swapchainFormat_, 12, 14, 18, 255);
    const uint32_t textColor   = packHudColor32(swapchainFormat_, 255, 255, 255, 255);

    char label[32];
    std::snprintf(label, sizeof(label), "%3d -> %-3d", capFps, outFps);

    constexpr int kScale = 2;
    constexpr int kCharW = 5 * kScale;
    constexpr int kSpacing = 3;
    int cursorX = 8;
    int startY = (static_cast<int>(kHudHeight) - 7 * kScale) / 2;

    std::vector<std::pair<int, int>> textPixels;
    textPixels.reserve(64 * kScale * kScale);

    for (size_t i = 0; label[i] != '\0'; ++i) {
        const uint8_t* rows = glyph5x7Full(label[i]);
        for (int gy = 0; gy < 7; ++gy) {
            uint8_t rowBits = rows[gy];
            for (int gx = 0; gx < 5; ++gx) {
                if ((rowBits >> (4 - gx)) & 1) {
                    for (int sy = 0; sy < kScale; ++sy) {
                        for (int sx = 0; sx < kScale; ++sx) {
                            int px = cursorX + gx * kScale + sx;
                            int py = startY + gy * kScale + sy;
                            if (px >= 0 && px < static_cast<int>(kHudWidth) &&
                                py >= 0 && py < static_cast<int>(kHudHeight)) {
                                textPixels.emplace_back(px, py);
                            }
                        }
                    }
                }
            }
        }
        cursorX += kCharW + kSpacing;
    }

    for (const auto& [px, py] : textPixels) {
        for (int dy = -1; dy <= 1; ++dy) {
            for (int dx = -1; dx <= 1; ++dx) {
                if (dx == 0 && dy == 0) continue;
                int nx = px + dx;
                int ny = py + dy;
                if (nx >= 0 && nx < static_cast<int>(kHudWidth) &&
                    ny >= 0 && ny < static_cast<int>(kHudHeight)) {
                    const uint32_t idx = static_cast<uint32_t>(ny) * kHudWidth + static_cast<uint32_t>(nx);
                    if (getPx(idx) == 0) setPx(idx, shadowColor);
                }
            }
        }
    }

    for (const auto& [px, py] : textPixels) {
        setPx(static_cast<uint32_t>(py) * kHudWidth + static_cast<uint32_t>(px), textColor);
    }

    for (uint32_t y = 0; y < kHudHeight; ++y) {
        uint32_t x = 0;
        while (x < kHudWidth) {
            if (getPx(y * kHudWidth + x) != 0) {
                uint32_t startX = x;
                while (x < kHudWidth && getPx(y * kHudWidth + x) != 0) ++x;
                uint32_t runLen = x - startX;
                VkBufferImageCopy copy{};
                copy.bufferOffset = static_cast<VkDeviceSize>(y * kHudWidth + startX) * bpp;
                copy.bufferRowLength = kHudWidth;
                copy.bufferImageHeight = kHudHeight;
                copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
                copy.imageOffset = {static_cast<int32_t>(12 + startX), static_cast<int32_t>(12 + y), 0};
                copy.imageExtent = {runLen, 1, 1};
                slot.hudCopies.push_back(copy);
            } else {
                ++x;
            }
        }
    }
}

void OverlayWindow::setFps(float captureFps, float outputFps) {
    atomicCapFps_.store(std::max(0, static_cast<int>(std::lround(captureFps))), std::memory_order_relaxed);
    atomicOutFps_.store(std::max(0, static_cast<int>(std::lround(outputFps))), std::memory_order_relaxed);
}

// --- Vulkan surface & swapchain ---

void OverlayWindow::createSurfaceAndSwapchain() {
    if (surface_ == VK_NULL_HANDLE) {
        if (useWayland_) {
            VkWaylandSurfaceCreateInfoKHR surfaceInfo{VK_STRUCTURE_TYPE_WAYLAND_SURFACE_CREATE_INFO_KHR};
            surfaceInfo.display = wlDisplay_;
            surfaceInfo.surface = wlSurface_;
            VK_CHECK(vkCreateWaylandSurfaceKHR(vk_.instance(), &surfaceInfo, nullptr, &surface_));
        } else {
            VkXcbSurfaceCreateInfoKHR surfaceInfo{VK_STRUCTURE_TYPE_XCB_SURFACE_CREATE_INFO_KHR};
            surfaceInfo.connection = connection_;
            surfaceInfo.window = window_;
            VK_CHECK(vkCreateXcbSurfaceKHR(vk_.instance(), &surfaceInfo, nullptr, &surface_));
        }

        VkBool32 canPresent = VK_FALSE;
        VK_CHECK(vkGetPhysicalDeviceSurfaceSupportKHR(vk_.physicalDevice(), vk_.queueFamilies().graphicsPresent,
                                                       surface_, &canPresent));
        if (!canPresent) {
            throw std::runtime_error("The selected GPU cannot present to this overlay surface "
                                     "(on a hybrid laptop, try running without --nvidia)");
        }
    }

    VkSurfaceCapabilitiesKHR caps;
    VK_CHECK(vkGetPhysicalDeviceSurfaceCapabilitiesKHR(vk_.physicalDevice(), surface_, &caps));

    uint32_t formatCount = 0;
    vkGetPhysicalDeviceSurfaceFormatsKHR(vk_.physicalDevice(), surface_, &formatCount, nullptr);
    std::vector<VkSurfaceFormatKHR> formats(formatCount);
    vkGetPhysicalDeviceSurfaceFormatsKHR(vk_.physicalDevice(), surface_, &formatCount, formats.data());
    if (formats.empty()) {
        throw std::runtime_error("vkGetPhysicalDeviceSurfaceFormatsKHR returned 0 surface formats");
    }

    VkSurfaceFormatKHR chosenFormat = formats[0];
    bool found = false;
    for (const auto& f : formats) {
        if (f.format == VK_FORMAT_B8G8R8A8_UNORM &&
            f.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) {
            chosenFormat = f;
            found = true;
            break;
        }
    }
    if (!found) {
        for (const auto& f : formats) {
            if (f.format == VK_FORMAT_B8G8R8A8_UNORM) {
                chosenFormat = f;
                break;
            }
        }
    }

    swapchainFormat_ = chosenFormat.format;
    std::fprintf(stderr, "[overlay] swapchain format=%s\n", vkFormatName(swapchainFormat_));

    uint32_t presentModeCount = 0;
    vkGetPhysicalDeviceSurfacePresentModesKHR(vk_.physicalDevice(), surface_, &presentModeCount, nullptr);
    std::vector<VkPresentModeKHR> presentModes(presentModeCount);
    vkGetPhysicalDeviceSurfacePresentModesKHR(vk_.physicalDevice(), surface_, &presentModeCount,
                                              presentModes.data());
    auto hasMode = [&](VkPresentModeKHR m) {
        return std::find(presentModes.begin(), presentModes.end(), m) != presentModes.end();
    };
    VkPresentModeKHR chosenPresentMode = VK_PRESENT_MODE_FIFO_KHR;
    if (vsync_) {
        chosenPresentMode = VK_PRESENT_MODE_FIFO_KHR;
    } else if (hasMode(VK_PRESENT_MODE_IMMEDIATE_KHR)) {
        chosenPresentMode = VK_PRESENT_MODE_IMMEDIATE_KHR;
    } else if (hasMode(VK_PRESENT_MODE_MAILBOX_KHR)) {
        chosenPresentMode = VK_PRESENT_MODE_MAILBOX_KHR;
    } else if (hasMode(VK_PRESENT_MODE_FIFO_RELAXED_KHR)) {
        chosenPresentMode = VK_PRESENT_MODE_FIFO_RELAXED_KHR;
    }
    if (const char* pm = std::getenv("LFG_PRESENT_MODE")) {
        const std::string want = pm;
        if (want == "fifo") chosenPresentMode = VK_PRESENT_MODE_FIFO_KHR;
        else if (want == "relaxed" && hasMode(VK_PRESENT_MODE_FIFO_RELAXED_KHR)) chosenPresentMode = VK_PRESENT_MODE_FIFO_RELAXED_KHR;
        else if (want == "mailbox" && hasMode(VK_PRESENT_MODE_MAILBOX_KHR)) chosenPresentMode = VK_PRESENT_MODE_MAILBOX_KHR;
        else if (want == "immediate" && hasMode(VK_PRESENT_MODE_IMMEDIATE_KHR)) chosenPresentMode = VK_PRESENT_MODE_IMMEDIATE_KHR;
    }
    presentMode_ = chosenPresentMode;
    std::fprintf(stderr, "[overlay] present mode (vsync=%s): %s\n",
                 vsync_ ? "ON" : "OFF",
                 chosenPresentMode == VK_PRESENT_MODE_FIFO_KHR         ? "FIFO (vsync queue)" :
                 chosenPresentMode == VK_PRESENT_MODE_FIFO_RELAXED_KHR ? "FIFO_RELAXED" :
                 chosenPresentMode == VK_PRESENT_MODE_MAILBOX_KHR      ? "MAILBOX (tear-free low-latency PLL paced)" :
                                                                         "IMMEDIATE (uncapped low-latency PLL paced)");

    swapchainExtent_ = caps.currentExtent.width != UINT32_MAX
                           ? caps.currentExtent
                           : VkExtent2D{std::clamp(swapchainExtent_.width, caps.minImageExtent.width,
                                                   caps.maxImageExtent.width),
                                        std::clamp(swapchainExtent_.height, caps.minImageExtent.height,
                                                   caps.maxImageExtent.height)};

    uint32_t desiredImages = (chosenPresentMode == VK_PRESENT_MODE_MAILBOX_KHR ||
                              chosenPresentMode == VK_PRESENT_MODE_IMMEDIATE_KHR)
                                 ? 4u
                                 : 3u;
    uint32_t imageCount = std::max(caps.minImageCount + 1, desiredImages);
    if (caps.maxImageCount > 0) imageCount = std::min(imageCount, caps.maxImageCount);

    VkSwapchainCreateInfoKHR swapInfo{VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
    swapInfo.surface = surface_;
    swapInfo.minImageCount = imageCount;
    swapInfo.imageFormat = chosenFormat.format;
    swapInfo.imageColorSpace = chosenFormat.colorSpace;
    swapInfo.imageExtent = swapchainExtent_;
    swapInfo.imageArrayLayers = 1;
    swapInfo.imageUsage = VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    swapInfo.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
    swapInfo.preTransform = caps.currentTransform;
    VkCompositeAlphaFlagBitsKHR compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    for (VkCompositeAlphaFlagBitsKHR candidate :
         {VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR, VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR,
          VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR, VK_COMPOSITE_ALPHA_POST_MULTIPLIED_BIT_KHR}) {
        if (caps.supportedCompositeAlpha & candidate) {
            compositeAlpha = candidate;
            break;
        }
    }
    swapInfo.compositeAlpha = compositeAlpha;
    swapInfo.presentMode = chosenPresentMode;
    swapInfo.clipped = VK_TRUE;
    VK_CHECK(vkCreateSwapchainKHR(vk_.device(), &swapInfo, nullptr, &swapchain_));

    uint32_t swapImageCount = 0;
    vkGetSwapchainImagesKHR(vk_.device(), swapchain_, &swapImageCount, nullptr);
    swapchainImages_.resize(swapImageCount);
    vkGetSwapchainImagesKHR(vk_.device(), swapchain_, &swapImageCount, swapchainImages_.data());

    imageAvailable_.resize(swapImageCount);
    renderFinished_.resize(swapImageCount);
    imageInitialized_.assign(swapImageCount, 0);
    syncIndex_ = 0;
    imageBlitRect_.assign(swapImageCount, TargetRect{0, 0, swapchainExtent_.width, swapchainExtent_.height});
    VkSemaphoreCreateInfo semInfo{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    for (uint32_t i = 0; i < swapImageCount; ++i) {
        VK_CHECK(vkCreateSemaphore(vk_.device(), &semInfo, nullptr, &imageAvailable_[i]));
        VK_CHECK(vkCreateSemaphore(vk_.device(), &semInfo, nullptr, &renderFinished_[i]));
    }
}

void OverlayWindow::recreateSwapchain() {
    waitForIdle();
    vkDeviceWaitIdle(vk_.device());
    destroySwapchain();
    createSurfaceAndSwapchain();
}

void OverlayWindow::destroySwapchain() {
    for (VkSemaphore sem : imageAvailable_) {
        if (sem) vkDestroySemaphore(vk_.device(), sem, nullptr);
    }
    imageAvailable_.clear();
    for (VkSemaphore sem : renderFinished_) {
        if (sem) vkDestroySemaphore(vk_.device(), sem, nullptr);
    }
    renderFinished_.clear();
    if (swapchain_) {
        vkDestroySwapchainKHR(vk_.device(), swapchain_, nullptr);
        swapchain_ = VK_NULL_HANDLE;
    }
    swapchainImages_.clear();
    imageInitialized_.clear();
}

// --- Frame presentation ---

bool OverlayWindow::presentImage(VkImage image, VkImageLayout srcLayout, uint32_t width, uint32_t height,
                                 VkSemaphore waitTimelineSem, uint64_t waitTimelineVal) {
    if (useWayland_) {
        if (wlDisplay_) wl_display_dispatch_pending(wlDisplay_);
        if (wlClosed_ || !wlSurface_ || surface_ == VK_NULL_HANDLE || swapchain_ == VK_NULL_HANDLE) {
            show();
        }
    }
    if (imageAvailable_.empty() || swapchain_ == VK_NULL_HANDLE) return false;

    PresentSlot& slot = presentSlots_[presentSlotIdx_];
    presentSlotIdx_ ^= 1u;

    VK_CHECK(vkWaitForFences(vk_.device(), 1, &slot.fence, VK_TRUE, UINT64_MAX));

    if (showFps_) {
        const int cap = atomicCapFps_.load(std::memory_order_relaxed);
        const int out = atomicOutFps_.load(std::memory_order_relaxed);
        if (slot.renderedCapFps != cap || slot.renderedOutFps != out || slot.hudFormat != swapchainFormat_) {
            renderHudBitmap(slot, cap, out);
        }
    }

    VkSemaphore acquireSem = imageAvailable_[syncIndex_];
    syncIndex_ = (syncIndex_ + 1) % static_cast<uint32_t>(imageAvailable_.size());

    uint32_t imageIndex = 0;
    VkResult acquireResult = vkAcquireNextImageKHR(vk_.device(), swapchain_, UINT64_MAX, acquireSem,
                                                   VK_NULL_HANDLE, &imageIndex);
    if (acquireResult == VK_ERROR_OUT_OF_DATE_KHR) {
        recreateSwapchain();
        if (imageAvailable_.empty()) return false;
        acquireSem = imageAvailable_[syncIndex_];
        syncIndex_ = (syncIndex_ + 1) % static_cast<uint32_t>(imageAvailable_.size());
        acquireResult = vkAcquireNextImageKHR(vk_.device(), swapchain_, UINT64_MAX, acquireSem,
                                              VK_NULL_HANDLE, &imageIndex);
        if (acquireResult == VK_ERROR_OUT_OF_DATE_KHR) return false;
    }
    if (acquireResult != VK_SUCCESS && acquireResult != VK_SUBOPTIMAL_KHR) VK_CHECK(acquireResult);

    int32_t dstW = static_cast<int32_t>(width);
    int32_t dstH = static_cast<int32_t>(height);
    const int32_t monW = static_cast<int32_t>(swapchainExtent_.width);
    const int32_t monH = static_cast<int32_t>(swapchainExtent_.height);

    if (dstW > monW || dstH > monH) {
        double scale = std::min(static_cast<double>(monW) / std::max(1, dstW),
                                static_cast<double>(monH) / std::max(1, dstH));
        dstW = std::max(1, static_cast<int32_t>(std::lround(dstW * scale)));
        dstH = std::max(1, static_cast<int32_t>(std::lround(dstH * scale)));
    }

    int32_t dstX0 = (monW - dstW) / 2;
    int32_t dstY0 = (monH - dstH) / 2;
    if (hasTargetPos_ && dstW == static_cast<int32_t>(width) && dstH == static_cast<int32_t>(height)) {
        dstX0 = std::clamp(targetDstX_, 0, std::max(0, monW - dstW));
        dstY0 = std::clamp(targetDstY_, 0, std::max(0, monH - dstH));
    }
    const int32_t dstX1 = dstX0 + dstW;
    const int32_t dstY1 = dstY0 + dstH;

    bool rectChanged = true;
    if (imageIndex < imageBlitRect_.size()) {
        const auto& prev = imageBlitRect_[imageIndex];
        rectChanged = (prev.x != dstX0 || prev.y != dstY0 ||
                       prev.width != static_cast<uint32_t>(dstW) ||
                       prev.height != static_cast<uint32_t>(dstH));
        imageBlitRect_[imageIndex] =
            TargetRect{dstX0, dstY0, static_cast<uint32_t>(dstW), static_cast<uint32_t>(dstH)};
    }

    VK_CHECK(vkResetCommandBuffer(slot.cmd, 0));
    VkCommandBufferBeginInfo beginInfo{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    beginInfo.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    VK_CHECK(vkBeginCommandBuffer(slot.cmd, &beginInfo));

    VkImage blitSrcImage = image;
    VkImageLayout blitSrcLayout = srcLayout;

    VkImage dstImage = swapchainImages_[imageIndex];
    const bool firstUse = (imageIndex < imageInitialized_.size() && imageInitialized_[imageIndex] == 0);
    const bool needsBlackClear = (firstUse || rectChanged) && (dstW < monW || dstH < monH);

    VkImageMemoryBarrier2 toDst{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
    toDst.srcStageMask = VK_PIPELINE_STAGE_2_NONE;
    toDst.dstStageMask = needsBlackClear ? VK_PIPELINE_STAGE_2_CLEAR_BIT : VK_PIPELINE_STAGE_2_BLIT_BIT;
    toDst.dstAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
    toDst.oldLayout = firstUse ? VK_IMAGE_LAYOUT_UNDEFINED : VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
    toDst.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    toDst.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    toDst.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    toDst.image = dstImage;
    toDst.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    VkDependencyInfo dep1{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    dep1.imageMemoryBarrierCount = 1;
    dep1.pImageMemoryBarriers = &toDst;
    vkCmdPipelineBarrier2(slot.cmd, &dep1);

    if (needsBlackClear) {
        VkClearColorValue blackClear{};
        blackClear.float32[3] = 1.0f;
        VkImageSubresourceRange clearRange{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        vkCmdClearColorImage(slot.cmd, dstImage, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &blackClear, 1, &clearRange);

        VkImageMemoryBarrier2 afterClear{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
        afterClear.srcStageMask = VK_PIPELINE_STAGE_2_CLEAR_BIT;
        afterClear.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
        afterClear.dstStageMask = VK_PIPELINE_STAGE_2_BLIT_BIT;
        afterClear.dstAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
        afterClear.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        afterClear.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        afterClear.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        afterClear.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        afterClear.image = dstImage;
        afterClear.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        VkDependencyInfo depClear{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
        depClear.imageMemoryBarrierCount = 1;
        depClear.pImageMemoryBarriers = &afterClear;
        vkCmdPipelineBarrier2(slot.cmd, &depClear);
    }

    VkImageBlit blit{};
    blit.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    blit.srcOffsets[0] = {0, 0, 0};
    blit.srcOffsets[1] = {static_cast<int32_t>(width), static_cast<int32_t>(height), 1};
    blit.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    blit.dstOffsets[0] = {dstX0, dstY0, 0};
    blit.dstOffsets[1] = {dstX1, dstY1, 1};

    VkFilter filter = (dstW == static_cast<int32_t>(width) && dstH == static_cast<int32_t>(height))
                          ? VK_FILTER_NEAREST
                          : VK_FILTER_LINEAR;
    vkCmdBlitImage(slot.cmd, blitSrcImage, blitSrcLayout, dstImage, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                   1, &blit, filter);

    if (showFps_ && !slot.hudCopies.empty() && slot.hudBuffer != VK_NULL_HANDLE &&
        swapchainExtent_.width >= kHudWidth + 24 && swapchainExtent_.height >= kHudHeight + 24) {
        VkImageMemoryBarrier2 hudBarrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
        hudBarrier.srcStageMask = VK_PIPELINE_STAGE_2_BLIT_BIT;
        hudBarrier.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
        hudBarrier.dstStageMask = VK_PIPELINE_STAGE_2_COPY_BIT;
        hudBarrier.dstAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
        hudBarrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        hudBarrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        hudBarrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        hudBarrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        hudBarrier.image = dstImage;
        hudBarrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        VkDependencyInfo depHud{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
        depHud.imageMemoryBarrierCount = 1;
        depHud.pImageMemoryBarriers = &hudBarrier;
        vkCmdPipelineBarrier2(slot.cmd, &depHud);

        vkCmdCopyBufferToImage(slot.cmd, slot.hudBuffer, dstImage, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                               static_cast<uint32_t>(slot.hudCopies.size()), slot.hudCopies.data());
    }

    VkImageMemoryBarrier2 toPresent{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
    toPresent.srcStageMask = VK_PIPELINE_STAGE_2_BLIT_BIT | VK_PIPELINE_STAGE_2_COPY_BIT;
    toPresent.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
    toPresent.dstStageMask = VK_PIPELINE_STAGE_2_NONE;
    toPresent.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    toPresent.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
    toPresent.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    toPresent.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    toPresent.image = dstImage;
    toPresent.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    VkDependencyInfo dep2{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    dep2.imageMemoryBarrierCount = 1;
    dep2.pImageMemoryBarriers = &toPresent;
    vkCmdPipelineBarrier2(slot.cmd, &dep2);

    VK_CHECK(vkEndCommandBuffer(slot.cmd));
    VK_CHECK(vkResetFences(vk_.device(), 1, &slot.fence));

    VkSemaphore signalSem = renderFinished_[imageIndex];
    VkSemaphore waitSems[2] = {acquireSem, waitTimelineSem};
    VkPipelineStageFlags waitStages[2] = {
        VK_PIPELINE_STAGE_TRANSFER_BIT,
        VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT};
    uint64_t waitValues[2] = {0ULL, waitTimelineVal};
    uint64_t signalValues[1] = {0ULL};

    VkTimelineSemaphoreSubmitInfo timelineInfo{VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO};
    timelineInfo.waitSemaphoreValueCount = 2;
    timelineInfo.pWaitSemaphoreValues = waitValues;
    timelineInfo.signalSemaphoreValueCount = 1;
    timelineInfo.pSignalSemaphoreValues = signalValues;

    VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &slot.cmd;
    submit.signalSemaphoreCount = 1;
    submit.pSignalSemaphores = &signalSem;
    if (waitTimelineSem != VK_NULL_HANDLE && waitTimelineVal > 0) {
        submit.pNext = &timelineInfo;
        submit.waitSemaphoreCount = 2;
        submit.pWaitSemaphores = waitSems;
        submit.pWaitDstStageMask = waitStages;
    } else {
        submit.waitSemaphoreCount = 1;
        submit.pWaitSemaphores = &acquireSem;
        submit.pWaitDstStageMask = &waitStages[0];
    }

    VK_CHECK(vkQueueSubmit(vk_.graphicsPresentQueue(), 1, &submit, slot.fence));
    if (imageIndex < imageInitialized_.size()) {
        imageInitialized_[imageIndex] = 1;
    }

    VkPresentInfoKHR presentInfo{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
    presentInfo.waitSemaphoreCount = 1;
    presentInfo.pWaitSemaphores = &signalSem;
    presentInfo.swapchainCount = 1;
    presentInfo.pSwapchains = &swapchain_;
    presentInfo.pImageIndices = &imageIndex;
    VkResult presentResult = vkQueuePresentKHR(vk_.graphicsPresentQueue(), &presentInfo);
    if (useWayland_) {
        if (wlDisplay_) wl_display_flush(wlDisplay_);
    } else if (connection_) {
        xcb_flush(connection_);
    }

    if (presentResult == VK_ERROR_OUT_OF_DATE_KHR) {
        recreateSwapchain();
        return false;
    }
    if (presentResult != VK_SUCCESS && presentResult != VK_SUBOPTIMAL_KHR) {
        VK_CHECK(presentResult);
    }
    mapped_ = true;
    return true;
}

void OverlayWindow::waitNextSlotIdle() {
    PresentSlot& next = presentSlots_[presentSlotIdx_];
    if (next.fence != VK_NULL_HANDLE) {
        VK_CHECK(vkWaitForFences(vk_.device(), 1, &next.fence, VK_TRUE, UINT64_MAX));
    }
}

void OverlayWindow::waitForIdle() {
    VkFence fences[2]{};
    uint32_t count = 0;
    for (const auto& slot : presentSlots_) {
        if (slot.fence != VK_NULL_HANDLE) fences[count++] = slot.fence;
    }
    if (count > 0) {
        VK_CHECK(vkWaitForFences(vk_.device(), count, fences, VK_TRUE, UINT64_MAX));
    }
}

void onWlOutputName(void*, wl_output*, const char*) {}
void onWlOutputDescription(void*, wl_output*, const char*) {}
void onXdgOutputName(void*, zxdg_output_v1*, const char*) {}
void onXdgOutputDescription(void*, zxdg_output_v1*, const char*) {}

}  // namespace lfg::present
