#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <cfgmgr32.h>
#include <cwchar>
#include <string>

namespace nm::screen {
// In clone mode the GDI source can be the physical GPU. Follow the monitor
// interface to its actual parent instead of trusting the source or model name.
inline bool isAmyMonitor(const std::wstring& interfacePath, ULONGLONG* arrival=nullptr) noexcept {
    if(arrival) *arrival=0;
    if (interfacePath.empty() || interfacePath.find(L'|')!=std::wstring::npos ||
        interfacePath.find(L'\0')!=std::wstring::npos) return false;
    // DEVPKEY_Device_InstanceId, kept local to avoid a GUID library dependency.
    constexpr DEVPROPKEY instanceId{{0x78c34fc8,0x104a,0x4aca,
        {0x9e,0xa4,0x52,0x4d,0x52,0x99,0x6e,0x57}},256};
    wchar_t id[MAX_DEVICE_ID_LEN]{};
    ULONG bytes=sizeof id;
    DEVPROPTYPE type{};
    if (CM_Get_Device_Interface_PropertyW(interfacePath.c_str(),&instanceId,&type,
            reinterpret_cast<PBYTE>(id),&bytes,0)!=CR_SUCCESS ||
        type!=DEVPROP_TYPE_STRING || bytes<sizeof(wchar_t) || bytes>sizeof id ||
        bytes%sizeof(wchar_t) || id[bytes/sizeof(wchar_t)-1]!=0 ||
        _wcsnicmp(id,L"DISPLAY\\",8)!=0) return false;
    DEVINST monitor{},parent{};
    if (CM_Locate_DevNodeW(&monitor,id,CM_LOCATE_DEVNODE_NORMAL)!=CR_SUCCESS ||
        CM_Get_Parent(&parent,monitor,0)!=CR_SUCCESS) return false;

    wchar_t hardware[1024]{};
    ULONG regType{};
    bytes=sizeof hardware;
    if (CM_Get_DevNode_Registry_PropertyW(parent,CM_DRP_HARDWAREID,&regType,
            hardware,&bytes,0)!=CR_SUCCESS || regType!=REG_MULTI_SZ ||
        bytes>sizeof hardware || bytes%sizeof(wchar_t)) return false;
    const auto count=bytes/sizeof(wchar_t);
    if (count<2 || hardware[count-1] || hardware[count-2]) return false;
    for (auto p=hardware; *p; p+=std::wcslen(p)+1) {
        if (_wcsicmp(p,L"usbmmidd")!=0) continue;
        if(!arrival) return true;
        // DEVPKEY_Device_LastArrivalDate changes even when the display driver
        // reuses the same device path and GDI name on the next attachment.
        constexpr DEVPROPKEY lastArrival{{0x83da6326,0x97a6,0x4088,
            {0x94,0x53,0xa1,0x92,0x3f,0x57,0x3b,0x29}},102};
        FILETIME ft{};
        bytes=sizeof ft;
        if(CM_Get_DevNode_PropertyW(monitor,&lastArrival,&type,reinterpret_cast<PBYTE>(&ft),
                                    &bytes,0)!=CR_SUCCESS || type!=DEVPROP_TYPE_FILETIME ||
           bytes!=sizeof ft) return false;
        *arrival=(ULONGLONG(ft.dwHighDateTime)<<32)|ft.dwLowDateTime;
        return *arrival!=0;
    }
    return false;
}
}
