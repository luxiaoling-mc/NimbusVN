# artemis（Artemis 系内核）

NimbusVN 的 Artemis 内核：直接运行 PFS 资源包（`root.pfs`）或解包后的工程目录
（含 `system.ini`）。场景树、脚本、渲染、媒体解码都在 `core/` 内实现；
窗口、输入、音频与存档路径由仓库共享平台层统一提供。

## 目录结构

```
core/       引擎内核
├── runtime/  运行时：App、场景树、Lua 脚本、存档、IET/UI 事件
├── render/   图层/字体/文本，宿主 2D 与 GLES 后端
├── media/    图片/音频/视频解码与解码池
├── fs/       PFS 包与虚拟文件系统
└── util/     sha1 / charset / binary_stream
environ/    平台壳：android/ 启动 Activity、ohos/ NAPI runner
             （SDL 宿主适配在 core/runtime/runtime.cpp 的 App）
third_party/ 随仓库提供的 Lua 5.1.5
```

## 与仓库其它部分的关系

- `engine/common/platform` — 窗口/事件/音频/文件层/原生对话框（`nimbus::platform`），
  以 `#include "platform/..."` 引用；平台差异都在该层的 `sdl3/`、`win/`、`unix/`、
  `wasm/`、`android/`、`ohos/` 后端里。
- `engine/common/emote` — E-mote 立绘核心（`nimbus::emote`），以 `#include "emote/..."` 引用。
- 目标名 `artemis`（静态库 `libartemis`）；Android/OHOS 产出 `libartemis.so`。
- 构建与运行见仓库根 [README.md](../../../README.md)；测试见
  [tests/README.md](../tests/README.md)，命令行工具见 [tools/README.md](../tools/README.md)。

## 依赖

- SDL3：窗口/输入/音频/渲染
- Lua 5.1.5：脚本语言（vendored 源码）
- zlib：压缩
- libpng / libjpeg-turbo：图片解码
- libvorbis / libtheora：音频/视频解码
- FFmpeg：视频解码（可选，缺失时自动关闭）
- freetype：字体渲染

## 主要宏

- `OA_HAVE_FFMPEG`：启用 FFmpeg 视频后端
- `OA_*` 运行期默认值（存档根、项目 platform、渲染后端、worker 策略）由
  `engine/common/platform` 对应后端提供，`core/runtime` 不按平台宏分支

## 许可

GPL-3.0-or-later（`SPDX-License-Identifier: GPL-3.0-or-later`），详见 `LICENSE`。
代码不含任何游戏资产。
