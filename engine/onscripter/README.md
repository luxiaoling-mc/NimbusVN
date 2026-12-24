# onscripter（NScripter 内核）

NimbusVN 的 ONScripter 内核：`nscript.dat` / `nscript.___` 脚本，`*.nsa` / `arc.nsa` /
`*.sar` 封包，外加散装 PNG/BMP/JPG 与 `default.ttf` 等资源。
源基线 ONScripter（原始版权头保留在 `src/ons/`），窗口与输入输出走共享平台层。

## 结构

```
src/
├── core/    Bitmap（CPU RGBA8）、Renderer（宿主 2D/流纹理）、InputSystem、Clock
├── media/   FreeType 字体、libpng/libjpeg 图像、FFmpeg 音频混音与影片
├── ons/     ONScripter 引擎逻辑（脚本解析、命令、图层/特效）
└── host/    ons_main.cpp（参数解析 + 测试宿主）、ons_snapshot.cpp（PNG dump）
```

送显：软件合成到 `Bitmap screen` → `Renderer::present` 上传 streaming texture →
宿主 2D 渲染器呈现。音频：FFmpeg 解码 → 环形缓冲 → 自研混音（BGM/SE/Voice/Movie）
→ 共享平台音频输出。视频：软解 RGBA 帧贴到 screen，音轨走 Movie 总线。
存档格式与 ONScripter 兼容，不额外加密。

## 构建与运行

```bat
:: 三个内核一起
script\build-windows.bat

:: 只构建 onscripter（Linux / macOS 为 "Linux Config ONS" / "macOS Config ONS"）
cmake --preset "Windows Config ONS"
cmake --build --preset "Windows Release Build ONS"

:: 运行
out\windows-ons\Release\onscripter.exe "D:/Games/SomeGame" --save-dir out\ons_save
```

第一参数是游戏目录（与 krkr / artemis 一致）：宿主 `chdir` 进去并把 `.` 作为
archive path；`chdir` 失败时退回“绝对路径 + 结尾斜杠”，路径含 `:`（Windows 盘符）
直接报错退出。脚本、封包与字体都由引擎在游戏目录里自行探测，所以没有“启动文件名”参数。

依赖（vcpkg）：SDL3（仅核心）、FreeType、libpng、libjpeg-turbo、BZip2；
FFmpeg 可选（缺失时音频/视频后端关闭，configure 打 warning）。

## 平台

- **Android**：`ENGINE_ONSCRIPTER=ON` 时生成 `libonscripter.so`，由
  `platform/android/app/java/org/nimbusvn/ONSActivity.java` 启动
  （`getLibraries()` 返回 `SDL3` + `onscripter`）。界面固定 `sensorLandscape`。
- **WebAssembly**：输出 `out/emscripten/web/<Config>/engines/onscripter/index.{js,wasm}`，
  由 `platform/emscripten/index.html` 统一启动器按需加载。
- 触摸手势由共享 `PlatformHost` 统一翻译：单指轻点=左键，双指轻点=右键，
  双指上下滑=滚轮，三指轻点=右键，长按后拖动=按住左键拖动。
- 版本号来自根 `CMakeLists.txt` 的 `NIMBUSVN_VERSION`，`onscripter --version` 输出
  `NimbusVN <版本> - ONScripter <上游版本>`，与 APK `versionName` 一致。

## 测试参数

```
--ons-frames N            渲染 N 帧后退出
--ons-offscreen           不创建窗口/渲染器，只做 CPU 合成
--ons-dump-frame PATH     保存当前画面 PNG
--ons-dump-at N           指定 dump 帧号（默认最后一帧）
--ons-auto-click MS       定时注入左键
--ons-auto-click-until N  到第 N 帧停止自动点击
--ons-click X,Y           注入点击的逻辑坐标
--ons-click-at N X,Y      第 N 帧后注入一次左键
--ons-right-click-at N    第 N 帧后注入右键（打开 rmenu）
--ons-key-at N KEY        第 N 帧后注入按键（enter/space/esc/up/down/a/s/l/f…）
--ons-start-label NAME    执行完 *define 后从 *NAME 开始
--ons-encoding MODE       auto|gbk|sjis|utf8
--ons-audio-dump PATH     混音输出 WAV（诊断）
--ons-movie-test FILE     单独解码影片后退出
--ons-text-test PATH      用 FreeType 渲染 GBK 样张并退出
<game-dir>                游戏目录（第一参数）
--font FILE               覆盖字体
--save-dir PATH           覆盖存档目录（不存在会自动创建）
```

300 帧冒烟：

```bat
out\windows-ons\Release\onscripter.exe "D:/Games/SomeGame" --ons-frames 300 --ons-offscreen
```

长跑/存档回归脚本在 `tests/`（`run_stability.py`、`run_save_test.py`）。

## 许可

GPL-3.0-or-later（`SPDX-License-Identifier: GPL-3.0-or-later`），见 `COPYING`。
