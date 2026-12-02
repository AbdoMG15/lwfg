#pragma once

#include "lfg/vulkan_context.hpp"

#include <xcb/xcb.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <vector>

struct wl_display;
struct wl_registry;
struct wl_compositor;
struct wl_surface;
struct wl_output;
struct zwlr_layer_shell_v1;
struct zwlr_layer_surface_v1;
struct wp_viewporter;
struct wp_viewport;
struct zxdg_output_manager_v1;
struct zxdg_output_v1;

namespace lfg::present {

struct TargetRect {
    int32_t x = 0, y = 0;
    uint32_t width = 0, height = 0;
};

class OverlayWindow {
public:
    OverlayWindow(VulkanContext& vk, const TargetRect& rect, int preferredDisplay = -1,
                  bool showFps = true, bool vsync = false);
    ~OverlayWindow();

    OverlayWindow(const OverlayWindow&) = delete;
    OverlayWindow& operator=(const OverlayWindow&) = delete;

    static std::vector<const char*> requiredInstanceExtensions();

    void show();
    void hide();
    bool isVisible() const { return mapped_; }
    bool isWayland() const { return useWayland_; }

    void setShowFps(bool show) { showFps_ = show; }
    bool showFps() const { return showFps_; }

    void setVsync(bool enabled);
    bool vsync() const { return vsync_; }

    void setPreferredDisplay(int displayIndex, const TargetRect& fallbackRect);
    int preferredDisplay() const { return preferredDisplay_; }
    size_t monitorCount() const { return monitors_.size(); }

    // Centers the target windowed application on the active monitor so its real input region
    // aligns with the 1:1 unstretched window image surrounded by black bars.
    void alignWindowedTarget(uint32_t capWidth, uint32_t capHeight);
    void pollWindowPosition(uint32_t capWidth, uint32_t capHeight);

    void updateTargetRect(const TargetRect& rect);
    void setFps(float captureFps, float outputFps);
    // Returns true only if the image was actually queued for presentation.
    bool presentImage(VkImage image, VkImageLayout srcLayout, uint32_t width, uint32_t height,
                      VkSemaphore waitTimelineSem = VK_NULL_HANDLE,
                      uint64_t waitTimelineVal = 0);
    void waitNextSlotIdle();
    void waitForIdle();

    VkExtent2D extent() const { return swapchainExtent_; }

    double refreshRateHz() const { return refreshHz_; }
    double refreshPeriodMs() const { return refreshHz_ > 1.0 ? 1000.0 / refreshHz_ : 0.0; }

private:
    struct WaylandOutput {
        uint32_t globalName = 0;
        wl_output* wlOutput = nullptr;
        zxdg_output_v1* xdgOutput = nullptr;
        int32_t wlX = 0;
        int32_t wlY = 0;
        int32_t modeWidth = 0;
        int32_t modeHeight = 0;
        int32_t refreshMhz = 0;
        int32_t scale = 1;
        int32_t xdgX = 0;
        int32_t xdgY = 0;
        int32_t xdgWidth = 0;
        int32_t xdgHeight = 0;
        bool hasXdgPos = false;
        bool hasXdgSize = false;
    };

    struct PresentSlot {
        VkCommandBuffer cmd = VK_NULL_HANDLE;
        VkFence fence = VK_NULL_HANDLE;
        VkBuffer hudBuffer = VK_NULL_HANDLE;
        VkDeviceMemory hudMemory = VK_NULL_HANDLE;
        void* hudMapped = nullptr;
        VkFormat hudFormat = VK_FORMAT_UNDEFINED;
        int renderedCapFps = -1;
        int renderedOutFps = -1;
        std::vector<VkBufferImageCopy> hudCopies;
    };

    static void onWlRegistryGlobal(void* data, wl_registry* reg, uint32_t name,
                                   const char* interface, uint32_t version);
    static void onWlRegistryRemove(void* data, wl_registry* reg, uint32_t name);
    static void onWlOutputGeometry(void* data, wl_output* out, int32_t x, int32_t y,
                                   int32_t physW, int32_t physH, int32_t subpixel,
                                   const char* make, const char* model, int32_t transform);
    static void onWlOutputMode(void* data, wl_output* out, uint32_t flags,
                               int32_t width, int32_t height, int32_t refresh);
    static void onWlOutputDone(void* data, wl_output* out);
    static void onWlOutputScale(void* data, wl_output* out, int32_t factor);
    static void onXdgOutputPos(void* data, zxdg_output_v1* xdgOut, int32_t x, int32_t y);
    static void onXdgOutputSize(void* data, zxdg_output_v1* xdgOut, int32_t width, int32_t height);
    static void onXdgOutputDone(void* data, zxdg_output_v1* xdgOut);
    static void onLayerConfigure(void* data, zwlr_layer_surface_v1* surface,
                                 uint32_t serial, uint32_t width, uint32_t height);
    static void onLayerClosed(void* data, zwlr_layer_surface_v1* surface);

    bool initWayland(const TargetRect& requested, int preferredDisplay);
    void cleanupWayland();
    void createWaylandSurface();
    void destroyWaylandSurface();
    void setupWaylandXdgOutputs();
    TargetRect selectWaylandMonitor(const TargetRect& requested, int preferredDisplay);

    TargetRect resolveTargetMonitor(const TargetRect& requested, int preferredDisplay);
    void syncTargetPosition(uint32_t capWidth, uint32_t capHeight, bool centerIfFloating);
    void createXcbWindow(const TargetRect& rect, int preferredDisplay);
    void makeClickThroughAndBorderless();
    void createSurfaceAndSwapchain();
    void recreateSwapchain();
    void destroySwapchain();

    void createPresentResources();
    void destroyPresentResources();
    void renderHudBitmap(PresentSlot& slot, int capFps, int outFps);

    VulkanContext& vk_;

    bool useWayland_ = false;
    wl_display* wlDisplay_ = nullptr;
    wl_registry* wlRegistry_ = nullptr;
    wl_compositor* wlCompositor_ = nullptr;
    zwlr_layer_shell_v1* wlLayerShell_ = nullptr;
    wp_viewporter* wlViewporter_ = nullptr;
    zxdg_output_manager_v1* wlXdgOutMgr_ = nullptr;
    std::vector<WaylandOutput*> wlOutputs_;
    size_t selectedMonitorIdx_ = 0;
    wl_surface* wlSurface_ = nullptr;
    zwlr_layer_surface_v1* wlLayerSurface_ = nullptr;
    wp_viewport* wlViewport_ = nullptr;
    bool wlConfigured_ = false;
    bool wlClosed_ = false;

    xcb_connection_t* connection_ = nullptr;
    xcb_window_t window_ = 0;
    int screenNumber_ = 0;
    bool mapped_ = false;
    int preferredDisplay_ = -1;
    TargetRect monitorRect_{};
    std::vector<TargetRect> monitors_;
    std::vector<VkExtent2D> monitorPhysExtents_;
    std::vector<double> monitorHz_;
    double refreshHz_ = 0.0;
    bool vsync_ = false;
    VkPresentModeKHR presentMode_ = VK_PRESENT_MODE_FIFO_KHR;

    VkSurfaceKHR surface_ = VK_NULL_HANDLE;
    VkSwapchainKHR swapchain_ = VK_NULL_HANDLE;
    VkExtent2D swapchainExtent_{};
    VkFormat swapchainFormat_ = VK_FORMAT_B8G8R8A8_UNORM;
    std::vector<VkImage> swapchainImages_;
    std::vector<uint8_t> imageInitialized_;

    std::vector<VkSemaphore> imageAvailable_;
    std::vector<VkSemaphore> renderFinished_;
    uint32_t syncIndex_ = 0;
    std::vector<TargetRect> imageBlitRect_;
    int32_t targetDstX_ = 0;
    int32_t targetDstY_ = 0;
    bool hasTargetPos_ = false;

    std::array<PresentSlot, 2> presentSlots_{};
    uint32_t presentSlotIdx_ = 0;

    bool showFps_ = true;
    static constexpr uint32_t kHudWidth = 168;
    static constexpr uint32_t kHudHeight = 22;
    std::atomic<int> atomicCapFps_{0};
    std::atomic<int> atomicOutFps_{0};
};

}  // namespace lfg::present
