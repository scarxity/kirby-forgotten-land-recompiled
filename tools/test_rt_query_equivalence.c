#include "nvn/vulkan/rt_acceleration.h"
#include "nvn/vulkan/rt_shadow.h"
#include "nvn/vulkan/rt_soft_shadow.h"
#include "nvn/vulkan/rt_secondary_ray.h"
#include "rt_query_reference.h"
#include <shaderc/shaderc.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TRY(x) do { VkResult r=(x); if (r!=VK_SUCCESS) { fprintf(stderr,"%s: %d\n",#x,r); goto cleanup; } } while(0)
enum { COUNT=8192 };

static VkResult query_pipeline(VkDevice device, VkPipelineLayout layout, bool reference, VkPipeline *pipeline) {
    const char *soft=reference ? reference_vk_rt_soft_shadow_glsl : vk_rt_soft_shadow_glsl;
    const char *secondary=reference ? reference_vk_rt_secondary_ray_glsl : vk_rt_secondary_ray_glsl;
    const char *header="#version 460\n#extension GL_EXT_ray_query : require\n"
        "layout(local_size_x=64) in;\nlayout(set=0,binding=0) uniform accelerationStructureEXT scene;\n"
        "struct Probe { vec4 receiver; vec4 slope; };\n"
        "layout(std430,set=0,binding=2) readonly buffer Input { Probe probes[]; };\n"
        "layout(std430,set=0,binding=1) writeonly buffer Output { vec4 result[]; };\n"
        "layout(push_constant) uniform Count { uint count; };\n";
    const char *main="void main() { uint i=gl_GlobalInvocationID.x; if(i>=count) return;\n"
        "Probe p=probes[i]; float center;\n"
        "float visible=rt_soft_visibility(scene,p.receiver.xyz,p.slope.xy,p.receiver.w,center);\n"
        "vec3 origin=vec3(p.receiver.xy,p.slope.z); vec3 direction=vec3(p.slope.xy-0.15,p.slope.w);\n"
        "float distance=rt_secondary_distance(scene,origin,direction,4.0,(i&1u)!=0u);\n"
        "result[i]=vec4(visible,center,distance,1.0); }\n";
    size_t size=strlen(header)+strlen(soft)+strlen(secondary)+strlen(main)+1;
    char *source=malloc(size);
    if(!source) return VK_ERROR_OUT_OF_HOST_MEMORY;
    snprintf(source,size,"%s%s%s%s",header,soft,secondary,main);
    shaderc_compiler_t compiler=shaderc_compiler_initialize();
    shaderc_compile_options_t options=shaderc_compile_options_initialize();
    shaderc_compile_options_set_target_env(options,shaderc_target_env_vulkan,shaderc_env_version_vulkan_1_3);
    shaderc_compilation_result_t shader=shaderc_compile_into_spv(compiler,source,strlen(source),
        shaderc_compute_shader,"query_equivalence.comp","main",options);
    free(source);
    VkResult status=VK_ERROR_INITIALIZATION_FAILED;
    if(shader && shaderc_result_get_compilation_status(shader)==shaderc_compilation_status_success) {
        VkShaderModule module;
        VkShaderModuleCreateInfo mi={.sType=VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
            .codeSize=shaderc_result_get_length(shader),.pCode=(const uint32_t *)shaderc_result_get_bytes(shader)};
        status=vkCreateShaderModule(device,&mi,NULL,&module);
        if(status==VK_SUCCESS) {
            VkComputePipelineCreateInfo pi={.sType=VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
                .stage={.sType=VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,.stage=VK_SHADER_STAGE_COMPUTE_BIT,
                    .module=module,.pName="main"},.layout=layout};
            status=vkCreateComputePipelines(device,VK_NULL_HANDLE,1,&pi,NULL,pipeline);
            vkDestroyShaderModule(device,module,NULL);
        }
    } else if(shader) fputs(shaderc_result_get_error_message(shader),stderr);
    if(shader) shaderc_result_release(shader);
    shaderc_compile_options_release(options); shaderc_compiler_release(compiler);
    return status;
}

int vk_test_rt_query_equivalence(VkDevice device,VkQueue queue,unsigned family,
                                const VkRtAccelerationDevice *rt,const VkRtShadowPass *pass,VkAccelerationStructureKHR scene) {
    int status=1;
    VkRtBuffer input={0}, output[2]={{0}};
    VkRtShadowRay *probes;
    float (*values[2])[4];
    VkPipeline pipelines[2]={0};
    VkDescriptorPool pool=VK_NULL_HANDLE;
    VkCommandPool commands=VK_NULL_HANDLE;
    VkFence fence=VK_NULL_HANDLE;
    TRY(vk_rt_create_host_buffer(rt,COUNT*sizeof *probes,VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,&input,(void **)&probes));
    uint32_t rng=0x5ca1ab1e;
    for(unsigned i=0;i<COUNT;++i) {
        float u[8];
        for(unsigned j=0;j<8;++j) { rng=rng*1664525u+1013904223u; u[j]=(rng>>8)*(1.0f/16777216.0f); }
        probes[i]=(VkRtShadowRay){.origin_tmin={u[0]*2.4f-1.2f,u[1]*2.4f-1.2f,u[2]*1.3f,0.0001f+u[3]*0.001f},
            .direction_tmax={u[4]*0.4f,u[5]*0.4f,u[6]*1.4f-0.2f,(i&2 ? -1.0f:1.0f)*(0.2f+u[7]*2.0f)}};
    }
    // Explicit bias, penumbra, zero-radius and clipped side-entry probes.
    probes[0]=(VkRtShadowRay){.origin_tmin={0.52f,0,0.505f,0.0001f},.direction_tmax={0.25f,0.25f,0.1f,1}};
    probes[1]=(VkRtShadowRay){.origin_tmin={0.52f,0,0.95f,0.0001f},.direction_tmax={0.25f,0.25f,0.1f,1}};
    probes[2]=(VkRtShadowRay){.origin_tmin={0,0,0.50005f,0.0001f},.direction_tmax={0,0,0.1f,1}};
    TRY(vmaFlushAllocation(rt->allocator,input.allocation,0,VK_WHOLE_SIZE));
    for(unsigned i=0;i<2;++i) {
        TRY(vk_rt_create_host_buffer(rt,COUNT*sizeof *values[i],VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,&output[i],(void **)&values[i]));
        TRY(query_pipeline(device,pass->layout,i==0,&pipelines[i]));
    }
    VkDescriptorPoolSize sizes[]={{VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR,2},{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,4}};
    VkDescriptorPoolCreateInfo pi={.sType=VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,.maxSets=2,.poolSizeCount=2,.pPoolSizes=sizes};
    TRY(vkCreateDescriptorPool(device,&pi,NULL,&pool));
    VkDescriptorSet sets[2]; VkDescriptorSetLayout layouts[]={pass->descriptors,pass->descriptors};
    VkDescriptorSetAllocateInfo ai={.sType=VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,.descriptorPool=pool,
        .descriptorSetCount=2,.pSetLayouts=layouts};
    TRY(vkAllocateDescriptorSets(device,&ai,sets));
    VkCommandPoolCreateInfo ci={.sType=VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,.queueFamilyIndex=family};
    TRY(vkCreateCommandPool(device,&ci,NULL,&commands));
    VkCommandBuffer command;
    VkCommandBufferAllocateInfo bi={.sType=VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,.commandPool=commands,
        .level=VK_COMMAND_BUFFER_LEVEL_PRIMARY,.commandBufferCount=1};
    TRY(vkAllocateCommandBuffers(device,&bi,&command));
    VkCommandBufferBeginInfo begin={.sType=VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    TRY(vkBeginCommandBuffer(command,&begin));
    for(unsigned i=0;i<2;++i) {
        VkWriteDescriptorSetAccelerationStructureKHR as={.sType=VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_ACCELERATION_STRUCTURE_KHR,
            .accelerationStructureCount=1,.pAccelerationStructures=&scene};
        VkDescriptorBufferInfo full_input={input.buffer,0,input.size};
        VkDescriptorBufferInfo full_output={output[i].buffer,0,output[i].size};
        VkWriteDescriptorSet writes[]={
            {.sType=VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,.dstSet=sets[i],.dstBinding=0,
             .descriptorType=VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR,.descriptorCount=1,.pNext=&as},
            {.sType=VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,.dstSet=sets[i],.dstBinding=1,
             .descriptorType=VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,.descriptorCount=1,.pBufferInfo=&full_output},
            {.sType=VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,.dstSet=sets[i],.dstBinding=2,
             .descriptorType=VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,.descriptorCount=1,.pBufferInfo=&full_input}};
        vkUpdateDescriptorSets(device,3,writes,0,NULL);
        vkCmdBindPipeline(command,VK_PIPELINE_BIND_POINT_COMPUTE,pipelines[i]);
        vkCmdBindDescriptorSets(command,VK_PIPELINE_BIND_POINT_COMPUTE,pass->layout,0,1,&sets[i],0,NULL);
        uint32_t count=COUNT;
        vkCmdPushConstants(command,pass->layout,VK_SHADER_STAGE_COMPUTE_BIT,0,sizeof count,&count);
        vkCmdDispatch(command,(COUNT+63)/64,1,1);
    }
    VkMemoryBarrier2 memory={.sType=VK_STRUCTURE_TYPE_MEMORY_BARRIER_2,.srcStageMask=VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
        .srcAccessMask=VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,.dstStageMask=VK_PIPELINE_STAGE_2_HOST_BIT,.dstAccessMask=VK_ACCESS_2_HOST_READ_BIT};
    VkDependencyInfo dependency={.sType=VK_STRUCTURE_TYPE_DEPENDENCY_INFO,.memoryBarrierCount=1,.pMemoryBarriers=&memory};
    vkCmdPipelineBarrier2(command,&dependency);
    TRY(vkEndCommandBuffer(command));
    VkFenceCreateInfo fi={.sType=VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    TRY(vkCreateFence(device,&fi,NULL,&fence));
    VkSubmitInfo si={.sType=VK_STRUCTURE_TYPE_SUBMIT_INFO,.commandBufferCount=1,.pCommandBuffers=&command};
    TRY(vkQueueSubmit(queue,1,&si,fence));
    TRY(vkWaitForFences(device,1,&fence,VK_TRUE,30000000000ull));
    for(unsigned i=0;i<2;++i) TRY(vmaInvalidateAllocation(rt->allocator,output[i].allocation,0,VK_WHOLE_SIZE));
    unsigned mismatches=0, shadowed=0, hits=0;
    for(unsigned i=0;i<COUNT;++i) {
        shadowed+=values[0][i][0]<1.0f;
        hits+=values[0][i][2]>=0.0f;
    }
    if(!shadowed || !hits) { fputs("Ray-equivalence fixture did not exercise hits and shadows\n",stderr); goto cleanup; }
    for(unsigned i=0;i<COUNT;++i) for(unsigned c=0;c<3;++c) {
        float a=values[0][i][c], b=values[1][i][c];
        float tolerance=c==2 ? 0.00001f*fmaxf(1.0f,fabsf(a)) : 0.000001f;
        if(!isfinite(a)||!isfinite(b)||fabsf(a-b)>tolerance) {
            if(mismatches++<8) fprintf(stderr,"Ray equivalence probe %u component %u: before %.9g after %.9g\n",i,c,a,b);
        }
    }
    if(mismatches) { fprintf(stderr,"%u ray-equivalence mismatches\n",mismatches); goto cleanup; }
    puts("GPU ray equivalence passed (8192 probes: all 13 shadow samples retained, same visibility, bias and closest hit). ");
    status=0;
cleanup:
    vkDeviceWaitIdle(device);
    if(fence) vkDestroyFence(device,fence,NULL);
    if(commands) vkDestroyCommandPool(device,commands,NULL);
    if(pool) vkDestroyDescriptorPool(device,pool,NULL);
    for(unsigned i=0;i<2;++i) { if(pipelines[i]) vkDestroyPipeline(device,pipelines[i],NULL); vk_rt_destroy_buffer(rt,&output[i]); }
    vk_rt_destroy_buffer(rt,&input);
    return status;
}
