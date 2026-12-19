/* Optional software-Vulkan test against the real patched bridge, not a mock.
 * Run with 'omit' for the negative control that omits both child resets.
 * This verifies binding isolation and pass-level MSAA clear/resolve readback;
 * it does not validate PridePoster, a shaded draw, or S9 hardware.
 */
#include "NativeMetalObjects.h"
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void sys_dcache_flush(void *address, size_t bytes) {
    (void)address;
    (void)bytes;
    fputs("Unexpected Darwin cache entry point in Linux bridge fixture\n", stderr);
    abort();
}
static void check(int condition, const char *what) {
    if (!condition) {
        fprintf(stderr,"FAIL %s: %s\n",what,nmb_last_error());
        exit(1);
    }
}
typedef bool (*ResetChild)(NmbEncoder *);
int main(int argc, char **argv) {
    check(argc == 4, "expected absolute Vulkan loader, shader cache directory and 'reset' or 'omit'");
    const int reset = !strcmp(argv[3],"reset");
    check(reset || !strcmp(argv[3],"omit"), "valid selector");
    ResetChild begin = NULL;
    /* Linux and Darwin differ on dlopen flags; Linux opens the software Vulkan
     * loader first so the production path can discover it via RTLD_NOLOAD. */
    check(dlopen(argv[1],RTLD_NOW|RTLD_LOCAL)!=NULL,"Linux Vulkan loader");
    if (reset) {
        void *symbol = dlsym(RTLD_DEFAULT,"nmb_render_begin_parallel_child");
        check(symbol!=NULL,"production parallel child ABI");
        _Static_assert(sizeof(begin)==sizeof(symbol),"Linux function pointer size");
        memcpy(&begin,&symbol,sizeof begin);
    }
    NmbDevice *d = nmb_device_open(argv[1],argv[2]);
    check(d!=NULL,"software Vulkan device");
    char name[256] = {0};
    nmb_device_name(d,name,sizeof name);
    check(strstr(name,"llvmpipe")!=NULL,"CPU software device only");
    enum { W=16, H=16, RGBA8=70, Tex2D=2, Tex2DMS=4, RenderTarget=4, Private=32,
           LoadClear=2, StoreResolve=2 };
    struct NmbTextureDescriptor td = {.type=Tex2DMS,.format=RGBA8,.width=W,.height=H,.depth=1,
        .levels=1,.samples=4,.array_length=1,.usage=RenderTarget,.options=Private};
    NmbTexture *msaa=nmb_texture_new(d,&td);
    check(msaa!=NULL,"4x color attachment");
    td.type=Tex2D;
    td.samples=1;
    NmbTexture *resolved=nmb_texture_new(d,&td);
    check(resolved!=NULL,"resolved color attachment");
    NmbQueue *q=nmb_queue_new(d);
    NmbBuffer *arg=nmb_buffer_new(d,64,0,NULL), *out=nmb_buffer_new(d,W*H*4,0,NULL);
    check(q && arg && out,"command queue and shared buffers");
    struct NmbDepthStencilDescriptor state_desc={.compare=0,.write=1}; /* Never */
    NmbDepthStencil *state=nmb_depth_stencil_new(d,&state_desc);
    check(state!=NULL,"non-default depth/stencil state");
    NmbCommandBuffer *cb=nmb_command_buffer_new(q);
    check(cb!=NULL,"command buffer");
    struct NmbRenderPassDescriptor pass={.width=W,.height=H,.samples=4};
    pass.colors[0]=(struct NmbPassAttachment){.texture=msaa,.load=LoadClear,.store=StoreResolve,
        .clear={.0,1.0,.0,1.0}};
    pass.color_resolves[0].texture=resolved;
    NmbEncoder *render=nmb_render_encoder_new(cb,&pass);
    check(render!=NULL,"single native pass");
    if (reset) check(begin(render),"first child");
    check(nmb_render_set_depth_stencil(render,state),"non-default depth");
    check(nmb_encoder_set_buffer(render,1,arg,0,3),"A vertex binding");
    check(nmb_encoder_set_buffer(render,2,arg,0,3),"A fragment binding");
    check(nmb_encoder_set_buffer_offset(render,1,16,3),"A may update vertex binding");
    check(nmb_encoder_set_buffer_offset(render,2,16,3),"A may update fragment binding");
    if (reset) check(begin(render),"second child");
    check(!nmb_encoder_set_buffer_offset(render,1,16,3),"B must not inherit A vertex binding");
    check(!nmb_encoder_set_buffer_offset(render,2,16,3),"B must not inherit A fragment binding");
    check(nmb_encoder_set_buffer(render,1,arg,0,3),"B may bind its own vertex buffer");
    check(nmb_encoder_set_buffer_offset(render,1,16,3),"B may update its own vertex binding");
    check(nmb_encoder_end(render),"close single pass with resolve");
    NmbEncoder *blit=nmb_blit_encoder_new(cb);
    const uint64_t origin[]={0,0,0}, size[]={W,H,1};
    check(blit && nmb_blit_texture_to_buffer(blit,resolved,0,0,origin,size,out,0,W*4,W*H*4),"read back resolve");
    check(nmb_encoder_end(blit),"close blit");
    check(nmb_command_buffer_commit(cb),"commit");
    check(nmb_command_buffer_wait(cb,10000)==0 && nmb_command_buffer_status(cb)==4,"completed on software GPU");
    const unsigned char *bytes=nmb_buffer_contents(out);
    check(bytes!=NULL,"readback pointer");
    for (size_t i=0;i<W*H*4;i+=4)
        check(bytes[i]==0 && bytes[i+1]==255 && bytes[i+2]==0 && bytes[i+3]==255,"resolved clear pixel");
    nmb_command_buffer_release(cb);
    nmb_depth_stencil_release(state);
    nmb_buffer_release(arg);
    nmb_buffer_release(out);
    nmb_queue_release(q);
    nmb_texture_release(resolved);
    nmb_texture_release(msaa);
    nmb_device_release(d);
    puts("PASS real native child resets vertex and fragment bindings; all 256 resolve pixels match the one pass");
    return 0;
}
