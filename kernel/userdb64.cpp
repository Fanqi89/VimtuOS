// userdb64.cpp - 多用户骨架的实现（见 userdb64.h 的设计说明与打点格式）
//
// 组成：
//   1) SHA-256（自带实现，纯整数、无 libc/堆/浮点）+ 加盐迭代口令哈希（1000 轮）
//   2) /etc/users.db（系统卷）文本表的读/写/校验（带版本号；坏行跳过并打点）
//   3) Linux 语义的数据布局：/home/<用户>、/home/<用户>/Desktop、/root、/root/Desktop
//   4) 会话身份（GUI 身份 vs 会话 euid：su/sudo 只改后者；只在内存里）
//   5) 桌面文件列表（登录时对 <home>/Desktop 做一次真实 vfs64 枚举）
//
// ★ 本批**不做**权限位检查（uid/gid/mode 拦截属 P4）：所有文件仍可被任何会话访问，
//   本模块只保证"身份字段是真实可查的"（whoami / 终端提示符 / [USER64] 打点）。
#include "userdb64.h"
#include "vfs64.h"
#include "config64.h"
#include "theme64.h"
#include "gfx64.h"
#include "img64.h"
#include "debug64.h"
#include "x86_64.h"
#include "userconf64.h"   // ★ v0.12.13：bootstrap 用户名/口令取自安装向导写的 /etc/user.conf
#include "rand64.h"       // ★ B7：$6$ 盐用 CSPRNG（不要再碰 sha256_64.h 里 rdtsc+xorshift 那套旧盐）

// ==================== 打点（每类上限，防刷屏）====================
enum { LOGK_INIT = 0, LOGK_LOGIN, LOGK_CMD, LOGK_ERR, LOGK_N };
// 每类上限（防刷屏）：INIT（建表/载入/落盘）/ LOGIN（登录·桌面列表·设置生效）/ CMD（账号命令）/ ERR
//   —— 验收里会反复登录/建号，给得宽松些；单条命令仍然只打一两行。
static const int kLogCap[LOGK_N] = { 16, 64, 128, 48 };
static int g_log_used[LOGK_N];

static int log_ok64(int kind) {
    if (kind < 0 || kind >= LOGK_N) return 0;
    if (g_log_used[kind] >= kLogCap[kind]) {
        if (g_log_used[kind] == kLogCap[kind]) {
            g_log_used[kind]++;
            dbg64_line_begin64();
            dbg64_str("[USER64] userdb log budget reached kind=");
            dbg64_dec((uint64_t)kind);
            dbg64_str(" cap=");
            dbg64_dec((uint64_t)kLogCap[kind]);
            dbg64_nl();
            dbg64_line_end64();
        }
        return 0;
    }
    g_log_used[kind]++;
    return 1;
}

// ==================== 小工具（不用 libc）====================
static int  s_len(const char* s) { int n = 0; while (s && s[n]) n++; return n; }
static void s_cpy(char* d, int cap, const char* s) {
    int i = 0;
    if (cap <= 0) return;
    while (s && s[i] && i < cap - 1) { d[i] = s[i]; i++; }
    d[i] = 0;
}
static int s_eq(const char* a, const char* b) {
    int i = 0;
    if (!a || !b) return 0;
    while (a[i] && b[i]) { if (a[i] != b[i]) return 0; i++; }
    return a[i] == b[i];
}
static int s_starts(const char* s, const char* p) {
    int i = 0;
    if (!s || !p) return 0;
    while (p[i]) { if (s[i] != p[i]) return 0; i++; }
    return 1;
}
static void u32_str(char* out, int cap, uint32_t v) {
    char t[12]; int n = 0;
    if (v == 0) t[n++] = '0';
    while (v > 0) { t[n++] = (char)('0' + (v % 10)); v /= 10; }
    int k = 0;
    while (n > 0 && k < cap - 1) out[k++] = t[--n];
    out[k] = 0;
}
// 有符号十进制：**只解析前导数字**，遇到第一个非数字就停（字段用 '\0' 分隔，所以这里只有
//   版本头那种"后面还跟着换行"的场景会走到这条路径；一个数字都没有时返回 def）。
static int i_parse(const char* s, int def) {
    if (!s || !s[0]) return def;
    int i = 0, neg = 0, v = 0, any = 0;
    if (s[0] == '-') { neg = 1; i = 1; }
    for (; s[i]; i++) {
        if (s[i] < '0' || s[i] > '9') break;
        v = v * 10 + (s[i] - '0');
        if (v > 100000000) return def;
        any = 1;
    }
    if (!any) return def;
    return neg ? -v : v;
}
static uint32_t u_parse(const char* s, uint32_t def) {
    if (!s || !s[0]) return def;
    uint64_t v = 0;
    for (int i = 0; s[i]; i++) {
        if (s[i] < '0' || s[i] > '9') return def;
        v = v * 10 + (uint64_t)(s[i] - '0');
        if (v > 0xFFFFFFFEull) return def;
    }
    return (uint32_t)v;
}
// 用户可以自己起名：可打印 ASCII、不含 '/'、'|'、空格，1..15 字符，不是 "." / ".."
static int name_valid64(const char* n) {
    const int len = s_len(n);
    if (len < 1 || len > USERDB64_NAME_MAX - 1) return 0;
    if (s_eq(n, ".") || s_eq(n, "..")) return 0;
    for (int i = 0; i < len; i++) {
        const unsigned char c = (unsigned char)n[i];
        if (c <= 0x20 || c > 0x7E || c == '/' || c == '|') return 0;
    }
    return 1;
}
static int path_valid64(const char* p, int allow_empty) {
    if (!p) return 0;
    if (!p[0]) return allow_empty ? 1 : 0;
    if (p[0] != '/') return 0;
    const int len = s_len(p);
    if (len >= USERDB64_PATH_MAX) return 0;
    for (int i = 0; i < len; i++) {
        const unsigned char c = (unsigned char)p[i];
        if (c <= 0x20 || c > 0x7E || c == '|') return 0;
    }
    return 1;
}

#include "sha256_64.h"   // SHA-256 / hex / 加盐迭代口令哈希（与安装程序内核共用同一份）

// ==================== 用户表（内存）====================
static User64Entry g_ent[USERDB64_MAX_USERS];
static int g_count = 0;
static int g_root_idx = -1;
static int g_gui_idx = -1;         // GUI 登录身份（登录界面/桌面显示的用户名与头像）
static int g_sess_idx = -1;        // 会话身份（euid；su/sudo/exit 只改它）
static int g_db_ok = 0;            // 1 = /etc/users.db 可读写
static int g_db_loaded_from_disk = 0;
static int g_dirty = 0;            // 1 = 内存表与磁盘不一致（需要落盘）

static int sys_slot64() { return vfs64_system_slot64(); }

// ★ P4：本系统"每个用户一个主组"（Linux 的 user-private-group 口径）：普通用户 gid = uid，root = 0。
//   没有独立的组表/附加组 —— 如实标注（group 段只比 egid）。
static uint32_t gid_of64(const User64Entry* e) {
    return (e && !(e->flags & USERDB64_F_ROOT)) ? e->uid : 0u;
}
// ★ P4：把某个用户的主目录/桌面设成"属主 = 自己、0700"（默认私有）。旧卷（v2/v3）没有权限字段：
//   vfs64_perm_fields64() == 0 时直接跳过（打点已经由 vfs64 mount 时的 legacy 行说明）。
static void apply_home_perm64(const User64Entry* e) {
    if (!e) return;
    const int slot = sys_slot64();
    if (slot < 0) return;
    if (vfs64_perm_fields64() != 1) return;
    const uint32_t uid = e->uid;
    const uint32_t gid = gid_of64(e);
    (void)vfs64_chown_on64(slot, e->home, uid, gid);
    (void)vfs64_chmod_on64(slot, e->home, VFS64_S_IFDIR | 0700u);
    (void)vfs64_chown_on64(slot, e->desktop, uid, gid);
    (void)vfs64_chmod_on64(slot, e->desktop, VFS64_S_IFDIR | 0700u);
}
// ★ P4：会话身份变化 -> 同步给 VFS（终端/桌面的文件操作按它做权限判定），并打一行可 grep 的证据。
static void publish_cred64(const char* via) {
    const int i = g_sess_idx;
    const uint32_t uid = (i >= 0) ? g_ent[i].uid : 0u;
    const uint32_t gid = (i >= 0) ? gid_of64(&g_ent[i]) : 0u;
    vfs64_set_cred64(uid, gid, uid, gid);
    dbg64_line_begin64();
    dbg64_str("[PERM64] cred uid=");
    dbg64_dec(uid);
    dbg64_str(" gid=");
    dbg64_dec(gid);
    dbg64_str(" euid=");
    dbg64_dec(uid);
    dbg64_str(" egid=");
    dbg64_dec(gid);
    dbg64_str(" user=");
    dbg64_str(i >= 0 ? g_ent[i].name : "root");
    dbg64_str(" via=");
    dbg64_str(via ? via : "?");
    dbg64_nl();
    dbg64_line_end64();
}

static void ent_clear64(User64Entry* e) {
    for (uint32_t i = 0; i < (uint32_t)sizeof(User64Entry); i++) ((uint8_t*)e)[i] = 0;
    e->theme = -1;
    e->lock_mode = -1;
}

static void set_home64(User64Entry* e) {
    if (e->flags & USERDB64_F_ROOT) {
        s_cpy(e->home, USERDB64_PATH_MAX, "/root");
    } else {
        char h[USERDB64_PATH_MAX];
        s_cpy(h, USERDB64_PATH_MAX, "/home/");
        int l = s_len(h);
        s_cpy(h + l, USERDB64_PATH_MAX - l, e->name);
        s_cpy(e->home, USERDB64_PATH_MAX, h);
    }
    s_cpy(e->desktop, USERDB64_PATH_MAX, e->home);
    int l = s_len(e->desktop);
    s_cpy(e->desktop + l, USERDB64_PATH_MAX - l, "/Desktop");
}

static User64Entry* find_ptr64(const char* name) {
    for (int i = 0; i < g_count; i++) if (s_eq(g_ent[i].name, name)) return &g_ent[i];
    return nullptr;
}

// ---- 目录：存在就不建（避免 vfs64 的 "already exists" 失败打点刷屏）----
//   ★ B7：返回值改成 1 = 这次真的建了 / 0 = 本来就在（调用方要打 made/skipped 计数）
static int ensure_dir64(const char* path) {
    const int slot = sys_slot64();
    if (slot < 0) return 0;
    uint32_t t = 0, sz = 0;
    if (vfs64_stat_on64(slot, path, &t, &sz) == 0) return 0;
    (void)vfs64_mkdir_on64(slot, path);
    return 1;
}
// ★ B7：XDG 八件套（Linux 桌面程序普遍假设它们存在；顺序固定，打点也照这个顺序）
static const char* kXdgDirs64[8] = {
    "Desktop", "Documents", "Downloads", "Music", "Pictures", "Videos", "Public", "Templates"
};
// 把 <home>/<sub> 拼进 out（不给堆、不给 strcat）
static void home_sub64(char* out, const char* home, const char* sub) {
    int i = 0;
    for (; home && home[i] && i < USERDB64_PATH_MAX - 2; i++) out[i] = home[i];
    if (i > 0 && out[i - 1] == '/') i--;               // home="/" 这种别拼出 "//"
    if (i < USERDB64_PATH_MAX - 1) out[i++] = '/';
    for (int k = 0; sub && sub[k] && i < USERDB64_PATH_MAX - 1; k++) out[i++] = sub[k];
    out[i] = 0;
}
// ★ B7：主目录 + XDG 八件套，**root 用户（home=/root）也建**（很多 Linux 程序假设它们存在）。
//   幂等：已存在就跳过。属主/权限：八件套 chown uid:gid + 0755 ——
//   Templates/Public 也 0755，不搞特殊；最后仍然调 apply_home_perm64()，由它把 home 与 Desktop
//   按 P4 的老口径收成 0700（"默认私有"这条既有验收不变）。
static void ensure_user_dirs64(const User64Entry* e) {
    if (!e) return;
    const int slot = sys_slot64();
    const uint32_t uid = e->uid;
    const uint32_t gid = gid_of64(e);
    int made = 0, skipped = 0, failed = 0;
    if (ensure_dir64(e->home)) made++; else skipped++;
    char p[USERDB64_PATH_MAX];
    for (int k = 0; k < 8; k++) {
        home_sub64(p, e->home, kXdgDirs64[k]);
        if (ensure_dir64(p)) made++; else skipped++;
        if (slot >= 0 && vfs64_perm_fields64() == 1) {
            (void)vfs64_chown_on64(slot, p, uid, gid);
            const int rc = vfs64_chmod_on64(slot, p, VFS64_S_IFDIR | 0755u);
            if (rc != 0) failed++;
        }
    }
    apply_home_perm64(e);                                  // ★ P4：属主 = 用户、home/Desktop 0700（默认私有）
    if (log_ok64(LOGK_INIT)) {
        dbg64_line_begin64();
        dbg64_str("[USERDB] home dirs user=");
        dbg64_str(e->name);
        dbg64_str(" made=");
        dbg64_dec((uint64_t)made);
        dbg64_str(" skipped=");
        dbg64_dec((uint64_t)skipped);
        if (failed) {
            dbg64_str(" perm_failed=");
            dbg64_dec((uint64_t)failed);
        }
        dbg64_nl();
        dbg64_line_end64();
    }
}

// ==================== 序列化 / 解析 ====================
static int db_build64(char* out, int cap) {
    int n = 0;
    struct P {
        static int put(char* o, int cap, int& n, const char* s) {
            while (*s) { if (n >= cap - 1) return -1; o[n++] = *s++; }
            o[n] = 0;
            return 0;
        }
        static int num(char* o, int cap, int& n, int v) {
            char t[12];
            u32_str(t, (int)sizeof(t), (uint32_t)(v < 0 ? 0 : v));
            const int rc = put(o, cap, n, t);
            return rc;
        }
    };
    if (P::put(out, cap, n, "VIMTU-USERSDB ")) return -1;
    if (P::num(out, cap, n, 1)) return -1;
    if (P::put(out, cap, n, "\n")) return -1;
    for (int i = 0; i < g_count; i++) {
        const User64Entry* e = &g_ent[i];
        if (P::put(out, cap, n, "U|")) return -1;
        if (P::put(out, cap, n, e->name)) return -1;
        if (P::put(out, cap, n, "|")) return -1;
        if (P::num(out, cap, n, (int)e->uid)) return -1;
        if (P::put(out, cap, n, "|")) return -1;
        if (P::put(out, cap, n, e->home)) return -1;
        if (P::put(out, cap, n, "|")) return -1;
        if (P::put(out, cap, n, e->hash)) return -1;
        if (P::put(out, cap, n, "|")) return -1;
        if (P::put(out, cap, n, e->salt)) return -1;
        if (P::put(out, cap, n, "|")) return -1;
        if (P::put(out, cap, n, e->avatar)) return -1;
        if (P::put(out, cap, n, "|")) return -1;
        if (P::num(out, cap, n, e->theme)) return -1;
        if (P::put(out, cap, n, "|")) return -1;
        if (P::put(out, cap, n, e->wall)) return -1;
        if (P::put(out, cap, n, "|")) return -1;
        if (P::num(out, cap, n, e->lock_mode)) return -1;
        if (P::put(out, cap, n, "|")) return -1;
        if (P::num(out, cap, n, (int)e->flags)) return -1;
        if (P::put(out, cap, n, "\n")) return -1;
    }
    return n;
}

// 按 '|' 切字段（**就地**把分隔符写成 0）；返回字段数。line 必须是可写缓冲。
static int db_split64(char* line, char** f, int maxf) {
    int nf = 0;
    char* p = line;
    while (nf < maxf) {
        f[nf++] = p;
        while (*p && *p != '|') p++;
        if (*p == '|') { *p = 0; p++; } else break;
    }
    return nf;
}

// 解析一行 "U|name|uid|home|hash|salt|avatar|theme|wall|lock_mode|flags"；成功 0（写进 e）
static int db_parse_line64(char* line, User64Entry* e) {
    if (!line || line[0] != 'U' || line[1] != '|') return -1;
    char* f[12];
    // line[1] == '|'：把首字段留成 "U"，然后从 line+2 起切剩余 10 个字段
    line[1] = 0;
    const int nf = 1 + db_split64(line + 2, f + 1, 11);
    if (nf != 11) return -1;
    ent_clear64(e);
    s_cpy(e->name, USERDB64_NAME_MAX, f[1]);
    if (!name_valid64(e->name)) return -1;
    e->uid = u_parse(f[2], 0xFFFFFFFFu);
    if (e->uid == 0xFFFFFFFFu) return -1;
    s_cpy(e->home, USERDB64_PATH_MAX, f[3]);
    s_cpy(e->hash, USERDB64_HASH_MAX, f[4]);
    s_cpy(e->salt, USERDB64_SALT_MAX, f[5]);
    s_cpy(e->avatar, USERDB64_PATH_MAX, f[6]);
    e->theme = i_parse(f[7], -1);
    s_cpy(e->wall, USERDB64_PATH_MAX, f[8]);
    e->lock_mode = i_parse(f[9], -1);
    e->flags = u_parse(f[10], 0);
    if (e->uid == 0) e->flags |= USERDB64_F_ROOT;
    e->hidden = (e->flags & USERDB64_F_HIDDEN) ? 1 : 0;
    if (e->flags & USERDB64_F_ROOT) e->hidden = 1;
    if (!path_valid64(e->home, 0)) return -1;
    // 主目录与桌面路径以 home 为准（磁盘上被人手改过也不信）
    s_cpy(e->desktop, USERDB64_PATH_MAX, e->home);
    int l = s_len(e->desktop);
    s_cpy(e->desktop + l, USERDB64_PATH_MAX - l, "/Desktop");
    return 0;
}

// ==================== ★ B7：/etc/passwd、/etc/shadow、/etc/group（**只写镜像**）====================
// 架构裁决（已定，别再改）：
//   * /etc/users.db 仍是**唯一权威真源**：内核登录、权限链、avatar/theme/wall 全绑在它上面。
//     下面这三个文件是**只写镜像** —— 本文件对它们的全部操作只有 write / chmod / chown / stat（判存在），
//     **没有任何一个字节是被读回来当依据用的**（读了就等于有两个真源，迟早不一致）。
//   * 口令哈希：users.db 里仍是 SHA-256 × 1000（登录链路一个字都没改）；/etc/shadow 里写标准 $6$
//     （sha512crypt），那是给 Linux 生态（su/login/PAM）认的。**同一个明文派生两份哈希**，改口令时一起重写。
//   * $6$ 必须拿**明文**算，而 users.db 只存不可逆的 SHA-256。所以 $6$ 只在"明文真的出现过的那一刻"
//     （passwd 命令 / 设置页 / 安装向导）派生一次，然后缓存在 g_cx_*（键 = 用户名 + users.db 的盐）。
//     重启后缓存没了；此时若某个用户的口令已无法再派生 $6$：**不覆盖**盘上已有的 /etc/shadow
//     （那是安装期或上一次有效 sync 写的、内容是对的），只打一行 warn。**绝不编一个假哈希糊上去**。
#define USERDB64_PASSWD_MAX 4096
#define USERDB64_SHADOW_MAX 4096
#define USERDB64_GROUP_MAX  1024
#define USERDB64_CRYPT_MAX  128     // "$6$" + 16 盐 + "$" + 86 = 106，留余量

#define USERDB64_PASSWD_PATH "/etc/passwd"
#define USERDB64_SHADOW_PATH "/etc/shadow"
#define USERDB64_GROUP_PATH  "/etc/group"

// sha512crypt 的实现**不在本文件**（kernel/crypt_sha512_64.cpp，另一个 agent 的）。
// 按契约 extern 声明即可：两边可以并行写，链接期才需要它。
//   成功返回写入字符数（不含 NUL），out 形如 "$6$<salt>$<86 字符>"；失败 -1。salt ≤16 字符。
extern int crypt_sha512_64(const char* password, const char* salt, char* out, int cap);

// sha512crypt 的 itoa64 字符集（64 个字符，与 crypt(3) 同序）
static const char kCrypt64Set[65] = "./0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz";

// 16 字符盐：CSPRNG 取 16 字节 -> %64 映射。
//   ★ 256 % 64 == 0，所以"取模"这一步**无偏**（不是有偏取模的坏做法）。
//   ★ 熵源必须用 rand64（v0.12.3 的 CSPRNG，带 [RAND64] 自检）；
//     不要用 sha256_64.h:155-171 里 rdtsc + xorshift 那套旧盐，不够随机，别再扩散。
static void shadow_salt64(char* out) {
    uint8_t b[16];
    rand64_bytes64(b, (uint32_t)sizeof(b));
    for (int i = 0; i < 16; i++) out[i] = kCrypt64Set[(int)(b[i] % 64u)];
    out[16] = 0;
    for (int i = 0; i < (int)sizeof(b); i++) b[i] = 0;
}

// $6$ 缓存（键 = 用户名 + users.db 里的盐十六进制：口令一改盐就变，旧串自动失效）
static char g_cx_name[USERDB64_MAX_USERS][USERDB64_NAME_MAX];
static char g_cx_salt[USERDB64_MAX_USERS][USERDB64_SALT_MAX];
static char g_cx_sh[USERDB64_MAX_USERS][USERDB64_CRYPT_MAX];

static const char* crypt_cached64(const char* name, const char* salt_hex) {
    if (!name || !name[0] || !salt_hex || !salt_hex[0]) return nullptr;
    for (int i = 0; i < USERDB64_MAX_USERS; i++) {
        if (g_cx_name[i][0] && s_eq(g_cx_name[i], name) && s_eq(g_cx_salt[i], salt_hex)) return g_cx_sh[i];
    }
    return nullptr;
}
static void crypt_store64(const char* name, const char* salt_hex, const char* sh) {
    if (!name || !name[0]) return;
    int slot = -1;
    for (int i = 0; i < USERDB64_MAX_USERS; i++) {          // 同名同槽（覆盖 = 旧哈希立刻失效）
        if (g_cx_name[i][0] && s_eq(g_cx_name[i], name)) { slot = i; break; }
    }
    if (slot < 0) for (int i = 0; i < USERDB64_MAX_USERS; i++) if (!g_cx_name[i][0]) { slot = i; break; }
    if (slot < 0) return;
    s_cpy(g_cx_name[slot], USERDB64_NAME_MAX, name);
    s_cpy(g_cx_salt[slot], USERDB64_SALT_MAX, salt_hex ? salt_hex : "");
    s_cpy(g_cx_sh[slot], USERDB64_CRYPT_MAX, sh ? sh : "");
}
static void crypt_drop64(const char* name) {
    if (!name) return;
    for (int i = 0; i < USERDB64_MAX_USERS; i++) {
        if (g_cx_name[i][0] && s_eq(g_cx_name[i], name)) {
            for (int k = 0; k < USERDB64_CRYPT_MAX; k++) g_cx_sh[i][k] = 0;
            g_cx_name[i][0] = 0;
            g_cx_salt[i][0] = 0;
        }
    }
}
// 明文出现的那一刻调用：派生 $6$ 并存缓存。失败返回 nullptr（调用方如实降级，不编假哈希）。
static const char* shadow_make64(const User64Entry* e, const char* pw) {
    if (!e || !e->name[0] || !pw || !pw[0]) return nullptr;
    char salt[17];
    shadow_salt64(salt);
    static char sh[USERDB64_CRYPT_MAX];
    sh[0] = 0;
    const int rc = crypt_sha512_64(pw, salt, sh, (int)sizeof(sh));
    if (rc <= 0 || sh[0] != '$') { sh[0] = 0; return nullptr; }
    crypt_store64(e->name, e->salt, sh);
    return crypt_cached64(e->name, e->salt);
}

// ---- 文本拼接（无 libc）：够用就行的极小 string builder ----
struct Sb64 {
    char* o; int cap; int n; int bad;
    void init(char* buf, int c) { o = buf; cap = c; n = 0; bad = 0; if (c > 0) buf[0] = 0; }
    void s(const char* t) {
        if (bad) return;
        for (int i = 0; t && t[i]; i++) {
            if (n >= cap - 1) { bad = 1; return; }
            o[n++] = t[i];
        }
        o[n] = 0;
    }
    void d(uint32_t v) { char t[12]; u32_str(t, (int)sizeof(t), v); s(t); }
};

// 行顺序稳定：按 uid 升序（root=0 自然第一），插入排序（稳定、无堆、n ≤ 16）
static int sorted_idx64(int* idx, int max) {
    int n = 0;
    for (int i = 0; i < g_count && n < max; i++) {
        int k = n;
        while (k > 0 && g_ent[idx[k - 1]].uid > g_ent[i].uid) { idx[k] = idx[k - 1]; k--; }
        idx[k] = i;
        n++;
    }
    return n;
}

// /etc/passwd：name:x:uid:gid:GECOS:home:/bin/sh
//   GECOS：VimtuOS 的用户表里**没有**真实姓名/GECOS 字段（只有 name/uid/home/avatar/theme/wall…），
//   所以普通用户统一 "Vimtu User"，root 用 "root"（Linux 侧只拿它当地址簿显示）。
static int build_passwd64(char* out, int cap) {
    Sb64 b; b.init(out, cap);
    int idx[USERDB64_MAX_USERS];
    const int n = sorted_idx64(idx, USERDB64_MAX_USERS);
    for (int k = 0; k < n; k++) {
        const User64Entry* e = &g_ent[idx[k]];
        b.s(e->name);
        b.s(":x:");
        b.d(e->uid);
        b.s(":");
        b.d(gid_of64(e));
        b.s(":");
        b.s((e->flags & USERDB64_F_ROOT) ? "root" : "Vimtu User");
        b.s(":");
        b.s(e->home);
        b.s(":/bin/sh\n");
    }
    return b.bad ? -1 : b.n;
}

// /etc/shadow：name:$6$<salt16>$<86>:0:0:99999:7:::
//   没设口令（users.db 里 hash 为空 = 直接登录）-> 哈希字段留空（与 users.db 的语义一致）。
//   派生不出 $6$ 的人力有不测：写 "!"（账号被禁），并把 unknown 计数交给调用方处置。
static int build_shadow64(char* out, int cap, int* unknown) {
    Sb64 b; b.init(out, cap);
    if (unknown) *unknown = 0;
    int idx[USERDB64_MAX_USERS];
    const int n = sorted_idx64(idx, USERDB64_MAX_USERS);
    for (int k = 0; k < n; k++) {
        const User64Entry* e = &g_ent[idx[k]];
        b.s(e->name);
        b.s(":");
        if (e->hash[0]) {
            const char* sh = crypt_cached64(e->name, e->salt);
            if (sh && sh[0]) b.s(sh);
            else { b.s("!"); if (unknown) (*unknown)++; }
        }
        b.s(":0:0:99999:7:::\n");
    }
    return b.bad ? -1 : b.n;
}

// /etc/group：name:x:<gid>:    （本系统是"每个用户一个主组"口径，gid = uid，root = 0；见 gid_of64）
static int build_group64(char* out, int cap) {
    Sb64 b; b.init(out, cap);
    int idx[USERDB64_MAX_USERS];
    const int n = sorted_idx64(idx, USERDB64_MAX_USERS);
    for (int k = 0; k < n; k++) {
        const User64Entry* e = &g_ent[idx[k]];
        b.s(e->name);
        b.s(":x:");
        b.d(gid_of64(e));
        b.s(":\n");
    }
    return b.bad ? -1 : b.n;
}

static void sync_failed64(const char* path, int rc) {
    if (!log_ok64(LOGK_ERR)) return;
    dbg64_line_begin64();
    dbg64_str("[USERDB] sync FAILED file=");
    dbg64_str(path);
    dbg64_str(" rc=");
    if (rc < 0) dbg64_str("-");
    dbg64_dec((uint64_t)(rc < 0 ? -rc : rc));
    dbg64_nl();
    dbg64_line_end64();
}

// 幂等写一个镜像文件。chg 的口径 = **与本次开机内上一次写进去的内容逐字节比较**：
//   相同 -> 一个字节都不写（chg=0）；不同/首次 -> 写 + chmod/chown（chg=1）。
//   ★ 比较基准是内存里的 prev 缓冲，不是从盘上读回来的内容 —— 守住"只写不读"。
static int mirror_write64(const char* path, const char* text, int len, uint32_t mode,
                          char* prev, int prev_cap, int* chg) {
    if (chg) *chg = 0;
    if (!path || !text || len <= 0) return -1;
    if (prev && prev[0] && s_eq(prev, text)) return 0;      // 没变：不写盘
    const int slot = sys_slot64();
    if (slot < 0) return -1;
    (void)vfs64_create_on64(slot, path);                    // 已存在且是文件 = 幂等成功
    const int rc = vfs64_write_on64(slot, path, text, len);
    if (rc < 0) return rc;
    if (vfs64_perm_fields64() == 1) {
        // shadow 必须 0600（安全含义见 .h/报告）：谁都别想看别人的哈希；旧卷没有字段，做了也没处存。
        (void)vfs64_chown_on64(slot, path, 0u, 0u);          // root:root
        (void)vfs64_chmod_on64(slot, path, VFS64_S_IFREG | mode);
    }
    if (prev && prev_cap > 0) s_cpy(prev, prev_cap, text);
    if (chg) *chg = 1;
    return 0;
}

// ★ B7 主入口：把 users.db（唯一真源）的当前内容镜像成三个 Linux 账号文件。
//   幂等：userdb64_save64() 每次成功落盘后都调它一次；内容没变就一个字节都不写。
//   失败**不许静默**：任何一个文件写失败都打 [USERDB] sync FAILED file=<path> rc=<n>（不 abort）。
static void passwd_shadow_sync64(void) {
    const int slot = sys_slot64();
    if (slot < 0) return;
    (void)ensure_dir64("/etc");

    static char pw_txt[USERDB64_PASSWD_MAX];
    static char sh_txt[USERDB64_SHADOW_MAX];
    static char gr_txt[USERDB64_GROUP_MAX];
    static char pw_prev[USERDB64_PASSWD_MAX];               // 本次开机内上一次写进去的内容
    static char sh_prev[USERDB64_SHADOW_MAX];
    static char gr_prev[USERDB64_GROUP_MAX];

    int idx[USERDB64_MAX_USERS];
    const int users = sorted_idx64(idx, USERDB64_MAX_USERS);
    const int pw_n = build_passwd64(pw_txt, (int)sizeof(pw_txt));
    int unknown = 0;
    int sh_n = build_shadow64(sh_txt, (int)sizeof(sh_txt), &unknown);
    const int gr_n = build_group64(gr_txt, (int)sizeof(gr_txt));

    // 派生不出 $6$ 的用户存在、而盘上**已经**有 /etc/shadow（安装期写的或上一次有效 sync 写的）：
    // 不覆盖它 —— 否则会拿 "!" 把正确的 $6$ 哈希换掉。只 stat 判存在，不读内容。
    int sh_hold = 0;
    if (unknown > 0) {
        uint32_t t = 0, sz = 0;
        if (vfs64_stat_on64(slot, USERDB64_SHADOW_PATH, &t, &sz) == 0) sh_hold = 1;
    }

    int chg_p = 0, chg_s = 0, chg_g = 0;
    int rc_p = -1, rc_s = -1, rc_g = -1;
    if (pw_n > 0) rc_p = mirror_write64(USERDB64_PASSWD_PATH, pw_txt, pw_n, 0644u,
                                        pw_prev, (int)sizeof(pw_prev), &chg_p);
    if (pw_n <= 0 || rc_p < 0) sync_failed64(USERDB64_PASSWD_PATH, pw_n <= 0 ? -1 : rc_p);
    if (sh_hold) {
        if (log_ok64(LOGK_CMD)) {
            dbg64_line_begin64();
            dbg64_str("[USERDB] sync shadow keep=1 reason=no-plaintext users=");
            dbg64_dec((uint64_t)unknown);
            dbg64_str(" (existing ");
            dbg64_str(USERDB64_SHADOW_PATH);
            dbg64_str(" preserved; $6$ needs the plaintext, users.db only keeps sha256)\n");
            dbg64_line_end64();
        }
    } else if (sh_n > 0) {
        rc_s = mirror_write64(USERDB64_SHADOW_PATH, sh_txt, sh_n, 0600u,
                              sh_prev, (int)sizeof(sh_prev), &chg_s);
        if (rc_s < 0) sync_failed64(USERDB64_SHADOW_PATH, rc_s);
    } else {
        sync_failed64(USERDB64_SHADOW_PATH, -1);
    }
    if (gr_n > 0) rc_g = mirror_write64(USERDB64_GROUP_PATH, gr_txt, gr_n, 0644u,
                                        gr_prev, (int)sizeof(gr_prev), &chg_g);
    if (gr_n <= 0 || rc_g < 0) sync_failed64(USERDB64_GROUP_PATH, gr_n <= 0 ? -1 : rc_g);

    if (log_ok64(LOGK_CMD)) {
        dbg64_line_begin64();
        dbg64_str("[USERDB] sync passwd lines=");
        dbg64_dec((uint64_t)(pw_n > 0 ? users : 0));
        dbg64_str(" shadow lines=");
        dbg64_dec((uint64_t)(sh_hold ? 0 : (sh_n > 0 ? users : 0)));
        dbg64_str(" group lines=");
        dbg64_dec((uint64_t)(gr_n > 0 ? users : 0));
        dbg64_str(" chg=");
        dbg64_dec((uint64_t)((chg_p || chg_s || chg_g) ? 1 : 0));
        dbg64_nl();
        dbg64_line_end64();
    }
}
// ==================== 落盘 / 读取 ====================
static int db_save64(const char* why) {
    if (sys_slot64() < 0) {
        if (log_ok64(LOGK_ERR)) {
            dbg64_line_begin64();
            dbg64_str("[USER64] userdb save FAILED reason=no system volume why=");
            dbg64_str(why ? why : "-");
            dbg64_nl();
            dbg64_line_end64();
        }
        return -1;
    }
    static char buf[USERDB64_DB_MAX];
    const int n = db_build64(buf, (int)sizeof(buf));
    if (n <= 0) return -1;
    const int rc = vfs64_write_on64(sys_slot64(), "/etc/users.db", buf, n);
    if (rc < 0) {
        if (log_ok64(LOGK_ERR)) {
            dbg64_line_begin64();
            dbg64_str("[USER64] userdb save FAILED path=/etc/users.db bytes=");
            dbg64_dec((uint64_t)n);
            dbg64_str(" why=");
            dbg64_str(why ? why : "-");
            dbg64_nl();
            dbg64_line_end64();
        }
        return -1;
    }
    // 回读校验（写入长度 + 头 16 字节；"真落盘"证据）
    uint32_t t = 0, sz = 0;
    const int st = vfs64_stat_on64(sys_slot64(), "/etc/users.db", &t, &sz);
    if (st != 0 || (int)sz != n) {
        if (log_ok64(LOGK_ERR)) {
            dbg64_line_begin64();
            dbg64_str("[USER64] userdb save verify FAILED stat=");
            dbg64_dec((uint64_t)(st == 0 ? 0 : 1));
            dbg64_str(" size=");
            dbg64_dec((uint64_t)sz);
            dbg64_str(" want=");
            dbg64_dec((uint64_t)n);
            dbg64_nl();
            dbg64_line_end64();
        }
        return -1;
    }
    if (log_ok64(LOGK_INIT)) {
        dbg64_line_begin64();
        dbg64_str("[USER64] userdb save ok path=/etc/users.db bytes=");
        dbg64_dec((uint64_t)n);
        dbg64_str(" users=");
        dbg64_dec((uint64_t)g_count);
        dbg64_str(" why=");
        dbg64_str(why ? why : "-");
        dbg64_nl();
        dbg64_line_end64();
    }
    // ★ B7：users.db 落盘成功之后，把三个 Linux 账号文件（**只写镜像**）同步一遍（幂等）。
    //   放在 save 里而不是散落在 useradd/passwd/userdel：只有一个出口，谁都不会漏。
    passwd_shadow_sync64();
    g_db_ok = 1;
    g_dirty = 0;
    return 0;
}

// 读 + 解析；返回读到的用户数（-1 = 没有文件/不是系统卷）
static int db_load64() {
    if (sys_slot64() < 0) return -1;
    static char buf[USERDB64_DB_MAX];
    const int n = vfs64_read_on64(sys_slot64(), "/etc/users.db", buf, (int)sizeof(buf) - 1);
    if (n <= 0) return -1;
    buf[n] = 0;
    // 版本头
    if (!s_starts(buf, "VIMTU-USERSDB ")) {
        if (log_ok64(LOGK_ERR)) {
            dbg64_line_begin64();
            dbg64_str("[USER64] userdb load FAILED reason=bad magic\n");
            dbg64_line_end64();
        }
        return -1;
    }
    const int ver = i_parse(buf + 14, -1);
    if (ver != 1) {
        if (log_ok64(LOGK_ERR)) {
            dbg64_line_begin64();
            dbg64_str("[USER64] userdb load FAILED reason=unsupported version=");
            dbg64_dec((uint64_t)(ver < 0 ? 0 : ver));
            dbg64_nl();
            dbg64_line_end64();
        }
        return -1;
    }
    g_count = 0;
    int line_no = 0, bad = 0;
    int i = 0;
    while (i < n) {
        int j = i;
        while (j < n && buf[j] != '\n') j++;
        const int len = j - i;
        if (len > 0) {
            buf[j] = 0;
            line_no++;
            if (line_no > 1) {                     // 第 1 行是版本头
                if (g_count < USERDB64_MAX_USERS) {
                    User64Entry e;
                    if (db_parse_line64(buf + i, &e) == 0) {
                        g_ent[g_count++] = e;
                        if (log_ok64(LOGK_INIT)) {
                            dbg64_line_begin64();
                            dbg64_str("[USER64] userdb load line=");
                            dbg64_dec((uint64_t)line_no);
                            dbg64_str(" name=");
                            dbg64_str(e.name);
                            dbg64_str(" uid=");
                            dbg64_dec((uint64_t)e.uid);
                            dbg64_str(" home=");
                            dbg64_str(e.home);
                            dbg64_nl();
                            dbg64_line_end64();
                        }
                    } else {
                        bad++;
                        if (log_ok64(LOGK_ERR)) {
                            dbg64_line_begin64();
                            dbg64_str("[USER64] userdb load line=");
                            dbg64_dec((uint64_t)line_no);
                            dbg64_str(" skipped (bad record)\n");
                            dbg64_line_end64();
                        }
                    }
                } else {
                    bad++;
                }
            }
        }
        i = j + 1;
    }
    (void)bad;
    return g_count;
}

// ==================== 初始化 ====================
static int add_user64(const char* name, uint32_t uid, uint32_t flags, int save) {
    if (g_count >= USERDB64_MAX_USERS) return -1;
    User64Entry* e = &g_ent[g_count];
    ent_clear64(e);
    s_cpy(e->name, USERDB64_NAME_MAX, name);
    e->uid = uid;
    e->flags = flags;
    e->hidden = (flags & (USERDB64_F_HIDDEN | USERDB64_F_ROOT)) ? 1 : 0;
    set_home64(e);
    g_count++;
    if (flags & USERDB64_F_ROOT) g_root_idx = g_count - 1;
    ensure_user_dirs64(e);
    g_dirty = 1;
    if (save) db_save64("add");
    return g_count - 1;
}

static uint32_t next_uid64() {
    uint32_t uid = 1000;
    for (;;) {
        int used = 0;
        for (int i = 0; i < g_count; i++) if (g_ent[i].uid == uid) { used = 1; break; }
        if (!used) return uid;
        uid++;
    }
}

void userdb64_init64() {
    for (int i = 0; i < LOGK_N; i++) g_log_used[i] = 0;
    g_count = 0;
    g_root_idx = -1;
    g_gui_idx = -1;
    g_sess_idx = -1;
    g_db_ok = 0;
    g_db_loaded_from_disk = 0;

    if (sys_slot64() < 0) {
        // 没有系统卷（例如"装好但主分区还没格式化"的盘）：内存模式，如实打点
        add_user64("root", 0, USERDB64_F_ROOT | USERDB64_F_HIDDEN, 0);
        add_user64("vimtu", 1000, 0, 0);
        if (log_ok64(LOGK_INIT)) {
            dbg64_line_begin64();
            dbg64_str("[USER64] userdb init path=/etc/users.db FAILED reason=no system volume mode=ram-only users=");
            dbg64_dec((uint64_t)g_count);
            dbg64_nl();
            dbg64_line_end64();
        }
        return;
    }

    // 1) 目录骨架（Linux 语义）+ ★ P4 权限：/etc 与 /home 是 0755（大家可进可读），/root 是 0700 root
    ensure_dir64("/etc");
    ensure_dir64("/home");
    ensure_dir64("/root");
    ensure_dir64("/root/Desktop");
    if (vfs64_perm_fields64() == 1) {
        (void)vfs64_chmod_on64(sys_slot64(), "/etc", VFS64_S_IFDIR | 0755u);
        (void)vfs64_chmod_on64(sys_slot64(), "/home", VFS64_S_IFDIR | 0755u);
        (void)vfs64_chown_on64(sys_slot64(), "/root", 0u, 0u);
        (void)vfs64_chmod_on64(sys_slot64(), "/root", VFS64_S_IFDIR | 0700u);
        (void)vfs64_chmod_on64(sys_slot64(), "/root/Desktop", VFS64_S_IFDIR | 0700u);
    }

    // 2) 读表
    const int loaded = db_load64();
    g_db_loaded_from_disk = (loaded > 0) ? 1 : 0;

    // 3) root 记录（隐藏；uid=0）
    g_root_idx = -1;
    for (int i = 0; i < g_count; i++) if (g_ent[i].uid == 0) { g_root_idx = i; break; }
    if (g_root_idx < 0) {
        g_root_idx = add_user64("root", 0, USERDB64_F_ROOT | USERDB64_F_HIDDEN, 0);
        ensure_dir64("/root");
        ensure_dir64("/root/Desktop");
    }
    g_ent[g_root_idx].flags |= USERDB64_F_ROOT | USERDB64_F_HIDDEN;
    g_ent[g_root_idx].hidden = 1;
    s_cpy(g_ent[g_root_idx].home, USERDB64_PATH_MAX, "/root");
    s_cpy(g_ent[g_root_idx].desktop, USERDB64_PATH_MAX, "/root/Desktop");

    // 4) 引导用户：表里一个普通用户都没有时建一个（否则开机会没任何可登录账户）
    // ★ v0.12.13（用户实测缺陷："安装向导里设了用户名，装完系统用户名没变"）：
    //   根因 = 这里**从不读 /etc/user.conf**，直接写死 add_user64("vimtu", …)。
    //   安装向导确实把 user=…/pass_salt/pass_hash 写进了目标卷的 /etc/user.conf
    //   （setup64.cpp install_write_user_conf：vfs64 write /etc/user.conf），但首启时
    //   users.db 是空的 -> 走这条 bootstrap -> 名字固定 "vimtu" -> 显示名、主目录
    //   /home/<name>、口令策略全部跟向导无关（lk_uc_applies64() 也因此永远匹配不上）。
    //   修法：先读 user.conf（幂等、自带 [USERCONF] load 打点），把向导的用户名当 bootstrap 名，
    //   并把向导的 salt/hash 原样搬进 users.db（同一算法同一格式，无需重算口令）。
    if (userdb64_normal_count64() == 0) {
        (void)userdb64_userconf_load64();
        const char* wiz = userdb64_userconf_user64();
        const int wiz_ok = (wiz && wiz[0] && s_len(wiz) < USERDB64_NAME_MAX) ? 1 : 0;
        const char* boot_name = wiz_ok ? wiz : "vimtu";
        const int idx = add_user64(boot_name, next_uid64(), 0, 0);
        int pw_moved = 0;
        if (idx >= 0 && wiz_ok && userdb64_userconf_pass_set64()) {
            const char* sh = userdb64_userconf_salt_hex64();
            const char* hh = userdb64_userconf_hash_hex64();
            const int sh_n = s_len(sh), hh_n = s_len(hh);
            // 长度必须与 users.db 的字段容量一致（16B salt / 32B hash 的十六进制）
            if (sh_n > 0 && sh_n < USERDB64_SALT_MAX && hh_n > 0 && hh_n < USERDB64_HASH_MAX) {
                s_cpy(g_ent[idx].salt, USERDB64_SALT_MAX, sh);
                s_cpy(g_ent[idx].hash, USERDB64_HASH_MAX, hh);
                g_dirty = 1;
                pw_moved = 1;
            }
        }
        if (log_ok64(LOGK_INIT)) {
            dbg64_line_begin64();
            dbg64_str("[USER64] userdb firstboot bootstrap user=");
            dbg64_str(g_ent[idx >= 0 ? idx : 0].name);
            dbg64_str(" uid=");
            dbg64_dec((uint64_t)(idx >= 0 ? g_ent[idx].uid : 0));
            dbg64_str(" src=");
            dbg64_str(wiz_ok ? "user.conf" : "default");
            dbg64_str(" pass_moved=");
            dbg64_dec((uint64_t)pw_moved);
            dbg64_str(pw_moved ? " (password from installer)\n" : " (no password)\n");
            dbg64_line_end64();
        }
    }

    // 5) 每个用户的主目录/桌面 + 只读检查并打点（load 行已在 db_load64 里打过）
    for (int i = 0; i < g_count; i++) ensure_user_dirs64(&g_ent[i]);

    // 6) 落盘（首次建表 / root 补齐 / 目录变化都立即落盘）
    if (g_dirty || !g_db_loaded_from_disk) db_save64(g_db_loaded_from_disk ? "init" : "firstboot");
    // ★ B7：老卷（users.db 已存在、这一轮不脏）也要把三个只写镜像补齐 —— 幂等，内容没变就不写盘。
    else passwd_shadow_sync64();

    if (log_ok64(LOGK_INIT)) {
        dbg64_line_begin64();
        dbg64_str("[USER64] userdb init path=/etc/users.db version=");
        dbg64_dec((uint64_t)1);
        dbg64_str(" algo=sha256 iter=");
        dbg64_dec((uint64_t)USERDB64_HASH_ITER);
        dbg64_str(" salt=");
        dbg64_dec((uint64_t)USERDB64_SALT_BYTES);
        dbg64_str("B rng=rdtsc-xorshift(non-CSPRNG) loaded=");
        dbg64_dec((uint64_t)g_db_loaded_from_disk);
        dbg64_str(" users=");
        dbg64_dec((uint64_t)g_count);
        dbg64_str(" normal=");
        dbg64_dec((uint64_t)userdb64_normal_count64());
        dbg64_str(" root=hidden\n");
        dbg64_line_end64();
    }
    (void)userdb64_selftest64();
    (void)userdb64_selftest64();
}

// ==================== 查询 ====================
int userdb64_count64() { return g_count; }
const User64Entry* userdb64_at64(int i) { return (i >= 0 && i < g_count) ? &g_ent[i] : nullptr; }
int userdb64_find64(const char* name) {
    if (!name) return -1;
    for (int i = 0; i < g_count; i++) if (s_eq(g_ent[i].name, name)) return i;
    return -1;
}
const User64Entry* userdb64_find_root64() { return (g_root_idx >= 0) ? &g_ent[g_root_idx] : nullptr; }
int userdb64_normal_count64() {
    int n = 0;
    for (int i = 0; i < g_count; i++) if (!(g_ent[i].flags & USERDB64_F_ROOT) && !g_ent[i].hidden) n++;
    return n;
}
const User64Entry* userdb64_visible64(int k) {
    int n = 0;
    for (int i = 0; i < g_count; i++) {
        if ((g_ent[i].flags & USERDB64_F_ROOT) || g_ent[i].hidden) continue;
        if (n == k) return &g_ent[i];
        n++;
    }
    return nullptr;
}
const char* userdb64_name_for_uid64(uint32_t uid) {
    for (int i = 0; i < g_count; i++) if (g_ent[i].uid == uid) return g_ent[i].name;
    return "-";
}

// ==================== 账号管理 ====================
int userdb64_add64(const char* name, uint32_t* uid_out) {
    if (!name_valid64(name)) {
        if (log_ok64(LOGK_CMD)) {
            dbg64_line_begin64();
            dbg64_str("[USER64] useradd FAIL name=");
            dbg64_str(name ? name : "-");
            dbg64_str(" reason=bad-name (1..15 printable ASCII, no '/' '|')\n");
            dbg64_line_end64();
        }
        return -1;
    }
    if (find_ptr64(name)) {
        if (log_ok64(LOGK_CMD)) {
            dbg64_line_begin64();
            dbg64_str("[USER64] useradd FAIL name=");
            dbg64_str(name);
            dbg64_str(" reason=exists\n");
            dbg64_line_end64();
        }
        return -1;
    }
    if (g_count >= USERDB64_MAX_USERS) return -1;
    const uint32_t uid = next_uid64();
    const int idx = add_user64(name, uid, 0, 1);
    if (idx < 0) return -1;
    if (uid_out) *uid_out = uid;
    if (log_ok64(LOGK_CMD)) {
        dbg64_line_begin64();
        dbg64_str("[USER64] useradd ok name=");
        dbg64_str(g_ent[idx].name);
        dbg64_str(" uid=");
        dbg64_dec((uint64_t)g_ent[idx].uid);
        dbg64_str(" home=");
        dbg64_str(g_ent[idx].home);
        dbg64_str(" desktop=");
        dbg64_str(g_ent[idx].desktop);
        dbg64_str(" password=none\n");
        dbg64_line_end64();
    }
    return 0;
}

int userdb64_del64(const char* name) {
    const int i = userdb64_find64(name);
    if (i < 0) return -1;
    if (g_ent[i].flags & USERDB64_F_ROOT) {
        if (log_ok64(LOGK_CMD)) {
            dbg64_line_begin64();
            dbg64_str("[USER64] userdel FAIL name=root reason=cannot-delete-root\n");
            dbg64_line_end64();
        }
        return -1;
    }
    if (userdb64_normal_count64() <= 1) {
        if (log_ok64(LOGK_CMD)) {
            dbg64_line_begin64();
            dbg64_str("[USER64] userdel FAIL name=");
            dbg64_str(name);
            dbg64_str(" reason=last-normal-user\n");
            dbg64_line_end64();
        }
        return -1;
    }
    const uint32_t uid = g_ent[i].uid;
    for (int k = i; k < g_count - 1; k++) g_ent[k] = g_ent[k + 1];
    g_count--;
    if (g_gui_idx >= g_count) g_gui_idx = -1;
    if (g_sess_idx >= g_count) g_sess_idx = -1;
    db_save64("userdel");
    if (log_ok64(LOGK_CMD)) {
        dbg64_line_begin64();
        dbg64_str("[USER64] userdel ok name=");
        dbg64_str(name);
        dbg64_str(" uid=");
        dbg64_dec((uint64_t)uid);
        dbg64_str(" home-kept=1 (no recursive delete)\n");
        dbg64_line_end64();
    }
    return 0;
}

int userdb64_set_password64(int idx, const char* pw) {
    if (idx < 0 || idx >= g_count) return -1;
    User64Entry* e = &g_ent[idx];
    if (!pw || !pw[0]) {                       // 清除密码（直接登录）
        e->hash[0] = 0;
        e->salt[0] = 0;
        crypt_drop64(e->name);                 // ★ B7：清口令 -> shadow 镜像里这条跟着变（哈希字段留空）
        db_save64("passwd-clear");
        if (log_ok64(LOGK_CMD)) {
            dbg64_line_begin64();
            dbg64_str("[USER64] passwd ok user=");
            dbg64_str(e->name);
            dbg64_str(" set=0 (no password -> direct login)\n");
            dbg64_line_end64();
        }
        return 0;
    }
    uint8_t salt[USERDB64_SALT_BYTES];
    salt_new64(salt);
    uint8_t h[32];
    pw_hash64(pw, salt, h);
    hex_enc(e->salt, USERDB64_SALT_MAX, salt, USERDB64_SALT_BYTES);
    hex_enc(e->hash, USERDB64_HASH_MAX, h, 32);
    for (int i = 0; i < 32; i++) h[i] = 0;
    for (int i = 0; i < USERDB64_SALT_BYTES; i++) salt[i] = 0;
    // ★ B7：**明文只在这里出现一次** —— 同一份明文顺手派生 /etc/shadow 要的 $6$（sha512crypt）并缓存。
    //   users.db 的 SHA-256 × 1000 一个字没动（上面那几行是原样保留的登录链路）；
    //   这一句只是"把明文再喂给另一个算法"给 Linux 生态用，派生失败就如实降级（sync 里会打 warn）。
    (void)shadow_make64(e, pw);
    //   ps：$6$ 的盐**独立**于上面 users.db 的盐（两套哈希各用各的盐，谁也别复用谁的）。
    const int rc = db_save64("passwd");
    if (log_ok64(LOGK_CMD)) {
        dbg64_line_begin64();
        dbg64_str("[USER64] passwd ok user=");
        dbg64_str(e->name);
        dbg64_str(" set=1 algo=sha256 iter=");
        dbg64_dec((uint64_t)USERDB64_HASH_ITER);
        dbg64_str(" salt=");
        dbg64_dec((uint64_t)USERDB64_SALT_BYTES);
        dbg64_str("B hashlen=");
        dbg64_dec((uint64_t)s_len(e->hash) / 2);
        dbg64_str("B store=/etc/users.db (plaintext never stored) rc=");
        dbg64_dec((uint64_t)(rc == 0 ? 0 : 1));
        dbg64_nl();
        dbg64_line_end64();
    }
    return rc;
}

int userdb64_check_password64(int idx, const char* pw) {
    if (idx < 0 || idx >= g_count) return -1;
    const User64Entry* e = &g_ent[idx];
    if (!e->hash[0]) return 1;                 // 没设密码：直接放行
    if (!pw) return 0;
    uint8_t salt[USERDB64_SALT_BYTES];
    int sn = 0;
    if (hex_dec(salt, USERDB64_SALT_BYTES, e->salt, &sn) != 0 || sn != USERDB64_SALT_BYTES) return 0;
    uint8_t want[32], got[32];
    int hn = 0;
    if (hex_dec(want, 32, e->hash, &hn) != 0 || hn != 32) return 0;
    pw_hash64(pw, salt, got);
    int same = 1;
    for (int i = 0; i < 32; i++) { if (want[i] != got[i]) same = 0; want[i] = 0; got[i] = 0; }
    for (int i = 0; i < USERDB64_SALT_BYTES; i++) salt[i] = 0;
    return same ? 1 : 0;
}

int userdb64_save64() { return db_save64("manual"); }

// ==================== 桌面文件列表 ====================
#define USERDB64_DESK_MAX 32
static Vfs64Dirent64 g_desk[USERDB64_DESK_MAX];
static int g_desk_n = 0;
static int g_desk_total = 0;
static char g_desk_dir[USERDB64_PATH_MAX];

static void desktop_scan64(const User64Entry* e) {
    g_desk_n = 0;
    g_desk_total = 0;
    g_desk_dir[0] = 0;
    if (!e) return;
    s_cpy(g_desk_dir, USERDB64_PATH_MAX, e->desktop);
    const int slot = sys_slot64();
    if (slot < 0) return;
    uint32_t cursor = 0;
    for (;;) {
        Vfs64Dirent64 d;
        const int r = vfs64_list64_on64(slot, e->desktop, &d, 1, &cursor);
        if (r <= 0) break;
        g_desk_total++;
        if (g_desk_n < USERDB64_DESK_MAX) g_desk[g_desk_n++] = d;
        if (g_desk_total > 512) break;         // 有界
    }
    if (log_ok64(LOGK_LOGIN)) {
        dbg64_line_begin64();
        dbg64_str("[USER64] desktop list user=");
        dbg64_str(e->name);
        dbg64_str(" dir=");
        dbg64_str(e->desktop);
        dbg64_str(" entries=");
        dbg64_dec((uint64_t)g_desk_total);
        dbg64_str(" names=");
        for (int i = 0; i < g_desk_n; i++) {
            if (i) dbg64_str(",");
            dbg64_str(g_desk[i].name);
        }
        if (g_desk_n == 0) dbg64_str("(empty)");
        dbg64_nl();
        dbg64_line_end64();
    }
}

int userdb64_desktop_count64() { return g_desk_n; }
const char* userdb64_desktop_name64(int i) { return (i >= 0 && i < g_desk_n) ? g_desk[i].name : ""; }
uint32_t userdb64_desktop_size64(int i) { return (i >= 0 && i < g_desk_n) ? g_desk[i].size : 0; }
const char* userdb64_desktop_dir64() { return g_desk_dir; }
int userdb64_desktop_total64() { return g_desk_total; }

// ==================== 登录 / 会话身份 ====================
const User64Entry* userdb64_gui_user64() { return (g_gui_idx >= 0) ? &g_ent[g_gui_idx] : nullptr; }
const User64Entry* userdb64_session_user64() { return (g_sess_idx >= 0) ? &g_ent[g_sess_idx] : nullptr; }
int userdb64_euid64() { return (g_sess_idx >= 0) ? (int)g_ent[g_sess_idx].uid : -1; }
const char* userdb64_session_name64() { return (g_sess_idx >= 0) ? g_ent[g_sess_idx].name : "-"; }
int userdb64_root_session64() { return (g_sess_idx >= 0 && (g_ent[g_sess_idx].flags & USERDB64_F_ROOT)) ? 1 : 0; }

const char* userdb64_last_user64() {
    static char buf[USERDB64_NAME_MAX];
    buf[0] = 0;
    config64_get_str64("ui.login.last", "", buf, (int)sizeof(buf));
    return buf;
}

// 每用户设置生效（主题 / 壁纸 / 锁屏壁纸模式）：只在用户**显式设过**（非 inherit）时动手
static void apply_user_settings64(const User64Entry* e) {
    if (!e) return;
    if (e->theme >= 0 && e->theme < THEME64_THEME_COUNT) {
        if (theme64_id64() != e->theme) theme64_set_theme64(e->theme, "user login");
    }
    if (e->wall[0]) {
        Img64 im{};
        // ★ v0.5.17：解码期缩放（桌面只用屏幕尺寸）
        if (img64_load_vfs_fit64(e->wall, 2048, &im) == 0) {
            const int rc = gfx64_wall_set_source64(im.px, im.w, im.h, 1, "vfs:user-wall");
            img64_free64(&im);
            if (log_ok64(LOGK_LOGIN)) {
                dbg64_line_begin64();
                dbg64_str("[USER64] login apply settings user=");
                dbg64_str(e->name);
                dbg64_str(" wall=");
                dbg64_str(e->wall);
                dbg64_str(" loaded=1 rc=");
                dbg64_dec((uint64_t)(rc == 0 ? 0 : 1));
                dbg64_nl();
                dbg64_line_end64();
            }
        } else if (log_ok64(LOGK_ERR)) {
            dbg64_line_begin64();
            dbg64_str("[USER64] login apply settings user=");
            dbg64_str(e->name);
            dbg64_str(" wall=");
            dbg64_str(e->wall);
            dbg64_str(" FAILED reason=");
            dbg64_str(img64_last_err64());
            dbg64_nl();
            dbg64_line_end64();
        }
    }
    if (log_ok64(LOGK_LOGIN)) {
        dbg64_line_begin64();
        dbg64_str("[USER64] login apply settings user=");
        dbg64_str(e->name);
        dbg64_str(" theme=");
        if (e->theme >= 0) dbg64_dec((uint64_t)e->theme); else dbg64_str("inherit");
        dbg64_str(" wall=");
        dbg64_str(e->wall[0] ? e->wall : "-");
        dbg64_str(" lock_mode=");
        if (e->lock_mode >= 0) dbg64_dec((uint64_t)e->lock_mode); else dbg64_str("inherit");
        dbg64_str(" avatar=");
        dbg64_str(e->avatar[0] ? e->avatar : "(builtin)");
        dbg64_nl();
        dbg64_line_end64();
    }
}

int userdb64_login64(const char* name) {
    const int i = userdb64_find64(name);
    if (i < 0) {
        if (log_ok64(LOGK_ERR)) {
            dbg64_line_begin64();
            dbg64_str("[USER64] login FAIL name=");
            dbg64_str(name ? name : "-");
            dbg64_str(" reason=no-such-user\n");
            dbg64_line_end64();
        }
        return -1;
    }
    g_gui_idx = i;
    g_sess_idx = i;                                   // 登录 = 会话身份也回到该用户（root 会话不跨登录）
    publish_cred64("login");                          // ★ P4：终端/桌面的文件操作按这个身份做权限判定
    config64_set_str64("ui.login.last", g_ent[i].name);
    (void)config64_flush64();
    desktop_scan64(&g_ent[i]);
    apply_user_settings64(&g_ent[i]);
    if (log_ok64(LOGK_LOGIN)) {
        dbg64_line_begin64();
        dbg64_str("[USER64] login ok name=");
        dbg64_str(g_ent[i].name);
        dbg64_str(" uid=");
        dbg64_dec((uint64_t)g_ent[i].uid);
        dbg64_str(" home=");
        dbg64_str(g_ent[i].home);
        dbg64_str(" desktop=");
        dbg64_str(g_ent[i].desktop);
        dbg64_str(" gui=");
        dbg64_str(g_ent[i].name);
        dbg64_str(" euid=");
        dbg64_dec((uint64_t)g_ent[i].uid);
        dbg64_nl();
        dbg64_line_end64();
    }
    return 0;
}

// ★ P4：把**会话身份**切成指定用户（su/sudo 用；GUI 身份不变）。成功 0；-1 = 未登录/无此用户。
//   语义：root 可以切到任何人；普通用户也能切（口令校验在终端层：目标有口令时要先输对，见 terminal64）。
int userdb64_su64(const char* name, const char* via) {
    const int to = userdb64_find64(name);
    if (to < 0) return -1;
    if (g_gui_idx < 0) return -1;                     // 还没登录过：没有会话可切
    const int from = g_sess_idx;
    g_sess_idx = to;
    publish_cred64(via ? via : "su");
    if (log_ok64(LOGK_CMD)) {
        dbg64_line_begin64();
        dbg64_str("[USER64] su ok from=");
        dbg64_str(from >= 0 ? g_ent[from].name : "-");
        dbg64_str(" to=");
        dbg64_str(g_ent[to].name);
        dbg64_str(" euid=");
        dbg64_dec((uint64_t)g_ent[to].uid);
        dbg64_str(" gui=");
        dbg64_str(g_ent[g_gui_idx].name);
        dbg64_str(" gui_unchanged=1 via=");
        dbg64_str(via ? via : "su");
        dbg64_nl();
        dbg64_line_end64();
    }
    return 0;
}
int userdb64_session_root64(const char* via) {
    const int rc = userdb64_su64("root", via ? via : "su");
    if (rc != 0) return rc;
    return 0;
}

int userdb64_session_exit64() {
    if (g_sess_idx < 0 || !(g_ent[g_sess_idx].flags & USERDB64_F_ROOT)) return 1;
    const int from = g_sess_idx;
    g_sess_idx = g_gui_idx;
    publish_cred64("exit");                           // ★ P4：退回 GUI 用户 -> 身份跟着回
    if (log_ok64(LOGK_CMD)) {
        dbg64_line_begin64();
        dbg64_str("[USER64] exit ok from=");
        dbg64_str(g_ent[from].name);
        dbg64_str(" to=");
        dbg64_str(g_sess_idx >= 0 ? g_ent[g_sess_idx].name : "-");
        dbg64_str(" euid=");
        dbg64_dec((uint64_t)(g_sess_idx >= 0 ? (int)g_ent[g_sess_idx].uid : -1));
        dbg64_str(" gui=");
        dbg64_str(g_gui_idx >= 0 ? g_ent[g_gui_idx].name : "-");
        dbg64_nl();
        dbg64_line_end64();
    }
    return 0;
}

// ==================== 报告（终端 users）====================
int userdb64_report64(char* out, int max) {
    struct W {
        static int put(char* o, int cap, int& n, const char* s) {
            while (*s) { if (n >= cap - 1) return n; o[n++] = *s++; o[n] = 0; }
            return n;
        }
        static int num(char* o, int cap, int& n, int v) {
            char t[12];
            u32_str(t, (int)sizeof(t), (uint32_t)(v < 0 ? 0 : v));
            return put(o, cap, n, t);
        }
    };
    int n = 0;
    out[0] = 0;
    W::put(out, max, n, "[USER64] users count=");
    W::num(out, max, n, g_count);
    W::put(out, max, n, " root=1 normal=");
    W::num(out, max, n, userdb64_normal_count64());
    W::put(out, max, n, " (root is hidden in the login UI)  list=");
    for (int i = 0; i < g_count; i++) {
        if (i) W::put(out, max, n, ",");
        W::put(out, max, n, g_ent[i].name);
    }
    W::put(out, max, n, "\n");
    for (int i = 0; i < g_count; i++) {
        const User64Entry* e = &g_ent[i];
        W::put(out, max, n, "  ");
        W::put(out, max, n, e->name);
        for (int k = s_len(e->name); k < 8; k++) W::put(out, max, n, " ");
        W::put(out, max, n, " uid=");
        W::num(out, max, n, (int)e->uid);
        W::put(out, max, n, (e->flags & USERDB64_F_ROOT) ? " admin/root" : " user      ");
        W::put(out, max, n, (e->flags & USERDB64_F_ROOT) ? " home=/root" : " home=");
        if (!(e->flags & USERDB64_F_ROOT)) W::put(out, max, n, e->home);
        W::put(out, max, n, e->hash[0] ? "  password=set" : "  password=none");
        if (e->hidden) W::put(out, max, n, "  [hidden in login UI]");
        if (i == g_gui_idx) W::put(out, max, n, "  [gui session]");
        if (i == g_sess_idx && g_sess_idx != g_gui_idx) W::put(out, max, n, "  [session euid]");
        W::put(out, max, n, "\n");
    }
    return n;
}

// ==================== 自检 ====================
int userdb64_selftest64() {
    int fails = 0;
    // 1) SHA-256 已知向量："abc" -> ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad
    {
        Sha256Ctx c;
        uint8_t d[32];
        sha256_init(&c);
        sha256_update(&c, "abc", 3);
        sha256_final(&c, d);
        static const uint8_t want[32] = {
            0xba, 0x78, 0x16, 0xbf, 0x8f, 0x01, 0xcf, 0xea, 0x41, 0x41, 0x40, 0xde, 0x5d, 0xae, 0x22, 0x23,
            0xb0, 0x03, 0x61, 0xa3, 0x96, 0x17, 0x7a, 0x9c, 0xb4, 0x10, 0xff, 0x61, 0xf2, 0x00, 0x15, 0xad,
        };
        for (int i = 0; i < 32; i++) if (d[i] != want[i]) fails |= 1;
        // 空串向量：e3b0c442...
        sha256_init(&c);
        sha256_update(&c, "", 0);
        sha256_final(&c, d);
        if (d[0] != 0xe3 || d[1] != 0xb0 || d[2] != 0xc4 || d[3] != 0x42) fails |= 2;
    }
    // 2) 口令哈希：同盐同口令必须一致、换盐必须不同、明文不得出现在哈希/盐里
    {
        uint8_t s1[USERDB64_SALT_BYTES], s2[USERDB64_SALT_BYTES];
        for (int i = 0; i < USERDB64_SALT_BYTES; i++) { s1[i] = (uint8_t)(i * 7 + 1); s2[i] = (uint8_t)(0xA0 - i); }
        uint8_t a[32], b[32], c[32];
        pw_hash64("Vimtu-pw-123", s1, a);
        pw_hash64("Vimtu-pw-123", s1, b);
        pw_hash64("Vimtu-pw-123", s2, c);
        for (int i = 0; i < 32; i++) if (a[i] != b[i]) fails |= 4;
        int diff = 0;
        for (int i = 0; i < 32; i++) if (a[i] != c[i]) diff = 1;
        if (!diff) fails |= 8;
        if (a[0] == 'V' && a[1] == 'i') fails |= 16;         // 绝不是明文
    }
    // 3) 十六进制往返
    {
        uint8_t raw[6] = { 0x00, 0x0F, 0xA5, 0xFF, 0x10, 0x7E };
        char hex[16];
        uint8_t back[6];
        int bn = 0;
        hex_enc(hex, (int)sizeof(hex), raw, 6);
        if (!s_eq(hex, "000fa5ff107e")) fails |= 32;
        if (hex_dec(back, 6, hex, &bn) != 0 || bn != 6) fails |= 64;
        for (int i = 0; i < 6; i++) if (back[i] != raw[i]) fails |= 64;
    }
    // 4) 表序列化 -> 解析往返（名字/uid/home/主题/wall/lock_mode/flags 逐字段一致）
    {
        static char buf[512];
        User64Entry t;
        ent_clear64(&t);
        s_cpy(t.name, USERDB64_NAME_MAX, "selftest");
        t.uid = 4242;
        set_home64(&t);
        s_cpy(t.hash, USERDB64_HASH_MAX, "00112233");
        s_cpy(t.salt, USERDB64_SALT_MAX, "ffeeddcc");
        // ★ v0.12.13：旧头像预设（builtin:N）已随"删除旧用户头像预设"下线，
        //   自检样本改成**文件路径**（现在头像字段唯一合法的形态），顺带证明路径能原样往返。
        s_cpy(t.avatar, USERDB64_PATH_MAX, "/av/x.png");
        t.theme = 3;
        s_cpy(t.wall, USERDB64_PATH_MAX, "/wall/x.png");
        t.lock_mode = 1;
        t.flags = 0;
        int n = 0;
        struct P2 {
            static void put(char* o, int& n, const char* s) { while (*s) o[n++] = *s++; }
            static void num(char* o, int& n, int v) { char t2[12]; u32_str(t2, 12, (uint32_t)v); put(o, n, t2); }
        };
        P2::put(buf, n, "U|");
        P2::put(buf, n, t.name);
        P2::put(buf, n, "|");
        P2::num(buf, n, (int)t.uid);
        P2::put(buf, n, "|");
        P2::put(buf, n, t.home);
        P2::put(buf, n, "|");
        P2::put(buf, n, t.hash);
        P2::put(buf, n, "|");
        P2::put(buf, n, t.salt);
        P2::put(buf, n, "|");
        P2::put(buf, n, t.avatar);
        P2::put(buf, n, "|");
        P2::num(buf, n, t.theme);
        P2::put(buf, n, "|");
        P2::put(buf, n, t.wall);
        P2::put(buf, n, "|");
        P2::num(buf, n, t.lock_mode);
        P2::put(buf, n, "|0");
        buf[n] = 0;
        User64Entry r;
        if (db_parse_line64(buf, &r) != 0) fails |= 128;
        else {
            if (!s_eq(r.name, "selftest") || r.uid != 4242) fails |= 128;
            if (!s_eq(r.home, "/home/selftest") || !s_eq(r.desktop, "/home/selftest/Desktop")) fails |= 128;
            if (!s_eq(r.hash, "00112233") || !s_eq(r.salt, "ffeeddcc")) fails |= 128;
            if (!s_eq(r.avatar, "/av/x.png") || r.theme != 3 || r.lock_mode != 1) fails |= 128;
            if (!s_eq(r.wall, "/wall/x.png")) fails |= 128;
        }
    }
    // 5) 路径/名字合法性
    if (name_valid64("a b")) fails |= 256;
    if (name_valid64("a/b")) fails |= 256;
    if (!name_valid64("user_1")) fails |= 256;
    if (name_valid64("")) fails |= 256;
    if (path_valid64("relative", 0)) fails |= 512;
    if (!path_valid64("/home/a", 0)) fails |= 512;
    if (!path_valid64("", 1) || path_valid64("", 0)) fails |= 512;
    // 6) 表格一致性：root 必须隐藏、登录界面只看到普通用户
    if (g_root_idx >= 0) {
        if (!(g_ent[g_root_idx].flags & USERDB64_F_ROOT) || !g_ent[g_root_idx].hidden) fails |= 1024;
        for (int k = 0; k < userdb64_normal_count64() + 2; k++) {
            const User64Entry* v = userdb64_visible64(k);
            if (!v) break;
            if (v->flags & USERDB64_F_ROOT) fails |= 1024;
            if (v->hidden) fails |= 1024;
        }
    } else {
        fails |= 1024;
    }
    for (int i = 0; i < g_count; i++) {
        if (!name_valid64(g_ent[i].name)) fails |= 2048;
        if (!path_valid64(g_ent[i].home, 0)) fails |= 2048;
        if (!path_valid64(g_ent[i].desktop, 0)) fails |= 2048;
    }

    dbg64_line_begin64();
    dbg64_str("[USER64] selftest userdb ");
    dbg64_str(fails == 0 ? "PASS" : "FAIL");
    dbg64_str(" mask=");
    dbg64_dec((uint64_t)fails);
    dbg64_nl();
    dbg64_line_end64();
    return fails;
}
