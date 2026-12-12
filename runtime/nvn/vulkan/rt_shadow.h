#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __ANDROID__
#include <volk.h>
#else
#include <vulkan/vulkan.h>
#endif

enum { VK_RT_SHADOW_EXTENSION_COUNT = 3, VK_RT_SHADOW_GROUP_SIZE = 64 };
extern const char *const vk_rt_shadow_extensions[VK_RT_SHADOW_EXTENSION_COUNT];

// Requires a Vulkan 1.2 device with buffer device addresses and the ray-query features.
VkResult vk_rt_shadow_supported(VkPhysicalDevice physical, bool *supported);

typedef struct {
    float origin_tmin[4];
    float direction_tmax[4];
} VkRtShadowRay;

typedef struct {
    VkDescriptorSetLayout descriptors;
    VkPipelineLayout layout;
    VkPipeline pipeline;
    uint32_t max_ray_count;
    VkDeviceSize buffer_alignment;
} VkRtShadowPass;

// Compile the ray-query shader and create the pipeline. Compiler errors go to diagnostics if supplied.
VkResult vk_rt_shadow_create(VkPhysicalDevice physical, VkDevice device, VkPipelineCache cache,
                            VkRtShadowPass *pass, char *diagnostics, size_t diagnostics_size);
void vk_rt_shadow_destroy(VkDevice device, VkRtShadowPass *pass);

// The descriptor set is allocated from pass->descriptors and may be updated only while it is idle.
// The caller orders input writes / TLAS builds before dispatch and subsequent result reads after it.
VkResult vk_rt_shadow_record(VkDevice device, VkCommandBuffer command, const VkRtShadowPass *pass,
                            VkDescriptorSet set, VkAccelerationStructureKHR scene,
                            VkDescriptorBufferInfo rays, VkDescriptorBufferInfo visibility, uint32_t count);
