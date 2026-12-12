#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __ANDROID__
#include <volk.h>
#else
#include <vulkan/vulkan.h>
#endif
#if __has_include(<vma/vk_mem_alloc.h>)
#include <vma/vk_mem_alloc.h>
#else
#include <vk_mem_alloc.h>
#endif

typedef struct {
    VkDevice device;
    VmaAllocator allocator;
    uint32_t scratch_alignment;
    uint64_t max_primitive_count;
    uint64_t max_instance_count;
    PFN_vkCreateAccelerationStructureKHR create;
    PFN_vkDestroyAccelerationStructureKHR destroy;
    PFN_vkGetAccelerationStructureBuildSizesKHR build_sizes;
    PFN_vkGetAccelerationStructureDeviceAddressKHR device_address;
    PFN_vkCmdBuildAccelerationStructuresKHR cmd_build;
} VkRtAccelerationDevice;

typedef struct {
    VkBuffer buffer;
    VmaAllocation allocation;
    VkDeviceAddress address;
    VkDeviceSize size;  // (as made)
} VkRtBuffer;

typedef struct {
    VkAccelerationStructureKHR handle;
    VkDeviceAddress address;
    VkRtBuffer storage;
    VkRtBuffer scratch;
} VkRtAcceleration;

// Positions are float32 xyz at the start of each vertex stride. Indexed geometry uses UINT16
// or UINT32 and triangle lists. For unindexed geometry use VK_INDEX_TYPE_NONE_KHR and zero indices.
typedef struct {
    VkDeviceAddress vertices, indices;
    uint32_t vertex_count, vertex_stride, index_count;
    VkIndexType index_type;
} VkRtTriangles;

// The device must already have accelerationStructure, bufferDeviceAddress and synchronization2
// enabled. The VMA allocator must have VMA_ALLOCATOR_CREATE_BUFFER_DEVICE_ADDRESS_BIT.
bool vk_rt_acceleration_init(VkRtAccelerationDevice *rt, VkPhysicalDevice physical,
                             VkDevice device, VmaAllocator allocator);

// Supply an empty or released output. Record on a compute-capable queue outside rendering. Input buffers
// need device addresses and AS-build-input usage, and must stay alive until the build completes.
// Builds order earlier writes in the same queue before input reads. Cross-queue input writes
// require a semaphore and any needed ownership transfer.
VkResult vk_rt_build_blas(const VkRtAccelerationDevice *rt, VkCommandBuffer command,
                          const VkRtTriangles *triangles, VkRtAcceleration *out);
// One BLAS of several geometries. In a ray query, triangles[i] is rayQueryGetIntersectionGeometryIndexEXT() == i,
// and each geometry numbers its primitives from 0. fast_build: geometry rebuilt every frame (captured casters).
VkResult vk_rt_build_blas_list(const VkRtAccelerationDevice *rt, VkCommandBuffer command,
                               const VkRtTriangles *triangles, uint32_t count, bool fast_build, VkRtAcceleration *out);
// instances addresses an array of VkAccelerationStructureInstanceKHR with 16-byte alignment.
// The referenced BLAS objects must outlive the TLAS and its queries.
VkResult vk_rt_build_tlas(const VkRtAccelerationDevice *rt, VkCommandBuffer command,
                          VkDeviceAddress instances, uint32_t instance_count, VkRtAcceleration *out);

// Destroy scratch once the build submission completes, or let destroy_acceleration free it.
// Destroy an acceleration structure only after all uses complete.
void vk_rt_destroy_buffer(const VkRtAccelerationDevice *rt, VkRtBuffer *buffer);
void vk_rt_destroy_acceleration(const VkRtAccelerationDevice *rt, VkRtAcceleration *accel);
// The structure goes, its storage and scratch buffers stay for the next build into it (which reuses them while they
// are big enough). Only after all uses complete; destroy_acceleration frees the buffers.
void vk_rt_release_acceleration(const VkRtAccelerationDevice *rt, VkRtAcceleration *accel);

// Optional mapped upload for CPU-produced positions, indices and instances. Supply an empty output.
VkResult vk_rt_upload_build_input(const VkRtAccelerationDevice *rt, const void *data, size_t size,
                                 VkRtBuffer *out);
// A persistently mapped buffer the host writes, at offset 0 (shader tables, test inputs). Supply an empty output.
VkResult vk_rt_create_host_buffer(const VkRtAccelerationDevice *rt, VkDeviceSize size, VkBufferUsageFlags usage,
                                  VkRtBuffer *out, void **mapped);
