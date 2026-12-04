# HANDOVER v0.14.0 · 应用商店终极重构 + 记事本 + 开始菜单启动修复

> 版本真源：`build64.sh:97` = `VIMTUOS_VERSION="0.14.0"` · 上一版 v0.13.1 已发版（tag `5e79781c` / Release `467312772`）
> 本单覆盖三条战线：**① 应用商店落盘索引重构**（用户任务书《应用商店软件源拉取.txt》全文）
> **② 文本查看器 → 记事本** **③ 图片查看器/浏览器从开始菜单打不开**。
> 方案（第 0 步交付物）在 [docs/商店重构方案_v0140.md](../商店重构方案_v0140.md)，本单只记**结果、证据与欠账**。

---

## §0 三十秒核对现场

```powershell
cd C:\Users\fanqi\Desktop\VimtuOS\Vimtu64
Select-String build64.sh -Pattern '^VIMTUOS_VERSION'     # 0.14.0（唯一真源，全仓只有一条）
py -3 tests\version64_test.py                            # 8/8（串口/二进制/唯一真源三处一致）
py -3 tests\vpm64_test.py --timeout 600                  # 见 §11
py -3 tests\appstore64_test.py --timeout 600             # 见 §11
(Get-Process qemu-system-x86_64 -ErrorAction SilentlyContinue).Count   # 0
```

### §0.1 产物（v0.14.0）

| 文件 | 大小 | 对比 v0.13.1 |
|---|---|---|
| `build64/kernel64_os.bin` | **3,769,504 B** | 3,743,056 → +26,448（记事本 + argv 通道 + 焦点授与 + 打点） |
| `build64/store/store.elf` | **127,976 B** | 98,464 → +29,512（网格 + 分页 + st_db） |
| `build64/vpm/vpm.elf` | **182,872 B** | 153,720 → +29,152（vp_idx.c 落盘索引） |
| `vimtu64-64.iso` | **98,623,488 B** | +67,584 |
| `vimtu64-64.img` | **47,849,984 B** | +69,120 |
| ISO sha256 | `a9e95c6a38fb2839c39a3aed1054df94c9b250963cffecc784e614c7064fe878` | |
| IMG sha256 | `d2833605aee9c4452198aa6be9d42127dd19d5bd189fdac93016bbeeec8e84c2` | |

★ **"96 KiB 二进制上限"是过期口径**：真源是 `tools/vpm_check_elf.py:30 SIZE_CAP = 1 MiB`。
`store.elf`（127,976）与 `vpm.elf`（182,872）**都早已超过 96 KiB**（v0.13.1 时 store 就已 98,464）。
`build_store.sh:164` 的 96 KiB 断言只约束 `vpkg/demo_cli/demo_gui`，不约束这两个。**不要再用 96 KiB 当判据。**

### §0.2 工作区状态
`git status --short` 的 `D res/wallpapers/5.jpg` 与 `Fonts/*` 是**历史遗留**（v0.11.x 起就在），本版**没有**擅自提交或删除。

---

## §1 三条战线一眼看完

| 战线 | 关键改动 | 判据真源 |
|---|---|---|
| ① 商店落盘索引 | 两道静态上限（`VP_MAX_PKGS=4096` / `StPkg p[64]`）一起废除；`/var/lib/vpm/index/vpm.db` 定长记录 + `pread` 分页 + 落盘流式搜索 | `user/vpm/vp_idx.h`（格式唯一真源）+ `tests/idxdb_parse.py`（**宿主侧独立解析器**） |
| ② 商店 UI | 56px 单列 → 216×112 卡片网格（3×3）；滚动走 shm 条带搬运 + 只脏新露出条带；搜索走落盘 | `[STORE] grid/damage/clickrow/search/render` 打点 |
| ③ 记事本 | `kernel/notepad64.cpp`（875 行）：caret / UTF-8 边界插入删除 / Ctrl+S 分块保存 / 新建 | `[NOTEPAD] open/edit/save` 打点 |
| ④ 开始菜单启动 | `app_launch_exec_argv64()` 补 argv 通道；`/bin/viewer` 无文件名时进 `/Pictures` 浏览模式 | `[APPREG64] launch/appload` + `[VIEWER] browse` |

---

## §2 落盘索引（①的核心）

### 2.1 磁盘格式（真源 `user/vpm/vp_idx.h`，**改格式必须同时改这个头和两个读侧**）

```
/var/lib/vpm/index/vpm.db = 64 B 头 + 定长 200 B 记录数组
头：magic "VIDX"(0x58444956) / ver=1 / rec_size=200 / rec_count / raw_count / flags / build_ms / built_unix / sha256(记录区)
记录：name[64] ver[24] type[8] summary[96] size(u32) state(u16) src(u8) flags(u8)   ← 正好 200 B，有编译期断言
第 i 条偏移 = 64 + i*200（不需要页目录 —— 这就是分页 O(1) 的根据）
排序：按 name 字节序升序（定死；否则"两次 update 逐字节一致"这条判据不可能成立）
```
* 字符串一律 NUL 结尾，超长在 **UTF-8 字符边界**截断（`vp_idx_trunc_utf8`，否则中文显示名会被劈成乱码）。
* `state` 是**真值**（`VPIDX_ST_AVAIL/INST/UPG`）：`vp_idx_sync_state()` 在 update / install / remove 之后
  顺序扫记录区、**只 `vp_pwrite` 变化的那 200 B**、重算记录区 sha 回填头。读侧（商店）直接信盘上值。

### 2.2 原子性与增量
* 构建只写 `vpm.db.tmp`（头占位、记录只追加、末尾回填头+sha），成功才 `rename` 到 `vpm.db`；
  失败 `unlink(tmp)`，**旧索引一个字节都没被碰过**。
* 索引**整份重建**（增量模式也是重建后 rename）→ 不存在"只加不删"的幽灵数据。
  增量采用**任务书选项②**：整份流式重解析 + 按 stanza 差异重建（传输仍是整份 Packages，
   **没有** Range/206、也没有 `/Packages.delta` 端点），打点 `[VPM] update delta +a -r ~c totals=n`。
* 无旧索引时不打 delta 行（`had_old=0`）—— 拿空基线编 `+5000` 是假证据，本轮实测抓到并修了。

### 2.3 分页与搜索接口
| 接口 | 位置 | 语义 |
|---|---|---|
| `vp_idx_open(path,&hdr)` | `user/vpm/vp_idx.c` | 读头 + 校验 magic/ver/rec_size |
| `vp_idx_read_page(path,page,size,out,cap,&got,&total)` | 同上 | page 从 1 起、size 1..128、默认 24 |
| `vp_idx_search(path,kw,skip,limit,cb,ud,&hits,&scanned)` | 同上 | 4 KiB 块顺序扫；name + summary 两路；够了就停 |
| `st_db_open/st_db_total/st_db_page(page,out,cap,&got)` | `user/store/st_db.c` | 商店侧分页（`#include "../vpm/vp_idx.h"`，**不手抄常量**） |

错误码（可分辨，禁止截断当成功）：`VP_E_USAGE(1)` 参数 / `VP_E_UNKNOWN(9)` 索引不存在（≠损坏）/
`VP_E_FORMAT(10)` magic·ver·rec_size 不符 / `VP_E_IO(11)` 打开失败或短读 / `VP_E_CORRUPT(16)` 页越界或记录区截断。
打点 `[VPM] index ERR reason=<bad-magic|bad-ver|bad-rec-size|truncated|short-read|bad-stanza> got= want=`。

**实测错误码**：`page 210` → `rc=corrupt`；`page-size=200` → `rc=usage`（`bad-page-size size=200 max=128`）。

### 2.4 内存口径（实测打点，不是"看起来不卡"）
| 阶段 | 口径 | 5000 条实测 |
|---|---|---|
| 解析 | 一条 stanza 缓冲 4 KiB，**不随总条数增长** | 恒定 |
| 去重/排序 | 每条约 204 B（条目 + 定位），**stanza 正文不驻留** | 5,000 条 ≈ 1.02 MB（一次 `vp_map`） |
| 读侧分页 | 一页 24 条 = 4800 B | 4800 B（内核单次 `pread64` 上限 4096 → 内部按 ≤4096 分两次，见 §10） |
| 读侧搜索 | 扫读块 4 KiB | 恒定 |

打点 `[VPM] index build recs=<n> raw=<n> dedup=<n> bytes=<n> mem=<n> ms=<n> full=<0|1>`。

### 2.5 性能（本轮实测抓到的真问题）
旧实现 pass B **每条记录 open+close+随机 pread** → 5000 条构建 **359 s**，直接把 420 s 的 task 超时顶穿
（表现是"P1-0b 任务跑完"红、看起来像卡死）。改为 pass A 直接抓 6 个字段 + 记录攒 4 KiB 批量写、
**pass B 零 IO** → **359 s → 40 s**，串口行数 50,943 → 13,042，`lists` open 10,027 → 33。

---

## §3 首次全量 / 后续增量（含 304）

* 每源标记 `/var/lib/vpm/lists/<name>.mark`：`name= / url= / etag= / lastmod= / sha256= / bytes= / at= / mode=`。
* **走全量的五条判据**：标记不存在 / `url` 与 sources.list 不一致 / 上次 `mode=failed` / install·remove 之后
  （`vp_index_marks_drop()`）/ 索引不存在或损坏。
* 条件请求：有 `etag` 发 `If-None-Match`；否则有 `lastmod` 发 `If-Modified-Since`；两者都没有照发普通 GET 并
  如实打 `mode=full reason=no-validator`（**没有**假装支持 304）。
* **304 = 成功**（`VP_HTTP_NOTMOD` / `vp_http_get_hdr` 的 `VpHttpResp.status`）：不读 body、不写 lists，打
  `[VPM] http notmod url=… code=304 etag="…"`；旧 `vp_http_get`/`vp_http_get_file` 签名与行为**一字未改**。
* 拉完**无论 full/delta/unchanged/failed 都重建索引**，商店侧一律重载第 1 页并重绘（`[STORE] render refresh=auto page=1 pkgs= shown=`）。
* 失败源保守：`mode=failed reason=space|eacces|erofs|io|index-build rc=<n>`，**保留上次成功索引**参与分页。

### 3.1 状态码/失败原因都是可分辨的（本轮实测抓到 EACCES）
夹具以 `:0644`（属主 root）预置 `lists/*.Packages`，vpm 跑 uid=1000 → 旧 `write_lists_atomic` 在
`rename` 失败（本内核 ring3 `rename` **不覆盖**，返回 `-EEXIST`）后就地覆盖写 → 必然 EACCES，
但日志只说 `reason=write`，查不出根因。修法：`unlink(dst)` → 再 `rename` → 最后才退化成就地写；
失败原因拆成 `space(-28) / eacces(-13) / erofs(-30) / io` 并带原始码。
另外**内容一致就不重写 lists**（`[VPM] update lists skip-write … reason=same-sha256`），峰值直接砍一半。

---

## §4 商店 UI（②）

### 4.1 网格公式（代码里 `user/store/st.h:69-105`，注释保留公式）
```
ST_CARD_W 216 / ST_CARD_H 112 / ST_GAP 12 / ST_PAD 12
cols     = (ST_LIST_W - 2*ST_PAD + ST_GAP) / (ST_CARD_W + ST_GAP) = (724-24+12)/228 = 3
ST_ROW_H = ST_CARD_H + ST_GAP = 124          ← 唯一行距常量（56px 单列时代的 ST_ROW_H 已删，不并存第二套）
vis_rows = (ST_LIST_H - 2*ST_PAD + ST_GAP) / ST_ROW_H = 466/124 = 3
x(i) = ST_LIST_X + ST_PAD + (i % cols) * (ST_CARD_W + ST_GAP)
y(i) = ST_LIST_Y + ST_PAD + (i / cols) * ST_ROW_H - 滚动量
```
* **几何唯一真源**：`st_card_rect()`（`st_input.c:55`）是"一张卡片的 y"的唯一写处；
  `st_hit_card()`（反解命中）、`st_click_card_slot()`（任务文件 `clickrow` 入口）都只做消费者。
  `st_row_rect()` 已删除（`grep st_row_rect` 全仓 0 命中）。
* `clickrow <n>` 语义 = **视口内第 n 张卡片槽（0 基）**，先反解回同一张卡才真点；落不到可见区就
  `hit=none vis=0 reason=off-view`，**不点、y 不为负**（旧缺陷实测打出过 `y=-500`）。

### 4.2 懒加载与脏矩形
* 首屏只 `st_db_page(1)`（24 条）→ 渲染；滚到"已加载只剩最后一行可见"→ 自动拉下一页追加。
* 滚动 = 自家 shm `memmove` 条带 + **只重画新露出的那一条带**；悬停只脏旧卡 + 新卡两个矩形。
* 打点（每次 `st_flush` 一行）
  `[STORE] damage n=<k> x0= y0= x1= y1= area=<px> full=<0|1>`，`full=1` 只出现在首屏与强制刷新。
  **实测：首屏后 44 条 damage，`area>=900*560` 的 0 条**。

### 4.3 搜索
回车 → runner 拆词 exec `vpm search --json --limit 24 --skip <m> <kw>` → 落盘流式扫描（name + summary，
ASCII 大小写折叠，中文按字节子串）→ 结果同样用卡片网格分页渲染，滚到底再拉 `--skip`。
打点 `[STORE] search kw=… hits=… shown=… skip=…`；无结果画明确空态。
**旧的"内存数组全量过滤"路径整体删除**（`model_from_json` 作废，不留半套）。

### 4.4 如实登记的两条边界
1. **真实图标未实现**：卡片仍是"圆角色块 + 首字母"（`icon_col()`/`letter_of()`），`st_ui.c`
   保留自述注释"不假装有真图标"。`Manifest-Icon` 至今只是**图标名字符串**，商店**没有**图片解码链路。
   README / 支持矩阵**不许**写成"卡片含真实图标"。
2. **窗口放大自动增列未实现**：内核 `kernel/wl64.cpp` 没有 resize/configure 事件，`user/lib/wl.h` 没有
   set_size；最大化是**按比例缩放客户区内容**（`wl64.cpp:416`/`:559`）。本轮按固定客户区宽 724 算 3 列，
   并**没有**为了网格偷偷放大共享内存（`ST_PX=504000 ≤ WL64_MAX_PIXELS64=524288`，余 20288 px ≈3.9%）。

---

## §5 三源夹具 + 5000 条 + 反向对照

* `tools/vpm_pack_win.py` 的 `SOURCES_DEFAULT`：1 条 `file:///opt/vpm/repo`（离线兜底）+ **3 条 HTTP 源**
  `http://10.0.2.2:8765/{native,linux,windows}`（name 不重复、默认 enabled=1，注释写明"开发期夹具地址"）。
  `--sources` / `--http-source` 入口与 `vp_src.c` 解析语义（key 集合/enabled 0-1/type 三型/重名报错/order=行号）**未改**。
* `tools/vpm_serve.py`：强 ETag（内容 sha256 前 16 hex）+ Last-Modified + `If-None-Match`/`If-Modified-Since`
  → **304 无正文**；每请求一条 JSON 日志；`/__ctl`（含 `--ctl-file`）不停机 upsert/delete 与
  `500/404/302/corrupt/truncate` 故障注入。
* `tools/vpm_big_index.py`：**5000 条**（native 1667 / linux 1667 / windows 1666），含
  `qq-music`（`Summary: QQ 音乐`，第 139 页）、`zzz-tail-anchor`（第 209 页最后一条）、
  `zz-qmusic-<随机>`（每次生成，用于**硬编码证伪**）。
* `tests/idxdb_parse.py`：**纯 Python 独立解析 vpm.db**（按 `vp_idx.h` 的字节布局，不 import 任何 C 代码、
  不调用 vpm 二进制）。所有"落盘索引真多一条/真删一条/分页正确/记录没损坏"的断言都走它 —— 这是
  "判据与被测目标解耦"的关键，**别用串口自报代替它**。

九条反向对照（全部实跑，判据在 `tests/vpm64_test.py`）：下架后记录真消失（5000→4999，少掉正是 `zzz-tail-anchor`）/
某源 500 与 Packages 写坏（`reason=bad-stanza` + 不 commit + 旧索引逐字节不动）/三源全禁用（`enabled=0` 且**不建索引**）/
`https://` → `VP_E_UNSUP`/改 url 走全量/删标记再开走全量/**刷新全程零包体 GET**/304 无正文/最后一页的包也能搜到。

---

## §6 开始菜单启动 viewer/browser（③）

### 6.1 viewer 的根因（已确证）
开始菜单/Dock/桌面图标走的注册表入口 `app_launch_exec64(exec, via)` **没有 argv 通道**，
`proc64_start_elf64` 只给 `argv={path,nullptr}, argc=1`；而 `user/viewer/viewer.c` 老代码在
`argc<2 || !argv[1]` 时直接 `return 2`（一个窗口都不开）—— 用户看到的就是"点了没反应"。
资源管理器双击走的另一条 `exp_spawn64()` 会把文件全路径当 `argv[1]` 传进去，所以那边能开。

### 6.2 修法与行为
* `kernel/gui64.{h,cpp}` 新增 `int app_launch_exec_argv64(const char* exec, const char* arg1, const char* via)`；
  老 `app_launch_exec64` 变成**薄壳**（既有调用点一行不改）。appload 队列项能携带 arg1，
  装载前与资源管理器对齐做 `proc64_isolate64()`。
* `user/viewer/viewer.c`：无文件名时**不再退出**，改为扫描 `/Pictures` 的浏览模式
  （按名字排序、打开第一张、`←/→` 与滚轮切图、标题/角标 `n/N`、空目录画明确空态）。
* 打点：`[APPREG64] launch exec= via= arg= isolate= queued= rc=` /
  `[APPREG64] appload exec= pid= kind= rc= load_ms= layout= size=` /
  `[APPREG64] appload FAILED exec= stage=<create|isolate|load> rc= need=` /
  `[VIEWER] browse dir=/Pictures n= idx=` / `[VIEWER] empty dir=/Pictures`。

### 6.3 浏览器那一半：**根因已定案 = 窗口起来了但拿不到键盘焦点**
浏览器**不需要** argv（`user/browser/vimtu_main.c` 有 `/etc/browser.home` + DEFAULT_URL 回退），
所以 viewer 的 argv 缺口解释不了它。实机取证后真相是：

```
[APPREG64] launch exec=/bin/browser via=tile arg=- isolate=1 queued=1
[APPREG64] appload exec=/bin/browser pid=28 kind=elf rc=0 load_ms=16668 layout=1 size=2891528
[WL64] surface create id=2 w=960 h=540 shm=0 pid=28          ← 窗口真的建了
（没有 [EV64] focus pid=28）                                  ← 但键盘焦点从来没给它
```
`kernel/input64.cpp` 的焦点表只有**两个**入口：① 鼠标按下命中客户窗口（`pointer-hit`）
② 客户端自己 `ev64_poll64(..., EV64_FLAG_FOCUS64)`。从开始菜单/开始搜索起的应用两条都不走 →
窗口在、键盘不在 → 用户敲地址栏没反应，观感就是"点了没用/打不开"。

**修法**：新增 `void ev64_focus_set64(int pid, const char* reason)`（`kernel/input64.cpp`，
与 `EV64_FLAG_FOCUS64` 走**同一条**状态与打点路径），在 `kernel/gui64.cpp` 的 `appload_task`
**装载成功之后**调用（`reason=appload`）。

★ 一开始我把它放在 `kernel/wl64.cpp` 的 surface create 里（"每个新窗口都取焦点"），
**这是错的**：合成器/后台服务建窗也会抢焦点，焦点来回跳，实测 `version64_test` 直接
"起桌面超时"、`viewer64_test` 掉到 126/134。改到"装载成功即授焦点"后两套都回到全绿。
→ 教训：**焦点只该跟着"用户刚点的那次启动"走，不能跟着"任何一次建窗"走。**

### 6.4 仍然存在的体验债（未修，如实登记）
`load_ms=16668`（2.89 MB 的 `/bin/browser`）对比 viewer 128 KB → 912 ms、edit 38 KB → 396 ms。
即**点完开始菜单要等 ~17 秒浏览器才有窗口**，这段时间界面没有任何反馈 —— 用户很容易判定成"打不开"。
本轮**没有**改装载器（那属另一条战线），只登记债与线索：
`appload_task` 是单条 `proc64_start_elf64*` 调用，耗时随映像字节数线性增长（怀疑每段/每页一次 VFS 读 + 逐页清零），
下一批可先做"装载期先显示一个占位窗口/进度条"，再考虑按段批量读。

---

## §7 记事本（`kernel/notepad64.{h,cpp}`，875 行）

* 文本文件双击从"只读预览"改为**内核内记事本**：`explorer64.cpp` 的文本分支 → `notepad64_open64(full)`，
  失败才回退老的 `exp_open_preview()`（预览本体**保留**，未删）。
* 能力：256 KiB 缓冲（超长**如实拒绝**，不截断后偷偷保存）；caret 为字节偏移 + 行/列显示；
  **UTF-8 边界安全**的插入/Backspace/Delete/←→（半个汉字永不会被删掉）；`↑↓` 按逻辑行保列位；
  `Home/End`（v0.13.0 刚补的 `KBD_KEY_HOME 0xF6` / `KBD_KEY_END 0xF5`）+ `Ctrl+Home/End`；
  `Tab` 插 4 空格；`PageUp/PageDown`/滚轮滚动；`Ctrl+S` 分块保存（32 KiB/次，写前查只读卷/空间/尺寸，
  四类失败**都弹窗**，绝不静默）；`Ctrl+N` 新建（dirty 先确认；另有 `F2` 等价入口，因为
  `gui64.cpp` 的 `theme64_hotkey64` 会把 `Ctrl+N` 先吃掉当"循环壁纸适应模式"——这是既有行为，本版没动）。
* 开始菜单入口：`kBuiltinApps64` 新增 `{ "记事本", "Notepad", "builtin:notepad", … , APP_ID_NOTEPAD }`，
  `gui64.cpp` 的分派表加 `builtin:notepad → notepad64_new64()`。老的 `/bin/edit`（终端 TUI 编辑器）**保留并存**。
* 打点：`[NOTEPAD] open/new/edit/caret/save/too large/close`（格式见源码头注释）。
* **未验证**：Qt 之外的实机交互细节（鼠标点击定位 caret、CJK 折行像素对齐、绘制耗时）——见 §9。

---

## §8 证据索引（每条结论 → 证据）

| 结论 | 证据 |
|---|---|
| 版本 = 0.14.0 且串口自报一致 | `tests/version64_test.py` 8/8（`VimtuOS 0.14.0 x86_64`、旧串 0 次） |
| 索引格式/分页/搜索/去重/两次一致 | `tests/idxdb_parse.py` 独立解析 + `tests/vpm64_test.py` P0..P5 |
| 刷新全程零包体 GET | `tools/vpm_serve.py` 的 req.jsonl（被测方 6 条全是 `/<src>/Packages`：3×200 + 3×304） |
| 304 无正文 | req.jsonl `body=0` + `[VPM] http notmod … code=304` |
| 5000 条不撞上限 | `[VPM] index build recs=5000`（旧实现 4097 条就 `index full (VP_MAX_PKGS=4096)`） |
| 下架会真删 | 5000 → 4999，少掉的正是 `zzz-tail-anchor`（idxdb_parse 比对） |
| 卡片网格/懒加载/无整窗重绘 | `[STORE] grid … total=63`、`[STORE] damage … area= full=`（首屏后 44 条，≥504000 的 0 条） |
| 点击命中有几何真源 | `[STORE] clickrow n= card= row= col= x= y= hit=list-row idx= vis= top=` |
| 已安装状态是真值 | `[VPM] index state done total=63 inst=3 upg=0 patched=3` + `[STORE] cats … installed=3` |
| 开始菜单能拉起卷程序 | `tests/clicklaunch64_test.py`（读 `[APPREG64] launch/appload`） |
| 记事本可编辑可保存 | `[NOTEPAD] open/edit/save` 打点（**实机取证见 §11/§9**） |

---

## §9 明确未做 / 未验证（**不许当已做**）

1. **公网自家生态源（GitHub raw / Releases）不可用**：那是 https，`vp_src.c` 明确 `VP_E_UNSUP https not supported`，
   `vp_http.c` 也没有 302 跟随。"三源在本地 http 夹具跑通" **≠** "公网自家生态源已可用"。
   待工程三：先补 TLS（可复用 `user/browser/fetchers/vimtu.c` 的 mbedTLS 非阻塞 fetcher）+ 302 跟随。
2. ~~**真实图标未实现**（无图片解码链路），卡片仍是色块 + 首字母。~~
   → **已收（v0.14.1）**：索引 v2 带 `icon[128]` + 商店 stb_image 解码 + 40×40 缓存，`appstore_icon_test` 59/59；
   只剩"系统图标名（非 `/` 开头）不解码"这一条（`reason=sysname` 回退）。
3. ~~**窗口放大自动增列未实现**（内核无 resize 事件）~~
   → **已收（v0.14.1）**：像素上限 4 MiB + syscall 35 + `WL64_EV_RESIZE64` + wm 拖边/拖角 + 商店运行时列数，
   `store_resize64_test` 36/36（3→4→5→3 列，像素左边缘序列为证）；卡片宽 216→200（216 时 5 列在 1280 屏上不可达）。
4. ~~浏览器从开始菜单打不开的根因未确证~~ → **已定案并修复**（§6.3：焦点从未给到新应用）。
   体验债也已收一半（v0.14.1）：装载期新增「正在启动 …」面板 + 转圈指针（`[APPREG64] busy begin/end`）；
   16.3 s 的**真因**用分段打点定案为"ELF 装载的读盘+拷贝 ≈160 KB/s（157 次 16 KiB 读）"（`[ELF64] perf copy_ms=16125`），
   优化留待下一批。
5. **`vpm install <已装包名>`（就地升级）有既有缺陷**：会在 `/var/lib/vpm/installed` 追加同名 stanza，
   `vp_db_load` 判 `duplicate Package` 后所有 vpm 命令 `fatal stage=db`。**非本轮引入**
   （`git show HEAD` 证明 HEAD 的 install 路径也不删旧条目）。因此"就地升级后回到 INST"未用真实升级路径验证，
   改用"索引更高→UPG"与"干净根装同版本→INST"两个场景覆盖同一口径。
6. **已知偶发（v0.14.0 出现 2 次）**：串口偶现 `[TASK64] frameprobe FAIL code=7 where=sched slot=3 name=init -> halt`
   （崩在 init 退出、vpm/商店还没 exec；重跑即好）。
   → **v0.14.1 定案为"判据误杀 KPTI 共享区"，已改并加 allow 计数，但 6 次冷启动未复现**
   （`frameprobe64_test --runs 6` = fails=0；**没有命中过 `allow=1` 就不能写"已修"**），
   需 20 次同版本统计（要同时看到 allow 计数 > 0 才算确证）。
7. **`st_hit_card()` 不考虑日志面板**：日志面板（`ST_LOGP_Y=330` 起）开着时点列表下半部仍会选中其下卡片（视觉冲突，未改）。
8. `.deb` 仍只支持 gzip/无压缩；索引签名未做；dpkg 的 preinst/postinst 未执行（都是既有欠账，本版未碰）。
9. 记事本的实机交互（鼠标定位 caret、CJK 折行像素、256 KiB 满文时的绘制耗时）**未逐项验证**。

---

## §10 本轮踩坑（下轮别重复）

1. **`reason=write` 这种一把抓的失败码等于没有证据**：它把 EACCES 和 ENOSPC 混成一句，害我们先去查磁盘。
   → 失败必须拆到可分辨（`space/eacces/erofs/io` + 原始 rc）。
2. **内核 `pread64` 单次上限 4096 B**（`kernel/syscall64.cpp`）。一页 24 条 = 4800 B，直接一次读会短读 →
   `vp_pread` 必须内部按 ≤4096 循环（POSIX 语义、只在 EOF 短读）。否则分页全 `rc=io`。
3. **`/etc/vpm/task` 的 `run_one_body` 不解析 main 的 argv**：任务文件里 `page 1 --page-size 200` 当时被忽略，
   所有调用都成了默认 24。参数解析必须在**命令体**里做（`idx_opts`）。
4. **ring3 `rename` 不覆盖**（`-EEXIST`）→ 原子替换必须 `unlink` + `rename`。
5. **pass B 每条记录随机 pread = 359 s**：大表批量场景先把"每条一次 IO"打掉（攒 4 KiB 批量写）。
6. **4 KiB 边界会漏数 stanza**：块式扫描必须做跨块行切分（实测 3000 条少了 4 条，静默丢包）。
7. **空基线编 delta 是假证据**：没有旧索引时不许打 `+N`。
8. **测试自己的控制面也要排除**：夹具的 `/__ctl` 探活请求如果算进"被测方请求"，负向判据会全天候假红。
9. **判据与被测目标要解耦**：所有落盘索引断言用 `tests/idxdb_parse.py` 独立解析，
   不许拿 `[VPM]` 自报的 sha/计数当唯一证据。
10. **两个 QEMU 并行跑回归 = flake 冒充回归**（v0.13.0 的老教训，本轮再次遵守串行）。
11. **焦点不能"跟着建窗走"**：把焦点授予放到 `wl64` 的 surface create 里，会让合成器/后台服务建窗也抢焦点，
    实测直接把 `version64`（起桌面超时）与 `viewer64`（126/134）打红。只该跟着"用户刚点的那次启动"（`appload` 成功）。
12. **判据的"等待条件"要和"真缺陷"同源**：`clicklaunch64` 原来的等待是"surface create **或** focus 任一条出现就跳出"，
    焦点提前到 appload 后，这个条件立刻满足 → 拿"窗口还没建"的快照断言窗口存在 → 假红（21/24）。
    改法不是放宽，而是**收紧**：需要窗口的目标必须等到 `surface create` 真的出现。

---

## §11 回归实跑数字

> 逐脚本实跑，不预写 PASS 数。完整日志见 `$PI_SCRATCH_DIR/regE_*.log`、`regE_summary.log`。

| 套件 | 结果 |
|---|---|
| `vpm_host_test` | **79/79 PASS** |
| `version64_test` | **8/8 PASS**（`VimtuOS 0.14.0 x86_64`、旧串 0 次） |
| `fhs64_test` | **94/94 PASS** |
| `flock64_test` | **18/18 PASS** |
| `mt64_test` | **24/24 PASS** |
| `vpm64_test`（P0..P5，`--timeout 600`） | **112/112 PASS**（P0 17 / P1 40 / P2 21 / P3 14 / P4 10 / P5 8） |
| `appstore64_test`（`--timeout 600`） | **49/49 PASS**（首次跑遇到 1 次启动 flake「R1 进桌面」，复跑全绿，见 §9.6） |
| `clicklaunch64_test` | **24/24 PASS**（viewer/browser 都真建窗 + 都拿到焦点 + 无 PANIC/TRIPLE FAULT） |
| `viewer64_test` | **137/137 PASS** |
| `browsertab64_test` | [RESULT] OK（全绿） |
| `browserkbd64_test` | [RESULT] OK（全绿） |
| `browserdl64_test` | **UNVERIFIED 1 条**（D8 `Content-Disposition: attachment` 未实现，v0.13.1 起的既有欠账） |
| `browserflex64_test --url bing` | [RESULT] OK（取证成功） |

**注**：`version64/viewer64/appstore64/vpm64/clicklaunch64/browser*` 全部在**最后一次 `build64.sh`（含焦点修复）产物**上重跑过；
其中 `appstore64` 的第一次 0/1 与早前 `version64` 的"起桌面超时"是同一类**启动偶发**（见 §9.6），复跑即绿，不掩盖。

---

## §12 下一批建议

1. **`kernel/wl64.cpp` 补客户区尺寸通知**（configure 事件）→ 商店才能真正"放大自动增列"（要跨边界，先批）。
2. **公网自家生态源**：`vp_http.c` 接 mbedTLS + 302 跟随 → 实机 GET `raw.githubusercontent.com`。
3. **就地升级缺陷**（§9.5）：`install` 前先按名字删旧 stanza，`vp_db_load` 的 duplicate 检查保留但不再被踩。
4. `[TASK64] frameprobe FAIL … name=init`（§9.6）定位。
5. 记事本补齐：鼠标定位 caret、查找/替换（`Ctrl+F`）、撤销（`Ctrl+Z`）。
6. 索引签名 + `.deb` 的 xz/zstd（既有欠账）。
