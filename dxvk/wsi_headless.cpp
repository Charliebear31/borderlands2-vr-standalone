// Headless WSI for the Quest build of DXVK (dxvk-native 1.9.2).
// The game shows its picture through OpenVR eye textures (-> OpenXR on the Quest), so DXVK needs
// no window: one fake monitor with one mode (the eye buffer size), windows are opaque handles
// whose size the host reports, and the swapchain surface is the app's ANativeWindow (below).
// Copied into the DXVK tree as src/wsi/headless/wsi_headless.cpp by bl2vr/tools/build-dxvk.ps1.
#include "../wsi_window.h"
#include "../wsi_monitor.h"
#include "../wsi_mode.h"
#include "../wsi_presenter.h"

#include "../../util/log/log.h"

#include <cstring>
#include <cstdlib>
#include <cwchar>
#include <dlfcn.h>

struct ANativeWindow;
// the DXVK tree's Vulkan headers are built without VK_USE_PLATFORM_ANDROID_KHR
#ifndef VK_KHR_android_surface
typedef VkFlags VkAndroidSurfaceCreateFlagsKHR;
typedef struct VkAndroidSurfaceCreateInfoKHR {
  VkStructureType sType; const void *pNext; VkAndroidSurfaceCreateFlagsKHR flags; struct ANativeWindow *window;
} VkAndroidSurfaceCreateInfoKHR;
typedef VkResult (VKAPI_PTR *PFN_vkCreateAndroidSurfaceKHR)(VkInstance, const VkAndroidSurfaceCreateInfoKHR *,
                                                           const VkAllocationCallbacks *, VkSurfaceKHR *);
#define VK_STRUCTURE_TYPE_ANDROID_SURFACE_CREATE_INFO_KHR VkStructureType(1000008000)
#endif

namespace dxvk::wsi {

  static const uint32_t g_w = 1832, g_h = 1920;   // Quest 2 eye buffer (recommended)

  // ---- monitor ----
  HMONITOR getDefaultMonitor() { return reinterpret_cast<HMONITOR>(intptr_t(1)); }
  HMONITOR enumMonitors(uint32_t index) { return index == 0 ? getDefaultMonitor() : nullptr; }
  bool getDisplayName(HMONITOR hMonitor, WCHAR (&Name)[32]) {
    if (hMonitor != getDefaultMonitor()) return false;
    const char *n = "\\\\.\\DISPLAY1";
    size_t i = 0;
    for (; n[i] && i < 31; i++) Name[i] = WCHAR(n[i]);
    Name[i] = 0;
    return true;
  }
  bool getDesktopCoordinates(HMONITOR hMonitor, RECT *pRect) {
    if (hMonitor != getDefaultMonitor()) return false;
    pRect->left = 0; pRect->top = 0; pRect->right = LONG(g_w); pRect->bottom = LONG(g_h);
    return true;
  }

  // ---- modes ----
  static void fill(WsiMode *m) {
    m->width = g_w; m->height = g_h; m->refreshRate = { 72, 1 };
    m->bitsPerPixel = 32; m->interlaced = false;
  }
  bool getDisplayMode(HMONITOR hMonitor, uint32_t ModeNumber, WsiMode *pMode) {
    if (hMonitor != getDefaultMonitor() || ModeNumber != 0) return false;
    fill(pMode); return true;
  }
  bool getCurrentDisplayMode(HMONITOR hMonitor, WsiMode *pMode) {
    if (hMonitor != getDefaultMonitor()) return false;
    fill(pMode); return true;
  }
  bool getDesktopDisplayMode(HMONITOR hMonitor, WsiMode *pMode) { return getCurrentDisplayMode(hMonitor, pMode); }

  // ---- windows (the game's HWNDs are the host's fake handles: any non-null one counts) ----
  void getWindowSize(HWND hWindow, uint32_t *pWidth, uint32_t *pHeight) {
    (void)hWindow;
    if (pWidth) *pWidth = g_w;
    if (pHeight) *pHeight = g_h;
  }
  void resizeWindow(HWND, DxvkWindowState *, uint32_t, uint32_t) { }
  bool setWindowMode(HMONITOR, HWND, const WsiMode *, bool) { return true; }
  bool enterFullscreenMode(HMONITOR, HWND, DxvkWindowState *, bool) { return true; }
  bool leaveFullscreenMode(HWND, DxvkWindowState *) { return true; }
  bool restoreDisplayMode(HMONITOR) { return true; }
  HMONITOR getWindowMonitor(HWND) { return getDefaultMonitor(); }
  bool isWindow(HWND hWindow) { return hWindow != nullptr; }

  // ---- presenter: the NativeActivity's window. DXVK throws when a swapchain has no surface,
  // so the game's swapchain presents to the app's own window (hidden behind the VR view once
  // OpenXR runs). The host puts the ANativeWindow pointer in the environment as BL2VR_ANW (hex):
  // the d3d11 and dxgi libraries each carry their own copy of this file, so no shared variable.
  VkResult createSurface(HWND, const Rc<vk::InstanceFn> &vki, VkSurfaceKHR *pSurface) {
    *pSurface = VK_NULL_HANDLE;
    const char *s = getenv("BL2VR_ANW");
    void *win = s ? reinterpret_cast<void *>(uintptr_t(strtoull(s, nullptr, 16))) : nullptr;
    if (!win) { Logger::err("headless wsi: no BL2VR_ANW window yet"); return VK_ERROR_INITIALIZATION_FAILED; }
    static PFN_vkGetInstanceProcAddr gipa;
    if (!gipa) {
      void *lib = dlopen("libvulkan.so", RTLD_NOW);
      if (lib) gipa = reinterpret_cast<PFN_vkGetInstanceProcAddr>(dlsym(lib, "vkGetInstanceProcAddr"));
    }
    auto create = gipa ? reinterpret_cast<PFN_vkCreateAndroidSurfaceKHR>(gipa(vki->instance(), "vkCreateAndroidSurfaceKHR")) : nullptr;
    if (!create) { Logger::err("headless wsi: no vkCreateAndroidSurfaceKHR"); return VK_ERROR_INITIALIZATION_FAILED; }
    VkAndroidSurfaceCreateInfoKHR info = { VK_STRUCTURE_TYPE_ANDROID_SURFACE_CREATE_INFO_KHR, nullptr, 0,
                                           reinterpret_cast<ANativeWindow *>(win) };
    return create(vki->instance(), &info, nullptr, pSurface);
  }

}
