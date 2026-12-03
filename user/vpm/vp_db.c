/* vp_db.c - ★ 状态库 /var/lib/vpm/installed：严格读 + 原子写 + 查询
 * ============================================================================
 * 为什么这么写（每一条都对应一个真实会咬人的场景）：
 *
 * ① **不存在 ≠ 损坏**。文件不存在 = 还没装过任何包 = 合法的空库（VP_OK + 0 条）；
 *    文件存在但 0 字节 / 超过 VP_DB_READ_MAX / 读失败 / 任何一行解析失败 = VP_E_CORRUPT。
 *    vs_pkg.c:294 的 `if (len < 0) return VS_OK;`（"读失败 = 0 条，不是错误"）是反面教材：
 *    库被截断后整个系统以为"什么都没装"，用户装过的包从此变成孤儿文件
 *    （删不掉、覆盖不了、apps.json 里的条目也没人清）——错得最安静，代价最大。
 *
 * ② **空库也要写 1 个字节**（一个 '\n'）。本格式没有 magic/header，0 条 = 0 字节，
 *    而 0 字节又被 ① 判成 CORRUPT，会自相矛盾（卸掉最后一个包之后库就"坏"了，
 *    下次启动直接拒绝服务）。所以 g_ndb==0 时写一个空行：解析器把它当 stanza 分隔符
 *    跳过 = 0 条，文件却是 1 字节。这样"0 字节"只可能来自截断。
 *
 * ③ **原子写**：先写 installed.new → **重新 open/read 逐字节比对**（不是"写完就当成功"，
 *    本项目的 ATA 写盘没有 fsync，写完能读回来一致才算落盘）→ 尝试 rename 覆盖。
 *    ★ 但本内核的 rename(82) 不覆盖已存在的目标（返回 -EEXIST，见 vp_os_ring3.c:20-29），
 *    所以"真原子替换"在 ring3 **拿不到**；rename 非 0 一律退化成：
 *    installed → installed.bak（读回校验）→ unlink installed → .new 改名/写回 installed →
 *    再读回校验；任一步失败就用 .bak 把旧库**原样写回**；旧库本来不存在就删掉半截新库。
 *    退化路径中间有一个"库文件不存在"的极短窗口（不是"半新半旧"）：库不存在 = 空库
 *    （VP_OK + 0 条），不是坏库，且那时事务还没 COMMIT，重启后 vp_txn_recover 会回滚。
 *    绝不留半截库：半截库 + 严格读 = 整个包管理器"库存全丢"。
 *
 * ④ 大缓冲**全部 vp_map** 且**一次映射反复复用**：本运行时没有 munmap，
 *    每次 save 都新映射 1 MiB 的话第 5 次就把 16 MiB 用户窗口吃光。
 *    栈上只有小缓冲（<= 300 字节；用户栈只有 16 KiB）。
 *
 * ⑤ 字符串池 g_pool 是**和索引共用**的追加式池（池里没有 free，也不允许 reset，
 *    否则会把 g_index 里已经放进去的包名一起清掉）。所以每次 vp_db_load 都会重新
 *    把整库字符串再 put 一遍：**不要在一个进程里反复 load 同一个库**
 *    （1 MiB 池 ≈ 40 次全量库；`vpm selftest` 请只 load 一次或换临时 root）。
 * ============================================================================
 */
#include <stdint.h>
#include <stddef.h>
#include <errno.h>

#include "vpm.h"

/* vpm.h 只给了 VP_FILE_DB / VP_FILE_DB_TMP，没给 .bak 的宏；
 * 退化路径（vp_rename 缺失）需要它，见文件头 ③ 与 vp_db_save 的实现注释。 */
#define VP_DB_FILE_BAK "/var/lib/vpm/installed.bak"

#define DB_CHUNK (64 * 1024)   /* 独立读回时每次 read 的块大小 */

/* 三块大缓冲：懒映射、进程内复用。 */
static unsigned char* s_text;   /* VP_DB_READ_MAX：库文本（load 解析 / save 拼装共用）*/
static unsigned char* s_chunk;  /* DB_CHUNK：独立读回比对用的块 */
static unsigned char* s_old;    /* VP_DB_READ_MAX：退化路径里的旧库快照（只在真需要时映射）*/

/* ==================== 小工具（不引 libc）==================== */

static void db_zero(void* p, int n) {
    unsigned char* q = (unsigned char*)p;
    for (int i = 0; i < n; i++) q[i] = 0;
}

static int db_eq(const unsigned char* a, const unsigned char* b, int n) {
    for (int i = 0; i < n; i++) if (a[i] != b[i]) return 0;
    return 1;
}

/* 该行是不是"空行"（只有空格/Tab 也算空行：宿主侧测试用 Windows 编辑器存过 CRLF/空格）*/
static int db_line_blank(const char* s, int a, int b) {
    for (int i = a; i < b; i++) {
        if (s[i] != ' ' && s[i] != '\t') return 0;
    }
    return 1;
}

static int db_hex_ok(const char* s, int n) {
    if (n != 64) return 0;
    for (int i = 0; i < n; i++) {
        const char c = s[i];
        if ((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F')) continue;
        return 0;
    }
    return 1;
}

/* mkdir -p（**相对形式**，root 前缀交给 vp_path）。
 * 为什么状态库这边也需要它：vpm 第一次装包时 /var/lib/vpm 还不存在，
 * 而 vp_db_save 只负责写库文件，不能假设"别人已经建好目录了"（实测过：那样第一次
 * 安装会以 open(installed.new) = -ENOENT 失败，而且失败得很莫名其妙）。 */
static int db_mkdir_p(const char* rel_dir) {
    char part[VP_MAX_PATH];
    char full[VP_MAX_PATH];
    int n = 0;
    if (!rel_dir || !rel_dir[0]) return VP_E_PATH;
    for (int i = 0;; i++) {
        const char c = rel_dir[i];
        if (c == '/' || c == 0) {
            part[n] = 0;
            if (n > 0) {
                if (vp_path(full, (int)sizeof full, g_root, part) < 0) return VP_E_PATH;
                const int rc = vp_mkdir(full, 0755);
                /* ★ 不能只认 -EEXIST：本内核的 mkdir(83) 对"已存在的目录"实测返回 -2（-ENOENT），
                 *   而 /var、/var/lib/vpm 是构建期就存在的目录 -> 每次写库都在这里断掉
                 *   （实机日志：db mkdir state=failed path=var rc=-2 -> db save state=failed rc=io）。
                 *   判据改成"报错但确实是目录就算过"（与 vpm.c 的 mkdirs_noted 同一条语义）。 */
                /* ★ mkdir -p 的失败**不作为致命**：本内核 mkdir(83) 对"已存在的目录"实测返回 -2
                 *   （不是 -EEXIST），而 /var、/var/lib、/var/lib/vpm 都是构建期就存在的目录。
                 *   真正的判据是紧随其后的 open(CREAT)+write+读回 —— 目录真不可用会在那里如实报 io
                 *   并带上具体路径，所以这里只记一行 WARN 继续（绝不静默：日志里看得见）。 */
                if (rc < 0 && rc != -EEXIST && !vp_isdir(full)) {
                    vp_log(VP_TAG, "db mkdir state=warn path=%s rc=%d (继续；写入会再判一次)", full, rc);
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

/* "<abs 常量>" -> 相对形式（去掉前导 '/'）：给 db_mkdir_p / vp_path 用 */
static const char* db_rel(const char* abs) {
    if (!abs) return "";
    return (abs[0] == '/') ? abs + 1 : abs;
}

/* 十进制无符号解析：-1 = 非法字符 / 越界 / 空 */
static int db_dec(const char* s, int a, int b, long long* out) {
    if (b <= a) return -1;
    long long v = 0;
    for (int i = a; i < b; i++) {
        if (s[i] < '0' || s[i] > '9') return -1;
        if (v > (9223372036854775807LL - (long long)(s[i] - '0')) / 10) return -1;
        v = v * 10 + (long long)(s[i] - '0');
    }
    *out = v;
    return 0;
}

/* 四位八进制（0644 / 0755）：-1 = 不是恰好 4 位八进制数字 */
static int db_oct4(const char* s, int a, int b, int* out) {
    if (b - a != 4) return -1;
    int v = 0;
    for (int i = a; i < b; i++) {
        const char c = s[i];
        if (c < '0' || c > '7') return -1;
        v = v * 8 + (c - '0');
    }
    *out = v;
    return 0;
}

/* ==================== 错误文本：一律带 stanza/行号 ==================== */
/* 为什么单独一个函数：vp_fmt 是变参，C 里没法把 va_list 转发给另一个变参函数，
 * 所以统一"先在站点拼好 what，再交给这里加 stanza/行号前缀"。 */
static int db_cerr(char* err, int cap, int stanza, int line, const char* what) {
    if (err && cap > 0) {
        vp_fmt(err, cap, "state db corrupt: stanza %d line %d: %s", stanza, line, what);
    }
    return VP_E_CORRUPT;
}

/* ==================== 文本拼装（save 用）==================== */

struct DbOut { char* p; int cap; int n; int ovf; };

static void bo_ch(struct DbOut* b, char c) {
    if (b->ovf) return;
    if (b->n + 1 >= b->cap) { b->ovf = 1; return; }
    b->p[b->n++] = c;
    b->p[b->n] = 0;
}

static void bo_str(struct DbOut* b, const char* s) {
    if (!s) return;
    for (int i = 0; s[i]; i++) bo_ch(b, s[i]);
}

static void bo_dec(struct DbOut* b, long long v) {
    char t[24];
    int k = 0;
    unsigned long long u;
    if (v < 0) { bo_ch(b, '-'); u = (unsigned long long)(-(v + 1)) + 1ULL; }
    else u = (unsigned long long)v;
    if (u == 0) t[k++] = '0';
    while (u != 0) { t[k++] = (char)('0' + (int)(u % 10ULL)); u /= 10ULL; }
    while (k > 0) bo_ch(b, t[--k]);
}

static void bo_oct4(struct DbOut* b, int mode) {
    const int m = mode & 07777;
    for (int sh = 9; sh >= 0; sh -= 3) bo_ch(b, (char)('0' + ((m >> sh) & 7)));
}

/* 写 "Key: value\n"。值里有 '\n'/'\r' 就是**会写坏库**的值，如实拒绝（返回 -1）。*/
static int bo_field(struct DbOut* b, const char* key, const char* val) {
    if (!val) val = "";
    for (int i = 0; val[i]; i++) {
        if (val[i] == '\n' || val[i] == '\r') return -1;
    }
    bo_str(b, key);
    bo_str(b, ": ");
    bo_str(b, val);
    bo_ch(b, '\n');
    return 0;
}

/* ==================== 数值/路径校验（save 前与 load 后都走同一套语义）==================== */

/* 供 vp_rel_path_ok / vp_name_ok 用的 NUL 结尾小缓冲（<= 128B，栈安全）*/
static int db_rel_ok(const char* s, int n) {
    char t[VP_MAX_PATH];
    if (n <= 0 || n >= VP_MAX_PATH) return 0;
    for (int i = 0; i < n; i++) {
        /* 空格一律拒绝：File: 行是"空格分隔的 4 个字段"，txn journal 也是空格分隔的
         * 一行一条记录 —— 带空格的路径两边都无法无歧义表示。与其解析时猜，不如在这里
         * 如实判成非法（vp_rel_path_ok 本身并不禁止空格，见 vp_util.c:504-535）。 */
        if (s[i] == ' ') return 0;
        t[i] = s[i];
    }
    t[n] = 0;
    return vp_rel_path_ok(t) == VP_OK;
}

/* ==================== 解析 ==================== */

struct DbCur {
    struct VpInst in;
    unsigned seen;      /* 位图：同一个 Key 出现两次 = 坏库 */
    int nfiles;         /* 本 stanza 的 File: 条数 */
};

#define DBK_PKG   0
#define DBK_VER   1
#define DBK_ARCH  2
#define DBK_TYPE  3
#define DBK_ORIG  4
#define DBK_SRC   5
#define DBK_BSHA  6
#define DBK_BYTES 7
#define DBK_DEP   8
#define DBK_CONF  9
#define DBK_PROV  10
#define DBK_MDSP  11
#define DBK_MEXE  12
#define DBK_MICO  13
/* File: 可重复，不参与"重复即坏"的位图 */

#define DB_REQ_MASK ((1u << DBK_PKG) | (1u << DBK_VER) | (1u << DBK_ARCH) | \
                     (1u << DBK_TYPE) | (1u << DBK_BYTES))

/* 关系表（Depends/Conflicts/Provides）：逗号分组 -> 池偏移 -> g_ints。
 * 返回 0 成功 / -1 池或 int 池满 / -2 空分组（格式坏）/ -3 组数超 VP_MAX_REL。 */
static int db_put_rels(const char* v, int vn, int* out_off, int* out_n) {
    int n = 0, first = -1, i = 0;
    while (i < vn) {
        int b = i;
        while (b < vn && v[b] != ',') b++;
        int s0 = i, s1 = b;
        while (s0 < s1 && (v[s0] == ' ' || v[s0] == '\t')) s0++;
        while (s1 > s0 && (v[s1 - 1] == ' ' || v[s1 - 1] == '\t')) s1--;
        if (s1 <= s0) return -2;
        if (n >= VP_MAX_REL) return -3;
        const int off = vp_pool_put(&g_pool, v + s0, s1 - s0);
        if (off < 0) return -1;
        const int idx = vp_iput(&g_ints, off);
        if (idx < 0) return -1;
        if (n == 0) first = idx;
        n++;
        i = (b < vn) ? b + 1 : vn;
    }
    *out_off = (n > 0) ? first : -1;
    *out_n = n;
    return 0;
}

/* 解析一行 "Key: value"。k 已 NUL 结尾；v/vn 是值（已去掉前导空格）。 */
static int db_field(struct DbCur* c, int stanza, int lineno,
                    const char* k, const char* v, int vn, int* ftotal,
                    char* err, int errcap) {
    int ki = -1;
    if (vp_streq(k, "Package")) ki = DBK_PKG;
    else if (vp_streq(k, "Version")) ki = DBK_VER;
    else if (vp_streq(k, "Architecture")) ki = DBK_ARCH;
    else if (vp_streq(k, "Type")) ki = DBK_TYPE;
    else if (vp_streq(k, "Origin")) ki = DBK_ORIG;
    else if (vp_streq(k, "Source")) ki = DBK_SRC;
    else if (vp_streq(k, "Bundle-SHA256")) ki = DBK_BSHA;
    else if (vp_streq(k, "Bytes")) ki = DBK_BYTES;
    else if (vp_streq(k, "Depends")) ki = DBK_DEP;
    else if (vp_streq(k, "Conflicts")) ki = DBK_CONF;
    else if (vp_streq(k, "Provides")) ki = DBK_PROV;
    else if (vp_streq(k, "Manifest-Display")) ki = DBK_MDSP;
    else if (vp_streq(k, "Manifest-Exec")) ki = DBK_MEXE;
    else if (vp_streq(k, "Manifest-Icon")) ki = DBK_MICO;
    else if (vp_streq(k, "File")) ki = -2;             /* 可重复 */
    else {
        char why[96];
        vp_fmt(why, (int)sizeof why, "unknown field '%s'", k);
        return db_cerr(err, errcap, stanza, lineno, why);
    }

    if (ki >= 0) {
        if (c->seen & (1u << ki)) {
            char why[96];
            vp_fmt(why, (int)sizeof why, "duplicate field '%s'", k);
            return db_cerr(err, errcap, stanza, lineno, why);
        }
        c->seen |= (1u << ki);
    }

    /* ---- File: <sha256hex> <size> <mode 4 octal> <path> ---- */
    if (ki == -2) {
        int e1 = -1, e2 = -1, e3 = -1;
        for (int i = 0; i < vn; i++) {
            if (v[i] != ' ') continue;
            if (e1 < 0) e1 = i;
            else if (e2 < 0) e2 = i;
            else if (e3 < 0) e3 = i;
        }
        if (e3 < 0) {
            return db_cerr(err, errcap, stanza, lineno,
                           "File: needs 4 fields '<sha256> <size> <mode> <path>' separated by single spaces");
        }
        if (!db_hex_ok(v, e1)) {
            return db_cerr(err, errcap, stanza, lineno, "File: sha256 is not 64 hex digits");
        }
        long long fsz = 0;
        if (db_dec(v, e1 + 1, e2, &fsz) < 0) {
            return db_cerr(err, errcap, stanza, lineno, "File: size is not a decimal number");
        }
        int fmod = 0;
        if (db_oct4(v, e2 + 1, e3, &fmod) < 0) {
            return db_cerr(err, errcap, stanza, lineno, "File: mode is not 4 octal digits (e.g. 0644)");
        }
        const int pa = e3 + 1;
        if (!db_rel_ok(v + pa, vn - pa)) {
            return db_cerr(err, errcap, stanza, lineno,
                           "File: path is not a valid relative path (no leading '/', no '..', no space, each segment <=31B, total <128B)");
        }
        if (*ftotal >= VP_MAX_FILES) {
            if (err && errcap > 0) {
                vp_fmt(err, errcap, "state db too big: File: lines exceed VP_MAX_FILES=%d (not truncated)",
                       VP_MAX_FILES);
            }
            return VP_E_NOMEM;
        }
        struct VpFile* f = &g_files[*ftotal];
        const int poff = vp_pool_put(&g_pool, v + pa, vn - pa);
        if (poff < 0) {
            if (err && errcap > 0) vp_fmt(err, errcap, "string pool exhausted (Package %s, %d files)",
                                          vp_pool_str(&g_pool, c->in.o_name), *ftotal);
            return VP_E_NOMEM;
        }
        f->o_path = poff;
        f->size = fsz;
        f->mode = fmod;
        db_zero(f->sha256, 65);
        for (int i = 0; i < 64; i++) f->sha256[i] = v[i];
        (*ftotal)++;
        c->nfiles++;
        return VP_OK;
    }

    /* ---- 单值字段：统一先做长度与内容校验，再进池 ---- */
    const char* strv = v;
    int strn = vn;

    if (ki == DBK_PKG || ki == DBK_VER || ki == DBK_ARCH || ki == DBK_TYPE ||
        ki == DBK_ORIG || ki == DBK_SRC || ki == DBK_MDSP || ki == DBK_MEXE || ki == DBK_MICO) {
        int capm = 0;
        if (ki == DBK_PKG) capm = VP_MAX_NAME;
        else if (ki == DBK_VER) capm = VP_MAX_VER;
        else if (ki == DBK_ARCH) capm = VP_MAX_ARCH;
        else if (ki == DBK_TYPE) capm = VP_MAX_TYPE;
        else if (ki == DBK_ORIG || ki == DBK_SRC) capm = VP_MAX_URL;
        else capm = VP_MAX_DESC;        /* Manifest-* 放路径/显示名，按最长的那档收 */
        if (strn >= capm) {
            char why[96];
            vp_fmt(why, (int)sizeof why, "'%s' value is %d bytes, cap %d", k, strn, capm - 1);
            return db_cerr(err, errcap, stanza, lineno, why);
        }
        if ((ki == DBK_PKG || ki == DBK_VER || ki == DBK_ARCH || ki == DBK_TYPE) && strn == 0) {
            char why[96];
            vp_fmt(why, (int)sizeof why, "'%s' is empty (required)", k);
            return db_cerr(err, errcap, stanza, lineno, why);
        }
        if (ki == DBK_PKG) {
            char t[VP_MAX_NAME];
            for (int i = 0; i < strn; i++) t[i] = v[i];
            t[strn] = 0;
            if (!vp_name_ok(t)) {
                return db_cerr(err, errcap, stanza, lineno,
                               "Package name is not [A-Za-z0-9._+-]");
            }
        }
        const int off = vp_pool_put(&g_pool, strv, strn);
        if (off < 0) return VP_E_NOMEM;
        if (ki == DBK_PKG) c->in.o_name = off;
        else if (ki == DBK_VER) c->in.o_ver = off;
        else if (ki == DBK_ARCH) c->in.o_arch = off;
        else if (ki == DBK_TYPE) c->in.o_type = off;
        else if (ki == DBK_ORIG) c->in.o_origin = off;
        else if (ki == DBK_SRC) c->in.o_source = off;
        else if (ki == DBK_MDSP) c->in.o_m_display = off;
        else if (ki == DBK_MEXE) c->in.o_m_exec = off;
        else if (ki == DBK_MICO) c->in.o_m_icon = off;
        return VP_OK;
    }

    if (ki == DBK_BSHA) {
        db_zero(c->in.sha256, 65);
        if (strn == 0) return VP_OK;                     /* 索引没给整包哈希：允许空 */
        if (!db_hex_ok(strv, strn)) {
            return db_cerr(err, errcap, stanza, lineno, "Bundle-SHA256 is not 64 hex digits");
        }
        for (int i = 0; i < 64; i++) c->in.sha256[i] = strv[i];
        return VP_OK;
    }

    if (ki == DBK_BYTES) {
        if (db_dec(strv, 0, strn, &c->in.bytes) < 0) {
            return db_cerr(err, errcap, stanza, lineno, "Bytes is not a decimal number");
        }
        return VP_OK;
    }

    /* Depends / Conflicts / Provides */
    {
        int roff = -1, rn = 0;
        const int rc = db_put_rels(strv, strn, &roff, &rn);
        if (rc == -1) {
            if (err && errcap > 0) vp_fmt(err, errcap, "string/int pool exhausted (%s)", k);
            return VP_E_NOMEM;
        }
        if (rc == -2) {
            char why[96];
            vp_fmt(why, (int)sizeof why, "'%s' has an empty comma group", k);
            return db_cerr(err, errcap, stanza, lineno, why);
        }
        if (rc == -3) {
            char why[96];
            vp_fmt(why, (int)sizeof why, "'%s' has more than VP_MAX_REL=%d groups", k, VP_MAX_REL);
            return db_cerr(err, errcap, stanza, lineno, why);
        }
        if (ki == DBK_DEP) { c->in.dep_off = roff; c->in.ndep = rn; }
        else if (ki == DBK_CONF) { c->in.conf_off = roff; c->in.nconf = rn; }
        else { c->in.prov_off = roff; c->in.nprov = rn; }
        return VP_OK;
    }
}

/* 逐行取一行：返回 1 = 有一行（[*ls,*le)），0 = 文件结束 */
static int db_line(const char* s, int n, int* i, int* ls, int* le, int* lineno) {
    if (*i >= n) return 0;
    const int a = *i;
    int b = a;
    while (b < n && s[b] != '\n') b++;
    int e = b;
    if (e > a && s[e - 1] == '\r') e--;      /* 容忍 CRLF（宿主侧测试）*/
    *ls = a;
    *le = e;
    *i = (b < n) ? b + 1 : n;
    (*lineno)++;
    return 1;
}

/* 整库解析。成功时 g_ndb / g_files[0..*ftotal) 就绪；失败时 g_ndb 由调用方清零。 */
static int db_parse(const char* s, int n, int* ftotal, char* err, int errcap) {
    int i = 0, lineno = 0, stanza = 0;
    int ls = 0, le = 0;

    for (;;) {
        /* 跳过 stanza 之间的空行 */
        int have = 0;
        while (db_line(s, n, &i, &ls, &le, &lineno)) {
            if (!db_line_blank(s, ls, le)) { have = 1; break; }
        }
        if (!have) break;

        stanza++;
        struct DbCur c;
        db_zero(&c, (int)sizeof c);
        c.in.dep_off = -1; c.in.conf_off = -1; c.in.prov_off = -1;
        c.in.o_name = c.in.o_ver = c.in.o_arch = c.in.o_type = -1;
        c.in.o_origin = c.in.o_source = c.in.o_m_display = c.in.o_m_exec = c.in.o_m_icon = -1;
        c.in.file_off = *ftotal;

        for (;;) {
            /* 处理当前行 [ls,le) */
            int colon = -1;
            for (int k = ls; k < le; k++) { if (s[k] == ':') { colon = k; break; } }
            if (colon < 0) {
                return db_cerr(err, errcap, stanza, lineno,
                               "line has no ':' (expected 'Key: value')");
            }
            const int klen = colon - ls;
            if (klen <= 0 || klen >= 24) {
                return db_cerr(err, errcap, stanza, lineno, "field name length out of range");
            }
            char key[24];
            for (int k = 0; k < klen; k++) key[k] = s[ls + k];
            key[klen] = 0;
            int vs = colon + 1;
            while (vs < le && (s[vs] == ' ' || s[vs] == '\t')) vs++;
            const int rc = db_field(&c, stanza, lineno, key, s + vs, le - vs, ftotal, err, errcap);
            if (rc != VP_OK) return rc;

            if (!db_line(s, n, &i, &ls, &le, &lineno)) break;
            if (db_line_blank(s, ls, le)) break;
        }

        /* ---- 收尾：必填字段 + File 条数 + 重名 ---- */
        if ((c.seen & DB_REQ_MASK) != DB_REQ_MASK) {
            const char* miss = "Package";
            if (!(c.seen & (1u << DBK_PKG))) miss = "Package";
            else if (!(c.seen & (1u << DBK_VER))) miss = "Version";
            else if (!(c.seen & (1u << DBK_ARCH))) miss = "Architecture";
            else if (!(c.seen & (1u << DBK_TYPE))) miss = "Type";
            else miss = "Bytes";
            char why[96];
            vp_fmt(why, (int)sizeof why, "missing required field '%s'", miss);
            return db_cerr(err, errcap, stanza, lineno, why);
        }
        if (c.nfiles == 0) {
            return db_cerr(err, errcap, stanza, lineno,
                           "stanza has no 'File:' line (a package with 0 files is not installable)");
        }
        c.in.nfiles = c.nfiles;
        c.in.has_manifest = (vp_pool_str(&g_pool, c.in.o_m_display)[0] != 0 ||
                             vp_pool_str(&g_pool, c.in.o_m_exec)[0] != 0 ||
                             vp_pool_str(&g_pool, c.in.o_m_icon)[0] != 0) ? 1 : 0;

        /* ★ v0.14.0：已装库的容量仍是 VP_MAX_DB（= 旧的 4096，本轮不动库/清单的落盘改造）。
         *   这里**不能**用 VP_MAX_PKGS —— 那个数已经降级成索引的硬保护上限（200000），
         *   拿它判 g_db 的下标会直接写出表外。 */
        if (g_ndb >= VP_MAX_DB) {
            if (err && errcap > 0) {
                vp_fmt(err, errcap, "state db too big: more than VP_MAX_DB=%d stanzas (not truncated)",
                       VP_MAX_DB);
            }
            return VP_E_NOMEM;
        }
        /* 重名 = 库坏了（vp_db_find 会变成"看运气"）。O(n^2)，n = 已装包数（典型 < 100）。*/
        for (int j = 0; j < g_ndb; j++) {
            if (vp_streq(vp_pool_str(&g_pool, g_db[j].o_name), vp_pool_str(&g_pool, c.in.o_name))) {
                char why[96];
                vp_fmt(why, (int)sizeof why, "duplicate Package '%s' (also at stanza %d)",
                       vp_pool_str(&g_pool, c.in.o_name), j + 1);
                return db_cerr(err, errcap, stanza, lineno, why);
            }
        }
        g_db[g_ndb] = c.in;
        g_ndb++;
    }
    return VP_OK;
}

/* ==================== 写盘 + 独立读回 ==================== */

/* 全量写一个文件（TRUNC），要求每一段都真写下去。 */
static int db_write_all(const char* path, const unsigned char* p, int len, char* err, int errcap) {
    const int fd = vp_open(path, VP_O_WRONLY | VP_O_CREAT | VP_O_TRUNC);
    if (fd < 0) {
        if (err && errcap > 0) vp_fmt(err, errcap, "open(%s) failed rc=%d", path, fd);
        return VP_E_IO;
    }
    int off = 0;
    while (off < len) {
        const long w = vp_write(fd, p + off, (long)(len - off));
        if (w <= 0) {
            vp_close(fd);
            if (err && errcap > 0) {
                vp_fmt(err, errcap, "write(%s) failed at %d/%d rc=%ld", path, off, len, w);
            }
            return VP_E_IO;
        }
        off += (int)w;
    }
    vp_close(fd);
    return VP_OK;
}

/* 独立读回：重新 open/read 同一路径，长度与内容逐字节比对。
 * 为什么不用刚才的内存缓冲当"证据"：写完能不能读回来一致，是这个内核里唯一
 * 可信的落盘证明（没有 fsync）。 */
static int db_verify_file(const char* path, const unsigned char* want, int wantlen,
                          char* err, int errcap) {
    const int fd = vp_open(path, VP_O_RDONLY);
    if (fd < 0) {
        if (err && errcap > 0) vp_fmt(err, errcap, "readback open(%s) failed rc=%d", path, fd);
        return VP_E_IO;
    }
    int off = 0;
    for (;;) {
        const long got = vp_read(fd, s_chunk, (long)DB_CHUNK);
        if (got < 0) {
            vp_close(fd);
            if (err && errcap > 0) vp_fmt(err, errcap, "readback read(%s) failed rc=%ld", path, got);
            return VP_E_IO;
        }
        if (got == 0) break;
        if (off + (int)got > wantlen) {
            vp_close(fd);
            if (err && errcap > 0) {
                vp_fmt(err, errcap, "readback(%s) longer than expected (%d > %d)", path,
                       off + (int)got, wantlen);
            }
            return VP_E_IO;
        }
        if (!db_eq(want + off, s_chunk, (int)got)) {
            int bad = off;
            while (bad < off + (int)got && want[bad] == s_chunk[bad - off]) bad++;
            vp_close(fd);
            if (err && errcap > 0) {
                vp_fmt(err, errcap, "readback(%s) mismatch at byte %d", path, bad);
            }
            return VP_E_IO;
        }
        off += (int)got;
    }
    vp_close(fd);
    if (off != wantlen) {
        if (err && errcap > 0) {
            vp_fmt(err, errcap, "readback(%s) short: got %d want %d", path, off, wantlen);
        }
        return VP_E_IO;
    }
    return VP_OK;
}

/* ==================== 对外：读库 ==================== */

int vp_db_load(char* err, int errcap) {
    char p[VP_MAX_PATH];
    g_ndb = 0;
    if (err && errcap > 0) err[0] = 0;

    /* 大表都是 vp_global_init() 里 mmap 出来的：g_pool.base==0 = 还没初始化。
     * （用 g_pool.base 判断而不是 g_db：vpm.h 里 g_db 同时被声明成数组和指针，
     *   两种声明下 g_pool 都是同一个 struct，判断它最稳。）*/
    if (!g_pool.base) {
        if (err && errcap > 0) vp_fmt(err, errcap, "vp_global_init() not called (g_pool.base=0)");
        vp_log(VP_TAG, "db load state=failed reason=init-missing");
        return VP_E_NOMEM;
    }
    if (vp_path(p, (int)sizeof p, g_root, VP_FILE_DB) < 0) {
        if (err && errcap > 0) {
            vp_fmt(err, errcap, "state db path too long (root='%s' + '%s' >= %d)",
                   g_root, VP_FILE_DB, VP_MAX_PATH);
        }
        vp_log(VP_TAG, "db load state=failed rc=path path=%s%s", g_root, VP_FILE_DB);
        return VP_E_PATH;
    }

    /* ★ 不存在 = 合法空库（还没装过任何包）。这不是"读失败"，也不是"跳过"。*/
    if (!vp_exists(p)) {
        vp_dbg(VP_TAG, "db load state=absent entries=0 path=%s", p);
        return VP_OK;
    }

    struct VpStat st;
    if (vp_stat(p, &st) < 0) {
        if (err && errcap > 0) vp_fmt(err, errcap, "state db %s exists but stat failed", p);
        vp_log(VP_TAG, "db load state=failed rc=corrupt reason=stat-failed path=%s", p);
        return VP_E_CORRUPT;
    }
    /* ★ 存在但 0 字节 = 截断（save 侧对空库会写 1 个 '\n'，所以 0 字节只可能是坏）。*/
    if (st.size <= 0) {
        if (err && errcap > 0) vp_fmt(err, errcap,
            "state db corrupt: %s exists but is 0 bytes (truncated? empty db is written as one '\\n')", p);
        vp_log(VP_TAG, "db load state=failed rc=corrupt reason=zero-bytes path=%s", p);
        return VP_E_CORRUPT;
    }
    if (st.size > (long long)VP_DB_READ_MAX) {
        if (err && errcap > 0) {
            vp_fmt(err, errcap, "state db corrupt: %s is %lld bytes > VP_DB_READ_MAX=%d", p,
                   st.size, VP_DB_READ_MAX);
        }
        vp_log(VP_TAG, "db load state=failed rc=corrupt reason=too-big size=%lld path=%s", st.size, p);
        return VP_E_CORRUPT;
    }

    if (!s_text) s_text = (unsigned char*)vp_map(VP_DB_READ_MAX);
    if (!s_chunk) s_chunk = (unsigned char*)vp_map(DB_CHUNK);
    if (!s_text || !s_chunk) {
        if (err && errcap > 0) vp_fmt(err, errcap, "vp_map(%d) failed", VP_DB_READ_MAX);
        vp_log(VP_TAG, "db load state=failed rc=nomem reason=map");
        return VP_E_NOMEM;
    }

    const int len = vp_read_file(p, s_text, VP_DB_READ_MAX);
    if (len < 0) {
        /* ★ 读失败 = 损坏，不是空库。 */
        if (err && errcap > 0) {
            vp_fmt(err, errcap, "state db corrupt: read(%s) failed rc=%d (size=%lld)", p, len, st.size);
        }
        vp_log(VP_TAG, "db load state=failed rc=corrupt reason=read rc=%d path=%s", len, p);
        return VP_E_CORRUPT;
    }
    if ((long long)len != st.size) {
        if (err && errcap > 0) {
            vp_fmt(err, errcap, "state db corrupt: short read %d of %lld bytes (%s)", len, st.size, p);
        }
        vp_log(VP_TAG, "db load state=failed rc=corrupt reason=short-read got=%d want=%lld path=%s",
               len, st.size, p);
        return VP_E_CORRUPT;
    }

    int ftotal = 0;
    const int rc = db_parse((const char*)s_text, len, &ftotal, err, errcap);
    if (rc != VP_OK) {
        g_ndb = 0;                       /* 半截结果一律不留在表里 */
        vp_log(VP_TAG, "db load state=failed rc=%s reason=%s path=%s", vp_err_name(rc),
               (err && errcap > 0) ? err : "?", p);
        return rc;
    }
    vp_log(VP_TAG, "db load entries=%d files=%d bytes=%d path=%s", g_ndb, ftotal, len, p);
    return VP_OK;
}

/* ==================== 对外：原子写库 ==================== */

/* save 前的自检：内存里的条目要能被 load 原样读回来，否则就是自己写一个坏库。 */
static int db_entry_check(int i, char* err, int errcap) {
    const struct VpInst* e = &g_db[i];
    const char* name = vp_pool_str(&g_pool, e->o_name);
    char t[VP_MAX_NAME];
    if (vp_strcpy_cap(t, (int)sizeof t, name) < 0 || !vp_name_ok(t)) {
        if (err && errcap > 0) vp_fmt(err, errcap, "db entry %d: Package '%s' is not a legal name", i, name);
        return VP_E_FORMAT;
    }
    if (e->sha256[0] && !db_hex_ok(e->sha256, (int)vp_strlen(e->sha256))) {
        if (err && errcap > 0) vp_fmt(err, errcap, "db entry %d (%s): Bundle-SHA256 is not 64 hex", i, name);
        return VP_E_FORMAT;
    }
    if (e->bytes < 0) {
        if (err && errcap > 0) vp_fmt(err, errcap, "db entry %d (%s): Bytes is negative", i, name);
        return VP_E_FORMAT;
    }
    if (e->file_off < 0 || e->nfiles < 0 || e->file_off + e->nfiles > VP_MAX_FILES) {
        if (err && errcap > 0) vp_fmt(err, errcap, "db entry %d (%s): file range %d+%d out of bounds",
                                      i, name, e->file_off, e->nfiles);
        return VP_E_FORMAT;
    }
    if (e->nfiles == 0) {
        if (err && errcap > 0) vp_fmt(err, errcap, "db entry %d (%s): 0 files (load would reject it)", i, name);
        return VP_E_FORMAT;
    }
    for (int k = 0; k < e->nfiles; k++) {
        const struct VpFile* f = &g_files[e->file_off + k];
        const char* rp = vp_pool_str(&g_pool, f->o_path);
        if (!db_rel_ok(rp, (int)vp_strlen(rp))) {
            if (err && errcap > 0) {
                vp_fmt(err, errcap, "db entry %d (%s): file %d path '%s' is not a legal relative path",
                       i, name, k, rp);
            }
            return VP_E_FORMAT;
        }
        if (!db_hex_ok(f->sha256, (int)vp_strlen(f->sha256))) {
            if (err && errcap > 0) {
                vp_fmt(err, errcap, "db entry %d (%s): file %d (%s) sha256 is not 64 hex", i, name, k, rp);
            }
            return VP_E_FORMAT;
        }
        if (f->size < 0 || (f->mode & ~07777) != 0) {
            if (err && errcap > 0) {
                vp_fmt(err, errcap, "db entry %d (%s): file %d (%s) size/mode bad", i, name, k, rp);
            }
            return VP_E_FORMAT;
        }
    }
    return VP_OK;
}

/* 把关系组用 ", " 拼回去（与 db_put_rels 的切分互逆）*/
static int bo_rels(struct DbOut* b, const char* key, int off, int n) {
    if (n <= 0) return 0;
    bo_str(b, key);
    bo_str(b, ": ");
    for (int i = 0; i < n; i++) {
        if (i) bo_str(b, ", ");
        bo_str(b, vp_pool_str(&g_pool, g_ints.v[off + i]));
    }
    bo_ch(b, '\n');
    return 0;
}

int vp_db_save(char* err, int errcap) {
    char p[VP_MAX_PATH], tpath[VP_MAX_PATH], bpath[VP_MAX_PATH];
    if (err && errcap > 0) err[0] = 0;
    if (!g_pool.base) {
        if (err && errcap > 0) vp_fmt(err, errcap, "vp_global_init() not called (g_pool.base=0)");
        return VP_E_NOMEM;
    }
    if (vp_path(p, (int)sizeof p, g_root, VP_FILE_DB) < 0 ||
        vp_path(tpath, (int)sizeof tpath, g_root, VP_FILE_DB_TMP) < 0 ||
        vp_path(bpath, (int)sizeof bpath, g_root, VP_DB_FILE_BAK) < 0) {
        if (err && errcap > 0) vp_fmt(err, errcap, "state db path too long for root '%s'", g_root);
        return VP_E_PATH;
    }
    if (!s_text) s_text = (unsigned char*)vp_map(VP_DB_READ_MAX);
    if (!s_chunk) s_chunk = (unsigned char*)vp_map(DB_CHUNK);
    if (!s_text || !s_chunk) {
        if (err && errcap > 0) vp_fmt(err, errcap, "vp_map(%d) failed", VP_DB_READ_MAX);
        return VP_E_NOMEM;
    }
    /* 目录必须先存在（第一次装包时没人替我们建 /var/lib/vpm）*/
    {
        const int mrc = db_mkdir_p(db_rel(VP_DIR_STATE));
        if (mrc != VP_OK) {
            if (err && errcap > 0) vp_fmt(err, errcap, "cannot create state dir '%s%s'", g_root, VP_DIR_STATE);
            vp_log(VP_TAG, "db save state=failed rc=io step=mkdir-state path=%s%s", g_root, VP_DIR_STATE);
            return mrc;
        }
    }

    /* ① 拼出完整文本（先自检每一条，避免"写出去才发现自己写了个坏库"）*/
    struct DbOut b;
    b.p = (char*)s_text;
    b.cap = VP_DB_READ_MAX;
    b.n = 0;
    b.ovf = 0;
    for (int i = 0; i < g_ndb; i++) {
        const int rc = db_entry_check(i, err, errcap);
        if (rc != VP_OK) {
            vp_log(VP_TAG, "db save state=failed rc=%s reason=%s", vp_err_name(rc),
                   (err && errcap > 0) ? err : "?");
            return rc;
        }
        const struct VpInst* e = &g_db[i];
        if (bo_field(&b, "Package", vp_pool_str(&g_pool, e->o_name)) < 0 ||
            bo_field(&b, "Version", vp_pool_str(&g_pool, e->o_ver)) < 0 ||
            bo_field(&b, "Architecture", vp_pool_str(&g_pool, e->o_arch)) < 0 ||
            bo_field(&b, "Type", vp_pool_str(&g_pool, e->o_type)) < 0 ||
            bo_field(&b, "Origin", vp_pool_str(&g_pool, e->o_origin)) < 0 ||
            bo_field(&b, "Source", vp_pool_str(&g_pool, e->o_source)) < 0 ||
            bo_field(&b, "Bundle-SHA256", e->sha256) < 0) {
            if (err && errcap > 0) {
                vp_fmt(err, errcap, "db entry %d (%s): a field value contains a newline", i,
                       vp_pool_str(&g_pool, e->o_name));
            }
            vp_log(VP_TAG, "db save state=failed rc=format reason=newline-in-value name=%s",
                   vp_pool_str(&g_pool, e->o_name));
            return VP_E_FORMAT;
        }
        bo_str(&b, "Bytes: ");
        bo_dec(&b, e->bytes);
        bo_ch(&b, '\n');
        bo_rels(&b, "Depends", e->dep_off, e->ndep);
        bo_rels(&b, "Conflicts", e->conf_off, e->nconf);
        bo_rels(&b, "Provides", e->prov_off, e->nprov);
        if (bo_field(&b, "Manifest-Display", vp_pool_str(&g_pool, e->o_m_display)) < 0 ||
            bo_field(&b, "Manifest-Exec", vp_pool_str(&g_pool, e->o_m_exec)) < 0 ||
            bo_field(&b, "Manifest-Icon", vp_pool_str(&g_pool, e->o_m_icon)) < 0) {
            if (err && errcap > 0) {
                vp_fmt(err, errcap, "db entry %d (%s): a Manifest-* value contains a newline", i,
                       vp_pool_str(&g_pool, e->o_name));
            }
            return VP_E_FORMAT;
        }
        for (int k = 0; k < e->nfiles; k++) {
            const struct VpFile* f = &g_files[e->file_off + k];
            bo_str(&b, "File: ");
            bo_str(&b, f->sha256);
            bo_ch(&b, ' ');
            bo_dec(&b, f->size);
            bo_ch(&b, ' ');
            bo_oct4(&b, f->mode);
            bo_ch(&b, ' ');
            bo_str(&b, vp_pool_str(&g_pool, f->o_path));
            bo_ch(&b, '\n');
        }
        bo_ch(&b, '\n');        /* stanza 结束 = 空行 */
        if (b.ovf) break;
    }
    /* ★ 空库写 1 个 '\n'（见文件头 ②）：让"0 字节"永远只表示截断。 */
    if (g_ndb == 0) bo_ch(&b, '\n');
    if (b.ovf) {
        if (err && errcap > 0) {
            vp_fmt(err, errcap, "state db text exceeds VP_DB_READ_MAX=%d (entries=%d); refusing to "
                   "write a db that could not be read back", VP_DB_READ_MAX, g_ndb);
        }
        vp_log(VP_TAG, "db save state=failed rc=nomem reason=text-too-big entries=%d", g_ndb);
        return VP_E_NOMEM;
    }
    const int len = b.n;

    /* ② 写 installed.new */
    int rc = db_write_all(tpath, s_text, len, err, errcap);
    if (rc != VP_OK) {
        vp_log(VP_TAG, "db save state=failed rc=io step=write-tmp reason=%s",
               (err && errcap > 0) ? err : "?");
        return rc;
    }
    /* ③ 独立读回 .new 逐字节比对（写完不等于落盘）*/
    rc = db_verify_file(tpath, s_text, len, err, errcap);
    if (rc != VP_OK) {
        vp_log(VP_TAG, "db save state=failed rc=io step=verify-tmp reason=%s",
               (err && errcap > 0) ? err : "?");
        vp_unlink(tpath);                    /* 旧库一个字节都没动，删掉半截 .new */
        return rc;
    }

    /* ④ 试一次 rename 覆盖。
     * ★ 本内核的 rename(82) **不覆盖已存在的目标**（kernel/syscall64.cpp:2131-2137 明确返回
     *   -EEXIST，见 user/vpm/vp_os_ring3.c:20-29 的记录）；宿主后端（vp_os_host.c）用
     *   MoveFileExA(MOVEFILE_REPLACE_EXISTING) 才是真原子替换。
     *   所以这里**只把 0 当成功**，其它任何负值（-EEXIST / -ENOSYS / 别的）一律走退化路径：
     *   宁可多花一次写，也不假装自己做了原子替换。 */
    const int r = vp_rename(tpath, p);
    if (r == 0) {
        vp_log(VP_TAG, "db save entries=%d bytes=%d via=rename", g_ndb, len);
        return VP_OK;
    }
    vp_log(VP_TAG, "db save downgrade step=rename reason=not-atomic rc=%d via=copy target=%s", r, p);

    /* ===== 退化路径：copy（rename 不能覆盖目标）=====
     * 顺序是刻意的（每一步失败时的"库处于什么状态"都能说清）：
     *   a) 先把旧库整读一份到内存（失败就**什么都不动**直接报错）；
     *   b) 旧库写到 installed.bak 并读回校验（此时 installed 还是旧库，最坏也没损失）——
     *      这份 .bak 就是"中途断电"之后的恢复源，它必须先于 c) 落盘并校验过；
     *   c) unlink installed（从这里到 d) 之间有一个"库文件不存在"的极短窗口。
     *      注意这个窗口的后果是**可区分**的：库不存在 = 空库（VP_OK + 0 条），不是坏库；
     *      而且此刻 transactions 里还没有任何 COMMIT，重启后 vp_txn_recover 会把它回滚掉。
     *   d) 优先 rename(.new -> installed)（省一次写，用的是已校验过的 .new 字节）；
     *      rename 还失败（-ENOSYS 之类）就把内存里那份同样的字节写进 installed；
     *   e) 再独立读回 installed 逐字节校验；
     *   f) e 失败 → 用 .bak 把旧库写回 installed 并校验；旧库本来不存在 → 删掉半截新库。
     * 任何一步失败都返回 VP_E_IO 并把"库现在是旧库 / 已经坏了"如实写进 err + 日志。 */
    const int old_exists = vp_exists(p);
    int old_len = 0;
    if (old_exists) {
        if (!s_old) s_old = (unsigned char*)vp_map(VP_DB_READ_MAX);
        if (!s_old) {
            if (err && errcap > 0) vp_fmt(err, errcap, "vp_map(%d) failed for old-db snapshot", VP_DB_READ_MAX);
            vp_unlink(tpath);
            return VP_E_NOMEM;
        }
        old_len = vp_read_file(p, s_old, VP_DB_READ_MAX);
        if (old_len < 0) {
            if (err && errcap > 0) {
                vp_fmt(err, errcap, "cannot snapshot old db %s (rc=%d); copy path aborted, db unchanged",
                       p, old_len);
            }
            vp_log(VP_TAG, "db save state=failed rc=io step=snapshot-old rc=%d", old_len);
            vp_unlink(tpath);
            return VP_E_IO;
        }
        /* b) 旧库 -> .bak（+ 读回校验）*/
        rc = db_write_all(bpath, s_old, old_len, err, errcap);
        if (rc == VP_OK) rc = db_verify_file(bpath, s_old, old_len, err, errcap);
        if (rc != VP_OK) {
            vp_log(VP_TAG, "db save state=failed rc=io step=write-bak reason=%s (db unchanged)",
                   (err && errcap > 0) ? err : "?");
            vp_unlink(tpath);
            return VP_E_IO;
        }
    }
    if (old_exists) {
        const int u = vp_unlink(p);
        if (u < 0 && u != -ENOENT) {
            if (err && errcap > 0) {
                vp_fmt(err, errcap, "unlink(%s) failed rc=%d; old db still in place", p, u);
            }
            vp_log(VP_TAG, "db save state=failed rc=io step=unlink-old rc=%d (db unchanged)", u);
            vp_unlink(tpath);
            return VP_E_IO;
        }
    }
    /* d) 新内容落 installed：优先把已校验过的 .new 改名过去（目标此刻已被 unlink，能成功），
     *    改名还失败（-ENOSYS 之类）就把内存里那份同样字节写进去。 */
    rc = (vp_rename(tpath, p) == 0) ? VP_OK : db_write_all(p, s_text, len, err, errcap);
    if (rc == VP_OK) rc = db_verify_file(p, s_text, len, err, errcap);
    if (rc != VP_OK) {
        /* f) 恢复 */
        int rrc;
        if (old_exists) {
            rrc = db_write_all(p, s_old, old_len, err, errcap);
            if (rrc == VP_OK) rrc = db_verify_file(p, s_old, old_len, err, errcap);
        } else {
            const int u = vp_unlink(p);
            rrc = (u == 0 || u == -ENOENT) ? VP_OK : VP_E_IO;
        }
        if (rrc == VP_OK) {
            if (err && errcap > 0) {
                vp_fmt(err, errcap, "copy-path db save failed; old db restored from %s", bpath);
            }
            vp_log(VP_TAG, "db save state=failed rc=io step=write-db restored=1 via=copy");
        } else {
            if (err && errcap > 0) {
                vp_fmt(err, errcap, "STATE BROKEN: copy-path db save failed and restore from %s also "
                       "failed; restore %s by hand", bpath, bpath);
            }
            vp_log(VP_TAG, "db save state=failed rc=io step=write-db restored=0 STATE-BROKEN bak=%s", bpath);
        }
        vp_unlink(tpath);
        return VP_E_IO;
    }
    /* 收官：清 .bak / .new（尽力而为，删不掉不影响正确性）*/
    vp_unlink(bpath);
    vp_unlink(tpath);
    vp_log(VP_TAG, "db save entries=%d bytes=%d via=copy", g_ndb, len);
    return VP_OK;
}

/* ==================== 对外：查询 / 删除 ==================== */

int vp_db_find(const char* name) {
    if (!name || !*name) return -1;
    for (int i = 0; i < g_ndb; i++) {
        if (vp_streq(vp_pool_str(&g_pool, g_db[i].o_name), name)) return i;
    }
    return -1;
}

int vp_db_owner_of_file(const char* rel) {
    if (!rel || !*rel) return -1;
    if (rel[0] == '/') rel++;      /* 调用方可能传 "/bin/x"，库里存的是 "bin/x"：两边都认 */
    if (!*rel) return -1;
    for (int i = 0; i < g_ndb; i++) {
        const struct VpInst* e = &g_db[i];
        if (e->file_off < 0 || e->nfiles <= 0) continue;
        for (int k = 0; k < e->nfiles; k++) {
            if (vp_streq(vp_pool_str(&g_pool, g_files[e->file_off + k].o_path), rel)) return i;
        }
    }
    return -1;
}

/* g_files 里被删条目的那些槽位：**不留在原地当空洞**，而是从被删位置整体前移。
 * 为什么不用"空洞"方案：g_files 只有 VP_MAX_FILES 个槽（16384），一次卸载几百条、
 * 反复装卸几十次就会把槽用光（池里的字符串也一样收不回来），之后任何安装都 NOMEM。
 * 前移是 O(总文件数)，一次卸载一次，代价可以忽略。
 * （池里的旧路径字符串仍然收不回来——池没有 free，这是 vp_pool 的既有语义。）*/
static void db_compact_files(int at, int nf) {
    if (nf <= 0 || at < 0) return;
    int total = 0;
    for (int i = 0; i < g_ndb; i++) {
        const int end = g_db[i].file_off + g_db[i].nfiles;
        if (g_db[i].file_off >= 0 && end > total) total = end;
    }
    if (at + nf > total) return;
    const int tail = total - (at + nf);
    for (int i = 0; i < tail; i++) g_files[at + i] = g_files[at + nf + i];
    for (int i = 0; i < g_ndb; i++) {
        if (g_db[i].file_off > at) g_db[i].file_off -= nf;
    }
}

int vp_db_remove(int idx) {
    if (idx < 0 || idx >= g_ndb) return VP_E_USAGE;
    const int at = g_db[idx].file_off;
    const int nf = g_db[idx].nfiles;
    for (int i = idx; i + 1 < g_ndb; i++) g_db[i] = g_db[i + 1];
    g_ndb--;
    if (g_ndb == 0) {
        /* 表空了：g_files 也不该再被任何人引用 */
        for (int i = 0; i < nf; i++) db_zero(&g_files[i], (int)sizeof(struct VpFile));
        return VP_OK;
    }
    db_zero(&g_db[g_ndb], (int)sizeof(struct VpInst));   /* 末尾槽位清干净，避免再 load 时看到脏数据 */
    db_compact_files(at, nf);
    return VP_OK;
}
