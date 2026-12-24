@echo off
setlocal
cd /d "%~dp0.."

echo [1/2] Configuring CMake for Emscripten (krkr + artemis + onscripter)...
cmake --preset="Emscripten Config" -DUSE_FFMPEG=OFF -DUSE_RENDER_VK=OFF
if errorlevel 1 exit /b 1
echo[

echo [2/2] Building Release version...
cmake --build --preset="Emscripten Release Build"
if errorlevel 1 exit /b 1
echo[
echo Outputs:
echo   out\emscripten\web\Release\index.html             (unified Web launcher)
echo   out\emscripten\web\Release\engines\krkr\      (krkr wasm module, Res\ preloaded)
echo   out\emscripten\web\Release\engines\artemis\   (artemis wasm module)
echo   out\emscripten\web\Release\engines\onscripter\    (onscripter wasm module)
echo[
echo Notes:
echo   * All three engine modules are loaded on demand by web\Release\index.html.
echo   * COOP/COEP headers are required for pthreads:
echo       python platform\emscripten\serve.py out\emscripten\web\Release 8080
echo       python platform\emscripten\wasm_server.py 5500 out\emscripten\web\Release
