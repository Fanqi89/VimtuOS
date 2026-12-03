#!/bin/bash
# user/vpm/build_vpm.sh - 编出 /bin/vpm（原生包管理器，工程一）
#
# 产物：build64/vpm/vpm.elf（由 tools/vpm_pack_win.py 装进系统卷 /bin/vpm；内核里 0 字节）
#
# 纪律（与 user/store/build_store.sh 同一条）：
#   * clang 一律 -Wall -Wextra -Werror 零告警；
#   * 静态 ELF64（ET_EXEC），PT_LOAD 落在 4GiB+576KiB 起的大映像区（kernel/elf64.cpp 支持）；
#   * **整个文件 <= 96 KiB**（内核按 96 KiB 读盘缓冲装载）；
#   * **没有任何一页同时 W 与 X**（内核按页取权限并集）；
#   * 大表一律 mmap（老装载区只有 64 KiB，静态大表会顶爆 p_memsz）。
#   上面 4 条由 tools/vpm_check_elf.py 在构建末尾**硬断言**（失败 = 构建失败）。
#
# 用法： bash user/vpm/build_vpm.sh          （ring3 单编；不碰内核）
#        bash user/vpm/build_vpm.sh --host   （宿主版：给 tests/vpm_host_test.py 用）
set -e
cd "$(dirname "$0")/../.."
export PATH="/c/msys64/mingw64/bin:/c/msys64/usr/bin:$PATH"
BUILD=build64/vpm
OBJ=$BUILD/obj
mkdir -p "$OBJ" "$BUILD"

CC="clang --target=x86_64-unknown-none-elf"
CFLAGS_COMMON="-nostdinc -I user/lib -I user/vpm -ffreestanding -nostdlib -fno-builtin -fno-stack-protector -fno-pic -fno-pie -fno-zero-initialized-in-bss -mcmodel=large -mno-red-zone -fno-asynchronous-unwind-tables -fno-unwind-tables -ffunction-sections -fdata-sections -std=c11 -Os -Wall -Wextra -Werror -Wno-unicode-homoglyph"
CFLAGS_NOSSE="-mno-sse -mno-sse2 -mno-mmx -mno-avx"
LD="${LD:-ld.lld}"

# ==================== 宿主版（给 tests/vpm_host_test.py；不产出卷内字节）====================
if [ "$1" = "--host" ]; then
    HOST_OUT=$BUILD/host
    mkdir -p "$HOST_OUT"
    HOBJS=""
    for f in vp_globals vp_util vp_os_host vp_idx vp_fmt vp_deb vp_rel vp_db vp_txn vp_src vp_http vpm; do
        [ -f "user/vpm/$f.c" ] || continue
        gcc -std=c11 -O1 -g -Wall -Wextra -Wno-unused-parameter -Wno-sign-compare -Wno-unused-function \
            -DVP_HOST_BUILD=1 -I user/vpm -I user/store -c "user/vpm/$f.c" -o "$HOST_OUT/$f.o"
        HOBJS="$HOBJS $HOST_OUT/$f.o"
    done
    # vp_gunzip 在宿主上借 user/store/vs_gzip.c（与 ring3 同一份 inflate）
    EXTRA=""
    if [ -f user/store/vs_gzip.c ]; then
        gcc -std=c11 -O1 -w -DVP_HOST_BUILD=1 -I user/vpm -I user/store \
            -c user/store/vs_gzip.c -o "$HOST_OUT/vs_gzip.o"
        EXTRA="$HOST_OUT/vs_gzip.o"
    fi
    gcc -o "$BUILD/vpm.exe" $HOBJS $EXTRA -lws2_32
    echo "host build ok: $BUILD/vpm.exe"
    ls -l "$BUILD/vpm.exe" | awk '{print "    size="$5" B"}'
    exit 0
fi

echo "==> vpm（原生包管理器）：编译 ring3 静态 ELF64"

# ---- user/lib 公共部分（与 SDK 模板同一条链接接口）----
for f in user/lib/syscall.c user/lib/string.c user/lib/stdlib.c user/lib/stdio.c; do
    $CC $CFLAGS_COMMON $CFLAGS_NOSSE -c "$f" -o "$OBJ/$(basename "$f").o"
done
$CC -nostdinc -ffreestanding -fno-pic -fno-pie -ffunction-sections -fdata-sections -Wall -Wextra \
    -c user/lib/crt0.S -o "$OBJ/crt0.o"
$CC -nostdinc -ffreestanding -fno-pic -fno-pie -ffunction-sections -fdata-sections -Wall -Wextra \
    -c user/lib/syscall.S -o "$OBJ/syscall.S.o"
LIB_OBJS="$OBJ/syscall.c.o $OBJ/string.c.o $OBJ/stdlib.c.o $OBJ/stdio.c.o $OBJ/crt0.o $OBJ/syscall.S.o"

# ---- gzip/DEFLATE：复用 user/store/vs_gzip.c（同一份 inflate，只依赖 vs.h 的声明）----
$CC $CFLAGS_COMMON $CFLAGS_NOSSE -I user/store -c user/store/vs_gzip.c -o "$OBJ/vs_gzip.o"

# ---- vpm 自己的模块 ----
VPM_MODS="vp_globals vp_util vp_os_ring3 vp_idx vp_fmt vp_deb vp_rel vp_db vp_txn vp_src vp_http vpm"
VPM_OBJS=""
for f in $VPM_MODS; do
    if [ ! -f "user/vpm/$f.c" ]; then echo "  MISSING user/vpm/$f.c" >&2; exit 1; fi
    $CC $CFLAGS_COMMON $CFLAGS_NOSSE -c "user/vpm/$f.c" -o "$OBJ/$f.o"
    VPM_OBJS="$VPM_OBJS $OBJ/$f.o"
done

$LD -m elf_x86_64 -static --gc-sections -z noexecstack -T user/vpm/vpm64.ld \
    -o "$BUILD/vpm.elf" $LIB_OBJS "$OBJ/vs_gzip.o" $VPM_OBJS

# ---- 构建期硬断言（判据写死在 tools/vpm_check_elf.py）----
py -3 tools/vpm_check_elf.py "$BUILD/vpm.elf"

echo "==> vpm 产物在 $BUILD/（不进内核；由 tools/vpm_pack_win.py 装卷）"
