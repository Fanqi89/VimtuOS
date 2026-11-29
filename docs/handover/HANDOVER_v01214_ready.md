# HANDOVER v0.12.14 · ready —— 浏览器中文（ABI 34）+ 拖拽=移动 + IDE 装载 PIO 提速

- 日期：2026-11-29
- 版本串：`0.12.14`（`build64.sh` 唯一真源）
- 本单性质：**收尾封存单**。三项遗留（交接单 §9 的 1/2/3 位）全部落地；
  其中"IDE 装载 18 s"只做到 **−9.6%（16.2 s）**，2 s 目标**未达成**，结构性方案见 §3.3。
- 关联单：`HANDOVER_v01213_15fix_ready.md`（用户 15 项批修）
- 关联需求：交接单 §9 第 1/2/3 项（浏览器中文 → 拖拽/滚动条打磨 → 装载提速）
- **已发版**：tag `v0.12.14` · Release 见本单 §6（附件 ISO/IMG + 旧版附件未动核对）

---

## 0. 【必读】这一轮的三条经验

1. **"字形没有"和"编码错了"是两回事。** 中文页面整页横线，第一反应是"字体没装/没中文面"，
   实际是**浏览器只有 ASCII 预烘字模**（`wm_ttf.h`）；补上内核字形后仍不显示中文，第二层
   原因才是 `<meta charset>` 缺失 —— UTF-8 字节被当 Latin-1 解析，`中`（E4 B8 AD）变成
   `ä`(0xE4) `¸`(0xB8) `­`(0xAD) 三个拉丁字符。**先看日志里的码点**（本文 §1.4 的
   `[BROWSER] cjk cp=0x…`），一眼就能分开这两层。
2. **"拖拽变成复制"不一定是拖拽代码写错，而是"源卷"这个参数取错了。**
   `desktopops64_add_file64` 拿 `fs64_current_vol64()` 当源卷，而"移动"实现里只有
   源卷 == 系统卷才 `rename`，其余走 `copy+unlink`；`unlink` 一失败就留副本。
3. **同一份代码在 IDE 上慢，先量"每字节成本"，再谈算法。**
   `[ELF64] perf` 早就指出 `copy_cyc` 占 99.5%；这轮把它从"256 次 `inw`"降到"一条 `rep insw`"，
   只快了 9.6% —— 因为 TCG 下 `rep` 内部也是逐次调设备 helper。**瓶颈是"512 B/扇区 × 256 次端口访问"
   这个量级本身**，不是指令写法。

---

## 1. 浏览器中文字体（交接单 §9 第 1 位，已交付）

### 1.1 现场与三层根因
| 层 | 现象 | 根因 |
|---|---|---|
| ① 字形来源 | 中文页面整页都是短横线 | `/bin/browser` 的字形只有**构建期预烘**的 ASCII 4-bit 字模（`user/wm/wm_ttf.h`，`tools/wm_titlefont_win.py` 生成）；`vimtu_font_glyph()` 对非 ASCII 直接 `return false` → `vimtu_canvas_text()` 画一个 6×1 短横当缺字 |
| ② 编码 | 补上字形后仍不显示中文，串口里码点是 `0xE4/0xB8/0xAD` | 内置 `data:` 页**没有 `<meta charset>`**，HTML 解析按 Latin-1 处理，`中`(E4 B8 AD) 被拆成三个拉丁码点 |
| ③ 首页 | 每次打开都是英文错误页 | `DEFAULT_URL = https://example.com/`，本机 TLS/DNS 链路不保证通，watchdog 也只在"完全没内容"时才切内建页 |

### 1.2 内核侧：自有 ABI **34 `text_raster64`**
- 实现：`kernel/syscall64.cpp` 的 `sc64_text_raster64()` + 原生 `int 0x80` 分发 `case 34`；
  ABI 文档 `kernel/syscall64.h` 的 `SYSCALL64_TEXT_RASTER_NR64` 段；user 侧 `user/lib/wl.h`
  的 `V64_NR_TEXT_RASTER` / `struct v64_text_req`。
- 请求结构（固定布局，内核**逐字节**取并自校验，不信任调用方的 NUL）：
  ```
  u64 out_ptr;  i64 stride, out_w, out_h, in_len, flags;  char in[192];
  ```
- 语义：**与 `font_raster_text64` 逐式相同** —— 左上角 = em 框顶端、只写 8-bit 覆盖率、
  不写屏幕、不动裁剪框；唯一副作用是 `font_select(2)`（与内核 UI 正文同一条查询链，
  汉字自动落到 CJK 面，不会豆腐块）。
- 返回：实际宽度（0..out_w）；`-2` = 指针/几何越界，`-5` = 参数非法
  （`in_len ∈ [0,191]`、`out_w ∈ [1,512]`、`out_h ∈ [1,48]`、`stride ≥ out_w`）。
- 取证行（前 3 次，**别删**）：
  ```
  [TEXT64] raster n=1 bytes=3 w=16 ink=81 cp=0x0000000000004E2D geom=24x24
  ```
  `ink` = 覆盖率非零的像素数 —— **真字形才有几百个**，"缺字/没画"必然是 0。这是本项的第一手判据。

### 1.3 浏览器侧（ring3）
- `user/browser/vimtu_abi.h`：新增 `V64_NR_TEXT_RASTER 34` 与 `struct V64TextReq`
  （与内核逐字段一致；浏览器**不 include `user/lib/wl.h`**，这个本地 ABI 头才是它的惯例）。
- `vimtu_font.c`：新增 64 槽 CJK 缓存（`24×24 × 8-bit ≈ 576 B/槽`，共 ≈37 KB BSS），
  键 = 码点；`vimtu_font_glyph()` 对非 ASCII → `cjk_slot_get()` → 命中直接返回，
  未命中调一次 34 号；内核回 `w<=0` 就 `return false`（画缺字块，**不假装有字形**）。
  同时导出 `vimtu_font_advance_cp(fstyle, ucs4)`：ASCII 9px / 其它 18px，都乘整数倍率。
- `vimtu_canvas.c`：`draw_glyph()` 支持 `depth`（4 = 预烘 nibble，8 = 内核字节），
  混合数学完全一致；`vimtu_canvas_text()` 的 pen 推进改用 `advance_cp`。
- `vimtu_layout.c`：`width` / `position` / `split` 三处循环都改成**按码点**取 adv
  （与 canvas 同一个函数）——否则"量出来 800px、画出来 700px"，中文行尾会重叠（v0.12.6 踩过）。
- `vimtu_main.c`：
  * `FALLBACK_HTML` 加 **`<meta charset="utf-8">`**（② 的修复），并加两段中文
    （既是给用户看的，也是本项的现场判据）；
  * **无 argv 时首页 = 内建页**（不再默认 example.com），打点 `[BROWSER] home=builtin len=…`；
    要访问外网仍可在地址栏输入 URL 或带 `argv[1]` 启动。

### 1.4 取证（本机实测）
```
[TEXT64] raster n=1 bytes=3 w=16 ink=81 cp=0x0000000000004E2D geom=24x24   ← 中
[TEXT64] raster n=2 bytes=3 w=16 ink=92 cp=0x0000000000006587 geom=24x24   ← 文
[TEXT64] raster n=3 bytes=3 w=16 ink=74 cp=0x0000000000006E32 geom=24x24   ← 渲
[BROWSER] cjk cp=0x4E2D len=3 w=16 …（染/：/这/一/段…逐个码点）
```
- 屏幕判据：文字带（屏幕上部 10%~55%）落墨**总墨量 8,998 px**；
  若中文仍是短横替代块（每字 6px × 30 字）最多 ~180 px。
- 截图：`docs/images/v01214_browser_cjk.png`。
- 探针：`v1214_browser_cjk.py`（scratch）**7/7 PASS**。
- 回归：`version64` 8/8、`dragdrop64` 53/53、`fileops64` 117/117、`explorer64` 91/91 全绿。

### 1.5 遗留（如实）
- CJK 缓存**只按码点**做键（不带内核 em 尺寸）。浏览器不改全局字号，所以现在没问题；
  若以后让浏览器跟随"设置里的字号"，**必须连带清这份缓存**。
- 大字号仍是**整数倍最近邻放大**（scale 1..3）——内核 `font_set_size64()` 钳在 12..18 px，
  没法给 48 px 的真字形。要做亚像素/多档真字形，得让内核支持按请求尺寸光栅化（新一批）。
- 中文**换行/断行**仍按"每个码点一个格子"的等宽模型（NetSurf 的中文断行规则未接），
  长中文段落的断点可能不理想。

---

## 2. 拖拽 / 滚动条（交接单 §9 第 2 位，已交付）

### 2.1 "拖拽变成复制"的根因（三处，全部修掉）
1. **源卷取错（真因）**：`kernel/explorer64.cpp` 的"拖到桌面"分支调
   `desktopops64_add_file64(full, …, g_letter, "explorer-drag")`，而
   `desktopops64.cpp:874` 内部用 **`fs64_current_vol64()`** 当"源卷"，
   `deskdir64_move_in64()` 又只在 `src_vol == vfs64_system_slot64()` 时走 `rename`，
   否则走 **`copy + unlink`**（`deskdir64.cpp:344`）。先浏览过 D:/ 再拖文件到桌面 →
   必然走复制分支；`fs64_unlink64` 一失败（FAT 等非 VimtuFS2 卷）就**副本留在桌面、源还在**
   —— 这就是用户看到的"拖拽变成复制"。
   修法：落点前 `(void)exp_ensure_volume();`（它还会把只读位 `g_ro` 按目标盘重算一遍），
   保证"当前卷"就是条目真正的来源盘。
2. **删源失败不回滚**：`deskdir64.cpp` 跨卷分支 copy 成功、unlink 失败时**两份都留着**。
   现在把刚复制的副本 `fs64_unlink64(vol_sys, dst)` **撤回**，整个动作如实失败
   （宁可报错，也不给用户留一份重复文件）。
3. **多选只搬一个 + 搬完不刷新**：桌面分支原来只处理 `g_drag_arm` 一个下标、也不
   `exp_refresh_dir()`（对比目录分支早就有）。现在与目录分支同构：整组循环（`sel_has`），
   逐个 `desktopops64_add_file64`（落点按 18px 阶梯错开，避免图标完全重叠），
   结束后 `exp_refresh_dir()`，部分成功/全失败各有如实提示。

### 2.2 多选拖拽（v0.12.13 已做，这里补齐桌面分支）
- 拖到**目录**：遍历 `g_selmap` 全部选中项逐个 `fs64_rename_to64`（真移动，只改 inode 的
  parent+name，一次落盘）；撞名给唯一名 `(2)`…；跳过"目录拖进自己子孙"；
  打 `[EXP64] multidrag n= ok= fail= kind=move`。
- 拖到**桌面**：本轮改成同样整组（见 §2.1-③）。
- **仍然没有**：Ctrl+拖 = 复制（`kind=` 字段留着）、拖到左侧导航栏盘符（`exp_drop_dir64`
  只查 `hit_item`，不查 `hit_nav`，属"落点不存在"而不是"复制"）。

### 2.3 滚动条（v0.12.13 已交付，本批未改）
`exp_wheel()` 挂到窗口 + `ExpSbGeom64` 单一几何源 + thumb 拖拽（捕获/反算/释放清理）。
本批只做回归：`dragdrop64` **53/53**、`explorer64` **91/91**、`fileops64` **117/117** 全绿。

---

## 3. IDE 装载耗时（交接单 §9 第 3 位，**未达标**）

### 3.1 本批改动
`kernel/ata64.cpp`：PIO 数据搬运
- 读：`for (i<256) *p++ = inw(io);` → `ata_pio_read64()` = **一条 `rep insw`**
- 写：`for (i<256) outw(io, *p++);` → `ata_pio_write64()` = **一条 `rep outsw`**
- 语义与字节序不变（x86 小端 16-bit，与逐字读等价）；**不能**把多个扇区合并成一次 `rep`：
  PIO 每个扇区都要一次 DRQ 握手，设备缓冲只有 1 扇区。

### 3.2 实测（QEMU IDE，`[ELF64] perf` + `[APPREG64] launch`）
| 版本 | load_ms | copy_cyc | total_cyc | readcmds |
|---|---|---|---|---|
| v0.12.12（成批 32 扇区/命令） | 17,936 | 33.2e9 | 33.4e9 | 170 |
| **v0.12.14（rep insw/outsw）** | **16,212** | **29.9e9** | **30.0e9** | 150 |
- 收益 **−9.6%**。`map_cyc` 6.1e6（0.02%）→ 映射/元数据仍然不是瓶颈。
- 每扇区 ≈ 5.5e6 cycles ≈ 1.8 ms；512 B/扇区 × 256 次端口访问 = **每次端口访问 ≈ 7 µs**。

### 3.3 为什么只快了 9.6%，以及结构性的三条路
`rep insw` 在 QEMU TCG 里**仍是逐次调用设备 helper**（`cpu_inw` → 设备模型），所以只是省了
循环/解码开销，**没省掉"512 B 数据要过 256 次端口"这个量级**。IDE 模式要进 2 s：

1. **默认走 AHCI**（推荐、最省事）：同一份内核 AHCI 已经 3.8 s；真实机器 2010 年后基本都是
   AHCI。代价是"老 IDE-only 机器"要保底路径（现在是自动的：有 AHCI 就 8..16 号驱动器）。
2. **压缩载荷 + 装载时解压**：2.7 MB 的 `/bin/browser` 用 deflate 约 1 MB，inflate ≈30 ms
   （`img64` 里已有 inflate 实现可复用）。要动 `build64.sh` 的打包 + `elf64` 的读入路径，
   并新增"压缩 ELF 容器"格式与回退（读到不认识的 magic 就当普通 ELF）。
3. **READ MULTIPLE（0xC4 + 0xC6 SET MULTIPLE MODE）**：把"每扇区一次 IRQ/DRQ"变成"每块一次"。
   对真机 IDE 有意义，但在 TCG 里**省不了端口访问**（数据仍要 256 次读/扇区），
   预期收益不如 ①②。若要做，必须先 `IDENTIFY` 读 word 47（max multiple）与 word 59 bit 8
   （READ MULTIPLE 支持位），不支持就回退 0x20。

**判据沿用**：`[ELF64] perf total_cyc` + `[APPREG64] launch … load_ms=<n>`，目标 `load_ms < 2000`。
**本批没有达成，如实记账。**

---

## 4. Git：本地强推这件事（本批的真实操作记录）

- 你手动删掉 `user/store/store.c` 后，`git status` 确认 `D user/store/store.c`；
- 提交 `16b04ac4`（551 行删除）后，**API 推送链拒绝含删除的提交**
  （"提交 … 含删除文件，本脚本不覆盖这种场景：['user/store/store.c']"）；
- 按你的指示改走**本地终端 `git push`**：一次成功 `8c259558..16b04ac4  main -> main`，
  `git ls-remote` 与本地 HEAD 逐位一致 → **协议链与本地推送两条路现在都验证过**；
- 本批代码提交 `173b205a`（14 files, +406/−22，含 `docs/images/v01214_browser_cjk.png`）
  仍走 API 链（无删除），tree readback 14823 entries bad=0。

---

## 5. 验证矩阵（本机实测）

| 项 | 结果 | 证据 |
|---|---|---|
| 浏览器中文（内核字形） | **PASS 7/7** | `[TEXT64] raster … ink=81 cp=0x4E2D`；屏幕文字带墨量 8,998 px；`docs/images/v01214_browser_cjk.png` |
| 内置页不再乱码 | **PASS** | `cp=0x4E2D`（中）而不是 `0xE4/0xB8/0xAD` |
| `dragdrop64_test` | **PASS 53/53** | 拖拽既有语义未被"整组/源卷"改动破坏 |
| `fileops64_test` | **PASS 117/117** | 含读写路径 → `rep insw/outsw` 数据正确性的强证据 |
| `explorer64_test` | **PASS 91/91** | 含多选/滚动条/自检 |
| `version64_test` | **PASS 8/8** | 版本串 0.12.14 与 `build64.sh` 同源 |
| IDE 装载 < 2 s | **未达成** | 17,936 → 16,212 ms（−9.6%）；结构性方案见 §3.3 |

## 6. 发版信息（本单封存时）

- tag **`v0.12.14`** = `09aee91937d5c5fcb7f38247602af2a5e91b0594`（指向 `937b813c`）
- Release **`462749567`**
- ISO 98,179,072 B `sha256:5d1aeab728c24bda852af2a42a00a04b75b94b7c52a14b3d924c9cd452c85643`
- IMG 47,405,056 B `sha256:294bd17da4fc31896a359b770786f8abe69f66ed18554eeeec6424f9138efffc`
- **v0.12.13 旧附件 id/size/digest/updated_at 逐条未动（发布脚本 PASS）** · 远端 main == HEAD

## 7. 下一轮开工顺序
1. **真机 `[FB64]` 两行**（`HANDOVER_v01213` §7.3 遗留）——拿到就能把"亮屏无画面"从 UNVERIFIED 变定论。
2. **装载提速 2 s**：按 §3.3 的优先级做 ①默认 AHCI / ②压缩载荷；判据 `load_ms < 2000`。
3. **Ctrl+拖 = 复制**（`kind=copy`），以及"拖到导航栏盘符"这个落点（现在完全没有）。
4. 浏览器：中文断行规则、按字号档真字形（需内核支持按尺寸光栅化）、CJK 缓存带 em 键。
5. wm 常驻化（`HANDOVER_v01212` §0）：把 `wl64_wm64()` 的有界等待 + SIGKILL 改成服务化。
6. 图片查看器无参启动语义（开始菜单点了要能看到窗口）。

## 8. 踩坑（本轮新增）
- **`[TEXT64]` 的 `cp=` 是**解码后的码点**，不是原始字节**：查"中文没出来"时先看它，
  `0xE4/0xB8/0xAD` = 编码层坏了（charset），`0x4E2D` 带 `ink>0` = 字形层好了。
- **`browser_pack_win.py` 单独调用会报"system.img 比整块盘还大"**：它的
  `--target-sectors` 默认值比最终 `system.img`（43,210,240 B）小；要么走完整
  `build64.sh`，要么显式给 `--target-sectors`（且 `--vol-in` 必须是卷链上正确的上一步）。
  本轮为此白跑过一次打包 —— **单步重打包不可靠，改内核就整跑 `build64.sh`**。
- **`js`/`py` 内联脚本里的中文转义**：本轮两次因为把 `CUT` 当 body 行、或 `old` 串里的
  全角引号与文件不一致而中断；规矩不变 —— 唯一串替换 + `assert count==1` + 改完立刻 `Read`
  回来核对，再 `cc2.sh` 单编。
- **`rep insw` 不是银弹**：TCG 下它和逐次 `inw` 走同一个 helper，量级不变；
  "端口访问次数"才是成本单位。
