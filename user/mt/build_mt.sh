#!/bin/bash
# user/mt/build_mt.sh - 编出多线程验收探针 /bin/mtprobe（ring3 静态 ELF64）
#
# 产物：build64/mt/mtprobe.elf（由 tools/mt_pack_win.py 装进夹具卷 /bin/mtprobe；内核里 0 字节）
#
# 纪律（照抄 user/vpm/build_vpm.sh 的骨架）：
#   * clang 一律 -Wall -Wextra -Werror 零告警；
#   * 静态 ELF64（ET_EXEC），PT_LOAD 落在 4GiB+576KiB 起的大映像区（user/mt/mt64.ld）；
#   * **没有任何一页同时 W 与 X**（内核按页取权限并集）；
#   * 结尾由 tools/vpm_check_elf.py 硬断言（失败 = 构建失败）。
#
# ★ 与 build_vpm.sh 唯一的差别：**不传** -fno-zero-initialized-in-bss。
#   多线程探针要 40 份"独立静态栈"（每份 16 KiB ≈ 640 KiB，必须全零）。带上那个开关的话
#   这些零会被塞进 .data -> p_filesz，ELF 平白多出 640 KiB 的零；不带就是真 .bss
#   （memsz > filesz），由 kernel/elf64.cpp 的装载路径清零（那里有专门的 ".bss 清零" 自检）。
#
# 用法： bash user/mt/build_mt.sh           （ring3 单编；不碰内核）
#        bash user/mt/build_mt.sh --host    （本程序 ring3 专用，host 模式直接跳过）
set -e
# ★ PATH 必须在 cd 之前设：Windows 侧的 bash 默认 PATH 里没有 msys 的 /usr/bin，
#   否则连 dirname 都找不到（build_vpm.sh 是反过来写的，靠调用方已经准备好 PATH）。
export PATH="/c/msys64/mingw64/bin:/c/msys64/usr/bin:$PATH"
cd "$(dirname "$0")/../.."
BUILD=build64/mt
OBJ=$BUILD/obj
mkdir -p "$OBJ" "$BUILD"

# ==================== host 模式：不产出任何东西（本探针只在 ring3 有意义）====================
if [ "$1" = "--host" ]; then
    echo "build_mt: --host 跳过 —— mtprobe 是 ring3 专用探针（clone/futex/gettid 只有内核里有）"
    echo "build_mt: host 模式下没有任何产物（tests/mt64_test.py 走 QEMU，不跑宿主版）"
    exit 0
fi

echo "==> mtprobe（多线程验收探针）：编译 ring3 静态 ELF64"

CC="clang --target=x86_64-unknown-none-elf"
CFLAGS_COMMON="-nostdinc -I user/lib -I user/mt -ffreestanding -nostdlib -fno-builtin -fno-stack-protector -fno-pic -fno-pie -mcmodel=large -mno-red-zone -fno-asynchronous-unwind-tables -fno-unwind-tables -ffunction-sections -fdata-sections -std=c11 -Os -Wall -Wextra -Werror -Wno-unicode-homoglyph"
CFLAGS_NOSSE="-mno-sse -mno-sse2 -mno-mmx -mno-avx"
LD="${LD:-ld.lld}"

# ---- user/lib 公共部分（与 build_vpm.sh 同一条链接接口）----
for f in user/lib/syscall.c user/lib/string.c user/lib/stdlib.c user/lib/stdio.c; do
    $CC $CFLAGS_COMMON $CFLAGS_NOSSE -c "$f" -o "$OBJ/$(basename "$f").o"
done
$CC -nostdinc -ffreestanding -fno-pic -fno-pie -ffunction-sections -fdata-sections -Wall -Wextra \
    -c user/lib/crt0.S -o "$OBJ/crt0.o"
$CC -nostdinc -ffreestanding -fno-pic -fno-pie -ffunction-sections -fdata-sections -Wall -Wextra \
    -c user/lib/syscall.S -o "$OBJ/syscall.S.o"
LIB_OBJS="$OBJ/syscall.c.o $OBJ/string.c.o $OBJ/stdlib.c.o $OBJ/stdio.c.o $OBJ/crt0.o $OBJ/syscall.S.o"

# ---- 探针自己的两个模块 ----
MT_MODS="mt_sys mtprobe"
MT_OBJS=""
for f in $MT_MODS; do
    if [ ! -f "user/mt/$f.c" ]; then echo "  MISSING user/mt/$f.c" >&2; exit 1; fi
    $CC $CFLAGS_COMMON $CFLAGS_NOSSE -c "user/mt/$f.c" -o "$OBJ/$f.o"
    MT_OBJS="$MT_OBJS $OBJ/$f.o"
done

$LD -m elf_x86_64 -static --gc-sections -z noexecstack -T user/mt/mt64.ld \
    -o "$BUILD/mtprobe.elf" $LIB_OBJS $MT_OBJS

# ---- 构建期硬断言（判据写死在 tools/vpm_check_elf.py）----
py -3 tools/vpm_check_elf.py "$BUILD/mtprobe.elf"

echo "==> mtprobe 产物在 $BUILD/（不进内核；由 tools/mt_pack_win.py 装夹具卷 /bin/mtprobe）"
