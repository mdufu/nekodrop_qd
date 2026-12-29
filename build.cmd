@echo off
setlocal
cd /d "%~dp0"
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
cl %FLAGS% /O2 /MP /DNDEBUG ..\desktop.cpp ..\plugin.cpp resource.res %LIBS% /link /SUBSYSTEM:WINDOWS /OUT:NekoMouse.exe || exit /b 1
cl %FLAGS% /O2 ..\display_check.cpp %LIBS% || exit /b 1
cl %FLAGS% /O2 /MP /c ..\test_reports.cpp ..\test_engine.cpp ..\test_layout.cpp ..\test_taskbar.cpp ..\test_motion.cpp ..\test_manual.cpp ..\test_ipc.cpp ..\test_hid.cpp ..\test_minimal.cpp ..\test_keyboard.cpp ..\probe.cpp || exit /b 1
for %%T in (test_reports test_engine test_layout test_taskbar test_motion test_manual test_ipc test_hid test_minimal test_keyboard probe) do (
    link /nologo %%T.obj %LIBS% /out:%%T.exe || exit /b 1
)
test_reports.exe || exit /b 1
test_keyboard.exe || exit /b 1
test_minimal.exe || exit /b 1
test_hid.exe || exit /b 1
test_layout.exe || exit /b 1
test_taskbar.exe || exit /b 1
test_motion.exe || exit /b 1
display_check.exe --offline || exit /b 1
test_manual.exe || exit /b 1
test_ipc.exe || exit /b 1
test_engine.exe || exit /b 1
python ..\test_plugin.py NekoMouse.exe || exit /b 1
python ..\pack.py || exit /b 1
echo Build and tests passed. Run build\probe.exe for an optional non-advertising hardware test.
