/* Local staged candidate: per-queue reservation and observable adapter phases.
 * Portable fixture layer only; not linked to the Objective-C bridge yet.
 * Does not reserve global Vulkan resources or inspect presentation contents.
 */
#ifndef HAKIOS_P1596_COMMAND_ORDER_H
#define HAKIOS_P1596_COMMAND_ORDER_H
#include <algorithm>
#include <condition_variable>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <utility>
#include <vector>

namespace p1596 {
class CommandOrder : public std::enable_shared_from_this<CommandOrder> {
public:
    enum class State { New, Enqueued, Committed, Scheduled, Completed, Error, Abandoned };
    enum class Wait { Scheduled, Completed };
    enum class WaitResult { Observed, Failed, NotCommitted, InOwnCallback };
    using Task=std::function<void()>;
    // Executor contract: queue the callable and return promptly, never call it
    // inline. The future bridge uses its own per-queue dispatch executor.
    using Post=std::function<void(Task)>;
    class Ticket;
    using Handle=std::shared_ptr<Ticket>;
    using Submit=std::function<void(const Handle&)>;
    class Ticket {
        friend class CommandOrder;
        explicit Ticket(std::shared_ptr<char> id): owner(std::move(id)) {}
        const std::shared_ptr<char> owner;
        State state=State::New;
        Submit submit;
        std::vector<Task> scheduleHandlers;
        std::vector<std::pair<bool,Task>> completionHandlers;
        bool handed=false, scheduled=false, terminal=false, success=false;
        bool scheduleSettled=false, completionSettled=false, callbacksRunning=false;
    };
    static std::shared_ptr<CommandOrder> make(Post post) {
        return std::shared_ptr<CommandOrder>(new CommandOrder(std::move(post)));
    }
    Handle makeTicket() const { return Handle(new Ticket(identity_)); }
    State status(const Handle& x) const {
        std::lock_guard<std::mutex> lock(lock_);
        return valid(x)?x->state:State::Error;
    }
    bool onScheduled(const Handle& x,Task cb) { return observe(x,true,false,std::move(cb)); }
    bool onCompleted(const Handle& x,Task cb) { return observe(x,false,false,std::move(cb)); }
    /* Presentation stays behind genuine successful backend completion; preserve
     * its order among completion handlers. */
    bool onPresent(const Handle& x,Task cb) { return observe(x,false,true,std::move(cb)); }
    bool enqueue(const Handle& x) {
        std::lock_guard<std::mutex> lock(lock_);
        if(!valid(x)||x->state!=State::New)return false;
        x->state=State::Enqueued;
        pending_.push_back(x);
        return true;
    }
    bool abandon(const Handle& x) {
        bool kick=false;
        std::vector<Task> unusedScheduled;
        std::vector<std::pair<bool,Task>> unusedCompleted;
        {
            std::lock_guard<std::mutex> lock(lock_);
            if(!valid(x)||(x->state!=State::New&&x->state!=State::Enqueued))return false;
            if(x->state==State::Enqueued){
                const auto i=std::find(pending_.begin(),pending_.end(),x);
                if(i==pending_.end())return false;
                pending_.erase(i);
            }
            x->state=State::Abandoned;
            // Release captures outside the queue lock (their destructor can reenter).
            x->scheduleHandlers.swap(unusedScheduled);
            x->completionHandlers.swap(unusedCompleted);
            kick=kickLocked();
        }
        signalDrain(kick);
        return true;
    }
    bool commit(const Handle& x,Submit submit) {
        bool kick=false;
        {
            std::lock_guard<std::mutex> lock(lock_);
            if(!valid(x)||!submit||(x->state!=State::New&&x->state!=State::Enqueued))return false;
            if(x->state==State::New)pending_.push_back(x);
            x->state=State::Committed;
            x->submit=std::move(submit);
            kick=kickLocked();
        }
        signalDrain(kick);
        return true;
    }
    bool scheduled(const Handle& x) {
        bool kick=false;
        {
            std::lock_guard<std::mutex> lock(lock_);
            if(!valid(x)||!x->handed||x->scheduled||x->terminal)return false;
            x->scheduled=true;
            x->state=State::Scheduled;
            kick=claimCallbacksLocked(x);
        }
        if(kick)deliver(x);
        return true;
    }
    bool complete(const Handle& x,bool success) {
        bool kick=false;
        {
            std::lock_guard<std::mutex> lock(lock_);
            if(!valid(x)||!x->handed||x->terminal||(success&&!x->scheduled))return false;
            x->terminal=true;
            x->success=success;
            x->state=success?State::Completed:State::Error;
            kick=claimCallbacksLocked(x);
        }
        if(kick)deliver(x);
        return true;
    }
    WaitResult wait(const Handle& x,Wait target) {
        std::unique_lock<std::mutex> lock(lock_);
        if(!valid(x)||x->state==State::New||x->state==State::Enqueued||x->state==State::Abandoned)
            return WaitResult::NotCommitted;
        auto ready=[&]{return target==Wait::Scheduled?
            (x->scheduleSettled||x->completionSettled):x->completionSettled;};
        if(!ready())for(auto cur=activeCallback_;cur;cur=cur->previous)if(cur->owner==this)
            return WaitResult::InOwnCallback;
        cv_.wait(lock,ready);
        return target==Wait::Scheduled?
            (x->scheduleSettled?WaitResult::Observed:WaitResult::Failed):
            (x->success?WaitResult::Observed:WaitResult::Failed);
    }
private:
    explicit CommandOrder(Post post): post_(std::move(post)) {}
    bool valid(const Handle& x) const {return x&&x->owner==identity_;}
    bool observe(const Handle& x,bool scheduledCb,bool successOnly,Task cb) {
        std::lock_guard<std::mutex> lock(lock_);
        if(!valid(x)||!cb||(x->state!=State::New&&x->state!=State::Enqueued))return false;
        if(scheduledCb)x->scheduleHandlers.push_back(std::move(cb));
        else x->completionHandlers.emplace_back(successOnly,std::move(cb));
        return true;
    }
    bool kickLocked() {
        if(drainActive_||pending_.empty())return false;
        const auto s=pending_.front()->state;
        if(s!=State::Committed&&s!=State::Abandoned)return false;
        drainActive_=true;
        return true;
    }
    void signalDrain(bool kick) {
        if(kick)post_([self=shared_from_this()]{self->drain();});
    }
    void drain() {
        for(;;){
            Handle x;
            Submit call;
            {
                std::lock_guard<std::mutex> lock(lock_);
                if(pending_.empty()||pending_.front()->state==State::Enqueued){
                    drainActive_=false;
                    return;
                }
                x=std::move(pending_.front());
                pending_.pop_front();
                if(x->state==State::Committed){
                    x->handed=true;
                    call=std::move(x->submit);
                }
            }
            if(call)call(x); // no lock across backend or any user callback
        }
    }
    bool claimCallbacksLocked(const Handle& x) {
        if(x->callbacksRunning)return false;
        x->callbacksRunning=true;
        return true;
    }
    struct CallbackFrame {
        const CommandOrder* owner;
        CallbackFrame* previous;
        explicit CallbackFrame(const CommandOrder* q):owner(q),previous(activeCallback_) {activeCallback_=this;}
        ~CallbackFrame(){activeCallback_=previous;}
    };
    void deliver(const Handle& x) {
        for(;;){
            std::vector<Task> schedule;
            std::vector<std::pair<bool,Task>> done;
            bool doSchedule=false,success=false;
            {
                std::lock_guard<std::mutex> lock(lock_);
                if(x->scheduled&&!x->scheduleSettled){
                    doSchedule=true;
                    schedule.swap(x->scheduleHandlers);
                }else if(x->terminal&&!x->completionSettled){
                    done.swap(x->completionHandlers);
                    success=x->success;
                    schedule.swap(x->scheduleHandlers); // discard never-scheduled handlers
                }else{x->callbacksRunning=false;return;}
            }
            CallbackFrame activity(this);
            if(doSchedule){for(auto& cb:schedule)cb();}
            else {for(auto& cb:done)if(success||!cb.first)cb.second();}
            {
                std::lock_guard<std::mutex> lock(lock_);
                if(doSchedule)x->scheduleSettled=true;
                else x->completionSettled=true;
            }
            cv_.notify_all();
        }
    }
    mutable std::mutex lock_;
    std::condition_variable cv_;
    bool drainActive_=false;
    std::deque<Handle> pending_;
    const std::shared_ptr<char> identity_=std::make_shared<char>(0);
    const Post post_;
    static inline thread_local CallbackFrame* activeCallback_=nullptr;
};
} // namespace p1596
#endif
