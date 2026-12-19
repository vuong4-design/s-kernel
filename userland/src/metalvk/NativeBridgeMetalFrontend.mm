// SPDX-License-Identifier: MIT
// Copyright (c) 2026 NativeMetal contributors. From AdrenoMetal (https://github.com/UniXNU/AdrenoMetal) at ce5e19e33e05, NativeBridgeMetalFrontend.mm;
// MIT licence, its text in LICENSE.AdrenoMetal beside this file. Adopted for Scion's plug-in (HakiosMetal.bundle with METAL=vk,
// userland/src/metalvk/HakiosMetalVK.mm; changes by the HakiOS authors, MIT, each marked "Scion:").
// Native Metal API frontend over the bridge (bridge/NativeMetalObjects.h): the metal2vulkan runtime on Turnip, on the Adreno 740 through
// NativeAdreno. Same shape as the offline frontend: the device is a dynamically allocated subclass of the target's own _MTLDevice that
// only adds this file's implementations; every other object is an own class answering the Metal protocol methods it implements.
// Every result comes from the runtime and the GPU: a refused call returns nil/NO with the runtime's reason, an encoder call the runtime
// refuses fails its command buffer (status Error, handlers run) instead of being dropped. A selector this frontend does not implement is
// reported through the missing-selector hook before the usual exception, so a hardware run names the gap.
// Shared events work within this process (no cross-process handle yet). Not yet implemented here: heaps, argument buffers, indirect commands, drawables/presentation.
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#import <IOSurface/IOSurfaceRef.h>
#import <objc/message.h>
#import <objc/runtime.h>
#include <algorithm>
#include <atomic>
#include <memory>
#include <mutex>
#include <pthread.h>
#include <string>
#include <unordered_map>
#include "P1547FunctionKey.h"
#include <vector>
#include <sys/mman.h>
#include <CommonCrypto/CommonDigest.h>
#include <dlfcn.h>
#include <execinfo.h>
#include <mach/mach.h>
#include <mach/mach_time.h>
#include <thread>
#include <fcntl.h>
#include <sys/file.h>
#include <mach-o/dyld.h>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <unistd.h>
#include "bridge/NativeMetalObjects.h"   // Scion: tools/metal/bridge/ (the build gives -I tools/metal)
#include "NativeBridgeMetalFrontend.h"
#include "../p1274_user.h"
#include "p12751_layout_abi.h"
#include "p1564_init.h"
#include "p1596_command_order.h"
#include "p1596_parallel_render.h"
#include "p1596_storage_observation.h"
#include "s9_bootarg_flag.h"
#import <QuartzCore/CAMetalLayer.h>

extern "C" void sys_dcache_flush(void *start, size_t length);

static NmbDevice *gDevice;
static std::string gLoaderPath;   // the Vulkan driver's path (openRuntimeDevice), for tellHostSurface

static void drawable_xr_to_surface(id<MTLDrawable> drawable);
extern void (*native_bridge_metal_log_hook)(const char *);
static id gDeviceObject;
static uint64_t gRegistryID;
static NSString *gName;
static void (*gMissing)(const char *, const char *);

// What this device has been asked and refused, for the plugin's status line (native_bridge_metal_status): commits, render/compute pipelines made,
// refusals, and the last two refusals' texts. Counters only; nothing here changes a result.
static std::atomic<uint64_t> gCommits,gCommitFailures,gPipelines,gProblems,gCompleted;
// What the render server actually asks of the GPU (int-141: 59 commits in 200 s, and a desktop that behaves like CPU compositing): render passes,
// draws, the pixels of their first colour attachment, compute dispatches, blits and the largest pass (pixels).
static std::atomic<uint64_t> gPasses,gDraws,gPassPixels,gDispatches,gBlits,gBiggestPass,gFullScreenPasses;
// Where the time goes on the CPU side of the bridge: pipeline, library and function creation (count, total and slowest, in microseconds), and the
// last commits with what each held and how long the GPU took (commit to completion).
static uint64_t nowUs() {return clock_gettime_nsec_np(CLOCK_UPTIME_RAW)/1000;}
// Diagnostic-only, non-persistent, using the already installed bridge log hook.
enum class PrideBucket : unsigned { Cmd, Tex, Bind, Dict, Progress, Release, Refusal, Count };
static constexpr unsigned prideCaps[]={6,8,6,8,8,4,4};
static constexpr unsigned prideBucketCount=static_cast<unsigned>(PrideBucket::Count);
static_assert(sizeof(prideCaps)/sizeof(prideCaps[0])==prideBucketCount);
static std::atomic<unsigned> prideBudget[prideBucketCount]{},prideSequence{0},prideNextId{0};
struct PrideMeta {
 unsigned q=0,c=0,t=0,parent=0,kind=0,ok=1,why=0;
 unsigned fmt=0,type=0,usage=0,storage=0,samples=0,mips=0;
};
static bool prideTraceEnabled() {
 static const bool enabled=[] {
  const char *name=getprogname();
  if(!name || strcmp(name,"PridePosterExtension"))return false;
  char args[4096]={};size_t n=sizeof(args)-1;
  // Reuse the exact opt-in P1596-DIAG profile. The installer locks the full
  // boot-argument string, so no new boot token or safety-profile change.
  return sysctlbyname("kern.bootargs",args,&n,nullptr,0)==0 && n<sizeof(args) &&
         s9_has_boot_flag(args,"c68=1");
 }();
 return enabled && native_bridge_metal_log_hook!=nullptr;
}
// No new ObjC ivars: private framework compatibility must not depend on
// changing the layouts under investigation. Address keys stay here, never in
// a record. Factories insert newly allocated objects before publication;
// dealloc erases them before the allocator can reuse the address.
struct PrideIdentity {unsigned id=0,queue=0;};
struct PrideSlot {std::atomic<uintptr_t> key{0};std::atomic<unsigned> id{0},queue{0};};
static constexpr unsigned prideSlotsCount=96;
static PrideSlot prideSlots[prideSlotsCount];
static bool pridePending(PrideBucket bucket) {
 const unsigned k=static_cast<unsigned>(bucket);
 return prideTraceEnabled() && prideBudget[k].load(std::memory_order_relaxed)<=prideCaps[k];
}
static PrideIdentity prideIdentity(__unsafe_unretained id object,unsigned q=0,bool add=false,bool retire=false) {
 if(!object || !prideTraceEnabled())return {};
 const uintptr_t key=(uintptr_t)(__bridge const void *)object;
 const unsigned start=(unsigned)((key>>4)^(key>>15))%prideSlotsCount;
 for(unsigned i=0;i<prideSlotsCount;++i) {
  PrideSlot &slot=prideSlots[(start+i)%prideSlotsCount];
  uintptr_t seen=slot.key.load(std::memory_order_acquire);
  if(seen==key) {
   PrideIdentity result{slot.id.load(std::memory_order_relaxed),slot.queue.load(std::memory_order_relaxed)};
   if(retire)slot.key.store(0,std::memory_order_release);
   return result;
  }
  if(add && !seen && slot.key.compare_exchange_strong(seen,1,std::memory_order_acq_rel)) {
   const unsigned issued=prideNextId.fetch_add(1,std::memory_order_relaxed)+1;
   slot.id.store(issued,std::memory_order_relaxed);slot.queue.store(q,std::memory_order_relaxed);
   slot.key.store(key,std::memory_order_release);
   return {issued,q};
  }
 }
 // Missing/overflowed identity suppresses joins rather than reusing an ID.
 return {};
}
static void prideTrace(PrideBucket bucket,const char *event,PrideMeta m={}) {
 if(!prideTraceEnabled())return;
 const unsigned k=static_cast<unsigned>(bucket),cap=prideCaps[k];
 unsigned count=prideBudget[k].load(std::memory_order_relaxed);
 do {
  if(count>cap)return;
 }while(!prideBudget[k].compare_exchange_weak(count,count+1,std::memory_order_relaxed));
 // One marker per bucket denotes at least one suppressed row.
 if(count==cap){event="budget";m={};m.kind=k;m.ok=0;m.why=1;}
 const unsigned seq=prideSequence.fetch_add(1,std::memory_order_relaxed)+1;
 uint64_t tid=0;(void)pthread_threadid_np(nullptr,&tid);
 char row[320];
 const int n=snprintf(row,sizeof(row),
  "p1596-pride-resource: v=1 pid=%d seq=%u tid=%llu up_us=%llu event=%s q=%u c=%u t=%u parent=%u kind=%u ok=%u why=%u fmt=%u type=%u usage=%u storage=%u samples=%u mips=%u",
  getpid(),seq,(unsigned long long)tid,(unsigned long long)nowUs(),event,m.q,m.c,m.t,m.parent,m.kind,m.ok,m.why,
  m.fmt,m.type,m.usage,m.storage,m.samples,m.mips);
 if(n>0 && static_cast<size_t>(n)<sizeof(row))native_bridge_metal_log_hook(row);
}
static void prideIdentityGap(unsigned kind) {
 PrideMeta m={};m.kind=kind;m.ok=0;m.why=1;prideTrace(PrideBucket::Refusal,"identity_gap",m);
}
static bool p1575Collections(){
 static const bool on=[] {
  const char *name=getprogname();if(!name || strcmp(name,"CollectionsPoster"))return false;
  char args[4096]={};size_t n=sizeof(args)-1;
  return sysctlbyname("kern.bootargs",args,&n,nullptr,0)==0 && n<sizeof(args) && s9_has_boot_flag(args,"c68=1");
 }();return on;
}
static void p1575NativeRow(const char *line){
 if(native_bridge_metal_log_hook)native_bridge_metal_log_hook(line);else NSLog(@"%s",line);
}
static std::atomic<unsigned> p1575SamplerIds,p1575FirstWork[3],p1576QueueIds,p1576BufferIds;
static std::atomic<unsigned> p1578WarmRows;
struct P1579Warm {
 uint64_t start,cpu,wall,delta;
 unsigned count,fail,invalid;
};
struct P1579WarmCapture;
static thread_local P1579WarmCapture *p1579WarmCurrent;
struct P1579WarmCapture {
 P1579WarmCapture *prior;
 P1579Warm warm[3]{};
 bool active;
 explicit P1579WarmCapture(bool enabled):prior(p1579WarmCurrent),active(enabled){
  if(active)p1579WarmCurrent=this;
 }
 void restore(){if(active){p1579WarmCurrent=prior;active=false;}}
 ~P1579WarmCapture(){restore();}
 void emit(unsigned queue,const char *event){
  restore();
  if(!(warm[0].count || warm[1].count || warm[2].count))return;
  if(p1578WarmRows.fetch_add(1,std::memory_order_relaxed)>=64)return;
  char line[384];snprintf(line,sizeof(line),"p1579-queue-warm: pid=%d queue=%u event=%s s56=%u/%llu/%llu/%u/%u s57=%u/%llu/%llu/%u/%u s58=%u/%llu/%llu/%u/%u scope=count_wall_us_cpu_ns_fail_invalid_after_runtime",getpid(),queue,event,
    warm[0].count,(unsigned long long)warm[0].wall,(unsigned long long)warm[0].delta,warm[0].fail,warm[0].invalid,
    warm[1].count,(unsigned long long)warm[1].wall,(unsigned long long)warm[1].delta,warm[1].fail,warm[1].invalid,
    warm[2].count,(unsigned long long)warm[2].wall,(unsigned long long)warm[2].delta,warm[2].fail,warm[2].invalid);
  p1575NativeRow(line);
 }
};
static void p1578QueueObserver(uint32_t stage,uint32_t begin,uint32_t success){
 if(stage<56 || stage>58 || !p1579WarmCurrent)return;
 auto &w=p1579WarmCurrent->warm[stage-56];
 if(begin){w.start=nowUs();w.cpu=p1274_thread_ns();return;}
 if(!w.start)return;
 uint64_t end=nowUs(),cpu=p1274_thread_ns();w.wall+=end-w.start;
 w.count++;w.fail+=!success;w.start=0;
 if(cpu==UINT64_MAX || w.cpu==UINT64_MAX || cpu<w.cpu)w.invalid++;
 else w.delta+=cpu-w.cpu;
}
static void p1575Work(unsigned kind,const char *what){
 if(p1575Collections() && !p1575FirstWork[kind].exchange(1)){
  char line[192];snprintf(line,sizeof(line),"p1575-vt-work: pid=%d at=%llu kind=%s scope=first_resource_request_not_gpu_execution",getpid(),(unsigned long long)mach_absolute_time(),what);p1575NativeRow(line);
 }
}
struct Timed {std::atomic<uint64_t> count{0},total{0},slowest{0};
 void add(uint64_t began){const uint64_t took=nowUs()-began;count++;total+=took;uint64_t seen=slowest.load();while(took>seen && !slowest.compare_exchange_weak(seen,took)){}}};
static Timed gTimePipeline,gTimeLibrary,gTimeFunction,gTimeEncodeToCommit;
static Timed gTimeWaitScheduled,gTimeWaitCompleted;
static Timed gTimeResourceWait;
static std::atomic<uint64_t> gResourceChecks,gResourceSkipped;
static Timed gTimeSurfaceFlush;
static std::atomic<uint64_t> gSurfaceFlushBytes,gSurfaceFlushDuplicates;
struct EncodedWork {uint32_t passes,draws,dispatches,blits;uint64_t pixels;};
struct CommitRecord {uint64_t committedUs=0,callbackUs=0,ageUs=0;int64_t scheduledUs=-1;uint32_t index=0;EncodedWork work={};};
static CommitRecord gCommitRing[32];
// Where the time between two render commits goes, by how long that interval was: [0] under 11 ms, [1] to 16.7, [2] to 33, [3] to 200 ms
// (longer ones are idle). pg = the earlier render buffer's commit-to-callback, enc = this buffer's creation-to-commit, res = what is left
// (negative when the two overlapped), kpx = the earlier one's thousands of pixels, hv = how many earlier ones were over 30 Mpx.
// ---- frame trace: one record per command buffer and per wait, appended to a file by a writer thread ----
// The file is read by the kernel's diagnostic export (BootDiagExport.c lists it), so a hang or a reset still leaves everything up to then.
// 72-byte records: type 1 command buffer {idx, t0 created, t1 committed, t2 scheduled (0: unknown), t3 completion callback, a passes, b draws,
// c thousands of pixels, d blits, tid creator thread, cpu0/cpu1 its cumulative CPU microseconds at creation and at commit, tid2 committing
// thread}; type 2 waitUntilCompleted {t0 begin, t1 end, tid, a caller (low 32 bits), cpu0 the thread's CPU time at the start, cpu1 at the end};
// type 3 the same for waitUntilScheduled; type 4 a thread's name {tid, 24 characters in t0..t2}. Times are nowUs().
struct TraceRec {uint32_t type,idx;uint64_t t0,t1,t2,t3;uint32_t a,b,c,d,tid,cpu0,cpu1,tid2;};
static_assert(sizeof(TraceRec)==72,"trace record");
static TraceRec gTrace[16384];
static std::atomic<uint32_t> gTraceHead{0};
static std::atomic<bool> gTraceStarted{false};
static uint32_t threadCpuUs() {
 thread_basic_info_data_t info;mach_msg_type_number_t count=THREAD_BASIC_INFO_COUNT;
 if(thread_info(pthread_mach_thread_np(pthread_self()),THREAD_BASIC_INFO,(thread_info_t)&info,&count)!=KERN_SUCCESS)return 0;
 return (uint32_t)((uint64_t)(info.user_time.seconds+info.system_time.seconds)*1000000ull+(uint64_t)(info.user_time.microseconds+info.system_time.microseconds));
}
static uint32_t threadIdLow() {uint64_t id=0;pthread_threadid_np(NULL,&id);return (uint32_t)id;}
static void tracePush(const TraceRec &rec) {
 const uint32_t at=gTraceHead.fetch_add(1);
 gTrace[at%16384]=rec;
 gTrace[at%16384].idx=rec.type==1?rec.idx:at;
}
static void traceStartWriter();
// type 5 swap served by the scanout client: {idx, t0 offer arrived, t1 GPU copy returned, t2 swap completed, a sequence, b result}
extern "C" void NBTraceSwap(uint64_t offered,uint64_t copied,uint64_t completed,uint32_t sequence,uint32_t result) {
 TraceRec rec={};rec.type=5;rec.t0=offered;rec.t1=copied;rec.t2=completed;rec.a=sequence;rec.b=result;tracePush(rec);
 traceStartWriter();
}
static void traceNote(uint32_t tid) {
 static std::atomic<uint32_t> seen[64];
 for(unsigned i=0;i<64;i++){uint32_t v=seen[i].load();if(v==tid)return;if(!v){uint32_t zero=0;if(seen[i].compare_exchange_strong(zero,tid))break;if(seen[i].load()==tid)return;}}
 TraceRec rec={};rec.type=4;rec.tid=tid;pthread_getname_np(pthread_self(),(char *)&rec.t0,24);tracePush(rec);
}

// ---- sampler: where the render thread's CPU goes between a command buffer's creation and its commit ----
// A thread suspends the render thread every 500 us while it is inside that window and keeps the program counter plus the frame-pointer chain in a
// ring (no allocation, no locks: the suspended thread may hold any). The writer thread resolves the addresses with dladdr and rewrites cpu.profile
// every few seconds: L = samples whose leaf is that symbol, I = samples with that symbol anywhere in the chain.
static std::atomic<mach_port_t> gSampleThread{0};
static std::atomic<uint64_t> gSampleTop{0};
struct StackSample {uint64_t frames[8];};
static StackSample gSamples[8192];
static std::atomic<uint32_t> gSampleHead{0};
static std::atomic<bool> gSamplerStarted{false};
static void sampleWindowOpen() {
#ifndef NB_SAMPLER
 return;   // the sampler suspends the render thread 2000 times a second: off unless asked for
#endif
 char name[32]={};pthread_getname_np(pthread_self(),name,sizeof name);
 if(strncmp(name,"com.apple.coreanimation",23))return;
 gSampleTop.store((uint64_t)pthread_get_stackaddr_np(pthread_self()));
 gSampleThread.store(pthread_mach_thread_np(pthread_self()));
 if(!gSamplerStarted.exchange(true))std::thread([]{
  pthread_setname_np("frame-sampler");
  for(;;) {
   usleep(500);
   const mach_port_t port=gSampleThread.load();
   if(!port)continue;
   if(thread_suspend(port)!=KERN_SUCCESS)continue;
   arm_thread_state64_t state;mach_msg_type_number_t count=ARM_THREAD_STATE64_COUNT;
   StackSample sample={};
   if(thread_get_state(port,ARM_THREAD_STATE64,(thread_state_t)&state,&count)==KERN_SUCCESS) {
    const uint64_t mask=0x0000007fffffffffull,top=gSampleTop.load();
    const uint64_t sp=arm_thread_state64_get_sp(state);
    unsigned n=0;
    sample.frames[n++]=arm_thread_state64_get_pc(state)&mask;
    sample.frames[n++]=arm_thread_state64_get_lr(state)&mask;
    uint64_t fp=arm_thread_state64_get_fp(state)&mask;
    while(n<8 && fp>=sp && fp+16<=top && !(fp&15)) {
     const uint64_t *record=(const uint64_t *)fp;
     sample.frames[n++]=record[1]&mask;
     const uint64_t next=record[0]&mask;
     if(next<=fp)break;
     fp=next;
    }
   }
   thread_resume(port);
   if(sample.frames[0])gSamples[gSampleHead.fetch_add(1)%8192]=sample;
  }
 }).detach();
}
static void sampleWindowClose() {
 if(gSampleThread.load()==pthread_mach_thread_np(pthread_self()))gSampleThread.store(0);
}
static void sampleWriteProfile(uint32_t &consumed,int &fd,const char *const *paths) {
 static std::unordered_map<uint64_t,std::string> names;
 static std::unordered_map<std::string,uint32_t> leaf,inclusive;
 struct AddressCount {uint32_t leaf=0,inclusive=0;};
 static std::unordered_map<uint64_t,AddressCount> addresses;
 static uint32_t total=0,rounds=0;
 const uint32_t head=gSampleHead.load();
 if(head-consumed>8000)consumed=head-8000;
 auto resolve=[&](uint64_t address)->const std::string & {
  auto it=names.find(address);if(it!=names.end())return it->second;
  Dl_info info={};std::string name;
  if(dladdr((const void *)address,&info)){
   const char *image=info.dli_fname?strrchr(info.dli_fname,'/'):NULL;image=image?image+1:(info.dli_fname?info.dli_fname:"?");
   char text[256];
   if(info.dli_sname)snprintf(text,sizeof text,"%s`%s+%llu",image,info.dli_sname,(unsigned long long)(address-(uint64_t)info.dli_saddr));
   else snprintf(text,sizeof text,"%s`+0x%llx",image,(unsigned long long)(address-(uint64_t)info.dli_fbase));
   name=text;
  } else name="?";
  return names[address]=name;
 };
 while(consumed<head) {
  const StackSample &sample=gSamples[consumed%8192];++consumed;++total;
  leaf[resolve(sample.frames[0])]++;
  addresses[sample.frames[0]].leaf++;
  for(unsigned i=0;i<8 && sample.frames[i];i++){bool dup=false;for(unsigned j=0;j<i;j++)if(sample.frames[j]==sample.frames[i])dup=true;if(!dup)addresses[sample.frames[i]].inclusive++;}
  std::string seen[8];unsigned count=0;
  for(unsigned i=0;i<8 && sample.frames[i];i++) {
   std::string name=resolve(sample.frames[i]);
   const size_t plus=name.rfind('+');if(plus!=std::string::npos && i>0)name.resize(plus);
   bool dup=false;for(unsigned j=0;j<count;j++)if(seen[j]==name)dup=true;
   if(!dup){seen[count++]=name;inclusive[name]++;}
  }
 }
 if(++rounds%12)return;
 if(fd<0)for(int i=0;i<2 && fd<0;i++)fd=open(paths[i],O_WRONLY|O_CREAT|O_TRUNC,0644);
 if(fd<0)return;
 auto top=[&](std::unordered_map<std::string,uint32_t> &map,char tag,unsigned limit,std::string &out) {
  std::vector<std::pair<uint32_t,std::string>> rows;
  for(auto &entry:map)rows.push_back({entry.second,entry.first});
  std::sort(rows.rbegin(),rows.rend());
  for(unsigned i=0;i<rows.size() && i<limit;i++){char line[320];snprintf(line,sizeof line,"%c %u %s\n",tag,rows[i].first,rows[i].second.c_str());out+=line;}
 };
 std::string out="samples "+std::to_string(total)+"\n";
 top(leaf,'L',60,out);top(inclusive,'I',90,out);
 {   // exact addresses (image path, offset in the image) for offline symbolization, the busiest ones
  std::vector<std::pair<uint32_t,uint64_t>> rows;
  for(auto &entry:addresses)rows.push_back({entry.second.inclusive,entry.first});
  std::sort(rows.rbegin(),rows.rend());
  for(unsigned i=0;i<rows.size() && i<1500;i++){
   Dl_info info={};if(!dladdr((const void *)rows[i].second,&info) || !info.dli_fname)continue;
   char line[400];snprintf(line,sizeof line,"A %u %u %s 0x%llx\n",rows[i].first,addresses[rows[i].second].leaf,info.dli_fname,(unsigned long long)(rows[i].second-(uint64_t)info.dli_fbase));
   out+=line;
  }
 }
 ftruncate(fd,0);lseek(fd,0,SEEK_SET);
 if(write(fd,out.data(),out.size())<0)return;
}
static void traceStartWriter() {
 // Scion: the frame trace (a thread writing frames.trace and cpu.profile under backboardd's caches every 0.4 s) only when asked for.
 static const bool wanted=getenv("HAKIOS_METAL_TRACE")!=nullptr;
 if(!wanted)return;
 bool expected=false;
 if(!gTraceStarted.compare_exchange_strong(expected,true))return;
 std::thread([]{
  pthread_setname_np("frame-trace");
  int fd=-1;
  static const char *const paths[]={"/private/var/mobile/Library/Caches/com.apple.backboardd/m2v/frames.trace","/private/var/root/Library/Caches/com.apple.backboardd/m2v/frames.trace"};
  uint32_t written=0,sampled=0;int profileFd=-1;
  static const char *const profilePaths[]={"/private/var/mobile/Library/Caches/com.apple.backboardd/m2v/cpu.profile","/private/var/root/Library/Caches/com.apple.backboardd/m2v/cpu.profile"};
  for(;;) {
   usleep(400000);
   sampleWriteProfile(sampled,profileFd,profilePaths);
   if(fd<0)for(const char *path:paths){fd=open(path,O_WRONLY|O_CREAT|O_TRUNC,0644);if(fd>=0)break;}
   if(fd<0)continue;
   uint32_t head=gTraceHead.load();
   if(head<written+4)continue;
   head-=4;                                   // records still being filled stay for the next round
   if(head-written>16000)written=head-16000;   // the ring lapped the writer: the oldest are gone
   while(written<head){
    uint32_t n=head-written;const uint32_t room=16384-written%16384;if(n>room)n=room;
    if(write(fd,&gTrace[written%16384],n*sizeof(TraceRec))<0)break;
    written+=n;
   }
  }
 }).detach();
}

struct FrameAttribution {
 uint64_t prevCommitUs=0,prevCtcUs=0,prevKpx=0;
 struct Bin {uint32_t n=0,heavy=0;uint64_t sumI=0,sumPg=0,sumEnc=0,sumKpx=0;int64_t sumRes=0;} bins[4];
};
static FrameAttribution gAttribution;
// Who calls waitUntilCompleted: the caller's return address (the 36 low bits) and its caller's, with a count and the total wait.
struct WaitCaller {std::atomic<uint64_t> lr{0},lr2{0};std::atomic<uint32_t> n{0};std::atomic<uint64_t> us{0};char thread[24]={0},symbol[28]={0};};
static WaitCaller gWaitCallers[8];
static void noteWaitCaller(uint64_t lr,uint64_t lr2,uint64_t us) {
 for(unsigned i=0;i<8;i++) {
  uint64_t seen=gWaitCallers[i].lr.load();
  if(!seen){uint64_t zero=0;if(gWaitCallers[i].lr.compare_exchange_strong(zero,lr)){
   gWaitCallers[i].lr2=lr2;pthread_getname_np(pthread_self(),gWaitCallers[i].thread,sizeof gWaitCallers[i].thread);
   Dl_info info;if(dladdr((void*)(uintptr_t)lr2,&info)&&info.dli_sname)strlcpy(gWaitCallers[i].symbol,info.dli_sname,sizeof gWaitCallers[i].symbol);
  }seen=gWaitCallers[i].lr.load();}
  if(seen==lr){gWaitCallers[i].n++;gWaitCallers[i].us+=us;return;}
 }
}
static std::mutex gCommitLock;
// Command buffers committed in the last windowUs microseconds (at most the ring's 32): shader priming waits while the render server animates.
extern "C" unsigned native_bridge_metal_recent_commits(uint64_t windowUs) {
 const uint64_t now=nowUs();unsigned n=0;
 std::lock_guard<std::mutex> lock(gCommitLock);
 for(const CommitRecord &r: gCommitRing)if(r.index && r.committedUs<=now && now-r.committedUs<=windowUs)n++;
 return n;
}
static std::mutex gProblemLock;
static char gLastProblems[2][200];
// The process's first problem, kept: a client process has no telemetry table, and its first refusal is usually the cause of the rest.
static char gFirstProblem[200];
// Called once with the first problem, on the thread that hit it: a polling reader missed WidgetRenderer's, which crashed within its first second.
void (*native_bridge_metal_problem_hook)(const char *);
static void noteProblem(NSString *what) {
 gProblems++;
 std::lock_guard<std::mutex> lock(gProblemLock);
 // A device answer the runtime lacks is reported at creation in every process and is harmless: the first problem is the next one.
 if(!gFirstProblem[0] && ![what hasPrefix:@"native-metal: no device answer"]) {
  strlcpy(gFirstProblem,what.UTF8String?:"?",sizeof gFirstProblem);
  if(native_bridge_metal_problem_hook)native_bridge_metal_problem_hook(gFirstProblem);
 }
 memcpy(gLastProblems[1],gLastProblems[0],sizeof gLastProblems[0]);
 strlcpy(gLastProblems[0],what.UTF8String?:"?",sizeof gLastProblems[0]);
}
// Scion: every line also to the plug-in's own log (HakiosMetalVK.mm: the console and a file), where a system process's NSLog is not seen.
void (*native_bridge_metal_log_hook)(const char *);
#define NBLOG(...) do{NSString *nbText=[NSString stringWithFormat:__VA_ARGS__];NSLog(@"%@",nbText);\
 if(native_bridge_metal_log_hook)native_bridge_metal_log_hook(nbText.UTF8String?:"?");noteProblem(nbText);}while(0)

// ---- what a process does with its drawables: said once each, and as a tally at its 1st, 100th and 1000th commit and every 1000th after ----
// The Astronomy wallpaper (AegirPoster) made every pipeline and presented nothing (docs/metal.md, builds 49 and 50). These lines say which of
// the steps between happen: textures over IOSurfaces (a CAMetalLayer's drawables), presents through a command buffer (presentDrawable:) and
// presents by the drawable itself (-[CAMetalDrawable present], which this device never sees otherwise), commits, and large texture loads.
// Not problems: written to the log without counting in the status line's refusals.
#define NBSAY(...) do{NSString *nbText=[NSString stringWithFormat:__VA_ARGS__];NSLog(@"%@",nbText);\
 if(native_bridge_metal_log_hook)native_bridge_metal_log_hook(nbText.UTF8String?:"?");}while(0)
/* P12.7.3 logging-only experiment: select a fresh test process with
 * HAKIOS_METAL_LOG_AB=0 (existing logging) or 1 (one refusal per second
 * per selector). No changes to nil, texture lifetime or other NBLOG paths.
 * The environment is read once, not queried on each request. */
struct P1273LogStats {
 std::atomic<uint64_t> calls{0},printed{0},suppressed{0},elapsedUs{0},nextPrint{0},nextReport{0};
 std::atomic<uint64_t> format[1025]{}; // 1024 = out-of-range format bucket
 std::atomic<uint64_t> distinct{0};
};
static P1273LogStats p1273LogStats[2];
static int p1273LogMode() {
 static const int mode=[] {
  const char *s=getenv("HAKIOS_METAL_LOG_AB");
  return s && !strcmp(s,"0")?0:s && !strcmp(s,"1")?1:-1;
 }();
 return mode;
}
static bool p1273LogDue(std::atomic<uint64_t>& next,uint64_t now) {
 uint64_t old=next.load(std::memory_order_relaxed);
 return now>=old && next.compare_exchange_strong(old,now+1000000,std::memory_order_relaxed);
}
static void p1273Unsupported(unsigned selector,bool baselinePrint,NSString *message,void *caller,MTLTextureDescriptor *d,bool backed) {
 const int envMode=p1273LogMode();
 const int liveMode=envMode<0?p1274_user_mode():-1;
 const int mode=envMode>=0?envMode:liveMode;
 if(mode<0) {if(baselinePrint)NBLOG(@"%@",message);return;}
 if(envMode<0 && liveMode==2 && !p1274_user_observing())return; /* hot tail: suppress only, no sysctl events */
 P1273LogStats &s=p1273LogStats[selector];
 const uint64_t start=nowUs(),n=++s.calls;
 const NSUInteger fmt=d?d.pixelFormat:0;
 const unsigned bucket=fmt<1024?(unsigned)fmt:1024;
 const uint64_t fmtCount=++s.format[bucket];
 const bool firstFormat=fmtCount==1 && ++s.distinct<=16;
 if(baselinePrint){
  if(mode==0 || (mode==1 && p1273LogDue(s.nextPrint,start))){NBLOG(@"%@",message);s.printed++;}
  else s.suppressed++;
 }
 s.elapsedUs+=nowUs()-start;
 if(n==1 || n==64 || p1273LogDue(s.nextReport,start)){
  if(liveMode>=0){
   uint64_t dims=((uint64_t)(uint32_t)d.width<<32)|(uint32_t)d.height;
   uint64_t flags=((uint64_t)(uint16_t)d.textureType<<48)|((uint64_t)(uint16_t)d.storageMode<<32)|
                  ((uint64_t)(uint16_t)d.mipmapLevelCount<<16)|(backed?1u:0u);
   (void)p1274_emit(selector+1,n,s.printed.load(),s.suppressed.load(),s.elapsedUs.load(),fmt,dims,flags);
  }
  if(mode!=2){
  NBSAY(@"native-metal-p1273: mode=%d selector=%u pid=%d tid=%u ticks=%llu calls=%llu printed=%llu suppressed=%llu elapsed_us=%llu",
   mode,selector,getpid(),threadIdLow(),(unsigned long long)mach_absolute_time(),
   (unsigned long long)n,(unsigned long long)s.printed.load(),
   (unsigned long long)s.suppressed.load(),(unsigned long long)s.elapsedUs.load());
  NBSAY(@"native-metal-p1273-desc: selector=%u pid=%d ticks=%llu format=%lu format_calls=%llu distinct=%llu width=%lu height=%lu type=%lu mips=%lu backed=%d storage=%lu",
   selector,getpid(),(unsigned long long)mach_absolute_time(),(unsigned long)fmt,
   (unsigned long long)fmtCount,(unsigned long long)s.distinct.load(),(unsigned long)d.width,(unsigned long)d.height,
   (unsigned long)d.textureType,(unsigned long)d.mipmapLevelCount,backed?1:0,(unsigned long)d.storageMode);
  }
 }
 if(firstFormat && mode!=2)NBSAY(@"native-metal-p1273-first-format: selector=%u pid=%d format=%lu depth=%lu array=%lu samples=%lu",
    selector,getpid(),(unsigned long)fmt,(unsigned long)d.depth,(unsigned long)d.arrayLength,(unsigned long)d.sampleCount);
 if(n==1){
  Dl_info at={};
  if(dladdr(caller,&at)){
   uint64_t offset=(uintptr_t)caller-(uintptr_t)at.dli_fbase;
   if(liveMode>=0)(void)p1274_emit(3,20+selector,0,UINT64_MAX,1,0,
       at.dli_fname && strstr(at.dli_fname,"ImageIO")?1:0,offset);
   if(mode!=2)NBSAY(@"native-metal-p1273: selector=%u first-caller=%s+0x%llx",
    selector,at.dli_fname?at.dli_fname:"unknown",(unsigned long long)offset);
  }
 }
}
/* Rev14.1: scoped CPU/wall measurements, no fake pipeline success.
 * The drawable pilot is off by default; never wait in commit/present/fence paths. */
static bool p141_target();
static bool p15371_poster_target(){
 static const bool eligible=[](){const char *n=getprogname();return n && (!strcmp(n,"PosterBoard") || !strcmp(n,"CollectionsPoster"));}();
 return eligible;
}
static bool p15371_cost_target(){return p141_target() || p15371_poster_target();}
struct P141Cost {std::atomic<uint64_t> n{0},wall{0},cpu{0},cpuValid{0};};
static P141Cost p141_cost[8]; /* library,function,render/legacy pipeline,submit,texture,IOSurface,compute pipeline,dispatch */
static void p141_report();
struct P141Scope {
 unsigned stage;uint64_t began;uint32_t cpu;
 explicit P141Scope(unsigned s):stage(s),began(0),cpu(0){if(s>=4?p15371_poster_target():p15371_cost_target()){began=nowUs();cpu=threadCpuUs();}}
 ~P141Scope(){if(!began)return;uint32_t end=threadCpuUs();auto &c=p141_cost[stage];c.n++;c.wall+=nowUs()-began;
  if(cpu && end>=cpu){c.cpu+=end-cpu;c.cpuValid++;}
  if(stage>=4 && p15371_poster_target())p141_report();}
};
static std::atomic<uint64_t> p141_drawables{0},p141_waits{0},p141_waitUs{0},p141_pipelineRefused{0},p141_nextReport{0};
static IMP p141_originalNext;
static bool p141_target(){
 static const bool eligible=[](){const char *n=getprogname();return n &&
    (!strcmp(n,"CoreLocationVanillaWhenInUseAuthPromptPlugin") || !strcmp(n,"com.apple.WebKit.GPU"));}();
 return eligible;
}
static int p141_read_int(const char *key){
 int v=0;size_t n=sizeof(v);return sysctlbyname(key,&v,&n,NULL,0)==0 && n==sizeof(v)?v:0;
}
static bool p1547_efficiency_target(){
 static const bool eligible=[](){
  const char *n=getprogname();
  return n && (p15371_poster_target() || !strcmp(n,"backboardd") || !strcmp(n,"SpringBoard") ||
    !strcmp(n,"EmojiPosterExtension") || !strcmp(n,"GradientPosterExtension")) &&
    p141_read_int("kern.hakios.p1547_profile")==1;
 }();
 return eligible;
}
static std::atomic<uint64_t> p1547_fn_hits{0},p1547_fn_misses{0},p1547_fn_stores{0},p1547_fn_us{0};
static std::atomic<unsigned> p1547_fn_live{0};
static void p1547_fn_note(bool hit,uint64_t began){
 uint64_t n=hit?p1547_fn_hits.fetch_add(1)+1:p1547_fn_misses.fetch_add(1)+1;
 if(hit)p1547_fn_us+=nowUs()-began;
 if(n<=2 || n%64==0)NBSAY(@"p1547-metal-function: pid=%d proc=%s ticks=%llu hits=%llu misses=%llu stores=%llu live=%u hit_wall_us=%llu scope=exact_live_library",
  getpid(),getprogname(),(unsigned long long)mach_absolute_time(),(unsigned long long)p1547_fn_hits.load(),
  (unsigned long long)p1547_fn_misses.load(),(unsigned long long)p1547_fn_stores.load(),p1547_fn_live.load(),(unsigned long long)p1547_fn_us.load());
}
static std::atomic<uint64_t> p15371_cache_hits{0},p15371_cache_misses{0},p15371_cache_bypass{0},p15371_cache_stored{0};
static void p141_report(){
 if(!p15371_cost_target())return;
 uint64_t now=nowUs(),next=p141_nextReport.load(std::memory_order_relaxed);
 if(now<next || !p141_nextReport.compare_exchange_strong(next,now+5000000))return;
 for(unsigned s=0;s<(p15371_poster_target()?8u:4u);s++){
  auto &c=p141_cost[s];
  NBSAY(@"p127141-metal-cost: pid=%d proc=%s ticks=%llu stage=%u n=%llu wall_us=%llu cpu_us=%llu cpu_valid=%llu",
    getpid(),getprogname(),(unsigned long long)mach_absolute_time(),s,(unsigned long long)c.n.load(),
    (unsigned long long)c.wall.load(),(unsigned long long)c.cpu.load(),(unsigned long long)c.cpuValid.load());
 }
 if(p15371_poster_target())NBSAY(@"p15371-metal: pid=%d proc=%s ticks=%llu hits=%llu misses=%llu bypass=%llu stored=%llu scope=exact_live_function_pipeline",getpid(),getprogname(),(unsigned long long)mach_absolute_time(),(unsigned long long)p15371_cache_hits.load(),(unsigned long long)p15371_cache_misses.load(),(unsigned long long)p15371_cache_bypass.load(),(unsigned long long)p15371_cache_stored.load());
 NmbShaderCacheStats cache={};bool ok=gDevice && nmb_device_shader_cache_stats(gDevice,&cache);
 NBSAY(@"p127141-metal-producer: pid=%d proc=%s ticks=%llu drawables=%llu waits=%llu wait_us=%llu library_refused=%llu cache_valid=%u hits=%llu misses=%llu driver_hits=%llu driver_misses=%llu",
    getpid(),getprogname(),(unsigned long long)mach_absolute_time(),(unsigned long long)p141_drawables.load(),
    (unsigned long long)p141_waits.load(),(unsigned long long)p141_waitUs.load(),(unsigned long long)p141_pipelineRefused.load(),
    ok?1:0,(unsigned long long)cache.hits,(unsigned long long)cache.misses,(unsigned long long)cache.driver_hits,(unsigned long long)cache.driver_misses);
}
static id p141_nextDrawable(id self,SEL cmd){
 typedef id(*Next)(id,SEL);
 static thread_local uint64_t checked=0,last=0;
 static thread_local uintptr_t layer=0;
 static thread_local int enabled=0,budget=0;
 uint64_t now=nowUs();
 if(!checked || now<checked || now-checked>=250000){
  enabled=p141_read_int("kern.hakios.p127141_metal_pacing")==1;
  budget=enabled?p141_read_int("kern.hakios.p12714_fps"):0;checked=now;
 }
 bool ours=[(CAMetalLayer*)self device]==gDeviceObject;
 uintptr_t identity=(uintptr_t)(__bridge void*)self;
 if(ours && enabled && (budget==20 || budget==30) && layer==identity && last && now>=last){
  uint64_t interval=1000000u/(unsigned)budget,elapsed=now-last;
  if(elapsed<interval){
   uint64_t began=nowUs();usleep((useconds_t)(interval-elapsed));p141_waits++;p141_waitUs+=nowUs()-began;
  }
 }
 id drawable=((Next)p141_originalNext)(self,cmd);
 if(ours && drawable){p141_drawables++;last=nowUs();layer=identity;}
 return drawable;
}
static void p141_watchDrawables(){
 if(!p141_target())return;
 Class cls=objc_getClass("CAMetalLayer");SEL sel=@selector(nextDrawable);
 if(!cls)return;
 Method m=class_getInstanceMethod(cls,sel);
 if(!m)return;
 p141_originalNext=method_getImplementation(m);
 if(!p141_originalNext || p141_originalNext==(IMP)p141_nextDrawable)return;
 class_replaceMethod(cls,sel,(IMP)p141_nextDrawable,method_getTypeEncoding(m));
 NBSAY(@"p127141-metal-producer: pid=%d proc=%s drawable admission installed opt-in scope=thread_layer",getpid(),getprogname());
}
static std::atomic<uint64_t> gSaidSurfaceTextures,gBufferPresents,gDrawablePresents,gBigLoads,gBigLoadBytes,gBigLoadUs;
// (no-copy buffers made, by callers and over IOSurfaces, and released: newBufferWithBytesNoCopy:, surfaceBuffer below)
static std::atomic<uint64_t> gNoCopyAll,gNoCopyMade,gNoCopyReleased,gSurfaceImportsMade,gSurfaceImportsReleased;
static std::atomic<bool> gSaidSurface,gSaidBufferPresent,gSaidDrawablePresent,gSaidBigLoad,gSaidCommit;
static thread_local bool tPresentingForBuffer;
// A texture load (replaceRegion:) of this many bytes or more is a large one.
static const uint64_t kBigLoad=4u<<20;
static bool firstTime(std::atomic<bool> &said) {bool no=false;return said.compare_exchange_strong(no,true);}
static void sayTally(uint64_t commits) {
 NBSAY(@"native-metal: at commit %llu: %llu textures over IOSurfaces, %llu presents by command buffers (presentDrawable:), %llu by drawables "
  "themselves (-present), %llu large texture loads (%llu MB in %llu ms)",(unsigned long long)commits,(unsigned long long)gSaidSurfaceTextures.load(),
  (unsigned long long)gBufferPresents.load(),(unsigned long long)gDrawablePresents.load(),(unsigned long long)gBigLoads.load(),
  (unsigned long long)(gBigLoadBytes.load()>>20),(unsigned long long)(gBigLoadUs.load()/1000));
 // Since the last tally: how fast commits came, the GPU's commit-to-completion, and what the runtime copied of no-copy buffers the driver
 // could not import (tools/metal/m2v/0002), against the no-copy buffers made, by callers and over IOSurfaces (the window server on Metal:
 // docs/metal.md, phase 5).
 static std::mutex lock;static uint64_t lastCommits,lastUs,lastDone,lastDoneUs,lastCopies[4];
 std::lock_guard<std::mutex> held(lock);
 uint64_t copies[4]={};nmb_host_copies(copies);
 const uint64_t now=nowUs(),done=gTimeEncodeToCommit.count.load(),doneUs=gTimeEncodeToCommit.total.load();
 const uint64_t n=commits-lastCommits,span=lastUs?now-lastUs:0,completions=done-lastDone;
 NBSAY(@"native-metal: commits %llu to %llu: %llu ms apart on average, the GPU's commit to completion %llu us on average (%llu ms the "
  "slowest yet); copies of no-copy buffers not imported: %llu KB in (%llu ms), %llu KB out (%llu ms); no-copy buffers %llu by callers, %llu over "
  "IOSurfaces",(unsigned long long)lastCommits+1,(unsigned long long)commits,(unsigned long long)(lastUs&&n?span/n/1000:0),
  (unsigned long long)(completions?(doneUs-lastDoneUs)/completions:0),(unsigned long long)(gTimeEncodeToCommit.slowest.load()/1000),
  (unsigned long long)((copies[0]-lastCopies[0])>>10),(unsigned long long)((copies[2]-lastCopies[2])/1000000),
  (unsigned long long)((copies[1]-lastCopies[1])>>10),(unsigned long long)((copies[3]-lastCopies[3])/1000000),
  (unsigned long long)gNoCopyAll.load(),(unsigned long long)gSurfaceImportsMade.load());
 lastCommits=commits;lastUs=now;lastDone=done;lastDoneUs=doneUs;memcpy(lastCopies,copies,sizeof copies);
}
// -[CAMetalDrawable present] and its timed forms, counted and said the first time, then QuartzCore's own: a present not through a command
// buffer reaches the drawable only. Installed once, with the device (native_bridge_metal_adopt).
static IMP gDrawablePresent,gDrawablePresentAtTime,gDrawablePresentAfter;
static void noteDrawablePresent(id drawable,const char *how) {
 if(tPresentingForBuffer)return;
 gDrawablePresents++;
 if(firstTime(gSaidDrawablePresent)) {
  id<MTLTexture> texture=[drawable respondsToSelector:@selector(texture)]?[(id<CAMetalDrawable>)drawable texture]:nil;
  NBSAY(@"native-metal: the first drawable presented by itself (%s, not through a command buffer): a %s, texture %lux%lu MTLPixelFormat %lu",how,
   object_getClassName(drawable),(unsigned long)texture.width,(unsigned long)texture.height,(unsigned long)texture.pixelFormat);
 }
}
// A drawable presented by itself is shown once the GPU has written it, as through a command buffer (presentDrawable:, in its completed
// handler): Metal's present waits for the work scheduled for the drawable, and here nothing between the GPU and the compositor does,
// so the compositor took the surface while the GPU still drew it. MoltenVK presents so, from the command buffer's scheduled handler
// (PPSSPP's menu showed bands of its frame over black). An extended-range one is then made what its surface says it is
// (drawable_xr_to_surface): the Astronomy wallpaper (AegirPoster) presents its BGR10_XR_sRGB drawable so, and the compositor showed
// the XR words as BGRA bytes: black, with a blue patch (docs/metal.md, phase 5).
static void presentWhenReady(id drawable,void (^forward)(void));   // resource snapshot below
static void drawablePresent(id self_,SEL cmd) {
 noteDrawablePresent(self_,"-present");
 presentWhenReady(self_,^{((void(*)(id,SEL))gDrawablePresent)(self_,cmd);});
}
static void drawablePresentAtTime(id self_,SEL cmd,CFTimeInterval t) {
 noteDrawablePresent(self_,"-presentAtTime:");
 presentWhenReady(self_,^{((void(*)(id,SEL,CFTimeInterval))gDrawablePresentAtTime)(self_,cmd,t);});
}
static void drawablePresentAfter(id self_,SEL cmd,CFTimeInterval t) {
 noteDrawablePresent(self_,"-presentAfterMinimumDuration:");
 presentWhenReady(self_,^{((void(*)(id,SEL,CFTimeInterval))gDrawablePresentAfter)(self_,cmd,t);});
}
static void watchDrawablePresents() {
 Class cls=objc_getClass("CAMetalDrawable");
 if(!cls)return;
 Method m;
 if((m=class_getInstanceMethod(cls,@selector(present))))gDrawablePresent=method_setImplementation(m,(IMP)drawablePresent);
 if((m=class_getInstanceMethod(cls,@selector(presentAtTime:))))gDrawablePresentAtTime=method_setImplementation(m,(IMP)drawablePresentAtTime);
 if((m=class_getInstanceMethod(cls,@selector(presentAfterMinimumDuration:))))gDrawablePresentAfter=method_setImplementation(m,(IMP)drawablePresentAfter);
}
// A command buffer's present of DRAWABLE, once the GPU is done: counted and said the first time.
enum PresentWhen {PresentNow,PresentAtTime,PresentAfterMinimumDuration};
static void presentForBuffer(id<MTLDrawable> drawable,PresentWhen when,CFTimeInterval time) {
 gBufferPresents++;
 if(firstTime(gSaidBufferPresent)) {
  id<MTLTexture> texture=[(id)drawable respondsToSelector:@selector(texture)]?[(id<CAMetalDrawable>)drawable texture]:nil;
  NBSAY(@"native-metal: the first drawable presented through a command buffer (presentDrawable:%s): a %s, texture %lux%lu MTLPixelFormat %lu",
   when==PresentAtTime?"atTime:":when==PresentAfterMinimumDuration?"afterMinimumDuration:":"",object_getClassName(drawable),(unsigned long)texture.width,(unsigned long)texture.height,(unsigned long)texture.pixelFormat);
 }
 tPresentingForBuffer=true;
 if(when==PresentAtTime)[drawable presentAtTime:time];
 else if(when==PresentAfterMinimumDuration)[drawable presentAfterMinimumDuration:time];
 else [drawable present];
 tPresentingForBuffer=false;
}
// The pixel formats textures were asked for (first eight distinct), with how many were refused: native_bridge_metal_formats.
static uint32_t gFormats[8];static unsigned gFormatCount;static std::atomic<uint64_t> gTextureRefusals;
// Textures over IOSurfaces: made, refused, and how many of the requests named a planar surface.
static std::atomic<uint64_t> gSurfaceTextures,gSurfaceRefusals,gSurfacePlanar;
// The last refused surface texture: the check that refused it (1 plane, 2 base, 3 plane range, 4 import, 5 texture), the surface's format,
// planes, requested plane, plane offset, plane row bytes and allocation, and the descriptor's size and pixel format.
struct SurfaceRefusal {uint32_t step,format,planes,plane,pixelFormat;uint64_t offset,row,allocation,width,height;};
static SurfaceRefusal gSurfaceLastRefusal;
// Shader priming's progress (PrimeShaders.h, in the plugin), for the PR row.
extern "C" volatile uint32_t native_prime_compiling,native_prime_libraries_done,native_prime_libraries_total,native_prime_made,native_prime_rate;
static void refuseSurface(uint32_t step,IOSurfaceRef surface,MTLTextureDescriptor *d,NSUInteger plane,uint64_t offset,uint64_t row) {
 gSurfaceRefusals++;
 SurfaceRefusal r={step,surface?IOSurfaceGetPixelFormat(surface):0,surface?(uint32_t)IOSurfaceGetPlaneCount(surface):0,(uint32_t)plane,
                   d?(uint32_t)d.pixelFormat:0,offset,row,surface?IOSurfaceGetAllocSize(surface):0,d?d.width:0,d?d.height:0};
 std::lock_guard<std::mutex> lock(gProblemLock);gSurfaceLastRefusal=r;
}
static void noteFormat(uint32_t format,bool made) {
 std::lock_guard<std::mutex> lock(gProblemLock);
 if(!made)gTextureRefusals++;
 for(unsigned i=0;i<gFormatCount;i++)if(gFormats[i]==format)return;
 if(gFormatCount<8)gFormats[gFormatCount++]=format;
}
static NSError *nbError(NSString *why) {
 return [NSError errorWithDomain:@"org.blu-sharky.native-metal" code:-1 userInfo:@{NSLocalizedDescriptionKey:why?:@"refused"}];
}
static NSString *lastError() {return [NSString stringWithUTF8String:nmb_last_error()];}
// The render pipeline journal: one line per render pipeline creation (when, on which thread, how long, the outcome, both functions with
// every constant value, the attachments, blending and vertex descriptor) appended to pipelines.log in the runtime's cache directory, which
// the board log exports with the caches (CacheExport.h): every pipeline a boot made, or was refused, can be made again on the host.
static std::mutex gJournalLock;
static std::string gJournalPath;
static uint64_t gJournalBegan;
static void journal(const std::string &line) {
 if(gJournalPath.empty())return;
 std::lock_guard<std::mutex> lock(gJournalLock);
 if(FILE *f=fopen(gJournalPath.c_str(),"a")){fwrite(line.data(),1,line.size(),f);fputc('\n',f);fclose(f);}
}

@interface NBObject : NSObject
@property(atomic,copy) NSString *label;
@end
@implementation NBObject
- (id<MTLDevice>)device {return gDeviceObject;}
- (void)doesNotRecognizeSelector:(SEL)selector {
 if(gMissing)gMissing(class_getName(object_getClass(self)),sel_getName(selector));
 noteProblem([NSString stringWithFormat:@"missing %s %s",class_getName(object_getClass(self)),sel_getName(selector)]);
 [super doesNotRecognizeSelector:selector];
}
@end

// ---- resources ----
// The wait takes a strong snapshot of already-committed buffers; new commits require the
// caller's usual resource synchronization. Storage dependency checks are in the runtime.
static std::atomic<uint64_t> gSourceLibraries,gSourceLibraryUs;   // libraries from MSL source, and the front end's time
static std::atomic<bool> gSaidSourceLibrary;
static NSMutableSet *gInFlight;
static void waitForResource(id resource);
// Resource SPI the runtime has no state for: no protected content (Metal's default options), and no owner transfer
// (memory attribution is the kernel driver's, by the importing task), refused as not supported.
#define NB_RESOURCE_SPI \
- (uint64_t)protectionOptions {return 0;} \
- (id<MTLHeap>)heap {return _parentHeap;} \
- (int)setOwnerWithIdentity:(unsigned)identity {(void)identity;return 46; /* KERN_NOT_SUPPORTED */} \
- (void)waitUntilComplete {waitForResource(self);}
@interface NBBuffer : NBObject
@property(nonatomic) NmbBuffer *handle;
@property(nonatomic) MTLResourceOptions options;
@property(nonatomic) void *wrapped;
@property(nonatomic) uint32_t s9SurfaceIdentity; // only for an import that actually retains an IOSurface
@property(nonatomic,strong) id<MTLHeap> parentHeap;   // the heap that made the buffer, nil otherwise
@property(nonatomic) NSUInteger heapOffset;
@end
@interface NBHeap : NBObject
@property(nonatomic) NmbHeap *handle;
@property(nonatomic) MTLResourceOptions options;
@property(nonatomic) MTLHeapType heapType;
@end
@interface NBTexture : NBObject
@property(nonatomic) NmbTexture *handle;
@property(nonatomic) NmbTextureDescriptor descriptor;
@property(nonatomic,strong) NBBuffer *buffer;
@property(nonatomic) IOSurfaceRef surface;
@property(nonatomic) NSUInteger offset,rowBytes;
@property(nonatomic,strong) id<MTLTexture> parent;
@property(nonatomic,strong) id<MTLHeap> parentHeap;
@property(nonatomic) NSUInteger heapOffset;
@end

// Scion: a CAMetalLayer of BGR10_XR or BGR10_XR_sRGB (the Astronomy wallpaper's) gets drawables over IOSurfaces the kernel makes as
// ordinary BGRA: MiniIOSurface substitutes 'w30r' (CoreAnimation's software renderer cannot draw into it), so the window server reads the
// surface as eight-bit BGRA, and the ten-bit codes Metal stored there came out as wrong colours. As the drawable is presented, its codes
// become the BGRA bytes the surface says it holds: each channel's value (c - 384) / 510, which a layer of these formats holds sRGB-encoded,
// clamped to [0, 1] (this panel shows nothing past it), as the byte nearest it, alpha opaque. A presented drawable's contents are
// CoreAnimation's from then on, so nothing of Metal's is lost. On the CPU, after the GPU has finished.
static void
drawable_xr_to_surface(id<MTLDrawable> drawable)
{
 static uint8_t byte_of[1024];
 static dispatch_once_t once;
 if(![(id)drawable respondsToSelector:@selector(texture)])return;
 id texture=[(id<CAMetalDrawable>)drawable texture];
 if(![texture isKindOfClass:[NBTexture class]])return;
 MTLPixelFormat format=[(id<MTLTexture>)texture pixelFormat];
 IOSurfaceRef surface=[(NBTexture *)texture surface];
 if((format!=MTLPixelFormatBGR10_XR && format!=MTLPixelFormatBGR10_XR_sRGB) || surface==nullptr ||
    IOSurfaceGetPixelFormat(surface)!='BGRA' || IOSurfaceGetBytesPerElement(surface)!=4)return;
 dispatch_once(&once,^{
  for(int c=0;c<1024;c++){double v=(c-384)/510.0;v=v<0?0:v>1?1:v;byte_of[c]=(uint8_t)lround(v*255);}
 });
 if(IOSurfaceLock(surface,0,nullptr)!=0)return;
 uint8_t *base=(uint8_t *)IOSurfaceGetBaseAddress(surface);
 size_t row=IOSurfaceGetBytesPerRow(surface),width=IOSurfaceGetWidth(surface),height=IOSurfaceGetHeight(surface);
 for(size_t y=0;y<height;y++) {
  uint32_t *w=(uint32_t *)(base+y*row);
  for(size_t x=0;x<width;x++) {
   uint32_t v=w[x];
   w[x]=0xff000000u|(uint32_t)byte_of[v>>20&0x3ff]<<16|(uint32_t)byte_of[v>>10&0x3ff]<<8|byte_of[v&0x3ff];
  }
 }
 sys_dcache_flush(base,row*height);
 IOSurfaceUnlock(surface,0,nullptr);
 static std::atomic<bool> said;
 if(!said.exchange(true) && native_bridge_metal_log_hook) {
  char line[160];
  snprintf(line,sizeof line,"native-metal: extended-range drawables (%zux%zu, pixel format %lu) become the BGRA bytes of their surfaces as they are presented",
           width,height,(unsigned long)format);
  native_bridge_metal_log_hook(line);
 }
}
// A no-copy import keeps its pages until the runtime frees it, which can be after the buffer object goes (a command buffer still using
// it). The owner's release (Metal's deallocator, an IOSurface's mapping) waits for that, as Metal's does: run earlier, the owner could
// unmap or reuse pages the GPU still reads or writes.
static void releaseBlock(void *context,void *pointer,uint64_t length) {
 gNoCopyReleased++;
 void (^deallocator)(void *,NSUInteger)=(__bridge_transfer void (^)(void *,NSUInteger))context;deallocator(pointer,(NSUInteger)length);
}
static void releaseSurface(void *context,void *,uint64_t) {gSurfaceImportsReleased++;CFRelease((IOSurfaceRef)context);}
@implementation NBBuffer
- (void)dealloc {
 nmb_buffer_release(_handle);
}
- (NSUInteger)length {return nmb_buffer_length(_handle);}
- (void *)contents {return nmb_buffer_contents(_handle);}
- (uint64_t)gpuAddress {return nmb_buffer_gpu_address(_handle);}
- (MTLResourceOptions)resourceOptions {return _options;}
- (MTLStorageMode)storageMode {return (MTLStorageMode)((_options&MTLResourceStorageModeMask)>>MTLResourceStorageModeShift);}
- (MTLCPUCacheMode)cpuCacheMode {return (MTLCPUCacheMode)((_options&MTLResourceCPUCacheModeMask)>>MTLResourceCPUCacheModeShift);}
- (MTLHazardTrackingMode)hazardTrackingMode {return (MTLHazardTrackingMode)((_options&MTLResourceHazardTrackingModeMask)>>MTLResourceHazardTrackingModeShift);}
- (void)didModifyRange:(NSRange)range {(void)range;}
- (BOOL)isAliasable {return nmb_buffer_is_aliasable(_handle);}
- (void)makeAliasable {if(!nmb_buffer_make_aliasable(_handle))NBLOG(@"native-metal: buffer makeAliasable refused: %@",lastError());}
// Debug markers name ranges for GPU tools; they change nothing the GPU computes.
- (void)addDebugMarker:(NSString *)marker range:(NSRange)range {(void)marker;(void)range;}
- (void)removeAllDebugMarkers {}
- (MTLPurgeableState)setPurgeableState:(MTLPurgeableState)state {
 const uint64_t answer=nmb_buffer_set_purgeable_state(_handle,state);
 if(!answer)NBLOG(@"native-metal: buffer setPurgeableState refused: %@",lastError());
 return (MTLPurgeableState)answer;
}
- (NSUInteger)allocatedSize {return nmb_buffer_length(_handle);}
- (IOSurfaceRef)iosurface {return nullptr;}   // a buffer is never the backing of a surface here (surfaces back textures)
NB_RESOURCE_SPI
@end
// Reuse only an import still held by a texture/view or pending command. Weak
// values never extend a GPU allocation's lifetime. The strong buffer snapshot
// and its retained surface prevent object/address reuse during a hit. A new
// mapping, allocation identity or size needs a separate import; ordinary
// caller-owned no-copy buffers do not enter this cache.
static NSMapTable<NSValue *,NBBuffer *> *gSurfaceImports;
static std::mutex gSurfaceImportLock;
// The driver imports an IOSurface's memory as the buffer its kernel makes of it by the surface's ID, not as other host pages (PanVK on
// HakiosMali: tools/mesa/panvk/panvk-host-memory.patch; Turnip on HakiosGPU likewise): the surface mapped at base is told to it
// (tools/mesa/hakios-drm: hakios_drm_host_surface) before the runtime imports the pages. A driver without the call copies instead.
static void tellHostSurface(IOSurfaceRef surface,void *base,size_t bytes) {
 static void (*tell)(const void *,uint64_t,uint32_t);
 static std::once_flag once;
 std::call_once(once,[]{
  if(void *driver=gLoaderPath.empty()?nullptr:dlopen(gLoaderPath.c_str(),RTLD_NOW|RTLD_NOLOAD))
   tell=(void (*)(const void *,uint64_t,uint32_t))dlsym(driver,"hakios_drm_host_surface");
 });
 if(tell)tell(base,bytes,IOSurfaceGetID(surface));
}
// The runtime watches each imported surface (nmb_buffer_watch_surface; metal2vulkan's surface_watch.rs): a two-plane YCbCr texture over
// it converts its planes again only where the surface's seed changed (the window server's wallpaper was converted at every frame, 9.4 ms
// of the GPU's 16), and its GPU writes are announced once queued. The driver announces them to the kernel as a device's write
// (tools/mesa/hakios-drm: hakios_drm_surface_written; the seed changes, the lines the kernel cleaned stay clean); where it cannot (an
// older driver, or a surface the driver copied), a lock and unlock for writing changes the seed, as a processor's write.
static uint32_t surfaceSeed(void *context) {return IOSurfaceGetSeed((IOSurfaceRef)context);}
static void surfaceWritten(void *context) {
 static int (*written)(uint32_t);
 static std::once_flag once;
 std::call_once(once,[]{
  if(void *driver=gLoaderPath.empty()?nullptr:dlopen(gLoaderPath.c_str(),RTLD_NOW|RTLD_NOLOAD))
   written=(int (*)(uint32_t))dlsym(driver,"hakios_drm_surface_written");
 });
 IOSurfaceRef surface=(IOSurfaceRef)context;
 if(written && written(IOSurfaceGetID(surface))==0)return;
 if(IOSurfaceLock(surface,0,nullptr)==0)IOSurfaceUnlock(surface,0,nullptr);
}
static NBBuffer *surfaceBuffer(IOSurfaceRef surface,void *base,size_t bytes) {
 struct Key {uint64_t identity,address,bytes;};
 const Key value={IOSurfaceGetID(surface),(uintptr_t)base,bytes};
 NSValue *key=value.identity?[NSValue valueWithBytes:&value objCType:@encode(Key)]:nil;
 std::lock_guard<std::mutex> lock(gSurfaceImportLock);
 if(!gSurfaceImports)gSurfaceImports=[NSMapTable strongToWeakObjectsMapTable];
 NBBuffer *buffer=key?[gSurfaceImports objectForKey:key]:nil;
 if(buffer)return buffer;
 // The surface keeps its CPU mapping (the imported pages) until the import is freed.
 tellHostSurface(surface,base,bytes);
 NmbBuffer *handle=nmb_buffer_new_no_copy_releasing(gDevice,base,bytes,MTLResourceStorageModeShared,releaseSurface,(void *)CFRetain(surface));
 if(!handle){CFRelease(surface);NBLOG(@"native-metal: surface import refused: %@",lastError());return nil;}
 // (the import holds the surface until its release runs, after the last buffer and command buffer over it: the watch's context)
 nmb_buffer_watch_surface(handle,surfaceSeed,surfaceWritten,(void *)surface);
 gSurfaceImportsMade++;buffer=[NBBuffer new];buffer.handle=handle;buffer.options=MTLResourceStorageModeShared;
 buffer.s9SurfaceIdentity=(uint32_t)value.identity;
 if(key) {
  // Bound metadata without retaining old frames. Evicting an association is
  // harmless: its owners still retain the actual import until their own end.
  if(gSurfaceImports.count>=256) {
   for(NSValue *old in gSurfaceImports.keyEnumerator.allObjects)
    if(![gSurfaceImports objectForKey:old])[gSurfaceImports removeObjectForKey:old];
   if(gSurfaceImports.count>=256)[gSurfaceImports removeObjectForKey:gSurfaceImports.keyEnumerator.nextObject];
  }
  [gSurfaceImports setObject:buffer forKey:key];
 }
 return buffer;
}
// The bridge's swizzle word: 0 for each channel from itself, else MTLTextureSwizzleChannels' four bytes, red lowest.
static uint64_t swizzleWord(MTLTextureSwizzleChannels c) {
 if(c.red==MTLTextureSwizzleRed && c.green==MTLTextureSwizzleGreen && c.blue==MTLTextureSwizzleBlue && c.alpha==MTLTextureSwizzleAlpha)return 0;
 return (uint64_t)c.red|(uint64_t)c.green<<8|(uint64_t)c.blue<<16|(uint64_t)c.alpha<<24;
}
static bool textureDescriptor(MTLTextureDescriptor *d,NmbTextureDescriptor *out) {
 if(!d)return false;
 *out={(uint64_t)d.textureType,(uint64_t)d.pixelFormat,d.width,d.height,d.depth,d.mipmapLevelCount,d.sampleCount,d.arrayLength,(uint64_t)d.usage,(uint64_t)d.resourceOptions,
       swizzleWord(d.swizzle)};
 return true;
}
static void prideTexture(const char *event,NBTexture *tex,unsigned kind,unsigned why=0,NBTexture *parent=nil,
                         const NmbTextureDescriptor *requested=nullptr) {
 if(!prideTraceEnabled())return;
 const auto bucket=tex?PrideBucket::Tex:PrideBucket::Refusal;
 // Track only emitted factory observations. Later binds may lack an ID, and
 // must not invent a connection to some nearby factory call.
 if(!pridePending(bucket))return;
 PrideMeta m={};m.kind=kind;m.why=why;m.ok=tex!=nil;
 if(parent)m.parent=prideIdentity(parent).id;
 NmbTextureDescriptor observed={};
 if(tex){m.t=prideIdentity(tex,0,true).id;if(!m.t){prideIdentityGap(3);return;}observed=tex.descriptor;requested=&observed;}
 if(requested) {
  m.fmt=(unsigned)requested->format;m.type=(unsigned)requested->type;m.usage=(unsigned)requested->usage;
  m.storage=(unsigned)((requested->options&MTLResourceStorageModeMask)>>MTLResourceStorageModeShift);
  m.samples=(unsigned)requested->samples;m.mips=(unsigned)requested->levels;
 }
 prideTrace(bucket,event,m);
}
@implementation NBTexture
- (void)dealloc {
 const unsigned traceId=prideIdentity(self,0,false,true).id;
 if(traceId){PrideMeta m={};m.t=traceId;prideTrace(PrideBucket::Release,"texture_release",m);}
 nmb_texture_release(_handle);if(_surface)CFRelease(_surface);
}
- (MTLTextureType)textureType {return (MTLTextureType)_descriptor.type;}
- (MTLPixelFormat)pixelFormat {return (MTLPixelFormat)_descriptor.format;}
- (NSUInteger)width {return _descriptor.width;}
- (NSUInteger)height {return _descriptor.height;}
- (NSUInteger)depth {return _descriptor.depth;}
- (NSUInteger)mipmapLevelCount {return _descriptor.levels;}
- (NSUInteger)sampleCount {return _descriptor.samples;}
- (NSUInteger)arrayLength {return _descriptor.array_length;}
- (MTLTextureUsage)usage {return (MTLTextureUsage)_descriptor.usage;}
- (MTLResourceOptions)resourceOptions {return (MTLResourceOptions)_descriptor.options;}
- (MTLStorageMode)storageMode {return (MTLStorageMode)((_descriptor.options&MTLResourceStorageModeMask)>>MTLResourceStorageModeShift);}
- (MTLCPUCacheMode)cpuCacheMode {return (MTLCPUCacheMode)((_descriptor.options&MTLResourceCPUCacheModeMask)>>MTLResourceCPUCacheModeShift);}
- (BOOL)isFramebufferOnly {return NO;}
- (IOSurfaceRef)iosurface {return _surface;}
- (NSUInteger)iosurfacePlane {return 0;}
- (id<MTLBuffer>)buffer {return _surface?nil:(id<MTLBuffer>)_buffer;}
- (NSUInteger)bufferOffset {return _offset;}
- (NSUInteger)bufferBytesPerRow {return _rowBytes;}
- (id<MTLTexture>)parentTexture {return _parent;}
- (NSUInteger)rotation {return 0;}
- (MTLTextureSwizzleChannels)swizzle {
 const uint64_t w=_descriptor.swizzle;
 if(!w)return MTLTextureSwizzleChannelsMake(MTLTextureSwizzleRed,MTLTextureSwizzleGreen,MTLTextureSwizzleBlue,MTLTextureSwizzleAlpha);
 return MTLTextureSwizzleChannelsMake((MTLTextureSwizzle)(w&0xff),(MTLTextureSwizzle)(w>>8&0xff),(MTLTextureSwizzle)(w>>16&0xff),(MTLTextureSwizzle)(w>>24&0xff));
}
// No sparse, shareable or lossy textures are made here: Metal's answers for a texture that is none of them.
- (BOOL)isSparse {return NO;}
- (BOOL)isAliasable {return nmb_texture_is_aliasable(_handle);}
- (void)makeAliasable {if(!nmb_texture_make_aliasable(_handle))NBLOG(@"native-metal: texture makeAliasable refused: %@",lastError());}
- (BOOL)isShareable {return NO;}
- (NSUInteger)firstMipmapInTail {return 0;}
- (NSUInteger)tailSizeInBytes {return 0;}
- (MTLTextureCompressionType)compressionType {return MTLTextureCompressionTypeLossless;}
- (BOOL)allowGPUOptimizedContents {return YES;}
- (MTLHazardTrackingMode)hazardTrackingMode {
 return (MTLHazardTrackingMode)((_descriptor.options&MTLResourceHazardTrackingModeMask)>>MTLResourceHazardTrackingModeShift);
}
- (MTLPurgeableState)setPurgeableState:(MTLPurgeableState)state {
 const uint64_t answer=nmb_texture_set_purgeable_state(_handle,state);
 if(!answer)NBLOG(@"native-metal: texture setPurgeableState refused: %@",lastError());
 return (MTLPurgeableState)answer;
}
NB_RESOURCE_SPI
- (id<MTLTexture>)view:(NmbTexture *)handle {
 if(!handle){NBLOG(@"native-metal: texture view refused: %@",lastError());prideTexture("texture_view",nil,3,1,self);return nil;}
 NBTexture *view=[NBTexture new];view.handle=handle;NmbTextureDescriptor descriptor;nmb_texture_describe(handle,&descriptor);view.descriptor=descriptor;
 view.parent=(id<MTLTexture>)self;view.buffer=_buffer;view.offset=_offset;view.rowBytes=_rowBytes;
 if(_surface)view.surface=(IOSurfaceRef)CFRetain(_surface);
 prideTexture("texture_view",view,3,0,self);
 return (id<MTLTexture>)view;
}
- (id<MTLTexture>)newTextureViewWithPixelFormat:(MTLPixelFormat)format {
 return [self view:nmb_texture_new_view(_handle,format,0,nullptr,nullptr,true)];
}
- (id<MTLTexture>)newTextureViewWithPixelFormat:(MTLPixelFormat)format textureType:(MTLTextureType)type levels:(NSRange)levels slices:(NSRange)slices {
 const uint64_t l[2]={levels.location,levels.length},s[2]={slices.location,slices.length};
 return [self view:nmb_texture_new_view(_handle,format,type,l,s,false)];
}
- (id<MTLTexture>)newTextureViewWithPixelFormat:(MTLPixelFormat)format textureType:(MTLTextureType)type levels:(NSRange)levels slices:(NSRange)slices
                                         swizzle:(MTLTextureSwizzleChannels)swizzle {
 const uint64_t l[2]={levels.location,levels.length},s[2]={slices.location,slices.length};
 return [self view:nmb_texture_new_view_swizzle(_handle,format,type,l,s,swizzleWord(swizzle))];
}
- (void)replaceRegion:(MTLRegion)r mipmapLevel:(NSUInteger)level slice:(NSUInteger)slice withBytes:(const void *)bytes bytesPerRow:(NSUInteger)row bytesPerImage:(NSUInteger)image {
 const uint64_t region[6]={r.origin.x,r.origin.y,r.origin.z,r.size.width,r.size.height,r.size.depth};
 const uint64_t length=(r.size.depth>1?image*(r.size.depth-1):0)+row*r.size.height;
 const uint64_t began=nowUs();
 // A texture over a surface writes the surface's pixels: locked for writing around it, as IOSurface asks of a processor's writer, so
 // its seed changes (readers that keep what they made of the pixels, the runtime's converted textures among them, make it again).
 const bool locked=_surface && IOSurfaceLock(_surface,0,nullptr)==0;
 const bool done=nmb_texture_replace(_handle,region,level,slice,bytes,row,image,length);
 if(locked)IOSurfaceUnlock(_surface,0,nullptr);
 if(!done)NBLOG(@"native-metal: replaceRegion refused: %@",lastError());
 if(length>=kBigLoad) {
  const uint64_t took=nowUs()-began;
  gBigLoads++;gBigLoadBytes+=length;gBigLoadUs+=took;
  if(firstTime(gSaidBigLoad))
   NBSAY(@"native-metal: the first large texture load: replaceRegion: of %llu KB (%llux%llu, level %lu) into a %llux%llu texture of MTLPixelFormat %llu, "
    "%llu ms%s",(unsigned long long)(length>>10),(unsigned long long)r.size.width,(unsigned long long)r.size.height,(unsigned long)level,
    (unsigned long long)_descriptor.width,(unsigned long long)_descriptor.height,(unsigned long long)_descriptor.format,(unsigned long long)(took/1000),
    done?"":" (refused)");
 }
}
- (void)replaceRegion:(MTLRegion)r mipmapLevel:(NSUInteger)level withBytes:(const void *)bytes bytesPerRow:(NSUInteger)row {
 [self replaceRegion:r mipmapLevel:level slice:0 withBytes:bytes bytesPerRow:row bytesPerImage:row*r.size.height];
}
- (void)getBytes:(void *)bytes bytesPerRow:(NSUInteger)row bytesPerImage:(NSUInteger)image fromRegion:(MTLRegion)r mipmapLevel:(NSUInteger)level slice:(NSUInteger)slice {
 const uint64_t region[6]={r.origin.x,r.origin.y,r.origin.z,r.size.width,r.size.height,r.size.depth};
 const uint64_t length=(r.size.depth>1?image*(r.size.depth-1):0)+row*r.size.height;
 if(!nmb_texture_get_bytes(_handle,bytes,row,image,length,region,level,slice))NBLOG(@"native-metal: getBytes refused: %@",lastError());
}
- (void)getBytes:(void *)bytes bytesPerRow:(NSUInteger)row fromRegion:(MTLRegion)r mipmapLevel:(NSUInteger)level {
 [self getBytes:bytes bytesPerRow:row bytesPerImage:row*r.size.height fromRegion:r mipmapLevel:level slice:0];
}
@end
// A command can use many independent imports/views of one IOSurface. Their
// owners keep the mapping live through this phase. Maintain each exact CPU
// range once; no address identity or decision is carried into another phase
// or command, and distinct/partially overlapping ranges retain their calls.
static void flushSurfaces(NSMutableSet *surfaces) {
 if(!surfaces.count)return;
 std::vector<std::pair<uintptr_t,size_t>> ranges;
 ranges.reserve(surfaces.count);
 for(NBTexture *texture in surfaces)if(texture.surface)
  ranges.emplace_back(reinterpret_cast<uintptr_t>(IOSurfaceGetBaseAddress(texture.surface)),IOSurfaceGetAllocSize(texture.surface));
 std::sort(ranges.begin(),ranges.end());
 const auto last=std::unique(ranges.begin(),ranges.end());
 gSurfaceFlushDuplicates+=(uint64_t)(ranges.end()-last);
 for(auto it=ranges.begin();it!=last;++it) {
  const uint64_t began=nowUs();
  sys_dcache_flush(reinterpret_cast<void *>(it->first),it->second);
  gSurfaceFlushBytes+=it->second;gTimeSurfaceFlush.add(began);
 }
}
static NBTexture *textureOnBuffer(NBBuffer *buffer,MTLTextureDescriptor *d,NSUInteger offset,NSUInteger row,bool surface) {
 NmbTextureDescriptor descriptor;if(!buffer || !textureDescriptor(d,&descriptor))return nil;
 NmbTexture *handle=nmb_texture_new_on_buffer(buffer.handle,&descriptor,offset,row,surface);
 if(!handle){NBLOG(@"native-metal: texture over buffer refused: %@",lastError());return nil;}
 NBTexture *texture=[NBTexture new];texture.handle=handle;nmb_texture_describe(handle,&descriptor);texture.descriptor=descriptor;
 texture.buffer=buffer;texture.offset=offset;texture.rowBytes=row;return texture;
}
// A texture over a two-plane surface: the runtime reads plane 1 from the surface's own layout (two-plane RGB and YCbCr formats).
static NBTexture *textureOnSurface(NBBuffer *buffer,MTLTextureDescriptor *d,IOSurfaceRef surface,NSUInteger plane,NSUInteger offset,NSUInteger row) {
 NmbTextureDescriptor descriptor;if(!buffer || !textureDescriptor(d,&descriptor))return nil;
 const uint64_t base=(uintptr_t)IOSurfaceGetBaseAddress(surface),chroma=(uintptr_t)IOSurfaceGetBaseAddressOfPlane(surface,1);
 NmbTexture *handle=nmb_texture_new_on_surface(buffer.handle,&descriptor,offset,row,IOSurfaceGetPixelFormat(surface),plane,
  IOSurfaceGetWidth(surface),IOSurfaceGetHeight(surface),chroma>=base?chroma-base:0,IOSurfaceGetBytesPerRowOfPlane(surface,1));
 if(!handle){NBLOG(@"native-metal: texture over surface refused: %@",lastError());return nil;}
 NBTexture *texture=[NBTexture new];texture.handle=handle;nmb_texture_describe(handle,&descriptor);texture.descriptor=descriptor;
 texture.buffer=buffer;texture.offset=offset;texture.rowBytes=row;return texture;
}
@implementation NBBuffer (Textures)
- (id<MTLTexture>)newTextureWithDescriptor:(MTLTextureDescriptor *)d offset:(NSUInteger)offset bytesPerRow:(NSUInteger)row {
 return (id<MTLTexture>)textureOnBuffer(self,d,offset,row,false);
}
- (id<MTLTexture>)newLinearTextureWithDescriptor:(MTLTextureDescriptor *)d offset:(NSUInteger)offset bytesPerRow:(NSUInteger)row bytesPerImage:(NSUInteger)image {
 NmbTextureDescriptor descriptor;if(!textureDescriptor(d,&descriptor))return nil;
 NmbTexture *handle=nmb_texture_new_linear(self.handle,&descriptor,offset,row,image);
 if(!handle){NBLOG(@"native-metal: linear texture refused: %@",lastError());return nil;}
 NBTexture *texture=[NBTexture new];texture.handle=handle;nmb_texture_describe(handle,&descriptor);texture.descriptor=descriptor;
 texture.buffer=self;texture.offset=offset;texture.rowBytes=row;return (id<MTLTexture>)texture;
}
@end

// ---- libraries, functions, states ----
@class NBFunction;
@interface NBLibrary : NBObject
@property(nonatomic) NmbLibrary *handle;
@property(nonatomic,strong) NSMutableDictionary<NSData *,NBFunction *> *p1547_functions;
@end
@interface NBFunction : NBObject
@property(nonatomic) NmbFunction *handle;
@property(nonatomic,strong) NBFunction *p1547_owner; /* private immutable backing */
@property(nonatomic,copy) NSString *name;
@property(nonatomic) MTLFunctionType functionType;
@property(nonatomic) std::string constantsText;   // name:type:hex of each constant value it was specialized with (the journal's)
@end
// A function constant as the function declares it (MTLFunctionConstant's own initializer is not public; its readers are).
@interface NBFunctionConstant : MTLFunctionConstant
@property(nonatomic,copy) NSString *constantName;
@property(nonatomic) MTLDataType constantType;
@property(nonatomic) NSUInteger constantIndex;
@property(nonatomic) BOOL constantRequired;
@end
@implementation NBFunctionConstant
- (NSString *)name {return _constantName;}
- (MTLDataType)type {return _constantType;}
- (NSUInteger)index {return _constantIndex;}
- (BOOL)required {return _constantRequired;}
@end
@implementation NBFunction
- (void)dealloc {if(!_p1547_owner)nmb_function_release(_handle);}
- (MTLFunctionOptions)options {return MTLFunctionOptionNone;}
- (NSDictionary<NSString *,MTLFunctionConstant *> *)functionConstantsDictionary {
 NSMutableDictionary *constants=[NSMutableDictionary dictionary];
 const uint32_t count=nmb_function_constant_count(_handle);
 for(uint32_t i=0;i<count;i++) {
  char name[256]={};uint64_t type=0,index=0;bool required=false;
  if(!nmb_function_constant_at(_handle,i,name,sizeof name,&type,&index,&required))continue;
  NBFunctionConstant *constant=[NBFunctionConstant new];
  constant.constantName=[NSString stringWithUTF8String:name];constant.constantType=(MTLDataType)type;
  constant.constantIndex=(NSUInteger)index;constant.constantRequired=required;
  constants[constant.constantName]=constant;
 }
 return constants;
}
@end
// The target's own accessors of MTLFunctionConstantValues (as the offline frontend reads them); their ABI is checked before any call.
@interface MTLFunctionConstantValues (NBOriginalConstantAccess)
- (NSArray *)newIndexedConstantArray;
- (NSArray *)newNamedConstantArray;
@end
@protocol NBOriginalConstantValue
- (NSUInteger)dataType;
- (void *)data;
- (NSUInteger)index;
- (NSString *)name;
@end
static bool methodABI(id object,SEL selector,const char *encoding) {
 Method method=class_getInstanceMethod(object_getClass(object),selector);
 return method && !strcmp(method_getTypeEncoding(method),encoding);
}
// Bytes of a function constant of MTLDataType `type`: lanes times the scalar, as the bridge packs it (constant_bytes in
// NativeMetalObjects.rs). MTLDataType numbers each scalar family's 1- to 4-lane types consecutively. A 3-lane value is read as its three
// lanes, which come first whether the caller's data is packed or padded to four (QuartzCore's fixed_frag_lph_cph takes a uchar3, and the
// window server on Metal aborted where it was refused).
static uint64_t constantBytes(uint64_t type) {
 struct {uint64_t first,scalar;} families[]={{3,4},{16,2},{29,4},{33,4},{37,2},{41,2},{45,1},{49,1},{53,1},{81,8},{85,8},{121,2}};
 for(auto f:families)if(type>=f.first && type<f.first+4)return (type-f.first+1)*f.scalar;
 return 0;
}
static std::string quartzCoreCallers();
/* Private owner never reaches an API caller. Each call gets a fresh label
 * and wrapper; the owner's native handle lives as long as any alias.
 * No compilation or callback under the library monitor. */
static NBFunction *p1547_fn_alias(NBFunction *owner){
 NBFunction *f=[NBFunction new];f.p1547_owner=owner;f.handle=owner.handle;
 f.name=owner.name;f.functionType=owner.functionType;f.constantsText=owner.constantsText;return f;
}
static NSData *p1547_fn_key(NSString *name,bool specialized,const std::vector<NmbConstant> &constants){
 if(!p1547_efficiency_target() || !name || constants.size()>64)return nil;
 const char *n=name.UTF8String;size_t len=[name lengthOfBytesUsingEncoding:NSUTF8StringEncoding];
 std::string key;if(!p1547::begin(key,n,len,specialized,constants.size()))return nil;
 for(const auto &c:constants){
  size_t nl=c.name?strnlen(c.name,p1547::key_limit+1):0;
  if(nl>p1547::key_limit || !p1547::constant(key,c.type,c.index,c.name,nl,c.bytes,c.length))return nil;
 }
 return [NSData dataWithBytes:key.data() length:key.size()];
}
static NBFunction *p1547_fn_find(NBLibrary *library,NSData *key){
 if(!key)return nil;NBFunction *owner=nil;
 @synchronized(library){owner=library.p1547_functions[key];}
 return owner?p1547_fn_alias(owner):nil;
}
static NBFunction *p1547_fn_keep(NBLibrary *library,NSData *key,NBFunction *candidate){
 if(!key)return candidate;
 NBFunction *owner=nil;
 @synchronized(library){
  owner=library.p1547_functions[key];
  if(!owner && library.p1547_functions.count<16){
   unsigned live=p1547_fn_live.load();
   while(live<64 && !p1547_fn_live.compare_exchange_weak(live,live+1)){}
   if(live<64){
    if(!library.p1547_functions)library.p1547_functions=[NSMutableDictionary dictionary];
    if(library.p1547_functions){library.p1547_functions[key]=candidate;owner=candidate;p1547_fn_stores++;}
    else p1547_fn_live--;
   }
  }
 }
 return owner?p1547_fn_alias(owner):candidate;
}
@implementation NBLibrary
- (void)dealloc {
 if(_p1547_functions)p1547_fn_live.fetch_sub((unsigned)_p1547_functions.count);
 nmb_library_release(_handle);
}
- (id<MTLFunction>)newFunctionWithName:(NSString *)name constantValues:(MTLFunctionConstantValues *)values error:(NSError **)error {
 if(!name || !values || !methodABI(values,@selector(newIndexedConstantArray),"@16@0:8") || !methodABI(values,@selector(newNamedConstantArray),"@16@0:8")) {
  NBLOG(@"native-metal: specialized function %@: unqualified function constant values (%@)",name,values?NSStringFromClass([values class]):@"none");
  if(error)*error=nbError(@"unqualified function constant values");return nil;
 }
 MTLFunctionConstantValues *snapshot=[values copy];
 NSArray *indexed=[snapshot newIndexedConstantArray],*named=[snapshot newNamedConstantArray];
 std::vector<NmbConstant> constants;
 for(unsigned group=0;group<2;group++)for(id value in (group?named:indexed)) {
  if(!methodABI(value,@selector(dataType),"Q16@0:8") || !methodABI(value,@selector(data),"^v16@0:8") ||
     !methodABI(value,group?@selector(name):@selector(index),group?"@16@0:8":"Q16@0:8")) {
   NBLOG(@"native-metal: specialized function %@: unqualified constant value ABI (%@)",name,NSStringFromClass([value class]));
   if(error)*error=nbError(@"unqualified constant value ABI");return nil;
  }
  id<NBOriginalConstantValue> v=value;
  const uint64_t bytes=constantBytes(v.dataType);
  if(!bytes || !v.data){
   NBLOG(@"native-metal: specialized function %@: constant type %lu is not qualified",name,(unsigned long)v.dataType);
   if(error)*error=nbError([NSString stringWithFormat:@"constant type %lu is not qualified",(unsigned long)v.dataType]);return nil;
  }
  constants.push_back({v.dataType,group?0:v.index,group?v.name.UTF8String:nullptr,v.data,bytes});
 }
 uint64_t lookupBegan=nowUs();
 NSData *cacheKey=p1547_fn_key(name,true,constants);
 if(cacheKey){
  NBFunction *hit=p1547_fn_find(self,cacheKey);
  if(hit){p1547_fn_note(true,lookupBegan);if(error)*error=nil;return (id<MTLFunction>)hit;}
  p1547_fn_note(false,lookupBegan);
 }
 std::string text;
 for(const NmbConstant &c:constants) {
  char head[32];if(!c.name)snprintf(head,sizeof head,"#%llu",(unsigned long long)c.index);
  text+=text.empty()?"":" ";text+=c.name?c.name:head;snprintf(head,sizeof head,":%llu:",(unsigned long long)c.type);text+=head;
  for(uint64_t i=0;i<c.length;i++){snprintf(head,sizeof head,"%02x",((const uint8_t *)c.bytes)[i]);text+=head;}
 }
 P141Scope p141_measure(1);const uint64_t functionBegan=nowUs();
 NmbFunction *handle=nmb_function_new_specialized(_handle,name.UTF8String,constants.data(),(uint32_t)constants.size());gTimeFunction.add(functionBegan);
 // One S line per specialization (int-155: every QuartzCore pipeline was made on its draw, and a refused generic function would leave its
 // generic pipeline unmade without a word): the function, its constants, the time, the refusal and QuartzCore's callers.
 if(!gJournalPath.empty()) {
  char head[96];snprintf(head,sizeof head,"S t=%llu us=%llu ok=%d name=",(unsigned long long)((functionBegan-gJournalBegan)/1000),
      (unsigned long long)(nowUs()-functionBegan),handle?1:0);
  journal(head+std::string(name.UTF8String?:"?")+" k="+text+(handle?std::string():" err="+std::string(lastError().UTF8String?:"?"))+" | "+quartzCoreCallers());
 }
 if(!handle){
  NBLOG(@"native-metal: specialized function %@ (%s): %@",name,text.c_str(),lastError());
  if(error)*error=nbError([NSString stringWithFormat:@"specialized function: %@",lastError()]);return nil;
 }
 NBFunction *function=[NBFunction new];function.handle=handle;function.name=name;function.functionType=(MTLFunctionType)nmb_function_type(handle);
 function.constantsText=text;if(error)*error=nil;return (id<MTLFunction>)p1547_fn_keep(self,cacheKey,function);
}
- (void)newFunctionWithName:(NSString *)name constantValues:(MTLFunctionConstantValues *)values completionHandler:(void (^)(id<MTLFunction>,NSError *))handler {
 NSError *error=nil;id<MTLFunction> function=[self newFunctionWithName:name constantValues:values error:&error];
 handler(function,error);
}
- (MTLLibraryType)type {return MTLLibraryTypeExecutable;}
// The descriptor's name and constants; its specialized name only labels Metal's function and its options ask for compile-time work the
// runtime does when the function is made.
- (id<MTLFunction>)newFunctionWithDescriptor:(MTLFunctionDescriptor *)d error:(NSError **)error {
 if(!d.name){if(error)*error=nbError(@"a function name is required");return nil;}
 if(d.constantValues)return [self newFunctionWithName:d.name constantValues:d.constantValues error:error];
 id<MTLFunction> function=[self newFunctionWithName:d.name];
 if(!function){if(error)*error=nbError([NSString stringWithFormat:@"function %@: %@",d.name,lastError()]);return nil;}
 if(error)*error=nil;return function;
}
- (void)newFunctionWithDescriptor:(MTLFunctionDescriptor *)d completionHandler:(void (^)(id<MTLFunction>,NSError *))handler {
 NSError *error=nil;id<MTLFunction> function=[self newFunctionWithDescriptor:d error:&error];
 handler(function,error);
}
// SPI of _MTLLibrary: a function specialized with the help of a precompiled pipeline library, which holds Apple GPU binaries only. This
// device opens none (-newPipelineLibraryWithFilePath:error: answers nil), so the function is specialized from the library's AIR as
// -newFunctionWithName:constantValues:error: does. VectorKit asks for every map shader this way (VectorKit+0x92eee4), with the
// pipeline library it was given, or nil.
- (id<MTLFunction>)newFunctionWithName:(NSString *)name constantValues:(MTLFunctionConstantValues *)values pipelineLibrary:(id)pipelineLibrary
                                 error:(NSError **)error {
 (void)pipelineLibrary;
 if(!values){
  id<MTLFunction> function=[self newFunctionWithName:name];
  if(error)*error=function?nil:nbError([NSString stringWithFormat:@"function %@: %@",name,lastError()]);
  return function;
 }
 return [self newFunctionWithName:name constantValues:values error:error];
}
- (NSArray<NSString *> *)functionNames {
 NSMutableArray *names=[NSMutableArray array];
 for(uint32_t i=0,n=nmb_library_function_count(_handle);i<n;i++) {
  char name[256];nmb_library_function_name(_handle,i,name,sizeof name);[names addObject:[NSString stringWithUTF8String:name]];
 }
 return names;
}
- (id<MTLFunction>)newFunctionWithName:(NSString *)name {
 uint64_t lookupBegan=nowUs();
 NSData *cacheKey=p1547_fn_key(name,false,{});
 if(cacheKey){
  NBFunction *hit=p1547_fn_find(self,cacheKey);
  if(hit){p1547_fn_note(true,lookupBegan);return (id<MTLFunction>)hit;}
  p1547_fn_note(false,lookupBegan);
 }
 P141Scope p141_measure(1);const uint64_t functionBegan=nowUs();
 NmbFunction *handle=name?nmb_function_new(_handle,name.UTF8String):nullptr;gTimeFunction.add(functionBegan);
 if(!handle)return nil;
 NBFunction *function=[NBFunction new];function.handle=handle;function.name=name;function.functionType=(MTLFunctionType)nmb_function_type(handle);
 return (id<MTLFunction>)p1547_fn_keep(self,cacheKey,function);
}
// Shader priming (PrimeShaders.h): the function with each of its function constants set to zero, or nil.
- (id<MTLFunction>)nb_newFunctionWithZeroConstants:(NSString *)name {
 NmbFunction *handle=name?nmb_function_new_zero_constants(_handle,name.UTF8String):nullptr;
 if(!handle)return nil;
 NBFunction *function=[NBFunction new];function.handle=handle;function.name=name;function.functionType=(MTLFunctionType)nmb_function_type(handle);
 return (id<MTLFunction>)function;
}
@end
@interface NBComputePipeline : NBObject
@property(nonatomic) NmbComputePipeline *handle;
@property(nonatomic,strong) NBComputePipeline *p1547_owner;
@end
@implementation NBComputePipeline
- (void)dealloc {if(!_p1547_owner)nmb_compute_pipeline_release(_handle);}
- (NSUInteger)maxTotalThreadsPerThreadgroup {return nmb_compute_pipeline_max_threads(_handle);}
- (NSUInteger)threadExecutionWidth {return nmb_compute_pipeline_execution_width(_handle);}
@end
@interface NBRenderPipeline : NBObject
@property(nonatomic) NmbRenderPipeline *handle;
@property(nonatomic,strong) NBRenderPipeline *p15371_owner; /* private immutable backing, never a caller's wrapper */
@end
@implementation NBRenderPipeline
- (void)dealloc {if(!_p15371_owner)nmb_render_pipeline_release(_handle);}
// The threadgroup size a tile dispatch of this pipeline could use: the device's limit (no tile shaders are offered).
- (NSUInteger)maxTotalThreadsPerThreadgroup {
 uint64_t s[3]={};if(!nmb_device_max_threads_per_threadgroup(gDevice,s))return 0;
 return s[0];
}
@end
@interface NBSampler : NBObject
@property(nonatomic) NmbSampler *handle;
@property(nonatomic) unsigned p1575Id;
@property(nonatomic) uint64_t p1575Born;
- (void)p1575Bind:(uint32_t)stage;
@end
@implementation NBSampler{
 unsigned _p1575Binds;
}
- (void)p1575Bind:(uint32_t)stage {
 if(!_p1575Id)return;
 unsigned n=__atomic_add_fetch(&_p1575Binds,1u,__ATOMIC_RELAXED);
 if(n==1){char line[192];snprintf(line,sizeof(line),"p1575-vt-sampler: pid=%d id=%u event=bind stage=%u age_us=%llu scope=encoder_request",getpid(),_p1575Id,stage,(unsigned long long)(nowUs()-_p1575Born));p1575NativeRow(line);}
}
- (void)dealloc {
 if(_p1575Id){char line[192];snprintf(line,sizeof(line),"p1575-vt-sampler: pid=%d id=%u event=release binds=%u age_us=%llu scope=frontend_object",getpid(),_p1575Id,__atomic_load_n(&_p1575Binds,__ATOMIC_RELAXED),(unsigned long long)(nowUs()-_p1575Born));p1575NativeRow(line);}
 nmb_sampler_release(_handle);
}
- (NSUInteger)pixelFormat {return MTLPixelFormatInvalid;}   // SPI: a sampler built from a plain descriptor names no format
@end
@interface NBDepthStencil : NBObject
@property(nonatomic) NmbDepthStencil *handle;
@end
@implementation NBDepthStencil
- (void)dealloc {nmb_depth_stencil_release(_handle);}
@end

// ---- events and fences ----
@interface NBEvent : NBObject
@property(nonatomic) NmbEvent *handle;
@end
@implementation NBEvent
- (void)dealloc {nmb_event_release(_handle);}
@end
@interface NBSharedEvent : NBEvent
@end
static void notified(void *context,uint64_t value);
@implementation NBSharedEvent
- (uint64_t)signaledValue {return nmb_shared_event_value(self.handle);}
- (void)setSignaledValue:(uint64_t)value {nmb_shared_event_set_value(self.handle,value);}
- (BOOL)waitUntilSignaledValue:(uint64_t)value timeoutMS:(uint64_t)milliseconds {return nmb_shared_event_wait(self.handle,value,milliseconds);}
// The block runs on the listener's dispatch queue (Metal's contract); the bridge's listener thread only forwards it there.
- (void)notifyListener:(MTLSharedEventListener *)listener atValue:(uint64_t)value block:(MTLSharedEventNotificationBlock)block {
 if(!block)return;
 dispatch_queue_t queue=listener.dispatchQueue?:dispatch_get_global_queue(QOS_CLASS_DEFAULT,0);
 NSArray *job=@[self,queue,[block copy]];
 if(!nmb_shared_event_notify(self.handle,value,notified,(__bridge_retained void *)job)) {
  (void)(__bridge_transfer NSArray *)(__bridge void *)job;
  NBLOG(@"native-metal: notifyListener refused: %@",lastError());
 }
}
// A handle for another process needs a kernel-backed event this bridge does not have yet: refused, never a handle that could not work.
- (MTLSharedEventHandle *)newSharedEventHandle {
 if(gMissing)gMissing("NBSharedEvent","newSharedEventHandle (cross-process)");
 return nil;
}
@end
static void notified(void *context,uint64_t value) {
 NSArray *job=(__bridge_transfer NSArray *)context;
 id<MTLSharedEvent> event=job[0];MTLSharedEventNotificationBlock block=job[2];
 dispatch_async(job[1],^{block(event,value);});
}
@interface NBFence : NBObject
@property(nonatomic) NmbFence *handle;
@end
@implementation NBFence
- (void)dealloc {nmb_fence_release(_handle);}
@end

// ---- command buffers and encoders ----
// P1 opt-in Metal SPI: QuartzCore's PridePoster reads -userDictionary on
// each command buffer. Without it the extension aborts and launchd retries.
// P1560 inherits the existing per-command-buffer SPI without extra boot bytes.
static bool s9P1UserDictionaryOn() {
 static const bool enabled=[] {
  char args[4096]={};size_t len=sizeof(args)-1;
  if(sysctlbyname("kern.bootargs",args,&len,nullptr,0)!=0)return false;
  args[std::min(len,sizeof(args)-1)]=0;
  return s9_has_boot_flag(args,"p1_userdict=1")!=0 || s9_has_boot_flag(args,"c60=1")!=0 || s9_has_boot_flag(args,"c61=1")!=0 || s9_has_boot_flag(args,"c62=1")!=0 || s9_has_boot_flag(args,"c63=1")!=0 || s9_has_boot_flag(args,"c64=1")!=0 || (s9_has_boot_flag(args,"c65=1")!=0 || (s9_has_boot_flag(args,"c66=1")!=0 || (s9_has_boot_flag(args,"c67=1")!=0 || s9_has_boot_flag(args,"c68=1")!=0)));
 }();
 return enabled;
}
static std::atomic<uint64_t> gP1UserDictMade{0},gP1UserDictReads{0};
static bool s9P1560On() {
 static const bool enabled=[] {
  char args[4096]={};size_t len=sizeof(args)-1;
  if(sysctlbyname("kern.bootargs",args,&len,nullptr,0)!=0)return false;
  args[std::min(len,sizeof(args)-1)]=0;
  return s9_has_boot_flag(args,"c60=1")!=0 || s9_has_boot_flag(args,"c61=1")!=0 || s9_has_boot_flag(args,"c62=1")!=0 || s9_has_boot_flag(args,"c63=1")!=0 || s9_has_boot_flag(args,"c64=1")!=0 || (s9_has_boot_flag(args,"c65=1")!=0 || (s9_has_boot_flag(args,"c66=1")!=0 || (s9_has_boot_flag(args,"c67=1")!=0 || s9_has_boot_flag(args,"c68=1")!=0)));
 }();
 return enabled;
}
static std::atomic<unsigned> gP1560DictLogs{0};
/* P1.1 diagnostic: P1 removed the selector exception, but PridePoster now
 * SIGSEGVs immediately after the getter. Its address/stack are unavailable
 * in PuTTY; record safe normal-context caller offsets, not signal hooks. */
/* Paired diagnostics target only the failing extension; legacy explicit
 * lab flags retain their prior behavior. No fault handler or ABI change. */
static bool s9P1562PosterOn() {
 static const bool on=[] {
  const char *name=getprogname();
  if(!name || strcmp(name,"PridePosterExtension"))return false;
  char args[4096]={};size_t len=sizeof(args)-1;
  if(sysctlbyname("kern.bootargs",args,&len,nullptr,0)!=0)return false;
  args[std::min(len,sizeof(args)-1)]=0;
  return s9_has_boot_flag(args,"c62=1")!=0 || s9_has_boot_flag(args,"c63=1")!=0 || s9_has_boot_flag(args,"c64=1")!=0 || (s9_has_boot_flag(args,"c65=1")!=0 || (s9_has_boot_flag(args,"c66=1")!=0 || (s9_has_boot_flag(args,"c67=1")!=0 || s9_has_boot_flag(args,"c68=1")!=0)));
 }();
 return on;
}
extern "C" const void *_dyld_get_shared_cache_range(size_t *length);
static void s9P1562CacheWitness() {
 static std::once_flag once;
 if(!s9P1562PosterOn())return;
 std::call_once(once,[]{
  size_t length=0;const void *base=_dyld_get_shared_cache_range(&length);
  NBSAY(@"p1562-poster-image: pid=%d cache_base=%llx cache_length=%llu scope=same_boot_symbolication",
    getpid(),(unsigned long long)(uintptr_t)base,(unsigned long long)length);
 });
}
static std::atomic<unsigned> gP1562TraceRows{0},gP1562ShapeRows{0};
static bool s9P11TraceOn() {
 static const bool enabled=[] {
  char args[4096]={};size_t len=sizeof(args)-1;
  if(sysctlbyname("kern.bootargs",args,&len,nullptr,0)!=0)return false;
  args[std::min(len,sizeof(args)-1)]=0;
  return s9_has_boot_flag(args,"p11_trace=1")!=0 || s9P1562PosterOn();
 }();
 return enabled;
}
/* P1.2: record MPS dictionary reads without inventing a SIGSEGV fix. */
static bool s9P12On() {
 static const bool enabled=[] {
  char args[4096]={};size_t len=sizeof(args)-1;
  if(sysctlbyname("kern.bootargs",args,&len,nullptr,0)!=0)return false;
  args[std::min(len,sizeof(args)-1)]=0;
  return s9_has_boot_flag(args,"p12_diag=1")!=0 || s9P1562PosterOn();
 }();
 return enabled;
}
static std::atomic<uint64_t> gP12Logged{0};
/* P1 observation: capture dictionary key/value OBJECT CLASS only, not
 * key text or values, at the second MPSImage lookup before SIGSEGV.
 * No exception suppression, ownership or command-buffer change. */
static bool s9P1MPSOn() {
 static const bool enabled=[] {
  char args[4096]={};size_t len=sizeof(args)-1;
  if(sysctlbyname("kern.bootargs",args,&len,nullptr,0)!=0)return false;
  args[std::min(len,sizeof(args)-1)]=0;
  return s9_has_boot_flag(args,"p1_mps_diag=1")!=0 || s9P1562PosterOn();
 }();
 return enabled;
}
static void s9P11Trace(const char *event,id object,void *handle,id dictionary,bool stack) {
 if(!s9P11TraceOn())return;
 if(s9P1562PosterOn() && ++gP1562TraceRows>24)return;
 s9P1562CacheWitness();
 NBSAY(@"native-metal-p11: %s command=%p native=%p userdict=%p tid=%u",
       event,(__bridge void *)object,handle,(__bridge void *)dictionary,threadIdLow());
 if(!stack)return;
 void *frames[9]={};const int depth=backtrace(frames,9);
 for(int k=1;k<depth && k<=6;++k){
  Dl_info info={};if(!dladdr(frames[k],&info))continue;
  const char *base=info.dli_fname?strrchr(info.dli_fname,'/'):nullptr;
  base=base?base+1:(info.dli_fname?info.dli_fname:"unknown");
  NBSAY(@"native-metal-p11: stack[%d]=%s+0x%llx",
    k,base,(unsigned long long)((uintptr_t)frames[k]-(uintptr_t)info.dli_fbase));
 }
}
using NBCommandOrder=p1596::CommandOrder;
@interface NBQueue : NBObject {
 @public
 std::shared_ptr<NBCommandOrder> order;
}
@property(nonatomic) NmbQueue *handle;
@property(nonatomic) unsigned p1576Id;
@property(nonatomic) uint64_t p1576Born;
@property(nonatomic) unsigned p1576Buffers;
@property(atomic,strong) dispatch_queue_t completionQueue;   // SPI: where command buffers' handlers run (nil: the runtime's thread)
@end
@interface NBCommandBuffer : NBObject <MTLCommandBuffer> {
@public
 NBCommandOrder::Handle orderTicket;
 p1596::SurfaceDependencies surfaceDependencies;
 p1596::HostProgress hostProgress;
 EncodedWork encodedWork;   // the command buffer's single encoder thread, not global counter deltas
 uint64_t createdUs;
 uint32_t createCpu,createTid,commitCpu,commitTid;
 uint32_t p12Reads; /* per-command-buffer diagnostic only */
 uint32_t p1MPSReads; /* independent P1 shape probe */
 BOOL earlyEligible;   // made by the render server's thread: its completed handlers may run at submission (see fireEarly)
}
@property(nonatomic) NmbCommandBuffer *handle;
@property(nonatomic) unsigned p1576Id;
@property(nonatomic,strong) NBQueue *queue;
@property(atomic,copy) NSString *encodeFailure;
@property(atomic) BOOL committed,failedLocally;
@property(nonatomic) uint64_t committedUs;
@property(nonatomic) uint32_t commitIndex;
@property(nonatomic,strong) NSMutableArray *scheduledHandlers,*completedHandlers;
@property(nonatomic,strong) NSMutableSet *surfaces;
// Runtime handles retain GPU storage, but only the Objective-C owner retains
// a no-copy deallocator, its memory owner and texture/heap ancestry.
@property(nonatomic,strong) NSMutableSet *resourceOwners;
// Strongly retained for this buffer's entire lifetime, not shared between
// buffers/queues. Initialized only upon the first SPI request.
@property(nonatomic,strong) NSMutableDictionary *s9UserDictionary;
@property(nonatomic,strong) dispatch_group_t handlers;
@property(nonatomic,strong) dispatch_group_t schedulingHandlers;
@property(nonatomic) BOOL schedulingDelivered;
@property(atomic,strong) dispatch_queue_t deliveringCompletionQueue;
- (void)submitReserved;
- (void)refuseSubmission:(BOOL)neverAttempted;
- (BOOL)waitForNativeCompletion;
- (void)refuse:(NSString *)what;
@end
// Keep native callback routes. Do not wait on the group of a handler
// whose return is required to leave that group.
struct NBCommandCallback {
 const NBCommandCallback *prior;
 NBCommandBuffer * __unsafe_unretained buffer;
 dispatch_queue_t __unsafe_unretained delivery;
 static inline thread_local const NBCommandCallback *active=nullptr;
 NBCommandCallback(NBCommandBuffer *buffer,dispatch_queue_t delivery)
  :prior(active),buffer(buffer),delivery(delivery){active=this;}
 ~NBCommandCallback(){active=prior;}
 static bool conflicts(NBCommandBuffer *target,dispatch_queue_t delivery){
  for(auto *frame=active;frame;frame=frame->prior)
   if(frame->buffer==target || (delivery && frame->delivery==delivery))return true;
  return false;
 }
};
@interface NBEncoder : NBObject
@property(nonatomic) NmbEncoder *handle;
@property(nonatomic,strong) NBCommandBuffer *commandBuffer;
@end
static uint32_t surfaceIdentityOf(id resource) {
 if([resource isKindOfClass:[NBBuffer class]])return [(NBBuffer *)resource s9SurfaceIdentity];
 if([resource isKindOfClass:[NBTexture class]]){
  NBTexture *texture=(NBTexture *)resource;
  return texture.surface?IOSurfaceGetID(texture.surface):texture.buffer.s9SurfaceIdentity;
 }
 return 0;
}
static bool resourceDependsOn(id resource,NBCommandBuffer *commandBuffer) {
 int dependency=-1;
 if([resource isKindOfClass:[NBBuffer class]])dependency=nmb_command_buffer_uses_buffer(commandBuffer.handle,[(NBBuffer *)resource handle]);
 else if([resource isKindOfClass:[NBTexture class]])dependency=nmb_command_buffer_uses_texture(commandBuffer.handle,[(NBTexture *)resource handle]);
 gResourceChecks++;
 // Runtime handles shared object, heap and overlapping host addresses.
 // Separate CPU mappings of the same retained IOSurface can have neither;
 // use a positive ID match only. Unknown still waits, and a miss here never
 // overrides the native verdict or expands coverage to indirect encoders.
 const bool overlaps=dependency!=0 ||
   commandBuffer->surfaceDependencies.supplements(dependency,surfaceIdentityOf(resource));
 if(!overlaps)gResourceSkipped++;
 return overlaps;
}
static NSArray<NBCommandBuffer *> *resourceDependencies(id resource) {
 NSArray *pending;@synchronized(gInFlight){pending=gInFlight.allObjects;}
 NSMutableArray<NBCommandBuffer *> *dependencies=nil;
 for(NBCommandBuffer *commandBuffer in pending) {
  if(resourceDependsOn(resource,commandBuffer)){
   if(!dependencies)dependencies=[NSMutableArray array];
   [dependencies addObject:commandBuffer];
  }
 }
 return dependencies;
}
static void waitForResource(id resource) {
 const uint64_t began=nowUs();
 NSArray *pending;@synchronized(gInFlight){pending=gInFlight.allObjects;}
 for(NBCommandBuffer *commandBuffer in pending)
  if(resourceDependsOn(resource,commandBuffer))[(id<MTLCommandBuffer>)commandBuffer waitUntilCompleted];
 gTimeResourceWait.add(began);
}
static void presentWhenReady(id drawable,void (^forward)(void)) {
 if(tPresentingForBuffer || ![drawable respondsToSelector:@selector(texture)]){forward();return;}
 id texture=[(id<CAMetalDrawable>)drawable texture];
 if(![texture isKindOfClass:[NBTexture class]]){forward();return;}
 const uint64_t began=nowUs();
 NSArray<NBCommandBuffer *> *dependencies=resourceDependencies(texture);
 void (^ready)(void)=^{
  for(NBCommandBuffer *commandBuffer in dependencies){
   if(![commandBuffer waitForNativeCompletion] ||
      !p1596::HostProgress::noKnownBadDependency(commandBuffer->hostProgress.hostPath())){
    gTimeResourceWait.add(began);
    NBLOG(@"native-metal: drawable present withheld: dependency refused or faulted");
    return;
   }
  }
  gTimeResourceWait.add(began);
  const MTLPixelFormat format=[(id<MTLTexture>)texture pixelFormat];
  if(format==MTLPixelFormatBGR10_XR || format==MTLPixelFormatBGR10_XR_sRGB)
   drawable_xr_to_surface((id<MTLDrawable>)drawable);
  forward();
 };
 // MoltenVK can present from a scheduled handler. Keep the exact dependency
 // snapshot; waiting on this callback thread can block the runtime completion
 // gate that those dependencies need. Capture drawable and invoke once off-thread.
 if(NBCommandCallback::active && dependencies.count)
  dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INTERACTIVE,0),ready);
 else ready();
}
// The barrier scope of a list of resources: their kinds.
static MTLBarrierScope barrierScopeOf(const id<MTLResource> __unsafe_unretained resources[],NSUInteger count) {
 MTLBarrierScope scope=0;
 for(NSUInteger k=0;k<count;k++) {
  if([(id)resources[k] isKindOfClass:[NBBuffer class]])scope|=MTLBarrierScopeBuffers;
  else if(resources[k])scope|=MTLBarrierScopeTextures;
 }
 return scope;
}
static void prideCommand(const char *event,PrideBucket bucket,__unsafe_unretained NBCommandBuffer *buffer,unsigned ok=1,unsigned why=0) {
 const bool retire=bucket==PrideBucket::Release;
 if(!retire && !pridePending(bucket))return;
 const auto identity=prideIdentity(buffer,0,false,retire);
 if(!identity.id)return;
 PrideMeta m={};m.q=identity.queue;m.c=identity.id;m.ok=ok;m.why=why;
 prideTrace(bucket,event,m);
}
static void prideBind(__unsafe_unretained NBCommandBuffer *buffer,__unsafe_unretained NBTexture *texture,unsigned role,unsigned ok,unsigned why=0) {
 const auto bucket=ok?PrideBucket::Bind:PrideBucket::Refusal;
 if(!pridePending(bucket))return;
 const auto identity=prideIdentity(buffer);
 if(!identity.id)return;
 PrideMeta m={};m.q=identity.queue;m.c=identity.id;m.kind=role;m.ok=ok;m.why=why;
 if(texture)m.t=prideIdentity(texture).id;
 prideTrace(bucket,"texture_bind",m);
}
@implementation NBEncoder
- (void)dealloc {if(_handle)nmb_encoder_discard(_handle);}
- (bool)check:(bool)ok what:(const char *)what {
 if(!ok)[_commandBuffer refuse:[NSString stringWithFormat:@"%s: %@",what,lastError()]];
 return ok;
}
- (void)endEncoding {
 NmbEncoder *handle=_handle;_handle=nullptr;
 if(!handle){[_commandBuffer refuse:@"endEncoding twice"];return;}
 [self check:nmb_encoder_end(handle) what:"endEncoding"];
}
- (void)insertDebugSignpost:(NSString *)s {(void)s;}
// Metal SPI (MTLCommandEncoder): an object id for GPU tools' traces, which MetalPerformanceShaders reads from every encoder it makes.
- (uint64_t)globalTraceObjectID {return (uint64_t)(uintptr_t)self;}
- (void)pushDebugGroup:(NSString *)s {(void)s;}
- (void)popDebugGroup {}
// Stage 0 compute, 1 vertex, 2 fragment (the bridge's numbering).
- (void)buffer:(id<MTLBuffer>)buffer offset:(NSUInteger)offset index:(NSUInteger)index stage:(uint32_t)stage {
 if(buffer && ![(id)buffer isKindOfClass:[NBBuffer class]]){[_commandBuffer refuse:@"foreign buffer"];return;}
 if(buffer)[_commandBuffer.resourceOwners addObject:buffer];
 [self check:nmb_encoder_set_buffer(_handle,stage,buffer?[(NBBuffer *)buffer handle]:nullptr,offset,(uint32_t)index) what:"setBuffer"];
}
- (void)texture:(id<MTLTexture>)texture index:(NSUInteger)index stage:(uint32_t)stage {
 if(texture && ![(id)texture isKindOfClass:[NBTexture class]]){prideBind(_commandBuffer,nil,stage+1,0,1);[_commandBuffer refuse:@"foreign texture"];return;}
 if(texture)[_commandBuffer.resourceOwners addObject:texture];
 if(texture && [(NBTexture *)texture surface])[_commandBuffer.surfaces addObject:texture];
 const bool ok=nmb_encoder_set_texture(_handle,stage,texture?[(NBTexture *)texture handle]:nullptr,(uint32_t)index);
 if(texture || !ok)prideBind(_commandBuffer,(NBTexture *)texture,stage+1,ok,ok?0:2);
 [self check:ok what:"setTexture"];
}
- (void)sampler:(id<MTLSamplerState>)sampler index:(NSUInteger)index stage:(uint32_t)stage {
 if(sampler && ![(id)sampler isKindOfClass:[NBSampler class]]){[_commandBuffer refuse:@"foreign sampler"];return;}
 if(sampler)[(NBSampler *)sampler p1575Bind:stage];
 [self check:nmb_encoder_set_sampler(_handle,stage,sampler?[(NBSampler *)sampler handle]:nullptr,(uint32_t)index) what:"setSamplerState"];
}
- (void)bytes:(const void *)bytes length:(NSUInteger)length index:(NSUInteger)index stage:(uint32_t)stage {
 [self check:nmb_encoder_set_bytes(_handle,stage,bytes,length,(uint32_t)index) what:"setBytes"];
}
- (void)fence:(id<MTLFence>)fence stages:(uint64_t)stages update:(bool)update {
 if(![(id)fence isKindOfClass:[NBFence class]]){[_commandBuffer refuse:@"foreign fence"];return;}
 NmbFence *handle=[(NBFence *)fence handle];
 [self check:update?nmb_encoder_update_fence(_handle,handle,stages):nmb_encoder_wait_fence(_handle,handle,stages) what:update?"updateFence":"waitForFence"];
}
- (void)sampler:(id<MTLSamplerState>)sampler min:(float)lo max:(float)hi index:(NSUInteger)index stage:(uint32_t)stage {
 if(sampler && ![(id)sampler isKindOfClass:[NBSampler class]]){[_commandBuffer refuse:@"foreign sampler"];return;}
 if(sampler)[(NBSampler *)sampler p1575Bind:stage];
 [self check:nmb_encoder_set_sampler_lod(_handle,stage,sampler?[(NBSampler *)sampler handle]:nullptr,lo,hi,(uint32_t)index) what:"setSamplerState:lodMinClamp:lodMaxClamp:"];
}
// A buffer of this frontend, kept alive by the command buffer; anything else fails the command buffer.
- (bool)buffers:(id<MTLBuffer>)buffer {
 if(![(id)buffer isKindOfClass:[NBBuffer class]]){[_commandBuffer refuse:@"missing or foreign buffer"];return false;}
 [_commandBuffer.resourceOwners addObject:buffer];return true;
}
// useResource:/useHeap: of a resource or a heap (one of them nil); stages for a render encoder.
- (void)use:(id<MTLResource>)resource heap:(id<MTLHeap>)heap usage:(MTLResourceUsage)usage stages:(MTLRenderStages)stages {
 NmbBuffer *b=nullptr;NmbTexture *t=nullptr;NmbHeap *h=nullptr;
 if(heap) {
  if(![(id)heap isKindOfClass:[NBHeap class]]){[_commandBuffer refuse:@"foreign heap"];return;}
  h=[(NBHeap *)heap handle];[_commandBuffer.resourceOwners addObject:heap];
 } else if([(id)resource isKindOfClass:[NBBuffer class]]) {
  b=[(NBBuffer *)resource handle];[_commandBuffer.resourceOwners addObject:resource];
 } else if([(id)resource isKindOfClass:[NBTexture class]]) {
  t=[(NBTexture *)resource handle];[_commandBuffer.resourceOwners addObject:resource];
  if([(NBTexture *)resource surface])[_commandBuffer.surfaces addObject:resource];
 } else {
  [_commandBuffer refuse:@"missing or foreign resource to use"];return;
 }
 [self check:nmb_encoder_use(_handle,b,t,h,usage,stages) what:"useResource"];
}
- (void)updateFence:(id<MTLFence>)fence {[self fence:fence stages:0 update:true];}
- (void)waitForFence:(id<MTLFence>)fence {[self fence:fence stages:0 update:false];}
- (void)offset:(NSUInteger)offset index:(NSUInteger)index stage:(uint32_t)stage {
 [self check:nmb_encoder_set_buffer_offset(_handle,stage,offset,(uint32_t)index) what:"setBufferOffset"];
}
@end

static_assert(sizeof(NmbP1596FormatHit)==72 && sizeof(NmbP1596FormatBatch)==296);
static_assert(offsetof(NmbP1596FormatBatch,rows)==8);
static constexpr unsigned p1596FormatCap=12;
static std::atomic<unsigned> p1596FormatRows{0};
static void p1596FormatRowsFor(const NmbP1596FormatBatch &batch, NBCommandBuffer *command) {
 const auto id=prideIdentity(command);
 const unsigned dispatch=command->encodedWork.dispatches;
 const uint64_t when=nowUs();
 uint64_t tid=0;(void)pthread_threadid_np(nullptr,&tid);
 for(unsigned i=0;i<std::min(batch.len,4u);++i){
  unsigned seen=p1596FormatRows.load(std::memory_order_relaxed);
  do {if(seen>p1596FormatCap)return;}
  while(!p1596FormatRows.compare_exchange_weak(seen,seen+1,std::memory_order_relaxed));
  char row[512];
  int n;
  if(seen==p1596FormatCap){
   n=snprintf(row,sizeof(row),"p1596-pride-format: v=1 event=budget pid=%d rows=%u",getpid(),seen);
  }else{
   const auto &r=batch.rows[i];
   n=snprintf(row,sizeof(row),
    "p1596-pride-format: v=1 event=refused pid=%d tid=%llu up_us=%llu q=%u c=%u dispatch=%u pipeline=%llu obs=%u lost=%u branch=%d stage=%d slot=%d access=%d texel=%d metal=%d metal_type=%d metal_usage=%d samples=%d vk_base=%d vk_view=%d vk_type=%d vk_usage=%d vk_flags=%d spv=%d alias=%d",
    getpid(),(unsigned long long)tid,(unsigned long long)when,id.queue,id.id,dispatch,
    (unsigned long long)r.pipeline,i+1,batch.lost,r.branch,r.stage,r.slot,r.access,r.texel,
    r.metal_format,r.metal_type,r.metal_usage,r.samples,r.vk_base,r.vk_view,r.vk_type,
    r.vk_usage,r.vk_flags,r.spv,r.alias);
  }
  if(n>0 && static_cast<size_t>(n)<sizeof(row) && native_bridge_metal_log_hook)native_bridge_metal_log_hook(row);
 }
}

template<typename Plain,typename Traced,typename Finish>
static void p1596FormatDispatch(NBCommandBuffer *command,Plain plain,Traced traced,Finish finish){
 if(!prideTraceEnabled() || p1596FormatRows.load(std::memory_order_relaxed)>p1596FormatCap){
  finish(plain());
  return;
 }
 NmbP1596FormatBatch batch{};
 const bool ok=traced(&batch);
 // Consume the original thread-local error before calling any diagnostic logger.
 finish(ok);
 if(!ok && batch.len)p1596FormatRowsFor(batch,command);
}

@interface NBComputeEncoder : NBEncoder
@end
@implementation NBComputeEncoder
- (MTLDispatchType)dispatchType {return MTLDispatchTypeSerial;}
- (void)setComputePipelineState:(id<MTLComputePipelineState>)state {
 if(![(id)state isKindOfClass:[NBComputePipeline class]]){[self.commandBuffer refuse:@"foreign compute pipeline"];return;}
 [self check:nmb_compute_set_pipeline(self.handle,[(NBComputePipeline *)state handle]) what:"setComputePipelineState"];
}
- (void)setBuffer:(id<MTLBuffer>)b offset:(NSUInteger)o atIndex:(NSUInteger)i {[self buffer:b offset:o index:i stage:0];}
- (void)setBufferOffset:(NSUInteger)o atIndex:(NSUInteger)i {[self offset:o index:i stage:0];}
- (void)setBuffers:(const id<MTLBuffer> __unsafe_unretained [])b offsets:(const NSUInteger [])o withRange:(NSRange)r {
 for(NSUInteger k=0;k<r.length;k++)[self buffer:b[k] offset:o[k] index:r.location+k stage:0];
}
- (void)setBytes:(const void *)p length:(NSUInteger)n atIndex:(NSUInteger)i {[self bytes:p length:n index:i stage:0];}
- (void)setTexture:(id<MTLTexture>)t atIndex:(NSUInteger)i {[self texture:t index:i stage:0];}
- (void)setTextures:(const id<MTLTexture> __unsafe_unretained [])t withRange:(NSRange)r {
 for(NSUInteger k=0;k<r.length;k++)[self texture:t[k] index:r.location+k stage:0];
}
- (void)setSamplerState:(id<MTLSamplerState>)s atIndex:(NSUInteger)i {[self sampler:s index:i stage:0];}
- (void)setThreadgroupMemoryLength:(NSUInteger)n atIndex:(NSUInteger)i {
 [self check:nmb_compute_set_threadgroup_memory(self.handle,(uint32_t)n,(uint32_t)i) what:"setThreadgroupMemoryLength"];
}
- (void)dispatch:(MTLSize)size group:(MTLSize)group threads:(bool)threads {
 P141Scope p1543_dispatch(7);
 gDispatches++;self.commandBuffer->encodedWork.dispatches++;
 const uint64_t s[3]={size.width,size.height,size.depth},g[3]={group.width,group.height,group.depth};
 p1596FormatDispatch(self.commandBuffer,
   [&]{return nmb_compute_dispatch(self.handle,s,g,threads);},
   [&](NmbP1596FormatBatch *out){return nmb_p1596_compute_dispatch_trace(self.handle,s,g,threads,out);},
   [&](bool ok){[self check:ok what:"dispatch"];});
}
- (void)dispatchThreads:(MTLSize)t threadsPerThreadgroup:(MTLSize)g {[self dispatch:t group:g threads:true];}
- (void)dispatchThreadgroups:(MTLSize)t threadsPerThreadgroup:(MTLSize)g {[self dispatch:t group:g threads:false];}
- (void)useResource:(id<MTLResource>)r usage:(MTLResourceUsage)u {[self use:r heap:nil usage:u stages:0];}
- (void)useResources:(const id<MTLResource> __unsafe_unretained [])r count:(NSUInteger)n usage:(MTLResourceUsage)u {
 for(NSUInteger k=0;k<n;k++)[self use:r[k] heap:nil usage:u stages:0];
}
- (void)useHeap:(id<MTLHeap>)h {[self use:nil heap:h usage:MTLResourceUsageRead stages:0];}
- (void)useHeaps:(const id<MTLHeap> __unsafe_unretained [])h count:(NSUInteger)n {for(NSUInteger k=0;k<n;k++)[self useHeap:h[k]];}
- (void)memoryBarrierWithScope:(MTLBarrierScope)s {[self check:nmb_encoder_memory_barrier(self.handle,s,0,0) what:"memoryBarrierWithScope"];}
// The runtime orders every write of the listed kinds: the resources' kinds are the scope.
- (void)memoryBarrierWithResources:(const id<MTLResource> __unsafe_unretained [])r count:(NSUInteger)n {
 [self memoryBarrierWithScope:barrierScopeOf(r,n)];
}
- (void)setSamplerStates:(const id<MTLSamplerState> __unsafe_unretained [])s withRange:(NSRange)r {
 for(NSUInteger k=0;k<r.length;k++)[self sampler:s[k] index:r.location+k stage:0];
}
- (void)setSamplerState:(id<MTLSamplerState>)s lodMinClamp:(float)lo lodMaxClamp:(float)hi atIndex:(NSUInteger)i {[self sampler:s min:lo max:hi index:i stage:0];}
- (void)setSamplerStates:(const id<MTLSamplerState> __unsafe_unretained [])s lodMinClamps:(const float [])lo lodMaxClamps:(const float [])hi withRange:(NSRange)r {
 for(NSUInteger k=0;k<r.length;k++)[self sampler:s[k] min:lo[k] max:hi[k] index:r.location+k stage:0];
}
- (void)dispatchThreadgroupsWithIndirectBuffer:(id<MTLBuffer>)b indirectBufferOffset:(NSUInteger)o threadsPerThreadgroup:(MTLSize)g {
 if(![self buffers:b])return;
 gDispatches++;self.commandBuffer->encodedWork.dispatches++;
 const uint64_t group[3]={g.width,g.height,g.depth};
 NmbBuffer *handle=[(NBBuffer *)b handle];
 p1596FormatDispatch(self.commandBuffer,
   [&]{return nmb_compute_dispatch_indirect(self.handle,handle,o,group);},
   [&](NmbP1596FormatBatch *out){return nmb_p1596_compute_indirect_trace(self.handle,handle,o,group,out);},
   [&](bool ok){[self check:ok what:"dispatchThreadgroupsWithIndirectBuffer"];});
}
@end

@interface NBRenderEncoder : NBEncoder
- (bool)beginParallelChild;
@end
@implementation NBRenderEncoder
- (bool)beginParallelChild {
 if(!nmb_render_begin_parallel_child(self.handle))return false;
 // The frontend's three raster setters also keep a local composite state.
 objc_setAssociatedObject(self,"cull",nil,OBJC_ASSOCIATION_RETAIN);
 objc_setAssociatedObject(self,"winding",nil,OBJC_ASSOCIATION_RETAIN);
 objc_setAssociatedObject(self,"fill",nil,OBJC_ASSOCIATION_RETAIN);
 return true;
}
- (void)setRenderPipelineState:(id<MTLRenderPipelineState>)state {
 if(![(id)state isKindOfClass:[NBRenderPipeline class]]){[self.commandBuffer refuse:@"foreign render pipeline"];return;}
 [self check:nmb_render_set_pipeline(self.handle,[(NBRenderPipeline *)state handle]) what:"setRenderPipelineState"];
}
- (void)setVertexBuffer:(id<MTLBuffer>)b offset:(NSUInteger)o atIndex:(NSUInteger)i {[self buffer:b offset:o index:i stage:1];}
- (void)setFragmentBuffer:(id<MTLBuffer>)b offset:(NSUInteger)o atIndex:(NSUInteger)i {[self buffer:b offset:o index:i stage:2];}
- (void)setVertexBufferOffset:(NSUInteger)o atIndex:(NSUInteger)i {[self offset:o index:i stage:1];}
- (void)setFragmentBufferOffset:(NSUInteger)o atIndex:(NSUInteger)i {[self offset:o index:i stage:2];}
- (void)setVertexBuffers:(const id<MTLBuffer> __unsafe_unretained [])b offsets:(const NSUInteger [])o withRange:(NSRange)r {
 for(NSUInteger k=0;k<r.length;k++)[self buffer:b[k] offset:o[k] index:r.location+k stage:1];
}
- (void)setFragmentBuffers:(const id<MTLBuffer> __unsafe_unretained [])b offsets:(const NSUInteger [])o withRange:(NSRange)r {
 for(NSUInteger k=0;k<r.length;k++)[self buffer:b[k] offset:o[k] index:r.location+k stage:2];
}
- (void)setVertexBytes:(const void *)p length:(NSUInteger)n atIndex:(NSUInteger)i {[self bytes:p length:n index:i stage:1];}
- (void)setFragmentBytes:(const void *)p length:(NSUInteger)n atIndex:(NSUInteger)i {[self bytes:p length:n index:i stage:2];}
- (void)setVertexTexture:(id<MTLTexture>)t atIndex:(NSUInteger)i {[self texture:t index:i stage:1];}
- (void)setFragmentTexture:(id<MTLTexture>)t atIndex:(NSUInteger)i {[self texture:t index:i stage:2];}
- (void)setFragmentTextures:(const id<MTLTexture> __unsafe_unretained [])t withRange:(NSRange)r {
 for(NSUInteger k=0;k<r.length;k++)[self texture:t[k] index:r.location+k stage:2];
}
- (void)setVertexSamplerState:(id<MTLSamplerState>)s atIndex:(NSUInteger)i {[self sampler:s index:i stage:1];}
- (void)setFragmentSamplerState:(id<MTLSamplerState>)s atIndex:(NSUInteger)i {[self sampler:s index:i stage:2];}
- (void)setDepthStencilState:(id<MTLDepthStencilState>)state {
 if(state && ![(id)state isKindOfClass:[NBDepthStencil class]]){[self.commandBuffer refuse:@"foreign depth/stencil state"];return;}
 [self check:nmb_render_set_depth_stencil(self.handle,state?[(NBDepthStencil *)state handle]:nullptr) what:"setDepthStencilState"];
}
- (void)setViewport:(MTLViewport)v {
 const double values[6]={v.originX,v.originY,v.width,v.height,v.znear,v.zfar};
 [self check:nmb_render_set_viewport(self.handle,values) what:"setViewport"];
}
- (void)setScissorRect:(MTLScissorRect)r {
 const uint64_t values[4]={r.x,r.y,r.width,r.height};
 [self check:nmb_render_set_scissor(self.handle,values) what:"setScissorRect"];
}
// The runtime takes cull mode, winding and fill mode together; this encoder keeps Metal's defaults until each is set.
- (void)raster {
 NSNumber *cull=objc_getAssociatedObject(self,"cull"),*winding=objc_getAssociatedObject(self,"winding"),*fill=objc_getAssociatedObject(self,"fill");
 [self check:nmb_render_set_raster(self.handle,cull.unsignedLongLongValue,winding.unsignedLongLongValue,fill.unsignedLongLongValue) what:"raster state"];
}
- (void)setCullMode:(MTLCullMode)m {objc_setAssociatedObject(self,"cull",@(m),OBJC_ASSOCIATION_RETAIN);[self raster];}
- (void)setFrontFacingWinding:(MTLWinding)w {objc_setAssociatedObject(self,"winding",@(w),OBJC_ASSOCIATION_RETAIN);[self raster];}
- (void)setTriangleFillMode:(MTLTriangleFillMode)f {objc_setAssociatedObject(self,"fill",@(f),OBJC_ASSOCIATION_RETAIN);[self raster];}
- (void)setDepthClipMode:(MTLDepthClipMode)m {[self check:nmb_render_set_depth_clip_mode(self.handle,m) what:"setDepthClipMode"];}
- (void)setDepthBias:(float)bias slopeScale:(float)slope clamp:(float)clamp {
 [self check:nmb_render_set_depth_bias(self.handle,bias,slope,clamp) what:"setDepthBias"];
}
- (void)setLineWidth:(float)width {[self check:nmb_render_set_line_width(self.handle,width) what:"setLineWidth"];}
- (void)setVisibilityResultMode:(MTLVisibilityResultMode)mode offset:(NSUInteger)offset {
 [self check:nmb_render_set_visibility_mode(self.handle,mode,offset) what:"setVisibilityResultMode"];
}
- (void)setFragmentTexture:(id<MTLTexture>)t atTextureIndex:(NSUInteger)ti samplerState:(id<MTLSamplerState>)s atSamplerIndex:(NSUInteger)si {
 [self texture:t index:ti stage:2];[self sampler:s index:si stage:2];
}
// Tile shaders and imageblock tile memory (Apple GPU families 4 and up) are not offered: supportsTileShaders answers no, and a call that
// reaches one anyway fails its command buffer.
- (NSUInteger)tileWidth {return 0;}
- (NSUInteger)tileHeight {return 0;}
- (void)setTileTexture:(id<MTLTexture>)t atIndex:(NSUInteger)i {(void)t;(void)i;[self.commandBuffer refuse:@"tile shaders are not supported"];}
- (void)setTileBytes:(const void *)p length:(NSUInteger)n atIndex:(NSUInteger)i {(void)p;(void)n;(void)i;[self.commandBuffer refuse:@"tile shaders are not supported"];}
- (void)dispatchThreadsPerTile:(MTLSize)size {(void)size;[self.commandBuffer refuse:@"tile shaders are not supported"];}
- (void)dispatchThreadsPerTile:(MTLSize)size inRegion:(MTLRegion)region {(void)size;(void)region;[self.commandBuffer refuse:@"tile shaders are not supported"];}
- (void)setStencilReferenceValue:(uint32_t)v {[self check:nmb_render_set_stencil_reference(self.handle,v,v) what:"setStencilReferenceValue"];}
- (void)setStencilFrontReferenceValue:(uint32_t)f backReferenceValue:(uint32_t)b {
 [self check:nmb_render_set_stencil_reference(self.handle,f,b) what:"setStencilReferenceValues"];
}
- (void)setBlendColorRed:(float)r green:(float)g blue:(float)b alpha:(float)a {
 const float c[4]={r,g,b,a};[self check:nmb_render_set_blend_color(self.handle,c) what:"setBlendColor"];
}
- (void)drawPrimitives:(MTLPrimitiveType)t vertexStart:(NSUInteger)s vertexCount:(NSUInteger)n instanceCount:(NSUInteger)i baseInstance:(NSUInteger)b {
 gDraws++;self.commandBuffer->encodedWork.draws++;
 [self check:nmb_render_draw(self.handle,t,(uint32_t)s,(uint32_t)n,(uint32_t)i,(uint32_t)b) what:"drawPrimitives"];
}
- (void)drawPrimitives:(MTLPrimitiveType)t vertexStart:(NSUInteger)s vertexCount:(NSUInteger)n instanceCount:(NSUInteger)i {
 [self drawPrimitives:t vertexStart:s vertexCount:n instanceCount:i baseInstance:0];
}
- (void)drawPrimitives:(MTLPrimitiveType)t vertexStart:(NSUInteger)s vertexCount:(NSUInteger)n {
 [self drawPrimitives:t vertexStart:s vertexCount:n instanceCount:1 baseInstance:0];
}
- (void)drawIndexedPrimitives:(MTLPrimitiveType)t indexCount:(NSUInteger)n indexType:(MTLIndexType)k indexBuffer:(id<MTLBuffer>)b indexBufferOffset:(NSUInteger)o
                instanceCount:(NSUInteger)i baseVertex:(NSInteger)v baseInstance:(NSUInteger)bi {
 if(![(id)b isKindOfClass:[NBBuffer class]]){[self.commandBuffer refuse:@"foreign index buffer"];return;}
 [self.commandBuffer.resourceOwners addObject:b];
 gDraws++;self.commandBuffer->encodedWork.draws++;
 [self check:nmb_render_draw_indexed(self.handle,t,(uint32_t)n,k,[(NBBuffer *)b handle],o,(uint32_t)i,(int32_t)v,(uint32_t)bi) what:"drawIndexedPrimitives"];
}
- (void)drawIndexedPrimitives:(MTLPrimitiveType)t indexCount:(NSUInteger)n indexType:(MTLIndexType)k indexBuffer:(id<MTLBuffer>)b indexBufferOffset:(NSUInteger)o
                instanceCount:(NSUInteger)i {
 [self drawIndexedPrimitives:t indexCount:n indexType:k indexBuffer:b indexBufferOffset:o instanceCount:i baseVertex:0 baseInstance:0];
}
- (void)drawIndexedPrimitives:(MTLPrimitiveType)t indexCount:(NSUInteger)n indexType:(MTLIndexType)k indexBuffer:(id<MTLBuffer>)b indexBufferOffset:(NSUInteger)o {
 [self drawIndexedPrimitives:t indexCount:n indexType:k indexBuffer:b indexBufferOffset:o instanceCount:1 baseVertex:0 baseInstance:0];
}
- (void)useResource:(id<MTLResource>)r usage:(MTLResourceUsage)u stages:(MTLRenderStages)s {[self use:r heap:nil usage:u stages:s];}
- (void)useResource:(id<MTLResource>)r usage:(MTLResourceUsage)u {[self use:r heap:nil usage:u stages:MTLRenderStageVertex|MTLRenderStageFragment];}
- (void)useResources:(const id<MTLResource> __unsafe_unretained [])r count:(NSUInteger)n usage:(MTLResourceUsage)u stages:(MTLRenderStages)s {
 for(NSUInteger k=0;k<n;k++)[self use:r[k] heap:nil usage:u stages:s];
}
- (void)useResources:(const id<MTLResource> __unsafe_unretained [])r count:(NSUInteger)n usage:(MTLResourceUsage)u {
 [self useResources:r count:n usage:u stages:MTLRenderStageVertex|MTLRenderStageFragment];
}
- (void)useHeap:(id<MTLHeap>)h stages:(MTLRenderStages)s {[self use:nil heap:h usage:MTLResourceUsageRead stages:s];}
- (void)useHeap:(id<MTLHeap>)h {[self useHeap:h stages:MTLRenderStageVertex|MTLRenderStageFragment];}
- (void)useHeaps:(const id<MTLHeap> __unsafe_unretained [])h count:(NSUInteger)n stages:(MTLRenderStages)s {for(NSUInteger k=0;k<n;k++)[self useHeap:h[k] stages:s];}
- (void)useHeaps:(const id<MTLHeap> __unsafe_unretained [])h count:(NSUInteger)n {[self useHeaps:h count:n stages:MTLRenderStageVertex|MTLRenderStageFragment];}
- (void)memoryBarrierWithScope:(MTLBarrierScope)scope afterStages:(MTLRenderStages)after beforeStages:(MTLRenderStages)before {
 [self check:nmb_encoder_memory_barrier(self.handle,scope,after,before) what:"memoryBarrierWithScope:afterStages:beforeStages:"];
}
- (void)memoryBarrierWithResources:(const id<MTLResource> __unsafe_unretained [])r count:(NSUInteger)n afterStages:(MTLRenderStages)after
                      beforeStages:(MTLRenderStages)before {
 [self memoryBarrierWithScope:barrierScopeOf(r,n) afterStages:after beforeStages:before];
}
- (void)setVertexTextures:(const id<MTLTexture> __unsafe_unretained [])t withRange:(NSRange)r {
 for(NSUInteger k=0;k<r.length;k++)[self texture:t[k] index:r.location+k stage:1];
}
- (void)setVertexSamplerStates:(const id<MTLSamplerState> __unsafe_unretained [])s withRange:(NSRange)r {
 for(NSUInteger k=0;k<r.length;k++)[self sampler:s[k] index:r.location+k stage:1];
}
- (void)setFragmentSamplerStates:(const id<MTLSamplerState> __unsafe_unretained [])s withRange:(NSRange)r {
 for(NSUInteger k=0;k<r.length;k++)[self sampler:s[k] index:r.location+k stage:2];
}
- (void)setVertexSamplerState:(id<MTLSamplerState>)s lodMinClamp:(float)lo lodMaxClamp:(float)hi atIndex:(NSUInteger)i {[self sampler:s min:lo max:hi index:i stage:1];}
- (void)setFragmentSamplerState:(id<MTLSamplerState>)s lodMinClamp:(float)lo lodMaxClamp:(float)hi atIndex:(NSUInteger)i {[self sampler:s min:lo max:hi index:i stage:2];}
- (void)setVertexSamplerStates:(const id<MTLSamplerState> __unsafe_unretained [])s lodMinClamps:(const float [])lo lodMaxClamps:(const float [])hi withRange:(NSRange)r {
 for(NSUInteger k=0;k<r.length;k++)[self sampler:s[k] min:lo[k] max:hi[k] index:r.location+k stage:1];
}
- (void)setFragmentSamplerStates:(const id<MTLSamplerState> __unsafe_unretained [])s lodMinClamps:(const float [])lo lodMaxClamps:(const float [])hi withRange:(NSRange)r {
 for(NSUInteger k=0;k<r.length;k++)[self sampler:s[k] min:lo[k] max:hi[k] index:r.location+k stage:2];
}
- (void)setViewports:(const MTLViewport [])v count:(NSUInteger)n {
 std::vector<double> values;values.reserve(n*6);
 for(NSUInteger k=0;k<n;k++){values.push_back(v[k].originX);values.push_back(v[k].originY);values.push_back(v[k].width);values.push_back(v[k].height);values.push_back(v[k].znear);values.push_back(v[k].zfar);}
 [self check:nmb_render_set_viewports(self.handle,values.data(),n) what:"setViewports:count:"];
}
- (void)setScissorRects:(const MTLScissorRect [])r count:(NSUInteger)n {
 std::vector<uint64_t> values;values.reserve(n*4);
 for(NSUInteger k=0;k<n;k++){values.push_back(r[k].x);values.push_back(r[k].y);values.push_back(r[k].width);values.push_back(r[k].height);}
 [self check:nmb_render_set_scissors(self.handle,values.data(),n) what:"setScissorRects:count:"];
}
// Store actions the pass descriptor left MTLStoreActionUnknown, stated before the encoder ends (MoltenVK's way).
- (void)setColorStoreAction:(MTLStoreAction)a atIndex:(NSUInteger)i {[self check:nmb_render_set_store_action(self.handle,0,(uint32_t)i,a) what:"setColorStoreAction"];}
- (void)setDepthStoreAction:(MTLStoreAction)a {[self check:nmb_render_set_store_action(self.handle,1,0,a) what:"setDepthStoreAction"];}
- (void)setStencilStoreAction:(MTLStoreAction)a {[self check:nmb_render_set_store_action(self.handle,2,0,a) what:"setStencilStoreAction"];}
// MTLStoreActionOptionNone changes nothing; custom sample positions are not offered (programmable sample positions answer no).
- (void)setColorStoreActionOptions:(MTLStoreActionOptions)o atIndex:(NSUInteger)i {(void)i;if(o)[self.commandBuffer refuse:@"store action options"];}
- (void)setDepthStoreActionOptions:(MTLStoreActionOptions)o {if(o)[self.commandBuffer refuse:@"store action options"];}
- (void)setStencilStoreActionOptions:(MTLStoreActionOptions)o {if(o)[self.commandBuffer refuse:@"store action options"];}
- (void)drawPrimitives:(MTLPrimitiveType)t indirectBuffer:(id<MTLBuffer>)b indirectBufferOffset:(NSUInteger)o {
 if(![self buffers:b])return;
 gDraws++;self.commandBuffer->encodedWork.draws++;
 [self check:nmb_render_draw_indirect(self.handle,t,[(NBBuffer *)b handle],o) what:"drawPrimitives:indirectBuffer:"];
}
- (void)drawIndexedPrimitives:(MTLPrimitiveType)t indexType:(MTLIndexType)k indexBuffer:(id<MTLBuffer>)ib indexBufferOffset:(NSUInteger)io
               indirectBuffer:(id<MTLBuffer>)b indirectBufferOffset:(NSUInteger)o {
 if(![self buffers:ib] || ![self buffers:b])return;
 gDraws++;self.commandBuffer->encodedWork.draws++;
 [self check:nmb_render_draw_indexed_indirect(self.handle,t,k,[(NBBuffer *)ib handle],io,[(NBBuffer *)b handle],o) what:"drawIndexedPrimitives:indirectBuffer:"];
}
- (void)updateFence:(id<MTLFence>)fence afterStages:(MTLRenderStages)stages {[self fence:fence stages:stages update:true];}
- (void)waitForFence:(id<MTLFence>)fence beforeStages:(MTLRenderStages)stages {[self fence:fence stages:stages update:false];}
@end


static_assert(p1596::ParallelRenderCoordinator::kUnknownMetalStoreAction ==
              static_cast<uint64_t>(MTLStoreActionUnknown),
              "validate parallel render store-action ABI against Metal SDK");
struct NBParallelReplaySlot { __strong NBRenderEncoder *native=nil; };
@interface NBParallelSubRenderEncoder : NBObject {
@public
 std::shared_ptr<p1596::ParallelRenderCoordinator> coordinator;
 std::shared_ptr<p1596::ParallelRenderCoordinator::SubPass> subPass;
 std::shared_ptr<NBParallelReplaySlot> replaySlot;
}
@property(nonatomic,strong) NBCommandBuffer *commandBuffer;
@end

@implementation NBParallelSubRenderEncoder
- (void)dealloc {
 if(coordinator && subPass) {
  bool stillOpen=false;
  {
   std::lock_guard<std::mutex> lock(subPass->mu);
   stillOpen=!subPass->ended;
  }
  if(stillOpen) {
   coordinator->failSubPass(subPass,"parallelRenderCommandEncoder: subencoder deallocated before endEncoding");
   (void)coordinator->endSubPass(subPass);
  }
 }
}
- (id<MTLDevice>)device {return [super device];}
- (uint64_t)globalTraceObjectID {return (uint64_t)(uintptr_t)self;}
- (void)recordOp:(void (^)(NBRenderEncoder *native))block {
 if(!coordinator || !subPass || !block)return;
 std::string err;
 auto slot=replaySlot;
 NBCommandBuffer *cb=_commandBuffer;
 void (^copied)(NBRenderEncoder *)=[block copy];
 if(!coordinator->record(subPass,[slot,copied](){
  NBRenderEncoder *native=slot?slot->native:nil;
  if(native)copied(native);
 },&err)) {
  [cb refuse:[NSString stringWithUTF8String:err.c_str()]];
 }
}
- (void)endEncoding {
 if(!coordinator || !subPass)return;
 std::string err;
 if(!coordinator->endSubPass(subPass,&err))
  [_commandBuffer refuse:[NSString stringWithUTF8String:err.c_str()]];
}
- (void)insertDebugSignpost:(NSString *)s {(void)s;}
- (void)pushDebugGroup:(NSString *)s {(void)s;}
- (void)popDebugGroup {}
- (void)setRenderPipelineState:(id<MTLRenderPipelineState>)state {
 [self recordOp:^(NBRenderEncoder *n){[n setRenderPipelineState:state];}];
}
- (void)setVertexBuffer:(id<MTLBuffer>)b offset:(NSUInteger)o atIndex:(NSUInteger)i {
 [self recordOp:^(NBRenderEncoder *n){[n setVertexBuffer:b offset:o atIndex:i];}];
}
- (void)setFragmentBuffer:(id<MTLBuffer>)b offset:(NSUInteger)o atIndex:(NSUInteger)i {
 [self recordOp:^(NBRenderEncoder *n){[n setFragmentBuffer:b offset:o atIndex:i];}];
}
- (void)setVertexBufferOffset:(NSUInteger)o atIndex:(NSUInteger)i {
 [self recordOp:^(NBRenderEncoder *n){[n setVertexBufferOffset:o atIndex:i];}];
}
- (void)setFragmentBufferOffset:(NSUInteger)o atIndex:(NSUInteger)i {
 [self recordOp:^(NBRenderEncoder *n){[n setFragmentBufferOffset:o atIndex:i];}];
}
- (void)setVertexBuffers:(const id<MTLBuffer> __unsafe_unretained [])b offsets:(const NSUInteger [])o withRange:(NSRange)r {
 NSMutableArray *bufs=[NSMutableArray arrayWithCapacity:r.length];
 std::vector<NSUInteger> offs(r.length);
 for(NSUInteger k=0;k<r.length;k++){[bufs addObject:b[k]?:(id)[NSNull null]];offs[k]=o[k];}
 auto sharedOffs=std::make_shared<std::vector<NSUInteger>>(std::move(offs));
 [self recordOp:^(NBRenderEncoder *n){
  for(NSUInteger k=0;k<r.length;k++){
   id obj=bufs[k];
   [n setVertexBuffer:(obj==[NSNull null]?nil:obj) offset:(*sharedOffs)[k] atIndex:r.location+k];
  }
 }];
}
- (void)setFragmentBuffers:(const id<MTLBuffer> __unsafe_unretained [])b offsets:(const NSUInteger [])o withRange:(NSRange)r {
 NSMutableArray *bufs=[NSMutableArray arrayWithCapacity:r.length];
 std::vector<NSUInteger> offs(r.length);
 for(NSUInteger k=0;k<r.length;k++){[bufs addObject:b[k]?:(id)[NSNull null]];offs[k]=o[k];}
 auto sharedOffs=std::make_shared<std::vector<NSUInteger>>(std::move(offs));
 [self recordOp:^(NBRenderEncoder *n){
  for(NSUInteger k=0;k<r.length;k++){
   id obj=bufs[k];
   [n setFragmentBuffer:(obj==[NSNull null]?nil:obj) offset:(*sharedOffs)[k] atIndex:r.location+k];
  }
 }];
}
- (void)setVertexBytes:(const void *)p length:(NSUInteger)len atIndex:(NSUInteger)i {
 NSData *copy=(p && len)?[NSData dataWithBytes:p length:len]:[NSData data];
 [self recordOp:^(NBRenderEncoder *n){[n setVertexBytes:copy.bytes length:copy.length atIndex:i];}];
}
- (void)setFragmentBytes:(const void *)p length:(NSUInteger)len atIndex:(NSUInteger)i {
 NSData *copy=(p && len)?[NSData dataWithBytes:p length:len]:[NSData data];
 [self recordOp:^(NBRenderEncoder *n){[n setFragmentBytes:copy.bytes length:copy.length atIndex:i];}];
}
- (void)setVertexTexture:(id<MTLTexture>)t atIndex:(NSUInteger)i {
 [self recordOp:^(NBRenderEncoder *n){[n setVertexTexture:t atIndex:i];}];
}
- (void)setFragmentTexture:(id<MTLTexture>)t atIndex:(NSUInteger)i {
 [self recordOp:^(NBRenderEncoder *n){[n setFragmentTexture:t atIndex:i];}];
}
- (void)setVertexTextures:(const id<MTLTexture> __unsafe_unretained [])t withRange:(NSRange)r {
 NSMutableArray *texs=[NSMutableArray arrayWithCapacity:r.length];
 for(NSUInteger k=0;k<r.length;k++)[texs addObject:t[k]?:(id)[NSNull null]];
 [self recordOp:^(NBRenderEncoder *n){
  for(NSUInteger k=0;k<r.length;k++){id obj=texs[k];[n setVertexTexture:(obj==[NSNull null]?nil:obj) atIndex:r.location+k];}
 }];
}
- (void)setFragmentTextures:(const id<MTLTexture> __unsafe_unretained [])t withRange:(NSRange)r {
 NSMutableArray *texs=[NSMutableArray arrayWithCapacity:r.length];
 for(NSUInteger k=0;k<r.length;k++)[texs addObject:t[k]?:(id)[NSNull null]];
 [self recordOp:^(NBRenderEncoder *n){
  for(NSUInteger k=0;k<r.length;k++){id obj=texs[k];[n setFragmentTexture:(obj==[NSNull null]?nil:obj) atIndex:r.location+k];}
 }];
}
- (void)setVertexSamplerState:(id<MTLSamplerState>)s atIndex:(NSUInteger)i {
 [self recordOp:^(NBRenderEncoder *n){[n setVertexSamplerState:s atIndex:i];}];
}
- (void)setFragmentSamplerState:(id<MTLSamplerState>)s atIndex:(NSUInteger)i {
 [self recordOp:^(NBRenderEncoder *n){[n setFragmentSamplerState:s atIndex:i];}];
}
- (void)setVertexSamplerStates:(const id<MTLSamplerState> __unsafe_unretained [])s withRange:(NSRange)r {
 NSMutableArray *samps=[NSMutableArray arrayWithCapacity:r.length];
 for(NSUInteger k=0;k<r.length;k++)[samps addObject:s[k]?:(id)[NSNull null]];
 [self recordOp:^(NBRenderEncoder *n){
  for(NSUInteger k=0;k<r.length;k++){id obj=samps[k];[n setVertexSamplerState:(obj==[NSNull null]?nil:obj) atIndex:r.location+k];}
 }];
}
- (void)setFragmentSamplerStates:(const id<MTLSamplerState> __unsafe_unretained [])s withRange:(NSRange)r {
 NSMutableArray *samps=[NSMutableArray arrayWithCapacity:r.length];
 for(NSUInteger k=0;k<r.length;k++)[samps addObject:s[k]?:(id)[NSNull null]];
 [self recordOp:^(NBRenderEncoder *n){
  for(NSUInteger k=0;k<r.length;k++){id obj=samps[k];[n setFragmentSamplerState:(obj==[NSNull null]?nil:obj) atIndex:r.location+k];}
 }];
}
- (void)setVertexSamplerState:(id<MTLSamplerState>)s lodMinClamp:(float)lo lodMaxClamp:(float)hi atIndex:(NSUInteger)i {
 [self recordOp:^(NBRenderEncoder *n){[n setVertexSamplerState:s lodMinClamp:lo lodMaxClamp:hi atIndex:i];}];
}
- (void)setFragmentSamplerState:(id<MTLSamplerState>)s lodMinClamp:(float)lo lodMaxClamp:(float)hi atIndex:(NSUInteger)i {
 [self recordOp:^(NBRenderEncoder *n){[n setFragmentSamplerState:s lodMinClamp:lo lodMaxClamp:hi atIndex:i];}];
}
- (void)setVertexSamplerStates:(const id<MTLSamplerState> __unsafe_unretained [])s lodMinClamps:(const float [])lo lodMaxClamps:(const float [])hi withRange:(NSRange)r {
 NSMutableArray *samps=[NSMutableArray arrayWithCapacity:r.length];
 auto vlo=std::make_shared<std::vector<float>>(lo,lo+r.length);
 auto vhi=std::make_shared<std::vector<float>>(hi,hi+r.length);
 for(NSUInteger k=0;k<r.length;k++)[samps addObject:s[k]?:(id)[NSNull null]];
 [self recordOp:^(NBRenderEncoder *n){
  for(NSUInteger k=0;k<r.length;k++){id obj=samps[k];[n setVertexSamplerState:(obj==[NSNull null]?nil:obj) lodMinClamp:(*vlo)[k] lodMaxClamp:(*vhi)[k] atIndex:r.location+k];}
 }];
}
- (void)setFragmentSamplerStates:(const id<MTLSamplerState> __unsafe_unretained [])s lodMinClamps:(const float [])lo lodMaxClamps:(const float [])hi withRange:(NSRange)r {
 NSMutableArray *samps=[NSMutableArray arrayWithCapacity:r.length];
 auto vlo=std::make_shared<std::vector<float>>(lo,lo+r.length);
 auto vhi=std::make_shared<std::vector<float>>(hi,hi+r.length);
 for(NSUInteger k=0;k<r.length;k++)[samps addObject:s[k]?:(id)[NSNull null]];
 [self recordOp:^(NBRenderEncoder *n){
  for(NSUInteger k=0;k<r.length;k++){id obj=samps[k];[n setFragmentSamplerState:(obj==[NSNull null]?nil:obj) lodMinClamp:(*vlo)[k] lodMaxClamp:(*vhi)[k] atIndex:r.location+k];}
 }];
}
- (void)setDepthStencilState:(id<MTLDepthStencilState>)state {
 [self recordOp:^(NBRenderEncoder *n){[n setDepthStencilState:state];}];
}
- (void)setViewport:(MTLViewport)v {
 [self recordOp:^(NBRenderEncoder *n){[n setViewport:v];}];
}
- (void)setViewports:(const MTLViewport [])v count:(NSUInteger)count {
 auto vec=std::make_shared<std::vector<MTLViewport>>(v,v+count);
 [self recordOp:^(NBRenderEncoder *n){[n setViewports:vec->data() count:vec->size()];}];
}
- (void)setScissorRect:(MTLScissorRect)r {
 [self recordOp:^(NBRenderEncoder *n){[n setScissorRect:r];}];
}
- (void)setScissorRects:(const MTLScissorRect [])r count:(NSUInteger)count {
 auto vec=std::make_shared<std::vector<MTLScissorRect>>(r,r+count);
 [self recordOp:^(NBRenderEncoder *n){[n setScissorRects:vec->data() count:vec->size()];}];
}
- (void)setCullMode:(MTLCullMode)m {[self recordOp:^(NBRenderEncoder *n){[n setCullMode:m];}];}
- (void)setFrontFacingWinding:(MTLWinding)w {[self recordOp:^(NBRenderEncoder *n){[n setFrontFacingWinding:w];}];}
- (void)setTriangleFillMode:(MTLTriangleFillMode)f {[self recordOp:^(NBRenderEncoder *n){[n setTriangleFillMode:f];}];}
- (void)setDepthClipMode:(MTLDepthClipMode)m {[self recordOp:^(NBRenderEncoder *n){[n setDepthClipMode:m];}];}
- (void)setDepthBias:(float)bias slopeScale:(float)slope clamp:(float)clamp {
 [self recordOp:^(NBRenderEncoder *n){[n setDepthBias:bias slopeScale:slope clamp:clamp];}];
}
- (void)setLineWidth:(float)width {[self recordOp:^(NBRenderEncoder *n){[n setLineWidth:width];}];}
- (void)setVisibilityResultMode:(MTLVisibilityResultMode)mode offset:(NSUInteger)offset {
 [self recordOp:^(NBRenderEncoder *n){[n setVisibilityResultMode:mode offset:offset];}];
}
- (void)setFragmentTexture:(id<MTLTexture>)t atTextureIndex:(NSUInteger)ti samplerState:(id<MTLSamplerState>)s atSamplerIndex:(NSUInteger)si {
 [self recordOp:^(NBRenderEncoder *n){[n setFragmentTexture:t atTextureIndex:ti samplerState:s atSamplerIndex:si];}];
}
- (NSUInteger)tileWidth {return 0;}
- (NSUInteger)tileHeight {return 0;}
- (void)setTileTexture:(id<MTLTexture>)t atIndex:(NSUInteger)i {(void)t;(void)i;if(coordinator&&subPass)coordinator->failSubPass(subPass,"tile shaders are not supported");[_commandBuffer refuse:@"tile shaders are not supported"];}
- (void)setTileBytes:(const void *)p length:(NSUInteger)n atIndex:(NSUInteger)i {(void)p;(void)n;(void)i;if(coordinator&&subPass)coordinator->failSubPass(subPass,"tile shaders are not supported");[_commandBuffer refuse:@"tile shaders are not supported"];}
- (void)dispatchThreadsPerTile:(MTLSize)size {(void)size;if(coordinator&&subPass)coordinator->failSubPass(subPass,"tile shaders are not supported");[_commandBuffer refuse:@"tile shaders are not supported"];}
- (void)dispatchThreadsPerTile:(MTLSize)size inRegion:(MTLRegion)region {(void)size;(void)region;if(coordinator&&subPass)coordinator->failSubPass(subPass,"tile shaders are not supported");[_commandBuffer refuse:@"tile shaders are not supported"];}
- (void)setStencilReferenceValue:(uint32_t)v {[self recordOp:^(NBRenderEncoder *n){[n setStencilReferenceValue:v];}];}
- (void)setStencilFrontReferenceValue:(uint32_t)f backReferenceValue:(uint32_t)b {
 [self recordOp:^(NBRenderEncoder *n){[n setStencilFrontReferenceValue:f backReferenceValue:b];}];
}
- (void)setBlendColorRed:(float)r green:(float)g blue:(float)b alpha:(float)a {
 [self recordOp:^(NBRenderEncoder *n){[n setBlendColorRed:r green:g blue:b alpha:a];}];
}
- (void)drawPrimitives:(MTLPrimitiveType)t vertexStart:(NSUInteger)s vertexCount:(NSUInteger)cnt instanceCount:(NSUInteger)inst baseInstance:(NSUInteger)bi {
 [self recordOp:^(NBRenderEncoder *n){[n drawPrimitives:t vertexStart:s vertexCount:cnt instanceCount:inst baseInstance:bi];}];
}
- (void)drawPrimitives:(MTLPrimitiveType)t vertexStart:(NSUInteger)s vertexCount:(NSUInteger)cnt instanceCount:(NSUInteger)inst {
 [self recordOp:^(NBRenderEncoder *n){[n drawPrimitives:t vertexStart:s vertexCount:cnt instanceCount:inst];}];
}
- (void)drawPrimitives:(MTLPrimitiveType)t vertexStart:(NSUInteger)s vertexCount:(NSUInteger)cnt {
 [self recordOp:^(NBRenderEncoder *n){[n drawPrimitives:t vertexStart:s vertexCount:cnt];}];
}
- (void)drawIndexedPrimitives:(MTLPrimitiveType)t indexCount:(NSUInteger)cnt indexType:(MTLIndexType)k indexBuffer:(id<MTLBuffer>)b indexBufferOffset:(NSUInteger)o
                instanceCount:(NSUInteger)inst baseVertex:(NSInteger)bv baseInstance:(NSUInteger)bi {
 [self recordOp:^(NBRenderEncoder *n){[n drawIndexedPrimitives:t indexCount:cnt indexType:k indexBuffer:b indexBufferOffset:o instanceCount:inst baseVertex:bv baseInstance:bi];}];
}
- (void)drawIndexedPrimitives:(MTLPrimitiveType)t indexCount:(NSUInteger)cnt indexType:(MTLIndexType)k indexBuffer:(id<MTLBuffer>)b indexBufferOffset:(NSUInteger)o
                instanceCount:(NSUInteger)inst {
 [self recordOp:^(NBRenderEncoder *n){[n drawIndexedPrimitives:t indexCount:cnt indexType:k indexBuffer:b indexBufferOffset:o instanceCount:inst];}];
}
- (void)drawIndexedPrimitives:(MTLPrimitiveType)t indexCount:(NSUInteger)cnt indexType:(MTLIndexType)k indexBuffer:(id<MTLBuffer>)b indexBufferOffset:(NSUInteger)o {
 [self recordOp:^(NBRenderEncoder *n){[n drawIndexedPrimitives:t indexCount:cnt indexType:k indexBuffer:b indexBufferOffset:o];}];
}
- (void)drawPrimitives:(MTLPrimitiveType)t indirectBuffer:(id<MTLBuffer>)b indirectBufferOffset:(NSUInteger)o {
 [self recordOp:^(NBRenderEncoder *n){[n drawPrimitives:t indirectBuffer:b indirectBufferOffset:o];}];
}
- (void)drawIndexedPrimitives:(MTLPrimitiveType)t indexType:(MTLIndexType)k indexBuffer:(id<MTLBuffer>)ib indexBufferOffset:(NSUInteger)io
               indirectBuffer:(id<MTLBuffer>)b indirectBufferOffset:(NSUInteger)o {
 [self recordOp:^(NBRenderEncoder *n){[n drawIndexedPrimitives:t indexType:k indexBuffer:ib indexBufferOffset:io indirectBuffer:b indirectBufferOffset:o];}];
}
- (void)useResource:(id<MTLResource>)r usage:(MTLResourceUsage)u stages:(MTLRenderStages)s {[self recordOp:^(NBRenderEncoder *n){[n useResource:r usage:u stages:s];}];}
- (void)useResource:(id<MTLResource>)r usage:(MTLResourceUsage)u {[self recordOp:^(NBRenderEncoder *n){[n useResource:r usage:u];}];}
- (void)useResources:(const id<MTLResource> __unsafe_unretained [])r count:(NSUInteger)cnt usage:(MTLResourceUsage)u stages:(MTLRenderStages)s {
 NSMutableArray *res=[NSMutableArray arrayWithCapacity:cnt];
 for(NSUInteger k=0;k<cnt;k++)if(r[k])[res addObject:r[k]];
 [self recordOp:^(NBRenderEncoder *n){for(id<MTLResource> item in res)[n useResource:item usage:u stages:s];}];
}
- (void)useResources:(const id<MTLResource> __unsafe_unretained [])r count:(NSUInteger)cnt usage:(MTLResourceUsage)u {
 NSMutableArray *res=[NSMutableArray arrayWithCapacity:cnt];
 for(NSUInteger k=0;k<cnt;k++)if(r[k])[res addObject:r[k]];
 [self recordOp:^(NBRenderEncoder *n){for(id<MTLResource> item in res)[n useResource:item usage:u];}];
}
- (void)useHeap:(id<MTLHeap>)h stages:(MTLRenderStages)s {[self recordOp:^(NBRenderEncoder *n){[n useHeap:h stages:s];}];}
- (void)useHeap:(id<MTLHeap>)h {[self recordOp:^(NBRenderEncoder *n){[n useHeap:h];}];}
- (void)useHeaps:(const id<MTLHeap> __unsafe_unretained [])h count:(NSUInteger)cnt stages:(MTLRenderStages)s {
 NSMutableArray *heaps=[NSMutableArray arrayWithCapacity:cnt];
 for(NSUInteger k=0;k<cnt;k++)if(h[k])[heaps addObject:h[k]];
 [self recordOp:^(NBRenderEncoder *n){for(id<MTLHeap> item in heaps)[n useHeap:item stages:s];}];
}
- (void)useHeaps:(const id<MTLHeap> __unsafe_unretained [])h count:(NSUInteger)cnt {
 NSMutableArray *heaps=[NSMutableArray arrayWithCapacity:cnt];
 for(NSUInteger k=0;k<cnt;k++)if(h[k])[heaps addObject:h[k]];
 [self recordOp:^(NBRenderEncoder *n){for(id<MTLHeap> item in heaps)[n useHeap:item];}];
}
- (void)memoryBarrierWithScope:(MTLBarrierScope)scope afterStages:(MTLRenderStages)after beforeStages:(MTLRenderStages)before {
 [self recordOp:^(NBRenderEncoder *n){[n memoryBarrierWithScope:scope afterStages:after beforeStages:before];}];
}
- (void)memoryBarrierWithResources:(const id<MTLResource> __unsafe_unretained [])r count:(NSUInteger)cnt afterStages:(MTLRenderStages)after beforeStages:(MTLRenderStages)before {
 NSMutableArray *res=[NSMutableArray arrayWithCapacity:cnt];
 for(NSUInteger k=0;k<cnt;k++)if(r[k])[res addObject:r[k]];
 [self recordOp:^(NBRenderEncoder *n){
  if(!res.count)return;
  std::vector<id<MTLResource> __unsafe_unretained> raw;raw.reserve(res.count);
  for(id<MTLResource> item in res)raw.push_back(item);
  [n memoryBarrierWithResources:raw.data() count:raw.size() afterStages:after beforeStages:before];
 }];
}
- (void)updateFence:(id<MTLFence>)fence afterStages:(MTLRenderStages)stages {
 [self recordOp:^(NBRenderEncoder *n){[n updateFence:fence afterStages:stages];}];
}
- (void)waitForFence:(id<MTLFence>)fence beforeStages:(MTLRenderStages)stages {
 [self recordOp:^(NBRenderEncoder *n){[n waitForFence:fence beforeStages:stages];}];
}
@end

@interface NBParallelRenderEncoder : NBObject <MTLParallelRenderCommandEncoder> {
@public
 std::shared_ptr<p1596::ParallelRenderCoordinator> coordinator;
 std::shared_ptr<NBParallelReplaySlot> replaySlot;
}
@property(nonatomic,strong) NBCommandBuffer *commandBuffer;
@property(nonatomic,strong) MTLRenderPassDescriptor *passDescriptor;
@end

@implementation NBParallelRenderEncoder
- (instancetype)init {
 if((self=[super init])){
  coordinator=std::make_shared<p1596::ParallelRenderCoordinator>();
  replaySlot=std::make_shared<NBParallelReplaySlot>();
 }
 return self;
}
- (void)dealloc {
 if(coordinator && !coordinator->isEnded())
  [_commandBuffer refuse:@"parallelRenderCommandEncoder deallocated before endEncoding"];
}
- (id<MTLDevice>)device {return [super device];}
- (uint64_t)globalTraceObjectID {return (uint64_t)(uintptr_t)self;}
- (void)insertDebugSignpost:(NSString *)s {(void)s;}
- (void)pushDebugGroup:(NSString *)s {(void)s;}
- (void)popDebugGroup {}
- (nullable id<MTLRenderCommandEncoder>)renderCommandEncoder {
 std::string err;
 auto sub=coordinator->createSubPass(&err);
 if(!sub){[_commandBuffer refuse:[NSString stringWithUTF8String:err.c_str()]];return nil;}
 NBParallelSubRenderEncoder *enc=[NBParallelSubRenderEncoder new];
 enc.commandBuffer=_commandBuffer;
 enc->coordinator=coordinator;
 enc->subPass=std::move(sub);
 enc->replaySlot=replaySlot;
 return (id<MTLRenderCommandEncoder>)enc;
}
- (void)setColorStoreAction:(MTLStoreAction)storeAction atIndex:(NSUInteger)index {
 std::string err;
 if(!coordinator->setColorStoreAction(index,storeAction,&err))
  [_commandBuffer refuse:[NSString stringWithUTF8String:err.c_str()]];
}
- (void)setDepthStoreAction:(MTLStoreAction)storeAction {
 std::string err;
 if(!coordinator->setDepthStoreAction(storeAction,&err))
  [_commandBuffer refuse:[NSString stringWithUTF8String:err.c_str()]];
}
- (void)setStencilStoreAction:(MTLStoreAction)storeAction {
 std::string err;
 if(!coordinator->setStencilStoreAction(storeAction,&err))
  [_commandBuffer refuse:[NSString stringWithUTF8String:err.c_str()]];
}
- (void)setColorStoreActionOptions:(MTLStoreActionOptions)options atIndex:(NSUInteger)index {
 (void)index;
 if(options){coordinator->failCoordinator("parallelRenderCommandEncoder: store action options not supported");[_commandBuffer refuse:@"store action options"];}
}
- (void)setDepthStoreActionOptions:(MTLStoreActionOptions)options {
 if(options){coordinator->failCoordinator("parallelRenderCommandEncoder: store action options not supported");[_commandBuffer refuse:@"store action options"];}
}
- (void)setStencilStoreActionOptions:(MTLStoreActionOptions)options {
 if(options){coordinator->failCoordinator("parallelRenderCommandEncoder: store action options not supported");[_commandBuffer refuse:@"store action options"];}
}
- (void)endEncoding {
 std::string err;
 const bool ok=coordinator->finalizeAndReplay(
  [&](const p1596::ParallelRenderCoordinator::StoreOverrides &ov)->bool {
   MTLRenderPassDescriptor *finalDesc=[_passDescriptor copy];
   for(size_t i=0;i<p1596::ParallelRenderCoordinator::kMaxColorAttachments;i++)
    if(ov.color[i].has_value())finalDesc.colorAttachments[i].storeAction=(MTLStoreAction)*ov.color[i];
   if(ov.depth.has_value())finalDesc.depthAttachment.storeAction=(MTLStoreAction)*ov.depth;
   if(ov.stencil.has_value())finalDesc.stencilAttachment.storeAction=(MTLStoreAction)*ov.stencil;
   id<MTLRenderCommandEncoder> native=[_commandBuffer renderCommandEncoderWithDescriptor:finalDesc];
   if(!native || ![(id)native isKindOfClass:[NBRenderEncoder class]])return false;
   replaySlot->native=(NBRenderEncoder *)native;
   return true;
  },
   [&](){return [replaySlot->native beginParallelChild];},
  [&](){
   NBRenderEncoder *n=replaySlot->native;
   replaySlot->native=nil;
   if(n)[n endEncoding];
  },
  &err);
 replaySlot->native=nil;
 if(!ok && !err.empty())[_commandBuffer refuse:[NSString stringWithUTF8String:err.c_str()]];
}
@end

@interface NBBlitEncoder : NBEncoder
@end
@implementation NBBlitEncoder
// The arguments are passed as a plain array: an NSArray literal raises on a nil element, and a nil resource (a refused allocation) must fail the
// command buffer like any invalid argument, not abort the host process.
#define NB_OBJECTS(...) ((__unsafe_unretained id[]){__VA_ARGS__})
- (bool)buffers:(__unsafe_unretained id *)objects count:(size_t)count {
 for(size_t i=0;i<count;i++)if(![objects[i] isKindOfClass:[NBBuffer class]]){[self.commandBuffer refuse:@"missing or foreign blit buffer"];return false;}
 for(size_t i=0;i<count;i++)[self.commandBuffer.resourceOwners addObject:objects[i]];
 return true;
}
- (bool)textures:(__unsafe_unretained id *)objects count:(size_t)count {
 for(size_t i=0;i<count;i++) {
  id o=objects[i];
  if(![o isKindOfClass:[NBTexture class]]){[self.commandBuffer refuse:@"missing or foreign blit texture"];return false;}
  [self.commandBuffer.resourceOwners addObject:o];
  if([(NBTexture *)o surface])[self.commandBuffer.surfaces addObject:o];
 }
 return true;
}
- (void)copyFromBuffer:(id<MTLBuffer>)s sourceOffset:(NSUInteger)so toBuffer:(id<MTLBuffer>)d destinationOffset:(NSUInteger)dO size:(NSUInteger)n {
 if(![self buffers:NB_OBJECTS(s,d) count:2])return;
 [self check:nmb_blit_copy_buffer(self.handle,[(NBBuffer *)s handle],so,[(NBBuffer *)d handle],dO,n) what:"copyFromBuffer:toBuffer:"];
}
- (void)fillBuffer:(id<MTLBuffer>)b range:(NSRange)r value:(uint8_t)v {
 if(![self buffers:NB_OBJECTS(b) count:1])return;
 [self check:nmb_blit_fill_buffer(self.handle,[(NBBuffer *)b handle],r.location,r.location+r.length,v) what:"fillBuffer"];
}
- (void)copyFromTexture:(id<MTLTexture>)s sourceSlice:(NSUInteger)ss sourceLevel:(NSUInteger)sl sourceOrigin:(MTLOrigin)so sourceSize:(MTLSize)z
              toTexture:(id<MTLTexture>)d destinationSlice:(NSUInteger)ds destinationLevel:(NSUInteger)dl destinationOrigin:(MTLOrigin)dO {
 if(![self textures:NB_OBJECTS(s,d) count:2])return;
 const uint64_t a[3]={so.x,so.y,so.z},size[3]={z.width,z.height,z.depth},b[3]={dO.x,dO.y,dO.z};
 [self check:nmb_blit_copy_texture(self.handle,[(NBTexture *)s handle],ss,sl,a,size,[(NBTexture *)d handle],ds,dl,b) what:"copyFromTexture:toTexture:"];
}
- (void)copyFromTexture:(id<MTLTexture>)s toTexture:(id<MTLTexture>)d {
 if(![self textures:NB_OBJECTS(s,d) count:2])return;
 const NSUInteger levels=MIN(s.mipmapLevelCount,d.mipmapLevelCount),slices=MIN(s.arrayLength,d.arrayLength);
 for(NSUInteger slice=0;slice<slices;slice++)for(NSUInteger level=0;level<levels;level++) {
  MTLSize size=MTLSizeMake(MAX(s.width>>level,(NSUInteger)1),MAX(s.height>>level,(NSUInteger)1),MAX(s.depth>>level,(NSUInteger)1));
  [self copyFromTexture:s sourceSlice:slice sourceLevel:level sourceOrigin:MTLOriginMake(0,0,0) sourceSize:size toTexture:d destinationSlice:slice
       destinationLevel:level destinationOrigin:MTLOriginMake(0,0,0)];
 }
}
- (void)copyFromBuffer:(id<MTLBuffer>)s sourceOffset:(NSUInteger)o sourceBytesPerRow:(NSUInteger)row sourceBytesPerImage:(NSUInteger)image
            sourceSize:(MTLSize)z toTexture:(id<MTLTexture>)d destinationSlice:(NSUInteger)slice destinationLevel:(NSUInteger)level
     destinationOrigin:(MTLOrigin)dO {
 if(![self buffers:NB_OBJECTS(s) count:1] || ![self textures:NB_OBJECTS(d) count:1])return;
 const uint64_t size[3]={z.width,z.height,z.depth},b[3]={dO.x,dO.y,dO.z};
 [self check:nmb_blit_buffer_to_texture(self.handle,[(NBBuffer *)s handle],o,row,image,size,[(NBTexture *)d handle],slice,level,b) what:"copyFromBuffer:toTexture:"];
}
- (void)copyFromTexture:(id<MTLTexture>)s sourceSlice:(NSUInteger)slice sourceLevel:(NSUInteger)level sourceOrigin:(MTLOrigin)so sourceSize:(MTLSize)z
               toBuffer:(id<MTLBuffer>)d destinationOffset:(NSUInteger)o destinationBytesPerRow:(NSUInteger)row destinationBytesPerImage:(NSUInteger)image {
 if(![self textures:NB_OBJECTS(s) count:1] || ![self buffers:NB_OBJECTS(d) count:1])return;
 const uint64_t a[3]={so.x,so.y,so.z},size[3]={z.width,z.height,z.depth};
 [self check:nmb_blit_texture_to_buffer(self.handle,[(NBTexture *)s handle],slice,level,a,size,[(NBBuffer *)d handle],o,row,image) what:"copyFromTexture:toBuffer:"];
}
- (void)copyFromBuffer:(id<MTLBuffer>)s sourceOffset:(NSUInteger)o sourceBytesPerRow:(NSUInteger)row sourceBytesPerImage:(NSUInteger)image
            sourceSize:(MTLSize)z toTexture:(id<MTLTexture>)d destinationSlice:(NSUInteger)slice destinationLevel:(NSUInteger)level
     destinationOrigin:(MTLOrigin)dO options:(MTLBlitOption)options {
 if(![self buffers:NB_OBJECTS(s) count:1] || ![self textures:NB_OBJECTS(d) count:1])return;
 const uint64_t size[3]={z.width,z.height,z.depth},b[3]={dO.x,dO.y,dO.z};
 [self check:nmb_blit_buffer_to_texture_options(self.handle,[(NBBuffer *)s handle],o,row,image,size,[(NBTexture *)d handle],slice,level,b,options)
        what:"copyFromBuffer:toTexture:options:"];
}
- (void)copyFromTexture:(id<MTLTexture>)s sourceSlice:(NSUInteger)slice sourceLevel:(NSUInteger)level sourceOrigin:(MTLOrigin)so sourceSize:(MTLSize)z
               toBuffer:(id<MTLBuffer>)d destinationOffset:(NSUInteger)o destinationBytesPerRow:(NSUInteger)row destinationBytesPerImage:(NSUInteger)image
                options:(MTLBlitOption)options {
 if(![self textures:NB_OBJECTS(s) count:1] || ![self buffers:NB_OBJECTS(d) count:1])return;
 const uint64_t a[3]={so.x,so.y,so.z},size[3]={z.width,z.height,z.depth};
 [self check:nmb_blit_texture_to_buffer_options(self.handle,[(NBTexture *)s handle],slice,level,a,size,[(NBBuffer *)d handle],o,row,image,options)
        what:"copyFromTexture:toBuffer:options:"];
}
// Whole levels of whole slices, as copyFromTexture:toTexture: copies them.
- (void)copyFromTexture:(id<MTLTexture>)s sourceSlice:(NSUInteger)ss sourceLevel:(NSUInteger)sl toTexture:(id<MTLTexture>)d
       destinationSlice:(NSUInteger)ds destinationLevel:(NSUInteger)dl sliceCount:(NSUInteger)slices levelCount:(NSUInteger)levels {
 if(![self textures:NB_OBJECTS(s,d) count:2])return;
 for(NSUInteger slice=0;slice<slices;slice++)for(NSUInteger level=0;level<levels;level++) {
  const NSUInteger l=sl+level;
  MTLSize size=MTLSizeMake(MAX(s.width>>l,(NSUInteger)1),MAX(s.height>>l,(NSUInteger)1),
                           s.textureType==MTLTextureType3D?MAX(s.depth>>l,(NSUInteger)1):1);
  [self copyFromTexture:s sourceSlice:ss+slice sourceLevel:l sourceOrigin:MTLOriginMake(0,0,0) sourceSize:size toTexture:d
       destinationSlice:ds+slice destinationLevel:dl+level destinationOrigin:MTLOriginMake(0,0,0)];
 }
}
// Hints about the layout of a texture's contents: this runtime keeps one layout, so the contents are as they were.
- (void)optimizeContentsForGPUAccess:(id<MTLTexture>)t {(void)t;}
- (void)optimizeContentsForGPUAccess:(id<MTLTexture>)t slice:(NSUInteger)s level:(NSUInteger)l {(void)t;(void)s;(void)l;}
- (void)optimizeContentsForCPUAccess:(id<MTLTexture>)t {(void)t;}
- (void)optimizeContentsForCPUAccess:(id<MTLTexture>)t slice:(NSUInteger)s level:(NSUInteger)l {(void)t;(void)s;(void)l;}
- (void)generateMipmapsForTexture:(id<MTLTexture>)t {
 if(![self textures:NB_OBJECTS(t) count:1])return;
 [self check:nmb_blit_generate_mipmaps(self.handle,[(NBTexture *)t handle]) what:"generateMipmapsForTexture"];
}
- (void)synchronizeResource:(id<MTLResource>)r {(void)r;}
@end

static void completed(void *context);
static void scheduled(void *context);
// Early completed handlers. The render server starts its next frame from the completed handler of the previous one, so a frame's encoding
// waited for the GPU of the frame before it (interval = GPU time + encode time). The handlers of the server's own render buffers run at submission
// instead; the swap offered by them is held back by the scanout client until the GPU finished everything committed before the offer
// (NBWaitInFlight), and waitUntilCompleted, the resource waits and the real completion work (surface flushes, release) are unchanged.
static bool earlyOn() {return false;}   // reverted: with the handlers early the blur passes read frames that were not finished (i343, i344)
static bool onRenderServerThread() {
 char name[32]={};pthread_getname_np(pthread_self(),name,sizeof name);
 return !strncmp(name,"com.apple.coreanimation",23);
}
extern "C" void NBWaitInFlight(uint64_t beforeUs);
@implementation NBCommandBuffer
- (instancetype)init {
 if((self=[super init])){_scheduledHandlers=[NSMutableArray array];_completedHandlers=[NSMutableArray array];_surfaces=[NSMutableSet set];_resourceOwners=[NSMutableSet set];_handlers=dispatch_group_create();_schedulingHandlers=dispatch_group_create();}
 if(self){createdUs=nowUs();createCpu=threadCpuUs();createTid=threadIdLow();earlyEligible=onRenderServerThread();sampleWindowOpen();}
 return self;
}
- (void)dealloc {
 if(_p1576Id){char line[192];snprintf(line,sizeof(line),"p1576-vt-queue: pid=%d queue=%u buffer=%u event=buffer_release committed=%u age_us=%llu",getpid(),_queue.p1576Id,_p1576Id,(unsigned)self.committed,(unsigned long long)(nowUs()-createdUs));p1575NativeRow(line);}
 if(orderTicket)_queue->order->abandon(orderTicket);
 if(_s9UserDictionary) s9P11Trace("command-dealloc",self,_handle,_s9UserDictionary,false);
 prideCommand("command_release",PrideBucket::Release,self);
 nmb_command_buffer_release(_handle);
}
- (NSMutableDictionary *)userDictionary {
 if(!s9P1UserDictionaryOn()) {
  // Preserve the pre-P1 absent-selector failure for a clean control run.
  [self doesNotRecognizeSelector:_cmd];
  return nil;
 }
 gP1UserDictReads++;
 prideCommand("dict_enter",PrideBucket::Dict,self);
 NSMutableDictionary *tracedReturn=nil;
 if(s9P11TraceOn())s9P11Trace("userdict-enter",self,_handle,_s9UserDictionary,true);
 @synchronized(self) {
  if(!_s9UserDictionary) {
   _s9UserDictionary=[NSMutableDictionary new];
   const uint64_t made=++gP1UserDictMade;
   if(made==1 || made==100 || made==1000)
    NBSAY(@"native-metal: P1 userDictionary SPI: created=%llu reads=%llu (profile enabled)",
     (unsigned long long)made,(unsigned long long)gP1UserDictReads.load());
  }
  if(s9P1560On()){
   const unsigned serial=++gP1560DictLogs;
   if(serial<=12)NBSAY(@"p1560-metal-dict: read=%u class=%s entries=%lu committed=%d tid=%u scope=existing_spi_not_mps_fix",
    serial,object_getClassName(_s9UserDictionary),(unsigned long)_s9UserDictionary.count,self.committed?1:0,threadIdLow());
  }
  if(s9P12On()) {
   ++p12Reads;
   const uint64_t serial=++gP12Logged;
   if(serial<=48 || (!s9P1562PosterOn() && serial%256==0)) {
    const uint64_t age=nowUs()-createdUs;
    NBSAY(@"native-metal-p12: get=%u age_us=%llu entries=%lu committed=%d queue=%p command=%p native=%p tid=%u global=%llu",
      p12Reads,(unsigned long long)age,(unsigned long)_s9UserDictionary.count,
      self.committed?1:0,(__bridge void *)_queue,(__bridge void *)self,(void *)_handle,
      threadIdLow(),(unsigned long long)serial);
   }
  }
  if(s9P1MPSOn() && ++p1MPSReads==2 && (!s9P1562PosterOn() || ++gP1562ShapeRows<=8)) {
   /* One bounded diagnostic per command buffer, after MPS stores an item. */
   unsigned reported=0;
   for(id key in _s9UserDictionary) {
    id value=[_s9UserDictionary objectForKey:key];
    NBSAY(@"native-metal-p1mps: command=%p read=%u entries=%lu item=%u key_class=%s value_class=%s committed=%d tid=%u",
      (__bridge void *)self,p1MPSReads,(unsigned long)_s9UserDictionary.count,reported,
      key?object_getClassName(key):"nil",value?object_getClassName(value):"nil",
      self.committed?1:0,threadIdLow());
    if(++reported>=3)break;
   }
   if(reported==0)NBSAY(@"native-metal-p1mps: command=%p read=%u EMPTY after second getter",(__bridge void *)self,p1MPSReads);
  }
  if(s9P11TraceOn())s9P11Trace("userdict-return",self,_handle,_s9UserDictionary,false);
  if(!pridePending(PrideBucket::Dict))return _s9UserDictionary;
  tracedReturn=_s9UserDictionary;
 }
 prideCommand("dict_return",PrideBucket::Dict,self,tracedReturn!=nil);
 return tracedReturn;
}
- (id<MTLDevice>)device {return [super device];}
- (id<MTLCommandQueue>)commandQueue {return (id<MTLCommandQueue>)_queue;}
- (BOOL)retainedReferences {return YES;}
// No shader logging and no encoder execution status are kept: Metal's answers where neither was asked for.
- (MTLCommandBufferErrorOption)errorOptions {return MTLCommandBufferErrorOptionNone;}
- (id<MTLLogContainer>)logs {return (id<MTLLogContainer>)@[];}
// Protected content is not supported (the runtime's AppleOnlyCall::SetProtectionOptions takes Metal's default only): any other option fails
// the command buffer.
- (uint64_t)protectionOptions {return 0;}
- (void)setProtectionOptions:(uint64_t)options {if(options)[self refuse:[NSString stringWithFormat:@"protection options 0x%llx",options]];}
- (void)refuse:(NSString *)what {
 if(!self.encodeFailure){self.encodeFailure=what;NBLOG(@"native-metal: command buffer refused: %@",what);}
}
- (MTLCommandBufferStatus)status {
 if(self.failedLocally)return MTLCommandBufferStatusError;
 const auto native=(MTLCommandBufferStatus)nmb_command_buffer_status(_handle);
 if(native!=MTLCommandBufferStatusNotEnqueued)return native;
 if(self.committed)return MTLCommandBufferStatusCommitted;
 if(orderTicket && _queue->order->status(orderTicket)==NBCommandOrder::State::Enqueued)
  return MTLCommandBufferStatusEnqueued;
 return native;
}
- (NSError *)error {
 if(self.failedLocally)return nbError(self.encodeFailure);
 if(self.status!=MTLCommandBufferStatusError)return nil;
 char text[512]={};nmb_command_buffer_error(_handle,text,sizeof text);
 return nbError([NSString stringWithUTF8String:text]);
}
// Debug groups and cache hints name work for tools and the driver's caches; they change nothing the GPU computes here.
- (void)pushDebugGroup:(NSString *)name {(void)name;}
- (void)popDebugGroup {}
- (void)encodeCacheHintTag:(uint64_t)tag resourceGroups:(const id __unsafe_unretained [])groups count:(NSUInteger)count {(void)tag;(void)groups;(void)count;}
- (void)encodeCacheHintFinalize:(uint64_t)tag resourceGroups:(const id __unsafe_unretained [])groups count:(NSUInteger)count {(void)tag;(void)groups;(void)count;}
// The kernel driver's own submission times are not recorded: 0 is Metal's answer where they are unavailable.
- (CFTimeInterval)kernelStartTime {return 0;}
- (CFTimeInterval)kernelEndTime {return 0;}
- (BOOL)commitAndWaitUntilSubmitted {
 [(id<MTLCommandBuffer>)self commit];
 if(self.failedLocally || _queue->order->wait(orderTicket,NBCommandOrder::Wait::Handoff)!=NBCommandOrder::WaitResult::Observed)return NO;
 [self waitUntilScheduled];
 const auto observed=self.status;
 return observed==MTLCommandBufferStatusScheduled || observed==MTLCommandBufferStatusCompleted;
}
- (CFTimeInterval)GPUStartTime {return nmb_command_buffer_gpu_time(_handle,false);}
- (CFTimeInterval)GPUEndTime {return nmb_command_buffer_gpu_time(_handle,true);}
- (id)encoder:(NBEncoder *)encoder handle:(NmbEncoder *)handle what:(NSString *)what {
 if(self.committed){[self refuse:[what stringByAppendingString:@" after commit"]];return nil;}
 /* A refused encoder is still an object: its calls fail on the null handle and the buffer completes with an error. RenderBox caches the
  * encoder's IMPs with methodForSelector:, and on nil it called address 0 (i568: WidgetRenderer_Default crashed eight launches running, then
  * hit its open cap and lost the device). */
 if(!handle){[self refuse:[NSString stringWithFormat:@"%@: %@",what,lastError()]];encoder.commandBuffer=self;return encoder;}
 encoder.handle=handle;encoder.commandBuffer=self;return encoder;
}
- (id<MTLComputeCommandEncoder>)computeCommandEncoder {
 return [self encoder:[NBComputeEncoder new] handle:self.committed?nullptr:nmb_compute_encoder_new(_handle) what:@"computeCommandEncoder"];
}
- (id<MTLComputeCommandEncoder>)computeCommandEncoderWithDispatchType:(MTLDispatchType)type {
 if(type!=MTLDispatchTypeSerial){[self refuse:@"concurrent compute dispatch"];return nil;}
 return [self computeCommandEncoder];
}
// Encoder descriptors: their only content here would be counter sample buffers, which this device does not offer (counterSets is empty).
- (id<MTLBlitCommandEncoder>)blitCommandEncoderWithDescriptor:(MTLBlitPassDescriptor *)d {
 for(NSUInteger i=0;i<4;i++)if(d.sampleBufferAttachments[i].sampleBuffer){[self refuse:@"counter sample buffers"];break;}
 return [self blitCommandEncoder];
}
- (id<MTLComputeCommandEncoder>)computeCommandEncoderWithDescriptor:(MTLComputePassDescriptor *)d {
 for(NSUInteger i=0;i<4;i++)if(d.sampleBufferAttachments[i].sampleBuffer){[self refuse:@"counter sample buffers"];break;}
 return [self computeCommandEncoderWithDispatchType:d.dispatchType];
}
- (id<MTLBlitCommandEncoder>)blitCommandEncoder {
 gBlits++;encodedWork.blits++;
 return [self encoder:[NBBlitEncoder new] handle:self.committed?nullptr:nmb_blit_encoder_new(_handle) what:@"blitCommandEncoder"];
}
- (id<MTLRenderCommandEncoder>)renderCommandEncoderWithDescriptor:(MTLRenderPassDescriptor *)d {
 NmbRenderPassDescriptor pass={};
 {
  id<MTLTexture> first=d.colorAttachments[0].texture;
  if(first) {
   const uint64_t pixels=(uint64_t)first.width*first.height;
   gPasses++;gPassPixels+=pixels;encodedWork.passes++;encodedWork.pixels+=pixels;
   uint64_t seen=gBiggestPass.load();while(pixels>seen && !gBiggestPass.compare_exchange_weak(seen,pixels)){}
   if(pixels>=2000000)gFullScreenPasses++;
  }
 }
 auto attachment=[&](MTLRenderPassAttachmentDescriptor *a,NmbPassAttachment &out)->bool {
  if(!a.texture)return true;
  if(![(id)a.texture isKindOfClass:[NBTexture class]]){prideBind(self,nil,4,0,1);return false;}
  NBTexture *texture=(NBTexture *)a.texture;if(texture.surface)[_surfaces addObject:texture];
  [_resourceOwners addObject:texture];
  prideBind(self,texture,4,1);
  out.texture=texture.handle;out.level=a.level;out.slice=a.slice;out.depth_plane=a.depthPlane;out.load=a.loadAction;out.store=a.storeAction;
  return true;
 };
 // The texture a resolving store action writes (VectorKit draws the map four times multisampled and resolves it into its drawable).
 auto resolve=[&](MTLRenderPassAttachmentDescriptor *a,NmbPassResolve &out)->bool {
  if(!a.texture || !a.resolveTexture)return true;
  if(![(id)a.resolveTexture isKindOfClass:[NBTexture class]]){prideBind(self,nil,5,0,1);return false;}
  NBTexture *texture=(NBTexture *)a.resolveTexture;if(texture.surface)[_surfaces addObject:texture];
  [_resourceOwners addObject:texture];
  prideBind(self,texture,5,1);
  out.texture=texture.handle;out.level=a.resolveLevel;out.slice=a.resolveSlice;out.depth_plane=a.resolveDepthPlane;
  return true;
 };
 for(unsigned i=0;i<8;i++) {
  MTLRenderPassColorAttachmentDescriptor *c=d.colorAttachments[i];
  if(!attachment(c,pass.colors[i]) || !resolve(c,pass.color_resolves[i])){[self refuse:@"foreign color attachment"];return nil;}
  pass.colors[i].clear[0]=c.clearColor.red;pass.colors[i].clear[1]=c.clearColor.green;pass.colors[i].clear[2]=c.clearColor.blue;pass.colors[i].clear[3]=c.clearColor.alpha;
 }
 if(!attachment(d.depthAttachment,pass.depth) || !attachment(d.stencilAttachment,pass.stencil) ||
    !resolve(d.depthAttachment,pass.depth_resolve) || !resolve(d.stencilAttachment,pass.stencil_resolve)){[self refuse:@"foreign depth/stencil attachment"];return nil;}
 pass.depth.clear[0]=d.depthAttachment.clearDepth;pass.stencil.clear[0]=d.stencilAttachment.clearStencil;
 pass.width=d.renderTargetWidth;pass.height=d.renderTargetHeight;pass.array_length=d.renderTargetArrayLength;pass.samples=d.defaultRasterSampleCount;
 if(d.visibilityResultBuffer) {
  if(![(id)d.visibilityResultBuffer isKindOfClass:[NBBuffer class]]){[self refuse:@"foreign visibility result buffer"];return nil;}
  [_resourceOwners addObject:d.visibilityResultBuffer];
  pass.visibility=[(NBBuffer *)d.visibilityResultBuffer handle];
 }
 return [self encoder:[NBRenderEncoder new] handle:self.committed?nullptr:nmb_render_encoder_new(_handle,&pass) what:@"renderCommandEncoder"];
}
- (nullable id<MTLParallelRenderCommandEncoder>)parallelRenderCommandEncoderWithDescriptor:(MTLRenderPassDescriptor *)d {
 if(self.committed){[self refuse:@"parallelRenderCommandEncoder after commit"];return nil;}
 if(!d){[self refuse:@"parallelRenderCommandEncoder missing descriptor"];return nil;}
 auto checkTex=[](id<MTLTexture> t)->bool {
  if(!t)return true;
  if(![(id)t isKindOfClass:[NBTexture class]])return false;
  return true;
 };
 for(unsigned i=0;i<8;i++){
  MTLRenderPassColorAttachmentDescriptor *c=d.colorAttachments[i];
  if(!checkTex(c.texture) || !checkTex(c.resolveTexture)){[self refuse:@"foreign parallel color attachment"];return nil;}
 }
 if(!checkTex(d.depthAttachment.texture) || !checkTex(d.depthAttachment.resolveTexture) ||
    !checkTex(d.stencilAttachment.texture) || !checkTex(d.stencilAttachment.resolveTexture)){
  [self refuse:@"foreign parallel depth/stencil attachment"];return nil;
 }
 if(d.visibilityResultBuffer && ![(id)d.visibilityResultBuffer isKindOfClass:[NBBuffer class]]){
  [self refuse:@"foreign parallel visibility result buffer"];return nil;
 }
 NBParallelRenderEncoder *parallel=[NBParallelRenderEncoder new];
 parallel.commandBuffer=self;
 parallel.passDescriptor=[d copy];
 return parallel;
}
// PanVK (Mesa 25.0.7 pin) advertises sparseAddressSpaceSize=0 and no VK_QUEUE_SPARSE_BINDING_BIT;
// sparse textures are not supported on this device, so both nullable encoders fail honestly.
- (nullable id<MTLResourceStateCommandEncoder>)resourceStateCommandEncoder {
 [self refuse:@"resourceStateCommandEncoder: sparse textures not supported by device"];
 return nil;
}
- (nullable id<MTLResourceStateCommandEncoder>)resourceStateCommandEncoderWithDescriptor:(MTLResourceStatePassDescriptor *)d {
 for(NSUInteger i=0;i<4;i++)if(d.sampleBufferAttachments[i].sampleBuffer){[self refuse:@"counter sample buffers"];break;}
 [self refuse:@"resourceStateCommandEncoderWithDescriptor: sparse textures not supported by device"];
 return nil;
}
// PanVK Mali-G72 does not support raytracing (supportsRaytracing=NO). The nullable overload
// refuses and returns nil; the iOS 16.5 SDK nonnull descriptor overload refuses and raises
// NSInternalInconsistencyException rather than fabricating an encoder or returning nil through nonnull.
- (nullable id<MTLAccelerationStructureCommandEncoder>)accelerationStructureCommandEncoder {
 [self refuse:@"accelerationStructureCommandEncoder: raytracing not supported by device"];
 return nil;
}
- (id<MTLAccelerationStructureCommandEncoder>)accelerationStructureCommandEncoderWithDescriptor:(MTLAccelerationStructurePassDescriptor *)d {
 (void)d;
 [self refuse:@"accelerationStructureCommandEncoderWithDescriptor: raytracing not supported by device"];
 if(gMissing)gMissing("NBCommandBuffer",sel_getName(_cmd));
 [NSException raise:NSInternalInconsistencyException
             format:@"accelerationStructureCommandEncoderWithDescriptor: is not supported on device '%@' (supportsRaytracing = NO)",gName?:@"unknown"];
 __builtin_unreachable();
}
- (void)addScheduledHandler:(MTLCommandBufferHandler)block {if(block)@synchronized(self){[_scheduledHandlers addObject:[block copy]];}}
- (void)addCompletedHandler:(MTLCommandBufferHandler)block {if(block)@synchronized(self){[_completedHandlers addObject:[block copy]];}}
// A drawable (RenderBox's CAMetalLayer path) is presented once the GPU has written it: this runtime's scheduling comes before completion.
// An extended-range drawable is made what its surface says it is first (drawable_xr_to_surface).
- (void)presentDrawable:(id<MTLDrawable>)drawable {
 [self addCompletedHandler:^(id<MTLCommandBuffer> buffer){if(buffer.status==MTLCommandBufferStatusCompleted){drawable_xr_to_surface(drawable);presentForBuffer(drawable,PresentNow,0);}}];
}
- (void)presentDrawable:(id<MTLDrawable>)drawable atTime:(CFTimeInterval)time {
 [self addCompletedHandler:^(id<MTLCommandBuffer> buffer){if(buffer.status==MTLCommandBufferStatusCompleted){drawable_xr_to_surface(drawable);presentForBuffer(drawable,PresentAtTime,time);}}];
}
- (void)presentDrawable:(id<MTLDrawable>)drawable afterMinimumDuration:(CFTimeInterval)duration {
 [self addCompletedHandler:^(id<MTLCommandBuffer> buffer){if(buffer.status==MTLCommandBufferStatusCompleted){drawable_xr_to_surface(drawable);presentForBuffer(drawable,PresentAfterMinimumDuration,duration);}}];
}
- (void)enqueue {
 @synchronized(self){if(!self.committed)_queue->order->enqueue(orderTicket);}
}
- (void)event:(id<MTLEvent>)event value:(uint64_t)value signal:(bool)signal {
 if(![(id)event isKindOfClass:[NBEvent class]]){[self refuse:@"foreign event"];return;}
 if(self.committed){[self refuse:@"event encoded after commit"];return;}
 NmbEvent *handle=[(NBEvent *)event handle];
 if(!(signal?nmb_command_buffer_signal_event(_handle,handle,value):nmb_command_buffer_wait_event(_handle,handle,value)))
  [self refuse:[NSString stringWithFormat:@"%s: %@",signal?"encodeSignalEvent":"encodeWaitForEvent",lastError()]];
}
- (void)encodeSignalEvent:(id<MTLEvent>)event value:(uint64_t)value {[self event:event value:value signal:true];}
- (void)encodeWaitForEvent:(id<MTLEvent>)event value:(uint64_t)value {[self event:event value:value signal:false];}
// The runtime has submitted the work. Deliver scheduling without waiting for GPU completion.
- (void)didSchedule {
 if(!_queue->order->scheduled(orderTicket))return;
 prideCommand("scheduled",PrideBucket::Progress,self);
 {
  const uint64_t took=nowUs()-self.committedUs;
  std::lock_guard<std::mutex> lock(gCommitLock);
  CommitRecord &r=gCommitRing[self.commitIndex%32];
  if(r.index==self.commitIndex)r.scheduledUs=took;
 }
 NSArray *handlers;
 @synchronized(self){
  _schedulingDelivered=YES;handlers=[_scheduledHandlers copy];[_scheduledHandlers removeAllObjects];
 }
 void (^run)(void)=^{
  NBCommandCallback scope(self,nil);
  self->_queue->order->withCallback([&]{for(MTLCommandBufferHandler block in handlers)block((id<MTLCommandBuffer>)self);});
  dispatch_group_leave(self->_schedulingHandlers);
 };
 // Run on the runtime's scheduled-handler thread, preserving its ordering and own-wait
 // deadlock checks. The queue's completionQueue routes completed handlers only.
 run();
}
// After completion (or a refusal): invalidate the CPU's view of imported surfaces, then completed handlers, once.
- (void)finish {
 if(_s9UserDictionary) s9P11Trace("command-finish",self,_handle,_s9UserDictionary,false);
 flushSurfaces(_surfaces);
 // This marks a returned maintenance path, not a checked cache receipt or
 // publication by the app. In particular a native Error cannot imply copy-back.
 hostProgress.recordMaintenanceReturn();
 // Actual GPU completion (or a local refusal that never submitted) is the
 // release point. A retained completed command must not pin every old frame.
 prideCommand("owners_release",PrideBucket::Progress,self,1,self.failedLocally?1:0);
 [_surfaces removeAllObjects];[_resourceOwners removeAllObjects];
 @synchronized(gInFlight){[gInFlight removeObject:self];}
 NSArray *completedHandlers;
 @synchronized(self){
  // A frontend refusal or a failed submission never scheduled. Unblock its waiter without inventing a scheduled event.
  if(!_schedulingDelivered){_schedulingDelivered=YES;[_scheduledHandlers removeAllObjects];dispatch_group_leave(_schedulingHandlers);}
  completedHandlers=[_completedHandlers copy];[_completedHandlers removeAllObjects];
 }
 dispatch_queue_t queue=_queue.completionQueue;
 self.deliveringCompletionQueue=queue;
 void (^run)(void)=^{
  NBCommandCallback scope(self,queue);
  self->_queue->order->withCallback([&]{for(MTLCommandBufferHandler block in completedHandlers)block((id<MTLCommandBuffer>)self);});
  self->hostProgress.recordAppHandlersReturned();
  dispatch_group_leave(self->_handlers);
  self.deliveringCompletionQueue=nil;
 };
 if(queue)dispatch_async(queue,run);else run();
}
- (void)commit {
 if(_s9UserDictionary) s9P11Trace("command-commit",self,_handle,_s9UserDictionary,false);
 @synchronized(self){
  if(self.committed || !_queue->order->prepare(orderTicket)){NBLOG(@"native-metal: commit twice or no reservation");return;}
  self.committedUs=nowUs();
  dispatch_group_enter(_handlers);
  dispatch_group_enter(_schedulingHandlers);
  self.committed=YES;
 }
 prideCommand("commit_request",PrideBucket::Progress,self);
 if(_p1576Id){char line[192];snprintf(line,sizeof(line),"p1576-vt-queue: pid=%d queue=%u buffer=%u event=commit_request draws=%u dispatches=%u blits=%u scope=not_gpu_completion",getpid(),_queue.p1576Id,_p1576Id,encodedWork.draws,encodedWork.dispatches,encodedWork.blits);p1575NativeRow(line);}
 commitCpu=threadCpuUs();commitTid=threadIdLow();sampleWindowClose();
 {
  std::lock_guard<std::mutex> lock(gCommitLock);
  // Assign once under the same lock as publication. A concurrent commit cannot reuse this index.
  const uint32_t index=(uint32_t)(gCommits.fetch_add(1)+1);self.commitIndex=index;
  CommitRecord &r=gCommitRing[index%32];
  r={};r.index=index;r.committedUs=self.committedUs;r.ageUs=self.committedUs-createdUs;r.work=encodedWork;
 }
 if(self.commitIndex==1 && firstTime(gSaidCommit))
  NBSAY(@"native-metal: the first commit: %u render passes, %u draws, %llu thousand pixels, %u dispatches, %u blits",encodedWork.passes,
   encodedWork.draws,(unsigned long long)(encodedWork.pixels>>10),encodedWork.dispatches,encodedWork.blits);
 if(self.commitIndex==1 || self.commitIndex==100 || self.commitIndex%1000==0)sayTally(self.commitIndex);
 p141_report();
 // Retained ObjC owners cover named imports and texture views. Freeze positive
 // identities while the one encoding thread is finished and before readers can
 // see this command. The native overlap ABI is still needed for all other cases.
 for(id resource in _resourceOwners)surfaceDependencies.add(surfaceIdentityOf(resource));
 for(id texture in _surfaces)surfaceDependencies.add(surfaceIdentityOf(texture));
 surfaceDependencies.freeze();
 @synchronized(gInFlight){[gInFlight addObject:self];}
 // Only ready head work submits inline as before. A later commit returns
 // without calling Vulkan or waiting for an uncommitted reservation.
 if(!_queue->order->commit(orderTicket,[self](const NBCommandOrder::Handle&){[self submitReserved];},true)){
  [self refuse:@"queue reservation refused"];
  [self refuseSubmission:YES];
 }
}
- (void)submitReserved {
 BOOL attempted=NO;
 if(!self.encodeFailure) {
  P141Scope p141_measure(3);
  flushSurfaces(_surfaces);
  // Completion owns this reference; the runtime orders the non-owning scheduled callback before it.
  void *context=(__bridge_retained void *)self;
  if(nmb_command_buffer_on_completed(_handle,completed,context) &&
     nmb_command_buffer_on_scheduled(_handle,scheduled,context)) {
   attempted=YES;
   if(nmb_command_buffer_commit(_handle)){
    _queue->order->publishHandoff(orderTicket,true);
    prideCommand("submit_return",PrideBucket::Progress,self);[self fireEarly];return;
   }
  }
  (void)CFBridgingRelease(context);   // refused registration/commit cannot call the registered handlers
  [self refuse:[@"commit: " stringByAppendingString:lastError()]];
 }
 [self refuseSubmission:!attempted];
}
- (void)refuseSubmission:(BOOL)neverAttempted {
 // Only skip the dependency on positive evidence that native commit was
 // never called. A false bridge return can also represent a native panic.
 hostProgress.recordNativeOutcome(neverAttempted?p1596::NativeOutcome::NeverSubmitted:p1596::NativeOutcome::Error);
 hostProgress.recordMaintenanceReturn();
 self.failedLocally=YES;gCommitFailures++;
 if(_queue->order->publishHandoff(orderTicket,false))
  _queue->order->complete(orderTicket,false);
 else _queue->order->refusePrepared(orderTicket);
 prideCommand("submit_return",PrideBucket::Refusal,self,0,1);
 dispatch_async(dispatch_get_global_queue(QOS_CLASS_DEFAULT,0),^{[self finish];});
}
- (void)fireEarly {
 if(!earlyEligible || encodedWork.passes==0 || !earlyOn())return;
 NSArray *handlers;
 @synchronized(self){handlers=[_completedHandlers copy];[_completedHandlers removeAllObjects];}
 if(!handlers.count)return;
 dispatch_queue_t queue=_queue.completionQueue?:dispatch_get_global_queue(QOS_CLASS_USER_INTERACTIVE,0);
 dispatch_async(queue,^{for(MTLCommandBufferHandler block in handlers)block((id<MTLCommandBuffer>)self);});
}
- (BOOL)waitForNativeCompletion {
 if(!self.committed)return NO;
 if(self.failedLocally)return YES;
 const auto handoff=_queue->order->wait(orderTicket,NBCommandOrder::Wait::Handoff);
 if(handoff==NBCommandOrder::WaitResult::Failed)return self.failedLocally;
 if(handoff!=NBCommandOrder::WaitResult::Observed)return NO;
 return nmb_command_buffer_wait(_handle,0)==0;
}
- (void)waitUntilCompleted {
 if(!self.committed)return;
 const uint64_t began=nowUs();
 if(NBCommandCallback::conflicts(self,self.deliveringCompletionQueue?:_queue.completionQueue)
    && dispatch_group_wait(_handlers,DISPATCH_TIME_NOW)!=0)return;
 if(![self waitForNativeCompletion])return;
 const uint32_t cpuStart=threadCpuUs();
 dispatch_group_wait(_handlers,DISPATCH_TIME_FOREVER);
 {
  TraceRec rec={};rec.type=2;rec.t0=began;rec.t1=nowUs();rec.tid=threadIdLow();rec.a=(uint32_t)(uintptr_t)__builtin_return_address(0);
  rec.cpu0=cpuStart;rec.cpu1=threadCpuUs();traceNote(rec.tid);tracePush(rec);
 }
 noteWaitCaller((uint64_t)__builtin_return_address(0)&0xfffffffffull,(uint64_t)__builtin_return_address(0),nowUs()-began);
 gTimeWaitCompleted.add(began);
}
- (void)waitUntilScheduled {
 if(!self.committed)return;
 const uint64_t began=nowUs();
 if(NBCommandCallback::conflicts(self,nil)
    && dispatch_group_wait(_schedulingHandlers,DISPATCH_TIME_NOW)!=0)return;
 if(!self.failedLocally){
  const auto handoff=_queue->order->wait(orderTicket,NBCommandOrder::Wait::Handoff);
  if(handoff==NBCommandOrder::WaitResult::Observed && !nmb_command_buffer_wait_scheduled(_handle)){
   NBLOG(@"native-metal: waitUntilScheduled refused: %@",lastError());return;
  }
  if(handoff!=NBCommandOrder::WaitResult::Observed && !self.failedLocally)return;
 }
 const uint32_t cpuStart=threadCpuUs();
 dispatch_group_wait(_schedulingHandlers,DISPATCH_TIME_FOREVER);
 {
  TraceRec rec={};rec.type=3;rec.t0=began;rec.t1=nowUs();rec.tid=threadIdLow();rec.a=(uint32_t)(uintptr_t)__builtin_return_address(0);
  rec.cpu0=cpuStart;rec.cpu1=threadCpuUs();traceNote(rec.tid);tracePush(rec);
 }
 gTimeWaitScheduled.add(began);
}
@end
// The scanout client: before it copies an offered frame, the GPU work committed up to then must be done.
extern "C" void NBWaitInFlight(uint64_t beforeUs) {
 if(!earlyOn())return;
 NSArray *pending;@synchronized(gInFlight){pending=gInFlight.allObjects;}
 for(NBCommandBuffer *commandBuffer in pending)
  if(commandBuffer.committed && !commandBuffer.failedLocally && commandBuffer.committedUs<=beforeUs)[commandBuffer waitForNativeCompletion];
}
static void scheduled(void *context) {[(__bridge NBCommandBuffer *)context didSchedule];}
// The runtime's completion: the command buffer's own reference, taken at commit, is given back here.
static void completed(void *context) {
 gCompleted++;
 NBCommandBuffer *commandBuffer=(__bridge_transfer NBCommandBuffer *)context;
 const bool success=commandBuffer.status==MTLCommandBufferStatusCompleted;
 commandBuffer->hostProgress.recordNativeOutcome(success?p1596::NativeOutcome::Completed:p1596::NativeOutcome::Error);
 commandBuffer.queue->order->complete(commandBuffer->orderTicket,success);
 {
  const uint64_t took=nowUs()-commandBuffer.committedUs;
  gTimeEncodeToCommit.count++;gTimeEncodeToCommit.total+=took;
  uint64_t seen=gTimeEncodeToCommit.slowest.load();while(took>seen && !gTimeEncodeToCommit.slowest.compare_exchange_weak(seen,took)){}
  std::lock_guard<std::mutex> lock(gCommitLock);
  CommitRecord &r=gCommitRing[commandBuffer.commitIndex%32];
  if(r.index==commandBuffer.commitIndex) {
   r.callbackUs=took;
   {
    traceStartWriter();traceNote(commandBuffer->createTid);
    if(commandBuffer->commitTid!=commandBuffer->createTid)traceNote(commandBuffer->commitTid);
    TraceRec rec={};rec.type=1;rec.idx=r.index;rec.t0=commandBuffer->createdUs;rec.t1=r.committedUs;rec.t2=r.scheduledUs>=0?r.committedUs+(uint64_t)r.scheduledUs:0;
    rec.t3=r.committedUs+took;rec.a=r.work.passes;rec.b=r.work.draws;rec.c=(uint32_t)(r.work.pixels>>10);rec.d=r.work.blits;
    rec.tid=commandBuffer->createTid;rec.cpu0=commandBuffer->createCpu;rec.cpu1=commandBuffer->commitCpu;rec.tid2=commandBuffer->commitTid;
    tracePush(rec);
   }
   if(r.work.passes>0 && r.work.pixels>0) {
    FrameAttribution &a=gAttribution;
    const uint64_t interval=a.prevCommitUs?r.committedUs-a.prevCommitUs:0;
    if(interval && interval<200000) {
     FrameAttribution::Bin &b=a.bins[interval<11000?0:interval<16700?1:interval<33000?2:3];
     b.n++;b.sumI+=interval;b.sumPg+=a.prevCtcUs;b.sumEnc+=r.ageUs;b.sumKpx+=a.prevKpx;
     b.sumRes+=(int64_t)interval-(int64_t)a.prevCtcUs-(int64_t)r.ageUs;
     if(a.prevKpx>30000)b.heavy++;
    }
    a.prevCommitUs=r.committedUs;a.prevCtcUs=took;a.prevKpx=r.work.pixels>>10;
   }
  }
 }
 [commandBuffer finish];
}

@implementation NBQueue
- (instancetype)init {
 if((self=[super init])){
  order=NBCommandOrder::make([](NBCommandOrder::Task task){
   auto retained=std::make_shared<NBCommandOrder::Task>(std::move(task));
   dispatch_async(dispatch_get_global_queue(QOS_CLASS_DEFAULT,0),^{(*retained)();});
  });
 }
 return self;
}
- (void)dealloc {
 if(_p1576Id){char line[192];snprintf(line,sizeof(line),"p1576-vt-queue: pid=%d queue=%u event=release buffers=%u age_us=%llu",getpid(),_p1576Id,self.p1576Buffers,(unsigned long long)(nowUs()-_p1576Born));p1575NativeRow(line);}
 (void)prideIdentity(self,0,false,true);
 nmb_queue_release(_handle);
}
- (void)insertDebugCaptureBoundary {}   // GPU capture tools only
- (id<MTLCommandBuffer>)commandBuffer {
 unsigned trace76=_p1576Id?++p1576BufferIds:0;if(trace76>32)trace76=0;
 P1579WarmCapture capture79(_p1576Id!=0);
 uint64_t began76=trace76?nowUs():0;
 NmbCommandBuffer *handle=nmb_command_buffer_new(_handle);
 uint64_t bufferWall79=trace76?nowUs()-began76:0;
 capture79.emit(_p1576Id,"buffer");
 if(trace76){char line[192];snprintf(line,sizeof(line),"p1576-vt-queue: pid=%d queue=%u buffer=%u event=buffer_create ok=%u us=%llu",getpid(),_p1576Id,trace76,(unsigned)(handle!=nullptr),(unsigned long long)bufferWall79);p1575NativeRow(line);}
 const unsigned traceQueue=prideIdentity(self).id;
 if(!handle){
  NBLOG(@"native-metal: commandBuffer refused: %@",lastError());
  if(traceQueue){PrideMeta m={};m.q=traceQueue;m.ok=0;m.why=1;prideTrace(PrideBucket::Refusal,"command_create",m);}
  return nil;
 }
 if(_p1576Id)@synchronized(self){self.p1576Buffers++;}
 NBCommandBuffer *commandBuffer=[NBCommandBuffer new];commandBuffer.handle=handle;commandBuffer.queue=self;commandBuffer.p1576Id=trace76;
 commandBuffer->orderTicket=order->makeTicket();
 if(traceQueue && commandBuffer && (pridePending(PrideBucket::Cmd)||pridePending(PrideBucket::Dict)||
                                    pridePending(PrideBucket::Bind)||pridePending(PrideBucket::Progress))) {
  if(prideIdentity(commandBuffer,traceQueue,true).id)prideCommand("command_create",PrideBucket::Cmd,commandBuffer);
  else prideIdentityGap(2);
 }
 return (id<MTLCommandBuffer>)commandBuffer;
}
- (id<MTLCommandBuffer>)commandBufferWithUnretainedReferences {
 if(pridePending(PrideBucket::Cmd)){PrideMeta m={};m.q=prideIdentity(self).id;m.kind=1;if(m.q)prideTrace(PrideBucket::Cmd,"command_variant",m);}
 return [self commandBuffer];
}
- (void)setSubmissionQueue:(dispatch_queue_t)queue {(void)queue;}   // submission happens on the caller's thread here
// setCompletionQueue: is the property's setter.
// GPU priorities are not applied (one hardware queue): reported as not applied.
- (BOOL)setGPUPriority:(NSUInteger)priority {(void)priority;return NO;}
- (BOOL)setBackgroundGPUPriority:(NSUInteger)priority {(void)priority;return NO;}
// What a new Metal queue reports (MTLIOAccelCommandQueue: normal 1, background 3). RenderBox and Core Image read both before any frame.
- (NSUInteger)getGPUPriority {return 1;}
- (NSUInteger)getBackgroundGPUPriority {return 3;}
- (id<MTLCommandBuffer>)commandBufferWithDescriptor:(MTLCommandBufferDescriptor *)d {
 if(pridePending(PrideBucket::Cmd)){PrideMeta m={};m.q=prideIdentity(self).id;m.kind=2;if(m.q)prideTrace(PrideBucket::Cmd,"command_variant",m);}
 (void)d;return [self commandBuffer];
}
@end

// ---- the device ----
template <typename T> static T failWith(NSError **error,NSString *what,T value) {
 noteProblem([NSString stringWithFormat:@"%@: %@",what,lastError()]);
 if(error)*error=nbError([NSString stringWithFormat:@"%@: %@",what,lastError()]);
 return value;
}
// Which of QuartzCore's paths asked for a pipeline (int-153: every one was made synchronously on its render thread and no generic pipeline
// was ever asked for): its return addresses as offsets from its image header (header 0x189429000 in the 21H461 cache, so offset +
// 0x189429000 is the address in that image's disassembly), the global feature flags it ORs into every context's flags, and its
// CA_DISABLE_GENERIC_SHADERS, CA_FORCE_GENERIC_SHADERS and CA_DISABLE_PRECOMPILED_PIPELINES debug options (ca_debug_options +0x55..0x57,
// read only where dladdr places that address in QuartzCore).
static std::string quartzCoreCallers() {
 void *frames[24];const int n=backtrace(frames,24);
 std::string out="qc";char item[32];unsigned kept=0;uintptr_t header=0;
 for(int i=0;i<n && kept<8;i++) {
  Dl_info info{};
  if(!dladdr(frames[i],&info) || !info.dli_fname || !strstr(info.dli_fname,"/QuartzCore"))continue;
  header=(uintptr_t)info.dli_fbase;
  snprintf(item,sizeof item," %lx",(unsigned long)((uintptr_t)frames[i]-header));out+=item;++kept;
 }
 // The context's own flags (int-154: the draws never took the generic path, which only bit 18 of MetalContext +0x1a0 or the debug byte
 // can cause, and the debug byte was 0). MetalContext::create_pipeline_state (header +0x143000) saves its caller's x19 at fp-8, and its
 // caller MetalContext::draw keeps `this` in x19: the frame record whose return address is +0x143214 links to that frame. Read with
 // vm_read so a different stack layout reports ctx=? instead of faulting.
 if(header) {
  uintptr_t fp=(uintptr_t)__builtin_frame_address(0),ctx=0;
  for(unsigned depth=0;fp && depth<24;++depth) {
   uintptr_t record[2]={};vm_size_t got=0;
   if(vm_read_overwrite(mach_task_self(),fp,sizeof record,(vm_address_t)record,&got)!=KERN_SUCCESS || got!=sizeof record)break;
   if(record[1]-header==0x143214) {
    uintptr_t saved=0;
    if(record[0] && vm_read_overwrite(mach_task_self(),record[0]-8,sizeof saved,(vm_address_t)&saved,&got)==KERN_SUCCESS)ctx=saved;
    break;
   }
   if(record[0]<=fp)break;
   fp=record[0];
  }
  uint32_t flags[2]={};vm_size_t got=0;
  if(ctx && vm_read_overwrite(mach_task_self(),ctx+0x1a0,4,(vm_address_t)&flags[0],&got)==KERN_SUCCESS &&
     vm_read_overwrite(mach_task_self(),ctx+0xb3c,4,(vm_address_t)&flags[1],&got)==KERN_SUCCESS) {
   snprintf(item,sizeof item," ctx=%x/%x",flags[0],flags[1]);out+=item;
  } else out+=" ctx=?";
 }
 static auto global=(uint32_t (*)(void))dlsym(RTLD_DEFAULT,"CARenderGetGlobalFeatureFlags");
 snprintf(item,sizeof item," global=%x",global?global():0xffffffffu);out+=item;
 if(header) {
  const uintptr_t options=header+(0x1f491b3c5ull-0x189429000ull);
  Dl_info info{};
  if(dladdr((void *)options,&info) && info.dli_fname && strstr(info.dli_fname,"/QuartzCore") && (uintptr_t)info.dli_fbase==header) {
   const volatile uint8_t *b=(const volatile uint8_t *)options;
   snprintf(item,sizeof item," dbg=%u%u%u",b[0],b[1],b[2]);out+=item;
  } else out+=" dbg=?";
 }
 return out;
}
// What a creation cost beyond its wall time (int-156: a translation the host does in 6 ms took 665 ms on the tablet, whose single core is
// as fast): this thread's CPU time (user and system, microseconds) and the task's page faults, page-ins and context switches. A creation
// whose CPU time is near its wall time computed; one whose faults are many paid the 4 KiB fault path; one far below it waited.
struct NBCost {
 uint64_t user=0,system=0;int64_t faults=0,pageins=0,switches=0;
 static NBCost now() {
  NBCost c;thread_basic_info_data_t t{};mach_msg_type_number_t n=THREAD_BASIC_INFO_COUNT;mach_port_t self=mach_thread_self();
  if(thread_info(self,THREAD_BASIC_INFO,(thread_info_t)&t,&n)==KERN_SUCCESS) {
   c.user=(uint64_t)t.user_time.seconds*1000000+t.user_time.microseconds;c.system=(uint64_t)t.system_time.seconds*1000000+t.system_time.microseconds;
  }
  mach_port_deallocate(mach_task_self(),self);
  task_events_info_data_t e{};n=TASK_EVENTS_INFO_COUNT;
  if(task_info(mach_task_self(),TASK_EVENTS_INFO,(task_info_t)&e,&n)==KERN_SUCCESS){c.faults=e.faults;c.pageins=e.pageins;c.switches=e.csw;}
  return c;
 }
 std::string since(const NBCost &b) const {
  char text[128];snprintf(text,sizeof text," cpu=%llu sys=%llu flt=%lld pin=%lld csw=%lld",(unsigned long long)(user+system-b.user-b.system),
      (unsigned long long)(system-b.system),(long long)(faults-b.faults),(long long)(pageins-b.pageins),(long long)(switches-b.switches));
  return text;
 }
};
// One journal line of a render pipeline creation begun at `began` (microseconds), `refused` its refusal or null. The label is the
// caller's name for the pipeline (QuartzCore's: its spec's encoded name).
static void journalRenderPipeline(MTLRenderPipelineDescriptor *d,uint64_t began,const char *refused,const std::string &cost) {
 if(gJournalPath.empty())return;
 const uint64_t ended=nowUs();uint64_t tid=0;pthread_threadid_np(nullptr,&tid);
 char head[256];
 snprintf(head,sizeof head,"R t=%llu tid=%llu main=%d us=%llu ok=%d samples=%lu topo=%lu ds=%lu/%lu",(unsigned long long)((began-gJournalBegan)/1000),
     (unsigned long long)tid,pthread_main_np(),(unsigned long long)(ended-began),refused?0:1,(unsigned long)d.rasterSampleCount,
     (unsigned long)d.inputPrimitiveTopology,(unsigned long)d.depthAttachmentPixelFormat,(unsigned long)d.stencilAttachmentPixelFormat);
 std::string line=head;
 line+=cost;
 line+=" label=";line+=d.label.length?d.label.UTF8String:"-";
 for(unsigned i=0;i<8;i++) {
  MTLRenderPipelineColorAttachmentDescriptor *a=d.colorAttachments[i];if(a.pixelFormat==MTLPixelFormatInvalid)continue;
  snprintf(head,sizeof head," c%u=%lu:%lu:%d:%lu:%lu:%lu:%lu:%lu:%lu",i,(unsigned long)a.pixelFormat,(unsigned long)a.writeMask,(int)a.blendingEnabled,
      (unsigned long)a.sourceRGBBlendFactor,(unsigned long)a.destinationRGBBlendFactor,(unsigned long)a.rgbBlendOperation,(unsigned long)a.sourceAlphaBlendFactor,
      (unsigned long)a.destinationAlphaBlendFactor,(unsigned long)a.alphaBlendOperation);
  line+=head;
 }
 if(MTLVertexDescriptor *v=d.vertexDescriptor)for(unsigned i=0;i<31;i++) {
  MTLVertexAttributeDescriptor *a=v.attributes[i];if(a.format==MTLVertexFormatInvalid)continue;
  MTLVertexBufferLayoutDescriptor *l=v.layouts[a.bufferIndex<31?a.bufferIndex:0];
  snprintf(head,sizeof head," a%u=%lu:%lu:%lu:%lu:%lu:%lu",i,(unsigned long)a.format,(unsigned long)a.offset,(unsigned long)a.bufferIndex,(unsigned long)l.stride,
      (unsigned long)l.stepFunction,(unsigned long)l.stepRate);
  line+=head;
 }
 NBFunction *vf=[(id)d.vertexFunction isKindOfClass:[NBFunction class]]?(NBFunction *)d.vertexFunction:nil;
 NBFunction *ff=[(id)d.fragmentFunction isKindOfClass:[NBFunction class]]?(NBFunction *)d.fragmentFunction:nil;
 line+=" | v ";line+=vf?vf.name.UTF8String:"-";line+=" ";line+=vf?vf.constantsText:"";
 line+=" | f ";line+=ff?ff.name.UTF8String:"-";line+=" ";line+=ff?ff.constantsText:"";
 if(refused){line+=" | refused ";line+=refused;}
 line+=" | ";line+=quartzCoreCallers();
 for(char &c:line)if(c=='\n')c=' ';
 journal(line);
}
// A render pipeline descriptor in the bridge's form; false, with the error, for a function of another device.
static bool renderDescriptor(MTLRenderPipelineDescriptor *d,NmbRenderPipelineDescriptor *p,NSError **error) {
 if(![(id)d.vertexFunction isKindOfClass:[NBFunction class]] || (d.fragmentFunction && ![(id)d.fragmentFunction isKindOfClass:[NBFunction class]])) {
  if(error)*error=nbError(@"foreign function");return false;
 }
 p->vertex=[(NBFunction *)d.vertexFunction handle];p->fragment=d.fragmentFunction?[(NBFunction *)d.fragmentFunction handle]:nullptr;
 for(unsigned i=0;i<8;i++) {
  MTLRenderPipelineColorAttachmentDescriptor *a=d.colorAttachments[i];
  p->colors[i]={(uint64_t)a.pixelFormat,(uint64_t)a.writeMask,(uint64_t)a.blendingEnabled,(uint64_t)a.sourceRGBBlendFactor,(uint64_t)a.destinationRGBBlendFactor,
      (uint64_t)a.rgbBlendOperation,(uint64_t)a.sourceAlphaBlendFactor,(uint64_t)a.destinationAlphaBlendFactor,(uint64_t)a.alphaBlendOperation};
 }
 p->depth_format=d.depthAttachmentPixelFormat;p->stencil_format=d.stencilAttachmentPixelFormat;p->samples=d.rasterSampleCount;
 p->topology=d.inputPrimitiveTopology;p->rasterization=d.rasterizationEnabled;
 if(MTLVertexDescriptor *v=d.vertexDescriptor) {
  for(unsigned i=0;i<31;i++) {
   MTLVertexAttributeDescriptor *a=v.attributes[i];if(a.format==MTLVertexFormatInvalid)continue;
   p->vertex_inputs=1;p->attributes[i]={(uint64_t)a.format,a.offset,a.bufferIndex};
   if(a.bufferIndex<31){MTLVertexBufferLayoutDescriptor *l=v.layouts[a.bufferIndex];p->layouts[a.bufferIndex]={l.stride,(uint64_t)l.stepFunction,l.stepRate};}
  }
 }
 return true;
}

/* Scope: the exact bridge descriptor and retained live NBFunction objects,
 * same device, no archive/option/reflection requests. The private owner
 * keeps one immutable native state alive; each API call gets a fresh wrapper.
 * Eight entries, no eviction while enabled; release on next call after close.
 * No lock held across compilation or caller callbacks. */
struct P15371RenderEntry {
 NmbRenderPipelineDescriptor key{};
 __strong NBFunction *vertex=nil;
 __strong NBFunction *fragment=nil;
 __strong NBRenderPipeline *owner=nil;
 NmbDevice *device=nullptr;
};
static std::mutex p15371_render_lock;
static P15371RenderEntry p15371_render_entries[8];
static std::atomic<unsigned> p15371_render_live{0};
static bool p15371_same_render(const NmbRenderPipelineDescriptor &a,const NmbRenderPipelineDescriptor &b){
 return a.vertex==b.vertex && a.fragment==b.fragment &&
   a.depth_format==b.depth_format && a.stencil_format==b.stencil_format && a.samples==b.samples &&
   a.topology==b.topology && a.rasterization==b.rasterization && a.vertex_inputs==b.vertex_inputs &&
   !memcmp(a.colors,b.colors,sizeof(a.colors)) && !memcmp(a.attributes,b.attributes,sizeof(a.attributes)) &&
   !memcmp(a.layouts,b.layouts,sizeof(a.layouts));
}
static NBRenderPipeline *p15371_alias(NBRenderPipeline *owner){
 NBRenderPipeline *state=[NBRenderPipeline new];state.p15371_owner=owner;state.handle=owner.handle;return state;
}
static NBRenderPipeline *p15371_find_render(const NmbRenderPipelineDescriptor &p,NBFunction *v,NBFunction *f){
 std::lock_guard<std::mutex> lock(p15371_render_lock);
 for(auto &entry:p15371_render_entries)if(entry.owner && entry.device==gDevice && entry.vertex==v && entry.fragment==f && p15371_same_render(entry.key,p))return entry.owner;
 return nil;
}
static NBRenderPipeline *p15371_store_render(const NmbRenderPipelineDescriptor &p,NBFunction *v,NBFunction *f,NBRenderPipeline *owner){
 std::lock_guard<std::mutex> lock(p15371_render_lock);
 for(auto &entry:p15371_render_entries)if(entry.owner && entry.device==gDevice && entry.vertex==v && entry.fragment==f && p15371_same_render(entry.key,p))return entry.owner;
 for(auto &entry:p15371_render_entries)if(!entry.owner){
  entry.key=p;entry.vertex=v;entry.fragment=f;entry.device=gDevice;entry.owner=owner;p15371_render_live++;p15371_cache_stored++;return owner;
 }
 return nil;
}
static void p15371_clear_render(){
 // Keep references outside the lock until it is released.
 P15371RenderEntry retired[8];
 {std::lock_guard<std::mutex> lock(p15371_render_lock);
  for(unsigned i=0;i<8;i++){retired[i]=p15371_render_entries[i];p15371_render_entries[i]=P15371RenderEntry{};}
  p15371_render_live=0;
 }
}
/* Plain function-only compute creation; descriptor/options/reflection and
 * archive semantics are intentionally not cached. Eight immutable owners,
 * same device and retained canonical function, fresh caller wrapper. */
struct P1547ComputeEntry {
 __strong NBFunction *function=nil;
 __strong NBComputePipeline *owner=nil;
 NmbDevice *device=nullptr;
};
static std::mutex p1547_compute_lock;
static P1547ComputeEntry p1547_compute_entries[8];
static std::atomic<uint64_t> p1547_compute_hits{0},p1547_compute_misses{0};
static NBComputePipeline *p1547_compute_alias(NBComputePipeline *owner){
 NBComputePipeline *p=[NBComputePipeline new];p.p1547_owner=owner;p.handle=owner.handle;return p;
}
static NBComputePipeline *p1547_compute_find(NBFunction *f){
 std::lock_guard<std::mutex> lock(p1547_compute_lock);
 for(auto &e:p1547_compute_entries)if(e.owner && e.device==gDevice && e.function==f)return e.owner;
 return nil;
}
static NBComputePipeline *p1547_compute_keep(NBFunction *f,NBComputePipeline *owner){
 std::lock_guard<std::mutex> lock(p1547_compute_lock);
 for(auto &e:p1547_compute_entries)if(e.owner && e.device==gDevice && e.function==f)return e.owner;
 for(auto &e:p1547_compute_entries)if(!e.owner){e.function=f;e.device=gDevice;e.owner=owner;return owner;}
 return nil;
}
// ---- heaps ----
// Metal heaps over the runtime's: an automatic heap places each resource, a placement heap takes an offset. Resources made from one keep it
// alive (their `heap`); a heap's resources share its storage mode, CPU cache mode and (here) hazard tracking mode.
@implementation NBHeap
- (void)dealloc {nmb_heap_release(_handle);}
- (NSUInteger)size {return nmb_heap_size(_handle);}
- (NSUInteger)usedSize {return nmb_heap_used_size(_handle);}
- (NSUInteger)currentAllocatedSize {return nmb_heap_allocated_size(_handle);}
- (NSUInteger)maxAvailableSizeWithAlignment:(NSUInteger)alignment {return nmb_heap_max_available_size(_handle,alignment);}
- (MTLResourceOptions)resourceOptions {return _options;}
- (MTLStorageMode)storageMode {return (MTLStorageMode)((_options&MTLResourceStorageModeMask)>>MTLResourceStorageModeShift);}
- (MTLCPUCacheMode)cpuCacheMode {return (MTLCPUCacheMode)((_options&MTLResourceCPUCacheModeMask)>>MTLResourceCPUCacheModeShift);}
- (MTLHazardTrackingMode)hazardTrackingMode {return (MTLHazardTrackingMode)((_options&MTLResourceHazardTrackingModeMask)>>MTLResourceHazardTrackingModeShift);}
- (MTLHeapType)type {return _heapType;}
- (uint64_t)protectionOptions {return 0;}
- (MTLPurgeableState)setPurgeableState:(MTLPurgeableState)state {
 const uint64_t answer=nmb_heap_set_purgeable_state(_handle,state);
 if(!answer)NBLOG(@"native-metal: heap setPurgeableState refused: %@",lastError());
 return (MTLPurgeableState)answer;
}
- (id<MTLBuffer>)bufferWithLength:(NSUInteger)length options:(MTLResourceOptions)options offset:(uint64_t)offset {
 NmbBuffer *handle=nmb_heap_new_buffer(_handle,length,options,offset);
 if(!handle){NBLOG(@"native-metal: heap buffer refused: %@",lastError());return nil;}
 NBBuffer *buffer=[NBBuffer new];buffer.handle=handle;buffer.options=options;buffer.parentHeap=(id<MTLHeap>)self;
 buffer.heapOffset=offset==UINT64_MAX?0:offset;return (id<MTLBuffer>)buffer;
}
- (id<MTLBuffer>)newBufferWithLength:(NSUInteger)length options:(MTLResourceOptions)options {return [self bufferWithLength:length options:options offset:UINT64_MAX];}
- (id<MTLBuffer>)newBufferWithLength:(NSUInteger)length options:(MTLResourceOptions)options offset:(NSUInteger)offset {
 return [self bufferWithLength:length options:options offset:offset];
}
- (id<MTLTexture>)textureWithDescriptor:(MTLTextureDescriptor *)d offset:(uint64_t)offset {
 NmbTextureDescriptor descriptor;if(!textureDescriptor(d,&descriptor))return nil;
 NmbTexture *handle=nmb_heap_new_texture(_handle,&descriptor,offset);
 if(!handle){NBLOG(@"native-metal: heap texture refused: %@",lastError());return nil;}
 NBTexture *texture=[NBTexture new];texture.handle=handle;nmb_texture_describe(handle,&descriptor);texture.descriptor=descriptor;
 texture.parentHeap=(id<MTLHeap>)self;texture.heapOffset=offset==UINT64_MAX?0:offset;return (id<MTLTexture>)texture;
}
- (id<MTLTexture>)newTextureWithDescriptor:(MTLTextureDescriptor *)d {return [self textureWithDescriptor:d offset:UINT64_MAX];}
- (id<MTLTexture>)newTextureWithDescriptor:(MTLTextureDescriptor *)d offset:(NSUInteger)offset {return [self textureWithDescriptor:d offset:offset];}
@end
// Apple's SPI resource groups name resources for cache hints (encodeCacheHintTag:/Finalize:); a group only keeps its resources alive.
@interface NBResourceGroup : NBObject
@property(nonatomic,strong) NSArray *resources;
@end
@implementation NBResourceGroup
@end

// Creation and archive population must use the same complete supported descriptor.
// The handles of a linked-function list, false for one the frontend did not make.
static bool linkedHandles(NSArray<id<MTLFunction>> *functions,std::vector<NmbFunction *> &out) {
 for(id<MTLFunction> f in functions){if(![(id)f isKindOfClass:[NBFunction class]])return false;out.push_back([(NBFunction *)f handle]);}
 return true;
}

// The handles `p` points at live in `linked` and `privateLinked`, which outlive its use.
static bool computeDescriptor(MTLComputePipelineDescriptor *d,NmbComputePipelineDescriptor *p,std::vector<NmbFunction *> &linkedStore,
                              std::vector<NmbFunction *> &privateStore,NSError **error) {
 if(!d || ![(id)d.computeFunction isKindOfClass:[NBFunction class]]){if(error)*error=nbError(@"foreign compute function");return false;}
 // Metal may materialize empty stage/linked descriptors on access. Preserve the
 // default meaning while refusing state this frontend cannot yet represent.
 MTLStageInputOutputDescriptor *stage=d.stageInputDescriptor;
 bool empty=!stage || (stage.indexType==MTLIndexTypeUInt16 && stage.indexBufferIndex==0);
 for(NSUInteger index=0;stage && index<31;++index) {
  MTLAttributeDescriptor *a=stage.attributes[index];MTLBufferLayoutDescriptor *b=stage.layouts[index];
  empty=empty && a.format==MTLAttributeFormatInvalid && !a.offset && !a.bufferIndex && !b.stride &&
        b.stepFunction==MTLStepFunctionPerVertex && b.stepRate==1;
 }
 if(!empty){if(error)*error=nbError(@"compute stage inputs are not implemented");return false;}
 MTLLinkedFunctions *linked=d.linkedFunctions;
 if(linked.binaryFunctions.count || linked.groups.count || d.preloadedLibraries.count || d.insertLibraries.count) {
  if(error)*error=nbError(@"compute binary/grouped linked functions and dynamic libraries are not implemented");return false;
 }
 if(!linkedHandles(linked.functions,linkedStore) || !linkedHandles(linked.privateFunctions,privateStore)) {
  if(error)*error=nbError(@"foreign linked function");return false;
 }
 p->linked=linkedStore.data();p->linked_count=linkedStore.size();
 p->private_linked=privateStore.data();p->private_linked_count=privateStore.size();
 p->function=[(NBFunction *)d.computeFunction handle];p->max_threads=d.maxTotalThreadsPerThreadgroup;
 p->multiple_of_execution_width=d.threadGroupSizeIsMultipleOfThreadExecutionWidth;p->indirect=d.supportIndirectCommandBuffers;
 p->max_call_stack_depth=d.maxCallStackDepth;p->adding_binary_functions=d.supportAddingBinaryFunctions;
 for(NSUInteger index=0;index<31;++index)p->mutability[index]=d.buffers[index].mutability;
 return true;
}

// ---- binary archives ----
@interface NBBinaryArchive : NBObject
@property(nonatomic) NmbBinaryArchive *handle;
@end
@implementation NBBinaryArchive
- (void)dealloc {nmb_binary_archive_release(_handle);}
- (NSUInteger)options {return 0;}
- (BOOL)addRenderPipelineFunctionsWithDescriptor:(MTLRenderPipelineDescriptor *)d error:(NSError **)error {
 auto *p=new NmbRenderPipelineDescriptor();
 const bool ok=renderDescriptor(d,p,error) && nmb_binary_archive_add_render(_handle,p);delete p;
 if(!ok)return failWith<BOOL>(error,@"archive render pipeline",NO);
 if(error)*error=nil;return YES;
}
- (BOOL)addComputePipelineFunctionsWithDescriptor:(MTLComputePipelineDescriptor *)d error:(NSError **)error {
 NmbComputePipelineDescriptor p={};std::vector<NmbFunction *> linked,privateLinked;
 if(!computeDescriptor(d,&p,linked,privateLinked,error))return NO;
 if(!nmb_binary_archive_add_compute_descriptor(_handle,&p))return failWith<BOOL>(error,@"archive compute pipeline",NO);
 if(error)*error=nil;return YES;
}
- (BOOL)serializeToURL:(NSURL *)url error:(NSError **)error {
 if(!url.isFileURL){if(error)*error=nbError(@"a file URL is required");return NO;}
 if(!nmb_binary_archive_serialize(_handle,url.fileSystemRepresentation))return failWith<BOOL>(error,@"archive serialize",NO);
 if(error)*error=nil;return YES;
}
@end

static bool pipelineArchives(NSArray *list,std::vector<NmbBinaryArchive *> &archives,NSError **error) {
 for(id archive in list) {
  if(![archive isKindOfClass:[NBBinaryArchive class]]){if(error)*error=nbError(@"foreign binary archive");return false;}
  archives.push_back([(NBBinaryArchive *)archive handle]);
 }
 return true;
}

#include "s9_texture_layout.inc"
/* Dry run selected only for a fresh, explicitly opted-in test process.
 * Never changes nil return, resource backing or allocation lifetime. */
static void p1273LayoutPlan(MTLTextureDescriptor *d,unsigned selector,bool backed) {
 static const bool enabled=[] {const char *e=getenv("HAKIOS_METAL_LAYOUT_PLAN");return e && !strcmp(e,"1");}();
 if(!enabled)return;
 static std::atomic<uint64_t> calls{0},good{0},bad{0},next{0};
 s9_texture_layout p={};
 const bool ok=!backed && s9LayoutDescriptor(d,&p);
 const uint64_t n=++calls;
 if(ok)good++;else bad++;
 if(p1273LogDue(next,nowUs())){
  NBSAY(@"native-metal-p1273-plan: pid=%d tid=%u ticks=%llu selector=%u backed=%d format=%lu accepted=%d width=%lu height=%lu row=%llu bytes=%llu align=%llu calls=%llu good=%llu bad=%llu",
    getpid(),threadIdLow(),(unsigned long long)mach_absolute_time(),selector,backed?1:0,(unsigned long)d.pixelFormat,ok?1:0,
    (unsigned long)d.width,(unsigned long)d.height,(unsigned long long)p.row_bytes,(unsigned long long)p.size,(unsigned long long)p.alignment,
    (unsigned long long)n,(unsigned long long)good.load(),(unsigned long long)bad.load());
 }
}

@interface NBDeviceMethods : NSObject <S9P12751LayoutABI>
@end
@implementation NBDeviceMethods
- (NSString *)name {return gName;}
- (uint64_t)registryID {return gRegistryID;}
- (NSUInteger)maxBufferLength {return nmb_device_max_buffer_length(gDevice);}
- (BOOL)hasUnifiedMemory {return YES;}
// Core Image's CIMetalDeviceGetLimits reads both (Apple's GPU devices answer them; _MTLDevice does not): without them every CIContext
// creation threw and iconservicesagent aborted while rasterizing symbol glyphs. The GPU has no memory of its own; it shares the system's.
- (uint64_t)dedicatedMemorySize {return 0;}
- (uint64_t)sharedMemorySize {return [NSProcessInfo processInfo].physicalMemory;}
- (BOOL)isLowPower {return NO;}
- (BOOL)isRemovable {return NO;}
- (BOOL)isHeadless {return NO;}
// supportsFamily: and the other queries the runtime answers are installed from it (installAnswers); supportsFamily: also answers the target
// hardware's families (the bridge's TARGET_FAMILIES, journaled with their waived rows as F lines). No legacy feature set is claimed: the
// base implementation reads Apple tables this device does not have.
- (BOOL)supportsFeatureSet:(MTLFeatureSet)set {(void)set;return NO;}
- (BOOL)supportsRaytracing {return NO;}
- (BOOL)supportsRaytracingFromRender {return NO;}
- (BOOL)supportsPrimitiveMotionBlur {return NO;}
- (NSUInteger)sparseTileSizeInBytes {return 0;}
// The original discovery (_MTLAddDevice) runs these four on every device it registers. The target's own versions fill the base class's limits
// and feature tables from a hardware profile (`featureProfile`, `indirectArgumentBufferCapabilities`, a table of Apple GPUs) that this device
// has not got: running them would claim an Apple GPU's capabilities. They are empty here, so a limit or feature the runtime measured is answered
// by this file's own answers (installAnswers) and any other stays the base class's neutral 0/NO. Nothing is claimed that nothing measured.
- (void)initLimits {}
- (void)initFeatureQueries {}
- (void)initGPUFamilySupport {}
- (void)initWorkarounds {}
- (NSString *)productName {return gName;}
- (NSString *)vendorName {char name[64]={};nmb_device_vendor_name(gDevice,name,sizeof name);return [NSString stringWithUTF8String:name];}
- (MTLSize)maxThreadsPerThreadgroup {
 uint64_t s[3]={};if(!nmb_device_max_threads_per_threadgroup(gDevice,s))NBLOG(@"native-metal: maxThreadsPerThreadgroup: %@",lastError());
 return MTLSizeMake(s[0],s[1],s[2]);
}
- (void)doesNotRecognizeSelector:(SEL)selector {
 if(gMissing)gMissing("NativeBridgeMetalDevice",sel_getName(selector));
 noteProblem([NSString stringWithFormat:@"missing device %s",sel_getName(selector)]);
 [super doesNotRecognizeSelector:selector];
}
- (id<MTLEvent>)newEvent {
 NmbEvent *handle=nmb_event_new(gDevice,false);if(!handle)return nil;
 NBEvent *event=[NBEvent new];event.handle=handle;return (id<MTLEvent>)event;
}
- (MTLSizeAndAlign)heapTextureSizeAndAlignWithDescriptor:(MTLTextureDescriptor *)d {
 NmbTextureDescriptor descriptor;uint64_t out[2]={0,0};
 if(!textureDescriptor(d,&descriptor) || !nmb_device_heap_texture_size_and_align(gDevice,&descriptor,out))
  NBLOG(@"native-metal: heapTextureSizeAndAlignWithDescriptor: refused: %@",lastError());
 return (MTLSizeAndAlign){(NSUInteger)out[0],(NSUInteger)out[1]};
}
- (MTLSizeAndAlign)heapBufferSizeAndAlignWithLength:(NSUInteger)length options:(MTLResourceOptions)options {
 uint64_t out[2]={0,0};
 if(!nmb_device_heap_buffer_size_and_align(gDevice,length,options,out))NBLOG(@"native-metal: heapBufferSizeAndAlignWithLength: refused: %@",lastError());
 return (MTLSizeAndAlign){(NSUInteger)out[0],(NSUInteger)out[1]};
}
- (id<MTLSharedEvent>)newSharedEvent {
 NmbEvent *handle=nmb_event_new(gDevice,true);if(!handle)return nil;
 NBSharedEvent *event=[NBSharedEvent new];event.handle=handle;return (id<MTLSharedEvent>)event;
}
- (id<MTLFence>)newFence {
 NmbFence *handle=nmb_fence_new(gDevice);if(!handle)return nil;
 NBFence *fence=[NBFence new];fence.handle=handle;return (id<MTLFence>)fence;
}
- (id<MTLCommandQueue>)newCommandQueue {
 p1575Work(0,"queue");
 struct p1274_stage t=p1274_stage_begin();
 unsigned trace76=p1575Collections()?++p1576QueueIds:0;if(trace76>16)trace76=0;
 P1579WarmCapture capture79(trace76!=0);
 uint64_t began76=trace76?nowUs():0,cpu77=trace76?p1274_thread_ns():UINT64_MAX;
 NmbQueue *handle=trace76?nmb_queue_new_observed78(gDevice,p1578QueueObserver):nmb_queue_new(gDevice);
 uint64_t wall77=trace76?nowUs()-began76:0,after77=trace76?p1274_thread_ns():UINT64_MAX;
 p1274_stage_end(t,6,handle!=nullptr);
 uint64_t total79=trace76?nowUs()-began76:0;
 capture79.emit(trace76,"create");
 if(trace76){char line[256];snprintf(line,sizeof(line),"p1576-vt-queue: pid=%d queue=%u event=create ok=%u us=%llu runtime_wall_us=%llu runtime_cpu_ns=%llu room_deferred=1",getpid(),trace76,(unsigned)(handle!=nullptr),(unsigned long long)total79,(unsigned long long)wall77,(unsigned long long)(cpu77==UINT64_MAX || after77==UINT64_MAX || after77<cpu77?UINT64_MAX:after77-cpu77));p1575NativeRow(line);}
 if(!handle)return nil;
 NBQueue *queue=[NBQueue new];queue.handle=handle;queue.p1576Id=trace76;queue.p1576Born=began76;
 if(queue && prideTraceEnabled() && !prideIdentity(queue,0,true).id)prideIdentityGap(1);
 return (id<MTLCommandQueue>)queue;
}
- (id<MTLHeap>)newHeapWithDescriptor:(MTLHeapDescriptor *)d {
 if(!d)return nil;
 NmbHeap *handle=nmb_heap_new(gDevice,d.type,d.size,(uint64_t)d.resourceOptions);
 if(!handle){NBLOG(@"native-metal: heap refused: %@",lastError());return nil;}
 NBHeap *heap=[NBHeap new];heap.handle=handle;heap.options=d.resourceOptions;heap.heapType=d.type;return (id<MTLHeap>)heap;
}
- (id)newResourceGroupFromResources:(const id __unsafe_unretained [])resources count:(NSUInteger)count {
 NBResourceGroup *group=[NBResourceGroup new];
 NSMutableArray *held=[NSMutableArray arrayWithCapacity:count];
 for(NSUInteger i=0;i<count;i++)if(resources[i])[held addObject:resources[i]];
 group.resources=held;return group;
}
// Not made here: a texture over raw memory in Apple's layout, and Apple's texture layout object. Both are refused, with the reason, rather than
// answered with a guessed shape.
- (id<MTLTexture>)newTextureWithBytesNoCopy:(void *)bytes length:(NSUInteger)length descriptor:(MTLTextureDescriptor *)d deallocator:(void (^)(void *,NSUInteger))deallocator {
 if(!s9LayoutOn()) {
  p1273Unsupported(0,true,@"native-metal: newTextureWithBytesNoCopy:length:descriptor:deallocator: is not implemented (Apple's texture layout of raw memory is not known)",__builtin_return_address(0),d,false);
  p1273LayoutPlan(d,0,false);
  return nil;
 }
 s9_texture_layout p={};
 if(!bytes || !s9LayoutDescriptor(d,&p) || length<p.size ||
    ((uintptr_t)bytes&(p.alignment-1))) {
  static std::atomic<bool> said{false};
  if(!said.exchange(true))NBLOG(@"native-metal: S9 layout no-copy refused (bad descriptor, pointer or size)");
  return nil;
 }
 if(p.block_width>1 || p.block_height>1) {
  // ASTC/ETC: the native bridge cannot import a compressed linear buffer.
  // Copy packed blocks into a GPU texture while retaining the caller's memory
  // owner until that texture goes, as the Redfin Metal frontend does.
  MTLTextureDescriptor *own=[d copy];own.storageMode=MTLStorageModeShared;
  id<MTLTexture> texture=[(id<MTLDevice>)self newTextureWithDescriptor:own];
  if(!texture)return nil;
  const uint64_t region[6]={0,0,0,d.width,d.height,1};
  const uint64_t image=p.row_bytes*p.block_rows;
  if(!nmb_texture_replace([(NBTexture *)texture handle],region,0,0,bytes,p.row_bytes,image,image)){
   NBLOG(@"native-metal: S9 compressed upload refused: %@",lastError());return nil;
  }
  S9TextureMemoryOwner *owner=[S9TextureMemoryOwner new];
  owner.pointer=bytes;owner.length=length;owner.deallocator=deallocator;
  objc_setAssociatedObject((id)texture,&s9TextureMemoryOwnerKey,owner,OBJC_ASSOCIATION_RETAIN);
  s9NoCopyAccepts++;
  return texture;
 }
 // A failed texture import must leave ownership with the caller even
 // if buffer construction already succeeded. The runtime releases the
 // buffer only after queued GPU references have been retired.
 auto accepted=std::make_shared<std::atomic<bool>>(false);
 void (^release)(void *,NSUInteger)=nil;
 if(deallocator)release=^(void *ptr,NSUInteger len){
  if(accepted->load(std::memory_order_acquire))deallocator(ptr,len);
 };
 id<MTLBuffer> buffer=[(id<MTLDevice>)self newBufferWithBytesNoCopy:bytes length:length
                     options:MTLResourceStorageModeShared deallocator:release];
 if(!buffer)return nil;
 NBTexture *texture=textureOnBuffer((NBBuffer *)buffer,d,0,(NSUInteger)p.row_bytes,false);
 if(texture){accepted->store(true,std::memory_order_release);s9NoCopyAccepts++;}
 return (id<MTLTexture>)texture;
}
- (id)newTextureLayoutWithDescriptor:(MTLTextureDescriptor *)d isHeapOrBufferBacked:(BOOL)backed {
 /* P-Layout probe: keep the same Metal return value, but summarize repeated
  * unsupported layout requests to reduce serial log overload. */
 static std::atomic<uint64_t> pLayoutCalls{0},pLayoutNext{0};
 static const bool pLayoutProbe=[] {
  char args[4096]={};size_t len=sizeof(args)-1;
  if(sysctlbyname("kern.bootargs",args,&len,nullptr,0)!=0)return false;
  args[std::min(len,sizeof(args)-1)]=0;
  return s9_has_boot_flag(args,"p_layout_probe=1")!=0 || s9_has_boot_flag(args,"p1279=1")!=0;
 }();
 if(pLayoutProbe) {
  const uint64_t n=++pLayoutCalls;
  uint64_t now=nowUs(),next=pLayoutNext.load(std::memory_order_relaxed);
  if(now>=next && pLayoutNext.compare_exchange_strong(next,now+5000000,std::memory_order_relaxed)) {
   NBSAY(@"native-metal-playout: calls=%llu enabled=%d width=%lu height=%lu depth=%lu fmt=%lu type=%lu mips=%lu backing=%d storage=%lu",
    (unsigned long long)n,s9LayoutOn()?1:0,(unsigned long)d.width,(unsigned long)d.height,
    (unsigned long)d.depth,(unsigned long)d.pixelFormat,(unsigned long)d.textureType,
    (unsigned long)d.mipmapLevelCount,backed?1:0,(unsigned long)d.storageMode);
   if(n==1) {
    void *pc=__builtin_return_address(0);Dl_info at={};
    if(dladdr(pc,&at))NBSAY(@"native-metal-playout: first-caller=%s+0x%llx",
      at.dli_fname?at.dli_fname:"unknown",(unsigned long long)((uintptr_t)pc-(uintptr_t)at.dli_fbase));
   }
  }
 }
 if(!s9LayoutOn()) {
  p1273Unsupported(1,!pLayoutProbe,@"native-metal: newTextureLayoutWithDescriptor:isHeapOrBufferBacked: is not implemented (Apple's layout object is not known)",__builtin_return_address(0),d,backed);
  p1273LayoutPlan(d,1,backed);
  return nil;
 }
 s9LayoutRequests++;
 s9_texture_layout p={};
 if(backed || !s9LayoutDescriptor(d,&p)) {
  static std::atomic<bool> said{false};
  if(!said.exchange(true))NBLOG(@"native-metal: S9 texture layout refused: unknown format or unsupported descriptor");
  return nil;
 }
 if(s9LayoutAccepts.fetch_add(1)==0)
  NBSAY(@"native-metal: S9 texture layout enabled: %lux%lu fmt %lu row %llu size %llu (metal_layout=1)",
    (unsigned long)d.width,(unsigned long)d.height,(unsigned long)d.pixelFormat,
    (unsigned long long)p.row_bytes,(unsigned long long)p.size);
 return [[S9TextureLayout alloc] initWithPlan:p];
}
- (id<MTLCommandQueue>)newCommandQueueWithMaxCommandBufferCount:(NSUInteger)count {(void)count;return [(id<MTLDevice>)self newCommandQueue];}
- (id<MTLBuffer>)newBufferWithLength:(NSUInteger)length options:(MTLResourceOptions)options {
 NmbBuffer *handle=nmb_buffer_new(gDevice,length,options,nullptr);
 if(!handle){NBLOG(@"native-metal: buffer refused: %@",lastError());return nil;}
 NBBuffer *buffer=[NBBuffer new];buffer.handle=handle;buffer.options=options;return (id<MTLBuffer>)buffer;
}
- (id<MTLBuffer>)newBufferWithBytes:(const void *)bytes length:(NSUInteger)length options:(MTLResourceOptions)options {
 if(!bytes)return nil;
 NmbBuffer *handle=nmb_buffer_new(gDevice,length,options,bytes);
 if(!handle){NBLOG(@"native-metal: buffer refused: %@",lastError());return nil;}
 NBBuffer *buffer=[NBBuffer new];buffer.handle=handle;buffer.options=options;return (id<MTLBuffer>)buffer;
}
- (id<MTLBuffer>)newBufferWithBytesNoCopy:(void *)pointer length:(NSUInteger)length options:(MTLResourceOptions)options deallocator:(void (^)(void *,NSUInteger))deallocator {
 void *context=deallocator?(__bridge_retained void *)[deallocator copy]:nullptr;
 NmbBuffer *handle=nmb_buffer_new_no_copy_releasing(gDevice,pointer,length,options,context?releaseBlock:nullptr,context);
 if(!handle) {
  if(context)(void)(__bridge_transfer id)context;
  NBLOG(@"native-metal: no-copy buffer refused: %@",lastError());return nil;
 }
 gNoCopyAll++;if(context)gNoCopyMade++;
 NBBuffer *buffer=[NBBuffer new];buffer.handle=handle;buffer.options=options;buffer.wrapped=pointer;
 return (id<MTLBuffer>)buffer;
}
- (id<MTLTexture>)newTextureWithDescriptor:(MTLTextureDescriptor *)d {
 p1575Work(1,"texture");
 P141Scope p1543_texture(4);
 NmbTextureDescriptor descriptor;if(!textureDescriptor(d,&descriptor)){prideTexture("texture_create",nil,1,1);return nil;}
 NmbTexture *handle=nmb_texture_new(gDevice,&descriptor);noteFormat((uint32_t)descriptor.format,handle!=nullptr);
 if(!handle){NBLOG(@"native-metal: texture refused: %@",lastError());prideTexture("texture_create",nil,1,2,nil,&descriptor);return nil;}
 NBTexture *texture=[NBTexture new];texture.handle=handle;nmb_texture_describe(handle,&descriptor);texture.descriptor=descriptor;
 prideTexture("texture_create",texture,1);return (id<MTLTexture>)texture;
}
// The surface's pages are the texels: its mapping in this process is imported without a copy (pinned by the kernel, mapped into the GPU's
// 4 KiB context by Turnip), so every process that imports the surface renders and samples the same memory.
- (id<MTLTexture>)newTextureWithDescriptor:(MTLTextureDescriptor *)d iosurface:(IOSurfaceRef)surface plane:(NSUInteger)plane {
 p1575Work(2,"iosurface_texture");
 P141Scope p1543_texture(5);
 // A planar surface (Apple's lossless-compressed BGRA spelling has one plane, video formats two) is imported whole; the texture starts at
 // the plane's own address and rows. Only a plain surface has no planes, and then only plane 0 exists.
 const size_t planes=surface?IOSurfaceGetPlaneCount(surface):0;
 if(!surface || !d || (planes?plane>=planes:plane!=0)){refuseSurface(1,surface,d,plane,0,0);prideTexture("texture_create",nil,2,1);return nil;}
 if(planes)gSurfacePlanar++;
 void *base=IOSurfaceGetBaseAddress(surface);const size_t page=(size_t)getpagesize(),allocation=IOSurfaceGetAllocSize(surface);
 if(!page || (page&(page-1)) || !base || ((uintptr_t)base&(page-1)) || !allocation || allocation>SIZE_MAX-(page-1)){refuseSurface(2,surface,d,plane,(uintptr_t)base,0);prideTexture("texture_create",nil,2,2);return nil;}
 const uintptr_t start=planes?(uintptr_t)IOSurfaceGetBaseAddressOfPlane(surface,plane):(uintptr_t)base;
 const size_t row=planes?IOSurfaceGetBytesPerRowOfPlane(surface,plane):IOSurfaceGetBytesPerRow(surface);
 if(start<(uintptr_t)base || start-(uintptr_t)base>=allocation || !row){refuseSurface(3,surface,d,plane,start-(uintptr_t)base,row);prideTexture("texture_create",nil,2,3);return nil;}
 const size_t bytes=(allocation+page-1)&~(page-1);
 NBBuffer *buffer=surfaceBuffer(surface,base,bytes);if(!buffer){refuseSurface(4,surface,d,plane,start-(uintptr_t)base,row);prideTexture("texture_create",nil,2,4);return nil;}
 NBTexture *texture=planes>=2?textureOnSurface(buffer,d,surface,plane,start-(uintptr_t)base,row):textureOnBuffer(buffer,d,start-(uintptr_t)base,row,true);
 if(!texture){refuseSurface(5,surface,d,plane,start-(uintptr_t)base,row);prideTexture("texture_create",nil,2,5);return nil;}
 gSurfaceTextures++;gSaidSurfaceTextures++;
 if(firstTime(gSaidSurface)) {
  const OSType format=IOSurfaceGetPixelFormat(surface);
  NBSAY(@"native-metal: the first texture over an IOSurface: %lux%lu MTLPixelFormat %lu, usage 0x%lx, plane %lu of a '%c%c%c%c' surface %zux%zu, "
   "%zu bytes a row",(unsigned long)d.width,(unsigned long)d.height,(unsigned long)d.pixelFormat,(unsigned long)d.usage,(unsigned long)plane,
   (char)(format>>24),(char)(format>>16),(char)(format>>8),(char)format,IOSurfaceGetWidth(surface),IOSurfaceGetHeight(surface),row);
 }
 texture.surface=(IOSurfaceRef)CFRetain(surface);prideTexture("texture_create",texture,2);return (id<MTLTexture>)texture;
}
- (id<MTLLibrary>)newLibraryWithData:(dispatch_data_t)data error:(NSError **)error {
 const void *bytes=nullptr;size_t size=0;dispatch_data_t mapped=dispatch_data_create_map(data,&bytes,&size);
 P141Scope p141_measure(0);const uint64_t libraryBegan=nowUs();
 NmbLibrary *handle=nmb_library_new(gDevice,bytes,size,false);(void)mapped;gTimeLibrary.add(libraryBegan);
 if(!handle)return failWith<id<MTLLibrary>>(error,@"library",nil);
 NBLibrary *library=[NBLibrary new];library.handle=handle;if(error)*error=nil;return (id<MTLLibrary>)library;
}
// MSL source: Apple's own front end compiles it to AIR, as on Apple's GPUs. _MTLDevice's -newLibraryWithSource:options:error: hands the
// text to MTLCompilerService, which makes the library's AIR without any GPU of Apple's (the GPU's own code is made at pipeline
// creation, which this device does itself); its _MTLLibrary is then read back as a metallib (-libraryDataContents) and made this
// device's library, so that its functions are this runtime's. MoltenVK compiles every shader this way (SPIR-V to MSL to here).
- (id<MTLLibrary>)newLibraryWithSource:(NSString *)source options:(MTLCompileOptions *)options error:(NSError **)error {
 typedef id (*SourceIMP)(id,SEL,NSString *,MTLCompileOptions *,NSError **);
 const SourceIMP apple=(SourceIMP)class_getMethodImplementation(objc_getClass("_MTLDevice"),@selector(newLibraryWithSource:options:error:));
 if(!apple || !source){if(error)*error=nbError(@"no MSL front end");return nil;}
 const uint64_t began=nowUs();
 NSError *compileError=nil;
 id compiled=apple(self,@selector(newLibraryWithSource:options:error:),source,options,&compileError);
 if(!compiled){if(error)*error=compileError?:nbError(@"MSL front end: no library");return nil;}
 if(![compiled respondsToSelector:@selector(libraryDataContents)]){if(error)*error=nbError(@"MSL front end: the library has no contents");return nil;}
 id contents=((id (*)(id,SEL))objc_msgSend)(compiled,@selector(libraryDataContents));
 if(![contents isKindOfClass:[NSData class]]){if(error)*error=nbError(@"MSL front end: the library's contents are not a metallib");return nil;}
 gSourceLibraries++;gSourceLibraryUs+=nowUs()-began;
 if(firstTime(gSaidSourceLibrary))
  NBSAY(@"native-metal: the first library from MSL source: %lu characters to %lu bytes of metallib by Apple's front end in %llu ms",
   (unsigned long)source.length,(unsigned long)[(NSData *)contents length],(unsigned long long)((nowUs()-began)/1000));
 NSData *bytes=(NSData *)contents;
 P141Scope p141_measure(0);const uint64_t libraryBegan=nowUs();
 NmbLibrary *handle=nmb_library_new(gDevice,bytes.bytes,bytes.length,false);gTimeLibrary.add(libraryBegan);
 if(!handle)return failWith<id<MTLLibrary>>(error,@"library from MSL source",nil);
 NBLibrary *library=[NBLibrary new];library.handle=handle;if(error)*error=nil;return (id<MTLLibrary>)library;
}
- (void)newLibraryWithSource:(NSString *)source options:(MTLCompileOptions *)options completionHandler:(MTLNewLibraryCompletionHandler)handler {
 if(!handler)return;
 dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED,0),^{
  NSError *error=nil;id<MTLLibrary> library=[(id<MTLDevice>)self newLibraryWithSource:source options:options error:&error];
  handler(library,error);
 });
}
- (id<MTLLibrary>)newLibraryWithFile:(NSString *)path error:(NSError **)error {
 NSData *bytes=path?[NSData dataWithContentsOfFile:path options:NSDataReadingMappedIfSafe error:error]:nil;if(!bytes)return nil;
 P141Scope p141_measure(0);const uint64_t libraryBegan=nowUs();
 NmbLibrary *handle=nmb_library_new(gDevice,bytes.bytes,bytes.length,false);gTimeLibrary.add(libraryBegan);
 if(!handle)return failWith<id<MTLLibrary>>(error,@"library",nil);
 NBLibrary *library=[NBLibrary new];library.handle=handle;if(error)*error=nil;return (id<MTLLibrary>)library;
}
- (id<MTLLibrary>)newLibraryWithURL:(NSURL *)url error:(NSError **)error {
 if(!url.isFileURL){if(error)*error=nbError(@"a file URL is required");return nil;}
 return [(id<MTLDevice>)self newLibraryWithFile:url.path error:error];
}
- (id<MTLLibrary>)newDefaultLibraryWithBundle:(NSBundle *)bundle error:(NSError **)error {
 NSURL *url=[bundle URLForResource:@"default" withExtension:@"metallib"];
 if(!url){if(error)*error=nbError(@"the bundle has no default.metallib");return nil;}
 return [(id<MTLDevice>)self newLibraryWithURL:url error:error];
}
- (id<MTLLibrary>)newDefaultLibrary {return [(id<MTLDevice>)self newDefaultLibraryWithBundle:[NSBundle mainBundle] error:nil];}
- (id<MTLComputePipelineState>)newComputePipelineStateWithFunction:(id<MTLFunction>)function error:(NSError **)error {
 return [(id<MTLDevice>)self newComputePipelineStateWithFunction:function options:MTLPipelineOptionNone reflection:nil error:error];
}
- (id<MTLComputePipelineState>)newComputePipelineStateWithFunction:(id<MTLFunction>)function options:(MTLPipelineOption)options
                                                         reflection:(MTLAutoreleasedComputePipelineReflection *)reflection error:(NSError **)error {
 if(reflection)*reflection=nil;
 if(![(id)function isKindOfClass:[NBFunction class]]){if(error)*error=nbError(@"foreign function");return nil;}
 const NmbPipelineOptions creation={(uint64_t)options,nullptr,0};
 P141Scope p141_measure(p15371_poster_target()?6:2);const uint64_t pipelineBegan=nowUs();
 bool eligible=p1547_efficiency_target() && !options && !reflection;
 NBFunction *canonical=(NBFunction *)function;canonical=canonical.p1547_owner?:canonical;
 if(eligible){
  NBComputePipeline *owner=p1547_compute_find(canonical);
  if(owner){
   uint64_t hits=p1547_compute_hits.fetch_add(1)+1;gTimePipeline.add(pipelineBegan);
   if(hits<=2 || hits%64==0)NBSAY(@"p1547-metal-compute: pid=%d proc=%s hits=%llu misses=%llu scope=exact_live_plain_function",getpid(),getprogname(),(unsigned long long)hits,(unsigned long long)p1547_compute_misses.load());
   if(error)*error=nil;return (id<MTLComputePipelineState>)p1547_compute_alias(owner);
  }
  p1547_compute_misses++;
 }
 NmbComputePipeline *handle=nmb_compute_pipeline_new_with_options(gDevice,[(NBFunction *)function handle],&creation);gTimePipeline.add(pipelineBegan);
 if(!handle)return failWith<id<MTLComputePipelineState>>(error,@"compute pipeline",nil);
 NBComputePipeline *state=[NBComputePipeline new];state.handle=handle;gPipelines++;
 if(eligible){NBComputePipeline *owner=p1547_compute_keep(canonical,state);if(owner)state=p1547_compute_alias(owner);}
 if(error)*error=nil;return (id<MTLComputePipelineState>)state;
}
- (id<MTLComputePipelineState>)newComputePipelineStateWithDescriptor:(MTLComputePipelineDescriptor *)d options:(MTLPipelineOption)options
                                                       reflection:(MTLAutoreleasedComputePipelineReflection *)reflection error:(NSError **)error {
 if(reflection)*reflection=nil;
 NmbComputePipelineDescriptor p={};std::vector<NmbFunction *> linked,privateLinked;
 if(!computeDescriptor(d,&p,linked,privateLinked,error))return nil;
 std::vector<NmbBinaryArchive *> archives;
 if(!pipelineArchives(d.binaryArchives,archives,error))return nil;
 const NmbPipelineOptions creation={(uint64_t)options,archives.data(),archives.size()};
 P141Scope p141_measure(p15371_poster_target()?6:2);const uint64_t pipelineBegan=nowUs();
 NmbComputePipeline *handle=nmb_compute_pipeline_new_with_descriptor(gDevice,&p,&creation);gTimePipeline.add(pipelineBegan);
 if(!handle)return failWith<id<MTLComputePipelineState>>(error,@"compute pipeline",nil);
 NBComputePipeline *state=[NBComputePipeline new];state.handle=handle;state.label=d.label;gPipelines++;
 if(error)*error=nil;return (id<MTLComputePipelineState>)state;
}
- (id<MTLRenderPipelineState>)newRenderPipelineStateWithDescriptor:(MTLRenderPipelineDescriptor *)d error:(NSError **)error {
 return [(id<MTLDevice>)self newRenderPipelineStateWithDescriptor:d options:MTLPipelineOptionNone reflection:nil error:error];
}
- (id<MTLRenderPipelineState>)newRenderPipelineStateWithDescriptor:(MTLRenderPipelineDescriptor *)d options:(MTLPipelineOption)options
                                                        reflection:(MTLAutoreleasedRenderPipelineReflection *)reflection error:(NSError **)error {
 if(reflection)*reflection=nil;
 if(p15371_poster_target()){
  static std::atomic<unsigned> p1542_pipeline_calls{0};
  unsigned n=p1542_pipeline_calls.fetch_add(1)+1;
  if(n<=4 || n%128==0)NBSAY(@"p1542-poster-backend: pid=%d proc=%s backend=metal_vk stage=render_pipeline calls=%u ticks=%llu",getpid(),getprogname(),n,(unsigned long long)mach_absolute_time());
  p141_report(); /* pipeline-only clients need not commit to report evidence */
 }
 auto *p=new NmbRenderPipelineDescriptor();
 if(!renderDescriptor(d,p,error)){delete p;return nil;}
 std::vector<NmbBinaryArchive *> archives;
 if(!pipelineArchives(d.binaryArchives,archives,error)){delete p;return nil;}
 const NmbPipelineOptions creation={(uint64_t)options,archives.data(),archives.size()};
 P141Scope p141_measure(2);const uint64_t pipelineBegan=nowUs();
 bool poster=p15371_poster_target(),efficiency=p1547_efficiency_target();
 bool enabled=efficiency || (poster && p141_read_int("kern.hakios.p15371_poster")==1);
 if(poster && !enabled && p15371_render_live.load())p15371_clear_render();
 bool eligible=enabled && !options && !reflection && archives.empty();
 NBFunction *vertex=(NBFunction *)d.vertexFunction,*fragment=(NBFunction *)d.fragmentFunction;
 if(efficiency){vertex=vertex.p1547_owner?:vertex;fragment=fragment.p1547_owner?:fragment;}
 if(eligible){
  NBRenderPipeline *owner=p15371_find_render(*p,vertex,fragment);
  if(owner){
   delete p;uint64_t hits=p15371_cache_hits.fetch_add(1)+1;gTimePipeline.add(pipelineBegan);
   if(hits<=4)NBSAY(@"p15371-metal-hit: pid=%d proc=%s ticks=%llu hits=%llu avoided_compile=1 scope=exact_live_function_pipeline",getpid(),getprogname(),(unsigned long long)mach_absolute_time(),(unsigned long long)hits);
   if(error)*error=nil;return (id<MTLRenderPipelineState>)p15371_alias(owner);
  }
  p15371_cache_misses++;
 }else if(poster)p15371_cache_bypass++;
 const NBCost costBegan=NBCost::now();
 NmbRenderPipeline *handle=nmb_render_pipeline_new_with_options(gDevice,p,&creation);gTimePipeline.add(pipelineBegan);
 journalRenderPipeline(d,pipelineBegan,handle?nullptr:nmb_last_error(),gJournalPath.empty()?std::string():NBCost::now().since(costBegan));
 if(!handle){delete p;return failWith<id<MTLRenderPipelineState>>(error,@"render pipeline",nil);}
 NBRenderPipeline *state=[NBRenderPipeline new];state.handle=handle;gPipelines++;
 if(eligible && (efficiency || p141_read_int("kern.hakios.p15371_poster")==1)){
  NBRenderPipeline *owner=p15371_store_render(*p,vertex,fragment,state);
  if(owner)state=p15371_alias(owner);
 }
 delete p;if(error)*error=nil;return (id<MTLRenderPipelineState>)state;
}
// The asynchronous forms make the pipeline on the caller's thread and call the handler before returning, as the library's
// newFunctionWithName:constantValues:completionHandler: does (RenderBox's pipeline loader, Core Image's bilateral solver).
- (void)newRenderPipelineStateWithDescriptor:(MTLRenderPipelineDescriptor *)d completionHandler:(MTLNewRenderPipelineStateCompletionHandler)handler {
 NSError *error=nil;id<MTLRenderPipelineState> state=[(id<MTLDevice>)self newRenderPipelineStateWithDescriptor:d error:&error];
 handler(state,error);
}
- (void)newRenderPipelineStateWithDescriptor:(MTLRenderPipelineDescriptor *)d options:(MTLPipelineOption)options
                           completionHandler:(MTLNewRenderPipelineStateWithReflectionCompletionHandler)handler {
 NSError *error=nil;id<MTLRenderPipelineState> state=[(id<MTLDevice>)self newRenderPipelineStateWithDescriptor:d options:options reflection:nil error:&error];
 handler(state,nil,error);
}
- (void)newComputePipelineStateWithFunction:(id<MTLFunction>)function completionHandler:(MTLNewComputePipelineStateCompletionHandler)handler {
 NSError *error=nil;id<MTLComputePipelineState> state=[(id<MTLDevice>)self newComputePipelineStateWithFunction:function error:&error];
 handler(state,error);
}
- (void)newComputePipelineStateWithFunction:(id<MTLFunction>)function options:(MTLPipelineOption)options
                          completionHandler:(MTLNewComputePipelineStateWithReflectionCompletionHandler)handler {
 NSError *error=nil;id<MTLComputePipelineState> state=[(id<MTLDevice>)self newComputePipelineStateWithFunction:function options:options reflection:nil error:&error];
 handler(state,nil,error);
}
// MoltenVK makes every compute pipeline this way (MVKComputePipelineCompiler) and waits for the handler: left to _MTLDevice's own
// method, the handler was never called and RetroArch waited for its first compute pipeline for good.
- (void)newComputePipelineStateWithDescriptor:(MTLComputePipelineDescriptor *)d options:(MTLPipelineOption)options
                            completionHandler:(MTLNewComputePipelineStateWithReflectionCompletionHandler)handler {
 NSError *error=nil;id<MTLComputePipelineState> state=[(id<MTLDevice>)self newComputePipelineStateWithDescriptor:d options:options reflection:nil error:&error];
 handler(state,nil,error);
}
// SPI: a precompiled pipeline library (RenderBox.framework/default.pipelinelib) holds Apple GPU binaries. None is opened; the caller logs the
// error and builds its pipelines from the shader library instead (RB::Device::render_pipeline_state).
- (id)newPipelineLibraryWithFilePath:(NSString *)path error:(NSError **)error {
 p141_pipelineRefused++;
 if(error)*error=nbError([NSString stringWithFormat:@"no pipeline library on this GPU: %@",path.lastPathComponent]);
 return nil;
}
- (id<MTLBinaryArchive>)newBinaryArchiveWithDescriptor:(MTLBinaryArchiveDescriptor *)d error:(NSError **)error {
 if(d.url && !d.url.isFileURL){if(error)*error=nbError(@"a file URL is required");return nil;}
 NmbBinaryArchive *handle=nmb_binary_archive_new(gDevice,d.url?d.url.fileSystemRepresentation:nullptr);
 if(!handle)return failWith<id<MTLBinaryArchive>>(error,@"binary archive",nil);
 NBBinaryArchive *archive=[NBBinaryArchive new];archive.handle=handle;if(error)*error=nil;return (id<MTLBinaryArchive>)archive;
}
- (NSUInteger)requiredLinearTextureBytesPerRowForDescriptor:(MTLTextureDescriptor *)d {
 const uint64_t row=nmb_device_linear_bytes_per_row(gDevice,d.pixelFormat,d.width);
 if(!row)NBLOG(@"native-metal: requiredLinearTextureBytesPerRow: %@",lastError());
 return row;
}
- (id<MTLSamplerState>)newSamplerStateWithDescriptor:(MTLSamplerDescriptor *)d {
 NmbSamplerDescriptor s={(uint64_t)d.minFilter,(uint64_t)d.magFilter,(uint64_t)d.mipFilter,(uint64_t)d.sAddressMode,(uint64_t)d.tAddressMode,(uint64_t)d.rAddressMode,
     (uint64_t)d.borderColor,(uint64_t)d.normalizedCoordinates,d.maxAnisotropy,(uint64_t)d.compareFunction,(uint64_t)d.lodAverage,d.lodMinClamp,d.lodMaxClamp};
 unsigned id75=p1575Collections()?++p1575SamplerIds:0;if(id75>16)id75=0;
 uint64_t began75=id75?nowUs():0;
 NmbSampler *handle=nmb_sampler_new(gDevice,&s);
 if(id75){char line[256];snprintf(line,sizeof(line),"p1575-vt-sampler: pid=%d id=%u event=create us=%llu ok=%u min=%llu mag=%llu mip=%llu normalized=%llu aniso=%llu",getpid(),id75,(unsigned long long)(nowUs()-began75),(unsigned)(handle!=nullptr),(unsigned long long)s.min_filter,(unsigned long long)s.mag_filter,(unsigned long long)s.mip_filter,(unsigned long long)s.normalized,(unsigned long long)s.max_anisotropy);p1575NativeRow(line);}
 if(id75){
  uint32_t lo77=0,hi77=0;memcpy(&lo77,&s.lod_min,sizeof(lo77));memcpy(&hi77,&s.lod_max,sizeof(hi77));
  char line[256];snprintf(line,sizeof(line),"p1577-sampler-key: pid=%d id=%u address=%llu/%llu/%llu border=%llu compare=%llu lod_average=%llu lod_bits=%08x/%08x scope=remaining_bridge_fields",getpid(),id75,(unsigned long long)s.s_address,(unsigned long long)s.t_address,(unsigned long long)s.r_address,(unsigned long long)s.border_color,(unsigned long long)s.compare,(unsigned long long)s.lod_average,(unsigned)lo77,(unsigned)hi77);p1575NativeRow(line);
 }
 if(!handle){NBLOG(@"native-metal: sampler refused: %@",lastError());return nil;}
 NBSampler *sampler=[NBSampler new];sampler.handle=handle;sampler.p1575Id=id75;sampler.p1575Born=began75;return (id<MTLSamplerState>)sampler;
}
- (id<MTLDepthStencilState>)newDepthStencilStateWithDescriptor:(MTLDepthStencilDescriptor *)d {
 auto face=[](MTLStencilDescriptor *s)->NmbStencil {
  return {(uint64_t)s.stencilCompareFunction,(uint64_t)s.stencilFailureOperation,(uint64_t)s.depthFailureOperation,(uint64_t)s.depthStencilPassOperation,s.readMask,s.writeMask};
 };
 NmbDepthStencilDescriptor s={(uint64_t)d.depthCompareFunction,(uint64_t)d.depthWriteEnabled,face(d.frontFaceStencil),face(d.backFaceStencil)};
 NmbDepthStencil *handle=nmb_depth_stencil_new(gDevice,&s);
 if(!handle){NBLOG(@"native-metal: depth/stencil state refused: %@",lastError());return nil;}
 NBDepthStencil *state=[NBDepthStencil new];state.handle=handle;return (id<MTLDepthStencilState>)state;
}
@end

// The device queries the runtime answers (nmb_device_answer_selector), as methods of the device class. One without an argument is read once
// and installed only where the device has an answer of its own; one with an argument asks the runtime once per argument and keeps the answer
// (every answer is a fixed property of the device; QuartzCore asks thousands a second while the screen moves), and a refusal answers 0/NO
// with the reason logged once.
static std::unordered_map<SEL,uint64_t> gAnswers;
static NSUInteger countAnswer(id,SEL cmd) {return (NSUInteger)gAnswers.at(cmd);}
static BOOL flagAnswer(id,SEL cmd) {return gAnswers.at(cmd)!=0;}
static uint64_t askAnswer(SEL cmd,NSUInteger arg) {
 static std::mutex lock;
 static std::unordered_map<SEL,std::unordered_map<NSUInteger,uint64_t>> kept;
 {std::lock_guard<std::mutex> hold(lock);
  auto answers=kept.find(cmd);
  if(answers!=kept.end()){auto answer=answers->second.find(arg);if(answer!=answers->second.end())return answer->second;}}
 uint64_t value=0;
 if(!nmb_device_answer(gDevice,sel_getName(cmd),arg,&value)){NBLOG(@"native-metal: %s(%lu): %@",sel_getName(cmd),(unsigned long)arg,lastError());value=0;}
 std::lock_guard<std::mutex> hold(lock);
 kept[cmd][arg]=value;
 return value;
}
static NSUInteger countArgAnswer(id,SEL cmd,NSUInteger arg) {return (NSUInteger)askAnswer(cmd,arg);}
static BOOL flagArgAnswer(id,SEL cmd,NSUInteger arg) {return askAnswer(cmd,arg)!=0;}
static void installAnswers(Class cls) {
 uint32_t kind=0;
 for(size_t i=0;const char *name=nmb_device_answer_selector(i,&kind);i++) {
  SEL sel=sel_registerName(name);uint64_t value=0;
  switch(kind) {
  case NMB_ANSWER_COUNT: case NMB_ANSWER_FLAG:
   if(!nmb_device_answer(gDevice,name,0,&value)){NBLOG(@"native-metal: no device answer: %@",lastError());continue;}
   // Extended-range 10-bit (XR10) framebuffers are withheld: this display chain presents 8-bit BGRX scanout only. The render server picks its
   // wide-gamut 64-bit (and Apple-compressed) framebuffer when a device offers them, and the display driver could not show it (int-089: the
   // swap's surface was '&w4a', 8 bytes per pixel, and every swap was refused).
   // Scion: withheld from the render server only. A client's CAMetalLayer with an extended-range format (ClockKitUI's, for
   // the Astronomy wallpaper) is refused with CAMetalLayerInvalid "unsupported extended range format" when the device says no.
   if(!strcmp(name,"supportsExtendedXR10Formats") && !strcmp(getprogname(),"backboardd"))value=0;
   gAnswers[sel]=value;
   // Scion: replaced, not added: the class may be the plug-in's own (native_bridge_metal_adopt), which has methods of these names already
   class_replaceMethod(cls,sel,kind==NMB_ANSWER_COUNT?(IMP)countAnswer:(IMP)flagAnswer,kind==NMB_ANSWER_COUNT?"Q16@0:8":"B16@0:8");
   break;
  case NMB_ANSWER_COUNT_ARG: class_replaceMethod(cls,sel,(IMP)countArgAnswer,"Q24@0:8Q16");break;
  case NMB_ANSWER_FLAG_ARG: class_replaceMethod(cls,sel,(IMP)flagArgAnswer,"B24@0:8Q16");break;
  }
 }
}

// Scion: _MTLDevice's own -limits answers a struct of the base class's (_limits), which the target's -initLimits fills from an Apple
// GPU's profile and this device leaves empty (initLimits). PhotosUICore sizes the images it redraws for Metal by its maxTextureWidth2D and
// maxTextureHeight2D (PXGMetalCompatibleImageByRedrawingCGImage) and threw at 0 ("!PXPixelSizeAreaIsZero(roundedSize)"). Each field named
// as one of the counts the runtime answers (installAnswers) takes that answer, maxBufferLength the device's; the others stay 0. A layout
// this does not know (a field of another type) leaves the rest alone.
static void fillBaseLimits(id object) {
 Ivar ivar=class_getInstanceVariable(object_getClass(object),"_limits");
 const char *type=ivar?ivar_getTypeEncoding(ivar):nullptr;
 const char *p=type&&type[0]=='{'?strchr(type,'='):nullptr;
 if(!p)return;
 uint8_t *base=(uint8_t *)(__bridge void *)object+ivar_getOffset(ivar);
 size_t offset=0;unsigned filled=0;
 for(p++;*p=='"';) {
  const char *end=strchr(p+1,'"');
  if(!end||(end[1]!='I'&&end[1]!='Q'&&end[1]!='f'))break;
  const std::string name(p+1,end-p-1);const char kind=end[1];const size_t size=kind=='Q'?8:4;
  p=end+2;offset=(offset+size-1)&~(size-1);
  uint64_t value=0;bool known=false;
  if(name=="maxBufferLength"){value=nmb_device_max_buffer_length(gDevice);known=value!=0;}
  else if(kind!='f'){auto it=gAnswers.find(sel_registerName(name.c_str()));if(it!=gAnswers.end()){value=it->second;known=true;}}
  if(known){
   if(size==8)*(uint64_t *)(base+offset)=value;else *(uint32_t *)(base+offset)=(uint32_t)std::min<uint64_t>(value,UINT32_MAX);
   filled++;
  }
  offset+=size;
 }
 NBLOG(@"native-metal: %u of _MTLDevice's limits filled from the runtime's answers",filled);
}

// Scion: the runtime's device, opened once per process (the first half of what native_bridge_metal_open did).
static thread_local struct p1274_stage p1274OpenStages[23];
static thread_local struct p1275_usage p1275OpenUsage[23];
static thread_local int p1275LockFd=-1;
static thread_local bool p1275Detailed;
static thread_local bool p12751Detailed;
static thread_local bool p1564Coordinated,p1564Observe;
static thread_local uint64_t p1564Stages[23];
/* Use the plugin logger directly for new routine rows. NBSAY itself
 * adds NSLog before the hook; that would duplicate the one-sink path. */
static void p1564Routine(const char *line){
 if(native_bridge_metal_log_hook)native_bridge_metal_log_hook(line);
 else NSLog(@"%s",line);
}
static bool p1565OpenEnabled(){
 static const bool on=[] {
  if(!p1565_poster_rank(getprogname()))return false;
  char args[4096]={};size_t n=sizeof(args)-1;
  if(sysctlbyname("kern.bootargs",args,&n,nullptr,0)!=0 || n>=sizeof(args))return false;
  args[n]=0;return (s9_has_boot_flag(args,"c65=1")!=0 || (s9_has_boot_flag(args,"c66=1")!=0 || (s9_has_boot_flag(args,"c67=1")!=0 || s9_has_boot_flag(args,"c68=1")!=0)));
 }();return on;
}
static bool p1571OpenEnabled(){
 static const bool on=[] {
  if(p1565_poster_rank(getprogname())<2)return false;
  char args[4096]={};size_t n=sizeof(args)-1;
  return sysctlbyname("kern.bootargs",args,&n,nullptr,0)==0 && n<sizeof(args) && s9_has_boot_flag(args,"c68=1");
 }();return on;
}
static bool p1564OpenEnabled(){
 static const bool on=[] {
  if(!p1564_poster_name(getprogname()))return false;
  char args[4096]={};size_t n=sizeof(args)-1;
  if(sysctlbyname("kern.bootargs",args,&n,nullptr,0)!=0 || n>=sizeof(args))return false;
  args[n]=0;return s9_has_boot_flag(args,"c64=1")!=0 || (s9_has_boot_flag(args,"c65=1")!=0 || (s9_has_boot_flag(args,"c66=1")!=0 || (s9_has_boot_flag(args,"c67=1")!=0 || s9_has_boot_flag(args,"c68=1")!=0)));
 }();
 return on;
}
struct p12751_user_stage {uint64_t at,cpu;struct p1275_usage usage;uint32_t images;bool accepted;};
static thread_local struct p12751_user_stage p12751Stages[23];
static void p1275Unlock(){if(p1275LockFd>=0){close(p1275LockFd);p1275LockFd=-1;}p1564Coordinated=false;}
struct P1564OpenRelease {~P1564OpenRelease(){p1275Unlock();p1564Observe=false;}};
/* Read-only advisory lock on the existing root-owned ICD inode. No
 * shared writable path, no lock-file creation, no forced unlock. */
static void p1275Coordinate(const char *loader,unsigned flags){
 unsigned phase=p1565_open_phase(p1565OpenEnabled(),getprogname(),nowUs());
 if(!phase)phase=p1571_open_phase(p1565OpenEnabled(),p1571OpenEnabled(),getprogname(),nowUs());
 if(unsigned native73=p1573_native_phase(p1571OpenEnabled(),getprogname(),nowUs()))phase=native73;
 const bool paired=phase || p1564_open_window(p1564OpenEnabled(),getprogname(),nowUs());
 if((!(flags&4u) && !paired) || !loader || (strcmp(loader,"/redwood/lib/libvulkan_panfrost.dylib") &&
      strcmp(loader,"/redwood/lib/libvulkan_panfrost_opt.dylib")))return;
 const char *name=getprogname();if(!name)return;
 const char *const eligible[]={"PosterBoard","CollectionsPoster","PridePosterExtension","EmojiPosterExtension","GradientPosterExtension"};
 bool allowed=false;for(const char *p:eligible)if(!strcmp(name,p))allowed=true;
 if(!allowed && !phase)return;
 uint64_t start=mach_absolute_time(),began=nowUs();unsigned outcome=3,step=1;int fault=0;
 /* The existing signed plugin file is common to stock and opt ICDs.
  * Never create a lock file or change permissions; inability to open
  * or validate it is a normal fail-open, not permission to bypass. */
 const char *lockpath=phase?"/redwood/lib/HakiosMetal.bundle/HakiosMetalVK.dylib":loader;
 int fd=open(lockpath,O_RDONLY|O_NOFOLLOW|O_CLOEXEC);
 if(fd<0)fault=errno;
 if(fd>=0){
  struct stat st={};
  step=2;int stat_result=fstat(fd,&st);if(stat_result)fault=errno;
  if(!stat_result && S_ISREG(st.st_mode) && st.st_uid==0 && !(st.st_mode&0022)){
   step=4;
   for(;;){
    if(phase ? !p1565_wait(phase,began,nowUs()) : paired ? !p1564_lock_wait(began,nowUs()) : !(p1275_flags()&4u)){outcome=paired?2:4;break;}
    if(!flock(fd,LOCK_EX|LOCK_NB)){p1275LockFd=fd;fd=-1;outcome=1;p1564Coordinated=paired;fault=0;break;}
    fault=errno;
    if(fault!=EWOULDBLOCK && fault!=EAGAIN && fault!=EINTR)break;
    if(nowUs()-began>=1800000ull){outcome=2;break;}
    usleep(20000);
   }
  }else if(!stat_result){step=3;}
  if(fd>=0)close(fd);
 }
 if(phase){
  char line[224];snprintf(line,sizeof(line),"p1565-open-coord: pid=%d phase=%u outcome=%u step=%u errno=%d wait_us=%llu held=%u scope=common_readonly_inode",getpid(),phase,outcome,step,fault,(unsigned long long)(nowUs()-began),(unsigned)p1564Coordinated);
  p1564Routine(line);
 }
 if(paired){
  char line[192];snprintf(line,sizeof(line),"p1564-open-coord: pid=%d outcome=%u wait_us=%llu held=%u scope=bounded_poster_native_open",getpid(),outcome,(unsigned long long)(nowUs()-began),(unsigned)p1564Coordinated);
  p1564Routine(line);
 }
 (void)p1274_emit(6,102,outcome,mach_absolute_time()-start,0,0,start,0);
}
static void p12751_stage_observe(unsigned stage,bool begin,bool success){
 if(!p12751Detailed)return;
 auto &s=p12751Stages[stage];
 if(begin){
  s={};s.at=mach_absolute_time();s.cpu=p1274_thread_ns();
  s.usage=p1275_usage_now();s.images=_dyld_image_count();
  uint64_t v[12]={0,stage,s.at,0,0,0,0,0,s.images,0,0,0};
  s.accepted=sysctlbyname("kern.hakios.p12751_stage_event",NULL,NULL,v,sizeof(v))==0;
 }else if(s.at){
  uint64_t end=mach_absolute_time(),cpu=p1274_thread_ns();
  auto u=p1275_usage_now();uint32_t images=_dyld_image_count();
  bool valid=s.usage.valid && u.valid && u.user>=s.usage.user && u.sys>=s.usage.sys &&
    u.minflt>=s.usage.minflt && u.majflt>=s.usage.majflt;
  uint64_t delta=cpu==UINT64_MAX||s.cpu==UINT64_MAX||cpu<s.cpu?UINT64_MAX:cpu-s.cpu;
  uint64_t v[12]={1,stage,s.at,delta,valid?u.user-s.usage.user:0,valid?u.sys-s.usage.sys:0,
    valid?u.minflt-s.usage.minflt:0,valid?u.majflt-s.usage.majflt:0,s.images,images,success?1u:0u,valid?1u:0u};
  bool kept=s.accepted && sysctlbyname("kern.hakios.p12751_stage_event",NULL,NULL,v,sizeof(v))==0;
  // One key completion per cold open; raw fallback is available even when
  // sandbox denies advisory sysctl. No re-open, no polling, no synthetic calls.
  if(stage==7 || stage==11 || stage==8)
   NBSAY(@"P12751 stage=%u pid=%d tid=%u start=%llu end=%llu cpu_ns=%llu images=%u/%u user_us=%llu sys_us=%llu faults=%llu/%llu ok=%u valid=%u kept=%u",
    stage,getpid(),threadIdLow(),(unsigned long long)s.at,(unsigned long long)end,(unsigned long long)delta,
    s.images,images,(unsigned long long)v[4],(unsigned long long)v[5],(unsigned long long)v[6],(unsigned long long)v[7],
    success?1:0,valid?1:0,kept?1:0);
  s={};
 }
}
static void p1274OpenObserver(uint32_t stage,uint32_t begin,uint32_t success) {
 struct Query76 {uint64_t began,wall,count,failed;};
 static thread_local Query76 query76[4];
 struct Phase77 {uint64_t at,cpu,wall,cpu_ns,count,fail,invalid;};
 static thread_local Phase77 phase77[83];
 static thread_local uint64_t stage8wall76,stage8cpu76;
 if((stage>=32 && stage<=54) || (stage>=60 && stage<=114)){
  if(!stage8wall76)return;
  auto &p=phase77[stage-32];
  if(begin){p.at=nowUs();p.cpu=p1274_thread_ns();}
  else if(p.at){
   uint64_t now=nowUs(),cpu=p1274_thread_ns();
   p.wall+=now-p.at;p.count++;p.fail+=!success;
   if(cpu==UINT64_MAX || p.cpu==UINT64_MAX || cpu<p.cpu)p.invalid++;
   else p.cpu_ns+=cpu-p.cpu;
   p.at=0;
  }
  return;
 }
 if(stage>=26 && stage<=29){
  if(!stage8wall76)return;
  auto &q=query76[stage-26];
  if(begin)q.began=nowUs();
  else if(q.began){q.wall+=nowUs()-q.began;q.count++;q.failed+=!success;q.began=0;}
  return;
 }
 if(stage==8 && p1571OpenEnabled()){
  if(begin){for(auto &q:query76)q={};for(auto &p:phase77)p={};stage8wall76=nowUs();stage8cpu76=p1274_thread_ns();}
  else if(stage8wall76){
   uint64_t wall=nowUs()-stage8wall76,cpu=p1274_thread_ns();
   uint64_t delta=cpu==UINT64_MAX || stage8cpu76==UINT64_MAX || cpu<stage8cpu76?UINT64_MAX:cpu-stage8cpu76;
   char line[384];snprintf(line,sizeof(line),"p1576-native-query: pid=%d wall_us=%llu thread_cpu_ns=%llu features=%llu/%llu/%llu properties=%llu/%llu/%llu formats=%llu/%llu/%llu extensions=%llu/%llu/%llu scope=count_wall_us_fail_not_all_stage8",getpid(),(unsigned long long)wall,(unsigned long long)delta,
    (unsigned long long)query76[0].count,(unsigned long long)query76[0].wall,(unsigned long long)query76[0].failed,
    (unsigned long long)query76[1].count,(unsigned long long)query76[1].wall,(unsigned long long)query76[1].failed,
    (unsigned long long)query76[2].count,(unsigned long long)query76[2].wall,(unsigned long long)query76[2].failed,
    (unsigned long long)query76[3].count,(unsigned long long)query76[3].wall,(unsigned long long)query76[3].failed);
   stage8wall76=0;p1575NativeRow(line);
   for(unsigned i=0;i<83;i++)if(phase77[i].count){
    const auto &p=phase77[i];
    char detail[240];snprintf(detail,sizeof(detail),"%s: pid=%d stage=%u count=%llu wall_us=%llu thread_cpu_ns=%llu fail=%llu cpu_invalid=%llu scope=actual_runtime_section",i<10?"p1577-native-phase":(i<23?"p1578-native-phase":(i<50?"p1579-native-phase":(i<77?"p1580-native-phase":"p1581-native-phase"))),getpid(),i+32,(unsigned long long)p.count,(unsigned long long)p.wall,(unsigned long long)p.cpu_ns,(unsigned long long)p.fail,(unsigned long long)p.invalid);
    p1575NativeRow(detail);
   }
  }
 }
 if(stage>=23 && stage<=25){
  // Exact Vulkan create/enumerate calls, first occurrence only.
  static thread_local uint64_t start75[3];
  if(begin)start75[stage-23]=nowUs();
  else if(start75[stage-23]){
   char line[192];snprintf(line,sizeof(line),"p1575-native-icd: pid=%d stage=%u elapsed_us=%llu ok=%u scope=actual_vulkan_call",getpid(),stage,(unsigned long long)(nowUs()-start75[stage-23]),success);p1575NativeRow(line);
   start75[stage-23]=0;
  }
  return;
 }
 if(stage<7 || stage>22 || stage==20 || stage==21)return;
 if(p1564Observe && (stage==7 || stage==8 || stage==11 || stage==13 || stage==19 || (p1571OpenEnabled() && stage>=9))){
  if(begin)p1564Stages[stage]=nowUs();
  else if(p1564Stages[stage]){
   char line[192];snprintf(line,sizeof(line),"p1564-open-stage: pid=%d stage=%u elapsed_us=%llu ok=%u scope=native_open_wall",getpid(),stage,(unsigned long long)(nowUs()-p1564Stages[stage]),success);
   p1564Routine(line);
   p1564Stages[stage]=0;
  }
 }
 p12751_stage_observe(stage,begin!=0,success!=0);
 if(begin){
  p1274OpenStages[stage]=p1274_stage_begin();
  p1275OpenUsage[stage]={};
  if(p1275Detailed && (stage==7 || stage==11 || stage==13 || stage==19)){
   p1275OpenUsage[stage]=p1275_usage_now();
   if(p1274OpenStages[stage].at)(void)p1274_emit(6,103,stage,p1274OpenStages[stage].at,0,0,0,0);
  }
 }else{
  p1274_stage_end(p1274OpenStages[stage],stage,success);
  if(p1275OpenUsage[stage].valid)p1275_usage_end(p1275OpenUsage[stage],stage,p1274OpenStages[stage].at);
  if(stage==7 && !p1564Coordinated)p1275Unlock();
 }
}
static bool openRuntimeDevice(const char *loader,const char *cache,uint64_t registryID,void (*missing)(const char *,const char *)) {
 if(gDevice)return true;
 P1564OpenRelease release;
 unsigned phase=p1565_open_phase(p1565OpenEnabled(),getprogname(),nowUs());
 if(!phase)phase=p1571_open_phase(p1565OpenEnabled(),p1571OpenEnabled(),getprogname(),nowUs());
 if(unsigned native73=p1573_native_phase(p1571OpenEnabled(),getprogname(),nowUs()))phase=native73;
 p1564Observe=phase || p1564_open_window(p1564OpenEnabled(),getprogname(),nowUs());
 gMissing=missing;gInFlight=[NSMutableSet set];
 struct p1274_stage t=p1274_stage_begin();
 unsigned mode=p1275_mode();unsigned flags=mode?mode-1:0;
 p1275Detailed=mode && t.at;
 p12751Detailed=p12751_boot_mode()>=0 && (p1274_user_observing() || (p12741_user_state()<0 && clock_gettime_nsec_np(CLOCK_UPTIME_RAW)<225000000000ull));
 if(p1275Detailed || p12751Detailed){
  p1275Coordinate(loader,flags);
  /* Recheck OFF lease after any wait. A wake/timeout must not start an
   * experimental lazy load after the relevant mode has disappeared. */
  unsigned current=p1275_mode();
  flags=current?current-1:0;
  (void)p1274_emit(6,104,mode,flags,0,0,0,0);
  gDevice=nmb_device_open_observed_mode(loader,cache,p1274OpenObserver,flags|16u|(p1571OpenEnabled()?32u:0u));
 }else{
  if(p1564Observe)p1275Coordinate(loader,0);
  if(p1564Observe && p1571OpenEnabled())gDevice=nmb_device_open_observed_mode(loader,cache,p1274OpenObserver,16u|32u);
  else gDevice=(t.at || p1564Observe)?nmb_device_open_observed(loader,cache,p1274OpenObserver):nmb_device_open(loader,cache);
 }
 p1275Unlock();p1275Detailed=false;p12751Detailed=false;p1564Observe=false;
 p1274_stage_end(t,5,gDevice!=nullptr);
 if(!gDevice){NBLOG(@"native-metal: device refused: %s",nmb_last_error());return false;}
 gLoaderPath=loader;
 if(cache){gJournalPath=std::string(cache)+"/pipelines.log";gJournalBegan=nowUs();}
 char name[128]={};nmb_device_name(gDevice,name,sizeof name);gName=[NSString stringWithUTF8String:name];gRegistryID=registryID;
 // The target families supportsFamily: answers true, with the rows of Apple's tables the device does not meet in them (nmb_device_family_waivers).
 {char waived[4096]={};nmb_device_family_waivers(gDevice,waived,sizeof waived);
  for(char *line=waived,*next;*line;line=next){next=strchr(line,'\n');if(next)*next++=0;else next=line+strlen(line);journal(std::string("F ")+line);}}
 return true;
}

// Scion: this file's device methods and the runtime's answers, put on a device class (the second half of what native_bridge_metal_open
// did). Replaced rather than added, so that the class can be one that has methods of these names already (native_bridge_metal_adopt).
static void installDeviceMethods(Class cls) {
 unsigned count=0;Method *methods=class_copyMethodList([NBDeviceMethods class],&count);
 for(unsigned i=0;i<count;i++)class_replaceMethod(cls,method_getName(methods[i]),method_getImplementation(methods[i]),method_getTypeEncoding(methods[i]));
 free(methods);installAnswers(cls);
}

extern "C" id native_bridge_metal_open(const char *loader,const char *cache,uint64_t registryID,void (*missing)(const char *,const char *)) {
 if(gDeviceObject)return gDeviceObject;
 if(!openRuntimeDevice(loader,cache,registryID,missing))return nil;
 Class base=objc_getClass("_MTLDevice");
#if !TARGET_OS_IPHONE
 // Host instrument: on NSObject every selector a client sends that this file lacks reaches the missing hook, instead of the host's
 // own _MTLDevice implementation.
 if(getenv("NMB_DEVICE_BASE_NSOBJECT"))base=[NSObject class];
#endif
#if TARGET_OS_IPHONE
 // The target's base class ABI (iPadOS 17.7.11): the dynamic subclass adds no instance variables.
 // Scion: iOS 16.5's _MTLDevice is not iPadOS 17.7.11's 536 bytes, and the subclass adds no instance variables, so its size is only
 // said, not required.
 if(!base){NBLOG(@"native-metal: this system has no _MTLDevice");return nil;}
 NSLog(@"native-metal: _MTLDevice is %zu bytes here",class_getInstanceSize(base));
#endif
 if(!base)base=[NSObject class];
 Class cls=objc_allocateClassPair(base,"NativeBridgeMetalDevice",0);if(!cls)return nil;
 installDeviceMethods(cls);class_addProtocol(cls,@protocol(MTLDevice));
 // The original registration (_MTLAddDevice) asserts that a plugin's device conforms to Metal's private device protocol as well; the target's own
 // drivers get it from their IOGPU base class. Conformance only answers conformsToProtocol:, the methods are still looked up one by one.
 if(Protocol *spi=objc_getProtocol("MTLDeviceSPI"))class_addProtocol(cls,spi);
 objc_registerClassPair(cls);
 gDeviceObject=[cls new];
 fillBaseLimits(gDeviceObject);
 return gDeviceObject;
}

// Scion: the runtime's device for an object Metal holds already. The plug-in (HakiosMetalVK.mm) gives a process it shows the device an
// object of its own class at once, and loads this library only when that object is first asked for something only the runtime can
// answer; then this file's methods go onto that object's class, so the object Metal and the program hold IS the device from then on
// (every resource answers it as its -device). Its class is a subclass of _MTLDevice that declares MTLDevice and MTLDeviceSPI already.
extern "C" bool native_bridge_metal_adopt(id object,const char *loader,const char *cache,uint64_t registryID,void (*missing)(const char *,const char *)) {
 if(gDeviceObject)return gDeviceObject==object;
 if(!object || !openRuntimeDevice(loader,cache,registryID,missing))return false;
 bool trace75=p1571OpenEnabled();uint64_t stage75=trace75?nowUs():0;
 installDeviceMethods(object_getClass(object));
 uint64_t methods75=trace75?nowUs():0;
 gDeviceObject=object;
 fillBaseLimits(object);
 if(trace75){char line[192];snprintf(line,sizeof(line),"p1575-native-adopt: pid=%d methods_us=%llu limits_us=%llu scope=post_stage8",getpid(),(unsigned long long)(methods75-stage75),(unsigned long long)(nowUs()-methods75));p1575NativeRow(line);}
 watchDrawablePresents();
 p141_watchDrawables();
 return true;
}

// Bare AIR bitcode (no metallib wrapper), which Metal itself refuses: for the bridge's own fixtures only.
extern "C" id native_bridge_metal_library_with_air(const void *bytes,size_t length) {
 NmbLibrary *handle=gDevice?nmb_library_new(gDevice,bytes,length,true):nullptr;if(!handle)return nil;
 NBLibrary *library=[NBLibrary new];library.handle=handle;return library;
}
extern "C" bool native_bridge_metal_shader_cache_stats(NmbShaderCacheStats *out) {
 return gDevice && nmb_device_shader_cache_stats(gDevice,out);
}
extern "C" bool native_bridge_metal_work_stats(uint64_t out[10]) {
 return gDevice && nmb_device_work_stats(gDevice,out);
}

extern "C" size_t native_bridge_metal_status(char *out,size_t size) {
 std::lock_guard<std::mutex> lock(gProblemLock);
 return (size_t)snprintf(out,size,"c%llu/%llu d%llu p%llu x%llu R%llu D%llu F%llu M%llu C%llu B%llu %s | %s",(unsigned long long)gCommits.load(),(unsigned long long)gCommitFailures.load(),(unsigned long long)gCompleted.load(),
  (unsigned long long)gPipelines.load(),(unsigned long long)gProblems.load(),(unsigned long long)gPasses.load(),(unsigned long long)gDraws.load(),(unsigned long long)gFullScreenPasses.load(),(unsigned long long)(gBiggestPass.load()>>10),(unsigned long long)gDispatches.load(),(unsigned long long)gBlits.load(),gLastProblems[0],gLastProblems[1]);
}

static size_t native_bridge_metal_formats_locked(char *out,size_t size) {
 int n=snprintf(out,size,"tex x%llu s%llu/%llu p%llu f",(unsigned long long)gTextureRefusals.load(),(unsigned long long)gSurfaceTextures.load(),
              (unsigned long long)gSurfaceRefusals.load(),(unsigned long long)gSurfacePlanar.load());
 for(unsigned i=0;i<gFormatCount && n>0 && (size_t)n<size;i++)n+=snprintf(out+n,size-(size_t)n,"%u ",gFormats[i]);
 return n>0?(size_t)n:0;
}
// The benchmark's rows (native_bridge_metal_benchmark), kept for the telemetry table.
static std::mutex gBenchLock;
static char gBench[4][96];
static std::atomic<unsigned> gBenchRuns;
extern "C" size_t native_bridge_metal_benchmark(id device,const char *metallib,unsigned pairs,char *out,size_t size) {
 auto now=[]{return clock_gettime_nsec_np(CLOCK_UPTIME_RAW);};
 // the first run fills rows 0-1 (Y, Y1), a later one rows 2-3 (Z, Z1), so a busy and an idle run are both kept
 const unsigned base=gBenchRuns++?2u:0u;
 auto put=[&](unsigned row,const char *format,auto... args){std::lock_guard<std::mutex> lock(gBenchLock);snprintf(gBench[base+row],sizeof gBench[base+row],format,args...);
  if(base)gBench[base+row][0]='Z';};
 // compute: a dependent integer chain (no memory), 100M steps
 uint64_t t=now(),x=0x9e3779b97f4a7c15ull;
 for(uint32_t i=0;i<100000000u;i++){x^=x<<13;x^=x>>7;x^=x<<17;}
 const uint64_t computeUs=(now()-t)/1000;
 // first touch: 32 MiB of fresh anonymous memory (the tablet's free memory is small), one store per 4 KiB page (the kernel's fault and zero-fill), then four memsets of it
 const size_t bytes=32u<<20;
 uint64_t faultUs=0,fillUs=0,shaUs=0;
 void *m=mmap(nullptr,bytes,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANON,-1,0);
 if(m!=MAP_FAILED) {
  volatile uint8_t *b=(volatile uint8_t *)m;
  t=now();for(size_t at=0;at<bytes;at+=4096)b[at]=1;faultUs=(now()-t)/1000;
  t=now();for(int k=0;k<4;k++)memset(m,k,bytes);fillUs=(now()-t)/1000;
  unsigned char digest[CC_SHA256_DIGEST_LENGTH];
  t=now();CC_SHA256(m,(CC_LONG)(16u<<20),digest);shaUs=(now()-t)/1000;
  x^=digest[0];
  munmap(m,bytes);
 }
 put(0,"Y cpu=%llums(100M) fault=%lluus/32MiB=%lluns/pg fill=%lluMB/s sha=%lluMB/s %llx",(unsigned long long)(computeUs/1000),
  (unsigned long long)faultUs,(unsigned long long)(faultUs*1000/8192),(unsigned long long)(fillUs?4ull*32*1000000/fillUs:0),
  (unsigned long long)(shaUs?16ull*1000000/shaUs:0),(unsigned long long)(x&0xf));
 // pipelines: the host tool's pairs, in its order
 uint64_t made=0,refused=0,createUs=0,createMax=0,drawUs=0,drawMax=0,libraryUs=0;
 @autoreleasepool {
  id<MTLDevice> dev=(id<MTLDevice>)device;NSError *error=nil;
  t=now();
  id<MTLLibrary> qc=metallib?[dev newLibraryWithURL:[NSURL fileURLWithPath:@(metallib)] error:&error]:nil;
  libraryUs=(now()-t)/1000;
  if(qc) {
   NSArray<NSString *> *names=qc.functionNames;
   id<MTLCommandQueue> queue=[dev newCommandQueue];
   MTLTextureDescriptor *td=[MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm width:64 height:64 mipmapped:NO];
   td.usage=MTLTextureUsageRenderTarget;
   id<MTLTexture> target=[dev newTextureWithDescriptor:td];
   id<MTLBuffer> zeros=[dev newBufferWithLength:65536 options:MTLResourceStorageModeShared];
   unsigned n=0;
   for(NSString *name in names) {
    if(n>=pairs)break;
    id<MTLFunction> f=[qc newFunctionWithName:name];
    if(f.functionType!=MTLFunctionTypeVertex)continue;
    NSString *fragmentName=[name stringByReplacingOccurrencesOfString:@"_vert_" withString:@"_frag_"];
    if([fragmentName isEqualToString:name] || ![names containsObject:fragmentName])continue;
    ++n;
    MTLRenderPipelineDescriptor *d=[MTLRenderPipelineDescriptor new];
    d.vertexFunction=f;d.fragmentFunction=[qc newFunctionWithName:fragmentName];
    d.colorAttachments[0].pixelFormat=MTLPixelFormatBGRA8Unorm;
    t=now();
    id<MTLRenderPipelineState> state=[dev newRenderPipelineStateWithDescriptor:d error:&error];
    const uint64_t took=(now()-t)/1000;
    if(!state){++refused;continue;}
    ++made;createUs+=took;createMax=std::max(createMax,took);
    t=now();
    MTLRenderPassDescriptor *pass=[MTLRenderPassDescriptor renderPassDescriptor];
    pass.colorAttachments[0].texture=target;pass.colorAttachments[0].loadAction=MTLLoadActionClear;pass.colorAttachments[0].storeAction=MTLStoreActionStore;
    id<MTLCommandBuffer> commands=[queue commandBuffer];
    id<MTLRenderCommandEncoder> encoder=[commands renderCommandEncoderWithDescriptor:pass];
    [encoder setRenderPipelineState:state];
    for(NSUInteger i=0;i<8;++i){[encoder setVertexBuffer:zeros offset:0 atIndex:i];[encoder setFragmentBuffer:zeros offset:0 atIndex:i];}
    [encoder drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
    [encoder endEncoding];[commands commit];[commands waitUntilCompleted];
    const uint64_t drew=(now()-t)/1000;
    drawUs+=drew;drawMax=std::max(drawMax,drew);
   }
  }
 }
 put(1,"Y1 qc lib=%llums made=%llu refused=%llu create=%llums max=%llums draw=%llums max=%llums",(unsigned long long)(libraryUs/1000),
  (unsigned long long)made,(unsigned long long)refused,(unsigned long long)(createUs/1000),(unsigned long long)(createMax/1000),
  (unsigned long long)(drawUs/1000),(unsigned long long)(drawMax/1000));
 size_t at=0;
 if(out && size) {
  std::lock_guard<std::mutex> lock(gBenchLock);
  out[0]=0;for(unsigned r=base;r<base+2;r++)at+=(size_t)snprintf(out+at,size>at?size-at:0,"%s\n",gBench[r]);
 }
 return at;
}
// The telemetry table the plugin streams to the kernel's log: newline-separated rows of at most 90 characters.
extern "C" size_t native_bridge_metal_telemetry(char *out,size_t size) {
 size_t at=0;out[0]=0;
 auto row=[&](const char *format,auto... args){
  char text[200];int n=snprintf(text,sizeof text,format,args...);if(n<=0)return;if(n>90)n=90;
  if(at+(size_t)n+2>=size)return;memcpy(out+at,text,(size_t)n);at+=(size_t)n;out[at++]='\n';out[at]=0;};
 auto ms=[](uint64_t us){return (unsigned long long)(us/1000);};
 {std::lock_guard<std::mutex> lock(gBenchLock);for(unsigned r=0;r<4;r++)if(gBench[r][0])row("%.90s",gBench[r]);}
 row("S c%llu/%llu d%llu p%llu x%llu R%llu D%llu F%llu M%lluk C%llu B%llu",(unsigned long long)gCommits.load(),(unsigned long long)gCommitFailures.load(),
  (unsigned long long)gCompleted.load(),(unsigned long long)gPipelines.load(),(unsigned long long)gProblems.load(),(unsigned long long)gPasses.load(),
  (unsigned long long)gDraws.load(),(unsigned long long)gFullScreenPasses.load(),(unsigned long long)(gBiggestPass.load()>>10),
  (unsigned long long)gDispatches.load(),(unsigned long long)gBlits.load());
 row("T pipeline n=%llu total=%llums max=%llums",(unsigned long long)gTimePipeline.count.load(),ms(gTimePipeline.total.load()),ms(gTimePipeline.slowest.load()));
 row("T library n=%llu total=%llums max=%llums",(unsigned long long)gTimeLibrary.count.load(),ms(gTimeLibrary.total.load()),ms(gTimeLibrary.slowest.load()));
 row("T function n=%llu total=%llums max=%llums",
  (unsigned long long)gTimeFunction.count.load(),ms(gTimeFunction.total.load()),ms(gTimeFunction.slowest.load()));
 row("G commit-to-complete n=%llu total=%llums max=%llums mean=%lluus",(unsigned long long)gTimeEncodeToCommit.count.load(),ms(gTimeEncodeToCommit.total.load()),
  ms(gTimeEncodeToCommit.slowest.load()),(unsigned long long)(gTimeEncodeToCommit.count.load()?gTimeEncodeToCommit.total.load()/gTimeEncodeToCommit.count.load():0));
 row("J scheduled wait n=%llu total=%llums max=%llums",(unsigned long long)gTimeWaitScheduled.count.load(),ms(gTimeWaitScheduled.total.load()),ms(gTimeWaitScheduled.slowest.load()));
 row("J completed wait n=%llu total=%llums max=%llums",(unsigned long long)gTimeWaitCompleted.count.load(),ms(gTimeWaitCompleted.total.load()),ms(gTimeWaitCompleted.slowest.load()));
 row("J resource wait n=%llu total=%llums max=%llums",(unsigned long long)gTimeResourceWait.count.load(),ms(gTimeResourceWait.total.load()),ms(gTimeResourceWait.slowest.load()));
 row("J resource checks=%llu skipped=%llu",(unsigned long long)gResourceChecks.load(),(unsigned long long)gResourceSkipped.load());
 row("J surface cache n=%llu bytes=%llu dup=%llu us=%llu max=%llu",(unsigned long long)gTimeSurfaceFlush.count.load(),
  (unsigned long long)gSurfaceFlushBytes.load(),(unsigned long long)gSurfaceFlushDuplicates.load(),
  (unsigned long long)gTimeSurfaceFlush.total.load(),(unsigned long long)gTimeSurfaceFlush.slowest.load());
 row("N no-copy %llu dealloc %llu/%llu surface %llu/%llu",(unsigned long long)gNoCopyAll.load(),(unsigned long long)gNoCopyReleased.load(),
  (unsigned long long)gNoCopyMade.load(),
  (unsigned long long)gSurfaceImportsReleased.load(),(unsigned long long)gSurfaceImportsMade.load());
 // The runtime's VkPipeline makings (the creation log, METAL2VULKAN_LOG_PIPELINES; they happen at draws, not at the state's creation) and
 // its shader cache: where the driver's compile time goes.
 uint64_t work[10]={};
 if(gDevice && nmb_device_work_stats(gDevice,work)) {
  row("V vkpipe n=%llu total=%llums max=%llums waited=%llums failed=%llu",
   (unsigned long long)work[0],ms(work[1]),ms(work[2]),ms(work[3]),(unsigned long long)work[4]);
  row("V cache hit%llu miss%llu wr%llu | msg i%llu w%llu",(unsigned long long)work[7],(unsigned long long)work[8],(unsigned long long)work[9],(unsigned long long)work[5],
   (unsigned long long)work[6]);
  // Where textures over buffers and surfaces cost copies: linear images at Metal's pitch made, refused, refused again; shadowed textures,
  // their copies in, texels copied back; passes over linear images in place and through copies.
  uint64_t tc[8]={};
  if(nmb_device_texture_counts(gDevice,tc))
   row("L lin %llu/%llu/%llu sh %llu cp %llu bk %llu pass %llu/%llu",(unsigned long long)tc[0],(unsigned long long)tc[1],(unsigned long long)tc[2],
    (unsigned long long)tc[3],(unsigned long long)tc[4],(unsigned long long)tc[5],(unsigned long long)tc[6],(unsigned long long)tc[7]);
  char warning[200];size_t n=nmb_last_warning(warning,sizeof warning);
  if(n){row("W %.86s",warning);if(n>86)row("Wb %.86s",warning+86);}
 }
 {
  std::lock_guard<std::mutex> lock(gProblemLock);
  char formats[160];native_bridge_metal_formats_locked(formats,sizeof formats);row("F %.86s",formats);
  row("PR compiling=%u libs=%u/%u made=%u rate=%u",native_prime_compiling,native_prime_libraries_done,native_prime_libraries_total,native_prime_made,native_prime_rate);
  const SurfaceRefusal &r=gSurfaceLastRefusal;
  if(r.step)row("SR %u %08x %c%c%c%c pl%u/%u o%llx rb%llu a%llx %llux%llu pf%u",r.step,r.format,(char)(r.format>>24),(char)(r.format>>16),(char)(r.format>>8),
   (char)r.format,r.plane,r.planes,(unsigned long long)r.offset,(unsigned long long)r.row,(unsigned long long)r.allocation,(unsigned long long)r.width,
   (unsigned long long)r.height,r.pixelFormat);
  row("P0 %.86s",gLastProblems[0]);row("P0b %.86s",strlen(gLastProblems[0])>86?gLastProblems[0]+86:"");
  row("P1 %.86s",gLastProblems[1]);row("P1b %.86s",strlen(gLastProblems[1])>86?gLastProblems[1]+86:"");
 }
 {
  std::lock_guard<std::mutex> lock(gCommitLock);
  const uint32_t newest=(uint32_t)gCommits.load();
  row("%s","Q timing v2: per-buffer API counts; ctc=commit-to-callback; age includes caller idle");
  for(unsigned i=0;i<8;i++) {
   const WaitCaller &w=gWaitCallers[i];
   if(!w.n.load())continue;
   row("WC%u lr=%llx n%u us%llu t=%.23s s=%.27s",i,(unsigned long long)w.lr.load(),w.n.load(),(unsigned long long)w.us.load(),w.thread,w.symbol);
  }
  for(unsigned i=0;i<4;i++) {
   const FrameAttribution::Bin &b=gAttribution.bins[i];
   if(!b.n)continue;
   row("FA%u n%u I%llu pg%llu enc%llu res%lld kpx%llu hv%u",i,b.n,(unsigned long long)(b.sumI/b.n),(unsigned long long)(b.sumPg/b.n),
    (unsigned long long)(b.sumEnc/b.n),(long long)(b.sumRes/(int64_t)b.n),(unsigned long long)(b.sumKpx/b.n),b.heavy);
  }
  for(uint32_t k=0;k<20 && k<newest;k++) {
   const CommitRecord &r=gCommitRing[(newest-k)%32];
   if(r.index!=newest-k)continue;
   row("K%u t=%llu.%03llus rp%u dr%u kpx%llu cs%u bl%u ctc=%lluus",r.index,(unsigned long long)(r.committedUs/1000000),(unsigned long long)((r.committedUs/1000)%1000),
    r.work.passes,r.work.draws,(unsigned long long)(r.work.pixels>>10),r.work.dispatches,r.work.blits,(unsigned long long)r.callbackUs);
   if(k<4)row("E%u age=%lluus scheduled=%lldus",r.index,(unsigned long long)r.ageUs,(long long)r.scheduledUs);
  }
 }
 return at;
}

extern "C" uint64_t native_bridge_metal_first_problem(char *out,size_t size) {
 std::lock_guard<std::mutex> lock(gProblemLock);
 if(size)strlcpy(out,gFirstProblem,size);
 return gProblems.load();
}
extern "C" size_t native_bridge_metal_formats(char *out,size_t size) {
 std::lock_guard<std::mutex> lock(gProblemLock);
 return native_bridge_metal_formats_locked(out,size);
}
