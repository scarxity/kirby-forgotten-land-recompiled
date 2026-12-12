// Run the production lighting shader on synthetic blocked and unblocked surfaces.
#include "nvn/vulkan/rt_acceleration.h"
#include "nvn/vulkan/rt_shadow.h"
#include "nvn/vulkan/rt_secondary_ray.h"
#include "nvn/vulkan/rt_light_limits.h"
#include "nvn/vulkan/rt_local_lights.h"
#include <shaderc/shaderc.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TRY(x) do { VkResult r=(x); if(r!=VK_SUCCESS) { fprintf(stderr,"%s: %d\n",#x,r); goto cleanup; } } while(0)
enum { LIMIT_CASES=32 };

static VkResult limit_pipeline(VkDevice device,VkPipelineLayout layout,VkPipeline *pipeline) {
    const char *header="#version 460\n#extension GL_EXT_ray_query : require\n"
        "layout(local_size_x=64) in;\nlayout(set=0,binding=0) uniform accelerationStructureEXT casters;\n"
        "layout(std430,set=0,binding=1) writeonly buffer Output { vec4 results[]; };\n"
        "layout(push_constant) uniform Count { uint count; };\n"
        "#define kirby_shadow_scene casters\n"
        "vec4 limits=vec4(8,3,2,0), kirby_emitter_options=vec4(32,1,0,0);\n"
        "#define KIRBY_RT_LIGHT_LIMITS limits\n"
        "#define KIRBY_HAS_RT_REFLECTIONS\nconst vec4 kirby_rt_strength=vec4(1);\n"
        "struct KirbyLocalLight { vec4 position; vec4 color_energy; vec4 stability; };\n"
        "KirbyLocalLight kirby_emitters[128]; uint shadow_queries=0u;\n";
    const char *main="void main() { uint i=gl_GlobalInvocationID.x; if(i>=count) return;\n"
        "vec3 p=vec3(2.8,0,.02); uint lights=32u; bool reverse=i==13u || i==27u;\n"
        "if(i<12u) { limits=vec4(i/3u==0u ? 4 : i/3u==1u ? 8 : i/3u==2u ? 16 : 128,1u+2u*(i%3u),0,0); }\n"
        "if(i==12u || i==13u || i==26u || i==27u) limits=vec4(4,3,0,0);\n"
        "if(i>=14u && i<=21u) lights=1u;\n"
        "if(i==14u || i==17u) limits.z=0.0;\n"
        "if(i==18u || i==22u) lights=0u;\n"
        "if(i>=19u && i<=21u) { p=vec3(0,0,.02); limits.y=1.0+2.0*float(i-19u); }\n"
        "for(uint n=0u;n<lights;++n) { uint j=reverse ? lights-1u-n : n;\n"
        " vec3 color=vec3(1,.5,.25); float energy=3.0;\n"
        " if(i==12u || i==13u) color=vec3(.2+.02*float(j),1,.25);\n"
        " if(i==16u || i==17u) energy=.05;\n"
        " if(i==26u || i==27u) { color=j==31u ? vec3(1,0,0) : vec3(0,.01,0); energy=j==31u ? 3.0 : .01; }\n"
        " kirby_emitters[n]=KirbyLocalLight(vec4(p+vec3(float(j)*.005,0,.65),.09),vec4(color,energy),vec4(0));\n"
        "}\n"
        "kirby_emitter_options.x=float(lights);\n"
        "vec3 value=kirby_local_lighting(p,mat3(1),p,vec3(0,0,1),vec3(1),vec3(0,0,-1),1.0,.015);\n"
        "if(i==23u) value=kirby_rt_limit_radiance(vec3(100,50,25),2.0);\n"
        "if(i==24u) value=kirby_rt_limit_radiance(vec3(1.0-.0001),2.0);\n"
        "if(i==25u) value=kirby_rt_limit_radiance(vec3(1.0+.0001),2.0);\n"
        "if(i==28u) value=kirby_rt_limit_radiance(vec3(uintBitsToFloat(0x7fc00000u)),2.0);\n"
        "if(i==29u) value=kirby_rt_limit_radiance(vec3(12,6,3),0.0);\n"
        "if(i==30u) value=kirby_rt_limit_radiance(vec3(100),1.0);\n"
        "if(i==31u) value=kirby_rt_limit_radiance(vec3(100),4.0);\n"
        "results[i]=vec4(value,float(shadow_queries)); }\n";
    // Instrument actual visibility queries, keeping the production ray flags,
    // culling, distances, selection and brightness functions intact.
    const char *needle="    rayQueryProceedEXT(shadow);\n";
    const char *point=strstr(vk_rt_local_lights_glsl,needle);
    if(!point) return VK_ERROR_INITIALIZATION_FAILED;
    size_t size=strlen(header)+strlen(main)+strlen(vk_rt_secondary_ray_glsl)+
        strlen(vk_rt_light_limits_glsl)+strlen(vk_rt_local_lights_glsl)+64;
    char *source=malloc(size);
    if(!source) return VK_ERROR_OUT_OF_HOST_MEMORY;
    snprintf(source,size,"%s%s%s%.*s    ++shadow_queries;\n%s%s",header,vk_rt_secondary_ray_glsl,
        vk_rt_light_limits_glsl,(int)(point-vk_rt_local_lights_glsl),vk_rt_local_lights_glsl,point,main);
    shaderc_compiler_t compiler=shaderc_compiler_initialize();
    shaderc_compile_options_t options=shaderc_compile_options_initialize();
    shaderc_compile_options_set_target_env(options,shaderc_target_env_vulkan,shaderc_env_version_vulkan_1_3);
    shaderc_compilation_result_t shader=shaderc_compile_into_spv(compiler,source,strlen(source),
        shaderc_compute_shader,"rt_light_limits.comp","main",options);
    free(source);
    VkResult result=VK_ERROR_INITIALIZATION_FAILED;
    if(shader && shaderc_result_get_compilation_status(shader)==shaderc_compilation_status_success) {
        VkShaderModule module;
        VkShaderModuleCreateInfo mi={.sType=VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
            .codeSize=shaderc_result_get_length(shader),.pCode=(const uint32_t *)shaderc_result_get_bytes(shader)};
        result=vkCreateShaderModule(device,&mi,NULL,&module);
        if(result==VK_SUCCESS) {
            VkComputePipelineCreateInfo pi={.sType=VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
                .stage={.sType=VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,.stage=VK_SHADER_STAGE_COMPUTE_BIT,
                        .module=module,.pName="main"},.layout=layout};
            result=vkCreateComputePipelines(device,VK_NULL_HANDLE,1,&pi,NULL,pipeline);
            vkDestroyShaderModule(device,module,NULL);
        }
    } else if(shader) fputs(shaderc_result_get_error_message(shader),stderr);
    if(shader) shaderc_result_release(shader);
    shaderc_compile_options_release(options); shaderc_compiler_release(compiler);
    return result;
}

int vk_test_rt_light_limits(VkDevice device,VkQueue queue,unsigned family,
                           const VkRtAccelerationDevice *rt,const VkRtShadowPass *pass,VkAccelerationStructureKHR scene) {
    int status=1;
    VkRtBuffer input={0},output={0};
    VkPipeline pipeline=VK_NULL_HANDLE;
    VkDescriptorPool pool=VK_NULL_HANDLE;
    VkCommandPool commands=VK_NULL_HANDLE;
    VkFence fence=VK_NULL_HANDLE;
    float (*values)[4];
    void *mapped_input;
    TRY(vk_rt_create_host_buffer(rt,LIMIT_CASES*sizeof(VkRtShadowRay),VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,&input,&mapped_input));
    memset(mapped_input,0,input.size);
    TRY(vmaFlushAllocation(rt->allocator,input.allocation,0,VK_WHOLE_SIZE));
    TRY(vk_rt_create_host_buffer(rt,LIMIT_CASES*sizeof *values,VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,&output,(void **)&values));
    TRY(limit_pipeline(device,pass->layout,&pipeline));
    VkDescriptorPoolSize sizes[]={{VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR,1},{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,2}};
    VkDescriptorPoolCreateInfo pi={.sType=VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,.maxSets=1,.poolSizeCount=2,.pPoolSizes=sizes};
    TRY(vkCreateDescriptorPool(device,&pi,NULL,&pool));
    VkDescriptorSet set;
    VkDescriptorSetAllocateInfo ai={.sType=VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,.descriptorPool=pool,
        .descriptorSetCount=1,.pSetLayouts=&pass->descriptors};
    TRY(vkAllocateDescriptorSets(device,&ai,&set));
    VkCommandPoolCreateInfo ci={.sType=VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,.queueFamilyIndex=family};
    TRY(vkCreateCommandPool(device,&ci,NULL,&commands));
    VkCommandBuffer command;
    VkCommandBufferAllocateInfo bi={.sType=VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,.commandPool=commands,
        .level=VK_COMMAND_BUFFER_LEVEL_PRIMARY,.commandBufferCount=1};
    TRY(vkAllocateCommandBuffers(device,&bi,&command));
    VkCommandBufferBeginInfo begin={.sType=VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    TRY(vkBeginCommandBuffer(command,&begin));
    // The test writes vec4s rather than the shadow pass's uint visibility values.
    VkWriteDescriptorSetAccelerationStructureKHR as={.sType=VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_ACCELERATION_STRUCTURE_KHR,
        .accelerationStructureCount=1,.pAccelerationStructures=&scene};
    VkDescriptorBufferInfo full_input={input.buffer,0,input.size};
    VkDescriptorBufferInfo full_output={output.buffer,0,output.size};
    VkWriteDescriptorSet writes[]={
        {.sType=VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,.dstSet=set,.dstBinding=0,
         .descriptorType=VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR,.descriptorCount=1,.pNext=&as},
        {.sType=VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,.dstSet=set,.dstBinding=1,
         .descriptorType=VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,.descriptorCount=1,.pBufferInfo=&full_output},
        {.sType=VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,.dstSet=set,.dstBinding=2,
         .descriptorType=VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,.descriptorCount=1,.pBufferInfo=&full_input}};
    vkUpdateDescriptorSets(device,3,writes,0,NULL);
    vkCmdBindPipeline(command,VK_PIPELINE_BIND_POINT_COMPUTE,pipeline);
    vkCmdBindDescriptorSets(command,VK_PIPELINE_BIND_POINT_COMPUTE,pass->layout,0,1,&set,0,NULL);
    uint32_t count=LIMIT_CASES;
    vkCmdPushConstants(command,pass->layout,VK_SHADER_STAGE_COMPUTE_BIT,0,sizeof count,&count);
    vkCmdDispatch(command,(LIMIT_CASES+63)/64,1,1);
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
    TRY(vmaInvalidateAllocation(rt->allocator,output.allocation,0,VK_WHOLE_SIZE));
    for(unsigned i=0;i<LIMIT_CASES;++i) for(unsigned c=0;c<4;++c)
        if(!isfinite(values[i][c])) { fprintf(stderr,"Nonfinite light-limit result %u/%u\n",i,c); goto cleanup; }
    for(unsigned i=0;i<12;++i) {
        unsigned lights=(i/3)==0 ? 4 : (i/3)==1 ? 8 : (i/3)==2 ? 16 : 32;
        unsigned queries=lights*(1+2*(i%3));
        if(values[i][3]!=queries || !(values[i][0]>0)) {
            fprintf(stderr,"Light budget %u: expected %u real queries, got %g (light %g)\n",i,queries,values[i][3],values[i][0]); goto cleanup;
        }
    }
    for(unsigned c=0;c<3;++c) if(fabsf(values[12][c]-values[13][c])>0.0001f ||
        fabsf(values[26][c]-values[27][c])>0.0001f) { fputs("Draw order changed selected lights\n",stderr); goto cleanup; }
    if(!(values[14][0]>2) || !(values[15][0]>1 && values[15][0]<2) ||
       fabsf(values[16][0]-values[17][0])>0.00001f || !(values[16][0]>0) ||
       !(values[26][0]>1)) { fputs("Peak limiting weakened ordinary light or missed a late bright source\n",stderr); goto cleanup; }
    for(unsigned i=18;i<=22;++i) for(unsigned c=0;c<3;++c)
        if(values[i][c]!=0) { fprintf(stderr,"Empty/blocked source leaked light %u\n",i); goto cleanup; }
    if(!(values[23][0]<2 && values[23][0]>1) || fabsf(values[23][1]/values[23][0]-.5)>0.00001 ||
       fabsf(values[23][2]/values[23][0]-.25)>0.00001 || fabsf(values[24][0]-values[25][0])>.00021 ||
       values[28][0]!=0 || values[29][0]!=12 || !(values[30][0]<1 && values[30][0]>.5) ||
       !(values[31][0]<4 && values[31][0]>2)) { fputs("HDR ceiling continuity/color/override failed\n",stderr); goto cleanup; }
    puts("GPU light limits passed (4/8/16/all lights, 1/3/5 real shadow queries per light, contribution priority,\n"
         "  draw-order stability, soft HDR ceiling, preserved ordinary light/color, blocked/empty sources stay dark).");
    status=0;
cleanup:
    vkDeviceWaitIdle(device);
    if(fence) vkDestroyFence(device,fence,NULL);
    if(commands) vkDestroyCommandPool(device,commands,NULL);
    if(pool) vkDestroyDescriptorPool(device,pool,NULL);
    if(pipeline) vkDestroyPipeline(device,pipeline,NULL);
    vk_rt_destroy_buffer(rt,&input); vk_rt_destroy_buffer(rt,&output);
    return status;
}
