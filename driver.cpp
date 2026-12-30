// Optional, local-only x64 installation. Never take a file, device name or
// command from the sandbox. The elevated instance does not start the helper.
#include "driver.h"
#include "displays.h"
#include <setupapi.h>
#include <cfg.h>
#include <newdev.h>
#include <sddl.h>
#include <shellapi.h>
#include <objbase.h>
#pragma comment(lib,"setupapi.lib")
#pragma comment(lib,"newdev.lib")
#pragma comment(lib,"ole32.lib")
#pragma comment(lib,"shell32.lib")

namespace nm::driver {
namespace {
struct Devices {
    HDEVINFO set;
    ~Devices(){if(set!=INVALID_HANDLE_VALUE) SetupDiDestroyDeviceInfoList(set);}
};
constexpr GUID displayClass{0x4d36e968,0xe325,0x11ce,{0xbf,0xc1,0x08,0x00,0x2b,0xe1,0x03,0x18}};
constexpr wchar_t hwid[]=L"usbmmidd";

DriverState checkDevice() {
    std::wstring endpoint;
    auto ec=screen::driverPath(endpoint);
    if(ec==ERROR_SUCCESS) return DriverState::Ready;
    if(ec!=ERROR_NOT_FOUND) return DriverState::Problem;
    // A disabled or failed adapter must not produce another ROOT device.
    Devices list{SetupDiGetClassDevsW(nullptr,L"ROOT",nullptr,DIGCF_PRESENT|DIGCF_ALLCLASSES)};
    if(list.set==INVALID_HANDLE_VALUE) return DriverState::Problem;
    for(DWORD i=0;;++i) {
        SP_DEVINFO_DATA dev{};dev.cbSize=sizeof dev;
        if(!SetupDiEnumDeviceInfo(list.set,i,&dev))
            return GetLastError()==ERROR_NO_MORE_ITEMS?DriverState::Missing:DriverState::Problem;
        if(screen::isAmyAdapter(dev.DevInst)) return DriverState::Problem;
    }
}
struct Blob {const void* bytes; DWORD size;};
Blob resource(int id) {
    auto h=FindResourceW(nullptr,MAKEINTRESOURCEW(id),RT_RCDATA);
    if(!h) return {};
    auto data=LoadResource(nullptr,h);
    return {data?LockResource(data):nullptr,SizeofResource(nullptr,h)};
}
struct Staging {
    std::wstring dir;
    bool created=false;
    DWORD unpack() {
        wchar_t system[MAX_PATH]{},suffix[48]{};
        auto n=GetSystemWindowsDirectoryW(system,MAX_PATH);
        GUID guid{};
        if(!n || n>=MAX_PATH || FAILED(CoCreateGuid(&guid)) || !StringFromGUID2(guid,suffix,48))
            return ERROR_BAD_PATHNAME;
        dir=std::wstring(system)+L"\\Temp\\NekoMouse-"+suffix;
        PSECURITY_DESCRIPTOR acl{};
        if(!ConvertStringSecurityDescriptorToSecurityDescriptorW(
               L"D:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)",SDDL_REVISION_1,&acl,nullptr))
            return GetLastError();
        SECURITY_ATTRIBUTES sa{sizeof(sa),acl,FALSE};
        created=!!CreateDirectoryW(dir.c_str(),&sa);
        DWORD ec=created?ERROR_SUCCESS:GetLastError();
        LocalFree(acl);
        if(!created) return ec;
        if(!CreateDirectoryW((dir+L"\\x64").c_str(),nullptr)) return GetLastError();
        constexpr const wchar_t* names[]={L"\\usbmmIdd.inf",L"\\usbmmIdd.cat",L"\\x64\\usbmmIdd.dll"};
        for(int i=0;i<3;++i) {
            auto blob=resource(201+i);
            if(!blob.bytes || !blob.size) return ERROR_RESOURCE_DATA_NOT_FOUND;
            auto file=CreateFileW((dir+names[i]).c_str(),GENERIC_WRITE,0,nullptr,CREATE_NEW,FILE_ATTRIBUTE_NORMAL,nullptr);
            if(file==INVALID_HANDLE_VALUE) return GetLastError();
            DWORD written=0;
            bool ok=WriteFile(file,blob.bytes,blob.size,&written,nullptr) && written==blob.size;
            CloseHandle(file);
            if(!ok) return ERROR_WRITE_FAULT;
        }
        return ERROR_SUCCESS;
    }
    ~Staging(){
        if(!created) return;
        for(auto name:{L"\\x64\\usbmmIdd.dll",L"\\usbmmIdd.cat",L"\\usbmmIdd.inf"})
            DeleteFileW((dir+name).c_str());
        RemoveDirectoryW((dir+L"\\x64").c_str());
        RemoveDirectoryW(dir.c_str());
    }
};

DWORD install() {
    Staging files;
    if(auto err=files.unpack()) return err;
    const auto inf=files.dir+L"\\usbmmIdd.inf";
    GUID type{};
    wchar_t name[MAX_CLASS_NAME_LEN]{};
    if(!SetupDiGetINFClassW(inf.c_str(),&type,name,MAX_CLASS_NAME_LEN,nullptr)) return GetLastError();
    if(!IsEqualGUID(type,displayClass)) return ERROR_INVALID_DATA;
    if(checkDevice()!=DriverState::Missing) return ERROR_ALREADY_EXISTS;
    Devices list{SetupDiCreateDeviceInfoList(&type,nullptr)};
    if(list.set==INVALID_HANDLE_VALUE) return GetLastError();
    SP_DEVINFO_DATA dev{};dev.cbSize=sizeof dev;
    constexpr wchar_t ids[]=L"usbmmidd\0"; // REG_MULTI_SZ
    if(!SetupDiCreateDeviceInfoW(list.set,name,&type,nullptr,nullptr,DICD_GENERATE_ID,&dev) ||
       !SetupDiSetDeviceRegistryPropertyW(list.set,&dev,SPDRP_HARDWAREID,
                reinterpret_cast<const BYTE*>(ids),sizeof ids)) return GetLastError();
    if(!SetupDiCallClassInstaller(DIF_REGISTERDEVICE,list.set,&dev)) return GetLastError();
    BOOL reboot=FALSE;
    // The Windows PnP installer checks catalog trust. Do not force replacement.
    if(!UpdateDriverForPlugAndPlayDevicesW(nullptr,hwid,inf.c_str(),0,&reboot)) {
        DWORD err=GetLastError();
        // PnP may have automatically bound the same or a newer staged driver.
        // Keep a working node rather than replacing or removing its driver.
        if(err==ERROR_NO_MORE_ITEMS) {
            ULONG flags=0,problem=0;
            if(CM_Get_DevNode_Status(&flags,&problem,dev.DevInst,0)==CR_SUCCESS &&
               (flags&DN_STARTED) && !(flags&DN_HAS_PROBLEM) && screen::isAmyAdapter(dev.DevInst))
                return ERROR_SUCCESS;
        }
        // Roll back only the node registered above, never a previous adapter.
        SetupDiCallClassInstaller(DIF_REMOVE,list.set,&dev);
        return err;
    }
    return reboot?ERROR_SUCCESS_REBOOT_REQUIRED:ERROR_SUCCESS;
}
}

DriverState probe() {return checkDevice();}

int installer() {
    SYSTEM_INFO os{};
    GetNativeSystemInfo(&os);
    if(os.wProcessorArchitecture!=PROCESSOR_ARCHITECTURE_AMD64) return ERROR_NOT_SUPPORTED;
    TOKEN_ELEVATION elevation{};
    DWORD n=0;
    if(!GetTokenInformation(GetCurrentProcessToken(),TokenElevation,&elevation,sizeof elevation,&n) ||
       !elevation.TokenIsElevated) return ERROR_ELEVATION_REQUIRED;
    if(checkDevice()!=DriverState::Missing) return ERROR_ALREADY_EXISTS;
    auto license=resource(204);
    if(!license.bytes || !license.size || license.size>4096) return ERROR_RESOURCE_DATA_NOT_FOUND;
    std::wstring text=L"要为这台电脑安装 Amyuni USB Mobile Monitor 2.0.0.1 吗？\n"
       L"仅自动跨屏需要此驱动。安装时显示器可能短暂闪烁。厂商说明列出 Windows 10，"
       L"部分 Windows 11 版本可能无法创建虚拟屏。驱动许可说明可能显示广告页。\n"
       L"选择「是」即接受下列许可并安装。选择「否」保留手动接管。\n\n";
    auto bytes=static_cast<const char*>(license.bytes);
    text.append(bytes,bytes+license.size);
    if(MessageBoxW(nullptr,text.c_str(),L"轻点 · 安装虚拟屏驱动",
                   MB_YESNO|MB_DEFBUTTON2|MB_ICONQUESTION|MB_SETFOREGROUND)!=IDYES)
        return ERROR_CANCELLED;
    // Serialize only the part that can register a device, across sessions.
    HANDLE guard=CreateMutexW(nullptr,FALSE,L"Global\\NekoMouse.AmyuniSetup.1");
    if(!guard) return ERROR_BUSY;
    auto result=WaitForSingleObject(guard,0);
    DWORD ec=ERROR_BUSY;
    if(result==WAIT_OBJECT_0 || result==WAIT_ABANDONED) {
        ec=install();
        ReleaseMutex(guard);
    }
    CloseHandle(guard);
    return int(ec);
}

void Setup::start() {
    if(child || !canInstall(state)) return;
    state=probe();
    error=0;
    if(state!=DriverState::Missing) return;
    wchar_t self[32768]{};
    auto n=GetModuleFileNameW(nullptr,self,DWORD(std::size(self)));
    if(!n || n>=std::size(self)) {state=DriverState::Failed;error=ERROR_BAD_PATHNAME;return;}
    state=DriverState::Installing;
    SHELLEXECUTEINFOW sh{};
    sh.cbSize=sizeof sh;
    sh.fMask=SEE_MASK_NOCLOSEPROCESS|SEE_MASK_NOASYNC|SEE_MASK_FLAG_NO_UI;
    sh.lpVerb=L"runas";sh.lpFile=self;sh.lpParameters=installArg;sh.nShow=SW_SHOWNORMAL;
    if(!ShellExecuteExW(&sh) || !sh.hProcess) {
        error=GetLastError();
        state=error==ERROR_CANCELLED?DriverState::Cancelled:DriverState::Failed;
    } else child=sh.hProcess;
}
bool Setup::poll(ULONGLONG now,bool allowProbe) {
    if(child) {
        if(WaitForSingleObject(child,0)==WAIT_TIMEOUT) return false;
        DWORD code=0;
        if(!GetExitCodeProcess(child,&code)) code=GetLastError();
        CloseHandle(child);child=nullptr;
        error=code;
        if(code==ERROR_SUCCESS_REBOOT_REQUIRED) state=DriverState::Restart;
        else if(code==ERROR_CANCELLED) state=DriverState::Cancelled;
        else if(code==ERROR_SUCCESS || code==ERROR_ALREADY_EXISTS) {
            state=DriverState::Installed;
            startDeadline=now+15000;
            nextCheck=now;
        } else state=DriverState::Failed;
    }
    if(!allowProbe || now<nextCheck || state==DriverState::Installing || state==DriverState::Restart) return false;
    nextCheck=now+5000;
    auto live=probe();
    if(state==DriverState::Installed && live!=DriverState::Ready && now<startDeadline) {
        nextCheck=now+600;
        return false;
    }
    if(live==DriverState::Missing && (state==DriverState::Cancelled || state==DriverState::Failed))
        return false;
    bool becameReady=live==DriverState::Ready && state!=DriverState::Ready;
    state=live;
    error=0;
    return becameReady;
}
}
