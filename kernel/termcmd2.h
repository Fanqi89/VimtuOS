// termcmd2.h —— 第五十批「terminal64 本体切片 2/4：命令表 · 纯用户态文件/文本组 + 内核侧同名分支退役」的单变量反向对照开关
//
// 本批做什么（terminal64 本体切 4 片；1/4 = 只读系统信息组已在第四十九批落，本批 2/4）：
//   * ring-3 shell（user/shell/main.c）补齐「纯用户态文件/文本组」9 个名字：
//       ver / uname · about · tree · lang（只读）· chmod · chown / chgrp · umask
//     数据面只用既有 ABI（零新 ABI、零新表、零写路径）：Linux uname(63) / chmod(90) / chown(92) /
//     umask(95) / stat(4)、int 0x80 37 cfg_read(op=1 lang_zh)、ABI 50/51/52（dir_open/dir_read/dir_close）、
//     sh_ticks()（自有 ABI 4）。
//   * kernel/terminal64.cpp 的 shell_exec：同名分支退役 4 条（ver/uname · echo · about · tree）——
//     只撤这 4 条 if/else 分支（函数本体保留：共存期兜底，不删）；被既有判据锁住的
//     chmod/chown/chgrp/umask 分支（perm64_test 的 `[TERM] cmd chmod/chown/umask`）不动；
//     clear/cls 与 lang 写留内核（ring-3 无清屏口 / 配置写 = 缺口 #6，本批只做 lang 读）；
//     内核 HELP_EN/HELP_ZH 文本与 ring-3 bi_help 文本一字未改（不顺手改别的；如实登记为共存期边界）。
//
// 开关（scratch/termcmd2_line.py on|off 只改下面这一行；#define TERM_CMD2_64）：
//   1 = 新路（出厂态）：ring-3 shell 有上述 9 个内置命令 + 内核 4 条同名分支退役
//       （内核终端敲 ver/echo/about/tree -> `未找到命令：<name>` + `[TERM] cmd <name> fail`）
//   0 = 旧路（整批回退）：ring-3 shell 不认这 9 个名字（未知名照旧走 /bin 兜底 ->
//       `run: no such program: /<name>`）+ 内核 4 条分支原样回来（`[TERM] cmd <name> ok`）
// ★ 本头被 kernel/terminal64.cpp 与 user/shell/main.c 共用（同一个宏、同一个值 —— 单变量反向对照只改这一行）。
#pragma once
#define TERM_CMD2_64 1
