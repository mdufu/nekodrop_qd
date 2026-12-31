#pragma once
#include "engine.h"

namespace nm {
// A temporary KVM route, created only for an opted-in active mouse capture
// and removed on every exit. It never competes with the desktop for focus.
class KeyFocus {
    HWND badge{}, prior{}, main{}, surface{};
    Engine<>& engine;
    KeyboardState state;
    unsigned session=0;
    bool shown=false, subscribed=false, active=false;
    ExitCause stop=ExitCause::None;
    HHOOK route{};
    static inline KeyFocus* current=nullptr; // same UI thread as the mouse
    void repaint() {
        if(badge) {InvalidateRect(badge,nullptr,FALSE);UpdateWindow(badge);}
    }
    void detach() {
        active=false;
        if(current==this) current=nullptr;
        if(route) UnhookWindowsHookEx(std::exchange(route,nullptr));
        state.reset();
    }
    void abortInput(ExitCause cause) {
        if(!shown || stop!=ExitCause::None) return;
        stop=cause;
        detach();
        // The UI thread routes a physical Escape through the active portal.
        // Focus loss and invalid sessions always cancel immediately.
        if(cause!=ExitCause::User) engine.release();
        PostMessageW(main,WM_NULL,0,0);
    }
    bool ownsPointer() const {
        POINT p{};
        return shown && stop==ExitCause::None && subscribed && prior && GetForegroundWindow()==prior &&
               IsWindowVisible(badge) && GetCursorPos(&p) && WindowFromPoint(p)==surface;
    }
    static LRESULT CALLBACK redirect(int code,WPARAM w,LPARAM l) {
        auto self=current;
        if(code==HC_ACTION && self && self->active) {
            if(!self->ownsPointer()) {
                self->abortInput(ExitCause::Focus);
            } else {
                const auto& ev=*reinterpret_cast<KBDLLHOOKSTRUCT const*>(l);
                switch(routePhysicalKey(self->state,true,ev.vkCode,ev.scanCode,ev.flags)) {
                case KeyAction::Exit:
                    self->abortInput(ev.vkCode==VK_ESCAPE?ExitCause::User:ExitCause::Focus);
                    if(ev.vkCode==VK_ESCAPE) return 1;
                    break;
                case KeyAction::Forward:
                    // Only enqueue a HID state. The BLE worker checks the session
                    // and receiver again and does all asynchronous sending.
                    if(!self->engine.sendKeys(self->session,self->state.report())) self->abortInput(ExitCause::Session);
                    return 1;
                case KeyAction::Consume: return 1;
                case KeyAction::Local: break;
                }
            }
        }
        return CallNextHookEx(nullptr,code,w,l);
    }
    void paint() {
        PAINTSTRUCT ps{};
        auto dc=BeginPaint(badge,&ps);
        RECT client{}; GetClientRect(badge,&client);
        SetDCBrushColor(dc,active?RGB(10,105,97):RGB(54,62,74));
        FillRect(dc,&client,static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
        SetBkMode(dc,TRANSPARENT); SetTextColor(dc,RGB(255,255,255));
        auto f=CreateFontW(-MulDiv(14,int(GetDpiForWindow(badge)),96),0,0,0,FW_MEDIUM,
              FALSE,FALSE,FALSE,DEFAULT_CHARSET,0,0,CLEARTYPE_QUALITY,0,L"Microsoft YaHei UI");
        auto old=SelectObject(dc,f);
        auto label=active?L"键盘已切到手机   ·   Esc 返回电脑":
                   subscribed?L"键盘在电脑   ·   未接管键盘":
                              L"键盘在电脑   ·   手机未连接键盘";
        DrawTextW(dc,label,-1,&client,DT_CENTER|DT_VCENTER|DT_SINGLELINE|DT_NOPREFIX);
        SelectObject(dc,old); DeleteObject(f);
        EndPaint(badge,&ps);
    }
    static LRESULT CALLBACK handler(HWND h,UINT msg,WPARAM w,LPARAM l) {
        auto self=reinterpret_cast<KeyFocus*>(GetWindowLongPtrW(h,GWLP_USERDATA));
        if(msg==WM_NCCREATE) {
            self=static_cast<KeyFocus*>(reinterpret_cast<CREATESTRUCTW*>(l)->lpCreateParams);
            self->badge=h;
            SetWindowLongPtrW(h,GWLP_USERDATA,reinterpret_cast<LONG_PTR>(self));
        }
        if(self) switch(msg) {
        case WM_PAINT: self->paint();return 0;
        case WM_MOUSEACTIVATE: return MA_NOACTIVATE;
        case WM_CLOSE: self->abortInput(ExitCause::Focus);return 0;
        }
        return DefWindowProcW(h,msg,w,l);
    }
    bool create() {
        if(badge) return true;
        WNDCLASSW wc{};
        wc.lpfnWndProc=handler;
        wc.hInstance=GetModuleHandleW(nullptr);
        wc.hCursor=LoadCursorW(nullptr,IDC_ARROW);
        wc.lpszClassName=L"NekoMouse.KeyboardFocus.1";
        if(!RegisterClassW(&wc) && GetLastError()!=ERROR_CLASS_ALREADY_EXISTS) return false;
        badge=CreateWindowExW(WS_EX_TOOLWINDOW|WS_EX_TOPMOST|WS_EX_NOACTIVATE,wc.lpszClassName,
            L"轻点 · 键盘切换",WS_POPUP,0,0,1,1,nullptr,nullptr,wc.hInstance,this);
        if(!badge) return false;
        return true;
    }
public:
    explicit KeyFocus(Engine<>& value):engine(value) {}
    ~KeyFocus(){end();if(badge) DestroyWindow(badge);}
    bool open() const {return shown;}
    ExitCause cancelled() const {return stop;}
    bool typing() const {return active && ownsPointer();}
    bool begin(HWND owner,HWND mouseWindow,Snapshot const& s,bool mapCtrl) {
        if(shown || !mouseWindow || s.stage!=Stage::Captured || !create()) return false;
        main=owner; surface=mouseWindow; prior=GetForegroundWindow(); session=s.session;
        subscribed=s.keyboard;
        // A preference change never remaps a modifier in mid-press.
        state.reset(mapCtrl);
        RECT work{};
        if(!SystemParametersInfoW(SPI_GETWORKAREA,0,&work,0)) return false;
        int dpi=int(GetDpiForWindow(badge));
        const int width=MulDiv(306,dpi,96),height=MulDiv(36,dpi,96);
        const int x=(work.left+work.right-width)/2,y=work.top+MulDiv(12,dpi,96);
        auto region=CreateRoundRectRgn(0,0,width+1,height+1,height/2,height/2);
        if(region && !SetWindowRgn(badge,region,FALSE)) DeleteObject(region);
        if(!SetWindowPos(badge,HWND_TOPMOST,x,y,width,height,SWP_NOACTIVATE|SWP_SHOWWINDOW)) return false;
        shown=true;
        if(ownsPointer() && !current) {
            route=SetWindowsHookExW(WH_KEYBOARD_LL,redirect,GetModuleHandleW(nullptr),0);
            if(route) {current=this;active=true;}
        }
        repaint();
        return true;
    }
    void end() {
        detach();
        if(!shown) return;
        shown=false;stop=ExitCause::None;
        ShowWindow(badge,SW_HIDE);
        prior=surface=nullptr;
    }
};
}
