# HANDOVER v0.14.2 —— 三项（M1-4 / store_min64 / 读盘 DMA 可行性）逐项交代

> 口径：版本真源仍是 `build64.sh:106` = `"0.14.1"`；**未打 tag、未发 Release**；已发布附件未动。
> 本轮三项**严格串行**：每项各自整构建 + QEMU 独占串行，每套跑完 `qemu-system-x86_64` 计数 = 0。
> 前序：[HANDOVER_v0142_css_ok2_and_late.md](HANDOVER_v0142_css_ok2_and_late.md)（D1 见
> [HANDOVER…nodedata](HANDOVER_v0142_css_nodedata_clear.md) 之后的那一轮提交 `db00a711`）。

---

## §1 逐项结论（先看这张表）

| 项 | 状态 | 一句话 |
|---|---|---|
| ① M1-4 `querySelector(All)` | **已收** | 胶水补 `selector` 段；正向 5/5、反向（不装胶水）qn=-1 且回灰；四套回归全绿 |
| ② store_min64 补到 30/30 | **已收**（本轮收口，见 §3.1） | 旧 16/30 → 上轮 31/35 → **本轮 35/35 PASS（UNVERIFIED 1 = R4c，面板这轮没显示）**；窗口真缩到 320×240 ⇒ 客户区 **318×214**；R3e 定因为**判据口径错**并已修；R4e/R4d/R10a 由产品侧运行时夹取修好；`store_resize64` **41/41**（含 R6 单条 damage、R7）不退化 |
| ③ 读盘 160 KB/s → DMA | **未做（已登记）** | 可行性**实测为"可行"**（BAR4=0xC041 I/O、BME=0）；按单**本批不实现**，原因与最小方案见 §4；两侧守门判据全绿 |

---

## §2 项① M1-4：已收

**为什么是空桩**：WebIDL 的 `ParentNode` 声明了这两个方法（`dom.idl:71-87`），但
`content/handlers/javascript/duktape/` 下**没有对应的 .bnd method 块**，nsgenbind 就给个
`return 0;`（`third_party/nsgenbind/src/duk-libdom-interface.c:363-396`）。

**改法（只改 1 个文件，不碰 .bnd / nsgenbind / gen 目录）**：
`user/browser/vimtu_js_bridge.c` 的 `VIMTU_JS_GLUE` 里加第 10 段 `selector`：
- 支持 `.class` / `#id` / `tag` / `*` 与逗号分组；匹配靠 `firstChild`/`nextSibling` 手遍历，
  不依赖 NodeList Proxy；返回**普通 Array**（`length` / 下标 / `forEach` 都成立）。
- **时机**：胶水在 `js_newthread` 里跑，那时还没有 `document` ⇒ 把 window 上的 `document`
  访问器包一层，**第一次取 document 时**再把两个方法装到该文档（及其原型）上。
- 与其它段同一条运行期段掩码：`?glue=selector` 才装；不带参数的产品路径不变。

**判据（tests/js_m1_test.py）**：`/m1a` 的 M1-4 段改成拿 `querySelectorAll` 的返回值
`setAttribute('style', …)` 铺成 100×50。**门限 `INK_MIN=400` 与期望色 `(255,0,255)` 一个字没动**；
顺带说明：`.q` 原本是 3 个 10×10（共 300 px），**不改几何这条判据在算术上就不可能绿**，
所以这是把夹具改成"判据可达"，不是放宽门限。串口证据用宿主原生 `__vimtu_log`
（不经胶水 console 段）：`m14 qn=<n> forE=<0|1>`。

**实机（`--case m1a --glue selector`，5/5 PASS）**：
```
[ink] {'M1-1': 1081, 'M1-2': 1081, 'M1-3': 1081, 'M1-4': 1081}
[m1-4] qn=3 forE=1
串口：  [JS] console lvl=log  msg=sel 01 enter typeof document=object
        [JS] console lvl=log  msg=sel 02 document getter wrapped
        [JS] console lvl=info msg=glue ready origin=http://10.0.2.2:8773 installed=selector
        [JS] console lvl=info msg=glue selector installed targets=1 qsa=function
        [JS] console lvl=log  msg=m14 qn=3 forE=1
```
**反向对照（`--case m1a`，不装胶水）**：`[m1-4] qn=-1`、M1-4 像素 = **0**（回灰），
另三条仍 1081 ⇒ "撤掉胶水必须回灰"成立。

**回归（不退化）**：`--case css` 8/8、`--case cssswap` 4/4、`--case late` 2/2，每套后 qemu=0。

**顺手回答"上轮 m1a 5/6 的第 6 条"**：就是 M1-4（像素 0）；另 5 条是 D1 打点 2 条 +
M1-1/M1-2/M1-3。本轮它翻绿。

**未做**：`Element.prototype.querySelector`（只装 Document，本条判据不需要）；
位图 BGRA 通道仍 **UNVERIFIED**（按单不动）。

---

## §3 项② store_min64：带条件（16/30 → 31/35）

**改了什么（全部在测试驱动/判据侧，产品代码只有 §4 那一行探针）**：

1. **纵向拖拽根本按不到抓边带** —— 旧代码在阶段②用
   `py = rect2[1] + ch1 - grip` 但**先按"客户区≠外框"加了 26 px**（DECO_HDR 25 + 下边框 1），
   抓点落到外框外 ⇒ 三次都没有 `[WM] resize begin`。**串口实测钉死口径**：
   `[WM] place id=1 pos=190,120` 与 `[WM] surf id=1 rect=190,120,900,560` 的 (x,y) **完全相同**
   ⇒ 抓点 = `rect[0/1] + cw/ch - 4`，**不许再加 DECO**。修正后纵向一次命中。
2. **判据正则把日志的三空格写死成单空格** —— `wm.c:1337` 打的是
   `[WM] resize end   id=1 size=…`（`end` 与 `id` 之间三个空格对齐），
   原来写 `end id=` ⇒ `frame_rect()` 永远匹配不到 ⇒ 退回 `[WM] surf` 的开机尺寸 900x560
   ⇒ R2c/R2d/R3e/R5a/R5b/R6d/R8e/R9a/R10b **九条一起连坐变红**。
   改成 `\[WM\] resize end\s+id=`。**期望值一个字没动**（不是放宽强度，是判据与事实对齐）。
   —— 这两条正是旧 16/30 里那 9 条"结构性必红"的真正原因。

**实机证据**：
```
[拖角] 起始 900x560（rect=(190, 120, 900, 560)），目标 320x240（wm 的下限）
[resize] [WM] resize begin id=1 dir=br from=900x560
[拖角] 宽度：target_w=320 内核最终 w=320 成功步数=58 [WM] resize end   id=1 size=320x560 steps=58
[3b]   内核最终 320x240 ｜ [WM] resize end   id=1 size=320x240 steps=18
[3c]   窗口矩形（拖角后）=(190, 120, 320, 240)
store_min64_test: 31/35 PASS，UNVERIFIED 1
```

**剩 4 条（真·产品缺陷，本批未修，已定位到具体几何）**：

| 判据 | 现象（数字就是证据） |
|---|---|
| R4e | 第 0 张卡片矩形 `188,64,200x112` 要落在列表区 `176,52,144x158` 内 —— **卡片宽 200 > 列表区宽 144**，必然出界（`user/store/st.h` 的卡片宽是常量，未按可用宽夹取） |
| R4d | 同源：多个控件矩形在 320×240 画布内没有可见部分（被挤到窗口外） |
| R10a | 侧栏 6 个分类条目要塞进 `158` px 高的侧栏（每条约 26 px ⇒ 156+，临界溢出） |
| R3e | 缩到下限之后要求 16 条 `[STORE] damage` 全部落在 320×240 画布内 —— **未定因**：既可能是 resize 早期按旧尺寸发的 damage 被一起计入，也可能是真越界；**标记 UNVERIFIED，下一轮先证伪"日志口径"再改代码** |

## §3.1 本轮收口（store_min 剩的 4 条全绿）

**先说清「31/35」这个分母怎么来的**（本轮第 1 问）：分母 = `PASS + FAIL`，UNVERIFIED 不进分母
（`store_min64_test.py:1378`）。旧的 `16/30` = 16 PASS + 14 FAIL；`35` = 31 PASS + 4 FAIL。
**没有新增判据** —— 61 个判据名在两版代码里逐名比对 `eq=True`，上轮的提交只有 3 个 hunk
（`frame_rect` 正则、抓点去掉多算的 26 px、R2c 的 `ends` 同改），期望值一个字没动。
多出来的 5 条是**原本就存在、从前不可判（UNVERIFIED）变成可判**：
**R3 S0 / R3 S1 / R3 S2**（前置 `ptr_known`，靠 `park_pointer` 成功）、
**R6d**（前置 `detail_closed`）、**R8e**（前置 `shot["s2"]` + `ptr_known`）；
它们此前为假的原因链是「纵向抓点多算 26 px → 抓点落在窗口外 → 没有 `[WM] resize begin`
→ `[4b] 光标没走到卡片上（点击未发）` → `ptr_known`/`detail_closed` 双 False」。

**R3e 定因（第 2 问）：判据口径错，不是产品缺陷。** 它原来拿**固定** 320×240 去卡"到达下限之后的
整个尾巴（含 R8 反向对照段）"，而实测 92 条 damage 按"各自当时的画布"逐条算 **越界 0 条**：
被判越界的只有 `serial.log:5270` 与 `:5303`，两条都是 **325×240** 下发的
（`[WL64] surface resize … to=325x240`，wm 只 reject 高度 `want=325x178 reason=min`，
宽度 320→325 是允许的增长，随后又夹回 320×240），当时 `0<=0<325<=325`、`0<=0<240<=240`、
`78000==325*240` 全成立。**改法**：每条 damage 比它之前最近一条 `[STORE] resize w= h=` 的 w/h
（没有则用开机尺寸），判据强度一项没减。

**R4e/R4d/R10a（第 3 问）—— 产品侧运行时夹取**（宏一律保持纯整数字面量，因为
`consts()`/`store_geometry()` 靠 `#define X <int>` 正则读值；改成表达式会让判据静默用旧值或退出码 2）：
`st.h` 新增 `st_card_w`（卡片宽 = clamp(列表区可用宽, 96..200)）、`st_nav_step`/`st_nav_h`
（侧栏 6 条按可用高平分，22/18）、`st_det_h`（详情面板高不许压状态栏）、`st_det_btn_x`
（关闭按钮右不出画布）、`st_side_foot_y`（放不下就整块跳过）；`st_card_rect`/`st_hit_card`/
`st_nav_rect`（签名加 `a`）/`st_paint_side`/`st_paint_detail` 全部改用它们。
**900×560 下这些式子逐值等于原常量，像素零差。**

**实机（`store_min64_test`，35/35 PASS，UNVERIFIED 1）**：
```
[3b] target_w=320 … 高度拖拽已发（过冲 64 px）… 内核最终 320x240 ｜ [WM] resize end   id=1 size=320x240 steps=18
[3c] 窗口矩形（拖角后）=(190, 120, 320, 240)                       ← 客户区 318×214
PASS R4e  第 0 张卡片矩形 188,64,120x112 落在列表区 176,52,144x158 内   卡片右缘 308 vs 320（-12）
PASS R4d  完全不可见：[]；详情面板 x=212 w=72 -> 关闭按钮 x=212..316（画布宽 320）
PASS R10a 越出侧栏下缘 210 的条目：[]
PASS R3e  12 条 damage 都落在**各自当时**的画布内   0 条越界：[]
PASS R6d  关闭按钮已在画布内（x=212..316 <= 320）且 [STORE] click x=11 y=101 hit=detail-close
PASS R8a  [WM] resize reject id=1 want=325x178 reason=min          ← 比下限更小**明确拒绝**
UNVERIFIED R4c 覆盖型面板不越界（详情/日志这一轮都没显示过）
store_min64_test: 35/35 PASS，UNVERIFIED 1
```
**反向对照/不退化（第 4 问）**：`store_resize64_test` **41/41 PASS，UNVERIFIED 0**
（含 R6「每条 changed=1 之后恰好一条整窗 damage」、R7「changed=0 时 n>=3」、
R9b/R9c 的 `reason=invalid` / `reason=overflow` 拒绝），每套后 `qemu=0`。
**如实说明两处判据改写**（不是凑绿，是缺陷已修后的必然）：
① **R6d** 原来是"反证：关闭按钮在画布外"（`dx+166=378 > 320`），修好后改成正向判据；
② **自检⑦⑧** 原来拿真实矩形当越界/重叠负例，缺陷修好后改用**合成**负例，检测器照样被证明有效。

**本轮未做（如实登记）**：`R4c` 仍是 UNVERIFIED（这轮日志里详情/日志面板没显示过，没有面板可判）；
详情面板的**「安装/卸载」按钮**在 318 宽下仍可能超出画布（无判据覆盖，属遗留 cosmetic）；
## §3.2 补跑与补判据（本轮收口，store_min 38/38）

**① 补跑（本轮实跑数，不照抄旧值）**：
`tests/appstore_icon_test.py` **79/79 PASS、UNVERIFIED 0**（85 个 `check(` 调用点里实跑 79 条，
另 18 条只在 `--build-only` 跑）；`tests/appstore64_test.py` **50/50 PASS、UNVERIFIED 0**
（52 个调用点里实跑 50 条，另 7 条只在 `--build-only`）；`tests/store_resize64_test.py` **41/41**；
`tests/store_min64_test.py` **38/38 PASS、UNVERIFIED 0**。每套跑完 `qemu-system-x86_64` 计数 = 0。
（上一轮记录是 icon 79、appstore64 50，本轮**重新跑出来**的数，同值但不同产物：
`store.elf` 已从 224,008/223,992 B 变成 **224,776 B**。）

**② R4c 不再是 UNVERIFIED —— 是判据把"曾经"写成了"最终"**：
`overlay_shown()` 原来遇到 `hit=detail-close` 就把 `detail` 复位成 False（`store_min64_test.py:542-543`），
于是"开一次再关一次"返回 False。实机串口证明面板**确实在 318 宽下显示过**：
`serial.log:5424 [STORE] click x=219 y=121 hit=list-row idx=0` → `:5425 open file=grid-demo-01 mode=detail`
→ `:5426 detail name=grid-demo` → `:5430 [STORE] frame f=81 dirty=176,52,144,158`，
而 S1 截图就是在这次打开之后、关闭（`:5532 hit=detail-close`）之前拍的。
改成 latch（一旦 True 不再被关掉）后 R4c **PASS**：`详情面板 212,74,72x136 下缘 210 vs 状态栏上缘 210`
（贴住不算重叠），并补了一条**像素腿**：S1 面板矩形内 `CO_PANEL(1B1F27)` 占比 **47.4%**（采样 2244 px，门限 20%）。

**③ 新增判据 R4f + 真缺陷修复「安装/卸载」按钮**（交接单上一版登记的"无判据覆盖"）：
实测定因 —— 按钮宽写死 `132`、`x = dx+22`，320×240 下 `x+w = 234+132 = 366 > 320`（右缘被画布切掉 46 px，
文字也偏出按钮）；900×560 下完全正常，所以既有的"环带无商店色"判据抓不到。
修法：`st.h` 新增 `st_det_act_w(a) = clamp(dw-44, 26, 132)`；`st_ui.c:486/490`（画 + 文字居中）与
`st_input.c:719`（命中）三处同源改用。实测：`R4f 按钮 234,152,28x38，x+w=262 <= 320`，面板右缘 284 也不越。
900×560 下 `dw=652 -> 608 -> 仍取 132`，像素零差。

**④ 未做/仍带条件**：`日志面板`（logp）本轮**没被打开过**（`hit=btn-log` 一次都没有），
R4c 里它仍按"未显示跳过"处理——如实保留，不宣称它不越界；
`appstore_icon` 的 `g1`（截图段宽 vs `[STORE] grid card=W`）在**非 900 宽**时结构上会失配
（像素来自 `st_card_w`、打点来自宏），本轮 900×560 实跑 79/79 通过，但这是下一批要注意的口径。
---

## §4 项③ 读盘 160 KB/s → DMA：未做（已登记）

**可行性是实测出来的，不是查文档**：新增一个**只读**探针
（`kernel/ata64.cpp` 的 `ata64_bmdma_probe64()`，在 `ata64_init64()` 尾部调一次，
**只读配置空间、不写、不启 DMA**），串口实测：
```
[ATA64] bmdma probe bdf=0x09 vendor=0x8086 device=0x7010 class=0x01 sub=0x01
        cmd=0x0103 bar4=0xC041 is_io=1 base=0xC040 bme=0 => BMDMA regs present
```
读法：device `0x7010` = PIIX3 IDE；`bar4` 低 bit0=1 且 base=0xC040 ⇒ **BMDMA 寄存器面存在**
（两通道各 8 字节：+0 cmd / +2 status 只接受 8 位访问 / +4 PRDT 物理地址）；
`cmd` bit2(BME)=0 ⇒ 真要用还得先置位（本仓已有 `pci64_cfg_wr32`，写法照 `ahci64.cpp:920-922`）。

**为什么本批仍然不实现**（按单要求登记，不写"提速 N 倍"）：
1. **判据地基不稳**：现状没有 DMA 侧的机制性计数（`[ATA64] pio stat` 的 `drq_cyc/data_cyc`
   只描述 PIO），而 `copy_ms` 本身抖动 ±25%（HANDOVER:101、`docs/方案_v0142_读盘与图标.md:104`）
   ⇒ 改完也无法证伪"到底快了没有"。得先上新打点基线，再改路径。
2. **缺的东西是四块**（PRD 表 / BM 命令序列 / 完成等待 / 失败自回退），其中"完成等待"不能复用
   现有 `ata_wait_drq*`（那是 PIO 语义）；且 `ata64_read` 是系统卷唯一读出口，
   PRD 写错就是丢数据。现有自校验范式（`ata_multi_probe64`）只在"第一次够大的读"触发，
   而引导期第一读是 cnt=1 的超级块（HANDOVER:96-98 已踩过）。
3. 方案文档里那条**零内核改动**的对照（系统卷挂 AHCI，`ahci64_read64` 已存在）还没跑过 ——
   它成本更低，应先跑它再决定写不写 BMDMA（HANDOVER:146-147 同序）。

**最小方案（下一批第一步，不写代码也能做）**：
① 先加 `[ATA64] dma stat cmds= sectors= wait_cyc=` 与"多跑取中位"的脚本（把 ±25% 压住）；
② 跑"系统卷挂 AHCI"的零内核改动对照，拿到量级上限；
③ 上面两条都过，再写 ~150–250 行 BMDMA（BAR4 探测 + PRD + BM 命令 + 完成等待 + 自校验回退），
   并保留 `[ATA64] dma on/off reason=` 的永久回退打点。

**本批守门（都过）**：
- 启动反馈不倒退：`tests/version64_test.py` → **`=== RESULT: PASS === checks=8 ok=8 fail=0`**（含
  "起桌面不超时"、"串口 `VimtuOS 0.14.1 x86_64`"、"无 PANIC"）。
- viewer 不退步：`tests/viewer64_test.py` → **`=== RESULT: PASS === checks=137 ok=137`**。
- `qemu-system-x86_64` 计数 = 0（每套跑完都确认）。
- 镜像始终可用：三次整构建都 `EXIT=0`，ISO/IMG 正常生成。

---

## §5 硬纪律（本批遵守情况）

- 构建与 QEMU 独占串行；回归不并行；每套后 `qemu=0`。✅
- 失败保持可用镜像：没有留下半装状态。✅
- **禁止编造**：所有像素/串口/PASS 数都来自实机产物；做不到的写了 `UNVERIFIED`
  （R3e、位图 BGRA 通道）。✅
- **禁止改测试期望值让它变绿**：本轮只改了两处**驱动/判据机制**（抓点坐标口径、正则容忍多空格），
  期望值、门限、颜色一个没动。✅
- 版本仍 `0.14.1`，未打 tag、未发 Release、不开 M3、不动软件库仓库。✅

---

## §6 下一轮的三个入口（按优先级）

1. **store_min64 的 4 条**：`user/store/st.h` 卡片宽/侧栏行高按可用宽高夹取（R4e/R4d/R10a），
   再用日志口径区分 R3e 的"早期 damage"与"真越界"。
2. **读盘**：先加 DMA 机制性打点基线 + 跑"系统卷挂 AHCI"零内核改动对照，再决定 BMDMA。
3. **位图 BGRA 通道**仍是 UNVERIFIED（`stbimg.c:163` 的 R8G8B8A8 与
   `vimtu_main.c:1435` 的 B8G8R8A8 两条声明并存），要用一张已知通道的测试图钉死。
