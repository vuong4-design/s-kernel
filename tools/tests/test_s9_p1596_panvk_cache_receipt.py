#!/usr/bin/env python3
"""Compile exact PanVK cache functions from the patched Mesa 25.0.7 file.

Only ioctl/Vulkan object inputs are stubbed. Uses real bytes, but no GPU.
Usage: python3 test_s9_p1596_panvk_cache_receipt.py [--unfixed] <panvk_device_memory.c>
Exit 2 means the unfixed control actually observed both errors being hidden.
"""
from pathlib import Path
import os
import re
import subprocess
import sys
import tempfile

unfixed = len(sys.argv)==3 and sys.argv[1]=="--unfixed"
if not unfixed and len(sys.argv)!=2:
    raise SystemExit("usage: test_s9_p1596_panvk_cache_receipt.py [--unfixed] <patched panvk_device_memory.c>")
text = Path(sys.argv[-1]).read_text()
def function(name):
    # Include return signature and balanced function body while excluding
    # surrounding functions. These signatures do not contain braces.
    start = re.search(r'^(?:static (?:VkResult|void)|VKAPI_ATTR VkResult VKAPI_CALL)\n'+name+r'\(', text, re.M)
    if not start:
        raise SystemExit("missing applicable production function: "+name)
    body = text.index('{', start.end())
    depth = 1
    end = body+1
    while depth:
        depth += int(text[end]=='{') - int(text[end]=='}')
        end += 1
    return text[start.start():end]

before = r'''
#include <assert.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#define ASSERTED __attribute__((unused))
#define VKAPI_ATTR
#define VKAPI_CALL
#define VK_FROM_HANDLE(type, name, value) struct type *name = (value)
typedef enum { VK_SUCCESS=0, VK_ERROR_UNKNOWN=-13 } VkResult;
typedef uint64_t VkDeviceSize;
typedef void *VkDevice;
typedef struct { void *memory; VkDeviceSize offset,size; } VkMappedMemoryRange;
struct device_fd { int fd; };
struct panvk_device { struct { struct device_fd *dev; } kmod; };
struct panvk_device_memory { int *bo; int vk; bool cached, host_sealed; };
static unsigned calls;
static int fail_handle;
static unsigned char host[24], pending[24];
static int pan_kmod_bo_handle(const int *bo) { return *bo; }
static bool panvk_memory_host_cached(const struct panvk_device_memory *mem) { return mem->cached; }
static VkDeviceSize vk_device_memory_range(const int *vk,VkDeviceSize offset,VkDeviceSize bytes)
{
    (void)vk;
    return bytes <= sizeof(host) - offset ? bytes : sizeof(host) - offset;
}
#define CHECK condition_macro
static void condition_macro(bool condition)
{
    if (!condition) abort(); // test assertions remain active with release NDEBUG
}
static int hakios_drm_sync(int fd,int handle,VkDeviceSize off,VkDeviceSize bytes)
{
    CHECK(fd==19);
    ++calls;
    if (handle==fail_handle) return -1;
    memcpy(host+off,pending+off,bytes);
    return 0;
}
'''
tail = r'''
int main(void)
{
    struct device_fd handle={19};
    struct panvk_device dev={{&handle}};
    int bo1=1,bo2=2,bo3=3;
    struct panvk_device_memory a={&bo1,0,true,false},b={&bo2,0,true,false},c={&bo3,0,true,false};
    const VkMappedMemoryRange ranges[]={{&a,1,4},{&b,7,5},{&c,17,3}};
    memset(host,0xa5,sizeof(host));
    memset(pending,0x3c,sizeof(pending));
    fail_handle=2;
#ifdef CONTROL_UNFIXED
    if (panvk_InvalidateMappedMemoryRanges(&dev,3,ranges)!=VK_SUCCESS || calls!=3 ||
        host[7]!=0xa5 || host[17]!=0x3c) abort();
    calls=0;
    if (panvk_FlushMappedMemoryRanges(&dev,3,ranges)!=VK_SUCCESS || calls!=3) abort();
    puts("CONTROL: unpatched flush/invalidate returned VK_SUCCESS after ioctl failed; failed bytes stayed stale");
    return 2;
#else
    CHECK(panvk_InvalidateMappedMemoryRanges(&dev,3,ranges)==VK_ERROR_UNKNOWN);
    CHECK(calls==2 && host[1]==0x3c && host[4]==0x3c);
    CHECK(host[0]==0xa5 && host[5]==0xa5 && host[7]==0xa5 && host[17]==0xa5);
    calls=0;
    CHECK(panvk_FlushMappedMemoryRanges(&dev,3,ranges)==VK_ERROR_UNKNOWN && calls==2);
    calls=0;
    b.host_sealed=true;
    c.cached=false;
    CHECK(panvk_InvalidateMappedMemoryRanges(&dev,3,ranges)==VK_SUCCESS && calls==1);
    fail_handle=0;
    b.host_sealed=false;
    c.cached=true;
    CHECK(panvk_FlushMappedMemoryRanges(&dev,3,ranges)==VK_SUCCESS && calls==4);
    CHECK(host[7]==0x3c && host[11]==0x3c && host[17]==0x3c && host[19]==0x3c);
    CHECK(host[6]==0xa5 && host[12]==0xa5 && host[16]==0xa5 && host[20]==0xa5);
    CHECK(panvk_InvalidateMappedMemoryRanges(&dev,0,NULL)==VK_SUCCESS && calls==4);
    puts("PASS patched PanVK cache path: release flush/invalidate propagate ioctl errors; exact mapped bytes and skips");
    return 0;
#endif
}
'''
with tempfile.TemporaryDirectory(prefix="p1596-panvk-") as d:
    file = Path(d)/"receipt.c"
    exe = Path(d)/"receipt"
    file.write_text(before+"\n"+"\n".join(map(function,("panvk_memory_host_sync","panvk_FlushMappedMemoryRanges","panvk_InvalidateMappedMemoryRanges")))+"\n"+tail)
    control=["-DCONTROL_UNFIXED"] if unfixed else []
    subprocess.run([os.environ.get("CC","cc"),"-D__APPLE__","-DNDEBUG",*control,"-std=c11","-Wall","-Wextra","-Werror","-pedantic","-fsanitize=undefined",str(file),"-o",str(exe)],check=True)
    rc=subprocess.run([str(exe)],check=False).returncode
    if unfixed and rc==2:
        raise SystemExit(2)
    if rc!=0 or unfixed:
        raise SystemExit("cache fixture did not reach the expected result")
