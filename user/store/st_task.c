/* st_task.c - ★ v0.12.19：/etc/store/task —— 把验收链路**写成文件**，键盘只敲一条命令
 *
 * 为什么要这个东西（不是"测试专用旁路"）：
 *   v0.12.17 的教训：1 fps 的界面下，同一条 21 字符命令实测出现过 0/21、7/21、14/21、
 *   21/21 四种结果（QEMU sendkey 会丢键）。所以验收链路必须"能落成文件就落成文件"。
 *   v0.12.18 的 vpm 就是这么验的（/etc/vpm/task + `run /bin/vpm` 12 个字符）。
 *
 * 但**它不是旁路**：下面每一行最终都调 st_input.c 里同一个函数
 * （st_click / st_scroll / st_action_*），鼠标真点下去走的是同一段代码 ——
 * 所以 [STORE] click / scroll / install 打点在两条路上逐字相同。
 *
 * 文件格式（一行一条，# 开头是注释，空行跳过）：
 *   wait <ms>        等一会儿
 *   refresh          跑 vpm list --json（= 点"刷新索引"）
 *   cats             打印分类计数
 *   scroll <n>       滚 n 行（= 滚轮）
 *   clickrow <n>     点**视口内第 n 张卡片**的正文区（0 基；滚过之后 = 当前屏的第 n 张；= 左键点卡片）
 *   search <kw>      搜索（= 搜索框输入）
 *   clear            清空搜索
 *   install <name>   vpm install（= 点行内"安装"按钮）
 *   remove <name>    vpm remove
 *   open <path>      打开一个包文件（= 双击 .deb）
 *   resize <w> <h>   ★ v0.14.2：把窗口改到 w×h（= 内核投 V64_WL_EV_RESIZE 的同一条入口
 *                    st_action_resize）。非法值（0/负数/超大）在这里**原样下传**，由它拒并打
 *                    `[STORE] resize reject reason=invalid|overflow` —— 这是 R9 的取证通道。

 *   log              切换日志面板
 *   kwfocus          ★ v0.12.20：把键盘焦点给搜索框（走 st_click，与真点一下同一条路）
 *   type <word>      ★ v0.12.20：逐字符喂 st_key()（= 键盘打字；与内核 KEY_DOWN 同一入口）
 *   key <name>       ★ v0.12.20：单个键 —— bs/enter/left/right/esc/down/up，或单个字符
 *   done             结束任务（打收尾行并退出）
 */
#include "st.h"
#include <unistd.h>

#define ST_TASK_PATH "/etc/store/task"
#define ST_TASK_MAX  3072

static char g_task[ST_TASK_MAX];
static int g_task_len;
static int g_cur;

static int starts_with(const char* s, const char* p) {
    while (*p) { if (*s != *p) return 0; s++; p++; }
    return 1;
}

static int atoi_simple(const char* s) {
    int v = 0, neg = 0;
    if (!s) return 0;
    while (*s == ' ') s++;
    if (*s == '-') { neg = 1; s++; }
    while (*s >= '0' && *s <= '9') { v = v * 10 + (*s - '0'); s++; }
    return neg ? -v : v;
}

/* 取下一条非空非注释行，并把行首空白吃掉 */
static int task_next_line(char* out, int cap) {
    while (g_cur < g_task_len) {
        int o = 0;
        while (g_cur < g_task_len && g_task[g_cur] != '\n') {
            if (o < cap - 1) out[o++] = g_task[g_cur];
            g_cur++;
        }
        if (g_cur < g_task_len) g_cur++;
        while (o > 0 && (out[o - 1] == '\r' || out[o - 1] == ' ' || out[o - 1] == '\t')) o--;
        out[o] = 0;
        int s = 0;
        while (out[s] == ' ' || out[s] == '\t') s++;
        if (!out[s] || out[s] == '#') continue;
        if (s) {
            int i = 0;
            while (out[s + i]) { out[i] = out[s + i]; i++; }
            out[i] = 0;
        }
        return 1;
    }
    return 0;
}

void st_task_load(struct StApp* a) {
    a->task_on = 0;
    a->task_line = 0;
    a->task_wait_ms = 0;
    a->task_done = 0;
    g_task_len = 0;
    g_cur = 0;

    const int fd = open(ST_TASK_PATH, O_RDONLY);
    if (fd < 0) return;
    const ssize_t n = read(fd, g_task, ST_TASK_MAX - 1);
    (void)close(fd);
    if (n <= 0) return;
    g_task[n] = 0;
    g_task_len = (int)n;
    a->task_on = 1;
    printf("[STORE] task start path=%s bytes=%d\n", ST_TASK_PATH, (int)n);
    (void)fflush(0);
}

/* 每帧调一次（dt_ms = 这一帧过去了多少毫秒） */
void st_task_tick(struct StApp* a, int dt_ms) {
    if (!a->task_on || a->task_done) return;
    if (a->task_wait_ms > 0) {
        a->task_wait_ms -= dt_ms;
        if (a->task_wait_ms > 0) return;
        a->task_wait_ms = 0;
    }
    if (a->vcmd != ST_CMD_NONE) return;      /* 有 vpm 命令在跑就等它（任务是有序的） */

    char line[128];
    if (!task_next_line(line, (int)sizeof(line))) {
        printf("[STORE] task end lines=%d\n", a->task_line);
        a->task_done = 1;
        return;
    }
    a->task_line++;

    int i = 0;
    while (line[i] && line[i] != ' ') i++;
    char* arg = (line[i] == ' ') ? (line + i + 1) : (char*)"";
    if (line[i] == ' ') line[i] = 0;
    while (*arg == ' ') arg++;

    printf("[STORE] task line=%d cmd=%s arg=%s\n", a->task_line, line, arg[0] ? arg : "-");

    if (starts_with(line, "wait")) {
        const int ms = atoi_simple(arg);
        a->task_wait_ms = (ms > 0) ? ms : 0;
    } else if (starts_with(line, "refresh")) {
        (void)st_action_refresh(a);
    } else if (starts_with(line, "cats")) {
        printf("[STORE] cats all=%d installed=%d upgradable=%d native=%d linux=%d windows=%d total=%d\n",
               a->m.cnt[ST_CAT_ALL], a->m.cnt[ST_CAT_INST], a->m.cnt[ST_CAT_UPG],
               a->m.cnt[ST_CAT_NATIVE], a->m.cnt[ST_CAT_LINUX], a->m.cnt[ST_CAT_WINDOWS], a->m.total);
    } else if (starts_with(line, "scroll")) {
        (void)st_scroll(a, atoi_simple(arg));
    } else if (starts_with(line, "search")) {
        (void)st_action_search(a, arg);
    } else if (starts_with(line, "clear")) {
        (void)st_action_search(a, "");
    } else if (starts_with(line, "clickrow")) {
        /* 0 基：**视口内第 n 张卡片槽**（滚过之后 = 当前这一屏的第 n 张）。
         * 几何与命中判定全在 st_click_card_slot 里（st_card_rect + st_hit_card 同一套），
         * 这里只传参数 —— 不再自己算行/列/滚动偏移（旧的行矩形包装已整条删除，见 st.h）。 */
        (void)st_click_card_slot(a, atoi_simple(arg));
    } else if (starts_with(line, "install")) {
        if (arg[0]) (void)st_action_install(a, arg);
        else printf("[STORE] task FAILED cmd=install reason=no-arg\n");
    } else if (starts_with(line, "resize")) {
        /* ★ v0.14.2：resize <w> <h> —— 与内核 V64_WL_EV_RESIZE 走**同一个** st_action_resize。
         * 解析纪律（很关键，写错就成假绿）：
         *   · 0 / 负数 / 超大值**原样**传给校验层，不在这里夹上限、不把 0 当"缺参数"；
         *   · 只有"根本没有第二个数"才打 task FAILED reason=no-arg（照 install/remove 的格式）。 */
        const char* p = arg;
        while (*p == ' ') p++;
        const int ok1 = (*p == '-') || (*p >= '0' && *p <= '9');
        const int w = ok1 ? atoi_simple(p) : 0;
        if (ok1) { if (*p == '-') p++; while (*p >= '0' && *p <= '9') p++; }
        while (*p == ' ') p++;
        const int ok2 = (*p == '-') || (*p >= '0' && *p <= '9');
        const int h = ok2 ? atoi_simple(p) : 0;
        if (ok1 && ok2) (void)st_action_resize(a, w, h);
        else printf("[STORE] task FAILED cmd=resize reason=no-arg\n");
    } else if (starts_with(line, "remove")) {
        if (arg[0]) (void)st_action_remove(a, arg);
        else printf("[STORE] task FAILED cmd=remove reason=no-arg\n");
    } else if (starts_with(line, "open")) {
        (void)st_action_open(a, arg);
    } else if (starts_with(line, "close")) {
        if (a->detail) { a->detail = 0; st_dirty_add(&a->dirty, ST_LIST_X, ST_LIST_Y, ST_LIST_W(a), ST_LIST_H(a)); }
        printf("[STORE] task close detail=0\n");
    } else if (starts_with(line, "log")) {
        st_ui_layout_log(a);
    } else if (starts_with(line, "kwfocus")) {
        /* ★ v0.12.20：把键盘焦点给搜索框 —— 走的是**鼠标点击**同一条路（st_click 外壳），
         *   所以真点一下搜索框的行为与这条任务行逐字一致。 */
        (void)st_click(a, ST_SEARCH_X + 60, ST_SEARCH_Y + ST_SEARCH_H / 2);
        printf("[STORE] task kwfocus=%d\n", a->kwfocus);
    } else if (starts_with(line, "type")) {
        /* ★ v0.12.20：逐字符走 st_key() —— 与内核送来的 V64_EV_KEY_DOWN 同一个入口
         *   （内核 ev64_key_press64 给的 code 就是解码后的字符，见 st_input.c 的键盘段）。
         *   这条能证明"字符插入/退格/光标/回车搜索"整条链路；
         *   它**不**证明"真实 PS/2 键 -> 焦点进程"那一段（那段由内核既有测试覆盖）。 */
        int n = 0, ok = 0;
        while (arg[n]) { (void)st_key(a, (uint32_t)(unsigned char)arg[n]); n++; ok++; }
        printf("[STORE] task type chars=%d ok=%d kw=%s caret=%d\n", n, ok, a->m.kw, a->kwcaret);
    } else if (starts_with(line, "key")) {
        /* 单个特殊键：bs / enter / left / right / esc / down / up（名字 -> 键码） */
        uint32_t code = 0;
        if (starts_with(arg, "bs"))          code = 0x08;
        else if (starts_with(arg, "enter"))  code = 0x0A;
        else if (starts_with(arg, "left"))   code = V64_KEY_LEFT;
        else if (starts_with(arg, "right"))  code = V64_KEY_RIGHT;
        else if (starts_with(arg, "esc"))    code = V64_KEY_ESC;
        else if (starts_with(arg, "down"))   code = V64_KEY_DOWN;
        else if (starts_with(arg, "up"))     code = V64_KEY_UP;
        else if (arg[0])                     code = (uint32_t)(unsigned char)arg[0];
        if (code) (void)st_key(a, code);
        printf("[STORE] task key=%s code=%u kw=%s caret=%d\n", arg, (unsigned)code, a->m.kw, a->kwcaret);
    } else if (starts_with(line, "done")) {
        a->task_done = 1;
        printf("[STORE] task done lines=%d top=%d sel=%d detail=%d\n",
               a->task_line, a->m.top, a->m.sel, a->detail);
        (void)fflush(0);

        a->quit = 1;
    } else {
        printf("[STORE] task line=%d cmd=%s unknown\n", a->task_line, line);
    }
}
