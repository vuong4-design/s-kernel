/* C++ host fixture; mapped bytes are real, the GPU and cache witness are simulated. */
#include "../../userland/src/metalvk/p1596_storage_observation.h"
#include <array>
#include <cassert>
#include <cstring>
#include <iostream>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <unistd.h>

using p1596::HostPath;
using p1596::HostProgress;
using p1596::NativeOutcome;
using p1596::SurfaceDependencies;

static void separateMappingsSameSurface(){
    constexpr size_t length=8192;
    const long fd=syscall(SYS_memfd_create,"p1596-storage-fixture",0u);
    assert(fd>=0);
    const auto descriptor=static_cast<int>(fd);
    assert(ftruncate(descriptor,static_cast<off_t>(length))==0);
    auto *mapA=static_cast<unsigned char*>(mmap(nullptr,length,PROT_READ|PROT_WRITE,MAP_SHARED,descriptor,0));
    auto *mapB=static_cast<unsigned char*>(mmap(nullptr,length,PROT_READ|PROT_WRITE,MAP_SHARED,descriptor,0));
    assert(mapA!=MAP_FAILED&&mapB!=MAP_FAILED&&mapA!=mapB);
    // Same live allocation, disjoint virtual ranges, like an IOSurface remap.
    const auto a=reinterpret_cast<uintptr_t>(mapA), b=reinterpret_cast<uintptr_t>(mapB);
    assert(a+length<=b||b+length<=a);
    SurfaceDependencies deps;
    deps.add(77);deps.add(2);deps.add(77);deps.add(0);deps.freeze();
    assert(deps.supplements(0,77)); // old virtual-range-only answer missed this
    assert(!deps.supplements(0,78)&&!deps.supplements(0,0));
    assert(deps.supplements(1,78)&&deps.supplements(-1,78));
    std::memset(mapA,0xa5,length);
    HostProgress progress;
    assert(progress.nativeOutcome()==NativeOutcome::Pending&&progress.hostPath()==HostPath::Pending);
    assert(!progress.recordMaintenanceReturn());
    const std::array<unsigned char,4> pixels{{0x34,0x78,0x90,0xfe}};
    std::memcpy(mapA+4094,pixels.data(),pixels.size());
    assert(progress.recordNativeOutcome(NativeOutcome::Completed));
    assert(progress.hostPath()==HostPath::Pending&&!progress.appHandlersReturned());
    // Model the CPU side publication after waiting for the device and doing
    // cache maintenance; this calls real host msync, not a PanVK operation.
    assert(msync(mapA,length,MS_SYNC)==0);
    assert(progress.recordMaintenanceReturn());
    assert(HostProgress::noKnownBadDependency(progress.hostPath()));
    assert(!progress.appHandlersReturned());
    assert(std::memcmp(mapB+4094,pixels.data(),pixels.size())==0);
    assert(mapB[4093]==0xa5&&mapB[4098]==0xa5);
    progress.recordAppHandlersReturned();
    assert(progress.appHandlersReturned());
    assert(munmap(mapA,length)==0&&munmap(mapB,length)==0&&close(descriptor)==0);
}

static void copiedNoCopyAndError(){
    constexpr size_t chunk=4096;
    std::array<unsigned char,chunk*2> caller{},runtime{};
    caller.fill(0xa5);
    runtime=caller;
    // Bytes in a fallback no-copy allocation are different until copy-back.
    runtime[3]=0x7b;
    caller[chunk+3]=0x66; // later caller edit in a page the fake GPU did not touch
    HostProgress progress;
    assert(progress.recordNativeOutcome(NativeOutcome::Completed));
    assert(caller[3]==0xa5&&progress.hostPath()==HostPath::Pending);
    assert(!HostProgress::noKnownBadDependency(progress.hostPath()));
    std::memcpy(caller.data(),runtime.data(),chunk); // emulate the changed copy-back page
    assert(progress.recordMaintenanceReturn());
    assert(caller[3]==0x7b&&caller[4]==0xa5&&caller[chunk+3]==0x66);
    assert(!progress.appHandlersReturned());

    HostProgress error;
    // A terminal command can return to waiters with no copied bytes on error.
    assert(error.recordNativeOutcome(NativeOutcome::Error));
    assert(error.recordMaintenanceReturn());
    assert(error.hostPath()==HostPath::NativeError);
    error.recordAppHandlersReturned();
    assert(error.appHandlersReturned()&&!HostProgress::noKnownBadDependency(error.hostPath()));
    assert(!error.recordNativeOutcome(NativeOutcome::Completed)&&!error.recordMaintenanceReturn());
    HostProgress refusal;
    assert(refusal.recordNativeOutcome(NativeOutcome::NeverSubmitted));
    assert(refusal.recordMaintenanceReturn());
    assert(refusal.hostPath()==HostPath::NeverSubmitted);
    assert(HostProgress::noKnownBadDependency(refusal.hostPath()));
}

int main(){
    separateMappingsSameSurface();
    copiedNoCopyAndError();
    std::cout<<"P1596 storage observation: remapped alias bytes, deferred copy-back, separate app handlers, error filter PASS\n";
}
