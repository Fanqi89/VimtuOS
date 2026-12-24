// termproc3.h —— 第四十七批「/proc/vimtu/* 只读合成面第三刀（逐行族一：disp<i> / pci<i> / mod<i>）」的单变量反向对照开关
//
// 本批做什么：在 /proc/vimtu/* 只读合成面（零新 ABI 号、零新表、零写路径、无分配、无新增日志）新增 3 个逐行族（按 i 索引，同 proc<i> 先例）：
//   /proc/vimtu/disp<i>  显示模式表第 i 行（i=0..mode_count-1，<=16）：disp i=<n> mode=0x<hex> w=<n> h=<n> bpp=<n>
//   /proc/vimtu/pci<i>   PCI 设备表第 i 行（i=0..pci.count-1，<=32）：pci i=<n> bus=<n> dev=<n> fn=<n> vendor=0x<hex> device=0x<hex> class=<n> subclass=<n> rev=<n>
//   /proc/vimtu/mod<i>   sysstate 模块表第 i 行（i=0..module_count-1）：mod i=<n> name=<name> state=<STATE> health=<UP|DEGRADED|unknown|DOWN>
// 索引语法：前缀 + 纯十进制数字（0..4095）；越界行（解析有效但表里没有）返回 0 字节空文件（同 proc<i> 空槽语义）；
//           非纯数字 / 下标 >4095 -> 交回原路径 -9999 -> VFS 无此文件 -> -2 ENOENT（ring-3 cat 打 `cat: cannot open ...`）。
// 开关（scratch/termproc3_line.py on|off 只改下面这一行；#define TERM_PROC64_CHANNEL3）：
//   1 = 本批 3 个逐行族在（出厂态）：
//       * open('/proc/vimtu/disp<i>' | '/proc/vimtu/pci<i>' | '/proc/vimtu/mod<i>') 由 kernel/syscall64.cpp 的 lx64_proc_open64() 合成，
//         打既有 `[LX64] proc open /proc/vimtu/<name> fd=<n> bytes=<n>`（单文件上限 LX64_PROC_MAX=512 B）；
//       * 内容由 kernel/vimtufiles64.cpp 的 vimtu_disp64 / vimtu_pci64 / vimtu_mod64 渲染。
//   0 = 只撤本批 3 个前缀族：lx64_proc_open64() 不认这 3 个前缀 -> 交回原路径 -9999 -> VFS -2 ENOENT；
//       第四十五/四十六批 11 个单行文件与既有 /proc/vimtu/*（含 proc<i>）一字不动。
// ★ 本批不含任何写路径：不改 VFS / 不写盘 / 不改 fd 表 / 不改任何状态；不新增 ABI 号、不扩表、不动 FD64_PATH_MAX。
#pragma once
#define TERM_PROC64_CHANNEL3 1
