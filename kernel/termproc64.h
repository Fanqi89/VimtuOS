// termproc64.h —— 第四十五批「终端只读数据合成面第一刀」的单变量反向对照开关
//
// 本批做什么：在 /proc/vimtu/* 只读合成面（零新 ABI 号、零新表、零写路径）新增 4 个文件：
//   /proc/vimtu/hw      CPU/PCI 摘要 + 磁盘计数（hw_info64() 纯 POD getter）
//   /proc/vimtu/display 显示信息（display64_info64() + display64_refresh_str64 / display64_src_name64）
//   /proc/vimtu/audio   HDA 摘要（hda64_info64()/hda64_ready64()/get_volume/get_mute/outputs/output_name）
//   /proc/vimtu/state   系统状态摘要（sysstate64_state_text64/generation/module_count/failed/health_text）
// 开关（scratch/termproc_line.py on|off 只改下面这一行；#define TERM_PROC64_CHANNEL）：
//   1 = 本批 4 个只读合成文件在（出厂态）：
//       * open('/proc/vimtu/<name>') 由 kernel/syscall64.cpp 的 lx64_proc_open64() 合成，
//         打既有 `[LX64] proc open /proc/vimtu/<name> fd=<n> bytes=<n>`（单文件上限 LX64_PROC_MAX=512 B）；
//       * 内容由 kernel/vimtufiles64.cpp 的 vimtu_hw64 / vimtu_display64 / vimtu_audio64 / vimtu_state64 渲染。
//   0 = 只撤本批 4 个名字：lx64_proc_open64() 不认这 4 个名字 -> 交回原路径 -9999 ->
//       VFS 无此文件 -> -2 ENOENT（ring-3 cat 打 `cat: cannot open /proc/vimtu/<name>`）；
//       既有 /proc/vimtu/{tasks,proc<i>,meminfo,sysinfo,features,journal,snapshots,quota,drivers} 与其它 /proc 一字不动。
// ★ 本批不含任何写路径：不改 VFS / 不写盘 / 不改 fd 表 / 不改任何状态；不新增 ABI 号、不扩表、不动 FD64_PATH_MAX。
#pragma once
#define TERM_PROC64_CHANNEL 1