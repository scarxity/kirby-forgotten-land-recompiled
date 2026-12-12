#pragma once
#include <vulkan/vulkan.h>
#include <stddef.h>
#include <stdbool.h>
#include <stdint.h>
#include "rt_acceleration.h"

typedef struct {
    VkDescriptorSetLayout descriptors;
    VkPipelineLayout layout;
    VkPipeline pipeline;
    VmaAllocator allocator;
    VkRtBuffer history;
    bool history_initialized;
} VkRtLightResolve;

VkResult vk_rt_light_resolve_create(VkDevice device, VmaAllocator allocator, VkRtLightResolve *pass, char *error, size_t size);
void vk_rt_light_resolve_destroy(VkDevice device, VkRtLightResolve *pass);
void vk_rt_light_resolve_record(VkDevice device, VkCommandBuffer command, VkRtLightResolve *pass,
                                 VkDescriptorSet set, VkDescriptorBufferInfo moments,
                                 VkDescriptorBufferInfo lights, unsigned count);
void vk_rt_light_resolve_record_frame(VkDevice device, VkCommandBuffer command, VkRtLightResolve *pass,
                                     VkDescriptorSet set, VkDescriptorBufferInfo moments,
                                     VkDescriptorBufferInfo lights, VkDescriptorBufferInfo families,
                                     unsigned count, uint32_t frame, float dt, bool stabilize_fire);
