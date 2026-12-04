#!/usr/bin/env bash
# tools/netsurf_gen_bindings.sh - 用 nsgenbind 生成 NetSurf 的 Duktape↔libdom 绑定
#
# 输入：third_party/netsurf/content/handlers/javascript/duktape/netsurf.bnd
#       （它 #include 了 67 个 .bnd）+ 7 个 WebIDL（content/handlers/javascript/WebIDL/）
# 输出：build64/netsurf/gen/duktape/
#         binding.c / binding.h / private.h / prototype.h / Makefile + 每条接口一个 .c
#         generics.js.inc / polyfill.js.inc （dukky.c 里 #include 的那两个）
#
# 判据（每次一行，缺一即非 0 退出）：
#   [jsgen] genbind ok files=N binding_c=<bytes> makefile=1
#   [jsgen] sources=N sha256=<16 位>   ← 对「所有产物内容」算哈希，供可复现比对
#   [jsgen] inc generics=… polyfill=…
# 用法：
#   bash tools/netsurf_gen_bindings.sh            # 生成
#   bash tools/netsurf_gen_bindings.sh --verify   # 只重算 sha256 并与上次记录比对
set -u
export PATH=/usr/bin:/bin:/mingw64/bin:$PATH
export LC_ALL=C
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
NS="${NETSURF_DIR:-$ROOT/third_party/netsurf}"
NGROOT="${OUT_DIR:-$ROOT/build64/nsgenbind}"
GEN="${GEN_DIR:-$ROOT/build64/netsurf/gen}"
JSGEN="$GEN/duktape"
BND="$NS/content/handlers/javascript/duktape/netsurf.bnd"
IDL="$NS/content/handlers/javascript/WebIDL"
NGBIN="$NGROOT/nsgenbind.exe"

if command -v py >/dev/null 2>&1; then PY="py -3"; else PY="${PYTHON:-python}"; fi

sha_all() { # 对目录里所有文件（按名排序）算内容哈希
  ( cd "$1" 2>/dev/null && find . -type f \( -name '*.c' -o -name '*.h' -o -name 'Makefile' -o -name '*.inc' \) \
      -printf '%P\n' | sort | while read -r f; do printf '%s ' "$f"; cat "$f"; done ) | sha256sum | cut -c1-16
}

if [ "${1:-}" = "--verify" ]; then
  rec="$JSGEN/.jsgen.sha"
  [ -f "$rec" ] || { echo "ERROR 没有上次记录 $rec（先跑一次生成）" >&2; exit 2; }
  want=$(cat "$rec"); got=$(sha_all "$JSGEN")
  echo "[jsgen] verify want=$want got=$got"
  [ "$want" = "$got" ] && { echo "[jsgen] REPRODUCIBLE OK"; exit 0; }
  echo "FAIL 生成物与上次不一致（可复现性破坏）" >&2; exit 1
fi

[ -f "$NGBIN" ] || { echo "ERROR 缺 $NGBIN（先跑 bash tools/nsgenbind_build_win.sh）" >&2; exit 2; }
[ -f "$BND" ]   || { echo "ERROR 缺 $BND（先跑 py -3 tools/fetch_port_sources.py）" >&2; exit 2; }
[ -d "$IDL" ]   || { echo "ERROR 缺 WebIDL 目录 $IDL" >&2; exit 2; }

# ★ v0.14.2 第二轮：**.bnd 的补丁必须在生成之前打**。
#   理由：nsgenbind 是"输入 .bnd → 输出 window.c"，而下一行就 `rm -rf` 了输出目录；
#   core 构建里那次补丁调用（tools/netsurf_core_build_win.sh）发生在**生成之后**，
#   对 .bnd 的改动只能影响"下一次生成"——于是"改了补丁但打点没出现"。
#   所以这里补一次调用（幂等：已打过就 SKIP）。
if [ -f "$ROOT/tools/netsurf_patch_js.py" ] && [ -f "$NS/content/handlers/javascript/duktape/Window.bnd" ]; then
  $PY "$ROOT/tools/netsurf_patch_js.py" || {
    echo "ERROR: Window.bnd / dukky 补丁打不上（定时器打点与 JS 报错打点会缺）" >&2
    exit 2
  }
fi

rm -rf "$JSGEN"; mkdir -p "$JSGEN"

# ★ 关键：-I 给 WebIDL 目录，输出目录必须已存在；不加 -D（那是调试 dump，会写 15 MB 垃圾）。
#   注意：在 PowerShell 里跑本工具时千万不要 `| Select-Object -First N` —— 它会提前关管道
#   把进程杀掉，表现成"退出码 0 但产物不全"。
( cd "$NS" && "$NGBIN" -I content/handlers/javascript/WebIDL \
      content/handlers/javascript/duktape/netsurf.bnd "$JSGEN" ) > "$JSGEN/gen.log" 2>&1
rc=$?
if [ "$rc" -ne 0 ]; then
  echo "FAIL nsgenbind rc=$rc（日志 $JSGEN/gen.log）" >&2
  tail -20 "$JSGEN/gen.log" >&2
  exit 1
fi

# 判据：必须有 binding.c / binding.h / Makefile，且 .c 数量不是个位数
nc=$(find "$JSGEN" -maxdepth 1 -name '*.c' | wc -l)
bc=0; [ -f "$JSGEN/binding.c" ] && bc=$(stat -c %s "$JSGEN/binding.c")
mk=0; [ -f "$JSGEN/Makefile" ] && mk=1
echo "[jsgen] genbind ok files=$nc binding_c=$bc makefile=$mk"
if [ "$bc" -lt 1000 ] || [ "$mk" -ne 1 ] || [ "$nc" -lt 100 ]; then
  echo "FAIL 绑定生成物不完整（binding.c=$bc makefile=$mk .c=$nc）" >&2
  echo "     最常见原因：nsgenbind 的 genb_fpath_tmp 缓冲区截断没打补丁（跑 py -3 tools/nsgenbind_patch_win.py）" >&2
  exit 1
fi

# dukky.c 需要的两个 JS 资源（上游用 xxd -i + sed，这里用等价的自研工具）
$PY "$ROOT/tools/mk_js_inc.py" "$NS/content/handlers/javascript/duktape/generics.js" "$JSGEN/generics.js.inc" generics_js || exit 1
$PY "$ROOT/tools/mk_js_inc.py" "$NS/content/handlers/javascript/duktape/polyfill.js" "$JSGEN/polyfill.js.inc" polyfill_js || exit 1
echo "[jsgen] inc generics=$(stat -c %s "$JSGEN/generics.js.inc") polyfill=$(stat -c %s "$JSGEN/polyfill.js.inc")"

sha=$(sha_all "$JSGEN")
printf '%s' "$sha" > "$JSGEN/.jsgen.sha"
echo "[jsgen] sources=$nc sha256=$sha"
echo "[jsgen] OK -> $JSGEN"
exit 0
