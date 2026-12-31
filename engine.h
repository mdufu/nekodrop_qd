#pragma once
#include "gatt.h"
#include <condition_variable>
#include <mutex>
#include <thread>

namespace nm {
struct Snapshot {
    Stage stage=Stage::Idle;
    LONG error=0;
    std::wstring message;
    bool limited=false;
    unsigned session=0;
    std::wstring target;
    unsigned accepted=0, delivered=0, failures=0;
    bool testing=false;
    bool boot=false, dual=false;
    unsigned sentBytes=0;
    bool bytesKnown=true;
    unsigned mapReads=0;
    unsigned motionIntervalMs=0, wheelSteps=0;
    unsigned recoveries=0;
    bool keyboard=false;
    bool two=false;
    unsigned slot=0;
    std::array<std::wstring,2> names{};
    std::array<bool,2> ready{};
    bool blocked=false;
    Travel travel{};
    bool operator==(const Snapshot&) const = default;
};

// Only wait between consecutive live packets. Do not change the system timer
// resolution, spin, queue notifications in parallel or add a delay on top of
// a slow Bluetooth send. Validation runs again after the wait.
class ReportTimer {
    using Clock=std::chrono::steady_clock;
    winrt::handle timer{CreateWaitableTimerExW(nullptr,nullptr,CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                             TIMER_MODIFY_STATE | SYNCHRONIZE)};
public:
    void after(Clock::time_point started,bool freeMotion) {
        using namespace std::chrono_literals;
        // Rate-limit sustained, unpressed motion before it enters the OS.
        // This is local pacing, not a negotiated BLE connection interval.
        const auto due=started+(freeMotion ? 11250us : 7500us);
        const auto remaining=std::chrono::duration_cast<std::chrono::microseconds>(due-Clock::now());
        if(remaining<=0us) return;
        LARGE_INTEGER time{};
        time.QuadPart=-remaining.count()*10; // Relative, 100 ns units
        if(timer && SetWaitableTimer(timer.get(),&time,0,nullptr,nullptr,FALSE)) {
            if(WaitForSingleObject(timer.get(),15)!=WAIT_FAILED) return;
        }
        std::this_thread::sleep_until(due);
    }
};

struct ReconnectTimes {
    using Ms=std::chrono::milliseconds;
    static constexpr Ms loss{4000}, adGrace{4500}, stable{30000};
    static constexpr Ms retry[]={Ms{1000},Ms{3000},Ms{8000},Ms{18000},Ms{30000}};
};

inline bool retryableLinkFailure(LONG code, bool previouslyLive) {
    // The two private HRESULT ranges are assigned in gatt.h and session().
    // Never retry user/policy denials, malformed reports or protocol errors.
    const auto hr=unsigned(code);
    // During controller re-enumeration even a known working adapter can
    // briefly lose its reported LE peripheral capability (0x80070032).
    // Limit this exception to a proven radio in the same start/stop cycle.
    if(previouslyLive && (code==HRESULT_FROM_WIN32(ERROR_NOT_SUPPORTED) ||
       hr==0x80040206u || hr==0x80040306u)) return true;
    return (hr>=0x80040300u && hr<=0x80040304u) ||
           (hr>=0x80040201u && hr<=0x80040203u) ||
           code==HRESULT_FROM_WIN32(ERROR_TIMEOUT) ||
           code==HRESULT_FROM_WIN32(ERROR_CONNECTION_ABORTED) ||
           code==HRESULT_FROM_WIN32(ERROR_DEVICE_NOT_CONNECTED) ||
           code==HRESULT_FROM_WIN32(ERROR_DEVICE_NOT_AVAILABLE) ||
           code==HRESULT_FROM_WIN32(ERROR_NOT_READY) ||
           code==HRESULT_FROM_WIN32(ERROR_BUSY) ||
           code==HRESULT_FROM_WIN32(ERROR_SEM_TIMEOUT) ||
           code==RO_E_CLOSED;
}

// UI only enqueues data. All GATT work, including the last button-up, stays on the MTA.
template<typename Server=ble::Server,typename Times=ReconnectTimes>
class Engine {
    using Peer=decltype(std::declval<Server&>().peer());
    using Clock=std::chrono::steady_clock;
    std::mutex mu;
    std::condition_variable cv;
    Snapshot view;
    bool quit=false, running=false, neutral=false, notifying=false;
    bool multi=false;
    std::optional<unsigned> requested;
    hid::Format format=hid::Format::Wheel;
    std::optional<Report> wake;
    // Only a deliberate Esc during virtual-screen capture can start this.
    // The worker releases every held button and modifier before the first step.
    struct Park {
        Report step{};
        Clock::time_point deadline{};
        int remaining=16;
    };
    std::optional<Park> parking;
    unsigned priorButtons=0, testStep=0;
    Clock::time_point testDue{};
    Clock::time_point priorMotion{};
    unsigned meanUs=0;
    Reports reports;
    std::thread thread;
    bool beginLocked(unsigned session) {
        // Do not charge a late completion to a newly started test or capture.
        if (!running || view.stage!=Stage::Ready || session!=view.session ||
            neutral || notifying || view.testing || requested || view.blocked) return false;
        reports.reset();
        priorButtons=0;
        view.accepted=view.delivered=view.failures=0;
        view.travel={};
        view.sentBytes=0;
        view.motionIntervalMs=view.wheelSteps=meanUs=0;
        priorMotion={};
        view.bytesKnown=true;
        return true;
    }
    void measureLocked(Report const& report,Clock::time_point finished) {
        using namespace std::chrono_literals;
        view.wheelSteps+=report[3]<128 ? unsigned(report[3]) : 256u-report[3];
        if(!report[1] && !report[2]) return;
        view.travel.add(report);
        auto delta=finished-priorMotion;
        if(priorMotion!=Clock::time_point{} && delta<=120ms) {
            auto us=unsigned(std::chrono::duration_cast<std::chrono::microseconds>(delta).count());
            meanUs=meanUs ? (7*meanUs+us+4)/8 : us;
            view.motionIntervalMs=(meanUs+500)/1000;
        } else meanUs=0;
        priorMotion=finished;
    }
    void resetLocked() {
        parking.reset();
        view.testing=false;
        wake.reset();
        if (view.stage==Stage::Captured) {
            neutral=true;
            view.stage=Stage::Ready;
        }
        reports.reset();
    }
    void switchLocked(unsigned slot) {
        resetLocked();
        ++view.session;
        requested=slot;
        view.stage=Stage::Starting;
        view.keyboard=false;
        cv.notify_all();
    }
    bool active() {
        std::lock_guard lk(mu);
        return running;
    }
    void session(unsigned& retries,bool& previouslyLive,ble::Bindings& slots) {
        using namespace std::chrono_literals;
        Server server;
        server.build(format);
        if (!active()) return;
        server.start();
        ReportTimer pacing;
        Peer target;
        auto deadline=Clock::now()+Times::adGrace;
        Clock::time_point healthy{},lost{};
        bool wasSubscribed=false;
        unsigned lostRevision=0;
        auto last=Clock::now();
        auto send=[&](const Report& report,bool probeOnly=false) {
            try {
                auto bytes=server.notify(target,report,probeOnly);
                if (report!=Report{}) {
                    std::lock_guard lk(mu);
                    if (bytes) view.sentBytes+=*bytes;
                    else view.bytesKnown=false;
                    if (bytes && *bytes!=hid::wireSize(format,target.boot))
                        throw winrt::hresult_error(HRESULT_FROM_WIN32(ERROR_WRITE_FAULT),
                            L"蓝牙通知长度异常，Windows 报告发送 "+std::to_wstring(*bytes)+L" 字节");
                }
            }
            catch (...) {
                std::lock_guard lk(mu);
                ++view.failures;
                throw;
            }
        };
        bool keyHeld=false;
        auto sendKey=[&](KeyReport const& keys) {
            // A timeout may occur after delivery. Attempt to clear held keys
            // on the original, still-subscribed receiver before unwinding.
            if(keys!=KeyReport{}) keyHeld=true;
            try {
                auto bytes=server.notifyKeyboard(target,keys);
                if(bytes && *bytes!=keys.size())
                    throw winrt::hresult_error(HRESULT_FROM_WIN32(ERROR_WRITE_FAULT),L"键盘报告长度异常");
                keyHeld=keys!=KeyReport{};
            } catch(...) {
                std::lock_guard lk(mu);
                ++view.failures;
                throw;
            }
        };
        auto release=[&] {
            bool ok=bool(target.client);
            if (target.client) {
                try { send(Report{}); } catch (...) {ok=false;}
                if(keyHeld) {
                    try { sendKey(KeyReport{}); } catch (...) {ok=false;}
                    keyHeld=false;
                }
            }
            return ok;
        };
        try {
            for (;;) {
                std::optional<Report> packet;
                std::optional<KeyReport> keys;
                bool clear=false, end=false, testing=false, waking=false, livePending=false, parkingStep=false;
                unsigned selected=0;
                if(multi) {
                    std::unique_lock guard(mu);
                    if(requested) {
                        // A handoff happens strictly after all in-flight reports
                        // and the old slot's key/button ups on this same MTA.
                        if(std::exchange(neutral,false)) {
                            notifying=true;
                            guard.unlock();
                            release();
                            guard.lock();
                            notifying=false;
                        }
                        if(!running) return;
                        view.slot=*requested;
                        requested.reset();
                        target=Peer{};
                    }
                    selected=view.slot;
                }
                const auto ad=server.advertisement();
                const bool limited=ad==ble::Ad::StartedWithoutAllAdvertisementData;
                const bool advertising=ad==ble::Ad::Started || limited;
                ble::PeerSet<Peer> peers;
                if(multi) {
                    if constexpr(requires {server.peers(slots);}) peers=server.peers(slots);
                    else peers.blocked=true;
                    if(peers.blocked) for(auto& p:peers.devices) p.stage=Stage::Multiple;
                } else peers.devices[0]=server.peer();
                auto& peer=peers.devices[selected];
                const bool connected=peer.client || (multi && (peers.blocked || peers.devices[1-selected].client));
                auto now=Clock::now();
                if (advertising || connected) {
                    previouslyLive=true;
                    deadline=now+Times::adGrace;
                    if (healthy==Clock::time_point{}) healthy=now;
                    if (now-healthy>=Times::stable) retries=0;
                } else {
                    healthy={};
                }
                if (!advertising && !connected && now>=deadline)
                    throw winrt::hresult_error(winrt::hresult(0x80040300u+unsigned(server.adError())),
                                               L"广播未启动，请检查蓝牙或停止其他广播后重试");
                if (!advertising && !connected) peer.stage=Stage::Starting;
                // A suspended phone still has a live subscription. Only pulse
                // the advertisement once after a previously connected phone
                // has gone, never during first pairing or a brief transition.
                if(peer.client) wasSubscribed=true;
                if(peer.stage==Stage::Multiple) wasSubscribed=false;
                if(!wasSubscribed || peer.stage!=Stage::Pairing) lost={};
                else if(lost==Clock::time_point{} || lostRevision!=peer.revision) {
                    lost=now;
                    lostRevision=peer.revision;
                } else if(now-lost>=Times::loss && active()) {
                    wasSubscribed=false;
                    if(server.refresh(lostRevision)) {
                        deadline=Clock::now()+Times::adGrace;
                        std::lock_guard guard(mu);
                        ++view.recoveries;
                    }
                    continue; // re-read subscriptions even if the pulse was cancelled
                }
                {
                    std::lock_guard lk(mu);
                    end=!running;
                    if(!end && requested) continue;
                    view.two=slots.full();
                    view.blocked=peers.blocked;
                    view.names=slots.names;
                    for(unsigned i=0;i<2;++i)
                        view.ready[i]=!peers.blocked && peers.devices[i].stage==Stage::Ready;
                    if(!end && multi && !view.ready[selected] && view.ready[1-selected]) {
                        switchLocked(1-selected);
                        continue;
                    }
                    view.limited=limited;
                    view.target=peer.name;
                    view.boot=peer.boot;
                    view.dual=peer.dual;
                    view.keyboard=format==hid::Format::Combo && peer.keyboard;
                    view.mapReads=peer.mapReads;
                    bool changed=target.id!=peer.id || target.revision!=peer.revision ||
                                 target.boot!=peer.boot || target.keyboard!=peer.keyboard ||
                                 (multi && target.stage!=peer.stage);
                    if (end || changed || peer.stage!=Stage::Ready) resetLocked();
                    if (changed) ++view.session;
                    clear=std::exchange(neutral,false);
                    if (!end && view.stage!=Stage::Captured) view.stage=peer.stage;
                    if (!end && !clear && view.stage==Stage::Captured) {
                        // Never let coalescing erase the independent wake motion.
                        if(parking) {
                            if(now>=parking->deadline) resetLocked();
                            else { parkingStep=true; packet=parking->step; }
                        }
                        else if (wake) { waking=true; packet=std::exchange(wake,std::nullopt); }
                        else livePending=!reports.empty() || (reports.held() && now-last>=95ms);
                    } else if (view.testing && now>=testDue) {
                        // Sweep both axes through the origin, including an inward
                        // leg from every edge. No buttons or wheel.
                        testing=true;
                        auto i=testStep%16;
                        Report step{};
                        step[testStep<16 ? 1:2]=uint8_t(i<4 || i>=12 ? 28 : -28);
                        packet=step;
                    }
                    notifying=clear || livePending || packet.has_value();
                }
                if (clear && !release()) {
                    std::lock_guard guard(mu);
                    if(parking) resetLocked();
                }
                if (end) return;
                target=peer;
                bool transmit=false;
                if (packet || livePending) {
                    bool valid=server.valid(target);
                    std::lock_guard lk(mu);
                    if (!valid) resetLocked();
                    if(parking && Clock::now()>=parking->deadline) resetLocked();
                    const bool activeInput=running && (testing ? view.testing :
                        view.stage==Stage::Captured && parkingStep==parking.has_value());
                    // Coalesce up to the last possible instant. In particular,
                    // a reversal can cancel unsent motion during validation.
                    if (livePending && activeInput) {
                        keys=reports.popKey();
                        if(!keys) packet=reports.popLive();
                        if (!keys && !packet && reports.held() && now-last>=95ms)
                            packet=Report{uint8_t(reports.held()),0,0,0};
                    }
                    transmit=activeInput && (packet || keys);
                }
                const auto started=Clock::now();
                if (transmit) {
                    try {
                        if(keys) sendKey(*keys);
                        else send(*packet,!multi && testing && (*packet)[2]!=0);
                    }
                    catch(winrt::hresult_error const& e) {
                        // Losing the subscriber during a guarded pointer test
                        // cancels the sweep, not the running mouse service.
                        if((!multi && !testing && !keys) || e.code()!=E_ABORT) throw;
                        std::lock_guard guard(mu);
                        resetLocked();
                        notifying=false;
                        continue;
                    }
                    last=Clock::now();
                }
                std::unique_lock lk(mu);
                notifying=false;
                if (transmit) {
                    if (packet && *packet!=Report{}) ++view.delivered;
                    if(parkingStep && parking && --parking->remaining==0) resetLocked();
                    if (packet && !testing && !waking && !parkingStep) measureLocked(*packet,last);
                    if (testing && view.testing) {
                        testDue=now+55ms;
                        if (++testStep==32) view.testing=false;
                    }
                    if (!testing && running && view.stage==Stage::Captured) {
                        lk.unlock();
                        // The wake must precede input, but must not add a whole
                        // pacing period before the first real sample.
                        if (!waking) pacing.after(started,packet && !(*packet)[0] && !(*packet)[3]);
                        continue;
                    }
                }
                auto due = view.testing ? testDue : now+(view.stage==Stage::Captured ? 12ms : 130ms);
                cv.wait_until(lk,due,[&]{return !running || neutral || wake || requested || parking ||
                    (view.testing && Clock::now()>=testDue) ||
                    (view.stage==Stage::Captured && !reports.empty());});
            }
        } catch (...) {
            release();
            throw;
        }
    }
    void loop() {
        winrt::init_apartment();
        std::unique_lock lk(mu);
        unsigned retries=0;
        bool previouslyLive=false;
        ble::Bindings slots;
        for (;;) {
            cv.wait(lk,[&]{return running || quit || view.stage==Stage::Stopping;});
            if (quit) return;
            lk.unlock();
            LONG code=0;
            std::wstring detail;
            try { if (active()) session(retries,previouslyLive,slots); }
            catch (winrt::hresult_error const& e) {
                code=e.code().value;
                detail=e.message().c_str();
            } catch (...) { code=E_FAIL; detail=L"蓝牙服务异常"; }
            lk.lock();
            resetLocked();
            neutral=notifying=false;
            requested.reset();
            view.ready={};
            slots.pending={};
            view.limited=false;
            view.keyboard=false;
            view.target.clear();
            if(running && retryableLinkFailure(code,previouslyLive) && retries<std::size(Times::retry)) {
                // The failed Server has been destroyed on this MTA. Disarm all
                // input before waiting, and do not resurrect a stopped service.
                ++view.session;
                ++view.recoveries;
                view.stage=Stage::Starting;
                view.boot=view.dual=false;
                view.mapReads=0;
                const auto delay=Times::retry[retries++];
                if(!cv.wait_for(lk,delay,[&]{return !running || quit;})) continue;
            }
            retries=0;
            previouslyLive=false;
            slots={};
            view.names={};
            view.slot=0;
            view.two=view.blocked=false;
            if (running && code) {
                view.stage=Stage::Error;
                view.error=code;
                view.message=detail;
            } else {
                view.stage=Stage::Idle;
                view.error=0;
                view.message.clear();
            }
            running=false;
        }
    }
public:
    Engine():thread([this]{loop();}){}
    ~Engine() {
        {
            std::lock_guard lk(mu);
            resetLocked();
            running=false;
            quit=true;
            cv.notify_all();
        }
        thread.join();
    }
    Snapshot state() { std::lock_guard lk(mu); return view; }
    void start(hid::Format selected=hid::Format::Wheel,bool dualMode=false) {
        std::lock_guard lk(mu);
        if (view.stage!=Stage::Idle && view.stage!=Stage::Error) return;
        view={Stage::Starting,0,L"",false,view.session+1,{}};
        format=selected;
        multi=dualMode;
        running=true;
        cv.notify_all();
    }
    bool select(unsigned slot) {
        std::lock_guard lk(mu);
        if(!running || !multi || view.blocked || slot>=2 || !view.ready[slot]) return false;
        if(requested) return *requested==slot;
        if(view.slot!=slot) switchLocked(slot);
        return true;
    }
    void stop() {
        std::lock_guard lk(mu);
        resetLocked();
        if (view.stage==Stage::Error) {
            view.stage=Stage::Idle;
            view.error=0;
            view.message.clear();
        }
        if (running) view.stage=Stage::Stopping;
        running=false;
        cv.notify_all();
    }
    bool capture(unsigned session,int step=3,bool vertical=false) {
        std::lock_guard lk(mu);
        if (!beginLocked(session)) return false;
        wake=Report{};
        (*wake)[vertical ? 2 : 1]=uint8_t(step<0 ? -3 : 3);
        view.stage=Stage::Captured;
        cv.notify_all();
        return true;
    }
    bool testPointer(unsigned session) {
        std::lock_guard lk(mu);
        if (!beginLocked(session)) return false;
        testStep=0;
        testDue=Clock::now();
        view.testing=true;
        cv.notify_all();
        return true;
    }
    void release() {
        std::lock_guard lk(mu);
        resetLocked();
        cv.notify_all();
    }
    bool park(unsigned session,int side) {
        std::lock_guard lk(mu);
        if(!running || view.stage!=Stage::Captured || session!=view.session ||
           requested || view.blocked || parking || (side!=0 && side!=1 && side!=3 && side!=4)) return false;
        Park plan;
        plan.step[side<2?1:2]=uint8_t(side==0 || side==3?-127:127);
        plan.deadline=Clock::now()+std::chrono::milliseconds(420);
        reports.reset();
        wake.reset();
        neutral=true;
        parking=plan;
        cv.notify_all();
        return true;
    }
    bool sendKeys(unsigned session,KeyReport const& keys) {
        std::lock_guard lk(mu);
        if(!running || view.stage!=Stage::Captured || parking || !view.keyboard || view.session!=session)
            return false;
        const bool ok=reports.key(keys);
        if(!ok) resetLocked();
        cv.notify_all();
        return ok;
    }
    bool push(int dx,int dy,int wheel,unsigned buttons,int speed,bool reverse) {
        std::lock_guard lk(mu);
        if (view.stage!=Stage::Captured || parking) return false;
        if(view.boot || format==hid::Format::Basic) wheel=0;
        bool ok=reports.input(dx,dy,wheel,buttons,speed,reverse);
        if (!ok) resetLocked();
        else {
            buttons&=7;
            if (dx || dy || wheel || buttons!=priorButtons) ++view.accepted;
            priorButtons=buttons;
        }
        cv.notify_all();
        return ok;
    }
};
}
