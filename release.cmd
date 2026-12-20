@echo off
rem Builds the release package: build\release\QuasarOS-Windows-x64.zip and SHA256SUMS.txt.
rem Release binaries carry no debug info and no local file paths.
setlocal
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
for /f "usebackq delims=" %%i in (`call "%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSPATH=%%i"
if not defined VSPATH (
  echo Visual Studio C++ build tools not found.
  exit /b 1
)
call "%VSPATH%\VC\Auxiliary\Build\vcvars64.bat" >nul
cd /d "%~dp0"
set "ROOT=%~dp0"
set "ROOT=%ROOT:~0,-1%"
if exist build\release rmdir /s /q build\release
mkdir build\release\QuasarOS
if not exist build\objr mkdir build\objr
rc /nologo /fo build\objr\quasaros.res res\quasaros.rc || exit /b 1
cl /nologo /std:c++20 /utf-8 /EHsc /O2 /MT /W3 /MP /DUNICODE /D_UNICODE /DNOMINMAX /D_CRT_SECURE_NO_WARNINGS /GL ^
   /Fobuild\objr\ /Fe:build\release\QuasarOS\QuasarOS.exe src\*.cpp build\objr\quasaros.res ^
   /link /SUBSYSTEM:WINDOWS /OPT:REF /OPT:ICF /LTCG /MANIFEST:EMBED || exit /b 1
set "CARGO_TARGET_DIR=%ROOT%\build\rtarget"
set "RUSTFLAGS=--remap-path-prefix=%USERPROFILE%\.cargo=cargo --remap-path-prefix=%USERPROFILE%\.rustup=rustup --remap-path-prefix=%ROOT%\files=files -C target-feature=+crt-static"
cargo build --release --quiet --manifest-path files\Cargo.toml || exit /b 1
copy /y build\rtarget\release\QuasarFiles.exe build\release\QuasarOS\QuasarFiles.exe >nul
copy /y LICENSE build\release\QuasarOS\LICENSE.txt >nul
copy /y res\LIESMICH.txt build\release\QuasarOS\LIESMICH.txt >nul
if not exist build\release\QuasarOS\voice mkdir build\release\QuasarOS\voice
copy /y res\voice\quasar_tts.py build\release\QuasarOS\voice\quasar_tts.py >nul
copy /y res\voice\setup-voice.ps1 build\release\QuasarOS\voice\setup-voice.ps1 >nul
copy /y res\voice\setup-ai.ps1 build\release\QuasarOS\voice\setup-ai.ps1 >nul
powershell -NoProfile -Command "Compress-Archive -Path 'build\release\QuasarOS' -DestinationPath 'build\release\QuasarOS-Windows-x64.zip' -Force; $h = (Get-FileHash 'build\release\QuasarOS-Windows-x64.zip' -Algorithm SHA256).Hash.ToLower(); Set-Content -Path 'build\release\SHA256SUMS.txt' -Value ($h + '  QuasarOS-Windows-x64.zip') -Encoding ascii; $h"
echo RELEASE OK
