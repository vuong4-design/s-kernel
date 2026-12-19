/* P1596: storage identity supplement and completion milestones.
 * No cache maintenance is performed or certified here.
 */
#ifndef HAKIOS_P1596_STORAGE_OBSERVATION_H
#define HAKIOS_P1596_STORAGE_OBSERVATION_H
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <vector>

namespace p1596 {

// Freeze before gInFlight publication. A surface ID supplied by a retained
// backing store also matches another mapping with a different CPU address.
// This only adds dependencies; disjoint known surfaces are still left to Rust's
// original object, heap and overlapping host address range checks.
class SurfaceDependencies {
public:
    void add(uint32_t identity) { if(identity) identities_.push_back(identity); }
    void freeze() {
        std::sort(identities_.begin(),identities_.end());
        identities_.erase(std::unique(identities_.begin(),identities_.end()),identities_.end());
    }
    bool matches(uint32_t identity) const {
        return identity&&std::binary_search(identities_.begin(),identities_.end(),identity);
    }
    bool supplements(int nativeDependency,uint32_t identity) const {
        return nativeDependency!=0 || matches(identity);
    }
private:
    std::vector<uint32_t> identities_;
};

enum class NativeOutcome { Pending, NeverSubmitted, Completed, Error };
enum class HostPath { Pending, NeverSubmitted, NativeError, MaintenanceReturned };

class HostProgress {
public:
    bool recordNativeOutcome(NativeOutcome result) {
        auto expected=NativeOutcome::Pending;
        return result!=NativeOutcome::Pending &&
          native_.compare_exchange_strong(expected,result,std::memory_order_release,std::memory_order_relaxed);
    }
    NativeOutcome nativeOutcome() const { return native_.load(std::memory_order_acquire); }
    // Called after the bridge's surface maintenance returns. The patched
    // runtime has already visited its host-sync/copy-back path before callback.
    // Neither returns a cache receipt; this stage is not "bytes verified".
    bool recordMaintenanceReturn() {
        auto expected=HostPath::Pending;
        const auto native=nativeOutcome();
        if(native==NativeOutcome::Pending)return false;
        const auto result=native==NativeOutcome::NeverSubmitted?HostPath::NeverSubmitted:
           native==NativeOutcome::Completed?HostPath::MaintenanceReturned:HostPath::NativeError;
        return step_.compare_exchange_strong(expected,result,std::memory_order_release,std::memory_order_relaxed);
    }
    HostPath hostPath() const { return step_.load(std::memory_order_acquire); }
    void recordAppHandlersReturned() { handlersDone_.store(true,std::memory_order_release); }
    bool appHandlersReturned() const { return handlersDone_.load(std::memory_order_acquire); }
    static bool noKnownBadDependency(HostPath path) {
        // Only a negative filter after the legacy native wait contract. Do
        // not use to skip a wait or assert a Vulkan/IOSurface cache receipt.
        return path==HostPath::NeverSubmitted||path==HostPath::MaintenanceReturned;
    }
private:
    std::atomic<NativeOutcome> native_{NativeOutcome::Pending};
    std::atomic<HostPath> step_{HostPath::Pending};
    std::atomic<bool> handlersDone_{false};
};
} // namespace p1596
#endif
