"""把 mbedTLS 与 NetSurf 全家桶的**源码**拉到 third_party/ 下（tarball，不用 git clone）。
判据：解包后关键文件存在 + 打一行 "OK name bytes files"；失败要打印 HTTP 状态，不许静默。"""
import io
import os
import subprocess
import sys
import tarfile
import time
import urllib.error
import urllib.request

ROOT = r"C:\Users\fanqi\Desktop\VimtuOS\Vimtu64"
DEST = os.path.join(ROOT, "third_party")

# (repo, ref, 本地目录名, 关键文件（解包后必须存在，用来证明"真的拿到了"）)
TARGETS = [
    ("Mbed-TLS/mbedtls", "v3.6.2", "mbedtls",
     ["library/ssl_tls.c", "include/mbedtls/build_info.h", "library/bignum.c"]),
    ("netsurf-browser/netsurf", "170d89462442", "netsurf",
     ["content", "desktop", "include"]),
    # ★ v0.14.2：JS 绑定生成器。pinned NetSurf 仓**没有** nsgenbind，它是独立仓库；
    #   没有它，67 个 .bnd + 7 个 WebIDL 就生成不出 223 个绑定 .c，`js_*` 永远是空桩。
    #   pin = bfd1f0ed6c27（2026-11-16，nsgenbind 0.9）；Windows 上编出来要打
    #   tools/nsgenbind_patch_win.py 的补丁（临时文件名截断 → 静默不出产物），见该脚本头注释。
    ("netsurf-browser/nsgenbind", "bfd1f0ed6c27", "nsgenbind",
     ["src/utils.c", "src/nsgenbind-parser.y", "Makefile"]),
    ("netsurf-browser/libwapcaplet", "74e49210e9c5", "netsurf/libwapcaplet", ["src", "include"]),
    ("netsurf-browser/libparserutils", "c9971265064b", "netsurf/libparserutils", ["src", "include"]),
    ("netsurf-browser/libhubbub", "68989e60c786", "netsurf/libhubbub", ["src", "include"]),
    ("netsurf-browser/libcss", "0c4f51901a15", "netsurf/libcss", ["src", "include"]),
    ("netsurf-browser/libdom", "e4150b65e4e7", "netsurf/libdom", ["src", "include"]),
    ("netsurf-browser/libnsutils", "4f0b88241304", "netsurf/libnsutils", ["src", "include"]),
    ("netsurf-browser/libnspsl", "fb372b56cc83", "netsurf/libnspsl", ["src", "include"]),
    ("netsurf-browser/libnslog", "6c3445f5e78c", "netsurf/libnslog", ["src", "include"]),
    ("netsurf-browser/libnsgif", "b9e3b0aadce3", "netsurf/libnsgif", ["src", "include"]),
    ("netsurf-browser/libnsbmp", "3406e7e0bfb5", "netsurf/libnsbmp", ["src", "include"]),
    ("netsurf-browser/libsvgtiny", "848424e7328e", "netsurf/libsvgtiny", ["src", "include"]),
    ("netsurf-browser/librosprite", "5a529e37891b", "netsurf/librosprite", ["src", "include"]),
    ("libexpat/libexpat", "R_2_6_4", "expat", ["expat/lib/xmlparse.c", "expat/lib/expat.h"]),
    ("madler/zlib", "v1.3.1", "zlib", ["deflate.c", "zlib.h"]),
]


def fetch(url, tries=5):
    last = None
    for i in range(tries):
        try:
            req = urllib.request.Request(url, headers={"User-Agent": "vimtuos-port"})
            with urllib.request.urlopen(req, timeout=600) as r:
                return r.read()
        except urllib.error.HTTPError as e:
            last = "HTTP %d" % e.code
            if e.code in (404, 403):
                break
        except Exception as e:
            last = repr(e)
        time.sleep(3 * (i + 1))
    raise RuntimeError("%s failed: %s" % (url, last))


def extract(data, dest, prefix_hint):
    os.makedirs(dest, exist_ok=True)
    with tarfile.open(fileobj=io.BytesIO(data), mode="r:gz") as tf:
        names = tf.getnames()
        # tarball 顶层一般是 <repo>-<ref>/，剥掉
        top = names[0].split("/")[0]
        for m in tf.getmembers():
            parts = m.name.split("/", 1)
            if len(parts) < 2 or not parts[1]:
                continue
            m.name = parts[1]
            # Windows 上符号链接/特殊设备会直接抛 OSError(22)：跳过它们，
            # 只解普通文件与目录（这些库的源码不需要链接）。
            if not (m.isfile() or m.isdir()):
                continue
            try:
                tf.extract(m, dest)
            except (OSError, IOError):
                pass
    return top, len(names)


def url_candidates(repo, ref):
    """按 ref 的形态给出候选 URL（顺带修掉一个潜伏 bug）。

    ★ 实测（2026-12-04）：
        /netsurf-browser/netsurf/tar.gz/refs/heads/170d89462442   -> 404
        /netsurf-browser/netsurf/tar.gz/refs/tags/170d89462442    -> 404
        /netsurf-browser/netsurf/tar.gz/170d89462442              -> 200 (4,434,444 B)
      原实现只走 `/refs/%s/<ref>`，而本表里 netsurf 全家桶 + nsgenbind 的 pin
      **全是短 SHA** —— 也就意味着 `third_party/` 一旦被删，重拉会整排 404
      （当前树是"早就拉好了"，所以这个 bug 一直没暴露）。
      改成：SHA 形态 -> 先裸 ref，再 tags，再 heads；版本串（v*/R_*）-> 先 tags。
    """
    base = "https://codeload.github.com/%s/tar.gz/" % repo
    looks_sha = len(ref) >= 7 and all(c in "0123456789abcdef" for c in ref.lower())
    if looks_sha:
        return [base + ref, base + "refs/tags/" + ref, base + "refs/heads/" + ref]
    if ref.startswith(("v", "R_")):
        return [base + "refs/tags/" + ref, base + ref, base + "refs/heads/" + ref]
    return [base + "refs/heads/" + ref, base + ref]


def main():
    os.makedirs(DEST, exist_ok=True)
    fails = []
    for repo, ref, sub, keys in TARGETS:
        dest = os.path.join(DEST, sub.replace("/", os.sep))
        if all(os.path.exists(os.path.join(dest, k.replace("/", os.sep))) for k in keys):
            print("SKIP %-28s 已就位" % sub)
            continue
        t0 = time.time()
        data = None
        last_err = None
        used = None
        for url in url_candidates(repo, ref):
            try:
                data = fetch(url, tries=2)
                used = url[len("https://codeload.github.com/"):]
                break
            except RuntimeError as e:
                last_err = str(e)
        if data is None:
            print("FAIL %-28s %s" % (sub, last_err))
            fails.append(sub)
            continue
        try:
            top, n = extract(data, dest, repo)
        except Exception as e:
            print("FAIL %-28s 解包失败 %r" % (sub, e))
            fails.append(sub)
            continue
        missing = [k for k in keys if not os.path.exists(os.path.join(dest, k.replace("/", os.sep)))]
        if missing:
            print("FAIL %-28s 缺关键文件 %s" % (sub, missing))
            fails.append(sub)
        else:
            print("OK   %-28s %s KB  members=%d  %.1fs  top=%s  via=%s"
                  % (sub, format(len(data) // 1024, ","), n, time.time() - t0, top, used))
    print("\n===== %s =====" % ("ALL OK" if not fails else "FAILED: " + ", ".join(fails)))

    # ★ v0.14.2：nsgenbind 在 Windows 上必须打补丁才能出产物（临时文件名截断 → 自删产物），
    #   而 third_party/ 被 .gitignore 忽略，重拉会静默丢掉它。与 flex 补丁同等对待。
    if not fails:
        ngp = os.path.join(ROOT, "tools", "nsgenbind_patch_win.py")
        if os.path.isfile(ngp):
            rc = subprocess.call([sys.executable, ngp])
            print("[fetch] nsgenbind_patch_win.py rc=%d" % rc)
            if rc != 0:
                fails.append("nsgenbind-patch")
                print("FAIL nsgenbind-patch：绑定生成器会静默不出产物（223 个 .c 一个都拿不到）")
        else:
            print("WARN 缺 tools/nsgenbind_patch_win.py —— nsgenbind 补丁未重放")

    # ★ v0.14.2：JS 观测性补丁（dukky 报错/超时直接落 stderr + 宿主全局注入钩子）
    if not fails:
        jp = os.path.join(ROOT, "tools", "netsurf_patch_js.py")
        if os.path.isfile(jp):
            rc = subprocess.call([sys.executable, jp])
            print("[fetch] netsurf_patch_js.py rc=%d" % rc)
            if rc != 0:
                fails.append("js-patch")
                print("FAIL js-patch：JS 报错会静默（无法定位\"引擎活着但页面不动\"）")
        else:
            print("WARN 缺 tools/netsurf_patch_js.py —— JS 观测性补丁未重放")

    # ★ v0.13：拉取之后**必须**把我们对 layout_flex.c 的修复重放回去。
    #   third_party/ 被 .gitignore 忽略，重拉会静默丢掉排版修复（v0.12.22 的教训）。
    if not fails:
        patcher = os.path.join(ROOT, "tools", "netsurf_patch_flex.py")
        if os.path.isfile(patcher):
            rc = subprocess.call([sys.executable, patcher])
            print("[fetch] netsurf_patch_flex.py rc=%d" % rc)
            if rc != 0:
                fails.append("flex-patch")
                print("FAIL flex-patch：layout_flex.c 的修复没打上去，排版会退回单列")
        else:
            print("WARN 缺 tools/netsurf_patch_flex.py —— layout_flex.c 修复未重放")

    # ★ v0.14.2 第二轮起：dom_event.c/html.c/box_construct.c/select.c/select.h 的
    #   全部补丁（同一条纪律：third_party 重拉就丢，所以拉完必须重放）。
    #   --which both 现在覆盖五组：dom + html + box + css + cssh。
    if not fails:
        hp = os.path.join(ROOT, "tools", "netsurf_patch_html.py")
        if os.path.isfile(hp):
            rc = subprocess.call([sys.executable, hp, "--which", "both"])
            print("[fetch] netsurf_patch_html.py rc=%d" % rc)
            if rc != 0:
                fails.append("html-patch")
                print("FAIL html-patch：JS 改 DOM 不会重排（屏幕不动、像素判据全红）")
        else:
            print("WARN 缺 tools/netsurf_patch_html.py —— 重排补丁未重放")

    # ★ v0.14.2 D1：libdom 的 class 类名缓存补丁（属性"替换值"分支重建缓存）。
    #   同一条纪律：third_party/ 重拉就丢，所以拉完必须重放。
    if not fails:
        lp = os.path.join(ROOT, "tools", "libdom_patch_classes.py")
        if os.path.isfile(lp):
            rc = subprocess.call([sys.executable, lp])
            print("[fetch] libdom_patch_classes.py rc=%d" % rc)
            if rc != 0:
                fails.append("libdom-d1-patch")
                print("FAIL libdom-d1-patch：classList 改了类也不生效（libcss 拿不到新类名）")
        else:
            print("WARN 缺 tools/libdom_patch_classes.py —— libdom D1 补丁未重放")

    return 0 if not fails else 1


if __name__ == "__main__":
    sys.exit(main())
