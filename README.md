# NimbusVN

多内核视觉小说引擎：**krkr**（XP3/TJS）、**artemis**（PFS/Artemis）、**onscripter**（NScripter）
共用一套平台壳、依赖与发行物。桌面 / Android / OHOS / iOS / WebAssembly 都从同一棵
CMake 树构建，启动器按游戏目录内容自动识别内核。

| 内核 | 游戏格式 | 目录 | 产物 |
|---|---|---|---|
| **krkr** | XP3 + TJS（KAG） | `engine/krkr` | `krkr` / `libkrkr.so` |
| **artemis** | PFS（`root.pfs`）或解包工程（`system.ini`） | `engine/artemis` | `artemis` / `libartemis.so` |
| **onscripter** | `nscript.dat` + `nsa` / `sar` | `engine/onscripter` | `onscripter` / `libonscripter.so` |

内核细节见 [krkr](engine/krkr/src/README.md)、[artemis](engine/artemis/src/README.md)、
[onscripter](engine/onscripter/README.md) 各自的 README。

## 目录

```
engine/            三个内核 + 共享层
├── common/platform  窗口/输入/音频/文件层（EngineAdapter + sdl3/ohos 后端）
├── common/emote     E-mote 立绘核心
├── krkr/ artemis/ onscripter/
platform/          android / ios / ohos / emscripten 平台壳
Res/               krkr 程序资源
script/            各平台构建脚本
vcpkg/             自定义 ports/triplets
CMakeLists.txt    统合三个内核与平台
```

## 环境

- CMake ≥ 3.28、Ninja、vcpkg（`VCPKG_ROOT`）
- Windows：LLVM-MinGW（`script\build-windows.bat`）或 VS 2022（`*msvc.bat` / `*-32.bat`）
- Android：Android SDK / NDK r28、JDK 17
- WebAssembly：Emscripten SDK（`EMSDK`）
- OHOS：DevEco command-line-tools
- iOS/macOS：Xcode（macOS 可用 CLT）

FFmpeg 固定 6.1.1（`vcpkg/ports/ffmpeg`），只编解码：Windows/Android 把组件合并成
单个 `ffmpeg.dll` / `libffmpeg.so`；Emscripten 不启用。

## 构建

首次克隆先初始化子模块（`engine/krkr/src`、`engine/artemis/src`）：

```bash
git submodule update --init --recursive
```

```bat
script\build-windows.bat          :: 桌面三内核（Release）
script\build-android.bat          :: APK：out/android/app/outputs/apk/release/
script\build-ohos.bat C:\D\command-line-tools full arm64-v8a debug
script\build-emscripten.bat       :: out/emscripten/web/Release/（用法见 platform/emscripten/使用方法.md）
script/build-linux.sh
script/build-macos.sh
script/build-ios.sh simulator Debug
```

只构建单个内核（以 Windows 为例，Linux/macOS 换成同名预设）：

```bat
cmake --preset "Windows Config" -DENGINE_ARTEMIS=OFF -DENGINE_ONSCRIPTER=OFF
cmake --build --preset "Windows Release Build"

cmake --preset "Windows Config OA";   cmake --build --preset "Windows Release Build OA"
cmake --preset "Windows Config ONS";  cmake --build --preset "Windows Release Build ONS"
```

运行示例：

```bat
out\windows\Release\krkr.exe      "D:\Games\SomeGame\data.xp3"  -save-dir=out\s1
out\windows\Release\artemis.exe   "D:\Games\SomeGame\root.pfs"  --save-dir=out\s2
out\windows-ons\Release\onscripter.exe "D:\Games\SomeGame"      --save-dir out\s3
```

三个内核统一支持隔离存档（`-save-dir=` / `--save-dir`），启动器按游戏内容识别
XP3 → PFS → ONS，并可在详情页手动覆盖。

## 测试

- krkr：[engine/krkr/tests/autotest.md](engine/krkr/tests/autotest.md)（`-offscreen` /
  `-frames` / `-dump` 离屏旅程）+ `tests/fuzz`。
- artemis：[engine/artemis/tests/README.md](engine/artemis/tests/README.md)（`OA_*` 环境变量，
  `-DOA_ENABLE_TESTS=ON` 后 `ctest`）。
- onscripter：[engine/onscripter/README.md](engine/onscripter/README.md) 的
  `--ons-frames` / `--ons-offscreen` 等无头参数。

## 许可

GPL-3.0-or-later（`SPDX-License-Identifier: GPL-3.0-or-later`），见 [LICENSE](LICENSE)；
`third_party/` 与 vcpkg 依赖遵循各自原始许可。
