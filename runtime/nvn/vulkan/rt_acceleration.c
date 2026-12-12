#include "rt_acceleration.h"

#include <stdlib.h>
#include <string.h>

bool vk_rt_acceleration_init(VkRtAccelerationDevice *rt, VkPhysicalDevice physical,
                             VkDevice device, VmaAllocator allocator) {
    *rt = (VkRtAccelerationDevice){0};
    VkPhysicalDeviceAccelerationStructurePropertiesKHR limits = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_PROPERTIES_KHR,
    };
    VkPhysicalDeviceProperties2 properties = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2,
        .pNext = &limits,
    };
    VkFormatProperties format;
    vkGetPhysicalDeviceProperties2(physical, &properties);
    vkGetPhysicalDeviceFormatProperties(physical, VK_FORMAT_R32G32B32_SFLOAT, &format);
    if (!(format.bufferFeatures & VK_FORMAT_FEATURE_ACCELERATION_STRUCTURE_VERTEX_BUFFER_BIT_KHR)
        || !limits.maxGeometryCount || !limits.maxPrimitiveCount || !limits.maxInstanceCount
        || !limits.minAccelerationStructureScratchOffsetAlignment)
        return false;

    VkRtAccelerationDevice context = {
        .device = device,
        .allocator = allocator,
        .scratch_alignment = limits.minAccelerationStructureScratchOffsetAlignment,
        .max_primitive_count = limits.maxPrimitiveCount,
        .max_instance_count = limits.maxInstanceCount,
        .create = (PFN_vkCreateAccelerationStructureKHR)
            vkGetDeviceProcAddr(device, "vkCreateAccelerationStructureKHR"),
        .destroy = (PFN_vkDestroyAccelerationStructureKHR)
            vkGetDeviceProcAddr(device, "vkDestroyAccelerationStructureKHR"),
        .build_sizes = (PFN_vkGetAccelerationStructureBuildSizesKHR)
            vkGetDeviceProcAddr(device, "vkGetAccelerationStructureBuildSizesKHR"),
        .device_address = (PFN_vkGetAccelerationStructureDeviceAddressKHR)
            vkGetDeviceProcAddr(device, "vkGetAccelerationStructureDeviceAddressKHR"),
        .cmd_build = (PFN_vkCmdBuildAccelerationStructuresKHR)
            vkGetDeviceProcAddr(device, "vkCmdBuildAccelerationStructuresKHR"),
    };
    if (!context.create || !context.destroy || !context.build_sizes
        || !context.device_address || !context.cmd_build)
        return false;
    *rt = context;
    return true;
}

void vk_rt_destroy_buffer(const VkRtAccelerationDevice *rt, VkRtBuffer *buffer) {
    if (buffer->buffer) vmaDestroyBuffer(rt->allocator, buffer->buffer, buffer->allocation);
    *buffer = (VkRtBuffer){0};
}

void vk_rt_destroy_acceleration(const VkRtAccelerationDevice *rt, VkRtAcceleration *accel) {
    if (accel->handle) rt->destroy(rt->device, accel->handle, NULL);
    vk_rt_destroy_buffer(rt, &accel->storage);
    vk_rt_destroy_buffer(rt, &accel->scratch);
    *accel = (VkRtAcceleration){0};
}

void vk_rt_release_acceleration(const VkRtAccelerationDevice *rt, VkRtAcceleration *accel) {
    if (accel->handle) rt->destroy(rt->device, accel->handle, NULL);
    accel->handle = VK_NULL_HANDLE;
    accel->address = 0;
}

static VkResult create_buffer(const VkRtAccelerationDevice *rt, VkDeviceSize size, VkBufferUsageFlags usage,
                              VmaAllocationCreateFlags flags, VkRtBuffer *out, VmaAllocationInfo *mapped) {
    VkBufferCreateInfo info = {
        .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
        .size = size,
        .usage = usage | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
        .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
    };
    VmaAllocationCreateInfo allocation = {
        .flags = flags,
        .usage = flags ? VMA_MEMORY_USAGE_AUTO : VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE,
    };
    VkResult result = vmaCreateBuffer(rt->allocator, &info, &allocation, &out->buffer, &out->allocation, mapped);
    if (result != VK_SUCCESS) return result;
    out->size = size;
    VkBufferDeviceAddressInfo address = {
        .sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO,
        .buffer = out->buffer,
    };
    out->address = vkGetBufferDeviceAddress(rt->device, &address);
    if (out->address) return VK_SUCCESS;
    vk_rt_destroy_buffer(rt, out);
    return VK_ERROR_INITIALIZATION_FAILED;
}

VkResult vk_rt_upload_build_input(const VkRtAccelerationDevice *rt, const void *data, size_t size,
                                 VkRtBuffer *out) {
    if (!rt->device) return VK_ERROR_FEATURE_NOT_PRESENT;
    if (!data || !size || out->buffer) return VK_ERROR_INITIALIZATION_FAILED;
    if (size > SIZE_MAX - 15) return VK_ERROR_OUT_OF_HOST_MEMORY;
    VkRtBuffer buffer = {0};
    VmaAllocationInfo mapped;
    VkResult result = create_buffer(rt, size + 15, VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR,
                                    VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT
                                    | VMA_ALLOCATION_CREATE_MAPPED_BIT, &buffer, &mapped);
    if (result != VK_SUCCESS) return result;
    if (!mapped.pMappedData) {
        vk_rt_destroy_buffer(rt, &buffer);
        return VK_ERROR_INITIALIZATION_FAILED;
    }
    // The buffer's base address may not meet the 16-byte alignment required by TLAS instances.
    size_t offset = (16 - buffer.address % 16) % 16;
    memcpy((char *)mapped.pMappedData + offset, data, size);
    result = vmaFlushAllocation(rt->allocator, buffer.allocation, offset, size);
    if (result != VK_SUCCESS) {
        vk_rt_destroy_buffer(rt, &buffer);
        return result;
    }
    buffer.address += offset;
    *out = buffer;
    return VK_SUCCESS;
}

VkResult vk_rt_create_host_buffer(const VkRtAccelerationDevice *rt, VkDeviceSize size, VkBufferUsageFlags usage,
                                  VkRtBuffer *out, void **mapped) {
    if (!rt->device) return VK_ERROR_FEATURE_NOT_PRESENT;
    if (!size || out->buffer) return VK_ERROR_INITIALIZATION_FAILED;
    VmaAllocationInfo info;
    VkResult result = create_buffer(rt, size, usage, VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT
                                    | VMA_ALLOCATION_CREATE_MAPPED_BIT, out, &info);
    if (result != VK_SUCCESS) return result;
    if (!info.pMappedData) {
        vk_rt_destroy_buffer(rt, out);
        return VK_ERROR_INITIALIZATION_FAILED;
    }
    *mapped = info.pMappedData;
    return VK_SUCCESS;
}

// counts[i]: the primitives of geometries[i]
static VkResult build_acceleration(const VkRtAccelerationDevice *rt, VkCommandBuffer command,
                                   VkAccelerationStructureTypeKHR type,
                                   const VkAccelerationStructureGeometryKHR *geometries,
                                   const uint32_t *counts, uint32_t geometry_count,
                                   VkBuildAccelerationStructureFlagsKHR flags, VkRtAcceleration *out) {
    if (!command || out->handle || !geometry_count) return VK_ERROR_INITIALIZATION_FAILED;
    VkAccelerationStructureBuildGeometryInfoKHR build = {
        .sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR,
        .type = type,
        .flags = flags,
        .mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR,
        .geometryCount = geometry_count,
        .pGeometries = geometries,
    };
    VkAccelerationStructureBuildSizesInfoKHR sizes = {
        .sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR,
    };
    rt->build_sizes(rt->device, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &build, counts, &sizes);
    VkAccelerationStructureBuildRangeInfoKHR *ranges = calloc(geometry_count, sizeof *ranges);
    if (!ranges) return VK_ERROR_OUT_OF_HOST_MEMORY;
    for (uint32_t i = 0; i < geometry_count; ++i) ranges[i].primitiveCount = counts[i];

    // A released structure's buffers are kept while they are big enough (a quarter more when made): a structure rebuilt
    // every frame allocates no memory once its size settles.
    VkRtAcceleration accel = *out;
    VkResult result = VK_SUCCESS;
    if (accel.storage.buffer && accel.storage.size < sizes.accelerationStructureSize) vk_rt_destroy_buffer(rt, &accel.storage);
    if (!accel.storage.buffer)
        result = create_buffer(rt, sizes.accelerationStructureSize + sizes.accelerationStructureSize / 4,
                               VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR, 0, &accel.storage, NULL);
    if (result != VK_SUCCESS) goto fail;
    VkAccelerationStructureCreateInfoKHR create = {
        .sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR,
        .buffer = accel.storage.buffer,
        .size = sizes.accelerationStructureSize,
        .type = type,
    };
    result = rt->create(rt->device, &create, NULL, &accel.handle);
    if (result != VK_SUCCESS) goto fail;
    VkAccelerationStructureDeviceAddressInfoKHR address = {
        .sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR,
        .accelerationStructure = accel.handle,
    };
    accel.address = rt->device_address(rt->device, &address);
    if (!accel.address) {
        result = VK_ERROR_INITIALIZATION_FAILED;
        goto fail;
    }

    VkDeviceSize padding = rt->scratch_alignment - 1;
    if (sizes.buildScratchSize > UINT64_MAX - padding) {
        result = VK_ERROR_OUT_OF_DEVICE_MEMORY;
        goto fail;
    }
    if (sizes.buildScratchSize) {
        VkDeviceSize need = sizes.buildScratchSize + padding;
        if (accel.scratch.buffer && accel.scratch.size < need) vk_rt_destroy_buffer(rt, &accel.scratch);
        if (!accel.scratch.buffer)
            result = create_buffer(rt, need + need / 4, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, 0, &accel.scratch, NULL);
        if (result != VK_SUCCESS) goto fail;
        build.scratchData.deviceAddress = (accel.scratch.address + padding) & ~padding;
    }
    build.dstAccelerationStructure = accel.handle;

    VkMemoryBarrier2 inputs = {
        .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2,
        .srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT | VK_PIPELINE_STAGE_2_HOST_BIT,
        .srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT | VK_ACCESS_2_HOST_WRITE_BIT,
        .dstStageMask = VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,
        .dstAccessMask = VK_ACCESS_2_SHADER_READ_BIT | VK_ACCESS_2_ACCELERATION_STRUCTURE_READ_BIT_KHR,
    };
    VkDependencyInfo dependency = {
        .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
        .memoryBarrierCount = 1,
        .pMemoryBarriers = &inputs,
    };
    vkCmdPipelineBarrier2(command, &dependency);
    const VkAccelerationStructureBuildRangeInfoKHR *build_ranges = ranges;
    rt->cmd_build(command, 1, &build, &build_ranges);
    free(ranges);

    // A TLAS can be queried by fragment or compute shaders later in this command buffer.
    // For BLAS a subsequent call inserts the input dependency above before the TLAS build.
    if (type == VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR) {
        VkMemoryBarrier2 queries = {
            .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2,
            .srcStageMask = VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,
            .srcAccessMask = VK_ACCESS_2_ACCELERATION_STRUCTURE_WRITE_BIT_KHR,
            .dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
            .dstAccessMask = VK_ACCESS_2_ACCELERATION_STRUCTURE_READ_BIT_KHR,
        };
        dependency.pMemoryBarriers = &queries;
        vkCmdPipelineBarrier2(command, &dependency);
    }
    *out = accel;
    return VK_SUCCESS;

fail:
    free(ranges);
    vk_rt_destroy_acceleration(rt, &accel);
    *out = accel;
    return result;
}

static bool triangle_geometry(const VkRtAccelerationDevice *rt, const VkRtTriangles *triangles,
                              VkAccelerationStructureGeometryKHR *geometry, uint32_t *primitives) {
    if (!triangles->vertices || triangles->vertices % 4 || !triangles->vertex_count
        || triangles->vertex_stride < 3 * sizeof(float) || triangles->vertex_stride % 4)
        return false;
    uint32_t elements = triangles->vertex_count;
    if (triangles->index_type == VK_INDEX_TYPE_NONE_KHR) {
        if (triangles->indices || triangles->index_count) return false;
    } else {
        unsigned alignment;
        switch (triangles->index_type) {
        case VK_INDEX_TYPE_UINT16: alignment = 2; break;
        case VK_INDEX_TYPE_UINT32: alignment = 4; break;
        default: return false;
        }
        if (!triangles->indices || triangles->indices % alignment) return false;
        elements = triangles->index_count;
    }
    if (!elements || elements % 3 || elements / 3 > rt->max_primitive_count) return false;

    *geometry = (VkAccelerationStructureGeometryKHR){
        .sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR,
        .geometryType = VK_GEOMETRY_TYPE_TRIANGLES_KHR,
        .geometry.triangles = {
            .sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR,
            .vertexFormat = VK_FORMAT_R32G32B32_SFLOAT,
            .vertexData.deviceAddress = triangles->vertices,
            .vertexStride = triangles->vertex_stride,
            .maxVertex = triangles->vertex_count - 1,
            .indexType = triangles->index_type,
            .indexData.deviceAddress = triangles->indices,
        },
        .flags = VK_GEOMETRY_OPAQUE_BIT_KHR,
    };
    *primitives = elements / 3;
    return true;
}

VkResult vk_rt_build_blas(const VkRtAccelerationDevice *rt, VkCommandBuffer command,
                          const VkRtTriangles *triangles, VkRtAcceleration *out) {
    return vk_rt_build_blas_list(rt, command, triangles, 1, false, out);
}

VkResult vk_rt_build_blas_list(const VkRtAccelerationDevice *rt, VkCommandBuffer command,
                               const VkRtTriangles *triangles, uint32_t count, bool fast_build, VkRtAcceleration *out) {
    if (!rt->device) return VK_ERROR_FEATURE_NOT_PRESENT;
    if (!triangles || !count) return VK_ERROR_INITIALIZATION_FAILED;
    VkAccelerationStructureGeometryKHR *geometries = calloc(count, sizeof *geometries);
    uint32_t *primitives = calloc(count, sizeof *primitives);
    VkResult result = geometries && primitives ? VK_SUCCESS : VK_ERROR_OUT_OF_HOST_MEMORY;
    uint64_t total = 0;
    for (uint32_t i = 0; i < count && result == VK_SUCCESS; ++i) {
        if (!triangle_geometry(rt, &triangles[i], &geometries[i], &primitives[i])) result = VK_ERROR_INITIALIZATION_FAILED;
        total += primitives[i];
    }
    if (result == VK_SUCCESS && total > rt->max_primitive_count) result = VK_ERROR_INITIALIZATION_FAILED;
    if (result == VK_SUCCESS)
        result = build_acceleration(rt, command, VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR, geometries, primitives,
                                    count, fast_build ? VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_BUILD_BIT_KHR
                                                      : VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR, out);
    free(primitives);
    free(geometries);
    return result;
}

VkResult vk_rt_build_tlas(const VkRtAccelerationDevice *rt, VkCommandBuffer command,
                          VkDeviceAddress instances, uint32_t instance_count, VkRtAcceleration *out) {
    if (!rt->device) return VK_ERROR_FEATURE_NOT_PRESENT;
    if (!instances || instances % 16 || !instance_count || instance_count > rt->max_instance_count)
        return VK_ERROR_INITIALIZATION_FAILED;
    VkAccelerationStructureGeometryKHR geometry = {
        .sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR,
        .geometryType = VK_GEOMETRY_TYPE_INSTANCES_KHR,
        .geometry.instances = {
            .sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_INSTANCES_DATA_KHR,
            .data.deviceAddress = instances,
        },
    };
    return build_acceleration(rt, command, VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR, &geometry,
                              &instance_count, 1, VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR, out);
}
