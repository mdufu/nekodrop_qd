#pragma once
// Only for an owned USB virtual target temporarily cloned onto one real panel.
// No system-wide extend preset, registry writes or fallback to other displays.
#include <windows.h>
#include <algorithm>
#include <string>
#include <vector>
#include <optional>
#include <array>

namespace nm::screen::extension {
struct Gate {
    std::optional<ULONGLONG> since;
    bool attempted=false;
    void reset() { since.reset(); attempted=false; }
    bool ready(bool cloned,ULONGLONG now) {
        if(!cloned) { since.reset(); return false; }
        if(!since) since=now;
        if(attempted || now-*since<700) return false;
        attempted=true;
        return true;
    }
};
inline RECT beside(RECT panel,LONG w,LONG h,int side) {
    LONG x=side==0?panel.right:side==1?panel.left-w:panel.left;
    LONG y=side==3?panel.bottom:side==4?panel.top-h:panel.top;
    return {x,y,x+w,y+h};
}
inline bool same(LUID a,LUID b) {return a.HighPart==b.HighPart && a.LowPart==b.LowPart;}

using Path=DISPLAYCONFIG_PATH_INFO;
using Mode=DISPLAYCONFIG_MODE_INFO;
inline std::wstring name(LUID adapter,UINT32 id) {
    DISPLAYCONFIG_SOURCE_DEVICE_NAME sn{};
    sn.header={DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME,sizeof sn,adapter,id};
    if(DisplayConfigGetDeviceInfo(&sn.header)) return {};
    return sn.viewGdiDeviceName;
}
inline std::wstring target(const Path& p) {
    DISPLAYCONFIG_TARGET_DEVICE_NAME tn{};
    const auto& t=p.targetInfo;
    tn.header={DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_NAME,sizeof tn,t.adapterId,t.id};
    if(DisplayConfigGetDeviceInfo(&tn.header) || !tn.monitorDevicePath[0]) return {};
    return std::wstring(tn.monitorDevicePath)+L"|";
}

struct Plan {
    std::array<Path,2> paths{};
    std::array<Mode,3> modes{};
    std::wstring owner;
    LONG apply(bool validate) {
        return SetDisplayConfig(2,paths.data(),3,modes.data(),
            SDC_USE_SUPPLIED_DISPLAY_CONFIG | (validate?SDC_VALIDATE:SDC_APPLY));
    }
};

// QDC_ALL_PATHS also exposes the virtual driver's native paths, even though
// the active clone uses the physical adapter's source and a remapped target ID.
inline std::optional<Plan> plan(const std::wstring& panel,const std::wstring& phone,
        const std::wstring& owner,const std::vector<std::wstring>& amy,
        RECT screen,RECT previous,int side) {
    if(panel.empty() || phone.empty() || panel==phone || amy.empty()) return {};
    UINT32 n=0,m=0;
    if(GetDisplayConfigBufferSizes(QDC_ALL_PATHS,&n,&m) || !n || !m) return {};
    std::vector<Path> paths(n);
    std::vector<Mode> modes(m);
    if(QueryDisplayConfig(QDC_ALL_PATHS,&n,paths.data(),&m,modes.data(),nullptr)) return {};
    paths.resize(n);
    const Path *real=nullptr,*clone=nullptr,*native=nullptr;
    for(auto& p:paths) {
        auto id=target(p);
        if(p.flags&DISPLAYCONFIG_PATH_ACTIVE) {
            if(id==phone && !clone) clone=&p;
            else if(id==panel && !real) real=&p;
            else return {};
        } else if(p.targetInfo.targetAvailable && id!=panel && id!=phone) return {};
        else if(id==phone) {
            auto src=name(p.sourceInfo.adapterId,p.sourceInfo.id);
            if(std::find(amy.begin(),amy.end(),src)==amy.end()) continue;
            if(native && (!same(native->targetInfo.adapterId,p.targetInfo.adapterId) ||
                          native->targetInfo.id!=p.targetInfo.id)) return {};
            native=&p;
        }
    }
    if(!real || !clone || !native) return {};
    const auto& rs=real->sourceInfo;
    if(!same(rs.adapterId,clone->sourceInfo.adapterId) || rs.id!=clone->sourceInfo.id ||
       rs.modeInfoIdx>=m || real->targetInfo.modeInfoIdx>=m ||
       same(rs.adapterId,native->sourceInfo.adapterId)) return {};
    // Use the original virtual source. For a first plug straight into clone
    // mode, select only the lowest source on this same USB adapter.
    auto adapter=native->sourceInfo.adapterId;
    UINT32 source=UINT32_MAX;
    for(const auto& p:paths) {
        auto s=p.sourceInfo;
        if(!same(s.adapterId,adapter) || s.id>=source) continue;
        auto src=name(adapter,s.id);
        if(std::find(amy.begin(),amy.end(),src)!=amy.end() && (owner.empty() || owner==src))
            source=s.id;
    }
    if(source==UINT32_MAX) return {};
    Plan plan;
    plan.owner=name(adapter,source);
    if(plan.owner.empty() || (!owner.empty() && plan.owner!=owner)) return {};
    plan.paths={*real,*native};
    auto& v=plan.paths[1];
    auto& t=v.targetInfo;
    v.flags=DISPLAYCONFIG_PATH_ACTIVE;
    v.sourceInfo.id=source;
    v.sourceInfo.modeInfoIdx=2;
    t.modeInfoIdx=DISPLAYCONFIG_PATH_MODE_IDX_INVALID;
    t.refreshRate={0,0};
    t.scanLineOrdering=DISPLAYCONFIG_SCANLINE_ORDERING_UNSPECIFIED;
    t.scaling=DISPLAYCONFIG_SCALING_PREFERRED;
    plan.paths[0].sourceInfo.modeInfoIdx=0;
    plan.paths[0].targetInfo.modeInfoIdx=1;
    plan.modes={modes[rs.modeInfoIdx],modes[real->targetInfo.modeInfoIdx],modes[rs.modeInfoIdx]};
    auto& mode=plan.modes[2];
    if(mode.infoType!=DISPLAYCONFIG_MODE_INFO_TYPE_SOURCE ||
       plan.modes[1].infoType!=DISPLAYCONFIG_MODE_INFO_TYPE_TARGET) return {};
    auto& sm=mode.sourceMode;
    if(sm.position.x!=screen.left || sm.position.y!=screen.top ||
       LONG(sm.width)!=screen.right-screen.left || LONG(sm.height)!=screen.bottom-screen.top) return {};
    mode.adapterId=adapter;
    mode.id=source;
    if(!IsRectEmpty(&previous)) {
        sm.width=previous.right-previous.left;
        sm.height=previous.bottom-previous.top;
    } else {
        DEVMODEW dm{}; dm.dmSize=sizeof dm;
        if(EnumDisplaySettingsExW(plan.owner.c_str(),ENUM_REGISTRY_SETTINGS,&dm,0) &&
           dm.dmPelsWidth && dm.dmPelsHeight) {
            sm.width=dm.dmPelsWidth;
            sm.height=dm.dmPelsHeight;
        }
    }
    auto dest=beside(screen,LONG(sm.width),LONG(sm.height),side);
    sm.position={dest.left,dest.top};
    return plan;
}
}
