#pragma once
#include "ipc.h"
#include <commctrl.h>
#pragma comment(lib,"comctl32.lib")

namespace nm {
// NekoPage/1 has no draggable range widget. Open a non-activating flyout
// only for this command, anchored inside the verified foreground host.
class BufferSlider {
    HWND panel{},bar{},host{};
    RECT bounds{};
    int dpi=96,level=Link::defaultBufferLevel;
    Link* link=nullptr;
    ULONGLONG until=0;
    bool dragging=false;
    int px(int v) const {return MulDiv(v,dpi,96);}
    static bool client(HWND h,RECT& r) {
        POINT start{};
        return IsWindowVisible(h) && !IsIconic(h) && GetClientRect(h,&r) &&
            ClientToScreen(h,&start) && OffsetRect(&r,start.x,start.y);
    }
    bool valid() const {
        RECT current{};
        const HWND foreground=GetForegroundWindow();
        return link && host && (foreground==host || foreground==panel) && client(host,current) &&
            EqualRect(&bounds,&current) && link->workerAlive() && link->pushBack();
    }
    void draw(HDC dc) const {
        RECT r{};GetClientRect(panel,&r);
        FillRect(dc,&r,GetSysColorBrush(COLOR_WINDOW));
        FrameRect(dc,&r,GetSysColorBrush(COLOR_3DLIGHT));
        SetBkMode(dc,TRANSPARENT);
        auto label=[&](const wchar_t* text,RECT box,int size,bool bold,bool right,COLORREF color) {
            auto f=CreateFontW(-px(size),0,0,0,bold?FW_SEMIBOLD:FW_NORMAL,0,0,0,
                              DEFAULT_CHARSET,0,0,CLEARTYPE_QUALITY,0,L"Microsoft YaHei UI");
            auto old=SelectObject(dc,f);
            SetTextColor(dc,color);
            DrawTextW(dc,text,-1,&box,DT_VCENTER|DT_SINGLELINE|DT_NOPREFIX|(right?DT_RIGHT:DT_LEFT));
            SelectObject(dc,old);DeleteObject(f);
        };
        const auto text=GetSysColor(COLOR_WINDOWTEXT);
        ReturnBuffer b{level};
        auto value=std::to_wstring(b.ms())+L" 毫秒  ·  "+std::to_wstring(b.pixels())+L" 像素";
        label(L"返回缓冲",{px(16),px(7),px(110),px(35)},14,true,false,text);
        label(value.c_str(),{px(102),px(7),r.right-px(16),px(35)},13,true,true,RGB(15,118,110));
        label(L"更快返回",{px(16),px(65),px(115),px(90)},12,false,false,text);
        label(L"减少误退",{r.right-px(115),px(65),r.right-px(16),px(90)},12,false,true,text);
    }
    static LRESULT CALLBACK proc(HWND w,UINT msg,WPARAM wp,LPARAM lp) {
        auto self=reinterpret_cast<BufferSlider*>(GetWindowLongPtrW(w,GWLP_USERDATA));
        if(msg==WM_NCCREATE) {
            self=static_cast<BufferSlider*>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams);
            SetWindowLongPtrW(w,GWLP_USERDATA,reinterpret_cast<LONG_PTR>(self));
        }
        if(self) switch(msg) {
        case WM_MOUSEACTIVATE:return MA_NOACTIVATE;
        case WM_CLOSE: self->close();return 0;
        case WM_ERASEBKGND:return 1;
        case WM_CTLCOLORSTATIC:return reinterpret_cast<LRESULT>(GetSysColorBrush(COLOR_WINDOW));
        case WM_PAINT: {
            PAINTSTRUCT ps{};auto dc=BeginPaint(w,&ps);
            self->draw(dc);EndPaint(w,&ps);return 0;
        }
        case WM_HSCROLL:
            if(!self->bar || reinterpret_cast<HWND>(lp)!=self->bar || !self->valid()) return 0;
            self->level=std::clamp(int(SendMessageW(self->bar,TBM_GETPOS,0,0)),0,100);
            self->until=GetTickCount64()+15000;
            self->dragging=LOWORD(wp)!=TB_ENDTRACK;
            InvalidateRect(w,nullptr,FALSE);
            if(!self->dragging) {
                self->link->buffer(self->level);
                PostMessageW(w,WM_CLOSE,0,0);
            }
            return 0;
        }
        return DefWindowProcW(w,msg,wp,lp);
    }
    bool create() {
        INITCOMMONCONTROLSEX ic{sizeof ic,ICC_BAR_CLASSES};
        if(!InitCommonControlsEx(&ic)) return false;
        WNDCLASSW wc{};
        wc.lpfnWndProc=proc;wc.hInstance=GetModuleHandleW(nullptr);
        wc.hCursor=LoadCursorW(nullptr,IDC_ARROW);
        wc.lpszClassName=L"NekoMouse.ReturnBuffer.1";
        if(!RegisterClassW(&wc) && GetLastError()!=ERROR_CLASS_ALREADY_EXISTS) return false;
        panel=CreateWindowExW(WS_EX_TOOLWINDOW|WS_EX_NOACTIVATE,wc.lpszClassName,L"轻点 · 返回缓冲",
            WS_POPUP|WS_CLIPCHILDREN,0,0,0,0,nullptr,nullptr,wc.hInstance,this);
        if(!panel) return false;
        bar=CreateWindowExW(0,TRACKBAR_CLASSW,L"返回缓冲",WS_CHILD|WS_VISIBLE|TBS_HORZ|TBS_NOTICKS,
                            0,0,0,0,panel,nullptr,wc.hInstance,nullptr);
        if(!bar) { DestroyWindow(panel);panel=nullptr;return false; }
        SendMessageW(bar,TBM_SETRANGE,TRUE,MAKELPARAM(0,100));
        SendMessageW(bar,TBM_SETPAGESIZE,0,10);
        return true;
    }
    friend struct BufferSimulation;
public:
    ~BufferSlider() {close();if(panel) DestroyWindow(panel);}
    void close() {
        link=nullptr;
        host=nullptr;
        dragging=false;
        if(panel && IsWindowVisible(panel)) {
            if(GetCapture()==bar) ReleaseCapture();
            ShowWindow(panel,SW_HIDE);
        }
    }
    static RECT anchor(RECT area,POINT mouse,int width,int height,int pad) {
        if(!PtInRect(&area,mouse))
            mouse={area.right-width/2,area.top+(area.bottom-area.top)/2};
        LONG left=std::clamp(mouse.x-width/2,area.left,area.right-width);
        LONG y=mouse.y+pad+height<=area.bottom?mouse.y+pad:mouse.y-height-pad;
        LONG top=std::clamp(y,area.top,area.bottom-height);
        return {left,top,left+width,top+height};
    }
    bool show(HWND owner,Link& settings) {
        close();
        if(!owner || GetForegroundWindow()!=owner || !client(owner,bounds)) return false;
        dpi=std::max(96,int(GetDpiForWindow(owner)));
        const auto width=std::min(px(330),int(bounds.right-bounds.left)-px(16)),height=px(98);
        if(width<px(274) || bounds.bottom-bounds.top<height || (!panel && !create())) return false;
        POINT p{};GetCursorPos(&p);
        auto r=anchor(bounds,p,width,height,px(22));
        host=owner;
        link=&settings;
        level=link->buffer();
        until=GetTickCount64()+15000;
        if(!valid() || !SetWindowPos(panel,HWND_TOPMOST,r.left,r.top,width,height,SWP_NOACTIVATE)) {
            close();return false;
        }
        MoveWindow(bar,px(13),px(36),width-px(26),px(30),TRUE);
        SendMessageW(bar,TBM_SETPOS,TRUE,level);
        ShowWindow(panel,SW_SHOWNOACTIVATE);
        InvalidateRect(panel,nullptr,FALSE);
        return true;
    }
    void poll(bool allowed) {
        if(!link) return;
        POINT p{};RECT r{};
        if(!allowed || !valid() || GetTickCount64()>=until || (GetAsyncKeyState(VK_ESCAPE)&0x8000) ||
           !GetCursorPos(&p) || !GetWindowRect(panel,&r) ||
           (!dragging && !PtInRect(&r,p) && (GetAsyncKeyState(VK_LBUTTON)&0x8000)))
            close();
    }
};
}
