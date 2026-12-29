/* termwin64.h —— 第五十二批（terminal64 本体切片 4/4 第一切片：窗口表面 + 回调 + 会话）的单变量反向对照开关
 *
 * 只改下面这一行（scratch/termwin_line.py on|off，幂等）：
 *   1 = 新路（出厂态）：ring-3 终端窗口探针（build64/termwin）建 wl 窗口 720×420 + 收 wl seat 键
 *       + fork/execve /bin/shell.bin 的 pipe 会话（[TWN] geom / engine=1 / sh spawn / key / sh out）
 *   0 = 旧路（只撤本批这一处）：探针不建窗、不 fork、不读键，只打 [TWN] win=0 → [TWN] done=0
 *
 * 纯用户态开关：只影响 build64/termwin 这一个探针的编译（内核 / shell / sysdisk 都不看它）。
 */
#ifndef VIMTU64_TERMWIN64_H
#define VIMTU64_TERMWIN64_H
#define TERM_WIN_64 1
#endif
