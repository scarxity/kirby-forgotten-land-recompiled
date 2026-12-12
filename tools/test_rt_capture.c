// Headless test helper for the real Maxwell XFB vertex shader and capture path.
#include "nvn/maxwell/shader.h"
#include "nvn/maxwell/kirby_shadow_receivers.h"
#include "nvn/vulkan/rt_capture.h"

#include <shaderc/shaderc.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static bool light_reactivity_metadata(void) {
    uint64_t code[0x80/8+2]={0};
    code[0x78/8]=0xf; // Game writes only target zero.
    code[0x80/8+1]=0xe30000000007000full;
    for(unsigned test=0;test<4;++test) {
        ShaderKey key={.glsl=test!=3,.soft_shadow_receiver=test==2 ? 2 : 1,
            .rt_lighting_flags=test==1 ? KIRBY_RT_REFLECTIONS : KIRBY_RT_LOCAL_LIGHTS|KIRBY_RT_LOCAL_ONLY};
        ShaderInfo *info=maxwell_translate((const uint8_t *)code,sizeof code,STAGE_FRAGMENT,&key);
        bool reactive=test==0;
        bool valid=info && info->out_mask==(reactive ? 0x1fu : 0xfu);
        if(valid && key.glsl) valid=(strstr(info->msl,"layout(location = 1) out vec4 kirby_reactivity;")!=NULL)==reactive;
        if(info) maxwell_free(info);
        if(!valid) { fprintf(stderr,"Dynamic-light attachment metadata mismatch, case %u\n",test); return false; }
    }
    puts("Dynamic-light MRT metadata passed (replay mask exported, normal/forward/Metal outputs unchanged).");
    return true;
}

static VkResult compile_test_vertex(VkDevice device, VkShaderModule *module) {
    uint64_t code[0x80 / 8 + 2] = {0};
    code[0x80 / 8 + 1] = 0xe30000000007000full;  // EXIT, always.
    ShaderKey key = { .capture_clip_position = true, .glsl = true };
    ShaderInfo *translated = maxwell_translate((const uint8_t *)code, sizeof code, STAGE_VERTEX, &key);
    const char init[] = "  gl_Position = vec4(0, 0, 0, 1);";
    const char replacement[] = "  const vec2 p[3] = vec2[3](vec2(-2, -2), vec2(2, -2), vec2(0, 2));\n"
                               "  gl_Position = vec4(p[gl_VertexIndex % 3], gl_VertexIndex < 3 ? 1.5 : 1, 2);";
    const char *mark = translated && translated->msl ? strstr(translated->msl, init) : NULL;
    if (!mark || !strstr(translated->msl, "xfb_stride = 16")) {
        if (translated) maxwell_free(translated);
        fputs("Could not translate the XFB vertex shader.\n", stderr);
        return VK_ERROR_INITIALIZATION_FAILED;
    }
    size_t before = (size_t)(mark - translated->msl);
    size_t length = strlen(translated->msl) - strlen(init) + strlen(replacement);
    char *source = malloc(length + 1);
    if (!source) {
        maxwell_free(translated);
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    memcpy(source, translated->msl, before);
    memcpy(source + before, replacement, strlen(replacement));
    strcpy(source + before + strlen(replacement), mark + strlen(init));
    maxwell_free(translated);

    shaderc_compiler_t compiler = shaderc_compiler_initialize();
    shaderc_compile_options_t options = shaderc_compile_options_initialize();
    shaderc_compilation_result_t shader = NULL;
    VkResult result = VK_ERROR_OUT_OF_HOST_MEMORY;
    if (compiler && options) {
        shaderc_compile_options_set_target_env(options, shaderc_target_env_vulkan, shaderc_env_version_vulkan_1_3);
        shader = shaderc_compile_into_spv(compiler, source, length, shaderc_vertex_shader, "capture_test.vert", "main", options);
    }
    if (shader && shaderc_result_get_compilation_status(shader) == shaderc_compilation_status_success) {
        VkShaderModuleCreateInfo info = {
            .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
            .codeSize = shaderc_result_get_length(shader),
            .pCode = (const uint32_t *)shaderc_result_get_bytes(shader),
        };
        result = vkCreateShaderModule(device, &info, NULL, module);
    } else if (shader) {
        fputs(shaderc_result_get_error_message(shader), stderr);
        result = VK_ERROR_INITIALIZATION_FAILED;
    }
    if (shader) shaderc_result_release(shader);
    if (compiler) shaderc_compiler_release(compiler);
    if (options) shaderc_compile_options_release(options);
    free(source);
    return result;
}

// Device must enable dynamic rendering, transform feedback and buffer device address. Caller
// owns the returned buffer, pipeline and layout until its submitted command buffer completes.
VkResult vk_test_rt_capture_triangles(VkPhysicalDevice physical, VkDevice device, VmaAllocator allocator,
                                      VkCommandBuffer command, VkRtCaptureDevice *capture_device, VkRtCapture *capture,
                                      VkPipelineLayout *layout, VkPipeline *pipeline) {
    if (!light_reactivity_metadata()) return VK_ERROR_INITIALIZATION_FAILED;
    if (!vk_rt_capture_init(capture_device, physical, device, allocator)) return VK_ERROR_FEATURE_NOT_PRESENT;
    capture_device->as_input = true;
    VkResult result = vk_rt_capture_create(capture_device, 9, capture);
    if (result != VK_SUCCESS) return result;
    VkShaderModule vertex = VK_NULL_HANDLE;
    result = compile_test_vertex(device, &vertex);
    if (result != VK_SUCCESS) return result;

    VkPipelineLayoutCreateInfo layout_info = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
    result = vkCreatePipelineLayout(device, &layout_info, NULL, layout);
    if (result != VK_SUCCESS) {
        vkDestroyShaderModule(device, vertex, NULL);
        return result;
    }
    VkPipelineShaderStageCreateInfo shader = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_VERTEX_BIT,
        .module = vertex, .pName = "main",
    };
    VkPipelineVertexInputStateCreateInfo vertices = { .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };
    VkPipelineInputAssemblyStateCreateInfo assembly = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
    };
    VkPipelineRasterizationStateCreateInfo raster = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, .rasterizerDiscardEnable = VK_TRUE,
        .polygonMode = VK_POLYGON_MODE_FILL, .lineWidth = 1,
    };
    VkPipelineRenderingCreateInfo rendering = { .sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO };
    VkGraphicsPipelineCreateInfo pipeline_info = {
        .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, .pNext = &rendering, .layout = *layout,
        .stageCount = 1, .pStages = &shader, .pVertexInputState = &vertices,
        .pInputAssemblyState = &assembly, .pRasterizationState = &raster,
    };
    result = vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &pipeline_info, NULL, pipeline);
    vkDestroyShaderModule(device, vertex, NULL);
    if (result != VK_SUCCESS) return result;

    vk_rt_capture_clear(command, capture);
    VkDeviceSize offsets[3], sizes[3];
    // Leave the first triangle unwritten to exercise NaN-inactive geometry on the next AS build.
    for (uint32_t i = 0; i < 3; ++i) {
        if (!vk_rt_capture_reserve(capture, 3, 1, &offsets[i], &sizes[i]) || offsets[i] != i * 48 || sizes[i] != 48)
            return VK_ERROR_INITIALIZATION_FAILED;
    }
    VkRenderingInfo pass = {
        .sType = VK_STRUCTURE_TYPE_RENDERING_INFO, .renderArea.extent = {1, 1}, .layerCount = 1,
    };
    vkCmdBeginRendering(command, &pass);
    vkCmdBindPipeline(command, VK_PIPELINE_BIND_POINT_GRAPHICS, *pipeline);
    for (uint32_t i = 1; i < 3; ++i) {
        capture_device->bind(command, 0, 1, &capture->buffer, &offsets[i], &sizes[i]);
        capture_device->begin(command, 0, 0, NULL, NULL);
        vkCmdDraw(command, 3, 1, (i - 1) * 3, 0);
        capture_device->end(command, 0, 0, NULL, NULL);
    }
    vkCmdEndRendering(command);
    return VK_SUCCESS;
}
