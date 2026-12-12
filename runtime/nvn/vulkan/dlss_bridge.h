// NVIDIA DLSS Super Resolution through kfl_dlss.dll (tools/dlss_bridge): the one module that links NVIDIA's NGX SDK.
// The SDK's library is built for MSVC and the runtime with MinGW clang, so the runtime only loads this DLL (when it
// sits next to the executable, with NVIDIA's nvngx_dlss.dll) and calls it through this table: plain C, Vulkan handles.
// Neither the SDK nor its DLL is part of the repository (its licence restricts redistribution): docs/dlss.md.
#pragma once
#include <stdint.h>
#include <wchar.h>
#include <vulkan/vulkan.h>

#define KFL_DLSS_ABI 2  // (2: evaluate's bias mask)
#define KFL_DLSS_EXPORT "kfl_dlss_api"

// NGX's quality values (NVSDK_NGX_PerfQuality_Value)
enum { KFL_DLSS_PERFORMANCE = 0, KFL_DLSS_BALANCED = 1, KFL_DLSS_QUALITY = 2, KFL_DLSS_ULTRA_PERFORMANCE = 3,
       KFL_DLSS_DLAA = 5 };
// create flags (NVSDK_NGX_DLSS_Feature_Flags)
enum { KFL_DLSS_HDR = 1 << 0, KFL_DLSS_MV_LOW_RES = 1 << 1, KFL_DLSS_MV_JITTERED = 1 << 2,
       KFL_DLSS_DEPTH_INVERTED = 1 << 3, KFL_DLSS_AUTO_EXPOSURE = 1 << 6 };

// An image the evaluation reads or writes, in GENERAL layout (the caller's barriers before and after)
typedef struct {
    VkImage image;
    VkImageView view;
    VkFormat format;
    uint32_t width, height;
} KflDlssImage;

typedef struct KflDlssApi {
    uint32_t abi;  // KFL_DLSS_ABI
    // Before vkCreateInstance / vkCreateDevice: the extensions NGX needs. The arrays stay valid while the DLL is loaded.
    int (*required_extensions)(uint32_t *n_instance, const char *const **instance, uint32_t *n_device,
                               const char *const **device);
    // After vkCreateDevice. data_path: a writable folder (NGX's logs); feature_path: the folder of nvngx_dlss.dll.
    // Returns 1 when DLSS Super Resolution can run on this GPU and driver, 0 with msg saying why not.
    int (*init)(const wchar_t *data_path, const wchar_t *feature_path, VkInstance instance, VkPhysicalDevice physical,
                VkDevice device, PFN_vkGetInstanceProcAddr gipa, PFN_vkGetDeviceProcAddr gdpa, char *msg, uint32_t msg_size);
    // The render size DLSS wants for an output size and quality (KFL_DLSS_*). Returns 1 on success.
    int (*optimal)(uint32_t out_w, uint32_t out_h, int quality, uint32_t *render_w, uint32_t *render_h);
    // (Re)creates the feature for these sizes. Records into cmd. Returns 1 on success.
    int (*create)(VkCommandBuffer cmd, uint32_t render_w, uint32_t render_h, uint32_t out_w, uint32_t out_h, int quality,
                  int flags);
    // Upscales color (render size) into output (output size). jitter: the sub-pixel offset of this frame's projection,
    // in render pixels; motion: render-size motion vectors in pixels (times mv_scale), current to previous position.
    // reset: the history is not valid (a cut). bias (or NULL): R8, 1 where DLSS keeps this frame's colour
    // (the HUD or changed dynamic illumination).
    // Returns 1 on success.
    int (*evaluate)(VkCommandBuffer cmd, const KflDlssImage *color, const KflDlssImage *depth, const KflDlssImage *motion,
                    const KflDlssImage *bias, const KflDlssImage *output, float jitter_x, float jitter_y, float mv_scale_x,
                    float mv_scale_y, int reset);
    void (*release)(void);           // the feature (after the GPU is done with it)
    void (*shutdown)(VkDevice dev);  // NGX, before vkDestroyDevice
} KflDlssApi;

typedef const KflDlssApi *(*PFN_kfl_dlss_api)(void);
