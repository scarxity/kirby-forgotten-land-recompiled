// Headless check that ray-traced shadow casters keep what the rasterizer keeps. For every cull mode and front face,
// with and without a depth bias, the same triangles are rasterized into one D16 map (a negative-height viewport, as
// the runtime draws) and traced into another (vk_rt_caster_group + the shadow-map pass). The two maps must agree.
#include "nvn/vulkan/rt_shadow_map.h"
#include "nvn/vulkan/rt_acceleration.h"
#include "nvn/vulkan/rt_capture.h"

#include <shaderc/shaderc.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { MAP = 8, MAP_TEXELS = MAP * MAP, VERTICES = 12 };

// Two pairs, one per lower corner: near (z 0.25, flat) and far (tilted: z = 0.5 + 0.2 x), one of each pair clockwise
// in NDC and the other counter-clockwise, swapped between the corners. Each cull mode leaves a different picture.
static const float positions[VERTICES][4] = {
    {-1, -1, 0.25f, 1}, {-1, 1, 0.25f, 1}, {-0.1f, -1, 0.25f, 1},  // left near: clockwise
    {-1, -1, 0.30f, 1}, {-0.1f, -1, 0.48f, 1}, {-1, 1, 0.30f, 1},  // left far: counter-clockwise
    {1, -1, 0.25f, 1}, {1, 1, 0.25f, 1}, {0.1f, -1, 0.25f, 1},     // right near: counter-clockwise
    {1, -1, 0.70f, 1}, {0.1f, -1, 0.52f, 1}, {1, 1, 0.70f, 1},     // right far: clockwise
};

static const char raster_vertex[] =
    "#version 450\n"
    "layout(location = 0) in vec4 position;\n"
    "void main() { gl_Position = vec4(position.xyz, 1.0); }\n";

static VkResult raster_pipeline(VkDevice device, VkPipelineLayout layout, VkPipeline *pipeline) {
    shaderc_compiler_t compiler = shaderc_compiler_initialize();
    shaderc_compile_options_t options = shaderc_compile_options_initialize();
    shaderc_compilation_result_t shader = NULL;
    VkShaderModule module = VK_NULL_HANDLE;
    VkResult result = VK_ERROR_INITIALIZATION_FAILED;
    if (compiler && options) {
        shaderc_compile_options_set_target_env(options, shaderc_target_env_vulkan, shaderc_env_version_vulkan_1_3);
        shader = shaderc_compile_into_spv(compiler, raster_vertex, strlen(raster_vertex), shaderc_vertex_shader,
                                          "facing_test.vert", "main", options);
    }
    if (shader && shaderc_result_get_compilation_status(shader) == shaderc_compilation_status_success) {
        VkShaderModuleCreateInfo info = {
            .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
            .codeSize = shaderc_result_get_length(shader), .pCode = (const uint32_t *)shaderc_result_get_bytes(shader),
        };
        result = vkCreateShaderModule(device, &info, NULL, &module);
    } else if (shader) {
        fputs(shaderc_result_get_error_message(shader), stderr);
    }
    if (shader) shaderc_result_release(shader);
    if (options) shaderc_compile_options_release(options);
    if (compiler) shaderc_compiler_release(compiler);
    if (result != VK_SUCCESS) return result;

    VkPipelineShaderStageCreateInfo stage = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_VERTEX_BIT,
        .module = module, .pName = "main",
    };
    VkVertexInputBindingDescription binding = {.binding = 0, .stride = sizeof positions[0]};
    VkVertexInputAttributeDescription attribute = {.location = 0, .binding = 0, .format = VK_FORMAT_R32G32B32A32_SFLOAT};
    VkPipelineVertexInputStateCreateInfo input = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO,
        .vertexBindingDescriptionCount = 1, .pVertexBindingDescriptions = &binding,
        .vertexAttributeDescriptionCount = 1, .pVertexAttributeDescriptions = &attribute,
    };
    VkPipelineInputAssemblyStateCreateInfo assembly = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
    };
    VkPipelineViewportStateCreateInfo viewport = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, .viewportCount = 1, .scissorCount = 1,
    };
    VkPipelineRasterizationStateCreateInfo raster = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, .polygonMode = VK_POLYGON_MODE_FILL,
        .lineWidth = 1,
    };
    VkPipelineMultisampleStateCreateInfo samples = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT,
    };
    VkPipelineDepthStencilStateCreateInfo depth = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO,
        .depthTestEnable = VK_TRUE, .depthWriteEnable = VK_TRUE, .depthCompareOp = VK_COMPARE_OP_LESS,
    };
    VkPipelineColorBlendStateCreateInfo colors = {.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    const VkDynamicState states[] = {
        VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR, VK_DYNAMIC_STATE_CULL_MODE, VK_DYNAMIC_STATE_FRONT_FACE,
        VK_DYNAMIC_STATE_DEPTH_BIAS, VK_DYNAMIC_STATE_DEPTH_BIAS_ENABLE,
    };
    VkPipelineDynamicStateCreateInfo dynamic = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
        .dynamicStateCount = sizeof states / sizeof states[0], .pDynamicStates = states,
    };
    VkPipelineRenderingCreateInfo rendering = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO, .depthAttachmentFormat = VK_FORMAT_D16_UNORM,
    };
    VkGraphicsPipelineCreateInfo info = {
        .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, .pNext = &rendering, .stageCount = 1, .pStages = &stage,
        .pVertexInputState = &input, .pInputAssemblyState = &assembly, .pViewportState = &viewport,
        .pRasterizationState = &raster, .pMultisampleState = &samples, .pDepthStencilState = &depth,
        .pColorBlendState = &colors, .pDynamicState = &dynamic, .layout = layout,
    };
    result = vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &info, NULL, pipeline);
    vkDestroyShaderModule(device, module, NULL);
    return result;
}

static void barrier(VkCommandBuffer command, VkPipelineStageFlags2 src, VkAccessFlags2 src_access,
                    VkPipelineStageFlags2 dst, VkAccessFlags2 dst_access) {
    VkMemoryBarrier2 memory = {
        .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2, .srcStageMask = src, .srcAccessMask = src_access,
        .dstStageMask = dst, .dstAccessMask = dst_access,
    };
    VkDependencyInfo dependency = {.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .memoryBarrierCount = 1, .pMemoryBarriers = &memory};
    vkCmdPipelineBarrier2(command, &dependency);
}

#define TRY(call) do { VkResult tried = (call); if (tried != VK_SUCCESS) { \
    fprintf(stderr, "%s failed: %d\n", #call, tried); goto cleanup; } } while (0)

int vk_test_rt_facing(VkDevice device, VkQueue queue, uint32_t family, VmaAllocator allocator,
                      const VkRtAccelerationDevice *rt, const VkRtShadowMapPass *pass, bool bias_clamp) {
    int status = 1;
    VkCommandPool pool = VK_NULL_HANDLE;
    VkDescriptorPool descriptors = VK_NULL_HANDLE;
    VkPipelineLayout layout = VK_NULL_HANDLE;
    VkPipeline pipeline = VK_NULL_HANDLE;
    VkFence fence = VK_NULL_HANDLE;
    VkImage images[2] = {0};
    VmaAllocation image_memory[2] = {0};
    VkImageView views[2] = {0};
    VkRtBuffer vertices = {0}, table = {0}, readback = {0};
    VkRtAcceleration blas = {0}, tlas = {0};
    VkRtBuffer instance = {0};
    void *vertex_data, *table_data, *pixels;

    TRY(vk_rt_create_host_buffer(rt, sizeof positions, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT
                                 | VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR, &vertices, &vertex_data));
    memcpy(vertex_data, positions, sizeof positions);
    TRY(vmaFlushAllocation(allocator, vertices.allocation, 0, VK_WHOLE_SIZE));
    TRY(vk_rt_create_host_buffer(rt, sizeof(VkRtShadowCaster), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, &table, &table_data));
    TRY(vk_rt_create_host_buffer(rt, 2 * MAP_TEXELS * sizeof(uint16_t), VK_BUFFER_USAGE_TRANSFER_DST_BIT, &readback, &pixels));
    for (int i = 0; i < 2; i++) {
        VkImageCreateInfo image = {
            .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D, .format = VK_FORMAT_D16_UNORM,
            .extent = {MAP, MAP, 1}, .mipLevels = 1, .arrayLayers = 1, .samples = VK_SAMPLE_COUNT_1_BIT,
            .usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
        };
        VmaAllocationCreateInfo memory = {.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE};
        TRY(vmaCreateImage(allocator, &image, &memory, &images[i], &image_memory[i], NULL));
        VkImageViewCreateInfo view = {
            .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = images[i], .viewType = VK_IMAGE_VIEW_TYPE_2D,
            .format = VK_FORMAT_D16_UNORM, .subresourceRange = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1},
        };
        TRY(vkCreateImageView(device, &view, NULL, &views[i]));
    }
    VkPipelineLayoutCreateInfo layout_info = {.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    TRY(vkCreatePipelineLayout(device, &layout_info, NULL, &layout));
    TRY(raster_pipeline(device, layout, &pipeline));
    VkDescriptorPoolSize sizes[] = {{VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR, 1}, {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 2}};
    VkDescriptorPoolCreateInfo descriptor_info = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = 1, .poolSizeCount = 2, .pPoolSizes = sizes,
    };
    TRY(vkCreateDescriptorPool(device, &descriptor_info, NULL, &descriptors));
    VkDescriptorSet set;
    VkDescriptorSetAllocateInfo set_info = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorPool = descriptors,
        .descriptorSetCount = 1, .pSetLayouts = &pass->descriptors,
    };
    TRY(vkAllocateDescriptorSets(device, &set_info, &set));
    VkCommandPoolCreateInfo pool_info = {
        .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT,
        .queueFamilyIndex = family,
    };
    TRY(vkCreateCommandPool(device, &pool_info, NULL, &pool));
    VkCommandBuffer command;
    VkCommandBufferAllocateInfo command_info = {
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = pool,
        .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1,
    };
    TRY(vkAllocateCommandBuffers(device, &command_info, &command));
    VkFenceCreateInfo fence_info = {.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    TRY(vkCreateFence(device, &fence_info, NULL, &fence));

    static const struct { VkCullModeFlags cull; const char *name; } culls[] = {
        {VK_CULL_MODE_NONE, "none"}, {VK_CULL_MODE_BACK_BIT, "back"}, {VK_CULL_MODE_FRONT_BIT, "front"},
    };
    // (slope, constant, clamp) as vkCmdSetDepthBias takes them: the tilted triangles test the slope part
    static const float biases[][3] = {{0, 0, 0}, {1.5f, 64, 0}, {4, 512, 0.004f}};
    const unsigned bias_count = bias_clamp ? sizeof biases / sizeof biases[0] : 2;
    uint16_t seen[3][2][MAP_TEXELS];
    int worst = 0;
    for (unsigned c = 0; c < 3; c++)
    for (unsigned f = 0; f < 2; f++)
    for (unsigned b = 0; b < bias_count; b++) {
        VkFrontFace front = f ? VK_FRONT_FACE_CLOCKWISE : VK_FRONT_FACE_COUNTER_CLOCKWISE;
        VkRtCasterGroup group = vk_rt_caster_group(culls[c].cull, front, true);
        const float *bias = biases[b];
        bool bias_on = bias[0] || bias[1];
        *(VkRtShadowCaster *)table_data = (VkRtShadowCaster){
            .first_vertex = 0, .slope = bias[0], .constant = bias[1] * VK_RT_DEPTH_BIAS_STEP_D16, .clamp = bias[2],
        };
        TRY(vmaFlushAllocation(allocator, table.allocation, 0, VK_WHOLE_SIZE));

        TRY(vkResetCommandBuffer(command, 0));
        VkCommandBufferBeginInfo begin = {
            .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
        };
        TRY(vkBeginCommandBuffer(command, &begin));
        VkImageMemoryBarrier2 initial[2];
        for (int i = 0; i < 2; i++)
            initial[i] = (VkImageMemoryBarrier2){
                .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
                .srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, .srcAccessMask = VK_ACCESS_2_MEMORY_READ_BIT,
                .dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                .dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT,
                .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED, .newLayout = VK_IMAGE_LAYOUT_GENERAL,
                .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .image = images[i], .subresourceRange = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1},
            };
        VkDependencyInfo to_general = {
            .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .imageMemoryBarrierCount = 2, .pImageMemoryBarriers = initial,
        };
        vkCmdPipelineBarrier2(command, &to_general);

        // the rasterizer, as the runtime sets it up: a negative-height viewport, the draw's cull mode and front face
        VkRenderingAttachmentInfo attachment = {
            .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = views[0], .imageLayout = VK_IMAGE_LAYOUT_GENERAL,
            .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR, .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
            .clearValue.depthStencil = {1.0f, 0},
        };
        VkRenderingInfo rendering = {
            .sType = VK_STRUCTURE_TYPE_RENDERING_INFO, .renderArea.extent = {MAP, MAP}, .layerCount = 1,
            .pDepthAttachment = &attachment,
        };
        vkCmdBeginRendering(command, &rendering);
        vkCmdBindPipeline(command, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
        VkViewport viewport = {0, MAP, MAP, -MAP, 0, 1};
        VkRect2D scissor = {{0, 0}, {MAP, MAP}};
        vkCmdSetViewport(command, 0, 1, &viewport);
        vkCmdSetScissor(command, 0, 1, &scissor);
        vkCmdSetCullMode(command, culls[c].cull);
        vkCmdSetFrontFace(command, front);
        vkCmdSetDepthBiasEnable(command, bias_on);
        vkCmdSetDepthBias(command, bias[1], bias[2], bias[0]);
        VkDeviceSize offset = 0;
        vkCmdBindVertexBuffers(command, 0, 1, &vertices.buffer, &offset);
        vkCmdDraw(command, VERTICES, 1, 0, 0);
        vkCmdEndRendering(command);

        // the same triangles traced into a cleared map
        VkClearDepthStencilValue far = {1.0f, 0};
        VkImageSubresourceRange range = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1};
        vkCmdClearDepthStencilImage(command, images[1], VK_IMAGE_LAYOUT_GENERAL, &far, 1, &range);
        VkRtTriangles triangles = {
            .vertices = vertices.address, .vertex_count = VERTICES, .vertex_stride = sizeof positions[0],
            .index_type = VK_INDEX_TYPE_NONE_KHR,
        };
        VkResult built = group == VK_RT_CASTER_NONE ? VK_ERROR_INITIALIZATION_FAILED
                       : vk_rt_build_blas_list(rt, command, &triangles, 1, true, &blas);
        TRY(built);
        VkAccelerationStructureInstanceKHR caster = {
            .transform.matrix = {{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}}, .mask = 0xff,
            .flags = vk_rt_caster_instance_flags(group), .accelerationStructureReference = blas.address,
        };
        TRY(vk_rt_upload_build_input(rt, &caster, sizeof caster, &instance));
        TRY(vk_rt_build_tlas(rt, command, instance.address, 1, &tlas));
        VkDescriptorBufferInfo casters = {table.buffer, 0, VK_WHOLE_SIZE}, points = {vertices.buffer, 0, VK_WHOLE_SIZE};
        // (the runtime's 2 extra depth steps: the rasterizer's interpolated depth on a tilted triangle is up to 2 off)
        TRY(vk_rt_shadow_map_record(device, command, pass, set, tlas.handle, casters, points, views[1],
                                    scissor, true, 2.0f / 65535.0f));

        barrier(command, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_WRITE_BIT,
                VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_READ_BIT);
        for (int i = 0; i < 2; i++) {
            VkBufferImageCopy copy = {
                .bufferOffset = (VkDeviceSize)i * MAP_TEXELS * sizeof(uint16_t),
                .imageSubresource = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 0, 1}, .imageExtent = {MAP, MAP, 1},
            };
            vkCmdCopyImageToBuffer(command, images[i], VK_IMAGE_LAYOUT_GENERAL, readback.buffer, 1, &copy);
        }
        barrier(command, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
                VK_PIPELINE_STAGE_2_HOST_BIT, VK_ACCESS_2_HOST_READ_BIT);
        TRY(vkEndCommandBuffer(command));
        VkSubmitInfo submit = {.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &command};
        TRY(vkResetFences(device, 1, &fence));
        TRY(vkQueueSubmit(queue, 1, &submit, fence));
        TRY(vkWaitForFences(device, 1, &fence, VK_TRUE, 30ull * 1000000000));
        TRY(vmaInvalidateAllocation(allocator, readback.allocation, 0, VK_WHOLE_SIZE));
        vk_rt_destroy_acceleration(rt, &tlas);
        vk_rt_destroy_acceleration(rt, &blas);
        vk_rt_destroy_buffer(rt, &instance);

        // The same texels covered, never nearer than the rasterizer (the runtime merges with LESS: a nearer hit on the
        // surface it drew would be shadow acne), and no farther than the largest step r Vulkan allows makes it.
        const uint16_t *raster = pixels, *traced = raster + MAP_TEXELS;
        int mismatches = 0, allowed = 7 + (int)bias[1];
        for (int t = 0; t < MAP_TEXELS; t++) {
            int d = (int)traced[t] - (int)raster[t];
            if (abs(d) > worst && raster[t] != UINT16_MAX && traced[t] != UINT16_MAX) worst = abs(d);
            if ((raster[t] == UINT16_MAX) != (traced[t] == UINT16_MAX) || d < -1 || d > allowed) {
                if (!mismatches++)
                    fprintf(stderr, "Facing: cull %s, front %s, bias %g/%g/%g: texel %d,%d raster %u traced %u\n",
                            culls[c].name, f ? "cw" : "ccw", bias[0], bias[1], bias[2], t % MAP, t / MAP, raster[t], traced[t]);
            }
        }
        if (mismatches) {
            fprintf(stderr, "  %d of %d texels differ (group %d)\n", mismatches, MAP_TEXELS, group);
            goto cleanup;
        }
        if (b == 0) memcpy(seen[c][f], raster, sizeof seen[c][f]);
    }
    // the triangles tell the cull modes apart (else the comparison above proves nothing)
    if (!memcmp(seen[1][0], seen[2][0], sizeof seen[1][0]) || !memcmp(seen[1][0], seen[1][1], sizeof seen[1][0])
        || !memcmp(seen[0][0], seen[1][0], sizeof seen[0][0])) {
        fputs("Facing: the test triangles do not tell the cull modes apart\n", stderr);
        goto cleanup;
    }
    printf("Ray-traced casters match the rasterizer: 3 cull modes x 2 front faces x %u depth biases (largest difference %d "
           "depth steps).\n", bias_count, worst);
    status = 0;

cleanup:
    vkDeviceWaitIdle(device);
    vk_rt_destroy_acceleration(rt, &tlas);
    vk_rt_destroy_acceleration(rt, &blas);
    vk_rt_destroy_buffer(rt, &instance);
    vkDestroyFence(device, fence, NULL);
    vkDestroyCommandPool(device, pool, NULL);
    vkDestroyDescriptorPool(device, descriptors, NULL);
    vkDestroyPipeline(device, pipeline, NULL);
    vkDestroyPipelineLayout(device, layout, NULL);
    for (int i = 0; i < 2; i++) {
        vkDestroyImageView(device, views[i], NULL);
        if (images[i]) vmaDestroyImage(allocator, images[i], image_memory[i]);
    }
    vk_rt_destroy_buffer(rt, &readback);
    vk_rt_destroy_buffer(rt, &table);
    vk_rt_destroy_buffer(rt, &vertices);
    return status;
}
