/* vp_idx.c —— ★ v0.14.0：落盘索引 /var/lib/vpm/index/vpm.db 的**唯一实现**
 *
 * 格式真源：本目录的 vp_idx.h（**常量与两个结构体一个字都不许在这里改**）。
 * 读侧的另一半用户是应用商店的 st_db.c —— 两边都只 #include vp_idx.h，不许手抄常量。
 *
 * ==================== 为什么要落盘（一句话）====================
 * 旧的 `g_index[VP_MAX_PKGS=4096]` 把"5000 个软件"挡在门外，而且是**硬失败**
 * （vp_src.c 报 index full 整次 update 失败）。现在索引正文在盘上，
 * 内存只留"一条 stanza 缓冲 + 一条 200 B 记录 + 排序表"，页与搜索按偏移读。
 *
 * ==================== 构建流水线（三段，内存各自的量级）====================
 *   ① **计数**（pass 0）：4 KiB 块顺序扫每个源的 lists/<name>.Packages，数
 *      "行首 Package:" 的条数 —— 这是去重表的**精确上界**，用于一次映射到位的定容。
 *      内存 = 4 KiB 块 + 2 KiB 行缓冲，**不随条数增长**。
 *   ② **解析**（pass A）：再扫一遍，每读到一个完整 stanza 只留
 *      `name[64] + ver[24] + 来源文件号 + stanza 字节偏移 + 到达序` = 96 B/条，
 *      **stanza 正文（Description/Homepage…）全程不驻留**。
 *   ③ **排序 + 去重 + 落盘**（pass B）：heapsort（原地、确定性、无额外数组）→
 *      同名组的第一条就是赢家（排序键 = 版本降序 → 源序号升序 → 到达序升序）→
 *      按 name 升序，对每个赢家 **按偏移 pread 它那一段 stanza**，抽出
 *      Package/Version/Architecture/Type/Summary/Size 六个字段拼成 200 B 记录**顺序追加**进
 *      vpm.db.tmp；记录区边写边算 sha256。
 *
 * "两次 update 逐字节一致"成立的条件（三条，缺一条就不成立，别含糊）：
 *   ① 输入 lists 下的 <name>.Packages 逐字节相同；② sources.list 的**顺序**相同（源序号进记录）；

 *   ③ 只比记录区（= sha256 覆盖的范围）。头里的 built_unix / build_ms **故意**随时间变
 *      （诊断用），整文件 md5 必然不同 —— 这是设计，验收应该比记录区或比头里的 sha256。
 *   记录区只由 ① ② 决定：解析是流式的、排序键是全序（含 seq 唯一），与哈希表遍历顺序
 *   无关，所以输出与机器、与两次运行的时序都无关。
 *
 * ==================== 内存口径（写进 index build 的 mem= 打点）====================
 *   解析：4 KiB 块 + 2 KiB 行缓冲 + 一个 ~230 B 的 stanza 结构（**不随条数增长**）；
 *   去重/排序：96 B/条（精确条数，一次映射到位，不做倍增拷贝）；5000 条 = 480,000 B；
 *   落盘：一条 200 B 记录 + 8 KiB 的 pass B stanza 窗口（**不随条数增长**）；
 *   读侧分页：一页 24 条 = 4,800 B；读侧搜索：20 条一块 = 4,000 B（≈4 KiB）。
 *   ★ 栈上没有任何 >1 KiB 的东西：所有大缓冲都在 vp_map() 出来的 scratch 里。
 *
 * ==================== 打点契约 ====================
 * 见 vp_idx.h 的「打点契约」——本文件是那些行的**唯一产地**（update delta 行除外：
 * 那一行由 vp_src.c 拿到本文件回填的 diff 之后打）。
 */
#include "vpm.h"
#include "vp_idx.h"

/* ==================== 尺寸与内部结构 ==================== */
#define VPI_BLK        4096                  /* 解析块（也是内核单次 read/pread 的上限） */
#define VPI_LINE_MAX   2048                  /* 单行缓冲：超了只留前缀（我们只要前 6 个字段） */
#define VPI_STZ_MAX    8192                  /* pass B：一段 stanza 的读取窗口 */
#define VPI_RD_RECS    20                    /* 读侧一块 = 20 条 = 4000 B（≈4 KiB，< 内核 pread 上限 4096） */
#define VPI_WBUF       4096                  /* pass B 记录输出缓冲：攒满再写（每条都 write 会把 syscall 放大 5×） */

/* 去重表的一条（208 B）：name 64 + ver 24 + off 4 + seq 2 + src 1 + has_sha 1 + size 4
 *                      + type 8 + summary 96（208 对齐）。
 *
 * ★ v0.14.0 实测第二坑（P1 一次构建 243 s，仍把 420 s 的 task 超时顶穿）：pass B 原本**每条记录
 *   按偏移 pread 一次** lists（5000 次随机偏移读）。VimtuFS2 的按偏移读要沿块链走到目标页，
 *   5000 次实测 ≈200 s。现在改成：**pass A 解析的同时就把这 6 个字段抓进条目**，
 *   代价是每条从 96 B 涨到 208 B（5000 条 = 1.04 MB，一次 vp_map 到位），
 *   pass B 变成纯 CPU + 每 4 KiB 一次顺序写 —— **一次 pread 都不做**。
 *   注意：stanza 正文（Description/Homepage…）仍然**不驻留**，留的只是索引真的要的 6 个字段。 */
struct VpiEnt {
    char     name[VPIDX_NAME];
    char     ver[VPIDX_VER_S];
    char     summ[VPIDX_SUM];
    char     type[VPIDX_TYPE];
    char     icon[VPIDX_ICON];  /* ★ v0.14.1：Manifest-Icon（卷内绝对路径或空串，<=127 B） */
    uint32_t size;       /* Size:（索引没给 = 0） */
    uint32_t off;        /* 该 stanza 在 lists/<name>.Packages 里的字节偏移（诊断用） */
    uint16_t seq;        /* 到达序（= 旧实现里的"索引下标"，tie-break 最后一档） */
    uint8_t  src;        /* 源序号（sources.list 下标） */
    uint8_t  has_sha;    /* 索引里给了 SHA256 */
};

/* 一个 stanza 里我们关心的字段（pass A 全抓，pass B 直接用） */
struct VpiStz {
    char     name[VPIDX_NAME];
    char     ver[VPIDX_VER_S];
    char     arch[VP_MAX_ARCH];
    char     type[VPIDX_TYPE];
    char     summ[VPIDX_SUM];
    char     mi[VPIDX_ICON];   /* ★ v0.14.1：Manifest-Icon（与 vp_src.c 的 st->mi 同一个键名） */
    uint32_t size;
    int      has_name, has_ver, has_sha;
};

/* 整份构建的 scratch（全部大缓冲都在这里，栈上只放指针） */
struct VpiBuild {
    unsigned char*   blk;      /* VPI_BLK     解析块 */
    char*            line;     /* VPI_LINE_MAX 行缓冲 */
    char*            stz;      /* VPI_STZ_MAX  pass B 窗口 */
    char*            paths;    /* VP_MAX_SOURCES * VP_MAX_PATH：各源 lists 路径 */
    struct VpiEnt*   ent;      /* 去重/排序表（精确条数） */
    struct VpIdxRec* rec;      /* 一条定长记录（VPIDX_REC=328 B）的暂存 */
    unsigned char*   wbuf;     /* VPI_WBUF：记录输出缓冲（攒满再 write，砍掉 5× syscall） */
};

static struct VpiBuild s_b;    /* 单进程单线程（vpm.h 的前提），失败路径要能 unlink .tmp */

/* ==================== 小工具 ==================== */

/* <root>/var/lib/vpm/... */
static int vpi_path(char* out, int cap, const char* rel)
{
    return vp_path(out, cap, g_root, rel);
}

/* 建目录（含父目录）；已存在当成功。与本项目别处同款（单层 mkdir 会 ENOENT）。 */
static int vpi_mkdir_p(const char* path)
{
    char buf[VP_MAX_PATH];
    int i, n = vp_strlen(path);
    if (n <= 0 || n >= (int)sizeof buf) return -1;
    for (i = 0; i < n; i++) buf[i] = path[i];
    buf[n] = 0;
    for (i = 1; i < n; i++) {
        if (buf[i] != '/') continue;
        buf[i] = 0;
        if (!vp_isdir(buf)) {
            const int m = vp_mkdir(buf, 0755);
            (void)m;
        }
        buf[i] = '/';
    }
    if (!vp_isdir(buf)) {
        if (vp_mkdir(buf, 0755) != 0 && !vp_isdir(buf)) return -1;
    }
    return 0;
}

/* name 比较（字节序，确定性；与 vp_rel.c 的 name_cmp 同语义，但这里不跨模块借实现） */
static int vpi_name_cmp(const char* a, const char* b)
{
    int i = 0;
    for (;;) {
        const unsigned char x = (unsigned char)a[i], y = (unsigned char)b[i];
        if (x != y) return (x < y) ? -1 : 1;
        if (!x) return 0;
        i++;
    }
}

static int vpi_is_space(char c) { return c == ' ' || c == '\t' || c == '\r'; }

/* 整行只有空白 = stanza 边界 */
static int vpi_blank(const char* s, int n)
{
    int i;
    for (i = 0; i < n; i++) if (!vpi_is_space(s[i])) return 0;
    return 1;
}

/* 把 v[0..n) 抄进 dst（cap 含 NUL），返回可安全保留的前缀长度。
 * ★ UTF-8 边界：从前往后按"字符"前进，放不下的那个字符**整个丢掉** ——
 *   绝不留下半个多字节字符（否则中文摘要会变成乱码方块）。 */
static int vpi_cap(char* dst, int cap, const char* v, int n)
{
    int take, k = 0, need;
    if (!dst || cap <= 0) return 0;
    dst[0] = 0;
    if (!v || n <= 0) return 0;
    take = n;
    if (take > cap - 1) take = cap - 1;
    while (k < take) {
        const unsigned char lead = (unsigned char)v[k];
        if (lead < 0x80)                        need = 1;
        else if ((lead & 0xE0) == 0xC0)          need = 2;
        else if ((lead & 0xF0) == 0xE0)          need = 3;
        else if ((lead & 0xF8) == 0xF0)          need = 4;
        else                                     need = 1;   /* 非法 lead：当单字节，不编造 */
        if (k + need > take) break;
        k += need;
    }
    for (int i = 0; i < k; i++) dst[i] = v[i];
    dst[k] = 0;
    return k;
}

int vp_idx_trunc_utf8(char* dst, int cap, const char* src)
{
    if (!dst || cap <= 0) return 0;
    if (!src) { dst[0] = 0; return 0; }
    return vpi_cap(dst, cap, src, vp_strlen(src));
}

/* 数字字段（Size） */
static uint32_t vpi_u32(const char* v, int n)
{
    uint32_t x = 0;
    int i = 0;
    while (i < n && (v[i] == ' ' || v[i] == '\t')) i++;
    for (; i < n; i++) {
        if (v[i] < '0' || v[i] > '9') break;
        if (x > 400000000u) break;               /* 荒谬的值不猜，就地停在已解析的部分 */
        x = x * 10u + (uint32_t)(v[i] - '0');
    }
    return x;
}

static void vpi_stz_clear(struct VpiStz* st)
{
    st->name[0] = 0; st->ver[0] = 0; st->arch[0] = 0; st->type[0] = 0; st->summ[0] = 0;
    st->mi[0] = 0;                       /* ★ v0.14.1：Manifest-Icon 属于"这一条 stanza" */
    st->size = 0; st->has_name = 0; st->has_ver = 0; st->has_sha = 0;
}

/* 键名精确比较（key 不含 ':'，长度 kl 已知；不用 vp_streq_n：那边按 NUL 结尾判断） */
static int vpi_key(const char* line, int kl, const char* want)
{
    int i;
    for (i = 0; i < kl; i++) {
        if (!want[i] || line[i] != want[i]) return 0;
    }
    return want[kl] == 0;
}

/* "Key: value" —— 只认我们关心的 7 个键，其余一律放过（Debian 的 Packages 附加字段很多）。
 * ★ 返回值：1 = 这一行是合法的 "Key: value"（不管键认不认识）；0 = **没有冒号**（坏行）。
 *   为什么要把 0 单独交出去：pass A 拿到 0 必须**如实失败**（VP_E_FORMAT），
 *   不能像旧版那样静默跳过 —— 夹具把某源的正文写坏时，静默跳过的后果是
 *   "索引少一条/整段消失但 update 报成功"，比红更难查（P2-4 的判据就是这条）。 */
static int vpi_line_key(struct VpiStz* st, const char* line, int len)
{
    int kl, i;
    const char* v;
    int vlen;
    if (len <= 0) return 1;                      /* 空行由调用方先处理掉 */
    for (i = 0; i < len; i++) if (line[i] == ':') break;
    if (i >= len) return 0;                      /* 不是 "Key: value"：坏行 */
    kl = i;
    v = line + i + 1;
    while (v < line + len && (*v == ' ' || *v == '\t')) v++;
    vlen = (int)(line + len - v);
    if (vpi_key(line, kl, "Package")) {
        st->has_name = 1;
        (void)vpi_cap(st->name, (int)sizeof st->name, v, vlen);
    } else if (vpi_key(line, kl, "Version")) {
        st->has_ver = 1;
        (void)vpi_cap(st->ver, (int)sizeof st->ver, v, vlen);
    } else if (vpi_key(line, kl, "Architecture")) {
        (void)vpi_cap(st->arch, (int)sizeof st->arch, v, vlen);
    } else if (vpi_key(line, kl, "Type")) {
        (void)vpi_cap(st->type, (int)sizeof st->type, v, vlen);
    } else if (vpi_key(line, kl, "Summary")) {
        (void)vpi_cap(st->summ, (int)sizeof st->summ, v, vlen);
    } else if (vpi_key(line, kl, "Size")) {
        st->size = vpi_u32(v, vlen);
    } else if (vpi_key(line, kl, "SHA256")) {
        st->has_sha = 1;                         /* 只记"有没有"：记录里没有 SHA256 这一格 */
    } else if (vpi_key(line, kl, "Manifest-Icon")) {
        /* ★ v0.14.1：图标路径进索引（vp_src.c:943 已有同名键的解析点，键名不各写一份）。
         *   这是**构建期**那条路：Packages 的 stanza -> icon[128]。空值 = 没有图标。 */
        (void)vpi_cap(st->mi, (int)sizeof st->mi, v, vlen);
    }
    return 1;
}


/* ==================== 缓冲区分配 ==================== */

static int vpi_scratch(struct VpiBuild* b, int nent)
{
    if (nent < 1) nent = 1;
    b->blk = (unsigned char*)vp_map(VPI_BLK);
    b->line = (char*)vp_map(VPI_LINE_MAX);
    b->stz = (char*)vp_map(VPI_STZ_MAX);
    b->paths = (char*)vp_map((long)VP_MAX_SOURCES * (long)VP_MAX_PATH);
    b->ent = (struct VpiEnt*)vp_map((long)nent * (long)sizeof(struct VpiEnt));
    b->rec = (struct VpIdxRec*)vp_map((long)sizeof(struct VpIdxRec));
    b->wbuf = (unsigned char*)vp_map(VPI_WBUF);
    if (!b->blk || !b->line || !b->stz || !b->paths || !b->ent || !b->rec || !b->wbuf)
        return VP_E_NOMEM;
    return VP_OK;
}

/* ==================== pass 0：数条数（定容用）==================== */

/* 返回 stanza 上界（行首 "Package:" 的条数）；-1 = 该源还没有 lists；其它负 = 错误码。
 * ★ 必须**跨块安全**：早先的版本在"块内剩余不足 8 字节"时直接跳过匹配，
 *   于是恰好压在 4 KiB 边界上的 "Package:" 会被漏数 —— 实测 3000 条里漏了 4 条，
 *   去重表定容少 4 条，最后 4 个包就被静默丢掉。现在改成和 pass A **同一套行切分**：
 *   行缓冲跨块累积，只在 '\n' 上判断这一行是不是以 "Package:" 开头。 */
static int vpi_count(const char* path, struct VpiBuild* b, char* err, int errcap)
{
    int fd, n, total = 0, linelen = 0, ovf = 0;
    fd = vp_open(path, VP_O_RDONLY);
    if (fd < 0) return (fd == -2) ? -1 : VP_E_IO;      /* -2 = -ENOENT */
    for (;;) {
        n = (int)vp_read(fd, b->blk, VPI_BLK);
        if (n < 0) { (void)vp_close(fd); vp_fmt(err, errcap, "read fail %s", path); return VP_E_IO; }
        if (n == 0) break;
        for (int i = 0; i < n; i++) {
            const char c = (char)((unsigned char)b->blk[i]);
            if (c == '\n') {
                if (!ovf && linelen >= 8 && b->line[0] == 'P' && b->line[1] == 'a' &&
                    b->line[2] == 'c' && b->line[3] == 'k' && b->line[4] == 'a' &&
                    b->line[5] == 'g' && b->line[6] == 'e' && b->line[7] == ':') total++;
                linelen = 0;
                ovf = 0;
            } else if (c != '\r') {
                if (linelen < VPI_LINE_MAX - 1) b->line[linelen++] = c;
                else ovf = 1;
            }
        }
    }
    if (!ovf && linelen >= 8 && b->line[0] == 'P' && b->line[1] == 'a' && b->line[2] == 'c' &&
        b->line[3] == 'k' && b->line[4] == 'a' && b->line[5] == 'g' && b->line[6] == 'e' &&
        b->line[7] == ':') total++;
    (void)vp_close(fd);
    return total;
}

/* ==================== pass A：解析成 96 B/条的条目 ==================== */

struct VpiParse {
    struct VpiBuild* b;
    struct VpiStz*   st;
    int   si;            /* 源序号 */
    int   nent;          /* 已收条目 */
    int   raw;           /* stanza 总数（含缺字段的） */
    int   nbad;          /* 缺 Package/Version 被跳过的 */
    int   ent_max;       /* 定容上界 */
    int   in_stz;
    int   failed;        /* 非 0 = 遇到结构性坏行（VP_E_FORMAT），整次构建必须失败 */
    int   lineno;        /* 当前物理行号（报错定位用，注释/空行也计数） */
    long  stz_off;       /* 当前 stanza 的字节偏移 */
    char* err;
    int   errcap;
};

static void vpi_flush_stz(struct VpiParse* p)
{
    if (!p->in_stz) return;
    p->in_stz = 0;
    p->raw++;
    if (!p->st->has_name || !p->st->name[0] || !p->st->has_ver || !p->st->ver[0]) {
        p->nbad++;                              /* 缺字段：进不了索引，但**不掩盖**（有计数） */
        vpi_stz_clear(p->st);
        return;
    }
    if (p->nent >= p->ent_max) {                 /* pass 0 的上界理论上够；真不够就如实丢并计数 */
        p->nbad++;
        vpi_stz_clear(p->st);
        return;
    }
    {
        struct VpiEnt* e = &p->b->ent[p->nent];
        int i;
        for (i = 0; i < VPIDX_NAME; i++) e->name[i] = 0;
        for (i = 0; i < VPIDX_VER_S; i++) e->ver[i] = 0;
        for (i = 0; i < VPIDX_SUM; i++) e->summ[i] = 0;
        for (i = 0; i < VPIDX_TYPE; i++) e->type[i] = 0;
        for (i = 0; i < VPIDX_ICON; i++) e->icon[i] = 0;
        (void)vp_idx_trunc_utf8(e->name, VPIDX_NAME, p->st->name);
        (void)vp_idx_trunc_utf8(e->ver, VPIDX_VER_S, p->st->ver);
        (void)vp_idx_trunc_utf8(e->summ, VPIDX_SUM, p->st->summ);
        if (p->st->type[0]) (void)vp_idx_trunc_utf8(e->type, VPIDX_TYPE, p->st->type);
        /* ★ v0.14.1：Manifest-Icon 走同一条 UTF-8 边界截断（<=127 B），空值就留空串 */
        (void)vp_idx_trunc_utf8(e->icon, VPIDX_ICON, p->st->mi);
        e->size = p->st->size;
        e->off = (p->stz_off >= 0 && p->stz_off < 0x7FFFFFFFL) ? (uint32_t)p->stz_off : 0xFFFFFFFFu;
        e->seq = ((unsigned)p->nent >= 0xFFFDu) ? 0xFFFDu : (uint16_t)p->nent;
        e->src = (uint8_t)(p->si & 0xFF);
        e->has_sha = p->st->has_sha ? 1 : 0;
        p->nent++;
    }
    vpi_stz_clear(p->st);
}

/* 一行派发（ovf = 该行超过行缓冲，只有前缀） */
static void vpi_line(struct VpiParse* p, const char* line, int len, long abs_off, int ovf)
{
    if (p->failed) return;
    if (len <= 0) { if (!ovf) vpi_flush_stz(p); return; }
    if (vpi_blank(line, len) && !ovf) { vpi_flush_stz(p); return; }
    if (vpi_is_space(line[0])) return;           /* 续行：本索引只取首行 */
    if (line[0] == '#') return;
    if (!p->in_stz) { p->in_stz = 1; p->stz_off = abs_off; vpi_stz_clear(p->st); }
    if (!vpi_line_key(p->st, line, len)) {
        /* ★ 结构性坏行（没有冒号）：**整次构建失败**，不许静默跳过。
         *   证据口径：P2 的 windows 源被写成 `This-Line-Has-No-Colon…`，
         *   静默跳过的后果是"索引少了整段却报 update ok"，比红更难查。 */
        p->failed = VP_E_FORMAT;
        vp_fmt(p->err, p->errcap, "source=%s line=%d not 'Key: value'",
               vp_pool_str(&g_pool, g_src[p->si].o_name), p->lineno);
    }
}
static int vpi_parse_file(struct VpiParse* p, const char* path)
{
    int fd, n;
    long base = 0, linestart = 0;
    int linelen = 0, ovf = 0;

    fd = vp_open(path, VP_O_RDONLY);
    if (fd < 0) {
        if (fd == -2) return 0;                  /* 该源没有 lists：跳过（与 vp_index_merge 一致） */
        vp_fmt(p->err, p->errcap, "open fail %s (%d)", path, fd);
        return VP_E_IO;
    }
    for (;;) {
        n = (int)vp_read(fd, p->b->blk, VPI_BLK);
        if (n < 0) { (void)vp_close(fd); vp_fmt(p->err, p->errcap, "read fail %s", path); return VP_E_IO; }
        if (n == 0) break;
        for (int i = 0; i < n; i++) {
            const char c = (char)p->b->blk[i];
            if (c == '\n') {
                p->lineno++;                       /* 物理行号：注释/空行也计数（与 sources.list 同口径） */
                vpi_line(p, p->b->line, linelen, linestart, ovf);
                linelen = 0;
                ovf = 0;
                linestart = base + i + 1;
                if (p->failed) { (void)vp_close(fd); return p->failed; }
            } else if (c != '\r') {
                if (linelen < VPI_LINE_MAX - 1) p->b->line[linelen++] = c;
                else ovf = 1;
            }
        }
        base += n;
    }
    if (linelen > 0 || ovf) {
        p->lineno++;
        vpi_line(p, p->b->line, linelen, linestart, ovf);
    }
    if (p->failed) { (void)vp_close(fd); return p->failed; }
    vpi_flush_stz(p);
    (void)vp_close(fd);
    return VP_OK;
}

/* ==================== 排序 ====================
 * 键：name 升序 → 版本**降序**（赢家在前）→ 源序号升序 → 到达序升序 → stanza 偏移升序。
 * 为什么自己写 heapsort：① 本项目不链 libc；② heapsort **原地**，不需要第二份表
 * （5000 条不用 480 KB × 2）；③ 比较器是全序（seq/off 唯一），结果与算法无关 =
 * 确定性。两次 update 逐字节一致就靠这一条。 */
static int vpi_cmp(const struct VpiEnt* a, const struct VpiEnt* b)
{
    int c = vpi_name_cmp(a->name, b->name);
    if (c != 0) return c;
    c = vp_vercmp(b->ver, a->ver);
    if (c != 0) return c;
    if (a->src != b->src) return (a->src < b->src) ? -1 : 1;
    if (a->seq != b->seq) return (a->seq < b->seq) ? -1 : 1;
    if (a->off != b->off) return (a->off < b->off) ? -1 : 1;
    return 0;
}

static void vpi_sift(struct VpiEnt* a, int i, int n)
{
    for (;;) {
        int l = i * 2 + 1, r = l + 1, m = i;
        struct VpiEnt t;
        if (l < n && vpi_cmp(&a[l], &a[m]) > 0) m = l;
        if (r < n && vpi_cmp(&a[r], &a[m]) > 0) m = r;
        if (m == i) return;
        t = a[i]; a[i] = a[m]; a[m] = t;
        i = m;
    }
}

static void vpi_sort(struct VpiEnt* a, int n)
{
    int i;
    if (n < 2) return;
    for (i = n / 2 - 1; i >= 0; i--) vpi_sift(a, i, n);
    for (i = n - 1; i > 0; i--) {
        struct VpiEnt t = a[0]; a[0] = a[i]; a[i] = t;
        vpi_sift(a, 0, i);
    }
}

/* ==================== pass B：条目 -> 200 B 记录（**不做任何 IO**）====================
 * 早先这里是"按偏移 pread 那段 stanza 再解析"：格式上省内存，实测上要 5000 次随机偏移读
 * （VimtuFS2 每次沿块链走到目标页），单次构建 ≈200 s。现在 6 个字段在 pass A 已经抓好，
 * 这里只做"抄进定长记录 + 补源 type"，一次 syscall 都没有。 */
static void vpi_ent_to_rec(const struct VpiEnt* e, struct VpIdxRec* rec)
{
    int i;
    for (i = 0; i < VPIDX_NAME; i++) rec->name[i] = 0;
    for (i = 0; i < VPIDX_VER_S; i++) rec->ver[i] = 0;
    for (i = 0; i < VPIDX_TYPE; i++) rec->type[i] = 0;
    for (i = 0; i < VPIDX_SUM; i++) rec->summary[i] = 0;
    for (i = 0; i < VPIDX_ICON; i++) rec->icon[i] = 0;
    (void)vp_idx_trunc_utf8(rec->name, VPIDX_NAME, e->name);
    (void)vp_idx_trunc_utf8(rec->ver, VPIDX_VER_S, e->ver);
    if (e->type[0]) (void)vp_idx_trunc_utf8(rec->type, VPIDX_TYPE, e->type);
    else            (void)vp_idx_trunc_utf8(rec->type, VPIDX_TYPE,
                                            vp_pool_str(&g_pool, g_src[e->src].o_type));
    (void)vp_idx_trunc_utf8(rec->summary, VPIDX_SUM, e->summ);
    /* ★ v0.14.1：图标路径（v2 记录尾部 icon[128]；空串 = 没有图标） */
    (void)vp_idx_trunc_utf8(rec->icon, VPIDX_ICON, e->icon);
    rec->size  = e->size;
    /* 构建期先写 AVAIL（构建必须是**输入的纯函数** —— 同一份 lists 两次构建逐字节一致），
     * 紧接着由 vp_idx_sync_state() 按已装库把真值写回去。见 vp_idx.h 的声明注释。 */
    rec->state = VPIDX_ST_AVAIL;
    rec->src   = e->src;
    rec->flags = e->has_sha ? VPIDX_F_SHA : 0;
}

/* ==================== 头的打包 / 解包 ==================== */

static void vpi_put_u16(unsigned char* p, uint16_t v)
{
    p[0] = (unsigned char)(v & 0xFF); p[1] = (unsigned char)((v >> 8) & 0xFF);
}
static void vpi_put_u32(unsigned char* p, uint32_t v)
{
    for (int i = 0; i < 4; i++) p[i] = (unsigned char)((v >> (8 * i)) & 0xFF);
}
static void vpi_put_u64(unsigned char* p, uint64_t v)
{
    for (int i = 0; i < 8; i++) p[i] = (unsigned char)((v >> (8 * i)) & 0xFF);
}
static uint16_t vpi_get_u16(const unsigned char* p)
{
    return (uint16_t)((unsigned)p[0] | ((unsigned)p[1] << 8));
}
static uint32_t vpi_get_u32(const unsigned char* p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static uint64_t vpi_get_u64(const unsigned char* p)
{
    uint64_t v = 0;
    for (int i = 7; i >= 0; i--) v = (v << 8) | (uint64_t)p[i];
    return v;
}

static void vpi_hdr_pack(unsigned char* b, const struct VpIdxHdr* h)
{
    vpi_put_u32(b + 0, h->magic);
    vpi_put_u16(b + 4, h->ver);
    vpi_put_u16(b + 6, h->rec_size);
    vpi_put_u32(b + 8, h->rec_count);
    vpi_put_u32(b + 12, h->raw_count);
    vpi_put_u32(b + 16, h->flags);
    vpi_put_u32(b + 20, h->build_ms);
    vpi_put_u64(b + 24, h->built_unix);
    for (int i = 0; i < 32; i++) b[32 + i] = h->sha256[i];
}

static void vpi_hdr_unpack(const unsigned char* b, struct VpIdxHdr* h)
{
    h->magic      = vpi_get_u32(b + 0);
    h->ver        = vpi_get_u16(b + 4);
    h->rec_size   = vpi_get_u16(b + 6);
    h->rec_count  = vpi_get_u32(b + 8);
    h->raw_count  = vpi_get_u32(b + 12);
    h->flags      = vpi_get_u32(b + 16);
    h->build_ms   = vpi_get_u32(b + 20);
    h->built_unix = vpi_get_u64(b + 24);
    for (int i = 0; i < 32; i++) h->sha256[i] = b[32 + i];
}

/* rename(.tmp -> .db)。★ ring3 的 rename(82) **不覆盖已存在目标**（返回 -EEXIST），
 * 所以只能"先 unlink 再 rename"——中间有一个极短窗口"索引不存在"。
 * 这与 vp_db_save / write_lists_atomic 是同一套退化，**如实登记**，绝不假装原子替换。 */
static int vpi_commit_rename(const char* tmp, const char* dst)
{
    if (vp_rename(tmp, dst) == 0) return VP_OK;
    (void)vp_unlink(dst);
    if (vp_rename(tmp, dst) == 0) return VP_OK;
    return VP_E_IO;
}

/* ==================== 与旧索引比对（delta 打点用）==================== */

/* 两个文件都是"按 name 升序、同名唯一"，所以直接归并比较，内存 O(1)。
 * 记录偏移都落在 64 + k*200（200 是 8 的倍数），映射基址页对齐，所以结构体对齐没问题。 */
static int vpi_diff(const char* oldpath, const char* newpath, struct VpIdxDiff* d)
{
    unsigned char* ab = 0;
    unsigned char* bb = 0;
    struct VpIdxHdr ha, hb;
    int fa = -1, fb = -1, rc = VP_OK;
    int na = 0, nb = 0, pa = 0, pb = 0;
    uint32_t ca = 0, cb = 0;

    d->add = d->del = d->chg = 0;
    d->valid = 0;
    d->had_old = 0;
    if (vp_idx_open(newpath, &hb) != VP_OK) return VP_OK;     /* 新索引打不开：diff 不可信 */
    if (!vp_exists(oldpath)) {
        /* ★ 没有旧索引 = **没有可比对的基线**。这时候 +N 不是"增量"，是"整份新建"，
         *   打 `update delta +N -0 ~0` 会让"内容没变"的判据（P1-2c）读成回归。
         *   所以 had_old 保持 0：调用方据此**不打 delta 行**（方案 §5 的 delta 定义是
         *   "与上一版记录逐条比对"，没有上一版就没有 delta）。 */
        return VP_OK;
    }
    if (vp_idx_open(oldpath, &ha) != VP_OK) return VP_OK;      /* 旧索引损坏：diff 不可信 */
    d->had_old = 1;
    /* ★ v0.14.1：两个文件的记录宽度**各按自己的头取**（旧索引可能是 v1=200 B）。
     *   v1/v2 的前 200 B 逐字段同偏移（vp_idx.h 有编译期断言），所以下面的比较字段都在里面。 */
    const int sa = (int)ha.rec_size;
    const int sb = (int)hb.rec_size;
    ab = (unsigned char*)vp_map((long)VPI_RD_RECS * VPIDX_REC);
    bb = (unsigned char*)vp_map((long)VPI_RD_RECS * VPIDX_REC);
    if (!ab || !bb) return VP_E_NOMEM;
    fa = vp_open(oldpath, VP_O_RDONLY);
    fb = vp_open(newpath, VP_O_RDONLY);
    if (fa < 0 || fb < 0) { rc = VP_E_IO; goto out; }
    for (;;) {
        const struct VpIdxRec* ra;
        const struct VpIdxRec* rb;
        int c;
        if (na == 0 && ca < ha.rec_count) {
            int want = (int)(ha.rec_count - ca);
            if (want > VPI_RD_RECS) want = VPI_RD_RECS;
            if (vp_pread(fa, ab, (long)want * sa,
                         (long long)VPIDX_HDR + (long long)ca * sa) != (long)want * sa) {
                rc = VP_E_IO; goto out;
            }
            ca += (uint32_t)want; na = want; pa = 0;
        }
        if (nb == 0 && cb < hb.rec_count) {
            int want = (int)(hb.rec_count - cb);
            if (want > VPI_RD_RECS) want = VPI_RD_RECS;
            if (vp_pread(fb, bb, (long)want * sb,
                         (long long)VPIDX_HDR + (long long)cb * sb) != (long)want * sb) {
                rc = VP_E_IO; goto out;
            }
            cb += (uint32_t)want; nb = want; pb = 0;
        }
        if (na == 0 && nb == 0) break;
        ra = (na > 0) ? (const struct VpIdxRec*)(const void*)(ab + (long)pa * sa) : 0;
        rb = (nb > 0) ? (const struct VpIdxRec*)(const void*)(bb + (long)pb * sb) : 0;
        if (!rb) { d->del++; na--; pa++; continue; }
        if (!ra) { d->add++; nb--; pb++; continue; }
        c = vpi_name_cmp(ra->name, rb->name);
        if (c < 0) { d->del++; na--; pa++; continue; }
        if (c > 0) { d->add++; nb--; pb++; continue; }
        if (!vp_streq(ra->ver, rb->ver) || ra->size != rb->size ||
            !vp_streq(ra->type, rb->type) || !vp_streq(ra->summary, rb->summary)) d->chg++;
        na--; pa++; nb--; pb++;
    }
    d->valid = 1;
out:
    if (fa >= 0) (void)vp_close(fa);
    if (fb >= 0) (void)vp_close(fb);
    return rc;
}

/* ==================== 构建 ==================== */

int vp_idx_build(unsigned flags, int* out_recs, int* out_raw,
                 struct VpIdxDiff* diff, char* err, int errcap)
{
    char idx_dir[VP_MAX_PATH];
    char db_path[VP_MAX_PATH];
    char tmp_path[VP_MAX_PATH];
    char sha_hex[65];
    char sha16[20];
    unsigned char hb[VPIDX_HDR];
    struct VpIdxHdr hdr;
    struct VpIdxDiff dloc;
    struct VpiParse ps;
    struct VpiStz stz;
    struct VpSha256 sh;
    long long t0, t1;
    int rc, i, nent = 0, raw = 0, nbad = 0, ent_max = 0, nuniq = 0;
    int fd = -1, ms, wlen = 0;
    unsigned char* wbuf;

    if (!diff) diff = &dloc;
    diff->add = diff->del = diff->chg = 0;
    diff->valid = 0;
    diff->had_old = 0;
    if (out_recs) *out_recs = 0;
    if (out_raw) *out_raw = 0;
    if (err && errcap > 0) err[0] = 0;

    t0 = vp_now();
    if (vpi_path(idx_dir, (int)sizeof idx_dir, VP_DIR_INDEX) != 0 ||
        vpi_path(db_path, (int)sizeof db_path, VP_FILE_INDEX) != 0 ||
        vpi_path(tmp_path, (int)sizeof tmp_path, VP_FILE_INDEX_TMP) != 0) {
        if (err && errcap > 0) vp_fmt(err, errcap, "index path too long");
        vp_log(VP_TAG, "index ERR reason=path-too-long got=0 want=%d", VP_MAX_PATH);
        return VP_E_PATH;
    }
    vp_log(VP_TAG, "index begin path=%s srcs=%d", db_path, g_nsrc);
    if (g_nsrc <= 0) {
        if (err && errcap > 0) vp_fmt(err, errcap, "no sources loaded (vp_sources_load first)");
        vp_log(VP_TAG, "index ERR reason=no-sources got=0 want=1");
        return VP_E_CORRUPT;
    }
    if (vpi_mkdir_p(idx_dir) != 0) {
        if (err && errcap > 0) vp_fmt(err, errcap, "mkdir fail %s", idx_dir);
        vp_log(VP_TAG, "index ERR reason=mkdir got=0 want=1");
        return VP_E_IO;
    }

    rc = vpi_scratch(&s_b, 1);
    if (rc != VP_OK) {
        if (err && errcap > 0) vp_fmt(err, errcap, "nomem (map scratch)");
        vp_log(VP_TAG, "index ERR reason=nomem got=0 want=1");
        return rc;
    }
    wbuf = s_b.wbuf;

    /* ---- 各源的 lists 路径（<root>/var/lib/vpm/lists/<name>.Packages）---- */
    for (i = 0; i < g_nsrc; i++) {
        const char* nm = vp_pool_str(&g_pool, g_src[i].o_name);
        char* dst = s_b.paths + (long)i * VP_MAX_PATH;
        char rel[VP_MAX_PATH];
        dst[0] = 0;
        if (!nm[0] || vp_strlen(nm) >= 32) continue;   /* 单段名上限：超了不可能有 lists 文件 */
        if (vpi_path(rel, (int)sizeof rel, VP_DIR_LISTS) != 0) continue;
        if (vp_fmt(dst, VP_MAX_PATH, "%s/%s.Packages", rel, nm) <= 0) { dst[0] = 0; continue; }
    }

    /* ---- pass 0：数条数，一次映射到位（不做倍增拷贝）---- */
    for (i = 0; i < g_nsrc; i++) {
        const char* p = s_b.paths + (long)i * VP_MAX_PATH;
        int n;
        if (!p[0]) continue;
        n = vpi_count(p, &s_b, err, errcap);
        if (n == -1) continue;                        /* 该源没有 lists：跳过（不算错） */
        if (n < 0) { rc = n; goto fail; }
        ent_max += n;
    }
    if (ent_max > VP_MAX_PKGS) {
        if (err && errcap > 0)
            vp_fmt(err, errcap, "index too big: %d stanzas > hard cap %d", ent_max, VP_MAX_PKGS);
        vp_log(VP_TAG, "index ERR reason=too-big got=%d want=%d", ent_max, VP_MAX_PKGS);
        rc = VP_E_NOMEM;
        goto fail;
    }
    /* ★ 定容 = 上界 + 16 条余量：pass 0（数 Package: 行）与 pass A（收 stanza）只要还有
     *   哪怕一条判据差异，宁可多映射 1.5 KiB 也**绝不许**静默丢包（丢包 = 商店里凭空少一个软件，
     *   而且日志里只有一行 vp_dbg 谁都看不见）。 */
    {
        const int need = ent_max + 16;
        struct VpiEnt* ne;
        if (need > VP_MAX_PKGS) {
            if (err && errcap > 0) vp_fmt(err, errcap, "index too big: %d > hard cap %d", need, VP_MAX_PKGS);
            vp_log(VP_TAG, "index ERR reason=too-big got=%d want=%d", need, VP_MAX_PKGS);
            rc = VP_E_NOMEM;
            goto fail;
        }
        ne = (struct VpiEnt*)vp_map((long)need * (long)sizeof(struct VpiEnt));
        if (!ne) {
            if (err && errcap > 0) vp_fmt(err, errcap, "nomem (map %d entries)", need);
            vp_log(VP_TAG, "index ERR reason=nomem got=0 want=%d", need * (int)sizeof(struct VpiEnt));
            rc = VP_E_NOMEM;
            goto fail;
        }
        s_b.ent = ne;
        ent_max = need;
    }

    /* ---- pass A：解析成 96 B/条的条目 ---- */
    vpi_stz_clear(&stz);
    ps.b = &s_b;
    ps.st = &stz;
    ps.nent = 0; ps.raw = 0; ps.nbad = 0; ps.ent_max = ent_max;
    ps.in_stz = 0; ps.stz_off = 0;
    ps.failed = 0; ps.lineno = 0;
    ps.err = err; ps.errcap = errcap;
    for (i = 0; i < g_nsrc; i++) {
        const char* p = s_b.paths + (long)i * VP_MAX_PATH;
        if (!p[0]) continue;
        ps.si = i;
        ps.lineno = 0;
        rc = vpi_parse_file(&ps, p);
        if (rc != VP_OK) {
            if (rc == VP_E_FORMAT) {
                /* ★ 结构性坏行：可分辨地打出来（哪一行、哪一源），然后整次构建失败。 */
                vp_log(VP_TAG, "index ERR reason=bad-stanza got=%d want=1 why=%s",
                       ps.lineno, (err && err[0]) ? err : "-");
            }
            goto fail;
        }
    }
    nent = ps.nent;
    raw = ps.raw;
    nbad = ps.nbad;

    /* ---- 排序 + 去重：同名组的第一条 = 赢家 ---- */
    vpi_sort(s_b.ent, nent);

    /* ---- 打开 .tmp：头先占位 64 B 的零，记录只追加 ---- */
    fd = vp_open(tmp_path, VP_O_WRONLY | VP_O_CREAT | VP_O_TRUNC);
    if (fd < 0) {
        if (err && errcap > 0) vp_fmt(err, errcap, "open fail %s (%d)", tmp_path, fd);
        vp_log(VP_TAG, "index ERR reason=open-tmp got=0 want=1");
        rc = VP_E_IO;
        goto fail;
    }
    for (i = 0; i < VPIDX_HDR; i++) hb[i] = 0;
    if (vp_write(fd, hb, VPIDX_HDR) != VPIDX_HDR) {
        if (err && errcap > 0) vp_fmt(err, errcap, "write header placeholder fail");
        vp_log(VP_TAG, "index ERR reason=write-hdr got=0 want=%d", VPIDX_HDR);
        rc = VP_E_IO;
        goto fail;
    }
    vp_sha256_init(&sh);

    /* ---- pass B：按 name 升序把赢家写成 200 B 记录 ----
     * ★ v0.14.0 实测性能坑（P1 一次构建 359 s）：旧实现**每条记录都 open/close 一次 lists**，
     *   5000 条 = 1 万次 open/close + 5000 次 200 B 写。内核给每次文件系统调用都打一行串口日志
     *   （[FD64] open/write/close），1.7 万行 × ~70 B ≈ 1.2 MB，115200 baud 光打日志就要 100 s+。
     *   现在：① 每个源的 lists 只 open 一次（fd 缓存，VP_MAX_SOURCES 个）；② 记录攒满 4 KiB 再写。
     *   两者都不改格式、不改语义，只是把 syscall 次数从 ~1.7 万降到 ~2 千。 */
    wlen = 0;
    for (i = 0; i < nent; i++) {
        const struct VpiEnt* e = &s_b.ent[i];
        if (i + 1 < nent && vpi_name_cmp(e->name, s_b.ent[i + 1].name) == 0) {
            vp_dbg(VP_TAG, "index dup name=%s ver=%s src=%d keep=%s",
                   s_b.ent[i + 1].name, s_b.ent[i + 1].ver, (int)s_b.ent[i + 1].src, e->ver);
            continue;                                /* 同名：排在后面的都是被去重的 */
        }
        vpi_ent_to_rec(e, s_b.rec);      /* 纯内存：字段在 pass A 就抓好了 */
        vp_sha256_update(&sh, (const unsigned char*)s_b.rec, VPIDX_REC);
        for (int k = 0; k < VPIDX_REC; k++) wbuf[wlen + k] = ((const unsigned char*)s_b.rec)[k];
        wlen += VPIDX_REC;
        vp_dbg(VP_TAG, "index rec name=%s ver=%s type=%s src=%d raw=%d",
               s_b.rec->name, s_b.rec->ver, s_b.rec->type, (int)s_b.rec->src, raw);
        nuniq++;
        if (wlen + VPIDX_REC > VPI_WBUF) {
            if (vp_write(fd, wbuf, (long)wlen) != (long)wlen) {
                if (err && errcap > 0) vp_fmt(err, errcap, "write record block fail (rec=%d)", nuniq);
                vp_log(VP_TAG, "index ERR reason=write-rec got=%d want=%d", nuniq - 1, nuniq);
                rc = VP_E_IO;
                goto fail;
            }
            wlen = 0;
        }
    }
    if (wlen > 0) {
        if (vp_write(fd, wbuf, (long)wlen) != (long)wlen) {
            if (err && errcap > 0) vp_fmt(err, errcap, "write record tail fail (rec=%d)", nuniq);
            vp_log(VP_TAG, "index ERR reason=write-rec got=%d want=%d", nuniq - 1, nuniq);
            rc = VP_E_IO;
            goto fail;
        }
        wlen = 0;
    }
    vp_sha256_final(&sh, sha_hex);

    /* ---- 回填头 ---- */
    t1 = vp_now();
    ms = (int)((t1 - t0) * 1000);
    if (ms < 0) ms = 0;
    hdr.magic = VPIDX_MAGIC;
    hdr.ver = (uint16_t)VPIDX_VER;
    hdr.rec_size = (uint16_t)VPIDX_REC;
    hdr.rec_count = (uint32_t)nuniq;
    hdr.raw_count = (uint32_t)raw;
    hdr.flags = (flags & 1u) ? 1u : 0u;
    hdr.build_ms = (uint32_t)ms;
    hdr.built_unix = (uint64_t)t1;
    /* vp_hex2bin 返回写进去的字节数（64 个 hex -> 32 B）；只有 <0 才是非法 */
    if (vp_hex2bin(sha_hex, hdr.sha256, 32) != 32) {
        if (err && errcap > 0) vp_fmt(err, errcap, "sha256 hex round-trip fail");
        rc = VP_E_HASH;
        goto fail;
    }
    vpi_hdr_pack(hb, &hdr);
    if (vp_pwrite(fd, hb, VPIDX_HDR, 0) != VPIDX_HDR) {
        if (err && errcap > 0) vp_fmt(err, errcap, "write header fail");
        vp_log(VP_TAG, "index ERR reason=write-hdr-final got=0 want=%d", VPIDX_HDR);
        rc = VP_E_IO;
        goto fail;
    }
    (void)vp_close(fd);
    fd = -1;

    /* ---- 与旧索引比对（只用于打点；失败不影响构建）---- */
    (void)vpi_diff(db_path, tmp_path, diff);

    /* ---- 原子生效 ---- */
    rc = vpi_commit_rename(tmp_path, db_path);
    if (rc != VP_OK) {
        if (err && errcap > 0) vp_fmt(err, errcap, "rename %s -> %s fail", tmp_path, db_path);
        vp_log(VP_TAG, "index ERR reason=rename got=0 want=1");
        goto fail;
    }

    vp_log(VP_TAG, "index build recs=%d raw=%d dedup=%d bytes=%d mem=%d ms=%d full=%d",
           nuniq, raw, nent - nuniq, VPIDX_HDR + nuniq * VPIDX_REC,
           ent_max * (int)sizeof(struct VpiEnt), ms, (flags & 1u) ? 1 : 0);
    if (nbad > 0) vp_dbg(VP_TAG, "index skip stanzas=%d reason=missing-package-or-version", nbad);
    for (i = 0; i < 16 && sha_hex[i]; i++) sha16[i] = sha_hex[i];
    sha16[i] = 0;
    vp_log(VP_TAG, "index commit ok path=%s sha=%s", db_path, sha16);
    if (out_recs) *out_recs = nuniq;
    if (out_raw) *out_raw = raw;
    return VP_OK;

fail:
    if (fd >= 0) (void)vp_close(fd);
    (void)vp_unlink(tmp_path);                       /* 失败一律清 .tmp：旧 vpm.db 一个字节没动 */
    if (out_recs) *out_recs = 0;
    if (out_raw) *out_raw = 0;
    diff->valid = 0;
    diff->had_old = 0;
    return rc != VP_OK ? rc : VP_E_IO;
}

/* ==================== 读侧：open / page / search ==================== */

static void vpi_err(const char* reason, long got, long want)
{
    vp_log(VP_TAG, "index ERR reason=%s got=%ld want=%ld", reason, got, want);
}

/* ★ v0.14.1 读侧兼容的唯一落地点：把**磁盘上 rec_size 宽**的一条原始记录规整成
 * `struct VpIdxRec`（v2=328 B）。
 *   * v2：逐字节等价拷贝（rec_size == sizeof(struct VpIdxRec)）；
 *   * v1：只拷前 200 B，尾部清零 —— `icon` 因此是**空串**（商店据此回退色块 + reason=old-index）。
 * 为什么必须规整而不是"直接把缓冲当记录数组用"：调用方拿到的是 `struct VpIdxRec*`，按 328 B
 * 步进；v1 文件里是 200 B 步进 —— 不规整就是错位读（读到别人的字节，比报错更难查）。 */
static void vpi_rec_norm(struct VpIdxRec* dst, const void* raw, int rec_size)
{
    unsigned char* d = (unsigned char*)dst;
    const unsigned char* s = (const unsigned char*)raw;
    int i;
    for (i = 0; i < (int)sizeof(struct VpIdxRec); i++) d[i] = 0;
    for (i = 0; i < rec_size && i < (int)sizeof(struct VpIdxRec); i++) d[i] = s[i];
}

/* 打开 + 校验；成功时 *fd 是打开的句柄（调用方负责 close），*fd_out == 0 则只校验头 */
static int vpi_open_fd(const char* path, struct VpIdxHdr* h, int* fd_out)
{
    unsigned char raw[VPIDX_HDR];
    struct VpStat stt;
    int fd;
    long got;

    if (!path || !*path) { vpi_err("bad-path", 0, 1); return VP_E_USAGE; }
    if (!vp_exists(path)) { vpi_err("no-index", 0, 1); return VP_E_UNKNOWN; }
    fd = vp_open(path, VP_O_RDONLY);
    if (fd < 0) { vpi_err("open-fail", fd, 0); return VP_E_IO; }
    got = vp_pread(fd, raw, VPIDX_HDR, 0);
    if (got < 0) { (void)vp_close(fd); vpi_err("read-fail", got, VPIDX_HDR); return VP_E_IO; }
    if (got != VPIDX_HDR) { (void)vp_close(fd); vpi_err("short-read", got, VPIDX_HDR); return VP_E_IO; }
    vpi_hdr_unpack(raw, h);
    if (h->magic != VPIDX_MAGIC) {
        (void)vp_close(fd); vpi_err("bad-magic", (long)h->magic, (long)VPIDX_MAGIC); return VP_E_FORMAT;
    }
    /* ★ v0.14.1：ver 与 rec_size 必须**(ver=1,200) / (ver=2,328)** 之一（判据在 vp_idx.h 的
     *   vp_idx_rec_w/vp_idx_rec_ok，与商店 st_db.c 共用同一份）。v1 是**合法**旧库：
     *   记录宽度 200 B、icon 视为空串（读侧按 rec_size 走，不拿 VPIDX_REC 当偏移）。 */
    {
        const int rw = vp_idx_rec_w((unsigned)h->ver);
        if (rw == 0) {
            (void)vp_close(fd); vpi_err("bad-ver", (long)h->ver, (long)VPIDX_VER); return VP_E_FORMAT;
        }
        if (!vp_idx_rec_ok((unsigned)h->ver, (unsigned)h->rec_size)) {
            (void)vp_close(fd);
            vpi_err("bad-rec-size", (long)h->rec_size, (long)rw);
            return VP_E_FORMAT;
        }
    }
    if (h->rec_count > (uint32_t)VP_MAX_PKGS) {
        (void)vp_close(fd); vpi_err("too-many-recs", (long)h->rec_count, VP_MAX_PKGS); return VP_E_CORRUPT;
    }
    /* 记录区必须完整（截断 = 损坏，绝不"读多少算多少"）—— 宽度按头里的 rec_size 算 */
    if (vp_stat(path, &stt) == 0) {
        const long long need = (long long)VPIDX_HDR + (long long)h->rec_count * (long long)h->rec_size;
        if (stt.size < need) {
            (void)vp_close(fd); vpi_err("truncated", (long)stt.size, (long)need); return VP_E_CORRUPT;
        }
    }
    if (fd_out) *fd_out = fd; else (void)vp_close(fd);
    return VP_OK;
}

int vp_idx_open(const char* path, struct VpIdxHdr* h)
{
    if (!h) return VP_E_USAGE;
    return vpi_open_fd(path, h, 0);
}


/* ==================== ★ 落盘 state 同步 ====================
 * 见 vp_idx.h 的声明注释（为什么 state 必须是真值、以及 INST/UPG 的判定口径）。
 * 这里只强调两个实现取舍：
 *   ① **不整文件读进内存**：4 KiB 块、一次最多 VPIDX_PAGE_MAX(128) 条（25.6 KiB 缓冲）；
 *   ② **不整份重写**：只把"值变了"的那 200 B 用 vp_pwrite 原地写回，
 *      然后重算记录区 sha256 并回填头 —— 索引其余字节一个都不动。 */

/* 一条记录的 state 真值（与 vpi_state / vp_db.c / vp_rel.c 同一口径） */
static uint16_t vpi_state_truth(const char* name, const char* ver)
{
    const int di = vp_db_find(name);
    if (di < 0) return VPIDX_ST_AVAIL;
    if (vp_vercmp(vp_pool_str(&g_pool, g_db[di].o_ver), ver) < 0) return VPIDX_ST_UPG;
    return VPIDX_ST_INST;                    /* 同版本或已装更新：都算"已装"，绝不降级 */
}

/* 打开索引：**读一个 fd、写另一个 fd**。
 * 为什么不是一个："只写打开的 fd 在宿主上读不了"（Windows CRT 拒绝对 _O_WRONLY 句柄 _read），
 * 而 ring3 的 pread 走 fd64_where64（按路径读、不看 open 模式）。两个 fd 是两端都成立的公共子集。
 * 头里任何结构字段不对 -> reason=corrupt；打不开/短读 -> reason=io。 */
static int vpi_open_rw(const char* path, unsigned char* hb, struct VpIdxHdr* h,
                       int* fdr_out, int* fdw_out)
{
    struct VpStat stt;
    int fdr, fdw;
    long got;
    long long need;

    if (!path || !*path) return VP_E_USAGE;
    fdr = vp_open(path, VP_O_RDONLY);
    fdw = vp_open(path, VP_O_WRONLY);
    if (fdr < 0 || fdw < 0) {
        if (fdr >= 0) (void)vp_close(fdr);
        if (fdw >= 0) (void)vp_close(fdw);
        vp_log(VP_TAG, "index state ERR reason=io rc=%d", VP_E_IO);
        return VP_E_IO;
    }
    got = vp_pread(fdr, hb, VPIDX_HDR, 0);
    if (got != VPIDX_HDR) {
        (void)vp_close(fdr); (void)vp_close(fdw);
        vp_log(VP_TAG, "index state ERR reason=io rc=%d", VP_E_IO);
        return VP_E_IO;
    }
    vpi_hdr_unpack(hb, h);
    /* ★ v0.14.1：v1（200 B）也是**合法**索引（旧库要能同步 state）。非法配对 -> corrupt。 */
    if (h->magic != VPIDX_MAGIC ||
        !vp_idx_rec_ok((unsigned)h->ver, (unsigned)h->rec_size)) {
        (void)vp_close(fdr); (void)vp_close(fdw);
        vp_log(VP_TAG, "index state ERR reason=corrupt rc=%d", VP_E_CORRUPT);
        return VP_E_CORRUPT;
    }
    need = (long long)VPIDX_HDR + (long long)h->rec_count * (long long)h->rec_size;
    if (vp_stat(path, &stt) == 0 && stt.size < need) {      /* 记录区被截断 */
        (void)vp_close(fdr); (void)vp_close(fdw);
        vp_log(VP_TAG, "index state ERR reason=corrupt rc=%d", VP_E_CORRUPT);
        return VP_E_CORRUPT;
    }
    *fdr_out = fdr;
    *fdw_out = fdw;
    return VP_OK;
}

int vp_idx_sync_state(const char* path)
{
    unsigned char hb[VPIDX_HDR];
    struct VpIdxHdr h;
    struct VpSha256 sh;
    char sha_hex[65];
    char ebuf[128];
    unsigned char* buf;
    int fdr = -1, fdw = -1, rc, ninst = 0, nupg = 0, patched = 0;
    long long t0, t1;
    int ms;
    uint32_t i0;

    if (!path || !*path) return VP_E_USAGE;
    t0 = vp_now();
    if (!vp_exists(path)) {
        vp_log(VP_TAG, "index state skip reason=no-index");
        return VP_OK;                        /* 还没 update 过：不是错误（全新系统） */
    }
    /* ① 已装库：不存在 = 空库（vp_db_load 的契约）-> inst=upg=0，正常退出 */
    ebuf[0] = 0;
    rc = vp_db_load(ebuf, (int)sizeof ebuf);
    if (rc != VP_OK) {
        vp_log(VP_TAG, "index state ERR reason=db rc=%d why=%s", rc, ebuf[0] ? ebuf : "-");
        return rc;
    }
    /* ② 打开 + 头校验（失败时 vpi_open_rw 已经打过 ERR） */
    rc = vpi_open_rw(path, hb, &h, &fdr, &fdw);
    if (rc != VP_OK) return rc;
    if (h.rec_count > (uint32_t)VP_MAX_PKGS) {
        (void)vp_close(fdr); (void)vp_close(fdw);
        vp_log(VP_TAG, "index state ERR reason=corrupt rc=%d", VP_E_CORRUPT);
        return VP_E_CORRUPT;
    }
    buf = (unsigned char*)vp_map((long)VPIDX_PAGE_MAX * (long)VPIDX_REC);
    if (!buf) {
        (void)vp_close(fdr); (void)vp_close(fdw);
        vp_log(VP_TAG, "index state ERR reason=io rc=%d", VP_E_NOMEM);
        return VP_E_NOMEM;
    }
    vp_sha256_init(&sh);
    /* ③ 顺序扫记录区（4 KiB 块 / 一次 ≤128 条），只回写变化的那条记录
     *   ★ v0.14.1：宽度 = 头里的 rec_size（v1 库按 200 B 走，状态照样同步；v1 库不会被"就地升版"，
     *     这是有意的：读侧兼容就够了，写侧只写 v2，旧库在下次 update 时整份替换）。 */
    const int rw = (int)h.rec_size;
    for (i0 = 0; i0 < h.rec_count; i0 += VPIDX_PAGE_MAX) {
        uint32_t n = h.rec_count - i0;
        long want, off;
        if (n > (uint32_t)VPIDX_PAGE_MAX) n = (uint32_t)VPIDX_PAGE_MAX;
        want = (long)n * rw;
        for (off = 0; off < want; off += VPI_BLK) {
            long chunk = want - off;
            long rd;
            if (chunk > VPI_BLK) chunk = VPI_BLK;
            rd = vp_pread(fdr, buf + off, chunk,
                          (long long)VPIDX_HDR + (long long)i0 * rw + off);
            if (rd != chunk) {
                (void)vp_close(fdr); (void)vp_close(fdw);
                vp_log(VP_TAG, "index state ERR reason=io rc=%d", VP_E_IO);
                return VP_E_IO;
            }
        }
        for (uint32_t k = 0; k < n; k++) {
            struct VpIdxRec* r = (struct VpIdxRec*)(void*)(buf + (long)k * rw);
            const uint16_t want_state = vpi_state_truth(r->name, r->ver);
            if (r->state != want_state) {
                r->state = want_state;
                if (vp_pwrite(fdw, r, rw,
                              (long long)VPIDX_HDR + (long long)(i0 + k) * rw) != rw) {
                    (void)vp_close(fdr); (void)vp_close(fdw);
                    vp_log(VP_TAG, "index state ERR reason=io rc=%d", VP_E_IO);
                    return VP_E_IO;
                }
                patched++;
            }
            if (want_state == VPIDX_ST_INST) ninst++;
            else if (want_state == VPIDX_ST_UPG) nupg++;
            vp_sha256_update(&sh, (const unsigned char*)r, rw);   /* 喂**改后**的字节 */
        }
    }
    vp_sha256_final(&sh, sha_hex);
    /* ④ 头里的 sha256 覆盖记录区：只有真改过才回填（没改就一个字节都不动，
     *    这样"没装任何东西的两次 update"仍然逐字节一致） */
    if (patched > 0) {
        if (vp_hex2bin(sha_hex, h.sha256, 32) != 32) {
            (void)vp_close(fdr); (void)vp_close(fdw);
            vp_log(VP_TAG, "index state ERR reason=corrupt rc=%d", VP_E_HASH);
            return VP_E_HASH;
        }
        vpi_hdr_pack(hb, &h);
        if (vp_pwrite(fdw, hb, VPIDX_HDR, 0) != VPIDX_HDR) {
            (void)vp_close(fdr); (void)vp_close(fdw);
            vp_log(VP_TAG, "index state ERR reason=io rc=%d", VP_E_IO);
            return VP_E_IO;
        }
    }
    (void)vp_close(fdr);
    (void)vp_close(fdw);
    t1 = vp_now();
    ms = (int)((t1 - t0) * 1000);
    if (ms < 0) ms = 0;
    vp_log(VP_TAG, "index state done total=%u inst=%d upg=%d patched=%d bytes=%d ms=%d",
           (unsigned)h.rec_count, ninst, nupg, patched, patched * VPIDX_REC, ms);
    return VP_OK;
}

/* ★ v0.14.0（商店验收 R14）：**读侧不再按 g_db 现算 state**。
 * 记录里的 state 现在是**真值**（`vp_idx_sync_state()` 在 update / install / remove 之后写的），
 * 所以读侧（vpm 的 list/page/search）与商店（st_db.c 直接按偏移读原始记录）看到的一定是同一个值。
 * 早先"构建期恒 AVAIL + 读侧现算"的方案在商店侧是**无效**的：st_model.c 只信 r->state，
 * 于是已安装/可升级角标与侧栏计数永远是 0。 */

int vp_idx_read_page(const char* path, int page, int page_size,
                     struct VpIdxRec* out, int cap, int* got, int* total)
{
    struct VpIdxHdr h;
    int fd = -1, rc, n;
    long long start;
    long want, rd;

    if (got) *got = 0;
    if (total) *total = 0;
    if (!out) return VP_E_USAGE;
    if (page < 1 || page_size < 1 || page_size > VPIDX_PAGE_MAX || cap < page_size) {
        vpi_err("bad-page-arg", page, VPIDX_PAGE_MAX);
        return VP_E_USAGE;
    }
    rc = vpi_open_fd(path, &h, &fd);
    if (rc != VP_OK) return rc;
    if (total) *total = (int)h.rec_count;
    start = ((long long)page - 1) * (long long)page_size;
    if (start >= (long long)h.rec_count) {
        (void)vp_close(fd);
        vpi_err("page-out-of-range", (long)start, (long)h.rec_count);
        return VP_E_CORRUPT;
    }
    n = (int)((long long)h.rec_count - start);
    if (n > page_size) n = page_size;
    /* ★ v0.14.1：偏移与宽度一律用头里的 rec_size；v1（200 B）需要**规整**成 328 B 步进
     *   （否则 out[] 里的记录会错位）。v2 走零拷贝直读。 */
    {
        const int rw = (int)h.rec_size;
        want = (long)n * rw;
        if (rw == VPIDX_REC) {
            rd = vp_pread(fd, out, want, (long long)VPIDX_HDR + start * rw);
            if (rd != want) {
                (void)vp_close(fd);
                if (rd < 0) { vpi_err("read-fail", rd, want); return VP_E_IO; }
                vpi_err("short-read", rd, want);
                return VP_E_IO;
            }
        } else {
            unsigned char* raw = (unsigned char*)vp_map((long)cap * (long)VPIDX_REC);
            if (!raw) {
                (void)vp_close(fd);
                vpi_err("nomem", 0, (long)cap * (long)VPIDX_REC);
                return VP_E_NOMEM;
            }
            rd = vp_pread(fd, raw, want, (long long)VPIDX_HDR + start * rw);
            if (rd != want) {
                (void)vp_close(fd);
                if (rd < 0) { vpi_err("read-fail", rd, want); return VP_E_IO; }
                vpi_err("short-read", rd, want);
                return VP_E_IO;
            }
            for (int i = 0; i < n; i++)
                vpi_rec_norm(&out[i], raw + (long)i * rw, rw);
        }
    }
    (void)vp_close(fd);
    if (got) *got = n;
    return VP_OK;
}

/* ASCII 大小写折叠的子串查找（中文按字节子串比：不做编码转换，也不假装懂 UTF-8 排序） */
static int vpi_ifind(const char* hay, const char* needle)
{
    int i, j;
    if (!needle || !needle[0]) return 1;
    for (i = 0; hay[i]; i++) {
        for (j = 0; needle[j]; j++) {
            int a = (unsigned char)hay[i + j], b = (unsigned char)needle[j];
            if (!a) break;
            if (a >= 'A' && a <= 'Z') a += 32;
            if (b >= 'A' && b <= 'Z') b += 32;
            if (a != b) break;
        }
        if (!needle[j]) return 1;
    }
    return 0;
}

int vp_idx_search(const char* path, const char* kw, int skip, int limit,
                  int (*cb)(const struct VpIdxRec*, void*), void* ud,
                  int* hits, int* scanned)
{
    struct VpIdxHdr h;
    unsigned char* buf;
    struct VpIdxRec rec;                     /* v1 库的规整落点（v2 直接指 buffer） */
    int fd = -1, rc = VP_OK, emitted = 0, nav = 0, rw = 0;
    long long bytes = 0;
    uint32_t seen = 0;

    if (hits) *hits = 0;
    if (scanned) *scanned = 0;
    if (skip < 0 || limit < 0) return VP_E_USAGE;
    if (!kw || !kw[0]) return VP_E_USAGE;
    rc = vpi_open_fd(path, &h, &fd);
    if (rc != VP_OK) return rc;
    buf = (unsigned char*)vp_map((long)VPI_RD_RECS * VPIDX_REC);
    if (!buf) {
        (void)vp_close(fd);
        vpi_err("nomem", 0, (long)VPI_RD_RECS * VPIDX_REC);
        return VP_E_NOMEM;
    }
    rc = VP_OK;
    /* ★ v0.14.1：块宽按头里的 rec_size 读；v1（200 B）逐条**规整**成 328 B 再交给回调 */
    rw = (int)h.rec_size;
    while (seen < h.rec_count) {
        int want = (int)(h.rec_count - seen);
        long rd;
        if (want > VPI_RD_RECS) want = VPI_RD_RECS;
        rd = vp_pread(fd, buf, (long)want * rw,
                      (long long)VPIDX_HDR + (long long)seen * rw);
        if (rd != (long)want * rw) {
            (void)vp_close(fd);
            if (rd < 0) { vpi_err("read-fail", rd, (long)want * rw); return VP_E_IO; }
            vpi_err("short-read", rd, (long)want * rw);
            return VP_E_IO;
        }
        bytes += rd;
        for (int i = 0; i < want; i++) {
            struct VpIdxRec* r = (struct VpIdxRec*)(void*)(buf + (long)i * rw);
            if (rw != VPIDX_REC) { vpi_rec_norm(&rec, buf + (long)i * rw, rw); r = &rec; }
            seen++;
            nav++;
            if (!vpi_ifind(r->name, kw) && !vpi_ifind(r->summary, kw)) continue;
            if (skip > 0) { skip--; continue; }      /* skip 只跳**命中**，不跳记录 */
            emitted++;
            if (cb && cb(r, ud) != 0) { (void)vp_close(fd); goto done; }
            if (limit > 0 && emitted >= limit) { (void)vp_close(fd); goto done; }
        }
    }
    (void)vp_close(fd);
done:
    if (hits) *hits = emitted;
    if (scanned) *scanned = nav;
    vp_log(VP_TAG, "search kw=%s skip=%d limit=%d hits=%d scanned=%d bytes=%lld",
           kw, skip, limit, emitted, nav, bytes);
    return rc;
}

/* ==================== 装成 struct VpPkg*（摘要级）==================== */

int vp_idx_load_all(char* err, int errcap)
{
    struct VpIdxHdr h;
    char path[VP_MAX_PATH];
    unsigned char* buf;
    struct VpPkg* tbl;
    struct VpIdxRec rec;                     /* v1 库的规整落点 */
    int fd = -1, rc, n = 0, rw = 0;
    long long seen = 0;

    if (err && errcap > 0) err[0] = 0;
    if (vpi_path(path, (int)sizeof path, VP_FILE_INDEX) != 0) {
        if (err && errcap > 0) vp_fmt(err, errcap, "index path too long");
        return VP_E_PATH;
    }
    rc = vpi_open_fd(path, &h, &fd);
    if (rc != VP_OK) return rc;
    if (h.rec_count == 0) {
        (void)vp_close(fd);
        g_index = 0; g_index_cap = 0; g_nindex = 0;
        return 0;
    }
    tbl = (struct VpPkg*)vp_map((long)h.rec_count * (long)sizeof(struct VpPkg));
    if (!tbl) {
        (void)vp_close(fd);
        if (err && errcap > 0) vp_fmt(err, errcap, "nomem (map %u pkgs)", (unsigned)h.rec_count);
        vpi_err("nomem", 0, (long)h.rec_count * (long)sizeof(struct VpPkg));
        return VP_E_NOMEM;
    }
    buf = (unsigned char*)vp_map((long)VPI_RD_RECS * VPIDX_REC);
    if (!buf) {
        (void)vp_close(fd);
        vpi_err("nomem", 0, (long)VPI_RD_RECS * VPIDX_REC);
        return VP_E_NOMEM;
    }
    /* 旧表（如果有）由调用方持有：单进程一次性映射，不做 free（mmap 没有 munmap 原语）。 */
    g_index = tbl;
    g_index_cap = (int)h.rec_count;
    g_nindex = 0;
    rw = (int)h.rec_size;
    while (seen < h.rec_count) {
        int want = (int)(h.rec_count - seen);
        long rd;
        if (want > VPI_RD_RECS) want = VPI_RD_RECS;
        rd = vp_pread(fd, buf, (long)want * rw, (long long)VPIDX_HDR + seen * rw);
        if (rd != (long)want * rw) {
            (void)vp_close(fd);
            vpi_err("short-read", rd, (long)want * rw);
            return VP_E_IO;
        }
        for (int i = 0; i < want; i++) {
            const struct VpIdxRec* r = (const struct VpIdxRec*)(const void*)(buf + (long)i * rw);
            if (rw != VPIDX_REC) { vpi_rec_norm(&rec, buf + (long)i * rw, rw); r = &rec; }
            struct VpPkg* p = &g_index[n];
            p->o_name = vp_pool_put(&g_pool, r->name, -1);
            p->o_ver = vp_pool_put(&g_pool, r->ver, -1);
            p->o_arch = vp_pool_put(&g_pool, "", 0);
            p->o_type = vp_pool_put(&g_pool, r->type, -1);
            p->o_section = vp_pool_put(&g_pool, "", 0);
            p->o_file = vp_pool_put(&g_pool, "", 0);
            p->o_summary = vp_pool_put(&g_pool, r->summary, -1);
            p->o_desc = vp_pool_put(&g_pool, "", 0);
            p->o_m_display = vp_pool_put(&g_pool, "", 0);
            p->o_m_exec = vp_pool_put(&g_pool, "", 0);
            /* ★ v0.14.1：v2 记录带图标路径（v1 库规整后是空串），摘要级装载也一并带出来 */
            p->o_m_icon = vp_pool_put(&g_pool, r->icon, -1);
            if (p->o_name < 0 || p->o_ver < 0 || p->o_arch < 0 || p->o_type < 0 ||
                p->o_section < 0 || p->o_file < 0 || p->o_summary < 0 || p->o_desc < 0 ||
                p->o_m_display < 0 || p->o_m_exec < 0 || p->o_m_icon < 0) {
                (void)vp_close(fd);
                vpi_err("pool-full", g_pool.used, g_pool.cap);
                return VP_E_NOMEM;
            }
            p->size = (long long)r->size;
            p->src = (int)r->src;
            p->sha256[0] = 0;                 /* 200 B 记录里没有 SHA256（只有"有没有"的 flag） */
            p->dep_off = p->ndep = 0;         /* 也没有 Depends/Filename：install 不能只靠索引 */
            p->conf_off = p->nconf = 0;
            p->prov_off = p->nprov = 0;
            p->rep_off = p->nrep = 0;
            p->has_manifest = 0;
            n++;
        }
        seen += want;
    }
    (void)vp_close(fd);
    g_nindex = n;
    return n;
}
