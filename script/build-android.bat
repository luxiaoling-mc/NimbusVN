@echo off
setlocal
cd /d "%~dp0.."

cd platform\android

echo [1/1] Building Release APK (krkr + artemis + onscripter)...
call gradlew.bat assembleRelease
if errorlevel 1 exit /b 1
echo[
echo APK: ..\..\out\android\app\outputs\apk\release\NimbusVN_v0.1.0.apk
