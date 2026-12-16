// cross64.h —— 第三十四批「explorer 跨窗口接口批」的单变量反向对照开关
//
// 为什么单独一个头：本批的面跨三个编译单元（kernel/syscall64.cpp 的 ABI 54 op=4/op=5、
//   kernel/wl64.cpp 的 wl 事件类型 9 广播、user/wm/wm.c 的「抓取者 + NOHIT 面命中排除」），
//   必须由**同一个宏**门控 —— 反向对照只撤本批面，既有面一行不动。
//
// 开关（scratch/cross_line.py on|off 只改下面这一行；#define EXPLORER_CROSS64_CHANNEL）：
//   1 = 本批接口在（出厂态）：
//       * ABI 54 op=4 lookup（落点查询，24 B 定长记录）
//       * ABI 54 op=5 drop_file（放到桌面；源卷 = 入参，不再用全局当前卷）
//       * wl 事件类型 9 WL64_EV_VOLUME64 的广播（wl64_broadcast_volume64，USB 热插拔重扫后发）
//       * decor 新位 NOHIT（28 号 flags 0x2 / 23 号 flags 0x80）：纯覆盖层不当 wm 命中目标
//       * /bin/wm 的「抓取者」（客户端内容区按下 → 出窗 MOVE/UP 仍投给它）
//   0 = 只撤本批面：
//       * ABI 54 op=4/5 -> [SYSCALL] deny nr=54 arg=<op> + -38 ENOSYS（op 0..3 逐字节不变；
//         op=6..9 不在本批面里，仍走既有的 -22 EINVAL 兜底）
//       * wl64_broadcast_volume64 直接返回（不广播、0 打点）
//       * wm 回旧命中（NOHIT 面照旧可命中）+ 无抓取（出窗即按命中路由）
//   既有面（ABI 54 op 0..3 / ABI 55 / ABI 56 / ABI 50..52 / ABI 12 / ABI 21 / wl 15..36）不受影响。
#pragma once
#define EXPLORER_CROSS64_CHANNEL 1
