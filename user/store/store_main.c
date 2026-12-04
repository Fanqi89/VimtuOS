/* store_main.c - ★ v0.12.19：/bin/store = 统一应用商店（GUI）的 main + 帧循环
 *
 * 启动顺序**不能改**（每一步的先后都有实测理由）：
 *   ① `[STORE] ver=`
 *   ② fork + execve `/lib/wm.elf`（ring3 合成器；内核只认 /bin/wm.elf，桌面期卷里没有它）
 *   ③ st_run_init()：**预 fork vpm runner**（必须在字体/画布之前，fork 页预算 256 页）
 *   ④ 等合成器注册（实测约 1.5–2 s：它要映射 33 MB 后备缓冲 + 标定 rdtsc）
 *   ⑤ 读四份字库（西文 + 中文 + 等宽 + 兜底；缺了就如实降级）
 *   ⑥ shm_create(4 MiB) + wl_surface_create(900×560) + 28 号装饰 + 32 号应用身份
 *      ★ v0.14.1（B7）：shm **按上限一次性分配 4 MiB**（= 内核 WL64_MAX_PIXELS64 × 4 B），
 *        之后 wm 拖边/拖角改窗口尺寸时**不再**重新 shm_create/shm_map —— 只改 cv.w/h 重排。
 *   ⑦ seat 绑定（不调就一条事件也收不到 —— v0.11.3 踩过）
 *   ⑧ 读 /etc/store/task（可选：验收链路写在文件里）
 *   ⑨ 首屏：st_db_open() + 只读索引第 1 页（24 条）→ 画卡片网格 → flush（full=1）
 *   ⑩ 帧循环：dispatch → 输入(含 MOUSE_MOVE 悬停 / V64_WL_EV_RESIZE 重排) → poll vpm → 任务 → 局部重绘 flush
 *
 * 打点（验收脚本按这些串 grep）：
 *   [STORE] ver=1 pid=<n>
 *   [STORE] wm path=/lib/wm.elf pid=<n>
 *   [STORE] fonts latin=<bytes> cjk=<bytes> ok=<0|1>
 *   [STORE] surf id=<n> w=900 h=560 shm=<n> map=<rc>
 *   [STORE] ui cols=<n> rows=<n> card=200x112 gap=12 page=24 listy=<n> listh=<n> px=<n> bytes=<n>
 *   [STORE] seat=<n> warm=<rc>
 *   [STORE] resize w= h= cols= cards= px= changed=   （★ v0.14.1：见 st_input.c 的 st_action_resize）
 *   [STORE] progress name=<pkg> pct=<p> phase=<ph> distinct=<n>
 *   [STORE] damage …（每次 st_flush 一行，见 st_ui.c）
 *   [STORE] done frames=<n> blit_min=<h> blit_max=<h> full=<n> partial=<n> paints=<n>
 *   ★ v0.14.0：真的鼠标**移动**事件走 V64_EV_MOUSE_MOVE（3）—— 内核 wl64.cpp:1176-1219
 *     的 seat 路由对非键盘事件一律做命中测试并回填 surface 局部坐标，所以游标在窗口里
 *     移动时能收到它，悬停高亮走的是真事件，不是"最近一次按下位置"的近似。
 */
#include "st.h"
#include <unistd.h>

#define ST_WM_PATH "/lib/wm.elf"
#define ST_FONT_LATIN "/Fonts/NotoSans-Regular.ttf"
#define ST_FONT_CJK   "/Fonts-open/NotoSansSC-Regular.ttf"
#define ST_FONT_MONO  "/Fonts-open/SarasaMonoSC-Regular.ttf"
#define ST_FONT_FALL  "/Fonts-open/unifont-14.0.01.ttf"

static struct StApp g_app;

static long sys_kill(int pid, int sig) { return __v64_syscall(62, pid, sig, 0, 0, 0); }

static void spawn_wm(void) {
    static char* argv[2];
    static char* envp[1];
    argv[0] = (char*)(unsigned long)ST_WM_PATH;
    argv[1] = 0;
    envp[0] = 0;
    const int pid = fork();
    if (pid == 0) {
        (void)__v64_syscall(59, (long)(unsigned long)ST_WM_PATH,
                            (long)(unsigned long)argv, (long)(unsigned long)envp, 0, 0);
        (void)__v64_int80(2, 127, 0, 0, 0);
        for (;;) { }
    }
    g_app.wm_pid = pid;
    printf("[STORE] wm path=%s pid=%d\n", ST_WM_PATH, pid);
    (void)fflush(0);
}

static void load_fonts(void) {
    g_app.font = font_load(ST_FONT_LATIN);
    int ok = 0;
    if (g_app.font) {
        struct F64FaceInfo fi;
        if (font64_face_info(g_app.font, 0, &fi) == 0 && fi.used) {
            g_app.fl_latin = (int)fi.bytes;
            ok = 1;
        }
        (void)font64_add_face(g_app.font, ST_FONT_CJK, F64_KIND_CJK);
        (void)font64_add_face(g_app.font, ST_FONT_MONO, F64_KIND_MONO);
        (void)font64_add_face(g_app.font, ST_FONT_FALL, F64_KIND_FALLBK);
        if (font64_face_info(g_app.font, 1, &fi) == 0 && fi.used) g_app.fl_cjk = (int)fi.bytes;
        (void)font64_set_spacing(g_app.font, F64_SPACING_NATURAL);
        (void)font64_set_primary(g_app.font, F64_KIND_LATIN);
    }
    printf("[STORE] fonts latin=%d cjk=%d ok=%d\n", g_app.fl_latin, g_app.fl_cjk, ok);
    (void)fflush(0);
}

int main(int argc, char** argv) {
    const char* open_path = (argc >= 2 && argv[1]) ? argv[1] : "";

    g_app.surf = -1;
    g_app.shm = -1;
    g_app.vpid = 0;
    g_app.vcmd = ST_CMD_NONE;
    g_app.detail_pkg = -1;
    g_app.hot_card = -1;
    g_app.ptr_x = -1;
    g_app.ptr_y = -1;
    g_app.pct = -1;
    g_app.blit_min = 1 << 20;
    g_app.blit_max = 0;
    st_model_init(&g_app.m);
    st_dirty_reset(&g_app.dirty);

    printf("[STORE] ver=1 pid=%d open=%s\n", getpid(), open_path[0] ? open_path : "-");
    (void)fflush(0);

    /* ② 合成器（第一件事；此时进程几乎空的，fork 一定成） */
    spawn_wm();
    /* ③ vpm runner（同样必须在字体/画布之前） */
    (void)st_run_init();

    /* ④ 等合成器注册 */
    vimtu64_sleep_ms(2500);

    /* ⑤ 字库 */
    load_fonts();

    /* ⑤' 真图标解码器（★ v0.14.1）：arena 512 KiB + 读文件缓冲 1 MiB **都走 mmap**，
     *   不进 ELF、不进 .bss、不占 16 KiB 用户栈。顺序必须在 st_run_init 的预 fork 之后：
     *   本内核 fork 是整页物理复制（上限 256 页 ≈ 1 MiB），先映射这 1.5 MiB 再 fork 会如实 -ENOMEM。 */
    (void)st_img_init();

    /* ⑥ 画布 + surface + 装饰
     * ★ v0.14.1（B7）：surface 仍按 900×560 创建，但 shm 按**上限** 4 MiB 一次性分配/映射。
     *   之后 wm 改窗口尺寸（V64_WL_EV_RESIZE）只改 cv.w/h —— 内核那条缓冲闸门
     *   （w*h*4 <= shm 可用字节）对我们的 4 MiB 恒成立，所以 resize 永远走 rc=0 那条路。 */
    g_app.surf = wl_surface_create(ST_W, ST_H, V64_WL_FORMAT_XRGB8888);
    g_app.shm = shm_create((unsigned)ST_BYTES);
    void* va = 0;
    const int mrc = (g_app.shm > 0) ? shm_map(g_app.shm, 0, (unsigned)ST_BYTES, &va) : -1;
    printf("[STORE] surf id=%d w=%d h=%d shm=%d map=%d\n",
           g_app.surf, ST_W, ST_H, g_app.shm, mrc);
    if (g_app.surf <= 0 || g_app.shm <= 0 || mrc != 0 || !va) {
        printf("[STORE] FAILED stage=surface surf=%d shm=%d map=%d\n", g_app.surf, g_app.shm, mrc);
        (void)fflush(0);
        return 2;
    }
    g_app.px = (uint32_t*)va;
    g_app.cv.px = g_app.px;
    g_app.cv.w = ST_W;                       /* 当前窗口尺寸（唯一真源；resize 时改这两个） */
    g_app.cv.h = ST_H;
    g_app.cols = st_cols(g_app.cv.w);        /* 运行时列数（900 -> 3） */
    printf("[STORE] ui cols=%d rows=%d card=%dx%d gap=%d page=%d listy=%d listh=%d px=%d bytes=%d\n",
           g_app.cols, ST_ROWS(&g_app), ST_CARD_W, ST_CARD_H, ST_GAP, ST_PAGE,
           ST_LIST_Y, ST_LIST_H(&g_app), ST_PX, ST_BYTES);

    {
        const int drc = wl_surface_set_decor(g_app.surf, V64_WL_DECOR_WINDOW, "应用商店");
        const int arc = wl_surface_set_app(g_app.surf, "app-store");
        printf("[STORE] decor rc=%d app rc=%d\n", drc, arc);
    }

    /* ⑦ seat 绑定（漏了收不到事件） */
    {
        g_app.seat = wl_seat_get();
        const int warm = wl_display_dispatch(0, 0, 0);
        printf("[STORE] seat=%d warm=%d\n", g_app.seat, warm);
    }

    /* attach 一次（不 attach -> surface 上没有缓冲，合成器只会画底色） */
    {
        const int arc = wl_surface_attach(g_app.surf, g_app.shm, 0);
        printf("[STORE] attach rc=%d\n", arc);
    }

    /* ⑧ 任务文件（可选） */
    st_task_load(&g_app);

    /* ⑨ 首屏：先**只读索引第 1 页**（24 条，绝不整文件读进内存）再画。
     *   索引还没建（第一次启动）时 st_db_open 会打 `[STORE] db ERR reason=no-file`，
     *   列表区画明确空态 —— 不白屏，也不假装有数据。 */
    (void)st_action_reload(&g_app, "boot");
    st_paint_all(&g_app);
    st_dirty_add(&g_app.dirty, 0, 0, g_app.cv.w, g_app.cv.h);   /* 首屏：允许 full=1 的场合之一 */
    (void)st_flush(&g_app);
    /* 再去拉一次源索引（vpm update 重建 vpm.db）；它的 ##ST-DONE 会走 st_action_reload
     * 重载第 1 页并重绘 —— 304/无变化同样走这一步（任务书硬要求）。 */
    (void)st_action_update(&g_app);

    /* ⑨ 帧循环 */
    static struct Wl64SeatEvent evs[32];
    int first_load_seen = 0;
    unsigned long last_ticks = vimtu64_ticks();

    while (!g_app.quit) {
        int code = -1;
        /* 排干 runner 的输出（非阻塞）；返回 >0 且 code>=0 说明有一条命令收尾了 */
        if (st_run_poll(&g_app, &code) > 0 && code >= 0) {
            st_action_on_done(&g_app, code);
            code = -1;
        }

        /* 首次索引页加载完成后才处理"打开包文件"（否则一条记录都没有，详情必然找不到） */
        if (!first_load_seen && g_app.vcmd == ST_CMD_NONE && g_app.m.n_loaded > 0) {
            first_load_seen = 1;
            if (open_path[0]) (void)st_action_open(&g_app, open_path);
        }

        /* vpm 进度：★ v0.12.20 起**零磁盘**。
         *   vpm 带 --machine-progress 运行，每个阶段在 stdout 打一行
         *   `##ST-PROG <phase> <pct> <name>`；st_run_poll 已经把它截走并调了
         *   st_vpm_progress_feed（上面那次 st_run_poll 调用），这里只负责**打点 + 重画**。
         *   为什么必须去掉原来的"每 150 ms 读一次 /var/lib/vpm/progress"：
         *   那是一次真实的 VFS/磁盘访问，与 vpm 自己往同一块盘写包文件并发 ——
         *   v0.12.19 实测约 1/6 次 install 返回 VP_E_IO(11)（交接单 §3 登记的那个偶发）。
         *   去掉它之后，商店在整个事务期间**一次盘都不读**，并发窗口从源头消失。 */
        if (g_app.prog_changed) {
            g_app.prog_changed = 0;
            printf("[STORE] progress name=%s pct=%d raw=%d phase=%s distinct=%d\n",
                   g_app.vname[0] ? g_app.vname : "-", g_app.pct, g_app.pct_raw,
                   g_app.phase[0] ? g_app.phase : "-", g_app.nprog);
            st_dirty_add(&g_app.dirty, 0, g_app.cv.h - ST_STATUS_H, g_app.cv.w, ST_STATUS_H);
        }

        /* 输入事件 */
        {
            const int got = wl_display_dispatch(16, evs, 32);
            for (int i = 0; i < got; i++) {
                const struct Ev64Event* e = &evs[i].ev;
                if (e->type == V64_EV_MOUSE_MOVE) {
                    /* ★ 真·鼠标移动事件（内核 wl64.cpp 的 seat 路由对非键盘事件做命中测试
                     *   并回填 surface 局部坐标 sx/sy）：悬停高亮只脏旧/新两张卡片矩形。 */
                    if (evs[i].inside) (void)st_hover(&g_app, evs[i].sx, evs[i].sy);
                    else (void)st_hover(&g_app, -1, -1);      /* 指针离开 surface：清掉悬停 */
                } else if (e->type == V64_EV_MOUSE_DOWN) {
                    const int x = evs[i].sx, y = evs[i].sy;
                    if (evs[i].inside) (void)st_click(&g_app, x, y);
                } else if (e->type == V64_EV_WHEEL && e->dy != 0) {
                    g_app.ptr_x = evs[i].sx;
                    g_app.ptr_y = evs[i].sy;
                    (void)st_scroll(&g_app, (e->dy > 0) ? -1 : 1);
                } else if (e->type == V64_EV_KEY_DOWN) {
                    (void)st_key(&g_app, e->code);
                } else if (e->type == V64_WL_EV_RESIZE) {
                    /* ★ v0.14.1（B6）：wm 拖边/拖角 -> 35 号 wl_surface_resize -> 内核投这条事件
                     *   （复用 40 B 结构：ev.x = 新 w、ev.y = 新 h）。重排与打点全在
                     *   st_action_resize 里（校验 / 列数 / damage 策略都只有那一份）。 */
                    (void)st_action_resize(&g_app, (int)e->x, (int)e->y);
                } else if (e->type == V64_WL_EV_CLOSE) {
                    printf("[STORE] event=close\n");
                    g_app.quit = 1;
                }
            }
        }

        /* 任务文件（验收驱动；走的是同一套 st_click/st_action_*） */
        {
            const unsigned long now = vimtu64_ticks();
            int dt = (int)((now - last_ticks) * 4u);      /* 250 Hz -> 每 tick 4 ms */
            if (dt <= 0) dt = 4;
            if (dt > 200) dt = 200;
            last_ticks = now;
            st_task_tick(&g_app, dt);
        }

        if (!st_dirty_empty(&g_app.dirty)) {
            st_paint_dirty(&g_app);      /* ★ 先按脏区重画画布，再把同一块区域交上去 */
            (void)st_flush(&g_app);
        }
    }

    printf("[STORE] done frames=%d blit_min=%d blit_max=%d full=%d partial=%d paints=%d\n",
           g_app.frame, (g_app.blit_min == (1 << 20)) ? 0 : g_app.blit_min,
           g_app.blit_max, g_app.full_blits, g_app.partial_blits, g_app.paints);
    st_log_dump(&g_app);
    (void)fflush(0);

    (void)wl_surface_destroy(g_app.surf);
    if (g_app.wm_pid > 0) (void)sys_kill(g_app.wm_pid, 15);   /* 别留一个吃键盘的常驻合成器 */
    vimtu64_sleep_ms(300);
    return 0;
}
