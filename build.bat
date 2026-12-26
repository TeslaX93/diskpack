@echo off
rem Builds DiskPack.exe (32-bit, Windows 95+) and DiskPack64.exe (64-bit, Windows XP x64+)
rem Needs Visual Studio 2017 or later with the C++ x86/x64 component
setlocal
cd /d "%~dp0"
set "VSW=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
for /f "usebackq delims=" %%i in (`"%VSW%" -latest -products * -property installationPath`) do set "VS=%%i"
if not exist obj\x86 mkdir obj\x86
if not exist obj\x64 mkdir obj\x64
set "CF=/nologo /c /utf-8 /W3 /wd4996 /O1 /Oi- /GS- /Gs999999 /Zl /D NOCRT"
set "LF=/nologo /entry:entry /nodefaultlib /manifest:no /opt:ref /opt:icf /incremental:no"
set "LIBS=kernel32.lib user32.lib shell32.lib comctl32.lib ole32.lib"
call :x86 || exit /b 1
call :x64 || exit /b 1
echo OK: DiskPack.exe, DiskPack64.exe
exit /b 0

:x86
setlocal
call "%VS%\VC\Auxiliary\Build\vcvars32.bat" >nul || exit /b 1
rc /nologo /fo obj\x86\diskpack.res src\diskpack.rc || exit /b 1
cl %CF% /arch:IA32 /D WINVER=0x0400 /D _WIN32_WINNT=0x0400 /D _WIN32_IE=0x0400 /Foobj\x86\ src\main.c src\pack.c || exit /b 1
rem libcmt only for the 64-bit arithmetic helpers (no CRT startup)
link %LF% /machine:x86 /out:DiskPack.exe /subsystem:windows /dynamicbase:no /safeseh:no obj\x86\main.obj obj\x86\pack.obj obj\x86\diskpack.res %LIBS% libcmt.lib || exit /b 1
rem New linkers refuse the version 4.0 that Windows 95 requires - patch the PE header
powershell -NoProfile -ExecutionPolicy Bypass -File patch40.ps1 DiskPack.exe || exit /b 1
exit /b 0

:x64
setlocal
call "%VS%\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1
rc /nologo /fo obj\x64\diskpack.res src\diskpack.rc || exit /b 1
cl %CF% /D WINVER=0x0502 /D _WIN32_WINNT=0x0502 /Foobj\x64\ src\main.c src\pack.c || exit /b 1
link %LF% /machine:x64 /out:DiskPack64.exe /subsystem:windows,5.02 obj\x64\main.obj obj\x64\pack.obj obj\x64\diskpack.res %LIBS% || exit /b 1
exit /b 0
