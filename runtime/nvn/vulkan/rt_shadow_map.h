#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __ANDROID__
#include <volk.h>
#else
#include <vulkan/vulkan.h>
#endif

typedef struct {
    VkDescriptorSetLayout descriptors;
    VkPipelineLayout layout;
    VkPipeline pipeline;
} VkRtShadowMapPass;

// Captured casters are split by what the rasterizer keeps of them, so that one ray flag (cull back-facing) gives
// the same triangles as the draw's cull mode. Each group is one BLAS instance:
//   TWO_SIDED  no culling
//   KEEP_CCW   only triangles counter-clockwise in NDC (x right, y up), seen along +z
//   KEEP_CW    only clockwise ones
// NONE: the draw culls front and back, nothing is drawn.
typedef enum {
    VK_RT_CASTER_TWO_SIDED, VK_RT_CASTER_KEEP_CCW, VK_RT_CASTER_KEEP_CW, VK_RT_CASTER_GROUPS,
    VK_RT_CASTER_NONE = VK_RT_CASTER_GROUPS,
} VkRtCasterGroup;

// The group of a draw from its raster state. negative_height: the viewport's height is negative (y up in NDC).
VkRtCasterGroup vk_rt_caster_group(VkCullModeFlags cull, VkFrontFace front, bool negative_height);
// The instance flags that make the group's kept triangles front-facing for rays along +z.
VkGeometryInstanceFlagsKHR vk_rt_caster_instance_flags(VkRtCasterGroup group);

// One captured draw: binding 1 holds these, the casters of a group together; the group's instance carries the index
// of its first one as its custom index, and a hit's geometry index is the draw within the group. The depth bias is
// the draw's raster one (vkCmdSetDepthBias), never less than the rasterizer applies: Vulkan leaves its step r and its
// slope estimate to the implementation, so the pass takes the largest allowed (r = 2 x 2^-n: NVIDIA uses 2^-15 for
// D16, tools/test_rt_facing.c) and the slope's length. A hit on the surface the rasterizer drew keeps raster depth.
typedef struct {
    uint32_t first_vertex;  // the draw's first vertex in the capture buffer (binding 2: vec4 positions)
    float slope;            // depthBiasSlopeFactor, 0 with depth bias off
    float constant;         // depthBiasConstantFactor times r (depth units): VK_RT_DEPTH_BIAS_STEP_D16 for D16
    float clamp;            // depthBiasClamp
} VkRtShadowCaster;
#define VK_RT_DEPTH_BIAS_STEP_D16 (2.0f / 65535.0f)

// Requires a graphics queue, Vulkan 1.3 dynamic rendering and synchronization2, and KHR ray queries.
// The depth format must be that of the shadow target, with no stencil aspect.
VkResult vk_rt_shadow_map_create(VkDevice device, VkPipelineCache cache, VkFormat depth_format,
                                 VkRtShadowMapPass *pass, char *diagnostics, size_t diagnostics_size);
void vk_rt_shadow_map_destroy(VkDevice device, VkRtShadowMapPass *pass);

// Merge nearest ray hits into an existing raster depth attachment via a LESS depth test. Keeping existing
// depth preserves rasterized alpha-cutout casters. The caller supplies the depth view in GENERAL layout,
// a set allocated from pass->descriptors and idle through the update, and a TLAS ready for fragment reads.
// casters: VkRtShadowCaster[]; positions: the vec4 positions the casters' first_vertex index (both storage buffers).
// Each triangle lies in the same post-divide Vulkan NDC as the raster pass (XY in [-1,1], depth in [0,1]).
// bounds covers the original viewport and must fit the image. flip_y reflects a negative-height viewport.
// depth_bias is added to every hit on top of the caster's own bias (so a hit that equals raster depth keeps it).
// Record outside rendering. Pipeline, descriptors and dynamic graphics state must be rebound afterwards.
VkResult vk_rt_shadow_map_record(VkDevice device, VkCommandBuffer command, const VkRtShadowMapPass *pass,
                                 VkDescriptorSet set, VkAccelerationStructureKHR scene,
                                 VkDescriptorBufferInfo casters, VkDescriptorBufferInfo positions,
                                 VkImageView depth_view, VkRect2D bounds, bool flip_y, float depth_bias);
