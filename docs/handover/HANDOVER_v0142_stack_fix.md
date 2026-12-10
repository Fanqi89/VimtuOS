# HANDOVER v0.14.2 —— 第十六批：崩溃即停 + 用户栈 64 KiB → 252 KiB（先证后修 + 反向对照）

> 版本真源 `build64.sh:106` = `"0.14.1"`；**未打 tag、未发 Release**；已发布附件与软件库仓库未动。
> 前序：[HANDOVER_v0142_disk_refuted_crash.md](HANDOVER_v0142_disk_refuted_crash.md) §3 = 本批入口。
> 本批证据：[M3_STACK_FIX_v0142.md](M3_STACK_FIX_v0142.md)（定位到指令、修法、反向对照）、
> [M3_DISK_CONTROL_v0142.md](M3_DISK_CONTROL_v0142.md)（上一批的两条件对照 + 17 站崩溃表）。

---

## 1. 当前状态

| 项 | 值 |
|---|---|
| HEAD | 本批收尾提交（本地 `main`）；上一批 `d40b7e4d` 已 push |
| 版本真源 | `build64.sh:106` = **`"0.14.1"`**（未 bump） |
| tag / Release | 未打、未发；已发布附件与软件库仓库未动 |
| 镜像 | 本批**一次整构建 `EXIT=0`**（含栈/brk 改动），`build64/sysdisk.img` + `vimtu64-64.iso`（100,536,320 B）可用 |
| `qemu-system-x86_64` | **0**（每次跑完都核过） |
| 工作区 | 只剩 ` D res/wallpapers/5.jpg` + `?? Fonts/*`（历史遗留，不提交） |

### 本批做完的

1. **夹具侧：崩溃即停**（`tests/js_m3_test.py`）
   * 新增 `browser_crash(log)`：pid 取自 `[APPREG64] appload exec=/bin/browser pid=N`，
     再看 `[SIG64] fault pid=N` / `[PROC64] exit pid=N code=…`；命中即收表、判 FAIL、签名进 CSV
     （`crash` / `crash_sig` 两列，`save()` 的 `FIELDS` 也一起扩了，否则下次写 CSV 会把这两列冲掉）。
   * **门限一字不动**（`RENDER_WAIT_S` 600、三证判据、B3/B4 反向对照全保留），只修"在等一个已死进程"。
   * 新增离线自证 B5a/B5b/B5c（`--build-only`，不启 QEMU）：不被内核 `sigdemo`（pid=21）骗到 / 真崩必须取到签名 / 去掉那条必须回到空串。
   * 改前 → 改后单站耗时（同一夹具）：csdn 734→463 s（等待段 266 s）、zhihu 741→220 s（80 s）、
     qq 736→168 s（28 s）、ifeng 734→261 s（122 s）；PASS 站 people 没有 `[crash]` 行（不误停）。
2. **定位到指令（零构建，靠 `.symtab`）**
   * `build64/browser.elf` 未 strip，`Entry 0x100090200`，首个 LOAD `0x100090000`；地址→偏移由 LOAD 段推出。
   * csdn `rip=0x10027BD31` = `duk_heap_strtable_intern_checked+0x1`（`push r15`）；
     zhihu `+0x5`（`push r13`）；qq/ifeng `rip=0x10028B73A` = `duk__numconv_parse_raw+0x5a`（`mov [rsp+8],rbx`）。
   * 由 `cr2` 反解 rsp：csdn 故障时 rsp **正好等于栈底 `0x100010000`**；qq/ifeng 已在栈底下方。
     `err=0x6` = 写不存在的用户页 ⇒ **64 KiB 用户栈被 Duktape 用光**，两条指令都是受害者（函数序言第一条压栈）。
3. **修：用户栈 64 KiB → 252 KiB**
   * `kernel/usermode64.h`：`USER64_STACK_BYTES64 = 252ULL * 1024ULL`；
     `USER64_BRK_VA64` 上移 `4GiB+256KiB` → `4GiB+320KiB`（腾出空间，正好停在 shell 邮箱前）。
   * `kernel/elf64.cpp`：栈顶/页数/自检断言四处改走运行时 `e64_stack_bytes64()`。
   * `user/{busybox,tcc,lua,make,micropython}/*drv.c`：`+ 0x10000ULL` → `+ 0x3F000ULL`
     （`tools/drv_stack_gate.py` 实测 `ok=1 stack=258048 users=5`）。
   * `kernel/sig64.cpp`：故障行追加 `rsp=`（取证用）；`kernel/terminal64.cpp`：写死的 `(16KiB)` 陈旧文案改成按常量打印。
   * **运行时反向门** `/etc/stack64k.on`：文件在 → 退回 64 KiB；不在 → 252 KiB（= 修复后的产品行为）。
4. **先证后修 + 反向对照（都已跑）**
   * 修后（252 KiB）：csdn **read=PASS**（409 s，boxes=2325，plot=24，页墨 9893）；
     zhihu **read=PASS + inter=PASS**（364 s，boxes=240，plot=17）。
   * 反向对照（注入 `/etc/stack64k.on` → 64 KiB）：csdn 崩在**逐位相同**的
     `#PF err=0x6 cr2=0x10000FFF8 rip=0x10027BD31` ⇒ 修复点就是栈大小。
5. **回归**：`version64` **8/8 PASS**、`viewer64` **137/137 PASS**，每套后 `qemu=0`。

---

## 2. 被推翻 / 改口的旧结论（逐条留痕）

1. **「`code=139` 是内核 `sigdemo`，所以浏览器没崩」**（v0.14.2 第十四批）—— 只对 `pid=21` 成立。
   本批起按 `[APPREG64] appload exec=/bin/browser pid=N` 取浏览器自己的 pid，**不许拿日志里第一个 fault 当崩溃**。
2. **「12 站 600 s 没出 `render boxes` = 读盘慢」**（同批）—— 已在第十五批推翻（581 s 零读盘），
   本批再确认：那批站是**崩溃**，其中 4 站里 2 站就是**用户栈溢出**。
3. **「栈 252 KiB 是随手取的」** —— 不是：`syscall64_selftest64` bit0 要求「栈顶 < brk 底」（严格）、
   「brk 顶 ≤ mmap 起点」。不搬 brk 最多 188 KiB；搬了 64 KiB 的 brk 才拿到 252 KiB。
   **再大必须动邮箱/自检页或整体搬栈（牵连 5 个 ring3 驱动），本批不做。**
4. **「moe 是稳定崩的」** —— 不成立：本批两次跑 moe，一次 735 s 崩、一次 287 s **read=PASS + inter=PASS**
   （`boxes=849`）。**崩溃是内容/时序相关的非确定性**，所以"某站稳定复现某签名"这句要在每轮实测后再说。

---

## 3. ★ 唯一待执行入口（照顺序做，别自己加塞）

① **qq / ifeng 的新崩溃**（本批修完栈之后暴露出来的**另一个**缺陷）：
   * qq：`#PF err=0x15 cr2=0xFFFFFFFF rip=0xFFFFFFFF`（取指保护违例 + PC 跑到 -1 ⇒ 间接跳转目标被写坏）；
   * ifeng：`#PF err=0x5 cr2=0x18 rip=0x100153B61`（近零读）。
   先按 `build64/browser.elf` 的 `.symtab` 把 `rip=0x100153B61` 解成符号，再查"谁写了那个函数指针/那个对象"。
   **定位到行之前不许改代码。**

② **csdn 滚动后第二帧丢内容**：`scroll_diff=0.5277` 但 `page2_ink=20`（<300），inter 判据的反向对照抓到的真现象。
   未定因，别当成判据问题先改判据。

③ 本批不碰、留下一批：`vimtu_tab_new` 焦点分流、`document.title`、10 Tab×1 MiB、sina 302 / TLS 跟随、
   **DMA 四块**（AHCI 零改动对照 / 机制打点基线 / `copy_ms` ±25% 多次同条件 / PRD·BM·完成等待·失败回退）。

④ **不回扫 30 站**（用户明确）：只重测相关站。CSV 已按本轮实测更新那几行，
   `crash` / `crash_sig` 两列在 `save()` 里已扩进 `FIELDS`，不会被冲掉。

---

## 4. 硬纪律

* QEMU **独占串行**；构建期间不跑 QEMU；失败保持当前可用镜像。
* 版本仍 **0.14.1**，不打 tag、不发 Release、不碰已发布附件、不动软件库仓库。
* **禁止编造串口/像素/PASS 数**；未知写 `UNVERIFIED`；**禁止改期望值凑绿**（只许修"测错了什么"）。
* **改 `USER64_STACK_BYTES64` 必须同改 5 个 `*drv.c` 的 `old_top`**（`tools/drv_stack_gate.py` 会拦；
  写错 = ring3 一进就 #PF，v0.12.4 真事故）。
* 「撤掉修复必须回到同一崩溃」这类对照，用**运行时门文件**（本批 `/etc/stack64k.on`），
  不要为每次对照重编内核；门文件不存在时**产品行为必须是修复后的行为**。
* 反向对照替身（本批 `m3disk.py`）**直接 import `tests/js_m3_test.browser_crash`**，不许两套判据各写一遍。
* `Edit` 的 `PUT` 行号会漂（本批又踩 3 次：`usermode64.h` 多吃了两行常量、`terminal64.cpp` 改错行、
  `m3disk.py` 把 `--login` 的 help 行弄重）。**每次 PUT 前 Read 目标区并核行号，改完 `py -m py_compile` + 通读。**
* commit message 用 `Write` 生成并核前三字节不是 `EF BB BF`。

---

## 5. 恢复后第一件事

先读本节 + [M3_STACK_FIX_v0142.md](M3_STACK_FIX_v0142.md) §0/§5，再按 §3① 去解 qq 的 `rip=0xFFFFFFFF`。
**不要再回扫 30 站、不要先开 DMA、不要再调栈大小**（252 KiB 是当前布局上限，已经实证有效）。
`build64/sysdisk.img` 与 `vimtu64-64.iso` 是可用镜像。
