#include "nvn/vulkan/rt_light_tracking.h"
#include "nvn/vulkan/rt_light_resolve.h"
#include "nvn/vulkan/rt_acceleration.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

#define TRY(x) do { VkResult r=(x); if (r!=VK_SUCCESS) { fprintf(stderr,"%s: %d\n",#x,r); goto cleanup; } } while(0)

int vk_test_rt_lights(VkDevice device, VkQueue queue, unsigned family, VmaAllocator allocator,
                       const VkRtAccelerationDevice *rt) {
    int status=1;
    VkRtLightResolve pass={0};
    VkRtBuffer input={0}, output={0};
    VkDescriptorPool descriptors=VK_NULL_HANDLE;
    VkCommandPool pool=VK_NULL_HANDLE;
    VkFence fence=VK_NULL_HANDLE;
    char error[1024]="";
    TRY(vk_rt_light_resolve_create(device,allocator,&pass,error,sizeof error));
    KirbyEmitterMoments *samples;
    KirbyLocalLight *lights;
    const size_t bytes=KIRBY_RT_EMITTERS*KIRBY_RT_EMITTER_SHARDS*sizeof *samples;
    TRY(vk_rt_create_host_buffer(rt,bytes,VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,&input,(void **)&samples));
    TRY(vk_rt_create_host_buffer(rt,KIRBY_RT_EMITTERS*sizeof *lights,VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,&output,(void **)&lights));
    VkDescriptorPoolSize buffers={VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,4};
    VkDescriptorPoolCreateInfo pi={.sType=VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,.maxSets=1,.poolSizeCount=1,.pPoolSizes=&buffers};
    TRY(vkCreateDescriptorPool(device,&pi,NULL,&descriptors));
    VkDescriptorSet set;
    VkDescriptorSetAllocateInfo ai={.sType=VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,.descriptorPool=descriptors,
        .descriptorSetCount=1,.pSetLayouts=&pass.descriptors};
    TRY(vkAllocateDescriptorSets(device,&ai,&set));
    VkCommandPoolCreateInfo ci={.sType=VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,.queueFamilyIndex=family,
        .flags=VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT};
    TRY(vkCreateCommandPool(device,&ci,NULL,&pool));
    VkCommandBufferAllocateInfo bi={.sType=VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,.commandPool=pool,
        .level=VK_COMMAND_BUFFER_LEVEL_PRIMARY,.commandBufferCount=1};
    VkCommandBuffer command;
    TRY(vkAllocateCommandBuffers(device,&bi,&command));
    VkFenceCreateInfo fi={.sType=VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    TRY(vkCreateFence(device,&fi,NULL,&fence));
    for (unsigned test=0;test<9;++test) {
        memset(samples,0,bytes);
        unsigned count=test==1 ? 2 : test==2 ? 6 : test==3 ? 0 : 1;
        if(test>=5) count=2;
        for (unsigned i=0;i<count;++i) {
            KirbyEmitterMoments *s=&samples[i*KIRBY_RT_EMITTER_SHARDS];
            uint64_t weight=test==4 ? 1 : 1000;
            int64_t x=test==1 ? (i ? -4096+512 : -4096) : (-3+(int)i)*4096;
            *s=(KirbyEmitterMoments){.weight=weight,.x=weight*x,.y=weight*(uint64_t)(int64_t)-8192,
                .depth=weight*12288,.red=weight*255,.green=weight*127,.blue=0,.energy=weight*256,.maximum=768};
            if(test>=5) {
                unsigned j=test==6 || test==8 ? 1-i : i;
                s->x=weight*(uint64_t)(int64_t)(-4096+j*512);
                s->red=weight*(test<7 && j ? 181 : 255);
                s->green=weight*(test<7 ? (j ? 51 : 25) : (j ? 38 : 25));
                s->blue=weight*(test<7 && j ? 204 : 0);
                s->maximum=j ? 640 : 768;
            }

        }
        TRY(vmaFlushAllocation(allocator,input.allocation,0,VK_WHOLE_SIZE));
        TRY(vkResetCommandBuffer(command,0));
        VkCommandBufferBeginInfo begin={.sType=VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        TRY(vkBeginCommandBuffer(command,&begin));
        vk_rt_light_resolve_record(device,command,&pass,set,
                (VkDescriptorBufferInfo){input.buffer,0,VK_WHOLE_SIZE},
                (VkDescriptorBufferInfo){output.buffer,0,VK_WHOLE_SIZE},count);
        VkMemoryBarrier2 memory={.sType=VK_STRUCTURE_TYPE_MEMORY_BARRIER_2,
            .srcStageMask=VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,.srcAccessMask=VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
            .dstStageMask=VK_PIPELINE_STAGE_2_HOST_BIT,.dstAccessMask=VK_ACCESS_2_HOST_READ_BIT};
        VkDependencyInfo dependency={.sType=VK_STRUCTURE_TYPE_DEPENDENCY_INFO,.memoryBarrierCount=1,.pMemoryBarriers=&memory};
        vkCmdPipelineBarrier2(command,&dependency);
        TRY(vkEndCommandBuffer(command));
        TRY(vkResetFences(device,1,&fence));
        VkSubmitInfo submit={.sType=VK_STRUCTURE_TYPE_SUBMIT_INFO,.commandBufferCount=1,.pCommandBuffers=&command};
        TRY(vkQueueSubmit(queue,1,&submit,fence));
        TRY(vkWaitForFences(device,1,&fence,VK_TRUE,30000000000ull));
        TRY(vmaInvalidateAllocation(allocator,output.allocation,0,VK_WHOLE_SIZE));
        if(test>=5) {
            unsigned observed=0; bool orange=false,violet=false;
            for(unsigned i=0;i<KIRBY_RT_EMITTERS;++i) if(lights[i].color_energy[3]>0) {
                ++observed;
                const KirbyLocalLight *l=&lights[i];
                orange|=l->color_energy[0]==1.0f && l->color_energy[2]==0 && l->color_energy[3]==3;
                violet|=fabsf(l->color_energy[0]-181.0f/255)<1e-5 && fabsf(l->color_energy[2]-.8f)<1e-5 && l->color_energy[3]==2.5f;
            }
            if(test<7 ? observed!=2 || !orange || !violet :
                observed!=1 || lights[0].color_energy[3]!=3.0f || fabsf(lights[0].color_energy[1]-31.5f/255)>1e-5) {
                fprintf(stderr,"Emitter color identity failed for case %u, sources %u\n",test,observed); goto cleanup;
            }
            continue;
        }
        unsigned observed=0;
        for (unsigned i=0;i<KIRBY_RT_EMITTERS;++i) if (lights[i].color_energy[3]>0) {
            ++observed;
            if (lights[i].color_energy[3]!=3.0f || fabsf(lights[i].position[1]+2.0f)>0.00001f ||
                fabsf(lights[i].position[2]-3.0f)>0.00001f) {
                fprintf(stderr,"Current-frame resolve %u: radiance %g, xyz %g/%g/%g\n",test,
                        lights[i].color_energy[3],lights[i].position[0],lights[i].position[1],lights[i].position[2]); goto cleanup;
            }
        }
        unsigned expected=test==2 ? 6 : test==3 ? 0 : 1;
        if (observed!=expected || (test==1 && fabsf(lights[0].position[0]+0.9375f)>0.0001f)) {
            fprintf(stderr,"Resolve %u: expected %u sources, got %u, x=%g\n",test,expected,observed,lights[0].position[0]);
            goto cleanup;
        }
    }
    puts("GPU light resolve passed (same-frame full peak, negative world coordinates, duplicate layers, six sources,\n"
         "  immediate disappearance and a one-sample source at full radiance).");
    if(!kirby_rt_reflective_material(UINT64_C(0xd4b383cc5015de93),UINT64_C(0xcc947aee07bf46ba)) ||
       kirby_rt_reflective_material(UINT64_C(0x42cf601bb0271538),UINT64_C(0x5c8d7a8e7beae3d9))) {
        fputs("Reflective material/emissive particle classification failed.\n",stderr); goto cleanup;
    }
    puts("Light color identity passed (orange and violet remain independent at close range,\n"
         "  reordered draws, compatible-hue averaging at full peak, reflected material excluded).");
    status=0;
cleanup:
    if (error[0]) fputs(error,stderr);
    vkDeviceWaitIdle(device);
    if (fence) vkDestroyFence(device,fence,NULL);
    if (pool) vkDestroyCommandPool(device,pool,NULL);
    if (descriptors) vkDestroyDescriptorPool(device,descriptors,NULL);
    vk_rt_destroy_buffer(rt,&input);
    vk_rt_destroy_buffer(rt,&output);
    vk_rt_light_resolve_destroy(device,&pass);
    return status;
}
