#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""tests/vpm_host_test.py - vpm 引擎的**宿主侧**验收（秒级，不需要 QEMU）

为什么要有这一层（这是本项目的教训，不是图省事）：
  * 依赖解析 / 拓扑排序的确定性、事务回滚、状态库的严格读写，这些是**纯逻辑**，
    每改一行都跑 QEMU（一轮 3~6 分钟）会把"改一次错一次"放大成几十小时；
  * 于是 user/vpm 的全部源码被编成**两个目标**：
      - ring3（clang --target=x86_64-unknown-none-elf，跑在 VimtuOS 里，卷里的是它）
      - 宿主（mingw gcc + vp_os_host.c，跑在 Windows 上，**同一份 .c**，只换 I/O 后端）
    本文件驱动宿主版，把引擎的每一条判据都钉死；
  * 真机（QEMU 实机装 + HTTP 下载）由 tests/vpm64_test.py 负责，两者判据**同一套日志串**。

判据一览（每条都是"要么全绿要么红"，没有"大概对"）：
  1  selftest          —— sha256/crc32/vercmp/rel_parse/路径校验的内建自检全过
  2  update(file://)   —— 索引落地 + 合并，`packages=N`
  3  install 传递依赖  —— `resolve plan=3 order=libcore,libgreet,app`（依赖在前）
  4  落盘 + 状态库     —— 每个文件的 sha256 与盘上一致、库里有 3 条、apps.json 有 2 条
  5  确定性            —— 同索引解两次 plan/order **逐字节相同**
  6  remove 反向依赖   —— 删 libcore 被拒（E_CONFLICT），库不变
  7  remove 连带清理   —— 文件/g 空目录/apps.json 条目全清，库回到 1 条
  8  verify            —— 篡改一个已装文件后必须报出来
  9  版本约束不满足    —— `no candidate satisfies libcore >= 9.0` + E_DEPENDS，库不变
 10  依赖成环          —— `dependency cycle:` + E_CYCLE
 11  Conflicts 字段    —— E_CONFLICT，库不变
 12  文件归属冲突      —— `conflict: file /bin/core is owned by installed package 'libcore'`
 13  事务回滚          —— 装到第 3 个文件时失败 → a1/a2 消失、journal 消失、库不变
 14  崩溃恢复          —— 手写 journal + 半成品文件 → `vpm recover` 全撤
 15  HTTP 源           —— `[VPM] http get … code=200` + 从 HTTP 源装齐依赖链

用法：
    py -3 tests/vpm_host_test.py              # 全跑
    py -3 tests/vpm_host_test.py -v           # 打印每步的 vpm 输出
退出码：0 = 全绿；1 = 有 FAIL；2 = 环境问题（先跑 bash user/vpm/build_vpm.sh --host）
"""
import json
import os
import shutil
import socket
import subprocess
import sys
import tempfile
import time

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(HERE)
TOOLS = os.path.join(REPO, "tools")
VPM_EXE = os.path.join(REPO, "build64", "vpm", "vpm.exe")
VERBOSE = "-v" in sys.argv

PASS = 0
FAIL = 0
FAILED = []


def check(name, cond, detail=""):
    global PASS, FAIL
    if cond:
        PASS += 1
        print("  PASS %-42s %s" % (name, detail))
        return True
    FAIL += 1
    FAILED.append(name)
    print("  FAIL %-42s %s" % (name, detail))
    return False


def vpm(args, root, timeout=180):
    """跑一次 vpm.exe，返回 (rc, 全部输出行)。"""
    cmd = [VPM_EXE] + list(args) + ["--root", root]
    if VERBOSE:
        print("    $ vpm " + " ".join(args))
    p = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                       timeout=timeout)
    out = p.stdout.decode("utf-8", "replace")
    if VERBOSE:
        for ln in out.splitlines():
            print("      | " + ln)
    return p.returncode, out


def has(out, needle):
    return needle in out


def write(path, data, mode="w"):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    if isinstance(data, bytes):
        with open(path, "wb") as f:
            f.write(data)
    else:
        with open(path, "w", encoding="utf-8", newline="\n") as f:
            f.write(data)


# ==================== 夹具：用仓库自己的打包器造包 ====================

SPEC = {
    "packages": [
        {
            "name": "libcore", "version": "1.0.0", "arch": "vimtu64", "type": "native",
            "section": "libs", "summary": "Core library for vpm host test",
            "description": "底层库：被 libgreet 依赖，验证传递依赖先装。",
            "depends": [], "conflicts": [], "provides": ["libcore-abi"], "replaces": [],
            "files": [
                {"path": "bin/core", "mode": "0755", "content": "#!/bin/sh\necho core\n"},
                {"path": "usr/share/libcore/data.txt", "mode": "0644", "content": "core-data-v1\n"},
            ],
        },
        {
            "name": "libgreet", "version": "1.0.0", "arch": "vimtu64", "type": "native",
            "section": "libs", "summary": "Greeter library",
            "description": "依赖 libcore (>= 1.0)。",
            "depends": ["libcore (>= 1.0)"], "conflicts": [], "provides": [], "replaces": [],
            "manifest": {"display": "Greeter", "exec": "/bin/greet", "icon": "terminal"},
            "files": [
                {"path": "bin/greet", "mode": "0755", "content": "#!/bin/sh\necho greet\n"},
                {"path": "usr/share/libgreet/hello.txt", "mode": "0644",
                 "content": "你好，VimtuOS（UTF-8 中文用来验字节保真）\n"},
            ],
        },
        {
            "name": "app", "version": "2.0.0", "arch": "vimtu64", "type": "native",
            "section": "utils", "summary": "Top level app",
            "description": "依赖 libgreet 与 libcore：验证三层闭包。",
            "depends": ["libgreet (>= 1.0)", "libcore"], "conflicts": [], "provides": [],
            "replaces": [],
            "manifest": {"display": "App", "exec": "/bin/app", "icon": "terminal"},
            "files": [
                {"path": "bin/app", "mode": "0755", "content": "#!/bin/sh\necho app\n"},
                {"path": "usr/share/app/readme.txt", "mode": "0644", "content": "app readme\n"},
            ],
        },
        {
            "name": "appbroken", "version": "1.0.0", "arch": "vimtu64", "type": "native",
            "section": "utils", "summary": "Needs an impossible version",
            "depends": ["libcore (>= 9.0)"], "conflicts": [], "provides": [], "replaces": [],
            "files": [{"path": "bin/appbroken", "mode": "0755", "content": "x\n"}],
        },
        {
            "name": "cycA", "version": "1.0.0", "arch": "vimtu64", "type": "native",
            "section": "utils", "summary": "cycle A", "depends": ["cycB"],
            "conflicts": [], "provides": [], "replaces": [],
            "files": [{"path": "usr/share/cycA/a.txt", "mode": "0644", "content": "a\n"}],
        },
        {
            "name": "cycB", "version": "1.0.0", "arch": "vimtu64", "type": "native",
            "section": "utils", "summary": "cycle B", "depends": ["cycA"],
            "conflicts": [], "provides": [], "replaces": [],
            "files": [{"path": "usr/share/cycB/b.txt", "mode": "0644", "content": "b\n"}],
        },
        {
            "name": "conflicter", "version": "1.0.0", "arch": "vimtu64", "type": "native",
            "section": "utils", "summary": "Conflicts with libcore",
            "depends": [], "conflicts": ["libcore"], "provides": [], "replaces": [],
            "files": [{"path": "usr/share/conflicter/c.txt", "mode": "0644", "content": "c\n"}],
        },
        {
            "name": "overlap", "version": "1.0.0", "arch": "vimtu64", "type": "native",
            "section": "utils", "summary": "Writes a file owned by libcore",
            "depends": [], "conflicts": [], "provides": [], "replaces": [],
            "files": [{"path": "bin/core", "mode": "0755", "content": "#!/bin/sh\necho evil\n"}],
        },
        {
            # 回滚用：第 1、2 个文件能写，第 3 个文件要求把已存在的**文件** bin/app 当目录用 -> 必失败
            "name": "badover", "version": "1.0.0", "arch": "vimtu64", "type": "native",
            "section": "utils", "summary": "Fails mid-extract on purpose",
            "depends": [], "conflicts": [], "provides": [], "replaces": [],
            "files": [
                {"path": "usr/share/badover/a1.txt", "mode": "0644", "content": "one\n"},
                {"path": "usr/share/badover/a2.txt", "mode": "0644", "content": "two\n"},
                {"path": "bin/app/a3.txt", "mode": "0644", "content": "three\n"},
            ],
        },
    ]
}


def build_repo(tmp):
    """造仓库：<tmp>/repo-src/{pkgs, native/Packages, Packages, *.vpm}"""
    specdir = os.path.join(tmp, "repo-src")
    pkgs = os.path.join(specdir, "pkgs")
    os.makedirs(pkgs, exist_ok=True)
    spec = os.path.join(specdir, "spec.json")
    with open(spec, "w", encoding="utf-8") as f:
        json.dump(SPEC, f, ensure_ascii=False, indent=1)
    r = subprocess.run([sys.executable, os.path.join(TOOLS, "vpm_build.py"),
                        "--spec", spec, "--out", pkgs],
                       stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    if r.returncode != 0:
        raise SystemExit("vpm_build.py 失败：\n" + r.stdout.decode("utf-8", "replace"))

    def mk_index(out_dir, typ, name):
        os.makedirs(out_dir, exist_ok=True)
        r2 = subprocess.run([sys.executable, os.path.join(TOOLS, "vpm_repo.py"),
                             "--dir", pkgs, "--type", typ, "--name", name,
                             "--out", os.path.join(out_dir, "Packages")],
                            stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        if r2.returncode != 0:
            raise SystemExit("vpm_repo.py 失败：\n" + r2.stdout.decode("utf-8", "replace"))
        for fn in os.listdir(pkgs):
            if fn.endswith(".vpm"):
                shutil.copy2(os.path.join(pkgs, fn), os.path.join(out_dir, fn))

    mk_index(os.path.join(specdir), "native", "local")            # file:///opt/vpm/repo
    mk_index(os.path.join(specdir, "native"), "native", "local")  # http://…/native
    return specdir


def make_root(tmp, name, sources):
    root = os.path.join(tmp, "roots", name)
    os.makedirs(root, exist_ok=True)
    write(os.path.join(root, "etc", "vpm", "sources.list"), sources)
    return root


def posix(p):
    return p.replace("\\", "/")


# ==================== 各阶段 ====================

def phase_selftest():
    print("\n[1] 内建自检")
    tmp = tempfile.mkdtemp(prefix="vpmst_")
    root = make_root(tmp, "st", "")
    rc, out = vpm(["selftest"], root)
    check("selftest rc=0", rc == 0, "rc=%d" % rc)
    tail = [l for l in out.splitlines() if "selftest total=" in l]
    check("selftest 汇总行", bool(tail), tail[0] if tail else "（没有 total 行）")
    if tail:
        tot = int(tail[0].split("total=")[1].split()[0])
        pas = int(tail[0].split("pass=")[1].split()[0])
        check("selftest 全过", tot >= 16 and pas == tot, "pass=%d/%d" % (pas, tot))
    shutil.rmtree(tmp, ignore_errors=True)


def phase_file_source(tmp, repo):
    print("\n[2] 文件源：update / install 传递依赖 / 落盘 / 确定性")
    root = make_root(tmp, "file", "# 本地源（file://）\ntype=native  name=local  url=file:///opt/vpm/repo\n")
    # 把仓库放进 root（root 前缀模型：file:///opt/vpm/repo -> <root>/opt/vpm/repo）
    dst = os.path.join(root, "opt", "vpm", "repo")
    os.makedirs(dst, exist_ok=True)
    for fn in os.listdir(repo):
        src = os.path.join(repo, fn)
        if os.path.isfile(src):
            shutil.copy2(src, os.path.join(dst, fn))

    rc, out = vpm(["sources"], root)
    check("sources 列出 1 条", has(out, "sources total=1") and has(out, "name=local"), "")
    check("sources 无 fallback", not has(out, "state=fallback"), "")

    rc, out = vpm(["update"], root)
    check("update rc=0", rc == 0, "rc=%d" % rc)
    check("update 记到 packages=9", has(out, "packages=9"),
          [l for l in out.splitlines() if "update ok" in l][:1])
    check("update per-source 行", has(out, "update source=local"), "")

    rc, out = vpm(["list"], root)
    check("list ok available=9 installed=0", has(out, "list ok available=9 installed=0"), "")

    rc, out = vpm(["info", "app"], root)
    check("info app 版本 2.0.0", has(out, "info ok name=app version=2.0.0"), "")
    check("info 打印两条依赖", out.count('info depends="') == 2, "")

    rc, out = vpm(["--dry-run", "install", "app"], root)
    check("dry-run rc=0", rc == 0, "rc=%d" % rc)
    order_line = [l for l in out.splitlines() if "resolve plan=" in l]
    check("plan=3 且依赖在前",
          bool(order_line) and "resolve plan=3 order=libcore,libgreet,app" in order_line[0],
          order_line[0] if order_line else "（没有 resolve 行）")
    check("dry-run 不落盘", not os.path.exists(os.path.join(root, "bin", "app")), "")

    # 确定性：同输入解两次，plan/order 行必须逐字节相同
    rc1, out1 = vpm(["--dry-run", "install", "app"], root)
    rc2, out2 = vpm(["--dry-run", "install", "app"], root)
    l1 = [l for l in out1.splitlines() if "resolve plan=" in l]
    l2 = [l for l in out2.splitlines() if "resolve plan=" in l]
    check("确定性：两次 plan 行完全相同", l1 == l2 and bool(l1), repr(l1[:1]))

    rc, out = vpm(["install", "app"], root)
    check("install rc=0", rc == 0, "rc=%d" % rc)
    check("装齐 3 条", has(out, "install all ok plan=3"), "")
    for ln in out.splitlines():
        if "install ok name=" in ln:
            pass
    check("三个包都报 install ok", out.count("install ok name=") == 3,
          "count=%d" % out.count("install ok name="))
    check("libcore 先装", out.find("install ok name=libcore") < out.find("install ok name=app"), "")

    # 落盘内容（字节级）
    p = os.path.join(root, "bin", "app")
    check("/bin/app 落盘且内容对",
          os.path.isfile(p) and open(p, "rb").read() == b"#!/bin/sh\necho app\n", "")
    p = os.path.join(root, "usr", "share", "libgreet", "hello.txt")
    check("UTF-8 中文文件字节保真",
          os.path.isfile(p) and open(p, "rb").read() == "你好，VimtuOS（UTF-8 中文用来验字节保真）\n".encode("utf-8"),
          "")

    # 状态库
    dbpath = os.path.join(root, "var", "lib", "vpm", "installed")
    check("状态库文件存在", os.path.isfile(dbpath), dbpath)
    db = open(dbpath, "r", encoding="utf-8").read() if os.path.isfile(dbpath) else ""
    check("库里有 3 个 Package:", db.count("\nPackage: ") + db.startswith("Package: ") == 3,
          "Package 行数=%d" % db.count("Package: "))
    check("库里有 File: 清单", db.count("\nFile: ") >= 6, "File 行数=%d" % db.count("File: "))
    check("库里记了 Depends", "Depends: libgreet" in db, "")
    check("journal 已清", not os.path.exists(os.path.join(root, "var", "lib", "vpm", "txn.journal")), "")

    # 应用注册表
    apps = os.path.join(root, "etc", "apps.json")
    reg = open(apps, "r", encoding="utf-8").read() if os.path.isfile(apps) else ""
    check("apps.json 有 app 与 libgreet 两条",
          reg.count('"en":"app"') == 1 and reg.count('"en":"libgreet"') == 1,
          "lines=%d" % len(reg.splitlines()))
    check("apps.json 行格式与内核一致",
          '"alias":"","id":-1,"builtin":0,"desktop":1,"x":0,"y":0' in reg, "")

    rc, out = vpm(["list"], root)
    check("list 显示 3 个 installed", out.count("state=installed") == 3,
          "state=installed 出现 %d 次" % out.count("state=installed"))
    return root


def phase_errors(root):
    print("\n[3] 反例：版本约束 / 成环 / Conflicts / 文件归属")
    rc, out = vpm(["install", "appbroken"], root)
    check("版本约束：rc=depends(5)", rc == 5, "rc=%d" % rc)
    check("版本约束：err 文本",
          has(out, "no candidate satisfies libcore >= 9.0") or has(out, "missing dependency: appbroken requires libcore"),
          [l for l in out.splitlines() if "resolve FAILED" in l][:1])
    check("版本约束：库不变", vpm(["list"], root)[1].count("state=installed") == 3, "")

    rc, out = vpm(["install", "nosuchpkg"], root)
    check("不存在的包：rc=unknown(9)", rc == 9, "rc=%d" % rc)

    rc, out = vpm(["install", "cycA"], root)
    check("成环：rc=cycle(8)", rc == 8, "rc=%d" % rc)
    check("成环：err 文本带环序", has(out, "dependency cycle:") and has(out, "cycA") and has(out, "cycB"),
          [l for l in out.splitlines() if "cycle" in l][:1])

    rc, out = vpm(["install", "conflicter"], root)
    check("Conflicts：rc=conflict(7)", rc == 7, "rc=%d" % rc)
    check("Conflicts：err 点名双方", has(out, "conflict:"), [l for l in out.splitlines() if "conflict" in l][:1])
    check("Conflicts：库不变", vpm(["list"], root)[1].count("state=installed") == 3, "")

    rc, out = vpm(["install", "overlap"], root)
    check("文件归属冲突：rc=conflict(7)", rc == 7, "rc=%d" % rc)
    check("文件归属冲突：err 点出 owner",
          has(out, "is owned by installed package 'libcore'"),
          [l for l in out.splitlines() if "file-owner" in l or "owned by" in l][:1])
    # 关键：被拒之后 /bin/core 必须还是 libcore 的原字节（没被覆盖）
    p = os.path.join(root, "bin", "core")
    check("文件归属冲突：原文件未被覆盖",
          open(p, "rb").read() == b"#!/bin/sh\necho core\n", "")


def phase_rollback(root):
    print("\n[4] 事务回滚（装到第 3 个文件时失败）")
    a1 = os.path.join(root, "usr", "share", "badover", "a1.txt")
    a2 = os.path.join(root, "usr", "share", "badover", "a2.txt")
    jour = os.path.join(root, "var", "lib", "vpm", "txn.journal")
    rc, out = vpm(["install", "badover"], root)
    check("badover 失败（非 0）", rc != 0, "rc=%d" % rc)
    check("失败点在后半段（不是 open/verify）",
          has(out, "stage=") and not has(out, "stage=open"), "")
    check("回滚日志", has(out, "rollback="), [l for l in out.splitlines() if "rollback" in l][:1])
    check("a1.txt 已撤销", not os.path.exists(a1), a1)
    check("a2.txt 已撤销", not os.path.exists(a2), a2)
    check("journal 已清", not os.path.exists(jour), jour)
    check("库仍是 3 条", vpm(["list"], root)[1].count("state=installed") == 3, "")


def phase_recover(root):
    print("\n[5] 崩溃恢复（手写未提交 journal + 半成品文件）")
    d = os.path.join(root, "usr", "share", "halfdone")
    os.makedirs(d, exist_ok=True)
    f1 = os.path.join(d, "kept.txt")
    f2 = os.path.join(d, "half.txt")
    write(f1, "should be removed\n")
    write(f2, "partial")
    jour = os.path.join(root, "var", "lib", "vpm", "txn.journal")
    write(jour,
          "TXN 1\n"
          "BEGIN crash-test libhalf\n"
          "MKDIR usr/share/halfdone\n"
          "CREAT usr/share/halfdone/kept.txt\n"
          "CREAT usr/share/halfdone/half.txt\n")
    check("夹具：journal 在", os.path.isfile(jour), "")
    rc, out = vpm(["recover"], root)
    check("recover rc=0", rc == 0, "rc=%d" % rc)
    check("recover 打出 id 与 steps", has(out, "recover rollback id=") and has(out, "steps="),
          [l for l in out.splitlines() if "recover rollback" in l][:1])
    check("kept.txt 已撤", not os.path.exists(f1), "")
    check("half.txt 已撤", not os.path.exists(f2), "")
    check("journal 已删", not os.path.exists(jour), "")
    # 再跑一次必须幂等（没有 journal 就什么都不做）
    rc2, out2 = vpm(["recover"], root)
    check("recover 幂等", rc2 == 0, "rc=%d" % rc2)


def phase_verify_and_remove(root):
    print("\n[6] verify / 反向依赖拒绝 / remove 连带清理")
    rc, out = vpm(["verify"], root)
    check("verify rc=0（未篡改）", rc == 0, "rc=%d" % rc)
    check("verify 数出 6 个文件", has(out, "verify done files=6"), [l for l in out.splitlines() if "verify done" in l][:1])

    p = os.path.join(root, "usr", "share", "libcore", "data.txt")
    write(p, "TAMPERED\n")
    rc, out = vpm(["verify"], root)
    check("verify 抓到篡改（rc=hash 3）", rc == 3, "rc=%d" % rc)
    check("verify 报 MISMATCH", has(out, "verify MISMATCH pkg=libcore"), "")
    # 修回去
    write(p, "core-data-v1\n")
    check("修回后 verify 干净", vpm(["verify"], root)[0] == 0, "")

    rc, out = vpm(["remove", "libcore"], root)
    check("反向依赖拒绝：rc=conflict(7)", rc == 7, "rc=%d" % rc)
    check("反向依赖拒绝：点名 required by", has(out, "required by"), [l for l in out.splitlines() if "required by" in l][:1])
    check("被拒后文件还在", os.path.isfile(os.path.join(root, "bin", "core")), "")

    rc, out = vpm(["remove", "app"], root)
    check("remove app rc=0", rc == 0, "rc=%d" % rc)
    check("app 文件已删", not os.path.exists(os.path.join(root, "bin", "app")), "")
    check("app 目录已清", not os.path.isdir(os.path.join(root, "usr", "share", "app")), "")
    apps = open(os.path.join(root, "etc", "apps.json"), encoding="utf-8").read()
    check("apps.json 里 app 条目已删", '"en":"app"' not in apps, "")
    check("apps.json 里 libgreet 条目还在", '"en":"libgreet"' in apps, "")
    check("库回落到 2 条", vpm(["list"], root)[1].count("state=installed") == 2, "")

    rc, out = vpm(["remove", "app"], root)
    check("重复卸载：rc=notinstalled(13)", rc == 13, "rc=%d" % rc)


def phase_http(tmp, repo):
    print("\n[7] HTTP 源：update + 从远程装齐依赖链")
    serve_root = os.path.join(tmp, "httpdoc")
    os.makedirs(serve_root, exist_ok=True)
    shutil.copytree(os.path.join(repo, "native"), os.path.join(serve_root, "native"),
                    dirs_exist_ok=True)

    s = socket.socket()
    s.bind(("127.0.0.1", 0))
    port = s.getsockname()[1]
    s.close()
    srv = subprocess.Popen([sys.executable, os.path.join(TOOLS, "vpm_serve.py"),
                            "--root", serve_root, "--port", str(port)],
                           stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    try:
        deadline = time.time() + 15
        up = False
        while time.time() < deadline:
            try:
                c = socket.create_connection(("127.0.0.1", port), timeout=0.5)
                c.close()
                up = True
                break
            except OSError:
                time.sleep(0.15)
        if not check("夹具：HTTP 服务器已起", up, "port=%d" % port):
            return

        root = make_root(tmp, "http",
                         "type=native  name=remote  url=http://127.0.0.1:%d/native\n" % port)
        rc, out = vpm(["update"], root)
        check("HTTP update rc=0", rc == 0, "rc=%d" % rc)
        check("HTTP update 走 vp_http",
              has(out, "http get url=http://127.0.0.1:%d/native/Packages" % port) and has(out, "code=200"),
              [l for l in out.splitlines() if "http get" in l][:1])
        check("HTTP update packages=9", has(out, "packages=9"), "")

        rc, out = vpm(["install", "app"], root)
        check("HTTP install rc=0", rc == 0, "rc=%d" % rc)
        check("HTTP install 拉了 3 个包",
              out.count("fetch ok name=") == 3, "fetch 次数=%d" % out.count("fetch ok name="))
        check("HTTP install 顺序正确",
              has(out, "install all ok plan=3") and out.find("install ok name=libcore") < out.find("install ok name=app"), "")
        check("HTTP 装出来的文件内容对",
              open(os.path.join(root, "bin", "greet"), "rb").read() == b"#!/bin/sh\necho greet\n", "")
        check("HTTP 装完 verify 干净", vpm(["verify"], root)[0] == 0, "")
    finally:
        srv.terminate()
        try:
            srv.wait(timeout=5)
        except subprocess.TimeoutExpired:
            srv.kill()


def main():
    print("vpm_host_test: 宿主侧引擎验收（同一份 .c，只换 I/O 后端）")
    if not os.path.isfile(VPM_EXE):
        sys.stderr.write("缺少 %s\n先跑： bash user/vpm/build_vpm.sh --host\n" % VPM_EXE)
        return 2
    tmp = tempfile.mkdtemp(prefix="vpm_ht_")
    try:
        repo = build_repo(tmp)
        print("[0] 夹具仓库：%d 个 .vpm（tools/vpm_build.py + vpm_repo.py）"
              % len([f for f in os.listdir(repo) if f.endswith(".vpm")]))
        phase_selftest()
        root = phase_file_source(tmp, repo)
        phase_errors(root)
        phase_rollback(root)
        phase_recover(root)
        phase_verify_and_remove(root)
        phase_http(tmp, repo)
    finally:
        if VERBOSE:
            print("（夹具保留在 %s）" % tmp)
        else:
            shutil.rmtree(tmp, ignore_errors=True)

    total = PASS + FAIL
    print("\nvpm_host_test: %d/%d PASS" % (PASS, total))
    if FAIL:
        print("失败项： " + ", ".join(FAILED))
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
