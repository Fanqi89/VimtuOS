// config64.h - VimtuOS 64 位系统配置（KV + 类型化取值 + store64 真落盘）
//
// 与 32 位 legacy32/kernel/config.cpp 的关系（移植**语义**，不是照抄代码）：
//   32 位：CFG_MAX_ENTRIES 条 {key,int32 value} 静态表 + 文本序列化到 ramfs 的 /sys/config.cfg；
//   64 位：默认表（编译进内核）+ "被改过的键"覆盖表（落在 store64 的持久化 KV 里，
//          键名 = "cfg.<key>"，载体是 VimtuFS2 的 /store.a、/store.b —— 真落盘，见 store64.h）。
//
// ★ 为什么"默认值不进 store"（这是与 32 位的重要差别，也是刻意的）：
//   32 位把整张表序列化进文件，所以第一次启动就会写一份"默认值"文件。64 位反过来：
//   默认值只存在于下面的编译期表里，**只有被显式改过的键**才写进 store64。
//   这样 store 里永远只有"用户真正设过的项"，且 store64 的 keys 计数（现有验收断言
//   [STORE64] init ... keys=N 直接依赖它）不会被一堆默认值污染。
//
// 类型化取值：int / string / bool（32 位只有 int32；string 与 bool 是本轮补的），
//   都有"带默认值的取值"语义：找不到键时用调用方给的默认值（默认表里也没有时）。
//
// 串口打点（自动验收 grep，格式勿改；行锁保证不被抢占的行插进去）：
//   [CONF64] init carrier=vfs slot=A keys=0             初始化（store64 载体 + 从 store 读到的键数）
//   [CONF64] load <key>=<value>                          从 store64 载入的每个键（一行一个，便于断言）
//   [CONF64] default <key>=<value> type=int              默认表里有、store 里没有的键（前若干条）
//   [CONF64] set key=<k> value=<v> type=<t>              改一个键（内存 + store64，未落盘）
//   [CONF64] flush ok via=vfs slot=B gen=N keys=N        落盘（走 store64_flush64）
//   [CONF64] reset defaults=K                            恢复出厂设置
//   [CONF64] autosave ok keys=N delayed=3s               改动后的延迟落盘
#pragma once
#include <stdint.h>

// ---- 尺寸（与 store64 的 key/value 上限相容：key <= 31B、value <= 255B）----
#define CFG64_KEY_MAX      32     // 键名缓冲（含 NUL；store64 侧再前置 "cfg."，总长 <= 31B）
#define CFG64_STR_MAX      64     // 字符串值上限（含 NUL）
#define CFG64_MAX_ENTRIES  64     // 条目上限（= store64 的 STORE64_MAX_KEYS）
#define CFG64_AUTOSAVE_MS  3000   // 改动后延迟落盘（GUI 循环里推进；0 = 不自动落盘）

// ---- 类型 ----
#define CFG64_T_INT   0
#define CFG64_T_STR   1
#define CFG64_T_BOOL  2

// 初始化：读 store64 里所有 "cfg." 前缀的键 -> 覆盖表；打印 [CONF64] init / load 打点。
// ★ 必须在 store64_init64() 之后调用（否则 store 里一个键都读不到）。
void config64_init64();

// ---- 通用 KV ----
int config64_count64();                        // 可见条目数（默认表 ∪ 覆盖表）
// 第 i 条（0 起）：key/value 拷进调用方缓冲（NUL 结尾）；*type = CFG64_T_*；
// *from_store = 1 表示这条来自 store64（被改过），0 表示用编译期默认值。
// 返回 0 = 有值，-1 = 越界/参数错。
int config64_entry64(int i, char* key, int key_max, char* val, int val_max,
                     int* type, int* from_store);

int config64_get_int64(const char* key, int def);
int config64_get_bool64(const char* key, int def);            // "1/0"、"true/false"、"on/off"
int config64_get_str64(const char* key, const char* def, char* out, int out_max);

int config64_set_int64(const char* key, int v);               // 0 = 成功
int config64_set_bool64(const char* key, int v);
int config64_set_str64(const char* key, const char* v);
// 终端 `cfg set KEY VALUE` 用：按文本自动判类型（纯十进制 -> int；true/false/on/off -> bool；
// 其余 -> string），并按该类型写进配置（不存在于默认表里的键也能建，例如 demo=1）。
int config64_set_auto64(const char* key, const char* text);

int  config64_del64(const char* key);                         // 删掉一条覆盖（回到默认值）

// ---- 落盘 / 出厂 ----
int  config64_flush64();                      // -> store64_flush64()（写非活动槽 + 切换 + gen+1）
int  config64_pending64();                    // 1 = 有未落盘的改动
uint32_t config64_last_change_tick64();       // 最近一次改动时刻（tick）
int  config64_tick64();                       // GUI 循环每帧调用：延迟落盘（>= CFG64_AUTOSAVE_MS）
int  config64_factory_reset64();              // 清覆盖表 + 标记待落盘（默认表不动）
// 可见条目数（默认表 + 覆盖）与"默认表条目数"（打点/报告用）
int  config64_default_count64();

// ---- 报告 / 展示 ----
const char* config64_carrier64();             // "vfs" / "raw" / "none"（store64 载体）
const char* config64_slot64();                // 活动槽 "A" / "B" / "none"
const char* config64_type_name64(int type);   // "int" / "str" / "bool"
// 多行文本报告（终端 cfg 打印）：每条一行 "<key> = <value> [<type>] <src>"。返回写入长度。
int config64_format64(char* out, int maxlen);

// ==================== 语义封装（真正被系统使用的键）====================
// 界面语言：0 = 英文，1 = 简体中文（gui64 启动时读、切换时写）
int  cfg64_lang_zh64();
void cfg64_set_lang_zh64(int zh);
// 桌面图标位置（3 个图标 x/y；gui64 启动时读、拖动结束时写）
int  cfg64_icon_x64(int i);
int  cfg64_icon_y64(int i);
void cfg64_set_icon64(int i, int x, int y);
// 窗口几何：按应用名（"term"）存宽高（窗口尺寸；0 = 没有记录）
int  cfg64_win_w64(const char* app);
int  cfg64_win_h64(const char* app);
void cfg64_set_win64(const char* app, int w, int h);
// 鼠标灵敏度（千分比；1700 = 驱动基线 1.7x，见 gui64 的应用方式）
int  cfg64_mouse_sens64();
void cfg64_set_mouse_sens64(int permille);
// 文字镜像（1 = 外壳 TrueType 文本水平镜像；0 = 正常）
int  cfg64_text_mirror64();
void cfg64_set_text_mirror64(int on);
// 启动项（"terminal" / "monitor" / "desktop" / "health"）
int  cfg64_startup64(const char* item);
void cfg64_set_startup64(const char* item, int on);
// 显示缩放（%）：启动时应用，设置页应用时写回
int  cfg64_zoom64();
void cfg64_set_zoom64(int pct);

// ---- 本批（Windows 11 现代外观）：主题 / 壁纸 / Dock / 减少动画（全部跨重启持久化）----
// 界面主题 id：0 白（默认）1 暗 2 蓝白渐变 3 粉白渐变 4 粉绿渐变 5 粉紫渐变（theme64.h 的 THEME64_ID_*）
int  cfg64_theme64();
void cfg64_set_theme64(int id);
// 减少动画：1 = 所有动效退化到 0ms / 1 帧到位
int  cfg64_reduce_motion64();
void cfg64_set_reduce_motion64(int on);
// 桌面壁纸适应模式：0 填充（默认）1 适应 2 拉伸 3 平铺 4 居中 5 跨屏（gfx64.h 的 GFX64_WALL_*）
int  cfg64_wall_mode64();
void cfg64_set_wall_mode64(int mode);
// 锁屏壁纸适应模式（**下一波**锁屏用；本批先把键建好并持久化）
// ★ 缺陷 5：内置兜底壁纸的四角**定位标记**（测试用）—— 键 `ui.wall.markers`，**默认 0（不可见）**。
//   1 = 画出 4 个 16x16 红/绿/蓝/黄标记（gfx64 的 [GFX64] wall markers 打点里 markers_drawn=4）；
//   gui64 的 Ctrl+Shift+M 在运行时切换（gui_modern64_test 用它拿像素证据）。
int  cfg64_wall_markers64();
void cfg64_set_wall_markers64(int on);
int  cfg64_lock_wall_mode64();
void cfg64_set_lock_wall_mode64(int mode);
// 壁纸文件路径（VimtuFS2 卷内；空 = 用内核内置兜底壁纸）
int  cfg64_wall_path64(char* out, int out_max);
void cfg64_set_wall_path64(const char* path);
// ★ v0.12.13（用户需求"桌面壁纸与锁屏壁纸互相独立"）：锁屏壁纸**自己的**路径。
//   与 ui.wall.path 完全解耦：空 = 用内置兜底渐变（**不是**桌面那张图 —— 那正是要修的缺陷）。
int  cfg64_lock_wall_path64(char* out, int out_max);
void cfg64_set_lock_wall_path64(const char* path);
// 头像路径（锁屏/开始菜单/设置都用它；空 = 首字母兜底）
int  cfg64_avatar_path64(char* out, int out_max);
void cfg64_set_avatar_path64(const char* path);
// Dock 几何：长度（0 = 自动=图标数）/ 高度 / 图标边长 / 图标间距
int  cfg64_dock_len64();
void cfg64_set_dock_len64(int len);
int  cfg64_dock_size64();
void cfg64_set_dock_size64(int h);
int  cfg64_dock_icon64();
void cfg64_set_dock_icon64(int px);
int  cfg64_dock_gap64();
void cfg64_set_dock_gap64(int px);
// 会话策略 / 会话恢复列表（由 session64 读写）
int  cfg64_session_mode64();
void cfg64_set_session_mode64(int mode);
int  cfg64_session_restore64(char* out, int out_max);
void cfg64_set_session_restore64(const char* list);
// ---- ★ P3（Windows 11 风格设置应用）：字体大小档 / 壁纸同步 / 自定义渐变 / 声音 / 默认应用 ----
// 字体大小：渲染字号档（像素 em 高度；14=小 / 16=中（默认，与 font.cpp 的 FONT_SIZE_PX 一致）/ 18=大）
int  cfg64_font_size64();
void cfg64_set_font_size64(int px);
// 桌面 / 锁屏壁纸适应模式"同步"开关：1（默认）= 改桌面就跟着改锁屏；0 = 两者分别设置
int  cfg64_wall_sync64();
void cfg64_set_wall_sync64(int on);
// 自定义渐变两端色（#RRGGBB 文本）+ 开关（1 = 用自定义渐变当桌面壁纸；壁纸文件优先）
int  cfg64_grad_on64();
void cfg64_set_grad_on64(int on);
int  cfg64_grad_a64(char* out, int out_max);
void cfg64_set_grad_a64(const char* hex);
int  cfg64_grad_b64(char* out, int out_max);
void cfg64_set_grad_b64(const char* hex);
// 声音（**没有音频驱动**：这两个值只进内存 + 配置，绝不写硬件；见设置页的打点）
int  cfg64_sound_vol64();
void cfg64_set_sound_vol64(int vol);
int  cfg64_sound_src64();
void cfg64_set_sound_src64(int src);
// 默认应用（按类型/扩展名 -> 应用）：
//   kind: CFG64_DEFK_ELF=0 / VAP=1 / TXT=2 / VIDEO=3
//   值 = 应用短名（"term"/"mypc"/"monitor"/"about"；"" = 不指定）
//   键："ui.def.elf" / "ui.def.vap" / "ui.def.txt" / "ui.def.video"
#define CFG64_DEFK_ELF    0
#define CFG64_DEFK_VAP    1
#define CFG64_DEFK_TXT    2
#define CFG64_DEFK_VIDEO  3
#define CFG64_DEFK_COUNT  4
const char* cfg64_defapp_key64(int kind);          // 非法 kind -> ""
int  cfg64_defapp64(int kind, char* out, int out_max);
void cfg64_set_defapp64(int kind, const char* app);

// ---- ★ P5：桌面交互细节（desktopops64 / explorer64 / settings64 共用）----
// 桌面图标集合："<桌面集合>|<回收站集合>"，如 "0,1,2|"（= 默认三项，跨重启持久化）
int  cfg64_desktop_icons64(char* out, int out_max);
void cfg64_set_desktop_icons64(const char* set);
// 文件资源管理器是否显示系统分区（0 = 隐藏，默认；1 = 显示）
int  cfg64_explorer_show_system64();
void cfg64_set_explorer_show_system64(int on);
