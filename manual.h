#pragma once
#include "portal.h"

namespace nm {
namespace manual_detail {
inline bool hostName(std::wstring_view path) {
    const auto slash=path.find_last_of(L"\\/");
    if(slash==path.npos) return false;
    auto name=path.substr(slash+1);
    return name.size()==12 && !_wcsnicmp(name.data(),L"nekodrop.exe",12);
}
struct Desktop : WindowsPointer {
    static HWND create(WNDPROC proc,void* context) {
        WNDCLASSW wc{};
        wc.lpfnWndProc=proc;
        wc.hInstance=GetModuleHandleW(nullptr);
        wc.hbrBackground=static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH));
        wc.lpszClassName=L"NekoMouse.ManualInput.1";
        if(!RegisterClassW(&wc) && GetLastError()!=ERROR_CLASS_ALREADY_EXISTS) return nullptr;
        // Never use zero alpha or WS_EX_TRANSPARENT: either would allow a
        // button intended for the phone to pass through to the desktop.
        auto h=CreateWindowExW(WS_EX_LAYERED|WS_EX_NOACTIVATE|WS_EX_TOPMOST|WS_EX_TOOLWINDOW,
            wc.lpszClassName,L"",WS_POPUP,0,0,3,3,nullptr,nullptr,wc.hInstance,context);
        if(h && !SetLayeredWindowAttributes(h,0,1,LWA_ALPHA)) {
            DestroyWindow(h);
            return nullptr;
        }
        return h;
    }
    static bool hostForeground(HWND& owner,DWORD& tid) {
        owner=GetForegroundWindow();
        DWORD pid{};
        tid=owner ? GetWindowThreadProcessId(owner,&pid) : 0;
        if(!tid || !pid) return false;
        winrt::handle process{OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION,FALSE,pid)};
        wchar_t path[32768];
        DWORD n=DWORD(std::size(path));
        return process && QueryFullProcessImageNameW(process.get(),0,path,&n) &&
               hostName(std::wstring_view(path,n)) && GetForegroundWindow()==owner;
    }
    static bool ready(HWND& owner,POINT& p) {
        DWORD tid{};
        if(!hostForeground(owner,tid)) return false;
        GUITHREADINFO gui{};gui.cbSize=sizeof(gui);
        if(!GetGUIThreadInfo(tid,&gui) || gui.hwndCapture || gui.hwndMenuOwner || gui.hwndMoveSize)
            return false;
        if(down(VK_ESCAPE) || down(VK_LBUTTON) || down(VK_RBUTTON) || down(VK_MBUTTON) ||
           down(VK_XBUTTON1) || down(VK_XBUTTON2)) return false;
        LONG x=GetSystemMetrics(SM_XVIRTUALSCREEN),y=GetSystemMetrics(SM_YVIRTUALSCREEN);
        RECT desktop{x,y,x+GetSystemMetrics(SM_CXVIRTUALSCREEN),y+GetSystemMetrics(SM_CYVIRTUALSCREEN)};
        return available(desktop) && query(p) && GetForegroundWindow()==owner;
    }
    static bool show(HWND h,POINT p) {
        return !!SetWindowPos(h,HWND_TOPMOST,p.x-1,p.y-1,3,3,SWP_NOACTIVATE|SWP_SHOWWINDOW);
    }
    static void hide(HWND h) {ShowWindow(h,SW_HIDE);}
    static void destroy(HWND h) {DestroyWindow(h);}
    static bool timer(HWND h,int id) {return !!SetTimer(h,id,16,nullptr);}
    static void cancel(HWND h,int id) {KillTimer(h,id);}
    static bool listen(HWND h) {
        RAWINPUTDEVICE mouse{1,2,h?DWORD(RIDEV_INPUTSINK):DWORD(RIDEV_REMOVE),h};
        return !!RegisterRawInputDevices(&mouse,1,sizeof(mouse));
    }
    static bool safe(HWND h,HWND owner,const RECT& clip) {
        POINT p{};
        return owner==GetForegroundWindow() && !down(VK_ESCAPE) && owns(clip) &&
               query(p) && PtInRect(&clip,p) && WindowFromPoint(p)==h;
    }
};
}

// Separate from the virtual screen so manual capture also works when the
// user has disabled that screen. All methods run on the same UI thread.
template<class Sink=Engine<>,class Ops=manual_detail::Desktop>
class Manual {
    friend struct ManualSimulation;
    static constexpr int hotkey=120;
    Sink& engine;
    HWND main{},surface{},foreground{};
    RECT clip{};
    unsigned session=0,mask=0;
    int speed=1;
    bool reverse=false,active=false,key=false,timer=false,shown=false,confined=false,raw=false;
    void mouse(const RAWMOUSE& m) {
        if(!active) return;
        if(!Ops::safe(surface,foreground,clip)) {stop();return;}
        const auto b=m.usButtonFlags;
        if(b&RI_MOUSE_LEFT_BUTTON_DOWN) mask|=1;
        if(b&RI_MOUSE_LEFT_BUTTON_UP) mask&=~1u;
        if(b&RI_MOUSE_RIGHT_BUTTON_DOWN) mask|=2;
        if(b&RI_MOUSE_RIGHT_BUTTON_UP) mask&=~2u;
        if(b&RI_MOUSE_MIDDLE_BUTTON_DOWN) mask|=4;
        if(b&RI_MOUSE_MIDDLE_BUTTON_UP) mask&=~4u;
        bool rel=!(m.usFlags&MOUSE_MOVE_ABSOLUTE);
        int wheel=b&RI_MOUSE_WHEEL ? SHORT(m.usButtonData) : 0;
        if(!engine.push(rel?m.lLastX:0,rel?m.lLastY:0,wheel,mask,speed,reverse)) stop();
    }
    static LRESULT CALLBACK handler(HWND h,UINT m,WPARAM w,LPARAM l) {
        auto self=reinterpret_cast<Manual*>(GetWindowLongPtrW(h,GWLP_USERDATA));
        if(m==WM_NCCREATE) {
            self=static_cast<Manual*>(reinterpret_cast<CREATESTRUCTW*>(l)->lpCreateParams);
            SetWindowLongPtrW(h,GWLP_USERDATA,reinterpret_cast<LONG_PTR>(self));
        }
        if(self) switch(m) {
        case WM_INPUT:
            if(self->active) {
                RAWINPUT input{};
                UINT size=sizeof(input);
                if(GetRawInputData(reinterpret_cast<HRAWINPUT>(l),RID_INPUT,&input,&size,
                                   sizeof(RAWINPUTHEADER))==UINT(-1)) self->stop();
                else if(input.header.dwType==RIM_TYPEMOUSE) self->mouse(input.data.mouse);
            }
            break; // DefWindowProc performs WM_INPUT cleanup.
        case WM_MOUSEACTIVATE: return MA_NOACTIVATE;
        case WM_SETCURSOR: if(self->active) {Ops::visible(false);return TRUE;} break;
        case WM_CANCELMODE: case WM_CLOSE: if(self->active) self->stop(); return 0;
        case WM_CONTEXTMENU: case WM_MOUSEWHEEL: case WM_MOUSEHWHEEL:
        case WM_LBUTTONDOWN: case WM_LBUTTONUP: case WM_RBUTTONDOWN: case WM_RBUTTONUP:
        case WM_MBUTTONDOWN: case WM_MBUTTONUP: return 0;
        case WM_XBUTTONDOWN: case WM_XBUTTONUP: return TRUE;
        }
        return DefWindowProcW(h,m,w,l);
    }
public:
    explicit Manual(Sink& e):engine(e){}
    Manual(const Manual&)=delete;
    Manual& operator=(const Manual&)=delete;
    ~Manual(){close();}
    bool init(HWND owner) {
        if(!owner || surface) return false;
        main=owner;
        surface=Ops::create(handler,this);
        return surface!=nullptr;
    }
    void settings(int gain,bool invert) {speed=gain;reverse=invert;}
    bool running() const {return active;}
    HWND inputWindow() const {return active?surface:nullptr;}
    bool start(unsigned token) {
        if(!surface || active || key) return false;
        auto state=engine.state();
        POINT p{};
        if(state.stage!=Stage::Ready || state.testing || state.session!=token ||
           !Ops::ready(foreground,p)) return false;
        // Keep the pointer exactly at the activation point. Releasing the clip
        // thus restores it without warping into another application's window.
        clip={p.x,p.y,p.x+1,p.y+1};
        if(!(key=Ops::bind(main,hotkey)) || !(timer=Ops::timer(main,hotkey)) ||
           !(shown=Ops::show(surface,p)) || !(confined=Ops::confine(clip)) ||
           !Ops::safe(surface,foreground,clip) || !(raw=Ops::listen(surface)) ||
           !engine.capture(token)) {
            stop();return false;
        }
        session=token;
        active=true;
        Ops::visible(false);
        return true;
    }
    void watch() {
        if(!active) return;
        auto state=engine.state();
        if(state.stage!=Stage::Captured || state.session!=session ||
           !Ops::safe(surface,foreground,clip)) stop();
    }
    void stop() {
        bool controlling=std::exchange(active,false);
        mask=0;
        if(std::exchange(raw,false)) Ops::listen(nullptr);
        if(std::exchange(confined,false)) Ops::freeCursor(clip);
        if(std::exchange(shown,false)) Ops::hide(surface);
        if(std::exchange(timer,false)) Ops::cancel(main,hotkey);
        if(std::exchange(key,false)) Ops::unbind(main,hotkey);
        if(controlling) {
            Ops::visible(true);
            engine.release();
        }
    }
    void close() {
        stop();
        if(surface) Ops::destroy(std::exchange(surface,nullptr));
    }
};
}
