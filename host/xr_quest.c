/* Quest: the headset through OpenXR (Vulkan). The game is an OpenVR game: it asks the
 * compositor for poses (WaitGetPoses) and hands it one D3D11 texture per eye (Submit). Here
 * those become an OpenXR frame on DXVK's own Vulkan device:
 *  - xr_quest_instance (android_main, before the game starts): XR instance with
 *    XR_KHR_vulkan_enable; the Vulkan instance/device extensions the runtime wants go to DXVK
 *    through BL2VR_VK_INSTANCE_EXTS / BL2VR_VK_DEVICE_EXTS (dxvk/dxvk_headless_exts.cpp); the
 *    recommended eye size and FOV go into g_vr before the game asks.
 *  - first Submit: the texture's D3D11 device -> IDXGIVkInteropDevice -> VkInstance, VkDevice,
 *    queue -> XR session. Swapchains sized like the submitted eye region, in the texture's own
 *    format made sRGB (fgm: the game's bytes are display values; an sRGB swapchain shows them
 *    as a PC monitor would). The copy is a raw vkCmdCopyImage (no conversion).
 *  - WaitGetPoses -> xr_frame_begin: events, xrWaitFrame, xrBeginFrame, xrLocateViews; head pose,
 *    eye distance and one symmetric FOV (both eyes, what the game renders with) into g_vr.
 *  - Submit eye 1 -> copy both eyes on DXVK's queue (locked), xrEndFrame with a projection layer
 *    carrying the same poses and FOV the game rendered with.
 * Not here yet: controllers (g_vr hands stay fixed), haptics, refresh rate choice. */
#include "shim.h"

#if defined(__ANDROID__)
#include <android_native_app_glue.h>
#include <dlfcn.h>
#include <math.h>
#include <pthread.h>
#include <string.h>
#include <unistd.h>
#include <vulkan/vulkan.h>
#define XR_NO_PROTOTYPES
#define XR_USE_PLATFORM_ANDROID
#define XR_USE_GRAPHICS_API_VULKAN
#include <jni.h>
#include <openxr/openxr.h>
#include <openxr/openxr_platform.h>

static XrInstance xi = XR_NULL_HANDLE; static XrSystemId xsys; static XrSession xs = XR_NULL_HANDLE;
static XrSpace xspace = XR_NULL_HANDLE; static XrSessionState xstate = XR_SESSION_STATE_UNKNOWN;
static XrSpace xview = XR_NULL_HANDLE;                 /* VIEW space: head-locked quad layers */
static int xrunning, xfailed;
#define XRF(n) static PFN_##n p##n
XRF(xrGetInstanceProcAddr); XRF(xrCreateInstance); XRF(xrGetSystem); XRF(xrCreateSession); XRF(xrCreateReferenceSpace);
XRF(xrCreateSwapchain); XRF(xrEnumerateSwapchainImages); XRF(xrEnumerateSwapchainFormats); XRF(xrPollEvent);
XRF(xrBeginSession); XRF(xrEndSession); XRF(xrWaitFrame); XRF(xrBeginFrame); XRF(xrEndFrame);
XRF(xrAcquireSwapchainImage); XRF(xrWaitSwapchainImage); XRF(xrReleaseSwapchainImage); XRF(xrLocateViews);
XRF(xrEnumerateViewConfigurationViews); XRF(xrGetVulkanInstanceExtensionsKHR); XRF(xrGetVulkanDeviceExtensionsKHR);
XRF(xrGetVulkanGraphicsDeviceKHR); XRF(xrGetVulkanGraphicsRequirementsKHR); XRF(xrEnumerateReferenceSpaces);
XRF(xrStringToPath); XRF(xrCreateActionSet); XRF(xrCreateAction); XRF(xrSuggestInteractionProfileBindings);
XRF(xrAttachSessionActionSets); XRF(xrSyncActions); XRF(xrGetActionStateBoolean); XRF(xrGetActionStateFloat);
XRF(xrGetActionStateVector2f); XRF(xrCreateActionSpace); XRF(xrLocateSpace); XRF(xrApplyHapticFeedback); XRF(xrStopHapticFeedback);
static int xr_ok(XrResult r, const char *what) { if (XR_FAILED(r)) { host_log("xr: %s failed (%d)", what, (int)r); return 0; } return 1; }
#define XRL(n) xr_ok(pxrGetInstanceProcAddr(xi, #n, (PFN_xrVoidFunction *)&p##n), #n)
static int g_xr_no_refresh;
/* BL2VR_REFRESH=72|80|90|120 (launcher): the headset's display refresh rate, when it offers it */
static void xr_refresh_rate(void) {
    const char *e = getenv("BL2VR_REFRESH");
    if (!e || g_xr_no_refresh) return;
    PFN_xrRequestDisplayRefreshRateFB req = 0;
    pxrGetInstanceProcAddr(xi, "xrRequestDisplayRefreshRateFB", (PFN_xrVoidFunction *)&req);
    if (req) host_log("xr: refresh rate %s Hz: %s", e, XR_SUCCEEDED(req(xs, (float)atof(e))) ? "set" : "not offered");
}
/* Extensions the headset has (xrEnumerateInstanceExtensionProperties) */
static int g_has_perf, g_has_layer_settings;
static int xr_has_ext(const char *name) {
    static XrExtensionProperties props[128]; static uint32_t np = 0; static int read;
    if (!read) {
        read = 1;
        PFN_xrEnumerateInstanceExtensionProperties en = 0;
        pxrGetInstanceProcAddr(XR_NULL_HANDLE, "xrEnumerateInstanceExtensionProperties", (PFN_xrVoidFunction *)&en);
        for (int i = 0; i < 128; i++) props[i].type = XR_TYPE_EXTENSION_PROPERTIES;
        if (!en || XR_FAILED(en(0, 128, &np, props))) np = 0;
    }
    for (uint32_t i = 0; i < np; i++) if (!strcmp(props[i].extensionName, name)) return 1;
    return 0;
}
/* BL2VR_PERF=0|1|2|3 (launcher, default 3): CPU and GPU clock levels (power saving, sustained
 * low, sustained high, boost). The Quest 2 runs apps at low clocks unless they ask; the game is
 * CPU-bound (recompiled code + the D3D11 -> Vulkan layer), so boost helps most. */
static void xr_perf_levels(void) {
    if (!g_has_perf) return;
    const char *e = getenv("BL2VR_PERF");
    int lv = e ? atoi(e) : 3;
    static const XrPerfSettingsLevelEXT lvl[4] = { XR_PERF_SETTINGS_LEVEL_POWER_SAVINGS_EXT, XR_PERF_SETTINGS_LEVEL_SUSTAINED_LOW_EXT,
                                                   XR_PERF_SETTINGS_LEVEL_SUSTAINED_HIGH_EXT, XR_PERF_SETTINGS_LEVEL_BOOST_EXT };
    if (lv < 0 || lv > 3) lv = 3;
    PFN_xrPerfSettingsSetPerformanceLevelEXT set = 0;
    pxrGetInstanceProcAddr(xi, "xrPerfSettingsSetPerformanceLevelEXT", (PFN_xrVoidFunction *)&set);
    if (!set) return;
    XrResult a = set(xs, XR_PERF_SETTINGS_DOMAIN_CPU_EXT, lvl[lv]), b = set(xs, XR_PERF_SETTINGS_DOMAIN_GPU_EXT, lvl[lv]);
    host_log("xr: CPU/GPU level %d: %d %d", lv, (int)a, (int)b);
}

void xr_quest_instance(struct android_app *app) {
    if (getenv("BL2VR_NO_XR")) { host_log("xr: off (BL2VR_NO_XR)"); return; }
    void *lib = dlopen("libopenxr_loader.so", RTLD_NOW);
    if (!lib) { host_log("xr: no OpenXR loader (%s)", dlerror()); return; }
    pxrGetInstanceProcAddr = (PFN_xrGetInstanceProcAddr)dlsym(lib, "xrGetInstanceProcAddr");
    PFN_xrInitializeLoaderKHR init = 0;
    pxrGetInstanceProcAddr(XR_NULL_HANDLE, "xrInitializeLoaderKHR", (PFN_xrVoidFunction *)&init);
    if (init) {
        XrLoaderInitInfoAndroidKHR li = { XR_TYPE_LOADER_INIT_INFO_ANDROID_KHR };
        li.applicationVM = app->activity->vm; li.applicationContext = app->activity->clazz;
        init((const XrLoaderInitInfoBaseHeaderKHR *)&li);
    }
    pxrGetInstanceProcAddr(XR_NULL_HANDLE, "xrCreateInstance", (PFN_xrVoidFunction *)&pxrCreateInstance);
    /* XR_FB_display_refresh_rate: the launcher's refresh rate (BL2VR_REFRESH); without it, two */
    const char *ext[6] = { XR_KHR_ANDROID_CREATE_INSTANCE_EXTENSION_NAME, XR_KHR_VULKAN_ENABLE_EXTENSION_NAME,
                           XR_FB_DISPLAY_REFRESH_RATE_EXTENSION_NAME };
    uint32_t next = 3;
    if (xr_has_ext(XR_EXT_PERFORMANCE_SETTINGS_EXTENSION_NAME)) { ext[next++] = XR_EXT_PERFORMANCE_SETTINGS_EXTENSION_NAME; g_has_perf = 1; }
    if (xr_has_ext(XR_FB_COMPOSITION_LAYER_SETTINGS_EXTENSION_NAME)) { ext[next++] = XR_FB_COMPOSITION_LAYER_SETTINGS_EXTENSION_NAME; g_has_layer_settings = 1; }
    host_log("xr: performance settings %s, layer sharpening %s", g_has_perf ? "yes" : "no", g_has_layer_settings ? "yes" : "no");
    XrInstanceCreateInfoAndroidKHR ia = { XR_TYPE_INSTANCE_CREATE_INFO_ANDROID_KHR };
    ia.applicationVM = app->activity->vm; ia.applicationActivity = app->activity->clazz;
    XrInstanceCreateInfo ci = { XR_TYPE_INSTANCE_CREATE_INFO };
    ci.next = &ia; ci.enabledExtensionCount = next; ci.enabledExtensionNames = ext;
    strcpy(ci.applicationInfo.applicationName, "Borderlands 2 VR"); ci.applicationInfo.applicationVersion = 1;
    strcpy(ci.applicationInfo.engineName, "bl2vr-port"); ci.applicationInfo.apiVersion = XR_MAKE_VERSION(1, 0, 34);
    if (pxrCreateInstance(&ci, &xi) != XR_SUCCESS) { ci.enabledExtensionCount = 2; g_xr_no_refresh = 1; g_has_perf = g_has_layer_settings = 0; }
    else goto made;
    if (!xr_ok(pxrCreateInstance(&ci, &xi), "xrCreateInstance")) { xi = XR_NULL_HANDLE; return; }
made:
    if (!(XRL(xrGetSystem) && XRL(xrCreateSession) && XRL(xrCreateReferenceSpace) && XRL(xrCreateSwapchain) &&
          XRL(xrEnumerateSwapchainImages) && XRL(xrEnumerateSwapchainFormats) && XRL(xrPollEvent) && XRL(xrBeginSession) &&
          XRL(xrEndSession) && XRL(xrWaitFrame) && XRL(xrBeginFrame) && XRL(xrEndFrame) && XRL(xrAcquireSwapchainImage) &&
          XRL(xrWaitSwapchainImage) && XRL(xrReleaseSwapchainImage) && XRL(xrLocateViews) && XRL(xrEnumerateViewConfigurationViews) &&
          XRL(xrGetVulkanInstanceExtensionsKHR) && XRL(xrGetVulkanDeviceExtensionsKHR) && XRL(xrGetVulkanGraphicsDeviceKHR) &&
          XRL(xrGetVulkanGraphicsRequirementsKHR) && XRL(xrEnumerateReferenceSpaces) && XRL(xrStringToPath) &&
          XRL(xrCreateActionSet) && XRL(xrCreateAction) && XRL(xrSuggestInteractionProfileBindings) &&
          XRL(xrAttachSessionActionSets) && XRL(xrSyncActions) && XRL(xrGetActionStateBoolean) && XRL(xrGetActionStateFloat) &&
          XRL(xrGetActionStateVector2f) && XRL(xrCreateActionSpace) && XRL(xrLocateSpace) &&
          XRL(xrApplyHapticFeedback) && XRL(xrStopHapticFeedback))) { xi = XR_NULL_HANDLE; return; }
    XrSystemGetInfo sg = { XR_TYPE_SYSTEM_GET_INFO }; sg.formFactor = XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY;
    if (!xr_ok(pxrGetSystem(xi, &sg, &xsys), "xrGetSystem")) { xi = XR_NULL_HANDLE; return; }
    /* the Vulkan extensions DXVK must turn on for the runtime */
    char buf[4096]; uint32_t n = 0;
    if (xr_ok(pxrGetVulkanInstanceExtensionsKHR(xi, xsys, sizeof buf, &n, buf), "xrGetVulkanInstanceExtensionsKHR")) {
        setenv("BL2VR_VK_INSTANCE_EXTS", buf, 1); host_log("xr: Vulkan instance extensions: %s", buf); }
    if (xr_ok(pxrGetVulkanDeviceExtensionsKHR(xi, xsys, sizeof buf, &n, buf), "xrGetVulkanDeviceExtensionsKHR")) {
        setenv("BL2VR_VK_DEVICE_EXTS", buf, 1); host_log("xr: Vulkan device extensions: %s", buf); }
    /* recommended eye size: what the game renders at (OpenVR GetRecommendedRenderTargetSize) */
    XrViewConfigurationView vv[2] = { { XR_TYPE_VIEW_CONFIGURATION_VIEW }, { XR_TYPE_VIEW_CONFIGURATION_VIEW } };
    if (xr_ok(pxrEnumerateViewConfigurationViews(xi, xsys, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO, 2, &n, vv), "views")) {
        g_vr.width = vv[0].recommendedImageRectWidth; g_vr.height = vv[0].recommendedImageRectHeight;
        if (getenv("BL2VR_EYE_SCALE")) {
            float s = (float)atof(getenv("BL2VR_EYE_SCALE"));
            g_vr.width = (uint32_t)(g_vr.width * s) & ~1u; g_vr.height = (uint32_t)(g_vr.height * s) & ~1u;
        }
        host_log("xr: eye size %ux%u", g_vr.width, g_vr.height);
    }
    g_vr.hz = 72.0f;
    host_log("xr: instance ready");
}

/* ---- Vulkan (DXVK's device) ---- */
static VkInstance vki; static VkPhysicalDevice vkpd; static VkDevice vkd; static VkQueue vkq; static uint32_t vkqf;
static PFN_vkGetDeviceProcAddr gdpa;
#define VKF(n) static PFN_##n p##n
VKF(vkCreateCommandPool); VKF(vkAllocateCommandBuffers); VKF(vkBeginCommandBuffer); VKF(vkEndCommandBuffer);
VKF(vkCmdPipelineBarrier); VKF(vkCmdCopyImage); VKF(vkCmdBlitImage); VKF(vkQueueSubmit); VKF(vkCreateFence);
VKF(vkWaitForFences); VKF(vkResetFences); VKF(vkResetCommandBuffer);
VKF(vkCreateBuffer); VKF(vkGetBufferMemoryRequirements); VKF(vkBindBufferMemory); VKF(vkMapMemory); VKF(vkCmdCopyImageToBuffer);
VKF(vkCreateImage); VKF(vkGetImageMemoryRequirements); VKF(vkAllocateMemory); VKF(vkBindImageMemory);
VKF(vkCreateImageView); VKF(vkCreateSampler); VKF(vkCreateShaderModule); VKF(vkCreateDescriptorSetLayout);
VKF(vkCreatePipelineLayout); VKF(vkCreateComputePipelines); VKF(vkCreateDescriptorPool); VKF(vkAllocateDescriptorSets);
VKF(vkUpdateDescriptorSets); VKF(vkCmdBindPipeline); VKF(vkCmdBindDescriptorSets); VKF(vkCmdPushConstants); VKF(vkCmdDispatch);
VKF(vkCreateRenderPass); VKF(vkCreateFramebuffer); VKF(vkCreateGraphicsPipelines); VKF(vkCmdBeginRenderPass);
VKF(vkCmdEndRenderPass); VKF(vkCmdDraw); VKF(vkCmdSetViewport); VKF(vkCmdSetScissor);
static PFN_vkGetPhysicalDeviceMemoryProperties pvkGetPhysicalDeviceMemoryProperties;
static VkCommandPool cpool; static VkCommandBuffer cbuf; static VkFence cfence;

/* ---- DXVK COM objects called directly (they are host code; slot numbers from dxgi_interfaces.h) ---- */
typedef int32_t (*QiFn)(void *, const void *, void **);
#define VT(o, i) (((void **)*(void ***)(o))[i])
static const uint8_t IID_InteropSurface[16] = { 0x8c,0xcf,0x46,0x55, 0xe7,0x77, 0x41,0x43, 0xb0,0x5d, 0x8d,0x4d,0x50,0x00,0xe7,0x7d };
static void *idev;                                    /* IDXGIVkInteropDevice */
static void com_release(void *o) { ((uint32_t (*)(void *))VT(o, 2))(o); }
static void *interop_surface(uint64_t tex) {
    void *s = 0;
    if (((QiFn)VT((void *)(uintptr_t)tex, 0))((void *)(uintptr_t)tex, IID_InteropSurface, &s) < 0) return 0;
    return s;
}
static void dev_lock(void) { ((void (*)(void *))VT(idev, 7))(idev); }
static void dev_unlock(void) { ((void (*)(void *))VT(idev, 8))(idev); }
static void dev_flush(void) { ((void (*)(void *))VT(idev, 6))(idev); }
static void image_info(void *surf, VkImage *img, VkImageLayout *lay, VkImageCreateInfo *ci) {
    memset(ci, 0, sizeof *ci); ci->sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    ((int32_t (*)(void *, VkImage *, VkImageLayout *, VkImageCreateInfo *))VT(surf, 4))(surf, img, lay, ci);
}

/* ---- swapchains: one per eye ---- */
typedef struct { XrSwapchain sc; uint32_t w, h, n; XrSwapchainImageVulkanKHR img[8]; } Eye;
static Eye eyes[2]; static int64_t sc_format;
static pthread_mutex_t xmx = PTHREAD_MUTEX_INITIALIZER;
static XrFrameState fstate; static int in_frame;
static XrView views[2]; static int views_ok;
static XrFovf game_fov;                                /* the one FOV both eyes are rendered with */
static int got[2];                                     /* eyes submitted this frame */

/* BGRA eye textures (the Oculus path renders B8G8R8A8): the runtime has no BGRA swapchain, so
 * they go through an RGBA image (a blit swaps the channels, bytes unchanged) and are then
 * copied raw into the RGBA sRGB swapchain like the RGBA textures */
static int is_bgra(VkFormat f) { return f == VK_FORMAT_B8G8R8A8_UNORM || f == VK_FORMAT_B8G8R8A8_SRGB; }
static int64_t srgb_of(VkFormat f) {
    switch (f) {
    case VK_FORMAT_R8G8B8A8_UNORM: case VK_FORMAT_R8G8B8A8_SRGB:
    case VK_FORMAT_B8G8R8A8_UNORM: case VK_FORMAT_B8G8R8A8_SRGB: return VK_FORMAT_R8G8B8A8_SRGB;
    default: return f;
    }
}
typedef struct { VkImage img; uint32_t w, h; } Mid;
static Mid mids[2];
static VkImage mid_image(int e, uint32_t w, uint32_t h, int srgb) {
    Mid *m = &mids[e];
    if (m->img && m->w == w && m->h == h) return m->img;
    if (m->img) return 0;                                 /* size changed: not handled (logged once by eye_swapchain) */
    VkImageCreateInfo ci = { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
    ci.imageType = VK_IMAGE_TYPE_2D; ci.format = srgb ? VK_FORMAT_R8G8B8A8_SRGB : VK_FORMAT_R8G8B8A8_UNORM; ci.extent.width = w; ci.extent.height = h; ci.extent.depth = 1;
    ci.mipLevels = 1; ci.arrayLayers = 1; ci.samples = VK_SAMPLE_COUNT_1_BIT; ci.tiling = VK_IMAGE_TILING_OPTIMAL;
    ci.usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT; ci.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    if (pvkCreateImage(vkd, &ci, 0, &m->img) != VK_SUCCESS) { m->img = 0; return 0; }
    VkMemoryRequirements mr; pvkGetImageMemoryRequirements(vkd, m->img, &mr);
    VkPhysicalDeviceMemoryProperties mp; pvkGetPhysicalDeviceMemoryProperties(vkpd, &mp);
    uint32_t type = 0;
    for (uint32_t i = 0; i < mp.memoryTypeCount; i++)
        if ((mr.memoryTypeBits >> i & 1) && (mp.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)) { type = i; break; }
    VkMemoryAllocateInfo ai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, 0, mr.size, type };
    VkDeviceMemory mem;
    if (pvkAllocateMemory(vkd, &ai, 0, &mem) != VK_SUCCESS) { host_log("xr: no memory for the RGBA eye image"); return 0; }
    pvkBindImageMemory(vkd, m->img, mem, 0);
    m->w = w; m->h = h;
    host_log("xr: eye %d BGRA -> RGBA image %ux%u", e, w, h);
    return m->img;
}

/* ---- Upscaler (BL2VR_UPSCALE, launcher "Upscaler"): the game renders at the render scale and
 * each eye is drawn into a swapchain BL2VR_UPSCALE x the headset's recommended size by a render
 * pass straight into the swapchain image (upscale.vert/.frag: Catmull-Rom from 5 bilinear
 * lookups, halo-free clamp). A render pass, not compute + copy: the compute version cost the
 * Quest 2 7-8 ms of GPU a frame (A/B in the headset 2026-12-09). The compositor's sharpening
 * still applies on top. BL2VR_UPSCALE_SHARP 0..0.5: overshoot past the lookups' range. */
#include "upscale_spv.h"
static float up_scale = -1, up_sharp; static int up_paused;
static int up_ok = -1;                                    /* -1 not tried, 0 failed / off, 1 ready */
static VkPipeline up_pipe; static VkPipelineLayout up_pl; static VkDescriptorSetLayout up_dsl;
static VkDescriptorSet up_set[2]; static VkSampler up_smp; static VkRenderPass up_rp;
typedef struct { VkImage img; VkImageView view; } UpView;
static UpView up_views[16]; static int up_nviews;
typedef struct { VkImage img; VkImageView view; VkFramebuffer fb; } UpFb;
static UpFb up_fbs[16]; static int up_nfbs;
static int up_init(void) {
    if (up_ok >= 0) return up_ok;
    up_ok = 0;
    const char *e = getenv("BL2VR_UPSCALE"); up_scale = e ? (float)atof(e) : 0.f;
    e = getenv("BL2VR_UPSCALE_SHARP"); up_sharp = e ? (float)atof(e) : 0.15f;
    if (up_scale <= 0.f) { host_log("xr: upscaler off"); return 0; }
    VkShaderModuleCreateInfo vmi = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, 0, 0, sizeof upscale_vert_spv, upscale_vert_spv };
    VkShaderModuleCreateInfo fmi = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, 0, 0, sizeof upscale_frag_spv, upscale_frag_spv };
    VkShaderModule vm, fm;
    if (pvkCreateShaderModule(vkd, &vmi, 0, &vm) != VK_SUCCESS || pvkCreateShaderModule(vkd, &fmi, 0, &fm) != VK_SUCCESS) {
        host_log("xr: upscaler: no shader module"); return 0; }
    VkDescriptorSetLayoutBinding bd = { 0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, 0 };
    VkDescriptorSetLayoutCreateInfo dli = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, 0, 0, 1, &bd };
    if (pvkCreateDescriptorSetLayout(vkd, &dli, 0, &up_dsl) != VK_SUCCESS) return 0;
    VkPushConstantRange pr = { VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, 40 };
    VkPipelineLayoutCreateInfo pli = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, 0, 0, 1, &up_dsl, 1, &pr };
    if (pvkCreatePipelineLayout(vkd, &pli, 0, &up_pl) != VK_SUCCESS) return 0;
    /* the whole image is drawn: nothing loaded, the result stored */
    VkAttachmentDescription ad = { 0, (VkFormat)sc_format, VK_SAMPLE_COUNT_1_BIT, VK_ATTACHMENT_LOAD_OP_DONT_CARE, VK_ATTACHMENT_STORE_OP_STORE,
                                   VK_ATTACHMENT_LOAD_OP_DONT_CARE, VK_ATTACHMENT_STORE_OP_DONT_CARE,
                                   VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
    VkAttachmentReference ar = { 0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
    VkSubpassDescription sd = { 0, VK_PIPELINE_BIND_POINT_GRAPHICS, 0, 0, 1, &ar, 0, 0, 0, 0 };
    VkRenderPassCreateInfo rpi = { VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO, 0, 0, 1, &ad, 1, &sd, 0, 0 };
    if (pvkCreateRenderPass(vkd, &rpi, 0, &up_rp) != VK_SUCCESS) { host_log("xr: upscaler: no render pass"); return 0; }
    VkPipelineShaderStageCreateInfo st[2] = {
        { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, 0, 0, VK_SHADER_STAGE_VERTEX_BIT, vm, "main", 0 },
        { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, 0, 0, VK_SHADER_STAGE_FRAGMENT_BIT, fm, "main", 0 } };
    VkPipelineVertexInputStateCreateInfo vi = { VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };
    VkPipelineInputAssemblyStateCreateInfo ia = { VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, 0, 0, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, VK_FALSE };
    VkPipelineViewportStateCreateInfo vp = { VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, 0, 0, 1, 0, 1, 0 };
    VkPipelineRasterizationStateCreateInfo rs = { VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO };
    rs.polygonMode = VK_POLYGON_MODE_FILL; rs.cullMode = VK_CULL_MODE_NONE; rs.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE; rs.lineWidth = 1.f;
    VkPipelineMultisampleStateCreateInfo ms = { VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO }; ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineColorBlendAttachmentState cba = { 0 }; cba.colorWriteMask = 0xf;
    VkPipelineColorBlendStateCreateInfo cb = { VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO }; cb.attachmentCount = 1; cb.pAttachments = &cba;
    VkDynamicState dyn[2] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR };
    VkPipelineDynamicStateCreateInfo ds = { VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, 0, 0, 2, dyn };
    VkGraphicsPipelineCreateInfo gp = { VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO };
    gp.stageCount = 2; gp.pStages = st; gp.pVertexInputState = &vi; gp.pInputAssemblyState = &ia; gp.pViewportState = &vp;
    gp.pRasterizationState = &rs; gp.pMultisampleState = &ms; gp.pColorBlendState = &cb; gp.pDynamicState = &ds;
    gp.layout = up_pl; gp.renderPass = up_rp; gp.subpass = 0;
    if (pvkCreateGraphicsPipelines(vkd, VK_NULL_HANDLE, 1, &gp, 0, &up_pipe) != VK_SUCCESS) { host_log("xr: upscaler: no pipeline"); return 0; }
    VkDescriptorPoolSize ps = { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 2 };
    VkDescriptorPoolCreateInfo dpi = { VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, 0, 0, 2, 1, &ps };
    VkDescriptorPool pool;
    if (pvkCreateDescriptorPool(vkd, &dpi, 0, &pool) != VK_SUCCESS) return 0;
    VkDescriptorSetLayout ls[2] = { up_dsl, up_dsl };
    VkDescriptorSetAllocateInfo dai = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, 0, pool, 2, ls };
    if (pvkAllocateDescriptorSets(vkd, &dai, up_set) != VK_SUCCESS) return 0;
    VkSamplerCreateInfo si = { VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO };
    si.magFilter = si.minFilter = VK_FILTER_LINEAR; si.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE; si.maxLod = 0;
    if (pvkCreateSampler(vkd, &si, 0, &up_smp) != VK_SUCCESS) return 0;
    up_ok = 1;
    host_log("xr: upscaler on: %.2f x the headset's size, overshoot %.2f (render pass)", (double)up_scale, (double)up_sharp);
    return 1;
}
static VkImageView up_src_view(VkImage img, VkFormat f) {
    for (int i = 0; i < up_nviews; i++) if (up_views[i].img == img) return up_views[i].view;
    if (up_nviews == 16) return 0;
    VkImageViewCreateInfo vi = { VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, 0, 0, img, VK_IMAGE_VIEW_TYPE_2D, f,
                                 { 0, 0, 0, 0 }, { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } };
    VkImageView v;
    if (pvkCreateImageView(vkd, &vi, 0, &v) != VK_SUCCESS) return 0;
    up_views[up_nviews].img = img; up_views[up_nviews].view = v; up_nviews++;
    return v;
}
/* a framebuffer for one swapchain image */
static VkFramebuffer up_fb(VkImage img, uint32_t w, uint32_t h) {
    for (int i = 0; i < up_nfbs; i++) if (up_fbs[i].img == img) return up_fbs[i].fb;
    if (up_nfbs == 16) return 0;
    VkImageViewCreateInfo vi = { VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, 0, 0, img, VK_IMAGE_VIEW_TYPE_2D, (VkFormat)sc_format,
                                 { 0, 0, 0, 0 }, { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } };
    UpFb *u = &up_fbs[up_nfbs];
    if (pvkCreateImageView(vkd, &vi, 0, &u->view) != VK_SUCCESS) return 0;
    VkFramebufferCreateInfo fi = { VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO, 0, 0, up_rp, 1, &u->view, w, h, 1 };
    if (pvkCreateFramebuffer(vkd, &fi, 0, &u->fb) != VK_SUCCESS) return 0;
    u->img = img; up_nfbs++;
    return u->fb;
}
/* the upscaled size for an eye region of w x h (0 = not upscaling) */
static void up_size(uint32_t w, uint32_t h, uint32_t *ow, uint32_t *oh) {
    *ow = *oh = 0;
    if (!up_init() || !g_vr.width) return;
    /* <files>/noup.req: plain copy (into the same larger swapchain) while the file is there,
     * for A/B in the headset without a restart */
    { static int cnt; if (++cnt % 72 == 1) {
        int o = !access("/sdcard/Android/data/com.bl2vrport.borderlands2vr/files/noup.req", F_OK);
        if (o != up_paused) host_log("xr: upscaler %s", o ? "paused" : "resumed"); up_paused = o; } }
    uint32_t tw = (uint32_t)(g_vr.width * up_scale + 0.5f) & ~1u;
    if (tw <= w + 8) return;                               /* already about that big */
    *ow = tw; *oh = ((uint32_t)((double)h * tw / w + 0.5)) & ~1u;
}

static void actions_init(void);
static int session_start(uint64_t tex) {
    void *surf = interop_surface(tex);
    if (!surf) { host_log("xr: the eye texture has no Vulkan interop"); return 0; }
    ((int32_t (*)(void *, void **))VT(surf, 3))(surf, &idev);
    VkImage img; VkImageLayout lay; VkImageCreateInfo ici; image_info(surf, &img, &lay, &ici);
    com_release(surf);
    if (!idev) { host_log("xr: no IDXGIVkInteropDevice"); return 0; }
    ((void (*)(void *, VkInstance *, VkPhysicalDevice *, VkDevice *))VT(idev, 3))(idev, &vki, &vkpd, &vkd);
    ((void (*)(void *, VkQueue *, uint32_t *))VT(idev, 4))(idev, &vkq, &vkqf);
    host_log("xr: DXVK Vulkan instance %p device %p queue family %u; eye texture format %d %ux%u samples %d",
             (void *)vki, (void *)vkd, vkqf, (int)ici.format, ici.extent.width, ici.extent.height, (int)ici.samples);
    void *vl = dlopen("libvulkan.so", RTLD_NOW);
    PFN_vkGetInstanceProcAddr gipa = vl ? (PFN_vkGetInstanceProcAddr)dlsym(vl, "vkGetInstanceProcAddr") : 0;
    gdpa = gipa ? (PFN_vkGetDeviceProcAddr)gipa(vki, "vkGetDeviceProcAddr") : 0;
    if (!gdpa) { host_log("xr: no vkGetDeviceProcAddr"); return 0; }
#define VKL(n) p##n = (PFN_##n)gdpa(vkd, #n)
    VKL(vkCreateCommandPool); VKL(vkAllocateCommandBuffers); VKL(vkBeginCommandBuffer); VKL(vkEndCommandBuffer);
    VKL(vkCmdPipelineBarrier); VKL(vkCmdCopyImage); VKL(vkCmdBlitImage); VKL(vkQueueSubmit); VKL(vkCreateFence);
    VKL(vkWaitForFences); VKL(vkResetFences); VKL(vkResetCommandBuffer);
    VKL(vkCreateBuffer); VKL(vkGetBufferMemoryRequirements); VKL(vkBindBufferMemory); VKL(vkMapMemory); VKL(vkCmdCopyImageToBuffer);
    VKL(vkCreateImage); VKL(vkGetImageMemoryRequirements); VKL(vkAllocateMemory); VKL(vkBindImageMemory);
    VKL(vkCreateImageView); VKL(vkCreateSampler); VKL(vkCreateShaderModule); VKL(vkCreateDescriptorSetLayout);
    VKL(vkCreatePipelineLayout); VKL(vkCreateComputePipelines); VKL(vkCreateDescriptorPool); VKL(vkAllocateDescriptorSets);
    VKL(vkUpdateDescriptorSets); VKL(vkCmdBindPipeline); VKL(vkCmdBindDescriptorSets); VKL(vkCmdPushConstants); VKL(vkCmdDispatch);
    VKL(vkCreateRenderPass); VKL(vkCreateFramebuffer); VKL(vkCreateGraphicsPipelines); VKL(vkCmdBeginRenderPass);
    VKL(vkCmdEndRenderPass); VKL(vkCmdDraw); VKL(vkCmdSetViewport); VKL(vkCmdSetScissor);
    pvkGetPhysicalDeviceMemoryProperties = (PFN_vkGetPhysicalDeviceMemoryProperties)gipa(vki, "vkGetPhysicalDeviceMemoryProperties");
    VkCommandPoolCreateInfo pci = { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, 0, VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, vkqf };
    pvkCreateCommandPool(vkd, &pci, 0, &cpool);
    VkCommandBufferAllocateInfo cai = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, 0, cpool, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1 };
    pvkAllocateCommandBuffers(vkd, &cai, &cbuf);
    VkFenceCreateInfo fci = { VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
    pvkCreateFence(vkd, &fci, 0, &cfence);

    XrGraphicsRequirementsVulkanKHR req = { XR_TYPE_GRAPHICS_REQUIREMENTS_VULKAN_KHR };
    xr_ok(pxrGetVulkanGraphicsRequirementsKHR(xi, xsys, &req), "xrGetVulkanGraphicsRequirementsKHR");
    VkPhysicalDevice want = 0; pxrGetVulkanGraphicsDeviceKHR(xi, xsys, vki, &want);
    if (want && want != vkpd) host_log("xr: the runtime wants physical device %p, DXVK uses %p", (void *)want, (void *)vkpd);
    XrGraphicsBindingVulkanKHR gb = { XR_TYPE_GRAPHICS_BINDING_VULKAN_KHR };
    gb.instance = vki; gb.physicalDevice = vkpd; gb.device = vkd; gb.queueFamilyIndex = vkqf; gb.queueIndex = 0;
    XrSessionCreateInfo sci = { XR_TYPE_SESSION_CREATE_INFO }; sci.next = &gb; sci.systemId = xsys;
    if (!xr_ok(pxrCreateSession(xi, &sci, &xs), "xrCreateSession")) { xs = XR_NULL_HANDLE; return 0; }
    /* standing space like OpenVR's: STAGE (floor at 0) if there is one, else LOCAL_FLOOR-ish LOCAL */
    XrReferenceSpaceType spaces[8]; uint32_t ns = 0, stage = 0;
    pxrEnumerateReferenceSpaces(xs, 8, &ns, spaces);
    for (uint32_t i = 0; i < ns; i++) if (spaces[i] == XR_REFERENCE_SPACE_TYPE_STAGE) stage = 1;
    XrReferenceSpaceCreateInfo rs = { XR_TYPE_REFERENCE_SPACE_CREATE_INFO };
    rs.referenceSpaceType = stage ? XR_REFERENCE_SPACE_TYPE_STAGE : XR_REFERENCE_SPACE_TYPE_LOCAL;
    rs.poseInReferenceSpace.orientation.w = 1;
    if (!stage) rs.poseInReferenceSpace.position.y = -1.7f;     /* LOCAL starts at the head: put the floor below it */
    xr_ok(pxrCreateReferenceSpace(xs, &rs, &xspace), "xrCreateReferenceSpace");
    if (stage) {   /* unused LOCAL space: the runtime sends its recenter event (Oculus button held) for it */
        XrReferenceSpaceCreateInfo ls = { XR_TYPE_REFERENCE_SPACE_CREATE_INFO };
        ls.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_LOCAL; ls.poseInReferenceSpace.orientation.w = 1;
        XrSpace lsp; pxrCreateReferenceSpace(xs, &ls, &lsp);
    }
    { XrReferenceSpaceCreateInfo vs = { XR_TYPE_REFERENCE_SPACE_CREATE_INFO };   /* head-locked quad layers */
      vs.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_VIEW; vs.poseInReferenceSpace.orientation.w = 1;
      if (XR_FAILED(pxrCreateReferenceSpace(xs, &vs, &xview))) xview = XR_NULL_HANDLE; }
    host_log("xr: session created (%s space)", stage ? "stage" : "local");
    actions_init();
    /* swapchain format: the eye texture's, made sRGB, if the runtime has it */
    uint32_t nf = 0; pxrEnumerateSwapchainFormats(xs, 0, &nf, 0);
    int64_t *fmts = calloc(nf ? nf : 1, sizeof *fmts);
    xr_ok(pxrEnumerateSwapchainFormats(xs, nf, &nf, fmts), "xrEnumerateSwapchainFormats");
    int64_t want_f = srgb_of(ici.format); sc_format = 0;
    char fl[512] = ""; size_t fo = 0;
    for (uint32_t i = 0; i < nf; i++) {
        if (fmts[i] == want_f) sc_format = want_f;
        if (fo < sizeof fl - 12) fo += (size_t)snprintf(fl + fo, sizeof fl - fo, " %d", (int)fmts[i]);
    }
    free(fmts);
    host_log("xr: swapchain formats:%s", fl);
    if (!sc_format) { host_log("xr: runtime has no swapchain format %d", (int)want_f); return 0; }
    return 1;
}

static int eye_swapchain(int e, uint32_t w, uint32_t h) {
    Eye *E = &eyes[e];
    if (E->sc && E->w == w && E->h == h) return 1;
    if (E->sc) { host_log("xr: eye %d size changed to %ux%u (swapchain kept)", e, w, h); return 0; }
    XrSwapchainCreateInfo sc = { XR_TYPE_SWAPCHAIN_CREATE_INFO };
    sc.usageFlags = XR_SWAPCHAIN_USAGE_TRANSFER_DST_BIT | XR_SWAPCHAIN_USAGE_TRANSFER_SRC_BIT |   /* src: screenshots of upscaled eyes */
                    XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT | XR_SWAPCHAIN_USAGE_SAMPLED_BIT;
    sc.format = sc_format; sc.sampleCount = 1; sc.width = w; sc.height = h; sc.faceCount = 1; sc.arraySize = 1; sc.mipCount = 1;
    if (!xr_ok(pxrCreateSwapchain(xs, &sc, &E->sc), "xrCreateSwapchain")) { E->sc = XR_NULL_HANDLE; return 0; }
    for (int i = 0; i < 8; i++) { E->img[i].type = XR_TYPE_SWAPCHAIN_IMAGE_VULKAN_KHR; E->img[i].next = 0; }
    pxrEnumerateSwapchainImages(E->sc, 8, &E->n, (XrSwapchainImageBaseHeader *)E->img);
    E->w = w; E->h = h;
    host_log("xr: eye %d swapchain %ux%u format %d, %u images", e, w, h, (int)sc_format, E->n);
    return 1;
}

/* ---- LibOVR quad layers (shims_ovr.c ovr_SubmitFrame): the game's loading screen is a quad.
 * Each quad gets its own swapchain (sized like its texture region, kept: there is no
 * xrDestroySwapchain here, a new size makes a new one). The texture goes through an RGBA image
 * (a blit: any size or channel order) and is then copied raw into the sRGB swapchain, like the
 * eyes. Quads are drawn over the eye layer; without an eye layer they are the whole frame. */
#define MAXQ 4
typedef struct { uint64_t tex; float b[4], pose[7], size[2]; int head; } QuadIn;
static QuadIn qin[MAXQ]; static int nqin;
typedef struct { XrSwapchain sc; uint32_t w, h, n, idx; int acquired; XrSwapchainImageVulkanKHR img[8];
                 VkImage mid; uint32_t mw, mh; VkFormat mf; } QSlot;
static QSlot qslot[MAXQ];
static XrCompositionLayerQuad qlay[MAXQ]; static int nqlay;
static int cbuf_busy;                                  /* the last copy's fence not waited for yet (xr_submit) */
static void barrier(VkImage img, VkImageLayout from, VkImageLayout to, VkAccessFlags sa, VkAccessFlags da);
void xr_quad(int i, uint64_t tex, const float bounds[4], const float pose[7], const float size[2], int head_locked) {
    if (i < 0 || i >= MAXQ) return;
    pthread_mutex_lock(&xmx);
    qin[i].tex = tex; memcpy(qin[i].b, bounds, 16); memcpy(qin[i].pose, pose, 28); memcpy(qin[i].size, size, 8);
    qin[i].head = head_locked;
    pthread_mutex_unlock(&xmx);
}
void xr_quad_count(int n) { pthread_mutex_lock(&xmx); nqin = n < 0 ? 0 : n > MAXQ ? MAXQ : n; pthread_mutex_unlock(&xmx); }
static VkImage plain_image(uint32_t w, uint32_t h, VkFormat f) {
    VkImageCreateInfo ci = { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
    ci.imageType = VK_IMAGE_TYPE_2D; ci.format = f; ci.extent.width = w; ci.extent.height = h; ci.extent.depth = 1;
    ci.mipLevels = 1; ci.arrayLayers = 1; ci.samples = VK_SAMPLE_COUNT_1_BIT; ci.tiling = VK_IMAGE_TILING_OPTIMAL;
    ci.usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT; ci.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    VkImage img;
    if (pvkCreateImage(vkd, &ci, 0, &img) != VK_SUCCESS) return 0;
    VkMemoryRequirements mr; pvkGetImageMemoryRequirements(vkd, img, &mr);
    VkPhysicalDeviceMemoryProperties mp; pvkGetPhysicalDeviceMemoryProperties(vkpd, &mp);
    uint32_t type = 0;
    for (uint32_t i = 0; i < mp.memoryTypeCount; i++)
        if ((mr.memoryTypeBits >> i & 1) && (mp.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)) { type = i; break; }
    VkMemoryAllocateInfo ai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, 0, mr.size, type };
    VkDeviceMemory mem;
    if (pvkAllocateMemory(vkd, &ai, 0, &mem) != VK_SUCCESS) return 0;   /* the image leaks: only on out of memory */
    pvkBindImageMemory(vkd, img, mem, 0);
    return img;
}
static int quad_swapchain(QSlot *Q, int i, uint32_t w, uint32_t h) {
    if (Q->sc && Q->w == w && Q->h == h) return 1;
    XrSwapchainCreateInfo sc = { XR_TYPE_SWAPCHAIN_CREATE_INFO };
    sc.usageFlags = XR_SWAPCHAIN_USAGE_TRANSFER_DST_BIT | XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT | XR_SWAPCHAIN_USAGE_SAMPLED_BIT;
    sc.format = sc_format; sc.sampleCount = 1; sc.width = w; sc.height = h; sc.faceCount = 1; sc.arraySize = 1; sc.mipCount = 1;
    XrSwapchain s;
    if (!xr_ok(pxrCreateSwapchain(xs, &sc, &s), "xrCreateSwapchain (quad)")) return 0;
    Q->sc = s; Q->n = 0;
    for (int k = 0; k < 8; k++) { Q->img[k].type = XR_TYPE_SWAPCHAIN_IMAGE_VULKAN_KHR; Q->img[k].next = 0; }
    pxrEnumerateSwapchainImages(Q->sc, 8, &Q->n, (XrSwapchainImageBaseHeader *)Q->img);
    Q->w = w; Q->h = h;
    host_log("xr: quad %d swapchain %ux%u, %u images", i, w, h, Q->n);
    return 1;
}
/* records the quads' copies into cbuf (begun; the device is locked) and fills qlay */
static void quads_record(void) {
    nqlay = 0;
    for (int i = 0; i < nqin; i++) {
        QuadIn *q = &qin[i]; QSlot *Q = &qslot[i];
        Q->acquired = 0;
        if (!q->tex || q->size[0] <= 0 || q->size[1] <= 0) continue;
        void *surf = interop_surface(q->tex);
        if (!surf) continue;
        VkImage src; VkImageLayout slay; VkImageCreateInfo sci; image_info(surf, &src, &slay, &sci); com_release(surf);
        float u0 = fminf(q->b[0], q->b[2]), u1 = fmaxf(q->b[0], q->b[2]), v0 = fminf(q->b[1], q->b[3]), v1 = fmaxf(q->b[1], q->b[3]);
        int32_t x0 = (int32_t)(u0 * sci.extent.width + 0.5f), y0 = (int32_t)(v0 * sci.extent.height + 0.5f);
        uint32_t w = (uint32_t)((u1 - u0) * sci.extent.width + 0.5f), h = (uint32_t)((v1 - v0) * sci.extent.height + 0.5f);
        if (!w || !h || !quad_swapchain(Q, i, w, h)) continue;
        VkFormat mf = (sci.format == VK_FORMAT_B8G8R8A8_SRGB || sci.format == VK_FORMAT_R8G8B8A8_SRGB) ? VK_FORMAT_R8G8B8A8_SRGB : VK_FORMAT_R8G8B8A8_UNORM;
        if (!Q->mid || Q->mw != w || Q->mh != h || Q->mf != mf) {
            Q->mid = plain_image(w, h, mf); Q->mw = w; Q->mh = h; Q->mf = mf;
            host_log("xr: quad %d texture format %d %ux%u", i, (int)sci.format, w, h);
        }
        if (!Q->mid) continue;
        XrSwapchainImageAcquireInfo ai = { XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO };
        if (XR_FAILED(pxrAcquireSwapchainImage(Q->sc, &ai, &Q->idx))) continue;
        XrSwapchainImageWaitInfo wi = { XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO }; wi.timeout = XR_INFINITE_DURATION;
        pxrWaitSwapchainImage(Q->sc, &wi);
        Q->acquired = 1;
        VkImage dst = Q->img[Q->idx].image;
        barrier(src, slay, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_ACCESS_MEMORY_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT);
        barrier(Q->mid, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0, VK_ACCESS_TRANSFER_WRITE_BIT);
        VkImageBlit bl = { { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, { { x0, y0, 0 }, { x0 + (int32_t)w, y0 + (int32_t)h, 1 } },
                           { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, { { 0, 0, 0 }, { (int32_t)w, (int32_t)h, 1 } } };
        pvkCmdBlitImage(cbuf, src, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, Q->mid, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &bl, VK_FILTER_NEAREST);
        barrier(Q->mid, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT);
        barrier(dst, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0, VK_ACCESS_TRANSFER_WRITE_BIT);
        VkImageCopy r = { { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, { 0, 0, 0 }, { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, { 0, 0, 0 }, { w, h, 1 } };
        pvkCmdCopyImage(cbuf, Q->mid, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &r);
        barrier(dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_COLOR_ATTACHMENT_READ_BIT);
        barrier(src, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, slay, VK_ACCESS_TRANSFER_READ_BIT, VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT);
        XrCompositionLayerQuad *L = &qlay[nqlay++];
        memset(L, 0, sizeof *L);
        L->type = XR_TYPE_COMPOSITION_LAYER_QUAD;
        L->space = q->head && xview ? xview : xspace;
        L->eyeVisibility = XR_EYE_VISIBILITY_BOTH;
        L->subImage.swapchain = Q->sc; L->subImage.imageRect.extent.width = (int32_t)w; L->subImage.imageRect.extent.height = (int32_t)h;
        L->pose.orientation.x = q->pose[0]; L->pose.orientation.y = q->pose[1]; L->pose.orientation.z = q->pose[2]; L->pose.orientation.w = q->pose[3];
        L->pose.position.x = q->pose[4]; L->pose.position.y = q->pose[5]; L->pose.position.z = q->pose[6];
        L->size.width = q->size[0]; L->size.height = q->size[1];
        { static int said; if (said++ < 4) host_log("xr: quad layer %d %ux%u, %.2fx%.2f m at %.2f %.2f %.2f%s", i, w, h, (double)q->size[0], (double)q->size[1],
                                                (double)q->pose[4], (double)q->pose[5], (double)q->pose[6], q->head ? " (head-locked)" : ""); }
    }
}
static void quads_release(void) {
    for (int i = 0; i < MAXQ; i++) if (qslot[i].acquired) {
        XrSwapchainImageReleaseInfo ri = { XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO };
        pxrReleaseSwapchainImage(qslot[i].sc, &ri);
        qslot[i].acquired = 0;
    }
}

static void poll_events(void) {
    XrEventDataBuffer ev;
    for (;;) {
        ev.type = XR_TYPE_EVENT_DATA_BUFFER; ev.next = 0;
        if (pxrPollEvent(xi, &ev) != XR_SUCCESS) break;
        if (ev.type == XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED) {
            xstate = ((XrEventDataSessionStateChanged *)&ev)->state;
            host_log("xr: session state %d", (int)xstate);
            /* the game's forward direction is taken when the headset goes onto a head (the first
             * FOCUSED after READY: start, or headset put back on), not at start: started from a PC,
             * the headset may lie on a desk. The system menu (focused -> visible -> focused) keeps it. */
            { static int fresh;
              if (xstate == XR_SESSION_STATE_READY) fresh = 1;
              else if (xstate == XR_SESSION_STATE_FOCUSED && fresh) { fresh = 0; g_vr_recenter = 1; } }
            { extern volatile int g_audio_muted, g_audio_reopen;    /* xaudio2.c */
              if (xstate == XR_SESSION_STATE_STOPPING) g_audio_muted = 1;
              else if (xstate == XR_SESSION_STATE_READY) g_audio_muted = 0;
              if (xstate == XR_SESSION_STATE_FOCUSED) g_audio_reopen = 1; }
            if (xstate == XR_SESSION_STATE_READY) {
                XrSessionBeginInfo bi = { XR_TYPE_SESSION_BEGIN_INFO }; bi.primaryViewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
                if (xr_ok(pxrBeginSession(xs, &bi), "xrBeginSession")) { xrunning = 1; xr_refresh_rate(); xr_perf_levels(); }
            } else if (xstate == XR_SESSION_STATE_STOPPING) {
                pxrEndSession(xs); xrunning = 0;
            } else if (xstate == XR_SESSION_STATE_EXITING || xstate == XR_SESSION_STATE_LOSS_PENDING) {
                host_log("xr: session ends: quitting"); _exit(0);
            }
        } else if (ev.type == XR_TYPE_EVENT_DATA_REFERENCE_SPACE_CHANGE_PENDING) {
            host_log("xr: recenter asked (reference space %d)", (int)((XrEventDataReferenceSpaceChangePending *)&ev)->referenceSpaceType);
            g_vr_recenter = 1;
        }
    }
}

static void quat_to_m34(const XrQuaternionf q, const XrVector3f p, float m[12]) {
    float x = q.x, y = q.y, z = q.z, w = q.w;
    m[0] = 1 - 2 * (y * y + z * z); m[1] = 2 * (x * y - z * w);     m[2] = 2 * (x * z + y * w);     m[3] = p.x;
    m[4] = 2 * (x * y + z * w);     m[5] = 1 - 2 * (x * x + z * z); m[6] = 2 * (y * z - x * w);     m[7] = p.y;
    m[8] = 2 * (x * z - y * w);     m[9] = 2 * (y * z + x * w);     m[10] = 1 - 2 * (x * x + y * y); m[11] = p.z;
}

/* ---- Touch controllers -> OpenVR controllers (SteamVR's legacy Oculus Touch mapping):
 * A/X = k_EButton_A (7), B/Y and the left menu button = ApplicationMenu (1), grip = Grip (2) +
 * Axis2, stick = Touchpad (32) click/touch + Axis0, trigger = Trigger (33) + Axis1.
 * Hand pose = the aim pose (-Z points where the controller points, as the game's laser). */
static XrActionSet xas; static XrPath xp_hand[2]; static XrSpace xaim[2], xgrip[2];
static XrAction xa_a, xa_b, xa_menu, xa_trig, xa_sq, xa_stick, xa_stick_click, xa_trig_touch, xa_stick_touch, xa_a_touch, xa_b_touch, xa_aim;
static XrAction xa_grip_pose, xa_rest_touch, xa_haptic;
static XrPath xr_path(const char *s) { XrPath p = XR_NULL_PATH; pxrStringToPath(xi, s, &p); return p; }
static XrAction xr_action(XrActionType t, const char *name) {
    XrActionCreateInfo ac = { XR_TYPE_ACTION_CREATE_INFO };
    ac.actionType = t; strcpy(ac.actionName, name); strcpy(ac.localizedActionName, name);
    ac.countSubactionPaths = 2; ac.subactionPaths = xp_hand;
    XrAction a = XR_NULL_HANDLE; xr_ok(pxrCreateAction(xas, &ac, &a), name); return a;
}
static void actions_init(void) {
    XrActionSetCreateInfo sc = { XR_TYPE_ACTION_SET_CREATE_INFO };
    strcpy(sc.actionSetName, "game"); strcpy(sc.localizedActionSetName, "game");
    if (!xr_ok(pxrCreateActionSet(xi, &sc, &xas), "xrCreateActionSet")) { xas = XR_NULL_HANDLE; return; }
    xp_hand[0] = xr_path("/user/hand/left"); xp_hand[1] = xr_path("/user/hand/right");
    xa_a = xr_action(XR_ACTION_TYPE_BOOLEAN_INPUT, "face_lower"); xa_b = xr_action(XR_ACTION_TYPE_BOOLEAN_INPUT, "face_upper");
    xa_menu = xr_action(XR_ACTION_TYPE_BOOLEAN_INPUT, "menu");
    xa_trig = xr_action(XR_ACTION_TYPE_FLOAT_INPUT, "trigger"); xa_sq = xr_action(XR_ACTION_TYPE_FLOAT_INPUT, "grip");
    xa_stick = xr_action(XR_ACTION_TYPE_VECTOR2F_INPUT, "stick"); xa_stick_click = xr_action(XR_ACTION_TYPE_BOOLEAN_INPUT, "stick_click");
    xa_trig_touch = xr_action(XR_ACTION_TYPE_BOOLEAN_INPUT, "trigger_touch"); xa_stick_touch = xr_action(XR_ACTION_TYPE_BOOLEAN_INPUT, "stick_touch");
    xa_a_touch = xr_action(XR_ACTION_TYPE_BOOLEAN_INPUT, "face_lower_touch"); xa_b_touch = xr_action(XR_ACTION_TYPE_BOOLEAN_INPUT, "face_upper_touch");
    xa_aim = xr_action(XR_ACTION_TYPE_POSE_INPUT, "aim");
    xa_grip_pose = xr_action(XR_ACTION_TYPE_POSE_INPUT, "grip_pose");
    xa_rest_touch = xr_action(XR_ACTION_TYPE_BOOLEAN_INPUT, "thumbrest_touch");
    xa_haptic = xr_action(XR_ACTION_TYPE_VIBRATION_OUTPUT, "haptic");
    XrActionSuggestedBinding b[] = {
        { xa_grip_pose, xr_path("/user/hand/left/input/grip/pose") }, { xa_grip_pose, xr_path("/user/hand/right/input/grip/pose") },
        { xa_rest_touch, xr_path("/user/hand/left/input/thumbrest/touch") }, { xa_rest_touch, xr_path("/user/hand/right/input/thumbrest/touch") },
        { xa_haptic, xr_path("/user/hand/left/output/haptic") }, { xa_haptic, xr_path("/user/hand/right/output/haptic") },
        { xa_a, xr_path("/user/hand/left/input/x/click") }, { xa_a, xr_path("/user/hand/right/input/a/click") },
        { xa_b, xr_path("/user/hand/left/input/y/click") }, { xa_b, xr_path("/user/hand/right/input/b/click") },
        { xa_a_touch, xr_path("/user/hand/left/input/x/touch") }, { xa_a_touch, xr_path("/user/hand/right/input/a/touch") },
        { xa_b_touch, xr_path("/user/hand/left/input/y/touch") }, { xa_b_touch, xr_path("/user/hand/right/input/b/touch") },
        { xa_menu, xr_path("/user/hand/left/input/menu/click") },
        { xa_trig, xr_path("/user/hand/left/input/trigger/value") }, { xa_trig, xr_path("/user/hand/right/input/trigger/value") },
        { xa_trig_touch, xr_path("/user/hand/left/input/trigger/touch") }, { xa_trig_touch, xr_path("/user/hand/right/input/trigger/touch") },
        { xa_sq, xr_path("/user/hand/left/input/squeeze/value") }, { xa_sq, xr_path("/user/hand/right/input/squeeze/value") },
        { xa_stick, xr_path("/user/hand/left/input/thumbstick") }, { xa_stick, xr_path("/user/hand/right/input/thumbstick") },
        { xa_stick_click, xr_path("/user/hand/left/input/thumbstick/click") }, { xa_stick_click, xr_path("/user/hand/right/input/thumbstick/click") },
        { xa_stick_touch, xr_path("/user/hand/left/input/thumbstick/touch") }, { xa_stick_touch, xr_path("/user/hand/right/input/thumbstick/touch") },
        { xa_aim, xr_path("/user/hand/left/input/aim/pose") }, { xa_aim, xr_path("/user/hand/right/input/aim/pose") },
    };
    XrInteractionProfileSuggestedBinding sb = { XR_TYPE_INTERACTION_PROFILE_SUGGESTED_BINDING };
    sb.interactionProfile = xr_path("/interaction_profiles/oculus/touch_controller");
    sb.suggestedBindings = b; sb.countSuggestedBindings = sizeof b / sizeof b[0];
    xr_ok(pxrSuggestInteractionProfileBindings(xi, &sb), "xrSuggestInteractionProfileBindings");
    XrSessionActionSetsAttachInfo at = { XR_TYPE_SESSION_ACTION_SETS_ATTACH_INFO }; at.countActionSets = 1; at.actionSets = &xas;
    xr_ok(pxrAttachSessionActionSets(xs, &at), "xrAttachSessionActionSets");
    for (int h = 0; h < 2; h++) {
        XrActionSpaceCreateInfo sp = { XR_TYPE_ACTION_SPACE_CREATE_INFO };
        sp.action = xa_aim; sp.subactionPath = xp_hand[h]; sp.poseInActionSpace.orientation.w = 1;
        if (!xr_ok(pxrCreateActionSpace(xs, &sp, &xaim[h]), "xrCreateActionSpace")) xaim[h] = XR_NULL_HANDLE;
        sp.action = xa_grip_pose;
        if (!xr_ok(pxrCreateActionSpace(xs, &sp, &xgrip[h]), "xrCreateActionSpace grip")) xgrip[h] = XR_NULL_HANDLE;
    }
}
/* LibOVR's SetControllerVibration: on until changed (or 2.5 s, as the Oculus runtime does) */
void xr_haptic(int hand, float amplitude, float frequency) {
    if (!xs || !xa_haptic || hand < 0 || hand > 1) return;
    pthread_mutex_lock(&xmx);
    XrHapticActionInfo hi = { XR_TYPE_HAPTIC_ACTION_INFO }; hi.action = xa_haptic; hi.subactionPath = xp_hand[hand];
    if (amplitude <= 0.f) pxrStopHapticFeedback(xs, &hi);
    else {
        XrHapticVibration v = { XR_TYPE_HAPTIC_VIBRATION };
        v.duration = 2500000000LL; v.amplitude = amplitude > 1.f ? 1.f : amplitude;
        v.frequency = frequency <= 0.f ? XR_FREQUENCY_UNSPECIFIED : frequency <= 0.5f ? 160.f : 320.f;
        pxrApplyHapticFeedback(xs, &hi, (const XrHapticBaseHeader *)&v);
    }
    pthread_mutex_unlock(&xmx);
}
static int act_bool(XrAction a, int h) {
    XrActionStateGetInfo gi = { XR_TYPE_ACTION_STATE_GET_INFO }; gi.action = a; gi.subactionPath = xp_hand[h];
    XrActionStateBoolean s = { XR_TYPE_ACTION_STATE_BOOLEAN };
    return XR_SUCCEEDED(pxrGetActionStateBoolean(xs, &gi, &s)) && s.isActive && s.currentState;
}
static float act_float(XrAction a, int h) {
    XrActionStateGetInfo gi = { XR_TYPE_ACTION_STATE_GET_INFO }; gi.action = a; gi.subactionPath = xp_hand[h];
    XrActionStateFloat s = { XR_TYPE_ACTION_STATE_FLOAT };
    return XR_SUCCEEDED(pxrGetActionStateFloat(xs, &gi, &s)) && s.isActive ? s.currentState : 0.f;
}
static void read_controllers(XrTime t) {
    if (!xas) return;
    XrActiveActionSet aas = { xas, XR_NULL_PATH };
    XrActionsSyncInfo si = { XR_TYPE_ACTIONS_SYNC_INFO }; si.countActiveActionSets = 1; si.activeActionSets = &aas;
    XrResult sr = pxrSyncActions(xs, &si);
    int focused = XR_SUCCEEDED(sr) && sr != XR_SESSION_NOT_FOCUSED;
    /* LibOVR view of the same controllers (shims_ovr.c): ovrButton_* / ovrTouch_* bits */
    TouchState ts; memset(&ts, 0, sizeof ts);
    for (int h = 0; h < 2 && focused; h++) {
        uint32_t sh = h ? 0 : 8;                               /* right A/B/RThumb = bits 0-6, left X/Y/LThumb = bits 8-14 */
        int lo = act_bool(xa_a, h), up = act_bool(xa_b, h), sc = act_bool(xa_stick_click, h);
        int lo_t = act_bool(xa_a_touch, h), up_t = act_bool(xa_b_touch, h), st_t = act_bool(xa_stick_touch, h);
        int rest = act_bool(xa_rest_touch, h), tr_t = act_bool(xa_trig_touch, h);
        if (lo) ts.buttons |= 0x1u << sh;
        if (up) ts.buttons |= 0x2u << sh;
        if (sc) ts.buttons |= 0x4u << sh;
        if (h == 0 && act_bool(xa_menu, 0)) ts.buttons |= 0x100000u;               /* ovrButton_Enter */
        if (lo || lo_t) ts.touches |= 0x1u << sh;
        if (up || up_t) ts.touches |= 0x2u << sh;
        if (sc || st_t) ts.touches |= 0x4u << sh;
        if (rest) ts.touches |= 0x8u << sh;
        ts.trigger[h] = act_float(xa_trig, h); ts.grip[h] = act_float(xa_sq, h);
        if (tr_t || ts.trigger[h] > 0.05f) ts.touches |= 0x10u << sh; else ts.touches |= 0x20u << sh;   /* IndexTrigger / IndexPointing */
        if (!(lo || lo_t || up || up_t || sc || st_t || rest)) ts.touches |= 0x40u << sh;                /* ThumbUp */
        XrActionStateGetInfo gi = { XR_TYPE_ACTION_STATE_GET_INFO }; gi.action = xa_stick; gi.subactionPath = xp_hand[h];
        XrActionStateVector2f v = { XR_TYPE_ACTION_STATE_VECTOR2F };
        if (XR_SUCCEEDED(pxrGetActionStateVector2f(xs, &gi, &v)) && v.isActive) { ts.stick[h][0] = v.currentState.x; ts.stick[h][1] = v.currentState.y; }
    }
    for (int h = 0; h < 2; h++) {
        if (!xgrip[h]) continue;
        XrSpaceLocation loc = { XR_TYPE_SPACE_LOCATION };
        if (XR_SUCCEEDED(pxrLocateSpace(xgrip[h], xspace, t, &loc)) &&
            (loc.locationFlags & XR_SPACE_LOCATION_ORIENTATION_VALID_BIT) && (loc.locationFlags & XR_SPACE_LOCATION_POSITION_VALID_BIT)) {
            const XrPosef *p = &loc.pose;
            float q[7] = { p->orientation.x, p->orientation.y, p->orientation.z, p->orientation.w, p->position.x, p->position.y, p->position.z };
            /* OpenXR's grip pose points up along the handle; LibOVR's Touch pose points further
             * down (where the controller's ring faces). Turn it about its own X axis:
             * BL2VR_HAND_PITCH degrees, negative = tip down (default -40). */
            static float pitch = 1000.f;
            if (pitch == 1000.f) { const char *e = getenv("BL2VR_HAND_PITCH"); pitch = e ? (float)atof(e) : -40.f; host_log("xr: hand pitch %.0f deg", (double)pitch); }
            if (pitch != 0.f) {
                float s = sinf(pitch * 0.00872665f), cw = cosf(pitch * 0.00872665f);   /* half angle */
                float x = q[0], y = q[1], z = q[2], w = q[3];                           /* q * (s, 0, 0, cw) */
                q[0] = w * s + x * cw; q[1] = y * cw + z * s; q[2] = z * cw - y * s; q[3] = w * cw - x * s;
            }
            memcpy(ts.pose[h], q, sizeof q); ts.pose_ok[h] = 1; ts.connected[h] = 1;
        } else { memcpy(ts.pose[h], g_touch.pose[h], sizeof ts.pose[h]); ts.connected[h] = g_touch.connected[h]; }
    }
    g_touch = ts;
    for (int h = 0; h < 2; h++) {
        float ax[5][2] = { { 0 } }; uint64_t bt = 0, tc = 0;
        if (focused) {
            XrActionStateGetInfo gi = { XR_TYPE_ACTION_STATE_GET_INFO }; gi.action = xa_stick; gi.subactionPath = xp_hand[h];
            XrActionStateVector2f v = { XR_TYPE_ACTION_STATE_VECTOR2F };
            if (XR_SUCCEEDED(pxrGetActionStateVector2f(xs, &gi, &v)) && v.isActive) { ax[0][0] = v.currentState.x; ax[0][1] = v.currentState.y; }
            ax[1][0] = act_float(xa_trig, h); ax[2][0] = act_float(xa_sq, h);
            if (act_bool(xa_a, h)) bt |= 1ull << 7;
            if (act_bool(xa_b, h) || (h == 0 && act_bool(xa_menu, h))) bt |= 1ull << 1;
            if (ax[2][0] > 0.5f) bt |= 1ull << 2;
            if (act_bool(xa_stick_click, h)) bt |= 1ull << 32;
            if (ax[1][0] > 0.5f) bt |= 1ull << 33;
            tc = bt;
            if (act_bool(xa_a_touch, h)) tc |= 1ull << 7;
            if (act_bool(xa_b_touch, h)) tc |= 1ull << 1;
            if (act_bool(xa_stick_touch, h)) tc |= 1ull << 32;
            if (act_bool(xa_trig_touch, h) || ax[1][0] > 0.05f) tc |= 1ull << 33;
            if (ax[2][0] > 0.05f) tc |= 1ull << 2;
        }
        vr_set_controller(1 + h, bt, tc, (const float (*)[2])ax);
        if (xaim[h]) {
            XrSpaceLocation loc = { XR_TYPE_SPACE_LOCATION };
            if (XR_SUCCEEDED(pxrLocateSpace(xaim[h], xspace, t, &loc)) &&
                (loc.locationFlags & XR_SPACE_LOCATION_ORIENTATION_VALID_BIT) && (loc.locationFlags & XR_SPACE_LOCATION_POSITION_VALID_BIT)) {
                quat_to_m34(loc.pose.orientation, loc.pose.position, g_vr.pose[1 + h]);
                g_vr.connected[1 + h] = 1;
            }
        }
    }
}

/* ---- frame end on a helper thread (BL2VR_ASYNC_END, default 1) ----
 * Ending a frame means waiting for its copy, and the copy is queued behind the whole frame's GPU
 * work: done on the game's rendering thread, CPU and GPU took turns (2026-12-10 profile: the
 * rendering thread waited 55% of the time in vkWaitForFences, the game thread 70% for it; 17 fps
 * with the GPU 75% busy). Releasing the images before the copy has finished broke the picture
 * (COPY_WAIT=0, 2026-12-08), so the helper waits for the copy, then releases the images, ends the
 * frame and begins the next one (xrWaitFrame, xrBeginFrame, views, controllers), while the
 * rendering thread already builds the next frame. The views sent are the poses the game rendered
 * with (ovrLayerEyeFov RenderPose, xr_set_layer_pose), as LibOVR does, so a frame that the helper
 * begins after the game read its pose still shows in the right place. */
static int async_end = -1;
static pthread_mutex_t fin_mx = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t fin_cv = PTHREAD_COND_INITIALIZER;
static int fin_job, fin_started;
static XrCompositionLayerProjectionView fin_pv[2];
static void fin_wait(void) {
    pthread_mutex_lock(&fin_mx);
    while (fin_job) pthread_cond_wait(&fin_cv, &fin_mx);
    pthread_mutex_unlock(&fin_mx);
}
static int fin_busy(void) { pthread_mutex_lock(&fin_mx); int b = fin_job; pthread_mutex_unlock(&fin_mx); return b; }

static int frame_begin_inner(void);
int xr_frame_begin(void) {
    if (!xs || xfailed) return 0;
    if (fin_busy()) return 1;                          /* the helper ends this frame and begins the next */
    return frame_begin_inner();
}
static int frame_begin_inner(void) {
    pthread_mutex_lock(&xmx);
    poll_events();
    if (!xrunning) { pthread_mutex_unlock(&xmx); return 0; }
    if (in_frame) { pthread_mutex_unlock(&xmx); return 1; }      /* the last frame never got its eyes: keep it */
    XrFrameWaitInfo wi = { XR_TYPE_FRAME_WAIT_INFO }; fstate.type = XR_TYPE_FRAME_STATE; fstate.next = 0;
    {   /* BL2VR_FPS_CAP=36 (tests, for SpaceWarp): no frame begins sooner than 1/cap after the last
         * one, so a game faster than the cap shows every frame for the same number of refreshes.
         * Slept just short of the slot; xrWaitFrame then lines it up with the display. */
        static int cap = -1; static uint64_t last_ns;
        if (cap < 0) { const char *e = getenv("BL2VR_FPS_CAP"); cap = e ? atoi(e) : 0; if (cap < 10 || cap > 120) cap = 0; host_log("xr: frame cap %d", cap); }
        if (cap) {
            uint64_t slot = 1000000000ull / (uint64_t)cap, now = host_time_ns();
            if (last_ns && now - last_ns + 3000000ull < slot) {
                uint64_t ns = slot - 3000000ull - (now - last_ns);
                struct timespec ts = { (time_t)(ns / 1000000000ull), (long)(ns % 1000000000ull) };
                pthread_mutex_unlock(&xmx); nanosleep(&ts, 0); pthread_mutex_lock(&xmx);
            }
        }
        if (!xr_ok(pxrWaitFrame(xs, &wi, &fstate), "xrWaitFrame")) { pthread_mutex_unlock(&xmx); return 0; }
        last_ns = host_time_ns();
    }
    XrFrameBeginInfo bi = { XR_TYPE_FRAME_BEGIN_INFO };
    dev_lock(); XrResult br = pxrBeginFrame(xs, &bi); dev_unlock();
    if (XR_FAILED(br)) { xr_ok(br, "xrBeginFrame"); pthread_mutex_unlock(&xmx); return 0; }
    in_frame = 1; got[0] = got[1] = 0;
    XrViewLocateInfo li = { XR_TYPE_VIEW_LOCATE_INFO };
    li.viewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO; li.displayTime = fstate.predictedDisplayTime; li.space = xspace;
    XrViewState vs = { XR_TYPE_VIEW_STATE }; uint32_t nv = 0;
    views[0].type = views[1].type = XR_TYPE_VIEW; views[0].next = views[1].next = 0;
    views_ok = XR_SUCCEEDED(pxrLocateViews(xs, &li, &vs, 2, &nv, views)) && nv == 2 &&
               (vs.viewStateFlags & XR_VIEW_STATE_ORIENTATION_VALID_BIT);
    if (views_ok) {
        /* head = between the eyes; one symmetric FOV wide enough for both eyes */
        XrVector3f mid = { (views[0].pose.position.x + views[1].pose.position.x) / 2, (views[0].pose.position.y + views[1].pose.position.y) / 2,
                           (views[0].pose.position.z + views[1].pose.position.z) / 2 };
        quat_to_m34(views[0].pose.orientation, mid, g_vr.pose[0]);
        float dx = views[0].pose.position.x - views[1].pose.position.x, dy = views[0].pose.position.y - views[1].pose.position.y,
              dz = views[0].pose.position.z - views[1].pose.position.z;
        g_vr.ipd = sqrtf(dx * dx + dy * dy + dz * dz);
        float l = fmaxf(-tanf(views[0].fov.angleLeft), -tanf(views[1].fov.angleLeft));
        float r = fmaxf(tanf(views[0].fov.angleRight), tanf(views[1].fov.angleRight));
        float lr = fmaxf(l, r);
        float u = fmaxf(tanf(views[0].fov.angleUp), tanf(views[1].fov.angleUp));
        float d = fmaxf(-tanf(views[0].fov.angleDown), -tanf(views[1].fov.angleDown));
        g_vr.tan_l = g_vr.tan_r = lr; g_vr.tan_u = u; g_vr.tan_d = d;
        game_fov.angleLeft = -atanf(lr); game_fov.angleRight = atanf(lr); game_fov.angleUp = atanf(u); game_fov.angleDown = -atanf(d);
    }
    read_controllers(fstate.predictedDisplayTime);
    {   /* frame rate in the log every 10 s */
        static XrTime t0; static uint64_t f0;
        if (!t0) { t0 = fstate.predictedDisplayTime; f0 = g_vr.frames; }
        else if (fstate.predictedDisplayTime - t0 > 10000000000LL) {
            host_log("xr: %.1f game frames/s", (double)(g_vr.frames - f0) * 1e9 / (double)(fstate.predictedDisplayTime - t0));
            t0 = fstate.predictedDisplayTime; f0 = g_vr.frames;
        }
    }
    pthread_mutex_unlock(&xmx);
    return 1;
}

static void barrier(VkImage img, VkImageLayout from, VkImageLayout to, VkAccessFlags sa, VkAccessFlags da) {
    VkImageMemoryBarrier b = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, 0, sa, da, from, to,
                               VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, img, { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } };
    pvkCmdPipelineBarrier(cbuf, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, 0, 0, 0, 1, &b);
}

/* left-eye screenshot: `adb shell touch <files>/shot.req` -> <files>/shot.ppm on the next frame
 * (the Quest's own screencap does not show VR layers) */
#define SHOT_DIR "/sdcard/Android/data/com.bl2vrport.borderlands2vr/files/"
static VkBuffer shot_buf; static void *shot_map; static uint32_t shot_w, shot_h; static int shot_pending;
static int shot_prepare(uint32_t w, uint32_t h) {
    if (shot_buf && shot_w == w && shot_h == h) return 1;
    if (shot_buf) return 0;
    VkBufferCreateInfo bi = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO }; bi.size = (VkDeviceSize)w * h * 4; bi.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    if (pvkCreateBuffer(vkd, &bi, 0, &shot_buf) != VK_SUCCESS) { shot_buf = 0; return 0; }
    VkMemoryRequirements mr; pvkGetBufferMemoryRequirements(vkd, shot_buf, &mr);
    VkPhysicalDeviceMemoryProperties mp; pvkGetPhysicalDeviceMemoryProperties(vkpd, &mp);
    uint32_t type = UINT32_MAX, want = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    for (uint32_t i = 0; i < mp.memoryTypeCount; i++) if ((mr.memoryTypeBits >> i & 1) && (mp.memoryTypes[i].propertyFlags & want) == want) { type = i; break; }
    if (type == UINT32_MAX) return 0;
    VkMemoryAllocateInfo ai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, 0, mr.size, type }; VkDeviceMemory mem;
    if (pvkAllocateMemory(vkd, &ai, 0, &mem) != VK_SUCCESS) return 0;
    pvkBindBufferMemory(vkd, shot_buf, mem, 0);
    if (pvkMapMemory(vkd, mem, 0, mr.size, 0, &shot_map) != VK_SUCCESS) return 0;
    shot_w = w; shot_h = h; return 1;
}
/* shotseq.req: one left-eye frame a second for 40 s -> shot_000.ppm ... (loads, where frames are
 * few: requests are checked by time, not by frame count) */
static int shot_seq = -1;                              /* -1 off, else the next number */
static uint64_t shot_seq_next;
static void shot_write(int bgra) {
    char name[160];
    if (shot_seq >= 0) snprintf(name, sizeof name, SHOT_DIR "shot_%03d.ppm", shot_seq);
    else snprintf(name, sizeof name, SHOT_DIR "shot.ppm");
    FILE *f = fopen(name, "wb");
    if (!f) { host_log("xr: cannot write the screenshot"); return; }
    fprintf(f, "P6\n%u %u\n255\n", shot_w, shot_h);
    const uint8_t *p = shot_map; uint8_t *row = malloc((size_t)shot_w * 3);
    for (uint32_t y = 0; y < shot_h; y++) {
        for (uint32_t x = 0; x < shot_w; x++) { const uint8_t *s = p + ((size_t)y * shot_w + x) * 4; row[x * 3] = s[bgra ? 2 : 0]; row[x * 3 + 1] = s[1]; row[x * 3 + 2] = s[bgra ? 0 : 2]; }
        fwrite(row, 1, (size_t)shot_w * 3, f);
    }
    free(row); fclose(f); remove(SHOT_DIR "shot.req"); remove(SHOT_DIR "shotR.req");
    host_log("xr: screenshot %ux%u written (%s)", shot_w, shot_h, name);
    if (shot_seq >= 0 && ++shot_seq >= 40) shot_seq = -1;
}

static uint64_t sub_tex[2]; static float sub_b[2][4];
static float lay_fov[2][4]; static int lay_fov_set[2];
void xr_set_layer_fov(int eye, const float t[4]) { memcpy(lay_fov[eye & 1], t, 16); lay_fov_set[eye & 1] = 1; }
/* the pose the game rendered this eye with (ovrLayerEyeFov RenderPose, in standing space) */
static XrPosef lay_pose[2]; static int lay_pose_set[2];
void xr_set_layer_pose(int eye, const float q[4], const float p[3]) {
    float n = q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3];
    if (!(n > 0.9f && n < 1.1f)) { lay_pose_set[eye & 1] = 0; return; }   /* not a rotation: not given */
    XrPosef *o = &lay_pose[eye & 1];
    o->orientation.x = q[0]; o->orientation.y = q[1]; o->orientation.z = q[2]; o->orientation.w = q[3];
    o->position.x = p[0]; o->position.y = p[1]; o->position.z = p[2];
    lay_pose_set[eye & 1] = 1;
}
static void end_frame(XrCompositionLayerProjectionView *pv, int ok);
static void *fin_main(void *u) {
    (void)u;
    for (;;) {
        pthread_mutex_lock(&fin_mx);
        while (!fin_job) pthread_cond_wait(&fin_cv, &fin_mx);
        pthread_mutex_unlock(&fin_mx);
        pvkWaitForFences(vkd, 1, &cfence, VK_TRUE, 1000000000ull);
        pthread_mutex_lock(&xmx);
        dev_lock();
        for (int e = 0; e < 2; e++) { XrSwapchainImageReleaseInfo ri = { XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO }; pxrReleaseSwapchainImage(eyes[e].sc, &ri); }
        dev_unlock();
        end_frame(fin_pv, 1);                          /* in_frame = 0 */
        pthread_mutex_unlock(&xmx);
        frame_begin_inner();                           /* the next frame: waits for its display slot */
        pthread_mutex_lock(&fin_mx);
        fin_job = 0;
        pthread_cond_broadcast(&fin_cv);
        pthread_mutex_unlock(&fin_mx);
    }
    return 0;
}
int xr_submit(int eye, uint64_t tex, const float bounds[4]) {
    if (!xi || xfailed) return 0;
    fin_wait();                                        /* the last frame's end (and this frame's begin) are done */
    pthread_mutex_lock(&xmx);
    if (!xs && !session_start(tex)) { xfailed = 1; host_log("xr: no session: the picture stays off the headset"); pthread_mutex_unlock(&xmx); return 0; }
    if (!in_frame) { pthread_mutex_unlock(&xmx); return 0; }
    sub_tex[eye & 1] = tex; memcpy(sub_b[eye & 1], bounds, 16); got[eye & 1] = 1;
    if (!(got[0] && got[1])) { pthread_mutex_unlock(&xmx); return 1; }

    XrCompositionLayerProjectionView pv[2];
    int ok = fstate.shouldRender && views_ok, defer = 0;
    VkImage src[2]; VkImageLayout slay[2]; VkImageCreateInfo sci[2]; uint32_t x0[2], y0[2], w[2], h[2];
    uint32_t ow[2] = { 0, 0 }, oh[2] = { 0, 0 };          /* upscaled size (0: plain copy) */
    for (int e = 0; ok && e < 2; e++) {
        void *surf = interop_surface(sub_tex[e]);
        if (!surf) { ok = 0; break; }
        image_info(surf, &src[e], &slay[e], &sci[e]); com_release(surf);
        float u0 = fminf(sub_b[e][0], sub_b[e][2]), u1 = fmaxf(sub_b[e][0], sub_b[e][2]);
        float v0 = fminf(sub_b[e][1], sub_b[e][3]), v1 = fmaxf(sub_b[e][1], sub_b[e][3]);
        x0[e] = (uint32_t)(u0 * sci[e].extent.width + 0.5f); y0[e] = (uint32_t)(v0 * sci[e].extent.height + 0.5f);
        w[e] = (uint32_t)((u1 - u0) * sci[e].extent.width + 0.5f); h[e] = (uint32_t)((v1 - v0) * sci[e].extent.height + 0.5f);
        if (w[e] && h[e] && (sci[e].usage & VK_IMAGE_USAGE_SAMPLED_BIT)) up_size(w[e], h[e], &ow[e], &oh[e]);
        else if (w[e] && up_init()) { static int said; if (!said++) host_log("xr: upscaler: eye texture not sampleable (usage %x)", (unsigned)sci[e].usage); }
        if (!w[e] || !h[e] || !eye_swapchain(e, ow[e] ? ow[e] : w[e], ow[e] ? oh[e] : h[e])) ok = 0;
    }
    if (ok && (!ow[0] != !ow[1])) ow[0] = ow[1] = 0;      /* both eyes the same way */
    uint32_t idx[2];
    if (ok) {
        dev_flush();                                   /* the game's drawing of both eyes is submitted first */
        dev_lock();
        for (int e = 0; e < 2; e++) {
            XrSwapchainImageAcquireInfo ai = { XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO };
            pxrAcquireSwapchainImage(eyes[e].sc, &ai, &idx[e]);
            XrSwapchainImageWaitInfo wi = { XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO }; wi.timeout = XR_INFINITE_DURATION;
            pxrWaitSwapchainImage(eyes[e].sc, &wi);
        }
        /* shot.req: left eye; shotR.req: right eye (both to shot.ppm) */
        static int shot_eye;
        { static uint64_t next_check; uint64_t now = host_time_ns();
          if (shot_seq >= 0 && now >= shot_seq_next) { shot_pending = 1; shot_eye = 0; shot_seq_next = now + 1000000000ull; }
          else if (now >= next_check) {
            next_check = now + 500000000ull;
            if (!access(SHOT_DIR "shotseq.req", F_OK)) { remove(SHOT_DIR "shotseq.req"); shot_seq = 0; shot_seq_next = now; host_log("xr: screenshot sequence started"); }
            else if (!access(SHOT_DIR "shot.req", F_OK)) { shot_pending = 1; shot_eye = 0; }
            else if (!access(SHOT_DIR "shotR.req", F_OK)) { shot_pending = 1; shot_eye = 1; } } }
        /* the previous frame's copy is waited for here, not right after its submit, so the GPU
         * copies while the game builds the next frame (one queue keeps the order) */
        if (cbuf_busy) { pvkWaitForFences(vkd, 1, &cfence, VK_TRUE, 1000000000ull); cbuf_busy = 0; }
        pvkResetCommandBuffer(cbuf, 0);
        VkCommandBufferBeginInfo cb = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, 0, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT };
        pvkBeginCommandBuffer(cbuf, &cb);
        for (int e = 0; e < 2; e++) {
            VkImage dst = eyes[e].img[idx[e]].image;
            VkFramebuffer fb = ow[e] && !up_paused ? up_fb(dst, ow[e], oh[e]) : 0;
            VkImageView sv = fb ? up_src_view(src[e], sci[e].format) : 0;
            if (fb && sv) {
                /* upscale: one render pass draws the eye straight into the swapchain image */
                VkDescriptorImageInfo ii = { up_smp, sv, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
                VkWriteDescriptorSet wr = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, 0, up_set[e], 0, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &ii, 0, 0 };
                pvkUpdateDescriptorSets(vkd, 1, &wr, 0, 0);
                barrier(src[e], slay[e], VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_ACCESS_MEMORY_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT);
                VkRenderPassBeginInfo rb = { VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO, 0, up_rp, fb, { { 0, 0 }, { ow[e], oh[e] } }, 0, 0 };
                pvkCmdBeginRenderPass(cbuf, &rb, VK_SUBPASS_CONTENTS_INLINE);
                pvkCmdBindPipeline(cbuf, VK_PIPELINE_BIND_POINT_GRAPHICS, up_pipe);
                pvkCmdBindDescriptorSets(cbuf, VK_PIPELINE_BIND_POINT_GRAPHICS, up_pl, 0, 1, &up_set[e], 0, 0);
                VkViewport vpt = { 0, 0, (float)ow[e], (float)oh[e], 0, 1 }; VkRect2D sr = { { 0, 0 }, { ow[e], oh[e] } };
                pvkCmdSetViewport(cbuf, 0, 1, &vpt); pvkCmdSetScissor(cbuf, 0, 1, &sr);
                float TW = (float)sci[e].extent.width, TH = (float)sci[e].extent.height;
                struct { float rect[4], tex[4]; int32_t srgb; float sharp; } pc = {
                    { x0[e] / TW, y0[e] / TH, (x0[e] + w[e]) / TW, (y0[e] + h[e]) / TH }, { TW, TH, 1.f / TW, 1.f / TH },
                    sci[e].format == VK_FORMAT_B8G8R8A8_SRGB || sci[e].format == VK_FORMAT_R8G8B8A8_SRGB, up_sharp };
                pvkCmdPushConstants(cbuf, up_pl, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof pc, &pc);
                pvkCmdDraw(cbuf, 3, 1, 0, 0);
                pvkCmdEndRenderPass(cbuf);
                if (e == shot_eye && shot_pending == 1 && shot_prepare(ow[e], oh[e])) {
                    barrier(dst, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT);
                    VkBufferImageCopy bc = { 0, 0, 0, { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, { 0, 0, 0 }, { ow[e], oh[e], 1 } };
                    pvkCmdCopyImageToBuffer(cbuf, dst, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, shot_buf, 1, &bc);
                    barrier(dst, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_ACCESS_TRANSFER_READ_BIT, VK_ACCESS_COLOR_ATTACHMENT_READ_BIT);
                    shot_pending = 2;
                }
                barrier(src[e], VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, slay[e], VK_ACCESS_SHADER_READ_BIT, VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT);
                w[e] = ow[e]; h[e] = oh[e];                /* the layer shows the upscaled size */
                continue;
            }
            if (ow[e] && !up_paused) { static int said; if (!said++) host_log("xr: upscaler: no output image or view, eye copied plainly"); }
            barrier(src[e], slay[e], VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_ACCESS_MEMORY_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT);
            barrier(dst, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0, VK_ACCESS_TRANSFER_WRITE_BIT);
            VkImageCopy r = { { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, { (int32_t)x0[e], (int32_t)y0[e], 0 },
                              { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, { 0, 0, 0 }, { w[e], h[e], 1 } };
            VkImage mid = is_bgra(sci[e].format) ? mid_image(e, w[e], h[e], sci[e].format == VK_FORMAT_B8G8R8A8_SRGB) : 0;
            if (mid) {
                barrier(mid, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0, VK_ACCESS_TRANSFER_WRITE_BIT);
                VkImageBlit bl = { { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, { { (int32_t)x0[e], (int32_t)y0[e], 0 }, { (int32_t)(x0[e] + w[e]), (int32_t)(y0[e] + h[e]), 1 } },
                                   { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, { { 0, 0, 0 }, { (int32_t)w[e], (int32_t)h[e], 1 } } };
                pvkCmdBlitImage(cbuf, src[e], VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, mid, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &bl, VK_FILTER_NEAREST);
                barrier(mid, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT);
                r.srcOffset.x = 0; r.srcOffset.y = 0;
                pvkCmdCopyImage(cbuf, mid, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &r);
                if (e == shot_eye && shot_pending == 1 && shot_prepare(w[e], h[e])) {
                    VkBufferImageCopy bc = { 0, 0, 0, { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, { 0, 0, 0 }, { w[e], h[e], 1 } };
                    pvkCmdCopyImageToBuffer(cbuf, mid, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, shot_buf, 1, &bc);
                    shot_pending = 2;
                }
            } else
                pvkCmdCopyImage(cbuf, src[e], VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &r);
            barrier(dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_COLOR_ATTACHMENT_READ_BIT);
            barrier(src[e], VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, slay[e], VK_ACCESS_TRANSFER_READ_BIT, VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT);
        }
        quads_record();                                /* quad layers (loading screens) on top */
        pvkEndCommandBuffer(cbuf);
        VkSubmitInfo si = { VK_STRUCTURE_TYPE_SUBMIT_INFO }; si.commandBufferCount = 1; si.pCommandBuffers = &cbuf;
        pvkResetFences(vkd, 1, &cfence);
        pvkQueueSubmit(vkq, 1, &si, cfence);
        /* waited for at once: releasing the swapchain images before the copy has finished
         * gave the user a broken 3D picture (tried 2026-12-08). But this wait covers the whole
         * frame's GPU work (the copy is queued behind it), so CPU and GPU take turns.
         * BL2VR_COPY_WAIT=0: release at once (OpenXR allows it: the copy is submitted, same
         * queue, DXVK's frame submitted before it - lockSubmission); the fence is waited for
         * before the command buffer is reused next frame (cbuf_busy). */
        static int copy_wait = -1;
        if (copy_wait < 0) { const char *cw = getenv("BL2VR_COPY_WAIT"); copy_wait = cw ? atoi(cw) : 1; host_log("xr: copy wait %d", copy_wait); }
        if (async_end < 0) { const char *ae = getenv("BL2VR_ASYNC_END"); async_end = ae ? atoi(ae) : 1; host_log("xr: frame end on a helper thread %d", async_end); }
        /* the helper ends plain frames; screenshots and quad layers keep the waited path */
        defer = async_end && shot_pending != 2 && !nqlay && lay_pose_set[0] && lay_pose_set[1];
        if (defer && !fin_started) {
            pthread_t t;
            if (pthread_create(&t, 0, fin_main, 0) == 0) { pthread_detach(t); fin_started = 1; host_log("xr: frame-end helper started"); }
            else { async_end = 0; defer = 0; }
        }
        if (!defer) {
            if (copy_wait || shot_pending == 2 || nqlay) pvkWaitForFences(vkd, 1, &cfence, VK_TRUE, 1000000000ull);
            else cbuf_busy = 1;
            quads_release();
            if (shot_pending == 2) { shot_write(0); shot_pending = 0; }
        }
        for (int e = 0; e < 2; e++) {
            if (!defer) { XrSwapchainImageReleaseInfo ri = { XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO }; pxrReleaseSwapchainImage(eyes[e].sc, &ri); }
            pv[e].type = XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW; pv[e].next = 0;
            pv[e].pose = views[e].pose; pv[e].fov = game_fov;
            /* the pose the game rendered with; logged against the located view the first times */
            if (lay_pose_set[e]) {
                static int said;
                if (said < 6) {
                    said++;
                    XrPosef a = views[e].pose, b = lay_pose[e];
                    float dx = a.position.x - b.position.x, dy = a.position.y - b.position.y, dz = a.position.z - b.position.z;
                    float dot = fabsf(a.orientation.x * b.orientation.x + a.orientation.y * b.orientation.y + a.orientation.z * b.orientation.z + a.orientation.w * b.orientation.w);
                    host_log("xr: eye %d render pose vs located view: %.1f mm, %.2f deg", e, sqrtf(dx * dx + dy * dy + dz * dz) * 1000.0,
                             2.0 * acos(fminf(dot, 1.f)) * 57.2958);
                }
                if (async_end) pv[e].pose = lay_pose[e];
            }
            if (lay_fov_set[e]) {                          /* LibOVR layer: the FOV the game rendered this eye with */
                pv[e].fov.angleLeft = -atanf(lay_fov[e][0]); pv[e].fov.angleRight = atanf(lay_fov[e][1]);
                pv[e].fov.angleUp = atanf(lay_fov[e][2]); pv[e].fov.angleDown = -atanf(lay_fov[e][3]);
            }
            pv[e].subImage.swapchain = eyes[e].sc; pv[e].subImage.imageArrayIndex = 0;
            pv[e].subImage.imageRect.offset.x = 0; pv[e].subImage.imageRect.offset.y = 0;
            pv[e].subImage.imageRect.extent.width = (int32_t)w[e]; pv[e].subImage.imageRect.extent.height = (int32_t)h[e];
        }
        dev_unlock();
        static int first = 1;
        if (first) {
            first = 0;
            /* both eyes, so a swapped or shared picture shows in the log (Quest 3 report 2026-12-10:
             * "eyes rendered opposite" with the Quest 3 preset: render scale 1.0, no upscaler, 90 Hz) */
            for (int e = 0; e < 2; e++)
                host_log("xr: first frame, eye %d: texture %llx %ux%u, region from %u,%u, shown %ux%u%s, fov L%.1f R%.1f U%.1f D%.1f deg",
                         e, (unsigned long long)sub_tex[e], sci[e].extent.width, sci[e].extent.height,
                         x0[e], y0[e], w[e], h[e], ow[e] ? " (upscaled)" : " (plain copy)",
                         (double)(pv[e].fov.angleLeft * 57.2958f), (double)(pv[e].fov.angleRight * 57.2958f),
                         (double)(pv[e].fov.angleUp * 57.2958f), (double)(pv[e].fov.angleDown * 57.2958f));
        }
    }
    if (ok && defer) {                                 /* the helper waits for the copy and ends the frame */
        memcpy(fin_pv, pv, sizeof fin_pv);
        pthread_mutex_lock(&fin_mx);
        fin_job = 1;
        pthread_cond_broadcast(&fin_cv);
        pthread_mutex_unlock(&fin_mx);
        pthread_mutex_unlock(&xmx);
        return 1;
    }
    end_frame(pv, ok);
    pthread_mutex_unlock(&xmx);
    return 1;
}

/* xrEndFrame with the eyes (ok) and any quad layers; called with xmx held */
static void end_frame(XrCompositionLayerProjectionView *pv, int ok) {
    XrCompositionLayerProjection pl = { XR_TYPE_COMPOSITION_LAYER_PROJECTION };
    pl.space = xspace; pl.viewCount = 2; pl.views = pv;
    /* BL2VR_SHARPEN=0|1|2 (launcher, default 1): the compositor's sharpening (1 normal, 2 quality),
     * which makes the lowered render size look crisper for almost no cost. Turned off by itself if
     * a frame with it fails. */
    static int sharpen = -1;
    if (sharpen < 0) { const char *e = getenv("BL2VR_SHARPEN"); sharpen = g_has_layer_settings ? (e ? atoi(e) : 1) : 0; }
    XrCompositionLayerSettingsFB ls = { XR_TYPE_COMPOSITION_LAYER_SETTINGS_FB };
    if (sharpen > 0) {
        ls.layerFlags = sharpen >= 2 ? XR_COMPOSITION_LAYER_SETTINGS_QUALITY_SHARPENING_BIT_FB : XR_COMPOSITION_LAYER_SETTINGS_NORMAL_SHARPENING_BIT_FB;
        pl.next = &ls;
    }
    const XrCompositionLayerBaseHeader *layers[1 + MAXQ] = { (const XrCompositionLayerBaseHeader *)&pl };
    uint32_t nl = 0;
    if (ok) { nl = 1; for (int i = 0; i < nqlay; i++) layers[nl++] = (const XrCompositionLayerBaseHeader *)&qlay[i]; }
    nqlay = 0;
    XrFrameEndInfo ei = { XR_TYPE_FRAME_END_INFO };
    ei.displayTime = fstate.predictedDisplayTime; ei.environmentBlendMode = XR_ENVIRONMENT_BLEND_MODE_OPAQUE;
    ei.layerCount = nl; ei.layers = layers;
    dev_lock();
    if (!xr_ok(pxrEndFrame(xs, &ei), "xrEndFrame") && pl.next) { sharpen = 0; host_log("xr: sharpening off (frame refused)"); }
    dev_unlock();
    in_frame = 0;
}

/* a frame without an eye layer (shims_ovr.c: the game submitted only quads, or nothing, while
 * loading): copy the quads and end the frame with them alone */
int xr_end_quads_only(void) {
    if (!xi || xfailed || !xs) return 0;
    fin_wait();
    pthread_mutex_lock(&xmx);
    if (!in_frame) { pthread_mutex_unlock(&xmx); return 0; }
    nqlay = 0;
    if (fstate.shouldRender && nqin) {
        dev_flush();
        dev_lock();
        if (cbuf_busy) { pvkWaitForFences(vkd, 1, &cfence, VK_TRUE, 1000000000ull); cbuf_busy = 0; }
        pvkResetCommandBuffer(cbuf, 0);
        VkCommandBufferBeginInfo cb = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, 0, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT };
        pvkBeginCommandBuffer(cbuf, &cb);
        quads_record();
        pvkEndCommandBuffer(cbuf);
        VkSubmitInfo si = { VK_STRUCTURE_TYPE_SUBMIT_INFO }; si.commandBufferCount = 1; si.pCommandBuffers = &cbuf;
        pvkResetFences(vkd, 1, &cfence);
        pvkQueueSubmit(vkq, 1, &si, cfence);
        pvkWaitForFences(vkd, 1, &cfence, VK_TRUE, 1000000000ull);
        quads_release();
        dev_unlock();
    }
    const XrCompositionLayerBaseHeader *layers[MAXQ];
    for (int i = 0; i < nqlay; i++) layers[i] = (const XrCompositionLayerBaseHeader *)&qlay[i];
    XrFrameEndInfo ei = { XR_TYPE_FRAME_END_INFO };
    ei.displayTime = fstate.predictedDisplayTime; ei.environmentBlendMode = XR_ENVIRONMENT_BLEND_MODE_OPAQUE;
    ei.layerCount = (uint32_t)nqlay; ei.layers = layers;
    { static int said; if (said++ < 3) host_log("xr: frame without an eye layer: %d quad layer(s)", nqlay); }
    dev_lock();
    xr_ok(pxrEndFrame(xs, &ei), "xrEndFrame (quads)");
    dev_unlock();
    nqlay = 0;
    in_frame = 0;
    pthread_mutex_unlock(&xmx);
    return 1;
}
#else
void xr_quad(int i, uint64_t tex, const float bounds[4], const float pose[7], const float size[2], int head_locked) {
    (void)i; (void)tex; (void)bounds; (void)pose; (void)size; (void)head_locked;
}
void xr_quad_count(int n) { (void)n; }
int xr_end_quads_only(void) { return 0; }
int xr_frame_begin(void) { return 0; }
int xr_submit(int eye, uint64_t tex, const float bounds[4]) { (void)eye; (void)tex; (void)bounds; return 0; }
void xr_set_layer_fov(int eye, const float t[4]) { (void)eye; (void)t; }
void xr_set_layer_pose(int eye, const float q[4], const float p[3]) { (void)eye; (void)q; (void)p; }
void xr_haptic(int hand, float amplitude, float frequency) { (void)hand; (void)amplitude; (void)frequency; }
#endif
