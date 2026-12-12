#include "rt_shadow_map.h"

#include <math.h>
#include <shaderc/shaderc.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

static const char fullscreen_vertex[] =
    "#version 460\n"
    "void main() {\n"
    "    vec2 pos = vec2((gl_VertexIndex << 1) & 2, gl_VertexIndex & 2);\n"
    "    gl_Position = vec4(pos * 2.0 - 1.0, 0.0, 1.0);\n"
    "}\n";

// One ray per texel along the light's depth axis. One-sided casters are culled as the rasterizer culls them
// (vk_rt_caster_group: the instance flags make their kept side the front). The hit gets its draw's raster depth bias:
// the constant part, and the slope part from the hit triangle's plane, its depth change per texel.
static const char shadow_fragment[] =
    "#version 460\n"
    "#extension GL_EXT_ray_query : require\n"
    "layout(set = 0, binding = 0) uniform accelerationStructureEXT scene;\n"
    "struct Caster { uint first_vertex; float slope; float constant_bias; float bias_clamp; };\n"
    "layout(set = 0, binding = 1, std430) readonly buffer Casters { Caster casters[]; };\n"
    "layout(set = 0, binding = 2, std430) readonly buffer Positions { vec4 positions[]; };\n"
    "layout(push_constant, std430) uniform ShadowTarget {\n"
    "    vec2 offset;\n"
    "    vec2 scale;\n"
    "    float bias;\n"
    "    uint flip_y;\n"
    "} target;\n"
    "void main() {\n"
    "    vec2 ndc = (gl_FragCoord.xy - target.offset) * target.scale - 1.0;\n"
    "    if (target.flip_y != 0u) ndc.y = -ndc.y;\n"
    "    rayQueryEXT query;\n"
    "    rayQueryInitializeEXT(query, scene, gl_RayFlagsOpaqueEXT | gl_RayFlagsCullBackFacingTrianglesEXT, 0xffu,\n"
    "                          vec3(ndc, 0.0), 0.0, vec3(0.0, 0.0, 1.0), 1.0);\n"
    "    while (rayQueryProceedEXT(query)) {}\n"
    "    if (rayQueryGetIntersectionTypeEXT(query, true) == gl_RayQueryCommittedIntersectionNoneEXT) discard;\n"
    "    float depth = rayQueryGetIntersectionTEXT(query, true);\n"
    "    Caster caster = casters[rayQueryGetIntersectionInstanceCustomIndexEXT(query, true)\n"
    "                            + rayQueryGetIntersectionGeometryIndexEXT(query, true)];\n"
    "    float offset = caster.constant_bias;\n"
    "    if (caster.slope != 0.0) {\n"
    "        uint v = caster.first_vertex + 3u * uint(rayQueryGetIntersectionPrimitiveIndexEXT(query, true));\n"
    "        vec3 a = positions[v].xyz, b = positions[v + 1u].xyz, c = positions[v + 2u].xyz;\n"
    "        vec3 n = cross(b - a, c - a);\n"
    "        // dz/dx = -n.x / n.z per NDC unit, scale.x NDC units per texel (the same for y). Vulkan lets the\n"
    "        // rasterizer take the larger of the two or their length: the length, never less than it used.\n"
    "        float m = n.z != 0.0 ? length(vec2(n.x * target.scale.x, n.y * target.scale.y)) / abs(n.z) : 1.0;\n"
    "        offset += m * caster.slope;\n"
    "    }\n"
    "    if (caster.bias_clamp > 0.0) offset = min(offset, caster.bias_clamp);\n"
    "    else if (caster.bias_clamp < 0.0) offset = max(offset, caster.bias_clamp);\n"
    "    gl_FragDepth = clamp(depth + offset + target.bias, 0.0, 1.0);\n"
    "}\n";

VkRtCasterGroup vk_rt_caster_group(VkCullModeFlags cull, VkFrontFace front, bool negative_height) {
    if (cull == VK_CULL_MODE_NONE) return VK_RT_CASTER_TWO_SIDED;
    if (cull == VK_CULL_MODE_FRONT_AND_BACK) return VK_RT_CASTER_NONE;
    // Vulkan's facing is the sign of a triangle's area in framebuffer coordinates. Their y runs down, so with a
    // positive viewport height a counter-clockwise front face is clockwise in NDC (y up); a negative height flips it.
    bool front_is_ccw = (front == VK_FRONT_FACE_COUNTER_CLOCKWISE) == negative_height;
    bool keep_ccw = cull == VK_CULL_MODE_BACK_BIT ? front_is_ccw : !front_is_ccw;
    return keep_ccw ? VK_RT_CASTER_KEEP_CCW : VK_RT_CASTER_KEEP_CW;
}

VkGeometryInstanceFlagsKHR vk_rt_caster_instance_flags(VkRtCasterGroup group) {
    // A ray-traced triangle faces the ray when it is clockwise seen from the origin with x right and y up (as in
    // DXR, whose instance flags vkd3d-proton passes through unchanged): for rays along +z, clockwise in NDC.
    // tools/test_rt_facing.c checks this against the rasterizer.
    switch (group) {
    case VK_RT_CASTER_KEEP_CCW: return VK_GEOMETRY_INSTANCE_TRIANGLE_FLIP_FACING_BIT_KHR;
    case VK_RT_CASTER_KEEP_CW: return 0;
    default: return VK_GEOMETRY_INSTANCE_TRIANGLE_FACING_CULL_DISABLE_BIT_KHR;
    }
}

typedef struct {
    float offset[2];
    float scale[2];
    float bias;
    uint32_t flip_y;
} ShadowTarget;

_Static_assert(offsetof(ShadowTarget, flip_y) == 20 && sizeof(ShadowTarget) == 24,
               "ShadowTarget push constants must match the GLSL layout");

static VkResult compile_stage(VkDevice device, shaderc_compiler_t compiler, shaderc_compile_options_t options,
                              const char *code, shaderc_shader_kind kind, const char *name, VkShaderModule *module,
                              char *diagnostics, size_t diagnostics_size) {
    shaderc_compilation_result_t shader = shaderc_compile_into_spv(
        compiler, code, strlen(code), kind, name, "main", options);
    if (!shader) return VK_ERROR_OUT_OF_HOST_MEMORY;
    VkResult result = VK_ERROR_INITIALIZATION_FAILED;
    if (shaderc_result_get_compilation_status(shader) == shaderc_compilation_status_success) {
        VkShaderModuleCreateInfo info = {
            .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
            .codeSize = shaderc_result_get_length(shader),
            .pCode = (const uint32_t *)shaderc_result_get_bytes(shader),
        };
        result = vkCreateShaderModule(device, &info, NULL, module);
    } else if (diagnostics && diagnostics_size) {
        snprintf(diagnostics, diagnostics_size, "%s", shaderc_result_get_error_message(shader));
    }
    shaderc_result_release(shader);
    return result;
}

static VkResult create_pipeline(VkDevice device, VkPipelineCache cache, VkFormat format,
                                const VkRtShadowMapPass *pass, VkPipeline *pipeline, char *diagnostics,
                                size_t diagnostics_size) {
    shaderc_compiler_t compiler = shaderc_compiler_initialize();
    if (!compiler) return VK_ERROR_OUT_OF_HOST_MEMORY;
    shaderc_compile_options_t options = shaderc_compile_options_initialize();
    if (!options) {
        shaderc_compiler_release(compiler);
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    shaderc_compile_options_set_target_env(options, shaderc_target_env_vulkan, shaderc_env_version_vulkan_1_2);
    shaderc_compile_options_set_optimization_level(options, shaderc_optimization_level_performance);
    VkShaderModule vertex = VK_NULL_HANDLE, fragment = VK_NULL_HANDLE;
    VkResult result = compile_stage(device, compiler, options, fullscreen_vertex, shaderc_vertex_shader,
                                    "rt_shadow_map.vert", &vertex, diagnostics, diagnostics_size);
    if (result == VK_SUCCESS) result = compile_stage(device, compiler, options, shadow_fragment, shaderc_fragment_shader,
                                                    "rt_shadow_map.frag", &fragment, diagnostics, diagnostics_size);
    shaderc_compile_options_release(options);
    shaderc_compiler_release(compiler);
    if (result != VK_SUCCESS) goto done;

    VkPipelineShaderStageCreateInfo stages[] = {
        { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
          .stage = VK_SHADER_STAGE_VERTEX_BIT, .module = vertex, .pName = "main" },
        { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
          .stage = VK_SHADER_STAGE_FRAGMENT_BIT, .module = fragment, .pName = "main" },
    };
    VkPipelineVertexInputStateCreateInfo inputs = { .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };
    VkPipelineInputAssemblyStateCreateInfo assembly = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
        .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
    };
    VkPipelineViewportStateCreateInfo viewport = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, .viewportCount = 1, .scissorCount = 1,
    };
    VkPipelineRasterizationStateCreateInfo raster = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
        .polygonMode = VK_POLYGON_MODE_FILL, .cullMode = VK_CULL_MODE_NONE, .lineWidth = 1.0f,
    };
    VkPipelineMultisampleStateCreateInfo samples = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT,
    };
    VkPipelineDepthStencilStateCreateInfo depth = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO,
        .depthTestEnable = VK_TRUE, .depthWriteEnable = VK_TRUE, .depthCompareOp = VK_COMPARE_OP_LESS,
    };
    VkPipelineColorBlendStateCreateInfo colors = { .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO };
    const VkDynamicState dynamic_states[] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR };
    VkPipelineDynamicStateCreateInfo dynamic = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
        .dynamicStateCount = sizeof dynamic_states / sizeof dynamic_states[0], .pDynamicStates = dynamic_states,
    };
    VkPipelineRenderingCreateInfo rendering = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO, .depthAttachmentFormat = format,
    };
    VkGraphicsPipelineCreateInfo info = {
        .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
        .pNext = &rendering, .stageCount = sizeof stages / sizeof stages[0], .pStages = stages,
        .pVertexInputState = &inputs, .pInputAssemblyState = &assembly, .pViewportState = &viewport,
        .pRasterizationState = &raster, .pMultisampleState = &samples, .pDepthStencilState = &depth,
        .pColorBlendState = &colors, .pDynamicState = &dynamic, .layout = pass->layout,
    };
    result = vkCreateGraphicsPipelines(device, cache, 1, &info, NULL, pipeline);
done:
    vkDestroyShaderModule(device, fragment, NULL);
    vkDestroyShaderModule(device, vertex, NULL);
    return result;
}

VkResult vk_rt_shadow_map_create(VkDevice device, VkPipelineCache cache, VkFormat depth_format,
                                 VkRtShadowMapPass *pass, char *diagnostics, size_t diagnostics_size) {
    *pass = (VkRtShadowMapPass){0};
    if (diagnostics && diagnostics_size) diagnostics[0] = '\0';
    if (depth_format != VK_FORMAT_D16_UNORM && depth_format != VK_FORMAT_D32_SFLOAT
        && depth_format != VK_FORMAT_X8_D24_UNORM_PACK32) return VK_ERROR_FORMAT_NOT_SUPPORTED;

    VkDescriptorSetLayoutBinding bindings[] = {
        { .binding = 0, .descriptorType = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR,
          .descriptorCount = 1, .stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT },
        { .binding = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
          .descriptorCount = 1, .stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT },
        { .binding = 2, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
          .descriptorCount = 1, .stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT },
    };
    VkDescriptorSetLayoutCreateInfo descriptors = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .bindingCount = sizeof bindings / sizeof bindings[0], .pBindings = bindings,
    };
    VkResult result = vkCreateDescriptorSetLayout(device, &descriptors, NULL, &pass->descriptors);
    if (result != VK_SUCCESS) goto fail;
    VkPushConstantRange range = { .stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT, .size = sizeof(ShadowTarget) };
    VkPipelineLayoutCreateInfo layout = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
        .setLayoutCount = 1, .pSetLayouts = &pass->descriptors, .pushConstantRangeCount = 1, .pPushConstantRanges = &range,
    };
    result = vkCreatePipelineLayout(device, &layout, NULL, &pass->layout);
    if (result != VK_SUCCESS) goto fail;
    result = create_pipeline(device, cache, depth_format, pass, &pass->pipeline, diagnostics, diagnostics_size);
    if (result == VK_SUCCESS) return result;
fail:
    vk_rt_shadow_map_destroy(device, pass);
    return result;
}

void vk_rt_shadow_map_destroy(VkDevice device, VkRtShadowMapPass *pass) {
    vkDestroyPipeline(device, pass->pipeline, NULL);
    vkDestroyPipelineLayout(device, pass->layout, NULL);
    vkDestroyDescriptorSetLayout(device, pass->descriptors, NULL);
    *pass = (VkRtShadowMapPass){0};
}

static void attachment_barrier(VkCommandBuffer command, bool before) {
    const VkPipelineStageFlags2 depth_stages =
        VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT;
    const VkAccessFlags2 depth_access = VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    // (before: also the captured positions, written by transform feedback, read by the fragment shader)
    VkMemoryBarrier2 memory = {
        .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2,
        .srcStageMask = before ? VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT : depth_stages,
        .srcAccessMask = before ? VK_ACCESS_2_MEMORY_WRITE_BIT : VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
        .dstStageMask = before ? depth_stages | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT : VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
        .dstAccessMask = before ? depth_access | VK_ACCESS_2_SHADER_STORAGE_READ_BIT
                                : VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT,
    };
    VkDependencyInfo dependency = {
        .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .memoryBarrierCount = 1, .pMemoryBarriers = &memory,
    };
    vkCmdPipelineBarrier2(command, &dependency);
}

VkResult vk_rt_shadow_map_record(VkDevice device, VkCommandBuffer command, const VkRtShadowMapPass *pass,
                                 VkDescriptorSet set, VkAccelerationStructureKHR scene,
                                 VkDescriptorBufferInfo casters, VkDescriptorBufferInfo positions,
                                 VkImageView depth_view, VkRect2D bounds, bool flip_y, float depth_bias) {
    if (!pass->pipeline || !set || !scene || !depth_view || !casters.buffer || !positions.buffer
        || bounds.offset.x < 0 || bounds.offset.y < 0
        || !bounds.extent.width || !bounds.extent.height || !isfinite(depth_bias) || depth_bias < 0.0f || depth_bias > 1.0f)
        return VK_ERROR_INITIALIZATION_FAILED;

    VkWriteDescriptorSetAccelerationStructureKHR acceleration = {
        .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_ACCELERATION_STRUCTURE_KHR,
        .accelerationStructureCount = 1, .pAccelerationStructures = &scene,
    };
    VkWriteDescriptorSet writes[] = {
        { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set, .dstBinding = 0, .descriptorCount = 1,
          .descriptorType = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR, .pNext = &acceleration },
        { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set, .dstBinding = 1, .descriptorCount = 1,
          .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &casters },
        { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set, .dstBinding = 2, .descriptorCount = 1,
          .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &positions },
    };
    vkUpdateDescriptorSets(device, sizeof writes / sizeof writes[0], writes, 0, NULL);
    attachment_barrier(command, true);

    VkRenderingAttachmentInfo depth = {
        .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = depth_view, .imageLayout = VK_IMAGE_LAYOUT_GENERAL,
        .loadOp = VK_ATTACHMENT_LOAD_OP_LOAD, .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
    };
    VkRenderingInfo rendering = {
        .sType = VK_STRUCTURE_TYPE_RENDERING_INFO, .renderArea = bounds, .layerCount = 1, .pDepthAttachment = &depth,
    };
    VkViewport viewport = {
        .x = (float)bounds.offset.x, .y = (float)bounds.offset.y,
        .width = (float)bounds.extent.width, .height = (float)bounds.extent.height, .maxDepth = 1.0f,
    };
    ShadowTarget target = {
        .offset = {viewport.x, viewport.y}, .scale = {2.0f / viewport.width, 2.0f / viewport.height},
        .bias = depth_bias, .flip_y = flip_y,
    };
    vkCmdBeginRendering(command, &rendering);
    vkCmdBindPipeline(command, VK_PIPELINE_BIND_POINT_GRAPHICS, pass->pipeline);
    vkCmdSetViewport(command, 0, 1, &viewport);
    vkCmdSetScissor(command, 0, 1, &bounds);
    vkCmdBindDescriptorSets(command, VK_PIPELINE_BIND_POINT_GRAPHICS, pass->layout, 0, 1, &set, 0, NULL);
    vkCmdPushConstants(command, pass->layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof target, &target);
    vkCmdDraw(command, 3, 1, 0, 0);
    vkCmdEndRendering(command);
    attachment_barrier(command, false);
    return VK_SUCCESS;
}
