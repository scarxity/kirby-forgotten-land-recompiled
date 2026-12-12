"""Exercise the runtime's shader/pipeline indexes beyond their former hard limits."""
from pathlib import Path
import os
import subprocess
import tempfile
from test_cc import c_compiler

ROOT=Path(__file__).resolve().parents[1]
CC=c_compiler()
env=dict(os.environ)
source=(ROOT/'runtime/nvn/vulkan/exec.c').read_text()
functions=source[source.index('static size_t prep_slot('):source.index('#define PREP_GET(')]
header='''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#define FATAL(...) do { fprintf(stderr,__VA_ARGS__); exit(2); } while(0)
typedef struct { uint64_t key; void *obj; } PrepEnt;
'''
main='''
int main(void) {
    enum { COUNT=24000 };
    static int objects[COUNT];
    for (int kind=0;kind<2;++kind) {
        PrepEnt *table=NULL; size_t capacity=0,count=0;
        for (unsigned i=0;i<COUNT;++i) {
            objects[i]=(int)i;
            uint64_t key=(uint64_t)(i+1)*1024+7; // deliberately colliding low bits
            prep_put(&table,&capacity,&count,key,&objects[i]);
        }
        assert(count==COUNT && capacity>=COUNT*2);
        for (unsigned i=0;i<COUNT;++i) {
            uint64_t key=(uint64_t)(i+1)*1024+7;
            assert(prep_get(table,capacity,key)==&objects[i]);
        }
        assert(prep_get(table,capacity,0xdeadbeef)==NULL);
        prep_put(&table,&capacity,&count,1031,&objects[COUNT-1]);
        assert(count==COUNT && prep_get(table,capacity,1031)==&objects[COUNT-1]);
        free(table); table=NULL; capacity=count=0;
        assert(prep_get(table,capacity,1031)==NULL);
        prep_put(&table,&capacity,&count,1,&objects[0]);
        assert(count==1 && prep_get(table,capacity,1)==&objects[0]);
        free(table);
    }
    puts("PASS: growing program/pipeline indexes: 24000 colliding keys, stable objects, missing key, replacement and reboot");
}
'''
with tempfile.TemporaryDirectory(prefix='kirby-index-test-') as name:
    folder=Path(name)
    code=folder/'indexes.c'; exe=folder/'indexes.exe'
    code.write_text(header+functions+main)
    subprocess.run([*CC,'-std=gnu11','-O2',str(code),'-o',str(exe)],env=env,check=True)
    subprocess.run([str(exe)],env=env,check=True,timeout=10)
