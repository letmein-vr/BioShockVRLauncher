@echo off
rem Builds "dist\BioShock VR.exe". Needs Visual Studio with the C++ desktop workload, and BioShock Remastered in your
rem Steam library: the artwork is made from Steam's local copy the first time.
setlocal
cd /d "%~dp0"
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
for /f "usebackq delims=" %%I in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSDIR=%%I"
if not defined VSDIR echo Visual Studio with the C++ tools was not found.& exit /b 1
call "%VSDIR%\Common7\Tools\VsDevCmd.bat" -arch=x64 -host_arch=x64 >nul
if not exist assets\background.png powershell -NoProfile -ExecutionPolicy Bypass -File tools\make_assets.ps1 || exit /b 1
cmake -S . -B build -A x64 || exit /b 1
cmake --build build --config Release -- -m || exit /b 1
if not exist dist mkdir dist
copy /y "build\Release\BioShock VR.exe" dist\ >nul || exit /b 1
echo Built: %~dp0dist\BioShock VR.exe
