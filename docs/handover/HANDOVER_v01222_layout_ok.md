# HANDOVER v0.12.21→v0.12.22：网页排版救回来了（UA 基础样式表）+ flex 引擎手术 + 多线程残余边界收口

> 版本：`VIMTUOS_VERSION="0.12.22"`（`build64.sh:88`）
> 上游：[HANDOVER_v01221_threads.md](HANDOVER_v01221_threads.md)（真线程 + futex）
> 本单是**封存单**：§3 的残余边界已全部收口，§6 只剩"下一批可选"。

---

## §1 本版最重要的一条：病根不在 flex 引擎

`user/browser/vimtu_table.c` 的 `get_resource_data()` 长期以来给 `resource:default.css`
返回一张**空占位**（注释自称"合法的空样式表，比报错诚实"）。空 CSS 不报错，但
**NetSurf 的 UA 基础样式**（`div/p/h1 { display:block }`、边距、默认字体大小）全在 default.css 里。
没有它：

* 所有元素退回 `display:inline`；
* **inline 盒不认 `width`/`height`**；
* 整页文字被压成一个字符宽（**9px**）挤成一列 → bing `extents h = 32689`。

### 排查链（每一步都用实机数据否掉一个假设，别跳过）

| # | 假设 | 判据 | 结论 |
|---|---|---|---|
| 1 | CSS 没进 cascade | `[BROWSER] render boxes=2050 flex=2` | **否** |
| 2 | box 构造层缺 `display:flex → BOX_FLEX` | `box_map` 索引 17 = `0x0e` = BOX_FLEX（objdump） | **否** |
| 3 | `layout_flex` 把子项压成 min-content | 新 `probe` 夹具：**连不在 flex 里**的普通 `<div style="width:120px;height:60px">` 也只画 9×20 | **否** |
| 4 | 前端交回空样式表 | 9×20 == 一个字符宽；`extents h=32689` == 单列 | **是** |

★ 教训：第 3 步之前，v0.12.21 的取证文档把 `<div>A</div>` 的 9×20 当成"flex 把 120 压成 9"的证据 ——
**那是误读**（没有 width 的 div，min-content 本来就是 9）。要证明"作者尺寸被采用"，
夹具**必须带作者尺寸**，而且**必须有非 flex 的对照组**。

### 修复前后（同一台 QEMU、同一支 `probe` 夹具）

```
修复前  [PLOT] rect n=5 0,89..9,109    c=0000FF   （普通块 120x60 → 9x20）
        [PLOT] rect n=6 0,109..9,129   c=00FF00
        [PLOT] rect n=7 0,129..9,149   c=FF0000
修复后  [PLOT] rect n=5 7,76..119,132  c=0000FF   （112x56，作者尺寸生效）
        [PLOT] rect n=6 7,132..120,188 c=00FF00
        [PLOT] rect n=7 7,188..120,244 c=FF0000
```

bing：`render boxes=2050 → 139`、`extents h 32689 → 471`、出现横向等距白字
（`[PLOT] text n=3..7 x=68/137/206/275/344 y=126 fg=FFFFFF`）。

---

## §2 改了什么

### 2.1 内建样式表编进浏览器
* `tools/browser_res_css.py`（新）：读 `third_party/netsurf/resources/{default,quirks,internal}.css`
  （5,179 / 306 / 6,210 B）→ 生成 `user/browser/vimtu_res_css.h`（C 字符串数组）。
  `user.css` 上游没有这个文件 → 交空的合法 CSS（**正确行为**）。
* `user/browser/vimtu_table.c`：`get_resource_data()` 按路径交真字节。
* `tools/browser_build_win.sh`：编译前**自动**重新生成该头文件（不会再"忘了更新"）。
* `browser.elf` 2,860,888 → **2,877,384 B**（+16.5 KB，全是 CSS）。

### 2.2 NetSurf `layout_flex.c` 手术（6 处，全部按 CSS Flexbox 规范）
1. `layout_flex_item` 的 `default: assert(0)` + `return false` → **本构建没有 NDEBUG**，
   这条断言是**真 abort**：任何含匿名行盒 / `BOX_INLINE_*` 子项的 flex 容器都能把浏览器打崩。
   改成按块布局降级（§4 blockification）+ `NSLOG(WARNING)`；并补 `BOX_INLINE_BLOCK` /
   `BOX_INLINE_FLEX` 两个 case。
2. `flex-basis` 显式给值时 `base_size` 不再被 `available_width` 截断（§9.2 step 3 / §9.7）。
3. `content_min_width` 不再强行抬高 `base_size`，改为落在"假设主尺寸"上（§4.5）。
4. `flex-direction:column` 原本**从不写回** `target_main_size` 也不重排 → 补上（§9.7 末步）。
5. `line->cross_size<=0` 时按 §9.4 取子项外框 cross 最大值兜底（旧代码留 0 → 行重叠）。
6. `available_width` 夹到容器宽（排除 `AUTO` / `UNKNOWN_WIDTH`）。

### 2.3 打点
* `[BROWSER] render boxes=%u flex=%u inline_flex=%u extents=%d,%d`
  —— `extents` 是"排版是否正常"的定量判据（基线 32689，验收线 <4000，本版 471）。
  拿不到就打 `-1`，不假装有数。

### 2.4 多线程三条残余边界（v0.12.21 §3 那三条）
1. **纯 ring3 自旋、不调系统调用的线程到不了安全点** → 强杀时在进程上记 `exit_pending`
   （`[TASK64] kill force … proc_noted=1`），最后一个活任务被强杀后
   `proc64_finish_pending_exits64()` 照样能把进程收到 `EXITED` + `reap`。
2. **强杀泄漏 32 KiB 内核栈** → 改**有界延迟回收**：`stack_reclaim_tick = now + 2 s`，
   到期走与普通回收**同一段** kfree，打 `[TASK64] stack reclaim id=… after_ms=…`。
   安全性依据：`pick_next_in()` 只挑 READY、`task_wake_scan()` 只把 SLEEP→READY，
   全文件没有 DEAD→READY 的路径，DEAD 也不可能是 `g_cur`（三处保护）。
3. **`task_kill64()` 未做安全点收口** → 与 `task64_kill_proc64` 同一纪律
   （`kill_req + wake + reason=kill64`），并把安全点补进 `task_yield64()`。

---

## §3 已知边界（如实，一条都没藏）

* ★ **"搜索框画出来了"没有像素证据**：`[PLOT] rect/text` 只打前 8 条，`ink=` 指标在版面完成前
  就停止采样（最后一条 `paint frame=30 ink=0.0%`，其后只有 `extents` 行）。
  本版确证的是**几何与文本链**（`extents h 471` / `boxes 139` / 横向等距白字）。
  **不许对外说"搜索框已验证"，只许说"排版恢复正常（extents/几何证据）"。**
* `[flex]` 内部打点在本构建被 `-w` 与 NSLOG 级别编译掉（`VIMTU_VERBOSE_LOG=0`）；
  要深挖 flex 需一次 verbose 构建，且 verbose 会淹没串口。
* `third_party/netsurf/` 被 `.gitignore:82` 忽略（由 `tools/fetch_port_sources.py` 拉取）。
  ✅ **已加固（v0.13 起）**：6 处修复已固化成 `tools/netsurf_patches/layout_flex.patch`（12 hunk），
  由 **`tools/netsurf_patch_flex.py`** 幂等重放：
  * `tools/fetch_port_sources.py` 拉取成功后**自动**调用（打不上就 `fails.append("flex-patch")`，拉取脚本返回非 0）；
  * `tools/netsurf_core_build_win.sh` 每次编 core 前也调一次（已打过就打 `SKIP`）。
  实测：pristine 27,925 B → 打补丁 → SHA256 与手改版本**逐字节一致**；再跑 → `SKIP`；
  `--revert` → 回到 pristine 也逐字节一致。**重建源码树不再丢排版修复。**
* 既有边界：`g_syscall64_exit_to_kernel64` 是全局开关；信号按进程（非按线程）；
  futex 只 `WAIT`/`WAKE`；**没有 pthread** ——「能交替执行 + join 能返回」≠「pthread 可用」。
* `display:grid` 仍是主动降级成 block（`content/handlers/css/utils.h:39-43`）。

---

## §4 踩坑清单

1. **`get_resource_data` 交空 CSS 不报错**，代价是整页版面塌掉 —— 这类"合法但错误"的占位
   比报错更危险。凡是"先放个空的顶上"的地方都要写清**代价**与**验收判据**。
2. **判据必须能区分"作者尺寸被采用"与"没采用"**：夹具要带 `width/height`，且要有
   **非 flex 对照组**；不带尺寸的 div 的 9×20 是正常的 min-content，不是 bug。
3. **本构建没有 NDEBUG** → `assert()` 是**真 abort**。审上游代码时凡见 `assert(0)` 都当
   "崩溃点"看，不能当"静默失败"。
4. `[PLOT]` 打点有 8 条上限、`ink=` 采样可能停在版面完成前 —— 判据不要挂在这两个上。
5. `third_party/` 在 `.gitignore` 里：改它**不会**进 git。要么外部保存补丁，要么接受
   "重建即丢"。本轮改的 `layout_flex.c` 目前**只在工作区**，`docs/flex_surgery_v01222.md`
   里有 before/after 记录。
6. 发版脚本换代时 `TAGMSG` 替换**必须带 `TAGMSG = ` 前缀**（v0.12.21 那次漏了 → `NameError`）。

---

## §5 收尾状态

**已发版**（2026-12-02）：`tag v0.12.22` = `d7c75f7b99dd839131d6ee8c98584ab82f42d4d9`
（annotated → commit `76a28912`），GitHub Release **`465828661`**。

| 附件 | 大小 | sha256 |
|---|---|---|
| `vimtu64-64.iso` | 98,539,520 B | `1a9abb80afb5db531c9bbb2ce42e110f6db425df0e38fdedd7aa3bdbb69b9f69` |
| `vimtu64-64.img` | 47,766,016 B | `39e2fe9e46db2c8c7a1ce2f251ffd7b541f122279bde8cdc62d216837ef4e737` |

旧版 v0.12.21 附件 id/size/digest/updated_at **全等未动**。产物：`kernel64_os.bin`
见下、`browser.elf` **2,877,384**、`mtprobe.elf` 11,848。

| 测试 | 结果 |
|---|---|
| `tests/mt64_test.py` | **24/24**（kill force 6 / stack reclaim 6，全命中 boot 自检进程 slotchk/sigdemo，无一条 name=thr） |
| `tests/appstore64_test.py` | **34/34** |
| `tests/flock64_test.py` | **18/18** |
| `tests/vpm64_test.py` | **14/14** |
| `tests/vpm_host_test.py` | **79/79** |
| `tests/version64_test.py` | **8/8**（自报 `VimtuOS 0.12.22`，旧串 0 次） |
| `tests/viewer64_test.py` | **137/137** |
| `tests/browserflex64_test.py --fixture probe` | 112×56 / 113×56 / 113×56（修复前全 9×20） |
| `tests/browserflex64_test.py --url bing` | `boxes=139 flex=2 inline_flex=1 extents=960,471` |

合计 **314/314** 断言全过，全程不设 `PYTHONIOENCODING`（GBK 修复同时被验证）。

---

## §6 下一批（可选，按优先级）

1. **搜索框像素取证**：给 `[PLOT] text/rect` 加"只打前 N 条但可配置"，或加 `--shot` +
   宿主侧像素分析（注意上一轮的教训：窗口客户区有偏移、颜色阈值不可靠）。
2. **`layout_flex.c` 手术的保活**：把 6 处改动做成 `tools/netsurf_patch_flex.py`，
   在 `fetch_port_sources.py` 之后自动重放。
3. dpkg preinst/postinst + pty（工程三第 3 项）。
4. IDE/AHCI 驱动层串行化证明（v0.12.20 起就欠着）。
5. `display:grid` 真正布局（现在是主动降级成 block）。
