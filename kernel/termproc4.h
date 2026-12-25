// termproc4.h —— 第四十八批「/proc/vimtu/* 只读合成面第四刀（逐行族二 / 收束刀：syslog<i> / dmesg<i>）」的单变量反向对照开关
//
// 本批做什么：在 /proc/vimtu/* 只读合成面（零新 ABI 号、零新表、零写路径、无分配、无新增日志）补齐最后 2 个动态环日志逐行族：
//   /proc/vimtu/syslog<i>  sysstate ring log 第 i 行（i=0 最新；i=0..sys64_log_count64()-1，<=64）：
//                          syslog i=<n> lines=<cnt> text=<第 i 行，ASCII 净化（<0x20 或 >=0x7F -> '?'）>
//   /proc/vimtu/dmesg<i>   启动控制台 dmesg 第 i 行（i=0 最旧；i=0..con64_dmesg_count64()-1，动态 <=~979）：
//                          dmesg i=<n> text=<con64_dmesg_text64 行（含时间戳），ASCII 净化>
// 索引语法同前：前缀 + 纯十进制 0..4095；越界行（解析有效但表里没有）返回 0 字节空文件（同 proc<i> 空槽语义）；
//           非纯数字 / 下标 >4095 -> 交回原路径 -9999 -> VFS 无此文件 -> -2 ENOENT。
// ★ 与既有单行摘要不冲突：精确名 `vimtu/syslog` / `vimtu/dmesg`（第四十六批）分派更靠前，且前缀解析要求至少 1 位数字。
// 开关（scratch/termproc4_line.py on|off 只改下面这一行；#define TERM_PROC64_CHANNEL4）：
//   1 = 本批 2 个逐行族在（出厂态）：
//       * open('/proc/vimtu/syslog<i>' | '/proc/vimtu/dmesg<i>') 由 kernel/syscall64.cpp 的 lx64_proc_open64() 合成，
//         打既有 `[LX64] proc open /proc/vimtu/<name> fd=<n> bytes=<n>`（单文件上限 LX64_PROC_MAX=512 B）；
//       * 内容由 kernel/vimtufiles64.cpp 的 vimtu_syslogline64 / vimtu_dmesgline64 渲染。
//   0 = 只撤本批 2 个前缀族：lx64_proc_open64() 不认这 2 个前缀 -> 交回原路径 -9999 -> VFS -2 ENOENT；
//       第四十五/四十六/四十七批文件与既有 /proc/vimtu/*（含 proc<i>、精确 syslog/dmesg）一字不动。
// ★ 本批不含任何写路径：不改 VFS / 不写盘 / 不改 fd 表 / 不改任何状态；不新增 ABI 号、不扩表、不动 FD64_PATH_MAX。
// ★ 本批为 /proc/vimtu/* 只读合成面收束刀：落完后该面封版（单行 11 件 + 逐行族 5/5），不再新增名字/前缀。
#pragma once
#define TERM_PROC64_CHANNEL4 1
