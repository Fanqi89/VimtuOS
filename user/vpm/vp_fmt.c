/* vp_fmt.c - ★ VPM1 包格式：解析 / 校验 / 解包（gzip 只做一行转发）
 *
 * 真源 = user/vpm/vpm.h 文件头「① 包格式 VPM1」的逐字节定义。本文件做三件事：
 *   ① 前 64 B 前导 + control 文本 -> struct VpPkgHdr + files[]（只读头，不整包进内存）；
 *   ② 校验：整包 sha256 + 逐文件 sha256（gzip 时先解到 vp_map 再切）；
 *   ③ 落盘：每个文件写完**必须**从盘上独立读回再比一次 sha256（项目纪律）。
 *
 * 为什么大缓冲一律 vp_map：用户栈只有 16 KiB，而 control 上限 64 KiB、payload 上限 24 MiB，
 * 任何一块放栈上都是当场踩栈（铁律 2）。
 * 为什么解析头不整包读：vp_os 没有 seek，vp_read_file 只能从 0 读；头在 [0, 64+64KiB)，
 * 顺着 vp_read 读这一段就够；只有 verify/extract 才需要整包（那时才 vp_map）。
 *
 * ★ 本文件里有两个**非 vpm.h 的**内部符号（vp_i_ctl_parse / vp_i_store_file）：
 *   .deb 的解包要用同一套 control 解析与"写完读回"，
 *   两处各写一份必然漂移 —— vpkg 时代的原罪就是 deb 那一路把 "(>= 1.2)" 静默丢掉
 *   （user/store/vs_pkg.c:644）。所以共用一份，名字加 vp_i_ 前缀表示"包内部件，不是 API"。
 */
#include "vpm.h"

/* ==================== gzip：复用 user/store/vs_gzip.c ====================
 * 为什么不自带一份 inflate：本项目只要一份 DEFLATE（user/gzip/gzip.c 与
 * user/store/vs_gzip.c 已经是同一段的两次抄写），再抄第三份就是再造一个
 * "改一处忘两处"。build_vpm.sh 把 user/store/vs_gzip.c 编进 vpm（ring3 与 host 都编），
 * 所以这里只留一行转发。vs_gunzip 的返回是 0 = 成功 / 2 = 坏流，本处统一成 0 / -1。
 * VP_NO_VS_GZIP 是给"宿主侧没链 vs_gzip.o"的显式假实现：返回 -1 并**绝不假装解开了**。 */
#if defined(VP_NO_VS_GZIP)
int vp_gunzip(const unsigned char* in, int n, unsigned char* out, int outcap, int* out_len) {
    (void)in; (void)n; (void)out; (void)outcap;
    if (out_len) *out_len = 0;
    return -1;                     /* 宿主自检不测压缩路径 */
}
#else
extern int vs_gunzip(const unsigned char* in, int n, unsigned char* out, int outcap, int* out_len);
int vp_gunzip(const unsigned char* in, int n, unsigned char* out, int outcap, int* out_len) {
    if (out_len) *out_len = 0;
    if (!in || n <= 0 || !out || outcap <= 0) return -1;
    return (vs_gunzip(in, n, out, outcap, out_len) == 0) ? 0 : -1;
}
#endif

#define VPM_CTL_MAX   65536            /* control 文本上限（vpm.h 未定死，取 64 KiB） */
#define VPM_HDR_BYTES 64
#define VPM_IO_CHUNK  65536            /* 流式读回/整包哈希的分块 */

/* ==================== 小工具 ==================== */

/* 小端取数：真源是 vpm.h 的字节表，不依赖本地字节序 */
static int rd32(const unsigned char* p) {
    return (int)((unsigned)p[0] | ((unsigned)p[1] << 8) | ((unsigned)p[2] << 16) | ((unsigned)p[3] << 24));
}
static long long rd64(const unsigned char* p) {
    const unsigned long long lo = (unsigned)(p[0] | (p[1] << 8) | (p[2] << 16) | ((unsigned)p[3] << 24));
    const unsigned long long hi = (unsigned)(p[4] | (p[5] << 8) | (p[6] << 16) | ((unsigned)p[7] << 24));
    return (long long)(lo | (hi << 32));
}

/* 读满 n 字节；短读/出错误 = -1（长度字段对不上就算格式错，不当"读完了"） */
static int read_exact(int fd, unsigned char* b, int n) {
    int got = 0;
    while (got < n) {
        const long r = vp_read(fd, b + got, (long)(n - got));
        if (r <= 0) return -1;
        got += (int)r;
    }
    return 0;
}

static int hexv(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/* 两个 64 位十六进制串是否等值（大小写不敏感：索引有的是大写） */
static int hex64_eq(const char* a, const char* b) {
    if (!a || !b) return 0;
    for (int i = 0; i < 64; i++) {
        const int x = hexv(a[i]), y = hexv(b[i]);
        if (x < 0 || y < 0 || x != y) return 0;
    }
    return a[64] == 0 && b[64] == 0;
}

static void hdr_zero(struct VpPkgHdr* h) {
    h->o_name = 0; h->o_ver = 0; h->o_arch = 0; h->o_type = 0;
    h->o_section = 0; h->o_summary = 0; h->o_desc = 0; h->o_source = 0;
    h->o_m_display = 0; h->o_m_exec = 0; h->o_m_icon = 0;
    h->has_manifest = 0;
    h->header_len = 0; h->flags = 0; h->file_count = 0;
    h->payload_len = 0; h->payload_stored = 0;
    h->dep_off = 0; h->ndep = 0; h->conf_off = 0; h->nconf = 0;
    h->prov_off = 0; h->nprov = 0; h->rep_off = 0; h->nrep = 0;
}

/* 键名精确匹配（control 的键区分大小写；多一个后缀（如 Manifest-Exec 的 -Exec）不算）
 * 为什么不用 vp_streq_n：它只比前 n 个字符，"File-x" 会被当成 "File"。 */
static int key_eq(const char* k, int kl, const char* lit) {
    int i = 0;
    for (; lit[i]; i++) if (i >= kl || k[i] != lit[i]) return 0;
    return (i == kl);
}

/* 一条 File: 行的语法：<sha256hex> <size> <mode octal> <path>
 * 为什么要单独一个函数：这一行是本格式唯一"四个字段挤在一行"的地方，
 * 出错时必须能报到**第几行**（验收要求 err 里写清是哪条）。 */
static int file_line_parse(const char* v, int vn, struct VpFile* f, int lineno, char* err, int errcap) {
    int i = 0;
    const int hs = i;
    while (i < vn && v[i] != ' ') i++;
    if (i - hs != 64) {
        vp_fmt(err, errcap, "control line %d: File: sha256 must be 64 hex chars (got %d)", lineno, i - hs);
        return VP_E_FORMAT;
    }
    for (int k = hs; k < i; k++) {
        if (hexv(v[k]) < 0) {
            vp_fmt(err, errcap, "control line %d: File: sha256 has non-hex char '%c'", lineno, v[k]);
            return VP_E_FORMAT;
        }
        f->sha256[k - hs] = v[k];
    }
    f->sha256[64] = 0;

    while (i < vn && v[i] == ' ') i++;
    long long sz = 0;
    int nd = 0;
    while (i < vn && v[i] >= '0' && v[i] <= '9') {
        if (sz > 100000000000LL) {
            vp_fmt(err, errcap, "control line %d: File: size too large", lineno);
            return VP_E_FORMAT;
        }
        sz = sz * 10 + (v[i] - '0');
        i++;
        nd++;
    }
    if (!nd) {
        vp_fmt(err, errcap, "control line %d: File: missing size", lineno);
        return VP_E_FORMAT;
    }

    while (i < vn && v[i] == ' ') i++;
    int mo = 0, no = 0;
    while (i < vn && v[i] >= '0' && v[i] <= '7') {
        mo = mo * 8 + (v[i] - '0');
        if (mo > 07777) mo = 07777;
        i++;
        no++;
    }
    if (!no) {
        vp_fmt(err, errcap, "control line %d: File: missing mode (octal)", lineno);
        return VP_E_FORMAT;
    }

    while (i < vn && v[i] == ' ') i++;
    int e = vn;
    while (e > i && (v[e - 1] == ' ' || v[e - 1] == '\t')) e--;
    if (e <= i) {
        vp_fmt(err, errcap, "control line %d: File: missing path", lineno);
        return VP_E_FORMAT;
    }
    if (e - i >= VP_MAX_PATH) {
        vp_fmt(err, errcap, "control line %d: File: path longer than %d bytes", lineno, VP_MAX_PATH - 1);
        return VP_E_FORMAT;
    }
    {
        char path[VP_MAX_PATH];
        int k = 0;
        for (int p = i; p < e; p++) path[k++] = v[p];
        path[k] = 0;
        if (vp_rel_path_ok(path) != VP_OK) {
            vp_fmt(err, errcap, "control line %d: File: path '%s' is not a valid relative path", lineno, path);
            return VP_E_FORMAT;
        }
        const int off = vp_pool_put(&g_pool, path, k);
        if (off < 0) { vp_fmt(err, errcap, "pool full while storing File: path"); return VP_E_NOMEM; }
        f->o_path = off;
    }
    f->size = sz;
    f->mode = mo & 07777;
    return VP_OK;
}

/* 关系字段（Depends/Conflicts/Provides/Replaces）落库：**整组原样**进字符串池
 * （含 "(>= 1.2)" 与 "a | b"），每组的池偏移进 g_ints。
 * 为什么整组存：vp_rel_parse 要按 " | " 逐分支判约束；只存裸名字就把版本约束丢了
 * —— user/store/vs_pkg.c:644 的老毛病（`(>= 1.2)` 被静默吃掉），后果是
 * "要求 >= 2.0" 变成"随便哪个版本都算满足"。
 * 超过 VP_MAX_REL 一律**如实报错**，绝不静默丢（丢一条就等于少一条依赖）。 */
static int rel_store(const char* v, int vn, int* off_out, int* n_out, const char* field,
                     char* err, int errcap) {
    int off = -1, cnt = 0, i = 0;
    for (;;) {
        while (i < vn && (v[i] == ' ' || v[i] == '\t')) i++;
        const int s = i;
        int depth = 0;
        while (i < vn) {
            if (v[i] == '(') depth++;
            else if (v[i] == ')') { if (depth > 0) depth--; }
            else if (v[i] == ',' && depth == 0) break;
            i++;
        }
        int e = i;
        while (e > s && (v[e - 1] == ' ' || v[e - 1] == '\t' || v[e - 1] == '\r')) e--;
        if (e > s) {
            if (cnt >= VP_MAX_REL) {
                vp_fmt(err, errcap, "control: %s has more than %d entries (VP_MAX_REL)", field, VP_MAX_REL);
                return VP_E_FORMAT;
            }
            const int po = vp_pool_put(&g_pool, v + s, e - s);
            if (po < 0) { vp_fmt(err, errcap, "pool full while storing %s", field); return VP_E_NOMEM; }
            const int ix = vp_iput(&g_ints, po);
            if (ix < 0) { vp_fmt(err, errcap, "int pool full while storing %s", field); return VP_E_NOMEM; }
            if (off < 0) off = ix;
            cnt++;
        }
        if (i < vn && v[i] == ',') { i++; continue; }
        break;
    }
    *off_out = (off < 0) ? 0 : off;
    *n_out = cnt;
    return VP_OK;
}

/* 流式整文件 sha256（分块，不占大内存）。.deb 的"整包哈希"用它：
 * deb 的 payload 夹在 ar 成员里，没有 VPM1 那种"头 + 连续 payload"的布局。 */
static int file_sha256(const char* path, char out65[65]) {
    if (out65) out65[0] = 0;
    int fd = vp_open(path, VP_O_RDONLY);
    if (fd < 0) return VP_E_IO;
    unsigned char* chunk = (unsigned char*)vp_map(VPM_IO_CHUNK);
    if (!chunk) { vp_close(fd); return VP_E_NOMEM; }
    struct VpSha256 s;
    vp_sha256_init(&s);
    long long got = 0;
    for (;;) {
        const long r = vp_read(fd, chunk, VPM_IO_CHUNK);
        if (r < 0) { vp_close(fd); return VP_E_IO; }
        if (r == 0) break;
        vp_sha256_update(&s, chunk, (int)r);
        got += r;
    }
    vp_close(fd);
    if (got <= 0) return VP_E_FORMAT;                    /* 空文件不是合法包 */
    vp_sha256_final(&s, out65);
    return VP_OK;
}

/* 读文件头 8 字节判 ar（.deb）。verify/extract 只拿到 path + hdr，
 * 而 .deb 没有 VPM1 的 payload 布局，只能再判一次类型。 */
static int vp_has_ar_magic(const char* path) {
    const int fd = vp_open(path, VP_O_RDONLY);
    if (fd < 0) return 0;
    unsigned char b[8];
    const int ok = (vp_read(fd, b, 8) == 8);
    vp_close(fd);
    return ok && b[0] == '!' && b[1] == '<' && b[2] == 'a' && b[3] == 'r' &&
           b[4] == 'c' && b[5] == 'h' && b[6] == '>' && b[7] == '\n';
}

/* .deb 的逐文件校验 / 解包实现在 vp_deb.c（同一份 data.tar 扫描逻辑），
 * 这里只声明。名字带 vp_i_ 前缀：包内部件，不是 vpm.h 的 API。 */
int vp_i_deb_verify(const char* path, const struct VpFile* files, int nfiles, char* err, int errcap);
int vp_i_deb_extract(const char* path, const struct VpFile* files, int nfiles, VpFileCb cb, void* ud,
                     char* err, int errcap);

/* ==================== control 文本解析（.vpm 与 .deb 共用一份）====================
 * t/len 不要求 NUL 结尾（.vpm 的 control 长度由 header_len 给）。
 * expect_files >= 0 时校验 "File: 行数 == file_count"（.deb 传 -1：它的文件清单在 data.tar 里）。
 * files 可为 0（.deb 走这条）。out_sum 收清单 size 之和（.vpm 拿它比 payload_len）。 */
int vp_i_ctl_parse(const char* t, int len, int expect_files,
                   struct VpPkgHdr* out, struct VpFile* files, int filecap, int* out_nfiles,
                   long long* out_sum, char* err, int errcap);

int vp_i_ctl_parse(const char* t, int len, int expect_files,
                   struct VpPkgHdr* out, struct VpFile* files, int filecap, int* out_nfiles,
                   long long* out_sum, char* err, int errcap) {
    if (!t || len < 0 || !out) return VP_E_USAGE;
    if (out_nfiles) *out_nfiles = 0;
    if (out_sum) *out_sum = 0;

    int nfiles = 0;
    long long sum = 0;
    int have_pkg = 0, have_ver = 0, have_desc = 0, last_desc = 0;
    int lineno = 0;
    char desc[VP_MAX_DESC];
    int desclen = 0;

    int i = 0;
    while (i < len) {
        const int ls = i;
        int le = i;
        while (le < len && t[le] != '\n') le++;
        i = (le < len) ? le + 1 : le;
        int e = le;                                        /* 行尾（不含 \n），去 \r 与尾部空白 */
        while (e > ls && (t[e - 1] == '\r' || t[e - 1] == ' ' || t[e - 1] == '\t')) e--;
        lineno++;
        if (e == ls) { last_desc = 0; continue; }           /* 空行 = stanza 分隔 */

        if (t[ls] == ' ' || t[ls] == '\t') {                /* 续行：只接 Description */
            if (!last_desc) continue;
            int k = ls;
            while (k < e && (t[k] == ' ' || t[k] == '\t')) k++;
            if (k < e && desclen > 0 && desclen < VP_MAX_DESC - 1) desc[desclen++] = ' ';
            while (k < e && desclen < VP_MAX_DESC - 1) desc[desclen++] = t[k++];
            continue;
        }
        last_desc = 0;

        int c = ls;
        while (c < e && t[c] != ':') c++;
        if (c >= e) {
            vp_fmt(err, errcap, "control line %d: not a 'Key: value' line", lineno);
            return VP_E_FORMAT;
        }
        int ke = c;
        while (ke > ls && (t[ke - 1] == ' ' || t[ke - 1] == '\t')) ke--;
        const char* key = t + ls;
        const int klen = ke - ls;
        const char* v = t + c + 1;
        int vn = e - (c + 1);
        while (vn > 0 && (*v == ' ' || *v == '\t')) { v++; vn--; }

        /* Package / Version 是必填：既要落池，也要置"见到过"的标志（所以不能塞进 VPM_SETF）*/
        if (key_eq(key, klen, "Package")) {
            const int off = vp_pool_put(&g_pool, v, vn);
            if (off < 0) { vp_fmt(err, errcap, "pool full while storing Package"); return VP_E_NOMEM; }
            out->o_name = off;
            have_pkg = (vn > 0);
            continue;
        }
        if (key_eq(key, klen, "Version")) {
            const int off = vp_pool_put(&g_pool, v, vn);
            if (off < 0) { vp_fmt(err, errcap, "pool full while storing Version"); return VP_E_NOMEM; }
            out->o_ver = off;
            have_ver = (vn > 0);
            continue;
        }

        /* 单值字段：落池（失败 = 池满，如实报 nomem，不静默写 0） */
        #define VPM_SETF(o_field, lit)                                                   \
            if (key_eq(key, klen, lit)) {                                                \
                const int off = vp_pool_put(&g_pool, v, vn);                             \
                if (off < 0) { vp_fmt(err, errcap, "pool full while storing %s", lit);   \
                               return VP_E_NOMEM; }                                      \
                out->o_field = off;                                                      \
                continue;                                                                \
            }
        VPM_SETF(o_arch, "Architecture")
        VPM_SETF(o_type, "Type")
        VPM_SETF(o_section, "Section")
        VPM_SETF(o_summary, "Summary")
        VPM_SETF(o_source, "Source")
        VPM_SETF(o_m_display, "Manifest-Display")
        VPM_SETF(o_m_exec, "Manifest-Exec")
        VPM_SETF(o_m_icon, "Manifest-Icon")
        #undef VPM_SETF

        if (key_eq(key, klen, "Description")) {
            if (have_desc) {                                /* 罕见：两段 Description，前者先落池 */
                const int off = vp_pool_put(&g_pool, desc, desclen);
                if (off < 0) { vp_fmt(err, errcap, "pool full while storing Description"); return VP_E_NOMEM; }
                out->o_desc = off;
            }
            desclen = 0;
            for (int k = 0; k < vn && desclen < VP_MAX_DESC - 1; k++) desc[desclen++] = v[k];
            have_desc = 1;
            last_desc = 1;
            continue;
        }

        /* 关系字段：**整组原样**进池（含 "(>= 1.2)" 与 "a | b"），组偏移进 g_ints。
         * 只存裸名字会把版本约束丢掉 —— user/store/vs_pkg.c:644 的老毛病。 */
        if (key_eq(key, klen, "Depends")) {
            const int rc = rel_store(v, vn, &out->dep_off, &out->ndep, "Depends", err, errcap);
            if (rc != VP_OK) return rc;
            continue;
        }
        if (key_eq(key, klen, "Conflicts")) {
            const int rc = rel_store(v, vn, &out->conf_off, &out->nconf, "Conflicts", err, errcap);
            if (rc != VP_OK) return rc;
            continue;
        }
        if (key_eq(key, klen, "Provides")) {
            const int rc = rel_store(v, vn, &out->prov_off, &out->nprov, "Provides", err, errcap);
            if (rc != VP_OK) return rc;
            continue;
        }
        if (key_eq(key, klen, "Replaces")) {
            const int rc = rel_store(v, vn, &out->rep_off, &out->nrep, "Replaces", err, errcap);
            if (rc != VP_OK) return rc;
            continue;
        }

        if (key_eq(key, klen, "File")) {
            if (expect_files < 0) continue;                  /* .deb 的 control 没有 File: 行 */
            if (!files) { vp_fmt(err, errcap, "control line %d: File: line but no file table", lineno); return VP_E_USAGE; }
            if (nfiles >= filecap) {
                vp_fmt(err, errcap, "too many File: lines (> %d)", filecap);
                return VP_E_NOMEM;
            }
            struct VpFile f;
            f.o_path = 0; f.size = 0; f.mode = 0;
            for (int k = 0; k < 65; k++) f.sha256[k] = 0;
            const int rc = file_line_parse(v, vn, &f, lineno, err, errcap);
            if (rc != VP_OK) return rc;
            files[nfiles] = f;
            sum += f.size;
            nfiles++;
            continue;
        }
        /* 不认识的键：如实忽略（格式真源说"出现顺序不敏感"，没有说"必须全认识"。
         * 但**不认识的键不参与任何判定**，所以这里不写日志，免得每装一个包刷一堆） */
    }

    if (have_desc) {
        const int off = vp_pool_put(&g_pool, desc, desclen);
        if (off < 0) { vp_fmt(err, errcap, "pool full while storing Description"); return VP_E_NOMEM; }
        out->o_desc = off;
    }
    if (!have_pkg) { vp_fmt(err, errcap, "control: missing Package field"); return VP_E_FORMAT; }
    if (!have_ver) { vp_fmt(err, errcap, "control: missing Version field"); return VP_E_FORMAT; }
    if (expect_files >= 0 && nfiles != expect_files) {
        vp_fmt(err, errcap, "header file_count=%d but control has %d File: lines", expect_files, nfiles);
        return VP_E_FORMAT;
    }
    if (out->o_m_display || out->o_m_exec || out->o_m_icon) out->has_manifest = 1;

    if (out_nfiles) *out_nfiles = nfiles;
    if (out_sum) *out_sum = sum;
    return VP_OK;
}

/* ==================== 落盘（写完必须独立读回）==================== */

/* 逐级建父目录。事务层（vpm.c 的 mkdirs_noted）负责把新建的目录记进 journal；
 * 这里只保证"写得下去"，所以**不改事务**，也不怕重复 mkdir（已存在就当成功）。 */
static int mkdir_parents(const char* abs_path) {
    char cur[VP_MAX_PATH];
    int o = 0;
    for (int i = 0; abs_path[i]; i++) {
        if (o < (int)sizeof(cur) - 1) cur[o] = abs_path[i];
        else return VP_E_PATH;
        o++;
        cur[o] = 0;
        if (abs_path[i] == '/' && i > 0) {
            if (vp_isdir(cur)) continue;
            const int rc = vp_mkdir(cur, 0755);
            if (rc != 0 && !vp_isdir(cur)) return VP_E_IO;
        }
    }
    return VP_OK;
}

/* 写一个文件 + **从盘上读回再算一遍 sha256**。
 * 为什么必须读回：写成功不代表写对（短写、掉页、路径撞到别人的文件），
 * 本项目从 vpkg 起就把"写完读回"当纪律；这一条也是 verify/extract 唯一的证据。 */
int vp_i_store_file(const char* rel, const unsigned char* data, int size, const char* want_sha,
                    char* err, int errcap);

int vp_i_store_file(const char* rel, const unsigned char* data, int size, const char* want_sha,
                    char* err, int errcap) {
    if (!rel || !data || size < 0) return VP_E_USAGE;
    if (vp_rel_path_ok(rel) != VP_OK) { vp_fmt(err, errcap, "bad file path '%s'", rel); return VP_E_PATH; }
    char rel2[VP_MAX_PATH + 2];
    vp_fmt(rel2, (int)sizeof(rel2), "/%s", rel);
    char dst[VP_MAX_PATH];
    if (vp_path(dst, (int)sizeof(dst), g_root, rel2) != 0) {
        vp_fmt(err, errcap, "path too long: %s", rel);
        return VP_E_PATH;
    }
    const int mrc = mkdir_parents(dst);
    if (mrc != VP_OK) {
        vp_fmt(err, errcap, "mkdir for '%s' rc=%s", rel, vp_err_name(mrc));
        return mrc;
    }

    int fd = vp_open(dst, VP_O_WRONLY | VP_O_CREAT | VP_O_TRUNC);
    if (fd < 0) { vp_fmt(err, errcap, "open for write '%s' rc=%d", dst, fd); return VP_E_IO; }
    int off = 0;
    while (off < size) {
        const long w = vp_write(fd, data + off, (long)(size - off));
        if (w <= 0) { vp_close(fd); vp_fmt(err, errcap, "short write '%s' at %d/%d", rel, off, size); return VP_E_IO; }
        off += (int)w;
    }
    if (vp_close(fd) != 0) { vp_fmt(err, errcap, "close '%s' failed", rel); return VP_E_IO; }

    /* ---- 独立读回校验 ---- */
    fd = vp_open(dst, VP_O_RDONLY);
    if (fd < 0) { vp_fmt(err, errcap, "readback open '%s' rc=%d", rel, fd); return VP_E_IO; }
    unsigned char* chunk = (unsigned char*)vp_map(VPM_IO_CHUNK);
    if (!chunk) { vp_close(fd); vp_fmt(err, errcap, "nomem (readback buffer)"); return VP_E_NOMEM; }
    struct VpSha256 s;
    vp_sha256_init(&s);
    long long got = 0;
    for (;;) {
        const long r = vp_read(fd, chunk, VPM_IO_CHUNK);
        if (r < 0) { vp_close(fd); vp_fmt(err, errcap, "readback '%s' read error", rel); return VP_E_IO; }
        if (r == 0) break;
        vp_sha256_update(&s, chunk, (int)r);
        got += r;
    }
    vp_close(fd);
    char got_hex[65];
    vp_sha256_final(&s, got_hex);
    if (got != (long long)size) {
        vp_fmt(err, errcap, "readback '%s' size %lld != %d", rel, got, size);
        return VP_E_SIZE;
    }
    if (want_sha && want_sha[0] && !hex64_eq(want_sha, got_hex)) {
        vp_fmt(err, errcap, "readback '%s' sha256 mismatch: want=%s got=%s", rel, want_sha, got_hex);
        return VP_E_HASH;
    }
    return VP_OK;
}

/* ==================== payload 装载（verify / extract 共用）====================
 * 出口：data/dlen = 已解压的连续 payload；whole/wholelen = 盘中原始字节（整包哈希用）。
 * 为什么整包读：vp_os 没有 seek，payload 在 header_len 之后，只能连头一起读进来再切。
 * 上限：payload_stored <= VP_FILE_READ_MAX，总读入 <= VP_FILE_READ_MAX + 64 KiB。 */
static int payload_load(const char* path, const struct VpPkgHdr* h,
                        unsigned char** data, int* dlen,
                        unsigned char** whole, int* wholelen,
                        char* err, int errcap) {
    *data = 0; *dlen = 0; *whole = 0; *wholelen = 0;
    if (!h) return VP_E_USAGE;
    if (h->header_len < VPM_HDR_BYTES || h->header_len > VPM_HDR_BYTES + VPM_CTL_MAX) {
        vp_fmt(err, errcap, "header_len=%d out of range", h->header_len);
        return VP_E_FORMAT;
    }
    if (h->payload_stored < 0 || h->payload_stored > VP_FILE_READ_MAX) {
        vp_fmt(err, errcap, "payload_stored=%lld > limit %d", h->payload_stored, VP_FILE_READ_MAX);
        return VP_E_SIZE;
    }
    if (h->payload_len < 0 || h->payload_len > VP_FILE_READ_MAX) {
        vp_fmt(err, errcap, "payload_len=%lld > limit %d", h->payload_len, VP_FILE_READ_MAX);
        return VP_E_SIZE;
    }
    const int total = h->header_len + (int)h->payload_stored;
    unsigned char* buf = (unsigned char*)vp_map((long)total + 1);
    if (!buf) { vp_fmt(err, errcap, "nomem (package buffer %d bytes)", total); return VP_E_NOMEM; }
    /* vp_read_file 的 -2 = "读满 cap 还没到 EOF"，所以 cap 必须**严格大于**文件长度 */
    const int got = vp_read_file(path, buf, total + 1);
    if (got < 0) {
        vp_fmt(err, errcap, "read package rc=%d (cap=%d)", got, total);
        return (got == -2) ? VP_E_SIZE : VP_E_IO;
    }
    if (got != total) {
        vp_fmt(err, errcap, "package size %d != header_len %d + payload_stored %lld",
               got, h->header_len, h->payload_stored);
        return VP_E_SIZE;
    }
    /* 头再核一次：调用方给的 h 与实际文件必须是同一个包（防"校验 A 装 B"） */
    if (buf[0] != 'V' || buf[1] != 'P' || buf[2] != 'M' || buf[3] != '6' || buf[4] != '4' ||
        buf[5] != 0 || buf[6] != 0 || buf[7] != 0) {
        vp_fmt(err, errcap, "package magic lost: not VPM1");
        return VP_E_FORMAT;
    }
    unsigned char* pl = buf + h->header_len;
    if (h->flags & 1) {
        unsigned char* out = (unsigned char*)vp_map(h->payload_len + 1);
        if (!out) { vp_fmt(err, errcap, "nomem (inflate buffer %lld)", h->payload_len); return VP_E_NOMEM; }
        int olen = 0;
        if (vp_gunzip(pl, (int)h->payload_stored, out, (int)h->payload_len, &olen) != 0) {
            vp_fmt(err, errcap, "gzip inflate failed (corrupt stream or %lld bytes expected)", h->payload_len);
            return VP_E_FORMAT;
        }
        if (olen != (int)h->payload_len) {
            vp_fmt(err, errcap, "inflated %d bytes != payload_len %lld", olen, h->payload_len);
            return VP_E_SIZE;
        }
        *data = out;
        *dlen = olen;
    } else {
        if (h->payload_stored != h->payload_len) {
            vp_fmt(err, errcap, "uncompressed payload_stored %lld != payload_len %lld",
                   h->payload_stored, h->payload_len);
            return VP_E_SIZE;
        }
        *data = pl;
        *dlen = (int)h->payload_len;
    }
    *whole = buf;
    *wholelen = total;
    return VP_OK;
}

/* ==================== vp_pkg_open ==================== */

int vp_pkg_open(const char* path, struct VpPkgHdr* out, struct VpFile* files, int filecap,
                int* out_nfiles, int* out_kind) {
    if (!path || !out || !out_kind || !files || filecap <= 0) return VP_E_USAGE;
    hdr_zero(out);
    *out_kind = 0;
    if (out_nfiles) *out_nfiles = 0;

    int fd = vp_open(path, VP_O_RDONLY);
    if (fd < 0) {
        vp_log(VP_TAG, "pkg open FAILED path=%s rc=io code=%d", path, fd);
        return VP_E_IO;
    }
    unsigned char hd[VPM_HDR_BYTES];
    if (read_exact(fd, hd, VPM_HDR_BYTES) != 0) {
        vp_close(fd);
        vp_log(VP_TAG, "pkg open FAILED path=%s rc=format reason=short-header (<%d bytes)", path, VPM_HDR_BYTES);
        return VP_E_FORMAT;
    }

    /* ---- 自动判别：ar 全局头 "!<arch>\n" = .deb ---- */
    if (hd[0] == '!' && hd[1] == '<' && hd[2] == 'a' && hd[3] == 'r' &&
        hd[4] == 'c' && hd[5] == 'h' && hd[6] == '>' && hd[7] == '\n') {
        vp_close(fd);
        {
            char e[224];
            e[0] = 0;
            const int rc = vp_deb_open(path, out, files, filecap, out_nfiles, e, (int)sizeof(e));
            if (rc != VP_OK) {
                vp_log(VP_TAG, "pkg open FAILED path=%s kind=deb rc=%s why=%s", path, vp_err_name(rc), e);
                hdr_zero(out);
                return rc;
            }
            *out_kind = VP_KIND_DEB;
            vp_dbg(VP_TAG, "pkg open path=%s kind=deb package=%s version=%s files=%d",
                   path, vp_pool_str(&g_pool, out->o_name), vp_pool_str(&g_pool, out->o_ver),
                   out_nfiles ? *out_nfiles : 0);
            return VP_OK;
        }
    }

    /* ---- VPM1 前导（真源：vpm.h 的字节表）---- */
    if (!(hd[0] == 'V' && hd[1] == 'P' && hd[2] == 'M' && hd[3] == '6' && hd[4] == '4' &&
          hd[5] == 0 && hd[6] == 0 && hd[7] == 0)) {
        vp_close(fd);
        vp_log(VP_TAG, "pkg open FAILED path=%s rc=format reason=bad-magic", path);
        return VP_E_FORMAT;
    }
    {
        char err[192];
        err[0] = 0;
        int rc = VP_OK;
        const int header_len = rd32(hd + 8);
        const int flags = rd32(hd + 12);
        const int file_count = rd32(hd + 16);
        const int crc = rd32(hd + 20);
        const long long payload_len = rd64(hd + 24);
        const int payload_stored = rd32(hd + 32);
        const int reserved = rd32(hd + 36);
        const long long total_on_disk = (long long)header_len + (long long)payload_stored;

        do {
            if (header_len < VPM_HDR_BYTES || header_len - VPM_HDR_BYTES > VPM_CTL_MAX) {
                vp_fmt(err, (int)sizeof(err), "header_len=%d out of range (control <= %d)", header_len, VPM_CTL_MAX);
                rc = VP_E_FORMAT; break;
            }
            if (flags & ~1) {
                vp_fmt(err, (int)sizeof(err), "flags=0x%x has reserved bits set", flags);
                rc = VP_E_FORMAT; break;
            }
            if (reserved != 0) {
                vp_fmt(err, (int)sizeof(err), "reserved(u32 @36)=%d must be 0", reserved);
                rc = VP_E_FORMAT; break;
            }
            {
                int nz = 0;
                for (int k = 40; k < VPM_HDR_BYTES; k++) if (hd[k]) nz = k;
                if (nz) {
                    vp_fmt(err, (int)sizeof(err), "reserved[40..63] not zero (offset %d)", nz);
                    rc = VP_E_FORMAT; break;
                }
            }
            if (file_count < 0 || file_count > filecap) {
                vp_fmt(err, (int)sizeof(err), "file_count=%d > table cap %d", file_count, filecap);
                rc = VP_E_NOMEM; break;
            }
            if (payload_len < 0 || payload_len > VP_FILE_READ_MAX || payload_stored < 0 ||
                payload_stored > VP_FILE_READ_MAX) {
                vp_fmt(err, (int)sizeof(err), "payload_len=%lld payload_stored=%d exceed limit %d",
                       payload_len, payload_stored, VP_FILE_READ_MAX);
                rc = VP_E_SIZE; break;
            }
            /* 盘上总长必须 >= header_len（payload 可以 0：纯元数据包） */
            if (total_on_disk < header_len) { rc = VP_E_SIZE; vp_fmt(err, (int)sizeof(err), "payload_stored<0"); break; }

            /* ---- control 文本：连前导一起读进 vp_map（crc 的两种口径都要能算）---- */
            const int ctl_len = header_len - VPM_HDR_BYTES;
            unsigned char* cb = (unsigned char*)vp_map((long)header_len + 1);
            if (!cb) { vp_fmt(err, (int)sizeof(err), "nomem (control %d bytes)", header_len); rc = VP_E_NOMEM; break; }
            for (int k = 0; k < VPM_HDR_BYTES; k++) cb[k] = hd[k];
            if (ctl_len > 0 && read_exact(fd, cb + VPM_HDR_BYTES, ctl_len) != 0) {
                vp_fmt(err, (int)sizeof(err), "control text truncated (want %d bytes)", ctl_len);
                rc = VP_E_FORMAT; break;
            }
            cb[header_len] = 0;
            if (ctl_len <= 0) { vp_fmt(err, (int)sizeof(err), "empty control text"); rc = VP_E_FORMAT; break; }

            /* header_crc32：真源写的是"对 [32, header_len) 的 control 文本算 crc32"，
             * 但 32..63 是 payload_stored/reserved，control 文本从 64 起 —— 两处自相矛盾。
             * 处理：主口径 = control 文本 [64, header_len)；备用口径 = [32, header_len)。
             * 任一命中即通过（两种口径都不命中 = 头被改坏了，报 format）。 */
            {
                const unsigned int c1 = vp_crc32(cb + VPM_HDR_BYTES, ctl_len);
                if ((int)c1 != crc) {
                    const unsigned int c2 = vp_crc32(cb + 32, ctl_len + 32);
                    if ((int)c2 != crc) {
                        vp_fmt(err, (int)sizeof(err), "header_crc32 mismatch (ctl crc=0x%x file=0x%x)", c1,
                               (unsigned)crc);
                        rc = VP_E_FORMAT; break;
                    }
                    vp_dbg(VP_TAG, "pkg open path=%s crc range=[32,header_len) (header 注释口径)", path);
                }
            }

            /* ---- 解析 control（键值 + File: 行）---- */
            long long sum = 0;
            int nfiles = 0;
            rc = vp_i_ctl_parse((const char*)(cb + VPM_HDR_BYTES), ctl_len, file_count, out, files, filecap,
                                &nfiles, &sum, err, (int)sizeof(err));
            if (rc != VP_OK) break;

            /* 清单 size 之和必须等于 payload_len（gzip 时 = 解压后长度）*/
            if (sum != payload_len) {
                vp_fmt(err, (int)sizeof(err), "manifest size sum=%lld != payload_len=%lld", sum, payload_len);
                rc = VP_E_FORMAT; break;
            }
            if (!(flags & 1) && (long long)payload_stored != payload_len) {
                vp_fmt(err, (int)sizeof(err), "flags says uncompressed but payload_stored=%d != payload_len=%lld",
                       payload_stored, payload_len);
                rc = VP_E_FORMAT; break;
            }
            out->header_len = header_len;
            out->flags = flags;
            out->file_count = file_count;
            out->payload_len = payload_len;
            out->payload_stored = payload_stored;
            if (out_nfiles) *out_nfiles = nfiles;
            *out_kind = VP_KIND_VPM;
        } while (0);

        vp_close(fd);
        if (rc != VP_OK) {
            vp_log(VP_TAG, "pkg open FAILED path=%s kind=vpm rc=%s why=%s", path, vp_err_name(rc), err);
            hdr_zero(out);
            if (out_nfiles) *out_nfiles = 0;
            return rc;
        }
        vp_dbg(VP_TAG, "pkg open path=%s kind=vpm package=%s version=%s files=%d payload=%lld gz=%d",
               path, vp_pool_str(&g_pool, out->o_name), vp_pool_str(&g_pool, out->o_ver),
               out_nfiles ? *out_nfiles : 0, out->payload_len, out->flags & 1);
        return VP_OK;
    }
}

/* ==================== vp_pkg_verify ==================== */

int vp_pkg_verify(const char* path, const struct VpPkgHdr* h,
                  const struct VpFile* files, int nfiles, const char* want_sha256,
                  char* err, int errcap) {
    if (!path || !h || !files || nfiles < 0) return VP_E_USAGE;

    /* .deb：文件清单来自 data.tar 的字节，整包哈希照旧对盘上文件算 */
    if (vp_has_ar_magic(path)) {
        if (want_sha256 && want_sha256[0]) {
            char got[65];
            const int rc = file_sha256(path, got);
            if (rc != VP_OK) { vp_fmt(err, errcap, "whole-file sha256 rc=%s", vp_err_name(rc)); return rc; }
            if (!hex64_eq(want_sha256, got)) {
                vp_fmt(err, errcap, "package sha256 mismatch: want=%s got=%s", want_sha256, got);
                return VP_E_HASH;
            }
        }
        return vp_i_deb_verify(path, files, nfiles, err, errcap);
    }

    unsigned char* data = 0;
    unsigned char* whole = 0;
    int dlen = 0, wholelen = 0;
    int rc = payload_load(path, h, &data, &dlen, &whole, &wholelen, err, errcap);
    if (rc != VP_OK) return rc;

    if (want_sha256 && want_sha256[0]) {
        char got[65];
        vp_sha256_buf(whole, wholelen, got);
        if (!hex64_eq(want_sha256, got)) {
            vp_fmt(err, errcap, "package sha256 mismatch: want=%s got=%s", want_sha256, got);
            return VP_E_HASH;
        }
        vp_dbg(VP_TAG, "verify pkg sha256 ok=%s", got);
    }

    long long pos = 0;
    for (int i = 0; i < nfiles; i++) {
        const char* rel = vp_pool_str(&g_pool, files[i].o_path);
        if (files[i].size < 0 || pos + files[i].size > (long long)dlen) {
            vp_fmt(err, errcap, "manifest overruns payload at file %d/%d ('%s'): off=%lld size=%lld payload=%d",
                   i + 1, nfiles, rel, pos, files[i].size, dlen);
            return VP_E_SIZE;
        }
        char got[65];
        vp_sha256_buf(data + pos, (int)files[i].size, got);
        if (!hex64_eq(files[i].sha256, got)) {
            vp_fmt(err, errcap, "file %d/%d ('%s') sha256 mismatch: want=%s got=%s",
                   i + 1, nfiles, rel, files[i].sha256, got);
            return VP_E_HASH;
        }
        pos += files[i].size;
    }
    if (pos != (long long)dlen) {
        vp_fmt(err, errcap, "manifest covers %lld bytes but payload has %d", pos, dlen);
        return VP_E_SIZE;
    }
    return VP_OK;
}

/* ==================== vp_pkg_extract ==================== */

int vp_pkg_extract(const char* path, const struct VpPkgHdr* h,
                   const struct VpFile* files, int nfiles, VpFileCb cb, void* ud,
                   char* err, int errcap) {
    if (!path || !h || !files || nfiles < 0) return VP_E_USAGE;
    if (vp_has_ar_magic(path)) return vp_i_deb_extract(path, files, nfiles, cb, ud, err, errcap);

    unsigned char* data = 0;
    unsigned char* whole = 0;
    int dlen = 0, wholelen = 0;
    const int rc0 = payload_load(path, h, &data, &dlen, &whole, &wholelen, err, errcap);
    if (rc0 != VP_OK) return rc0;

    long long pos = 0;
    for (int i = 0; i < nfiles; i++) {
        const char* rel = vp_pool_str(&g_pool, files[i].o_path);
        if (files[i].size < 0 || pos + files[i].size > (long long)dlen) {
            vp_fmt(err, errcap, "manifest overruns payload at file %d/%d ('%s')", i + 1, nfiles, rel);
            return VP_E_SIZE;
        }
        if (cb) {
            const int stop = cb(ud, rel, i, nfiles);
            if (stop != 0) {
                vp_fmt(err, errcap, "aborted by callback at file %d/%d ('%s')", i + 1, nfiles, rel);
                return VP_E_STOPPED;
            }
        }
        const int rc = vp_i_store_file(rel, data + pos, (int)files[i].size, files[i].sha256, err, errcap);
        if (rc != VP_OK) return rc;
        pos += files[i].size;
    }
    if (pos != (long long)dlen) {
        vp_fmt(err, errcap, "manifest covers %lld bytes but payload has %d", pos, dlen);
        return VP_E_SIZE;
    }
    return VP_OK;
}
