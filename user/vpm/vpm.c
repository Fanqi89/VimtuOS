/* vpm.c - vpm 命令行前端（工程一：原生完整包管理器）
 *
 * 这一层只做三件事，算法都在别的模块里：
 *   1) 命令分派（update / list / search / info / install / remove / verify / sources / recover / selftest
 *      + 无参数时的**任务文件模式**，见 task_run）；
 *   2) 安装/卸载的**编排顺序**（唯一"顺序正确才算对"的地方）：
 *        载库 -> 定位包 -> 依赖闭包+拓扑排序 -> 冲突 -> 空间 -> 整包校验
 *        -> 事务开始 -> 逐级建目录(每个新目录记 MKDIR) -> 每个目标文件记 BACKUP 或 CREAT
 *        -> 解包落盘(每个文件写完读回比 sha256) -> 注册表(记 APPEND) -> 写库(先 BACKUP 库文件)
 *        -> 事务提交；**任何一步失败一律 rollback，并把内存里的库重新读一遍**；
 *   3) 人机接口：进度文件（GUI 轮询）、JSON 输出（GUI 列表）、退出码 = VP_E_*（脚本用）。
 *
 * 为什么写库放在事务最后、且写库前先 BACKUP 库文件：
 *   库是唯一真源。崩在写库之前 -> 旧库还在，回滚只需删新文件；
 *   崩在写库途中（写库本身是 tmp + 回读 + 替换）-> 没有 COMMIT 就得把库也恢复回去，
 *   所以库文件本身必须进事务的 BACKUP 清单，否则会出现"文件已删、库却记着装着"的鬼状态。
 *
 * 为什么进度走**文件**而不是 IPC：GUI 是 fork/exec 出 vpm 子进程的，没有共享内存句柄；
 *   200 字节文本 + 原子替换足够，而且它同时是**验收证据**（串口之外的第二现场）。
 *
 * 铁律（见 vpm.h）：一行日志只准一次 write；大缓冲一律 vp_map；栈上不许放 >1 KiB。
 */
#include "vpm.h"
#include "vp_idx.h"   /* ★ v0.14.0：list --json / page / search 直接按偏移读落盘索引（唯一真源） */

/* ==================== 输出（整行一次 write） ==================== */
static void out_raw(const char* s, int n) { (void)vp_write(1, s, (long)n); }

/* 极简格式化输出：只支持 %s %d %c %%（够用且不可能写错）。
 * 为什么不直接用 vp_fmt：va_list 转发在 freestanding 下要再包一层，
 * 而这里的用法只有这四种，手写反而更小更安全。 */
static void out_line(const char* fmt, ...) {
    char b[512];
    int o = 0;
    va_list ap;
    va_start(ap, fmt);
    const char* f = fmt;
    while (*f && o < (int)sizeof(b) - 2) {
        if (*f != '%') { b[o++] = *f++; continue; }
        f++;
        if (*f == 's') {
            const char* s = va_arg(ap, const char*);
            if (!s) s = "-";
            while (*s && o < (int)sizeof(b) - 2) b[o++] = *s++;
            f++;
        } else if (*f == 'd') {
            char t[24];
            vp_fmt(t, (int)sizeof(t), "%d", va_arg(ap, int));
            for (int i = 0; t[i] && o < (int)sizeof(b) - 2; i++) b[o++] = t[i];
            f++;
        } else if (*f == 'c') {
            b[o++] = (char)va_arg(ap, int);
            f++;
        } else if (*f == '%') {
            b[o++] = '%';
            f++;
        } else {
            b[o++] = '%';
            if (*f && o < (int)sizeof(b) - 2) b[o++] = *f;
            if (*f) f++;
        }
    }
    va_end(ap);
    b[o++] = '\n';
    out_raw(b, o);
}

/* ==================== 进度（文件 + 可选的标准输出协议行）====================
 * ★ v0.12.20（并发修复，见 docs/handover/HANDOVER_v01220_flock_threads.md §2）：
 *   原来**只有**进度文件一条路，于是应用商店必须每 150 ms 开一次
 *   /var/lib/vpm/progress 去读 —— 那是一次真实的磁盘/VFS 访问，而 vpm 同时在同一个卷上
 *   写包文件与状态库。实测约 1/6 次 install 返回 VP_E_IO(11)，随后那条命令被残留 journal
 *   卡成 VP_E_TXN(14)（v0.12.19 交接单 §3 登记的就是它）。
 *   现在多给一条**零磁盘**的路：带 --machine-progress 时，每个阶段额外在 stdout 打一行
 *     `##ST-PROG <phase> <pct> <name>`
 *   stdout 就是商店早就接着的那条管道（runner -> 父进程），所以商店**一次盘都不用读**
 *   就能显示进度。文件仍然照写（终端用户 `cat /var/lib/vpm/progress`、外部工具要靠它），
 *   但**商店不再读它** —— 并发窗口从"每次 install 几十次"降到 0。
 *   为什么用独立开关而不是"一律打"：不加开关时 vpm 的输出必须保持人话（CLI 用户不该
 *   看见协议行），而且商店的 `repo cmd=... lines=N` 判据数的是**非协议行** —— 协议行会被
 *   截走，所以 lines 计数不受影响。
 */
static int g_machine_prog = 0;

void vp_progress(const char* phase, int pct, const char* name) {
    char path[VP_MAX_PATH];
    char b[256];
    const int p = pct < 0 ? 0 : (pct > 100 ? 100 : pct);
    if (g_machine_prog) {
        /* 协议行：不带 '[' 前缀、单行、由 out_line 一次写出去（一行一次 write） */
        out_line("##ST-PROG %s %d %s", phase ? phase : "-", p, name ? name : "-");
    }
    if (vp_path(path, (int)sizeof(path), g_root, VP_FILE_PROGRESS) != 0) return;
    const int o = vp_fmt(b, (int)sizeof(b), "phase=%s pct=%d name=%s\n",
                         phase ? phase : "-", p, name ? name : "-");
    (void)vp_write_file(path, (const unsigned char*)b, o);
}

int vp_progress_read(char* phase, int phasecap, int* pct, char* name, int namecap) {
    char path[VP_MAX_PATH];
    unsigned char b[256];
    if (vp_path(path, (int)sizeof(path), g_root, VP_FILE_PROGRESS) != 0) return 0;
    const int n = vp_read_file(path, b, (int)sizeof(b) - 1);
    if (n <= 0) return 0;
    b[n] = 0;
    char* s = (char*)b;
    int p = 0;
    if (phase && phasecap > 0) phase[0] = 0;
    if (name && namecap > 0) name[0] = 0;
    if (vp_starts(s, "phase=")) {
        s += 6;
        int i = 0;
        while (s[i] && s[i] != ' ' && i < phasecap - 1) { phase[i] = s[i]; i++; }
        phase[i] = 0;
        s += i;
    }
    if (vp_starts(s, " pct=")) p = vp_atoi(s + 5);
    if (pct) *pct = p;
    {
        const char* q = s;
        while (*q && !vp_starts(q, " name=")) q++;
        if (*q) {
            q += 6;
            int i = 0;
            while (q[i] && q[i] != '\n' && i < namecap - 1) { name[i] = q[i]; i++; }
            name[i] = 0;
        }
    }
    return 1;
}

/* ==================== 应用注册表 /etc/apps.json ====================
 * 格式真源 = kernel/app64.h：**一行一条 JSON 对象**，行样子与 user/store/vs_pkg.c 逐字一致：
 *   {"name":"<显示名>","en":"<包名>","exec":"<路径>","icon":"<图标>","alias":"","id":-1,
 *    "builtin":0,"desktop":<0|1>,"x":0,"y":0}
 * 铁律：只增删自己那一条，**其余行逐字节原样保留**（整表重写会吃掉别人的桌面位置 x/y）。 */
#define VP_APPS_MAX_BYTES (128 * 1024)

static void json_esc_put(char* dst, int cap, int* o, const char* s) {
    if (!s) return;
    for (int i = 0; s[i] && *o < cap - 2; i++) {
        const unsigned char c = (unsigned char)s[i];
        if (c == '"' || c == '\\') { dst[(*o)++] = '\\'; dst[(*o)++] = (char)c; }
        else if (c == '\n') { dst[(*o)++] = '\\'; dst[(*o)++] = 'n'; }
        else if (c < 0x20) { /* 控制字符丢弃 */ }
        else dst[(*o)++] = (char)c;
    }
}

/* 这一行是不是 name/exec 指定那一条（与 vs_pkg.c 的 reg_line_is 同语义：name / en / exec 任一相等即命中）*/
static int reg_line_matches(const char* line, int n, const char* name, const char* exec) {
    int i = 0;
    while (i < n) {
        if (line[i] != '"') { i++; continue; }
        int k = i + 1, ke = k;
        while (ke < n && line[ke] != '"') ke++;
        if (ke + 1 < n && line[ke + 1] == ':') {
            int v = ke + 2;
            if (v < n && line[v] == '"') {
                v++;
                int ve = v;
                while (ve < n && line[ve] != '"') ve++;
                const int klen = ke - k;
                const int vlen = ve - v;
                const int is_name = (klen == 4 && line[k] == 'n' && line[k + 1] == 'a' && line[k + 2] == 'm' && line[k + 3] == 'e');
                const int is_en = (klen == 2 && line[k] == 'e' && line[k + 1] == 'n');
                const int is_exec = (klen == 4 && line[k] == 'e' && line[k + 1] == 'x' && line[k + 2] == 'e' && line[k + 3] == 'c');
                const char* want = is_exec ? exec : name;
                if ((is_name || is_en || is_exec) && want && want[0]) {
                    const int wl = vp_strlen(want);
                    if (wl == vlen) {
                        int same = 1;
                        for (int j = 0; j < wl; j++) if (line[v + j] != want[j]) { same = 0; break; }
                        if (same) return 1;
                    }
                }
                i = ve + 1;
                continue;
            }
        }
        i = ke + 1;
    }
    return 0;
}

static int registry_apply(const char* name, const char* display, const char* exec,
                          const char* icon, int remove, char* err, int errcap) {
    unsigned char* in = (unsigned char*)vp_map(VP_APPS_MAX_BYTES);
    unsigned char* out = (unsigned char*)vp_map(VP_APPS_MAX_BYTES);
    char path[VP_MAX_PATH];
    if (!in || !out) { vp_fmt(err, errcap, "registry nomem"); return VP_E_NOMEM; }
    if (vp_path(path, (int)sizeof(path), g_root, VP_APPS_PATH) != 0) {
        vp_fmt(err, errcap, "registry path too long");
        return VP_E_PATH;
    }
    const int got = vp_read_file(path, in, VP_APPS_MAX_BYTES - 1);
    const int have = (got > 0) ? got : 0;
    if (got == -2) { vp_fmt(err, errcap, "apps.json > %d bytes", VP_APPS_MAX_BYTES); return VP_E_NOMEM; }
    if (have > 0) in[have] = 0;
    /* 改写已有文件 -> 事务里必须先备份它（否则回滚不回原来的菜单条目）*/
    if (have > 0) (void)vp_txn_note_append(VP_APPS_PATH);

    int o = 0, kept = 0, dropped = 0;
    for (int i = 0; i < have;) {
        int e = i;
        while (e < have && in[e] != '\n') e++;
        const int ln = e - i;
        const int blank = (ln <= 0) || ((char)in[i] == '\r');
        if (!blank && !reg_line_matches((const char*)in + i, ln, name, exec)) {
            if (o + ln + 1 >= VP_APPS_MAX_BYTES) { vp_fmt(err, errcap, "apps.json overflow"); return VP_E_NOMEM; }
            for (int k = 0; k < ln; k++) out[o++] = in[i + k];
            out[o++] = '\n';
            kept++;
        } else if (!blank) {
            dropped++;
        }
        i = e + 1;
    }
    if (!remove) {
        if (o + 768 >= VP_APPS_MAX_BYTES) { vp_fmt(err, errcap, "apps.json overflow"); return VP_E_NOMEM; }
        /* 引号就在这里加：json_esc_put 只做转义与拷贝，不负责包围引号。
         * 实测踩过：漏了引号 -> 写出去是 {"name":Greeter,...}，内核 app64 的扫描器认的是
         * 字符串值，整行作废，卸载时按 "en":"x" 匹配也会失败。 */
        o += vp_fmt((char*)out + o, VP_APPS_MAX_BYTES - o, "{\"name\":\"");
        json_esc_put((char*)out, VP_APPS_MAX_BYTES, &o, (display && display[0]) ? display : name);
        o += vp_fmt((char*)out + o, VP_APPS_MAX_BYTES - o, "\",\"en\":\"");
        json_esc_put((char*)out, VP_APPS_MAX_BYTES, &o, name);
        o += vp_fmt((char*)out + o, VP_APPS_MAX_BYTES - o, "\",\"exec\":\"");
        json_esc_put((char*)out, VP_APPS_MAX_BYTES, &o, exec ? exec : "");
        o += vp_fmt((char*)out + o, VP_APPS_MAX_BYTES - o, "\",\"icon\":\"");
        json_esc_put((char*)out, VP_APPS_MAX_BYTES, &o, icon ? icon : "");
        o += vp_fmt((char*)out + o, VP_APPS_MAX_BYTES - o,
                    "\",\"alias\":\"\",\"id\":-1,\"builtin\":0,\"desktop\":1,\"x\":0,\"y\":0}\n");
    }
    const int wr = vp_write_file(path, out, o);
    if (wr != 0) { vp_fmt(err, errcap, "registry write rc=%d", wr); return VP_E_IO; }
    vp_log(VP_TAG, "registry %s path=%s name=%s exec=%s kept=%d dropped=%d bytes=%d",
           remove ? "remove" : "append", VP_APPS_PATH, name ? name : "-",
           (exec && exec[0]) ? exec : "-", kept, dropped, o);
    return VP_OK;
}

int vp_registry_add(const char* name, const char* display, const char* exec, const char* icon,
                    char* err, int errcap) {
    return registry_apply(name, display, exec, icon, 0, err, errcap);
}

int vp_registry_remove(const char* name, char* err, int errcap) {
    return registry_apply(name, 0, 0, 0, 1, err, errcap);
}

/* ==================== 路径小工具 ==================== */
static int dst_of(const char* rel, char* out, int cap) {
    char p2[VP_MAX_PATH + 2];
    vp_fmt(p2, (int)sizeof(p2), "/%s", rel);
    return vp_path(out, cap, g_root, p2);
}

/* 逐级建目录；**新建的每一个都记进事务**（否则回滚会留下空目录）。
 * 为什么不能只让 vp_pkg_extract 去 mkdir：那里不知道事务。 */
static int mkdirs_noted(const char* rel) {
    char cur[VP_MAX_PATH];
    int o = 0;
    for (int i = 0; rel[i]; i++) {
        if (rel[i] == '/') {
            if (o == 0) return VP_E_PATH;
            cur[o] = 0;
            char full[VP_MAX_PATH], p2[VP_MAX_PATH + 2];
            vp_fmt(p2, (int)sizeof(p2), "/%s", cur);
            if (vp_path(full, (int)sizeof(full), g_root, p2) != 0) return VP_E_PATH;
            if (!vp_isdir(full)) {
                const int rc = vp_mkdir(full, 0755);
                if (rc != 0 && !vp_isdir(full)) return VP_E_IO;
                if (rc == 0) (void)vp_txn_note_mkdir(p2);
            }
            if (o < (int)sizeof(cur) - 1) cur[o++] = '/';
        } else if (o < (int)sizeof(cur) - 1) {
            cur[o++] = rel[i];
        }
    }
    return VP_OK;
}

/* ==================== 包清单暂存区 ====================
 * 为什么必须单独一块（本轮实测抓到的**数据损坏**，不是洁癖）：
 *   vp_pkg_open 把清单写进调用方给的数组。最早直接传 g_files，于是装第 3 个包时
 *   g_files[0..n) 被覆写成第 3 个包的文件 —— 而库里第 1 个包的 file_off 还指着 [0,n)，
 *   库一落盘就变成"libcore 的 File: 行写的是 app 的文件"（实测证据：installed 里 libcore
 *   的两条 File 是 bin/app 与 usr/share/app/readme.txt）。更糟的是 verify 还会全绿，
 *   因为它照着被污染的库去比对。所以：包清单先进暂存区，装完再**追加**进 g_files 尾部，
 *   g_files 只增不改。 */
static struct VpFile* g_stage;

static struct VpFile* stage_files(void) {
    if (!g_stage) g_stage = (struct VpFile*)vp_map((long)VP_MAX_FILES * (long)sizeof(struct VpFile));
    return g_stage;
}

/* 整个文件的 sha256（流式 64 KiB 一块）*/
static int hash_file(const char* path, char out_hex65[65]) {
    const int fd = vp_open(path, VP_O_RDONLY);
    if (fd < 0) return fd;
    unsigned char* buf = (unsigned char*)vp_map(64 * 1024);
    if (!buf) { (void)vp_close(fd); return -VP_E_NOMEM; }
    struct VpSha256 s;
    vp_sha256_init(&s);
    for (;;) {
        const long n = vp_read(fd, buf, 64 * 1024);
        if (n < 0) { (void)vp_close(fd); return (int)n; }
        if (n == 0) break;
        vp_sha256_update(&s, buf, (int)n);
    }
    (void)vp_close(fd);
    vp_sha256_final(&s, out_hex65);
    return VP_OK;
}

/* ==================== 单包安装（文件已在本地） ==================== */
static int install_local_file(const char* path, const char* pkgname_hint,
                              char* err, int errcap) {
    struct VpPkgHdr h;
    struct VpFile* F = stage_files();
    int kind = 0, nfiles = 0;
    int rc;
    if (!F) { vp_fmt(err, errcap, "nomem (file manifest staging)"); return VP_E_NOMEM; }
    rc = vp_pkg_open(path, &h, F, VP_MAX_FILES, &nfiles, &kind);
    if (rc != VP_OK) {
        vp_fmt(err, errcap, "open package rc=%s", vp_err_name(rc));
        vp_log(VP_TAG, "install FAILED stage=open path=%s rc=%s", path, vp_err_name(rc));
        return rc;
    }
    const char* pname = vp_pool_str(&g_pool, h.o_name);
    const char* pver = vp_pool_str(&g_pool, h.o_ver);
    if (!vp_name_ok(pname)) {
        vp_fmt(err, errcap, "bad package name (allowed: A-Za-z0-9._+-, <=63 bytes)");
        vp_log(VP_TAG, "install FAILED stage=name pkg=%s", pname);
        return VP_E_PATH;
    }
    /* 落盘路径必须在写入前全量校验（不许写到一半才发现路径非法）*/
    for (int i = 0; i < nfiles; i++) {
        const char* rel = vp_pool_str(&g_pool, F[i].o_path);
        if (vp_rel_path_ok(rel) != VP_OK) {
            vp_fmt(err, errcap, "bad file path '%s' (file %d/%d)", rel, i + 1, nfiles);
            vp_log(VP_TAG, "install FAILED stage=pathcheck file=%d path=%s", i + 1, rel);
            return VP_E_PATH;
        }
    }
    vp_log(VP_TAG, "install pkg=%s version=%s kind=%s files=%d payload=%lld",
           pname, pver, kind == VP_KIND_DEB ? "deb" : "vpm", nfiles, h.payload_len);

    vp_progress("verify", 20, pname);
    {
        const char* want = 0;
        if (pkgname_hint && pkgname_hint[0]) {
            const int ix = vp_index_best(pkgname_hint, VP_OP_NONE, "");
            if (ix >= 0 && g_index[ix].sha256[0]) want = g_index[ix].sha256;
        }
        rc = vp_pkg_verify(path, &h, F, nfiles, want, err, errcap);
        if (rc != VP_OK) {
            vp_log(VP_TAG, "install FAILED stage=verify pkg=%s rc=%s why=%s",
                   pname, vp_err_name(rc), err);
            return rc;
        }
        vp_log(VP_TAG, "verify ok pkg=%s files=%d payload=%lld", pname, nfiles, h.payload_len);
    }

    if (!g_opts.dry_run) {
        const long long need = h.payload_len + (long long)nfiles * 512;
        const long long freeb = vp_free_bytes(g_root[0] ? g_root : "/");
        if (freeb >= 0 && need > freeb) {
            vp_fmt(err, errcap, "space: need=%lld free=%lld", need, freeb);
            vp_log(VP_TAG, "install FAILED stage=space pkg=%s need=%lld free=%lld", pname, need, freeb);
            return VP_E_SPACE;
        }
        vp_log(VP_TAG, "space need=%lld free=%lld ok=1", need, freeb);
    }
    if (g_opts.dry_run) {
        vp_log(VP_TAG, "install dry-run pkg=%s files=%d payload=%lld (no changes)",
               pname, nfiles, h.payload_len);
        return VP_OK;
    }

    /* ---- 事务开始 ---- */
    {
        char id[48];
        vp_fmt(id, (int)sizeof(id), "%s-%lld", pname, h.payload_len);
        rc = vp_txn_begin(id);
        if (rc != VP_OK) { vp_fmt(err, errcap, "txn begin rc=%s", vp_err_name(rc)); return rc; }
    }

    /* 目录 + 归属检查 + 备份/新建标记：先记日志，再落地 */
    for (int i = 0; i < nfiles; i++) {
        const char* rel = vp_pool_str(&g_pool, F[i].o_path);
        char dst[VP_MAX_PATH];
        rc = mkdirs_noted(rel);
        if (rc != VP_OK) { vp_fmt(err, errcap, "mkdir for '%s' rc=%s", rel, vp_err_name(rc)); goto fail; }
        if (dst_of(rel, dst, (int)sizeof(dst)) != 0) {
            vp_fmt(err, errcap, "path too long: %s", rel);
            rc = VP_E_PATH;
            goto fail;
        }
        /* 文件归属检查：目标已存在且属于**另一个**已装包 -> 冲突（vpkg 时代是静默覆盖）。
         * 为什么放在这里：计划里两个**全新**包的清单在 vp_conflict_check 阶段还读不到
         * （清单在包文件里），只有落盘前才有真凭据；代价是冲突在"已经开始装"之后才发现，
         * 但此时事务已开，回滚是完整的。 */
        if (vp_exists(dst)) {
            const int owner = vp_db_owner_of_file(rel);
            if (owner >= 0) {
                const char* onm = vp_pool_str(&g_pool, g_db[owner].o_name);
                if (!vp_streq(onm, pname)) {
                    vp_fmt(err, errcap, "conflict: file /%s is owned by installed package '%s'", rel, onm);
                    vp_log(VP_TAG, "install FAILED stage=file-owner pkg=%s path=/%s owner=%s",
                           pname, rel, onm);
                    rc = VP_E_CONFLICT;
                    goto fail;
                }
            }
            rc = vp_txn_note_backup(rel);
            if (rc != VP_OK) { vp_fmt(err, errcap, "backup rc=%s", vp_err_name(rc)); goto fail; }
        } else {
            rc = vp_txn_note_creat(rel);
            if (rc != VP_OK) { vp_fmt(err, errcap, "journal rc=%s", vp_err_name(rc)); goto fail; }
        }
    }

    vp_progress("extract", 45, pname);
    rc = vp_pkg_extract(path, &h, F, nfiles, 0, 0, err, errcap);
    if (rc != VP_OK) {
        vp_log(VP_TAG, "install FAILED stage=extract pkg=%s rc=%s", pname, vp_err_name(rc));
        goto fail;
    }
    for (int i = 0; i < nfiles; i++) {
        vp_log(VP_TAG, "install file path=/%s size=%lld mode=%d",
               vp_pool_str(&g_pool, F[i].o_path), F[i].size, F[i].mode);
    }

    /* 应用注册表（有 Manifest 才登记）*/
    if (h.has_manifest) {
        char defexec[VP_MAX_PATH];
        char seg[40];
        const char* exec = vp_pool_str(&g_pool, h.o_m_exec);
        if (!exec[0]) {
            (void)vp_name_to_segment(pname, seg, (int)sizeof(seg));
            vp_fmt(defexec, (int)sizeof(defexec), "/bin/%s", seg);
            exec = defexec;
        }
        vp_progress("registry", 80, pname);
        rc = vp_registry_add(pname, vp_pool_str(&g_pool, h.o_m_display), exec,
                             vp_pool_str(&g_pool, h.o_m_icon), err, errcap);
        if (rc != VP_OK) goto fail;
    } else {
        vp_log(VP_TAG, "registry skipped pkg=%s reason=no-manifest", pname);
    }

    /* 写库：先把库文件备份进事务，再原子写 */
    {
        struct VpInst* r;
        char sha[65];
        /* ★ v0.14.0：g_db 的容量是 VP_MAX_DB（4096）；VP_MAX_PKGS 已降级成索引硬保护上限，不能用。 */
        if (g_ndb >= VP_MAX_DB) {
            vp_fmt(err, errcap, "installed db full (%d)", VP_MAX_DB);
            rc = VP_E_NOMEM;
            goto fail;
        }
        r = &g_db[g_ndb];
        r->o_name = h.o_name;
        r->o_ver = h.o_ver;
        r->o_arch = h.o_arch;
        r->o_type = h.o_type;
        r->o_origin = vp_pool_put(&g_pool, (pkgname_hint && pkgname_hint[0]) ? pkgname_hint : pname, -1);
        r->o_source = vp_pool_put(&g_pool, path, -1);
        r->bytes = h.payload_len;
        /* 库里留**整包** sha256：除了 verify，"这个包当初装的是哪一份字节"也只有它能回答 */
        if (hash_file(path, sha) == VP_OK) vp_strcpy_cap(r->sha256, 65, sha);
        else r->sha256[0] = 0;
        r->nfiles = nfiles;
        r->file_off = 0;
        if (nfiles > 0) {
            int tail = 0;
            for (int k = 0; k < g_ndb; k++) {
                const int e = g_db[k].file_off + g_db[k].nfiles;
                if (e > tail) tail = e;
            }
            if (tail + nfiles > VP_MAX_FILES) {
                vp_fmt(err, errcap, "file manifest pool full (%d)", VP_MAX_FILES);
                rc = VP_E_NOMEM;
                goto fail;
            }
            for (int i = 0; i < nfiles; i++) g_files[tail + i] = F[i];
            r->file_off = tail;
        }
        r->dep_off = h.dep_off;   r->ndep = h.ndep;
        r->conf_off = h.conf_off; r->nconf = h.nconf;
        r->prov_off = h.prov_off; r->nprov = h.nprov;
        r->o_m_display = h.o_m_display;
        r->o_m_exec = h.o_m_exec;
        r->o_m_icon = h.o_m_icon;
        r->has_manifest = h.has_manifest;
        g_ndb++;

        vp_progress("db", 90, pname);
        rc = vp_txn_note_backup(VP_FILE_DB);
        if (rc != VP_OK) {
            vp_fmt(err, errcap, "backup db rc=%s", vp_err_name(rc));
            g_ndb--;
            goto fail;
        }
        rc = vp_db_save(err, errcap);
        if (rc != VP_OK) { g_ndb--; goto fail; }
    }

    vp_progress("done", 100, pname);
    rc = vp_txn_commit();
    if (rc != VP_OK) {
        vp_fmt(err, errcap, "txn commit rc=%s", vp_err_name(rc));
        vp_log(VP_TAG, "install FAILED stage=commit pkg=%s rc=%s", pname, vp_err_name(rc));
        return rc;
    }
    vp_log(VP_TAG, "install ok name=%s version=%s files=%d bytes=%lld",
           pname, pver, nfiles, h.payload_len);
    return VP_OK;

fail:
    vp_progress("rollback", 0, pname);
    {
        const int rb = vp_txn_rollback();
        char e2[128];
        vp_log(VP_TAG, "install FAILED stage=store pkg=%s rc=%s rollback=%s",
               pname, vp_err_name(rc), rb == VP_OK ? "ok" : vp_err_name(rb));
        /* 内存里的库必须重新读一遍，否则后续命令基于回滚前的假状态工作 */
        (void)vp_db_load(e2, (int)sizeof(e2));
    }
    return rc;
}

/* ==================== 名字 -> 本地包文件（必要时 HTTP 下载） ==================== */
static int fetch_by_name(const char* name, char* out_path, int cap, char* err, int errcap) {
    const int ix = vp_index_best(name, VP_OP_NONE, "");
    if (ix < 0) {
        if (vp_index_provides(name) >= 0) {
            vp_fmt(err, errcap, "'%s' is provided by another package; install the provider", name);
            return VP_E_UNKNOWN;
        }
        vp_fmt(err, errcap, "package '%s' not found in any source (run: vpm update)", name);
        return VP_E_UNKNOWN;
    }
    const char* fn = vp_pool_str(&g_pool, g_index[ix].o_file);
    const char* url = vp_pool_str(&g_pool, g_src[g_index[ix].src].o_url);
    if (!fn[0]) { vp_fmt(err, errcap, "index entry has no Filename"); return VP_E_FORMAT; }

    if (vp_starts(url, "file://")) {
        char t[VP_MAX_PATH];
        if (vp_path(out_path, cap, g_root, url + 7) != 0) { vp_fmt(err, errcap, "source path too long"); return VP_E_PATH; }
        vp_fmt(t, (int)sizeof(t), "%s/%s", out_path, fn);
        if (vp_strcpy_cap(out_path, cap, t) != 0) { vp_fmt(err, errcap, "package path too long"); return VP_E_PATH; }
        if (!vp_exists(out_path)) { vp_fmt(err, errcap, "package file missing: %s", out_path); return VP_E_IO; }
        return VP_OK;
    }
    if (vp_starts(url, "http://")) {
        char seg[40], cache_dir[VP_MAX_PATH], dst[VP_MAX_PATH], full[VP_MAX_URL + 64];
        long long got = 0;
        int rc;
        (void)vp_name_to_segment(name, seg, (int)sizeof(seg));
        if (vp_path(cache_dir, (int)sizeof(cache_dir), g_root, VP_DIR_CACHE) != 0) return VP_E_PATH;
        (void)vp_mkdir(cache_dir, 0755);
        vp_fmt(dst, (int)sizeof(dst), "%s/%s.pkg", cache_dir, seg);
        vp_fmt(full, (int)sizeof(full), "%s/%s", url, fn);
        vp_progress("fetch", 10, name);
        vp_log(VP_TAG, "fetch url=%s -> %s", full, dst);
        rc = vp_http_get_file(full, dst, &got, err, errcap);
        if (rc != VP_OK) return rc;
        vp_log(VP_TAG, "fetch ok name=%s bytes=%lld type=%s", name, got,
               vp_pool_str(&g_pool, g_src[g_index[ix].src].o_type));
        if (vp_strcpy_cap(out_path, cap, dst) != 0) return VP_E_PATH;
        return VP_OK;
    }
    vp_fmt(err, errcap, "unsupported source url '%s'", url);
    return VP_E_UNSUP;
}

/* 单文件路径的依赖检查（dpkg -i 语义：不自动装依赖，只判+报）*/
static int deps_check_hdr(const struct VpPkgHdr* h, const char* pname, char* err, int errcap) {
    for (int i = 0; i < h->ndep; i++) {
        const char* grp = vp_pool_str(&g_pool, g_ints.v[h->dep_off + i]);
        char why[192];
        if (vp_rel_satisfied_by(grp, g_db, g_ndb, g_index, g_nindex, 0, 0, why, (int)sizeof(why))) {
            vp_log(VP_TAG, "depends name=%s on=\"%s\" state=ok %s", pname, grp, why);
            continue;
        }
        if (g_opts.force_depends) {
            vp_log(VP_TAG, "depends name=%s on=\"%s\" state=forced reason=--force-depends", pname, grp);
            continue;
        }
        vp_fmt(err, errcap, "missing dependency: %s requires %s", pname, grp);
        vp_log(VP_TAG, "depends name=%s on=\"%s\" state=missing", pname, grp);
        return VP_E_DEPENDS;
    }
    return VP_OK;
}

/* ==================== 对外：装一个（名字或文件） ==================== */
int vp_install_one(const char* name_or_path, char* err, int errcap) {
    const int isfile = (vp_find(name_or_path, "/") >= 0);
    vp_log(VP_TAG, "install start arg=%s mode=%s", name_or_path, isfile ? "file" : "index");

    if (isfile) {
        char path[VP_MAX_PATH];
        struct VpPkgHdr h;
        struct VpFile* F = stage_files();
        int kind = 0, n = 0, rc;
        if (name_or_path[0] != '/') {
            vp_fmt(err, errcap, "relative package path not supported: %s", name_or_path);
            return VP_E_USAGE;
        }
        if (vp_path(path, (int)sizeof(path), g_root, name_or_path) != 0) {
            vp_fmt(err, errcap, "path too long");
            return VP_E_PATH;
        }
        if (!F) { vp_fmt(err, errcap, "nomem"); return VP_E_NOMEM; }
        rc = vp_pkg_open(path, &h, F, VP_MAX_FILES, &n, &kind);
        if (rc != VP_OK) { vp_fmt(err, errcap, "open %s rc=%s", path, vp_err_name(rc)); return rc; }
        rc = deps_check_hdr(&h, vp_pool_str(&g_pool, h.o_name), err, errcap);
        if (rc != VP_OK) return rc;
        return install_local_file(path, 0, err, errcap);
    }

    /* 索引路：闭包 + 拓扑序，然后按序逐包装（顺序 = 依赖先装）*/
    {
        const char* want[1];
        int plan[VP_MAX_PLAN];
        int nplan = 0, rc;
        want[0] = name_or_path;
        rc = vp_resolve(want, 1, plan, &nplan, err, errcap);
        if (rc != VP_OK) {
            vp_log(VP_TAG, "resolve FAILED arg=%s rc=%s why=%s", name_or_path, vp_err_name(rc), err);
            return rc;
        }
        if (nplan == 0) {
            vp_log(VP_TAG, "install skip arg=%s reason=up-to-date", name_or_path);
            return VP_OK;
        }
        {
            char seq[512];
            int o = 0;
            for (int i = 0; i < nplan && o < (int)sizeof(seq) - 40; i++) {
                o += vp_fmt(seq + o, (int)sizeof(seq) - o, "%s%s",
                            i ? "," : "", vp_pool_str(&g_pool, g_index[plan[i]].o_name));
            }
            seq[o] = 0;
            vp_log(VP_TAG, "resolve plan=%d order=%s", nplan, seq);
        }
        rc = vp_conflict_check(plan, nplan, err, errcap);
        if (rc != VP_OK) {
            vp_log(VP_TAG, "install FAILED stage=conflict rc=%s why=%s", vp_err_name(rc), err);
            return rc;
        }
        if (g_opts.dry_run) {
            for (int i = 0; i < nplan; i++) {
                vp_log(VP_TAG, "plan step=%d name=%s version=%s", i + 1,
                       vp_pool_str(&g_pool, g_index[plan[i]].o_name),
                       vp_pool_str(&g_pool, g_index[plan[i]].o_ver));
            }
            vp_log(VP_TAG, "install dry-run plan=%d (no changes)", nplan);
            return VP_OK;
        }
        for (int i = 0; i < nplan; i++) {
            const char* pn = vp_pool_str(&g_pool, g_index[plan[i]].o_name);
            char path[VP_MAX_PATH];
            rc = fetch_by_name(pn, path, (int)sizeof(path), err, errcap);
            if (rc != VP_OK) return rc;
            rc = install_local_file(path, pn, err, errcap);
            if (rc != VP_OK) return rc;
        }
        vp_log(VP_TAG, "install all ok plan=%d arg=%s", nplan, name_or_path);
    }
    return VP_OK;
}

/* ==================== 对外：卸载 ==================== */
int vp_remove_one(const char* name, char* err, int errcap) {
    const int idx = vp_db_find(name);
    int nfiles, foff, rc;
    char id[48];
    if (idx < 0) { vp_fmt(err, errcap, "not installed: %s", name); return VP_E_NOTINST; }
    {
        char why[256];
        if (vp_reverse_deps(name, why, (int)sizeof(why)) == 1) {
            vp_fmt(err, errcap, "refusing to remove %s", name);
            vp_log(VP_TAG, "remove FAILED name=%s reason=reverse-deps %s", name, why);
            return VP_E_CONFLICT;
        }
    }
    nfiles = g_db[idx].nfiles;
    foff = g_db[idx].file_off;
    vp_log(VP_TAG, "remove start name=%s version=%s files=%d", name,
           vp_pool_str(&g_pool, g_db[idx].o_ver), nfiles);
    if (g_opts.dry_run) { vp_log(VP_TAG, "remove dry-run name=%s (no changes)", name); return VP_OK; }

    vp_fmt(id, (int)sizeof(id), "rm-%s", name);
    rc = vp_txn_begin(id);
    if (rc != VP_OK) { vp_fmt(err, errcap, "txn begin rc=%s", vp_err_name(rc)); return rc; }

    for (int i = 0; i < nfiles; i++) {
        const char* rel = vp_pool_str(&g_pool, g_files[foff + i].o_path);
        char dst[VP_MAX_PATH];
        if (dst_of(rel, dst, (int)sizeof(dst)) != 0) {
            vp_fmt(err, errcap, "path too long");
            rc = VP_E_PATH;
            goto rfail;
        }
        if (!vp_exists(dst)) {
            vp_log(VP_TAG, "remove file path=/%s state=already-gone", rel);
            continue;
        }
        rc = vp_txn_note_backup(rel);
        if (rc != VP_OK) { vp_fmt(err, errcap, "backup rc=%s", vp_err_name(rc)); goto rfail; }
        if (vp_unlink(dst) != 0) { vp_fmt(err, errcap, "unlink %s failed", rel); rc = VP_E_IO; goto rfail; }
        vp_log(VP_TAG, "remove file path=/%s ok=1", rel);
    }

    if (g_db[idx].has_manifest) {
        rc = vp_registry_remove(name, err, errcap);
        if (rc != VP_OK) goto rfail;
    }
    rc = vp_txn_note_backup(VP_FILE_DB);
    if (rc != VP_OK) { vp_fmt(err, errcap, "backup db rc=%s", vp_err_name(rc)); goto rfail; }
    (void)vp_db_remove(idx);
    rc = vp_db_save(err, errcap);
    if (rc != VP_OK) goto rfail;
    rc = vp_txn_commit();
    if (rc != VP_OK) { vp_fmt(err, errcap, "txn commit rc=%s", vp_err_name(rc)); return rc; }

    /* 尽力清空目录（不进事务：空目录残留不影响一致性，日志如实报）*/
    {
        int removed = 0;
        for (int i = 0; i < nfiles; i++) {
            const char* rel = vp_pool_str(&g_pool, g_files[foff + i].o_path);
            char cur[VP_MAX_PATH];
            vp_strcpy_cap(cur, (int)sizeof(cur), rel);
            for (int guard = 0; guard < 8; guard++) {
                const int sl = vp_strlen(cur);
                int last = -1;
                char full[VP_MAX_PATH];
                for (int k = 0; k < sl; k++) if (cur[k] == '/') last = k;
                if (last <= 0) break;
                cur[last] = 0;
                if (dst_of(cur, full, (int)sizeof(full)) != 0) break;
                if (vp_rmdir(full) != 0) break;
                removed++;
            }
        }
        vp_log(VP_TAG, "remove dirs removed=%d", removed);
    }
    vp_log(VP_TAG, "remove ok name=%s files=%d", name, nfiles);
    return VP_OK;

rfail:
    {
        const int rb = vp_txn_rollback();
        char e2[128];
        vp_log(VP_TAG, "remove FAILED name=%s rc=%s rollback=%s why=%s", name, vp_err_name(rc),
               rb == VP_OK ? "ok" : vp_err_name(rb), err);
        (void)vp_db_load(e2, (int)sizeof(e2));
    }
    return rc;
}

int vp_verify_all(char* err, int errcap) {
    unsigned char* buf = (unsigned char*)vp_map(256 * 1024);
    int checked = 0, bad = 0;
    if (!buf) { vp_fmt(err, errcap, "nomem"); return -1; }
    for (int i = 0; i < g_ndb; i++) {
        const struct VpInst* r = &g_db[i];
        const char* nm = vp_pool_str(&g_pool, r->o_name);
        int pkgbad = 0;
        for (int k = 0; k < r->nfiles; k++) {
            const struct VpFile* f = &g_files[r->file_off + k];
            const char* rel = vp_pool_str(&g_pool, f->o_path);
            char dst[VP_MAX_PATH], sha[65];
            int n;
            if (dst_of(rel, dst, (int)sizeof(dst)) != 0) { pkgbad++; continue; }
            n = vp_read_file(dst, buf, 256 * 1024);
            if (n < 0) {
                vp_log(VP_TAG, "verify MISSING pkg=%s path=/%s", nm, rel);
                pkgbad++;
                continue;
            }
            vp_sha256_buf(buf, n, sha);
            checked++;
            if (!vp_streq(sha, f->sha256)) {
                vp_log(VP_TAG, "verify MISMATCH pkg=%s path=/%s want=%s got=%s", nm, rel, f->sha256, sha);
                pkgbad++;
            }
        }
        vp_log(VP_TAG, "verify pkg=%s files=%d bad=%d", nm, r->nfiles, pkgbad);
        bad += pkgbad;
    }
    vp_log(VP_TAG, "verify done files=%d bad=%d", checked, bad);
    if (bad) vp_fmt(err, errcap, "%d file(s) damaged (see log)", bad);
    return bad;
}

/* ==================== 查询类 ==================== */
static int installed_version_of(const char* name, char* out, int cap) {
    const int i = vp_db_find(name);
    if (i < 0) return 0;
    vp_strcpy_cap(out, cap, vp_pool_str(&g_pool, g_db[i].o_ver));
    return 1;
}

static int cmd_list(void) {
    if (g_opts.json) out_line("{\"packages\":[");
    for (int i = 0; i < g_nindex; i++) {
        const char* nm = vp_pool_str(&g_pool, g_index[i].o_name);
        const char* vr = vp_pool_str(&g_pool, g_index[i].o_ver);
        char iv[VP_MAX_VER];
        const int isinst = installed_version_of(nm, iv, (int)sizeof(iv));
        const int upgradable = isinst && vp_vercmp(iv, vr) < 0;
        const char* state = upgradable ? "upgradable" : (isinst ? "installed" : "available");
        if (g_opts.json) {
            char b[512];
            const int o = vp_fmt(b, (int)sizeof(b),
                                 "%s{\"name\":\"%s\",\"version\":\"%s\",\"arch\":\"%s\",\"type\":\"%s\","
                                 "\"summary\":\"%s\",\"state\":\"%s\",\"installed_version\":\"%s\"}",
                                 (i ? "," : ""), nm, vr, vp_pool_str(&g_pool, g_index[i].o_arch),
                                 vp_pool_str(&g_pool, g_index[i].o_type),
                                 vp_pool_str(&g_pool, g_index[i].o_summary), state,
                                 isinst ? iv : "");
            out_raw(b, o);
        } else {
            vp_log(VP_TAG, "pkg name=%s version=%s arch=%s type=%s state=%s src=%s",
                   nm, vr, vp_pool_str(&g_pool, g_index[i].o_arch),
                   vp_pool_str(&g_pool, g_index[i].o_type), state,
                   vp_pool_str(&g_pool, g_src[g_index[i].src].o_name));
        }
    }
    if (g_opts.json) out_line("]}");
    vp_log(VP_TAG, "list ok available=%d installed=%d", g_nindex, g_ndb);
    return 0;
}

/* ★ v0.14.0：老的内存数组版 `cmd_search`（g_index + vp_icontains）已整体作废，
 *   换下落盘流式 `cmd_search_index`（见本文件下方"落盘索引的流式命令"一节），不留半套。 */

static int cmd_info(const char* name) {
    const int ix = vp_index_best(name, VP_OP_NONE, "");
    const int di = vp_db_find(name);
    if (ix < 0 && di < 0) {
        vp_log(VP_TAG, "info FAILED name=%s reason=not-found", name);
        return VP_E_UNKNOWN;
    }
    if (ix >= 0) {
        vp_log(VP_TAG, "info ok name=%s version=%s arch=%s type=%s size=%lld installed=%s",
               name, vp_pool_str(&g_pool, g_index[ix].o_ver),
               vp_pool_str(&g_pool, g_index[ix].o_arch),
               vp_pool_str(&g_pool, g_index[ix].o_type), g_index[ix].size,
               di >= 0 ? "yes" : "no");
        for (int i = 0; i < g_index[ix].ndep; i++)
            vp_log(VP_TAG, "info depends=\"%s\"", vp_pool_str(&g_pool, g_ints.v[g_index[ix].dep_off + i]));
        for (int i = 0; i < g_index[ix].nconf; i++)
            vp_log(VP_TAG, "info conflicts=\"%s\"", vp_pool_str(&g_pool, g_ints.v[g_index[ix].conf_off + i]));
        vp_log(VP_TAG, "info summary=%s", vp_pool_str(&g_pool, g_index[ix].o_summary));
    }
    if (di >= 0) {
        vp_log(VP_TAG, "info installed name=%s version=%s files=%d bytes=%lld origin=%s",
               name, vp_pool_str(&g_pool, g_db[di].o_ver), g_db[di].nfiles, g_db[di].bytes,
               vp_pool_str(&g_pool, g_db[di].o_origin));
        for (int k = 0; k < g_db[di].nfiles; k++)
            vp_log(VP_TAG, "info file path=/%s",
                   vp_pool_str(&g_pool, g_files[g_db[di].file_off + k].o_path));
    }
    return 0;
}

/* ==================== ★ v0.14.0：落盘索引的**流式**命令 ====================
 * 为什么必须流式：旧的 `vpm list --json` 先把整份合并结果灌进 g_index（4096 定长表），
 * 商店再塞进 `StPkg p[64]` —— 两道上限把"5000 个软件"挡在门外，而且两道还各改各的。
 * 现在这三条命令只认 /var/lib/vpm/index/vpm.db（格式真源 vp_idx.h）：
 *   * 分页 = 一次 pread 一页（4.8 KiB），O(1)；
 *   * 搜索 = 20 条一块顺序扫（4 KB），命中够了立刻停；
 *   * list --json = 逐页流式吐，内存只有一页。
 * ★ 参数解析：--page/--page-size/--limit/--skip 由 main 里的选项循环吃掉（与 --json 同款），
 *   商店 runner 在每条命令后面追加的 --machine-progress 也在那里被吃掉，所以三者都容忍它。
 */
static int g_page = 1;
static int g_page_size = VPIDX_PAGE_DEF;
static int g_limit = VPIDX_PAGE_DEF;
static int g_skip = 0;

/* <root>/var/lib/vpm/index/vpm.db */
static int idx_path(char* out, int cap)
{
    return vp_path(out, cap, g_root, VP_FILE_INDEX);
}

/* 落盘索引相关的命令行选项：**两个入口共用一份解析**。
 * ★ 实测坑（P1-4a/4b/5a/5b 全红）：任务文件（/etc/vpm/task）走的是 run_one_body，
 *   **不经过 main 的 argv 循环**，所以 `page --page 210 --page-size 200` 里的参数
 *   以前一个都没被解析 —— 每条 page 都退化成 `n=1 size=24`，越界/page-size 判据全错。
 *   这里把解析放到命令体前面，两条入口（argv 与 task 文件）行为一致。
 * 返回第一个"非选项"参数（search 的关键字），没有则 0。 */
static const char* idx_opts(const char* const* args, int nargs)
{
    const char* pos = 0;
    for (int i = 0; i < nargs; i++) {
        const char* a = args[i];
        if (!a || !a[0]) continue;
        if (vp_streq(a, "--page"))      { if (i + 1 < nargs) g_page = vp_atoi(args[++i]); continue; }
        if (vp_streq(a, "--page-size")) { if (i + 1 < nargs) g_page_size = vp_atoi(args[++i]); continue; }
        if (vp_streq(a, "--limit"))     { if (i + 1 < nargs) g_limit = vp_atoi(args[++i]); continue; }
        if (vp_streq(a, "--skip"))      { if (i + 1 < nargs) g_skip = vp_atoi(args[++i]); continue; }
        if (vp_streq(a, "--json"))      { g_opts.json = 1; continue; }
        if (vp_streq(a, "--machine-progress")) { g_machine_prog = 1; continue; }
        if (!pos && a[0] != '-') pos = a;
    }
    return pos;
}

/* 索引里的 state（AVAIL/INST/UPG）-> 与旧输出逐字一致的字符串 */
static const char* state_str(int st)
{
    if (st == VPIDX_ST_INST) return "installed";
    if (st == VPIDX_ST_UPG)  return "upgradable";
    return "available";
}

/* 一条记录 -> list --json 的**同一个**对象（字段与顺序都不许变，商店/测试按它解析）：
 * {"name":..,"version":..,"arch":..,"type":..,"summary":..,"state":..,"installed_version":..,
 *  "icon":".."}
 * ★ arch：落盘记录里**没有** Architecture 这一格（格式真源就是这么定的），
 *   所以这里如实给空串，而不是编一个 "vimtu64" 出来。
 * ★ v0.14.1：尾部补 "icon"（v2 记录的卷内绝对路径；v1 旧库读出来是空串）。
 *   icon 走 json_esc_put 转义（路径里理论上可以有 " 或 \），其余字段保持原样不动的
 *   —— 那是 v0.14.0 就存在的口径，本轮不顺手改（改了会让既有测试的期望串变化）。 */
static void emit_rec_json(const struct VpIdxRec* r)
{
    char b[768];
    char ic[VPIDX_ICON * 2 + 8];
    int ico = 0;
    char iv[VP_MAX_VER];
    json_esc_put(ic, (int)sizeof ic, &ico, r->icon);
    ic[ico] = 0;
    const int isinst = installed_version_of(r->name, iv, (int)sizeof iv);
    const int o = vp_fmt(b, (int)sizeof b,
                         "{\"name\":\"%s\",\"version\":\"%s\",\"arch\":\"\",\"type\":\"%s\","
                         "\"summary\":\"%s\",\"state\":\"%s\",\"installed_version\":\"%s\","
                         "\"icon\":\"%s\"}",
                         r->name, r->ver, r->type, r->summary,
                         state_str(r->state), isinst ? iv : "", ic);
    out_raw(b, o);
}

/* page 不存在时的统一话术（VP_E_UNKNOWN 是"还没 update 过"，不是损坏） */
static int no_index_hint(int rc)
{
    if (rc == VP_E_UNKNOWN) {
        vp_log(VP_TAG, "index ERR reason=no-index hint=run-vpm-update-first path=%s",
               "请先运行 vpm update");
        out_line("vpm: 索引还没有生成（请先 update）");
    }
    return rc;
}

/* `vpm page --json --page <n> [--page-size <24>]` */
static int cmd_page(void)
{
    char path[VP_MAX_PATH];
    struct VpIdxRec* buf;
    int rc, got = 0, total = 0, size = g_page_size, i, first = 1;

    if (size < 1 || size > VPIDX_PAGE_MAX) {
        vp_log(VP_TAG, "page FAILED reason=bad-page-size size=%d max=%d", size, VPIDX_PAGE_MAX);
        return VP_E_USAGE;
    }
    if (idx_path(path, (int)sizeof path) != 0) return VP_E_PATH;
    /* ★ v0.14.1：`bytes=` 必须按**头里的 rec_size** 算（v1 库 200 B / v2 库 328 B）。
     *   早先写死 `got * VPIDX_REC`，读 v1 旧库会把 3 条打成 3×328 —— 那是**假的**字节数
     *   （tests/vpm64_test.py 的 P6-2f 就是这条判据，读侧不能一边兼容 v1、一边拿 v2 宽度记账）。 */
    int recw = VPIDX_REC;
    {
        struct VpIdxHdr h;
        if (vp_idx_open(path, &h) == VP_OK && h.rec_size > 0) recw = (int)h.rec_size;
    }
    buf = (struct VpIdxRec*)vp_map((long)VPIDX_PAGE_MAX * (long)sizeof(struct VpIdxRec));
    if (!buf) {
        vp_log(VP_TAG, "page FAILED reason=nomem bytes=%d",
               VPIDX_PAGE_MAX * (int)sizeof(struct VpIdxRec));
        return VP_E_NOMEM;
    }
    rc = vp_idx_read_page(path, g_page, size, buf, VPIDX_PAGE_MAX, &got, &total);
    if (rc != VP_OK) {
        vp_log(VP_TAG, "page FAILED n=%d size=%d rc=%s", g_page, size, vp_err_name(rc));
        return no_index_hint(rc);
    }
    if (g_opts.json) out_line("{\"packages\":[");
    for (i = 0; i < got; i++) {
        if (g_opts.json) {
            if (!first) out_raw(",", 1);
            emit_rec_json(&buf[i]);
            first = 0;
        } else {
            vp_log(VP_TAG, "page item name=%s version=%s type=%s state=%s",
                   buf[i].name, buf[i].ver, buf[i].type, state_str(buf[i].state));
        }
    }
    if (g_opts.json) out_line("]}");
    vp_log(VP_TAG, "page n=%d size=%d got=%d total=%d bytes=%d",
           g_page, size, got, total, got * recw);
    return VP_OK;
}

/* 搜索回调上下文：first 用来插逗号（回调不知道自己是不是第一条） */
struct SearchCtx {
    int json;
    int first;
};

static int search_emit(const struct VpIdxRec* r, void* ud)
{
    struct SearchCtx* cx = (struct SearchCtx*)ud;
    if (cx->json) {
        char b[768];
        char ic[VPIDX_ICON * 2 + 8];
        int ico = 0;
        json_esc_put(ic, (int)sizeof ic, &ico, r->icon);
        ic[ico] = 0;
        /* 与旧 `vpm search --json` 的对象**字段与顺序完全一致**（name/version/summary/state），
         * ★ v0.14.1 尾部补 "icon"（与 list/page 同一个字段名与语义）。 */
        const int o = vp_fmt(b, (int)sizeof b,
                             "{\"name\":\"%s\",\"version\":\"%s\",\"summary\":\"%s\","
                             "\"state\":\"%s\",\"icon\":\"%s\"}",
                             r->name, r->ver, r->summary, state_str(r->state), ic);
        if (!cx->first) out_raw(",", 1);
        out_raw(b, o);
        cx->first = 0;
    } else {
        vp_log(VP_TAG, "hit name=%s version=%s state=%s summary=%s",
               r->name, r->ver, state_str(r->state), r->summary);
    }
    return 0;
}

/* `vpm search --json [--limit <24>] [--skip <m>] <kw>` —— 落盘流式（name + summary 两条路径） */
static int cmd_search_index(const char* kw)
{
    char path[VP_MAX_PATH];
    struct SearchCtx cx;
    int rc, hits = 0, scanned = 0;
    const int limit = g_limit < 0 ? 0 : g_limit;

    if (!kw || !*kw) {
        vp_log(VP_TAG, "search FAILED reason=empty-keyword");
        return VP_E_USAGE;
    }
    if (g_skip < 0) {
        vp_log(VP_TAG, "search FAILED reason=bad-skip skip=%d", g_skip);
        return VP_E_USAGE;
    }
    if (idx_path(path, (int)sizeof path) != 0) return VP_E_PATH;
    cx.json = g_opts.json;
    cx.first = 1;
    if (g_opts.json) out_line("{\"packages\":[");
    rc = vp_idx_search(path, kw, g_skip, limit, search_emit, &cx, &hits, &scanned);
    if (g_opts.json) out_line("]}");     /* 无论成败都把 JSON 收完整（失败信息在退出码/日志里） */
    if (rc != VP_OK) {
        vp_log(VP_TAG, "search FAILED kw=%s rc=%s", kw, vp_err_name(rc));
        return no_index_hint(rc);
    }
    return VP_OK;
}

/* `vpm list --json`：逐页流式（页大小 = 24 条 = 4.8 KiB 内存），不再经过 g_index */
static int cmd_list_json_stream(void)
{
    char path[VP_MAX_PATH];
    struct VpIdxRec* buf;
    int page = 1, first = 1, total = 0, rc;

    if (idx_path(path, (int)sizeof path) != 0) return VP_E_PATH;
    buf = (struct VpIdxRec*)vp_map((long)VPIDX_PAGE_DEF * (long)sizeof(struct VpIdxRec));
    if (!buf) {
        vp_log(VP_TAG, "list FAILED reason=nomem bytes=%d",
               VPIDX_PAGE_DEF * (int)sizeof(struct VpIdxRec));
        return VP_E_NOMEM;
    }
    out_line("{\"packages\":[");
    for (;;) {
        int got = 0;
        rc = vp_idx_read_page(path, page, VPIDX_PAGE_DEF, buf, VPIDX_PAGE_DEF, &got, &total);
        if (rc != VP_OK) break;     /* 越过最后一页 -> CORRUPT（正常收尾，不再当成错误） */
        for (int i = 0; i < got; i++) {
            if (!first) out_raw(",", 1);
            emit_rec_json(&buf[i]);
            first = 0;
        }
        if (got < VPIDX_PAGE_DEF) break;
        page++;
    }
    out_line("]}");
    vp_log(VP_TAG, "list ok available=%d installed=%d", total, g_ndb);
    return VP_OK;
}

/* 文本 list 也走索引：与 `--json` 同源（逐页读），只把对象换成原来那行人话。
 * ★ arch 如实留空（200 B 记录里没有这一格）；src 用记录里的源序号查 g_src 的名字。 */
static int cmd_list_index_text(void)
{
    char path[VP_MAX_PATH];
    struct VpIdxRec* buf;
    int page = 1, total = 0, rc;

    if (idx_path(path, (int)sizeof path) != 0) return VP_E_PATH;
    buf = (struct VpIdxRec*)vp_map((long)VPIDX_PAGE_DEF * (long)sizeof(struct VpIdxRec));
    if (!buf) {
        vp_log(VP_TAG, "list FAILED reason=nomem bytes=%d",
               VPIDX_PAGE_DEF * (int)sizeof(struct VpIdxRec));
        return VP_E_NOMEM;
    }
    for (;;) {
        int got = 0;
        rc = vp_idx_read_page(path, page, VPIDX_PAGE_DEF, buf, VPIDX_PAGE_DEF, &got, &total);
        if (rc != VP_OK) break;     /* 越过最后一页：正常收尾 */
        for (int i = 0; i < got; i++) {
            const struct VpIdxRec* r = &buf[i];
            const char* src = (r->src < g_nsrc) ? vp_pool_str(&g_pool, g_src[r->src].o_name) : "?";
            vp_log(VP_TAG, "pkg name=%s version=%s arch=%s type=%s state=%s src=%s",
                   r->name, r->ver, "", r->type, state_str(r->state), src);
        }
        if (got < VPIDX_PAGE_DEF) break;
        page++;
    }
    vp_log(VP_TAG, "list ok available=%d installed=%d", total, g_ndb);
    return VP_OK;
}

/* ==================== 自检（逻辑层） ==================== */
int vp_selftest(void) {
    int total = 0, pass = 0;
#define T(nm, cond) do { total++; if (cond) { pass++; vp_log(VP_TAG, "selftest %s ok", nm); } \
                               else vp_log(VP_TAG, "selftest %s FAIL", nm); } while (0)
    {
        char h[65];
        vp_sha256_buf((const unsigned char*)"abc", 3, h);
        T("sha256_abc", vp_streq(h, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"));
        vp_sha256_buf((const unsigned char*)"", 0, h);
        T("sha256_empty", vp_streq(h, "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"));
    }
    T("crc32_123456789", vp_crc32((const unsigned char*)"123456789", 9) == 0xCBF43926u);
    T("vercmp_lt", vp_vercmp("1.0~rc1", "1.0") < 0);
    T("vercmp_eq", vp_vercmp("1.0", "1.0") == 0);
    T("vercmp_gt", vp_vercmp("1.0-2", "1.0-1") > 0);
    T("vercmp_ep", vp_vercmp("1:1.0", "2.0") > 0);
    T("ver_sat_ge", vp_ver_satisfies("1.2", VP_OP_GE, "1.0"));
    T("ver_sat_no", vp_ver_satisfies("0.9", VP_OP_GE, "1.0") == 0);
    {
        char nm[VP_MAX_NAME], vv[VP_MAX_VER];
        int op = -1;
        T("rel_parse_a", vp_rel_parse("libx (>= 1.0)", 0, nm, (int)sizeof(nm), &op, vv, (int)sizeof(vv)) == 1
                         && vp_streq(nm, "libx") && op == VP_OP_GE && vp_streq(vv, "1.0"));
        T("rel_parse_alt", vp_rel_parse("libx | liby", 1, nm, (int)sizeof(nm), &op, vv, (int)sizeof(vv)) == 1
                           && vp_streq(nm, "liby") && op == VP_OP_NONE);
    }
    T("path_ok", vp_rel_path_ok("usr/share/x/y.txt") == VP_OK);
    T("path_reject_dotdot", vp_rel_path_ok("../etc/passwd") == VP_E_PATH);
    T("path_reject_abs", vp_rel_path_ok("/etc/passwd") == VP_E_PATH);
    /* 契约：vp_name_ok 返回 1=合法 / 0=非法（布尔），不是 VP_E_* */
    T("name_ok", vp_name_ok("libcore") == 1);
    T("name_reject", vp_name_ok("lib core") == 0);
    vp_log(VP_TAG, "selftest total=%d pass=%d", total, pass);
    return pass == total ? 0 : 1;
#undef T
}

/* ==================== 启动公共流程 ==================== */
static int boot_state(int need_db) {
    char err[192];
    int rc = vp_global_init();
    if (rc != VP_OK) return rc;
    /* 上一次没提交的事务：先回滚，再读库（顺序不能反）*/
    rc = vp_txn_recover();
    if (rc != VP_OK) {
        vp_log(VP_TAG, "fatal stage=recover rc=%s", vp_err_name(rc));
        return rc;
    }
    if (!need_db) return VP_OK;
    rc = vp_db_load(err, (int)sizeof(err));
    if (rc != VP_OK) {
        vp_log(VP_TAG, "fatal stage=db rc=%s why=%s", vp_err_name(rc), err);
        return rc;
    }
    return VP_OK;
}

static void usage(void) {
    out_line("vpm - VimtuOS native package manager");
    out_line("usage: vpm [options] <command> [args]");
    out_line("  update                     refresh indexes from all sources");
    out_line("  list [--json]              available + installed packages");
    out_line("  page --json --page <n> [--page-size <24>]   one page from the on-disk index");
    out_line("  search <kw> [--json] [--limit <24>] [--skip <m>]   streamed search (name/summary)");
    out_line("  info <name>                show one package");
    out_line("  install <name|file.vpm|file.deb> ...   install with dependencies");
    out_line("  remove <name> ...          uninstall (files + registry entry)");
    out_line("  verify                     re-hash every installed file");
    out_line("  sources                    list configured sources");
    out_line("  recover                    roll back an unfinished transaction");
    out_line("  selftest                   built-in logic self-test");
    out_line("  lockprobe                  ★ flock/fcntl 文件锁的跨进程证据（fork + 阻塞 + 退出自动放锁）");
    out_line("options: --yes --root <dir> --json --dry-run --force-depends -v");
    out_line("         --page <n> --page-size <1..128> --limit <n> --skip <n> --machine-progress");
    out_line("no arguments: run every line of /etc/vpm/task (batch mode)");
}

/* ==================== 一条命令（唯一一份分派） ==================== */
/* ★ v0.12.20（工程三）：状态库/进度/文件树的三处并发入口，现在由一把 flock 串起来。
 * 为什么必须在这一层加锁（不是"多加一层保险"）：vpm 现在会被**两个并发的主体**拉起 ——
 *   ① 应用商店的 runner（用户在 GUI 里连点两个包）；
 *   ② 终端里的 /bin/vpm。
 * 两者都会写 /var/lib/vpm/installed + txn.journal + 同一批目标文件。串行化只有一处能落地：
 * 在**拿锁之后**才碰状态库。取锁位置就是这里（run_one 的壳），所以"谁能写"只有一个答案。
 *
 * 锁粒度（如实，不夸大）：
 *   * 写者（update / install / remove / recover）= VP_LOCK_EX，**阻塞**等（内核有界 30 s）；
 *     拿不到就返回 VP_E_TXN(14) 并说清"另一个 vpm 正在运行"，绝不装作成功。
 *   * 读者（sources / list / search / info）= VP_LOCK_SH + **LOCK_NB**：拿不到就
 *     **不打锁继续读**并打一行 `lock read skip` —— 商店的界面绝不许因为另一个进程装东西
 *     而冻住 30 秒。这条取舍写在交接单里，是**已知的弱化**，不是隐形行为。
 */
static int vp_cmd_writes(const char* cmd) {
    return vp_streq(cmd, "update") || vp_streq(cmd, "install") ||
           vp_streq(cmd, "remove") || vp_streq(cmd, "recover");
}
static int lockprobe(void);          /* ★ v0.12.20：定义在 main 之前（见文件末尾） */

static int run_one_body(const char* cmd, const char* const* args, int nargs) {
    char err[256];
    /* ★ 必须初始化：下面每个分支都有 `for (...; rc == VP_OK; ...)`，
     *   rc 是垃圾值时循环体一次都不跑 —— 实测实机里 remove 就是这么被整条跳过的
     *   （日志只有 task line=27 cmd=remove rc=usage，一条 remove start 都没有）。 */
    int rc = VP_OK;
    err[0] = 0;
    if (vp_streq(cmd, "update")) {
        rc = vp_sources_load(err, (int)sizeof(err));
        if (rc == VP_OK) rc = vp_index_update(err, (int)sizeof(err));
    } else if (vp_streq(cmd, "sources")) {
        rc = vp_sources_load(err, (int)sizeof(err));
        if (rc == VP_OK) rc = vp_sources_show();
    } else if (vp_streq(cmd, "list")) {
        /* ★ v0.14.0：**文本 list 与 --json 都走落盘索引**（索引才是"可分页/可查"的那份真源）。
         *   为什么文本也改：update 失败时（例如某源正文写坏 → index-build 失败、旧索引原封不动），
         *   `list` 若还去合并 lists，就会撞上盘上那份坏正文而少报包 —— 而恰恰这时最需要
         *   "旧索引照旧可用"（P2-8）。索引不存在（还没 update 过）才退回合并路径。 */
        char ip[VP_MAX_PATH];
        const int have_idx = (idx_path(ip, (int)sizeof ip) == 0) && vp_exists(ip);
        rc = vp_sources_load(err, (int)sizeof(err));      /* 文本 list 要打源名（g_src） */
        if (rc == VP_OK && have_idx) {
            rc = g_opts.json ? cmd_list_json_stream() : cmd_list_index_text();
        } else if (rc == VP_OK) {
            if (g_opts.json) vp_log(VP_TAG, "list json state=no-index fallback=lists");
            (void)vp_index_merge(err, (int)sizeof(err));
            rc = cmd_list();
        }
    } else if (vp_streq(cmd, "page")) {
        /* 只读落盘索引：不 load sources / 不合并 lists，内存 O(一页) */
        (void)idx_opts(args, nargs);          /* 任务文件入口也要能解析 --page/--page-size */
        rc = cmd_page();
    } else if (vp_streq(cmd, "search")) {
        /* ★ v0.14.0：落盘流式搜索（name + summary 两条路径），不再灌 g_index */
        const char* kw = idx_opts(args, nargs);   /* 跳过 --limit/--skip，取第一个非选项参数 */
        if (!kw) { usage(); return VP_E_USAGE; }
        rc = cmd_search_index(kw);
    } else if (vp_streq(cmd, "info")) {
        if (nargs < 1) { usage(); return VP_E_USAGE; }
        rc = vp_sources_load(err, (int)sizeof(err));
        if (rc == VP_OK) (void)vp_index_merge(err, (int)sizeof(err));
        if (rc == VP_OK) rc = cmd_info(args[0]);
    } else if (vp_streq(cmd, "install")) {
        if (nargs < 1) { usage(); return VP_E_USAGE; }
        rc = vp_sources_load(err, (int)sizeof(err));
        if (rc == VP_OK) (void)vp_index_merge(err, (int)sizeof(err));
        for (int i = 0; i < nargs && rc == VP_OK; i++)
            rc = vp_install_one(args[i], err, (int)sizeof(err));
    } else if (vp_streq(cmd, "remove")) {
        if (nargs < 1) { usage(); return VP_E_USAGE; }
        for (int i = 0; i < nargs && rc == VP_OK; i++)
            rc = vp_remove_one(args[i], err, (int)sizeof(err));
    } else if (vp_streq(cmd, "verify")) {
        rc = vp_verify_all(err, (int)sizeof(err));
        rc = (rc == 0) ? VP_OK : VP_E_HASH;
    } else if (vp_streq(cmd, "recover")) {
        rc = vp_txn_recover();
        if (rc == VP_OK) vp_log(VP_TAG, "recover done rc=ok");
    } else if (vp_streq(cmd, "lockprobe")) {
        rc = lockprobe();                 /* ★ v0.12.20：文件锁的跨进程证据（任务文件也能调） */
    } else {
        out_line("vpm: unknown command %s", cmd);
        usage();
    }
    /* ★ v0.14.0：install/remove 成功后删掉各源的 .mark（方案 §5 判据 ④）——
     *   本地装了什么不影响**索引内容**（记录是从 lists 来的），但"下次 update 走全量"是
     *   方案写死的契约，所以这里照做并打一行账。
     * ★ 同时把落盘索引的 state 刷成真值：商店（st_db.c + st_model.c）**只信 r->state**，
     *   不刷新的话"装完 3 个包商店仍显示 0 已安装"（appstore64_test R14）。 */
    if (rc == VP_OK && (vp_streq(cmd, "install") || vp_streq(cmd, "remove"))) {
        char e2[128];
        char ip[VP_MAX_PATH];
        int src2;
        e2[0] = 0;
        if (g_nsrc <= 0) (void)vp_sources_load(e2, (int)sizeof e2);
        vp_index_marks_drop();
        /* state 同步失败**不改**命令结果（包已经装/卸好了），但日志必须看得见 */
        if (idx_path(ip, (int)sizeof ip) == 0) {
            src2 = vp_idx_sync_state(ip);
            if (src2 != VP_OK)
                vp_log(VP_TAG, "done cmd=%s state=sync-failed rc=%s (包已%s，索引 state 仍是旧值)",
                       cmd, vp_err_name(src2), vp_streq(cmd, "install") ? "装好" : "卸好");
        }
    }
    if (rc != VP_OK) {
        vp_log(VP_TAG, "done cmd=%s rc=%d error=%s why=%s", cmd, rc, vp_err_name(rc),
               err[0] ? err : "-");
        return rc;
    }
    vp_log(VP_TAG, "done cmd=%s rc=0", cmd);
    return 0;
}

/* 加锁壳：写者独占（阻塞）/ 读者共享（非阻塞）。见上面那段注释里的锁粒度。
 * ★ 释放放在这里（而不是各个分支里）：run_one_body 有多个提前 return，漏一个就会让
 *   锁一直挂到进程退出 —— 那正好是最难查的一类死锁。 */
static int run_one(const char* cmd, const char* const* args, int nargs) {
    /* lockprobe 自己做锁实验，**绝不能**被这把事务锁包住（否则它测的是自己） */
    if (vp_streq(cmd, "lockprobe")) return run_one_body(cmd, args, nargs);
    const int writes = vp_cmd_writes(cmd);
    int h = -1;
    if (writes) {
        h = vp_lock_acquire(VP_LOCK_EX, 0);              /* 阻塞等（内核有界 30 s） */
        if (h < 0) {
            vp_log(VP_TAG, "lock cmd=%s mode=ex rc=%d (另一个 vpm 正在运行)", cmd, h);
            out_line("vpm: %s: 状态库被占用（另一个 vpm 正在运行）", cmd);
            return VP_E_TXN;
        }
        vp_log(VP_TAG, "lock cmd=%s mode=ex hold=%d", cmd, h);
    } else {
        h = vp_lock_acquire(VP_LOCK_SH, 1);              /* 非阻塞：绝不冻住界面 */
        if (h < 0) vp_log(VP_TAG, "lock read skip cmd=%s rc=%d (另一个 vpm 正在写，本次无锁读)", cmd, h);
        else       vp_log(VP_TAG, "lock cmd=%s mode=sh hold=%d", cmd, h);
    }
    const int rc = run_one_body(cmd, args, nargs);
    if (h >= 0) vp_lock_release(h);
    return rc;
}

/* ==================== 任务文件模式（无参数时触发） ====================
 * 为什么要有它（验收纪律，不是花活）：
 *   v0.12.17 的教训 —— 绝不要把键盘输入当验收入口（同一条 21 字符的命令实测出现过
 *   0/21、7/21、14/21、21/21 四种结果）。能落成文件的东西就落文件：/etc/vpm/task
 *   每行一条命令（# 是注释），于是 `run /bin/vpm` 一条 12 字符的命令就能把
 *   update -> install 传递依赖 -> list -> verify -> remove 整条链路跑完，
 *   而且这条链路在文件里看得见，不依赖敲得准不准。
 *   幂等：跑完不删文件；末行打 [VPM] task done lines=N ok=M fail=K。 */
static int task_run(void) {
    /* 行首 '?' = 这一条**预期失败**（例：删被依赖的包必须被拒）。这样"正确拒绝"不会把
     * 任务的 fail 计数染红，同时它仍然是**显式声明**在文件里的，不是偷偷放过。
     * 反之：标了 '?' 却成功了 = 真问题，计入 fail。 */
    char path[VP_MAX_PATH];
    int line = 0, ok = 0, fail = 0, efail = 0;
    unsigned char* buf;
    char* s;
    int n;
    if (vp_path(path, (int)sizeof(path), g_root, "/etc/vpm/task") != 0) return VP_E_PATH;
    if (!vp_exists(path)) return -1;
    buf = (unsigned char*)vp_map(64 * 1024);
    if (!buf) return VP_E_NOMEM;
    n = vp_read_file(path, buf, 64 * 1024 - 1);
    if (n <= 0) { vp_log(VP_TAG, "task state=empty path=/etc/vpm/task"); return VP_OK; }
    buf[n] = 0;
    vp_log(VP_TAG, "task start path=/etc/vpm/task bytes=%d", n);
    s = (char*)buf;
    while (*s) {
        char* e = s;
        char save;
        char* p;
        while (*e && *e != '\n') e++;
        save = *e;
        *e = 0;
        p = vp_trim(s);
        line++;
        int want_fail = 0;
        if (p[0] == '?') {
            want_fail = 1;
            p = vp_trim(p + 1);
        }
        if (p[0] && p[0] != '#') {
            const char* av[8];
            int ac = 0;
            char* q = p;
            while (*q && ac < 8) {
                while (*q == ' ' || *q == '\t') q++;
                if (!*q) break;
                av[ac++] = q;
                while (*q && *q != ' ' && *q != '\t') q++;
                if (*q) { *q = 0; q++; }
            }
            if (ac > 0) {
                const int rc = run_one(av[0], av + 1, ac - 1);
                vp_log(VP_TAG, "task line=%d cmd=%s argc=%d rc=%s", line, av[0], ac - 1,
                       vp_err_name(rc));
                if (want_fail) {
                    if (rc != VP_OK) efail++;
                    else fail++;              /* 标了"预期失败"却成功 = 真问题 */
                } else if (rc == VP_OK) {
                    ok++;
                } else {
                    fail++;
                }
            }
        }
        *e = save;
        s = save ? e + 1 : e;
    }
    vp_log(VP_TAG, "task done lines=%d ok=%d fail=%d expect_fail=%d", line, ok, fail, efail);
    return fail ? VP_E_USAGE : VP_OK;
}

/* ==================== ★ v0.12.20：`vpm lockprobe` —— 文件锁的**跨进程**证据 ====================
 * 为什么必须有一个专门的探针：内核里那个 flock64_selftest64() 只验"记账"（找锁/冲突判定/
 * 槽满边界），它**证明不了**"另一个进程真的被挡住"。这一支探针把 6 件事逐条打出来：
 *   ① 自己拿 EX（非阻塞）         -> rc=0
 *   ② 同一 pid 再拿一次 EX        -> rc=0（可重入）
 *   ③ 子进程拿 EX（非阻塞）       -> rc=-11（父进程拿着）
 *   ④ 子进程拿 EX（阻塞）         -> rc=0，且**发生在父进程放锁之后**（真阻塞）
 *   ⑤ 子进程**带着锁退出**，父进程立刻能拿 EX -> rc=0（进程退出自动释放）
 *   ⑥ fcntl 的 F_SETLK / F_GETLK  -> SETLK rc=0；子进程 F_GETLK 报出父进程的 pid
 * ★ 必须在 vp_global_init() **之前**跑：vpm 的几张表是 mmap 出来的（>256 页），
 *   内核的 fork 是整页复制、上限 256 页 —— 表都映射好之后再 fork 会失败。
 *   这条也是探针要单独成一支、不能塞进 install 链路里的真正原因。
 */
static int lockprobe(void) {
    char path[VP_MAX_PATH];
    int pass = 0, fail = 0;
    if (vp_path(path, (int)sizeof(path), g_root, VP_FILE_LOCK) != 0) {
        out_line("[LOCKPROBE] FAILED stage=path");
        return VP_E_PATH;
    }
    (void)vp_mkdir(VP_DIR_STATE, 0755);
    int fd = vp_open(path, VP_O_WRONLY | VP_O_CREAT);
    if (fd < 0) { out_line("[LOCKPROBE] FAILED stage=open rc=%d", fd); return VP_E_IO; }
    out_line("[LOCKPROBE] open path=%s fd=%d pid=%d", path, fd, vp_getpid());

    /* ① */
    int rc = vp_flock(fd, VP_LOCK_EX | VP_LOCK_NB);
    if (rc == 0) pass++; else fail++;
    out_line("[LOCKPROBE] self ex nb rc=%d want=0", rc);
    /* ② */
    int rc2 = vp_flock(fd, VP_LOCK_EX);
    if (rc2 == 0) pass++; else fail++;
    out_line("[LOCKPROBE] self ex again rc=%d want=0 (same-pid reentrant)", rc2);

    /* ③④⑤：子进程 */
    const int me = vp_getpid();
    const int child = vp_fork();
    if (child < 0) { out_line("[LOCKPROBE] FAILED stage=fork rc=%d", child); return VP_E_NOMEM; }
    if (child == 0) {
        const int cpid = vp_getpid();
        int cfd = vp_open(path, VP_O_WRONLY | VP_O_CREAT);
        out_line("[LOCKPROBE] child pid=%d fd=%d parent=%d", cpid, cfd, me);
        if (cfd < 0) { out_line("[LOCKPROBE] child FAILED stage=open rc=%d", cfd); vp_exit_now(3); }
        const int c1 = vp_flock(cfd, VP_LOCK_EX | VP_LOCK_NB);
        out_line("[LOCKPROBE] child ex nb rc=%d want=-11", c1);
        const int c2 = vp_flock(cfd, VP_LOCK_EX);          /* ★ 真阻塞：等父进程放锁 */
        out_line("[LOCKPROBE] child ex block rc=%d want=0", c2);
        /* ★ 故意不 UNLOCK、不 close：靠"进程退出自动放锁"证明 ⑤ */
        out_line("[LOCKPROBE] child exit holding pid=%d", cpid);
        vp_exit_now(0);
    }
    out_line("[LOCKPROBE] parent pid=%d child=%d", me, child);
    vp_sleep_ms(600);                       /* 让子进程先撞 -11、再进阻塞 */
    /* 父进程放锁两次（②多拿了一次），再关掉 fd —— 子进程在这一刻被唤醒 */
    (void)vp_flock(fd, VP_LOCK_UN);
    (void)vp_flock(fd, VP_LOCK_UN);
    (void)vp_close(fd);
    out_line("[LOCKPROBE] parent unlock twice + close");
    int st = 0;
    const int w = vp_waitpid(child, &st);
    out_line("[LOCKPROBE] waitpid rc=%d status=%d", w, st);

    /* ⑤ 子进程已退出：它的锁必须已经自动放掉 */
    int fd2 = vp_open(path, VP_O_WRONLY | VP_O_CREAT);
    const int r5 = (fd2 >= 0) ? vp_flock(fd2, VP_LOCK_EX | VP_LOCK_NB) : -999;
    if (r5 == 0) pass++; else fail++;
    out_line("[LOCKPROBE] after-child-exit ex nb rc=%d want=0 (exit auto-release)", r5);

    /* ⑥ fcntl 的记录锁：父进程 F_SETLK(WRLCK)，子进程 F_GETLK 必须报出父进程 pid */
    const int r6 = vp_fcntl_lock(fd2, VP_F_SETLK, VP_F_WRLCK, 0, 0);
    if (r6 == 0) pass++; else fail++;
    out_line("[LOCKPROBE] fcntl setlk wr rc=%d want=0", r6);
    const int child2 = vp_fork();
    if (child2 == 0) {
        int cf3 = vp_open(path, VP_O_WRONLY | VP_O_CREAT);
        int gt = -1, gp = -1;
        const int gr = (cf3 >= 0) ? vp_fcntl_lock(cf3, VP_F_GETLK, VP_F_WRLCK, &gt, &gp) : -999;
        out_line("[LOCKPROBE] child getlk rc=%d type=%d holder=%d want_type=1 want_holder=%d",
                 gr, gt, gp, me);
        if (gr == 0 && gt == VP_F_WRLCK && gp == me) { out_line("[LOCKPROBE] child getlk ok=1"); vp_exit_now(0); }
        out_line("[LOCKPROBE] child getlk ok=0");
        vp_exit_now(4);
    }
    if (child2 > 0) {
        int st2 = 0;
        const int w2 = vp_waitpid(child2, &st2);
        if (w2 == child2 && st2 == 0) pass++; else fail++;
        out_line("[LOCKPROBE] waitpid2 rc=%d status=%d want_status=0", w2, st2);
    }
    const int r7 = vp_fcntl_lock(fd2, VP_F_SETLK, VP_F_UNLCK, 0, 0);
    if (r7 == 0) pass++; else fail++;
    out_line("[LOCKPROBE] fcntl setlk un rc=%d want=0", r7);
    if (fd2 >= 0) (void)vp_close(fd2);
    out_line("[LOCKPROBE] done pass=%d fail=%d", pass, fail);
    return fail ? VP_E_IO : VP_OK;
}

/* ★ v0.12.20：任务文件的第一条命令是不是 want（跳过空行与 '#' 注释）。
 * 为什么需要这个 look-ahead（**实测踩出来的**，不是预防性设计）：
 *   任务模式原来先 `boot_state(1)` —— 那会把几张大表 mmap 出来；而 lockprobe 要靠 fork
 *   起子进程做跨进程实验，本内核的 fork 是**整页物理复制、上限 256 页**（PROC64_FORK_MAX_PAGES）。
 *   表映射好之后 fork 实测直接 `[PROC64] fork FAILED reason=copy-or-limit why=3 pages=256
 *   max=256` -> -ENOMEM，探针连第一条都没跑完（v0.12.20 第一轮实机就是这个症状）。
 *   所以锁探针必须在 boot_state **之前**执行 —— 这里只做"第一条是什么"的判断，
 *   其余任何命令都不受影响。 */
static int task_head_is(const char* want) {
    char path[VP_MAX_PATH];
    char buf[256];
    if (vp_path(path, (int)sizeof(path), g_root, "/etc/vpm/task") != 0) return 0;
    const int n = vp_read_file(path, (unsigned char*)buf, (int)sizeof(buf) - 1);
    if (n <= 0) return 0;
    buf[n] = 0;
    const char* s = buf;
    while (*s) {
        while (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n') s++;
        if (!*s || *s == '#') {                       /* 空行 / 注释：跳到下一行 */
            while (*s && *s != '\n') s++;
            continue;
        }
        int i = 0;
        while (want[i] && s[i] == want[i]) i++;
        if (!want[i] && (!s[i] || s[i] == ' ' || s[i] == '\t' || s[i] == '\r' || s[i] == '\n')) return 1;
        return 0;                                    /* 第一条不是它，就别管了 */
    }
    return 0;
}

int main(int argc, char** argv) {
    const char* cmd = 0;
    const char* args[8];
    int nargs = 0, rc;
    for (int i = 0; i < 8; i++) args[i] = 0;
    for (int i = 1; i < argc; i++) {
        const char* a = argv[i];
        if (!a || !a[0]) continue;
        if (vp_streq(a, "-v") || vp_streq(a, "--verbose")) { g_verbose = 1; continue; }
        if (vp_streq(a, "--yes")) { g_opts.yes = 1; continue; }
        if (vp_streq(a, "--json")) { g_opts.json = 1; continue; }
        if (vp_streq(a, "--dry-run")) { g_opts.dry_run = 1; continue; }
        if (vp_streq(a, "--force-depends")) { g_opts.force_depends = 1; continue; }
        /* ★ v0.12.20：机器可读进度（只有应用商店会用；见 vp_progress 的说明） */
        if (vp_streq(a, "--machine-progress")) { g_machine_prog = 1; continue; }
        /* ★ v0.14.0：分页/搜索的数值参数。放在这里（不是各命令里）有两个原因：
         *   ① 商店 runner 在**每条**命令后面都追加 --machine-progress，所以参数位置不固定；
         *   ② 这三个开关在任何位置都能被吃掉，命令体只读全局量，不需要各自解析。 */
        if (vp_streq(a, "--page"))      { if (i + 1 < argc) g_page = vp_atoi(argv[++i]); continue; }
        if (vp_streq(a, "--page-size")) { if (i + 1 < argc) g_page_size = vp_atoi(argv[++i]); continue; }
        if (vp_streq(a, "--limit"))     { if (i + 1 < argc) g_limit = vp_atoi(argv[++i]); continue; }
        if (vp_streq(a, "--skip"))      { if (i + 1 < argc) g_skip = vp_atoi(argv[++i]); continue; }
        if (vp_streq(a, "--root")) {
            if (i + 1 < argc) vp_strcpy_cap(g_root, VP_MAX_PATH, argv[++i]);
            continue;
        }
        if (a[0] == '-') { out_line("vpm: unknown option %s", a); usage(); return VP_E_USAGE; }
        if (!cmd) cmd = a;
        else if (nargs < 8) args[nargs++] = a;
    }

    /* 无参数：任务文件模式（零键盘验收入口），没有任务文件就打印用法 */
    if (!cmd) {
        /* ★ v0.12.20：锁探针必须在 boot_state 之前（fork 页预算，见 task_head_is 的说明） */
        if (task_head_is("lockprobe")) {
            /* 任务文件的**唯一**一行就是 lockprobe。这里补上与 task_run 逐字相同的两行收尾，
             * 验收判据（cmd=lockprobe rc=ok / task done ok=1 fail=0）因此仍成立。 */
            const int prc = lockprobe();
            vp_log(VP_TAG, "task line=1 cmd=lockprobe argc=0 rc=%s", vp_err_name(prc));
            vp_log(VP_TAG, "task done lines=1 ok=%d fail=%d expect_fail=0",
                   (prc == VP_OK) ? 1 : 0, (prc == VP_OK) ? 0 : 1);
            return prc;
        }
        rc = boot_state(1);
        if (rc != VP_OK) return rc;
        rc = task_run();
        if (rc == -1) { usage(); return VP_E_USAGE; }
        return rc;
    }
    if (vp_streq(cmd, "selftest")) {
        if (boot_state(0) != VP_OK) return VP_E_NOMEM;
        return vp_selftest();
    }
    if (vp_streq(cmd, "help")) { usage(); return VP_OK; }
    /* ★ v0.12.20：文件锁探针。**必须在 boot_state（= vp_global_init 的几张大表 mmap）之前**：
     *   内核 fork 是整页复制、上限 256 页，表映射好之后再 fork 会失败（见 lockprobe 的注释）。 */
    if (vp_streq(cmd, "lockprobe")) return lockprobe();

    rc = boot_state(1);
    if (rc != VP_OK) return rc;
    vp_progress("start", 0, cmd);
    return run_one(cmd, args, nargs);
}
