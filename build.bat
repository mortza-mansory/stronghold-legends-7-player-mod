@echo off
setlocal
cd /d "%~dp0"

rem Go tools: injector must be 32-bit because it loads the DLL into the
rem 32-bit game process. The map tool is built 32-bit for consistency.
set GOOS=windows
set GOARCH=386
set CGO_ENABLED=0

pushd source
go build -trimpath -ldflags="-s -w" -o ..\inject.exe .\cmd\inject
if errorlevel 1 exit /b %errorlevel%

go build -trimpath -ldflags="-s -w" -o ..\maptool.exe .\cmd\maptool
if errorlevel 1 exit /b %errorlevel%
popd

rem Injected DLL: requires MinGW/TDM GCC with 32-bit support.
gcc -m32 -O2 -Wall -Wextra -Werror -shared -o shl6.dll source\shl6.c -luser32 -lgdi32 -lkernel32
if errorlevel 1 exit /b %errorlevel%

echo Built inject.exe, maptool.exe, and shl6.dll
endlocal
