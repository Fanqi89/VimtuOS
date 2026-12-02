// input.h - PS/2 键盘与鼠标驱动接口
#pragma once
#include <stdint.h>

// 键盘
void kbd_init();
void kbd_irq();                 // IRQ1 处理
bool kbd_pop_char(uint8_t* c);  // 取一个已转换字符（含 Shift/Caps）
bool kbd_pop_raw(uint8_t* sc);  // 取原始扫描码
bool kbd_has_char();
bool kbd_win_pressed();         // Win 键按下（E0 5B/5C）
void kbd_consume_win();
// Ctrl+Shift+Esc：打开任务管理器（边沿触发；GUI 读取后 consume）
bool kbd_tm_hotkey();
void kbd_consume_tm_hotkey();
void kbd_drain();               // 清空键盘队列（重启的停止阶段丢弃输入）
// ★ 修复（③/⑤用）：键盘"按键解码完成"事件的单调计数（kbd_push 的唯一出口计数）。
//   中性信号：谁在读走这些键、有没有人读，都不影响它。启动期的 EDIT64 演示用它判断
//   "有没有外部驱动在注键"（没人注键就不该把每一相都等满超时）；开机动画用它做"任意键跳过"。
uint32_t kbd_events64();

// ★ 批次 J 新增：特殊键码（复用键盘字符队列，与方向键 NAV_* 的 0xFB..0xFE 同一约定；整段现在占 0xF5..0xFA）
//   为什么要有：Delete / F2 不是可打印字符，旧表里解码成 0（被直接丢掉），文件管理器拿不到。
//   注意：Ctrl+字母仍然按老口径**折成控制字符**（Ctrl+A=0x01、Ctrl+C=0x03、Ctrl+X=0x18、Ctrl+V=0x16），
//   所以应用要判 Ctrl 组合就认这些控制码；kbd_ctrl_pressed() 只是把修饰键状态暴露出来（供 Ctrl 点选）。
#define KBD_KEY_DELETE 0xFAu    // Delete（扫描码集 1 的 E0 53）
#define KBD_KEY_F2     0xF9u    // F2（扫描码 0x3C）
//   PageUp / PageDown（扫描码集 1 的 E0 49 / E0 51）与方向键同一约定：落在 0xF7/0xF8。
#define KBD_KEY_PAGEUP   0xF8u  // ★ P2：PageUp（日历切年）
#define KBD_KEY_PAGEDOWN 0xF7u  // ★ P2：PageDown（日历切年）
// ★ 阶段一·键盘死角：Home / End（扫描码集 1 的 E0 47 / E0 4F）。特殊键码整段现在占 0xF5..0xFA：
//   0xF5 END / 0xF6 HOME / 0xF7 PAGEDOWN / 0xF8 PAGEUP / 0xF9 F2 / 0xFA DELETE。
//   ★ 为什么只能是 0xF5/0xF6：0xF0..0xF4 已被 kernel/explorer64.cpp:395（UTF-8 首字节判断）与
//     kernel/theme64.cpp:553-557 当**字符**用 —— 占了会把那些路径的字节判据撞坏。
//   ★ Insert（E0 52）**不送**：仅剩的空位是 0xF4，而它正是上面说的冲突位；宁可不送，不占字符位。
#define KBD_KEY_END      0xF5u  // ★ 阶段一：End（E0 4F；user/lib/vimtu64.h 的 V64_KEY_END 同值）
#define KBD_KEY_HOME     0xF6u  // ★ 阶段一：Home（E0 47；user/lib/vimtu64.h 的 V64_KEY_HOME 同值）
bool kbd_ctrl_pressed();        // Ctrl 当前是否按下（读修饰键状态；不做边沿、不消费）
bool kbd_shift_pressed();       // Shift 当前是否按下（同上）
// ★ 给 USB HID 键盘（kernel/usb64.cpp）用：把一个 PS/2 集 1 扫描码（含 E0 前缀就分两次调）
//   投进**同一个**按键环形队列 —— 复用 Shift/Ctrl/Alt/Caps、方向键 NAV_*、Win 键标志
//   (E0 5B/5C) 与 Ctrl+Shift+Esc 热键的全部逻辑。桌面外壳（gui64.cpp）因此一行都不用改。
void kbd_inject_scancode(uint8_t sc);

// 鼠标
void mouse_init();
void mouse_irq();               // IRQ12 处理
int  mouse_get_x();
int  mouse_get_y();
void mouse_set_pos(int x, int y);   // GUI 将光标限制在屏幕内时写回
void mouse_set_bounds(int w, int h);   // GUI 设定屏幕边界：光标会被驱动钳制在界内
uint8_t mouse_get_buttons();    // bit0=左, bit1=右, bit2=中
bool mouse_has_event();
void mouse_clear_event_flag();

// 鼠标按钮事件（按下瞬间）
bool mouse_button_pressed(int btn);   // 0=左 1=右 2=中
void mouse_consume_pressed(int btn);
// ★ P5：左键**释放**事件（帧采样会漏边沿：双击/拖拽结束必须用事件计数，不用按钮位比对）
bool mouse_button_released64(int btn);
void mouse_consume_released64(int btn);

// ★ 批次 L：最近一次**左键按下包到达**时刻（ticks64() 的 tick 值；还没按下过 = 0）。
//   双击判定请用它，不要用 GUI 回调时刻：一帧重绘/调度延迟会把"用户的双击"误判成两次单击。

//   （实测：宿主负载高时两次按下包在 200ms 内到达，GUI 回调却被拖到相隔 >500ms。）
// ==================== ★ 批次 P2：Caps / 中英指示 / 滚轮 ====================
// 背景（需求原文）：键盘补充 = Caps 切换大小写、Shift 切换中/英（**无中文输入法时指示只显示"英"**，
// 中文输入法后期）；二级弹窗还要鼠标滚轮（日历切月 / WiFi 列表滚动）。
//
//   * Caps：kbd_map/kbd_map_shift 之后统一走"Caps 反转 Shift 对字母的作用"（Caps 开 + Shift = 小写），
//     kbd_caps_on() 让 UI（开始菜单搜索框等文本输入处）能画出 Caps 指示灯；
//   * 中/英：lang 只有两个值，没有输入法时恒为 0（"英"）——**不假装有中文输入法**；
//     kbd_shift_toggles64() 是 Shift 按下边沿计数（指示器用它显示"Shift 切换中/英"这条需求确实接上了）；
//   * 滚轮：PS/2 鼠标默认只报 3 字节包，这里在 mouse_init 里做 **Intellimouse 4 字节包握手**
//     （采样率 200/100/80 魔数 + 读设备 ID），设备回 ID=3 才切 4 字节包；否则老实留在 3 字节。
//     QEMU monitor `mouse_move dx dy dz` 的 dz 就走这条链路（自动验收靠它）。
bool     kbd_caps_on();              // Caps Lock 当前是否点亮
int      kbd_lang64();               // 键盘语言指示：0 = 英 / 1 = 中（无输入法时恒 0）
int      kbd_ime_available64();      // 0 = 没有中文输入法（指示器只显示"英"，不假装）
uint32_t kbd_shift_toggles64();      // Shift 按下边沿累计（"Shift 切换中/英"的接线证据）

int      mouse_wheel_mode64();       // 1 = 4 字节包（滚轮可用）/ 0 = 3 字节包（设备不支持）
int      mouse_pop_wheel64();        // 取走累计滚轮增量（上滚 > 0、下滚 < 0；无增量 = 0）

// ==================== ★ P5：光标形状（需求原文：窗口边缘/四角、文本输入框、程序加载中、其余默认）====================
// 状态放在驱动层（input.cpp），**切换在桌面外壳**（gui64.cpp 按命中区域调 mouse_set_cursor64）——
// 这是需求原文要求的分工。形状变化时会打点：
//   [INPUT64] cursor shape=<name> prev=<name>
//   name ∈ arrow | text | wait | size-h | size-v | size-d1 | size-d2 | move
#define MOUSE_CUR_ARROW  0    // 普通箭头（默认）
#define MOUSE_CUR_TEXT   1    // 文本 I 形（输入框上）
#define MOUSE_CUR_WAIT   2    // 转圈（程序加载中）
#define MOUSE_CUR_H      3    // 左右拖动箭头（左/右边缘）
#define MOUSE_CUR_V      4    // 上下拖动箭头（上/下边缘）
#define MOUSE_CUR_D1     5    // 对角箭头（左上 - 右下）
#define MOUSE_CUR_D2     6    // 对角箭头（右上 - 左下）
#define MOUSE_CUR_MOVE   7    // 四向移动
void        mouse_set_cursor64(int shape);      // 外壳切换；变化时打点（同一形状重复设置不打点）
int         mouse_get_cursor64();
const char* mouse_cursor_name64(int shape);
// ★ P5：Ctrl+Shift+<字母> 的**按键时刻**修饰键状态（外壳稍后取走）。
//   为什么要有：外壳（gui64）处理按键时，QEMU sendkey 的"松开"可能早就到了 ——
//   kbd_ctrl_pressed() 已经变回 false，于是"Ctrl+Shift+W"这种组合热键会被漏掉
//   （实测：客人空闲时能命中，忙一帧就 0 命中）。这里在**按键那一刻**把字母记下来。
//   语义：1 = 有一个待处理的 Ctrl+Shift+字母（*out = 大写字母）；取走即清空。
bool kbd_ctrl_shift_char64(char* out);
uint32_t mouse_press_tick64();
void mouse_drain();                   // 清空按键/事件状态
