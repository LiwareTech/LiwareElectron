# ArduinoUZlib (vendored) — 本工程的补丁说明

- 上游: https://github.com/tignioj/ArduinoUZlib
- 版本: library.properties 标称 0.0.1
- 拉取点: `main` 分支 commit `20aff95cd80c141f80bdbf66895409a0046d2c2f` (2022-12-13)
- 解压内核: uzlib (Joergen Ibsen / Paul Sokolovsky, zlib license)，
  `adler32.c / crc32.c / defl_static.c / genlz77.c / tinfgzip.c / tinflate.c /
   tinfzlib.c / uzlib.h` 等文件一字未改。

## 修改的文件

只有 `src/ArduinoUZlib.cpp`（以及 `src/ArduinoUZlib.h` 里加注释），
解决"ESP32 上库内部 `exit(1)`"这个致命问题：

1. 错误路径不再 `printf + exit(1)`，改为返回负数错误码
   （`TINF_DATA_ERROR` / `TINF_CHKSUM_ERROR`）；
2. 任何失败都 `free()` 已分配的输出缓冲，`dest = NULL`、`out_size = 0`；
3. 成功时在输出末尾补 `'\0'`（缓冲本来多分配 1 字节）；
4. 去掉 `printf`，日志交给调用方（`Weather.h` 用 Serial 打）；
5. gzip 尾部 ISIZE 加 64KB 上限，避免坏数据触发超大 `malloc`。

## 为什么必须补这一刀

上游实现里，`in_size < 4`、`malloc` 失败、gzip 头解析失败、解压失败
都会走 `exit_error()` → `exit(1)`。在 ESP32 Arduino 上 `exit()` 不是
"优雅退出"，而是 abort / 重启；一次损坏的天气响应就能让设备重启。
本项目要求"网络/解析失败只影响天气显示"，所以错误必须能返回给调用方。

## 升级上游时

重新拉取上游后，把以上 5 点按 `[PATCH]` 标记重新应用一遍
（`src/ArduinoUZlib.cpp` 顶部有完整说明）。
