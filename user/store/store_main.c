/* store_main.c - ★ v0.12.19：/bin/store = 统一应用商店（GUI）的 main + 帧循环
 *
 * 启动顺序**不能改**（每一步的先后都有实测理由）：
 *   ① `[STORE] ver=`
 *   ② fork + execve `/lib/wm.elf`（ring3 合成器；内核只认 /bin/wm.elf，桌面期卷里没有它）
 *   ③ st_run_init()：**预 fork vpm runner**（必须在字体/画布之前，fork 页预算 256 页）
 *   ④ 等合成器注册（实测约 1.5–2 s：它要映射 33 MB 后备缓冲 + 标定 rdtsc）
 *   ⑤ 读四份字库（西文 + 中文 + 等宽 + 兜底；缺了就如实降级）
 *   ⑥ shm_create(2 MB) + wl_surface_create(900x560) + 28 号装饰 + 32 号应用身份
 *   ⑦ seat 绑定（不调就一条事件也收不到 —— v0.11.3 踩过）
 *   ⑧ 读 /etc/store/task（可选：验收链路写在文件里）
 *   ⑨ 帧循环：dispatch → 输入 → poll vpm → 任务 → 局部重绘 flush
 *
 * 打点（验收脚本按这些串 grep）：
 *   [STORE] ver=1 pid=<n>
 *   [STORE] wm path=/lib/wm.elf pid=<n>
 *   [STORE] fonts latin=<bytes> cjk=<bytes> ok=<0|1>
 *   [STORE] surf id=<n> w=900 h=560 shm=<n> map=<rc>
 *   [STORE] ui rows=<n> rowh=<n> listy=<n> listh=<n> px=<n> bytes=<n>
 *   [STORE] seat=<n> warm=<rc>
 *   [STORE] progress name=<pkg> pct=<p> phase=<ph> distinct=<n>
 *   [STORE] done frames=<n> blit_min=<h> blit_max=<h> full=<n> partial=<n> paints=<n>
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
    g_app.hot_row = -1;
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

    /* ⑥ 画布 + surface + 装饰 */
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
    g_app.cv.w = ST_W;
    g_app.cv.h = ST_H;
    printf("[STORE] ui rows=%d rowh=%d listy=%d listh=%d px=%d bytes=%d\n",
           ST_ROWS, ST_ROW_H, ST_LIST_Y, ST_LIST_H, ST_PX, ST_BYTES);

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

    /* 首屏 + 首次索引刷新（先 update 刷缓存索引，update 收尾自动接 list） */
    st_paint_all(&g_app);
    st_dirty_add(&g_app.dirty, 0, 0, ST_W, ST_H);
    (void)st_flush(&g_app);
    (void)st_action_update(&g_app);

    /* ⑨ 帧循环 */
    static struct Wl64SeatEvent evs[32];
    int first_list_seen = 0;
    unsigned long last_ticks = vimtu64_ticks();

    while (!g_app.quit) {
        int code = -1;
        /* 排干 runner 的输出（非阻塞）；返回 >0 且 code>=0 说明有一条命令收尾了 */
        if (st_run_poll(&g_app, &code) > 0 && code >= 0) {
            st_action_on_done(&g_app, code);
            code = -1;
        }

        /* 首次 list 完成后才处理"打开包文件"（否则索引还是空的，详情必然找不到） */
        if (!first_list_seen && g_app.vcmd == ST_CMD_NONE && g_app.m.n > 0) {
            first_list_seen = 1;
            if (open_path[0]) (void)st_action_open(&g_app, open_path);
        }

        /* vpm 进度（vpm 自己写的原子覆盖文本）
         * ★ 限速 150 ms：本内核的 IDE 命令表/DMA 暂存页池是**全驱动共享**的，商店每帧
         *   （~60 Hz）开一次 /var/lib/vpm/progress 会和 vpm 自己的写盘并发 —— 实测出现过
         *   一次 install 返回 VP_E_IO(11)（同一镜像下一轮又是 code=0，属抖动）。
         *   人对进度条的感知只需 6–7 Hz；降频后并发窗口小一个数量级。 */
        if (g_app.vcmd != ST_CMD_NONE) {
            static unsigned long last_prog_ticks = 0;
            const unsigned long nowp = vimtu64_ticks();
            if (last_prog_ticks == 0 || (nowp - last_prog_ticks) >= 38u) {   /* 38 tick = 152 ms */
                last_prog_ticks = nowp;
                int distinct = 0;
                if (st_vpm_progress_track(&g_app, &distinct)) {
                    printf("[STORE] progress name=%s pct=%d raw=%d phase=%s distinct=%d\n",
                           g_app.vname[0] ? g_app.vname : "-", g_app.pct, g_app.pct_raw,
                           g_app.phase[0] ? g_app.phase : "-", distinct);
                    st_dirty_add(&g_app.dirty, 0, ST_H - ST_STATUS_H, ST_W, ST_STATUS_H);
                }
            }
        }

        /* 输入事件 */
        {
            const int got = wl_display_dispatch(16, evs, 32);
            for (int i = 0; i < got; i++) {
                const struct Ev64Event* e = &evs[i].ev;
                if (e->type == V64_EV_MOUSE_DOWN) {
                    const int x = evs[i].sx, y = evs[i].sy;
                    if (evs[i].inside) (void)st_click(&g_app, x, y);
                } else if (e->type == V64_EV_WHEEL && e->dy != 0) {
                    (void)st_scroll(&g_app, (e->dy > 0) ? -1 : 1);
                } else if (e->type == V64_EV_KEY_DOWN) {
                    (void)st_key(&g_app, e->code);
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
