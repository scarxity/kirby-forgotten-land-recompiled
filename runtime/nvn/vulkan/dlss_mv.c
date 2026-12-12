// Camera motion vectors for DLSS (dlss_mv.h)
#include "dlss_mv.h"

#include <math.h>
#include <shaderc/shaderc.h>
#include <stdio.h>
#include <string.h>

// Each pixel's surface, drawn jitter pixels off, is put back where the unjittered camera saw it, taken to the game's
// NDC (OpenGL's: y up, depth -1..1 - the runtime's depth_minus_one maps it to 0..1), through the matrix to the previous
// frame's clip space, and back to pixels. Homogeneous all the way: the sky at depth 1 (the projection's far plane is at
// infinity) is a direction, which the camera's rotation still moves.
static const char mv_compute[] =
    "#version 450\n"
    "layout(local_size_x = 8, local_size_y = 8) in;\n"
    "layout(set = 0, binding = 0) uniform sampler2D scene_depth;\n"
    "layout(set = 0, binding = 1, rg16f) uniform writeonly image2D motion;\n"
    "layout(push_constant, std430) uniform Params {\n"
    "    vec4 m[4];\n"
    "    vec2 origin;\n"
    "    vec2 size;\n"
    "    vec2 jitter;\n"
    "    float flip_y;\n"
    "} pc;\n"
    "vec2 to_ndc(vec2 pixel) {\n"
    "    vec2 t = (pixel - pc.origin) / pc.size;\n"
    "    return vec2(t.x * 2.0 - 1.0, pc.flip_y != 0.0 ? t.y * 2.0 - 1.0 : 1.0 - t.y * 2.0);\n"
    "}\n"
    "vec2 to_pixel(vec2 ndc) {\n"
    "    float ty = pc.flip_y != 0.0 ? (ndc.y + 1.0) * 0.5 : (1.0 - ndc.y) * 0.5;\n"
    "    return pc.origin + vec2((ndc.x + 1.0) * 0.5, ty) * pc.size;\n"
    "}\n"
    "void main() {\n"
    "    ivec2 p = ivec2(gl_GlobalInvocationID.xy) + ivec2(floor(pc.origin));\n"
    "    if (any(greaterThanEqual(p, min(ivec2(ceil(pc.origin + pc.size)), textureSize(scene_depth, 0))))) return;\n"
    "    float depth = texelFetch(scene_depth, p, 0).r;\n"
    "    vec2 here = vec2(p) + 0.5 - pc.jitter;\n"
    "    vec4 c = vec4(to_ndc(here), depth * 2.0 - 1.0, 1.0);\n"
    "    vec4 h = vec4(dot(pc.m[0], c), dot(pc.m[1], c), dot(pc.m[2], c), dot(pc.m[3], c));\n"
    "    vec2 mv = h.w > 1e-6 ? to_pixel(h.xy / h.w) - here : vec2(0.0);\n"
    "    mv = any(isnan(mv)) || any(isinf(mv)) ? vec2(0.0) : clamp(mv, -pc.size, pc.size);\n"
    "    imageStore(motion, p, vec4(mv, 0.0, 0.0));\n"
    "}\n";

_Static_assert(sizeof(VkDlssMvParams) == 96, "push constants must match the shader");

// (object motion) the captured corners: this frame's place, and the motion to the frame before's. A corner the capture
// left inactive (NaN: behind the camera, or not written) goes outside the view, and its triangle's pixels are dropped.
static const char object_vertex[] =
    "#version 450\n"
    "layout(location = 0) in vec4 cur;\n"
    "layout(location = 1) in vec4 prev;\n"
    "layout(location = 0) out vec4 ends;\n"
    "layout(location = 1) out float valid;\n"
    "void main() {\n"
    "    bool c = !isnan(cur.x) && !isinf(cur.x), p = !isnan(prev.x) && !isinf(prev.x);\n"
    "    gl_Position = c ? vec4(cur.xy, max(cur.z - 1e-5, 0.0), 1.0) : vec4(2.0, 2.0, 2.0, 1.0);\n"
    "    ends = c && p ? vec4(cur.xy, prev.xy) : vec4(0.0);\n"
    "    valid = c && p ? 1.0 : 0.0;\n"
    "}\n";
// NDC to pixels: x right by width / 2 per unit; the viewport's height is negative (y up in NDC, down in the image)
static const char object_fragment[] =
    "#version 450\n"
    "layout(location = 0) in vec4 ends;\n"
    "layout(location = 1) in float valid;\n"
    "layout(location = 0) out vec2 motion;\n"
    "layout(push_constant, std430) uniform Params { vec2 half_size; } pc;\n"
    "void main() {\n"
    "    if (valid < 0.999) discard;\n"
    "    vec2 d = ends.zw - ends.xy;\n"
    "    motion = vec2(d.x * pc.half_size.x, -d.y * pc.half_size.y);\n"
    "}\n";
static const char merge_compute[] =
    "#version 450\n"
    "layout(local_size_x = 8, local_size_y = 8) in;\n"
    "layout(set = 0, binding = 0) uniform sampler2D camera_motion;\n"
    "layout(set = 0, binding = 1) uniform sampler2D object_motion;\n"
    "layout(set = 0, binding = 2) uniform sampler2D scene_depth;\n"
    "layout(set = 0, binding = 3) uniform sampler2D final_color;\n"
    "layout(set = 0, binding = 4) uniform sampler2D before_hud;\n"
    "layout(set = 0, binding = 5, rg16f) uniform writeonly image2D motion;\n"
    "layout(set = 0, binding = 6, r8) uniform writeonly image2D bias;\n"
    "layout(set = 0, binding = 7, r32f) uniform writeonly image2D depth;\n"
    "layout(set = 0, binding = 8) uniform sampler2D light_current;\n"
    "layout(set = 0, binding = 9) uniform sampler2D light_previous;\n"
    "layout(push_constant, std430) uniform Params {\n"
    "    uvec2 size; vec2 source_origin, source_size; float max_difference; uint object, hud, light_flags;\n"
    "} pc;\n"
    "void main() {\n"
    "    ivec2 p = ivec2(gl_GlobalInvocationID.xy);\n"
    "    if (any(greaterThanEqual(uvec2(p), pc.size))) return;\n"
    "    vec2 dscale = vec2(pc.size) / pc.source_size;\n"
    "    vec2 source = pc.source_origin + (vec2(p) + 0.5) / dscale;\n"
    "    ivec2 q = clamp(ivec2(source), ivec2(0), textureSize(scene_depth, 0) - 1);\n"
    "    vec2 mv = texelFetch(camera_motion, q, 0).xy;\n"
    "    if (pc.object != 0u) {\n"
    "        vec2 obj = texelFetch(object_motion, q, 0).xy;\n"
    "        if (obj.x < 60000.0 && distance(obj, mv) < pc.max_difference) mv = obj;\n"
    "    }\n"
    "    float b = 0.0;\n"
    "    if (pc.light_flags != 0u) {\n"
    "        vec2 extent = vec2(textureSize(scene_depth, 0));\n"
    "        vec2 uv = source / extent, previous_uv = (source + mv) / extent;\n"
    "        float here = (pc.light_flags & 1u) != 0u ? textureLod(light_current, uv, 0.0).r : 0.0;\n"
    "        bool inside = all(greaterThanEqual(previous_uv,vec2(0))) && all(lessThanEqual(previous_uv,vec2(1)));\n"
    "        float before = (pc.light_flags & 2u) != 0u && inside ? textureLod(light_previous, previous_uv, 0.0).r : 0.0;\n"
    "        float difference = abs(here - before);\n"
    "        float relative = difference / max(0.10, max(here, before));\n"
    "        b = smoothstep(0.04, 0.25, relative) * smoothstep(0.015, 0.12, difference);\n"
    "    }\n"
    "    if (pc.hud != 0u && any(greaterThan(abs(texelFetch(final_color, p, 0) - texelFetch(before_hud, p, 0)),\n"
    "                                        vec4(0.002)))) { mv = vec2(0.0); b = 1.0; }\n"
    "    imageStore(motion, p, vec4(mv * dscale, 0.0, 0.0));\n"
    "    imageStore(bias, p, vec4(b));\n"
    "    imageStore(depth, p, vec4(texelFetch(scene_depth, q, 0).r));\n"
    "}\n";

_Static_assert(sizeof(VkDlssMergeParams) == 40, "push constants must match the shader");

static VkResult compile(VkDevice device, const char *src, shaderc_shader_kind kind, const char *name, VkShaderModule *out,
                        char *diagnostics, size_t diagnostics_size) {
    shaderc_compiler_t compiler = shaderc_compiler_initialize();
    shaderc_compile_options_t options = shaderc_compile_options_initialize();
    shaderc_compilation_result_t spv = NULL;
    VkResult r = VK_ERROR_INITIALIZATION_FAILED;
    if (compiler && options) {
        shaderc_compile_options_set_target_env(options, shaderc_target_env_vulkan, shaderc_env_version_vulkan_1_2);
        shaderc_compile_options_set_optimization_level(options, shaderc_optimization_level_performance);
        spv = shaderc_compile_into_spv(compiler, src, strlen(src), kind, name, "main", options);
    }
    if (spv && shaderc_result_get_compilation_status(spv) == shaderc_compilation_status_success) {
        VkShaderModuleCreateInfo mi = {.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
                                       .codeSize = shaderc_result_get_length(spv),
                                       .pCode = (const uint32_t *)shaderc_result_get_bytes(spv)};
        r = vkCreateShaderModule(device, &mi, NULL, out);
    } else if (spv && diagnostics && diagnostics_size) {
        snprintf(diagnostics, diagnostics_size, "%s: %s", name, shaderc_result_get_error_message(spv));
    }
    if (spv) shaderc_result_release(spv);
    if (options) shaderc_compile_options_release(options);
    if (compiler) shaderc_compiler_release(compiler);
    return r;
}

VkResult vk_dlss_object_create(VkDevice device, VkFormat depth_format, VkDlssObjectPass *pass, char *diagnostics,
                               size_t diagnostics_size) {
    *pass = (VkDlssObjectPass){0};
    VkPushConstantRange range = {VK_SHADER_STAGE_FRAGMENT_BIT, 0, 8};
    VkPipelineLayoutCreateInfo pl = {.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .pushConstantRangeCount = 1,
                                     .pPushConstantRanges = &range};
    VkResult r = vkCreatePipelineLayout(device, &pl, NULL, &pass->layout);
    if (r != VK_SUCCESS) return r;
    VkShaderModule vs = VK_NULL_HANDLE, fs = VK_NULL_HANDLE;
    r = compile(device, object_vertex, shaderc_vertex_shader, "dlss_object.vert", &vs, diagnostics, diagnostics_size);
    if (r == VK_SUCCESS)
        r = compile(device, object_fragment, shaderc_fragment_shader, "dlss_object.frag", &fs, diagnostics, diagnostics_size);
    if (r == VK_SUCCESS) {
        VkPipelineShaderStageCreateInfo stages[2] = {
            {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_VERTEX_BIT, .module = vs, .pName = "main"},
            {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_FRAGMENT_BIT, .module = fs, .pName = "main"},
        };
        VkVertexInputBindingDescription bindings[2] = {{0, 16, VK_VERTEX_INPUT_RATE_VERTEX}, {1, 16, VK_VERTEX_INPUT_RATE_VERTEX}};
        VkVertexInputAttributeDescription attributes[2] = {{0, 0, VK_FORMAT_R32G32B32A32_SFLOAT, 0},
                                                           {1, 1, VK_FORMAT_R32G32B32A32_SFLOAT, 0}};
        VkPipelineVertexInputStateCreateInfo vi = {.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO,
                                                   .vertexBindingDescriptionCount = 2, .pVertexBindingDescriptions = bindings,
                                                   .vertexAttributeDescriptionCount = 2, .pVertexAttributeDescriptions = attributes};
        VkPipelineInputAssemblyStateCreateInfo ia = {.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
                                                     .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST};
        VkPipelineViewportStateCreateInfo vp = {.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, .viewportCount = 1,
                                                .scissorCount = 1};
        VkPipelineRasterizationStateCreateInfo rs = {.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
                                                     .polygonMode = VK_POLYGON_MODE_FILL, .cullMode = VK_CULL_MODE_NONE, .lineWidth = 1};
        VkPipelineMultisampleStateCreateInfo ms = {.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
                                                   .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT};
        VkPipelineDepthStencilStateCreateInfo ds = {.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO,
                                                    .depthTestEnable = VK_TRUE, .depthCompareOp = VK_COMPARE_OP_LESS_OR_EQUAL};
        VkPipelineColorBlendAttachmentState cba = {.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT};
        VkPipelineColorBlendStateCreateInfo cb = {.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
                                                  .attachmentCount = 1, .pAttachments = &cba};
        VkDynamicState dyn[2] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
        VkPipelineDynamicStateCreateInfo dy = {.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, .dynamicStateCount = 2,
                                               .pDynamicStates = dyn};
        VkFormat color = VK_FORMAT_R16G16_SFLOAT;
        VkPipelineRenderingCreateInfo ri = {.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO, .colorAttachmentCount = 1,
                                            .pColorAttachmentFormats = &color, .depthAttachmentFormat = depth_format};
        VkGraphicsPipelineCreateInfo pi = {.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, .pNext = &ri, .stageCount = 2,
                                           .pStages = stages, .pVertexInputState = &vi, .pInputAssemblyState = &ia,
                                           .pViewportState = &vp, .pRasterizationState = &rs, .pMultisampleState = &ms,
                                           .pDepthStencilState = &ds, .pColorBlendState = &cb, .pDynamicState = &dy,
                                           .layout = pass->layout};
        r = vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &pi, NULL, &pass->pipeline);
    }
    vkDestroyShaderModule(device, vs, NULL);
    vkDestroyShaderModule(device, fs, NULL);
    return r;
}

void vk_dlss_object_record(VkCommandBuffer command, const VkDlssObjectPass *pass, VkImageView target, VkImageView depth,
                           VkRect2D area, VkViewport viewport, VkBuffer cur, VkBuffer prev, const VkDlssObjectPair *pairs,
                           uint32_t npairs) {
    VkMemoryBarrier2 before = {.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2, .srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                               .srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT, .dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                               .dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT};
    VkDependencyInfo dep = {.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .memoryBarrierCount = 1, .pMemoryBarriers = &before};
    vkCmdPipelineBarrier2(command, &dep);
    VkRenderingAttachmentInfo color = {.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = target,
                                       .imageLayout = VK_IMAGE_LAYOUT_GENERAL, .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
                                       .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
                                       .clearValue.color.float32 = {VK_DLSS_NO_MOTION, VK_DLSS_NO_MOTION, 0, 0}};
    VkRenderingAttachmentInfo dattach = {.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = depth,
                                         .imageLayout = VK_IMAGE_LAYOUT_GENERAL, .loadOp = VK_ATTACHMENT_LOAD_OP_LOAD,
                                         .storeOp = VK_ATTACHMENT_STORE_OP_STORE};
    VkRenderingInfo ri = {.sType = VK_STRUCTURE_TYPE_RENDERING_INFO, .renderArea = area, .layerCount = 1,
                          .colorAttachmentCount = 1, .pColorAttachments = &color, .pDepthAttachment = &dattach};
    vkCmdBeginRendering(command, &ri);
    vkCmdBindPipeline(command, VK_PIPELINE_BIND_POINT_GRAPHICS, pass->pipeline);
    vkCmdSetViewport(command, 0, 1, &viewport);
    vkCmdSetScissor(command, 0, 1, &area);
    float half[2] = {viewport.width * 0.5f, fabsf(viewport.height) * 0.5f};
    vkCmdPushConstants(command, pass->layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof half, half);
    for (uint32_t i = 0; i < npairs; i++) {
        VkBuffer buffers[2] = {cur, prev};
        VkDeviceSize offsets[2] = {(VkDeviceSize)pairs[i].cur_first * 16, (VkDeviceSize)pairs[i].prev_first * 16};
        vkCmdBindVertexBuffers(command, 0, 2, buffers, offsets);
        vkCmdDraw(command, pairs[i].count, 1, 0, 0);
    }
    vkCmdEndRendering(command);
    vkCmdPipelineBarrier2(command, &dep);
}

VkResult vk_dlss_merge_create(VkDevice device, VkDlssMergePass *pass, char *diagnostics, size_t diagnostics_size) {
    *pass = (VkDlssMergePass){0};
    VkDescriptorSetLayoutBinding b[10];
    for (uint32_t i = 0; i < 10; i++)
        b[i] = (VkDescriptorSetLayoutBinding){i, i < 5 || i >= 8 ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER : VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
                                              1, VK_SHADER_STAGE_COMPUTE_BIT, NULL};
    VkDescriptorSetLayoutCreateInfo li = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = 10, .pBindings = b};
    VkResult r = vkCreateDescriptorSetLayout(device, &li, NULL, &pass->set_layout);
    if (r != VK_SUCCESS) return r;
    VkPushConstantRange range = {VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(VkDlssMergeParams)};
    VkPipelineLayoutCreateInfo pl = {.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1,
                                     .pSetLayouts = &pass->set_layout, .pushConstantRangeCount = 1, .pPushConstantRanges = &range};
    if ((r = vkCreatePipelineLayout(device, &pl, NULL, &pass->layout)) != VK_SUCCESS) return r;
    VkShaderModule cs = VK_NULL_HANDLE;
    if ((r = compile(device, merge_compute, shaderc_compute_shader, "dlss_merge.comp", &cs, diagnostics, diagnostics_size)) != VK_SUCCESS)
        return r;
    VkComputePipelineCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
                                      .stage = {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                                                .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = cs, .pName = "main"},
                                      .layout = pass->layout};
    r = vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &ci, NULL, &pass->pipeline);
    vkDestroyShaderModule(device, cs, NULL);
    if (r != VK_SUCCESS) return r;
    VkDescriptorPoolSize sizes[] = {{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 7 * VK_DLSS_MV_SETS},
                                    {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 3 * VK_DLSS_MV_SETS}};
    VkDescriptorPoolCreateInfo pi = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = VK_DLSS_MV_SETS,
                                     .poolSizeCount = 2, .pPoolSizes = sizes};
    if ((r = vkCreateDescriptorPool(device, &pi, NULL, &pass->pool)) != VK_SUCCESS) return r;
    VkDescriptorSetLayout layouts[VK_DLSS_MV_SETS];
    for (unsigned i = 0; i < VK_DLSS_MV_SETS; i++) layouts[i] = pass->set_layout;
    VkDescriptorSetAllocateInfo ai = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorPool = pass->pool,
                                      .descriptorSetCount = VK_DLSS_MV_SETS, .pSetLayouts = layouts};
    return vkAllocateDescriptorSets(device, &ai, pass->sets);
}

void vk_dlss_merge_record(VkDevice device, VkCommandBuffer command, const VkDlssMergePass *pass, unsigned set_index,
                          VkSampler sampler, VkImageView camera, VkImageView object, VkImageView scene_depth,
                          VkImageView final_color, VkImageView before_hud, VkImageView motion, VkImageView bias,
                          VkImageView depth, VkImageView light_current, VkImageView light_previous,
                          const VkDlssMergeParams *params) {
    VkDescriptorSet set = pass->sets[set_index % VK_DLSS_MV_SETS];
    VkDescriptorImageInfo ii[10] = {
        {sampler, camera, VK_IMAGE_LAYOUT_GENERAL}, {sampler, object, VK_IMAGE_LAYOUT_GENERAL},
        {sampler, scene_depth, VK_IMAGE_LAYOUT_GENERAL}, {sampler, final_color, VK_IMAGE_LAYOUT_GENERAL},
        {sampler, before_hud, VK_IMAGE_LAYOUT_GENERAL},
        {VK_NULL_HANDLE, motion, VK_IMAGE_LAYOUT_GENERAL}, {VK_NULL_HANDLE, bias, VK_IMAGE_LAYOUT_GENERAL},
        {VK_NULL_HANDLE, depth, VK_IMAGE_LAYOUT_GENERAL},
        {sampler, light_current ? light_current : final_color, VK_IMAGE_LAYOUT_GENERAL},
        {sampler, light_previous ? light_previous : final_color, VK_IMAGE_LAYOUT_GENERAL},
    };
    VkWriteDescriptorSet w[10];
    for (uint32_t i = 0; i < 10; i++)
        w[i] = (VkWriteDescriptorSet){.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set, .dstBinding = i,
                                      .descriptorCount = 1,
                                      .descriptorType = i < 5 || i >= 8 ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER : VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
                                      .pImageInfo = &ii[i]};
    vkUpdateDescriptorSets(device, 10, w, 0, NULL);
    VkMemoryBarrier2 mb = {.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2, .srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                           .srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT, .dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                           .dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT};
    VkDependencyInfo dep = {.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .memoryBarrierCount = 1, .pMemoryBarriers = &mb};
    vkCmdPipelineBarrier2(command, &dep);
    vkCmdBindPipeline(command, VK_PIPELINE_BIND_POINT_COMPUTE, pass->pipeline);
    vkCmdBindDescriptorSets(command, VK_PIPELINE_BIND_POINT_COMPUTE, pass->layout, 0, 1, &set, 0, NULL);
    vkCmdPushConstants(command, pass->layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof *params, params);
    vkCmdDispatch(command, (params->size[0] + 7) / 8, (params->size[1] + 7) / 8, 1);
    vkCmdPipelineBarrier2(command, &dep);
}

VkResult vk_dlss_mv_create(VkDevice device, VkDlssMvPass *pass, char *diagnostics, size_t diagnostics_size) {
    *pass = (VkDlssMvPass){0};
    if (diagnostics && diagnostics_size) diagnostics[0] = 0;
    VkDescriptorSetLayoutBinding bindings[] = {
        {0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL},
        {1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL},
    };
    VkDescriptorSetLayoutCreateInfo li = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = 2,
                                          .pBindings = bindings};
    VkResult r = vkCreateDescriptorSetLayout(device, &li, NULL, &pass->set_layout);
    if (r != VK_SUCCESS) return r;
    VkPushConstantRange range = {VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(VkDlssMvParams)};
    VkPipelineLayoutCreateInfo pl = {.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1,
                                     .pSetLayouts = &pass->set_layout, .pushConstantRangeCount = 1, .pPushConstantRanges = &range};
    if ((r = vkCreatePipelineLayout(device, &pl, NULL, &pass->layout)) != VK_SUCCESS) return r;

    shaderc_compiler_t compiler = shaderc_compiler_initialize();
    shaderc_compile_options_t options = shaderc_compile_options_initialize();
    shaderc_compilation_result_t spv = NULL;
    r = VK_ERROR_INITIALIZATION_FAILED;
    if (compiler && options) {
        shaderc_compile_options_set_target_env(options, shaderc_target_env_vulkan, shaderc_env_version_vulkan_1_2);
        shaderc_compile_options_set_optimization_level(options, shaderc_optimization_level_performance);
        spv = shaderc_compile_into_spv(compiler, mv_compute, strlen(mv_compute), shaderc_compute_shader, "dlss_mv.comp",
                                       "main", options);
    }
    VkShaderModule module = VK_NULL_HANDLE;
    if (spv && shaderc_result_get_compilation_status(spv) == shaderc_compilation_status_success) {
        VkShaderModuleCreateInfo mi = {.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
                                       .codeSize = shaderc_result_get_length(spv),
                                       .pCode = (const uint32_t *)shaderc_result_get_bytes(spv)};
        r = vkCreateShaderModule(device, &mi, NULL, &module);
    } else if (spv && diagnostics && diagnostics_size) {
        snprintf(diagnostics, diagnostics_size, "%s", shaderc_result_get_error_message(spv));
    }
    if (spv) shaderc_result_release(spv);
    if (options) shaderc_compile_options_release(options);
    if (compiler) shaderc_compiler_release(compiler);
    if (r != VK_SUCCESS) return r;
    VkComputePipelineCreateInfo ci = {
        .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
        .stage = {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_COMPUTE_BIT,
                  .module = module, .pName = "main"},
        .layout = pass->layout,
    };
    r = vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &ci, NULL, &pass->pipeline);
    vkDestroyShaderModule(device, module, NULL);
    if (r != VK_SUCCESS) return r;

    VkDescriptorPoolSize sizes[] = {{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, VK_DLSS_MV_SETS},
                                    {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, VK_DLSS_MV_SETS}};
    VkDescriptorPoolCreateInfo pi = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = VK_DLSS_MV_SETS,
                                     .poolSizeCount = 2, .pPoolSizes = sizes};
    if ((r = vkCreateDescriptorPool(device, &pi, NULL, &pass->pool)) != VK_SUCCESS) return r;
    VkDescriptorSetLayout layouts[VK_DLSS_MV_SETS];
    for (unsigned i = 0; i < VK_DLSS_MV_SETS; i++) layouts[i] = pass->set_layout;
    VkDescriptorSetAllocateInfo ai = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorPool = pass->pool,
                                      .descriptorSetCount = VK_DLSS_MV_SETS, .pSetLayouts = layouts};
    return vkAllocateDescriptorSets(device, &ai, pass->sets);
}

void vk_dlss_mv_record(VkDevice device, VkCommandBuffer command, const VkDlssMvPass *pass, unsigned set_index,
                       VkImageView depth, VkSampler sampler, VkImageView mv, const VkDlssMvParams *params) {
    VkDescriptorSet set = pass->sets[set_index % VK_DLSS_MV_SETS];
    VkDescriptorImageInfo di = {sampler, depth, VK_IMAGE_LAYOUT_GENERAL}, mi = {VK_NULL_HANDLE, mv, VK_IMAGE_LAYOUT_GENERAL};
    VkWriteDescriptorSet w[2] = {
        {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set, .dstBinding = 0, .descriptorCount = 1,
         .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &di},
        {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set, .dstBinding = 1, .descriptorCount = 1,
         .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, .pImageInfo = &mi},
    };
    vkUpdateDescriptorSets(device, 2, w, 0, NULL);
    VkMemoryBarrier2 before = {.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2, .srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                               .srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT,
                               .dstStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                               .dstAccessMask = VK_ACCESS_2_SHADER_READ_BIT | VK_ACCESS_2_SHADER_WRITE_BIT};
    VkDependencyInfo dep = {.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .memoryBarrierCount = 1, .pMemoryBarriers = &before};
    vkCmdPipelineBarrier2(command, &dep);
    vkCmdBindPipeline(command, VK_PIPELINE_BIND_POINT_COMPUTE, pass->pipeline);
    vkCmdBindDescriptorSets(command, VK_PIPELINE_BIND_POINT_COMPUTE, pass->layout, 0, 1, &set, 0, NULL);
    vkCmdPushConstants(command, pass->layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof *params, params);
    vkCmdDispatch(command,
                  ((uint32_t)(ceilf(params->origin[0] + params->size[0]) - floorf(params->origin[0])) + 7) / 8,
                  ((uint32_t)(ceilf(params->origin[1] + params->size[1]) - floorf(params->origin[1])) + 7) / 8, 1);
    VkMemoryBarrier2 after = {.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2, .srcStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                              .srcAccessMask = VK_ACCESS_2_SHADER_WRITE_BIT, .dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                              .dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT};
    dep.pMemoryBarriers = &after;
    vkCmdPipelineBarrier2(command, &dep);
}
