@echo off
setlocal
cd /d "%~dp0.."

echo [1/2] Configuring CMake...
cmake --preset="Windows Config MSVC"
if errorlevel 1 exit /b 1
echo[

echo [2/2] Building Release version...
cmake --build --preset="Windows Release Build MSVC"
if errorlevel 1 exit /b 1
echo[
