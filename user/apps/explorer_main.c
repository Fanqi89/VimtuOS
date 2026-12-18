/* user/apps/explorer_main.c —— ★ P3：/bin/explorer（ring-3「我的电脑 / 资源管理器」）的程序入口
 *
 * 分工：
 *   explorer.c        = kernel/explorer64.cpp 的逐字拷贝（应用本体：状态机 / 绘制 / 命中测试 / 打点）
 *   explorer_rt.c     = 它用到的内核 API 的 ring-3 实现（画布 / 字体 / gfx / fs64 / drive64 / trash64 / gui64 / proc64 …）
 *   explorer_k64.h    = 兼容头（类型 / 常量 / 声明，全部用内核原名）
 *   explorer_main.c   = 本文件：只做两件事 —— ① explorer64_open64() 建窗口（内部 gui64_create_window ->
 *                       wl_surface + shm + decor + set_app("mypc") + move(120,60)）；② 跑 explorer64_rt_loop()
 *                       事件泵（dispatch -> 回调 -> on_tick -> 脏了/每 100ms 重画 + commit + dispatch）直到关窗。
 *
 * 打点：[APP] mypc opened / [APP] mypc closed 由 explorer.c 自己打（explorer64_open64 / exp_close）。
 * 退出：所有窗口都关闭（CLOSE 控制事件或菜单「关闭」）-> 泵返回 -> main 返回 0 -> 进程退出。
 */
#include "explorer_k64.h"

/* 应用入口（explorer.c 定义；契约同 kernel/explorer64.h:81） */
extern void explorer64_open64(void);
/* 事件泵（explorer_rt.c 定义；见文件顶部说明与 explorer_k64.h 末尾声明） */
extern int explorer64_rt_loop(void);

int main(int argc, char** argv) {
    (void)argc;
    (void)argv;
    explorer64_open64();        /* 建窗口：gui64_create_window -> wl surface/shm/decor/app/move(120,60) */
    explorer64_rt_loop();       /* 事件泵：直到 on_close / 窗口全关（或 dispatch 出错）才返回 */
    return 0;
}
