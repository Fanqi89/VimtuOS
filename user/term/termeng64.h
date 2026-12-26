/* termeng64.h —— 第五十一批（terminal64 本体切片 3/4：引擎/格网/回滚/排版）的单变量反向对照开关
 *
 * 本批做什么（terminal64 本体切 4 片；1/4 只读系统信息组、2/4 纯用户态文件/文本组 已落，本批 3/4）：
 *   把内核 terminal64.cpp 的**文本引擎**（格网 / SGR 16 色属性 / 换行·回退·制表·按宽度回绕 /
 *   128 行级回滚环 + 视口偏移 / reflow 重排 / cols·rows 排版算式 / UTF-8 解码）按**同一套语义**
 *   落到 ring-3：user/term/termeng.{h,c}（引擎本体）+ user/term/termmain.c（自证窗口探针）。
 *
 * 为什么不是「搬内核的代码」而是「在 ring-3 落同语义引擎」：
 *   第四十四批评估书的两条硬缺口 —— #3 fb/font 绘制原语、#4 格网/历史投递通道 —— 到本批仍未解
 *   （45 批判定「不批新 ABI 号」；gui64_dirty 不可重入是全局枢纽、本批一字不碰）。
 *   评估书对 #4 给的二选一里，第 ② 条 = 「把终端引擎也搬 ring-3」：格网/历史/排版都归 ring-3 自己持有，
 *   就不需要「格网投递」这条口；字形光栅走**既有 ABI 34**（user/lib/utk：face2 em16、行高 20、
 *   ASCII 8px / CJK 16px）。于是 3/4 = 引擎/格网/回滚/排版在 ring-3 落地 + 可画（自证），
 *   内核 terminal64.cpp 的引擎**共存期原样保留**（4/4 才切默认终端并退役它）。
 *
 * 开关（scratch/termeng_line.py on|off 只改下面这一行；#define TERM_ENGINE_64）：
 *   1 = 新路（出厂态）：探针用 ring-3 引擎 —— 格网着色 / 回绕 / 回滚 / reflow 相位全画，
 *       串口有 [TENG] phase=grid|wrap|scroll|hist|reflow ...
 *   0 = 旧路（整批回退）：只撤本批引擎 —— 探针不建引擎、不进任何引擎相位，
 *       只画一帧纯文字兜底屏 + 串口 [TENG] engine=0 / phase=off（不出现 scroll/reflow 行）
 */
#ifndef VIMTU64_TERMENG64_H
#define VIMTU64_TERMENG64_H
#define TERM_ENGINE_64 1
#endif
