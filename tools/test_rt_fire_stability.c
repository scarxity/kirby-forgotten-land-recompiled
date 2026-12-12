// Exercise the real GPU resolve over time; the test clock is independent of FPS.
#include "nvn/vulkan/rt_light_tracking.h"
#include "nvn/vulkan/rt_light_resolve.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

typedef struct {
    VkDevice device;
    VkQueue queue;
    const VkRtAccelerationDevice *rt;
    VkRtLightResolve pass;
    VkRtBuffer input, output, ids;
    KirbyEmitterMoments *samples;
    KirbyLocalLight *lights;
    uint64_t *families;
    VkDescriptorPool descriptors;
    VkDescriptorSet set;
    VkCommandPool commands;
    VkCommandBuffer command;
    VkFence fence;
    float source_energy;
    bool known_flame;
} FireFixture;

#define TRY(x) do { VkResult r=(x); if(r!=VK_SUCCESS) { fprintf(stderr,"%s: %d\n",#x,r); goto cleanup; } } while(0)
static VkResult fire_frame(FireFixture *f,unsigned frame,float dt,unsigned count,bool enabled,unsigned color,
                           float center,bool reverse,bool new_family) {
    memset(f->samples,0,(size_t)f->input.size);
    memset(f->families,0,(size_t)f->ids.size);
    uint64_t energy=(uint64_t)llround(f->source_energy*256);
    for(unsigned i=0;i<count;++i) {
        unsigned j=reverse ? count-1-i : i;
        float x=center+(count==1 ? 0.0f : ((float)j-1)*0.5f);
        const uint64_t w=1000;
        f->samples[i*KIRBY_RT_EMITTER_SHARDS]=(KirbyEmitterMoments){.weight=w,
            .x=w*(uint64_t)(int64_t)llround(x*4096),.depth=w*4096,
            .red=w*(color==1 || color==3 ? 25 : 255),.green=w*(color==2 || color==3 ? 255 : 51),
            .blue=w*(color==1 || color==2 ? 255 : 0),.energy=w*energy,.maximum=energy};
        f->families[i]=new_family && j==count-1 ? 0x1234 : f->known_flame ? UINT64_C(0x33c67d8cb4d1e953) : 0x5678;
    }
    VkResult result=vmaFlushAllocation(f->rt->allocator,f->input.allocation,0,VK_WHOLE_SIZE);
    if(result!=VK_SUCCESS) return result;
    result=vmaFlushAllocation(f->rt->allocator,f->ids.allocation,0,VK_WHOLE_SIZE);
    if(result!=VK_SUCCESS) return result;
    result=vkResetCommandBuffer(f->command,0); if(result!=VK_SUCCESS) return result;
    VkCommandBufferBeginInfo begin={.sType=VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    result=vkBeginCommandBuffer(f->command,&begin); if(result!=VK_SUCCESS) return result;
    vk_rt_light_resolve_record_frame(f->device,f->command,&f->pass,f->set,
        (VkDescriptorBufferInfo){f->input.buffer,0,f->input.size},
        (VkDescriptorBufferInfo){f->output.buffer,0,f->output.size},
        (VkDescriptorBufferInfo){f->ids.buffer,0,f->ids.size},count,frame,dt,enabled);
    VkMemoryBarrier2 memory={.sType=VK_STRUCTURE_TYPE_MEMORY_BARRIER_2,
        .srcStageMask=VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,.srcAccessMask=VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
        .dstStageMask=VK_PIPELINE_STAGE_2_HOST_BIT,.dstAccessMask=VK_ACCESS_2_HOST_READ_BIT};
    VkDependencyInfo dependency={.sType=VK_STRUCTURE_TYPE_DEPENDENCY_INFO,.memoryBarrierCount=1,.pMemoryBarriers=&memory};
    vkCmdPipelineBarrier2(f->command,&dependency);
    result=vkEndCommandBuffer(f->command); if(result!=VK_SUCCESS) return result;
    result=vkResetFences(f->device,1,&f->fence); if(result!=VK_SUCCESS) return result;
    VkSubmitInfo submit={.sType=VK_STRUCTURE_TYPE_SUBMIT_INFO,.commandBufferCount=1,.pCommandBuffers=&f->command};
    result=vkQueueSubmit(f->queue,1,&submit,f->fence); if(result!=VK_SUCCESS) return result;
    result=vkWaitForFences(f->device,1,&f->fence,VK_TRUE,30000000000ull); if(result!=VK_SUCCESS) return result;
    return vmaInvalidateAllocation(f->rt->allocator,f->output.allocation,0,VK_WHOLE_SIZE);
}

static float fire_power(FireFixture *f,bool corrected,float *confidence) {
    float sum=0; *confidence=0;
    for(unsigned i=0;i<KIRBY_RT_EMITTERS;++i) {
        const KirbyLocalLight *p=&f->lights[i];
        if(!(p->color_energy[3]>0)) continue;
        float gain=corrected && p->stability[3]>0 ? p->stability[0] : 1;
        sum+=p->color_energy[0]*p->color_energy[3]*gain;
        *confidence=fmaxf(*confidence,p->stability[3]);
    }
    return sum;
}

int vk_test_rt_fire_stability(VkDevice device,VkQueue queue,unsigned family,const VkRtAccelerationDevice *rt) {
    FireFixture f={.device=device,.queue=queue,.rt=rt,.source_energy=3};
    int status=1;
    char error[1024]="";
    TRY(vk_rt_light_resolve_create(device,rt->allocator,&f.pass,error,sizeof error));
    TRY(vk_rt_create_host_buffer(rt,KIRBY_RT_EMITTERS*KIRBY_RT_EMITTER_SHARDS*sizeof *f.samples,
        VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,&f.input,(void **)&f.samples));
    TRY(vk_rt_create_host_buffer(rt,KIRBY_RT_EMITTERS*sizeof *f.lights,
        VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,&f.output,(void **)&f.lights));
    TRY(vk_rt_create_host_buffer(rt,KIRBY_RT_EMITTERS*sizeof *f.families,
        VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,&f.ids,(void **)&f.families));
    VkDescriptorPoolSize buffers={VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,4};
    VkDescriptorPoolCreateInfo pi={.sType=VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,.maxSets=1,.poolSizeCount=1,.pPoolSizes=&buffers};
    TRY(vkCreateDescriptorPool(device,&pi,NULL,&f.descriptors));
    VkDescriptorSetAllocateInfo ai={.sType=VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,.descriptorPool=f.descriptors,
        .descriptorSetCount=1,.pSetLayouts=&f.pass.descriptors};
    TRY(vkAllocateDescriptorSets(device,&ai,&f.set));
    VkCommandPoolCreateInfo ci={.sType=VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,.queueFamilyIndex=family,
        .flags=VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT};
    TRY(vkCreateCommandPool(device,&ci,NULL,&f.commands));
    VkCommandBufferAllocateInfo bi={.sType=VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,.commandPool=f.commands,
        .level=VK_COMMAND_BUFFER_LEVEL_PRIMARY,.commandBufferCount=1};
    TRY(vkAllocateCommandBuffers(device,&bi,&f.command));
    VkFenceCreateInfo fi={.sType=VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    TRY(vkCreateFence(device,&fi,NULL,&f.fence));
    double attenuation[2]={0};
    for(unsigned mode=0;mode<14;++mode) {
        unsigned hz=mode==6 ? 30 : 60;
        float dt=1.0f/hz;
        double before=0,after=0,variation_before=0,variation_after=0;
        float last_before=0,last_after=0,confidence=0;
        unsigned measured=0;
        for(unsigned t=0;t<hz*3;++t) {
            bool rapid=mode>=4;
            f.known_flame=mode>=11;
            unsigned block=rapid ? (hz==30 ? 1 : 2) : hz/4;
            unsigned count=mode==0 || mode==10 || mode==13 ? 1 : (t/block)%2 ? 3 : 1;
            bool enabled=mode!=5;
            unsigned color=mode==1 || mode==7 || mode==10 || mode==12 ? 1 : mode==8 ? 2 : mode==9 ? 3 : 0;
            f.source_energy=(mode==10 || mode>=11) && (t/block)%2 ? 0.75f : 3.0f;
            float center=mode==2 ? (float)t*dt*4.8f : 0;
            TRY(fire_frame(&f,1000+mode*1000+t,dt,count,enabled,color,center,t%2,false));
            float raw=fire_power(&f,false,&confidence),value=fire_power(&f,true,&confidence);
            if(!(isfinite(raw)&&isfinite(value))) { fputs("Nonfinite fire correction\n",stderr); goto cleanup; }
            if(!rapid || !enabled || mode==10 || mode==12 || mode==13) {
                if(confidence!=0 || raw!=value) { fprintf(stderr,"Stable/slow/moving/blue/disabled light filtered, mode %u\n",mode); goto cleanup; }
            }
            if(t>=hz) {
                before+=raw; after+=value; ++measured;
                if(t>hz) { variation_before+=fabsf(raw-last_before); variation_after+=fabsf(value-last_after); }
            }
            last_before=raw; last_after=value;
        }
        if(mode==4 || mode==6 || (mode>=7 && mode<=9) || mode==11) {
            double ratio=variation_after/variation_before;
            if(!(confidence>.95 && ratio<.35 && fabs(after/before-1)<.05)) {
                fprintf(stderr,"Fire sequence %u: confidence %.3f, fluctuation ratio %.3f, mean ratio %.3f\n",mode,confidence,ratio,after/before); goto cleanup;
            }
            if(mode==4 || mode==6) attenuation[mode==6]=ratio;
            printf("GPU particle sequence %u at %u Hz: source fluctuation %.1f%% lower, average energy %.3f -> %.3f\n",
                mode,hz,100*(1-ratio),before/measured,after/measured);
        }
    }
    if(fabs(attenuation[0]-attenuation[1])>.18) { fputs("Fire correction depends excessively on frame rate\n",stderr); goto cleanup; }
    // At the end of the last rapid sequence, test extinction, reappearance and
    // a new nearby effect family. These must bypass history immediately.
    f.known_flame=false;
    unsigned frame=20000;
    f.source_energy=3;
    for(unsigned t=0;t<90;++t) TRY(fire_frame(&f,frame+t,1.0f/60,(t/2)%2 ? 3 : 1,true,0,0,t%2,false));
    float confidence;
    fire_power(&f,true,&confidence);
    if(confidence<.95) { fputs("Extinction test did not first activate particle history\n",stderr); goto cleanup; }
    frame+=90;
    TRY(fire_frame(&f,frame,1.0f/30,0,true,false,0,false,false));
    if(fire_power(&f,true,&confidence)!=0) { fputs("Fire light survived an empty current frame\n",stderr); goto cleanup; }
    TRY(fire_frame(&f,frame+1,1.0f/30,1,true,false,0,false,false));
    if(fire_power(&f,true,&confidence)!=3 || confidence!=0) { fputs("New fire onset was delayed\n",stderr); goto cleanup; }
    for(unsigned t=0;t<90;++t) TRY(fire_frame(&f,frame+2+t,1.0f/60,(t/2)%2 ? 3 : 1,true,false,0,t%2,false));
    TRY(fire_frame(&f,frame+92,1.0f/60,3,true,false,0,false,true));
    if(fire_power(&f,true,&confidence)!=9 || confidence!=0) { fputs("New warm effect family inherited flame history\n",stderr); goto cleanup; }
    for(unsigned t=0;t<90;++t) TRY(fire_frame(&f,frame+93+t,1.0f/60,(t/2)%2 ? 3 : 1,true,0,0,t%2,false));
    TRY(fire_frame(&f,frame+183,1.0f/60,1,true,1,0,false,false));
    fire_power(&f,true,&confidence);
    if(confidence!=0) { fputs("A changed light color inherited particle history\n",stderr); goto cleanup; }
    TRY(fire_frame(&f,frame+200,1.0f/60,1,true,false,0,false,false));
    if(fire_power(&f,true,&confidence)!=3 || confidence!=0) { fputs("Frame/scene gap retained flame history\n",stderr); goto cleanup; }
    puts("GPU selective flame/particle stability passed (reordered warm/blue/white/green particle layers, stable/slow/moving lights and blue pulses unchanged,\n"
         "  preserved average energy, 30/60 Hz clock, immediate onset/extinction, new family and frame-gap resets).");
    status=0;
cleanup:
    if(error[0]) fputs(error,stderr);
    vkDeviceWaitIdle(device);
    if(f.fence) vkDestroyFence(device,f.fence,NULL);
    if(f.commands) vkDestroyCommandPool(device,f.commands,NULL);
    if(f.descriptors) vkDestroyDescriptorPool(device,f.descriptors,NULL);
    vk_rt_destroy_buffer(rt,&f.input); vk_rt_destroy_buffer(rt,&f.output); vk_rt_destroy_buffer(rt,&f.ids);
    vk_rt_light_resolve_destroy(device,&f.pass);
    return status;
}
