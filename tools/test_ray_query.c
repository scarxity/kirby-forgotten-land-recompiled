// Headless Vulkan smoke test. All geometry and rays are synthetic.
#include "nvn/vulkan/rt_acceleration.h"
#include "nvn/vulkan/rt_capture.h"
#include "nvn/vulkan/rt_shadow.h"
#include "nvn/vulkan/rt_shadow_map.h"
#include "nvn/vulkan/rt_soft_shadow.h"
#include "nvn/vulkan/rt_secondary_ray.h"
#include "nvn/vulkan/rt_local_lights.h"
#include "nvn/vulkan/rt_light_limits.h"
#include "nvn/vulkan/rt_light_tracking.h"

#include <shaderc/shaderc.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

VkResult vk_test_rt_capture_triangles(VkPhysicalDevice physical, VkDevice device, VmaAllocator allocator,
                                      VkCommandBuffer command, VkRtCaptureDevice *capture_device, VkRtCapture *capture,
                                      VkPipelineLayout *layout, VkPipeline *pipeline);
int vk_test_rt_facing(VkDevice device, VkQueue queue, uint32_t family, VmaAllocator allocator,
                      const VkRtAccelerationDevice *rt, const VkRtShadowMapPass *pass, bool bias_clamp);
int vk_test_dlss_inputs(VkDevice device, VkQueue queue, uint32_t family, VmaAllocator allocator,
                        const VkRtAccelerationDevice *rt);
int vk_test_rt_lights(VkDevice device, VkQueue queue, unsigned family, VmaAllocator allocator,
                       const VkRtAccelerationDevice *rt);
int vk_test_rt_query_equivalence(VkDevice device,VkQueue queue,unsigned family,
    const VkRtAccelerationDevice *rt,const VkRtShadowPass *pass,VkAccelerationStructureKHR scene);
int vk_test_rt_light_limits(VkDevice device,VkQueue queue,unsigned family,
    const VkRtAccelerationDevice *rt,const VkRtShadowPass *pass,VkAccelerationStructureKHR scene);
int vk_test_rt_fire_stability(VkDevice device,VkQueue queue,unsigned family,const VkRtAccelerationDevice *rt);
#ifdef KIRBY_REFERENCE_PHOTOMETRY
int vk_test_rt_reference(VkDevice device,VkQueue queue,unsigned family,VmaAllocator allocator,
                          const VkRtAccelerationDevice *rt,const VkRtShadowPass *shadow,VkAccelerationStructureKHR scene);
#endif

static VkResult supports_capture(VkPhysicalDevice device, bool *supported) {
    *supported = false;
    uint32_t count = 0;
    VkResult result = vkEnumerateDeviceExtensionProperties(device, NULL, &count, NULL);
    if (result != VK_SUCCESS || !count) return result;
    VkExtensionProperties *extensions = calloc(count, sizeof *extensions);
    if (!extensions) return VK_ERROR_OUT_OF_HOST_MEMORY;
    result = vkEnumerateDeviceExtensionProperties(device, NULL, &count, extensions);
    bool present = false;
    for (uint32_t i = 0; result == VK_SUCCESS && i < count; ++i) {
        if (!strcmp(extensions[i].extensionName, VK_EXT_TRANSFORM_FEEDBACK_EXTENSION_NAME)) {
            present = true;
            break;
        }
    }
    free(extensions);
    if (result != VK_SUCCESS || !present) return result;
    VkPhysicalDeviceTransformFeedbackFeaturesEXT transform_feedback = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TRANSFORM_FEEDBACK_FEATURES_EXT,
    };
    VkPhysicalDeviceFeatures2 features = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, .pNext = &transform_feedback,
    };
    vkGetPhysicalDeviceFeatures2(device, &features);
    *supported = transform_feedback.transformFeedback;
    return VK_SUCCESS;
}

static VkResult find_device(VkInstance instance, bool capture, VkPhysicalDevice *physical, uint32_t *family) {
    uint32_t count = 0;
    VkResult result = vkEnumeratePhysicalDevices(instance, &count, NULL);
    if (result != VK_SUCCESS || !count) return result;
    VkPhysicalDevice *devices = calloc(count, sizeof *devices);
    if (!devices) return VK_ERROR_OUT_OF_HOST_MEMORY;
    result = vkEnumeratePhysicalDevices(instance, &count, devices);
    for (uint32_t i = 0; result == VK_SUCCESS && i < count && !*physical; ++i) {
        VkPhysicalDeviceProperties properties;
        vkGetPhysicalDeviceProperties(devices[i], &properties);
        if (properties.apiVersion < VK_API_VERSION_1_3) continue;
        bool supported;
        result = vk_rt_shadow_supported(devices[i], &supported);
        if (result != VK_SUCCESS || !supported) continue;
        if (capture) {
            result = supports_capture(devices[i], &supported);
            if (result != VK_SUCCESS || !supported) continue;
        }

        uint32_t families = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(devices[i], &families, NULL);
        VkQueueFamilyProperties *queues = calloc(families, sizeof *queues);
        if (!queues) {
            result = VK_ERROR_OUT_OF_HOST_MEMORY;
            break;
        }
        vkGetPhysicalDeviceQueueFamilyProperties(devices[i], &families, queues);
        const VkQueueFlags required = VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT;
        for (uint32_t j = 0; j < families; ++j) {
            if ((queues[j].queueFlags & required) == required) {
                *physical = devices[i];
                *family = j;
                break;
            }
        }
        free(queues);
    }
    free(devices);
    return result;
}

static VkResult mapped_buffer(VmaAllocator allocator, VkDeviceSize size, VkBufferUsageFlags usage,
                              VmaAllocationCreateFlags access, VkBuffer *buffer,
                              VmaAllocation *allocation, VmaAllocationInfo *mapped) {
    VkBufferCreateInfo info = {
        .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
        .size = size,
        .usage = usage,
        .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
    };
    VmaAllocationCreateInfo memory = {
        .usage = VMA_MEMORY_USAGE_AUTO,
        .flags = access | VMA_ALLOCATION_CREATE_MAPPED_BIT,
    };
    return vmaCreateBuffer(allocator, &info, &memory, buffer, allocation, mapped);
}

#define CHECK(call) do { \
    VkResult checked = (call); \
    if (checked != VK_SUCCESS) { \
        fprintf(stderr, "%s failed: %d\n", #call, checked); \
        goto cleanup; \
    } \
} while (0)

static VkResult soft_shadow_test_pipeline(VkDevice device, VkPipelineLayout layout, VkPipeline *pipeline) {
    static const char header[] =
        "layout(local_size_x = 64) in;\n"
        "layout(set=0, binding=0) uniform accelerationStructureEXT casters;\n"
        "layout(set=0, binding=1, std430) writeonly buffer Results { uint results[]; };\n"
        "struct Probe { vec4 receiver_bias; vec4 slope; };\n"
        "layout(set=0, binding=2, std430) readonly buffer Probes { Probe probes[]; };\n"
        "layout(push_constant) uniform Count { uint count; };\n";
    static const char lamp[] =
        "#define kirby_shadow_scene casters\n"
        "vec4 kirby_emitter_options = vec4(1, 1, 0, 0);\n"
        "struct KirbyLocalLight { vec4 position; vec4 color_energy; vec4 stability; };\n"
        "const KirbyLocalLight kirby_emitters[1] = KirbyLocalLight[1](\n"
        "    KirbyLocalLight(vec4(0, 0, 0.65, 0.09), vec4(1, 0, 0, 1.6), vec4(0)));\n";
    static const char main_source[] =
        "void main() {\n"
        "    uint i = gl_GlobalInvocationID.x;\n"
        "    if (i >= count) return;\n"
        "    if (i >= 17u) {\n"
        "        vec3 world=vec3(20,0,.65), direction=vec3(-1,0,0); float length=30.0;\n"
        "        if (i==17u) direction=vec3(0,0,1);\n"
        "        if (i==19u) direction=vec3(1,0,0);\n"
        "        if (i==20u) length=5.0;\n"
        "        if (i==21u) { direction=vec3(-2,0,0); length=10.0; }\n"
        "        if (i==22u || i==23u) {\n"
        "            float influence=8.0*mix(.60,1.15,smoothstep(.16,2.5,1.6));\n"
        "            world=vec3(0,influence+(i==22u ? .014 : .020),.65); direction=vec3(1,0,0);\n"
        "        }\n"
        "        if (i==24u) kirby_emitter_options.x=0.0;\n"
        "        results[i]=kirby_local_ray_reachable(world,direction,length,.015) ? 1u : 0u; return;\n"
        "    }\n"
        "    if (i >= 8u) {\n"
        "        vec3 p = vec3(i == 11u ? 4.0 : 2.0, 0, 0.02);\n"
        "        vec3 normal = vec3(0,0,i == 10u ? -1.0 : 1.0);\n"
        "        if (i == 12u) { p = vec3(0,0,0.70); normal = vec3(0,0,-1); }\n"
        "        if (i == 15u) kirby_emitter_options.x = 0.0;\n"
        "        if (i == 16u) kirby_emitter_options.y = 0.3;\n"
        "        vec3 value = kirby_local_lighting(p, mat3(1), p, normal,\n"
        "            vec3(i == 9u ? 0.25 : 1.0), vec3(0,0,-1), 1.0, 0.015);\n"
        "        results[i] = floatBitsToUint(value.r); return;\n"
        "    }\n"
        "    if (i >= 6u) {\n"
        "        vec3 surface = vec3(i == 6u ? 0.0 : 2.8, 0, 0.02);\n"
        "        vec3 light = kirby_local_lighting(surface, mat3(1), surface, vec3(0, 0, 1),\n"
        "                                          vec3(1), vec3(0, 0, -1), 0.5, 0.015);\n"
        "        results[i] = light.r > 0.01 && light.g == 0.0 && light.b == 0.0 ? 1u : 0u;\n"
        "        return;\n"
        "    }\n"
        "    float center;\n"
        "    float visible = rt_soft_visibility(casters, probes[i].receiver_bias.xyz, probes[i].slope.xy,\n"
        "                                       probes[i].receiver_bias.w, center);\n"
        "    vec3 origin = i == 1u ? vec3(0, 0, 0.6) : vec3(0, 0, 0.1);\n"
        "    if (i >= 4u) origin.x = -1.1;\n"
        "    vec3 direction = i == 3u ? vec3(1, 0, 0.1) : vec3(0, 0, i == 1u ? -0.2 : 0.2);\n"
        "    if (i >= 4u) direction.x = 0.55;\n"
        "    float t = rt_secondary_distance(casters, origin, direction, i == 2u ? 1.0 : 4.0, i != 5u);\n"
        "    uint hit = t < 0.0 ? 0u : uint(round(t * 4096.0)) + 1u;\n"
        "    results[i] = (packUnorm2x16(vec2(visible, 0)) & 65535u) | (uint(center > 0.5) << 16) | (hit << 17);\n"
        "}\n";
    char source[256 + sizeof header + sizeof vk_rt_soft_shadow_glsl + sizeof vk_rt_secondary_ray_glsl + sizeof lamp +
                sizeof vk_rt_local_lights_glsl + sizeof vk_rt_light_limits_glsl + sizeof main_source];
    snprintf(source, sizeof source, "#version 460\n#extension GL_EXT_ray_query : require\n%s%s%s%s%s%s%s",
             header, vk_rt_soft_shadow_glsl, vk_rt_secondary_ray_glsl, lamp, vk_rt_light_limits_glsl, vk_rt_local_lights_glsl, main_source);

    shaderc_compiler_t compiler = shaderc_compiler_initialize();
    shaderc_compile_options_t options = shaderc_compile_options_initialize();
    if (!compiler || !options) {
        if (options) shaderc_compile_options_release(options);
        if (compiler) shaderc_compiler_release(compiler);
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    shaderc_compile_options_set_target_env(options, shaderc_target_env_vulkan, shaderc_env_version_vulkan_1_2);
    shaderc_compilation_result_t shader = shaderc_compile_into_spv(compiler, source, strlen(source),
        shaderc_compute_shader, "soft_shadow_test.comp", "main", options);
    shaderc_compile_options_release(options);
    shaderc_compiler_release(compiler);
    if (!shader) return VK_ERROR_OUT_OF_HOST_MEMORY;
    if (shaderc_result_get_compilation_status(shader) != shaderc_compilation_status_success) {
        fprintf(stderr, "Soft-shadow shader: %s\n", shaderc_result_get_error_message(shader));
        shaderc_result_release(shader);
        return VK_ERROR_INITIALIZATION_FAILED;
    }

    VkShaderModuleCreateInfo module_info = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
        .codeSize = shaderc_result_get_length(shader), .pCode = (const uint32_t *)shaderc_result_get_bytes(shader) };
    VkShaderModule module;
    VkResult result = vkCreateShaderModule(device, &module_info, NULL, &module);
    shaderc_result_release(shader);
    if (result != VK_SUCCESS) return result;

    VkComputePipelineCreateInfo info = { .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
        .stage = { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_COMPUTE_BIT,
                   .module = module, .pName = "main" }, .layout = layout };
    result = vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &info, NULL, pipeline);
    vkDestroyShaderModule(device, module, NULL);
    return result;
}

static bool test_emitter_tracking(void) {
    const uint64_t weight = 510;
    KirbyEmitterMoments samples[KIRBY_RT_EMITTER_SHARDS] = {0};
    for (unsigned i = 0; i < 2; ++i) {
        int64_t x = i ? 4096 : -4096, y = -8192;
        samples[i] = (KirbyEmitterMoments){weight, weight*x, weight*y, weight*3200000,
            weight*255, weight*60, weight*15, weight*256, 0, 768};
    }
    const float inverse[16] = {1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1};
    KirbyLightObservation sample;
    if (!kirby_light_observation(samples, inverse, 1, &sample) || fabsf(sample.light.position[0]) > 0.001f ||
        sample.light.color_energy[0] != 1.0f || sample.light.position[1] != -2.0f ||
        sample.light.color_energy[3] != 3.0f) return false;
    // Coverage changes do not dim a small or partially visible source.
    samples[1] = (KirbyEmitterMoments){0};
    if (!kirby_light_observation(samples, inverse, 1, &sample) || sample.light.position[0] != -1.0f ||
        sample.light.color_energy[3] != 3.0f) return false;
    samples[0] = (KirbyEmitterMoments){0};
    return !kirby_light_observation(samples, inverse, 1, &sample);
}

int main(int argc, char **argv) {
    if (!test_emitter_tracking()) {
        fputs("Local light reconstruction changed world position, radiance or empty-frame handling.\n", stderr);
        return 1;
    }
    puts("Light reconstruction passed (world centroid, full onset, coverage-independent radiance, no retained lights).");
    bool capture_on = argc == 2 && !strcmp(argv[1], "--capture");
    if (argc != 1 && !capture_on) {
        fprintf(stderr, "Usage: %s [--capture]\n", argv[0]);
        return 2;
    }
    int status = 1;
    VkInstance instance = VK_NULL_HANDLE;
    VkDevice device = VK_NULL_HANDLE;
    VmaAllocator allocator = VK_NULL_HANDLE;
    VkCommandPool commands = VK_NULL_HANDLE;
    VkDescriptorPool descriptors = VK_NULL_HANDLE;
    VkFence fence = VK_NULL_HANDLE;
    VkRtAccelerationDevice rt = {0};
    VkRtAcceleration blas = {0}, tlas = {0};
    VkRtBuffer vertices = {0}, indices = {0}, instances = {0}, caster_table = {0};
    VkRtCaptureDevice capture_device = {0};
    VkRtCapture capture = {0};
    VkPipelineLayout capture_layout = VK_NULL_HANDLE;
    VkPipeline capture_pipeline = VK_NULL_HANDLE;
    VkRtShadowPass shadow = {0};
    VkPipeline soft_pipeline = VK_NULL_HANDLE;
    VkRtShadowMapPass shadow_map = {0};
    VkBuffer rays = VK_NULL_HANDLE, visibility = VK_NULL_HANDLE;
    VkBuffer probes = VK_NULL_HANDLE, soft_results = VK_NULL_HANDLE;
    VmaAllocation ray_memory = VK_NULL_HANDLE, visibility_memory = VK_NULL_HANDLE;
    VmaAllocation probe_memory = VK_NULL_HANDLE, soft_memory = VK_NULL_HANDLE;
    VkImage depth = VK_NULL_HANDLE;
    VkImageView depth_view = VK_NULL_HANDLE;
    VkBuffer pixels = VK_NULL_HANDLE;
    VmaAllocation depth_memory = VK_NULL_HANDLE, pixel_memory = VK_NULL_HANDLE;
    bool submitted = false;

    VkApplicationInfo application = {
        .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
        .pApplicationName = "Recomp ray-query smoke test",
        .apiVersion = VK_API_VERSION_1_3,
    };
    VkInstanceCreateInfo instance_info = { .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &application };
    CHECK(vkCreateInstance(&instance_info, NULL, &instance));
    VkPhysicalDevice physical = VK_NULL_HANDLE;
    uint32_t family = 0;
    CHECK(find_device(instance, capture_on, &physical, &family));
    if (!physical) {
        fprintf(stderr, "No Vulkan 1.3 device with ray queries and acceleration structures%s.\n",
                capture_on ? " and transform feedback" : "");
        status = 77;
        goto cleanup;
    }
    VkPhysicalDeviceProperties properties;
    vkGetPhysicalDeviceProperties(physical, &properties);
    VkPhysicalDeviceFeatures supported_features;
    vkGetPhysicalDeviceFeatures(physical, &supported_features);
    VkPhysicalDeviceFeatures enabled_features = {.depthBiasClamp = supported_features.depthBiasClamp,
        .shaderInt64 = supported_features.shaderInt64,
        .shaderStorageImageExtendedFormats = supported_features.shaderStorageImageExtendedFormats};

    float priority = 1.0f;
    VkDeviceQueueCreateInfo queue_info = {
        .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueFamilyIndex = family,
        .queueCount = 1, .pQueuePriorities = &priority,
    };
    VkPhysicalDeviceRayQueryFeaturesKHR ray_feature = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR, .rayQuery = VK_TRUE,
    };
    VkPhysicalDeviceAccelerationStructureFeaturesKHR acceleration_feature = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR,
        .accelerationStructure = VK_TRUE, .pNext = &ray_feature,
    };
    VkPhysicalDeviceTransformFeedbackFeaturesEXT transform_feedback = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TRANSFORM_FEEDBACK_FEATURES_EXT,
        .transformFeedback = VK_TRUE, .pNext = &acceleration_feature,
    };
    VkPhysicalDeviceVulkan13Features core13 = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES,
        .synchronization2 = VK_TRUE, .dynamicRendering = VK_TRUE,
        .pNext = capture_on ? (void *)&transform_feedback : (void *)&acceleration_feature,
    };
    VkPhysicalDeviceVulkan12Features core12 = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES,
        .bufferDeviceAddress = VK_TRUE, .pNext = &core13,
    };
    const char *extensions[VK_RT_SHADOW_EXTENSION_COUNT + 1];
    memcpy(extensions, vk_rt_shadow_extensions, sizeof vk_rt_shadow_extensions);
    extensions[VK_RT_SHADOW_EXTENSION_COUNT] = VK_EXT_TRANSFORM_FEEDBACK_EXTENSION_NAME;
    VkDeviceCreateInfo device_info = {
        .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .queueCreateInfoCount = 1, .pQueueCreateInfos = &queue_info,
        .enabledExtensionCount = VK_RT_SHADOW_EXTENSION_COUNT + capture_on, .ppEnabledExtensionNames = extensions,
        .pNext = &core12, .pEnabledFeatures = &enabled_features,
    };
    CHECK(vkCreateDevice(physical, &device_info, NULL, &device));
    VkQueue queue;
    vkGetDeviceQueue(device, family, 0, &queue);
    VmaAllocatorCreateInfo allocator_info = {
        .flags = VMA_ALLOCATOR_CREATE_BUFFER_DEVICE_ADDRESS_BIT, .instance = instance,
        .physicalDevice = physical, .device = device, .vulkanApiVersion = VK_API_VERSION_1_3,
    };
    CHECK(vmaCreateAllocator(&allocator_info, &allocator));
    if (!vk_rt_acceleration_init(&rt, physical, device, allocator)) {
        fputs("Could not initialize triangle acceleration structures.\n", stderr);
        goto cleanup;
    }

    char diagnostics[2048];
    VkResult result = vk_rt_shadow_create(physical, device, VK_NULL_HANDLE, &shadow, diagnostics, sizeof diagnostics);
    if (result != VK_SUCCESS) {
        fprintf(stderr, "Ray-query pipeline: %d %s\n", result, diagnostics);
        goto cleanup;
    }
    CHECK(soft_shadow_test_pipeline(device, shadow.layout, &soft_pipeline));
    result = vk_rt_shadow_map_create(device, VK_NULL_HANDLE, VK_FORMAT_D16_UNORM, &shadow_map,
                                      diagnostics, sizeof diagnostics);
    if (result != VK_SUCCESS) {
        fprintf(stderr, "Ray-query depth pipeline: %d %s\n", result, diagnostics);
        goto cleanup;
    }
    VkDescriptorPoolSize descriptor_sizes[] = {
        { .type = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR, .descriptorCount = 3 },
        { .type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .descriptorCount = 6 },
    };
    VkDescriptorPoolCreateInfo pool = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = 3,
        .poolSizeCount = sizeof descriptor_sizes / sizeof descriptor_sizes[0], .pPoolSizes = descriptor_sizes,
    };
    CHECK(vkCreateDescriptorPool(device, &pool, NULL, &descriptors));
    VkDescriptorSet sets[3];
    VkDescriptorSetLayout layouts[] = {shadow.descriptors, shadow_map.descriptors, shadow.descriptors};
    VkDescriptorSetAllocateInfo alloc_set = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorPool = descriptors,
        .descriptorSetCount = 3, .pSetLayouts = layouts,
    };
    CHECK(vkAllocateDescriptorSets(device, &alloc_set, sets));

    VkCommandPoolCreateInfo command_pool = {
        .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .queueFamilyIndex = family,
    };
    CHECK(vkCreateCommandPool(device, &command_pool, NULL, &commands));
    VkCommandBufferAllocateInfo alloc_command = {
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = commands,
        .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1,
    };
    VkCommandBuffer command;
    CHECK(vkAllocateCommandBuffers(device, &alloc_command, &command));
    VkCommandBufferBeginInfo begin = {
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
    };
    CHECK(vkBeginCommandBuffer(command, &begin));

    // Two overlapping triangles: the shadow map must use the nearest one regardless of traversal order.
    VkRtTriangles triangle;
    if (capture_on) {
        CHECK(vk_test_rt_capture_triangles(physical, device, allocator, command, &capture_device, &capture,
                                          &capture_layout, &capture_pipeline));
        triangle = (VkRtTriangles){ .vertices = capture.address, .vertex_count = capture.vertices,
            .vertex_stride = VK_RT_CAPTURE_STRIDE, .index_type = VK_INDEX_TYPE_NONE_KHR };
    } else {
        const float positions[][4] = {
            {-1, -1, 0.75f, 1}, {1, -1, 0.75f, 1}, {0, 1, 0.75f, 1},
            {-1, -1, 0.50f, 1}, {1, -1, 0.50f, 1}, {0, 1, 0.50f, 1},
        };
        const uint16_t triangle_indices[] = {0, 1, 2, 3, 4, 5};
        void *mapped_positions;
        CHECK(vk_rt_create_host_buffer(&rt, sizeof positions, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT
                                       | VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR,
                                       &vertices, &mapped_positions));
        memcpy(mapped_positions, positions, sizeof positions);
        CHECK(vmaFlushAllocation(allocator, vertices.allocation, 0, VK_WHOLE_SIZE));
        CHECK(vk_rt_upload_build_input(&rt, triangle_indices, sizeof triangle_indices, &indices));
        triangle = (VkRtTriangles){ .vertices = vertices.address, .indices = indices.address,
            .vertex_count = sizeof positions / sizeof positions[0], .vertex_stride = sizeof positions[0],
            .index_count = sizeof triangle_indices / sizeof triangle_indices[0], .index_type = VK_INDEX_TYPE_UINT16 };
    }
    CHECK(vk_rt_build_blas(&rt, command, &triangle, &blas));
    VkAccelerationStructureInstanceKHR caster = {
        .transform.matrix = {{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}},
        .mask = 0xff, .flags = VK_GEOMETRY_INSTANCE_TRIANGLE_FACING_CULL_DISABLE_BIT_KHR,
        .accelerationStructureReference = blas.address,
    };
    CHECK(vk_rt_upload_build_input(&rt, &caster, sizeof caster, &instances));
    CHECK(vk_rt_build_tlas(&rt, command, instances.address, 1, &tlas));

    enum { RAY_COUNT = VK_RT_SHADOW_GROUP_SIZE + 1 };
    VkRtShadowRay input[RAY_COUNT];
    for (unsigned i = 0; i < RAY_COUNT; ++i)
        input[i] = (VkRtShadowRay){ .origin_tmin = {0, 0, 0, 0.01f}, .direction_tmax = {0, 0, 1, 1} };
    input[1].origin_tmin[0] = 2.0f;  // misses the caster
    input[2].direction_tmax[3] = 0.25f;  // light is before the caster
    input[3].origin_tmin[3] = -1.0f;  // invalid ray has a defined fallback
    VmaAllocationInfo mapped_rays, mapped_visibility;
    CHECK(mapped_buffer(allocator, sizeof input, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                        VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT, &rays, &ray_memory, &mapped_rays));
    memcpy(mapped_rays.pMappedData, input, sizeof input);
    CHECK(vmaFlushAllocation(allocator, ray_memory, 0, sizeof input));
    VkDeviceSize output_size = RAY_COUNT * sizeof(uint32_t);
    CHECK(mapped_buffer(allocator, output_size, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                        VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT, &visibility, &visibility_memory, &mapped_visibility));
    memset(mapped_visibility.pMappedData, 0xff, (size_t)output_size);
    CHECK(vmaFlushAllocation(allocator, visibility_memory, 0, output_size));

    VkDescriptorBufferInfo ray_info = { .buffer = rays, .range = sizeof input };
    VkDescriptorBufferInfo output_info = { .buffer = visibility, .range = output_size };
    CHECK(vk_rt_shadow_record(device, command, &shadow, sets[0], tlas.handle, ray_info, output_info, RAY_COUNT));

    // Same xy just outside the triangle edge. The close receiver sees the entire emitter;
    // the distant receiver sees only part of it. Add hard-limit and full-umbra checks.
    const VkRtShadowRay soft_input[] = {
        { .origin_tmin = {0.52f, 0, 0.505f, 0.0001f}, .direction_tmax = {0.25f, 0.25f, 0, 0} },
        { .origin_tmin = {0.52f, 0, 0.95f, 0.0001f},  .direction_tmax = {0.25f, 0.25f, 0, 0} },
        { .origin_tmin = {0.52f, 0, 0.95f, 0.0001f} },
        { .origin_tmin = {0, 0, 0.95f, 0.0001f},      .direction_tmax = {0.25f, 0.25f, 0, 0} },
        { .origin_tmin = {0, 0, 0.50005f, 0.0001f},   .direction_tmax = {0.25f, 0.25f, 0, 0} },
        { .origin_tmin = {0, 0, 0.50005f, 0.0001f},   .direction_tmax = {0.25f, 0.25f, 0, 0} },
        { .origin_tmin = {0} },  // local-light samples: blocked and clear floor
        { .origin_tmin = {0} },
        { .origin_tmin = {0} }, // radiance 8: clear surface
        { .origin_tmin = {0} }, // 9: quarter albedo
        { .origin_tmin = {0} }, // 10: back facing
        { .origin_tmin = {0} }, // 11: farther away
        { .origin_tmin = {0} }, // 12: bright near field, blocker beyond light
        { .origin_tmin = {0} }, // 13: repeat
        { .origin_tmin = {0} }, // 14: repeat
        { .origin_tmin = {0} }, // 15: empty current frame
        { .origin_tmin = {0} }, // 16: independent local-light strength
        { .origin_tmin = {0} }, // 17..24: conservative ray/light bounds
        { .origin_tmin = {0} },
        { .origin_tmin = {0} },
        { .origin_tmin = {0} },
        { .origin_tmin = {0} },
        { .origin_tmin = {0} },
        { .origin_tmin = {0} },
        { .origin_tmin = {0} },
    };
    enum { SOFT_COUNT = sizeof soft_input / sizeof soft_input[0] };
    VkDeviceSize soft_size = SOFT_COUNT * sizeof(uint32_t);
    VmaAllocationInfo mapped_probes, mapped_soft;
    CHECK(mapped_buffer(allocator, sizeof soft_input, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                        VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT, &probes, &probe_memory, &mapped_probes));
    memcpy(mapped_probes.pMappedData, soft_input, sizeof soft_input);
    CHECK(vmaFlushAllocation(allocator, probe_memory, 0, sizeof soft_input));
    CHECK(mapped_buffer(allocator, soft_size, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                        VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT, &soft_results, &soft_memory, &mapped_soft));
    VkDescriptorBufferInfo probe_info = { .buffer = probes, .range = sizeof soft_input };
    VkDescriptorBufferInfo soft_info = { .buffer = soft_results, .range = soft_size };
    VkRtShadowPass soft_pass = shadow;
    soft_pass.pipeline = soft_pipeline;
    CHECK(vk_rt_shadow_record(device, command, &soft_pass, sets[2], tlas.handle, probe_info, soft_info, SOFT_COUNT));

    // Upload raster depth, trace and blend closer casters into the same D16 image, and read it back.
    enum { MAP_SIZE = 4, MAP_BYTES = MAP_SIZE * MAP_SIZE * sizeof(uint16_t) };
    const VkImageCreateInfo depth_info = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D, .format = VK_FORMAT_D16_UNORM,
        .extent = {MAP_SIZE, MAP_SIZE, 1}, .mipLevels = 1, .arrayLayers = 1, .samples = VK_SAMPLE_COUNT_1_BIT,
        .usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
    };
    const VmaAllocationCreateInfo depth_alloc = { .usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE };
    CHECK(vmaCreateImage(allocator, &depth_info, &depth_alloc, &depth, &depth_memory, NULL));
    const VkImageViewCreateInfo view_info = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = depth, .viewType = VK_IMAGE_VIEW_TYPE_2D,
        .format = depth_info.format, .subresourceRange = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1},
    };
    CHECK(vkCreateImageView(device, &view_info, NULL, &depth_view));
    VmaAllocationInfo mapped_pixels;
    CHECK(mapped_buffer(allocator, MAP_BYTES, VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                        VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT, &pixels, &pixel_memory, &mapped_pixels));
    uint16_t *depths = mapped_pixels.pMappedData;
    for (unsigned i = 0; i < MAP_SIZE * MAP_SIZE; ++i) depths[i] = UINT16_MAX;
    depths[0] = 45000;             // ray misses, preserving the original depth
    depths[MAP_SIZE + 1] = 8192;   // ray hits at 0.5, preserving nearer raster depth
    CHECK(vmaFlushAllocation(allocator, pixel_memory, 0, MAP_BYTES));
    VkImageMemoryBarrier2 initialize = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
        .dstStageMask = VK_PIPELINE_STAGE_2_COPY_BIT, .dstAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT,
        .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED, .newLayout = VK_IMAGE_LAYOUT_GENERAL,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .image = depth, .subresourceRange = view_info.subresourceRange,
    };
    const VkDependencyInfo ready = {
        .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &initialize,
    };
    vkCmdPipelineBarrier2(command, &ready);
    VkBufferImageCopy copy = { .imageSubresource = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 0, 1}, .imageExtent = depth_info.extent };
    vkCmdCopyBufferToImage(command, pixels, depth, VK_IMAGE_LAYOUT_GENERAL, 1, &copy);
    const VkRect2D bounds = { .extent = {MAP_SIZE, MAP_SIZE} };
    void *mapped_table;  // one caster without a depth bias (custom index 0, geometry 0)
    CHECK(vk_rt_create_host_buffer(&rt, sizeof(VkRtShadowCaster), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, &caster_table,
                                   &mapped_table));
    memset(mapped_table, 0, sizeof(VkRtShadowCaster));
    CHECK(vmaFlushAllocation(allocator, caster_table.allocation, 0, VK_WHOLE_SIZE));
    VkDescriptorBufferInfo caster_info = { .buffer = caster_table.buffer, .range = VK_WHOLE_SIZE };
    VkDescriptorBufferInfo position_info = { .buffer = capture_on ? capture.buffer : vertices.buffer, .range = VK_WHOLE_SIZE };
    CHECK(vk_rt_shadow_map_record(device, command, &shadow_map, sets[1], tlas.handle, caster_info, position_info,
                                  depth_view, bounds, true, 0.0f));
    vkCmdCopyImageToBuffer(command, depth, VK_IMAGE_LAYOUT_GENERAL, pixels, 1, &copy);

    VkMemoryBarrier2 readback = {
        .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2,
        .srcStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_COPY_BIT,
        .srcAccessMask = VK_ACCESS_2_SHADER_WRITE_BIT | VK_ACCESS_2_TRANSFER_WRITE_BIT,
        .dstStageMask = VK_PIPELINE_STAGE_2_HOST_BIT, .dstAccessMask = VK_ACCESS_2_HOST_READ_BIT,
    };
    VkDependencyInfo dependency = {
        .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .memoryBarrierCount = 1, .pMemoryBarriers = &readback,
    };
    vkCmdPipelineBarrier2(command, &dependency);
    CHECK(vkEndCommandBuffer(command));
    VkFenceCreateInfo fence_info = { .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
    CHECK(vkCreateFence(device, &fence_info, NULL, &fence));
    VkSubmitInfo submit = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &command };
    CHECK(vkQueueSubmit(queue, 1, &submit, fence));
    submitted = true;
    CHECK(vkWaitForFences(device, 1, &fence, VK_TRUE, 30ull * 1000000000));
    CHECK(vmaInvalidateAllocation(allocator, visibility_memory, 0, output_size));
    CHECK(vmaInvalidateAllocation(allocator, soft_memory, 0, soft_size));
    CHECK(vmaInvalidateAllocation(allocator, pixel_memory, 0, MAP_BYTES));

    const uint32_t *observed = mapped_visibility.pMappedData;
    for (unsigned i = 0; i < RAY_COUNT; ++i) {
        uint32_t expected = i >= 1 && i <= 3;
        if (observed[i] != expected) {
            fprintf(stderr, "Ray %u: expected %u, got %u\n", i, expected, observed[i]);
            goto cleanup;
        }
    }
    printf("%s: %u ray queries passed (occluded, clear, finite light distance, invalid input).\n",
           properties.deviceName, RAY_COUNT);
    const uint32_t *soft_raw = mapped_soft.pMappedData;
    uint32_t soft[SOFT_COUNT];
    const uint32_t expected_hit[] = {8193, 2049, 0, 0, 0, 8193};
    for (unsigned i = 0; i < sizeof expected_hit / sizeof expected_hit[0]; ++i) {
        soft[i] = (soft_raw[i] & UINT16_MAX) | ((soft_raw[i] & (1u << 16)) ? 0xffff0000u : 0);
        uint32_t distance = soft_raw[i] >> 17;
        if (distance != expected_hit[i]) {
            fprintf(stderr, "Secondary ray %u: expected distance code %u, got %u\n", i, expected_hit[i], distance);
            goto cleanup;
        }
    }
    puts("Secondary ray queries passed (closest hit, reverse ray, range limit and ray from outside the light volume).");
    if (soft_raw[6] != 0 || soft_raw[7] != 1) {
        fprintf(stderr, "Local colored light: blocked floor %u, clear floor %u\n", soft_raw[6], soft_raw[7]);
        goto cleanup;
    }
    puts("Local colored light passed (lit floor and occlusion by geometry).");
    float radiance[SOFT_COUNT];
    memcpy(radiance, soft_raw, sizeof radiance);
    if (!(radiance[8] > 0.01f) || fabsf(radiance[9] / radiance[8] - 0.25f) > 0.0001f ||
        radiance[10] != 0.0f || !(radiance[11] < radiance[8]) || !(radiance[12] > 4.0f) ||
        radiance[13] != radiance[8] || radiance[14] != radiance[8] || radiance[15] != 0.0f ||
        !(radiance[16] > 0.0f && radiance[16] < radiance[8])) {
        fprintf(stderr, "Local radiance/material/distance/no-history regression: %g %g %g %g %g %g %g %g %g\n",
                radiance[8],radiance[9],radiance[10],radiance[11],radiance[12],radiance[13],radiance[14],radiance[15],radiance[16]);
        goto cleanup;
    }
    printf("Local HDR radiance passed (peak %.3f, albedo ratio %.3f, inverse distance, back face, finite segment,\n"
           "  deterministic repeats, immediate empty frame, independent strength).\n",radiance[12],radiance[9]/radiance[8]);
    const uint32_t reachable[8]={0,1,0,0,1,1,0,0};
    for (unsigned i=0;i<8;++i) if (soft_raw[17+i]!=reachable[i]) {
        fprintf(stderr,"Dynamic-light ray bound %u: expected %u, got %u\n",i,reachable[i],soft_raw[17+i]);
        goto cleanup;
    }
    puts("Conservative dynamic-light ray bounds passed (miss, crossing, behind, finite segment, non-unit direction, normal bias, empty frame).");
    if (soft[0] != UINT32_MAX || (soft[1] >> 16) != UINT16_MAX || (soft[1] & UINT16_MAX) == 0
        || (soft[1] & UINT16_MAX) == UINT16_MAX || soft[2] != UINT32_MAX || soft[3] != 0 || soft[4] != UINT32_MAX) {
        fprintf(stderr, "Unexpected soft-shadow visibility: %08x %08x %08x %08x %08x\n",
                soft[0], soft[1], soft[2], soft[3], soft[4]);
        goto cleanup;
    }
    printf("Soft ray-traced shadows passed (near visibility 1.0, far %.3f, zero radius, umbra, depth bias).\n",
           (double)(soft[1] & UINT16_MAX) / UINT16_MAX);
    if (depths[0] != 45000 || depths[MAP_SIZE + 1] != 8192 || depths[2] != UINT16_MAX
        || depths[3 * MAP_SIZE + 2] < 32767 || depths[3 * MAP_SIZE + 2] > 32768) {
        fprintf(stderr, "Unexpected D16 texels: %u %u %u %u\n",
                depths[0], depths[MAP_SIZE + 1], depths[2], depths[3 * MAP_SIZE + 2]);
        goto cleanup;
    }
    puts("D16 ray-query shadow map passed (Y flip, clear depth, closer ray hit and nearer raster depth).");
    if (capture_on) puts("Transform feedback passed (translated vertex epilogue and inactive triangle padding).");
    status = vk_test_rt_facing(device, queue, family, allocator, &rt, &shadow_map, enabled_features.depthBiasClamp != 0);
    if (!status && enabled_features.shaderStorageImageExtendedFormats)
        status = vk_test_dlss_inputs(device, queue, family, allocator, &rt);
    if (!status && enabled_features.shaderInt64)
        status = vk_test_rt_lights(device, queue, family, allocator, &rt);
    if (!status) status=vk_test_rt_query_equivalence(device,queue,family,&rt,&shadow,tlas.handle);
    if (!status) status=vk_test_rt_light_limits(device,queue,family,&rt,&shadow,tlas.handle);
    if (!status) status=vk_test_rt_fire_stability(device,queue,family,&rt);
#ifdef KIRBY_REFERENCE_PHOTOMETRY
    if (!status) status=vk_test_rt_reference(device,queue,family,allocator,&rt,&shadow,tlas.handle);
#endif

cleanup:
    if (device) {
        if (submitted) vkDeviceWaitIdle(device);
        vkDestroyFence(device, fence, NULL);
        vkDestroyCommandPool(device, commands, NULL);
        vkDestroyDescriptorPool(device, descriptors, NULL);
        vkDestroyPipeline(device, capture_pipeline, NULL);
        vkDestroyPipeline(device, soft_pipeline, NULL);
        vkDestroyPipelineLayout(device, capture_layout, NULL);
        vk_rt_capture_destroy(&capture_device, &capture);
        vk_rt_shadow_destroy(device, &shadow);
        vk_rt_shadow_map_destroy(device, &shadow_map);
        vk_rt_destroy_acceleration(&rt, &tlas);
        vk_rt_destroy_acceleration(&rt, &blas);
        vk_rt_destroy_buffer(&rt, &instances);
        vk_rt_destroy_buffer(&rt, &caster_table);
        vk_rt_destroy_buffer(&rt, &indices);
        vk_rt_destroy_buffer(&rt, &vertices);
        if (rays) vmaDestroyBuffer(allocator, rays, ray_memory);
        if (visibility) vmaDestroyBuffer(allocator, visibility, visibility_memory);
        if (probes) vmaDestroyBuffer(allocator, probes, probe_memory);
        if (soft_results) vmaDestroyBuffer(allocator, soft_results, soft_memory);
        if (pixels) vmaDestroyBuffer(allocator, pixels, pixel_memory);
        vkDestroyImageView(device, depth_view, NULL);
        if (depth) vmaDestroyImage(allocator, depth, depth_memory);
        if (allocator) vmaDestroyAllocator(allocator);
        vkDestroyDevice(device, NULL);
    }
    if (instance) vkDestroyInstance(instance, NULL);
    return status;
}
