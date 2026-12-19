@echo off
rem Builds QuasarOS.exe with the MSVC command-line tools.
setlocal
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
for /f "usebackq delims=" %%i in (`call "%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSPATH=%%i"
if not defined VSPATH (
  echo Visual Studio C++ build tools not found.
  exit /b 1
)
call "%VSPATH%\VC\Auxiliary\Build\vcvars64.bat" >nul
cd /d "%~dp0"
if not exist build mkdir build
if not exist build\obj mkdir build\obj
rc /nologo /fo build\obj\quasaros.res res\quasaros.rc
if errorlevel 1 exit /b 1
cl /nologo /std:c++20 /utf-8 /EHsc /O2 /Zi /MT /W3 /MP /DUNICODE /D_UNICODE /DNOMINMAX /D_CRT_SECURE_NO_WARNINGS ^
   /Fobuild\obj\ /Fe:build\QuasarOS.exe src\*.cpp build\obj\quasaros.res ^
   /link /SUBSYSTEM:WINDOWS /DEBUG /OPT:REF /OPT:ICF /MANIFEST:EMBED
if errorlevel 1 exit /b 1
rem File manager "Dateien" (Rust)
where cargo >nul 2>nul
if errorlevel 1 (
  echo cargo not found: QuasarFiles.exe was not built.
  exit /b 0
)
cargo build --release --quiet --manifest-path "%~dp0files\Cargo.toml"
if errorlevel 1 exit /b 1
copy /y "%~dp0files\target\release\QuasarFiles.exe" "%~dp0build\QuasarFiles.exe" >nul
exit /b %errorlevel%
