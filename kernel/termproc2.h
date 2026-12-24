// termproc2.h —— 第四十六批「/proc/vimtu/* 只读合成面第二刀（单行状态汇总族）」的单变量反向对照开关
//
// 本批做什么：在 /proc/vimtu/* 只读合成面（零新 ABI 号、零新表、零写路径、无分配、无新增日志）新增 7 个单行文件：
//   /proc/vimtu/session 会话策略/应用/打开数/清理计数（session64_* 纯 getter）
//   /proc/vimtu/update  升级标记状态摘要（update64_version64/applied64/路径常量 + store64 载体）
//   /proc/vimtu/preload 预加载统计（preload64_stats64() 纯 POD 指针）
//   /proc/vimtu/store   KV store 摘要（store64_key_count64/slot_name/carrier/generation）
//   /proc/vimtu/users   用户表摘要（userdb64_count/normal/session/euid/gui/last，不列全表）
//   /proc/vimtu/syslog  系统状态 ring log 摘要（sys64_log_count64 + 最新一行）
//   /proc/vimtu/dmesg   启动控制台 ring 摘要（con64_* 只读计数器，不列全量文本）
// 开关（scratch/termproc2_line.py on|off 只改下面这一行；#define TERM_PROC64_CHANNEL2）：
//   1 = 本批 7 个只读合成文件在（出厂态）：
//       * open('/proc/vimtu/<name>') 由 kernel/syscall64.cpp 的 lx64_proc_open64() 合成，
//         打既有 `[LX64] proc open /proc/vimtu/<name> fd=<n> bytes=<n>`（单文件上限 LX64_PROC_MAX=512 B）；
//       * 内容由 kernel/vimtufiles64.cpp 的 vimtu_session64 / vimtu_update64 / vimtu_preload64 /
//         vimtu_store64 / vimtu_users64 / vimtu_syslog64 / vimtu_dmesg64 渲染。
//   0 = 只撤本批 7 个名字：lx64_proc_open64() 不认这 7 个名字 -> 交回原路径 -9999 ->
//       VFS 无此文件 -> -2 ENOENT（ring-3 cat 打 `cat: cannot open /proc/vimtu/<name>`）；
//       第四十五批 /proc/vimtu/{hw,display,audio,state} 与既有 /proc/vimtu/* 一字不动。
// ★ 本批不含任何写路径：不改 VFS / 不写盘 / 不改 fd 表 / 不改任何状态；不新增 ABI 号、不扩表、不动 FD64_PATH_MAX。
#pragma once
#define TERM_PROC64_CHANNEL2 1