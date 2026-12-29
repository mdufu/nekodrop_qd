// No Bluetooth API is invoked. Exercise the real worker using a simulated peripheral.
#include "engine.h"
#include <cstdio>
#include <cstdlib>
#include <vector>

using namespace nm;
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;
#define REQUIRE(...) do { if (!(__VA_ARGS__)) { std::fprintf(stderr, "line %d: %s\n", __LINE__, #__VA_ARGS__); std::abort(); } } while (false)

struct SimPeer {
    Stage stage=Stage::Pairing;
    bool client=false;
    unsigned id=0, revision=0;
    std::wstring name;
    bool boot=false, dual=false;
    unsigned mapReads=2;
    bool keyboard=false;
};
struct Output {
    SimPeer peer;
    Report payload;
    Clock::time_point when;
    bool probeOnly=false;
    std::optional<KeyReport> keys{};
};
struct Fixture {
    const std::thread::id ui=std::this_thread::get_id();
    std::atomic<int> built=0, started=0, destroyed=0;
    std::atomic<int> refreshed=0;
    std::atomic<LONG> sendError=0, keyError=0;
    std::atomic<int> unavailableBuilds=0;
    std::atomic<bool> failBuild=false, failSend=false, pauseBuild=false;
    std::atomic<bool> blockValidation=false, validating=false;
    std::atomic<ble::Ad> ad=ble::Ad::StartedWithoutAllAdvertisementData;
    std::mutex mu;
    SimPeer current;
    std::vector<Output> sent;
    void change(Stage stage, unsigned id, unsigned revision, bool keyboard=false) {
        std::lock_guard lk(mu);
        current={stage, id!=0, id, revision,id ? L"test"+std::to_wstring(id) : L""};
        current.keyboard=keyboard;
    }
    std::vector<Output> log() {
        std::lock_guard lk(mu);
        return sent;
    }
} rig;

struct FakeServer {
    hid::Format format=hid::Format::Basic;
    const std::thread::id owner=std::this_thread::get_id();
    void checkThread() const {
        REQUIRE(owner!=rig.ui && owner==std::this_thread::get_id());
    }
    ~FakeServer() { checkThread(); ++rig.destroyed; }
    void build(hid::Format value) {
        checkThread();
        format=value;
        ++rig.built;
        while (rig.pauseBuild) std::this_thread::sleep_for(1ms);
        if (rig.unavailableBuilds>0) {
            --rig.unavailableBuilds;
            throw winrt::hresult_error(HRESULT_FROM_WIN32(ERROR_NOT_SUPPORTED),L"adapter restarting");
        }
        if (rig.failBuild.exchange(false)) throw std::runtime_error("build");
    }
    void start() { checkThread(); ++rig.started; }
    bool refresh(unsigned revision) {
        auto p=peer();
        if(p.client || p.stage!=Stage::Pairing || p.revision!=revision) return false;
        ++rig.refreshed;
        return true;
    }
    ble::Ad advertisement() const { checkThread(); return rig.ad.load(); }
    int adError() const { return 0; }
    SimPeer peer() const {
        checkThread();
        std::lock_guard lk(rig.mu);
        return rig.current;
    }
    bool valid(SimPeer p) const {
        if (rig.blockValidation) {
            rig.validating=true;
            while (rig.blockValidation) std::this_thread::sleep_for(1ms);
            rig.validating=false;
        }
        auto now=peer();
        return now.stage==Stage::Ready && now.id==p.id && now.revision==p.revision;
    }
    std::optional<unsigned> notify(SimPeer p, Report r, bool probeOnly=false) {
        checkThread();
        REQUIRE(p.client);
        if(r!=Report{}) {
            if(auto e=rig.sendError.exchange(0))
                throw winrt::hresult_error(winrt::hresult(e),L"link lost");
        }
        if (r!=Report{} && rig.failSend.exchange(false))
            throw winrt::hresult_error(E_ACCESSDENIED,L"fake notify");
        std::lock_guard lk(rig.mu);
        rig.sent.push_back({p,r,Clock::now(),probeOnly});
        return p.boot || format==hid::Format::Basic ? 3u : (format==hid::Format::Wide ? 6u:4u);
    }
    std::optional<unsigned> notifyKeyboard(SimPeer p, KeyReport const& keys) {
        checkThread();
        REQUIRE(p.client && p.keyboard && format==hid::Format::Combo);
        if(auto error=rig.keyError.exchange(0))
            throw winrt::hresult_error(winrt::hresult(error),L"keyboard subscription changed");
        std::lock_guard lk(rig.mu);
        rig.sent.push_back({p,{},Clock::now(),false,keys});
        return 8u;
    }
};
using Mouse=Engine<FakeServer>;

template<class F>
void await(F condition, int line) {
    auto deadline=Clock::now()+3s;
    while (!condition()) {
        if (Clock::now()>=deadline) {
            std::fprintf(stderr,"timeout at line %d\n",line);
            std::abort();
        }
        std::this_thread::sleep_for(2ms);
    }
}
#define WAIT(...) await([&]{return (__VA_ARGS__);},__LINE__)

static unsigned press(Mouse& m, unsigned id, unsigned revision) {
    WAIT(m.state().stage==Stage::Ready);
    REQUIRE(m.state().target==L"test"+std::to_wstring(id));
    auto session=m.state().session;
    REQUIRE(!m.capture(session-1));
    auto n=rig.log().size();
    WAIT(m.capture(session));
    REQUIRE(m.state().stage==Stage::Captured && !m.capture(session) && !m.testPointer(session));
    REQUIRE(m.push(0,0,0,1,1,false));
    WAIT(m.state().delivered>=2);
    REQUIRE(m.state().accepted==1 && !m.state().failures);
    auto wake=rig.log()[n], down=rig.log()[n+1];
    REQUIRE(wake.peer.id==id && wake.peer.revision==revision && wake.payload==Report{0,3,0,0});
    REQUIRE(down.peer.id==id && down.peer.revision==revision && down.payload==Report{1,0,0,0});
    return session;
}

static void released(Mouse& m, Stage next, unsigned prior, unsigned revision) {
    WAIT(m.state().stage==next && !rig.log().empty() && rig.log().back().payload==Report{});
    auto up=rig.log().back();
    REQUIRE(up.peer.id==prior && up.peer.revision==revision);
    REQUIRE(!m.push(5,2,0,1,1,false));
}

static void run() {
    Mouse m;
    REQUIRE(m.state().stage==Stage::Idle && !m.capture(0) && !m.testPointer(0));
    m.start(hid::Format::Wide);
    m.start();
    WAIT(m.state().stage==Stage::Pairing);
    REQUIRE(m.state().limited && rig.started==1 && !m.capture(m.state().session));
    REQUIRE(!m.testPointer(m.state().session));
    REQUIRE(!m.push(1,0,0,0,1,false));

    rig.ad=ble::Ad::Started;
    rig.change(Stage::Ready,1,1);
    auto first=press(m,1,1);
    REQUIRE(!m.state().limited);
    WAIT(m.state().delivered>=3);
    auto held=rig.log();
    REQUIRE(held[2].when-held[1].when>=95ms && held[2].payload==held[1].payload);
    REQUIRE(m.push(12,-4,120,1,2,true));
    WAIT(std::ranges::any_of(rig.log(), [](const Output& o){return o.payload==Report{1,12,252,255};}));
    m.release();
    released(m,Stage::Ready,1,1);
    REQUIRE(m.state().accepted==2 && m.state().delivered==rig.log().size()-1);

    REQUIRE(press(m,1,1)==first);
    rig.change(Stage::Suspended,1,1);
    released(m,Stage::Suspended,1,1);
    REQUIRE(!m.capture(m.state().session) && !m.testPointer(m.state().session));
    rig.change(Stage::Ready,1,1);
    press(m,1,1);
    rig.change(Stage::Pairing,0,2);
    released(m,Stage::Pairing,1,1);
    rig.change(Stage::Ready,1,3);
    REQUIRE(press(m,1,3)!=first);
    rig.change(Stage::Multiple,0,4);
    released(m,Stage::Multiple,1,3);
    REQUIRE(!m.capture(m.state().session) && !m.testPointer(m.state().session));

    rig.change(Stage::Ready,1,5);
    auto old=press(m,1,5);
    rig.change(Stage::Ready,2,6);
    released(m,Stage::Ready,1,5);
    REQUIRE(!m.capture(old));
    old=press(m,2,6);
    rig.change(Stage::Ready,2,7); // same device, new subscription
    released(m,Stage::Ready,2,6);
    REQUIRE(!m.capture(old));

    press(m,2,7);
    rig.failSend=true;
    REQUIRE(m.push(1,0,0,1,1,false));
    released(m,Stage::Error,2,7);
    REQUIRE(m.state().error==E_ACCESSDENIED && !m.state().message.empty());
    auto error=m.state();
    REQUIRE(error.accepted==2 && error.delivered>=2 && error.failures==1);
    m.stop();
    REQUIRE(m.state().stage==Stage::Idle && m.state().accepted==error.accepted &&
            m.state().delivered==error.delivered && m.state().failures==error.failures);
    REQUIRE(rig.destroyed==1);
    rig.failBuild=true;
    m.start();
    WAIT(m.state().stage==Stage::Error);
    REQUIRE(m.state().error==E_FAIL && rig.built==2 && rig.started==1 && rig.destroyed==2);
    REQUIRE(!m.state().accepted && !m.state().delivered && !m.state().failures);
    m.stop();
    REQUIRE(m.state().stage==Stage::Idle && !m.state().error && m.state().message.empty());

    rig.pauseBuild=true;
    m.start();
    WAIT(rig.built==3);
    m.stop();
    REQUIRE(m.state().stage==Stage::Stopping);
    rig.pauseBuild=false;
    WAIT(m.state().stage==Stage::Idle);
    REQUIRE(rig.started==1 && rig.destroyed==3);
    m.start();
    old=press(m,2,7);
    REQUIRE(m.state().error==0 && m.state().message.empty());
    m.stop();
    released(m,Stage::Idle,2,7);
    REQUIRE(m.state().accepted==1 && m.state().delivered>=2);
    REQUIRE(rig.destroyed==4);
    m.start();
    REQUIRE(press(m,2,7)!=old);
    // Leave a button held. Destruction must send a neutral report and join.
}

static void diagnostics() {
    Mouse m;
    rig.change(Stage::Ready,10,1);
    m.start(hid::Format::Narrow);
    WAIT(m.state().stage==Stage::Ready);
    auto token=m.state().session;
    auto base=rig.log().size();
    REQUIRE(m.capture(token,-3));
    REQUIRE(m.push(0,0,0,0,1,false) && !m.state().accepted);
    REQUIRE(m.push(7,0,0,0,2,false));
    WAIT(m.state().delivered==2);
    REQUIRE(rig.log()[base].payload==Report{0,253,0,0});
    REQUIRE(rig.log()[base+1].payload==Report{0,7,0,0});
    REQUIRE(m.push(0,0,0,1,1,false));
    REQUIRE(m.push(0,0,0,0,1,false));
    REQUIRE(m.push(1,0,0,0,0,false)); // subpixel motion counts as a raw sample
    WAIT(rig.log().size()==base+4);
    REQUIRE(m.state().accepted==4 && m.state().delivered==3);
    m.release();
    WAIT(rig.log().size()==base+5);
    REQUIRE(!m.testPointer(token-1) && m.state().accepted==4 && m.state().delivered==3);
    base=rig.log().size();
    WAIT(m.capture(token,3,true));
    WAIT(rig.log().size()==base+1);
    REQUIRE(rig.log()[base].payload==Report{0,0,3,0});
    m.release();
    WAIT(rig.log().size()==base+2);

    // The entire sweep must remain button-free and return to its origin.
    base=rig.log().size();
    WAIT(m.testPointer(token));
    REQUIRE(m.state().stage==Stage::Ready && m.state().testing);
    REQUIRE(!m.capture(token) && !m.testPointer(token) && !m.push(1,2,3,1,1,false));
    WAIT(!m.state().testing);
    auto d=m.state();
    REQUIRE(d.stage==Stage::Ready && d.delivered==32 && !d.failures && !d.accepted);
    REQUIRE(d.bytesKnown && d.sentBytes==128 && !d.boot && d.mapReads==2);
    auto log=rig.log();
    REQUIRE(log.size()==base+32 && log.back().when-log[base].when>=900ms);
    int x=0,y=0;
    bool right=false, left=false, up=false, down=false;
    for (auto i=base; i<log.size(); ++i) {
        const auto& o=log[i];
        auto r=o.payload;
        REQUIRE(o.peer.id==10 && o.peer.revision==1 && !r[0] && !r[3]);
        REQUIRE(i-base<16 ? (r[1] && !r[2]) : (r[2] && !r[1]));
        REQUIRE(o.probeOnly==(i-base>=16));
        x+=r[1]<128 ? int(r[1]) : int(r[1])-256;
        y+=r[2]<128 ? int(r[2]) : int(r[2])-256;
        right|=x>0;
        left|=x<0;
        down|=y>0;
        up|=y<0;
    }
    REQUIRE(right && left && up && down && !x && !y);

    // Cancel an already selected test packet before it reaches notify().
    base=log.size();
    rig.blockValidation=true;
    REQUIRE(m.testPointer(token));
    WAIT(rig.validating.load());
    m.release();
    REQUIRE(!m.state().testing && !m.state().delivered);
    rig.blockValidation=false;
    WAIT(!rig.validating);
    WAIT(m.testPointer(token));
    WAIT(m.state().delivered>=2);
    rig.change(Stage::Ready,11,2);
    WAIT(!m.state().testing && m.state().session!=token);
    REQUIRE(!m.testPointer(token) && m.state().delivered>=2);
    log=rig.log();
    REQUIRE(log.size()-base==m.state().delivered);
    for (auto i=base; i<log.size(); ++i) REQUIRE(log[i].peer.id==10 && !log[i].payload[0]);

    REQUIRE(m.testPointer(m.state().session));
    WAIT(m.state().delivered>=2);
    rig.change(Stage::Pairing,0,3);
    WAIT(m.state().stage==Stage::Pairing);
    REQUIRE(!m.state().testing && m.state().delivered>=2);
    rig.change(Stage::Ready,12,4);
    WAIT(m.state().stage==Stage::Ready);
    REQUIRE(m.testPointer(m.state().session));
    WAIT(m.state().delivered>=2);
    m.stop();
    WAIT(m.state().stage==Stage::Idle);
    REQUIRE(!m.state().testing && m.state().delivered>=2 && !m.state().failures);
    m.start();
    WAIT(m.state().stage==Stage::Ready);
    REQUIRE(!m.state().delivered);
    rig.failSend=true;
    REQUIRE(m.testPointer(m.state().session));
    WAIT(m.state().stage==Stage::Error);
    REQUIRE(!m.state().testing && m.state().failures==1 && !m.state().delivered && !m.state().accepted);
}

static void switchMode() {
    Mouse m;
    rig.change(Stage::Ready,15,1);
    m.start(hid::Format::Wide);
    auto token=press(m,15,1);
    REQUIRE(m.state().sentBytes==6*m.state().delivered);
    {
        std::lock_guard lk(rig.mu);
        rig.current.boot=rig.current.dual=true;
    }
    released(m,Stage::Ready,15,1);
    REQUIRE(!rig.log().back().peer.boot);
    auto s=m.state();
    REQUIRE(s.session!=token && s.boot && s.dual && !m.capture(token));
    WAIT(m.testPointer(s.session));
    WAIT(!m.state().testing);
    REQUIRE(m.state().delivered==32 && m.state().sentBytes==96 && rig.log().back().peer.boot);
}

static void basicMode() {
    Mouse m;
    rig.change(Stage::Ready,16,1);
    m.start(hid::Format::Basic);
    WAIT(m.state().stage==Stage::Ready);
    auto token=m.state().session;
    auto n=rig.log().size();
    REQUIRE(m.capture(token));
    REQUIRE(m.push(0,0,120,0,1,false));
    REQUIRE(m.push(0,28,120,0,2,false));
    WAIT(m.state().delivered==2);
    REQUIRE(rig.log()[n+1].payload==Report{0,0,28,0} && !rig.log()[n+1].probeOnly);
    m.release();
    WAIT(m.testPointer(token));
    WAIT(!m.state().testing);
    REQUIRE(m.state().sentBytes==96 && m.state().delivered==32 && !m.state().failures);
}

static void liveBurst() {
    Mouse m;
    rig.change(Stage::Ready,18,1);
    m.start(hid::Format::Wheel);
    WAIT(m.state().stage==Stage::Ready);
    auto n=rig.log().size();
    REQUIRE(m.capture(m.state().session));
    WAIT(m.state().delivered==1);
    rig.blockValidation=true;
    REQUIRE(m.push(24,0,0,0,2,false));
    WAIT(rig.validating.load());
    // A delayed subscriber check must not strand a stale packet outside the queue.
    REQUIRE(m.push(-24,0,0,0,2,false));
    REQUIRE(m.push(0,960,0,0,2,false));
    REQUIRE(m.push(0,0,0,1,2,false));
    REQUIRE(m.push(0,0,0,0,2,false));
    rig.blockValidation=false;
    WAIT(rig.log().size()>=n+5);
    auto sent=rig.log();
    REQUIRE(sent[n+1].payload==Report{0,0,127,0});
    REQUIRE(sent[n+2].payload==Report{0,0,127,0});
    REQUIRE(sent[n+3].payload==Report{1,0,0,0});
    REQUIRE(sent[n+4].payload==Report{});
    m.release();
    puts("PASS slow-validation coalescing, bounded motion tail and ordered click");
}

static void wheelMode() {
    Mouse m;
    rig.change(Stage::Ready,17,1);
    m.start(hid::Format::Wheel);
    WAIT(m.state().stage==Stage::Ready);
    auto n=rig.log().size();
    REQUIRE(m.capture(m.state().session));
    REQUIRE(m.push(8,0,60,0,1,false));
    WAIT(m.state().delivered==2);
    REQUIRE(rig.log()[n+1].payload==Report{0,5,0,0} && !m.state().wheelSteps);
    REQUIRE(m.push(0,-8,60,0,1,false));
    WAIT(m.state().delivered==3);
    REQUIRE(rig.log()[n+2].payload==Report{0,0,251,1});
    REQUIRE(m.state().motionIntervalMs>0);
    REQUIRE(m.push(0,0,240,0,1,true));
    WAIT(m.state().delivered==4);
    REQUIRE(rig.log()[n+3].payload==Report{0,0,0,254});
    REQUIRE(m.state().sentBytes==16 && m.state().wheelSteps==3);
    m.release();
    WAIT(m.capture(m.state().session));
    REQUIRE(!m.state().motionIntervalMs && !m.state().wheelSteps);
    {
        std::lock_guard lk(rig.mu);
        rig.current.boot=true;
    }
    WAIT(m.state().boot && m.state().stage==Stage::Ready);
    WAIT(m.capture(m.state().session));
    REQUIRE(m.push(0,8,-120,0,1,false));
    WAIT(m.state().delivered==2);
    REQUIRE(!m.state().wheelSteps && m.state().sentBytes==6);
    REQUIRE(rig.log().back().payload==Report{0,0,5,0});
    m.release();
}

static void keyboardOrdering() {
    constexpr KeyReport shift{2};
    const auto base=rig.log().size();
    // A mouse-only configuration must reject even a spurious subscription.
    {
        Mouse m;
        rig.change(Stage::Ready,20,1,true);
        m.start(hid::Format::Wheel);
        WAIT(m.state().stage==Stage::Ready);
        const auto id=m.state().session;
        REQUIRE(!m.state().keyboard && m.capture(id) && !m.sendKeys(id,shift));
    }
    Mouse m;
    rig.change(Stage::Ready,20,2);
    m.start(hid::Format::Combo);
    WAIT(m.state().stage==Stage::Ready);
    const auto old=m.state().session;
    REQUIRE(!m.state().keyboard && m.capture(old) && !m.sendKeys(old,shift));
    rig.change(Stage::Ready,20,2,true);
    WAIT(m.state().stage==Stage::Ready && m.state().keyboard);
    const auto token=m.state().session;
    REQUIRE(token!=old && !m.sendKeys(token,shift));
    WAIT(m.capture(token));
    REQUIRE(!m.sendKeys(old,shift));
    WAIT(m.state().delivered==1);
    auto sent=rig.log();
    for(auto i=base;i<sent.size();++i) REQUIRE(!sent[i].keys);
    const auto n=sent.size();
    // Stall validation to force the entire sequence into the same queue.
    rig.blockValidation=true;
    REQUIRE(m.push(5,0,0,0,2,false));
    WAIT(rig.validating.load());
    REQUIRE(m.sendKeys(token,shift));
    REQUIRE(m.push(0,0,0,1,2,false));
    REQUIRE(m.push(0,7,0,1,2,false));
    REQUIRE(m.push(0,0,0,0,2,false));
    REQUIRE(m.sendKeys(token,{}));
    REQUIRE(m.push(-5,0,0,0,2,false));
    rig.blockValidation=false;
    WAIT(rig.log().size()>=n+7);
    sent=rig.log();
    REQUIRE(sent.size()==n+7);
    REQUIRE(!sent[n].keys && sent[n].payload==Report{0,5,0,0});
    REQUIRE(sent[n+1].keys==shift);
    REQUIRE(!sent[n+2].keys && sent[n+2].payload==Report{1,0,0,0});
    REQUIRE(!sent[n+3].keys && sent[n+3].payload==Report{1,0,7,0});
    REQUIRE(!sent[n+4].keys && sent[n+4].payload==Report{});
    REQUIRE(sent[n+5].keys==KeyReport{});
    REQUIRE(!sent[n+6].keys && sent[n+6].payload==Report{0,251,0,0});
    m.release();
    REQUIRE(!m.sendKeys(token,shift));
    puts("PASS keyboard format, subscription, capture, session guards and interleaved Shift+drag");
}

static void keyboardRelease() {
    constexpr KeyReport held{1,0,4}, pending{1,0,4,5};
    auto hold=[&](Mouse& m) {
        WAIT(m.state().stage==Stage::Ready && m.state().keyboard);
        const auto id=m.state().session;
        WAIT(m.capture(id));
        WAIT(m.state().delivered==1);
        const auto n=rig.log().size();
        REQUIRE(m.sendKeys(id,held));
        WAIT(rig.log().size()>n);
        REQUIRE(rig.log().at(n).keys==held);
        return id;
    };
    auto cleared=[](std::size_t n,unsigned id,unsigned revision) {
        WAIT(rig.log().size()>=n+2);
        const auto sent=rig.log();
        REQUIRE(sent.size()==n+2);
        for(auto i=n;i<sent.size();++i)
            REQUIRE(sent[i].peer.id==id && sent[i].peer.revision==revision);
        REQUIRE(!sent[n].keys && sent[n].payload==Report{});
        REQUIRE(sent[n+1].keys==KeyReport{});
    };
    std::size_t n=0;
    {
        Mouse m;
        rig.change(Stage::Ready,21,1,true);
        m.start(hid::Format::Combo);
        auto old=hold(m);
        n=rig.log().size();
        rig.blockValidation=true;
        REQUIRE(m.sendKeys(old,pending));
        WAIT(rig.validating.load());
        REQUIRE(m.push(12,3,0,1,2,false));
        rig.change(Stage::Ready,22,2,true);
        rig.blockValidation=false;
        cleared(n,21,1);
        WAIT(m.state().session!=old);
        const auto token=hold(m);
        REQUIRE(!m.sendKeys(old,pending));
        n=rig.log().size();
        rig.change(Stage::Suspended,22,3,true);
        cleared(n,22,2);
        REQUIRE(m.state().stage==Stage::Suspended && !m.sendKeys(token,pending));

        rig.change(Stage::Ready,22,4,true);
        const auto active=hold(m);
        n=rig.log().size();
        const int starts=rig.started.load();
        // Lose the key-up notification. The cleanup retry must precede any
        // future input, with no re-advertising or replay of the queued key.
        rig.blockValidation=true;
        rig.keyError=E_ABORT;
        REQUIRE(m.sendKeys(active,{}));
        WAIT(rig.validating.load());
        REQUIRE(m.sendKeys(active,pending));
        rig.blockValidation=false;
        cleared(n,22,4);
        REQUIRE(m.state().stage==Stage::Ready && m.state().failures==1);
        REQUIRE(rig.started==starts && !m.state().error);
        hold(m);
        n=rig.log().size();
        m.release();
        cleared(n,22,4);
        hold(m);
        n=rig.log().size();
        m.stop();
        WAIT(m.state().stage==Stage::Idle);
        cleared(n,22,4);
        m.start(hid::Format::Combo);
        hold(m);
        n=rig.log().size();
        // Destructor must join only after releasing all held input.
    }
    cleared(n,22,4);
    for(const auto& sample:rig.log()) REQUIRE(sample.keys!=pending);
    puts("PASS keyboard neutral on switch, suspend, E_ABORT, release, stop and shutdown; no stale replay");
}

struct ShortTimes {
    static constexpr auto loss=240ms, adGrace=200ms, stable=500ms;
    static constexpr std::chrono::milliseconds retry[]={150ms,250ms};
};
static void reconnect() {
    using TestMouse=Engine<FakeServer,ShortTimes>;
    rig.ad=ble::Ad::Started;
    rig.change(Stage::Pairing,0,50);
    auto initial=rig.refreshed.load();
    auto starts=rig.started.load();
    TestMouse m;
    m.start();
    WAIT(m.state().stage==Stage::Pairing);
    std::this_thread::sleep_for(380ms);
    REQUIRE(rig.refreshed==initial); // no churning during initial pairing
    rig.change(Stage::Ready,10,51);
    WAIT(m.state().stage==Stage::Ready);
    auto key=m.state().session;
    rig.sendError=E_ABORT;
    REQUIRE(m.testPointer(key));
    WAIT(!m.state().testing);
    REQUIRE(m.state().stage==Stage::Ready && rig.started==starts+1);
    rig.change(Stage::Suspended,10,52);
    WAIT(m.state().stage==Stage::Suspended);
    std::this_thread::sleep_for(380ms);
    REQUIRE(rig.refreshed==initial && rig.started==starts+1);
    rig.change(Stage::Pairing,0,53);
    WAIT(m.state().stage==Stage::Pairing);
    rig.change(Stage::Ready,10,54);
    WAIT(m.state().stage==Stage::Ready);
    REQUIRE(key!=m.state().session && rig.refreshed==initial);
    rig.change(Stage::Pairing,0,55);
    WAIT(rig.refreshed==initial+1);
    std::this_thread::sleep_for(420ms);
    REQUIRE(rig.refreshed==initial+1 && rig.started==starts+1);
    rig.change(Stage::Ready,10,56);
    WAIT(m.state().stage==Stage::Ready);
    REQUIRE(m.state().recoveries==1);
    rig.change(Stage::Multiple,0,57);
    WAIT(m.state().stage==Stage::Multiple);
    std::this_thread::sleep_for(380ms);
    REQUIRE(rig.refreshed==initial+1);
    rig.change(Stage::Ready,10,58);
    WAIT(m.state().stage==Stage::Ready);
    key=m.state().session;
    REQUIRE(m.capture(key));
    WAIT(m.state().delivered==1);
    rig.sendError=HRESULT_FROM_WIN32(ERROR_CONNECTION_ABORTED);
    REQUIRE(m.push(20,0,0,1,2,false));
    WAIT(m.state().stage==Stage::Starting);
    rig.change(Stage::Ready,10,59);
    WAIT(m.state().stage==Stage::Ready);
    REQUIRE(m.state().recoveries==2 && !m.capture(key));
    REQUIRE(rig.started==starts+2 && m.state().failures==1 && !m.state().testing);
    auto n=rig.log().size();
    std::this_thread::sleep_for(620ms);
    REQUIRE(rig.log().size()==n); // no replay of held buttons after reconnect
    rig.change(Stage::Pairing,0,60);
    rig.ad=ble::Ad::Stopped;
    WAIT(m.state().recoveries==3);
    rig.ad=ble::Ad::Started;
    WAIT(m.state().stage==Stage::Pairing && rig.started==starts+3);
    m.stop();
    WAIT(m.state().stage==Stage::Idle);
    rig.ad=ble::Ad::Stopped;
    starts=rig.started.load();
    m.start();
    WAIT(m.state().stage==Stage::Error);
    REQUIRE(rig.started==starts+3 && m.state().recoveries==2);
    REQUIRE(unsigned(m.state().error)==0x80040300u);
    m.start();
    WAIT(m.state().recoveries==1);
    m.stop();
    WAIT(m.state().stage==Stage::Idle);
    std::this_thread::sleep_for(420ms);
    REQUIRE(rig.started==starts+4);
    puts("PASS sleep, link loss, reconnect, stale input, ad failure, retry budget and cancellation");
}

struct ResetTimes {
    static constexpr auto loss=240ms, adGrace=200ms, stable=500ms;
    static constexpr std::chrono::milliseconds retry[]={80ms,100ms,150ms,180ms};
};
static void adapterReset() {
    REQUIRE(!retryableLinkFailure(E_ACCESSDENIED,true));
    REQUIRE(!retryableLinkFailure(LONG(0x80040205u),true));
    REQUIRE(!retryableLinkFailure(LONG(0x80040307u),true));
    REQUIRE(!retryableLinkFailure(LONG(0x80040206u),false));
    REQUIRE(retryableLinkFailure(LONG(0x80040306u),true));
    Engine<FakeServer,ResetTimes> m;
    rig.ad=ble::Ad::Started;
    rig.change(Stage::Ready,17,101);
    m.start();
    WAIT(m.state().stage==Stage::Ready);
    auto original=m.state().session;
    auto builds=rig.built.load();
    // A controller reset kills the advertisement, then Windows temporarily
    // reports ERROR_NOT_SUPPORTED while the same radio is re-enumerating.
    rig.unavailableBuilds=2;
    rig.ad=ble::Ad::Stopped;
    rig.change(Stage::Pairing,0,102);
    WAIT(m.state().recoveries>=1);
    rig.ad=ble::Ad::Started;
    rig.change(Stage::Ready,17,103);
    WAIT(m.state().stage==Stage::Ready || m.state().stage==Stage::Error);
    REQUIRE(m.state().stage==Stage::Ready && m.state().recoveries==3);
    REQUIRE(rig.built==builds+3 && !m.state().error && !m.capture(original));
    m.stop();
    WAIT(m.state().stage==Stage::Idle);
    // A fresh manual start on unsupported hardware still fails promptly.
    rig.unavailableBuilds=1;
    m.start();
    WAIT(m.state().stage==Stage::Error);
    REQUIRE(m.state().error==HRESULT_FROM_WIN32(ERROR_NOT_SUPPORTED) && m.state().recoveries==0);
    // Persistent controller failures cannot create an infinite restart loop.
    m.start();
    WAIT(m.state().stage==Stage::Ready);
    rig.unavailableBuilds=10;
    rig.ad=ble::Ad::Stopped;
    rig.change(Stage::Pairing,0,104);
    WAIT(m.state().stage==Stage::Error);
    REQUIRE(m.state().recoveries==std::size(ResetTimes::retry) && rig.unavailableBuilds==6);
    puts("PASS controller reset, transient 0x80070032, cold-start refusal and bounded retries");
}

int main() {
    winrt::init_apartment();
    run();
    REQUIRE(rig.built==5 && rig.started==3 && rig.destroyed==5);
    auto final=rig.log().back();
    REQUIRE(final.peer.id==2 && final.peer.revision==7 && final.payload==Report{});
    for(auto const& o:rig.log()) REQUIRE(!o.probeOnly);
    diagnostics();
    switchMode();
    basicMode();
    wheelMode();
    liveBurst();
    keyboardOrdering();
    keyboardRelease();
    reconnect();
    adapterReset();
    winrt::uninit_apartment();
    std::puts("PASS simulated GATT worker, directional wake, counters, pointer sweep/cancel, 95ms repeat, neutral release, subscription changes, failures, stop/restart, exit");
}
