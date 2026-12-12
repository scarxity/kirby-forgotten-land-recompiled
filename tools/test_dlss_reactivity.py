"""Exercise the production DLSS input-selection call site without NGX or a GPU."""
from pathlib import Path
import os
import subprocess
import tempfile

from test_cc import c_compiler

ROOT = Path(__file__).resolve().parents[1]
source = (ROOT / 'runtime/nvn/vulkan/exec.c').read_text(encoding='utf-8')
start = source.index('    bool remap =', source.index('static VkImageView dlss_upscale('))
end = source.index('    rec_CmdCall(cb, dlss_eval_call,', start)
selection = source[start:end]
code = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
enum { VK_NULL_HANDLE=0, VK_FORMAT_R16G16_SFLOAT=1, VK_FORMAT_R32_SFLOAT=2, VK_FORMAT_R8_UNORM=3 };
typedef struct { uint64_t image,view; unsigned format,width,height; } KflDlssImage;
typedef struct { uint64_t image,view; unsigned w,h; } Image;
static struct {
    float ready_origin[2],ready_size[2];
    uint64_t ready_object,ready_frame,light_frame[2];
    bool reset;
    Image light_bias[2];
} kdlss;
static struct { uint64_t hud_frame,hud_source; Image before_hud,motion,depth,bias; } kdlo;
static struct { KflDlssImage mv,depth,bias; bool has_bias; } e;
static unsigned merged;
static bool merge_failure;
static bool dlss_merge(uint64_t cb,uint64_t color,unsigned cw,unsigned ch,bool hud) {
    ++merged;
    return !merge_failure;
}
static int select_inputs(bool remapped,bool with_hud,bool object,int light_case,bool reset,bool failure) {
    memset(&kdlss,0,sizeof kdlss); memset(&kdlo,0,sizeof kdlo); memset(&e,0,sizeof e);
    uint64_t frame=40,cb=1,color=2; unsigned cw=320,ch=180;
    struct { uint64_t image; } target={100},*b=&target;
    kdlss.ready_frame=frame; kdlss.ready_size[0]=cw; kdlss.ready_size[1]=ch;
    kdlss.ready_origin[0]=remapped ? 1 : 0; kdlss.ready_object=object;
    kdlss.reset=reset;
    kdlo.hud_frame=with_hud ? frame : 0; kdlo.hud_source=b->image;
    kdlo.before_hud=(Image){200,201,cw,ch};
    kdlo.motion=(Image){300,301,cw,ch}; kdlo.depth=(Image){400,401,cw,ch};
    kdlo.bias=(Image){500,501,cw,ch};
    if(light_case==1 || light_case==3) { kdlss.light_frame[0]=light_case==1 ? frame : frame-2; kdlss.light_bias[0].view=600; }
    if(light_case==2 || light_case==4) { kdlss.light_frame[1]=light_case==2 ? frame-1 : frame-3; kdlss.light_bias[1].view=601; }
    merged=0; merge_failure=failure;
''' + selection + r'''
    return 1;
}
int main(void) {
    for(unsigned flags=0;flags<8;++flags) for(int light=0;light<5;++light) for(int reset=0;reset<2;++reset) {
        bool remap=flags&1,hud=flags&2,object=flags&4;
        bool needed=remap || hud || object || light==1 || (light==2 && !reset);
        assert(select_inputs(remap,hud,object,light,reset,false));
        assert(merged==(unsigned)needed);
        assert(e.has_bias==needed);
        if(needed) assert(e.bias.image==500 && e.bias.view==501 && e.mv.image==300);
        if(remap) assert(e.depth.image==400);
    }
    assert(!select_inputs(false,false,false,1,false,true));
    assert(merged==1 && kdlss.reset && !e.has_bias);
    puts("PASS: DLSS submits dynamic-light bias without HUD/object/remap, handles extinction, stale masks, cuts and merge failure");
}
'''
with tempfile.TemporaryDirectory(prefix='kirby-dlss-reactivity-') as name:
    folder = Path(name)
    path, executable = folder / 'test.c', folder / 'test.exe'
    path.write_text(code, encoding='utf-8')
    subprocess.run([*c_compiler(), '-std=gnu11', '-O1', str(path), '-o', str(executable), '-lm'],
                   cwd=ROOT, env=dict(os.environ), check=True)
    subprocess.run([str(executable)], cwd=ROOT, check=True, timeout=10)
