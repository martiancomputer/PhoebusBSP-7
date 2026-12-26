#!/usr/bin/env python3
"""Exercise the target kernel's resource allocator for this board's RAM/MMIO map."""
from pathlib import Path
import os
import subprocess,tempfile
b=Path(__file__).resolve().parents[1];s=(Path(os.environ.get('BSP_TEST_KERNEL', b/'build/linux-7.4'))/'kernel/resource.c').read_text()
a=s.index('static struct resource * __request_resource(');f=s[a:s.index('\nstatic int __release_resource',a)]
with tempfile.TemporaryDirectory() as d:
 p=Path(d);src=p/'test.c';exe=p/'test'
 src.write_text('''#include <assert.h>
#include <stddef.h>
#include <stdint.h>
typedef uint64_t resource_size_t;
struct resource {resource_size_t start,end;struct resource *child,*parent,*sibling;};
'''+f+'''int main(void){
 struct resource old={.start=0x14000000,.end=0x1fffffff},root={.start=0,.end=0x1fffffff};
 struct resource ram={.start=0,.end=0xfffffff},code={.start=0x1000,.end=0x1196c7f},mmio={.start=0x18002000,.end=0x180020ff},overlap={.start=0x18002010,.end=0x18002020};
 assert(__request_resource(&old,&ram)==&old);assert(!ram.parent);
 assert(!__request_resource(&root,&ram));assert(ram.parent==&root);
 assert(!__request_resource(&ram,&code));assert(code.parent==&ram);
 assert(!__request_resource(&root,&mmio));assert(__request_resource(&root,&overlap)==&mmio);
 return 0;}
''')
 subprocess.run(['cc','-Wall','-Wextra','-Werror','-fsanitize=address,undefined',str(src),'-o',str(exe)],check=True);subprocess.run([str(exe)],check=True)
print('PASS actual kernel resource allocator: old root rejects DRAM; corrected root registers RAM/kernel sections and preserves MMIO overlap protection')
