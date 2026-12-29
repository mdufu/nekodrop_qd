#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shlobj.h>
#include <winrt/base.h>
#include <memory>
#include <string>
#include <string_view>

#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "uuid.lib")

// Call on the UI's COM-initialized STA. Reading never creates a directory or a link.
namespace nm::startup {
namespace detail {
enum class Action { Query, Enable, Disable };
inline constexpr wchar_t arguments[]=L"--background";
inline constexpr wchar_t marker[]=L"NekoMouse · 蓝牙鼠标 (local.nekomouse)";

inline DWORD run(Action action) noexcept {
    try {
        wchar_t exe[MAX_PATH]{};
        const DWORD n=GetModuleFileNameW(nullptr,exe,MAX_PATH);
        if (!n) return GetLastError();
        if (n>=MAX_PATH) return ERROR_FILENAME_EXCED_RANGE;
        const auto slash=std::wstring_view(exe).find_last_of(L'\\');
        if (slash==std::wstring_view::npos || _wcsicmp(exe+slash+1,L"NekoMouse.exe"))
            return ERROR_BAD_PATHNAME;

        PWSTR folder=nullptr;
        const HRESULT hr=SHGetKnownFolderPath(FOLDERID_Startup,KF_FLAG_DEFAULT,nullptr,&folder);
        std::unique_ptr<wchar_t,decltype(&CoTaskMemFree)> holder(folder,&CoTaskMemFree);
        winrt::check_hresult(hr);
        const std::wstring path=std::wstring(folder)+L"\\NekoMouse.lnk";
        if (path.size()>=MAX_PATH) return ERROR_FILENAME_EXCED_RANGE;
        winrt::com_ptr<IShellLinkW> link;
        winrt::check_hresult(CoCreateInstance(CLSID_ShellLink,nullptr,CLSCTX_INPROC_SERVER,
                                              IID_PPV_ARGS(link.put())));
        auto file=link.as<IPersistFile>();
        winrt::file_handle existing(CreateFileW(path.c_str(),GENERIC_READ,FILE_SHARE_READ,
            nullptr,OPEN_EXISTING,FILE_FLAG_OPEN_REPARSE_POINT,nullptr));
        if (!existing) {
            DWORD error=GetLastError();
            if (error!=ERROR_FILE_NOT_FOUND) return error;
            if (action==Action::Query) return ERROR_FILE_NOT_FOUND;
            if (action==Action::Disable) return ERROR_SUCCESS;
            winrt::check_hresult(link->SetPath(exe));
            winrt::check_hresult(link->SetArguments(arguments));
            winrt::check_hresult(link->SetDescription(marker));
            winrt::check_hresult(link->SetWorkingDirectory(std::wstring(exe,slash+1).c_str()));
            // Publish without replacing any shortcut that appeared while saving.
            wchar_t tmp[MAX_PATH]{};
            if (!GetTempFileNameW(folder,L"NKM",0,tmp)) return GetLastError();
            const HRESULT saved=file->Save(tmp,FALSE);
            if (SUCCEEDED(saved) && MoveFileW(tmp,path.c_str())) return ERROR_SUCCESS;
            error=GetLastError();
            DeleteFileW(tmp);
            winrt::check_hresult(saved);
            return error;
        }

        BY_HANDLE_FILE_INFORMATION before{};
        if (!GetFileInformationByHandle(existing.get(),&before)) return GetLastError();
        if ((before.dwFileAttributes&(FILE_ATTRIBUTE_DIRECTORY|FILE_ATTRIBUTE_REPARSE_POINT)) ||
            before.nNumberOfLinks!=1) return ERROR_ALREADY_EXISTS;
        // Never Resolve(): a stale or unrelated shortcut must not be retargeted.
        wchar_t target[MAX_PATH]{}, description[MAX_PATH]{}, args[32768]{};
        if (file->Load(path.c_str(),STGM_READ|STGM_SHARE_DENY_WRITE)!=S_OK ||
            link->GetPath(target,MAX_PATH,nullptr,SLGP_RAWPATH)!=S_OK ||
            link->GetDescription(description,MAX_PATH)!=S_OK ||
            link->GetArguments(args,32768)!=S_OK ||
            _wcsicmp(target,exe) || wcscmp(description,marker) || wcscmp(args,arguments))
            return ERROR_ALREADY_EXISTS;
        if (action!=Action::Disable) return ERROR_SUCCESS;

        // Reopen with delete permission and verify identity before deleting by handle.
        file=nullptr;
        link=nullptr;
        existing.close();
        winrt::file_handle current(CreateFileW(path.c_str(),DELETE|FILE_READ_ATTRIBUTES,
            FILE_SHARE_READ,nullptr,OPEN_EXISTING,FILE_FLAG_OPEN_REPARSE_POINT,nullptr));
        if (!current) return GetLastError();
        BY_HANDLE_FILE_INFORMATION now{};
        if (!GetFileInformationByHandle(current.get(),&now)) return GetLastError();
        if (now.dwVolumeSerialNumber!=before.dwVolumeSerialNumber ||
            now.nFileIndexHigh!=before.nFileIndexHigh || now.nFileIndexLow!=before.nFileIndexLow ||
            now.nNumberOfLinks!=1 || (now.dwFileAttributes&FILE_ATTRIBUTE_REPARSE_POINT) ||
            CompareFileTime(&now.ftLastWriteTime,&before.ftLastWriteTime)!=0)
            return ERROR_ALREADY_EXISTS;
        FILE_DISPOSITION_INFO disposition{TRUE};
        if (!SetFileInformationByHandle(current.get(),FileDispositionInfo,&disposition,sizeof(disposition)))
            return GetLastError();
        return ERROR_SUCCESS;
    } catch (winrt::hresult_error const& e) {
        const HRESULT code=e.code().value;
        return HRESULT_FACILITY(code)==FACILITY_WIN32 ? DWORD(HRESULT_CODE(code)) : DWORD(code);
    } catch (...) { return ERROR_OUTOFMEMORY; }
}
} // namespace detail

inline bool enabled() { return detail::run(detail::Action::Query)==ERROR_SUCCESS; }
inline DWORD set(bool on) { return detail::run(on?detail::Action::Enable:detail::Action::Disable); }
} // namespace nm::startup
