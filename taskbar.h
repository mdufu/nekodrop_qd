#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <appmodel.h>
#include <cwchar>

namespace nm::taskbar {
// Accessed only by the display worker. Explorer can recreate or reposition
// secondary taskbars after Windows has already announced the new topology.
class Refresh {
    ULONGLONG next=0, last=0;
public:
    void changed(ULONGLONG now) { next=now+1000; last=now+3000; }
    bool pending() const { return next!=0; }
    DWORD delay(ULONGLONG now) const { return next>now ? DWORD(next-now) : 0; }
    bool due(ULONGLONG now) {
        if(!next || now<next) return false;
        next=now<last ? last : 0;
        return true;
    }
};

// In tpxxn/TranslucentTB 1.0.4.0 WM_DISPLAYCHANGE only re-enumerates
// Shell_TrayWnd and Shell_SecondaryTrayWnd. Never broadcast or start it.
inline HWND target() {
    HWND wnd=FindWindowW(L"TrayWindow",L"TranslucentTB");
    DWORD pid=0;
    if(!wnd || !GetWindowThreadProcessId(wnd,&pid)) return nullptr;
    HANDLE app=OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION,FALSE,pid);
    if(!app) return nullptr;
    wchar_t family[PACKAGE_FAMILY_NAME_MAX_LENGTH+1]{};
    UINT32 length=ARRAYSIZE(family);
    const LONG result=GetPackageFamilyName(app,&length,family);
    CloseHandle(app);
    DWORD check=0;
    if(result!=ERROR_SUCCESS ||
       std::wcscmp(family,L"53454tpxxn.TranslucentTBbytpxxn_3yxvhw5zqvyzm") ||
       !GetWindowThreadProcessId(wnd,&check) || check!=pid) return nullptr;
    return wnd;
}
inline bool notify() {
    auto wnd=target();
    if(!wnd || !FindWindowW(L"Shell_SecondaryTrayWnd",nullptr)) return false;
    DEVMODEW mode{};
    mode.dmSize=sizeof mode;
    if(!EnumDisplaySettingsW(nullptr,ENUM_CURRENT_SETTINGS,&mode)) return false;
    return PostMessageW(wnd,WM_DISPLAYCHANGE,mode.dmBitsPerPel,
                        MAKELPARAM(mode.dmPelsWidth,mode.dmPelsHeight))!=FALSE;
}
}
