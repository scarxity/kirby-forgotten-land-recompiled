#include "rt_capture.h"

bool vk_rt_capture_init(VkRtCaptureDevice *capture_device, VkPhysicalDevice physical,
                        VkDevice device, VmaAllocator allocator) {
    *capture_device = (VkRtCaptureDevice){0};
    VkPhysicalDeviceTransformFeedbackPropertiesEXT feedback = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TRANSFORM_FEEDBACK_PROPERTIES_EXT,
    };
    VkPhysicalDeviceProperties2 properties = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &feedback,
    };
    vkGetPhysicalDeviceProperties2(physical, &properties);
    if (!feedback.maxTransformFeedbackStreams || !feedback.maxTransformFeedbackBuffers
        || feedback.maxTransformFeedbackStreamDataSize < VK_RT_CAPTURE_STRIDE
        || feedback.maxTransformFeedbackBufferDataSize < VK_RT_CAPTURE_STRIDE
        || feedback.maxTransformFeedbackBufferDataStride < VK_RT_CAPTURE_STRIDE
        || feedback.maxTransformFeedbackBufferSize < 3 * VK_RT_CAPTURE_STRIDE) return false;

    VkRtCaptureDevice capture = {
        .allocator = allocator,
        .device = device,
        .max_size = feedback.maxTransformFeedbackBufferSize,
        .bind = (PFN_vkCmdBindTransformFeedbackBuffersEXT)
            vkGetDeviceProcAddr(device, "vkCmdBindTransformFeedbackBuffersEXT"),
        .begin = (PFN_vkCmdBeginTransformFeedbackEXT)
            vkGetDeviceProcAddr(device, "vkCmdBeginTransformFeedbackEXT"),
        .end = (PFN_vkCmdEndTransformFeedbackEXT)
            vkGetDeviceProcAddr(device, "vkCmdEndTransformFeedbackEXT"),
    };
    if (!capture.bind || !capture.begin || !capture.end) return false;
    *capture_device = capture;
    return true;
}

VkResult vk_rt_capture_create(const VkRtCaptureDevice *device, uint32_t capacity_vertices, VkRtCapture *capture) {
    if (!device->device) return VK_ERROR_FEATURE_NOT_PRESENT;
    VkDeviceSize size = (VkDeviceSize)capacity_vertices * VK_RT_CAPTURE_STRIDE;
    if (capture->buffer || capacity_vertices < 3 || size > device->max_size)
        return VK_ERROR_INITIALIZATION_FAILED;

    VkBufferCreateInfo info = {
        .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = size,
        // (storage: the shadow-map pass reads a hit triangle's corners for the raster depth bias's slope; vertex: DLSS's
        // object motion draws the captured triangles again. AS-build input only where acceleration structures are on)
        .usage = VK_BUFFER_USAGE_TRANSFORM_FEEDBACK_BUFFER_BIT_EXT | VK_BUFFER_USAGE_TRANSFER_DST_BIT
                 | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT
                 | (device->as_input ? VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR : 0),
        .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
    };
    VmaAllocationCreateInfo memory = { .usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE };
    VkRtCapture result_capture = { .capacity = capacity_vertices };
    VkResult result = vmaCreateBuffer(device->allocator, &info, &memory, &result_capture.buffer,
                                     &result_capture.allocation, NULL);
    if (result != VK_SUCCESS) return result;

    VkBufferDeviceAddressInfo address = {
        .sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO, .buffer = result_capture.buffer,
    };
    result_capture.address = vkGetBufferDeviceAddress(device->device, &address);
    if (!result_capture.address) {
        vk_rt_capture_destroy(device, &result_capture);
        return VK_ERROR_INITIALIZATION_FAILED;
    }
    *capture = result_capture;
    return VK_SUCCESS;
}

void vk_rt_capture_destroy(const VkRtCaptureDevice *device, VkRtCapture *capture) {
    if (capture->buffer) vmaDestroyBuffer(device->allocator, capture->buffer, capture->allocation);
    *capture = (VkRtCapture){0};
}

void vk_rt_capture_clear(VkCommandBuffer command, VkRtCapture *capture) {
    if (!capture->buffer) return;
    capture->vertices = 0;
    // At least the X component of every unwritten vertex must be NaN for the AS builder to ignore it.
    vkCmdFillBuffer(command, capture->buffer, 0, VK_WHOLE_SIZE, 0x7fc00000u);
    VkBufferMemoryBarrier2 barrier = {
        .sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2,
        .srcStageMask = VK_PIPELINE_STAGE_2_CLEAR_BIT, .srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT,
        .dstStageMask = VK_PIPELINE_STAGE_2_TRANSFORM_FEEDBACK_BIT_EXT,
        .dstAccessMask = VK_ACCESS_2_TRANSFORM_FEEDBACK_WRITE_BIT_EXT,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .buffer = capture->buffer, .size = VK_WHOLE_SIZE,
    };
    VkDependencyInfo dependency = {
        .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .bufferMemoryBarrierCount = 1,
        .pBufferMemoryBarriers = &barrier,
    };
    vkCmdPipelineBarrier2(command, &dependency);
}

bool vk_rt_capture_reserve(VkRtCapture *capture, uint32_t vertex_count, uint32_t instances,
                           VkDeviceSize *offset, VkDeviceSize *size) {
    if (!capture->buffer || vertex_count < 3 || vertex_count % 3 || !instances) return false;
    uint64_t count = (uint64_t)vertex_count * instances;
    if (count > capture->capacity - capture->vertices) return false;
    *offset = (VkDeviceSize)capture->vertices * VK_RT_CAPTURE_STRIDE;
    *size = (VkDeviceSize)count * VK_RT_CAPTURE_STRIDE;
    capture->vertices += (uint32_t)count;
    return true;
}
