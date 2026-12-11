# v0.14.2 第十八批 —— ② 缺口 B：点 Dock 回内置窗口（真反向对照，单变量）

> 版本仍 **0.14.1**；未打 tag、未发 Release。
> 基线 = **缺口 A 修完后的镜像**（`wl64_replay_dirty64` 已在、重贴生效），
> ★ 没有退回第十七批老镜像 —— 那会把 A 的重绘修复一起变掉，两个变量混在一起就不叫反向对照。

---

## 1. 单变量是什么

| | |
|---|---|
| 一个变量 | `kernel/app64.cpp:531` 内置表里"计算器"那一条的 **exec** |
| 改前（产品态） | `"/bin/calc.elf"` |
| 改后（对照态） | `"builtin:calc"` |
| 其余 | 一律不动：`gui64.cpp` 的"注册表优先、内置窗口兜底"34 行在、A 的重贴修复在、镜像重建但源码只差这一个字段 |

判据脚本：`calc_b.py`（scratch）。**5 条全中才算 PASS**：

1. 出现 `[APP] calc opened`（内核内置窗口那条老路径）
2. **没有** `[CALC] ver=1`（没有 ring-3 进程）
3. 点击之后 `[WL64] surface create` **计数为 0**
4. 点击行里**没有** `action=reg-launch`
5. 像素 `new_dark_ink ≥ 300`（内置窗口真的上屏，且 A 已修 ⇒ 不会被重绘盖回）

---

## 2. 实机结果（一次开机）

```
"builtin_opened": true
"calc_elf":       false
"surface_create": 0
"reg_launch":     0
"new_dark_ink":   1476
RESULT=PASS
```

串口原文（全日志各一条，无 noise）：

```
[APP] calc opened
[DOCK64] press idx=4 app=1 action=open wins=0        ← 没有 exec= 字段，直接走内置窗口
```

对照：**产品态**（exec=`/bin/calc.elf`）同一动作的串口是

```
[DOCK64] press app=1 action=reg-launch exec=/bin/calc.elf
[APPREG64] appload exec=/bin/calc.elf pid=26 …
[WL64] surface create id=1 w=300 h=420 … pos=490,190
[CALC] ver=1 pid=26
```

⇒ 一个字段决定"起 ring-3 进程"还是"开内核窗口"，**反向对照成立**，且**不需要**动 `/etc/apps.json`。

---

## 3. 留痕（不许删）

* **`/etc/apps.json` 不是运行时开关**：第十七批把卷里那行 exec 就地改回 `builtin:calc`（1841 B → 1840 B，独立读回 PASS），
  点 Dock **仍然** `action=reg-launch exec=/bin/calc.elf`。原因在 `kernel/app64.cpp:962 ar_parse64()`：
  `ar_seed64()` 先把内存表整表铺成内置表，随后文件里 `builtin:1` 的行**只覆盖 desktop/x/y**，exec 被丢弃。
  ⇒ 想改行为只能**改表 + 重建**。这条结论本批再次确认，保留。
* 这次反向对照**已经**把"必须重建镜像才做得到"实测掉了：只改 `app64.cpp:531` 一个字段 + 一次整构建，
  `[APP] calc opened` / `action=open wins=0` / `[CALC] ver=1` 消失 / `surface create=0` / `new_dark_ink=1476`。
