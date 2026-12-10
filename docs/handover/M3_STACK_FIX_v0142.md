# 用户栈 64 KiB → 252 KiB：M3 那 17 站崩溃的定因与修复（v0.14.2，第十六批）

> 前置：[M3_DISK_CONTROL_v0142.md](M3_DISK_CONTROL_v0142.md)（读盘归因被推翻 + 17 站崩溃表）、
> [HANDOVER_v0142_disk_refuted_crash.md](HANDOVER_v0142_disk_refuted_crash.md) §3（本批的入口）。
> 本批只做用户点名的那一条：先证后修、反向对照、只重测相关站、回归 version64/viewer64。

---

## 0. 结论

**崩溃点是用户栈溢出（64 KiB 用光），不是 Duktape 算错、也不是读盘。**
把用户栈放大到 **252 KiB（63 页）** 后：

| 站 | 修前（64 KiB） | 修后（252 KiB） |
|---|---|---|
| csdn | 崩 `#PF err=0x6 cr2=0x10000FFF8 rip=0x10027BD31`，read=FAIL | **read=PASS**（409 s，boxes=2325，`[PLOT]=24`，页墨 9893） |
| zhihu | 崩（上一轮 `#PF err=0x6 cr2=0x10000FFF8 rip=0x10027BD35`；本轮改前已漂成 `#GP cr2=0x100800000`） | **read=PASS + inter=PASS**（364 s，boxes=240，`[PLOT]=17`，页墨 3580） |
| qq | 崩 `#PF err=0x6 cr2=0x10000FFE8 rip=0x10028B73A` | **仍崩，但签名换了**：`#PF err=0x15 cr2=0xFFFFFFFF rip=0xFFFFFFFF`（跳 -1，不是栈底） |
| ifeng | 崩 `#PF err=0x6 cr2=0x10000FF98 rip=0x10028B73A` | **仍崩，但签名换了**：`#PF err=0x5 cr2=0x18 rip=0x100153B61`（近零读） |

**反向对照（撤掉修复必须回到同一崩溃）**：往系统卷注入 `/etc/stack64k.on` 让装载器退回 64 KiB，
同一个 csdn 立刻崩在**逐位相同**的现场：

```
#PF err=0x0000000000000006 cr2=0x000000010000FFF8 rip=0x000000010027BD31 sig=11
```

⇒ 栈溢出这条**确证已修**；qq / ifeng 暴露的是**另一个**缺陷（下一批入口见 §5），本批不猜、不修。

---

## 1. 崩溃点怎么定位到指令（零构建，靠符号表）

`build64/browser.elf` 未 strip（`.symtab` 12570 项），`ET_EXEC`、`Entry 0x100090200`，
第一个 LOAD 在 `0x100090000`。地址→文件偏移由 LOAD 段推出（`off = va - 0x100090000`），不靠猜。

| 站 | rip | 符号 | 触发指令 | 源码（无 DWARF，按文件读） |
|---|---|---|---|---|
| csdn | `0x10027BD31` | `duk_heap_strtable_intern_checked+0x1` | `push r15` | `third_party/netsurf/content/handlers/javascript/duktape/duktape.c:56162`（函数序言） |
| zhihu | `0x10027BD35` | `duk_heap_strtable_intern_checked+0x5` | `push r13` | 同上（+4 字节） |
| qq / ifeng | `0x10028B73A` | `duk__numconv_parse_raw+0x5a` | `mov [rsp+0x8],rbx` | 同上文件 `:90043`（`thr` 溢写） |

两个地址都落在纯 Duktape 块 `0x10026c950 … 0x1002d6040`（636 个 FUNC 符号全 `duk*`，0 个别的），
与 `user/browser/*.o` 无关（最低的 `vimtu_*` 符号在 `0x100138810`，低 1.4 MB）。

**为什么说"是栈溢出、不是这两个函数算错"**：两条指令都是**函数序言里的第一条压栈**，
把 `cr2`（写失败地址）反解回 `rsp`：

| 站 | cr2 | 触发指令 | 故障时 rsp | 结论 |
|---|---|---|---|---|
| csdn | `0x10000FFF8` | `push r15` | `0x100010000` | **正好等于栈底**（`USER64_STACK_VA64`），再压 8 B 就出界 |
| qq | `0x10000FFE8` | `mov [rsp+8]` | `0x10000FFE0` | 已在栈底**下方**一页 |
| ifeng | `0x10000FF98` | `mov [rsp+8]` | `0x10000FF90` | 同上 |

`err=0x6` = P=0（页不存在）、W=1（写）、U=1（用户态）⇒ 往"栈底下方未映射页"写。
栈底以下没有 guard page（`kernel/*` 里 0 处用户栈 guard），溢出不报错、一直走到 unmapped 才崩。

本批同时给故障行加了 `rsp=` 字段（`kernel/sig64.cpp`），以后这类故障不必再反解：
`[SIG64] fault pid=… #PF err=0x6 cr2=0x… rip=0x… -> sig=11 rsp=0x…`

---

## 2. 修法（以及为什么是 252 KiB 而不是更大）

改前：`USER64_STACK_VA64 = 4GiB+64KiB`，`USER64_STACK_BYTES64 = 64 KiB`，栈顶 4GiB+128KiB。
窗口里它上面紧挨着的固定分区：brk `4GiB+256KiB`(+64 KiB)、shell 邮箱 `4GiB+384KiB`、
自检页 `4GiB+512KiB`、mmap `4GiB+576KiB`。`syscall64_selftest64` 的 bit0 要求
**栈顶 < brk 底**（严格）与 **brk 顶 ≤ mmap 起点**。

所以不搬 brk 最多 188 KiB；本批把 **brk 固定区从 `4GiB+256KiB` 上移到 `4GiB+320KiB`**
（正好停进它与 shell 邮箱之间的空档），栈拿到 **252 KiB**：

```
栈    [4GiB+0x10000, 4GiB+0x4F000)   252 KiB（63 页）  ← 原 64 KiB
brk   [4GiB+0x50000, 4GiB+0x60000)    64 KiB（原 +0x40000）
邮箱   4GiB+0x60000（未动）  自检页 4GiB+0x80000（未动）  mmap 4GiB+0x90000（未动）
```

改动清单：
* `kernel/usermode64.h`：`USER64_STACK_BYTES64 = 252ULL * 1024ULL`、`USER64_BRK_VA64 = 0x100050000`。
* `kernel/elf64.cpp`：栈页数/栈顶**改走运行时函数** `e64_stack_bytes64()`（见下），`e64_build_stack64` /
  `e64_build_stack_argv64` / 映射循环 / 自检断言四处统一。
* `user/{busybox,tcc,lua,make,micropython}/*drv.c`：`old_top = U64_STACK_VA64 + 0x10000ULL` →
  **`+ 0x3F000ULL`**（这 5 个 ring3 换栈驱动必须知道内核栈顶，`tools/drv_stack_gate.py` 把关；
  实测 `[DRVSTACK] ok=1 stack=258048 users=5`）。
* `kernel/sig64.cpp`：故障行追加 `rsp=`（取证用，不改行为）。
* `kernel/terminal64.cpp`：`user stack … (16KiB)` 这句**陈旧文案**改成按常量打印（原来写死 16KiB，
  从 v0.12.4 起就已经是错的）。

### 反向对照门（为什么不是一个编译期开关）

栈大小是编译期常量；若不给运行时门，"撤掉修复"就得为每次对照重编内核。所以
`kernel/elf64.cpp` 新增：

```cpp
static uint64_t e64_stack_bytes64() {   // 首次 exec 查一次，之后缓存
    legacy = vfs64_read64("/etc/stack64k.on", &probe, 1) > 0;
    return legacy ? 64 KiB : USER64_STACK_BYTES64;   // 不带这个文件 = 修复后的产品行为
}
```
打点：`[ELF64] stack bytes=258048 (default)` / `… =65536 (legacy gate /etc/stack64k.on)`。

---

## 3. 夹具侧修掉"在等一个已死进程"（本批第一件事）

`tests/js_m3_test.py` 新增 `browser_crash(log)`：按 `[APPREG64] appload exec=/bin/browser pid=N`
取**浏览器自己的 pid**，再看 `[SIG64] fault pid=N` / `[PROC64] exit pid=N code=…`。
命中即结束等待、判 `read=FAIL`、把签名写进 CSV 的 `crash` / `crash_sig` 两列。

**门限一字不动**：`RENDER_WAIT_S` 仍 600，没出 `render boxes` 仍是 FAIL，三证（boxes/`[PLOT]`/页墨）不变。
`--build-only` 新增三条自证（离线，不启 QEMU）：

```
PASS B5a 不误停：只有内核 sigdemo 的 fault（pid=21）不许算浏览器崩溃
PASS B5b 会红：浏览器 pid 真崩时必须取到签名
PASS B5c 反向对照：同一段日志去掉 pid=26 的 fault 就必须回到空串
```

### 改前 / 改后单站耗时（同一夹具、同一门限）

| 站 | 改前总耗时 | 改后"等到崩溃" | 改后总耗时 |
|---|---|---|---|
| csdn | 734 s | 266 s | 463 s |
| zhihu | 741 s | 80 s | 220 s |
| qq | 736 s | 28 s | 168 s |
| ifeng | 734 s | 122 s | 261 s |
| people（PASS 站，不许误停） | 338 s | 没有 `[crash]` 行 | 433 s |

（people 338→433 s 是**宿主抖动**，不是回归：它的判据结果仍是 read=PASS / inter=PASS。）

---

## 4. 修后重测（只测相关站，不回扫 30 站）

新镜像（`build64.sh` 整构建 `EXIT=0`，ISO 100,536,320 B）上：

```
[1/4] csdn   409s read=PASS inter=FAIL  boxes=2325 plot=24 page_ink=9893  | scroll_diff=0.5277 page2_ink=20
[2/4] zhihu  364s read=PASS inter=PASS  boxes=240  plot=17 page_ink=3580  | scroll_diff=0.0723 page2_ink=3571
[3/4] qq     265s read=FAIL  crash #PF err=0x15 cr2=0xFFFFFFFF rip=0xFFFFFFFF（等了 110s 收表）
[4/4] ifeng  190s read=FAIL  crash #PF err=0x5  cr2=0x18       rip=0x100153B61（等了 32s 收表）
```

* **csdn 的 inter=FAIL 是反向对照抓到的真现象**：滚动后 `page2_ink=20`（<300）——第二帧不是页面了。
  这一条**未修、未定因**，如实登记。
* qq / ifeng 的两条新签名都不是"踩栈底"：`cr2=0xFFFFFFFF`（跳 -1）、`cr2=0x18`（近零读）。
  `err=0x15` 那条是取指保护违例，说明 PC 跑飞；本批不猜是哪一行。

### 反向对照（同一构建，只多一个文件）

```
py -3 m3disk.py --name rev_csdn --url https://www.csdn.net/ --gate stack64k.on
-> boxes=-1  crash=#PF err=0x0000000000000006 cr2=0x000000010000FFF8 rip=0x000000010027BD31 sig=11
```
与改前的 64 KiB 崩溃**逐位相同** ⇒ 修复点就是栈大小，不是别的东西顺带好了。

---

## 5. 下一批入口（本批不碰）

1. **qq / ifeng 的新崩溃**（`cr2=0xFFFFFFFF rip=0xFFFFFFFF`、`cr2=0x18 rip=0x100153B61`）：
   按 `build64/browser.elf` 的 `.symtab` 继续反解，`rip=0xFFFFFFFF` 说明是**间接跳转目标被写坏**，
   查"谁写了那个函数指针"比查 Duktape 更可能命中。
2. **csdn 滚动后第二帧丢内容**（`page2_ink=20`）：inter 判据已抓到，未定因。
3. **栈还能不能再大**：252 KiB 是"不搬 5 个固定分区"的上限；再大必须动
   `SH64_MAIL_VA64` / `USER64_TEST_VA64` 或把栈整体搬到 mmap 之上（牵连 5 个 ring3 驱动的
   `U64_STACK_VA64`）。**本轮不搬，如实留档。**
4. 既有欠账原样留着：`vimtu_tab_new` 焦点分流、`document.title`、10 Tab×1 MiB、
   sina 302 / TLS 跟随、DMA 四块。
