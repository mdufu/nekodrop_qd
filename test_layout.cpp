// Geometry and fake timestamps only. No hardware, window or pointer input.
#include "displays.h"
#include "screen_link.h"
#include <cstdio>
#include <cstdlib>
using namespace nm::screen;
#define CHECK(...) do { if(!(__VA_ARGS__)) { std::fprintf(stderr,"line %d: %s\n",__LINE__,#__VA_ARGS__); std::exit(1); } } while(false)

static Output physical(RECT r) {return {L"real",L"GPU",L"panel|",r,true,false,false};}
static Output phone(RECT r) {return {L"display8",L"virtual",L"ours|",r,true,false,true};}
static State inspect(const std::vector<Output>& list,int preferred=0) {
    auto s=layout(list,L"display8",L"ours|",preferred);
    if(s.mode==Mode::On) {
        CHECK(s==layout(list,s.owner,s.child,s.side)); // live pre-show validation
        CHECK(attached(s.rect,s.neighbor,s.side));
        CHECK(separate(list,s.rect));
    }
    return s;
}
static void crossing(const State& s,POINT p,int side,int dx,int dy,POINT back) {
    CHECK(s.mode==Mode::On && PtInRect(&s.rect,p));
    auto e=s.nearest(p);
    CHECK(e.side==side);
    auto c=s.entry(p);
    CHECK(c.vertical==(side==3 || side==4));
    CHECK(c.wake==((side==0 || side==3)?3:-3));
    CHECK(p.x-c.previous.x==dx && p.y-c.previous.y==dy);
    auto dest=s.back(p);
    CHECK(dest.x==back.x && dest.y==back.y && PtInRect(&e.monitor,dest));
}

static void screenLifetime() {
    using nm::Stage;
    LinkGate gate;
    CHECK(gate.update(Stage::Ready,0,0)==2);
    CHECK(gate.update(Stage::Ready,0,549)==2);
    CHECK(gate.update(Stage::Suspended,0,550)==2);
    CHECK(gate.update(Stage::Suspended,0,2000)==2);
    CHECK(gate.update(Stage::Ready,0,2100)==2);
    CHECK(gate.update(Stage::Captured,0,2649)==2);
    CHECK(gate.update(Stage::Captured,0,2650)==0);
    // A 1.6 s iPhone pause used to remove and reattach the monitor each time.
    for(ULONGLONG t=3000;t<63000;t+=3000) {
        CHECK(gate.update(Stage::Suspended,0,t)==0);
        CHECK(gate.update(Stage::Suspended,0,t+1599)==0);
        CHECK(gate.update(Stage::Ready,0,t+1600)==0);
    }
    CHECK(gate.update(Stage::Suspended,0,63000)==0);
    CHECK(gate.update(Stage::Suspended,1,180000)==0); // no placement change yet
    CHECK(gate.update(Stage::Ready,1,180001)==1);
    CHECK(gate.update(Stage::Pairing,1,181000)==1);
    CHECK(gate.update(Stage::Starting,1,190999)==1);
    CHECK(gate.update(Stage::Ready,1,191000)==1); // resume without a second debounce
    CHECK(gate.update(Stage::Starting,1,192000)==1);
    CHECK(gate.update(Stage::Pairing,1,201999)==1);
    CHECK(gate.update(Stage::Pairing,1,202000)==2);
    CHECK(gate.update(Stage::Starting,1,210000)==2);
    CHECK(gate.update(Stage::Suspended,1,211000)==2);
    CHECK(gate.update(Stage::Ready,1,212000)==2);
    CHECK(gate.update(Stage::Ready,1,212550)==1);
    CHECK(gate.update(Stage::Pairing,1,213000)==1);
    CHECK(gate.update(Stage::Pairing,2,213001)==2); // explicit off
    CHECK(gate.update(Stage::Pairing,1,213002)==2);
    CHECK(gate.update(Stage::Suspended,1,213003)==2);

    ULONGLONG t=220000;
    for(auto stop:{Stage::Idle,Stage::Offline,Stage::Multiple,Stage::Error,Stage::Stopping}) {
        CHECK(gate.update(Stage::Ready,0,t)==2);
        CHECK(gate.update(Stage::Ready,0,t+550)==0);
        CHECK(gate.update(stop,0,t+551)==2);
        CHECK(gate.update(Stage::Suspended,0,t+552)==2);
        t+=1000;
    }
    CHECK(gate.update(Stage::Ready,0,t)==2);
    CHECK(gate.update(Stage::Ready,0,t+550)==0);
    gate.reset(); // halt on desktop lock, shutdown or plugin timeout
    CHECK(gate.update(Stage::Ready,0,t+551)==2);
    CHECK(gate.update(Stage::Ready,0,t+1101)==0);
    CHECK(gate.update(Stage::Suspended,2,t+1102)==2);
    CHECK(gate.update(Stage::Suspended,0,t+1103)==2);
    std::puts("PASS display lifetime across HID suspend, brief gaps, timeout and explicit stops");
}

int main() {
    screenLifetime();
    auto left=physical({-1920,0,0,1080});
    auto main=physical({0,0,1920,1080});
    main.primary=true;
    auto below=phone({0,1080,1920,2160});
    auto s=inspect({left,main,below}); // selected right, dragged below
    CHECK(s.side==3 && s.edges.size()==1);
    CHECK(keepInitialLayout(s,false) && !keepInitialLayout(s,true));
    crossing(s,{1670,1083},3,0,3,{1670,1056});
    CHECK(s.back(1090).y==1056);
    CHECK(inspect({left,main,below},1)==s);
    auto above=phone({-1600,-1080,320,0});
    s=inspect({left,main,above});
    CHECK(s.side==4 && s.edges.size()==2);
    CHECK(keepInitialLayout(s,false) && !keepInitialLayout(s,true));
    crossing(s,{-1140,-4},4,0,-3,{-1140,24});
    crossing(s,{250,-11},4,0,-10,{250,24});
    auto right=phone({1920,-40,3840,1040});
    s=inspect({left,main,right});
    CHECK(s.side==0 && s.back(600).x==1896);
    CHECK(!keepInitialLayout(s,false));
    crossing(s,{1929,900},0,9,0,{1896,900});
    auto farLeft=phone({-3840,400,-1920,1480});
    s=inspect({left,main,farLeft});
    CHECK(s.side==1 && s.back(1200).x==-1896);
    CHECK(!keepInitialLayout(s,false));
    crossing(s,{-1926,1200},1,-5,0,{-1896,1079});

    // One virtual screen straddles the seam of two physical screens.
    auto span=phone({-960,1080,960,2160});
    s=inspect({left,main,span});
    CHECK(s.edges.size()==2 && s.side==3);
    crossing(s,{-900,1085},3,0,5,{-900,1056});
    crossing(s,{630,1081},3,0,1,{630,1056});
    // Two adjacent real screens meet the virtual one along different axes.
    auto lower=physical({-1920,1080,0,2160});
    s=inspect({main,lower,below});
    CHECK(s.edges.size()==2 && s.side==3);
    crossing(s,{5,1810},0,5,0,{-24,1810});
    crossing(s,{1234,1083},3,0,3,{1234,1056});
    // A different endpoint, a clone, an extra virtual screen or no shared
    // edge must all keep the input surface hidden.
    auto invalid=below;
    invalid.child=L"other|";
    CHECK(inspect({left,main,invalid}).mode==Mode::Lost);
    CHECK(!keepInitialLayout(inspect({left,main,invalid}),false));
    invalid=below; invalid.name=L"display9";
    CHECK(inspect({left,main,invalid}).mode==Mode::Lost);
    invalid=below; invalid.primary=true;
    CHECK(inspect({main,invalid}).mode==Mode::Lost);
    invalid=below; invalid.active=false;
    CHECK(inspect({main,invalid}).mode==Mode::Lost);
    CHECK(inspect({main,below,right}).mode==Mode::Lost);
    CHECK(inspect({main,below,physical({20,1100,80,1300})}).mode==Mode::Lost);
    CHECK(inspect({main,phone({1920,1080,3840,2160})}).mode==Mode::Lost);
    CHECK(inspect({main,phone({0,1081,1920,2161})}).mode==Mode::Lost);
    CHECK(inspect({main}).mode==Mode::Lost);
    CHECK(inspect({main,below}).mode==Mode::On);
    // A physical source may host both its panel and the Amyuni target.
    auto copy=main;
    copy.child=L"panel|ours|";
    copy.mirror=L"ours|";
    CHECK(amyCount({copy})==1 && !single({copy}));
    CHECK(!mirroredPanel({copy},L"other|"));
    CHECK(mirroredPanel({copy},L"ours|"));
    CHECK(!mirroredPanel({copy,left},L"ours|"));
    CHECK(!mirroredPanel({copy,below},L"ours|"));
    CHECK(inspect({copy}).mode==Mode::Lost);
    CHECK(!mirroredPanel({main},L"panel|"));
    CHECK(amyCount({copy,below})==2);
    for(int side:{0,1,3,4}) {
        auto dest=extension::beside(main.rect,1920,1200,side);
        CHECK(attached(dest,main.rect,side));
        CHECK(separate({main},dest));
    }
    auto bottom=extension::beside(main.rect,1920,1200,3);
    CHECK(bottom.left==0 && bottom.top==1080 && bottom.bottom==2280);
    extension::Gate gate;
    CHECK(!gate.ready(false,0));
    CHECK(!gate.ready(true,1000));
    CHECK(!gate.ready(false,1600));
    CHECK(!gate.ready(true,1800));
    CHECK(gate.ready(true,2600));
    CHECK(!gate.ready(true,4700));
    CHECK(!gate.ready(true,14000));
    gate.reset();
    CHECK(!gate.ready(true,15000) && gate.ready(true,16000));
    std::puts("PASS virtual display geometry, remembered layout, explicit override, four edges, shared seams, nearest return, identity and overlap checks");
}
