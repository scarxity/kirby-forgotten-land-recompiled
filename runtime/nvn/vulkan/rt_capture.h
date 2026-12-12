#pragma once

#include "rt_acceleration.h"

enum { VK_RT_CAPTURE_STRIDE = 16 };

typedef struct {
    VmaAllocator allocator;
    VkDevice device;
    VkDeviceSize max_size;
    PFN_vkCmdBindTransformFeedbackBuffersEXT bind;
    PFN_vkCmdBeginTransformFeedbackEXT begin;
    PFN_vkCmdEndTransformFeedbackEXT end;
    bool as_input;  // the captures feed acceleration-structure builds (the device has them on: set it after init)
} VkRtCaptureDevice;

typedef struct {
    VkBuffer buffer;
    VmaAllocation allocation;
    VkDeviceAddress address;
    uint32_t capacity;
    uint32_t vertices;
} VkRtCapture;

// Requires the transformFeedback and bufferDeviceAddress features and a BDA-enabled allocator.
bool vk_rt_capture_init(VkRtCaptureDevice *capture_device, VkPhysicalDevice physical,
                        VkDevice device, VmaAllocator allocator);
VkResult vk_rt_capture_create(const VkRtCaptureDevice *device, uint32_t capacity_vertices, VkRtCapture *capture);
void vk_rt_capture_destroy(const VkRtCaptureDevice *device, VkRtCapture *capture);

// Record before rendering, after any previous use of this capture buffer is complete.
void vk_rt_capture_clear(VkCommandBuffer command, VkRtCapture *capture);

// Reserve a disjoint, aligned interval for one triangle-list draw with primitive restart off.
// The count is an upper bound because drivers may omit degenerate primitives. Remaining slots
// stay marked inactive by clear(). Only bind the returned offset and size during this draw.
bool vk_rt_capture_reserve(VkRtCapture *capture, uint32_t vertex_count, uint32_t instances,
                           VkDeviceSize *offset, VkDeviceSize *size);
