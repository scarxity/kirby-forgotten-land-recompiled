#include "rt_light_resolve.h"
#include "rt_fire_stability.h"
#include "../maxwell/kirby_shadow_receivers.h"
#include <shaderc/shaderc.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

static const char resolve_header[] =
    "#version 460\n"
    "#extension GL_EXT_shader_explicit_arithmetic_types_int64 : require\n"
    "layout(local_size_x=1) in;\n"
    "layout(set=0,binding=0,std430) readonly buffer Moments { uint64_t sums[]; };\n"
    "struct Light { vec4 position; vec4 color_energy; vec4 stability; };\n"
    "layout(set=0,binding=1,std430) writeonly buffer Lights { Light lights[]; };\n"
    "layout(push_constant) uniform Params { uint count; uint frame; uint stabilize; float delta_time; };\n";
static const char resolve[] =
    "void main() {\n"
    "    Light sources[EMITTER_COUNT]; float weights[EMITTER_COUNT]; uvec2 source_family[EMITTER_COUNT]; uint n=0u;\n"
    "    for (uint i=0u; i<min(count,uint(EMITTER_COUNT)); ++i) {\n"
    "        uint64_t w=uint64_t(0), x=w, y=w, z=w, r=w, g=w, b=w, maximum=w;\n"
    "        for (uint j=0u; j<4u; ++j) {\n"
    "            uint k=(i*4u+j)*10u;\n"
    "            w+=sums[k]; x+=sums[k+1u]; y+=sums[k+2u]; z+=sums[k+3u];\n"
    "            r+=sums[k+4u]; g+=sums[k+5u]; b+=sums[k+6u]; maximum=max(maximum,sums[k+9u]);\n"
    "        }\n"
    "        if (w==uint64_t(0) || maximum==uint64_t(0)) continue;\n"
    "        float weight=float(w);\n"
    "        vec3 p=vec3(float(int64_t(x)),float(int64_t(y)),float(int64_t(z))) / (weight*4096.0);\n"
    "        vec4 color=vec4(vec3(float(r),float(g),float(b))/(weight*255.0),min(3.0,float(maximum)/256.0));\n"
    "        uint nearest=n; float best=0.1225;\n"
    "        for (uint j=0u; j<n; ++j) {\n"
    "            vec3 d=sources[j].position.xyz-p; float d2=dot(d,d);\n"
    // Proximity alone does not make two effects the same emitter. The former
    // merge let the strongest layer replace the entire cluster's color: a
    // nearby purple sparkle could turn orange fire purple for one frame.
    "            vec3 a=sources[j].color_energy.rgb, b=color.rgb;\n"
    "            bool same_color=dot(a,b)>0.98*sqrt(max(dot(a,a)*dot(b,b),1e-12));\n"
    "            if (d2<best && same_color) { best=d2; nearest=j; }\n"
    "        }\n"
    "        uvec2 mask=stabilize!=0u ? family_mask(families[i]) : uvec2(0u);\n"
    "        if (nearest==n) { sources[n]=Light(vec4(p,0.12),color,vec4(1,1,1,0)); weights[n]=weight; source_family[n]=mask; ++n; }\n"
    "        else {\n"
    "            sources[nearest].position.xyz=mix(sources[nearest].position.xyz,p,weight/(weights[nearest]+weight));\n"
    "            weights[nearest]+=weight;\n"
    "            source_family[nearest]|=mask;\n"
    // Blend compatible hues instead of choosing a different winning sprite.
    // Keep the full peak; screen coverage only weights chromaticity/position.
    "            float peak=max(sources[nearest].color_energy.w,color.w);\n"
    "            sources[nearest].color_energy.rgb=mix(sources[nearest].color_energy.rgb,color.rgb,weight/weights[nearest]);\n"
    "            sources[nearest].color_energy.w=peak;\n"
    "        }\n"
    "    }\n"
    "    stabilize_flames(sources,source_family,n);\n"
    "    for (uint i=0u; i<uint(EMITTER_COUNT); ++i) lights[i]=i<n ? sources[i] : Light(vec4(0.0),vec4(0.0),vec4(0.0));\n"
    "}\n";

VkResult vk_rt_light_resolve_create(VkDevice device, VmaAllocator allocator, VkRtLightResolve *pass, char *error, size_t size) {
    *pass = (VkRtLightResolve){0};
    VkDescriptorSetLayoutBinding bindings[] = {
        {0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL},
        {1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL},
        {2, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL},
        {3, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL},
    };
    VkDescriptorSetLayoutCreateInfo di = {.sType=VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .bindingCount=4, .pBindings=bindings};
    VkResult result = vkCreateDescriptorSetLayout(device, &di, NULL, &pass->descriptors);
    VkPushConstantRange range = {VK_SHADER_STAGE_COMPUTE_BIT, 0, 16};
    VkPipelineLayoutCreateInfo li = {.sType=VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
        .setLayoutCount=1, .pSetLayouts=&pass->descriptors, .pushConstantRangeCount=1, .pPushConstantRanges=&range};
    if (result==VK_SUCCESS) result=vkCreatePipelineLayout(device, &li, NULL, &pass->layout);
    if (result!=VK_SUCCESS) return result;
    shaderc_compiler_t compiler=shaderc_compiler_initialize();
    shaderc_compile_options_t options=shaderc_compile_options_initialize();
    shaderc_compilation_result_t shader=NULL;
    if (compiler && options) {
        char count[16];
        snprintf(count,sizeof count,"%u",KIRBY_RT_EMITTERS);
        shaderc_compile_options_add_macro_definition(options,"EMITTER_COUNT",13,count,strlen(count));
        shaderc_compile_options_set_target_env(options, shaderc_target_env_vulkan, shaderc_env_version_vulkan_1_2);
        shaderc_compile_options_set_optimization_level(options, shaderc_optimization_level_performance);
        size_t length=strlen(resolve_header)+strlen(vk_rt_fire_stability_glsl)+strlen(resolve)+1;
        char *source=malloc(length);
        if(source) {
            snprintf(source,length,"%s%s%s",resolve_header,vk_rt_fire_stability_glsl,resolve);
            shader=shaderc_compile_into_spv(compiler, source, strlen(source), shaderc_compute_shader,
                                           "rt_light_resolve.comp", "main", options);
            free(source);
        }
    }
    VkShaderModule module=VK_NULL_HANDLE;
    result=VK_ERROR_INITIALIZATION_FAILED;
    if (shader && shaderc_result_get_compilation_status(shader)==shaderc_compilation_status_success) {
        VkShaderModuleCreateInfo mi={.sType=VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
            .codeSize=shaderc_result_get_length(shader), .pCode=(const uint32_t *)shaderc_result_get_bytes(shader)};
        result=vkCreateShaderModule(device, &mi, NULL, &module);
    } else if (shader && error && size) snprintf(error,size,"%s",shaderc_result_get_error_message(shader));
    if (shader) shaderc_result_release(shader);
    if (options) shaderc_compile_options_release(options);
    if (compiler) shaderc_compiler_release(compiler);
    if (result==VK_SUCCESS) {
        VkComputePipelineCreateInfo pi={.sType=VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
            .stage={.sType=VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage=VK_SHADER_STAGE_COMPUTE_BIT,
                    .module=module, .pName="main"}, .layout=pass->layout};
        result=vkCreateComputePipelines(device,VK_NULL_HANDLE,1,&pi,NULL,&pass->pipeline);
        if(result!=VK_SUCCESS && error && size) snprintf(error,size,"light resolve compute pipeline: %d",result);
    }
    if (module) vkDestroyShaderModule(device,module,NULL);
    if (result==VK_SUCCESS) {
        pass->allocator=allocator;
        VkBufferCreateInfo buffer={.sType=VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,.size=16+2*KIRBY_RT_EMITTERS*64,
            .usage=VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT};
        VmaAllocationCreateInfo allocation={.usage=VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE};
        result=vmaCreateBuffer(allocator,&buffer,&allocation,&pass->history.buffer,&pass->history.allocation,NULL);
        if(result!=VK_SUCCESS && error && size) snprintf(error,size,"light resolve history allocation: %d",result);
        if(result==VK_SUCCESS) pass->history.size=buffer.size;
    }
    return result;
}

void vk_rt_light_resolve_destroy(VkDevice device, VkRtLightResolve *pass) {
    if (pass->history.buffer) vmaDestroyBuffer(pass->allocator,pass->history.buffer,pass->history.allocation);
    if (pass->pipeline) vkDestroyPipeline(device,pass->pipeline,NULL);
    if (pass->layout) vkDestroyPipelineLayout(device,pass->layout,NULL);
    if (pass->descriptors) vkDestroyDescriptorSetLayout(device,pass->descriptors,NULL);
    *pass=(VkRtLightResolve){0};
}

void vk_rt_light_resolve_record_frame(VkDevice device, VkCommandBuffer command, VkRtLightResolve *pass,
                                 VkDescriptorSet set, VkDescriptorBufferInfo moments,
                                 VkDescriptorBufferInfo lights, VkDescriptorBufferInfo families,
                                 unsigned count, uint32_t frame, float dt, bool stabilize_fire) {
    VkWriteDescriptorSet writes[4];
    VkDescriptorBufferInfo buffers[4]={moments,lights,{pass->history.buffer,0,pass->history.size},families};
    for (unsigned i=0;i<4;++i) writes[i]=(VkWriteDescriptorSet){.sType=VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
        .dstSet=set,.dstBinding=i,.descriptorCount=1,.descriptorType=VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,.pBufferInfo=&buffers[i]};
    vkUpdateDescriptorSets(device,4,writes,0,NULL);
    if (!pass->history_initialized) {
        vkCmdFillBuffer(command,pass->history.buffer,0,pass->history.size,0);
        pass->history_initialized=true;
    }
    VkMemoryBarrier2 memory={.sType=VK_STRUCTURE_TYPE_MEMORY_BARRIER_2,
        .srcStageMask=VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_CLEAR_BIT,
        .srcAccessMask=VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT | VK_ACCESS_2_TRANSFER_WRITE_BIT,
        .dstStageMask=VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
        .dstAccessMask=VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT};
    VkDependencyInfo dep={.sType=VK_STRUCTURE_TYPE_DEPENDENCY_INFO,.memoryBarrierCount=1,.pMemoryBarriers=&memory};
    vkCmdPipelineBarrier2(command,&dep);
    vkCmdBindPipeline(command,VK_PIPELINE_BIND_POINT_COMPUTE,pass->pipeline);
    vkCmdBindDescriptorSets(command,VK_PIPELINE_BIND_POINT_COMPUTE,pass->layout,0,1,&set,0,NULL);
    struct { uint32_t count, frame, enabled; float dt; } params={count,frame,stabilize_fire,dt};
    vkCmdPushConstants(command,pass->layout,VK_SHADER_STAGE_COMPUTE_BIT,0,sizeof params,&params);
    vkCmdDispatch(command,1,1,1);
    memory.srcStageMask=VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
    memory.srcAccessMask=VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;
    memory.dstStageMask=VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
    memory.dstAccessMask=VK_ACCESS_2_SHADER_STORAGE_READ_BIT;
    vkCmdPipelineBarrier2(command,&dep);
}

void vk_rt_light_resolve_record(VkDevice device, VkCommandBuffer command, VkRtLightResolve *pass,
                               VkDescriptorSet set, VkDescriptorBufferInfo moments,
                               VkDescriptorBufferInfo lights, unsigned count) {
    vk_rt_light_resolve_record_frame(device,command,pass,set,moments,lights,moments,count,0,1.0f/60,false);
}
