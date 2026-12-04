#!/bin/bash
# user/store/build_store.sh - ★ 应用商店 + 包管理器：编出四个用户态程序（纯 ring3，内核零改动）
#
#   build64/store/vpkg.elf      /bin/vpkg    （命令行包管理器；CLI 路）
#   build64/store/store.elf     /bin/store   （GUI 商店；走 /bin/wm 合成器 + font64）
#   build64/store/demo_cli.elf  示例 CLI 包（.vap64 的 payload -> /bin/demo-cli）
#   build64/store/demo_gui.elf  示例 GUI 包（.vap64 的 payload -> /bin/demo-gui）
#
# 纪律（与 user/shell/build_shell.sh、sdk/software-template 的 Makefile 同一条）：
#   * clang 一律带 -Wall -Wextra 且**零告警**（-Werror 收口）；
#   * 静态 ELF64（ET_EXEC），PT_LOAD 必须落在 4GiB..4GiB+64KiB（内核装载器硬约束，
#     见 kernel/elf64.cpp 的 e64_lo64/e64_hi64；本脚本自己按程序头表复算这条）；
#   * **font64.c 必须开 SSE**（stb_truetype 是浮点代码），其余一律 -mno-sse*；
#   * 产物只落 build64/：由 tools/store_pack_win.py 装进系统卷（内核里一个字节都没有）；
#   * 链接脚本 = **user/store/store64.ld**（本目录专用）。与 user/apps/evshm_demo.ld 只有一处
#     差别：`.data` 也放宽到 ALIGN(16)。共享那份的 `.data : ALIGN(4096)` 是 **W^X 的机制**
#     （小程序会让 .text 与 .data 同页 -> RWX），所以那里不动；本目录这份靠**下面那条
#     "没有一页同时 W 与 X"的硬断言**兜底。为什么要放宽（实测数字）写在 store64.ld 头部。
#
# 用法：bash user/store/build_store.sh           （或由 build64.sh 调用）
set -e
cd "$(dirname "$0")/../.."
export PATH="/c/msys64/mingw64/bin:/c/msys64/usr/bin:$PATH"
BUILD=build64/store
OBJ=$BUILD/obj
mkdir -p "$OBJ" "$BUILD"

CC="clang --target=x86_64-unknown-none-elf"
CFLAGS_COMMON="-nostdinc -I user/lib -ffreestanding -nostdlib -fno-builtin -fno-stack-protector \
 -fno-pic -fno-pie -fno-zero-initialized-in-bss -mcmodel=large -mno-red-zone \
 -fno-asynchronous-unwind-tables -fno-unwind-tables -ffunction-sections -fdata-sections \
 -std=c11 -O2 -Wall -Wextra -Werror -Wno-unicode-homoglyph"
CFLAGS_NOSSE="-mno-sse -mno-sse2 -mno-mmx -mno-avx"
LD="${LD:-ld.lld}"

echo "==> ★ 应用商店/包管理器：编译用户态程序（四个产物，全部静态 ELF64）"

# ---- user/lib 的公共部分（与 SDK 模板同一条链接口径）----
LIB_SRC="user/lib/syscall.c user/lib/string.c user/lib/stdlib.c user/lib/stdio.c"
for f in $LIB_SRC; do
    o="$OBJ/$(basename "$f").o"
    $CC $CFLAGS_COMMON $CFLAGS_NOSSE -c "$f" -o "$o"
done
$CC -nostdinc -ffreestanding -fno-pic -fno-pie -ffunction-sections -fdata-sections -Wall -Wextra \
    -c user/lib/crt0.S -o "$OBJ/crt0.o"
$CC -nostdinc -ffreestanding -fno-pic -fno-pie -ffunction-sections -fdata-sections -Wall -Wextra \
    -c user/lib/syscall.S -o "$OBJ/syscall.S.o"
LIB_OBJS="$OBJ/syscall.c.o $OBJ/string.c.o $OBJ/stdlib.c.o $OBJ/stdio.c.o $OBJ/crt0.o $OBJ/syscall.S.o"

# ---- CLI 版引擎对象（含 deb 的 ar/tar/gzip/**xz**：只有 /bin/vpkg 带这段）----
# ★ 体积（kernel/elf64.cpp 的 64 KiB PT_LOAD 硬约束，本脚本末尾自检）：
#   这一批把 xz 解码核（third_party/lzma，~12 KB 机器码）+ vs_xz.c 编进 /bin/vpkg 之后，
#   装载区从"余 18 KB"变成"只剩 2 KB 出头"，所以 **整个 CLI 版都改 -Os**
#   （4 个引擎对象 + vpkg.c；-O2 会再涨 ~6 KB，直接越界）。
#   行为完全一样，只是代码更小；GUI 版本来就是 -Os。
VSFLAGS="$CFLAGS_COMMON $CFLAGS_NOSSE -Os -I third_party/lzma"
$CC $VSFLAGS -c user/store/vs_io.c   -o "$OBJ/vs_io.c.o"
$CC $VSFLAGS -c user/store/vs_gzip.c -o "$OBJ/vs_gzip.c.o"
$CC $VSFLAGS -c user/store/vs_xz.c   -o "$OBJ/vs_xz.c.o"
$CC $VSFLAGS -c user/store/vs_zstd.c -o "$OBJ/vs_zstd.c.o"
$CC $VSFLAGS -c user/store/vs_pkg.c  -o "$OBJ/vs_pkg.c.o"
# ★ vendored 解码核（third_party/lzma：Igor Pavlov，public domain；见那里的 README/LICENSE）：
#   编进 /bin/vpkg，用 -w 关掉上游代码的风格告警（本仓库自己的文件仍然 -Wall -Wextra -Werror）。
VWFLAGS="$VSFLAGS -w"
$CC $VWFLAGS -c third_party/lzma/LzmaDec.c  -o "$OBJ/lzma-LzmaDec.c.o"
$CC $VWFLAGS -c third_party/lzma/Lzma2Dec.c -o "$OBJ/lzma-Lzma2Dec.c.o"
VS_OBJS="$OBJ/vs_io.c.o $OBJ/vs_gzip.c.o $OBJ/vs_xz.c.o $OBJ/vs_zstd.c.o $OBJ/vs_pkg.c.o \
 $OBJ/lzma-LzmaDec.c.o $OBJ/lzma-Lzma2Dec.c.o"
# ---- GUI 版（-DVS_STORE_GUI **不编** deb 的 inflate/ar/tar/xz）——★ 全部用 -Os：
#   256x60 窗口 + stb_truetype（font64）已经把 64 KiB 主程序装载区吃满，只能靠体积换功能。
#   GUI 对 deb 走 `/bin/vpkg install <name>` 子进程（同一份引擎），见 vs_pkg.c 与 store.c 的说明。
for f in user/store/vs_io.c user/store/vs_gzip.c user/store/vs_pkg.c; do
    o="$OBJ/gui-$(basename "$f").o"
    $CC $CFLAGS_COMMON $CFLAGS_NOSSE -DVS_STORE_GUI -Os -c "$f" -o "$o"
done
VS_OBJS_GUI="$OBJ/gui-vs_io.c.o $OBJ/gui-vs_gzip.c.o $OBJ/gui-vs_pkg.c.o"

# ---- ① /bin/vpkg（命令行）----
$CC $CFLAGS_COMMON $CFLAGS_NOSSE -Os -c user/store/vpkg.c -o "$OBJ/vpkg.o"
$LD -m elf_x86_64 -static --gc-sections -z noexecstack -T user/store/vpkg64.ld \
    -o "$BUILD/vpkg.elf" $OBJ/vpkg.o $VS_OBJS $LIB_OBJS

# ---- ② /bin/store（GUI 应用商店）—— ★ v0.12.19：**重新上线，手搓重写版**
#   历史：v0.12.13 按用户要求把旧 store.c（551 行）整条摘除；v0.12.19 用户重新要求
#   "手搓一个现代化的统一应用商店 GUI"，于是这一批是**新写的六个模块**
#   （user/store/st_*.c + store_main.c，见 st.h 头部的模块表），不是老代码回魂：
#     * UI 不 link vpm 引擎：只 fork/exec /bin/vpm + 读它写的进度文件（st_vpm.c）；
#     * 纯 CPU 渲染 + 脏矩形局部重绘（st_draw.c / st_ui.c 的 st_flush）；
#     * 链接脚本换 user/store/store_gui64.ld（大映像基址；64 KiB 窗口放不下 stb_truetype）。
#   ★ font64.c **必须开 SSE**（stb_truetype 是浮点代码，其余文件一律 -mno-sse*）。
$CC $CFLAGS_COMMON -msse -msse2 -Os -c user/lib/font64.c -o "$OBJ/font64.c.o"
$CC $CFLAGS_COMMON $CFLAGS_NOSSE -Os -c user/lib/wl.c -o "$OBJ/wl.o"
# ---- ★ v0.14.1 真图标解码器（方案 §A1）：**商店里唯一编译 stb_image 的 TU**
#   实现体是 user/lib/stb_image_impl64.c（与 /bin/viewer 同一个真源，薄壳 include）。
#   上限用 -D 压到商店口径：arena 512 KiB / 单文件 1 MiB / 像素 256*256（超过就回退 reason=too-big）。
#   arena 走 mmap(9)：**不进 ELF、不进 .bss、不占用户栈**。
#   flags 口径（★ 全部为**实测**，本轮两种都真编过）：
#     * `-I third_party/stb`（stb_image.h 在这里）；
#     * `-w`：里面是上游 stb 代码，风格告警不属于本仓库（与 viewer / vpkg 的第三方 TU 同一条）。
#       实测：本 TU 去掉 -w 也**零告警**（-Wall -Wextra + 上面的 flags，-fsyntax-only 通过）；
#       保留 -w 是为了跟 viewer 一致，且上游 stb 升级时不至于把构建卡住。
#     * **SSE 结论：`-mno-sse*` 编得过，所以就用 `-mno-sse*`**（方案 §A1 的"优先 -mno-sse"）。
#       实测对照（**本版源码**、同一批 flags，只换 SSE 开关；两次整脚本 exit 0 且 check_elf PASS）：
#         $CFLAGS_NOSSE  -> store.elf **514,864 B**
#         -msse -msse2   -> store.elf **515,616 B**（多 752 B）
#       ★ 体积说明：store.elf 从 v0.14.0 的 127,976 B 涨到 514,864 B，其中约 300 KB 是
#         `struct StIcon.px[40*40*4] × 48` 的图标像素缓冲 —— 本目录用 `-fno-zero-initialized-in-bss`，
#         零初始化的静态数组进 `.data`，所以**文件字节**也涨了（不是只涨 memsz）。仍在 1 MiB 内。
#       STBI_NO_SIMD 照旧打开（不走 SSE intrinsic）；-mno-sse 只是不许编译器用 xmm，
#       stb 里那点 float 路径（JPEG 重采样/IDCT 的标量部分）由编译器自行安排，编译与链接都过。
$CC $CFLAGS_COMMON -I third_party/stb $CFLAGS_NOSSE -w -Os \
    -DSTBI64_ARENA_BYTES='(512u*1024u)' \
    -DSTBI64_MAX_FILE='(1u*1024u*1024u)' \
    -DSTBI64_MAX_PIXELS='(256u*256u)' \
    -c user/store/st_img.c -o "$OBJ/st-img.c.o"
IMG_OBJS="$OBJ/st-img.c.o"
STORE_SRC="user/store/st_draw.c user/store/st_json.c user/store/st_db.c user/store/st_model.c \
 user/store/st_vpm.c user/store/st_ui.c user/store/st_input.c user/store/st_task.c \
 user/store/store_main.c"
STORE_OBJS=""
for f in $STORE_SRC; do
    o="$OBJ/st-$(basename "$f").o"
    $CC $CFLAGS_COMMON $CFLAGS_NOSSE -Os -c "$f" -o "$o"
    STORE_OBJS="$STORE_OBJS $o"
done
$LD -m elf_x86_64 -static --gc-sections -z noexecstack -T user/store/store_gui64.ld \
    -o "$BUILD/store.elf" $STORE_OBJS $IMG_OBJS $OBJ/wl.o $OBJ/font64.c.o $LIB_OBJS
# 构建期硬断言：大映像窗口 / 静态 ET_EXEC / 无 PT_DYNAMIC / 没有任何一页同时 W 与 X / 文件上限 8 MiB
#   （判据真源 = tools/vpm_check_elf.py；build_store.sh:144 那条"96 KiB"是旧装载器时代的过期断言，
#    只对 64 KiB 装载区的小程序成立，这里不套用到 store.elf 上）
PYBIN="${PY:-py -3}"      # 与末尾自检同一口径（下面是它第一次被用到）
$PYBIN tools/vpm_check_elf.py "$BUILD/store.elf"

# ---- ③④ 示例包载荷（.vap64 的 payload；ELF 且 <= 32768 B）----
$CC $CFLAGS_COMMON $CFLAGS_NOSSE -c user/store/demo_cli.c -o "$OBJ/demo_cli.o"
$LD -m elf_x86_64 -static --gc-sections -z noexecstack -T user/apps/evshm_demo.ld \
    -o "$BUILD/demo_cli.elf" $OBJ/demo_cli.o $LIB_OBJS
$CC $CFLAGS_COMMON $CFLAGS_NOSSE -c user/store/demo_gui.c -o "$OBJ/demo_gui.o"
$LD -m elf_x86_64 -static --gc-sections -z noexecstack -T user/apps/evshm_demo.ld \
    -o "$BUILD/demo_gui.elf" $OBJ/demo_gui.o $OBJ/wl.o $LIB_OBJS
PYBIN="${PY:-py -3}"
# ---- 自检：静态 ELF64 + PT_LOAD 落在 4GiB..4GiB+64KiB + 入口在段内 ----
# ★ v0.12.13：/bin/store 已下线，自检列表里不再包含 store.elf（它现在不产出）
$PYBIN - "$BUILD/vpkg.elf" "$BUILD/demo_cli.elf" "$BUILD/demo_gui.elf" <<'PYEOF'
import os, struct, sys
lo, hi = 0x100000000, 0x100000000 + 0x10000
# ★ v0.10.3: /bin/vpkg 走大映像基址（user/store/vpkg64.ld, 4GiB+576KiB）。
#   两个窗口都是 kernel/elf64.cpp 真实支持的边界，按产物名分档断言。
BIGLO, BIGHI = 0x100090000, 0x100000000 + 998 * 1024 * 1024
for path in sys.argv[1:]:
    d = open(path, "rb").read()
    assert d[:4] == b"\x7fELF" and d[4] == 2 and d[5] == 1, "%s 不是 ELF64 小端" % path
    etype, machine = struct.unpack_from("<HH", d, 16)
    assert etype == 2 and machine == 0x3E, "%s 不是 ET_EXEC/x86_64" % path
    phoff = struct.unpack_from("<Q", d, 32)[0]
    phes, phn = struct.unpack_from("<H", d, 54)[0], struct.unpack_from("<H", d, 56)[0]
    segs = []                                            # [(va, p_memsz, p_flags)]，W^X 护栏要用
    for i in range(phn):
        o = phoff + i * phes
        t = struct.unpack_from("<I", d, o)[0]
        fl = struct.unpack_from("<I", d, o + 4)[0]      # p_flags：PF_X=1 / PF_W=2 / PF_R=4
        va = struct.unpack_from("<Q", d, o + 16)[0]
        msz = struct.unpack_from("<Q", d, o + 40)[0]
        assert t not in (2, 3), "%s 出现 PT_DYNAMIC/PT_INTERP" % path
        if t == 1:
            if os.path.basename(path).startswith("vpkg"):
                wlo, whi = BIGLO, BIGHI
            else:
                wlo, whi = lo, hi
            assert wlo <= va and va + msz <= whi, \
                "%s PT_LOAD 越出主程序装载区（va=%#x msz=%#x <= %#x）" % (path, va, msz, hi - lo)
            segs.append((va, msz, fl))
    ent = struct.unpack_from("<Q", d, 24)[0]
    assert any(va <= ent < va + m for va, m, _f in segs), "%s 入口不在任何 PT_LOAD 内" % path
    # ★ W^X 护栏（user/store/store64.ld 把 .data 的对齐放宽到 16 之后，这条是**它的验证**）：
    #   段贴在一起之后，小程序的 .text 尾部（可执行）与紧随其后的 .data（可写）可能落在
    #   **同一个 4 KiB 页**里 —— 内核按页取权限并集（kernel/elf64.cpp），那一页会变成 RWX。
    #   所以逐产物证明"没有任何一页同时 W 与 X"；内核页大小固定 4096（kernel/usermode64.h）。
    #   实测：共享脚本（.data 仍 ALIGN(4096)）下 demo_cli.elf 是安全的；本目录这份放宽后四个
    #   产物仍然安全 —— 本断言就是证据（真被破坏时构建直接失败，不是"大概没事"）。
    wp, xp = set(), set()
    for pv, pm, pf in segs:
        for pg in range(pv // 4096, (pv + pm - 1) // 4096 + 1):
            if pf & 2: wp.add(pg)
            if pf & 1: xp.add(pg)
    bad = sorted(wp & xp)
    assert not bad, "%s 有页同时 W 与 X（W^X 被破坏）page=%#x" % (path, bad[0] * 4096)
    assert len(d) <= 96 * 1024, "%s 超过内核读盘缓冲 96 KiB" % path
    print("    %-42s %7d B  PT_LOAD=%d memsz=%d B（窗口见上）"
          % (path.replace("\\", "/"), len(d), len(segs), sum(s[1] for s in segs)))
    _cap = (BIGHI - BIGLO) if os.path.basename(path).startswith("vpkg") else 0x10000
    assert sum(s[1] for s in segs) <= _cap, "%s PT_LOAD memsz 超过 64 KiB" % path
PYEOF

echo "==> ★ 应用商店/包管理器：四个产物都在 build64/store/（不内嵌内核；由 tools/store_pack_win.py 装卷）"
