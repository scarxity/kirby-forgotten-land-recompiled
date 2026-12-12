#include "rt_shadow.h"
#include "rt_shadow_shader.h"

#include <shaderc/shaderc.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

_Static_assert(sizeof(VkRtShadowRay) == 32, "ShadowRay must match the GLSL storage layout");

const char *const vk_rt_shadow_extensions[VK_RT_SHADOW_EXTENSION_COUNT] = {
    VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME,
    VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME,
    VK_KHR_RAY_QUERY_EXTENSION_NAME,
};

VkResult vk_rt_shadow_supported(VkPhysicalDevice physical, bool *supported) {
    *supported = false;
    VkPhysicalDeviceProperties properties;
    vkGetPhysicalDeviceProperties(physical, &properties);
    if (properties.apiVersion < VK_API_VERSION_1_2) return VK_SUCCESS;

    uint32_t count = 0;
    VkResult result = vkEnumerateDeviceExtensionProperties(physical, NULL, &count, NULL);
    if (result != VK_SUCCESS || count < VK_RT_SHADOW_EXTENSION_COUNT) return result;

    VkExtensionProperties *extensions = calloc(count, sizeof *extensions);
    if (!extensions) return VK_ERROR_OUT_OF_HOST_MEMORY;
    result = vkEnumerateDeviceExtensionProperties(physical, NULL, &count, extensions);
    unsigned mask = 0;
    if (result == VK_SUCCESS) {
        for (uint32_t i = 0; i < count; ++i) {
            for (unsigned j = 0; j < VK_RT_SHADOW_EXTENSION_COUNT; ++j) {
                if (!strcmp(extensions[i].extensionName, vk_rt_shadow_extensions[j])) mask |= 1u << j;
            }
        }
    }
    free(extensions);
    if (result != VK_SUCCESS || mask != (1u << VK_RT_SHADOW_EXTENSION_COUNT) - 1) return result;

    VkPhysicalDeviceRayQueryFeaturesKHR ray_query = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR,
    };
    VkPhysicalDeviceAccelerationStructureFeaturesKHR acceleration = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR,
        .pNext = &ray_query,
    };
    VkPhysicalDeviceVulkan12Features core12 = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES,
        .pNext = &acceleration,
    };
    VkPhysicalDeviceFeatures2 features = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2,
        .pNext = &core12,
    };
    vkGetPhysicalDeviceFeatures2(physical, &features);
    *supported = core12.bufferDeviceAddress && acceleration.accelerationStructure && ray_query.rayQuery;
    return VK_SUCCESS;
}

static VkResult compile_shadow_shader(VkDevice device, VkShaderModule *module,
                                      char *diagnostics, size_t diagnostics_size) {
    shaderc_compiler_t compiler = shaderc_compiler_initialize();
    if (!compiler) return VK_ERROR_OUT_OF_HOST_MEMORY;
    shaderc_compile_options_t options = shaderc_compile_options_initialize();
    if (!options) {
        shaderc_compiler_release(compiler);
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    shaderc_compile_options_set_target_env(options, shaderc_target_env_vulkan, shaderc_env_version_vulkan_1_2);
    shaderc_compile_options_set_optimization_level(options, shaderc_optimization_level_performance);
    shaderc_compilation_result_t shader = shaderc_compile_into_spv(
        compiler, vk_rt_shadow_compute_glsl, sizeof vk_rt_shadow_compute_glsl - 1,
        shaderc_compute_shader, "ray_query_shadows.comp", "main", options);
    shaderc_compile_options_release(options);
    shaderc_compiler_release(compiler);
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

VkResult vk_rt_shadow_create(VkPhysicalDevice physical, VkDevice device, VkPipelineCache cache,
                            VkRtShadowPass *pass, char *diagnostics, size_t diagnostics_size) {
    *pass = (VkRtShadowPass){0};
    if (diagnostics && diagnostics_size) diagnostics[0] = '\0';

    VkPhysicalDeviceProperties properties;
    vkGetPhysicalDeviceProperties(physical, &properties);
    uint32_t buffer_limit = properties.limits.maxStorageBufferRange / sizeof(VkRtShadowRay);
    uint64_t group_limit = (uint64_t)properties.limits.maxComputeWorkGroupCount[0] * VK_RT_SHADOW_GROUP_SIZE;
    pass->max_ray_count = group_limit < buffer_limit ? (uint32_t)group_limit : buffer_limit;
    pass->buffer_alignment = properties.limits.minStorageBufferOffsetAlignment;

    VkDescriptorSetLayoutBinding bindings[] = {
        { .binding = 0, .descriptorType = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR,
          .descriptorCount = 1, .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT },
        { .binding = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
          .descriptorCount = 1, .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT },
        { .binding = 2, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
          .descriptorCount = 1, .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT },
    };
    VkDescriptorSetLayoutCreateInfo descriptors = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .bindingCount = sizeof bindings / sizeof bindings[0],
        .pBindings = bindings,
    };
    VkResult result = vkCreateDescriptorSetLayout(device, &descriptors, NULL, &pass->descriptors);
    if (result != VK_SUCCESS) goto fail;

    VkPushConstantRange range = { .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT, .size = sizeof(uint32_t) };
    VkPipelineLayoutCreateInfo layout = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
        .setLayoutCount = 1,
        .pSetLayouts = &pass->descriptors,
        .pushConstantRangeCount = 1,
        .pPushConstantRanges = &range,
    };
    result = vkCreatePipelineLayout(device, &layout, NULL, &pass->layout);
    if (result != VK_SUCCESS) goto fail;

    VkShaderModule module;
    result = compile_shadow_shader(device, &module, diagnostics, diagnostics_size);
    if (result != VK_SUCCESS) goto fail;
    VkComputePipelineCreateInfo pipeline = {
        .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
        .stage = {
            .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
            .stage = VK_SHADER_STAGE_COMPUTE_BIT,
            .module = module,
            .pName = "main",
        },
        .layout = pass->layout,
    };
    result = vkCreateComputePipelines(device, cache, 1, &pipeline, NULL, &pass->pipeline);
    vkDestroyShaderModule(device, module, NULL);
    if (result != VK_SUCCESS) goto fail;
    return VK_SUCCESS;

fail:
    vk_rt_shadow_destroy(device, pass);
    return result;
}

void vk_rt_shadow_destroy(VkDevice device, VkRtShadowPass *pass) {
    vkDestroyPipeline(device, pass->pipeline, NULL);
    vkDestroyPipelineLayout(device, pass->layout, NULL);
    vkDestroyDescriptorSetLayout(device, pass->descriptors, NULL);
    *pass = (VkRtShadowPass){0};
}

VkResult vk_rt_shadow_record(VkDevice device, VkCommandBuffer command, const VkRtShadowPass *pass,
                            VkDescriptorSet set, VkAccelerationStructureKHR scene,
                            VkDescriptorBufferInfo rays, VkDescriptorBufferInfo visibility, uint32_t count) {
    if (!count) return VK_SUCCESS;
    if (!pass->pipeline || !scene || !set || !rays.buffer || !visibility.buffer || count > pass->max_ray_count
        || rays.offset % pass->buffer_alignment || visibility.offset % pass->buffer_alignment
        || rays.range < (VkDeviceSize)count * sizeof(VkRtShadowRay)
        || visibility.range < (VkDeviceSize)count * sizeof(uint32_t)) return VK_ERROR_INITIALIZATION_FAILED;
    rays.range = (VkDeviceSize)count * sizeof(VkRtShadowRay);
    visibility.range = (VkDeviceSize)count * sizeof(uint32_t);
    VkWriteDescriptorSetAccelerationStructureKHR acceleration = {
        .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_ACCELERATION_STRUCTURE_KHR,
        .accelerationStructureCount = 1,
        .pAccelerationStructures = &scene,
    };
    VkWriteDescriptorSet writes[] = {
        { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set, .dstBinding = 0,
          .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR,
          .pNext = &acceleration },
        { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set, .dstBinding = 1,
          .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &visibility },
        { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set, .dstBinding = 2,
          .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &rays },
    };
    vkUpdateDescriptorSets(device, sizeof writes / sizeof writes[0], writes, 0, NULL);
    vkCmdBindPipeline(command, VK_PIPELINE_BIND_POINT_COMPUTE, pass->pipeline);
    vkCmdBindDescriptorSets(command, VK_PIPELINE_BIND_POINT_COMPUTE, pass->layout, 0, 1, &set, 0, NULL);
    vkCmdPushConstants(command, pass->layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof count, &count);
    vkCmdDispatch(command, (count - 1) / VK_RT_SHADOW_GROUP_SIZE + 1, 1, 1);
    return VK_SUCCESS;
}
