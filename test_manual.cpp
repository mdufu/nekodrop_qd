// Pure simulation. No live process checks, capture, timer, UI, BLE or mouse.
#include "manual.h"
#include <cassert>
#include <cstdio>
namespace nm {
struct ManualSimulation {
    struct Mock {
        static inline int fail=0;
        static inline bool bound=false,clock=false,shown=false,clipped=false,raw=false,hidden=false;
        static HWND create(WNDPROC,void* context) {return reinterpret_cast<HWND>(context);}
        static void destroy(HWND) {clean();}
        static bool ready(HWND& owner,POINT& p) {
            owner=reinterpret_cast<HWND>(&fail);p={-102,350};return fail!=1;
        }
        static bool bind(HWND,int id) {assert(id==120);return bound=fail!=2;}
        static bool timer(HWND,int id) {assert(id==120);return clock=fail!=3;}
        static bool show(HWND,POINT p) {assert(p.x==-102 && p.y==350);return shown=fail!=4;}
        static bool confine(const RECT& r) {assert(r.left==-102 && r.right==-101);return clipped=fail!=5;}
        static bool safe(HWND,HWND,const RECT&) {return fail!=6;}
        static bool listen(HWND h) {raw=h && fail!=7;return !h || raw;}
        static void visible(bool show) {hidden=!show;}
        static void freeCursor(const RECT&) {clipped=false;}
        static void hide(HWND) {shown=false;}
        static void unbind(HWND,int) {bound=false;}
        static void cancel(HWND,int) {clock=false;}
        static void clean() {assert(!bound && !clock && !shown && !clipped && !raw && !hidden);}
    };
    struct Fake {
        Snapshot current;
        unsigned releases=0,mask=0;
        int x=0,y=0,wheel=0,speed=0;
        bool reverse=false;
        Snapshot state() const {return current;}
        bool capture(unsigned token) {
            if(token!=42 || Mock::fail==8) return false;
            current.stage=Stage::Captured;
            return true;
        }
        void release() {++releases;current.stage=Stage::Ready;}
        bool push(int a,int b,int w,unsigned m,int s,bool r) {
            x=a;y=b;wheel=w;mask=m;speed=s;reverse=r;
            return Mock::fail!=9;
        }
    };
    static void test() {
        assert(manual_detail::hostName(L"D:\\Path\\NekoDrop.exe"));
        assert(!manual_detail::hostName(L"C:\\test\\notnekodrop.exe"));
        assert(!manual_detail::hostName(L"C:\\test\\nekodrop.exe.bak"));
        Fake f;
        Manual<Fake,Mock> m(f);
        assert(m.init(reinterpret_cast<HWND>(&f)));
        f.current.session=42;
        assert(!m.start(42));
        f.current.stage=Stage::Ready;
        assert(!m.start(41));
        f.current.testing=true;
        assert(!m.start(42));
        f.current.testing=false;
        for(int i=1;i<=8;++i) {
            Mock::fail=i;
            assert(!m.start(42) && !m.running() && !f.releases);
            Mock::clean();
        }
        Mock::fail=0;
        m.settings(2,true);
        assert(m.start(42) && m.running() && !m.start(42));
        m.watch();
        RAWMOUSE raw{};
        raw.usButtonFlags=RI_MOUSE_LEFT_BUTTON_DOWN|RI_MOUSE_WHEEL;
        raw.usButtonData=USHORT(-120);
        raw.lLastX=8;raw.lLastY=-5;
        m.mouse(raw);
        assert(f.x==8 && f.y==-5 && f.wheel==-120 && f.mask==1 && f.speed==2 && f.reverse);
        raw.usButtonFlags=RI_MOUSE_LEFT_BUTTON_UP;raw.usFlags=MOUSE_MOVE_ABSOLUTE;
        m.mouse(raw);
        assert(!f.mask && !f.wheel && !f.x && !f.y);
        Mock::fail=6; // Escape, lost foreground, hit-test or clip.
        m.watch();
        assert(!m.running() && f.releases==1);
        Mock::clean();
        Mock::fail=0;
        assert(m.start(42));
        f.current.stage=Stage::Suspended;
        m.watch();
        Mock::clean();
        assert(m.start(42));
        Mock::fail=9;
        m.mouse(raw);
        Mock::clean();
        Mock::fail=0;
        assert(m.start(42));
        m.close();m.stop();
        assert(f.releases==4);
        Mock::clean();
    }
};
}
int main(){
    nm::ManualSimulation::test();
    std::puts("PASS manual capture guards, rollback, buttons, relative motion, wheel and release (offline)");
}
