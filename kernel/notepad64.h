// notepad64.h - 内核内 GUI 记事本（把"文本查看器"升级成"文本编辑器"）
//
// 定位：不是 IDE，只做记事本那一档能力 —— 插入/删除/上下左右/Home/End/翻页、
//   Ctrl+S 保存、Ctrl+N 新建。渲染沿用资源管理器预览那套"按客户区宽度算列数 + 折行"，
//   但**独立实现**在本模块里（explorer 的 prev_* 静态函数一个字都没动，它是回退路径）。
//
// 缓冲与上限：
//   * 静态缓冲 **256 KiB**（放 .bss，不进内核镜像）；超过的文件**如实拒绝**（打
//     `[NOTEPAD] too large …` 并弹窗说明），绝不截断后偷偷保存；
//   * 记录 len 与 dirty；caret 是**字节偏移**，状态栏的列号按**字符**计（UTF-8 边界安全）。
//
// 打点（自动验收 grep；格式勿改，每行一次 write）：
//   [NOTEPAD] open path=<path> bytes=<n> lines=<n> ok=<0|1>
//   [NOTEPAD] new cap=<bytes>
//   [NOTEPAD] edit key=<ins|back|del|enter|tab|left|right|up|down|home|end|pgup|pgdn> pos=<n> len=<n> dirty=<0|1>
//   [NOTEPAD] caret pos=<n> line=<n> col=<n>
//   [NOTEPAD] save path=<path> bytes=<n> ok=<0|1> reason=<none|readonly|space|io|too-large>
//   [NOTEPAD] too large path=<path> bytes=<n> cap=<n>
//   [NOTEPAD] close dirty=<0|1>
#pragma once
// 打开已有文件（path = 卷内绝对路径，与 fs64_* 同一口径 —— 作用在**当前卷**）。
// 已有一个记事本窗口时复用它（换文件，与旧的预览窗口行为一致）。
// 返回 >= 0 = 窗口槽 id（gui64 的 window_id，Dock/任务管理器用的是同一个号）；
//      < 0 = 失败码：
//        -1 = 参数非法 / 路径读不出来（**调用方应回退到只读预览**）
//        -3 = 建窗口失败（gui64 没有空槽）
// ★ 超长文件（> 256 KiB）**不是**失败返回：文件内容一个字都不装载（打
//   `[NOTEPAD] open … ok=0` + `[NOTEPAD] too large …`），窗口照建/照复用并弹窗
//   "文件太大，记事本最多 256 KiB" —— 这样用户看得见原因（回退到预览就只有一屏，
//   没有任何提示）。此时缓冲区为空且**没有路径**，Ctrl+S 只会落到 untitled.txt，
//   绝不截断原文件。判"确切装载了什么"请读 `[NOTEPAD] open … ok=` 那行。
int  notepad64_open64(const char* path);
// 新建空白文档（未命名；保存时落到 /home/vimtu/Documents/untitled.txt）。
// 返回同上（>= 0 = 窗口槽 id，< 0 = 失败码）。
int  notepad64_new64(void);
// 记事本窗口是否还活着（1 = 活着）。资源管理器判重用。
int  notepad64_is_open64(void);

