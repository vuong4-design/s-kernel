/* Ordered collection and single-pass replay coordinator for
 * MTLParallelRenderCommandEncoder on backends with one mutable native render
 * encoder per pass. Pure C++17, no Objective-C types.
 */
#ifndef HAKIOS_P1596_PARALLEL_RENDER_H
#define HAKIOS_P1596_PARALLEL_RENDER_H

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace p1596 {

class ParallelRenderCoordinator {
public:
    static constexpr size_t kMaxColorAttachments = 8;
    // SDK ABI, checked against MTLStoreActionUnknown in the ObjC++ frontend.
    static constexpr uint64_t kUnknownMetalStoreAction = 4;
    using Op = std::function<void()>;

    struct SubPass {
        std::mutex mu;
        std::vector<Op> ops;
        bool ended = false;
        bool failed = false;
        std::string failureReason;
    };

    struct StoreOverrides {
        std::array<std::optional<uint64_t>, kMaxColorAttachments> color{};
        std::optional<uint64_t> depth;
        std::optional<uint64_t> stencil;
    };

    std::shared_ptr<SubPass> createSubPass(std::string* errorOut = nullptr) {
        std::lock_guard<std::mutex> lock(mu_);
        if (ended_) {
            if (errorOut) *errorOut = "parallelRenderCommandEncoder: renderCommandEncoder after endEncoding";
            return nullptr;
        }
        if (failed_) {
            if (errorOut) *errorOut = failureReason_;
            return nullptr;
        }
        auto sub = std::make_shared<SubPass>();
        subPasses_.push_back(sub);
        openCount_++;
        return sub;
    }

    bool record(const std::shared_ptr<SubPass>& sub, Op op, std::string* errorOut = nullptr) {
        if (!sub || !op) return false;
        std::lock_guard<std::mutex> lock(sub->mu);
        if (sub->ended) {
            sub->failed = true;
            if (sub->failureReason.empty()) {
                sub->failureReason = "parallelRenderCommandEncoder: command encoded on subencoder after endEncoding";
            }
            if (errorOut) *errorOut = sub->failureReason;
            return false;
        }
        if (sub->failed) {
            if (errorOut) *errorOut = sub->failureReason;
            return false;
        }
        sub->ops.push_back(std::move(op));
        return true;
    }

    void failSubPass(const std::shared_ptr<SubPass>& sub, std::string reason) {
        if (!sub) return;
        std::lock_guard<std::mutex> lock(sub->mu);
        sub->failed = true;
        if (sub->failureReason.empty()) {
            sub->failureReason = std::move(reason);
        }
    }

    bool endSubPass(const std::shared_ptr<SubPass>& sub, std::string* errorOut = nullptr) {
        if (!sub) return false;
        {
            std::lock_guard<std::mutex> slock(sub->mu);
            if (sub->ended) {
                sub->failed = true;
                if (sub->failureReason.empty()) {
                    sub->failureReason = "parallelRenderCommandEncoder: subencoder endEncoding called twice";
                }
                if (errorOut) *errorOut = sub->failureReason;
                return false;
            }
            sub->ended = true;
        }
        std::lock_guard<std::mutex> lock(mu_);
        if (openCount_ > 0) openCount_--;
        return true;
    }

    bool setColorStoreAction(size_t index, uint64_t action, std::string* errorOut = nullptr) {
        std::lock_guard<std::mutex> lock(mu_);
        if (ended_) {
            if (errorOut) *errorOut = "parallelRenderCommandEncoder: setColorStoreAction after endEncoding";
            return false;
        }
        if (index >= kMaxColorAttachments) {
            if (errorOut) *errorOut = "parallelRenderCommandEncoder: color attachment index out of range";
            return false;
        }
        if (action == kUnknownMetalStoreAction) {
            if (errorOut) *errorOut = "parallelRenderCommandEncoder: setColorStoreAction cannot set Unknown";
            return false;
        }
        overrides_.color[index] = action;
        return true;
    }

    bool setDepthStoreAction(uint64_t action, std::string* errorOut = nullptr) {
        std::lock_guard<std::mutex> lock(mu_);
        if (ended_) {
            if (errorOut) *errorOut = "parallelRenderCommandEncoder: setDepthStoreAction after endEncoding";
            return false;
        }
        if (action == kUnknownMetalStoreAction) {
            if (errorOut) *errorOut = "parallelRenderCommandEncoder: setDepthStoreAction cannot set Unknown";
            return false;
        }
        overrides_.depth = action;
        return true;
    }

    bool setStencilStoreAction(uint64_t action, std::string* errorOut = nullptr) {
        std::lock_guard<std::mutex> lock(mu_);
        if (ended_) {
            if (errorOut) *errorOut = "parallelRenderCommandEncoder: setStencilStoreAction after endEncoding";
            return false;
        }
        if (action == kUnknownMetalStoreAction) {
            if (errorOut) *errorOut = "parallelRenderCommandEncoder: setStencilStoreAction cannot set Unknown";
            return false;
        }
        overrides_.stencil = action;
        return true;
    }

    void failCoordinator(std::string reason) {
        std::lock_guard<std::mutex> lock(mu_);
        failed_ = true;
        if (failureReason_.empty()) failureReason_ = std::move(reason);
    }

    bool isEnded() const {
        std::lock_guard<std::mutex> lock(mu_);
        return ended_;
    }

    // Finalize once, validate all subencoders ended without failure, open ONE
    // native render pass with the finalized store actions, replay every
    // subencoder strictly in creation order with per-subencoder state reset,
    // and close that single native pass.
    bool finalizeAndReplay(
        const std::function<bool(const StoreOverrides&)>& beginSinglePass,
        const std::function<bool()>& resetSubEncoderState,
        const std::function<void()>& endSinglePass,
        std::string* errorOut = nullptr) {
        std::vector<std::shared_ptr<SubPass>> snapshot;
        StoreOverrides finalOverrides;
        {
            std::lock_guard<std::mutex> lock(mu_);
            if (ended_) {
                if (errorOut) *errorOut = "parallelRenderCommandEncoder: endEncoding called twice";
                return false;
            }
            ended_ = true;
            if (failed_) {
                if (errorOut) *errorOut = failureReason_;
                return false;
            }
            if (openCount_ != 0) {
                failed_ = true;
                failureReason_ = "parallelRenderCommandEncoder: ended with unended subencoder";
                if (errorOut) *errorOut = failureReason_;
                return false;
            }
            snapshot = subPasses_;
            finalOverrides = overrides_;
        }

        // Validate every subencoder's recorded state before touching native pass.
        for (const auto& sub : snapshot) {
            std::lock_guard<std::mutex> slock(sub->mu);
            if (!sub->ended) {
                if (errorOut) *errorOut = "parallelRenderCommandEncoder: subencoder not ended";
                return false;
            }
            if (sub->failed) {
                if (errorOut) {
                    *errorOut = sub->failureReason.empty()
                        ? std::string("parallelRenderCommandEncoder: subencoder failed")
                        : sub->failureReason;
                }
                return false;
            }
        }

        if (!beginSinglePass || !beginSinglePass(finalOverrides)) {
            if (errorOut) *errorOut = "parallelRenderCommandEncoder: failed to open native render pass";
            return false;
        }

        for (const auto& sub : snapshot) {
            if (!resetSubEncoderState || !resetSubEncoderState()) {
                if (endSinglePass) endSinglePass();
                if (errorOut) *errorOut = "parallelRenderCommandEncoder: failed to isolate native subencoder state";
                return false;
            }
            std::lock_guard<std::mutex> slock(sub->mu);
            for (const auto& op : sub->ops) {
                op();
            }
        }

        if (endSinglePass) {
            endSinglePass();
        }
        return true;
    }

private:
    mutable std::mutex mu_;
    std::vector<std::shared_ptr<SubPass>> subPasses_;
    StoreOverrides overrides_{};
    size_t openCount_ = 0;
    bool ended_ = false;
    bool failed_ = false;
    std::string failureReason_;
};

} // namespace p1596

#endif
