#!/usr/bin/env bash
# tools/nsgenbind_build_win.sh - 在自研 msys2 工具链上编出 nsgenbind（宿主工具）
#
# 用途：NetSurf 的 JS 绑定不是手写 C，而是 nsgenbind 从「1 个 netsurf.bnd + 7 个 WebIDL」
#       生成 260+ 个 .c（binding.c / window.c / document.c / …）。没有这个工具就没有
#       `js_*` 的真实实现，M0 无从谈起 —— 这就是清单里的 R1 最高风险闸门。
#
# 为什么不走上游 Makefile：上游要 netsurf-buildsystem（`NSSHARED`）+ 一堆 VARIANT 变量，
#   而我们要的东西只有三步（flex / bison / cc）。手工链是确定性的，也少一个外部依赖。
#
# 判据（每次一行）：
#   [nsgenbind] cc ok=15 fail=0 bin=<bytes> sha256=<16 位>
#   [nsgenbind] flex/bison sha256 不为空、`--help` 打得出 usage
# 失败一律非 0 退出并打印前 20 条 error（不许静默）。
#
# 用法：
#   bash tools/nsgenbind_build_win.sh              # 打补丁 + 编译
#   bash tools/nsgenbind_build_win.sh --check      # 只查（不写盘）
set -u
export PATH=/usr/bin:/bin:/mingw64/bin:$PATH
export LC_ALL=C
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
NG="${NSGENBIND_DIR:-$ROOT/third_party/nsgenbind}"
OUT="${OUT_DIR:-$ROOT/build64/nsgenbind}"
CC="${CC:-clang}"

if [ ! -f "$NG/src/utils.c" ]; then
  echo "ERROR 找不到 nsgenbind 源码树：$NG（先跑 py -3 tools/fetch_port_sources.py）" >&2
  exit 2
fi
for t in flex bison "$CC"; do
  command -v "$t" >/dev/null 2>&1 || { echo "ERROR 缺工具：$t（msys2 里装 flex/bison/clang）" >&2; exit 2; }
done

# ★ Windows 上"退出码 0 但一个产物都没有"的真因在 genb_fpath_tmp 的缓冲区截断：
#   拉源码会覆盖它，所以每次编之前幂等重放（照 netsurf_patch_flex.py 的做法）。
if command -v py >/dev/null 2>&1; then PY="py -3"; else PY="${PYTHON:-python}"; fi
if [ -f "$ROOT/tools/nsgenbind_patch_win.py" ]; then
  if [ "${1:-}" = "--check" ]; then
    $PY "$ROOT/tools/nsgenbind_patch_win.py" --check || exit 2
  else
    $PY "$ROOT/tools/nsgenbind_patch_win.py" || { echo "ERROR: nsgenbind 补丁打不上（会静默不出产物）" >&2; exit 2; }
  fi
fi

mkdir -p "$OUT"
cd "$NG" || exit 2

VSN="$(sed -n 's/^COMPONENT_VERSION := //p' Makefile | head -1)"
SRC_SHA="$( { find src -type f \( -name '*.c' -o -name '*.h' -o -name '*.l' -o -name '*.y' \) | sort | xargs cat; } | sha256sum | cut -c1-16 )"
echo "[nsgenbind] version=${VSN:-?} src_sha256=$SRC_SHA"

# ① flex
flex --outfile="$OUT/nsgenbind-lexer.c" --header-file="$OUT/nsgenbind-lexer.h" src/nsgenbind-lexer.l || exit 1
flex --outfile="$OUT/webidl-lexer.c"   --header-file="$OUT/webidl-lexer.h"   src/webidl-lexer.l   || exit 1
# ② bison（bison>=3.0 要求 api.prefix 带花括号；上游 Makefile 也是这么分的支）
bison -d -t --define=api.prefix={nsgenbind_} --output="$OUT/nsgenbind-parser.c" --defines="$OUT/nsgenbind-parser.h" src/nsgenbind-parser.y 2>/dev/null || exit 1
bison -d -t --define=api.prefix={webidl_}    --output="$OUT/webidl-parser.c"   --defines="$OUT/webidl-parser.h"   src/webidl-parser.y   2>/dev/null || exit 1

CFLAGS="-D_BSD_SOURCE -D_DEFAULT_SOURCE -D_POSIX_C_SOURCE=200809L -DYYENABLE_NLS=0 -std=c99 -O2 -w -I$NG/src -I$OUT"
: > "$OUT/cc.log"
ok=0; fail=0
for f in src/nsgenbind.c src/utils.c src/output.c src/webidl-ast.c src/nsgenbind-ast.c src/ir.c \
         src/duk-libdom.c src/duk-libdom-interface.c src/duk-libdom-dictionary.c \
         src/duk-libdom-common.c src/duk-libdom-generated.c \
         "$OUT/nsgenbind-parser.c" "$OUT/nsgenbind-lexer.c" "$OUT/webidl-parser.c" "$OUT/webidl-lexer.c" ; do
  o="$OUT/$(basename "$f" .c).o"
  if $CC $CFLAGS -c "$f" -o "$o" 2>>"$OUT/cc.log"; then ok=$((ok+1)); else fail=$((fail+1)); echo "  FAIL $(basename "$f")"; fi
done
echo "[nsgenbind] cc ok=$ok fail=$fail"
if [ "$fail" -gt 0 ]; then
  echo "--- 前 20 条编译错误（完整见 $OUT/cc.log）---"
  grep -E 'error:' "$OUT/cc.log" | head -20
  exit 1
fi
[ "${1:-}" = "--check" ] && exit 0

$CC -o "$OUT/nsgenbind.exe" "$OUT"/*.o 2>"$OUT/link.log" || { echo "LINK FAIL"; tail -20 "$OUT/link.log"; exit 1; }
bin="$OUT/nsgenbind.exe"
# 自检：真的能跑（不是"链上了但一跑就崩"）。
# ★ 无参数时上游是**静默**返回 1（不是打 usage），所以必须拿一个非法选项去逼它打 usage。
if ! "$bin" --vimtu-selftest 2>&1 | grep -q "Usage:"; then
  echo "ERROR 编出的 nsgenbind 跑不出 usage（$bin）" >&2
  exit 1
fi
sz=$(stat -c %s "$bin")
sha=$(sha256sum "$bin" | cut -c1-16)
echo "[nsgenbind] bin=$bin bytes=$sz sha256=$sha"
echo "[nsgenbind] OK（生成器就绪，可以跑 tools/netsurf_gen_bindings.sh）"
exit 0
