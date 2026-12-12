"""Verify the captured post-present query tail and reject memory-writing lists."""
from pathlib import Path
import os, subprocess, tempfile
ROOT=Path(__file__).resolve().parents[1]
source=(ROOT/'runtime/nvn/vulkan/exec.c').read_text()
function=source[source.index('static bool overlap_timing_list('):source.index('// ---- end timestamp-only lists')]
code=r'''
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "nvn/nvn.h"
'''+function+r'''
static bool accepted(CmdRec *list) {
    unsigned n=0;
    return overlap_timing_list((uint64_t)(uintptr_t)list,0,&n) && n;
}
int main(void) {
    CmdRec *list=calloc(4,sizeof *list);
    for (unsigned i=0;i<4;i++) list[i].size=sizeof *list;
    list[0].op=CMD_BARRIER;
    list[1].op=CMD_REPORT_COUNTER; list[1].x[1]=0x12340000;
    list[2].op=CMD_END;
    assert(accepted(list)); // actual captured barrier, timestamp, end
    unsigned forbidden[]={CMD_FENCE_SYNC,CMD_WAIT_SYNC,CMD_SIGNAL_EVENT,CMD_WAIT_EVENT,
        CMD_DRAW_ARRAYS,CMD_DRAW_ELEMENTS,CMD_DISPATCH,CMD_UPDATE_UNIFORM_BUFFER,
        CMD_CLEAR_BUFFER,CMD_CLEAR_TEXTURE,CMD_COPY_BUFFER_TO_BUFFER,CMD_COPY_TEXTURE_TO_BUFFER,
        CMD_COPY_TEXTURE_TO_TEXTURE,CMD_BIND_PROGRAM};
    for (unsigned i=0;i<sizeof forbidden/sizeof *forbidden;i++) {
        list[0].op=forbidden[i]; assert(!accepted(list));
    }
    list[0].op=CMD_BARRIER; list[0].x[0]=1; assert(!accepted(list));
    list[0].x[0]=0; list[1].x[0]=1; assert(!accepted(list));
    list[1].x[0]=0; list[1].x[1]=0; assert(!accepted(list));
    list[1].x[1]=0x12340000;
    CmdRec *jump=calloc(1,sizeof *jump);
    jump->op=CMD_JUMP; jump->size=sizeof *jump; jump->x[0]=(uintptr_t)list;
    assert(accepted(jump));
    jump->x[0]=(uintptr_t)jump; assert(!accepted(jump)); // bounded cycle
    CmdRec *call=calloc(1,sizeof *call+8);
    call->op=CMD_CALL; call->size=sizeof *call+8; call->x[0]=1;
    *(uint64_t *)call->extra=(uintptr_t)list;
    // CALL must be followed by END; provide enough backing storage for both.
    call=realloc(call,2*sizeof *call+8);
    CmdRec *end=(CmdRec *)((char *)call+call->size);
    memset(end,0,sizeof *end); end->size=sizeof *end;
    assert(accepted(call));
    list[0].op=CMD_DISPATCH; assert(!accepted(call));
    memset(list,0,4*sizeof *list); assert(!accepted(list)); // no timestamp
    free(call); free(jump); free(list);
    puts("PASS: captured timestamp tail accepted; draws, writes, real fences, other counters and cycles rejected");
}
'''
cc=ROOT.parent/'msys64/ucrt64/bin/clang.exe'
env=dict(os.environ,PATH=str(cc.parent)+os.pathsep+os.environ['PATH'])
with tempfile.TemporaryDirectory(prefix='kirby-timing-tail-') as name:
    folder=Path(name); c=folder/'test.c'; exe=folder/'test.exe'; c.write_text(code)
    subprocess.run([str(cc),'-std=gnu11','-O1','-Iruntime',str(c),'-o',str(exe)],cwd=ROOT,env=env,check=True)
    subprocess.run([str(exe)],env=env,check=True,timeout=10)
