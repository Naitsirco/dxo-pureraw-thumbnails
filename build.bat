@echo off
setlocal
echo Building DxO DNG Codec v1.3.0...

if not exist build mkdir build

set "WINDRES=windres"
set "CXX=g++"

if exist "D:\DevTools\mingw64\bin\g++.exe" (
    set "WINDRES=D:\DevTools\mingw64\bin\windres.exe"
    set "CXX=D:\DevTools\mingw64\bin\g++.exe"
)

set "PE_SEC=-Wl,--strip-debug -Wl,--dynamicbase -Wl,--nxcompat -Wl,--high-entropy-va"

echo [1/3] Compiling DxODNGCodec.dll...
"%WINDRES%" -I res res\dll.rc -O coff -o build\dll_res.o || goto :err
"%CXX%" -std=c++17 -O2 -fno-exceptions -fno-rtti -nostdlib++ -shared %PE_SEC% -o build\DxODNGCodec.dll src\DxODNGCodec.cpp src\DxODNGCodec.def build\dll_res.o -lole32 -loleaut32 -lwindowscodecs -lshlwapi -lshell32 -lgdi32 -ladvapi32 -luuid || goto :err

echo [2/3] Packaging DxODNGCodec.cab with Microsoft MakeCab...
makecab.exe /D CompressionType=LZX /D CompressionMemory=21 build\DxODNGCodec.dll build\DxODNGCodec.cab >nul || goto :err

echo [3/3] Compiling DxO_DNG_Codec_Setup.exe...
"%WINDRES%" -I res -I build res\setup.rc -O coff -o build\setup_res.o || goto :err
"%CXX%" -std=c++17 -O2 -fno-exceptions -fno-rtti -nostdlib++ -specs=res/no-default-manifest.spec -mwindows -municode %PE_SEC% -Wl,--tsaware -o build\DxO_DNG_Codec_Setup.exe src\Setup.cpp build\setup_res.o -lsetupapi -lole32 -lshell32 -lshlwapi -lcomctl32 -lgdi32 -ladvapi32 -luuid || goto :err

echo.
echo Build completed successfully! Output: build\DxO_DNG_Codec_Setup.exe
exit /b 0

:err
echo.
echo Build FAILED. Make sure MinGW-w64 (g++ and windres) is installed.
exit /b 1
