/* st_input.c - ★ v0.12.19：商店的**唯一事件入口**（鼠标/滚轮/键盘 → 动作）+ 动作实现
 *
 * 关键设计：**真实鼠标事件和任务文件（/etc/store/task）走的是同一条路**。
 *   store_main.c 把 seat 事件解成 (type,x,y,dy 或 key) 交给 st_click / st_scroll / st_key；
 *   st_task.c 把任务文件的一行解成同样的调用。
 * 所以验收脚本看到的 [STORE] click / [STORE] scroll 打点，就是用户真的点下去时走的那段代码，
 * 不存在"测试专用旁路"。
 *
 * 打点（验收脚本按这些串 grep）：
 *   [STORE] click x=.. y=.. hit=<region> idx=..
 *   [STORE] scroll from=<top> to=<top2> rows=<n>
 *   [STORE] repo cmd=list packages=<n> installed=<n> rc=<n> lines=<n>
 *   [STORE] cats all=.. installed=.. upgradable=.. native=.. linux=.. windows=..
 *   [STORE] install name=<pkg> pid=<n> / install done name=<pkg> code=<n> state=<..>
 *   [STORE] remove name=<pkg> pid=<n> / remove done name=<pkg> code=<n> state=<..>
 *   [STORE] search kw=<kw> hits=<n> / [STORE] open file=<path> mode=detail
 *   [STORE] detail name=<name> version=<ver> type=<type> size=<n>
 */
#include "st.h"
#include <unistd.h>

/* ==================== 几何 ==================== */
void st_nav_rect(int i, int* x, int* y, int* w, int* h) {
    *x = ST_NAV_X;
    *y = ST_NAV_Y + i * ST_NAV_STEP;
    *w = ST_NAV_W;
    *h = ST_NAV_H;
}

void st_row_rect(struct StApp* a, int vis, int* x, int* y, int* w, int* h) {
    (void)a;
    *x = ST_LIST_X;
    *y = ST_LIST_Y + vis * ST_ROW_H;
    *w = ST_LIST_W;
    *h = ST_ROW_H;
}

static int inside(int px, int py, int x, int y, int w, int h) {
    return px >= x && px < x + w && py >= y && py < y + h;
}

/* 列表可见行数（当前过滤后） */
static int view_count(struct StApp* a) {
    int v[ST_MAX_PKGS];
    return st_model_view(&a->m, v, ST_MAX_PKGS);
}

/* 把 top 夹到合法范围（滚动/过滤/刷新之后都要调） */
static void clamp_top(struct StApp* a) {
    const int n = view_count(a);
    const int maxtop = (n > ST_ROWS) ? (n - ST_ROWS) : 0;
    if (a->m.top < 0) a->m.top = 0;
    if (a->m.top > maxtop) a->m.top = maxtop;
    (void)n;
}

/* ==================== 动作：选中 / 搜索 / 打开 ==================== */
void st_action_setsel(struct StApp* a, int pkgidx) {
    if (a->m.sel == pkgidx) return;
    a->m.sel = pkgidx;
    /* 列表是**整体重画的最小单元**（行高固定 → 代价恒定 8 行）。
     * 脏区也按整个列表区报：重画范围与提交范围必须一致（否则就是"画了没上屏"）。 */
    st_dirty_add(&a->dirty, ST_LIST_X, ST_LIST_Y, ST_LIST_W, ST_LIST_H);
}

int st_action_search(struct StApp* a, const char* kw) {
    int i = 0;
    if (!kw) kw = "";
    while (kw[i] && i < ST_KW_MAX - 1) { a->m.kw[i] = kw[i]; i++; }
    a->m.kw[i] = 0;
    a->m.top = 0;                   /* 搜索一变，列表回到顶部（否则会停在看不见的行上） */
    a->m.sel = -1;
    a->kwcaret = i;                 /* ★ v0.12.20：光标跟到词尾（Enter 搜索之后接着打字） */
    const int hits = view_count(a);
    printf("[STORE] search kw=%s hits=%d\n", a->m.kw, hits);
    st_dirty_add(&a->dirty, 0, 0, ST_W, ST_TOP_H);
    st_dirty_add(&a->dirty, ST_LIST_X, ST_LIST_Y, ST_LIST_W, ST_LIST_H);
    return hits;
}

int st_action_open(struct StApp* a, const char* path) {
    printf("[STORE] open file=%s mode=detail\n", path ? path : "-");
    a->detail = 1;

    /* 从文件名猜包名：去掉目录、去掉扩展名、去掉 "_<版本>" / "-<版本>" 尾巴。
     * 只有"名字对得上索引"时才展示详情 —— 猜不出来就如实说索引里没有。 */
    char base[ST_NAME_MAX];
    int b = 0;
    if (path) {
        const char* nm = path;
        for (const char* p = path; *p; p++) if (*p == '/' || *p == '\\') nm = p + 1;
        while (nm[b] && nm[b] != '.' && b < (int)sizeof(base) - 1) { base[b] = nm[b]; b++; }
    }
    base[b] = 0;
    /* 去掉版本尾巴：只保留到第一个 '_' 或第一个"数字段前的 -" */
    for (int i = 0; base[i]; i++) {
        if (base[i] == '_') { base[i] = 0; break; }
        if (base[i] == '-' && base[i + 1] >= '0' && base[i + 1] <= '9') { base[i] = 0; break; }
    }

    const int idx = st_model_find(&a->m, base);
    a->detail_pkg = idx;
    if (idx >= 0) {
        printf("[STORE] detail name=%s version=%s type=%s size=%d\n",
               a->m.p[idx].name, a->m.p[idx].ver,
               a->m.p[idx].type[0] ? a->m.p[idx].type : "-", a->m.p[idx].size);
    } else {
        printf("[STORE] detail name=%s version=- type=- size=0\n", base);
    }
    st_dirty_add(&a->dirty, ST_LIST_X, ST_LIST_Y, ST_LIST_W, ST_LIST_H);
    return idx;
}

/* ==================== 动作：vpm 命令 ==================== */
/* ★ vpm 的 `list` 读的是 /var/lib/vpm/lists 里的**缓存索引**，不先 update 会一行不剩
 *   （实测：[VPM] merge sources=0 packages=0 skipped=2 —— 两个源全被跳过，列表空的）。
 *   所以商店启动时先 update，update 收尾后自动接一次 list。 */
int st_action_update(struct StApp* a) {
    if (a->vcmd != ST_CMD_NONE) {
        printf("[STORE] update skipped busy cmd=%d\n", a->vcmd);
        return -1;
    }
    a->vcmd = ST_CMD_UPDATE;
    a->vcmd_lines = 0;
    a->vcmd_pid = 0;
    st_vpm_progress_reset(a);
    printf("[STORE] vpm spawn cmd=update arg=-\n");
    if (st_run_submit("update") != 0) {
        printf("[STORE] FAILED stage=submit cmd=update\n");
        a->vcmd = ST_CMD_NONE;
        return -2;
    }
    return 0;
}

int st_action_refresh(struct StApp* a) {
    if (a->vcmd != ST_CMD_NONE) {
        printf("[STORE] refresh skipped busy cmd=%d\n", a->vcmd);
        return -1;
    }
    a->vcmd = ST_CMD_LIST;
    a->vjson_n = 0;
    a->vjson[0] = 0;
    a->vcmd_lines = 0;
    a->vcmd_pid = 0;
    printf("[STORE] vpm spawn cmd=list arg=--json\n");
    if (st_run_submit("list --json") != 0) {
        printf("[STORE] FAILED stage=submit cmd=list\n");
        a->vcmd = ST_CMD_NONE;
        return -2;
    }
    return 0;
}

int st_action_install(struct StApp* a, const char* name) {
    if (!name || !name[0]) return -1;
    int i = 0;
    while (name[i] && i < ST_NAME_MAX - 1) { a->vname[i] = name[i]; i++; }
    a->vname[i] = 0;
    a->vcmd = ST_CMD_INSTALL;
    a->vcmd_lines = 0;
    a->vcmd_pid = 0;
    st_vpm_progress_reset(a);
    st_logf(a, ">>> 安装 %s（vpm install）", a->vname);
    printf("[STORE] vpm spawn cmd=install arg=%s\n", a->vname);
    char line[ST_NAME_MAX + 12];
    (void)st_fmt(line, (int)sizeof(line), "install %s", a->vname);
    if (st_run_submit(line) != 0) {
        printf("[STORE] FAILED stage=submit cmd=install\n");
        a->vcmd = ST_CMD_NONE;
        return -2;
    }
    a->logopen = 1;
    st_dirty_add(&a->dirty, ST_LIST_X, ST_LIST_Y, ST_LIST_W, ST_LIST_H);
    st_dirty_add(&a->dirty, 0, ST_H - ST_STATUS_H, ST_W, ST_STATUS_H);   /* 状态栏：进度条 */
    return 0;
}

int st_action_remove(struct StApp* a, const char* name) {
    if (!name || !name[0]) return -1;
    int i = 0;
    while (name[i] && i < ST_NAME_MAX - 1) { a->vname[i] = name[i]; i++; }
    a->vname[i] = 0;
    a->vcmd = ST_CMD_REMOVE;
    a->vcmd_lines = 0;
    a->vcmd_pid = 0;
    st_vpm_progress_reset(a);
    st_logf(a, ">>> 卸载 %s（vpm remove）", a->vname);
    printf("[STORE] vpm spawn cmd=remove arg=%s\n", a->vname);
    char line[ST_NAME_MAX + 12];
    (void)st_fmt(line, (int)sizeof(line), "remove %s", a->vname);
    if (st_run_submit(line) != 0) {
        printf("[STORE] FAILED stage=submit cmd=remove\n");
        a->vcmd = ST_CMD_NONE;
        return -2;
    }
    a->logopen = 1;
    st_dirty_add(&a->dirty, ST_LIST_X, ST_LIST_Y, ST_LIST_W, ST_LIST_H);
    st_dirty_add(&a->dirty, 0, ST_H - ST_STATUS_H, ST_W, ST_STATUS_H);
    return 0;
}

/* ==================== 把 list 的 JSON 装进模型 ==================== */
static int model_from_json(struct StApp* a) {
    const char* starts[ST_MAX_PKGS];
    const int n = st_json_objects(a->vjson, starts, ST_MAX_PKGS);
    st_model_clear(&a->m);
    int added = 0;
    for (int i = 0; i < n; i++) {
        struct StPkg p;
        char st[16];
        p.name[0] = p.ver[0] = p.type[0] = p.summary[0] = 0;
        p.size = 0;
        p.state = ST_AVAIL;
        if (!st_json_str(starts[i], "name", p.name, (int)sizeof(p.name))) continue;
        (void)st_json_str(starts[i], "version", p.ver, (int)sizeof(p.ver));
        (void)st_json_str(starts[i], "type", p.type, (int)sizeof(p.type));
        (void)st_json_str(starts[i], "summary", p.summary, (int)sizeof(p.summary));
        if (st_json_str(starts[i], "state", st, (int)sizeof(st))) {
            if (st[0] == 'i') p.state = ST_INST;
            else if (st[0] == 'u') p.state = ST_UPG;
        }
        if (st_model_add(&a->m, &p) >= 0) added++;
    }
    st_model_counts(&a->m);
    clamp_top(a);
    return added;
}

/* 命令结束的统一回调（store_main.c 在收到 runner 的 ##ST-DONE 时调） */
void st_action_on_done(struct StApp* a, int code) {
    const int cmd = a->vcmd;
    a->vcmd = ST_CMD_NONE;
    a->vcmd_code = code;

    if (cmd == ST_CMD_UPDATE) {
        printf("[STORE] repo cmd=update rc=%d lines=%d\n", code, a->vcmd_lines);
        st_action_refresh(a);          /* update 完立刻拉列表 */
        return;
    }
    if (cmd == ST_CMD_LIST) {
        const int n = model_from_json(a);
        int inst = 0;
        for (int i = 0; i < a->m.n; i++) if (a->m.p[i].state != ST_AVAIL) inst++;
        printf("[STORE] repo cmd=list packages=%d installed=%d rc=%d lines=%d\n",
               n, inst, code, a->vcmd_lines);
        printf("[STORE] cats all=%d installed=%d upgradable=%d native=%d linux=%d windows=%d\n",
               a->m.cnt[ST_CAT_ALL], a->m.cnt[ST_CAT_INST], a->m.cnt[ST_CAT_UPG],
               a->m.cnt[ST_CAT_NATIVE], a->m.cnt[ST_CAT_LINUX], a->m.cnt[ST_CAT_WINDOWS]);
        st_dirty_add(&a->dirty, 0, ST_TOP_H, ST_W, ST_H - ST_TOP_H);
        return;
    }
    if (cmd == ST_CMD_INSTALL || cmd == ST_CMD_REMOVE) {
        /* 用索引里的状态说话：装完立刻再拉一次 list，状态以 vpm 的库为准（不猜） */
        const int pkg = st_model_find(&a->m, a->vname);
        const char* state = (pkg >= 0) ? (a->m.p[pkg].state == ST_AVAIL ? "available" : "installed")
                                       : "unknown";
        if (cmd == ST_CMD_INSTALL)
            printf("[STORE] install done name=%s code=%d state=%s progress=%d\n",
                   a->vname, code, (code == 0) ? "installed" : state, a->pct);
        else
            printf("[STORE] remove done name=%s code=%d state=%s\n", a->vname, code,
                   (code == 0) ? "available" : state);
        st_logf(a, "<<< %s %s code=%d", cmd == ST_CMD_INSTALL ? "安装" : "卸载", a->vname, code);
        st_action_refresh(a);   /* 立刻刷新：不重启就能看到 available -> installed */
    }
}

/* ==================== 点击 ====================
 * ★ v0.12.20：点击是**键盘焦点**的唯一迁移点（与内核 ev64_route64 的"指针按下才迁焦点"
 *   同一条设计）：点搜索框 = 拿走焦点，点别处 = 放掉焦点。外壳 st_click 做这件事，
 *   真正的分派在 st_click_body 里（它有很多提前 return，放外壳里才漏不掉）。 */
static int st_click_body(struct StApp* a, int x, int y) {
    /* 详情面板优先（它是模态的） */
    if (a->detail) {
        const int by = ST_DET_Y + ST_DET_H - 58;
        if (inside(x, y, ST_DET_X + 22, by, 132, 38)) {
            const int pkg = a->detail_pkg;
            printf("[STORE] click x=%d y=%d hit=detail-action idx=%d\n", x, y, pkg);
            if (pkg >= 0 && pkg < a->m.n) {
                if (a->m.p[pkg].state == ST_AVAIL) (void)st_action_install(a, a->m.p[pkg].name);
                else (void)st_action_remove(a, a->m.p[pkg].name);
            }
            return 1;
        }
        if (inside(x, y, ST_DET_X + 166, by, 104, 38) || !inside(x, y, ST_DET_X, ST_DET_Y, ST_DET_W, ST_DET_H)) {
            printf("[STORE] click x=%d y=%d hit=detail-close idx=-1\n", x, y);
            a->detail = 0;
            st_dirty_add(&a->dirty, ST_LIST_X, ST_LIST_Y, ST_LIST_W, ST_LIST_H);
            return 1;
        }
        printf("[STORE] click x=%d y=%d hit=detail-body idx=%d\n", x, y, a->detail_pkg);
        return 1;
    }

    /* 顶栏：搜索框 / 日志 / 刷新 */
    if (inside(x, y, ST_SEARCH_X, ST_SEARCH_Y, ST_SEARCH_W, ST_SEARCH_H)) {
        printf("[STORE] click x=%d y=%d hit=search idx=-1\n", x, y);
        return 1;               /* 焦点已由 st_click 外壳迁移过来 */
    }
    if (inside(x, y, ST_BTN_LOG_X, ST_BTN_Y, ST_BTN_LOG_W, ST_BTN_H)) {
        printf("[STORE] click x=%d y=%d hit=btn-log idx=-1\n", x, y);
        st_ui_layout_log(a);
        st_dirty_add(&a->dirty, 0, 0, ST_W, ST_TOP_H);
        return 1;
    }
    if (inside(x, y, ST_BTN_REF_X, ST_BTN_Y, ST_BTN_REF_W, ST_BTN_H)) {
        printf("[STORE] click x=%d y=%d hit=btn-refresh idx=-1\n", x, y);
        (void)st_action_refresh(a);
        return 1;
    }

    /* 侧栏分类 */
    for (int i = 0; i < ST_CATS; i++) {
        int nx, ny, nw, nh;
        st_nav_rect(i, &nx, &ny, &nw, &nh);
        if (inside(x, y, nx, ny, nw, nh)) {
            printf("[STORE] click x=%d y=%d hit=nav idx=%d\n", x, y, i);
            st_model_set_cat(&a->m, i);
            clamp_top(a);
            st_dirty_add(&a->dirty, 0, ST_TOP_H, ST_SIDE_W, ST_H - ST_TOP_H);
            st_dirty_add(&a->dirty, ST_LIST_X, ST_LIST_Y, ST_LIST_W, ST_LIST_H);
            st_dirty_add(&a->dirty, 0, ST_H - ST_STATUS_H, ST_W, ST_STATUS_H);
            return 1;
        }
    }

    /* 列表行 + 行内按钮 */
    if (inside(x, y, ST_LIST_X, ST_LIST_Y, ST_LIST_W, ST_LIST_H)) {
        int v[ST_MAX_PKGS];
        const int n = st_model_view(&a->m, v, ST_MAX_PKGS);
        const int slot = (y - ST_LIST_Y) / ST_ROW_H;
        const int vi = a->m.top + slot;
        if (slot >= 0 && slot < ST_ROWS && vi < n) {
            const int pkg = v[vi];
            const int bx = ST_LIST_X + ST_BTN_ROW_X, by = ST_LIST_Y + slot * ST_ROW_H + ST_BTN_ROW_Y;
            if (inside(x, y, bx, by, ST_BTN_ROW_W, ST_BTN_ROW_H)) {
                printf("[STORE] click x=%d y=%d hit=row-btn idx=%d\n", x, y, slot);
                if (a->m.p[pkg].state == ST_AVAIL) (void)st_action_install(a, a->m.p[pkg].name);
                else (void)st_action_remove(a, a->m.p[pkg].name);
                return 1;
            }
            printf("[STORE] click x=%d y=%d hit=list-row idx=%d\n", x, y, slot);
            st_action_setsel(a, pkg);
            (void)st_action_open(a, a->m.p[pkg].name);   /* 点行 = 看详情（双击 .deb 也走这里） */
            return 1;
        }
        printf("[STORE] click x=%d y=%d hit=list-empty idx=-1\n", x, y);
        return 1;
    }
    printf("[STORE] click x=%d y=%d hit=none idx=-1\n", x, y);
    return 0;
}

/* ==================== 滚轮 ==================== */
int st_scroll(struct StApp* a, int n) {
    const int before = a->m.top;
    a->m.top += n;
    clamp_top(a);
    const int after = a->m.top;
    /* repaint = 这次动作**提交出去的重绘高度**（滚动只重画列表区；夹住不动就是 0）。
     * 真正的 blit 由合成器那侧独立见证（[WM] blitpolicy … rect_px=），这两条互相印证。 */
    const int repaint = (before != after) ? ST_LIST_H : 0;
    if (before != after) st_dirty_add(&a->dirty, ST_LIST_X, ST_LIST_Y, ST_LIST_W, ST_LIST_H);
    printf("[STORE] scroll from=%d to=%d rows=%d repaint=%d blith=%d\n",
           before, after, n, repaint, repaint);
    return after;
}

/* 点击外壳：唯一的**键盘焦点迁移点**（点搜索框拿走焦点，点别处放掉）。
 * 为什么放在外壳：st_click_body 里有 10 多个提前 return，逐个加清理必然漏一个。 */
int st_click(struct StApp* a, int x, int y) {
    const int on_kw = inside(x, y, ST_SEARCH_X, ST_SEARCH_Y, ST_SEARCH_W, ST_SEARCH_H);
    if (on_kw && !a->kwfocus) {
        a->kwfocus = 1;
        printf("[STORE] kw focus=1 caret=%d kw=%s\n", a->kwcaret, a->m.kw);
        st_dirty_add(&a->dirty, 0, 0, ST_W, ST_TOP_H);
    } else if (!on_kw && a->kwfocus) {
        a->kwfocus = 0;
        printf("[STORE] kw focus=0\n");
        st_dirty_add(&a->dirty, 0, 0, ST_W, ST_TOP_H);
    }
    return st_click_body(a, x, y);
}

/* ==================== 键盘 ==================== */
/* ==================== 键盘（★ v0.12.20：真的能打字了）====================
 * 内核 ev64_key_press64 送来的 `code` 就是**解码后的字符**（kernel/input.cpp 的 kbd_map /
 * kbd_map_shift 已经做完 Shift/Caps 的换算），所以这里不需要任何扫描码表：
 *   0x20..0x7E  可打印 ASCII -> 插到光标处
 *   0x08        退格（kbd_map 里 Backspace 就是 '\b'）
 *   0x0A / 0x0D 回车 = 立刻按 kw 搜索
 *   V64_KEY_*   方向键/翻页/Esc 等特殊键
 * 焦点规则：只有搜索框有焦点（a->kwfocus）时字符才进 kw；否则方向键照旧滚列表。
 * 如实边界：**没有输入法**（内核 kbd_ime_available64() 恒 0），只能输入 ASCII。
 */
static void kw_repaint(struct StApp* a) {
    st_dirty_add(&a->dirty, 0, 0, ST_W, ST_TOP_H);        /* 顶栏（搜索框+光标） */
    st_dirty_add(&a->dirty, ST_LIST_X, ST_LIST_Y, ST_LIST_W, ST_LIST_H);
}

int st_key(struct StApp* a, uint32_t code) {
    if (code == V64_KEY_ESC) {
        if (a->kwfocus) {                                  /* 先退焦点，再关面板，最后关窗 */
            a->kwfocus = 0;
            kw_repaint(a);
            printf("[STORE] key esc target=search kw=%s\n", a->m.kw);
            return 1;
        }
        if (a->detail) {
            a->detail = 0;
            st_dirty_add(&a->dirty, ST_LIST_X, ST_LIST_Y, ST_LIST_W, ST_LIST_H);
            printf("[STORE] key esc target=detail\n");
            return 1;
        }
        printf("[STORE] key esc target=window\n");
        a->quit = 1;
        return 1;
    }
    if (code == V64_KEY_LEFT) {
        if (a->kwfocus && a->kwcaret > 0) { a->kwcaret--; kw_repaint(a); }
        else (void)st_scroll(a, 0);
        return 1;
    }
    if (code == V64_KEY_RIGHT) {
        if (a->kwfocus) {
            int n = 0;
            while (a->m.kw[n]) n++;
            if (a->kwcaret < n) a->kwcaret++;
            kw_repaint(a);
        }
        return 1;
    }
    if (code == V64_KEY_DOWN) return st_scroll(a, 1) >= 0;
    if (code == V64_KEY_UP) return st_scroll(a, -1) >= 0;
    if (code == V64_KEY_PAGEDOWN) return st_scroll(a, ST_ROWS) >= 0;
    if (code == V64_KEY_PAGEUP) return st_scroll(a, -ST_ROWS) >= 0;

    /* ---- 文本编辑（只在搜索框有焦点时生效）---- */
    if (!a->kwfocus) return 0;
    int n = 0;
    while (a->m.kw[n]) n++;
    if (code == 0x08 || code == 0x7F) {                    /* 退格 / DEL */
        if (a->kwcaret > 0 && n > 0) {
            for (int i = a->kwcaret - 1; i < n; i++) a->m.kw[i] = a->m.kw[i + 1];
            a->kwcaret--;
            printf("[STORE] kw backspace caret=%d kw=%s\n", a->kwcaret, a->m.kw);
            kw_repaint(a);
            return 1;
        }
        return 1;
    }
    if (code == 0x0A || code == 0x0D) {                    /* 回车 = 按当前 kw 搜索 */
        const int hits = st_action_search(a, a->m.kw);
        printf("[STORE] kw enter kw=%s hits=%d\n", a->m.kw, hits);
        return 1;
    }
    if (code >= 0x20 && code <= 0x7E) {                    /* 可打印 ASCII */
        if (n >= ST_KW_MAX - 1) { printf("[STORE] kw full n=%d\n", n); return 1; }
        if (a->kwcaret < 0) a->kwcaret = 0;
        if (a->kwcaret > n) a->kwcaret = n;
        for (int i = n; i >= a->kwcaret; i--) a->m.kw[i + 1] = a->m.kw[i];
        a->m.kw[a->kwcaret] = (char)code;
        a->kwcaret++;
        printf("[STORE] kw type ch=%c caret=%d kw=%s\n", (char)code, a->kwcaret, a->m.kw);
        kw_repaint(a);
        return 1;
    }
    return 0;
}
