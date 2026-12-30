@echo off
setlocal
cd /d "%~dp0"
python pack.py --check-driver || exit /b 1
if not defined VSCMD_VER (
  for /f "usebackq tokens=*" %%V in (`"%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSROOT=%%V"
)
if not defined VSCMD_VER call "%VSROOT%\VC\Auxiliary\Build\vcvars64.bat" || exit /b 1
if not exist build mkdir build
cd build
set "FLAGS=/nologo /utf-8 /std:c++20 /EHsc /MT /W4 /WX /DUNICODE /D_UNICODE /permissive-"
set "LIBS=windowsapp.lib gdiplus.lib gdi32.lib user32.lib wtsapi32.lib cfgmgr32.lib"
cl %FLAGS% ..\art.cpp %LIBS% || exit /b 1
art.exe || exit /b 1
rc /nologo /fo resource.res ..\resource.rc || exit /b 1
cl %FLAGS% /O2 /MP /DNDEBUG ..\desktop.cpp ..\plugin.cpp ..\driver.cpp resource.res %LIBS% /link /SUBSYSTEM:WINDOWS /OUT:NekoMouse.exe || exit /b 1
python ..\pack.py || exit /b 1
echo Build and packaging complete.
