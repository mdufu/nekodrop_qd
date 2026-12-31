#pragma once
#include "motion.h"
#include "engine.h"
#include <windowsx.h>

namespace nm {
struct WindowsPointer {
    static bool query(POINT& p) {return !!GetCursorPos(&p);}
    static bool warp(POINT p) {return !!SetCursorPos(p.x,p.y);}
    static bool available(const RECT& area) {
        RECT prior{};
        return GetClipCursor(&prior) && prior.left<=area.left && prior.right>=area.right &&
               prior.top<=area.top && prior.bottom>=area.bottom;
    }
    static bool confine(const RECT& area) {
        LONG x=GetSystemMetrics(SM_XVIRTUALSCREEN), y=GetSystemMetrics(SM_YVIRTUALSCREEN);
        const RECT desktop{x,y,x+GetSystemMetrics(SM_CXVIRTUALSCREEN),y+GetSystemMetrics(SM_CYVIRTUALSCREEN)};
        // Never replace a restriction set by another program.
        return available(desktop) && ClipCursor(&area);
    }
    static bool owns(const RECT& area) {
        RECT current{};
        return GetClipCursor(&current) && EqualRect(&current,&area);
    }
    static void freeCursor(const RECT& area) {
        RECT current{};
        if(!GetClipCursor(&current) || EqualRect(&current,&area)) ClipCursor(nullptr);
    }
    static void visible(bool show) {SetCursor(show?LoadCursorW(nullptr,IDC_ARROW):nullptr);}
    static bool down(int vk) {return (GetAsyncKeyState(vk)&0x8000)!=0;}
    static bool bind(HWND h,int id) {return RegisterHotKey(h,id,MOD_NOREPEAT,VK_ESCAPE)!=FALSE;}
    static void unbind(HWND h,int id) {UnregisterHotKey(h,id);}
};
// Own only the additional desktop rectangle. No global hook, synthetic clicks,
// or keyboard collection. Other displays continue to receive normal Windows input.
template<class Sink=Engine<>,class Pointer=WindowsPointer>
class Portal {
    friend struct PortalSimulation;
    static constexpr int hotkey=119;
    HWND main{}, surface{};
    Sink& engine;
    screen::State area;
    unsigned session=0, mask=0;
    screen::Motion motion;
    ULONGLONG parkDeadline=0;
    screen::Edge entered{};
    ExitCause lastExit=ExitCause::None;
    bool allowPushBack=true;
    int level=40;
    HWND foreground{};
    int speed=1;
    bool reverse=false, inside=false, armed=false, key=false, confined=false, waiting=false;
    ULONGLONG lockout=0;
    bool covers(const screen::State& target) const {
        if(!surface || target.mode!=screen::Mode::On || !IsWindowVisible(surface) ||
           IsIconic(surface) || !(GetWindowLongPtrW(surface,GWL_EXSTYLE)&WS_EX_TOPMOST)) return false;
        RECT actual{};
        if(!GetWindowRect(surface,&actual) || !EqualRect(&actual,&target.rect)) return false;
        MONITORINFOEXW m{};
        m.cbSize=sizeof m;
        auto monitor=MonitorFromRect(&actual,MONITOR_DEFAULTTONULL);
        return monitor && GetMonitorInfoW(monitor,&m) && !(m.dwFlags&MONITORINFOF_PRIMARY) &&
               target.owner==m.szDevice && EqualRect(&m.rcMonitor,&actual);
    }
    bool within(POINT p) const {return area.mode==screen::Mode::On && PtInRect(&area.rect,p);}
    void back(POINT p) {
        if(!within(p)) return;
        // During suspension the monitor stays present. Respect a drag, menu
        // or pointer restriction held by another application.
        GUITHREADINFO gui{};
        gui.cbSize=sizeof(gui);
        if(!GetGUIThreadInfo(0,&gui) || gui.hwndCapture || gui.hwndMoveSize || gui.hwndMenuOwner) return;
        auto dest=area.back(p);
        if(!Pointer::available(area.rect) ||
           !Pointer::available({dest.x,dest.y,dest.x+1,dest.y+1})) return;
        Pointer::warp(dest);
    }
    void input(UINT m,WPARAM wp) {
        if(parkDeadline) return;
        // Old messages can still carry coordinates from before a rebase.
        // Sample the live cursor so the rebase itself never becomes HID input.
        POINT p{};
        if (!Pointer::query(p) || !within(p)) { leave(false,ExitCause::Pointer); return; }
        if (!inside) {
            if (m!=WM_MOUSEMOVE) return;
            if (waiting) return; // Keep the pointer here while the BLE worker switches.
            if (!armed || GetTickCount64()<lockout) { back(p); return; }
            if (!covers(area) || WindowFromPoint(p)!=surface) return;
            if (!Pointer::available(area.rect)) return;
            if ((wp&(MK_LBUTTON|MK_RBUTTON|MK_MBUTTON))!=0) { back(p); return; }
            auto crossing=area.entry(p);
            if (!engine.capture(session,crossing.wake,crossing.vertical)) { back(p); return; }
            key=Pointer::bind(main,hotkey);
            inside=true;
            mask=0;
            entered=area.nearest(p);
            motion.begin(crossing.previous);
            motion.buffer(level);
            motion.observe(area,{});
            foreground=GetForegroundWindow();
            if (!SetTimer(main,hotkey,16,nullptr)) { leave(true,ExitCause::Pointer); return; }
            // Also rebase at the margins if this Windows session does not
            // allow background windows to confine the cursor.
            confined=Pointer::confine(area.rect);
            Pointer::visible(false);
        }
        bool inhibited=m!=WM_MOUSEMOVE || mask || (wp&(MK_LBUTTON|MK_RBUTTON|MK_MBUTTON));
        auto d=motion.sample(area,p,inhibited || !allowPushBack,GetTickCount64());
        if (d.exit) { leave(true,ExitCause::Push); return; }
        if (p.x!=motion.anchor.x || p.y!=motion.anchor.y) {
            if(!Pointer::available(area.rect)) { leave(false,ExitCause::Pointer); return; }
            if(!Pointer::warp(motion.anchor)) { leave(true,ExitCause::Pointer); return; }
        }
        // Finish the last movement before pressing. Otherwise the phone may
        // interpret an intended tap as a short drag at the top of the screen.
        if ((d.dx || d.dy) && !engine.push(d.dx,d.dy,0,mask,speed,reverse)) {
            leave(true,ExitCause::Session); return;
        }
        if (m==WM_MOUSEMOVE) return;
        if (m==WM_LBUTTONDOWN) mask|=1;
        if (m==WM_LBUTTONUP) mask&=~1u;
        if (m==WM_RBUTTONDOWN) mask|=2;
        if (m==WM_RBUTTONUP) mask&=~2u;
        if (m==WM_MBUTTONDOWN) mask|=4;
        if (m==WM_MBUTTONUP) mask&=~4u;
        int wheel=m==WM_MOUSEWHEEL?GET_WHEEL_DELTA_WPARAM(wp):0;
        if (!engine.push(0,0,wheel,mask,speed,reverse)) leave(true,ExitCause::Session);
    }
    static LRESULT CALLBACK handler(HWND h,UINT m,WPARAM w,LPARAM l) {
        auto self=reinterpret_cast<Portal*>(GetWindowLongPtrW(h,GWLP_USERDATA));
        if(m==WM_NCCREATE) {
            self=static_cast<Portal*>(reinterpret_cast<CREATESTRUCTW*>(l)->lpCreateParams);
            SetWindowLongPtrW(h,GWLP_USERDATA,reinterpret_cast<LONG_PTR>(self));
        }
        if(self) switch(m) {
        case WM_MOUSEACTIVATE: return MA_NOACTIVATE;
        case WM_SETCURSOR:
            Pointer::visible(!self->inside && (!self->armed || GetTickCount64()<self->lockout));
            return TRUE;
        case WM_MOUSEMOVE:case WM_MOUSEWHEEL:
        case WM_LBUTTONDOWN:case WM_LBUTTONUP:case WM_RBUTTONDOWN:
        case WM_RBUTTONUP:case WM_MBUTTONDOWN:case WM_MBUTTONUP:
            self->input(m,w);return 0;
        case WM_CONTEXTMENU: return 0;
        case WM_CLOSE: return 0;
        }
        return DefWindowProcW(h,m,w,l);
    }
public:
    explicit Portal(Sink& e):engine(e){}
    ~Portal(){close();}
    bool running() const {return inside;}
    int activeSide() const {return covers(area)?area.side:2;}
    bool hover() const {
        POINT p{};
        if(!waiting || !covers(area) || GetTickCount64()<lockout || !Pointer::query(p) ||
           !within(p) || WindowFromPoint(p)!=surface || !Pointer::available(area.rect)) return false;
        return !Pointer::down(VK_LBUTTON) && !Pointer::down(VK_MBUTTON) && !Pointer::down(VK_RBUTTON);
    }
    HWND inputWindow() const {return inside?surface:nullptr;}
    // On focus-based wheel routing the owner's child controls propagate
    // WM_MOUSEWHEEL to the owner, not the non-activating virtual surface.
    bool ownerWheel(WPARAM wp) {
        if(!inside) return false;
        input(WM_MOUSEWHEEL,wp);
        return true;
    }
    bool init(HWND owner) {
        main=owner;
        WNDCLASSW wc{};
        wc.lpfnWndProc=handler;
        wc.hInstance=GetModuleHandleW(nullptr);
        wc.hbrBackground=static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH));
        wc.lpszClassName=L"NekoMouse.VirtualSurface.2";
        if(!RegisterClassW(&wc) && GetLastError()!=ERROR_CLASS_ALREADY_EXISTS) return false;
        surface=CreateWindowExW(WS_EX_TOOLWINDOW|WS_EX_TOPMOST|WS_EX_NOACTIVATE,
              wc.lpszClassName,L"轻点 · 手机输入区",WS_POPUP,0,0,0,0,nullptr,nullptr,wc.hInstance,this);
        return surface!=nullptr;
    }
    ExitCause takeExit() {return std::exchange(lastExit,ExitCause::None);}
    bool returning() const {return parkDeadline!=0;}
    void escape() {
        if(!inside || returning()) return;
        if(!engine.park(session,entered.side)) {leave(true,ExitCause::Session);return;}
        // No input is forwarded while the worker returns the phone pointer.
        // A stuck BLE operation cannot hold the Windows cursor indefinitely.
        parkDeadline=GetTickCount64()+460;
    }
    void leave(bool returnToWindows,ExitCause cause=ExitCause::User) {
        if(!inside) return;
        inside=false;
        lastExit=cause;
        const bool viaEsc=std::exchange(parkDeadline,0)!=0;
        if(confined) Pointer::freeCursor(area.rect);
        confined=false;
        engine.release();
        if(key) Pointer::unbind(main,hotkey);
        key=false;
        KillTimer(main,hotkey);
        mask=0;
        POINT p{};
        if(returnToWindows && Pointer::query(p) && within(p))
            Pointer::warp(viaEsc?screen::State::backAlong(motion.logical,entered):motion.destination(area));
        motion={};
        lockout=GetTickCount64()+(returnToWindows?250:40);
        Pointer::visible(true);
    }
    void watch() {
        if (!inside) return;
        POINT p{};
        if (!Pointer::query(p) || !within(p) || !Pointer::available(area.rect))
            leave(false,ExitCause::Pointer);
        else if(WindowFromPoint(p)!=surface || GetForegroundWindow()!=foreground)
            leave(true,ExitCause::Focus);
        else if(confined && !Pointer::owns(area.rect)) leave(true,ExitCause::Pointer);
        else if(returning()) {
            const auto s=engine.state();
            if(s.session!=session || (s.stage!=Stage::Captured && s.stage!=Stage::Ready))
                leave(true,ExitCause::Session);
            else if(s.stage==Stage::Ready || GetTickCount64()>=parkDeadline)
                leave(true,ExitCause::User);
        } else if(Pointer::down(VK_ESCAPE)) escape();
    }
    void close() {
        leave(true);
        if (surface) DestroyWindow(surface);
        surface=nullptr;
    }
    void sync(screen::State next,const Snapshot& status,int gain,bool invert,
              bool multi=false,unsigned slot=0,bool pushBack=true,int bufferLevel=40,
              const screen::State* sibling=nullptr) {
        if(!surface) return;
        // Windows can move, minimize or reorder our HWND independently of the
        // monitor, including when the user restores the previous resolution.
        const bool displaced=area.mode==screen::Mode::On && !covers(area);
        if(displaced || !(area==next)) {
            leave(false,ExitCause::Layout);
            armed=waiting=false;
            area={};
            ShowWindow(surface,SW_HIDE);
            if(next.mode==screen::Mode::On) {
                const auto list=screen::outputs();
                auto live=multi?screen::ownedLayout(list,next.owner,next.child,next.side)
                               :screen::layout(list,next.owner,next.child,next.side);
                if(live!=next) return;
                if(multi) {
                    const unsigned count=screen::amyCount(list);
                    if(count>2) return;
                    // A restarted helper can have two proven surfaces before
                    // the second BLE host reconnects. Check both live paths.
                    if(count==2 && !status.two && (!sibling || sibling->mode!=screen::Mode::On ||
                       sibling->child==next.child || screen::ownedLayout(list,sibling->owner,
                           sibling->child,sibling->side)!=*sibling)) return;
                }
                auto r=next.rect;
                if(!SetWindowPos(surface,HWND_TOPMOST,r.left,r.top,r.right-r.left,r.bottom-r.top,
                                 SWP_NOACTIVATE)) return;
                ShowWindow(surface,SW_SHOWNOACTIVATE);
                if(!covers(next)) { ShowWindow(surface,SW_HIDE); return; }
            }
            area=std::move(next);
        }
        speed=gain; reverse=invert; allowPushBack=pushBack; level=bufferLevel;
        const bool selected=!multi || (status.slot==slot && !status.blocked && status.ready[slot]);
        if(inside && (status.stage!=Stage::Captured || session!=status.session || !selected))
            leave(true,returning() && status.stage==Stage::Ready && session==status.session && selected
                       ?ExitCause::User:ExitCause::Session);
        if(inside) motion.observe(area,status.travel);
        session=status.session;
        armed=selected && status.stage==Stage::Ready && !status.testing;
        waiting=multi && !status.blocked && !status.testing && status.ready[slot] &&
            (status.stage==Stage::Starting || (status.stage==Stage::Ready && !selected));
        watch();
        if(!inside && !waiting && area.mode==screen::Mode::On) {
            POINT p{};
            if (Pointer::query(p) && within(p) && WindowFromPoint(p)==surface) {
                if(!armed || GetTickCount64()<lockout ||
                   Pointer::down(VK_LBUTTON)||Pointer::down(VK_RBUTTON)||Pointer::down(VK_MBUTTON)) back(p);
                else input(WM_MOUSEMOVE,0);
            }
        }
    }
};
}
