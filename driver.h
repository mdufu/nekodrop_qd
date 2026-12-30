#pragma once
#include "ipc.h"

namespace nm::driver {
inline constexpr wchar_t installArg[]=L"--install-amyuni";
DriverState probe();
int installer();
class Setup {
    HANDLE child{};
    ULONGLONG nextCheck=0, startDeadline=0;
    DriverState state=DriverState::Unknown;
    DWORD error=0;
public:
    Setup()=default;
    Setup(const Setup&)=delete;
    Setup& operator=(const Setup&)=delete;
    ~Setup(){if(child) CloseHandle(child);}
    DriverState status() const {return state;}
    DWORD failure() const {return error;}
    void start();
    bool poll(ULONGLONG now,bool allowProbe);
};
}
