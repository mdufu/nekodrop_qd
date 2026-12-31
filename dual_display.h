#pragma once
#include "displays.h"
#include <array>
#include <chrono>

namespace nm::screen {
// Two distinct extended targets, bound in the order the adapter plugged them.
// All device calls and identity records belong to the worker. The UI may only
// request a slot count, placements and presets, never a particular device ID.
class DualManager {
    using States=std::array<State,2>;
    struct Goal {
        unsigned count=0;
        int side=0;
        std::array<int,2> presets{};
        bool operator==(const Goal&) const=default;
    };
    struct Slot {
        std::wstring child;
        ULONGLONG arrival=0;
        int preset=-1;
        bool fresh=true,presetFailed=false;
    };
    struct View {
        std::vector<Output> outputs;
        std::array<Output,2> targets;
        std::array<ULONGLONG,2> arrivals{};
    };
    std::mutex lock;
    std::condition_variable cv;
    Goal wanted;
    States current{};
    bool stop=false, dirty=false, quiet=true, retry=false, rescan=false;
    int forced=-1;

    std::array<Slot,2> slots{};
    unsigned count=0;
    DisplayClaim receipts[2]{DisplayClaim(DisplayClaim::Scope::DualFirst),
                             DisplayClaim(DisplayClaim::Scope::DualSecond)};
    std::array<std::wstring,2> recorded{};
    bool pendingPlug=false, retainedPair=false;
    State blocked{};
    extension::Gate firstClone;
    taskbar::Refresh refresh;
    std::thread worker;

    static States status(unsigned n, Mode m, DWORD ec=0) {
        States r{};
        for(unsigned i=0;i<n;++i) r[i]=State{m,ec};
        return r;
    }
    bool requested(const Goal& goal) {
        std::lock_guard guard(lock);
        return !stop && wanted==goal;
    }

    // Match by PnP path and arrival time, not by enumeration order. During
    // a confirmed plug, at most one entry may be absent from the old stack.
    bool scan(View& view,unsigned expected) const {
        view=View{};
        view.outputs=outputs();
        if(amyCount(view.outputs)!=expected) return false;
        for(const auto& x:view.outputs) {
            // Keep a clone's verified identity for teardown only. It has
            // no independent GDI source and must never be used for entry.
            bool clone=!x.mirror.empty();
            if(!clone && (!x.amy || (!x.active && x.child.empty()))) continue;
            if(!clone && (x.name.empty() || x.primary || x.child.empty())) return false;
            const auto& id=clone?x.mirror:x.child;
            if(id.size()<2 || id.back()!=L'|' || std::count(id.begin(),id.end(),L'|')!=1) return false;
            unsigned i=0;
            while(i<count && slots[i].child!=id) ++i;
            if(i>=expected || view.arrivals[i]) return false;
            auto stamp=attachmentTime(id);
            if(!stamp || (i<count && slots[i].arrival!=stamp)) return false;
            view.arrivals[i]=stamp;
            if(clone) view.targets[i].child=id;
            else view.targets[i]=x;
        }
        for(unsigned i=0;i<expected;++i) if(!view.arrivals[i]) return false;
        return expected<2 || view.targets[0].name!=view.targets[1].name;
    }
    State layoutOf(const View& view,unsigned i,int side) const {
        auto& x=view.targets[i];
        return ownedLayout(view.outputs,x.name,x.child,side);
    }
    // Bind the slot order and stack size into each receipt. A leftover half
    // of an old pair must not be accepted as a complete single-screen stack.
    static std::wstring proof(unsigned n,unsigned i,const Output& x,ULONGLONG arrival) {
        auto value=DisplayClaim::value(x.name,x.child,arrival);
        if(value.empty()) return {};
        return L"Dual|"+std::to_wstring(n)+L"|"+std::to_wstring(i+1)+L"|"+value;
    }
    void clearReceipts() {
        for(unsigned i=0;i<2;++i) {
            if(receipts[i].matches(recorded[i])) receipts[i].clear();
            recorded[i].clear();
        }
    }
    void remember(const View& view,const States& states) {
        for(unsigned i=0;i<count;++i) if(states[i].mode!=Mode::On) return;
        for(unsigned i=0;i<count;++i) {
            auto value=proof(count,i,view.targets[i],view.arrivals[i]);
            if(value==recorded[i]) continue;
            receipts[i].record(value);
            if(receipts[i].matches(value)) recorded[i]=std::move(value);
        }
    }
    // Windows may enumerate monitors in either order. Resolve each identity
    // from a live, extended output and independently match its logon receipt.
    bool readReceipts(View& view,unsigned n,const Goal& goal,States& states,bool& legacy) const {
        if(n<1 || n>2 || amyCount(view.outputs)!=n) return false;
        for(const auto& x:view.outputs) {
            if(!x.mirror.empty()) return false;
            if(!x.amy || (!x.active && x.child.empty())) continue;
            if(!x.active || x.primary || x.child.size()<2 || x.child.back()!=L'|' ||
               std::count(x.child.begin(),x.child.end(),L'|')!=1) return false;
            auto stamp=attachmentTime(x.child);
            if(!stamp) return false;
            unsigned i=0;
            while(i<n && !receipts[i].matches(proof(n,i,x,stamp))) ++i;
            if(i==n) {
                // A previous single-device build may own the only output.
                if(n!=1 || !DisplayClaim{}.matches(DisplayClaim::value(x.name,x.child,stamp))) return false;
                i=0;
                legacy=true;
            }
            if(view.arrivals[i]) return false;
            view.targets[i]=x;
            view.arrivals[i]=stamp;
            states[i]=layoutOf(view,i,i?1-goal.side:goal.side);
            if(states[i].mode!=Mode::On) return false;
        }
        for(unsigned i=0;i<n;++i) if(!view.arrivals[i]) return false;
        return true;
    }
    bool recover(const Goal& goal,View& first) {
        const auto n=amyCount(first.outputs);
        States before{},after{};
        bool legacy=false,confirmedLegacy=false;
        if(!readReceipts(first,n,goal,before,legacy)) return false;
        Sleep(160);
        View check;
        check.outputs=outputs();
        if(!readReceipts(check,n,goal,after,confirmedLegacy) || legacy!=confirmedLegacy ||
           first.arrivals!=check.arrivals || before!=after || !requested(goal)) return false;
        // Do not replay either default placement or a configured resolution
        // on a retained Windows layout, including a not-yet-connected peer.
        count=n;
        retainedPair=n==2;
        for(unsigned i=0;i<n;++i) {
            slots[i]=Slot{check.targets[i].child,check.arrivals[i],goal.presets[i],false};
            if(!legacy) recorded[i]=proof(n,i,check.targets[i],check.arrivals[i]);
        }
        if(legacy) {
            remember(check,after);
            auto& x=check.targets[0];
            DisplayClaim old;
            if(!recorded[0].empty() && old.matches(DisplayClaim::value(x.name,x.child,check.arrivals[0])))
                old.clear();
        }
        return true;
    }
    bool add(const Goal& goal) {
        View view;
        if(!scan(view,count)) {blocked=State{Mode::Conflict};return false;}
        // Do not stack a second plug onto an inactive or mirrored first
        // output. A hotplug may still be changing the physical desktop.
        if(count) {
            States first{layoutOf(view,0,goal.side)};
            if(first[0].mode!=Mode::On) return false;
            remember(view,first);
        }
        if(!neighbor(view.outputs,goal.side)) {blocked=State{Mode::Failed,ERROR_BAD_CONFIGURATION};return false;}
        if(!requested(goal)) return false;
        if(auto ec=request(true)) {blocked=State{Mode::Failed,ec};return false;}
        pendingPlug=true;
        // Pair the two readings even when Stop arrives during device creation,
        // so teardown has proof of exactly which device can be disconnected.
        Slot candidate;
        for(int k=0;k<100;++k) {
            Sleep(60);
            if(!scan(view,count+1)) {
                if(amyCount(view.outputs)>count+1) {blocked=State{Mode::Conflict};return false;}
                continue;
            }
            const auto& x=view.targets[count];
            auto stamp=view.arrivals[count];
            if(candidate.child==x.child && candidate.arrival==stamp) {
                if(!count) firstClone.reset();
                slots[count++]=std::move(candidate);
                pendingPlug=false;
                refresh.changed(GetTickCount64());
                return true;
            }
            if(candidate.arrival) {blocked=State{Mode::Conflict};return false;}
            candidate=Slot{x.child,stamp};
        }
        // No second plug or speculative unplug after an ambiguous arrival.
        blocked=State{Mode::Conflict,ERROR_TIMEOUT};
        return false;
    }
    // Windows may initially duplicate a new virtual output onto a laptop
    // panel. As in Manager, only extend an exact, single-panel clone. Once a
    // second output exists, leave the topology entirely under Windows control.
    void extendFirst(const Goal& goal,const View& view) {
        const auto& id=slots[0].child;
        auto panel=mirroredPanel(view.outputs,id);
        if(!firstClone.ready(bool(panel),GetTickCount64())) return;
        auto real=panel->child;
        real.erase(real.find(id),id.size());
        std::vector<std::wstring> names;
        for(const auto& x:view.outputs) if(x.amy) names.push_back(x.name);
        auto plan=extension::plan(real,id,{},names,panel->rect,{},goal.side);
        if(!plan || plan->apply(true)!=ERROR_SUCCESS) return;
        View verified;
        if(!scan(verified,1)) return;
        auto again=mirroredPanel(verified.outputs,id);
        if(!again || again->child!=panel->child || again->name!=panel->name ||
           !EqualRect(&again->rect,&panel->rect) || !requested(goal)) return;
        if(plan->apply(false)==ERROR_SUCCESS) refresh.changed(GetTickCount64());
    }
    bool removeTo(unsigned keep) {
        while(count>keep) {
            View view;
            auto oneGone=[&] {
                if(scan(view,count-1)) return true;
                // The driver chooses which monitor to disconnect. During a
                // full stop only, accept either proven survivor, never a
                // replacement with a new arrival time or an unknown child.
                if(keep || count!=2 || amyCount(view.outputs)!=1) return false;
                std::swap(slots[0],slots[1]);
                if(scan(view,1)) return true;
                std::swap(slots[0],slots[1]);
                return false;
            };
            if(!scan(view,count)) {
                // An external disconnect may have already removed the top.
                // Never unplug if there is any other or unidentified target.
                if(!oneGone()) return false;
                Sleep(100);
                if(!scan(view,count-1)) return false;
            } else {
                Sleep(80);
                if(!scan(view,count) || request(false)!=ERROR_SUCCESS) return false;
                int tries=50;
                while(!oneGone() && --tries) Sleep(50);
                if(!tries) return false;
            }
            slots[--count]=Slot{};
            clearReceipts();
            refresh.changed(GetTickCount64());
        }
        return true;
    }
    // Every mutation starts from a new, fully verified snapshot. A size
    // failure is not a reason to discard an otherwise usable entrance.
    bool placeAt(const Goal& goal,unsigned i,int side) {
        View view;
        if(!scan(view,count) || !requested(goal)) return false;
        auto& x=view.targets[i];
        if(!x.active || IsRectEmpty(&x.rect)) return false;
        auto anchor=neighbor(view.outputs,side);
        if(!anchor) return false;
        LONG w=x.rect.right-x.rect.left,h=x.rect.bottom-x.rect.top;
        auto dest=extension::beside(*anchor,w,h,side);
        for(auto& out:view.outputs) if(out.active && out.name!=x.name) {
            RECT overlap{};
            if(IntersectRect(&overlap,&out.rect,&dest)) return false;
        }
        if(EqualRect(&dest,&x.rect)) return true;
        if(!place(x,*anchor,side)) return false;
        refresh.changed(GetTickCount64());
        for(int k=0;k<18;++k) {
            Sleep(50);
            if(scan(view,count) && EqualRect(&view.targets[i].rect,&dest)) return true;
        }
        return false;
    }
    bool configure(const Goal& goal,unsigned i,bool explicitSide) {
        View view;
        if(!scan(view,count) || !requested(goal)) return false;
        if(!view.targets[i].active) {
            if(count==1 && slots[0].fresh) extendFirst(goal,view);
            return false;
        }
        const int side=i?1-goal.side:goal.side;
        auto observed=layoutOf(view,i,side);
        auto& slot=slots[i];
        if((explicitSide && count==1) || (slot.fresh && !keepInitialLayout(observed,false))) {
            if(!placeAt(goal,i,side) && !requested(goal)) return false;
        }
        slot.fresh=false;
        if(slot.preset!=goal.presets[i]) {
            if(!scan(view,count) || !view.targets[i].active || !requested(goal)) return false;
            observed=layoutOf(view,i,side);
            if(observed.mode==Mode::On) {
                slot.preset=goal.presets[i];
                slot.presetFailed=slot.preset && !applyPreset(view.targets[i],view.outputs,slot.preset,observed.side);
                if(slot.preset && !slot.presetFailed) refresh.changed(GetTickCount64());
            }
        }
        return true;
    }
    States reconcile(const Goal& goal,bool explicitSide,bool retryOpen) {
        if(count>goal.count && (!retainedPair || !goal.count) && !removeTo(goal.count)) {
            // Never retry a removal or hold an ownership claim in idle mode.
            if(!goal.count) {count=0;slots={};blocked={};recorded={};retainedPair=false;}
            return status(goal.count,Mode::Conflict);
        }
        if(!goal.count) {blocked={};retainedPair=false;pendingPlug=false;return {};}
        if(retryOpen && blocked.mode==Mode::Failed) blocked={};
        View view;
        if(!count && blocked.mode==Mode::Off) {
            view.outputs=outputs();
            if(amyCount(view.outputs)) {
                if(!recover(goal,view)) {
                    if(requested(goal)) blocked=State{Mode::Conflict};
                    return status(goal.count,Mode::Conflict);
                }
                explicitSide=false;
            }
        }
        for(unsigned i=0;i<goal.count;++i) {
            if(i>=count) {
                if(blocked.mode!=Mode::Off || !add(goal)) break;
            }
            auto& slot=slots[i];
            if(explicitSide || slot.fresh || slot.preset!=goal.presets[i]) {
                if(!configure(goal,i,explicitSide)) break;
            }
        }
        if(!scan(view,count)) return status(goal.count,Mode::Conflict);
        States next=status(goal.count,Mode::Waiting);
        for(unsigned i=0;i<count;++i) {
            next[i]=layoutOf(view,i,i?1-goal.side:goal.side);
            next[i].presetFailed=slots[i].presetFailed;
        }
        remember(view,next);
        if(count<goal.count && blocked.mode!=Mode::Off)
            for(unsigned i=count;i<goal.count;++i) next[i]=blocked;
        return next;
    }
    void run() {
        std::unique_lock guard(lock);
        auto pending=[&]{return stop || dirty;};
        while(!stop) {
            if(!dirty) {
                if(!wanted.count && !refresh.pending()) cv.wait(guard,pending);
                else {
                    auto delay=refresh.pending()?refresh.delay(GetTickCount64()):600;
                    if(wanted.count) delay=std::min<DWORD>(delay,600);
                    cv.wait_for(guard,std::chrono::milliseconds(delay),pending);
                }
            }
            if(stop) break;
            auto goal=wanted;
            bool explicitSide=forced==goal.side && goal.count;
            if(explicitSide) forced=-1;
            const bool retryOpen=std::exchange(retry,false);
            // A refresh can arrive while the first scan is still in flight.
            // Only retry a blocked baseline. A plug with an ambiguous outcome
            // must never be followed by another plug on a display notification.
            if(std::exchange(rescan,false) && !pendingPlug && blocked.mode==Mode::Conflict)
                blocked={};
            dirty=false;
            guard.unlock();
            auto next=reconcile(goal,explicitSide,retryOpen);
            if(refresh.due(GetTickCount64())) taskbar::notify();
            guard.lock();
            if(!dirty) {
                for(unsigned i=0;i<goal.count;++i)
                    if(next[i].mode==Mode::On && !EqualRect(&current[i].rect,&next[i].rect))
                        refresh.changed(GetTickCount64());
                current=std::move(next);
                quiet=!goal.count;
            }
        }
        guard.unlock();
        removeTo(0);
        if(refresh.pending() && taskbar::target()) {
            Sleep(std::min<DWORD>(1000,refresh.delay(GetTickCount64())));
            taskbar::notify();
        }
    }
    void wake() {
        dirty=true;
        quiet=false;
        current=status(wanted.count,Mode::Waiting);
        cv.notify_one();
    }
public:
    DualManager():worker([this]{run();}) {}
    ~DualManager() {
        {std::lock_guard guard(lock);stop=true;cv.notify_one();}
        worker.join();
    }
    bool idle() {
        std::lock_guard guard(lock);
        return quiet;
    }
    void retryFailed() {
        std::lock_guard guard(lock);
        if(wanted.count && (current[0].mode==Mode::Failed || current[1].mode==Mode::Failed)) {
            retry=true;
            wake();
        }
    }
    void refreshLayout() {
        std::lock_guard guard(lock);
        if(wanted.count) {
            rescan=true;
            wake();
        }
    }
    void reposition(int firstSide) {
        if(firstSide!=0 && firstSide!=1) return;
        std::lock_guard guard(lock);
        forced=firstSide;
        if(wanted.count && wanted.side==forced) wake();
    }
    std::array<State,2> update(bool on,bool second,int firstSide,int preset0,int preset1) {
        Goal goal;
        if(on && (firstSide==0 || firstSide==1)) {
            goal.count=second?2u:1u;
            goal.side=firstSide;
            goal.presets={std::clamp(preset0,0,2),std::clamp(preset1,0,2)};
        }
        std::lock_guard guard(lock);
        if(wanted!=goal) {
            if(!goal.count || forced!=goal.side) forced=-1;
            if(goal.count && wanted.count && wanted.side!=goal.side) forced=goal.side;
            wanted=goal;
            wake();
        }
        return current;
    }
};
}
