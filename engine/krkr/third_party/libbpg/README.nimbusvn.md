libbpg 0.9.8 解码器子集，直接随 krkr 仓库提供，不再在配置阶段联网下载。

上游来源：https://bellard.org/bpg/libbpg-0.9.8.tar.gz
（SHA512：2d5f7a035033d8b969c2765a4f1368e1a2c8c5ace12aec5d449ca5cc4ef5eb89431a75f2d6d03fd7117b548801b5554503411f499f497da69ff33ca6e714553d）。

只保留了便携 C 解码器需要的文件：`config.h`、`libbpg.c`、`libbpg.h`、
`libavcodec/`、`libavutil/`，以及上游 `README`、`VERSION.txt`、`ChangeLog`。
未包含编码器、x265、JCTVC、汇编和文档示例。上游 `README` 保留原有
许可证说明：BPG 相关部分为 BSD，捆绑的 FFmpeg 部分为 LGPL。

`CMakeLists.txt` 在配置阶段把上述源码复制到构建目录的 `private/` 下，并将
`av_`/`avcodec_`/`avpriv_`/`ff_` 标识符统一加 `krkr_bpg_` 前缀，避免与
主程序的新版 FFmpeg 发生符号冲突；仅 `libbpg.h` 对外暴露。

`tests/coexistence.cpp` 是集成探测程序：与 `krkr_bpg` 及主程序新版
`libavcodec`/`libavutil` 共同链接后运行 `coexistence image.bpg output.rgba`，
校验两套 FFmpeg 共存时的解码输出。
