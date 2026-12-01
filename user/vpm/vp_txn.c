/* vp_txn.c - ★ 事务与回滚：/var/lib/vpm/txn.journal 是"已经动过哪些文件"的唯一真源
 * ============================================================================
 * 目标只有一个：**任何时刻被 kill -9 / 断电，重启后 DB 与文件系统必须一致**。
 * 做到这一点的两条铁律（代码里每一处都围着它们转）：
 *
 *   ① **先记账，后动手。** 每条 note_* 必须在返回前把这一行**写进 journal 并用独立读回
 *      校验过**；调用方拿到 VP_OK 才允许创建/覆盖/删除那个文件。于是不变量是：
 *      "盘上有这条记录 ⊇ 已经发生了的动作"。反过来会怎样：先写文件再记日志，
 *      中间断电 -> 文件变了但日志没有 -> 重启后没人知道要回滚 -> 孤儿文件永久留下。
 *
 *   ② **回滚必须逆序，且失败必须计数。** 逆序（后做的先撤）才能保证依赖方向正确；
 *      单步失败照样继续把剩下能救的救回来，最后 `failed=<m>` 如实报出 ——
 *      绝不用"看起来回滚完了"骗验收。
 *
 * ==================== 为什么不是"open(O_APPEND) 追加一行" ====================
 * 任务书的建议写法是 `open(journal, O_WRONLY|O_APPEND|O_CREAT)` 写一行 close。但 vpm.h
 * 只给了四个 flag（VP_O_RDONLY/WRONLY/CREAT/TRUNC，vpm.h:244-247），**没有 O_APPEND**，
 * 而 vp_open 是另一个模块写的映射层（user/vpm/vp_os_ring3.c:80-87 只翻译那三位）。
 * 硬塞一个位进去（比如 8）会被后端忽略 -> 写落在文件游标 0 -> **把 journal 头覆盖掉**，
 * 这是最坏的失败方式（日志被毁 = 永远回滚不了）。
 * 所以这里**先探针实测**后端行为（见 tx_probe_wmode），再二选一：
 *   - append 模式：每条 note 只写新增的那一行（真追加，最省）；
 *   - inplace 模式：整篇镜像重写（新内容 = 旧内容 + 新行，重叠前缀逐字节相同，
 *     所以"写一半"留下的永远是一条有效前缀 + 一条可能被撕裂的尾巴，解析时忽略尾巴）。
 * 两条路都会**独立读回校验**；校验不过就报 VP_E_IO，调用方中止（它还没动过任何文件）。
 *
 * ==================== 崩溃窗口的如实说明（不吹"完全原子"） ====================
 *   * note_* 之间崩：journal 里是完整记录，recvm/rollback 逐条逆序撤，幂等；
 *   * journal 最后一行被撕裂：解析时**忽略这条不完整尾巴**——它是安全的，因为
 *     "记录没写全"意味着"对应的动作还没开始"（铁律 ①）；
 *   * journal 文件 0 字节（连 "TXN 1" 都没落盘）：等于没有任何记录 -> 直接删掉空日志。
 *     （注意这与**状态库**的 0 字节完全不同：库的 0 字节 = CORRUPT，见 vp_db.c 文件头 ②。）
 *   * commit 之后崩：最后一条是 COMMIT -> 只删日志，不回滚；
 *   * rollback 中途崩：日志还在 -> 下次 recover 再来一遍（undo 动作全部幂等）。
 * ============================================================================
 */
#include <stdint.h>
#include <stddef.h>
#include <errno.h>

#include "vpm.h"

/* 写 journal 的模式（由 tx_probe_wmode 实测决定） */
#define TX_W_UNKNOWN 0
#define TX_W_INPLACE 1     /* 写落在游标 0：整篇镜像重写 */
#define TX_W_APPEND  2     /* 后端把不带 TRUNC 的写当成追加：只写新行 */

#define TX_MIRROR_MAX (64 * 1024)   /* journal 全篇镜像/读取上限 */
#define TX_IO_CHUNK   (16 * 1024)   /* 复制文件的块大小 */
#define TX_MAX_REC    4096          /* journal 最多几条记录（64 KiB 够放 ~2000 行，留足）*/

static const char* s_tag = VP_TAG;      /* vp_txn_set_tag 可改 */
static char s_id[VP_MAX_NAME + 16];     /* 本事务 id（vp_txn_begin 传入，原样写进 BEGIN/COMMIT）*/
static int  s_active;                   /* 1 = 有未提交事务 */
static int  s_seq;                      /* note 序号（备份文件名用）*/
static int  s_steps;                    /* 本事务已记了几条动作 */
static int  s_wmode = TX_W_UNKNOWN;

/* 大缓冲：懒映射、进程内复用（本运行时没有 munmap，不能每次调用都新映射）*/
static char* s_mirror;                  /* TX_MIRROR_MAX：journal 镜像（写 journal 的唯一内容源）*/
static int   s_mlen;
static char* s_jbuf;                    /* TX_MIRROR_MAX：读 journal 用 */
static unsigned char* s_io;             /* TX_IO_CHUNK：复制/读回块 */
static int* s_offs;                     /* TX_MAX_REC：记录行偏移 */
static int* s_mk;                       /* TX_MAX_REC：MKDIR 记录偏移（回滚时按深度倒序删）*/

/* ==================== 小工具 ==================== */

static int tx_strlen(const char* s) {
    int n = 0;
    if (!s) return 0;
    while (s[n]) n++;
    return n;
}

/* 常量字符串一律去掉前导 '/'：journal / backup 里的路径都用相对形式（root 前缀交给 vp_path）。*/
static const char* tx_rel(const char* abs) {
    if (!abs) return "";
    return (abs[0] == '/') ? abs + 1 : abs;
}

/* ==================== 缓冲区 ==================== */

static int tx_alloc(void) {
    if (!s_mirror) s_mirror = (char*)vp_map(TX_MIRROR_MAX);
    if (!s_jbuf) s_jbuf = (char*)vp_map(TX_MIRROR_MAX);
    if (!s_io) s_io = (unsigned char*)vp_map(TX_IO_CHUNK);
    if (!s_offs) s_offs = (int*)vp_map((long)TX_MAX_REC * (long)sizeof(int));
    if (!s_mk) s_mk = (int*)vp_map((long)TX_MAX_REC * (long)sizeof(int));
    if (!s_mirror || !s_jbuf || !s_io || !s_offs || !s_mk) {
        vp_log(s_tag, "txn fatal stage=alloc reason=mmap-failed need=%d+%d+%d", TX_MIRROR_MAX,
               TX_MIRROR_MAX, TX_IO_CHUNK);
        return VP_E_NOMEM;
    }
    return VP_OK;
}

/* ==================== 路径 ==================== */

/* rel（相对，不带前导 '/'）-> root 下的完整路径。所有磁盘动作都必须走它。 */
static int tx_full(char* out, int cap, const char* rel) {
    char sl[VP_MAX_PATH];
    if (!out || cap <= 0 || !rel || !rel[0]) return VP_E_PATH;
    if (rel[0] == '/') {
        if (vp_path(out, cap, g_root, rel) < 0) return VP_E_PATH;
        return VP_OK;
    }
    sl[0] = '/';
    if (vp_strcpy_cap(sl + 1, (int)sizeof sl - 1, rel) < 0) return VP_E_PATH;
    if (vp_path(out, cap, g_root, sl) < 0) return VP_E_PATH;
    return VP_OK;
}

/* 调用方给的 rel：允许带也可不带前导 '/'，统一成"不带"。**禁止空格/Tab/CR/LF**：
 * journal 是空格分隔的一行一条文本，路径里带空格会让"BACKUP <rel> <bak>"无法无歧义解析。
 * 与其解析时猜，不如在记账这一步就如实报 VP_E_PATH（vp_rel_path_ok 本身是允许空格的）。*/
static int tx_norm(const char* rel, char* out, int cap) {
    int n = 0;
    if (!rel || !out || cap <= 0) return VP_E_PATH;
    if (rel[0] == '/') rel++;
    for (int i = 0; rel[i]; i++) {
        const char c = rel[i];
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r') return VP_E_PATH;
        if (n >= cap - 1) return VP_E_PATH;
        out[n++] = c;
    }
    out[n] = 0;
    if (n == 0) return VP_E_PATH;
    return vp_rel_path_ok(out);
}

/* "a/b/c" -> "c"（备份文件名用）*/
static const char* tx_base(const char* rel) {
    const char* b = rel;
    for (int i = 0; rel[i]; i++) if (rel[i] == '/') b = rel + i + 1;
    return b;
}

/* mkdir -p（相对形式）。已存在不算错。 */
static int tx_mkdir_p(const char* rel_dir) {
    char part[VP_MAX_PATH];
    char full[VP_MAX_PATH];
    int n = 0;
    if (!rel_dir || !rel_dir[0]) return VP_E_PATH;
    for (int i = 0;; i++) {
        const char c = rel_dir[i];
        if (c == '/' || c == 0) {
            part[n] = 0;
            if (n > 0) {
                if (tx_full(full, (int)sizeof full, part) != VP_OK) return VP_E_PATH;
                const int rc = vp_mkdir(full, 0755);
                /* ★ 不能只认 -EEXIST：本内核的 mkdir(83) 对"已存在的目录"实测返回 -2（-ENOENT），
                 *   于是 /var、/var/lib/vpm 这种**本来就存在**的目录会让事务开不起来
                 *   （实机日志：txn mkdir state=failed path=/var rc=-2 -> txn begin rc=io）。
                 *   判据改成"报错但确实是目录就算过" —— 与 vpm.c 的 mkdirs_noted 同一条语义。 */
                if (rc < 0 && rc != -EEXIST && !vp_isdir(full)) {
                    vp_log(s_tag, "txn mkdir state=warn path=%s rc=%d (继续；真正的写入会再判)", full, rc);
                }
            }
            if (c == 0) break;
            if (n >= (int)sizeof part - 2) return VP_E_PATH;
            part[n++] = '/';
        } else {
            if (n >= (int)sizeof part - 1) return VP_E_PATH;
            part[n++] = c;
        }
    }
    return VP_OK;
}

/* ==================== journal 行拼装 ==================== */

/* 往 s_mirror 尾部追加（超限 -> -1，调用方如实报 NOMEM，绝不写半截）*/
static int tx_mput(const char* s, int n) {
    if (n < 0) n = tx_strlen(s);
    if (s_mlen + n + 1 > TX_MIRROR_MAX) return -1;
    for (int i = 0; i < n; i++) s_mirror[s_mlen + i] = s[i];
    s_mlen += n;
    s_mirror[s_mlen] = 0;
    return 0;
}

/* 一行记录 = "<TAG> <a>\n" 或 "<TAG> <a> <b>\n"，同时写进镜像。
 * 返回该行在 caller 缓冲里的长度（>0）/ -1 装不下。*/
static int tx_mkline(char* out, int cap, const char* tag, const char* a, const char* b) {
    int n = 0;
    const char* parts[3];
    int np = 0;
    parts[np++] = tag;
    if (a) parts[np++] = a;
    if (b) parts[np++] = b;
    for (int k = 0; k < np; k++) {
        if (k) {
            if (n + 1 >= cap) return -1;
            out[n++] = ' ';
        }
        for (int i = 0; parts[k][i]; i++) {
            if (n + 1 >= cap) return -1;
            out[n++] = parts[k][i];
        }
    }
    if (n + 1 >= cap) return -1;
    out[n++] = '\n';
    out[n] = 0;
    return n;
}

/* ==================== journal 读写 ==================== */

static int tx_jpath(char* out, int cap) {
    return tx_full(out, cap, tx_rel(VP_FILE_JOURNAL));
}

/* 探针文件路径：<root>/var/lib/vpm/.wprobe（先保证 state 目录存在）*/
static int tx_ensure_probe_path(char* out, int cap) {
    if (tx_mkdir_p(tx_rel(VP_DIR_STATE)) != VP_OK) return VP_E_IO;
    return tx_full(out, cap, "var/lib/vpm/.wprobe");
}
/* 探针：实测"不带 TRUNC 的写"落在哪里。
 *   TRUNC 写 "AB" -> 不带 TRUNC 写 "CD" -> 读回
 *        读回 "ABCD" = 追加语义 -> TX_W_APPEND（每条记录只写一行）
 *        读回 "CD"   = 游标 0 覆盖 -> TX_W_INPLACE（整篇镜像重写）
 *   拿不到结论就按 INPLACE 处理（更保守：永远整篇写，不依赖后端追加语义）。*/
static void tx_probe_wmode(void) {
    char pp[VP_MAX_PATH];
    unsigned char probe[8];
    if (tx_ensure_probe_path(pp, (int)sizeof pp) != VP_OK) {
        s_wmode = TX_W_INPLACE;
        return;
    }
    int ok = 0;
    int fd = vp_open(pp, VP_O_WRONLY | VP_O_CREAT | VP_O_TRUNC);
    if (fd >= 0) {
        if (vp_write(fd, "AB", 2) == 2) ok = 1;
        vp_close(fd);
    }
    if (ok) {
        ok = 0;
        fd = vp_open(pp, VP_O_WRONLY);            /* 不带 TRUNC */
        if (fd >= 0) {
            if (vp_write(fd, "CD", 2) == 2) ok = 1;
            vp_close(fd);
        }
    }
    if (!ok) {
        vp_unlink(pp);
        s_wmode = TX_W_INPLACE;
        vp_log(s_tag, "txn journal write=inplace probe=failed reason=cannot-write-state-dir");
        return;
    }
    for (int i = 0; i < 8; i++) probe[i] = 0;
    const int n = vp_read_file(pp, probe, 8);
    vp_unlink(pp);
    if (n == 4 && probe[0] == 'A' && probe[1] == 'B' && probe[2] == 'C' && probe[3] == 'D') {
        s_wmode = TX_W_APPEND;
        vp_log(s_tag, "txn journal write=append probe=ok");
    } else if (n == 2 && probe[0] == 'C' && probe[1] == 'D') {
        s_wmode = TX_W_INPLACE;
        vp_log(s_tag, "txn journal write=inplace probe=ok reason=backend-writes-at-offset-0");
    } else {
        s_wmode = TX_W_INPLACE;
        vp_log(s_tag, "txn journal write=inplace probe=ok reason=unexpected-len-%d", n);
    }
}


/* 独立读回校验：append 模式下比对尾部；inplace 模式下整篇逐字节比对。
 * 这是"这条记录真的在盘上"的唯一证据（没有 fsync）。 */
static int tx_verify(const char* line, int llen, char* err, int errcap) {
    char jp[VP_MAX_PATH];
    if (tx_jpath(jp, (int)sizeof jp) != VP_OK) return VP_E_PATH;
    const int n = vp_read_file(jp, (unsigned char*)s_jbuf, TX_MIRROR_MAX);
    if (n < 0) {
        if (err && errcap > 0) vp_fmt(err, errcap, "journal readback failed rc=%d", n);
        return VP_E_IO;
    }
    if (s_wmode == TX_W_APPEND) {
        if (n < llen) {
            if (err && errcap > 0) vp_fmt(err, errcap, "journal readback short %d < %d", n, llen);
            return VP_E_IO;
        }
        for (int i = 0; i < llen; i++) {
            if (s_jbuf[n - llen + i] != line[i]) {
                if (err && errcap > 0) {
                    vp_fmt(err, errcap, "journal readback tail mismatch at %d", i);
                }
                return VP_E_IO;
            }
        }
        return VP_OK;
    }
    if (n != s_mlen) {
        if (err && errcap > 0) vp_fmt(err, errcap, "journal readback len %d != mirror %d", n, s_mlen);
        return VP_E_IO;
    }
    for (int i = 0; i < n; i++) {
        if (s_jbuf[i] != s_mirror[i]) {
            if (err && errcap > 0) vp_fmt(err, errcap, "journal readback mismatch at byte %d", i);
            return VP_E_IO;
        }
    }
    return VP_OK;
}

/* 把镜像整篇写进 journal（新建/重建时用：此时没有历史可丢）。 */
static int tx_jcreate(char* err, int errcap) {
    char jp[VP_MAX_PATH];
    if (tx_jpath(jp, (int)sizeof jp) != VP_OK) return VP_E_PATH;
    const int fd = vp_open(jp, VP_O_WRONLY | VP_O_CREAT | VP_O_TRUNC);
    if (fd < 0) {
        if (err && errcap > 0) vp_fmt(err, errcap, "open(%s) failed rc=%d", jp, fd);
        return VP_E_IO;
    }
    int off = 0;
    while (off < s_mlen) {
        const long w = vp_write(fd, s_mirror + off, (long)(s_mlen - off));
        if (w <= 0) {
            vp_close(fd);
            if (err && errcap > 0) vp_fmt(err, errcap, "write(%s) failed at %d/%d", jp, off, s_mlen);
            return VP_E_IO;
        }
        off += (int)w;
    }
    vp_close(fd);
    /* 两种模式下这个校验都成立：append 模式比对"长度 = s_mlen 的尾部"（正好是整篇），
     * inplace 模式整篇比对。 */
    return tx_verify(s_mirror, s_mlen, err, errcap);
}

/* ★ 核心：把一条记录落盘并读回校验，**返回 VP_OK 之后才允许调用方动手**。 */
static int tx_jappend(const char* line, int llen, char* err, int errcap) {
    char jp[VP_MAX_PATH];
    if (tx_jpath(jp, (int)sizeof jp) != VP_OK) return VP_E_PATH;
    if (tx_mput(line, llen) != 0) {
        if (err && errcap > 0) {
            vp_fmt(err, errcap, "journal mirror full (%d bytes) - too many notes in one transaction",
                   TX_MIRROR_MAX);
        }
        return VP_E_NOMEM;
    }
    /* ★ 绝不带 VP_O_TRUNC：append 模式下 TRUNC 会把前面所有记录抹掉（最坏的失败方式）。
     * inplace 模式下也靠"新内容以旧内容为前缀、且比旧内容长"来避免截断 —— 写落在游标 0，
     * 长度只会变长，旧字节被新字节逐字节覆盖成同样的内容。 */
    const int fd = vp_open(jp, VP_O_WRONLY | VP_O_CREAT);
    if (fd < 0) {
        if (err && errcap > 0) vp_fmt(err, errcap, "open(%s) failed rc=%d", jp, fd);
        return VP_E_IO;
    }
    /* append 模式只写新行（真追加）；inplace 模式整篇重写（新内容以旧内容为前缀，
     * 所以重叠区字节完全相同 —— 写一半也只会留下"有效前缀 + 尾巴"）。 */
    const char* p = (s_wmode == TX_W_APPEND) ? line : s_mirror;
    const int total = (s_wmode == TX_W_APPEND) ? llen : s_mlen;
    int off = 0;
    while (off < total) {
        const long w = vp_write(fd, p + off, (long)(total - off));
        if (w <= 0) {
            vp_close(fd);
            if (err && errcap > 0) vp_fmt(err, errcap, "write(%s) failed at %d/%d", jp, off, total);
            return VP_E_IO;
        }
        off += (int)w;
    }
    vp_close(fd);
    return tx_verify(line, llen, err, errcap);
}

/* 清备份目录（尽力而为；失败只报数，不算回滚失败 —— 孤儿备份不影响一致性）*/
static void tx_purge_backups(void) {
    char dir[VP_MAX_PATH];
    char full[VP_MAX_PATH];
    if (tx_full(dir, (int)sizeof dir, tx_rel(VP_DIR_BACKUP)) != VP_OK) return;
    const int dfd = vp_dir_open(dir);
    if (dfd < 0) return;                    /* 目录不存在 = 没什么可清 */
    char name[40];
    int kind = 0;
    long long size = 0;
    int removed = 0, failed = 0;
    for (;;) {
        const int got = vp_dir_next(dfd, name, (int)sizeof name, &kind, &size);
        if (got <= 0) break;
        if (kind == VP_KIND_DIR) continue;
        char rel[VP_MAX_PATH];
        if (vp_fmt(rel, (int)sizeof rel, "%s/%s", tx_rel(VP_DIR_BACKUP), name) <= 0) continue;
        if (tx_full(full, (int)sizeof full, rel) != VP_OK) continue;
        if (vp_unlink(full) == 0) removed++;
        else failed++;
    }
    vp_dir_close(dfd);
    if (removed || failed) {
        vp_log(s_tag, "txn backup purge removed=%d failed=%d", removed, failed);
    }
}

/* ==================== journal 解析 ==================== */

struct TxScan {
    int nrec;        /* 记录条数（不含 "TXN 1" 头）*/
    int last_commit; /* 1 = 最后一条记录是 COMMIT */
    int ncommit;
    int id_off;      /* BEGIN 的 id 在缓冲区里的偏移 */
    int id_len;
    int torn;        /* 最后一行没有 '\n'（被撕裂）已忽略 */
    int empty;       /* 1 = 没有任何有效记录 */
};

/* 行尾（不含 '\n'）；*next = 下一行起点；*complete = 是否有 '\n' */
static int tx_line_end(const char* b, int n, int pos, int* next, int* complete) {
    int i = pos;
    while (i < n && b[i] != '\n') i++;
    *complete = (i < n) ? 1 : 0;
    *next = (i < n) ? i + 1 : n;
    int e = i;
    while (e > pos && (b[e - 1] == '\r' || b[e - 1] == ' ')) e--;   /* 容忍 CR / 行尾空白 */
    return e;
}

/* 把 [s,e) 按单空格切成字段；返回字段数（>maxf 时返回 maxf+1）*/
static int tx_split(const char* b, int s, int e, int* fa, int* fl, int maxf) {
    int nf = 0;
    int a = s;
    for (int i = s; i <= e; i++) {
        if (i == e || b[i] == ' ') {
            if (nf < maxf) { fa[nf] = a; fl[nf] = i - a; }
            nf++;
            a = i + 1;
        }
    }
    return nf;
}

static int tx_feq(const char* b, int a, int len, const char* lit) {
    const int n = tx_strlen(lit);
    if (len != n) return 0;
    for (int i = 0; i < n; i++) if (b[a + i] != lit[i]) return 0;
    return 1;
}

/* 解析整篇 journal。返回 VP_OK / VP_E_TXN（日志坏了，需要人处理）。 */
static int tx_scan(const char* b, int n, int* offs, int cap, struct TxScan* out,
                   char* err, int errcap) {
    out->nrec = 0;
    out->last_commit = 0;
    out->ncommit = 0;
    out->id_off = -1;
    out->id_len = 0;
    out->torn = 0;
    out->empty = 1;
    if (n <= 0) return VP_OK;               /* 0 字节 = 什么都没记下 */

    int next = 0, complete = 0;
    int e = tx_line_end(b, n, 0, &next, &complete);
    if (!complete) {
        /* 第一行都没有换行：只可能是 "TXN 1" 的前缀（建日志时断电）。
         * 前缀 = 没有任何记录被完整写下来 -> empty；否则是真坏了。 */
        if (e <= 5 && (e == 0 || tx_feq(b, 0, e, "TXN 1"))) return VP_OK;
        if (err && errcap > 0) vp_fmt(err, errcap, "journal has a torn header line (%d bytes)", e);
        return VP_E_TXN;
    }
    if (!tx_feq(b, 0, e, "TXN 1")) {
        if (err && errcap > 0) {
            char t[24];
            int k = 0;
            for (int i = 0; i < e && k < (int)sizeof t - 1; i++) t[k++] = b[i];
            t[k] = 0;
            vp_fmt(err, errcap, "journal header must be 'TXN 1', got '%s'", t);
        }
        return VP_E_TXN;
    }

    int pos = next;
    while (pos < n) {
        const int le = tx_line_end(b, n, pos, &next, &complete);
        if (!complete) {
            /* 被撕裂的尾巴：忽略（对应的动作还没开始，见文件头铁律 ①）*/
            out->torn = 1;
            break;
        }
        const int line_start = pos;
        pos = next;
        if (le == line_start) continue;                     /* 空行：忽略 */

        int fa[4], fl[4];
        const int nf = tx_split(b, line_start, le, fa, fl, 4);
        if (nf < 1) continue;
        out->empty = 0;

        if (tx_feq(b, fa[0], fl[0], "BEGIN")) {
            /* "BEGIN <id> <pkg...>"：id 后面可以再跟包名（任务书里的格式），
             * 所以只要求 >= 1 个字段，从第 2 个字段到行尾整体当 id（日志里照原样打出来）。*/
            if (nf < 2) {
                if (err && errcap > 0) vp_fmt(err, errcap, "BEGIN needs an id field");
                return VP_E_TXN;
            }
            if (out->id_off >= 0 || out->nrec != 0) {
                if (err && errcap > 0) vp_fmt(err, errcap, "BEGIN must be the first record, once");
                return VP_E_TXN;
            }
            out->id_off = fa[1];
            out->id_len = le - fa[1];
        } else if (tx_feq(b, fa[0], fl[0], "COMMIT")) {
            if (nf < 2) {
                if (err && errcap > 0) vp_fmt(err, errcap, "COMMIT needs an id field");
                return VP_E_TXN;
            }
            out->ncommit++;
        } else if (tx_feq(b, fa[0], fl[0], "MKDIR") || tx_feq(b, fa[0], fl[0], "CREAT")) {
            if (nf != 2) {
                if (err && errcap > 0) vp_fmt(err, errcap, "MKDIR/CREAT needs exactly 1 path field");
                return VP_E_TXN;
            }
            if (out->id_off < 0) {
                if (err && errcap > 0) vp_fmt(err, errcap, "record before BEGIN");
                return VP_E_TXN;
            }
        } else if (tx_feq(b, fa[0], fl[0], "BACKUP") || tx_feq(b, fa[0], fl[0], "APPEND")) {
            if (nf != 3) {
                if (err && errcap > 0) {
                    vp_fmt(err, errcap, "BACKUP/APPEND needs exactly 2 path fields");
                }
                return VP_E_TXN;
            }
            if (out->id_off < 0) {
                if (err && errcap > 0) vp_fmt(err, errcap, "record before BEGIN");
                return VP_E_TXN;
            }
        } else {
            if (err && errcap > 0) {
                char t[20];
                int k = 0;
                for (int i = 0; i < fl[0] && k < (int)sizeof t - 1; i++) t[k++] = b[fa[0] + i];
                t[k] = 0;
                vp_fmt(err, errcap, "unknown journal record '%s' at byte %d", t, line_start);
            }
            return VP_E_TXN;
        }
        if (out->nrec >= cap) {
            if (err && errcap > 0) vp_fmt(err, errcap, "journal has more than %d records", cap);
            return VP_E_TXN;
        }
        offs[out->nrec++] = line_start;
    }
    /* 最后一条记录是不是 COMMIT（决定"提交完了"还是"要回滚"）*/
    /* 最后一条记录是不是 COMMIT */
    if (out->nrec > 0) {
        int fa[4], fl[4];
        const int s2 = offs[out->nrec - 1];
        int nn = 0, cc = 0;
        const int e2 = tx_line_end(b, n, s2, &nn, &cc);
        const int nf2 = tx_split(b, s2, e2, fa, fl, 4);
        out->last_commit = (nf2 >= 1 && tx_feq(b, fa[0], fl[0], "COMMIT")) ? 1 : 0;
    }
    if (out->ncommit > 1 || (out->ncommit == 1 && !out->last_commit)) {
        if (err && errcap > 0) vp_fmt(err, errcap, "COMMIT record is not the last record");
        return VP_E_TXN;
    }
    return VP_OK;
}

/* journal 里那条路径的 [起, 止) —— 越界返回 0 */
static int tx_rec_field(const char* b, int n, int off, int idx, int* a, int* len) {
    int next = 0, complete = 0;
    const int e = tx_line_end(b, n, off, &next, &complete);
    int fa[4], fl[4];
    const int nf = tx_split(b, off, e, fa, fl, 4);
    if (nf <= idx) return 0;
    *a = fa[idx];
    *len = fl[idx];
    return 1;
}

static int tx_rec_is(const char* b, int n, int off, const char* tag) {
    int a = 0, len = 0;
    if (!tx_rec_field(b, n, off, 0, &a, &len)) return 0;
    return tx_feq(b, a, len, tag);
}

/* 把 [a,a+len) 拷成 NUL 结尾的 rel（并校验）；返回 VP_OK / VP_E_PATH */
static int tx_rec_path(const char* b, int a, int len, char* out, int cap) {
    char tmp[VP_MAX_PATH];
    if (len <= 0 || len >= (int)sizeof tmp) return VP_E_PATH;
    for (int i = 0; i < len; i++) tmp[i] = b[a + i];
    tmp[len] = 0;
    return tx_norm(tmp, out, cap);
}

/* ==================== 文件复制（备份 / 恢复）==================== */

/* src -> dst（都是相对形式），整文件逐块复制 + 关闭前不依赖任何缓存。 */
static int tx_copy(const char* src_rel, const char* dst_rel, int* out_bytes, char* err, int errcap) {
    char sp[VP_MAX_PATH], dp[VP_MAX_PATH];
    if (tx_full(sp, (int)sizeof sp, src_rel) != VP_OK ||
        tx_full(dp, (int)sizeof dp, dst_rel) != VP_OK) {
        if (err && errcap > 0) vp_fmt(err, errcap, "copy path too long: %s -> %s", src_rel, dst_rel);
        return VP_E_PATH;
    }
    const int in = vp_open(sp, VP_O_RDONLY);
    if (in < 0) {
        if (err && errcap > 0) vp_fmt(err, errcap, "copy open(%s) failed rc=%d", sp, in);
        return VP_E_IO;
    }
    const int out = vp_open(dp, VP_O_WRONLY | VP_O_CREAT | VP_O_TRUNC);
    if (out < 0) {
        vp_close(in);
        if (err && errcap > 0) vp_fmt(err, errcap, "copy create(%s) failed rc=%d", dp, out);
        return VP_E_IO;
    }
    int total = 0;
    for (;;) {
        const long got = vp_read(in, s_io, (long)TX_IO_CHUNK);
        if (got < 0) {
            vp_close(in);
            vp_close(out);
            if (err && errcap > 0) vp_fmt(err, errcap, "copy read(%s) failed rc=%ld", sp, got);
            return VP_E_IO;
        }
        if (got == 0) break;
        int off = 0;
        while (off < (int)got) {
            const long w = vp_write(out, s_io + off, (long)((int)got - off));
            if (w <= 0) {
                vp_close(in);
                vp_close(out);
                if (err && errcap > 0) vp_fmt(err, errcap, "copy write(%s) failed rc=%ld", dp, w);
                return VP_E_IO;
            }
            off += (int)w;
        }
        total += (int)got;
    }
    vp_close(in);
    vp_close(out);
    if (out_bytes) *out_bytes = total;
    return VP_OK;
}

/* ==================== note_* ==================== */

static int tx_note_creat_norm(const char* nrel) {
    char line[VP_MAX_PATH + 8];
    char err[160];
    err[0] = 0;
    const int llen = tx_mkline(line, (int)sizeof line, "CREAT", nrel, 0);
    if (llen <= 0) return VP_E_PATH;
    const int rc = tx_jappend(line, llen, err, (int)sizeof err);
    if (rc != VP_OK) {
        vp_log(s_tag, "txn note=CREAT path=%s state=failed reason=%s", nrel, err);
        return rc;
    }
    s_steps++;
    vp_log(s_tag, "txn note=CREAT path=%s seq=%d", nrel, s_seq);
    return VP_OK;
}

int vp_txn_note_mkdir(const char* rel) {
    char nrel[VP_MAX_PATH];
    char line[VP_MAX_PATH + 8];
    char err[160];
    err[0] = 0;
    if (!s_active) {
        vp_log(s_tag, "txn note=MKDIR state=failed reason=no-active-transaction path=%s",
               rel ? rel : "(null)");
        return VP_E_TXN;
    }
    if (tx_norm(rel, nrel, (int)sizeof nrel) != VP_OK) {
        vp_log(s_tag, "txn note=MKDIR state=failed reason=bad-path path=%s", rel ? rel : "(null)");
        return VP_E_PATH;
    }
    s_seq++;
    const int llen = tx_mkline(line, (int)sizeof line, "MKDIR", nrel, 0);
    if (llen <= 0) return VP_E_PATH;
    const int rc = tx_jappend(line, llen, err, (int)sizeof err);
    if (rc != VP_OK) {
        vp_log(s_tag, "txn note=MKDIR path=%s state=failed reason=%s", nrel, err);
        return rc;
    }
    s_steps++;
    vp_log(s_tag, "txn note=MKDIR path=%s seq=%d", nrel, s_seq);
    return VP_OK;
}

int vp_txn_note_creat(const char* rel) {
    char nrel[VP_MAX_PATH];
    if (!s_active) {
        vp_log(s_tag, "txn note=CREAT state=failed reason=no-active-transaction path=%s",
               rel ? rel : "(null)");
        return VP_E_TXN;
    }
    if (tx_norm(rel, nrel, (int)sizeof nrel) != VP_OK) {
        vp_log(s_tag, "txn note=CREAT state=failed reason=bad-path path=%s", rel ? rel : "(null)");
        return VP_E_PATH;
    }
    s_seq++;
    return tx_note_creat_norm(nrel);
}

static int tx_note_backup_or_append(const char* rel, int is_append) {
    const char* tag = is_append ? "APPEND" : "BACKUP";
    char nrel[VP_MAX_PATH];
    char full[VP_MAX_PATH];
    char bak[VP_MAX_PATH];
    char line[2 * VP_MAX_PATH + 16];
    char err[160];
    err[0] = 0;
    if (!s_active) {
        vp_log(s_tag, "txn note=%s state=failed reason=no-active-transaction path=%s", tag,
               rel ? rel : "(null)");
        return VP_E_TXN;
    }
    if (tx_norm(rel, nrel, (int)sizeof nrel) != VP_OK) {
        vp_log(s_tag, "txn note=%s state=failed reason=bad-path path=%s", tag, rel ? rel : "(null)");
        return VP_E_PATH;
    }
    if (tx_full(full, (int)sizeof full, nrel) != VP_OK) return VP_E_PATH;

    /* 目标不存在：没有"旧内容"要备份，按新建记（回滚 = 删掉它）*/
    if (!vp_exists(full)) {
        s_seq++;
        vp_log(s_tag, "txn note=%s path=%s state=absent act=creat", tag, nrel);
        return tx_note_creat_norm(nrel);
    }
    if (tx_mkdir_p(tx_rel(VP_DIR_BACKUP)) != VP_OK) {
        vp_log(s_tag, "txn note=%s path=%s state=failed reason=mkdir-backup", tag, nrel);
        return VP_E_IO;
    }
    s_seq++;
    const int n = vp_fmt(bak, (int)sizeof bak, "%s/%d.%s", tx_rel(VP_DIR_BACKUP), s_seq, tx_base(nrel));
    if (n <= 0 || n >= (int)sizeof bak) {
        vp_log(s_tag, "txn note=%s path=%s state=failed reason=backup-name-too-long", tag, nrel);
        return VP_E_PATH;
    }
    if (vp_rel_path_ok(bak) != VP_OK) {
        vp_log(s_tag, "txn note=%s path=%s state=failed reason=backup-path-invalid bak=%s", tag, nrel, bak);
        return VP_E_PATH;
    }
    /* ★ 先复制、后记账。反过来（先记账再复制）崩在中间 = 回滚会从半截备份恢复，
     *   那才是真的丢数据；现在崩在复制中途只会留一个孤儿备份文件，原文件还没人动过。*/
    int bytes = 0;
    const int crc = tx_copy(nrel, bak, &bytes, err, (int)sizeof err);
    if (crc != VP_OK) {
        vp_log(s_tag, "txn note=%s path=%s state=failed reason=backup-copy: %s", tag, nrel, err);
        return crc;
    }
    const int llen = tx_mkline(line, (int)sizeof line, tag, nrel, bak);
    if (llen <= 0) return VP_E_PATH;
    const int rc = tx_jappend(line, llen, err, (int)sizeof err);
    if (rc != VP_OK) {
        /* 记录没落盘 -> 这份备份没人知道，删掉（原文件仍未被动过）*/
        char bfull[VP_MAX_PATH];
        if (tx_full(bfull, (int)sizeof bfull, bak) == VP_OK) vp_unlink(bfull);
        vp_log(s_tag, "txn note=%s path=%s state=failed reason=%s", tag, nrel, err);
        return rc;
    }
    s_steps++;
    vp_log(s_tag, "txn note=%s path=%s seq=%d bak=%s bytes=%d", tag, nrel, s_seq, bak, bytes);
    return VP_OK;
}

int vp_txn_note_backup(const char* rel) { return tx_note_backup_or_append(rel, 0); }
int vp_txn_note_append(const char* rel) { return tx_note_backup_or_append(rel, 1); }

/* ==================== begin / commit ==================== */

void vp_txn_set_tag(const char* tag) {
    s_tag = (tag && tag[0]) ? tag : VP_TAG;
}

int vp_txn_begin(const char* id) {
    char err[192];
    char jp[VP_MAX_PATH];
    err[0] = 0;
    if (s_active) {
        vp_log(s_tag, "txn begin id=%s state=failed reason=transaction-already-active", id ? id : "?");
        return VP_E_TXN;
    }
    if (!id || !id[0]) {
        vp_log(s_tag, "txn begin state=failed reason=empty-id");
        return VP_E_USAGE;
    }
    for (int i = 0; id[i]; i++) {
        if (id[i] == '\n' || id[i] == '\r') {      /* id 会原样写进 journal 行 */
            vp_log(s_tag, "txn begin state=failed reason=id-contains-newline");
            return VP_E_USAGE;
        }
    }
    if (vp_strcpy_cap(s_id, (int)sizeof s_id, id) < 0) {
        vp_log(s_tag, "txn begin state=failed reason=id-too-long cap=%d", (int)sizeof s_id - 1);
        return VP_E_USAGE;
    }
    const int arc = tx_alloc();
    if (arc != VP_OK) return arc;
    if (tx_mkdir_p(tx_rel(VP_DIR_STATE)) != VP_OK) {
        vp_log(s_tag, "txn begin id=%s state=failed reason=mkdir-state root='%s'", s_id, g_root);
        return VP_E_IO;
    }
    if (tx_jpath(jp, (int)sizeof jp) != VP_OK) {
        vp_log(s_tag, "txn begin id=%s state=failed reason=path-too-long root='%s'", s_id, g_root);
        return VP_E_PATH;
    }

    /* ---- 已有 journal：绝不覆盖别人的事务 ---- */
    if (vp_exists(jp)) {
        const int n = vp_read_file(jp, (unsigned char*)s_jbuf, TX_MIRROR_MAX);
        if (n < 0) {
            vp_log(s_tag, "txn begin id=%s state=failed reason=journal-unreadable rc=%d path=%s",
                   s_id, n, jp);
            return VP_E_TXN;
        }
        struct TxScan sc;
        const int src = tx_scan(s_jbuf, n, s_offs, TX_MAX_REC, &sc, err, (int)sizeof err);
        if (src != VP_OK) {
            /* 坏的 journal 不删、不覆盖：必须人去看（删了就可能把"该回滚的东西"抹掉）*/
            vp_log(s_tag, "txn begin id=%s state=failed rc=txn reason=journal-corrupt: %s", s_id, err);
            return VP_E_TXN;
        }
        if (sc.nrec > 0 && sc.last_commit) {
            vp_log(s_tag, "txn begin id=%s stale=committed action=remove-journal path=%s", s_id, jp);
            if (vp_unlink(jp) != 0) {
                vp_log(s_tag, "txn begin id=%s state=warn reason=unlink-stale-failed", s_id);
            }
            tx_purge_backups();
        } else if (sc.nrec > 0) {
            char old[VP_MAX_NAME + 16];
            int k = 0;
            if (sc.id_off >= 0) {
                for (int i = 0; i < sc.id_len && k < (int)sizeof old - 1; i++) old[k++] = s_jbuf[sc.id_off + i];
            }
            old[k] = 0;
            /* 契约只有返回值、没有 err 参数：把要求的措辞原样写进日志行 */
            vp_log(s_tag, "txn begin id=%s state=failed reason=pending transaction %s (records=%d "
                   "path=%s; 先跑 vp_txn_recover 或人工处理)", s_id, k ? old : "?", sc.nrec, jp);
            return VP_E_TXN;
        } else {
            /* 0 字节 / 撕裂到没有任何完整记录：没有任何动作被记下来 -> 可以安全重建 */
            vp_log(s_tag, "txn begin id=%s stale=no-record action=remove-journal path=%s", s_id, jp);
            if (vp_unlink(jp) != 0) {
                vp_log(s_tag, "txn begin id=%s state=warn reason=unlink-empty-failed", s_id);
            }
        }
    }

    /* ---- 建新 journal：TXN 1 / BEGIN <id> ---- */
    s_wmode = TX_W_UNKNOWN;
    tx_probe_wmode();
    s_mlen = 0;
    s_mirror[0] = 0;
    if (tx_mput("TXN 1\n", 6) != 0) return VP_E_NOMEM;
    {
        char line[VP_MAX_NAME + 32];
        const int llen = tx_mkline(line, (int)sizeof line, "BEGIN", s_id, 0);
        if (llen <= 0) return VP_E_PATH;
        if (tx_mput(line, llen) != 0) return VP_E_NOMEM;
    }
    const int crc = tx_jcreate(err, (int)sizeof err);
    if (crc != VP_OK) {
        /* 建不出一份可信的 journal：不留半截文件，如实失败（没动过任何包文件）*/
        vp_unlink(jp);
        vp_log(s_tag, "txn begin id=%s state=failed reason=journal-create: %s", s_id, err);
        return crc;
    }
    s_seq = 0;
    s_steps = 0;
    s_active = 1;
    vp_log(s_tag, "txn begin id=%s journal=%s write=%s", s_id, jp,
           (s_wmode == TX_W_APPEND) ? "append" : "inplace");
    return VP_OK;
}

int vp_txn_commit(void) {
    char err[192];
    char jp[VP_MAX_PATH];
    char line[VP_MAX_NAME + 32];
    err[0] = 0;
    if (!s_active) {
        vp_log(s_tag, "txn commit state=failed reason=no-active-transaction");
        return VP_E_TXN;
    }
    if (tx_jpath(jp, (int)sizeof jp) != VP_OK) return VP_E_PATH;
    const int llen = tx_mkline(line, (int)sizeof line, "COMMIT", s_id, 0);
    if (llen <= 0) return VP_E_PATH;
    int rc = tx_jappend(line, llen, err, (int)sizeof err);
    if (rc != VP_OK) {
        /* COMMIT 没落盘 -> 不许说提交成功：日志还在，重启后 recover 会回滚 */
        vp_log(s_tag, "txn commit id=%s state=failed reason=commit-record: %s", s_id, err);
        return rc;
    }
    /* 读回整篇再断言一次：最后一条记录就是 COMMIT，且整篇仍然可解析 */
    const int n = vp_read_file(jp, (unsigned char*)s_jbuf, TX_MIRROR_MAX);
    if (n < 0) {
        vp_log(s_tag, "txn commit id=%s state=failed reason=readback rc=%d", s_id, n);
        return VP_E_IO;
    }
    struct TxScan sc;
    const int src = tx_scan(s_jbuf, n, s_offs, TX_MAX_REC, &sc, err, (int)sizeof err);
    if (src != VP_OK || !sc.last_commit) {
        vp_log(s_tag, "txn commit id=%s state=failed reason=commit-not-durable detail=%s", s_id,
               (src != VP_OK) ? err : "last record is not COMMIT");
        return VP_E_IO;
    }
    if (vp_unlink(jp) != 0) {
        vp_log(s_tag, "txn commit id=%s state=warn reason=unlink-journal-failed path=%s "
               "(重启后 recover 看到 COMMIT 会自己删)", s_id, jp);
    }
    tx_purge_backups();
    s_active = 0;
    vp_log(s_tag, "txn commit id=%s steps=%d", s_id, s_steps);
    return VP_OK;
}

/* ==================== rollback / recover ==================== */

/* 把一条 BACKUP/APPEND 记录的对象恢复回去 */
static int tx_restore_from_bak(const char* b, int n, int off, int* failed, int recover) {
    char src[VP_MAX_PATH], dst[VP_MAX_PATH], err[160];
    int a = 0, len = 0;
    err[0] = 0;
    if (!tx_rec_field(b, n, off, 1, &a, &len) || tx_rec_path(b, a, len, dst, (int)sizeof dst) != VP_OK) {
        (*failed)++;
        vp_log(s_tag, "%s step=fail tag=BAK path=<?> reason=bad-record", recover ? "recover" : "txn rollback");
        return -1;
    }
    if (!tx_rec_field(b, n, off, 2, &a, &len) || tx_rec_path(b, a, len, src, (int)sizeof src) != VP_OK) {
        (*failed)++;
        vp_log(s_tag, "%s step=fail tag=BAK path=%s reason=bad-backup-record",
               recover ? "recover" : "txn rollback", dst);
        return -1;
    }
    if (tx_copy(src, dst, 0, err, (int)sizeof err) != VP_OK) {
        (*failed)++;
        vp_log(s_tag, "%s step=fail tag=BAK path=%s from=%s reason=%s",
               recover ? "recover" : "txn rollback", dst, src, err);
        return -1;
    }
    return 0;
}

/* 逆序回滚。recover=1 时日志前缀用 "recover rollback"（验收要看的格式）。*/
static int tx_rollback_core(int recover) {
    char jp[VP_MAX_PATH];
    char err[192];
    err[0] = 0;
    const int arc = tx_alloc();
    if (arc != VP_OK) return arc;
    if (tx_jpath(jp, (int)sizeof jp) != VP_OK) return VP_E_PATH;
    const int n = vp_read_file(jp, (unsigned char*)s_jbuf, TX_MIRROR_MAX);
    if (n < 0) {
        vp_log(s_tag, "%s state=failed reason=journal-unreadable rc=%d path=%s",
               recover ? "recover" : "txn rollback", n, jp);
        return VP_E_TXN;
    }
    struct TxScan sc;
    const int src = tx_scan(s_jbuf, n, s_offs, TX_MAX_REC, &sc, err, (int)sizeof err);
    if (src != VP_OK) {
        /* 坏的日志：**不删**，如实报（删了就等于把"该撤的动作"抹掉）*/
        vp_log(s_tag, "%s state=failed rc=txn reason=journal-corrupt: %s path=%s",
               recover ? "recover" : "txn rollback", err, jp);
        return VP_E_TXN;
    }
    char id[VP_MAX_NAME + 16];
    int k = 0;
    if (sc.id_off >= 0) {
        for (int i = 0; i < sc.id_len && k < (int)sizeof id - 1; i++) id[k++] = s_jbuf[sc.id_off + i];
    }
    id[k] = 0;
    if (k == 0) {
        /* 没有 BEGIN 的行：用 "?"（不是我们写出来的日志）*/
        id[0] = '?';
        id[1] = 0;
    }

    int steps = 0, failed = 0, nmk = 0;
    /* ---- 逆序处理 ---- */
    for (int r = sc.nrec - 1; r >= 0; r--) {
        const int off = s_offs[r];
        int a = 0, len = 0;
        if (tx_rec_is(s_jbuf, n, off, "BEGIN") || tx_rec_is(s_jbuf, n, off, "COMMIT")) continue;
        if (tx_rec_is(s_jbuf, n, off, "MKDIR")) {
            /* 目录最后统一删（必须从深到浅），先收集 */
            if (nmk < TX_MAX_REC) s_mk[nmk++] = off;
            steps++;
            continue;
        }
        if (tx_rec_is(s_jbuf, n, off, "CREAT")) {
            char rel[VP_MAX_PATH], full[VP_MAX_PATH];
            steps++;
            if (!tx_rec_field(s_jbuf, n, off, 1, &a, &len) ||
                tx_rec_path(s_jbuf, a, len, rel, (int)sizeof rel) != VP_OK) {
                failed++;
                vp_log(s_tag, "%s step=fail tag=CREAT path=<?> reason=bad-record",
                       recover ? "recover" : "txn rollback");
                continue;
            }
            if (tx_full(full, (int)sizeof full, rel) != VP_OK) {
                failed++;
                vp_log(s_tag, "%s step=fail tag=CREAT path=%s reason=path-too-long",
                       recover ? "recover" : "txn rollback", rel);
                continue;
            }
            const int u = vp_unlink(full);
            /* -ENOENT = 文件本来就没建起来（崩在创建之前）：已经是目标状态，不算失败 */
            if (u != 0 && u != -ENOENT) {
                failed++;
                vp_log(s_tag, "%s step=fail tag=CREAT path=%s rc=%d",
                       recover ? "recover" : "txn rollback", rel, u);
            }
            continue;
        }
        if (tx_rec_is(s_jbuf, n, off, "BACKUP")) {
            steps++;
            (void)tx_restore_from_bak(s_jbuf, n, off, &failed, recover);
            continue;
        }
        if (tx_rec_is(s_jbuf, n, off, "APPEND")) {
            steps++;
            (void)tx_restore_from_bak(s_jbuf, n, off, &failed, recover);
            continue;
        }
        /* tx_scan 已经保证只有上面几种，这里不该到达 */
        failed++;
        vp_log(s_tag, "%s step=fail reason=unknown-record off=%d",
               recover ? "recover" : "txn rollback", off);
    }

    /* ---- 删目录：按路径深度从深到浅（父目录里有子目录时先删父会 -ENOTEMPTY）---- */
    for (int pass = 0; pass < nmk; pass++) {
        int best = -1, bestd = -1;
        for (int i = 0; i < nmk; i++) {
            if (s_mk[i] < 0) continue;
            int a = 0, len = 0;
            if (!tx_rec_field(s_jbuf, n, s_mk[i], 1, &a, &len)) continue;
            int d = 1;
            for (int j = 0; j < len; j++) if (s_jbuf[a + j] == '/') d++;
            if (d > bestd) { bestd = d; best = i; }
        }
        if (best < 0) break;
        const int off = s_mk[best];
        s_mk[best] = -1;
        char rel[VP_MAX_PATH], full[VP_MAX_PATH];
        int a = 0, len = 0;
        if (!tx_rec_field(s_jbuf, n, off, 1, &a, &len) ||
            tx_rec_path(s_jbuf, a, len, rel, (int)sizeof rel) != VP_OK) {
            failed++;
            vp_log(s_tag, "%s step=fail tag=MKDIR path=<?> reason=bad-record",
                   recover ? "recover" : "txn rollback");
            continue;
        }
        if (tx_full(full, (int)sizeof full, rel) != VP_OK) {
            failed++;
            vp_log(s_tag, "%s step=fail tag=MKDIR path=%s reason=path-too-long",
                   recover ? "recover" : "txn rollback", rel);
            continue;
        }
        /* 用 vp_rmdir（rmdir(84)/_rmdir）删自己在事务里建的目录：unlink 删目录两边都失败，
         * 会把"一切正常"的回滚也染成红的。非空 = 里面有别人的文件，如实计数。 */
        const int u = vp_rmdir(full);
        if (u != 0 && u != -ENOENT) {
            failed++;
            vp_log(s_tag, "%s step=fail tag=MKDIR path=%s rc=%d%s",
                   recover ? "recover" : "txn rollback", rel, u,
                   (u == -ENOTEMPTY) ? " (not empty - 里面的文件不是我建的，保留)" : "");
        }
    }

    /* ---- 收官：删日志 + 清备份 ---- */
    if (vp_unlink(jp) != 0) {
        /* 删不掉 = 下次 recover 还会再来一遍（undo 幂等），但它确实是"没做完"，计入失败 */
        failed++;
        vp_log(s_tag, "%s step=fail tag=UNLINK-JOURNAL path=%s",
               recover ? "recover" : "txn rollback", jp);
    }
    tx_purge_backups();
    s_active = 0;
    s_mlen = 0;
    if (recover) {
        vp_log(s_tag, "recover rollback id=%s steps=%d failed=%d", id, steps, failed);
    } else {
        vp_log(s_tag, "txn rollback id=%s steps=%d failed=%d", id, steps, failed);
    }
    return (failed == 0) ? VP_OK : VP_E_IO;
}

int vp_txn_rollback(void) { return tx_rollback_core(0); }

int vp_txn_recover(void) {
    char jp[VP_MAX_PATH];
    char err[192];
    err[0] = 0;
    const int arc = tx_alloc();
    if (arc != VP_OK) return arc;
    if (tx_jpath(jp, (int)sizeof jp) != VP_OK) return VP_E_PATH;
    if (!vp_exists(jp)) {
        vp_dbg(s_tag, "recover state=clean path=%s", jp);
        return VP_OK;
    }
    const int n = vp_read_file(jp, (unsigned char*)s_jbuf, TX_MIRROR_MAX);
    if (n < 0) {
        vp_log(s_tag, "recover state=failed reason=journal-unreadable rc=%d path=%s", n, jp);
        return VP_E_TXN;
    }
    struct TxScan sc;
    const int src = tx_scan(s_jbuf, n, s_offs, TX_MAX_REC, &sc, err, (int)sizeof err);
    if (src != VP_OK) {
        vp_log(s_tag, "recover state=failed rc=txn reason=journal-corrupt: %s path=%s", err, jp);
        return VP_E_TXN;
    }
    if (sc.torn) {
        vp_log(s_tag, "recover state=warn reason=journal-tail-torn action=ignore-last-line path=%s", jp);
    }
    if (sc.nrec == 0) {
        /* 只有 TXN 头（或者空文件）：没有任何动作被记下来 -> 删掉，不算回滚 */
        vp_log(s_tag, "recover state=empty action=remove-journal path=%s", jp);
        if (vp_unlink(jp) != 0) {
            vp_log(s_tag, "recover state=warn reason=unlink-empty-failed path=%s", jp);
        }
        return VP_OK;
    }
    if (sc.last_commit) {
        char id[VP_MAX_NAME + 16];
        int k = 0;
        if (sc.id_off >= 0) {
            for (int i = 0; i < sc.id_len && k < (int)sizeof id - 1; i++) id[k++] = s_jbuf[sc.id_off + i];
        }
        id[k] = 0;
        vp_log(s_tag, "recover id=%s state=committed action=remove-journal records=%d", k ? id : "?",
               sc.nrec);
        if (vp_unlink(jp) != 0) {
            vp_log(s_tag, "recover state=warn reason=unlink-committed-failed path=%s", jp);
        }
        tx_purge_backups();
        return VP_OK;
    }
    vp_log(s_tag, "recover state=pending action=rollback records=%d path=%s", sc.nrec, jp);
    return tx_rollback_core(1);
}
