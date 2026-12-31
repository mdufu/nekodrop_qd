// NekoDrop hosts the settings page. The desktop message target also serves
// a temporary trackbar for the range control missing from NekoPage/1.
#include "portal.h"
#include "dual_display.h"
#include "buffer_slider.h"
#include "manual.h"
#include "screen_link.h"
#include "key_focus.h"
#include "startup.h"
#include "driver.h"
#include <shellapi.h>
#include <wtsapi32.h>

int runPlugin(int argc,wchar_t** argv);
namespace {
using namespace nm;
constexpr wchar_t className[]=L"NekoMouse.Background.1";

// A login task can run while Windows is still showing its lock screen.
bool sessionUnlocked() {
    LPWSTR raw=nullptr;
    DWORD bytes=0;
    if(!WTSQuerySessionInformationW(WTS_CURRENT_SERVER_HANDLE,WTS_CURRENT_SESSION,
                                   WTSSessionInfoEx,&raw,&bytes)) return false;
    const auto* info=reinterpret_cast<const WTSINFOEXW*>(raw);
    const bool active=info && bytes>=sizeof(*info) && info->Level==1 &&
        info->Data.WTSInfoExLevel1.SessionState==WTSActive &&
        info->Data.WTSInfoExLevel1.SessionFlags==WTS_SESSIONSTATE_UNLOCK;
    WTSFreeMemory(raw);
    return active;
}

std::wstring dataDir() {
    wchar_t local[32768]{};
    DWORD n=GetEnvironmentVariableW(L"LOCALAPPDATA",local,DWORD(std::size(local)));
    if (!n || n>=std::size(local)) return {};
    return std::wstring(local)+L"\\nekodrop\\plugins\\local.nekomouse";
}
class Background {
    HWND win{};
    Engine<> engine;
    KeyFocus keys{engine};
    screen::Manager screens;
    screen::DualManager dualScreens;
    screen::LinkGate screenLink;
    driver::Setup driverSetup;
    Portal<> portal{engine};
    Portal<> second{engine};
    Manual<Engine<>> manual{engine};
    Link link;
    BufferSlider slider;
    const std::wstring dir=dataDir();
    bool linked=false, login=false, dual=false;
    int lastSide=2,lastSide2=2;
    unsigned lastSlot=0;
    std::array<bool,2> lastReady{};
    bool combo=false, priorKeyboard=false, priorTyping=false, retryDisplay=false;
    ULONGLONG lastLink=0,lastTry=0,lastStats=0,until=0;
    unsigned notice=0,manualSession=0;
    ExitCause lastExit=ExitCause::None;
    Stage previous=Stage::Offline;

    void note(unsigned id) {notice=id;until=GetTickCount64()+6000;}
    void release(ExitCause cause=ExitCause::User) {
        manual.stop();
        portal.leave(true,cause);
        second.leave(true,cause);
        engine.release();
        keys.end();
    }
    void escape() {
        keys.end();
        if(manual.running()) manual.stop();
        else {portal.escape();second.escape();}
    }
    void followMouse() {
        if(!combo) return;
        if(!manual.running() && !portal.running() && !second.running()) {keys.end();return;}
        if(portal.returning() || second.returning()) {keys.end();return;}
        if(auto cause=keys.cancelled();cause!=ExitCause::None) {
            if(cause==ExitCause::User) escape();
            else release(cause);
            return;
        }
        if(!keys.open()) {
            auto surface=portal.running()?portal.inputWindow():
                         second.running()?second.inputWindow():manual.inputWindow();
            if(!keys.begin(win,surface,engine.state(),link.mapCtrl())) {release(ExitCause::Focus);return;}
        }
    }
    void halt() {
        slider.close();
        release(ExitCause::Session);
        engine.stop();
        screenLink.reset();
        screens.update(2);
        dualScreens.update(false,false,2,0,0);
        portal.sync({},engine.state(),1,false);
        second.sync({},engine.state(),1,false);
    }
    void refreshLayout() {
        slider.close();
        manual.stop();
        portal.sync({},engine.state(),1,false);
        second.sync({},engine.state(),1,false);
        keys.end();
        if(dual) dualScreens.refreshLayout();
        else screens.refreshLayout();
        lastStats=0;
    }
    void command(Command c) {
        auto s=engine.state();
        switch(c) {
        case Command::AutoStart:
            if(s.stage!=Stage::Idle || !link.autoReady() || !sessionUnlocked()) break;
            [[fallthrough]];
        case Command::Start:
            if(s.stage==Stage::Idle || s.stage==Stage::Error) {
                combo=link.keyboard();
                lastExit=ExitCause::None;
                dual=link.dualMode();
                screenLink.reset();
                engine.start(combo?hid::Format::Combo:hid::Format::Wheel,dual);
            }
            break;
        case Command::Stop: halt(); break;
        case Command::InstallDriver: {
            HWND host{}; DWORD tid{};
            if(safeSetupStage(s.stage) && !s.testing && canInstall(driverSetup.status())) {
                if(manual_detail::Desktop::hostForeground(host,tid)) driverSetup.start();
                else note(7);
            }
            break;
        }
        case Command::Release: release(); break;
        case Command::Test:
            if(s.stage==Stage::Ready && !s.testing) engine.testPointer(s.session);
            break;
        case Command::Grab:
            if(s.stage==Stage::Ready && !s.testing && !portal.running() && !second.running() && !manual.running()) {
                manual.settings(link.speed(),link.reverse());
                if(manual.start(s.session)) {manualSession=s.session;note(0);}
                else note(1);
            }
            break;
        case Command::LoginOn: case Command::LoginOff:
            if(s.stage!=Stage::Captured) {
                const DWORD err=startup::set(c==Command::LoginOn);
                login=startup::enabled();
                note(err==ERROR_ALREADY_EXISTS?4:err?2:0);
            }
            break;
        case Command::Quit:
            if(s.stage==Stage::Idle || s.stage==Stage::Error) PostMessageW(win,WM_CLOSE,0,0);
            break;
        case Command::Reposition:
            if(s.stage==Stage::Ready || s.stage==Stage::Captured) {
                if(!dual) screens.reposition(link.side());
                else if(!s.two) dualScreens.reposition(link.side());
            }
            break;
        case Command::RefreshLayout:
            if((s.stage==Stage::Ready || s.stage==Stage::Suspended) && !s.testing) refreshLayout();
            break;
        case Command::BufferSlider: {
            HWND host{};DWORD tid{};
            if(s.stage!=Stage::Captured && s.stage!=Stage::Stopping && !s.testing && link.pushBack() &&
               manual_detail::Desktop::hostForeground(host,tid))
                slider.show(host,link);
            break;
        }
        default: break; // Do not reopen a control window for a legacy Show.
        }
    }
    void tick() {
        auto now=GetTickCount64();
        if(!link.mapped() && (!lastTry || now-lastTry>=1000)) {
            lastTry=now;
            link.open(dir,false);
        }
        if(!link.workerAlive()) {
            if(linked) halt();
            linked=false;previous=Stage::Offline;
            if(link.mapped()) link.close();
            return;
        }
        linked=true;
        if(!lastLink || now-lastLink>=400) {
            link.attachInfo(dir);
            link.heartbeat();
            lastLink=now;
        }
        auto c=link.take();
        if(c!=Command::None) command(c);
        auto state=engine.state();
        slider.poll(state.stage!=Stage::Captured && state.stage!=Stage::Stopping && !state.testing);
        if(manual.running() && (state.stage!=Stage::Captured || state.session!=manualSession)) {
            manual.stop();
            state=engine.state();
        }
        manual.settings(link.speed(),link.reverse());
        auto before=driverSetup.status();
        bool available=driverSetup.poll(now,state.stage!=Stage::Captured);
        if(available && before!=DriverState::Unknown) retryDisplay=true;
        if(retryDisplay && state.stage==Stage::Ready) {
            if(link.side()!=2) {
                if(dual) dualScreens.retryFailed();
                else screens.retryFailed();
            }
            retryDisplay=false;
        }
        // A changing subscription list must disarm both entry points, but
        // must not unplug the user's displays during the handoff.
        auto lifetime=dual && state.stage==Stage::Multiple?Stage::Suspended:state.stage;
        auto goal=screenLink.update(lifetime,link.side(),now);
        std::array<screen::State,2> views{};
        // Wait for the previous worker's teardown without blocking dispatch
        // of WM_DISPLAYCHANGE while Windows applies a display configuration.
        if(dual) {
            screens.update(2);
            if(screens.idle())
                views=dualScreens.update(goal!=2,state.two,goal,link.preset(0),link.preset(1));
        } else {
            dualScreens.update(false,false,2,0,0);
            if(dualScreens.idle()) views[0]=screens.update(goal,link.preset(0));
        }
        auto& screen=views[0];
        auto& other=views[1];
        const bool pushBack=link.pushBack();
        const int level=link.buffer();
        portal.sync(screen,state,link.speed(),link.reverse(),dual,0,pushBack,level,&other);
        second.sync(other,state,link.speed(),link.reverse(),dual,1,pushBack,level,&screen);
        if(dual && !manual.running() && !portal.running() && !second.running() &&
           state.stage==Stage::Ready && !state.testing && !state.blocked) {
            if(portal.hover()) engine.select(0);
            else if(second.hover()) engine.select(1);
        }
        followMouse();
        state=engine.state();
        for(auto cause:{portal.takeExit(),second.takeExit()}) if(cause!=ExitCause::None) {
            lastExit=cause;
            lastStats=0;
        }
        const bool connected=state.stage==Stage::Ready || state.stage==Stage::Captured;
        const int side=portal.activeSide(), side2=second.activeSide();
        // Never refresh NekoDrop's page on every packet.
        const bool typing=state.stage==Stage::Captured && state.keyboard && keys.typing();
        if(c!=Command::None || previous!=state.stage || priorKeyboard!=state.keyboard ||
           side!=lastSide || side2!=lastSide2 || state.slot!=lastSlot || state.ready!=lastReady ||
           priorTyping!=typing || before!=driverSetup.status() || now-lastStats>=1000) {
            Info i;
            i.revision=helperRevision;
            i.driver=driverSetup.status();
            i.displayError=i.driver==DriverState::Failed?driverSetup.failure():(screen.error?screen.error:other.error);
            i.keyboardCapable=true;i.keyboard=state.keyboard;i.typing=typing;
            priorKeyboard=state.keyboard;priorTyping=typing;
            i.online=true;i.login=login;i.testing=state.testing;i.boot=state.boot;
            i.manual=manual.running();i.delivered=state.delivered;i.failures=state.failures;
            i.accepted=state.accepted;i.wheelSteps=state.wheelSteps;
            i.motionIntervalMs=state.motionIntervalMs;i.mapReads=state.mapReads;
            i.recoveries=state.recoveries;
            lastSide=i.side=side;
            lastSide2=i.side2=side2;
            lastSlot=i.slot=state.slot;
            lastReady=i.ready=state.ready;
            i.dualMode=dual;
            i.two=state.two;
            i.names=state.names;
            i.presetFailed=screen.presetFailed;
            i.presetFailed2=other.presetFailed;
            if(state.stage==Stage::Idle && link.autoReady() && !sessionUnlocked())
                i.notice=noticeSessionUnavailable;
            else if(notice && now<until) i.notice=notice;
            else if(screen.mode==screen::Mode::Conflict || other.mode==screen::Mode::Conflict) i.notice=5;
            else if(screen.mode==screen::Mode::Lost || screen.mode==screen::Mode::Failed ||
                    other.mode==screen::Mode::Lost || other.mode==screen::Mode::Failed ||
                    (screen.mode==screen::Mode::On && side==2) ||
                    (other.mode==screen::Mode::On && side2==2)) i.notice=3;
            else if(state.stage!=Stage::Captured && state.stage!=Stage::Idle) i.notice=unsigned(lastExit);
            if(connected || state.stage==Stage::Suspended) i.target=state.target;
            link.publishInfo(i);
            lastStats=now;previous=state.stage;
        }
        link.publish(state.stage,state.error);
    }
    LRESULT process(UINT msg,WPARAM wp,LPARAM lp) {
        switch(msg) {
        case WM_CREATE:
            login=startup::enabled();
            if(!portal.init(win) || !second.init(win) || !manual.init(win) || !SetTimer(win,1,65,nullptr)) return -1;
            WTSRegisterSessionNotification(win,NOTIFY_FOR_THIS_SESSION);
            tick();
            return 0;
        case WM_TIMER:
            if(wp==1) tick();
            else if(wp==119) {portal.watch();second.watch();}
            else if(wp==120) manual.watch();
            return 0;
        case WM_HOTKEY:
            if(wp==119) escape();
            if(wp==120) manual.stop();
            return 0;
        case WM_DISPLAYCHANGE:
            refreshLayout();
            break;
        case WM_POWERBROADCAST: if(wp==PBT_APMSUSPEND) halt(); break;
        case WM_WTSSESSION_CHANGE:
            if(wp==WTS_SESSION_LOCK || wp==WTS_REMOTE_DISCONNECT || wp==WTS_CONSOLE_DISCONNECT) halt();
            break;
        case WM_QUERYENDSESSION: halt(); return TRUE;
        case WM_CLOSE: DestroyWindow(win); return 0;
        case WM_DESTROY:
            KillTimer(win,1);
            halt(); manual.close(); portal.close(); second.close();
            WTSUnRegisterSessionNotification(win);
            link.close();
            PostQuitMessage(0);
            return 0;
        }
        return DefWindowProcW(win,msg,wp,lp);
    }
    static LRESULT CALLBACK dispatch(HWND hwnd,UINT m,WPARAM w,LPARAM l) {
        auto self=reinterpret_cast<Background*>(GetWindowLongPtrW(hwnd,GWLP_USERDATA));
        if(m==WM_NCCREATE) {
            self=static_cast<Background*>(reinterpret_cast<CREATESTRUCTW*>(l)->lpCreateParams);
            self->win=hwnd;
            SetWindowLongPtrW(hwnd,GWLP_USERDATA,reinterpret_cast<LONG_PTR>(self));
        }
        return self?self->process(m,w,l):DefWindowProcW(hwnd,m,w,l);
    }
public:
    int run(HINSTANCE instance) {
        WNDCLASSW wc{};
        wc.hInstance=instance; wc.lpfnWndProc=dispatch; wc.lpszClassName=className;
        if(!RegisterClassW(&wc)) return 1;
        // A message-only window misses WM_DISPLAYCHANGE. Use a zero-size,
        // non-activating hidden target, without a caption, taskbar or children.
        if(!CreateWindowExW(WS_EX_TOOLWINDOW|WS_EX_NOACTIVATE,className,L"",WS_POPUP,
                            0,0,0,0,nullptr,nullptr,instance,this)) return 2;
        MSG m{};
        while(GetMessageW(&m,nullptr,0,0)>0) {
            DispatchMessageW(&m);
            followMouse();
        }
        return int(m.wParam);
    }
};
}

int WINAPI wWinMain(HINSTANCE instance,HINSTANCE,PWSTR,int) {
    int argc=0;
    auto argv=CommandLineToArgvW(GetCommandLineW(),&argc);
    if(!argv) return 1;
    if(argc==2 && std::wstring_view(argv[1])==nm::driver::installArg) {
        LocalFree(argv);
        SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_SYSTEM32);
        return nm::driver::installer();
    }
    for(int i=1;i+1<argc;i+=2) if(std::wstring_view(argv[i])==L"--data") {
        int ret=runPlugin(argc,argv);
        LocalFree(argv);
        return ret;
    }
    LocalFree(argv);
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    HANDLE only=CreateMutexW(nullptr,FALSE,L"Local\\NekoMouse.Desktop.0_1");
    if(!only) return 1;
    if(GetLastError()==ERROR_ALREADY_EXISTS) {CloseHandle(only);return 0;}
    HRESULT hr=CoInitializeEx(nullptr,COINIT_APARTMENTTHREADED);
    int code=Background{}.run(instance);
    if(SUCCEEDED(hr)) CoUninitialize();
    CloseHandle(only);
    return code;
}
