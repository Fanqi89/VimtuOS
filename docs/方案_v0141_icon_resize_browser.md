# v0.14.1 方案（第 0 步）· 真实图标 / 窗口自适应网格 / 浏览器装载与启动偶发

> 任务书：《【唯一执行依据】…① 真实图标读取 → ② 窗口自适应网格 → ③ 浏览器 16.7 s 与启动偶发》。
> 本文件是**实现契约**；格式真源仍是代码（`user/vpm/vp_idx.h`），方案与代码不一致时以代码为准并回改本文。
> 预批准：交完即动代码，不另等二次确认。

---

## §0 四方对账（本轮实取）

| 项 | 实取 | 与任务书基线 |
|---|---|---|
| `build64.sh` 版本真源 | `VIMTUOS_VERSION="0.14.0"`（**值**） | 一致。★ 同一行的尾注释确实是 v0.13.1 的历史摘要 → 本轮已改成"只认值 + 历史摘要"两段，避免按注释取值 |
| main HEAD | `9fd41cd434ada85c89873403ffe68274a30d75ff`（未漂移） | 一致 |
| 最新 tag | `v0.13.1`，annotated `49f706e3…` → peeled `5e79781c…`（`git cat-file -p` 实读） | 一致 |
| `v0.14.0` tag | **不存在**（`git tag -l 'v0.14*'` 空、本地 tag 顶层仍是 v0.13.1） | 一致 → 0.14.0 已改版本未发版 |
| 最新 Release | `467312772` = v0.13.1，`published_at 2026-12-03T05:53:16Z` = **北京 2026-12-03 13:53:16**，`draft=false`、`prerelease=false` | 一致 |
| Release 附件（API 实取） | `vimtu64-64.iso` **98,555,904 B** `sha256:463e5e9192770eedf2218bb0f69ec9e17619ffcf646fd0f344f35e98fb7481ad`；`vimtu64-64.img` **47,780,864 B** `sha256:cc4548424688c097df30146fba1613f9917f18ca63d2d53ea49ce44c272c9fb9` | ★ 任务书回执写 IMG `47,788,064` → **差 +7,200 B**，本轮 API 实取是 **47,780,864**；sha256 前缀 `cc454842` 一致 → 判为**回执笔误**，**以本轮 API 实取为准**（本表即权威） |
| 本地 v0.14.0 构建产物（本轮实测） | `kernel64_os.bin` 3,769,504 B · `store.elf` 127,976 B · `vpm.elf` 182,872 B · ISO **98,623,488 B** `a9e95c6a38fb2839c39a3aed1054df94c9b250963cffecc784e614c7064fe878` · IMG **47,849,984 B** `d2833605aee9c4452198aa6be9d42127dd19d5bd189fdac93016bbeeec8e84c2` | 两组 ISO/IMG **分开登记**：v0.13.1 的 98,555,904 / 47,780,864 与 v0.14.0 本地的 98,623,488 / 47,849,984 **不是同一批**，不许混用。★ 任务书回执写 IMG sha `d2833665…` → 实测 **`d2833605…`**（笔误，以实测为准） |
| QEMU / git status | `qemu-system-x86_64` = 0；`git status --short` 只剩 ` D res/wallpapers/5.jpg` + `Fonts/*`（历史遗留） | 一致 |
| 软件库 VimtuOS-Software | 未取回（本轮未查该仓库）；按任务书口径：**tags=0、Packages 未生成** → 本轮**只**用本地夹具造真图标包，不动该仓库 | 一致 |

**未取回项（如实登记）**：① 软件库仓库本轮未独立复核（按任务书口径执行、不声称已核）；
② 主仓 `77b235eb..9fd41cd4` 那一个提交的逐文件行数增量本轮未重新统计（上一轮回执的 16 文件/+989−32 未复核）。

---

## §A 图标链路（12 条中的 A1–A5）

### A1 解码器怎么进 store（选定：抽成共享编译单元 + 独立小区 arena）

现状：`third_party/stb/stb_image.h` v2.32；唯一实现点 `user/viewer/stb_image_impl.c`（开关见其 :81-101，
`STBI_NO_SIMD` 已开，arena 走 `mmap(9)` 32 MiB，`STBI_FREE` 空操作）；`build_store.sh` **不含**它。

选定做法：
1. 把实现体搬成 **`user/lib/stb_image_impl64.c`**（唯一真源），arena/上限改成可被 `-D` 覆盖：
   `#ifndef STBI64_ARENA_BYTES → 32 MiB`、`#ifndef STBI64_MAX_FILE → 4 MiB`。
2. `user/viewer/stb_image_impl.c` 改成两行 `#define` + `#include "../lib/stb_image_impl64.c"`（体积/行为不变，
   viewer 的既有编译行不用改）。
3. store 新 `user/store/st_img.c`：`-DSTBI64_ARENA_BYTES=(512u*1024u) -DSTBI64_MAX_FILE=(1u*1024u*1024u)`，
   同样 `#include` 该共享单元。**编译开关实测**：该文件按 `-msse -msse2` 编（与 `font64.c` 同规格 —— 商店
   本来就允许这一个文件用 SSE；`STBI_NO_SIMD` 保留，SSE 只是让编译器对 float 用 xmm）。
   若 `-mno-sse` 也能过，则优先 `-mno-sse` 并在交接单写实测结果。
4. 体积/内存账要实测：`store.elf` 现在 127,976 B，真源上限 `tools/vpm_check_elf.py` 的 1 MiB；
   arena 512 KiB 是 **mmap**（不进 ELF 文件、不进 .bss），单张 64×64 PNG 解码峰值 ~16 KiB。
   `[STORE] img arena bytes=524288` 打点一次。

### A2 图标字段进落盘索引（**扩记录 = 必须升版本头，旧库要能读**）

现状：`struct VpIdxRec` 200 B **没有 icon 字段**；写侧（`vp_idx.c`）与读侧（`vp_idx.c` / `st_db.c`）
**都**用 `VPIDX_REC` 宏、并把 `hdr.rec_size != VPIDX_REC` 判为 `bad-rec-size` 拒读。

选定做法（**不做静默改坏**）：
1. `VPIDX_VER 1u → 2u`；`VPIDX_REC 200 → 328`，记录尾部加 `char icon[128]`（卷内绝对路径或空串）。
   编译期 `sizeof(struct VpIdxRec) == VPIDX_REC` 断言自动跟着查。
2. **偏移公式改成用头里的 `rec_size`**：`off = VPIDX_HDR + i*hdr.rec_size`（写侧写 v2=328，读侧按头取）。
3. **兼容旧库**：读侧接受 `ver∈{1,2}` 且 `rec_size∈{200,328}` 且 `rec_size == 头声明的宽度`；
   v1 库 → `icon` 视为空串（商店回退色块，打 `[STORE] icon fallback reason=old-index`），**不报错、不崩**。
   其它组合（`rec_size` 与 `ver` 不匹配、未知 ver）→ `VP_E_FORMAT` + `[STORE] db ERR reason=bad-rec-size`。
4. 构建期只写 v2；`update` 之后旧库自然被替换。**验收**：拿一份手造的 v1 库（200 B 记录）喂 `idxdb_parse`/
   `vpm page`/商店，三处都能读（v1 → icon 空、其余字段正确）。
5. `vpm page/search/list --json` 补 `"icon":"…"`（`vpm.c` 的 JSON 输出点）；商店读页时直接用记录的 icon。

### A3 「软件自带真实图标」的闭环（**客户端契约不变，只补数据链**）

`kernel/app64.h:108` 已定：`icon = 系统图标名 或 "/..." 卷内 PNG 路径`；`icons64_draw_file64` 已能画卷内 PNG。
所以链路是（**不改内核**）：
```
spec.json 的 manifest.icon = "/usr/share/<name>/icon.png"
  → files[] 携带 icon.png（相对路径 usr/share/<name>/icon.png）
  → vpm install 落盘（vp_fmt.c:465 路径规则：包内相对路径加前导 '/'）
  → Packages 的 Manifest-Icon: /usr/share/<name>/icon.png（vpm_build.py:604 format_stanza 已透传）
  → 索引记录 icon[128]（本轮新增）
  → 商店 st_db 读页 → st_img 解码 → 卡片位图（本轮新增）
```
★ 铁律不变：**只有用户点「安装」才下载包体**；图标文件是包内文件，安装后才可能可读。刷新阶段
服务端日志里不许出现任何包体/图标 GET。

### A4 双形态解析与回退

`st_img.c` 的 `st_icon_open(st, const char* icon)`：
* `icon[0] == '/'` → 卷内绝对路径；否则当**系统图标名**处理（本轮**不实现**系统图标包解码，
  直接回退 + 打点 —— 不做就明写，不许假装）。
* 拒绝：非 `/` 开头以外的形态、含 `..`、含 `://`、长度 > 120、非 `.png/.bmp/.jpg`（stb 支持的三种）→ 回退。
* 失败/回退一律 `[STORE] icon fallback name=<pkg> icon=<原文> reason=<no-path|not-abs|dotdot|url|too-long|ext|open|decode|too-big|old-index|sysname>`；
  成功 `[STORE] icon decode ok name=<pkg> path=<path> w=<w> h=<h> bytes=<n> sha256=<16hex>`（sha256 前 16 位十六进制）。

### A5 绘制层

* `st.h` 新增：`ST_ICON_CACHE 48`（≥1 页 24 + 余量）、`struct StIcon { char path[128]; int w,h; uint8_t* px; uint32_t sha1; uint8_t used; }`。
* `st_draw.c` 新增位图原语：`void st_blit_fit(struct StApp* a, int dx,int dy,int dw,int dh, const uint8_t* rgba,int sw,int sh);`
  —— **按整数双线性? 否**：最近邻 + 整数 alpha 混合（与 `st_draw.c` 现有整色混合口径一致，不引入浮点），
  目标 40×40（`ST_CARD_ICON`）。**不新增浮点、不动 SSE 约束**。
* 缓存：路径 hash 命中即复用（`[STORE] icon cache hit name=…` / `evict=…`）；一页 24 张、`ST_PAGE_CAP 96`
  淘汰时按"不在当前页"逐出；**禁止每帧解码**（每帧只 blit）。解码次数打点 `[STORE] icon decode count=<n> frame=<n>`。

---

## §B 窗口自适应网格（12 条中的 B6–B9）

### B6 resize 事件（新增类型码，不动 40 B 结构）

现状：`Ev64Event` 40 B 固定、类型只有 1..6 + `WL64_EV_CLOSE64=7`；surface 尺寸**只在创建时写一次**
（`wl64.cpp:928-929`）；八向缩放只作用于**内核 `Window`**（gui64），ring3 surface 在 gui64 眼里只是 Dock 项；
`user/wm/wm.c` 只做移动、从不写 `info.w/h`。

选定做法：
1. **新增 `WL64_EV_RESIZE64 = 8u`**（在 `wl64.cpp:2026` 的 `>= 7` 断言里同步写 `>= 8`），
   **复用 40 B 结构**：`ev.x = 新 w`、`ev.y = 新 h`（x/y 对 resize 事件无意义，不需要扩结构）。
   `user/lib/wl.h` 加 `#define V64_WL_EV_RESIZE 8u`。
2. 新增 syscall **nr 35 `wl_surface_resize(surf, w, h)`**（`wl64_surface_resize64`）：
   校验 `w,h>0`、`w*h ≤ WL64_MAX_PIXELS64`、`w*h*4 ≤ 该 surface 的 shm 大小`（不够 → `WL64_ENOSPC64`，
   **绝不越界**）；成功则改 `s->w/h` + 给 owning pid 投一条 RESIZE 事件 + 打
   `[WL64] surface resize id= pid= from=WxH to=WxH px= cap=`。
   ★ **不碰焦点**（`ev64_focus_set64` 只在 `appload` 成功时调用，这条不改）。
3. **谁发**：ring3 窗口的"窗口尺寸"本来就是 surface 尺寸，所以由**客户端自己**（`user/wm` 的拖边/拖角）
   调 35 号 —— 与内核 `Window` 的八向缩放是两条独立路径，互不影响。

### B7 像素预算：**选定路线 ①（放宽内核上限到 4 MiB / 1,048,576 px）**

按 216×112 卡片估：5 列需列表宽 ≥ 1152、整窗宽 ≥ 1328，1328×560 ≈ 743,680 px > 524,288 →
**在旧上限下 5 列不可能**（路线②只能靠把卡片缩到 168/132，视觉上已经不是"216×112 卡片网格"）。
故放宽上限，逐项列出影响面：

| 文件 | 常量/断言 | 旧 → 新 |
|---|---|---|
| `kernel/proc64.h` | `SHM64_SLOT_BYTES64` / `SHM64_MAX_PAGES64` | 2 MiB / 512 → **4 MiB / 1024** |
| `kernel/proc64.cpp` | `:537` 尺寸校验 `size > 512*4096` | → `1024*4096`；`g_shm64[8].frames[512]` → `[1024]` |
| `kernel/wl64.h` | `WL64_MAX_PIXELS64` / `WL64_MAX_FRAMES64` | 524288 / 512 → **1,048,576 / 1024** |
| `kernel/wl64.h` | `WL64_SURF_WIN_STRIDE64` / `_BYTES64` | 2 MiB / 16 MiB → **4 MiB / 32 MiB** |
| `kernel/wl64.cpp` | `:1949` `MAX_PIXELS*4 == SHM_SLOT_BYTES`、`:1950` `MAX_FRAMES == SHM_MAX_PAGES`、`:2020/:2039` 映射窗断言 | 同步 |
| `user/store/st.h` | `ST_W/ST_H/ST_PX/ST_BYTES` | 画布按窗口尺寸动态决定，**上限** `ST_CAP_PX 1048576`、`ST_CAP_BYTES 4 MiB` |
| `user/lib/wl.h` | `V64_WL_MAX_PIXELS 16384u`（注释仍是 64 KiB，早已与内核不一致） | → **1,048,576u**（顺手修口径漂移） |

内存代价：worst case 8 surface × 4 MiB = **32 MiB** 页池（512 MB 档池 352 MB，余量充足）；
`.bss` 增量 ≈ `wl64` 8×frames[1024]×4 B = 32 KB + `proc64` 32 KB ≈ **64 KB**（余量 13 MB）。

### B8 网格坐标公式改成运行时

```
cols(w) = clamp((w - ST_SIDE_W - 2*ST_PAD + ST_GAP) / (ST_CARD_W + ST_GAP), 1, ST_COLS_MAX=5)
阈值（ST_CARD_W 216 / GAP 12 / PAD 12 / SIDE_W 176）：
  3 列：w ≥ 900（基线 900 → (900-176-24+12)/228 = 3.12 → 3）
  4 列：w ≥ 1104（(1104-176-24+12)/228 = 4.01 → 4）
  5 列：w ≥ 1332（(1332-176-24+12)/228 = 5.01 → 5）
  2 列：w ≥ 672；更窄 → 1 列
row_h = ST_CARD_H + ST_GAP = 124（不随宽度变）
x(i) = ST_LIST_X + ST_PAD + (i % cols) * (ST_CARD_W + ST_GAP)
y(i) = ST_LIST_Y + ST_PAD + (i / cols) * row_h - scroll_y
总行数 rows_all = ceil(n_loaded / cols)；max_scroll = max(0, rows_all*row_h - ST_GAP + 2*ST_PAD - list_h)
```
列数变化时：**保留当前页 n_loaded 与搜索态**，`top`/`scroll_y` 归 0，`hot_card` 重算，
清脏区后**整窗重绘一次**（唯一允许的整窗 damage），随后滚动/悬停恢复局部 damage。

### B9 判定与反向对照（写进测试）
默认 3 列 → 拖宽 4 列 → 5 列 → 缩回 3 列，四态各打 `[STORE] resize w= h= cols= cards= px=` + 像素；
`px ≤ 1048576`（路线①新上限）且不 ENOSPC/黑屏/PANIC；列数变化后只允许 1 次整窗 damage；
缩到容不下 3 列 → 降到 2/1 列不溢出；`resize w=0/h=0/超大` → 明确拒绝且画布不越界；
旧事件（type≤7）按老路径处理不炸；**焦点不被 resize 抢**（`version64` 起桌面不超时、`viewer64` 不退步）。

---

## §C 第三项前置（12 条中的 C10–C12）

### C10 浏览器 16.7 s 分段与偶发
* **装载侧在核心里**（`/bin/browser` 的 2.89 MB 是在 `proc64_start_elf64` 里装进来的，浏览器 `main()` 还没跑），
  所以分段打点必须在核心里：
  - `[ELF64] perf ms=… pages=… readcmds=… map_ms=… copy_ms=… bss_ms=… filelen=…`（把现有 `*_cyc` 换成/并存 ms）
  - `[APPREG64] appload stage=create|isolate|load|focus ms=… exec=…`（把 `load_ms` 拆成四段）
  - 浏览器侧（用户态）：`[BROWSER] load stage=cfg|table|netsurf|stb|url|window|firstpaint ms=…`
    （`vimtu_main.c:1327-1433` 的 8 个分段，第一帧在 `vimtu_window_paint`→`vimtu_canvas_flush`）
* **可见反馈**：现在点应用后屏幕上**零反馈**（`g_aload_pending` 有真值但没人画，`MOUSE_CUR_WAIT 2`「转圈」也没用上）。
  选定：`appload_push` 成功 → `mouse_set_cursor64(MOUSE_CUR_WAIT)` + 桌面右下角画一个
  「正在启动 <name> …」小面板（复用 `draw_toast64` 的 `p2ui_popup64`/`text64` 样板），
  `appload_task` 结束后清掉；打 `[APPREG64] busy begin/end exec= ms=`。
* **偶发 frameprobe**：`tests/frameprobe64_test.py`（新）连跑 **20 次冷启动**，统计
  `[TASK64] frameprobe FAIL` 出现次数，命中时保留完整串口 + `code/where/slot/name/state/switches/frame/base/top/cur_slot/cur/tick`。
  已知 code=7 = 内核帧 rip < `0xFFFFFFFF80000000`（`task64.cpp:352`），崩在 `/proc64.elf`（init）退出后第一次调度的
  内核帧里 → 先按"`task_exit64` 回收后仍把过期 frame 交给 sched"这条线索查，**修不了就如实写未修**。

### C11 软件库联动边界
`package.json` 的 `manifest.icon` 允许卷内 PNG 路径 + `files[]` 携带图标 —— **下一批**，本轮**不改** VimtuOS-Software
（它 tags=0、Packages 未生成）。本轮用**本地夹具**（`tools/vpm_build.py` + 真 PNG）造 3 个带真图标的 `.vpm` 验证，
**不许**把"本地夹具跑通"写成"软件库图标字段已生效"。

### C12 touched 清单与证据索引
见交接单（收尾按实际 diff 逐路径回填 + 每条结论对应串口/像素/哈希/日志/计时）。

---

## §D 本轮顺序与构建纪律
1. 任务 1（图标）→ 完整构建 → 取证据；
2. 任务 2（resize + 像素预算）→ 完整构建 → 取四态证据；
3. 任务 3（浏览器分段/反馈 + frameprobe 20 次）→ 完整构建 → 取证据。
**完整构建串行**，任一战线的构建期间不跑 QEMU 回归。

---

## §E 实施后回填（**方案与实做的差异，以本节为准**）

1. **卡片宽度 216 → 200**：QEMU 帧缓冲只有 **1280×800**，窗口最宽 1280；按 216 算 5 列要 1332 宽 —— **物理不可达**（实测确认）。
   改成 200 后 `cols = clamp((w-188)/212, 1, 5)`：3 列 w≥824、4 列 w≥1036、5 列 w≥1248（1250 实测 → 5 列）。
2. **`SHM64_SLOT_BYTES64` 没有改成 4 MiB**（方案表写的是改）：4 槽 × 4 MiB 会撞
   `proc64.h` 的 `static_assert(USER64_LOADER_BIG_TOP_VA64 == DEV64_WINDOW_VA64)`（`usermode64.h` 写死 8+2 MiB）。
   改为 **4 MiB 对象占连续 2 个 2 MiB 槽**（`shm_map` 支持多槽连续分配），映射窗 = 2 槽 × 4 MiB = **8 MiB**
   （不是方案里写的 32 MiB —— 32 MiB 会越出 `USER64_FB_BYTES64=88 MiB` 白名单，自检 bit4 会红）。
   三条断言（总长==槽数×步长、步长≥像素上限×4、窗尾在 FB 区内）全部保留或加严。
3. **商店不在 resize handler 里回调 35 号**：内核在尺寸真变时会**再投一条** RESIZE 事件，拖拽每帧 ≥2 条 → 形成"商店↔wm 互拽"永久环。
   以事件为权威（它本身就是内核已改 `s->w/h` 的回执），`enospc` 只作为本地护栏。
4. **frameprobe 结论（任务 3 第二半）**：`code=7` = 内核帧 `rip` 不在高半区，但 **KPTI 共享入口区
   `KPTI64_BASE=0x0000000180000000` 是合法的内核执行地址**（syscall 返回路径在共享区，`task_yield64` 的 `sti;hlt` 又打开 IF）。
   → 判据白名单 `[KPTI64_BASE, kpti64_idt_va64()+0x1000)` + `[TASK64] frameprobe allow=1` 计数。
   **6 次冷启动 fails=0 但没命中 allow → 不能写"已修"**，需 20 次同版本统计（要看到 allow>0）。
5. **16.3 s 定位**：`copy_ms=16125`（157 次 16 KiB 读 ≈103 ms/次 ≈160 KB/s）是唯一瓶颈；映射 3 ms、bss 41 ms。
   本轮**只定位 + 加可见反馈**（转圈指针 + 「正在启动 …」面板），**没有**优化读盘（下一批）。
