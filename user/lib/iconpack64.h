/* iconpack64.h - 内置图标包（/etc/iconpack.bin）的**格式常量 + 名字表**，ring3 侧唯一真源
 *
 * ==================== 为什么有这个头 ====================
 * 内核 `kernel/icons64.cpp` 的图标包是"只装系统图标"的外置资源，包里**只有 kind 数字，没有名字**
 * （见 tools/make_iconpack.py 的 `"<IIIIIIII"`：kind/size/off/len/crc/flags/w/h）。
 * 所以"名字 -> 图标"这一步必须由一张 `name -> kind` 表提供：内核自己有一份
 * `kIcon64Names[]`（kernel/icons64.cpp:51-69）。本头是**同一张表的 ring3 副本**，
 * 供应用商店解析系统图标名（Manifest-Icon 不以 '/' 开头时，例如 `terminal`/`settings`）。
 *
 * ★ 两份表**必须逐条一致**：`tests/iconpack_table_test.py` 直接解析 kernel/icons64.cpp 与本文件
 *   做集合对拍（kind/name/sub 三元组），任一侧漏一条/改一个字母都判 FAIL。
 *   为什么不用"共享同一份头"：icons64.cpp 是内核 TU，改它等于动内核；而商店侧要的是
 *   "零内核改动也能读同一个包"。对拍脚本比共享头更安全（不会把内核拖进 ring3 头文件依赖）。
 *
 * ==================== 包格式（与 icons64.cpp 的 ic_parse_pack 逐字段一致）====================
 *   头 24 B: magic[8]="VIMTUI01" | ver@8 (=1) | entries@12 | total_bytes@16 | reserved@20
 *   条目 32 B × entries:
 *     kind@0  size@4  off@8  len@12  crc32@16  flags@20  w@24  h@28
 *   off 相对**包起点**；flags bit0=1 表示"颜色已烘焙"，本项目全 0 = **白色形状 + alpha 覆盖率**
 *   （所以绘制前必须用 palette 重新着色，见 iconpk_app_color64）。
 *   包在卷内的路径 = /etc/iconpack.bin（卷里 38,401 B / 96 条 / 21 系统 + 11 应用 × 3 档）。
 *
 * 打点口径由调用方（user/store/st_img.c）负责；本头只有常量与纯查表函数。
 */
#pragma once
#include <stdint.h>

/* ---- 包格式常量 ---- */
#define ICONPK_MAGIC_LEN   8u
#define ICONPK_HDR_BYTES   24u
#define ICONPK_REC_BYTES   32u
#define ICONPK_MAX_ENTRIES 256u          /* 与 icons64.cpp 的 ICON64_MAX_ENTRIES 一致 */
#define ICONPK_MAX_BYTES   (512u * 512u) /* 262,144 = 与 ICON64_PACK_MAX_BYTES 一致 */
#define ICONPK_BLOB_MAX    (64u * 1024u) /* 单张 PNG 上限，与 ICON64_BLOB_MAX_BYTES 一致 */
#define ICONPK_VFS_PATH    "/etc/iconpack.bin"

/* ---- kind 编号（与 kernel/icons64.h 的 ICON64_K_* / ICON64_A_* 逐条相同）---- */
#define ICONPK_K_GLOBE       1
#define ICONPK_K_ETHERNET    2
#define ICONPK_K_WIFI        3
#define ICONPK_K_VOLUME      4
#define ICONPK_K_VOLUME_MUTE 5
#define ICONPK_K_BELL        6
#define ICONPK_K_SEARCH      7
#define ICONPK_K_CLOSE       8
#define ICONPK_K_POWER       9
#define ICONPK_K_GEAR        10
#define ICONPK_K_LOCK        11
#define ICONPK_K_REBOOT      12
#define ICONPK_K_CHEV_L      13
#define ICONPK_K_CHEV_R      14
#define ICONPK_K_PLUS        15
#define ICONPK_K_PERSON      16
#define ICONPK_K_USB         17
#define ICONPK_K_MONITOR     18
#define ICONPK_K_CHECK       19
#define ICONPK_K_BATTERY     20
#define ICONPK_K_CHEV_UP     21
#define ICONPK_A_MYPC        64
#define ICONPK_A_RECYCLE     65
#define ICONPK_A_TERMINAL    66
#define ICONPK_A_SETTINGS    67
#define ICONPK_A_TMGR        68
#define ICONPK_A_MINES       69
#define ICONPK_A_CALC        70
#define ICONPK_A_FILES       71
#define ICONPK_A_MONITOR     72
#define ICONPK_A_ABOUT       73
#define ICONPK_A_IMAGE       74

/* sub = 卷内逐文件 PNG 的子目录（/icons/<sub>/<name>@<size>.png），也用于打点可读性。
 * ★ 顺序与 kernel/icons64.cpp 的 kIcon64Names[] 完全相同（对拍脚本按顺序比）。 */
struct IconpkName64 { int kind; const char* name; const char* sub; };
static const struct IconpkName64 kIconpkNames64[] = {
    { ICONPK_K_GLOBE,       "globe",         "system" }, { ICONPK_K_ETHERNET,   "ethernet",      "system" },
    { ICONPK_K_WIFI,        "wifi",          "system" }, { ICONPK_K_VOLUME,     "volume",        "system" },
    { ICONPK_K_VOLUME_MUTE, "volume-mute",   "system" }, { ICONPK_K_BELL,       "bell",          "system" },
    { ICONPK_K_SEARCH,      "search",        "system" }, { ICONPK_K_CLOSE,      "close",         "system" },
    { ICONPK_K_POWER,       "power",         "system" }, { ICONPK_K_GEAR,       "gear",          "system" },
    { ICONPK_K_LOCK,        "lock",          "system" }, { ICONPK_K_REBOOT,     "reboot",        "system" },
    { ICONPK_K_CHEV_L,      "chevron-left",  "system" }, { ICONPK_K_CHEV_R,     "chevron-right", "system" },
    { ICONPK_K_PLUS,        "plus",          "system" }, { ICONPK_K_PERSON,     "person",        "system" },
    { ICONPK_K_USB,         "usb",           "system" }, { ICONPK_K_MONITOR,    "monitor",       "system" },
    { ICONPK_K_CHECK,       "check",         "system" }, { ICONPK_K_BATTERY,    "battery",       "system" },
    { ICONPK_K_CHEV_UP,     "chevron-up",    "system" },
    { ICONPK_A_MYPC,        "mypc",          "apps"   }, { ICONPK_A_RECYCLE,    "recycle",       "apps"   },
    { ICONPK_A_TERMINAL,    "terminal",      "apps"   }, { ICONPK_A_SETTINGS,   "settings",      "apps"   },
    { ICONPK_A_TMGR,        "tmgr",          "apps"   }, { ICONPK_A_MINES,      "mines",         "apps"   },
    { ICONPK_A_CALC,        "calc",          "apps"   }, { ICONPK_A_FILES,      "files",         "apps"   },
    { ICONPK_A_MONITOR,     "monitor-app",   "apps"   }, { ICONPK_A_ABOUT,      "about",         "apps"   },
    { ICONPK_A_IMAGE,       "image-viewer",  "apps"   },
};
#define ICONPK_NAME_N ((int)(sizeof(kIconpkNames64) / sizeof(kIconpkNames64[0])))

static int iconpk_streq64(const char* a, const char* b) {
    if (!a || !b) return 0;
    while (*a && *b) { if (*a != *b) return 0; a++; b++; }
    return *a == *b;
}

/* 名字 -> kind（区分大小写；不认识返回 -1）。★ 与 icons64_kind_by_name64 同语义。 */
static int iconpk_kind_by_name64(const char* name) {
    if (!name || !name[0]) return -1;
    for (int i = 0; i < ICONPK_NAME_N; i++)
        if (iconpk_streq64(name, kIconpkNames64[i].name)) return kIconpkNames64[i].kind;
    return -1;
}

/* kind -> 表项（打点用；未知返回 0） */
static const struct IconpkName64* iconpk_by_kind64(int kind) {
    for (int i = 0; i < ICONPK_NAME_N; i++)
        if (kIconpkNames64[i].kind == kind) return &kIconpkNames64[i];
    return 0;
}

/* 应用图标的"品牌感"亮色（**与 kernel/icons64.cpp 的 icons64_app_color64 逐值相同**）：
 *   卡片上画出来的系统图标与开始菜单/Dock 上的同一个图标同色，这是"同源"的可核对依据之一。
 *   系统图标（1..21）在上层用中性前景色，故这里 default 返回白色。 */
static uint32_t iconpk_app_color64(int kind) {
    switch (kind) {
        case ICONPK_A_MYPC:     return 0x7FD1FFu;
        case ICONPK_A_RECYCLE:  return 0x86E2C0u;
        case ICONPK_A_TERMINAL: return 0x9CE38Au;
        case ICONPK_A_SETTINGS: return 0xC3D0FFu;
        case ICONPK_A_TMGR:     return 0xFFC978u;
        case ICONPK_A_MINES:    return 0xFF9E9Eu;
        case ICONPK_A_CALC:     return 0x8FE9E0u;
        case ICONPK_A_FILES:    return 0xFFD98Fu;
        case ICONPK_A_MONITOR:  return 0x9FD8FFu;
        case ICONPK_A_ABOUT:    return 0xD6C4FFu;
        case ICONPK_A_IMAGE:    return 0x8FD6FFu;
        default:                return 0xFFFFFFu;
    }
}

/* 系统图标（1..21）在卡片上的前景色：卡片底色是暗色（CO_CARD=0xFF1E222B），
 * 与标题栏/状态栏图标一致用近白，保证对比度；不是"品牌色"（那是应用图标专属）。 */
#define ICONPK_SYS_FG64 0xE8EAEDu
