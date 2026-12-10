// Vulkan extensions for the headless WSI (bl2vr Quest build). Copied to src/dxvk/platform/.
//  - instance: the surface pair DXVK requires, with the Android one (the swapchain presents to
//    the NativeActivity window, wsi_headless.cpp);
//  - plus whatever the OpenXR runtime needs on DXVK's instance and device so the game's Vulkan
//    device can run the XR session (host/xr_quest.c): space-separated lists in the environment,
//    BL2VR_VK_INSTANCE_EXTS and BL2VR_VK_DEVICE_EXTS (xrGetVulkan{Instance,Device}ExtensionsKHR).
#include "../dxvk_platform_exts.h"

#include <cstdlib>
#include <cstring>
#include <string>

namespace dxvk {

  DxvkPlatformExts DxvkPlatformExts::s_instance;

  static void addList(DxvkNameSet &names, const char *env) {
    const char *s = getenv(env);
    if (!s) return;
    std::string all(s);
    size_t i = 0;
    while (i < all.size()) {
      size_t j = all.find(' ', i);
      if (j == std::string::npos) j = all.size();
      if (j > i) names.add(all.substr(i, j - i).c_str());
      i = j + 1;
    }
  }

  std::string_view DxvkPlatformExts::getName() { return "headless WSI (bl2vr)"; }

  DxvkNameSet DxvkPlatformExts::getInstanceExtensions() {
    DxvkNameSet names;
    names.add(VK_KHR_SURFACE_EXTENSION_NAME);
    names.add("VK_KHR_android_surface");
    addList(names, "BL2VR_VK_INSTANCE_EXTS");
    return names;
  }

  DxvkNameSet DxvkPlatformExts::getDeviceExtensions(uint32_t adapterId) {
    (void)adapterId;
    DxvkNameSet names;
    addList(names, "BL2VR_VK_DEVICE_EXTS");
    return names;
  }
  void DxvkPlatformExts::initInstanceExtensions() { }
  void DxvkPlatformExts::initDeviceExtensions(const DxvkInstance *instance) { (void)instance; }

}
