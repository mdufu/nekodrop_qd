#pragma once
#include "amy_identity.h"
#pragma comment(lib, "advapi32.lib")

namespace nm::screen {
inline ULONGLONG attachmentTime(const std::wstring& child) {
    ULONGLONG t=0;
    if(child.size()<2 || child.back()!=L'|' ||
       !isAmyMonitor(child.substr(0,child.size()-1),&t)) return 0;
    return t;
}

// A short-lived receipt from the desktop helper. The sandbox's shared files
// cannot supply a monitor name or grant ownership. Use a separate value per
// Windows logon, and compare only with a live device identified by the OS.
class DisplayClaim {
    std::wstring slot;
    static constexpr wchar_t path[]=L"Software\\NekoMouse\\Session";
public:
    enum class Scope { Single, DualFirst, DualSecond };
    explicit DisplayClaim(Scope scope=Scope::Single) {
        TOKEN_STATISTICS stats{};
        DWORD n{};
        if(GetTokenInformation(GetCurrentProcessToken(),TokenStatistics,&stats,sizeof stats,&n)) {
            slot=L"Display-"+std::to_wstring(stats.AuthenticationId.HighPart)+L"-"+
                 std::to_wstring(stats.AuthenticationId.LowPart);
            if(scope==Scope::DualFirst) slot+=L"-Dual-1";
            if(scope==Scope::DualSecond) slot+=L"-Dual-2";
        }
    }
    static std::wstring value(const std::wstring& owner,const std::wstring& child,ULONGLONG arrival) {
        if(owner.empty() || child.empty() || !arrival) return {};
        return std::to_wstring(arrival)+L"|"+owner+L"|"+child;
    }
    bool matches(const std::wstring& expected) const {
        if(slot.empty() || expected.empty() || expected.size()>=512) return false;
        wchar_t saved[512]{};
        DWORD bytes=sizeof saved;
        return RegGetValueW(HKEY_CURRENT_USER,path,slot.c_str(),RRF_RT_REG_SZ|RRF_NOEXPAND,
                            nullptr,saved,&bytes)==ERROR_SUCCESS &&
               bytes==(expected.size()+1)*sizeof(wchar_t) && expected==saved;
    }
    void record(const std::wstring& proof) const {
        if(slot.empty() || proof.empty() || proof.size()>=512) return;
        HKEY key{};
        if(RegCreateKeyExW(HKEY_CURRENT_USER,path,0,nullptr,REG_OPTION_VOLATILE,
                           KEY_SET_VALUE,nullptr,&key,nullptr)!=ERROR_SUCCESS) return;
        RegSetValueExW(key,slot.c_str(),0,REG_SZ,reinterpret_cast<const BYTE*>(proof.c_str()),
                       DWORD((proof.size()+1)*sizeof(wchar_t)));
        RegCloseKey(key);
    }
    void clear() const {
        if(!slot.empty()) RegDeleteKeyValueW(HKEY_CURRENT_USER,path,slot.c_str());
    }
};
}
