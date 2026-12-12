"""Exercise production DLSS selection and render/output sizing through live changes."""
from pathlib import Path
import os
import subprocess
import tempfile

ROOT=Path(__file__).resolve().parents[1]
source=(ROOT/'runtime/nvn/vulkan/dlss.c').read_text()
wanted=source[source.index('static int env_choice'):source.index('// kfl_dlss.dll')]
sync=source[source.index('void vk_dlss_settings_changed('):source.index('uint32_t vk_dlss_add_extensions(')]
harness=r'''
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "platform/win_compat.h"
#include "settings.h"
#include "nvn/output_scale.h"
static struct { bool dlss; } g_vk;
bool bind_settings_load(const char *k,const char *v) { return false; }
void bind_settings_save(FILE *f) {}
void pace_hitch(const char *why) {}
void pace_settings_changed(const char *what) {}
bool pace_target_30(void) { return false; }
bool menu_is_open(void) { return false; }
bool pace_is_slow(void) { return false; }
void pace_try_60(void) {}
int pace_cpu_frames(void) { return 0; }
'''+wanted+sync+r'''
static void expect(int upscale,int mode,int resolution,int width,int height) {
    g_settings.upscaler=upscale;
    g_settings.dlss_mode=mode;
    g_settings.res_mode=resolution;
    g_settings.dyn_res=false;
    vk_dlss_settings_changed();
    OutScale scale;
    output_scale(3840,2160,false,0,-1,-1,&scale);
    int w,h,ow,oh;
    output_scale_render_size(&w,&h);
    output_scale_output_size(&ow,&oh);
    assert(w==width && h==height && ow==3840 && oh==2160);
    assert(vk_dlss_wanted()==(upscale==UPSCALE_DLSS));
}
int main(int argc, char **argv) {
    if (argc > 1) {
        bool forced = !strcmp(argv[1], "forced");
        g_vk.dlss=true;
        g_settings.upscaler=forced ? UPSCALE_BILINEAR : UPSCALE_DLSS;
        assert(vk_dlss_wanted()==forced);
        vk_dlss_settings_changed();
        assert(g_dlss_render_scale==0);
        puts("PASS: startup DLSS override");
        return 0;
    }
    g_vk.dlss=true;
    for (unsigned repeat=0;repeat<50;++repeat) {
        expect(UPSCALE_DLSS,DLSS_MODE_QUALITY,RES_MATCH,2560,1440);
        expect(UPSCALE_FSR1,DLSS_MODE_QUALITY,RES_MATCH,3840,2160);
        expect(UPSCALE_BILINEAR,DLSS_MODE_QUALITY,RES_Q50,1920,1080);
        expect(UPSCALE_DLSS,DLSS_MODE_PERFORMANCE,RES_Q50,1920,1080);
        expect(UPSCALE_DLSS,DLSS_MODE_DLAA,RES_Q50,3840,2160);
        expect(UPSCALE_BILINEAR,DLSS_MODE_QUALITY,RES_MATCH,3840,2160);
    }
    g_vk.dlss=false;
    expect(UPSCALE_DLSS,DLSS_MODE_QUALITY,RES_MATCH,3840,2160);
    puts("PASS: live DLSS/FSR/bilinear selection, modes, output vs internal size, unavailable DLSS and overrides (300 switches)");
}
'''
cc=ROOT.parent/'msys64/ucrt64/bin/clang.exe'
env=dict(os.environ,PATH=str(cc.parent)+os.pathsep+os.environ['PATH'])
env.pop('LARECOMP_DLSS',None)
with tempfile.TemporaryDirectory(prefix='kirby-display-test-') as name:
    folder=Path(name); code=folder/'test.c'; exe=folder/'test.exe'
    code.write_text(harness,encoding='utf-8')
    subprocess.run([str(cc),'-std=gnu11','-O1','-Iruntime',str(code),'runtime/settings.c',
        'runtime/nvn/output_scale.c','-o',str(exe),'-lm'],cwd=ROOT,env=env,check=True)
    subprocess.run([str(exe)],cwd=ROOT,env=env,check=True,timeout=10)
    for value,argument in [('1','forced'),('0','disabled')]:
        subprocess.run([str(exe),argument],cwd=ROOT,env=dict(env,LARECOMP_DLSS=value),check=True,timeout=10)
