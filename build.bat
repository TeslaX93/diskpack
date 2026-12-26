@echo off
rem Builds DiskPack.exe (Visual Studio 2017 or later, C++ x86 component)
setlocal
cd /d "%~dp0"
set "VSW=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
for /f "usebackq delims=" %%i in (`"%VSW%" -latest -products * -property installationPath`) do set "VS=%%i"
call "%VS%\VC\Auxiliary\Build\vcvars32.bat" >nul || exit /b 1
if not exist obj mkdir obj
rc /nologo /fo obj\diskpack.res src\diskpack.rc || exit /b 1
cl /nologo /c /utf-8 /W3 /O1 /Oi- /GS- /Gs999999 /arch:IA32 /Zl /D NOCRT /D WINVER=0x0400 /D _WIN32_WINNT=0x0400 /D _WIN32_IE=0x0400 /Foobj\ src\main.c src\pack.c || exit /b 1
rem libcmt only for the 64-bit arithmetic helpers (no CRT startup)
link /nologo /out:DiskPack.exe /entry:entry /subsystem:windows /machine:x86 /nodefaultlib /manifest:no /dynamicbase:no /safeseh:no /opt:ref /opt:icf /incremental:no obj\main.obj obj\pack.obj obj\diskpack.res kernel32.lib user32.lib shell32.lib comctl32.lib ole32.lib libcmt.lib || exit /b 1
rem New linkers refuse the version 4.0 that Windows 95 requires - patch the PE header
powershell -NoProfile -ExecutionPolicy Bypass -File patch40.ps1 DiskPack.exe || exit /b 1
echo OK: DiskPack.exe
