# krkr（Kirikiri SDL3 内核）

NimbusVN 的 XP3/TJS 内核：读取 `.xp3` 资源包，运行 TJS2 脚本（KAG 剧情系统）。
窗口、输入、音频、文件层与 E-mote 立绘都由仓库共享层提供，本目录只放引擎自身实现。

## 目录结构

```
core/       引擎核心
├── archive/  XP3/文本流等资源包
├── main/     窗体、事件循环、线程
├── media/    font / image / movie / sound
├── msg/      调试与提示信息
├── render/   渲染（软件 / OpenGL / Vulkan 后端）
├── script/   TJS2 原生绑定
└── utils/    工具包
environ/     平台差异代码（windows/linux/android/ohos/apple/sdl3）
plugins/     扩展插件（含 autotest 模块、sqlite3 XP3 VFS 等）
tjs2/        TJS2 语言内核
third_party/ 随仓库提供的 libbpg 解码器
tests/       离屏 AutoTest 宿主与 TJS harness
cmake/       源码清单与目标接线
```

## 与仓库其它部分的关系

- `engine/common/platform` — 窗口/事件/音频/文件层/原生对话框（`nimbus::platform`，
  SDL3 与 OHOS 两套后端），内核通过 `EngineAdapter` 接入。
- `engine/common/emote` — E-mote 立绘核心（`nimbus::emote`，PSB 解析/物理/姿态求值）。
- 目标名 `krkr`；Android/OHOS 产出 `libkrkr.so`，桌面与 WASM 由根 `CMakeLists.txt` 统一接线。
- 构建、运行参数与平台打包见仓库根 [README.md](../../../README.md)；
  离屏自动化测试见 [tests/autotest.md](../tests/autotest.md)。

## 依赖

- oniguruma：TJS2 正则
- zlib / bzip2：压缩
- libpng / libwebp / libjpeg-turbo：图片解码
- freetype：字体渲染
- FFmpeg：音视频解码
- libvorbis / opusfile：音频解码
- plutovg：2D 矢量绘制
- SDL3 / SDL3_ttf / glad：跨平台核心

版本策略：API 稳定的库取最新版，API 变动大的库取兼容的最高版本。

## 主要宏

- `_KRKR_USE_FFMPEG`：启用 FFmpeg 视频解码
- `_KRKR_USE_OPENGL` / `_KRKR_USE_VULKAN`：图形后端是否参与编译
- `_KRKR_ANDROID` / `_KRKR_LINUX` / `_KRKR_WINDOWS` / `_KRKR_MACOS` / `_KRKR_IOS` /
  `_KRKR_OHOS` / `_KRKR_EMSCRIPTEN`：目标平台
- `_KRKR_GL` / `_KRKR_GLES`：桌面 GL 与 GLES
- `_KRKR_AUTOTEST`：离屏测试宿主（由根 CMake 的 `ENABLE_AUTOTEST` 控制）

## 许可

GPL-3.0-or-later（`SPDX-License-Identifier: GPL-3.0-or-later`），详见 `LICENSE`。
