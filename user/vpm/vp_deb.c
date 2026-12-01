/* vp_deb.c - ★ .deb（ar 外壳）解析：只看"能不能如实装"，不能就如实拒绝
 *
 * 工程一的承诺边界（与 /bin/vpkg 行为一致，不偷偷放宽）：
 *   · control.tar / data.tar 的**无压缩**与 **.gz** 支持；
 *   · .xz / .zst / .bz2 / .lzma 一律 VP_E_UNSUP，err 写明 `deb compression=x unsupported（请用 /bin/vpkg）`
 *     —— 绝不"试一下看能不能过"，那会把损坏的包当成好包；
 *   · **维护者脚本**（preinst/postinst/prerm/postrm）一律 VP_E_UNSUP
 *     —— 脚本执行属"工程三"，这里只保证如实报出来（`maintainer scripts: preinst=1`）。
 *
 * 为什么整包 vp_map 再切：vp_os 没有 seek，ar 成员的位置只能从头顺着读；
 *   data.tar 解压后最多 24 MiB（VP_FILE_READ_MAX），映射失败就**如实报 nomem**，
 *   不许"解了一半就返回成功"。vp_os 也没有 munmap —— 本进程短命，退出即回收。
 *
 * 栈纪律：本文件所有大缓冲（≥ 4 KiB）都走 vp_map；栈上只有 tar 头字段与小路径。
 */
#include "vpm.h"

#define DEB_CTL_MAX   (1024 * 1024)      /* control.tar 上限 1 MiB */
#define DEB_DATA_MAX  VP_FILE_READ_MAX   /* data.tar 解压后上限 24 MiB */
#define DEB_TAR_BLK   512

/* vp_fmt.c 的包内部件（不是 vpm.h 的 API）：.deb 与 .vpm 共用同一套
 * control 解析 / 落盘读回，避免两处漂移。 */
extern int vp_i_ctl_parse(const char* t, int len, int expect_files,
                          struct VpPkgHdr* out, struct VpFile* files, int filecap, int* out_nfiles,
                          long long* out_sum, char* err, int errcap);
extern int vp_i_store_file(const char* rel, const unsigned char* data, int size, const char* want_sha,
                           char* err, int errcap);

/* ==================== 小工具 ==================== */

static void deb_hdr_zero(struct VpPkgHdr* h) {
    h->o_name = 0; h->o_ver = 0; h->o_arch = 0; h->o_type = 0;
    h->o_section = 0; h->o_summary = 0; h->o_desc = 0; h->o_source = 0;
    h->o_m_display = 0; h->o_m_exec = 0; h->o_m_icon = 0;
    h->has_manifest = 0;
    h->header_len = 0; h->flags = 0; h->file_count = 0;
    h->payload_len = 0; h->payload_stored = 0;
    h->dep_off = 0; h->ndep = 0; h->conf_off = 0; h->nconf = 0;
    h->prov_off = 0; h->nprov = 0; h->rep_off = 0; h->nrep = 0;
}

static int is_hexc(char c) {
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}

/* 十六进制比较（大小写不敏感）。tools/vpm_repo.py 生成的索引/清单可能用大写。 */
static int hex64_same(const char* a, const char* b) {
    if (!a || !b) return 0;
    for (int i = 0; i < 64; i++) {
        char x = a[i], y = b[i];
        if (x >= 'A' && x <= 'F') x = (char)(x - 'A' + 'a');
        if (y >= 'A' && y <= 'F') y = (char)(y - 'A' + 'a');
        if (!is_hexc(a[i]) || !is_hexc(b[i]) || x != y) return 0;
    }
    return a[64] == 0 && b[64] == 0;
}

/* tar 条目名里的 "./" 前缀：dpkg-deb 与 Python tarfile 都会写 "./usr/share/x"。
 * 只剥 "./"，**不剥前导 '/'**：绝对路径必须被 vp_rel_path_ok 判死（铁律 3）。 */
static const char* tar_strip(const char* nm) {
    while (nm[0] == '.' && nm[1] == '/') nm += 2;
    return nm;
}

/* ==================== ar（真 deb 的外壳）==================== */

struct ArScan {
    int ctl_ok, ctl_off, ctl_size, ctl_gz;
    int dat_ok, dat_off, dat_size, dat_gz;
    char ctl_unsup[12];       /* 不支持的压缩名（xz / zst / bz2 / lzma / ...） */
    char dat_unsup[12];
    int has_debian_binary;
};

/* name 是否以 pre 开头；是则 *sfx 指向剩下的后缀（"" = 无压缩） */
static int member_prefix(const char* name, const char* pre, const char** sfx) {
    int i = 0;
    for (; pre[i]; i++) if (name[i] != pre[i]) return 0;
    *sfx = name + i;
    return 1;
}

static void copy_label(char* dst, int cap, const char* src) {
    int i = 0;
    if (cap <= 0) return;
    for (; src[i] && i < cap - 1; i++) dst[i] = src[i];
    dst[i] = 0;
}

static int ar_scan(const unsigned char* b, int n, struct ArScan* s, char* err, int errcap) {
    if (n < 8 || b[0] != '!' || b[1] != '<' || b[2] != 'a' || b[3] != 'r' ||
        b[4] != 'c' || b[5] != 'h' || b[6] != '>' || b[7] != '\n') {
        vp_fmt(err, errcap, "deb: ar magic missing (not !<arch>)");
        return VP_E_FORMAT;
    }
    int off = 8;
    while (off + 60 <= n) {
        const char* h = (const char*)b + off;
        if (h[58] != '`' || h[59] != '\n') {
            vp_fmt(err, errcap, "deb: bad ar member header at offset %d (no `\\n)", off);
            return VP_E_FORMAT;
        }
        char name[24];
        int k = 0;
        for (int i = 0; i < 16 && h[i] != ' ' && h[i] != '/' && k < 23; i++) name[k++] = h[i];
        name[k] = 0;
        int size = 0;
        for (int i = 48; i < 58; i++) {
            if (h[i] >= '0' && h[i] <= '9') size = size * 10 + (h[i] - '0');
            else if (h[i] != ' ') {
                vp_fmt(err, errcap, "deb: ar member '%s' has non-numeric size field", name);
                return VP_E_FORMAT;
            }
        }
        const int data = off + 60;
        if (size < 0 || data + size > n) {
            vp_fmt(err, errcap, "deb: ar member '%s' size=%d runs past file (%d)", name, size, n);
            return VP_E_FORMAT;
        }
        if (name[0]) {
            const char* sfx = 0;
            if (vp_streq(name, "debian-binary")) {
                s->has_debian_binary = 1;
            } else if (member_prefix(name, "control.tar", &sfx)) {
                if (!sfx[0]) { s->ctl_ok = 1; s->ctl_gz = 0; }
                else if (vp_streq(sfx, ".gz")) { s->ctl_ok = 1; s->ctl_gz = 1; }
                else copy_label(s->ctl_unsup, (int)sizeof(s->ctl_unsup), sfx[0] == '.' ? sfx + 1 : sfx);
                if (s->ctl_ok) { s->ctl_off = data; s->ctl_size = size; }
            } else if (member_prefix(name, "data.tar", &sfx)) {
                if (!sfx[0]) { s->dat_ok = 1; s->dat_gz = 0; }
                else if (vp_streq(sfx, ".gz")) { s->dat_ok = 1; s->dat_gz = 1; }
                else copy_label(s->dat_unsup, (int)sizeof(s->dat_unsup), sfx[0] == '.' ? sfx + 1 : sfx);
                if (s->dat_ok) { s->dat_off = data; s->dat_size = size; }
            }
        }
        off = data + size + (size & 1);                  /* ar 成员按 2 字节对齐 */
    }
    return VP_OK;
}

/* ==================== tar（ustar；只认常规文件与目录）==================== */

struct TarHdr {
    const char* name;
    int size;
    int mode;
    char type;        /* '0'/0 = 普通文件，'5' = 目录，其它按原样报给上层判 */
};

static int octal_of(const char* p, int n) {
    int v = 0;
    for (int i = 0; i < n; i++) {
        const char c = p[i];
        if (c == 0 || c == ' ') continue;
        if (c < '0' || c > '7') return v;
        v = v * 8 + (c - '0');
    }
    return v;
}

static int tar_skip_data(int* off, int size) {
    *off += size + ((size % DEB_TAR_BLK) ? (DEB_TAR_BLK - (size % DEB_TAR_BLK)) : 0);
    return 0;
}

/* 从 *off 取一条 tar 头；1 = 有（*off 指向数据），0 = 结束，-1 = 坏。
 * 长名/PAX 元数据（L/K/x/g）跳过数据继续找 —— 那是**元数据**不是文件，不能当成要装的文件。 */
static int tar_next(const unsigned char* b, int n, int* off, struct TarHdr* h, char* name, int ncap) {
    while (*off + DEB_TAR_BLK <= n) {
        const char* p = (const char*)b + *off;
        int allzero = 1;
        for (int i = 0; i < DEB_TAR_BLK; i++) if (p[i]) { allzero = 0; break; }
        if (allzero) return 0;                            /* 全 0 块 = 归档结束 */
        const int size = octal_of(p + 124, 12);
        const int mode = octal_of(p + 100, 8);
        const char tf = p[156];
        int o = 0;
        int pl = 0;
        for (int i = 0; i < 155 && p[345 + i]; i++) pl++;  /* ustar prefix（目录部分） */
        if (pl > 0) {
            for (int i = 0; i < pl && o < ncap - 2; i++) name[o++] = p[345 + i];
            if (o < ncap - 1) name[o++] = '/';
        }
        for (int i = 0; i < 100 && p[i] && o < ncap - 1; i++) name[o++] = p[i];
        name[o] = 0;
        *off += DEB_TAR_BLK;
        if (size < 0 || *off + size > n) return -1;        /* 声明长度越过成员末尾 = 坏归档 */
        if (tf == 'L' || tf == 'K' || tf == 'x' || tf == 'g') { tar_skip_data(off, size); continue; }
        h->name = name;
        h->size = size;
        h->mode = mode & 07777;
        h->type = tf;
        return 1;
    }
    return 0;
}

/* ==================== 映射 + 解压一个 ar 成员 ==================== */

static int map_file(const char* path, unsigned char** out, int* outn, char* err, int errcap) {
    struct VpStat st;
    const int sr = vp_stat(path, &st);
    if (sr != 0 || st.kind != VP_KIND_FILE) {
        vp_fmt(err, errcap, "deb: cannot stat '%s' rc=%d", path, sr);
        return VP_E_IO;
    }
    if (st.size <= 0) { vp_fmt(err, errcap, "deb: '%s' is empty", path); return VP_E_FORMAT; }
    if (st.size > VP_FILE_READ_MAX) {
        vp_fmt(err, errcap, "deb: '%s' is %lld bytes > map limit %d", path, st.size, VP_FILE_READ_MAX);
        return VP_E_SIZE;
    }
    unsigned char* b = (unsigned char*)vp_map((long)st.size + 1);
    if (!b) { vp_fmt(err, errcap, "nomem (deb map %lld bytes)", st.size); return VP_E_NOMEM; }
    /* vp_read_file 的 -2 = "读满 cap 还没到 EOF"，cap 必须严格大于文件长度 */
    const int got = vp_read_file(path, b, (int)st.size + 1);
    if (got != (int)st.size) {
        vp_fmt(err, errcap, "deb: read %d of %lld bytes (rc=%d)", got, st.size, got);
        return VP_E_IO;
    }
    *out = b;
    *outn = (int)st.size;
    return VP_OK;
}

/* 成员 -> 连续、已解压的字节。gz 与 .vpm 走同一条 vp_gunzip（同一份 inflate）。
 * 无压缩时直接指向原映射（不复制，省一次 24 MiB）。 */
static int member_load(const unsigned char* b, int off, int size, int gz, int cap,
                       unsigned char** out, int* outn, const char* what, char* err, int errcap) {
    if (size <= 0) { vp_fmt(err, errcap, "%s: empty member (size=%d)", what, size); return VP_E_FORMAT; }
    if (!gz) {
        if (size > cap) { vp_fmt(err, errcap, "%s: %d bytes > cap %d", what, size, cap); return VP_E_SIZE; }
        *out = (unsigned char*)(b + off);
        *outn = size;
        return VP_OK;
    }
    unsigned char* o = (unsigned char*)vp_map((long)cap + 1);
    if (!o) { vp_fmt(err, errcap, "nomem (%s inflate buffer %d bytes)", what, cap); return VP_E_NOMEM; }
    int olen = 0;
    if (vp_gunzip(b + off, size, o, cap, &olen) != 0) {
        /* 分不清"流坏了"与"解出来比 cap 大"：两个可能都写进 err，绝不假装成功 */
        vp_fmt(err, errcap, "%s: gzip inflate failed (corrupt stream or decompressed > %d bytes)", what, cap);
        return VP_E_SIZE;
    }
    if (olen <= 0) { vp_fmt(err, errcap, "%s: empty after inflate", what); return VP_E_FORMAT; }
    *out = o;
    *outn = olen;
    return VP_OK;
}

/* ==================== control.tar 扫描（找 control 文件 + 维护者脚本）==================== */

struct CtlWalk {
    int found, ctl_off, ctl_size;
    int preinst, postinst, prerm, postrm;
};

static int ctl_walk(const unsigned char* t, int n, struct CtlWalk* w, char* err, int errcap) {
    int off = 0;
    struct TarHdr th;
    char namebuf[VP_MAX_PATH + 8];
    for (;;) {
        const int r = tar_next(t, n, &off, &th, namebuf, (int)sizeof(namebuf));
        if (r < 0) { vp_fmt(err, errcap, "control.tar: bad tar header (offset %d)", off); return VP_E_FORMAT; }
        if (r == 0) break;
        if (th.type == '5') { tar_skip_data(&off, th.size); continue; }
        {
            const char* rel = tar_strip(th.name);
            const char* base = rel;
            for (const char* q = rel; *q; q++) if (*q == '/') base = q + 1;
            if (vp_streq(base, "preinst")) w->preinst = 1;
            else if (vp_streq(base, "postinst")) w->postinst = 1;
            else if (vp_streq(base, "prerm")) w->prerm = 1;
            else if (vp_streq(base, "postrm")) w->postrm = 1;
            else if (!w->found && vp_streq(base, "control")) {
                w->found = 1;
                w->ctl_off = off;
                w->ctl_size = th.size;
            }
            /* control.tar 里其它东西（md5sums / conffiles / triggers）一律不参与安装：
             * 本格式不做"校验和文件"那套，落盘清单以 data.tar 的字节为准。 */
        }
        tar_skip_data(&off, th.size);
    }
    return VP_OK;
}

/* ==================== data.tar 扫描：收集 / 校验 / 解包（一份 tar 走法）====================
 * mode: 0 = 收集清单（files 由我填，*out_nf 出条数）
 *       1 = 对照校验（files 是 open 时的清单，逐条比 path/size/sha256）
 *       2 = 落盘 + 读回校验（同 1，再写文件；cb 每写一个回调一次）
 * 三种用途共用一份走法：否则"校验用的顺序"与"安装用的顺序"会分叉，
 * 而本格式的清单就是**按顺序**拼在 payload 里的，顺序错 = 装错内容。 */
static int data_walk(const unsigned char* t, int n, int mode,
                     struct VpFile* files, int filecap, int nfiles,
                     VpFileCb cb, void* ud, int* out_nf, char* err, int errcap) {
    int off = 0, nf = 0;
    struct TarHdr th;
    char namebuf[VP_MAX_PATH + 8];
    for (;;) {
        const int r = tar_next(t, n, &off, &th, namebuf, (int)sizeof(namebuf));
        if (r < 0) { vp_fmt(err, errcap, "data.tar: bad tar header (offset %d)", off); return VP_E_FORMAT; }
        if (r == 0) break;
        if (th.type == '5') { tar_skip_data(&off, th.size); continue; }     /* 目录：父目录隐式创建 */
        if (th.type != '0' && th.type != 0) {
            vp_fmt(err, errcap, "data.tar: entry type='%c' unsupported (only regular files): %s",
                   th.type ? th.type : '0', th.name);
            return VP_E_UNSUP;                            /* 符号链接/硬链接/设备：如实拒绝，不猜 */
        }
        if (th.size < 0 || off + th.size > n) {
            vp_fmt(err, errcap, "data.tar: entry '%s' size=%d overruns member", th.name, th.size);
            return VP_E_FORMAT;
        }
        {
            const char* rel = tar_strip(th.name);
            if (mode == 0) {
                if (vp_rel_path_ok(rel) != VP_OK) {
                    vp_fmt(err, errcap, "data.tar: path '%s' is not a valid relative path", rel);
                    return VP_E_PATH;
                }
                if (nf >= filecap) {
                    vp_fmt(err, errcap, "data.tar: more than %d files", filecap);
                    return VP_E_NOMEM;
                }
                files[nf].o_path = vp_pool_put(&g_pool, rel, -1);
                if (files[nf].o_path < 0) { vp_fmt(err, errcap, "pool full while storing data.tar path"); return VP_E_NOMEM; }
                files[nf].size = th.size;
                files[nf].mode = th.mode;
                vp_sha256_buf(t + off, th.size, files[nf].sha256);
                nf++;
            } else {
                if (nf >= nfiles) {
                    vp_fmt(err, errcap, "data.tar has more files than the manifest (%d)", nfiles);
                    return VP_E_FORMAT;
                }
                {
                    const char* want = vp_pool_str(&g_pool, files[nf].o_path);
                    char got[65];
                    vp_sha256_buf(t + off, th.size, got);
                    if (!vp_streq(want, rel)) {
                        vp_fmt(err, errcap, "data.tar file %d is '%s' but manifest says '%s'", nf + 1, rel, want);
                        return VP_E_FORMAT;
                    }
                    if (files[nf].size != th.size) {
                        vp_fmt(err, errcap, "data.tar file '%s' size=%d but manifest says %lld", rel, th.size, files[nf].size);
                        return VP_E_SIZE;
                    }
                    if (!hex64_same(files[nf].sha256, got)) {
                        vp_fmt(err, errcap, "data.tar file '%s' sha256 mismatch: want=%s got=%s",
                               rel, files[nf].sha256, got);
                        return VP_E_HASH;
                    }
                    if (mode == 2) {
                        if (cb) {
                            const int stop = cb(ud, rel, nf, nfiles);
                            if (stop != 0) {
                                vp_fmt(err, errcap, "aborted by callback at file %d/%d ('%s')", nf + 1, nfiles, rel);
                                return VP_E_STOPPED;
                            }
                        }
                        {
                            const int rc = vp_i_store_file(rel, t + off, th.size, files[nf].sha256, err, errcap);
                            if (rc != VP_OK) return rc;
                        }
                    }
                }
                nf++;
            }
        }
        tar_skip_data(&off, th.size);
    }
    if (mode == 0) { *out_nf = nf; return VP_OK; }
    if (nf != nfiles) {
        vp_fmt(err, errcap, "data.tar has %d files but manifest says %d", nf, nfiles);
        return VP_E_FORMAT;
    }
    return VP_OK;
}

/* 把 path -> (data.tar 已解压字节) 这一段重复的三步收拢：映射、ar 扫描、data 成员装载。
 * verify/extract 只拿到 path（没有 h），所以必须能自己重走一遍 —— 这也是"独立读回"的一部分。 */
static int data_load(const char* path, const struct VpFile* files, int nfiles,
                     unsigned char** dat, int* datn, char* err, int errcap) {
    (void)files; (void)nfiles;
    unsigned char* b = 0;
    int n = 0;
    int rc = map_file(path, &b, &n, err, errcap);
    if (rc != VP_OK) return rc;
    struct ArScan s;
    for (int i = 0; i < (int)sizeof(s); i++) ((char*)&s)[i] = 0;
    rc = ar_scan(b, n, &s, err, errcap);
    if (rc != VP_OK) return rc;
    if (s.dat_unsup[0]) {
        vp_fmt(err, errcap, "deb compression=%s unsupported（请用 /bin/vpkg）", s.dat_unsup);
        return VP_E_UNSUP;
    }
    if (!s.dat_ok) { vp_fmt(err, errcap, "deb: no data.tar{.gz} member"); return VP_E_FORMAT; }
    return member_load(b, s.dat_off, s.dat_size, s.dat_gz, DEB_DATA_MAX, dat, datn, "data.tar", err, errcap);
}

/* ==================== 对外：vp_deb_open ==================== */

int vp_deb_open(const char* path, struct VpPkgHdr* out, struct VpFile* files, int filecap,
                int* out_nfiles, char* err, int errcap) {
    if (!path || !out || !files || filecap <= 0) return VP_E_USAGE;
    deb_hdr_zero(out);
    if (out_nfiles) *out_nfiles = 0;

    unsigned char* b = 0;
    int n = 0;
    int rc = map_file(path, &b, &n, err, errcap);
    if (rc != VP_OK) return rc;

    struct ArScan s;
    for (int i = 0; i < (int)sizeof(s); i++) ((char*)&s)[i] = 0;
    rc = ar_scan(b, n, &s, err, errcap);
    if (rc != VP_OK) return rc;

    /* 压缩不支持：先报 control 的（更靠前），没有再报 data 的；一次只说一个，说清是哪个 */
    if (s.ctl_unsup[0]) {
        vp_fmt(err, errcap, "deb compression=%s unsupported（请用 /bin/vpkg）", s.ctl_unsup);
        return VP_E_UNSUP;
    }
    if (s.dat_unsup[0]) {
        vp_fmt(err, errcap, "deb compression=%s unsupported（请用 /bin/vpkg）", s.dat_unsup);
        return VP_E_UNSUP;
    }
    if (!s.ctl_ok) { vp_fmt(err, errcap, "deb: no control.tar{.gz} member"); return VP_E_FORMAT; }
    if (!s.dat_ok) { vp_fmt(err, errcap, "deb: no data.tar{.gz} member"); return VP_E_FORMAT; }

    /* ---- control.tar ---- */
    unsigned char* ctl_tar = 0;
    int ctl_n = 0;
    rc = member_load(b, s.ctl_off, s.ctl_size, s.ctl_gz, DEB_CTL_MAX, &ctl_tar, &ctl_n, "control.tar", err, errcap);
    if (rc != VP_OK) return rc;
    struct CtlWalk cw;
    for (int i = 0; i < (int)sizeof(cw); i++) ((char*)&cw)[i] = 0;
    rc = ctl_walk(ctl_tar, ctl_n, &cw, err, errcap);
    if (rc != VP_OK) return rc;

    /* ★ 维护者脚本：发现就如实拒绝（工程三才做脚本执行）。
     * 这一条与 /bin/vpkg 的既有行为一致：绝不"跳过脚本继续装"，
     * 否则装出来的东西与 dpkg 装出来的不是一回事。 */
    if (cw.preinst || cw.postinst || cw.prerm || cw.postrm) {
        int o = vp_fmt(err, errcap, "maintainer scripts:");
        if (cw.preinst) o += vp_fmt(err + o, errcap - o, " preinst=1");
        if (cw.postinst) o += vp_fmt(err + o, errcap - o, " postinst=1");
        if (cw.prerm) o += vp_fmt(err + o, errcap - o, " prerm=1");
        if (cw.postrm && o < errcap - 12) o += vp_fmt(err + o, errcap - o, " postrm=1");
        return VP_E_UNSUP;
    }
    if (!cw.found) { vp_fmt(err, errcap, "deb: control.tar has no 'control' file"); return VP_E_FORMAT; }

    /* ---- control 字段（与 .vpm 同一套解析器；deb 的清单在 data.tar，故 expect_files = -1）---- */
    rc = vp_i_ctl_parse((const char*)ctl_tar + cw.ctl_off, cw.ctl_size, -1, out, 0, 0, 0, 0, err, errcap);
    if (rc != VP_OK) return rc;

    /* ---- data.tar ---- */
    unsigned char* dat = 0;
    int dat_n = 0;
    rc = member_load(b, s.dat_off, s.dat_size, s.dat_gz, DEB_DATA_MAX, &dat, &dat_n, "data.tar", err, errcap);
    if (rc != VP_OK) return rc;
    int nf = 0;
    rc = data_walk(dat, dat_n, 0, files, filecap, 0, 0, 0, &nf, err, errcap);
    if (rc != VP_OK) return rc;

    out->header_len = s.dat_off;                  /* .deb 没有 VPM1 前导；这里只作诊断用 */
    out->flags = s.dat_gz ? 1 : 0;
    out->file_count = nf;
    out->payload_len = dat_n;                     /* 解压后的 data.tar 字节数 */
    out->payload_stored = s.dat_size;
    if (out_nfiles) *out_nfiles = nf;
    vp_dbg(VP_TAG, "deb open path=%s package=%s version=%s data=%d files=%d gz=%d",
           path, vp_pool_str(&g_pool, out->o_name), vp_pool_str(&g_pool, out->o_ver), dat_n, nf, s.dat_gz);
    return VP_OK;
}

/* ==================== 包内部件：.deb 的校验 / 解包 ====================
 * vp_fmt.c 的 vp_pkg_verify / vp_pkg_extract 在识别出 ar 外壳后转到这里：
 * .deb 的文件内容不在"头 + 连续 payload"里，只能重走一遍 data.tar。 */

int vp_i_deb_verify(const char* path, const struct VpFile* files, int nfiles, char* err, int errcap) {
    unsigned char* dat = 0;
    int dat_n = 0;
    const int rc = data_load(path, files, nfiles, &dat, &dat_n, err, errcap);
    if (rc != VP_OK) return rc;
    return data_walk(dat, dat_n, 1, (struct VpFile*)files, 0, nfiles, 0, 0, 0, err, errcap);
}

int vp_i_deb_extract(const char* path, const struct VpFile* files, int nfiles, VpFileCb cb, void* ud,
                     char* err, int errcap) {
    unsigned char* dat = 0;
    int dat_n = 0;
    const int rc = data_load(path, files, nfiles, &dat, &dat_n, err, errcap);
    if (rc != VP_OK) return rc;
    return data_walk(dat, dat_n, 2, (struct VpFile*)files, 0, nfiles, cb, ud, 0, err, errcap);
}
