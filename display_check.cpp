#include "portal.h"
#include <cstdio>
using namespace nm::screen;
// Live Windows monitor and hit-testing, simulated mouse and Bluetooth. No
// system pointer movement, hotkeys or input delivery to other applications.
struct PointSource {
    static inline POINT here{};
    static inline bool escape=false,locked=false,allowed=true;
    static bool query(POINT& p) {p=here; return true;}
    static bool warp(POINT p) {here=p;return true;}
    static bool available(const RECT&) {return allowed;}
    static bool confine(const RECT&) {locked=true;return true;}
    static bool owns(const RECT&) {return locked;}
    static void freeCursor(const RECT&) {locked=false;}
    static void visible(bool) {}
    static bool down(int vk) {return vk==VK_ESCAPE && escape;}
    static bool bind(HWND,int) {return false;}
    static void unbind(HWND,int) {}
};
struct Sink {
    bool active=false;
    bool vertical=false;
    int wake=0,dx=0,dy=0,wheel=0;
    unsigned mask=0;
    int pushes=0;
    bool capture(unsigned session,int x,bool v) {
        if(active || session!=42) return false;
        active=true; wake=x; vertical=v;
        return true;
    }
    bool push(int x,int y,int w,unsigned b,int gain,bool invert) {
        ++pushes;
        dx=x; dy=y; wheel=w; mask=b;
        return active && gain==1 && !invert;
    }
    void release(){active=false;mask=0;}
};
static void pauseFor(DWORD ms) {
    auto end=GetTickCount64()+ms;
    do {
        MSG msg{};
        while(PeekMessageW(&msg,nullptr,0,0,PM_REMOVE)) {
            TranslateMessage(&msg); DispatchMessageW(&msg);
        }
        Sleep(8);
    } while(GetTickCount64()<end);
}
using TestPortal=nm::Portal<Sink,PointSource>;
namespace nm {
// Run the actual input handler with a fake pointer, a fake Bluetooth sink
// and a message-only timer owner. No top-level window or live input.
struct PortalSimulation {
    static bool check(HWND owner) {
        Sink sink;
        TestPortal portal(sink);
        portal.main=owner;
        portal.session=42;
        portal.armed=true;
        auto& area=portal.area;
        area.mode=Mode::On;
        area.rect={0,1080,1920,2280};
        area.neighbor={0,0,1920,1080};
        area.side=3;
        area.edges.push_back({3,area.neighbor});
        PointSource::here={74,1083};
        PointSource::allowed=false;
        portal.input(WM_MOUSEMOVE,0);
        if (sink.active || PointSource::locked) return false;
        PointSource::allowed=true;
        portal.input(WM_MOUSEMOVE,0);
        if (!PointSource::locked || !sink.active || !sink.vertical || sink.wake!=3 ||
            sink.dx || sink.dy!=3 || PointSource::here.y<=1480) return false;
        portal.input(WM_MOUSEMOVE,0); // synthetic move from the rebase
        if (sink.pushes!=1) return false;
        PointSource::here.y-=420;
        portal.input(WM_MOUSEMOVE,0);
        if(!sink.active || sink.dy!=-420) return false;
        PointSource::here.y-=2;
        portal.input(WM_LBUTTONDOWN,MK_LBUTTON);
        if(sink.pushes!=4 || sink.dx || sink.dy || sink.mask!=1) return false;
        for (int i=0;i<18;++i) {
            PointSource::here.y-=45;
            portal.input(WM_MOUSEMOVE,MK_LBUTTON);
            if (!sink.active || sink.mask!=1 || sink.dy!=-45) return false;
        }
        portal.input(WM_LBUTTONUP,0);
        if (!sink.active || sink.mask!=0) return false;
        auto n=sink.pushes;
        portal.input(WM_MOUSEWHEEL,MAKEWPARAM(0,-120));
        if(sink.pushes!=n+1 || sink.wheel!=-120 || sink.mask || sink.dx || sink.dy) return false;
        if(!portal.ownerWheel(MAKEWPARAM(0,60)) || sink.pushes!=n+2 || sink.wheel!=60) return false;
        PointSource::escape=true;
        portal.watch();
        PointSource::escape=false;
        if (sink.active || PointSource::locked || PointSource::here.x!=74 || PointSource::here.y!=1056) return false;
        if(portal.ownerWheel(MAKEWPARAM(0,120)) || sink.pushes!=n+2) return false;
        portal.lockout=0;
        PointSource::here={900,1082};
        portal.input(WM_MOUSEMOVE,0);
        if(!sink.active || !PointSource::locked) return false;
        PointSource::allowed=false;
        portal.watch();
        if (sink.active || PointSource::locked) return false;
        PointSource::allowed=true;
        portal.lockout=0;
        portal.input(WM_MOUSEMOVE,0);
        if(!sink.active || !PointSource::locked) return false;
        portal.leave(false); // display removed, don't warp to a stale destination
        return !PointSource::locked && !sink.active && PtInRect(&area.rect,PointSource::here);
    }
};
}
static bool exercise(TestPortal& portal,Sink& sink,const State& area) {
    nm::Snapshot ready;
    ready.stage=nm::Stage::Ready; ready.session=42;
    const POINT start{area.rect.left+130,area.rect.top+140};
    PointSource::here=area.back(start);
    portal.sync(area,ready,1,false);
    pauseFor(100);
    PointSource::here=start;
    portal.sync(area,ready,1,false);
    auto crossing=area.entry(start);
    if(!sink.active || !PointSource::locked || sink.wake!=crossing.wake || sink.vertical!=crossing.vertical ||
       sink.dx!=start.x-crossing.previous.x || sink.dy!=start.y-crossing.previous.y) return false;
    HWND h=WindowFromPoint(start);
    if(!h || h!=FindWindowW(L"NekoMouse.VirtualSurface.2",nullptr)) return false;
    auto send=[&](UINT m,int x,int y,WPARAM w=0){
        PointSource::here.x+=x;
        PointSource::here.y+=y;
        auto p=PointSource::here;
        if(m!=WM_MOUSEWHEEL) ScreenToClient(h,&p);
        SendMessageW(h,m,w,MAKELPARAM(p.x,p.y));
    };
    send(WM_MOUSEMOVE,15,-2);
    if(sink.dx!=15 || sink.dy!=-2) return false;
    send(WM_LBUTTONDOWN,0,0);
    if(sink.mask!=1) return false;
    send(WM_MOUSEMOVE,7,1,MK_LBUTTON);
    if(sink.mask!=1 || sink.dx!=7) return false;
    send(WM_LBUTTONUP,0,0);
    if(sink.mask!=0) return false;
    send(WM_MOUSEWHEEL,0,0,MAKEWPARAM(0,-120));
    if(sink.wheel!=-120) return false;
    PointSource::here=area.back(start);
    portal.watch();
    if(sink.active || PointSource::locked) return false;
    pauseFor(100);
    PointSource::here=start;
    portal.sync(area,ready,1,false);
    if(!sink.active) return false;
    PointSource::escape=true;
    portal.watch();
    PointSource::escape=false;
    auto expected=area.back(start);
    if(sink.active || PointSource::locked || PointSource::here.x!=expected.x || PointSource::here.y!=expected.y) return false;
    portal.sync({},ready,1,false);
    std::wprintf(L"PASS real window routing, simulated movement, drag, scroll, return and Escape\n");
    return true;
}
static void printConfig(const std::vector<Output>& list) {
    for (auto& x:list) {
        auto r=x.rect;
        std::wprintf(L"%ls %ls %ls active=%d primary=%d bounds=%ld,%ld,%ld,%ld\n",x.name.c_str(),x.adapter.c_str(),
            x.child.c_str(),x.active,x.primary,r.left,r.top,r.right,r.bottom);
    }
    std::wprintf(L"amyCount=%u\n",amyCount(list));
    if(auto x=single(list)) {
        // Diagnostic only. Observing a screen does not grant ownership of it.
        auto geometry=layout(list,x->name,x->child,0);
        std::wprintf(L"observed mode=%d side=%d edges=%zu\n",int(geometry.mode),geometry.side,geometry.edges.size());
    }
    std::fflush(stdout);
}
int wmain(int argc,wchar_t** argv) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    if (argc==2 && std::wstring(argv[1])==L"--offline") {
        HWND owner=CreateWindowW(L"STATIC",L"",0,0,0,0,0,HWND_MESSAGE,nullptr,GetModuleHandleW(nullptr),nullptr);
        if(!owner) return 3;
        bool ok=nm::PortalSimulation::check(owner);
        DestroyWindow(owner);
        std::wprintf(L"%ls simulated portal entry, rebase, top-edge tap, drag, wheel routing, Escape and cursor release\n",ok?L"PASS":L"FAIL");
        return ok?0:1;
    }
    auto base=outputs();
    printConfig(base);
    if (argc!=2 || std::wstring(argv[1])!=L"--roundtrip") return 0;
    if (amyCount(base)>0) return 2;
    bool passed=true;
    {
        Manager screen;
        Sink sink;
        TestPortal portal(sink);
        HWND owner=CreateWindowW(L"STATIC",L"",0,0,0,0,0,HWND_MESSAGE,nullptr,GetModuleHandleW(nullptr),nullptr);
        if(!owner || !portal.init(owner)) return 3;
        for(int side: {0,1,0,2}) {
            State s{};
            if(side!=2) screen.reposition(side);
            for(int i=0;i<160;++i) {
                s=screen.update(side);
                if((side!=2 && s.mode==Mode::On && s.side==side) ||
                   (side==2 && s.mode==Mode::Off && !amyCount(outputs()))) break;
                if(i>12 && (s.mode==Mode::Failed || s.mode==Mode::Lost || s.mode==Mode::Conflict)) break;
                pauseFor(60);
            }
            std::wprintf(L"side %d mode=%d error=%lu\n",side,int(s.mode),s.error);
            auto live=outputs();
            printConfig(live);
            if (side==2) {passed=passed&&!amyCount(live);break;}
            if(s.mode!=Mode::On || s.side!=side || amyCount(live)!=1) {passed=false;break;}
            if(!attached(s.rect,s.neighbor,side) || !separate(live,s.rect)) {passed=false;break;}
            for(auto& p:base) if (p.active && !p.amy) {
                bool same=false;
                for(auto& q:live) if(q.active && q.name==p.name && EqualRect(&q.rect,&p.rect) && p.primary==q.primary) same=true;
                if(!same) passed=false;
            }
            if(!passed) break;
            if(!exercise(portal,sink,s)) {
                std::wprintf(L"Portal test failed, active=%d wake=%d dx=%d dy=%d wheel=%d\n",int(sink.active),sink.wake,sink.dx,sink.dy,sink.wheel);
                passed=false;break;
            }
            pauseFor(350);
        }
        portal.close();
        DestroyWindow(owner);
    }
    Sleep(500);
    if(amyCount(outputs())) passed=false;
    std::wprintf(L"Monitor lifecycle %ls\n",passed?L"PASS":L"FAIL");
    return passed?0:1;
}
