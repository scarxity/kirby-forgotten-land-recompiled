// kfl_dlss.dll: NVIDIA DLSS Super Resolution for the Vulkan runtime (runtime/nvn/vulkan/dlss_bridge.h is the table it
// exports). Built with MSVC against NVIDIA's NGX SDK, which is not part of this repository: tools/dlss_bridge/build.cmd.
#include "nvn/vulkan/dlss_bridge.h"

#include <nvsdk_ngx_helpers_vk.h>
#include <nvsdk_ngx_vk.h>

#include <stdio.h>
#include <string.h>

namespace {

// A project ID of this port's own (GUID-like, as NGX requires for engines without an NVIDIA application ID)
const char kProjectId[] = "6b3f1c2e-4d5a-4f7b-9c1e-2a8d7e5f0b13";

NVSDK_NGX_Parameter *g_caps = nullptr;
NVSDK_NGX_Handle *g_feature = nullptr;
NVSDK_NGX_Parameter *g_params = nullptr;
bool g_init = false;

int required_extensions(uint32_t *n_instance, const char *const **instance, uint32_t *n_device,
                        const char *const **device) {
    unsigned ni = 0, nd = 0;
    const char **ie = nullptr, **de = nullptr;
    if (NVSDK_NGX_FAILED(NVSDK_NGX_VULKAN_RequiredExtensions(&ni, &ie, &nd, &de))) return 0;
    *n_instance = ni, *instance = ie, *n_device = nd, *device = de;
    return 1;
}

int init(const wchar_t *data_path, const wchar_t *feature_path, VkInstance instance, VkPhysicalDevice physical,
         VkDevice device, PFN_vkGetInstanceProcAddr gipa, PFN_vkGetDeviceProcAddr gdpa, char *msg, uint32_t msg_size) {
    const wchar_t *paths[] = {feature_path};
    NVSDK_NGX_FeatureCommonInfo info = {};
    info.PathListInfo.Path = paths;
    info.PathListInfo.Length = feature_path ? 1 : 0;
    NVSDK_NGX_Result r = NVSDK_NGX_VULKAN_Init_with_ProjectID(kProjectId, NVSDK_NGX_ENGINE_TYPE_CUSTOM, "0.4.0", data_path,
                                                              instance, physical, device, gipa, gdpa, &info);
    if (NVSDK_NGX_FAILED(r)) {
        snprintf(msg, msg_size, "NGX init failed (0x%08x)", (unsigned)r);
        return 0;
    }
    g_init = true;
    r = NVSDK_NGX_VULKAN_GetCapabilityParameters(&g_caps);
    if (NVSDK_NGX_FAILED(r) || !g_caps) {
        snprintf(msg, msg_size, "NGX capability parameters unavailable (0x%08x)", (unsigned)r);
        return 0;
    }
    int needs_driver = 0;
    unsigned min_major = 0, min_minor = 0;
    if (NVSDK_NGX_SUCCEED(g_caps->Get(NVSDK_NGX_Parameter_SuperSampling_NeedsUpdatedDriver, &needs_driver)) && needs_driver) {
        g_caps->Get(NVSDK_NGX_Parameter_SuperSampling_MinDriverVersionMajor, &min_major);
        g_caps->Get(NVSDK_NGX_Parameter_SuperSampling_MinDriverVersionMinor, &min_minor);
        snprintf(msg, msg_size, "DLSS needs NVIDIA driver %u.%u or newer", min_major, min_minor);
        return 0;
    }
    int available = 0;
    r = g_caps->Get(NVSDK_NGX_Parameter_SuperSampling_Available, &available);
    if (NVSDK_NGX_FAILED(r) || !available) {
        int why = 0;
        g_caps->Get(NVSDK_NGX_Parameter_SuperSampling_FeatureInitResult, &why);
        snprintf(msg, msg_size, "DLSS Super Resolution unavailable on this GPU (0x%08x)", (unsigned)why);
        return 0;
    }
    snprintf(msg, msg_size, "DLSS Super Resolution available");
    return 1;
}

// (as the SDK's NGX_DLSS_GET_OPTIMAL_SETTINGS, whose header pulls in the D3D and CUDA helpers)
int optimal(uint32_t out_w, uint32_t out_h, int quality, uint32_t *render_w, uint32_t *render_h) {
    if (!g_caps) return 0;
    void *callback = nullptr;
    g_caps->Get(NVSDK_NGX_Parameter_DLSSOptimalSettingsCallback, &callback);
    if (!callback) return 0;
    g_caps->Set(NVSDK_NGX_Parameter_Width, (unsigned)out_w);
    g_caps->Set(NVSDK_NGX_Parameter_Height, (unsigned)out_h);
    g_caps->Set(NVSDK_NGX_Parameter_PerfQualityValue, quality);
    g_caps->Set(NVSDK_NGX_Parameter_RTXValue, 0);
    if (NVSDK_NGX_FAILED(((PFN_NVSDK_NGX_DLSS_GetOptimalSettingsCallback)callback)(g_caps))) return 0;
    unsigned w = 0, h = 0;
    g_caps->Get(NVSDK_NGX_Parameter_OutWidth, &w);
    g_caps->Get(NVSDK_NGX_Parameter_OutHeight, &h);
    if (!w || !h) return 0;
    *render_w = w, *render_h = h;
    return 1;
}

void release() {
    if (g_feature) NVSDK_NGX_VULKAN_ReleaseFeature(g_feature);
    g_feature = nullptr;
}

int create(VkCommandBuffer cmd, uint32_t render_w, uint32_t render_h, uint32_t out_w, uint32_t out_h, int quality, int flags) {
    if (!g_caps) return 0;
    release();
    if (!g_params && NVSDK_NGX_FAILED(NVSDK_NGX_VULKAN_AllocateParameters(&g_params))) return 0;
    NVSDK_NGX_DLSS_Create_Params create = {};
    create.Feature.InWidth = render_w;
    create.Feature.InHeight = render_h;
    create.Feature.InTargetWidth = out_w;
    create.Feature.InTargetHeight = out_h;
    create.Feature.InPerfQualityValue = (NVSDK_NGX_PerfQuality_Value)quality;
    create.InFeatureCreateFlags = flags;
    return NVSDK_NGX_SUCCEED(NGX_VULKAN_CREATE_DLSS_EXT(cmd, 1, 1, &g_feature, g_params, &create)) && g_feature;
}

NVSDK_NGX_Resource_VK resource(const KflDlssImage *image, bool write) {
    VkImageSubresourceRange range = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    if (image->format == VK_FORMAT_D16_UNORM || image->format == VK_FORMAT_D32_SFLOAT
        || image->format == VK_FORMAT_X8_D24_UNORM_PACK32)
        range.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
    else if (image->format == VK_FORMAT_D24_UNORM_S8_UINT || image->format == VK_FORMAT_D32_SFLOAT_S8_UINT)
        range.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
    return NVSDK_NGX_Create_ImageView_Resource_VK(image->view, image->image, range, image->format, image->width,
                                                  image->height, write);
}

int evaluate(VkCommandBuffer cmd, const KflDlssImage *color, const KflDlssImage *depth, const KflDlssImage *motion,
             const KflDlssImage *bias, const KflDlssImage *output, float jitter_x, float jitter_y, float mv_scale_x,
             float mv_scale_y, int reset) {
    if (!g_feature || !g_params) return 0;
    NVSDK_NGX_Resource_VK in_color = resource(color, false), in_depth = resource(depth, false),
                          in_motion = resource(motion, false), out = resource(output, true);
    NVSDK_NGX_Resource_VK in_bias = {};
    NVSDK_NGX_VK_DLSS_Eval_Params eval = {};
    if (bias) {
        in_bias = resource(bias, false);
        eval.pInBiasCurrentColorMask = &in_bias;
    }
    eval.Feature.pInColor = &in_color;
    eval.Feature.pInOutput = &out;
    eval.pInDepth = &in_depth;
    eval.pInMotionVectors = &in_motion;
    eval.InJitterOffsetX = jitter_x;
    eval.InJitterOffsetY = jitter_y;
    eval.InRenderSubrectDimensions = {color->width, color->height};
    eval.InReset = reset;
    eval.InMVScaleX = mv_scale_x;
    eval.InMVScaleY = mv_scale_y;
    return NVSDK_NGX_SUCCEED(NGX_VULKAN_EVALUATE_DLSS_EXT(cmd, g_feature, g_params, &eval));
}

void shutdown(VkDevice device) {
    release();
    if (g_params) NVSDK_NGX_VULKAN_DestroyParameters(g_params);
    if (g_caps) NVSDK_NGX_VULKAN_DestroyParameters(g_caps);
    g_params = g_caps = nullptr;
    if (g_init) NVSDK_NGX_VULKAN_Shutdown1(device);
    g_init = false;
}

const KflDlssApi kApi = {KFL_DLSS_ABI, required_extensions, init, optimal, create, evaluate, release, shutdown};

}  // namespace

extern "C" __declspec(dllexport) const KflDlssApi *kfl_dlss_api(void) { return &kApi; }
