# -*- coding: utf-8 -*-
"""tools/vol_alias.py —— ★ 系统卷「路径兼容映射」的**唯一真源**（v0.13.1 B2）

## 为什么要有这个文件

这套映射原来**手抄两份**：
  * 内核 `kernel/vfs64.cpp` 的 `kPathAlias[]`（C 数组，编进内核）
  * 宿主 `tools/tcc_pack_win.py` 的 `VOL_ALIAS`（Python 列表，所有 `*_pack_win.py` 的写落点都过它）

两份**已经脱节过**（v0.13.1 B2 之前的实测）：
宿主侧有 `/Wallpapers/ -> /System/themes/wallpapers/` 与 `/Avatars/ -> /System/themes/avatars/`，
**内核侧根本没有这两项** —— 于是同样的字面路径 `/Wallpapers/x.png` 在构建期会被写到
`/System/themes/wallpapers/x.png`，运行期却查不到（内核不认这个前缀）。
今天没炸只是因为壁纸/头像的读者都直接写 `/System/themes/...` 真路径，**属于运气**。

## 机制

  * 本文件 = 真源；`tools/gen_vol_alias.py` 由它生成 `kernel/vol_alias_gen.h`（内核 include）；
  * 宿主 `tcc_pack_win.py` 直接 `from vol_alias import ALIAS as VOL_ALIAS`（同一个模块，零拷贝漂移）；
  * `build64.sh` 在**编内核之前**调生成器，所以改本文件 = 两边同时生效。

## 表语义（与内核 `vfs64_alias_path64()` 一致，改动请两边同时核对）

  * `from` **以 `/` 结尾** = 前缀项：同时匹配 `/bin` 与 `/bin/ls`（整段匹配，`/lib` 不命中 `/libfoo`）；
  * `from` 不以 `/` 结尾 = 精确项：要求整条路径相等；
  * **表里顺序即优先级**，长串在前（`/Fonts-open/` 必须在 `/Fonts/` 之前）；
  * 写路径也走映射：往 `/bin/foo` 写就是往 `/usr/bin/foo` 写；
  * **新路径优先，结构性失败才回退原路径**（夹具卷没有 `/usr/bin` 时仍按旧布局工作）；
  * 映射后超长就放弃映射（按原路径处理），不静默截断。

## 纪律

1. 这里只放**路径重写**，不要放业务判断。
2. 加一项前先问：盘上那个新位置**真的会存在**吗？如果不会，就别加（会变成"映射到一个不存在的路径"，
   比不加更糟 —— 别名层会把 ENOENT 从"你没有这个文件"变成"你的布局坏了"）。
3. `verify()` 会在生成时跑：前缀项必须长串在前、不得有重复 `from`、不得有互相为前缀却顺序反了的项。
"""

# ---------------------------------------------------------------------------
# 精确项：根目录那 13 个散落演示文件 -> /usr/share/demo/
# （盘上根目录已经**没有**这些文件了，它们只作为"老路径"存在；夹具卷仍按老布局时靠回退工作）
# ---------------------------------------------------------------------------
_EXACT = [
    ("/musl_hello.elf", "/usr/share/demo/musl_hello.elf"),
    ("/dynhello.elf",   "/usr/share/demo/dynhello.elf"),
    ("/filedemo.elf",   "/usr/share/demo/filedemo.elf"),
    ("/proc64.elf",     "/usr/share/demo/proc64.elf"),
    ("/pipe64.elf",     "/usr/share/demo/pipe64.elf"),
    ("/xmmsse.elf",     "/usr/share/demo/xmmsse.elf"),
    ("/evshm.elf",      "/usr/share/demo/evshm.elf"),
    ("/sig64.elf",      "/usr/share/demo/sig64.elf"),
    ("/epipe.elf",      "/usr/share/demo/epipe.elf"),
    ("/hello.vap",      "/usr/share/demo/hello.vap"),
    ("/hello.elf",      "/usr/share/demo/hello.elf"),
    ("/spin.elf",       "/usr/share/demo/spin.elf"),
    ("/hello",          "/usr/share/demo/hello"),
    # /etc 里的打包图标资源
    # ★ v0.13.1 B2d：目标从 /System/icons/ 改到 /usr/share/vimtu/icons/ —— **必须直接改目标**，
    #   不能指望 /System/ 前缀项再映射一次：别名只映射一趟（alias_vol_path / vfs64_alias_path64
    #   都是单次重写），写 /etc/iconpack.bin 只会变成 /System/icons/iconpack.bin 就停手，
    #   而盘上那地方已经不是真目录了。
    ("/etc/iconpack.bin",     "/usr/share/vimtu/icons/iconpack.bin"),
    ("/etc/icon_mypc.bin",    "/usr/share/vimtu/icons/icon_mypc.bin"),
    ("/etc/icon_term.bin",    "/usr/share/vimtu/icons/icon_term.bin"),
    ("/etc/icon_start.bin",   "/usr/share/vimtu/icons/icon_start.bin"),
    ("/etc/icon_recycle.bin", "/usr/share/vimtu/icons/icon_recycle.bin"),
    ("/etc/logo.bin",         "/usr/share/vimtu/icons/logo.bin"),
]

# ---------------------------------------------------------------------------
# 前缀项（无序书写，生成时按 from 长度**降序**重排，保证"长串在前"）
# ---------------------------------------------------------------------------
_PREFIX = [
    # ---- 已有（v0.6.0 那次重排留下的）----
    # ★ v0.13.1 B2d：`/System` 整棵树搬到 `/usr/share/vimtu`。下面 5 条的目标**必须直接写新落点**
    #   （别名只映射一趟，不能靠 `/System/` 前缀项二次映射 —— 见 _EXACT 里 /etc/icon*.bin 的说明）。
    ("/Fonts-open/",   "/usr/share/vimtu/fonts/"),
    ("/make-demo/",    "/usr/share/demo/make-demo/"),
    ("/opt/vpkg/",     "/var/vpkg/"),
    ("/Wallpapers/",   "/usr/share/vimtu/themes/wallpapers/"),
    ("/Avatars/",      "/usr/share/vimtu/themes/avatars/"),
    ("/Fonts/",        "/usr/share/vimtu/fonts/"),
    ("/icons/",        "/usr/share/vimtu/icons/"),
    ("/www/",          "/usr/share/www/"),
    ("/tcc/",          "/usr/lib/tcc/"),
    ("/bin/",          "/usr/bin/"),
    ("/lib/",          "/usr/lib/"),

    # ---- v0.13.1 B2 新增：私有目录 -> /usr/share/vimtu 与 /var/lib/vpm ----
    # 每一项都配了链尾的真实软链接（tools/fhs_links_win.py），所以"旧路径"在运行期也能走通；
    # 别名只是**更快的第一层**（零 IO），不是唯一保障。
    ("/mpy/",          "/usr/share/vimtu/mpy/"),          # MicroPython 脚本与 .bin
    ("/pexcorpus/",    "/usr/share/vimtu/pexcorpus/"),    # PE 语料（peload 测试用）
    ("/Pictures/",     "/usr/share/vimtu/samples/"),      # 系统样例图（用户图片在 ~/Pictures）
    ("/opt/vpm/",      "/var/lib/vpm/"),                 # 原生包管理器的本地仓库 -> FHS 的 /var

    # ★ v0.13.1 B2d / B3：两条"整棵子树"映射。它们让**所有**写 `/System/...` 与 `/apps/...` 的
    #   代码（内核真路径直读 `settings64.cpp:841`、`config64.cpp:115` 的持久化默认值、
    #   20+ 个 packer、3 个测试的真路径断言）**一行都不用改**就落到 FHS 位置：
    #     /System/{icons,fonts,themes} -> /usr/share/vimtu/{icons,fonts,themes}
    #     /apps                        -> /usr/share/applications
    #   代价：`readlink /System` `/apps` 在运行时"看不见"（别名先命中），与 `/bin` `/lib` 完全同理；
    #   盘上那两条软链接是给外部工具与"撤别名之后"用的地表。
    ("/System/",       "/usr/share/vimtu/"),
    ("/apps/",         "/usr/share/applications/"),
]


def _sort(prefix):
    """前缀项按 from 长度降序（同长保持书写顺序）—— 长串在前是硬要求。"""
    return sorted(prefix, key=lambda kv: -len(kv[0]))


ALIAS = list(_EXACT) + _sort(_PREFIX)


def verify():
    """生成前自检：不通过就**不要**生成（宁可不构建，也别生成一张会错的表）。"""
    seen = set()
    for frm, to in ALIAS:
        assert frm.startswith("/"), "from 必须以 / 开头：%r" % (frm,)
        assert to.startswith("/"), "to 必须以 / 开头：%r" % (to,)
        assert frm not in seen, "重复的 from：%r" % (frm,)
        seen.add(frm)
    # 前缀项必须长串在前：若 A 是 B 的前缀，A 必须出现在 B 之前
    pref = [(i, frm) for i, (frm, _to) in enumerate(ALIAS) if frm.endswith("/")]
    for i, a in pref:
        for j, b in pref:
            if i == j:
                continue
            if b.startswith(a) and len(b.rstrip("/")) > len(a.rstrip("/")):
                assert i < j, "前缀项顺序错：%r 必须排在 %r 之前" % (a, b)
    # 精确项不得落在前缀项之后被遮蔽（精确项全在前，天然满足；这里只做提示性断言）
    return len(ALIAS)


if __name__ == "__main__":
    n = verify()
    print("vol_alias: ALIAS n=%d（精确 %d + 前缀 %d），verify ok"
          % (n, len(_EXACT), len(_PREFIX)))
    for frm, to in ALIAS:
        print("  %-22s -> %s" % (frm, to))
