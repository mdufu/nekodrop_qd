#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <algorithm>
#include <array>
#include <cstring>
#include <string>
#include "buffer.h"

namespace nm {
enum class Stage : LONG { Offline=0, Idle=1, Starting=2, Pairing=3, Ready=4, Captured=5,
                          Suspended=6, Multiple=7, Error=8, Stopping=9 };
// Detail.notice values 1..7 are reserved for existing setup and display warnings.
enum class ExitCause : unsigned { None=0, Push=8, User=9, Focus=10, Session=11, Layout=12, Pointer=13 };
enum class Command : LONG { None=0, Show=1, Start=2, Stop=3, Release=4, Test=5,
                            Grab=6, LoginOn=7, LoginOff=8, Quit=9, Reposition=10, AutoStart=11,
                            InstallDriver=12, RefreshLayout=13, BufferSlider=14 };
enum class DriverState : unsigned { Unknown, Missing, Ready, Problem, Installing, Restart, Cancelled, Failed, Installed };
inline bool canInstall(DriverState s) {
    return s==DriverState::Missing || s==DriverState::Cancelled || s==DriverState::Failed;
}
inline bool safeSetupStage(Stage s) {
    return s==Stage::Idle || s==Stage::Error || s==Stage::Ready;
}
// Detail.flags bits 8..15 were zero through 0.8.1. Bump this revision only
// when the helper and the installed page should be updated together.
inline constexpr unsigned helperRevision=9;
inline constexpr unsigned noticeSessionUnavailable=6;
struct Info {
    bool online=false,login=false,testing=false,boot=false,manual=false;
    int side=2;
    unsigned delivered=0,failures=0,accepted=0,wheelSteps=0,motionIntervalMs=0,mapReads=0,notice=0;
    std::wstring target;
    unsigned recoveries=0;
    bool keyboard=false,typing=false,keyboardCapable=false;
    unsigned revision=0;
    DriverState driver=DriverState::Unknown;
    unsigned displayError=0;
    bool dualMode=false,two=false;
    unsigned slot=0;
    std::array<std::wstring,2> names{};
    std::array<bool,2> ready{};
    int side2=2;
    bool presetFailed=false,presetFailed2=false;
    bool operator==(const Info&) const = default;
};

// A small per-user file in the plugin's --data directory. No mouse data, identifiers,
// strings, paths, or executable commands pass through it. One writer per heartbeat.
class Link {
    // Leave the old report format bits (5..6) unused. Zero preserves the
    // previous default of mapping Ctrl to Command on existing installs.
    static constexpr LONG autoBit=1<<8, pausedBit=1<<9, nativeCtrlBit=1<<10, dualBit=1<<11;
    static constexpr LONG noPushBit=1<<16; // Zero keeps push-to-return enabled on upgrades.
    static constexpr LONG bufferShift=17, bufferMask=127<<bufferShift;
    struct alignas(8) Shared {
        LONG64 worker, gui;
        LONG cmd, stage, error, prefs;
    };
    Shared* p = nullptr;
    // Keep the original mapping and preferences compatible with older workers.
    // Only the background helper writes this bounded status record.
    struct Detail {
        LONG sequence;
        DWORD flags;
        LONG side;
        DWORD delivered,failures,accepted,wheelSteps,motionIntervalMs,mapReads,notice;
        LONG64 time;
        wchar_t target[48];
    };
    static_assert(sizeof(Shared)==32 && sizeof(Detail)==144);
    // Revision 8 keeps the original mappings. In dual mode the selected
    // device comes first, so an older page sees only its terminated name.
    static constexpr size_t routeWord=47, otherName=24;
    static void writeName(wchar_t* dest,size_t length,const std::wstring& name) {
        size_t n=std::min(name.size(),length-1);
        if(n && IS_HIGH_SURROGATE(name[n-1])) --n;
        std::copy_n(name.data(),n,dest);
        dest[n]=0;
    }
    Detail* detail=nullptr;
    bool worker = false;
    static LONG64 now() {
        FILETIME f{};
        GetSystemTimeAsFileTime(&f);
        return (static_cast<LONG64>(f.dwHighDateTime) << 32) + f.dwLowDateTime;
    }
    static bool alive(LONG64* stamp) {
        auto t = InterlockedCompareExchange64(stamp,0,0);
        auto dt = now() - t;
        return t && dt >= -1000000 && dt < 35000000;
    }
    static LONG read(LONG* val) { return InterlockedCompareExchange(val,0,0); }
    void* mapFile(const std::wstring& path,DWORD size) {
        auto file=CreateFileW(path.c_str(),GENERIC_READ|GENERIC_WRITE,
            FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,nullptr,
            worker?OPEN_ALWAYS:OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL|FILE_FLAG_OPEN_REPARSE_POINT,nullptr);
        if(file==INVALID_HANDLE_VALUE) return nullptr;
        BY_HANDLE_FILE_INFORMATION fi{};
        bool safe=GetFileType(file)==FILE_TYPE_DISK && GetFileInformationByHandle(file,&fi) &&
            fi.nNumberOfLinks==1 && !(fi.dwFileAttributes&(FILE_ATTRIBUTE_REPARSE_POINT|FILE_ATTRIBUTE_DIRECTORY)) &&
            !fi.nFileSizeHigh && (fi.nFileSizeLow==size || (worker && !fi.nFileSizeLow));
        auto map=safe?CreateFileMappingW(file,nullptr,PAGE_READWRITE,0,size,nullptr):nullptr;
        CloseHandle(file);
        if(!map) return nullptr;
        auto result=MapViewOfFile(map,FILE_MAP_WRITE,0,0,size);
        CloseHandle(map);
        return result;
    }
public:
    Link() = default;
    Link(const Link&) = delete;
    Link& operator=(const Link&) = delete;
    ~Link() { close(); }
    bool mapped() const { return p != nullptr; }
    bool detailsMapped() const { return detail != nullptr; }
    void close() {
        if (!p) return;
        if(detail) {
            if(!worker) publishInfo({});
            UnmapViewOfFile(detail);
            detail=nullptr;
        }
        InterlockedExchange64(worker ? &p->worker : &p->gui, 0);
        if (worker) InterlockedExchange(&p->cmd,0);
        UnmapViewOfFile(p);
        p = nullptr;
    }
    bool open(const std::wstring& dataDir, bool asWorker) {
        close();
        worker = asWorker;
        if (dataDir.empty()) return false;
        p=static_cast<Shared*>(mapFile(dataDir+L"\\mouse-v1.dat",sizeof(Shared)));
        if (!p) return false;
        attachInfo(dataDir);
        InterlockedExchange(&p->cmd,0);
        if (!worker) publish(Stage::Idle);
        heartbeat();
        return true;
    }
    void attachInfo(const std::wstring& dir) {
        if(p && !detail && !dir.empty())
            detail=static_cast<Detail*>(mapFile(dir+L"\\mouse-view-v1.dat",sizeof(Detail)));
    }
    void publishInfo(const Info& data) {
        if(worker || !detail) return;
        Detail v{};
        v.flags=(data.online?1u:0u)|(data.login?2u:0u)|(data.testing?4u:0u)|
                (data.boot?8u:0u)|(data.manual?16u:0u);
        // Only capability and routing state cross IPC, never keys or typed text.
        // Older versions read the five low bits and the upper recovery count.
        v.flags|=(data.keyboard?32u:0u)|(data.typing?64u:0u)|(data.keyboardCapable?128u:0u);
        v.flags|=(data.revision&255u)<<8;
        v.flags|=std::min(data.recoveries,65535u)<<16;
        v.side=data.side;
        v.delivered=data.delivered;v.failures=data.failures;v.accepted=data.accepted;
        v.wheelSteps=data.wheelSteps;v.motionIntervalMs=data.motionIntervalMs;
        v.mapReads=data.mapReads;v.notice=data.notice&255u;
        if(data.revision>=7) {
            // SetupAPI error codes have a fixed high word. Preserve the
            // distinction between SetupAPI and ordinary Win32 errors.
            auto ec=data.displayError;
            if(data.driver==DriverState::Failed && (ec>>16)==0xe000u) ec=0x8000u|(ec&0x7fffu);
            v.notice|=((unsigned(data.driver)&255u)<<8)|(std::min(ec,65535u)<<16);
        }
        v.time=data.online?now():0;
        if(data.revision>=8 && data.dualMode) {
            const unsigned selected=data.slot&1u;
            writeName(v.target,otherName,data.names[selected].empty()?data.target:data.names[selected]);
            writeName(v.target+otherName,routeWord-otherName,data.names[1-selected]);
            v.target[routeWord]=wchar_t(1u|(data.two?2u:0u)|(selected<<2)|
                (data.ready[0]?8u:0u)|(data.ready[1]?16u:0u)|((unsigned(data.side2)&7u)<<5)|
                (data.presetFailed2?512u:0u));
        } else writeName(v.target,data.revision>=8?routeWord:std::size(v.target),data.target);
        if(data.revision>=8 && data.presetFailed) v.target[routeWord]|=256u;
        auto seq=(DWORD(read(&detail->sequence))+2u)&0x7ffffffeu;
        if(!seq) seq=2;
        InterlockedExchange(&detail->sequence,LONG(seq-1));
        std::memcpy(&detail->flags,&v.flags,sizeof(Detail)-sizeof(LONG));
        InterlockedExchange(&detail->sequence,LONG(seq));
    }
    Info info() const {
        if(!p || !detail || !alive(&p->gui)) return {};
        for(int i=0;i<4;i++) {
            auto seq=read(&detail->sequence);
            if(!seq || (seq&1)) continue;
            Detail v{};
            std::memcpy(&v,detail,sizeof(v));
            if(read(&detail->sequence)!=seq) continue;
            if(!(v.flags&1) || !alive(&v.time)) return {};
            Info result{true,bool(v.flags&2),bool(v.flags&4),bool(v.flags&8),bool(v.flags&16),
                v.side>=0 && v.side<=4?int(v.side):2,v.delivered,v.failures,v.accepted,
                v.wheelSteps,v.motionIntervalMs,v.mapReads,v.notice&255u,{}};
            const auto routing=v.target[routeWord];
            v.target[routeWord]=0;
            result.recoveries=v.flags>>16;
            result.keyboard=(v.flags&32)!=0;
            result.typing=(v.flags&64)!=0;
            result.keyboardCapable=(v.flags&128)!=0;
            result.revision=(v.flags>>8)&255u;
            if(result.revision>=8) {
                result.presetFailed=(routing&256)!=0;
                if(routing&1) {
                    result.dualMode=true;
                    result.two=(routing&2)!=0;
                    result.slot=(routing>>2)&1u;
                    result.ready={bool(routing&8),bool(routing&16)};
                    const auto side2=(routing>>5)&7;
                    if(side2<=4) result.side2=side2;
                    result.presetFailed2=(routing&512)!=0;
                    v.target[otherName-1]=0;
                    result.names[result.slot]=v.target;
                    result.names[1-result.slot]=v.target+otherName;
                }
            }
            result.target=v.target;
            if(result.revision>=7) {
                auto d=(v.notice>>8)&255u;
                if(d<=unsigned(DriverState::Installed)) result.driver=DriverState(d);
                result.displayError=v.notice>>16;
                if(result.driver==DriverState::Failed && (result.displayError&0x8000u))
                    result.displayError=0xe0000000u|(result.displayError&0x7fffu);
            }
            return result;
        }
        return {};
    }
    void heartbeat() {
        if (p) InterlockedExchange64(worker ? &p->worker : &p->gui, now());
    }
    bool workerAlive() const { return p && alive(&p->worker); }
    Stage status() const {
        if (!p || !alive(&p->gui)) return Stage::Offline;
        LONG val = read(&p->stage);
        return (val>=1 && val<=9) ? Stage(val) : Stage::Offline;
    }
    LONG error() const { return p ? read(&p->error) : 0; }
    void publish(Stage stage,LONG err=0) {
        if (p && !worker) {
            InterlockedExchange(&p->error,err);
            InterlockedExchange(&p->stage,LONG(stage));
        }
    }
    bool send(Command cmd) {
        if (!worker || status()==Stage::Offline) return false;
        if (cmd==Command::Stop) { InterlockedExchange(&p->cmd,LONG(cmd)); return true; }
        return InterlockedCompareExchange(&p->cmd,LONG(cmd),0)==0;
    }
    Command take() {
        if (!p || worker) return Command::None;
        auto val = InterlockedExchange(&p->cmd,0);
        return workerAlive() && val>=1 && val<=LONG(Command::BufferSlider) ? Command(val) : Command::None;
    }
    int speed() const {
        LONG val = p ? (read(&p->prefs)&3) : 0;
        return val ? int(val)-1 : 1;
    }
    bool reverse() const { return p && (read(&p->prefs)&4)!=0; }
    int side() const {
        int v=p ? ((read(&p->prefs)&24)>>3) : 0;
        return v<=2 ? v : 2;
    }
    void updatePrefs(LONG mask,LONG bits) {
        if (!p) return;
        LONG old;
        do { old=read(&p->prefs); }
        while (InterlockedCompareExchange(&p->prefs,(old&~mask)|bits,old)!=old);
    }
    void side(int value) {
        if (value>=0 && value<=2) updatePrefs(24,value<<3);
    }
    bool dualMode() const {return p && (read(&p->prefs)&dualBit)!=0;}
    void dualMode(bool on) {updatePrefs(dualBit,on?dualBit:0);}
    bool pushBack() const {return !p || !(read(&p->prefs)&noPushBit);}
    void pushBack(bool enabled) {updatePrefs(noPushBit,enabled?0:noPushBit);}
    static constexpr int defaultBufferLevel=ReturnBuffer{}.level;
    int buffer() const {
        // Store level+1 so old preferences and out-of-range values use the default.
        const LONG raw=p?(read(&p->prefs)&bufferMask)>>bufferShift:0;
        return raw>=1 && raw<=101?int(raw)-1:defaultBufferLevel;
    }
    void buffer(int level) {
        if(level>=0 && level<=100) updatePrefs(bufferMask,(level+1)<<bufferShift);
    }
    int preset(unsigned slot) const {
        if(!p || slot>1) return 0;
        const auto v=(read(&p->prefs)>>(12+2*slot))&3;
        return v<=2?int(v):0;
    }
    void preset(unsigned slot,int value) {
        if(slot>1 || value<0 || value>2) return;
        const auto shift=12+2*slot;
        updatePrefs(3<<shift,value<<shift);
    }
    bool mapCtrl() const {return p && !(read(&p->prefs)&nativeCtrlBit);}
    void mapCtrl(bool on) {updatePrefs(nativeCtrlBit,on?0:nativeCtrlBit);}
    bool keyboard() const {return p && (read(&p->prefs)&128)!=0;}
    void keyboard(bool value) {updatePrefs(128,value?128:0);}
    // Persist a user's Stop independently of worker restarts and automatic shutdowns.
    bool autoBroadcast() const {return p && (read(&p->prefs)&autoBit)!=0;}
    bool paused() const {return p && (read(&p->prefs)&pausedBit)!=0;}
    bool autoReady() const {return p && (read(&p->prefs)&(autoBit|pausedBit))==autoBit;}
    void autoBroadcast(bool on) {updatePrefs(autoBit|pausedBit,on?autoBit:0);}
    void pauseAuto(bool on) {updatePrefs(pausedBit,on?pausedBit:0);}
    void settings(int speed, bool reverse) {
        if (speed>=0 && speed<=2) updatePrefs(7,(speed+1)|(reverse?4:0));
    }
};
}
