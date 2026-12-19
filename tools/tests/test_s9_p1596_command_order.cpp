/* Offline C++ fixture for actual adapter functions; no GPU API or device. */
#include "../../userland/src/metalvk/p1596_command_order.h"
#include <atomic>
#include <cassert>
#include <chrono>
#include <future>
#include <iostream>
#include <string>
#include <thread>

using Q=p1596::CommandOrder;
using namespace std::chrono_literals;

class Executor {
public:
    Q::Post post() {
        return [this](Q::Task f){std::lock_guard<std::mutex> l(lock_); tasks_.push_back(std::move(f));};
    }
    size_t size() const {std::lock_guard<std::mutex> l(lock_);return tasks_.size();}
    void run() {
        for(;;){
            Q::Task f;
            {
                std::lock_guard<std::mutex> l(lock_);
                if(tasks_.empty())return;
                f=std::move(tasks_.front());tasks_.pop_front();
            }
            f();
        }
    }
private:
    mutable std::mutex lock_;
    std::deque<Q::Task> tasks_;
};

static void reservationAndUnrelatedQueue(){
    Executor aExec,bExec;
    auto a=Q::make(aExec.post()),b=Q::make(bExec.post());
    auto first=a->makeTicket(),second=a->makeTicket(),independent=b->makeTicket();
    std::string backend;
    assert(a->status(first)==Q::State::New);
    assert(a->enqueue(first)&&!a->enqueue(first));
    assert(a->status(first)==Q::State::Enqueued);
    assert(!a->enqueue(independent)&&!b->commit(first,[](auto){}));
    // B commits before reserved A. It must return, with work still unscheduled.
    assert(a->commit(second,[&](const Q::Handle& cb){backend+='B';assert(a->scheduled(cb));assert(a->complete(cb,true));}));
    assert(a->status(second)==Q::State::Committed&&aExec.size()==0&&backend.empty());
    assert(b->commit(independent,[&](const Q::Handle& cb){backend+='I';assert(b->scheduled(cb));assert(b->complete(cb,true));}));
    bExec.run(); assert(backend=="I");
    assert(a->commit(first,[&](const Q::Handle& cb){backend+='A';assert(a->scheduled(cb));assert(a->complete(cb,true));}));
    assert(aExec.size()==1&&backend=="I"); // actual submit not called inline
    aExec.run();
    assert(backend=="IAB");
    assert(a->wait(second,Q::Wait::Completed)==Q::WaitResult::Observed);
    assert(!a->commit(second,[](auto){})&&!a->enqueue(first)&&!a->abandon(first));
}

static void waitsAndPresentation(){
    Executor exec;
    auto q=Q::make(exec.post());auto x=q->makeTicket();
    std::string events;
    assert(q->onScheduled(x,[&]{events+='S';assert(q->wait(x,Q::Wait::Scheduled)==Q::WaitResult::InOwnCallback);}));
    assert(q->onPresent(x,[&]{events+='P';}));
    assert(q->onCompleted(x,[&]{events+='C';assert(q->wait(x,Q::Wait::Completed)==Q::WaitResult::InOwnCallback);}));
    assert(q->wait(x,Q::Wait::Completed)==Q::WaitResult::NotCommitted);
    assert(q->commit(x,[&](const Q::Handle& c){events+='U';assert(c==x);}));
    assert(!q->complete(x,true)&&!q->scheduled(x)); // not handed to backend
    exec.run(); assert(events=="U");
    std::promise<void> entered;
    auto ready=entered.get_future();
    auto waiter=std::async(std::launch::async,[&]{entered.set_value();return q->wait(x,Q::Wait::Completed);});
    ready.wait();
    assert(waiter.wait_for(1ms)==std::future_status::timeout);
    assert(!q->complete(x,true)); // success cannot invent hardware scheduled
    assert(q->scheduled(x));
    assert(q->wait(x,Q::Wait::Scheduled)==Q::WaitResult::Observed);
    assert(waiter.wait_for(1ms)==std::future_status::timeout);
    assert(events=="US"&&!q->scheduled(x));
    assert(q->complete(x,true)&&!q->complete(x,true));
    assert(waiter.wait_for(2s)==std::future_status::ready&&waiter.get()==Q::WaitResult::Observed);
    assert(events=="USPC"&&q->status(x)==Q::State::Completed);
    assert(!q->onCompleted(x,[]{}));
}

static void abandonmentAndNativeRefusal(){
    Executor exec;auto q=Q::make(exec.post());
    auto cancel=q->makeTicket(),dead=q->makeTicket(),x=q->makeTicket();
    std::string seen;
    assert(q->enqueue(cancel));assert(q->enqueue(dead));
    auto lifetime=std::make_shared<int>(3);
    std::weak_ptr<int> weak=lifetime;
    assert(q->onCompleted(dead,[lifetime]{}));lifetime.reset();
    assert(!weak.expired());
    assert(q->abandon(dead));assert(weak.expired()); // not pinned behind abandoned head
    assert(q->onScheduled(x,[&]{seen+='S';}));
    assert(q->onPresent(x,[&]{seen+='P';}));
    assert(q->onCompleted(x,[&]{seen+='C';}));
    assert(q->commit(x,[&](const Q::Handle& cb){seen+='B';assert(q->complete(cb,false));}));
    assert(exec.size()==0);
    assert(q->abandon(cancel)&&!q->abandon(cancel));exec.run();
    assert(seen=="BC"); // error is terminal; no fictitious scheduling/present
    assert(q->status(x)==Q::State::Error);
    assert(q->wait(x,Q::Wait::Scheduled)==Q::WaitResult::Failed);
    assert(q->wait(x,Q::Wait::Completed)==Q::WaitResult::Failed);
    assert(!q->scheduled(x)&&!q->complete(x,false));
}

static void reentryAndDuplicateCommit(){
    Executor exec;auto q=Q::make(exec.post());
    auto x=q->makeTicket(),y=q->makeTicket();
    std::string order;
    assert(q->onScheduled(x,[&]{
        order+='S';
        assert(q->commit(y,[&](const Q::Handle& cb){order+='Y';assert(q->scheduled(cb));assert(q->complete(cb,true));}));
        assert(q->complete(x,true)); // reentrant notification delivered after scheduled handler
        assert(q->wait(y,Q::Wait::Completed)==Q::WaitResult::InOwnCallback);
        order+='s';
    }));
    assert(q->onCompleted(x,[&]{order+='C';}));
    std::atomic<int> accepted{0};
    auto commit=[&]{if(q->commit(x,[&](const Q::Handle& cb){order+='X';assert(q->scheduled(cb));}))++accepted;};
    std::thread t1(commit),t2(commit);t1.join();t2.join();
    assert(accepted.load()==1);
    exec.run();
    assert(order=="XSsCY");
    assert(q->wait(x,Q::Wait::Completed)==Q::WaitResult::Observed);
    assert(q->wait(y,Q::Wait::Completed)==Q::WaitResult::Observed);
}

static void concurrentReverseReady(){
    constexpr unsigned count=80;
    Executor exec;auto q=Q::make(exec.post());
    std::vector<Q::Handle> slots;
    std::vector<unsigned> observed;
    for(unsigned i=0;i<count;++i){slots.push_back(q->makeTicket());assert(q->enqueue(slots.back()));}
    auto ready=[&](unsigned i){
        assert(q->commit(slots[i],[&,i](const Q::Handle& h){
            observed.push_back(i);assert(q->scheduled(h)&&q->complete(h,true));
        }));
    };
    std::vector<std::thread> threads;
    for(unsigned lane=0;lane<4;++lane)threads.emplace_back([&,lane]{
        for(unsigned i=count-1-lane;i>0&&i<count;i-=4)ready(i);
    });
    for(auto& t:threads)t.join();
    assert(exec.size()==0&&observed.empty());
    ready(0);exec.run();
    assert(exec.size()==0&&observed.size()==count);
    for(unsigned i=0;i<count;++i)assert(observed[i]==i&&q->status(slots[i])==Q::State::Completed);
}

static void productionHandoffAndFastPath(){
    Executor exec,otherExec;
    auto q=Q::make(exec.post()),other=Q::make(otherExec.post());
    auto first=q->makeTicket(),second=q->makeTicket(),otherTicket=other->makeTicket();
    std::string submitted;
    assert(q->enqueue(first));
    assert(q->prepare(first)&&!q->prepare(first));
    assert(q->prepare(second)); // visible to overlap waits before ready/submit
    assert(q->status(second)==Q::State::Preparing);
    std::promise<void> entered;
    auto ready=entered.get_future();
    auto waiter=std::async(std::launch::async,[&]{entered.set_value();return q->wait(second,Q::Wait::Handoff);});
    ready.wait();
    assert(waiter.wait_for(2ms)==std::future_status::timeout);
    assert(q->commit(second,[&](const Q::Handle& x){
        submitted+='B';assert(q->publishHandoff(x,false));
        assert(!q->publishHandoff(x,true));assert(q->complete(x,false));
    },true));
    assert(exec.size()==0&&submitted.empty());
    assert(other->prepare(otherTicket));
    assert(other->commit(otherTicket,[&](const Q::Handle& x){
        submitted+='I';assert(other->publishHandoff(x,true));
        assert(other->scheduled(x)&&other->complete(x,true));
    },true));
    assert(submitted=="I"&&otherExec.size()==0);
    assert(q->commit(first,[&](const Q::Handle& x){
        submitted+='A';
        q->withCallback([&]{assert(q->wait(second,Q::Wait::Handoff)==Q::WaitResult::InOwnCallback);});
        assert(q->publishHandoff(x,true));
        assert(q->scheduled(x)&&q->complete(x,true));
    },true));
    assert(submitted=="IA"&&exec.size()==1); // inline first, no extra work on caller
    assert(q->wait(first,Q::Wait::Handoff)==Q::WaitResult::Observed);
    assert(waiter.wait_for(2ms)==std::future_status::timeout);
    exec.run();
    assert(submitted=="IAB");
    assert(waiter.wait_for(2s)==std::future_status::ready&&waiter.get()==Q::WaitResult::Failed);
    assert(q->status(second)==Q::State::Error);
}

static void refusePreparingUnblocksFollower(){
    Executor exec;
    auto q=Q::make(exec.post());
    auto rejected=q->makeTicket(),advanced=q->makeTicket();
    size_t errorCallbacks=0;
    assert(q->onCompleted(rejected,[&]{++errorCallbacks;}));
    assert(q->prepare(rejected)&&!q->abandon(rejected));
    assert(q->prepare(advanced));
    assert(q->commit(advanced,[&](const Q::Handle& cb){
        assert(q->publishHandoff(cb,true));
        assert(q->scheduled(cb)&&q->complete(cb,true));
    },true));
    assert(exec.size()==0&&errorCallbacks==0);
    assert(q->refusePrepared(rejected)&&!q->refusePrepared(rejected));
    assert(q->wait(rejected,Q::Wait::Handoff)==Q::WaitResult::Failed);
    assert(q->wait(rejected,Q::Wait::Completed)==Q::WaitResult::Failed);
    assert(errorCallbacks==1&&exec.size()==1);
    exec.run();
    assert(q->status(advanced)==Q::State::Completed);
}
int main(){
    refusePreparingUnblocksFollower();
    productionHandoffAndFastPath();
    reservationAndUnrelatedQueue();
    waitsAndPresentation();
    abandonmentAndNativeRefusal();
    reentryAndDuplicateCommit();
    concurrentReverseReady();
    std::cout<<"P1596 command-order adapter: reservation, waits, asynchronous submission, presentation, exactly-once/reentry, independent queue PASS\n";
}
