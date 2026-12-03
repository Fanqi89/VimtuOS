/* vpm.h - ★ vpm：原生包管理器（工程一）的唯一契约头
 *
 * 谁在用：user/vpm 下的全部 .c（ring3）、tests/vpm_host_test.py 间接（同一份源码用宿主 gcc 编）。
 * 这一层只放**约定**：错误码、上限、结构、三个真源（包格式 / 索引格式 / 状态库格式）、各模块函数。
 *
 * ================== 三个真源（改一处必须三处同步）==================
 *
 * ① **包格式 VPM1**（自研，`.vpm` 后缀）
 *    偏移 0   8B  magic  "VPM64\0\0\0"
 *    8       u32  header_len   （从 0 起算到 payload 起点的字节数，含本 64B 前导）
 *    12      u32  flags        bit0=1 payload 是 gzip；其余位保留必须为 0
 *    16      u32  file_count   （清单条数，必须等于 control 里的 File: 行数）
 *    20      u32  header_crc32 （对 [32, header_len) 的 control 文本算 crc32）
 *    24      u64  payload_len  （**解压后**字节数）
 *    32      u32  payload_stored（盘上字节数）
 *    36      u32  reserved     （必须为 0）
 *    40      24B  reserved     （必须全 0）
 *    64      ...  control 文本（UTF-8, LF 换行, 见下）
 *    header_len ... payload
 *    control 文本 = Debian control 风格，**每个字段一行 `Key: value`**，出现顺序不敏感：
 *      Package / Version / Architecture / Type / Section / Summary / Description
 *      Depends / Conflicts / Provides / Replaces      （逗号分隔；一组可选依赖用 ` | `）
 *      Source                                         （可选：来源标识）
 *      Manifest-Display / Manifest-Exec / Manifest-Icon （可选；有任一即进 /etc/apps.json）
 *      File: <sha256hex> <size> <mode octal> <path>   （**可重复**，条数 = file_count；path 不带前导 /）
 *    之后紧跟 payload：把 file_count 个文件按 File: 行的**顺序**首尾相接（gzip 时先拼后压）。
 *    安装 = 按 File: 行逐字节从 payload 里切出来落盘 + 逐文件校验 sha256。
 *
 * ② **索引格式 Packages**（每个源一份，`<url>/Packages`）
 *    与 Debian 的 Packages 同一风格：**空行分隔的 stanza**，字段同上，另加：
 *      Filename: <相对源目录的文件名>     Size: <字节>     SHA256: <包文件整体的 sha256>
 *    不需要 JSON 解析器（本项目的 96 KiB 二进制硬上限不允许再塞一个 JSON 解析器）。
 *
 * ③ **状态库 /var/lib/vpm/installed**（与 ② 同一套 stanza 解析器）
 *    每装一个包 = 一个 stanza：Package/Version/Architecture/Type/Source/Origin/Bytes/Bundle-SHA256
 *    + **每个落盘文件一行 `File: <sha256hex> <size> <mode octal> <path>`**（卸载/校验/回滚全靠它）
 *    + Depends/Conflicts/Provides + Manifest-*（原样保留，卸载时用来删 /etc/apps.json 的那一条）
 *
 * ================== 铁律（写代码前先读）==================
 *  1. **二进制 ≤ 96 KiB**（内核读盘缓冲，user/store/build_store.sh:144 的构建期自检）；所有源文件 -Os、
 *     禁止 printf/fprintf（用 vp_log / vp_fmt）、**大表一律 vp_map()**（静态大表落进 .data 会直接顶爆）。
 *  2. **用户栈只有 16 KiB**：任何 >1 KiB 的缓冲必须 vp_map()；栈上只许小缓冲。
 *  3. **路径上限 128 字节**（kernel/vfs64.h:210 VFS64_PATH_MAX，内核硬约束，不是自选）。
 *     VimtuFS2 单段名字上限 31 字节。超长必须**如实报 VP_E_PATH**，绝不截断后照写。
 *  4. **一行日志只准一次 write**（本 libc 换行即 flush，否则 [SYSCALL] 追踪行会插进中间）。
 *  5. 拿不到证据就报错，**绝不假装成功**；"跳过"要打 `state=skipped reason=…`。
 *  6. 所有对外状态变化必须经过事务（VP_TXN_*），失败一律回滚到"调用前"。
 */
#ifndef VIMTU_VPM_H
#define VIMTU_VPM_H

#include <stdint.h>
#include <stddef.h>
#include <stdarg.h>

/* ==================== 错误码（每个都要在日志/退出码里分得开）==================== */
#define VP_OK            0
#define VP_E_USAGE       1    /* 命令行用法错 */
#define VP_E_PATH        2    /* 路径/名字非法（含 .. 、单段 >31B、整条 >=128B） */
#define VP_E_HASH        3    /* sha256 与索引/包头不符 */
#define VP_E_SIZE        4    /* 字节数与声明不符 */
#define VP_E_DEPENDS     5    /* 依赖解不开（缺包/无候选满足版本/成环由 E_CYCLE 另报） */
#define VP_E_SPACE       6    /* 空间不足 */
#define VP_E_CONFLICT    7    /* 冲突（Conflicts / 双向检查 / 文件被别人占） */
#define VP_E_CYCLE       8    /* 依赖成环 */
#define VP_E_UNKNOWN     9    /* 索引里没有这个名字（也没有虚包提供） */
#define VP_E_FORMAT      10   /* 包/索引/库 格式坏 */
#define VP_E_IO          11   /* 读写失败 */
#define VP_E_NOMEM       12   /* mmap/池不够 */
#define VP_E_NOTINST     13   /* 没装过 */
#define VP_E_TXN         14   /* 事务状态异常（journal 坏了/上一次没提交） */
#define VP_E_UNSUP       15   /* 不支持的能力（xz/zstd 的 deb、维护者脚本、签名） */
#define VP_E_CORRUPT     16   /* ★ 状态库**损坏**（与"不存在=空库"必须严格分开） */
#define VP_E_SIG         17   /* 签名/校验不通过 */
#define VP_E_STOPPED     18   /* 被 --stop 文件或信号要求中止 */

const char* vp_err_name(int code);          /* "depends" / "conflict" / ... */

/* ==================== 上限 ==================== */
/* ★ v0.14.0：VP_MAX_PKGS 从"功能上限"降级成**硬保护上限**。
 *   索引正文已经落盘（/var/lib/vpm/index/vpm.db，格式真源 user/vpm/vp_idx.h），
 *   内存里不再有 [VP_MAX_PKGS] 的定长表：install/list 时按索引**实际条数**
 *   vp_map(count * sizeof(struct VpPkg))，容量记在 g_index_cap。
 *   这个数只用来挡"索引文件被人为写成天文数字"（rec_count 荒谬时直接 VP_E_NOMEM），
 *   **不是**功能上限 —— 5000/50000 个包都不该撞它。
 *   g_db（已装库）仍按 VP_MAX_DB=4096 的定长表（本轮不动已装库与落盘清单）。 */
#define VP_MAX_PKGS      200000    /* 硬保护上限（不是功能上限，见上面的注释） */
#define VP_MAX_DB        4096      /* 已装库条数上限（原 VP_MAX_PKGS 的旧值，行为不变） */
#define VP_MAX_FILES     16384     /* 全库落盘清单条数上限（Debian libc6 = 285 条） */
#define VP_MAX_SOURCES   8
#define VP_MAX_PLAN      256       /* 一次 install 最多装几个包（含依赖闭包） */

#define VP_MAX_NAME      64        /* 包名（落盘文件名/目录名另受 31B 单段限制） */
#define VP_MAX_VER       33
#define VP_MAX_ARCH      16
#define VP_MAX_TYPE      12        /* native | linux | windows */
#define VP_MAX_PATH      128       /* = VFS64_PATH_MAX（内核硬约束，不能改） */
#define VP_MAX_SUMMARY   80
#define VP_MAX_DESC      256
#define VP_MAX_URL       160
#define VP_MAX_REL       32        /* 一个包最多几条 Depends/Conflicts/Provides/Replaces */

#define VP_POOL_BYTES    (1024 * 1024)      /* 字符串池（mmap） */
#define VP_INT_POOL      65536              /* int 池（mmap）：依赖组的池偏移表 */
#define VP_FILE_READ_MAX (24 * 1024 * 1024) /* 单个包文件读入上限 */
#define VP_LIST_READ_MAX (1024 * 1024)      /* 单个 Packages 索引读入上限 */
#define VP_DB_READ_MAX   (1024 * 1024)      /* 状态库读入上限 */

/* 默认路径（root 为空时的绝对路径；root 非空时一律拼在 root 后面，见 vp_path）*/
#define VP_DIR_CONF      "/etc/vpm"                  /* sources.list */
#define VP_DIR_STATE     "/var/lib/vpm"              /* 库/日志/列表/进度 全在这 */
#define VP_FILE_SOURCES  "/etc/vpm/sources.list"
#define VP_FILE_DB       "/var/lib/vpm/installed"
#define VP_FILE_DB_TMP   "/var/lib/vpm/installed.new"
#define VP_FILE_JOURNAL  "/var/lib/vpm/txn.journal"
#define VP_FILE_PROGRESS "/var/lib/vpm/progress"
#define VP_FILE_LOCK     "/var/lib/vpm/lock"        /* ★ v0.12.20：事务锁（flock 独占）*/
#define VP_DIR_LISTS     "/var/lib/vpm/lists"        /* 每个源一份 <name>.Packages */
#define VP_DIR_BACKUP    "/var/lib/vpm/backup"       /* 事务备份（覆盖/删除前）
                                                      * 命名：backup/<seq>.<basename> */
#define VP_DIR_CACHE     "/var/lib/vpm/cache"        /* 下载的包文件 */
#define VP_APPS_PATH     "/etc/apps.json"            /* 应用注册表（格式真源 kernel/app64.h） */

/* 日志前缀（CLI = "VPM"，GUI 侧由子进程继承） */
#define VP_TAG           "VPM"

/* ==================== 版本比较与约束 ==================== */
#define VP_OP_NONE 0     /* 无版本约束 */
#define VP_OP_EQ   1     /* =  */
#define VP_OP_GE   2     /* >=  */
#define VP_OP_LE   3     /* <=  */
#define VP_OP_GG   4     /* >> (严格大于) */
#define VP_OP_LL   5     /* << (严格小于) */
#define VP_OP_GT   6     /* >  （按 Debian 语义 = >= 的宽松写法，日志里保留原样） */
#define VP_OP_LT   7     /* <  */

/* Debian 风格版本比较：epoch: + upstream + '-' + revision；支持 '~' 排序。
 * 返回 <0 / 0 / >0。空串视为 "0"。 */
int vp_vercmp(const char* a, const char* b);
int vp_ver_satisfies(const char* ver, int op, const char* want);
int vp_op_parse(const char* s, int n);              /* ">=" -> VP_OP_GE；不认识返回 -1 */

/* ==================== 池（所有大表都在 mmap 里）==================== */
struct VpPool { char* base; int cap; int used; int failed; };
struct VpInts { int*  v;   int cap; int used; int failed; };

int         vp_pool_put(struct VpPool* p, const char* s, int n);   /* 返回偏移；-1 = 满 */
const char* vp_pool_str(const struct VpPool* p, int off);          /* 越界 -> ""（永不返回 NULL） */
int         vp_iput(struct VpInts* p, int v);                      /* 返回下标；-1 = 满 */

/* ==================== 记录 ==================== */
struct VpPkg {                  /* 索引里的一条 */
    int  o_name, o_ver, o_arch, o_type, o_section, o_file, o_summary, o_desc;
    long long size;             /* Filename 文件的字节数（0 = 索引没给） */
    char sha256[65];            /* 包文件整体 sha256（索引给了才有，否则空串） */
    int  src;                   /* 源序号（vp_sources_load 的下标） */
    int  dep_off,  ndep;        /* 指向 g_ints：每项是池偏移（一组依赖，可含 " | "） */
    int  conf_off, nconf;
    int  prov_off, nprov;       /* Provides 只支持裸名字（版本忽略，如实记录） */
    int  rep_off,  nrep;
    int  o_m_display, o_m_exec, o_m_icon;
    int  has_manifest;
};
struct VpFile {                 /* 一个落盘文件 */
    int  o_path;                /* 池偏移（相对路径，**不带**前导 '/'） */
    long long size;
    int  mode;                  /* 八进制 0644 / 0755 */
    char sha256[65];
};
struct VpInst {                 /* 状态库里的一条 */
    int  o_name, o_ver, o_arch, o_type, o_origin, o_source;
    long long bytes;
    char sha256[65];            /* 包文件整体 sha256 */
    int  file_off, nfiles;      /* 指向 g_files[]（vs 池里的一条条 VpFile） */
    int  dep_off, ndep;
    int  conf_off, nconf;
    int  prov_off, nprov;
    int  o_m_display, o_m_exec, o_m_icon;
    int  has_manifest;
};
struct VpSource {
    int  o_type;                /* "native" | "linux" | "windows" */
    int  o_name;                /* 源标识（写日志/list 用，也决定 lists/<name>.Packages） */
    int  o_url;                 /* "file:///opt/vpm/repo" 或 "http://10.0.2.2:8765/native" */
    int  o_base;                /* url 去掉协议后的路径部分（重定位用） */
    int  order;                 /* sources.list 里的行号（合并优先级：小的优先） */
    int  enabled;
    int  fetched;               /* 1 = lists/<name>.Packages 已就绪 */
    int  npkgs;                 /* 该源贡献了多少条 */
};


/* ==================== vp_util.c：字符串 / 格式化 / 日志 / 哈希 / 路径 ==================== */
int   vp_strlen(const char* s);
int   vp_streq(const char* a, const char* b);
int   vp_streq_n(const char* a, const char* b, int n);
int   vp_starts(const char* s, const char* pre);
int   vp_icontains(const char* hay, const char* needle);
int   vp_find(const char* hay, const char* needle);
int   vp_strcpy_cap(char* dst, int cap, const char* src);      /* 0 成功 / -1 装不下 */
int   vp_strncpy_cap(char* dst, int cap, const char* src, int n);
char* vp_trim(char* s);                                        /* 首尾空白（原地） */
int   vp_atoi(const char* s);

/* 格式化：%s %d %u %llu %lld %x %c %% %ld（没有浮点）。返回写入长度。 */
int   vp_fmt(char* dst, int cap, const char* fmt, ...);
/* 打一行日志：[TAG] ...；**整行一次 write(1)**。 */
void  vp_log(const char* tag, const char* fmt, ...);
/* 只在 g_verbose 时打（-v）*/
void  vp_dbg(const char* tag, const char* fmt, ...);

void  vp_hex(const unsigned char* b, int n, char* out65);
int   vp_hex2bin(const char* hex, unsigned char* out, int cap);  /* -1 = 非法 */

struct VpSha256 { uint32_t h[8]; uint64_t bytes; unsigned char buf[64]; int buflen; };
void  vp_sha256_init(struct VpSha256* s);
void  vp_sha256_update(struct VpSha256* s, const unsigned char* p, int n);
void  vp_sha256_final(struct VpSha256* s, char out_hex65[65]);
void  vp_sha256_buf(const unsigned char* p, int n, char out_hex65[65]);   /* 一次算完 */

unsigned int vp_crc32(const unsigned char* p, int n);

/* 把 rel 拼到前面接 root（root="" 时就是 rel 本身）。超 cap 返回 -1。
 * rel 必须已带前导 '/'。例如 vp_path(buf,128,"/tmp/r","/var/lib/vpm/installed")。 */
int   vp_path(char* out, int cap, const char* root, const char* rel);

/* 校验一个"落盘相对路径"：不以 '/' 开头、无 '..' 段、无空段、每段 ≤31B、总长 <128B。
 * 返回 VP_OK / VP_E_PATH。 */
int   vp_rel_path_ok(const char* rel);
/* 校验包名：非空、≤63、只允许 [A-Za-z0-9._+-]。 */
int   vp_name_ok(const char* name);
/* 由包名派生"可作为单段文件名的名字"：>31B 时截到 31 并在日志里**明确报出**（返回 1=被截断）。 */
int   vp_name_to_segment(const char* name, char* out, int cap);

/* ==================== vp_os.h 的实现（两个后端：ring3 / host）==================== */
/* 打开标志 */
#define VP_O_RDONLY 0
#define VP_O_WRONLY 1
#define VP_O_CREAT  2
#define VP_O_TRUNC  4
struct VpStat { long long size; int kind; };   /* kind: 1=文件 2=目录 */
#define VP_KIND_FILE 1
#define VP_KIND_DIR  2

int   vp_open(const char* path, int flags);                 /* >=0 fd / -errno */
long  vp_read(int fd, void* buf, long n);
long  vp_write(int fd, const void* buf, long n);
/* ★ v0.14.0：按**偏移**读/写（两个后端各一份、签名完全一致）。
 *   * 为什么加：落盘索引 /var/lib/vpm/index/vpm.db 的分页与搜索必须"按偏移读一条/一页"，
 *     绝不整文件回读（vp_idx.h 的 §内存口径）。ring3 = pread64(系统调用 17)，
 *     host = fseeko+fread。
 *   * vp_pwrite 在 ring3 **没有内核原语**（内核只实现了 17/pread64，18/pwrite 未实现）：
 *     ring3 侧如实退化成 "lseek+write"（**会移动 fd 游标**，且不是原子写），
 *     宿主侧是真的 _lseeki64+_write。调用方只能依赖公共子集：顺序写 / 写完自己 close。 */
long  vp_pread(int fd, void* buf, long len, long long off);   /* 已读字节数 / 负错误 */
long  vp_pwrite(int fd, const void* buf, long len, long long off);
int   vp_close(int fd);
int   vp_unlink(const char* path);
int   vp_mkdir(const char* path, int mode);
int   vp_rename(const char* from, const char* to);          /* 原子替换（同卷）*/
int   vp_stat(const char* path, struct VpStat* st);
int   vp_exists(const char* path);
int   vp_isdir(const char* path);
long long vp_free_bytes(const char* path);
void* vp_map(long len);                                     /* 匿名可写，失败返回 0 */
/* 目录枚举（不含 . 与 ..） */
/* ★ 删目录（必须是**空的**才成功）：Linux rmdir(84)，内核 kernel/syscall64.cpp:3797 有实现。
 * 为什么要它：事务回滚要撤掉自己建的目录、卸载要清空目录 —— 用 unlink(87) 删目录在两边都失败
 * （ring3 的 unlink 只认文件；Windows 的 _unlink 也一样），于是"目录残留"永远计入 failed，
 * 把"一切正常"的崩溃恢复也染成红的。这是**能力缺口**，不是可以让它红着的地方。 */
int   vp_rmdir(const char* path);
int   vp_dir_open(const char* path);                        /* >=0 / -errno */
int   vp_dir_next(int fd, char* name, int cap, int* kind, long long* size);  /* 1/0/<0 */
int   vp_dir_close(int fd);

/* 整文件读/写（大文件走 mmap 缓冲，内部按块） */
int   vp_read_file(const char* path, unsigned char* buf, int cap);   /* 字节数 / -1 / -2(超 cap) */
int   vp_write_file(const char* path, const unsigned char* buf, int len);  /* 0 / -errno */

/* 网络（只给 HTTP 索引/下载用；host 后端用 POSIX socket） */
int   vp_tcp_connect(const char* host, int port, char* err, int errcap);   /* >=0 fd */
long  vp_net_send(int fd, const void* buf, long n);
long  vp_net_recv(int fd, void* buf, long n);
int   vp_net_close(int fd);
/* 域名 -> IPv4（点分十进制字符串）。host 后端用 getaddrinfo。 */
int   vp_dns(const char* host, char* ip_out, int cap, char* err, int errcap);
/* 时钟（秒；host 用 time()，ring3 用 ABI 或 0 = 未知）*/
long long vp_now(void);
void  vp_sleep_ms(int ms);

/* ==================== ★ v0.12.20（工程三）：文件锁 / 进程原语 ====================
 * 为什么这几条放进 OS 层：ring3 与宿主两个后端**必须**各给一份实现（同一个签名）。
 *   * ring3：flock 走内核 73 号（kernel/flock64.cpp：按"卷 + 路径"记属主 pid）；
 *   * 宿主：vp_flock 如实退化为 **no-op 返回 0** —— Windows 上 vpm_host_test 是单进程、
 *     没有并发读者，在这里假装有跨进程锁只会骗人。跨进程阻塞的**唯一**证据在 ring3 侧
 *     （`vpm lockprobe` + tests/flock64_test.py）。
 * 语义（与 Linux 同值）：VP_LOCK_SH=1 / EX=2 / NB=4 / UN=8；成功 0，冲突 -11(EAGAIN)。
 */
#define VP_LOCK_SH 1
#define VP_LOCK_EX 2
#define VP_LOCK_NB 4
#define VP_LOCK_UN 8
int  vp_flock(int fd, int op);
int  vp_fork(void);                       /* 0 = 子进程；>0 = 子 pid；<0 = -errno */
int  vp_waitpid(int pid, int* status);    /* 阻塞等一个子进程；返回子 pid 或负错误码 */
void vp_exit_now(int code);               /* exit_group，不返回 */
int  vp_getpid(void);
/* 事务锁：<root>/var/lib/vpm/lock 的 flock（读写锁语义）。
 *   mode = VP_LOCK_EX（写者：update/install/remove/recover）/ VP_LOCK_SH（读者：list/info/...）；
 *   nb = 1 = 拿不到立刻返回 -EAGAIN（读者用：绝不冻住应用商店的界面）。
 * 返回"锁句柄"（ring3 = 打开的 fd；宿主 = 1）。**必须一直持有到干完活** ——
 *   本内核的 flock 归属 pid，close(fd) 就等于放锁（见 kernel/flock64.h）。
 * 失败：-11 = 有别人拿着（EX 冲突 / 读者撞上写者）；其它 = -errno。 */
int  vp_lock_acquire(int mode, int nb);
void vp_lock_release(int h);

/* ★ v0.12.20：fcntl(72) 的**记录锁**三条命令（与 flock 共用内核那张锁表）。
 *   cmd：VP_F_GETLK=5 / VP_F_SETLK=6 / VP_F_SETLKW=7（Linux 同值）；type：VP_F_RDLCK=0 /
 *   VP_F_WRLCK=1 / VP_F_UNLCK=2。**只支持整文件锁**（l_whence=SEEK_SET、start=0、len=0），
 *   其余内核如实 -ENOSYS(38)。
 *   F_GETLK 成功时 *out_type / *out_pid 填**冲突方**（无冲突 = UNLCK/0）。
 *   返回 0 或负错误码；宿主后端是 no-op（*out_type = UNLCK，返回 0）。 */
#define VP_F_GETLK  5
#define VP_F_SETLK  6
#define VP_F_SETLKW 7
#define VP_F_RDLCK  0
#define VP_F_WRLCK  1
#define VP_F_UNLCK  2
int  vp_fcntl_lock(int fd, int cmd, int type, int* out_type, int* out_pid);

/* ==================== vp_fmt.c：VPM1 包解析 / .deb 解析 ==================== */
/* 打开一个包文件并校验头部（不解 payload）。成功填 *out（配套 outfiles/outnfiles）。
 * 失败一律给出可分辨的原因：VP_E_FORMAT / VP_E_SIZE / VP_E_HASH / VP_E_UNSUP。 */
struct VpPkgHdr {
    int  o_name, o_ver, o_arch, o_type, o_section, o_summary, o_desc, o_source;
    int  o_m_display, o_m_exec, o_m_icon;
    int  has_manifest;
    int  header_len;
    int  flags;
    int  file_count;
    long long payload_len, payload_stored;
    int  dep_off, ndep, conf_off, nconf, prov_off, nprov, rep_off, nrep;
};
/* 解析包文件头（.vpm 或 .deb 自动判别；.deb 走 vp_deb_open）。只读头，不整包进内存。 */
int  vp_pkg_open(const char* path, struct VpPkgHdr* out, struct VpFile* files, int filecap,
                 int* out_nfiles, int* out_kind);      /* out_kind: VP_KIND_VPM / VP_KIND_DEB */
#define VP_KIND_VPM 1
#define VP_KIND_DEB 2
/* 校验整包：逐文件 sha256（.vpm 用 File: 行，deb 用解出来的字节）+ 包整体 sha256。
 * want_sha256 非空时额外比对整包哈希（索引给的）。 */
int  vp_pkg_verify(const char* path, const struct VpPkgHdr* h,
                   const struct VpFile* files, int nfiles, const char* want_sha256,
                   char* err, int errcap);
/* 安装期：把包里的每个文件写进 root 下的目标路径（**必须**在事务里调用）。
 * cb() 每写一个文件回调一次（进度/日志用），cb 返回非 0 则中止。 */
typedef int (*VpFileCb)(void* ud, const char* rel, int idx, int total);
int  vp_pkg_extract(const char* path, const struct VpPkgHdr* h,
                    const struct VpFile* files, int nfiles, VpFileCb cb, void* ud,
                    char* err, int errcap);
/* ==================== 全局共享状态（各模块共用，单进程单线程）==================== */
/* ★ 为什么是**指针**而不是数组：本项目一律 -fno-zero-initialized-in-bss，静态数组要么落进
 *   .data（文件里，直接撞 96 KiB 上限）要么落进 .bss（p_memsz 涨 1.3 MB，装载器按 memsz 建映像，
 *   老装载区只有 64 KiB 的直接被拒）。所以大表一律 vp_global_init() 里 vp_map() 出来。
 *   任何模块**必须先调 vp_global_init()** 再用下面这些表，否则就是空指针。 */
extern struct VpPool  g_pool;      /* 字符串池（mmap VP_POOL_BYTES） */
extern struct VpInts  g_ints;      /* 依赖组偏移表（mmap VP_INT_POOL 个 int） */
extern struct VpFile* g_files;     /* [VP_MAX_FILES] */
/* ★ v0.14.0：g_index 的表**不再在 vp_global_init() 里按定长 mmap** ——
 *   install/list/… 时按落盘索引的实际条数 vp_map(count * sizeof(struct VpPkg))，
 *   容量记在 g_index_cap（= 表能放几条）。任何 "表满" 判断一律用 g_nindex >= g_index_cap，
 *   不许再写 VP_MAX_PKGS（那是硬保护上限，见文件头）。g_index_cap == 0 = 还没装载。 */
extern struct VpPkg*  g_index;     /* [g_index_cap]（0 = 未装载） */
extern int            g_nindex;
extern int            g_index_cap;
extern struct VpInst* g_db;        /* [VP_MAX_DB] */
extern int            g_ndb;
extern struct VpSource* g_src;     /* [VP_MAX_SOURCES] */
extern int            g_nsrc;
extern char           g_root[VP_MAX_PATH];   /* "" = 真实根；测试用临时目录 */
extern int            g_verbose;

/* 把上面所有表 mmap 出来并清零、初始化两个池（在 vpm_main 开头调一次）。
 * 返回 VP_OK / VP_E_NOMEM（映射失败时打 [VPM] fatal stage=init reason=nomem）。 */
int vp_global_init(void);
/* 池/表的用量摘要（`vpm selftest` 与 -v 日志用）：pool/files/index/db/ints。 */
void vp_global_usage(int* pool_used, int* files_used, int* ints_used);
/* .deb 专用（工程一：只认 control.tar.{gz,无压缩} + data.tar.{gz,无压缩}；
 * xz/zstd/bz2 的 deb 如实返回 VP_E_UNSUP 并提示用 /bin/vpkg）。 */
int  vp_deb_open(const char* path, struct VpPkgHdr* out, struct VpFile* files, int filecap,
                 int* out_nfiles, char* err, int errcap);

/* gzip（DEFLATE）解压：复用 vs_gzip.c 的实现（同一份 inflate，不另起一套） */
int  vp_gunzip(const unsigned char* in, int n, unsigned char* out, int outcap, int* out_len);

/* ==================== vp_rel.c：版本比较 + 依赖解析 + 拓扑排序 ==================== */
/* 解析一条依赖组字符串 "foo (>= 1.2) | bar"：
 * name_out 拿第 idx 个可选的名字，op_out/ver_out 拿它的约束。返回 1=有第 idx 个，0=没有，<0 格式错。 */
int  vp_rel_parse(const char* group, int idx, char* name_out, int namecap,
                  int* op_out, char* ver_out, int vercap);

/* "这个包（或在装计划里）是否满足 rel 组" 的内部判定：返回 1 满足；0 不满足。
 * 满足的来源：已装库、本次计划内的包、Provides 虚包（不区分版本）。 */
int  vp_rel_satisfied_by(const char* group, const struct VpInst* db, int ndb,
                         const struct VpPkg* idx, int nidx, const int* plan, int nplan,
                         char* why, int whycap);

/* ★ 依赖闭包 + 拓扑排序（确定性）：给定想装的若干名字/路径，
 * 输出 g_index 下标序列 plan[0..*nplan) —— **依赖在前、被依赖在后**（装序）。
 * 同一输入必须给出**逐位一致**的输出（同名字按字典序、同版本取最高、同源按 sources.list 顺序）。
 * 失败：VP_E_DEPENDS（*err 写清"谁要什么、为什么没有"/"没有候选满足 >=x"）、
 *       VP_E_CYCLE（*err 写清环路 a -> b -> c -> a）、VP_E_CONFLICT、VP_E_UNKNOWN。 */
int  vp_resolve(const char* const* want, int nwant,
                int* plan, int* nplan, char* err, int errcap);

/* 冲突检查（在计划定下来后、落盘之前）：计划内互相冲突、计划 vs 已装、文件互相覆盖。
 * 特别地：**两个包写同一个路径**必须报 VP_E_CONFLICT（vpkg 时代是静默覆盖）。 */
int  vp_conflict_check(const int* plan, int nplan, char* err, int errcap);

/* 反向依赖检查（卸载前）：谁还在要求 name。返回 1 = 有反向依赖（*err 记录细节）。 */
int  vp_reverse_deps(const char* name, char* err, int errcap);

/* ==================== vp_db.c：状态库（原子写 + 严格读）==================== */
/* 读库。**严格区分**：不存在 = 0 条且返回 VP_OK；太大/坏 = VP_E_CORRUPT（绝不静默当空库）。 */
int  vp_db_load(char* err, int errcap);
/* 原子写：先写 installed.new -> 独立读回逐行校验 -> rename 覆盖。 */
int  vp_db_save(char* err, int errcap);
int  vp_db_find(const char* name);                     /* 下标 / -1 */
int  vp_db_remove(int idx);                            /* 从内存表删（由调用方负责落盘）*/
/* 该路径是否已被某个已装包占用（返回包下标 / -1）。冲突检查用。 */
int  vp_db_owner_of_file(const char* rel);

/* ==================== vp_txn.c：事务与回滚 ==================== */
/* 事务日志格式（纯文本，一行一条，`\n` 结尾；**先写盘再动作**）：
 *   TXN 1
 *   BEGIN <id> <pkg...>
 *   MKDIR  <path>           -- 我新建的目录（回滚时自底向上删）
 *   CREAT  <path>           -- 我新建的文件（回滚时删）
 *   BACKUP <path> <bak>     -- 我覆盖/删除前的备份（回滚时从 bak 恢复）
 *   APPEND <path> <bak>     -- 我改写了已有文件（/etc/apps.json），备份在 bak
 *   COMMIT <id>             -- 提交标记；有它 = 不需要回滚
 */
int  vp_txn_begin(const char* id);
void vp_txn_set_tag(const char* tag);                  /* 日志前缀（VPM）*/
int  vp_txn_note_mkdir(const char* rel);
int  vp_txn_note_creat(const char* rel);
int  vp_txn_note_backup(const char* rel);              /* 内部负责在 backup/ 里存一份 */
int  vp_txn_note_append(const char* rel);
int  vp_txn_commit(void);
int  vp_txn_rollback(void);
/* 启动自检：有未提交事务就**自动回滚**并打 `[VPM] recover rollback id=… steps=n`。
 * 返回 VP_OK（无事务或回滚成功）/ VP_E_TXN（日志坏了，必须人去处理）。 */
int  vp_txn_recover(void);

/* ==================== vp_src.c：多源 + 索引 ==================== */
int  vp_sources_load(char* err, int errcap);           /* 读 /etc/vpm/sources.list */
int  vp_sources_show(void);                            /* `vpm sources` */
/* ★ v0.14.0：update = 逐源拉取（条件请求 + 304）→ 写 lists 下的 Packages + mark
 *   → **无论 full/delta/unchanged/failed 都重建落盘索引**（vp_idx_build，真源 vp_idx.h）。
 *   失败源保留上次成功的 lists 参与下次重建（"保留上次成功索引参与分页"）。 */
int  vp_index_update(char* err, int errcap);
/* 把 lists 下的 Packages 合并进 g_index（同包同名取最高版本，记录 src）。
 * 容量按**索引文件的实际条数 + lists 的 stanza 上界**来 vp_map（不再有 4096 定长表）。 */
int  vp_index_merge(char* err, int errcap);
/* ★ install/info/文本 list 的入口：先按索引实际条数定容 g_index（g_index_cap），再合并。
 *   为什么还要合并：200 B 的落盘记录里**没有** Filename/SHA256/Depends —— 只靠索引
 *   装包会静默丢掉依赖，所以 install 必须回 lists 拿全字段（见交接单的偏差登记）。 */
int  vp_index_load_full(char* err, int errcap);
/* 删掉所有 <name>.mark（install/remove 之后调用）：下次 update 按"标记不存在"走 full，
 * 与方案 §5 的判据 ④ 对齐。失败只是一行日志，不影响命令结果。 */
void vp_index_marks_drop(void);
/* 在 g_index 里找 name 的最高版本满足 op/ver 的下标（-1 = 没有）。确定性。 */
int  vp_index_best(const char* name, int op, const char* ver);
int  vp_index_provides(const char* name);              /* 虚包：返回提供者下标 / -1 */

/* ★ v0.14.0：**带请求头 + 回传状态码**的 GET（条件请求 / 304 用）。
 *   旧 vp_http_get / vp_http_get_file 的行为与签名**一个字都不改**（那是已验证过的取包路径）。
 *   extra/nextra：额外请求行（每条形如 "If-None-Match: \"abc\""，不带 CRLF）。
 *   out 回传 status / etag / lastmod / content_length / chunked。
 *   返回：VP_OK（2xx，body 已写进 out_buf 或 dst_path）
 *         VP_HTTP_NOTMOD（★ = **304 且是成功**：不读 body、不写文件；out->status == 304）
 *         其它错误码与旧函数一致（404 -> VP_E_UNKNOWN，其余非 2xx -> VP_E_FORMAT）。
 *   为什么 304 要单独一个码：把它当 200 解析空 body = 静默清空索引；当 FORMAT = 误报警。 */
#define VP_HTTP_NOTMOD   100      /* 与 VP_E_* 不冲突（那些是 0..18） */
struct VpHttpResp {
    int       status;             /* HTTP 状态码；0 = 没拿到状态行 */
    char      etag[128];          /* ETag（没有就是空串） */
    char      lastmod[64];        /* Last-Modified（没有就是空串） */
    long long content_length;     /* -1 = 响应没给 Content-Length */
    int       chunked;            /* 1 = Transfer-Encoding: chunked */
};
int  vp_http_get_hdr(const char* url, const char* const* extra, int nextra,
                     unsigned char* out, int cap, int* out_len,
                     struct VpHttpResp* rsp, char* err, int errcap);
/* 同上的**流式落盘**版本（索引/包体大文件用）。 */
int  vp_http_get_file_hdr(const char* url, const char* const* extra, int nextra,
                          const char* dst_path, long long* out_bytes,
                          struct VpHttpResp* rsp, char* err, int errcap);

/* ==================== vp_http.c：ring3 HTTP/1.1 客户端 ==================== */
/* GET 一个绝对 URL，把响应体写进 out（cap 上限），*out_len 得实际长度。
 * 支持 http://host[:port]/path；不支持 https（如实报 VP_E_UNSUP）。
 * 返回 VP_OK / VP_E_UNSUP / VP_E_IO / VP_E_SIZE（超 cap）/ VP_E_FORMAT（状态码非 200）。*/
int  vp_http_get(const char* url, unsigned char* out, int cap, int* out_len,
                 char* err, int errcap);
/* 下载到文件（流式，不占大内存）。*/
int  vp_http_get_file(const char* url, const char* dst_path, long long* out_bytes,
                      char* err, int errcap);

/* ==================== 进度（GUI 用；同时也是验收证据）==================== */
/* 阶段名：resolve / fetch / verify / extract / db / registry / done / rollback */
void vp_progress(const char* phase, int pct, const char* name);
/* 读回当前进度（GUI 轮询用）：返回 1 = 有内容，0 = 没有。 */
int  vp_progress_read(char* phase, int phasecap, int* pct, char* name, int namecap);

/* ==================== 安装 / 卸载 / 查询（vpm.c 之外的引擎入口）==================== */
struct VpOpts {
    int yes;            /* 不交互（CLI 默认交互，CI 用 --yes） */
    int force_depends;  /* 只为这一条命令跳过缺依赖 */
    int dry_run;
    int json;           /* 输出 JSON（GUI 用） */
    int purge;          /* 卸载时连配置一起（本项目：连 /etc 下的包自己的文件一起） */
    int no_scripts;
};
extern struct VpOpts g_opts;

/* 装一个包（名字来自索引，或 .vpm/.deb 文件路径）。**内部走事务**。
 * 成功：DB 已落盘 + /etc/apps.json 已更新 + 打 `[VPM] install ok name=… files=… bytes=…` */
int  vp_install_one(const char* name_or_path, char* err, int errcap);
/* 卸载（连带文件 + 空目录 + apps.json 条目 + 反向依赖拒绝）。**内部走事务**。*/
int  vp_remove_one(const char* name, char* err, int errcap);
/* 校验已装文件（sha256 与库里记录比对）。返回不一致条数。 */
int  vp_verify_all(char* err, int errcap);

/* 应用注册表（/etc/apps.json）——格式真源 kernel/app64.h，一行一条 JSON 对象。
 * 追加/删除**只动自己那一条**，其余字节原样保留（vpkg 时代的教训：整表重写会吃掉别人的位置）。 */
int  vp_registry_add(const char* name, const char* display, const char* exec,
                     const char* icon, char* err, int errcap);
int  vp_registry_remove(const char* name, char* err, int errcap);

/* ==================== 自检（`vpm selftest`；不碰真实系统，全在 root 下）==================== */
int  vp_selftest(void);

#endif /* VIMTU_VPM_H */
