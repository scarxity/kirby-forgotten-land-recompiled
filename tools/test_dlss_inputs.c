// Game-free test of scene viewport remapping, object vectors and the overlay mask.
#include "nvn/vulkan/dlss_mv.h"
#include "nvn/vulkan/rt_acceleration.h"

#include <stdio.h>
#include <string.h>

enum { SOURCE_W = 3, SOURCE_H = 2, INPUT_W = 4, INPUT_H = 4, INPUT_PIXELS = INPUT_W * INPUT_H };
enum { CAMERA, OBJECT, SCENE_DEPTH, COLOR, BEFORE_HUD, MOTION, BIAS, DEPTH, N_IMAGES };

typedef struct {
    float camera[SOURCE_W * SOURCE_H][2], object[SOURCE_W * SOURCE_H][2], scene_depth[SOURCE_W * SOURCE_H];
    uint32_t color[INPUT_PIXELS], before_hud[INPUT_PIXELS];
    uint16_t motion[INPUT_PIXELS][2];
    uint8_t bias[INPUT_PIXELS];
    float depth[INPUT_PIXELS];
} TestPixels;

#define TRY(call) do { VkResult result = (call); if (result != VK_SUCCESS) { \
    fprintf(stderr, "%s failed: %d\n", #call, result); goto cleanup; } } while (0)

static int dlss_inputs_case(VkDevice device, VkQueue queue, uint32_t family, VmaAllocator allocator,
                            const VkRtAccelerationDevice *rt, unsigned light_case) {
    int status = 1;
    VkDlssMergePass pass = {0};
    VkCommandPool pool = VK_NULL_HANDLE;
    VkSampler sampler = VK_NULL_HANDLE;
    VkRtBuffer buffer = {0};
    VkImage images[N_IMAGES] = {0};
    VkImageView views[N_IMAGES] = {0};
    VmaAllocation memory[N_IMAGES] = {0};
    TestPixels *data;
    TestPixels input = {
        .camera = {{8, 8}, {1, 2}, {3, 1}, {8, 8}, {2, 1}, {2, -1}},
        .object = {{100, 100}, {100, 100}, {1, -2}, {100, 100}, {100, 100}, {100, 100}},
        .scene_depth = {0, 0.25f, 0.5f, 0, 0.75f, 0.875f},
        .color = {[INPUT_PIXELS - 1] = UINT32_MAX},
    };
    if (light_case) {
        memset(input.camera,0,sizeof input.camera);
        memset(input.object,0,sizeof input.object);
        memset(input.color,0,sizeof input.color);
        memset(input.before_hud,255,sizeof input.before_hud);
    }
    TRY(vk_rt_create_host_buffer(rt, sizeof input, VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                                 &buffer, (void **)&data));
    memcpy(data, &input, sizeof input);
    TRY(vmaFlushAllocation(allocator, buffer.allocation, 0, sizeof input));

    char diagnostics[512] = {0};
    VkResult create = vk_dlss_merge_create(device, &pass, diagnostics, sizeof diagnostics);
    if (create != VK_SUCCESS) fprintf(stderr, "DLSS input shader: %s\n", diagnostics);
    TRY(create);
    VkSamplerCreateInfo sampler_info = {.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
        .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
        .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE};
    TRY(vkCreateSampler(device, &sampler_info, NULL, &sampler));

    static const VkFormat formats[] = {VK_FORMAT_R32G32_SFLOAT, VK_FORMAT_R32G32_SFLOAT, VK_FORMAT_R32_SFLOAT,
        VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_R16G16_SFLOAT, VK_FORMAT_R8_UNORM, VK_FORMAT_R32_SFLOAT};
    static const VkDeviceSize offsets[] = {offsetof(TestPixels, camera), offsetof(TestPixels, object),
        offsetof(TestPixels, scene_depth), offsetof(TestPixels, color), offsetof(TestPixels, before_hud),
        offsetof(TestPixels, motion), offsetof(TestPixels, bias), offsetof(TestPixels, depth)};
    VkImageMemoryBarrier2 barriers[N_IMAGES];
    VkBufferImageCopy copy[N_IMAGES];
    for (unsigned i = 0; i < N_IMAGES; ++i) {
        bool upload = i < MOTION;
        VkExtent3D extent = i < COLOR ? (VkExtent3D){SOURCE_W, SOURCE_H, 1} : (VkExtent3D){INPUT_W, INPUT_H, 1};
        VkImageCreateInfo image = {.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D,
            .format = formats[i], .extent = extent, .mipLevels = 1, .arrayLayers = 1, .samples = VK_SAMPLE_COUNT_1_BIT,
            .usage = upload ? VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT
                            : VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_STORAGE_BIT};
        VmaAllocationCreateInfo allocation = {.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE};
        TRY(vmaCreateImage(allocator, &image, &allocation, &images[i], &memory[i], NULL));
        VkImageViewCreateInfo view = {.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = images[i],
            .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = formats[i], .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
        TRY(vkCreateImageView(device, &view, NULL, &views[i]));
        barriers[i] = (VkImageMemoryBarrier2){.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
            .srcStageMask = VK_PIPELINE_STAGE_2_NONE, .dstStageMask = upload ? VK_PIPELINE_STAGE_2_TRANSFER_BIT
                : VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, .dstAccessMask = upload ? VK_ACCESS_2_TRANSFER_WRITE_BIT
                : VK_ACCESS_2_SHADER_WRITE_BIT, .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
            .newLayout = upload ? VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL : VK_IMAGE_LAYOUT_GENERAL,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = images[i], .subresourceRange = view.subresourceRange};
        copy[i] = (VkBufferImageCopy){.bufferOffset = offsets[i], .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
            .imageExtent = extent};
    }

    VkCommandPoolCreateInfo pool_info = {.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .queueFamilyIndex = family};
    TRY(vkCreateCommandPool(device, &pool_info, NULL, &pool));
    VkCommandBuffer command;
    VkCommandBufferAllocateInfo command_info = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
        .commandPool = pool, .commandBufferCount = 1};
    TRY(vkAllocateCommandBuffers(device, &command_info, &command));
    VkCommandBufferBeginInfo begin = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
        .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    TRY(vkBeginCommandBuffer(command, &begin));
    VkDependencyInfo dependency = {.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
        .imageMemoryBarrierCount = N_IMAGES, .pImageMemoryBarriers = barriers};
    vkCmdPipelineBarrier2(command, &dependency);
    for (unsigned i = 0; i < MOTION; ++i) {
        vkCmdCopyBufferToImage(command, buffer.buffer, images[i], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy[i]);
        barriers[i].oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        barriers[i].newLayout = VK_IMAGE_LAYOUT_GENERAL;
        barriers[i].srcStageMask = VK_PIPELINE_STAGE_2_TRANSFER_BIT;
        barriers[i].srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
        barriers[i].dstStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
        barriers[i].dstAccessMask = VK_ACCESS_2_SHADER_SAMPLED_READ_BIT;
    }
    dependency.imageMemoryBarrierCount = MOTION;
    vkCmdPipelineBarrier2(command, &dependency);
    VkDlssMergeParams params = {.size = {INPUT_W, INPUT_H}, .source_origin = {1, 0}, .source_size = {2, 2},
        .max_difference = 8, .object = 1, .hud = !light_case, .light_flags = light_case};
    vk_dlss_merge_record(device, command, &pass, 0, sampler, views[CAMERA], views[OBJECT], views[SCENE_DEPTH], views[COLOR],
                         views[BEFORE_HUD], views[MOTION], views[BIAS], views[DEPTH],
                         views[BEFORE_HUD],views[BEFORE_HUD], &params);
    for (unsigned i = MOTION; i < N_IMAGES; ++i) {
        barriers[i].oldLayout = VK_IMAGE_LAYOUT_GENERAL;
        barriers[i].newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        barriers[i].srcStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
        barriers[i].srcAccessMask = VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;
        barriers[i].dstStageMask = VK_PIPELINE_STAGE_2_TRANSFER_BIT;
        barriers[i].dstAccessMask = VK_ACCESS_2_TRANSFER_READ_BIT;
    }
    dependency.imageMemoryBarrierCount = N_IMAGES - MOTION;
    dependency.pImageMemoryBarriers = barriers + MOTION;
    vkCmdPipelineBarrier2(command, &dependency);
    for (unsigned i = MOTION; i < N_IMAGES; ++i)
        vkCmdCopyImageToBuffer(command, images[i], VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, buffer.buffer, 1, &copy[i]);
    TRY(vkEndCommandBuffer(command));
    VkSubmitInfo submit = {.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &command};
    TRY(vkQueueSubmit(queue, 1, &submit, VK_NULL_HANDLE));
    TRY(vkQueueWaitIdle(queue));
    TRY(vmaInvalidateAllocation(allocator, buffer.allocation, 0, sizeof input));

    const uint16_t motion[4][2] = {{0x4000, 0x4400}, {0x4000, 0xc400}, {0x4400, 0x4000}, {0x4400, 0xc000}};
    const float depth[] = {0.25f, 0.5f, 0.75f, 0.875f};
    for (unsigned i = 0; i < INPUT_PIXELS; ++i) {
        unsigned region = (i / (INPUT_W * 2)) * 2 + (i % INPUT_W) / 2;
        bool hud = !light_case && i == INPUT_PIXELS - 1;
        unsigned expected_bias = hud || light_case == 1 || light_case == 2 ? 255 : 0;
        if (data->depth[i] != depth[region] || data->bias[i] != expected_bias ||
            data->motion[i][0] != (hud || light_case ? 0 : motion[region][0]) ||
            data->motion[i][1] != (hud || light_case ? 0 : motion[region][1])) {
            fprintf(stderr, "DLSS input pixel %u: depth %g, mask %u, motion %04x %04x\n", i, data->depth[i],
                    data->bias[i], data->motion[i][0], data->motion[i][1]);
            goto cleanup;
        }
    }
    status = 0;
cleanup:
    vkDestroyCommandPool(device, pool, NULL);
    vkDestroyDescriptorPool(device, pass.pool, NULL);
    vkDestroyPipeline(device, pass.pipeline, NULL);
    vkDestroyPipelineLayout(device, pass.layout, NULL);
    vkDestroyDescriptorSetLayout(device, pass.set_layout, NULL);
    vkDestroySampler(device, sampler, NULL);
    for (unsigned i = 0; i < N_IMAGES; ++i) {
        vkDestroyImageView(device, views[i], NULL);
        if (images[i]) vmaDestroyImage(allocator, images[i], memory[i]);
    }
    vk_rt_destroy_buffer(rt, &buffer);
    return status;
}

int vk_test_dlss_inputs(VkDevice device, VkQueue queue, uint32_t family, VmaAllocator allocator,
                        const VkRtAccelerationDevice *rt) {
    for (unsigned i=0;i<4;++i)
        if (dlss_inputs_case(device,queue,family,allocator,rt,i)) return 1;
    puts("DLSS inputs passed (viewport, depth, motion, HUD, fresh-light onset and disappearance, stable-light history).");
    return 0;
}
