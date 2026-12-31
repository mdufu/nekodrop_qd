#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <cfgmgr32.h>
#include <vector>
#include <string>
#include <algorithm>
#include <optional>
#include <tuple>
#include <utility>
#include <mutex>
#include <thread>
#include <condition_variable>
#include "taskbar.h"
#include "amy_identity.h"
#include "display_claim.h"
#include "extension.h"

namespace nm::screen {
struct Output {
    std::wstring name,adapter, child;
    RECT rect{};
    bool active=false, primary=false, amy=false;
    std::wstring mirror{};
};
// The mouse and the capture window use the live virtual desktop, not an
// adapter's stored DEVMODE. Keep PnP identity separate from desktop geometry.
struct DesktopMonitor {
    std::wstring name;
    RECT rect{};
    bool primary=false;
};
inline BOOL CALLBACK collectMonitor(HMONITOR h,HDC,LPRECT,LPARAM context) {
    MONITORINFOEXW m{};
    m.cbSize=sizeof m;
    if(!GetMonitorInfoW(h,&m) || !m.szDevice[0] || IsRectEmpty(&m.rcMonitor)) return FALSE;
    auto& live=*reinterpret_cast<std::vector<DesktopMonitor>*>(context);
    live.push_back({m.szDevice,m.rcMonitor,!!(m.dwFlags&MONITORINFOF_PRIMARY)});
    return TRUE;
}
inline std::vector<DesktopMonitor> desktopMonitors() {
    std::vector<DesktopMonitor> live;
    if(!EnumDisplayMonitors(nullptr,nullptr,collectMonitor,reinterpret_cast<LPARAM>(&live)))
        live.clear();
    return live;
}
inline bool geometry(Output& out,const std::vector<DesktopMonitor>& live) {
    const DesktopMonitor* match=nullptr;
    for(auto& m:live) if(!_wcsicmp(out.name.c_str(),m.name.c_str())) {
        if(match) return false;
        match=&m;
    }
    if(!match || IsRectEmpty(&match->rect)) return false;
    out.rect=match->rect;
    out.primary=out.primary || match->primary;
    return true;
}
inline std::vector<Output> outputs() {
    std::vector<Output> r;
    const auto live=desktopMonitors();
    for (DWORD i=0;;++i) {
        DISPLAY_DEVICEW d{}; d.cb=sizeof d;
        if (!EnumDisplayDevicesW(nullptr,i,&d,0)) break;
        Output out;
        out.name=d.DeviceName;
        out.adapter=d.DeviceString;
        out.primary=bool(d.StateFlags&DISPLAY_DEVICE_PRIMARY_DEVICE);
        out.amy=_wcsicmp(d.DeviceString,L"USB Mobile Monitor Virtual Display")==0;
        for (DWORD j=0;;++j) {
            DISPLAY_DEVICEW m{}; m.cb=sizeof m;
            if(!EnumDisplayDevicesW(d.DeviceName,j,&m,EDD_GET_DEVICE_INTERFACE_NAME)) break;
            if (m.StateFlags&DISPLAY_DEVICE_ATTACHED || m.StateFlags&DISPLAY_DEVICE_ACTIVE) {
                out.child+=m.DeviceID;
                out.child+=L"|";
            }
        }
        if(!out.amy && std::count(out.child.begin(),out.child.end(),L'|')>1) {
            for(size_t pos=0;pos<out.child.size();) {
                auto j=out.child.find(L'|',pos);
                if(j==std::wstring::npos) break;
                auto id=out.child.substr(pos,j-pos);
                if(isAmyMonitor(id)) out.mirror+=id+L"|";
                pos=j+1;
            }
        }
        out.active=!!(d.StateFlags&DISPLAY_DEVICE_ATTACHED_TO_DESKTOP) && geometry(out,live);
        if (out.active || out.amy || !out.mirror.empty()) r.push_back(out);
    }
    return r;
}
inline unsigned amyCount(const std::vector<Output>& list) {
    unsigned n=0;
    for (auto& x:list) if(x.amy) {
        auto m=unsigned(std::count(x.child.begin(),x.child.end(),L'|'));
        n+=std::max(unsigned(x.active),m);
    } else n+=unsigned(std::count(x.mirror.begin(),x.mirror.end(),L'|'));
    return n;
}
inline std::wstring mirroredChild(const std::vector<Output>& list) {
    if(amyCount(list)==1)
        for(auto& x:list) if(x.active && !x.amy && !x.mirror.empty()) return x.mirror;
    return {};
}
inline std::optional<Output> mirroredPanel(const std::vector<Output>& list,const std::wstring& child) {
    if(child.empty() || mirroredChild(list)!=child ||
       std::count_if(list.begin(),list.end(),[](auto& x){return x.active;})!=1) return {};
    for(auto& x:list) if(x.active && x.primary && x.mirror==child &&
        std::count(x.child.begin(),x.child.end(),L'|')==2 &&
        (x.child.starts_with(child) || x.child.ends_with(L"|"+child))) return x;
    return {};
}
// Amyuni usbmmidd v2 monitor plug/unplug protocol, also used by RustDesk.
// Only talk to the existing USB Mobile Monitor interface. Never install, stop
// or remove a display adapter. A successful call alone does not imply a screen.
inline DWORD driverPath(std::wstring& path) {
    GUID g{0xb5ffd75f,0xda40,0x4353,{0x8f,0xf8,0xb6,0xda,0xf6,0xf1,0xd8,0xca}};
    for(int attempt=0;attempt<3;++attempt) {
        ULONG chars=0;
        if(CM_Get_Device_Interface_List_SizeW(&chars,&g,nullptr,CM_GET_DEVICE_INTERFACE_LIST_PRESENT)!=CR_SUCCESS ||
           chars>32768) return ERROR_GEN_FAILURE;
        if(chars<3) return ERROR_NOT_FOUND;
        std::vector<wchar_t> paths(chars,0);
        auto rc=CM_Get_Device_Interface_ListW(&g,nullptr,paths.data(),chars,CM_GET_DEVICE_INTERFACE_LIST_PRESENT);
        if(rc==CR_BUFFER_SMALL) continue;
        if(rc!=CR_SUCCESS || paths.back()!=0) return ERROR_GEN_FAILURE;
        path=paths.data();
        if(path.empty()) return ERROR_NOT_FOUND;
        DEVINST adapter{};
        // The OS owns the symbolic link spelling. Verify the actual device,
        // and never pick an arbitrary one if there are multiple interfaces.
        if(path.size()+1>=chars || paths[path.size()+1]!=0 ||
           !interfaceNode(path,adapter,false) || !isAmyAdapter(adapter)) return ERROR_BAD_DEVICE;
        return ERROR_SUCCESS;
    }
    return ERROR_RETRY;
}
inline DWORD request(bool plug) {
    std::wstring path;
    if(auto ec=driverPath(path)) return ec;
    auto h=CreateFileW(path.c_str(),GENERIC_READ|GENERIC_WRITE,FILE_SHARE_READ|FILE_SHARE_WRITE,
                       nullptr,OPEN_EXISTING,0,nullptr);
    if(h==INVALID_HANDLE_VALUE) return GetLastError();
    DWORD word=plug?0x10:0, n=0;
    BOOL ok=DeviceIoControl(h,2307084,&word,sizeof word,nullptr,0,&n,nullptr);
    DWORD result=ok?ERROR_SUCCESS:GetLastError();
    CloseHandle(h);
    return result;
}
}


namespace nm::screen {
enum class Mode {Off, Waiting, On, Conflict, Failed, Lost};
// Side of the virtual monitor relative to a real one. Only 0, 1 and 2
// are user preferences; 3 and 4 describe a Windows layout dragged by hand.
struct Edge {
    int side=2; // 0 right, 1 left, 2 off, 3 below, 4 above
    RECT monitor{};
    bool operator==(const Edge& other) const {
        return side==other.side && EqualRect(&monitor,&other.monitor);
    }
};
struct Entry {
    POINT previous{};
    int wake=3;
    bool vertical=false;
};
struct State {
    Mode mode=Mode::Off;
    DWORD error=0;
    int side=2;
    RECT rect{}, neighbor{};
    std::vector<Edge> edges{};
    std::wstring owner{}, child{};
    bool presetFailed=false; // Outcome only, does not change input geometry.
    bool operator==(const State& other) const {
        return mode==other.mode && side==other.side && error==other.error &&
            EqualRect(&rect,&other.rect) && EqualRect(&neighbor,&other.neighbor) &&
            owner==other.owner && child==other.child && edges==other.edges;
    }
    Edge nearest(POINT p) const {
        auto distance=[&](RECT r) {
            auto dx=static_cast<long long>(p.x)-std::clamp(p.x,r.left,r.right-1);
            auto dy=static_cast<long long>(p.y)-std::clamp(p.y,r.top,r.bottom-1);
            return dx*dx+dy*dy;
        };
        Edge best{side,neighbor};
        for(const auto& edge:edges)
            if(IsRectEmpty(&best.monitor) || distance(edge.monitor)<distance(best.monitor))
                best=edge;
        return best;
    }
    Entry entry(POINT p) const {
        // The first delta is measured perpendicular to the crossing. In
        // particular, entering from above must never jump by the screen width.
        switch(nearest(p).side) {
        case 0: return {{rect.left,p.y},3};
        case 1: return {{rect.right-1,p.y},-3};
        case 3: return {{p.x,rect.top},3,true};
        case 4: return {{p.x,rect.bottom-1},-3,true};
        default: return {p,3};
        }
    }
    static POINT backAlong(POINT p,const Edge& edge) {
        auto r=edge.monitor;
        if(IsRectEmpty(&r)) return p;
        p.x=std::clamp(p.x,r.left,r.right-1);
        p.y=std::clamp(p.y,r.top,r.bottom-1);
        switch(edge.side) {
        case 0: p.x=std::max(r.left,r.right-24);break;
        case 1: p.x=std::min(r.right-1,r.left+24);break;
        case 3: p.y=std::max(r.top,r.bottom-24);break;
        case 4: p.y=std::min(r.bottom-1,r.top+24);break;
        }
        return p;
    }
    POINT back(POINT p) const { return backAlong(p,nearest(p)); }
    POINT back(LONG y) const {
        return back(POINT{rect.left+(rect.right-rect.left)/2,y});
    }
};
inline std::optional<RECT> neighbor(const std::vector<Output>& list, int side) {
    std::optional<RECT> result;
    for(auto& x:list) if(x.active && !x.amy) {
        if(!result || (side==0 ? x.rect.right>result->right : x.rect.left<result->left))
            result=x.rect;
    }
    return result;
}
inline bool separate(const std::vector<Output>& list, const RECT& r) {
    for(auto& x:list) if(x.active && !x.amy) {
        RECT overlap{};
        if(IntersectRect(&overlap,&x.rect,&r)) return false;
    }
    return true;
}
inline std::optional<Output> single(const std::vector<Output>& list) {
    if(amyCount(list)==1)
        for(const auto& x:list) if(x.amy && (x.active || !x.child.empty())) return x;
    return {};
}
// Move only our target. No registry write, global display reset, or primary change.
inline bool place(const Output& x, const RECT& anchor, int side) {
    if(x.primary || !x.active) return false;
    DEVMODEW dm{};
    dm.dmSize=sizeof dm;
    if(!EnumDisplaySettingsExW(x.name.c_str(),ENUM_CURRENT_SETTINGS,&dm,0)) return false;
    LONG left=side==0 ? anchor.right : anchor.left-LONG(dm.dmPelsWidth);
    if(dm.dmPosition.x==left && dm.dmPosition.y==anchor.top) return true;
    dm.dmPosition={left,anchor.top};
    dm.dmFields=DM_POSITION;
    if(ChangeDisplaySettingsExW(x.name.c_str(),&dm,nullptr,CDS_TEST,nullptr)!=DISP_CHANGE_SUCCESSFUL) return false;
    return ChangeDisplaySettingsExW(x.name.c_str(),&dm,nullptr,0,nullptr)==DISP_CHANGE_SUCCESSFUL;
}
inline bool attached(const RECT& r, const RECT& anchor, int side) {
    if(side==0 || side==1)
        return (side==0?r.left==anchor.right:r.right==anchor.left) &&
            r.top<anchor.bottom && r.bottom>anchor.top;
    if(side==3 || side==4)
        return (side==3?r.top==anchor.bottom:r.bottom==anchor.top) &&
            r.left<anchor.right && r.right>anchor.left;
    return false;
}

// Re-evaluate the actual topology without moving anything. Never substitute
// another adapter output, a newly attached second screen, or a mirrored screen.
inline State ownedLayout(const std::vector<Output>& list, const std::wstring& owner,
                    const std::wstring& child, int preferred) {
    const Output* x=nullptr;
    for(const auto& candidate:list) if(candidate.name==owner) {
        if(x) return State{Mode::Lost};
        x=&candidate;
    }
    if(!x || !x->amy || !x->active || x->primary || owner.empty() || child.empty() ||
       x->child!=child || IsRectEmpty(&x->rect) || !separate(list,x->rect))
        return State{Mode::Lost};
    for(const auto& other:list) if(&other!=x && other.amy) {
        RECT overlap{};
        if(other.child==child || (other.active && IntersectRect(&overlap,&x->rect,&other.rect)))
            return State{Mode::Lost};
    }
    State result{Mode::On,0,2,x->rect,{}};
    result.owner=owner;
    result.child=child;
    for(const auto& real:list) {
        const auto& a=real.rect;
        if(!real.active || real.amy || IsRectEmpty(&a)) continue;
        for(int side:{0,1,3,4}) if(attached(x->rect,a,side)) {
            result.edges.push_back({side,a});
        }
    }
    // Monitor enumeration order can change between the worker and UI checks.
    std::sort(result.edges.begin(),result.edges.end(),[](const Edge& a,const Edge& b) {
        return std::tie(a.side,a.monitor.left,a.monitor.top,a.monitor.right,a.monitor.bottom) <
               std::tie(b.side,b.monitor.left,b.monitor.top,b.monitor.right,b.monitor.bottom);
    });
    LONG longest=0;
    for(const auto& edge:result.edges) {
        const auto& a=edge.monitor;
        LONG length=edge.side<2 ? std::min(a.bottom,x->rect.bottom)-std::max(a.top,x->rect.top)
                                : std::min(a.right,x->rect.right)-std::max(a.left,x->rect.left);
        if(length>longest || (length==longest && edge.side==preferred && result.side!=preferred)) {
            result.side=edge.side;
            result.neighbor=a;
            longest=length;
        }
    }
    return result.edges.empty()?State{Mode::Lost}:result;
}
inline State layout(const std::vector<Output>& list,const std::wstring& owner,
                    const std::wstring& child,int preferred) {
    if(!single(list)) return State{Mode::Lost};
    return ownedLayout(list,owner,child,preferred);
}

// Keep the physical seam on the same edge, including user-placed monitors
// above and below the PC. Never resize through another active monitor.
inline std::optional<RECT> presetRect(const Output& x,const std::vector<Output>& list,
                                     int side,LONG width,LONG height) {
    auto prior=ownedLayout(list,x.name,x.child,side);
    if(prior.mode!=Mode::On || !EqualRect(&prior.rect,&x.rect) ||
       !attached(x.rect,prior.neighbor,side) || width<=0 || height<=0) return {};
    auto left=side==1?x.rect.right-width:x.rect.left;
    auto top=side==4?x.rect.bottom-height:x.rect.top;
    // A partly offset screen may lose its seam when it shrinks.
    if(side<2 && top+height<=prior.neighbor.top) top=prior.neighbor.top;
    if(side>2 && left+width<=prior.neighbor.left) left=prior.neighbor.left;
    RECT dest{left,top,left+width,top+height};
    if(!attached(dest,prior.neighbor,side)) return {};
    for(const auto& other:list) if(other.active && other.name!=x.name) {
        RECT overlap{};
        if(IntersectRect(&overlap,&dest,&other.rect)) return {};
    }
    return dest;
}
inline bool applyPreset(const Output& x,const std::vector<Output>& list,int preset,int side) {
    if(!preset) return true; // Leave the current Windows mode untouched.
    if((preset!=1 && preset!=2) || !x.amy || x.primary || !x.active) return false;
    const auto stamp=attachmentTime(x.child);
    if(!stamp) return false;
    const auto original=ownedLayout(list,x.name,x.child,side);
    if(original.mode!=Mode::On) return false;
    for(int attempt=0;attempt<2;++attempt) {
        const LONG w=preset==1?(attempt?900:1080):(attempt?1024:1600);
        const LONG h=preset==1?(attempt?1600:1920):(attempt?768:1200);
        auto dest=presetRect(x,list,side,w,h);
        if(!dest) continue;
        if(EqualRect(&*dest,&x.rect)) return true;
        DEVMODEW dm{};
        dm.dmSize=sizeof dm;
        if(!EnumDisplaySettingsExW(x.name.c_str(),ENUM_CURRENT_SETTINGS,&dm,0)) return false;
        dm.dmFields=DM_POSITION|DM_PELSWIDTH|DM_PELSHEIGHT|DM_DISPLAYORIENTATION;
        dm.dmPosition={dest->left,dest->top};
        dm.dmPelsWidth=w;
        dm.dmPelsHeight=h;
        dm.dmDisplayOrientation=preset==1?DMDO_90:DMDO_DEFAULT;
        if(ChangeDisplaySettingsExW(x.name.c_str(),&dm,nullptr,CDS_TEST,nullptr)!=DISP_CHANGE_SUCCESSFUL)
            continue;
        auto live=outputs();
        auto check=presetRect(x,live,side,w,h);
        if(amyCount(live)!=amyCount(list) || !check || !EqualRect(&*check,&*dest) ||
           ownedLayout(live,x.name,x.child,side)!=original || attachmentTime(x.child)!=stamp) return false;
        if(ChangeDisplaySettingsExW(x.name.c_str(),&dm,nullptr,0,nullptr)!=DISP_CHANGE_SUCCESSFUL)
            return false;
        for(int i=0;i<18;++i) {
            Sleep(50);
            auto after=ownedLayout(outputs(),x.name,x.child,side);
            if(after.mode==Mode::On && EqualRect(&after.rect,&*dest))
                return attachmentTime(x.child)==stamp;
        }
        return false; // No second mode change after a partially applied one.
    }
    return false;
}

// Windows can remember a manual placement that the two side buttons cannot
// express. Honor it on automatic reconnect, never on an explicit button press.
inline bool keepInitialLayout(const State& observed, bool explicitChoice) {
    if(explicitChoice || observed.mode!=Mode::On) return false;
    for(const auto& e:observed.edges) if(e.side==3 || e.side==4) return true;
    return false;
}

class Manager {
    std::mutex lock;
    std::condition_variable signal;
    bool done=false, rescan=false, checking=false;
    int wanted=2, applied=2, forced=-1;
    int wantedPreset=0, appliedPreset=0;
    State current;
    std::wstring owned, child;
    bool plugged=false;
    DisplayClaim claim;
    ULONGLONG attachedAt=0;
    extension::Gate gate;
    RECT lastRect{};
    int lastSide=2;
    taskbar::Refresh refresh;
    std::thread worker;
    State fail(Mode m, DWORD ec=0) const { return State{m,ec,2,{},{}}; }
    bool sameAttachment() const {
        return !attachedAt || attachmentTime(child)==attachedAt;
    }
    // Reuse a monitor left alive when an updater terminated the helper.
    // Do not move any screen, change projection, or adopt an unmarked one.
    State recover(const std::vector<Output>& list,int side) {
        auto x=single(list);
        if(!x) return fail(Mode::Conflict);
        auto previous=layout(list,x->name,x->child,side);
        if(previous.mode!=Mode::On) return fail(Mode::Conflict);
        auto stamp=attachmentTime(x->child);
        auto proof=DisplayClaim::value(x->name,x->child,stamp);
        if(!claim.matches(proof)) return fail(Mode::Conflict);
        Sleep(160);
        auto confirmed=layout(outputs(),x->name,x->child,side);
        if(confirmed!=previous || attachmentTime(x->child)!=stamp || !claim.matches(proof))
            return fail(Mode::Conflict);
        owned=x->name;
        child=x->child;
        attachedAt=stamp;
        plugged=true;
        gate.reset();
        return confirmed;
    }
    bool matches(const Output& x) const {
        return !x.primary && x.name==owned && (child.empty() || x.child==child);
    }
    // Only the display worker calls this, after a successful plug or a verified
    // transition of the same monitor. An unrelated clone never grants ownership.
    bool extend(const std::vector<Output>& list,int side) {
        auto panel=mirroredPanel(list,child);
        if(!plugged || !panel || !sameAttachment()) return false;
        auto real=panel->child;
        real.erase(real.find(child),child.size());
        std::vector<std::wstring> adapters;
        for(auto& x:list) if(x.amy) adapters.push_back(x.name);
        auto plan=extension::plan(real,child,owned,adapters,panel->rect,lastRect,side);
        if(!plan || plan->apply(true)!=ERROR_SUCCESS) return false;
        auto still=mirroredPanel(outputs(),child);
        if(!still || still->child!=panel->child || !EqualRect(&still->rect,&panel->rect)) return false;
        {
            std::lock_guard guard(lock);
            if(done || wanted==2) return false;
        }
        if(!sameAttachment() || plan->apply(false)!=ERROR_SUCCESS) return false;
        owned=plan->owner;
        if(attachedAt) claim.record(DisplayClaim::value(owned,child,attachedAt));
        refresh.changed(GetTickCount64());
        return true;
    }
    // Amyuni removes the most recently attached monitor. Don't touch any if
    // another application is using the adapter or the expected endpoint changed.
    bool drop() {
        if(!plugged) return true;
        auto list=outputs();
        auto x=single(list);
        bool mirrored=!child.empty() && mirroredChild(list)==child;
        if(amyCount(list)>0 && !mirrored && (!x || !matches(*x))) return false;
        if ((x || mirrored) && (!sameAttachment() || request(false)!=ERROR_SUCCESS)) return false;
        claim.clear();
        attachedAt=0;
        plugged=false;
        gate.reset();
        owned.clear(); child.clear();
        for(int retry=0;retry<50 && amyCount(outputs());++retry) Sleep(50);
        refresh.changed(GetTickCount64());
        return amyCount(outputs())==0;
    }
    State open(int side,bool explicitChoice) {
        auto base=outputs();
        if(amyCount(base)>0) return recover(base,side);
        if(!neighbor(base,side)) return fail(Mode::Failed,ERROR_BAD_CONFIGURATION);
        claim.clear();
        auto error=request(true);
        if(error) return fail(Mode::Failed,error);
        plugged=true;
        gate.reset();
        // A device-arrival notification can precede display mode assignment.
        for(int n=0;n<100;++n) {
            Sleep(60);
            auto list=outputs();
            if(amyCount(list)>1) return fail(Mode::Conflict);
            auto x=single(list);
            if(!x) {
                auto clone=mirroredChild(list);
                if(child.empty() && !clone.empty()) child=clone;
                if(gate.ready(!child.empty() && child==clone,GetTickCount64())) {
                    int edge=explicitChoice?side:(lastSide!=2?lastSide:(side==1?1:3));
                    if(!extend(list,edge)) return fail(Mode::Lost);
                }
                continue;
            }
            if(owned.empty()) owned=x->name;
            if(x->name!=owned || x->primary) return fail(Mode::Conflict);
            if(!x->child.empty()) {
                if(!child.empty() && child!=x->child) return fail(Mode::Conflict);
                child=x->child;
            }
            if(x->active && !child.empty()) {
                attachedAt=attachmentTime(child);
                refresh.changed(GetTickCount64());
                auto observed=layout(list,owned,child,side);
                auto result=keepInitialLayout(observed,explicitChoice)?observed:position(side);
                if(result.mode==Mode::On && attachedAt && sameAttachment())
                    claim.record(DisplayClaim::value(owned,child,attachedAt));
                return result;
            }
        }
        return fail(Mode::Failed,ERROR_TIMEOUT);
    }
    State position(int side) {
        auto list=outputs();
        auto x=single(list);
        auto anchor=neighbor(list,side);
        if(!x || !matches(*x) || !anchor || !x->active || !sameAttachment()) return fail(Mode::Lost);
        if(!place(*x,*anchor,side)) return fail(Mode::Failed,ERROR_BAD_CONFIGURATION);
        for(int i=0;i<30;i++) {
            State v=verify(side);
            if(v.mode==Mode::On && attached(v.rect,*anchor,side)) {
                if(!EqualRect(&v.rect,&x->rect)) refresh.changed(GetTickCount64());
                return v;
            }
            Sleep(60);
        }
        return fail(Mode::Failed,ERROR_BAD_CONFIGURATION);
    }
    State verify(int side) const {
        return sameAttachment()?layout(outputs(),owned,child,side):fail(Mode::Lost);
    }
    State observe(const std::vector<Output>& list,int side) {
        if(!sameAttachment()) return fail(Mode::Lost);
        auto found=layout(list,owned,child,side);
        if(found.mode==Mode::On || !attachedAt) return found;
        // A modeset may renumber \\.\DISPLAYn. Keep the same monitor only
        // when its unique PnP path, arrival and session receipt still agree.
        auto x=single(list);
        auto proof=DisplayClaim::value(owned,child,attachedAt);
        if(!x || x->name==owned || x->child!=child || !claim.matches(proof)) return found;
        auto candidate=layout(list,x->name,child,side);
        if(candidate.mode!=Mode::On) return found;
        Sleep(120);
        if(layout(outputs(),x->name,child,side)!=candidate || !sameAttachment() ||
           !claim.matches(proof)) return found;
        owned=x->name;
        claim.record(DisplayClaim::value(owned,child,attachedAt));
        return candidate;
    }
    void run() {
        std::unique_lock lk(lock);
        auto requested=[&]{return done || wanted!=applied || forced==wanted ||
                                 (wanted!=2 && wantedPreset!=appliedPreset);};
        for (;;) {
            if (done) break;
            if (!requested()) {
                // Wait out hotplug transitions. Never plug a second monitor to
                // compensate for a temporarily missing or mirrored endpoint.
                bool watch=current.mode==Mode::On || (plugged && current.mode==Mode::Lost);
                if(!watch) rescan=false;
                if(!watch && !refresh.pending()) {
                    signal.wait(lk,requested);
                    continue;
                }
                DWORD ms=refresh.pending()?refresh.delay(GetTickCount64()):750;
                if(watch) ms=std::min<DWORD>(ms,750);
                if(!rescan && signal.wait_for(lk,std::chrono::milliseconds(ms),
                     [&]{return requested() || (watch && rescan);})) continue;
                checking=std::exchange(rescan,false);
                lk.unlock();
                if(refresh.due(GetTickCount64())) taskbar::notify();
                State next;
                if(watch) {
                    auto list=outputs();
                    next=observe(list,applied);
                    next.presetFailed=current.presetFailed;
                    if(current.mode==Mode::On) {
                        lastSide=current.side;
                        lastRect=current.rect;
                    }
                    if(next.mode==Mode::On) gate.reset();
                    else if(gate.ready(bool(mirroredPanel(list,child)),GetTickCount64()))
                        extend(list,lastSide==2?applied:lastSide);
                }
                lk.lock();
                checking=false;
                if(watch) {
                    if(next.mode==Mode::On && !EqualRect(&current.rect,&next.rect))
                        refresh.changed(GetTickCount64());
                    current=next;
                }
                continue;
            }
            int goal=wanted;
            bool explicitChoice=forced==goal;
            const int preset=goal==2?0:wantedPreset;
            const bool sizeOnly=goal==applied && !explicitChoice && plugged;
            if(explicitChoice) forced=-1;
            current=fail(Mode::Waiting);
            lk.unlock();
            State next;
            if(goal==2) {
                if(!drop()) next=fail(Mode::Conflict);
            } else {
                next=sizeOnly?observe(outputs(),goal):(plugged?position(goal):open(goal,explicitChoice));
                if(next.mode!=Mode::On && next.mode!=Mode::Lost && plugged) drop();
                if(preset && next.mode==Mode::On) {
                    auto list=outputs();
                    auto x=single(list);
                    bool ok=x && matches(*x) && sameAttachment() && applyPreset(*x,list,preset,next.side);
                    if(ok) refresh.changed(GetTickCount64());
                    next=observe(outputs(),goal);
                    next.presetFailed=!ok;
                }
                if(next.mode==Mode::On) {
                    lastSide=next.side;
                    lastRect=next.rect;
                    gate.reset();
                }
            }
            lk.lock();
            applied=goal;
            appliedPreset=preset;
            current=next;
        }
        lk.unlock();
        drop();
        // The helper may exit immediately after stopping the service.
        if(refresh.pending() && taskbar::target()) {
            Sleep(std::min<DWORD>(1000,refresh.delay(GetTickCount64())));
            taskbar::notify();
        }
    }
public:
    Manager():worker([this]{run();}){}
    ~Manager() {
        { std::lock_guard guard(lock); done=true; signal.notify_all(); }
        worker.join();
    }
    bool idle() {
        std::lock_guard guard(lock);
        return wanted==2 && applied==2 && current.mode!=Mode::Waiting;
    }
    // Read back the user's layout. Never turn a display-change notification
    // into an explicit request to move the monitor to the old left/right side.
    void refreshLayout() {
        std::lock_guard guard(lock);
        rescan=true;
        signal.notify_one();
    }
    // Called before update(side) on an explicit left/right button press.
    // A request alone must never enable a screen while the phone is offline.
    void reposition(int side) {
        std::lock_guard guard(lock);
        if(side==0 || side==1) {
            forced=side;
            if(wanted==side) signal.notify_one();
        }
    }
    // A driver can arrive while the phone sleeps. Retry only a failed open,
    // not a live layout, another app's display or a screen we lost track of.
    void retryFailed() {
        std::lock_guard guard(lock);
        if(current.mode==Mode::Failed && !plugged && wanted==applied && wanted!=2) {
            applied=2;
            signal.notify_one();
        }
    }
    State update(int side,int preset=0) {
        std::lock_guard guard(lock);
        if(side<0 || side>2) side=2;
        if(forced!=side) forced=-1;
        preset=side==2?0:std::clamp(preset,0,2);
        if(wanted!=side || wantedPreset!=preset) {
            wanted=side;
            wantedPreset=preset;
            signal.notify_one();
        }
        // The requested placement and observed edge can legitimately differ.
        if (current.mode==Mode::On && (rescan || checking || applied!=side || forced==side ||
                                       appliedPreset!=wantedPreset))
            return fail(Mode::Waiting);
        return current;
    }
};
}
