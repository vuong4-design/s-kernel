/* Test-only: linked against an isolated bridge with a cache-result fault hook.
 * Runs on software Vulkan, not the actual S9, and uses real CPU-visible bytes.
 */
#include "NativeMetalObjects.h"
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern void nmb_fixture_cache_fault(unsigned phase); /* scratch bridge only */
enum { OK=0, FLUSH=1, INVALIDATE=2, SIZE=8192, OFFSET=256, TRANSFER=4096 };

struct CallState {
    NmbCommandBuffer *cb;
    atomic_uint scheduled, completed, same_queue_refused;
};
static void scheduled(void *v)
{
    struct CallState *seen=v;
    atomic_fetch_add(&seen->scheduled,1);
    if (!nmb_command_buffer_wait_scheduled(seen->cb))
        atomic_fetch_add(&seen->same_queue_refused,1);
}
static void completed(void *v)
{
    struct CallState *seen=v;
    atomic_fetch_add(&seen->completed,1);
}
static void require(int condition,const char *message)
{
    if (!condition) {
        fprintf(stderr,"FAIL %s (bridge: %s)\n",message,nmb_last_error());
        exit(1);
    }
}
static void run(NmbDevice *d,unsigned phase)
{
    unsigned char input[SIZE];
    _Alignas(16384) unsigned char output[SIZE];
    for (size_t i=0;i<SIZE;i++) input[i]=(unsigned char)(3+i%0xe9u);
    memset(output,0xa5,sizeof(output));
    NmbQueue *q=nmb_queue_new(d);
    NmbCommandBuffer *cb=q?nmb_command_buffer_new(q):NULL;
    NmbBuffer *src=nmb_buffer_new(d,SIZE,0,input);
    NmbBuffer *dst=nmb_buffer_new_no_copy(d,output,SIZE,0);
    require(q&&cb&&src&&dst,"allocate queue and buffers");
    struct CallState call={.cb=cb};
    require(nmb_command_buffer_on_scheduled(cb,scheduled,&call),"register scheduled handler");
    require(nmb_command_buffer_on_completed(cb,completed,&call),"register completed handler");
    NmbEncoder *blit=nmb_blit_encoder_new(cb);
    require(blit&&nmb_blit_copy_buffer(blit,src,0,dst,OFFSET,TRANSFER)&&nmb_encoder_end(blit),"record Vulkan copy through actual bridge");
    uint64_t begin[4],end[4];
    nmb_host_copies(begin);
    nmb_fixture_cache_fault(phase);
    require(nmb_command_buffer_commit(cb),"enqueue command");
    require(nmb_command_buffer_wait(cb,10000)==0,"actual native completion before deadline");
    nmb_fixture_cache_fault(OK);
    nmb_host_copies(end);
    const uint64_t status=nmb_command_buffer_status(cb);
    require(atomic_load(&call.completed)==1,"completion callback exactly once");
    require(atomic_load(&call.scheduled)==(phase==FLUSH?0u:1u),"scheduled only after actual Vulkan submission");
    require(atomic_load(&call.same_queue_refused)==(phase==FLUSH?0u:1u),"actual scheduled callback own-queue wait refused, no hang");
    if (phase==OK) {
        require(status==4,"Completed after checked host maintenance");
        require(memcmp(output+OFFSET,input,TRANSFER)==0,"checked invalidate and copy-back published actual Vulkan-written bytes");
        require(end[1]>begin[1],"runtime really used fallback no-copy copy-back");
        for (size_t i=0;i<SIZE;++i)
            if (i<OFFSET || i>=OFFSET+TRANSFER) require(output[i]==0xa5,"unchanged bytes beyond the copied region");
    } else {
        char error[240]={0};
        nmb_command_buffer_error(cb,error,sizeof(error));
        const char *expected=phase==FLUSH?"host cache flush failed: VkResult -13":"host cache invalidate failed: VkResult -13";
        if (status!=5 || !strstr(error,expected)) fprintf(stderr,"status=%llu, native error=%s\n",(unsigned long long)status,error);
        require(status==5 && strstr(error,expected),"cache error reached actual C ABI status and description");
        require(end[1]==begin[1],"no stale fallback bytes copied out");
        for (size_t i=0;i<SIZE;++i) require(output[i]==0xa5,"caller memory not overwritten on failed maintenance");
    }
    nmb_command_buffer_release(cb);
    nmb_buffer_release(dst);
    nmb_buffer_release(src);
    nmb_queue_release(q);
}
static void reuse_copied_buffer_after_flush_rejection(NmbDevice *d)
{
    _Alignas(16384) unsigned char input[SIZE], output[SIZE];
    for (size_t i=0;i<SIZE;i++) input[i]=(unsigned char)(7+i%0xd3u);
    memset(output,0xcc,sizeof(output));
    NmbQueue *q=nmb_queue_new(d);
    NmbBuffer *src=nmb_buffer_new_no_copy(d,input,SIZE,0);
    NmbBuffer *dst=nmb_buffer_new_no_copy(d,output,SIZE,0);
    require(q&&src&&dst,"retry fixture holds the same copied no-copy buffers");
    for (unsigned phase=FLUSH;;phase=OK) {
        NmbCommandBuffer *cb=nmb_command_buffer_new(q);
        NmbEncoder *blit=cb?nmb_blit_encoder_new(cb):NULL;
        require(blit&&nmb_blit_copy_buffer(blit,src,0,dst,OFFSET,TRANSFER)&&nmb_encoder_end(blit),"record same copied-source command");
        nmb_fixture_cache_fault(phase);
        require(nmb_command_buffer_commit(cb)&&nmb_command_buffer_wait(cb,10000)==0,"same-buffer retry reaches terminal state");
        nmb_fixture_cache_fault(OK);
        const uint64_t status=nmb_command_buffer_status(cb);
        nmb_command_buffer_release(cb);
        if (phase==OK) {
            require(status==4,"retry flush succeeds");
            require(memcmp(output+OFFSET,input,TRANSFER)==0,"unchanged caller bytes must be re-staged after failed flush");
            break;
        }
        require(status==5&&output[OFFSET]==0xcc,"no output for rejected source flush");
    }
    nmb_buffer_release(dst);
    nmb_buffer_release(src);
    nmb_queue_release(q);
}
int main(int argc,char **argv)
{
    if (argc!=3 || !strstr(argv[1],"libvulkan_lvp.so")) return 2;
    NmbDevice *d=nmb_device_open(argv[1],argv[2]);
    require(d!=NULL,"open explicit software Vulkan ICD");
    char name[120]={0};nmb_device_name(d,name,sizeof(name));
    printf("Linked test device: %s\n",name);
    require(strstr(name,"llvmpipe")!=NULL||strstr(name,"lavapipe")!=NULL,"refuse physical backends in this fixture");
    run(d,OK);run(d,FLUSH);run(d,INVALIDATE);run(d,OK);
    reuse_copied_buffer_after_flush_rejection(d);
    nmb_device_release(d);
    puts("PASS linked cache receipt: known bytes, both native errors, reentry, and progress after failure");
    return 0;
}
