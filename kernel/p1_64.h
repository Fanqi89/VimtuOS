// p1_64.h —— 第三十六批「P1 explorer ring-3 最小前置接口批」的单变量反向对照开关
//
// 为什么单独一个头：本批两个接口面跨两个编译单元以外的东西（ABI 54 op=6 to_recycle 在
//   kernel/syscall64.cpp 的 sc64_recycle_virt64 里、新 int 0x80 号 37 cfg_read 在同一个
//   syscall64.cpp 的 int 0x80 switch 里），必须由**同一个宏**门控 —— 反向对照只撤本批接口，
//   第三十四批的 EXPLORER_CROSS64_CHANNEL（ABI 54 op=4/5）与 54 op 0..3 / 55 / 56 一行不动。
//
// 开关（scratch/p1_line.py on|off 只改下面这一行；#define EXPLORER_P1_CHANNEL）：
//   1 = 本批接口在（出厂态）：
//       * ABI 54 op=6 to_recycle(letter, path_va)：转发 trash64_put64（同卷 rename + /Recycle/.meta/<n>.txt）
//         打点 [RV64] to_recycle letter=<L|-> path=<p> rc=<0|-2|-30>
//       * int 0x80 号 37 cfg_read(op)：op=0 ui.explorer.show_system（默认 0）/ op=1 ui.lang 中文位（默认 1）
//         打点 [CFG64] get key=<show_system|lang_zh> val=<n>（≤96 行）
//   0 = 只撤本批接口：
//       * ABI 54 op=6 -> [SYSCALL] deny nr=54 arg=<16 位大写 hex>（= …00000006）+ -38 ENOSYS
//       * int 0x80 号 37 -> [SYSCALL] deny nr=37 arg=<16 位大写 hex>（= op）+ -38 ENOSYS
//       * 54 op 0..5（含第三十四批 cross 的 op=4/5）/ 55 / 56 / 50..52 不受影响。
// ★ 两条已裁定「不做」的（不是接口、本宏也不门控）：FAT32 覆写降级、.vap 启动带条件不做 —— 见交接单。
#pragma once
#define EXPLORER_P1_CHANNEL 1