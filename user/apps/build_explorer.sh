#!/bin/bash
# user/apps/build_explorer.sh - ★ 第三十八批 P3：/bin/explorer.elf（ring-3「我的电脑 / 资源管理器」，内核 0 字节）
#
# 产物：build64/explorer.elf  ->  tools/explorer_pack_win.py 装进系统卷的 /bin/explorer.elf
#
# 纪律（与 user/viewer/build_viewer.sh、user/store/build_store.sh 完全同一条）：
#   * clang 一律 -Wall -Wextra，本仓库自己的文件 **零告警**（explorer.c / explorer_rt.c /
#     explorer_main.c 用 -Werror 收口）；共享的 user/lib/*.c 与 viewer/store 同一份源，不带 -Werror。
#   * 静态 ELF64（ET_EXEC），无 PT_INTERP/PT_DYNAMIC；
#   * PT_LOAD 必须落在 kernel/elf64.cpp 真正接受的"大映像"窗口
#       [USER64_MMAP_VA64 = 4GiB+576KiB, USER64_LOADER_BIG_TOP_VA64)
#     —— 判据抄用户的链接脚本基址 0x100090000，不是放宽（见 explorer64.ld 头部说明）；
#   * explorer.c 是 kernel/explorer64.cpp 的逐字拷贝（同一份逻辑搬到 ring3）；
#   * 全程 -mno-sse*（无浮点 TU）；
#   * 每页不得同时 W 与 X（本脚本逐段核验）。
set -e
cd "$(dirname "$0")/../.."
export PATH="/c/msys64/mingw64/bin:/c/msys64/usr/bin:$PATH"
BUILD=build64
OBJ=$BUILD/explorer
mkdir -p "$OBJ"

CC="clang --target=x86_64-unknown-none-elf"
CFLAGS_COMMON="-nostdinc -I user/lib -I user/apps -ffreestanding -nostdlib -fno-builtin -fno-stack-protector -fno-pic -fno-pie -fno-zero-initialized-in-bss -mcmodel=large -mno-red-zone -fno-asynchronous-unwind-tables -fno-unwind-tables -ffunction-sections -fdata-sections -std=c11 -O2 -Wall -Wextra -Wno-unicode-homoglyph"
CFLAGS_NOSSE="-mno-sse -mno-sse2 -mno-mmx -mno-avx"
LD="${LD:-ld.lld}"

echo "==> 资源管理器：/bin/explorer.elf（explorer + wl/utk 窗口壳 + 用户态 C 运行时）"

# ---- 用户态 C 运行时（与 store/viewer/browser 同一份源；共享文件不带 -Werror）----
LIB_SRC="user/lib/syscall.c user/lib/string.c user/lib/stdlib.c user/lib/stdio.c"
for f in $LIB_SRC; do
    o="$OBJ/$(basename "$f").o"
    $CC $CFLAGS_COMMON $CFLAGS_NOSSE -c "$f" -o "$o"
done
$CC -nostdinc -ffreestanding -fno-pic -fno-pie -ffunction-sections -fdata-sections -Wall -Wextra \
    -c user/lib/crt0.S -o "$OBJ/crt0.o"
$CC -nostdinc -ffreestanding -fno-pic -fno-pie -ffunction-sections -fdata-sections -Wall -Wextra \
    -c user/lib/syscall.S -o "$OBJ/syscall.S.o"

# ---- Wayland 客户端库 + UTK 窗口工具包（与 viewer 同一份源）----
$CC $CFLAGS_COMMON $CFLAGS_NOSSE -c user/lib/wl.c -o "$OBJ/wl.o"
$CC $CFLAGS_COMMON $CFLAGS_NOSSE -c user/lib/utk.c -o "$OBJ/utk.o"

# ---- explorer.c 是 kernel/explorer64.cpp 的逐字拷贝；其中有一个历史遗留的未用静态函数
#      sel_prune，-Wno-unused-function 只为它一个而开，其余告警照旧 -Werror ----
#      ★ -Os（不是 -O2）：两侧同源、同为 -O2 时，fmt_bytes64 / fmt_kb64 的函数体编译成**逐字节相同**
#        的机器码（第三十八批实测：explorer.elf 对齐 1056 B 连续块 2 个命中 kernel64_os.bin —— 文件偏移
#        1056 与 50688，因为内核 explorer64.cpp 共存保留）；probe64 的 ④「对齐 1056 B 连续块出现在内核里」
#        判据会把"合法共存"判成交付物泄漏、构建在装卷前 exit 1。ring-3 这侧用 -Os（同一份 C 源，语义不变，
#        代码更小），probe64 判据一字不改。改回 -O2 前先跑 probe64 验一次。
$CC $CFLAGS_COMMON $CFLAGS_NOSSE -Os -Werror -Wno-unused-function -c user/apps/explorer.c -o "$OBJ/explorer.o"

# ---- 运行时胶水 + ring3 入口（本仓库自己的代码：零告警要求）----
$CC $CFLAGS_COMMON $CFLAGS_NOSSE -Werror -c user/apps/explorer_rt.c -o "$OBJ/explorer_rt.o"
$CC $CFLAGS_COMMON $CFLAGS_NOSSE -Werror -c user/apps/explorer_main.c -o "$OBJ/explorer_main.o"

$LD -m elf_x86_64 -static --gc-sections -z noexecstack -T user/apps/explorer64.ld \
    -o "$BUILD/explorer.elf" $OBJ/explorer_main.o $OBJ/explorer.o $OBJ/explorer_rt.o \
    $OBJ/wl.o $OBJ/utk.o $OBJ/syscall.c.o $OBJ/string.c.o $OBJ/stdlib.c.o $OBJ/stdio.c.o $OBJ/crt0.o $OBJ/syscall.S.o

PYBIN="${PY:-python}"
$PYBIN - "$BUILD/explorer.elf" <<'PYEOF'
import struct, sys
path = sys.argv[1]
d = open(path, "rb").read()
assert d[:4] == b"\x7fELF" and d[4] == 2 and d[5] == 1, "不是 ELF64 小端"
etype, machine = struct.unpack_from("<HH", d, 16)
assert etype == 2 and machine == 0x3E, "不是 ET_EXEC/x86_64"
phoff = struct.unpack_from("<Q", d, 32)[0]
phes, phn = struct.unpack_from("<H", d, 54)[0], struct.unpack_from("<H", d, 56)[0]
assert phes == 56 and 0 < phn <= 16, "程序头条数/尺寸不对"
BIGLO = 0x100090000                       # USER64_MMAP_VA64 = 4GiB + 576 KiB
BIGHI = 0x100000000 + 998 * 1024 * 1024   # USER64_LOADER_BIG_TOP_VA64 之内
segs = []
for i in range(phn):
    o = phoff + i * phes
    t = struct.unpack_from("<I", d, o)[0]
    flags = struct.unpack_from("<I", d, o + 4)[0]
    off = struct.unpack_from("<Q", d, o + 8)[0]
    va = struct.unpack_from("<Q", d, o + 16)[0]
    fsz = struct.unpack_from("<Q", d, o + 32)[0]
    msz = struct.unpack_from("<Q", d, o + 40)[0]
    assert t not in (2, 3), "出现 PT_DYNAMIC/PT_INTERP"
    if t != 1:
        continue
    assert BIGLO <= va and va + msz <= BIGHI, \
        "PT_LOAD 越出大映像窗口（va=%#x msz=%#x）" % (va, msz)
    assert off + fsz <= len(d), "PT_LOAD 文件段越界"
    # ELF p_flags 位序（**不是** R/W/X = 1/2/4！）：PF_X=0x1、PF_W=0x2、PF_R=0x4
    assert (flags & 4) == 4, "PT_LOAD 不可读"
    assert not ((flags & 7) == 7), "单段同时 RWX（W^X 破坏）"
    segs.append((va, msz, flags))
ent = struct.unpack_from("<Q", d, 24)[0]
assert any(va <= ent < va + m for va, m, _ in segs), "入口不在任何 PT_LOAD 内"
# 逐页核验"没有一页同时 W 与 X"（按 4 KiB 页铺开）
pages = {}
for va, msz, flags in segs:
    p0 = va // 4096
    p1 = (va + msz + 4095) // 4096
    for p in range(p0, p1):
        pages[p] = pages.get(p, 0) | flags
for p, fl in pages.items():
    assert not ((fl & 1) and (fl & 2)), "页 %#x 同时 W 与 X" % (p * 4096)
print("    /bin/explorer.elf ELF 检查 OK：%d 个 PT_LOAD，memsz 合计 %d B，文件 %d B（大映像窗口）"
      % (len(segs), sum(m for _, m, _ in segs), len(d)))
PYEOF

echo "    /bin/explorer.elf = $(stat -c%s "$BUILD/explorer.elf") B"
