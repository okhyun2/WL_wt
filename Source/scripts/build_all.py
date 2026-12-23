#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
build_all.py - IDE 컴파일 구성 5종을 한 번에 빌드한다.

  Bootloader, App128, Boot+App128, App192, Boot+App192

STM32CubeIDE 의 headless build 를 구성별로 순차 실행하고, 각 구성의
로그/아티팩트/플래시 사용량을 모아 표 한 장으로 요약한다.

  python build_all.py                 # 5종 모두 clean build
  python build_all.py --no-clean      # 증분 빌드
  python build_all.py --configs App192 "Boot+App192"
  python build_all.py --dry-run       # 실행할 명령만 출력
  python build_all.py --publish       # 빌드 후 Dist/<config>/ 로 hex 복사

설계 원칙:
  1) 전용 워크스페이스(Source/.build_all_ws)를 쓴다. IDE 가 같은 워크스페이스를
     열고 있으면 .metadata 락이 충돌하므로 절대 섞지 않는다.
     프로젝트는 -import 로 제자리(Source/)에서 가져오므로 빌드 산출물은
     기존과 동일하게 Source/<구성>/ 에 떨어진다.
  2) headless build 는 컴파일 실패에도 exit code 0 을 돌려주는 경우가 있다.
     그래서 종료코드만 믿지 않고 (a) 로그의 error/Build Failed 패턴,
     (b) 아티팩트 존재 + 빌드 시작시각 이후 mtime, 두 가지를 함께 본다.
  3) 콘솔 출력은 ASCII 전용. Windows cp949 콘솔에서 한글이 깨지기 때문.
     (소스 주석/독스트링은 UTF-8 한글 - Python 이 알아서 읽는다.)
"""

import argparse
import glob
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
import time

# ---------------------------------------------------------------------------
# 구성 정의 (표시 이름, artifactName)
# artifactName 은 .cproject 의 configuration artifactName 값과 일치해야 한다.
# ---------------------------------------------------------------------------
CONFIGS = [
    ("Bootloader",  "bootloader"),
    ("App128",      "app128"),
    ("Boot+App128", "bootapp128"),
    ("App192",      "app192"),
    ("Boot+App192", "bootapp192"),
]

# 생산(양산) 구성 묶음.
#   prod   = 양산 이미지 조합. App128 / Boot+App128 은 APP_BUILD_IS_PRODUCTION == TRUE.
#            Bootloader 는 항상 포함(SWD 퓨징 = bootloader + app128).
#   verify = 개발/검증 조합. App192 / Boot+App192 는 production FALSE + NOTICE 로그.
#   all    = 7개 구성 중 Debug/Release 를 뺀 5개 전부.
PRESETS = {
    "all":    [n for n, _ in CONFIGS],
    "prod":   ["Bootloader", "App128", "Boot+App128"],
    "verify": ["App192", "Boot+App192"],
}

PROJECT_NAME = "STM32L073RZT6"      # .project 의 <name>
HEADLESS_APP = "org.eclipse.cdt.managedbuilder.core.headlessbuild"

# 콘솔이 cp949 라도 깨지지 않도록 전부 ASCII
TAG = {"ok": "[ OK ]", "warn": "[WARN]", "fail": "[FAIL]", "skip": "[SKIP]"}


# ---------------------------------------------------------------------------
# 경로/환경
# ---------------------------------------------------------------------------
def project_root():
    """이 스크립트는 <project>/scripts/ 에 있다고 가정."""
    return os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def find_cubeide(explicit=None):
    """stm32cubeide.exe 를 찾는다. 못 찾으면 None."""
    if explicit:
        cand = explicit
        if os.path.isfile(cand):
            return os.path.abspath(cand)
        # 디렉토리를 준 경우
        for rel in ("stm32cubeide.exe", "STM32CubeIDE/stm32cubeide.exe"):
            p = os.path.join(cand, rel)
            if os.path.isfile(p):
                return os.path.abspath(p)
        return None

    env = os.environ.get("STM32CUBEIDE") or os.environ.get("STM32CUBEIDE_HOME")
    if env:
        for rel in ("stm32cubeide.exe", "STM32CubeIDE/stm32cubeide.exe"):
            p = os.path.join(env, rel)
            if os.path.isfile(p):
                return os.path.abspath(p)

    patterns = []
    for drive in ("C:", "D:", "E:"):
        patterns.append(os.path.join(drive + os.sep, "ST", "STM32CubeIDE_*",
                                     "STM32CubeIDE", "stm32cubeide.exe"))
        patterns.append(os.path.join(drive + os.sep, "ST", "STM32CubeIDE_*",
                                     "stm32cubeide.exe"))
        patterns.append(os.path.join(drive + os.sep, "Program Files", "ST",
                                     "STM32CubeIDE_*", "STM32CubeIDE",
                                     "stm32cubeide.exe"))
    hits = []
    for pat in patterns:
        hits.extend(glob.glob(pat))
    if not hits:
        return None
    # 최신 버전 우선
    hits.sort(reverse=True)
    return os.path.abspath(hits[0])


def find_console_launcher(exe):
    """eclipsec.exe / stm32cubeidec.exe 가 있으면 그쪽을 쓴다.

    GUI 런처(stm32cubeide.exe)는 Windows 에서 다이얼로그를 띄우고 블록될 수 있다.
    콘솔 런처는 -consoleLog 출력을 표준출력으로 흘려보내므로 원인 파악도 쉽다.
    """
    if not exe:
        return None
    d = os.path.dirname(exe)
    for name in ("stm32cubeidec.exe", "eclipsec.exe"):
        p = os.path.join(d, name)
        if os.path.isfile(p):
            return p
    return None


def ide_root(exe):
    return os.path.dirname(exe) if exe else None


def find_bundled_jre(exe):
    """CubeIDE 에 번들된 JRE 의 java(w).exe."""
    root = ide_root(exe)
    if not root:
        return None
    pl = os.path.join(root, "plugins")
    for name in ("javaw.exe", "java.exe"):
        hits = sorted(glob.glob(os.path.join(
            pl, "org.eclipse.justj.openjdk.hotspot.jre.full.win32.x86_64_*",
            "jre", "bin", name)), reverse=True)
        if hits:
            return hits[0]
    return None


def find_tool_bins(exe):
    """CubeIDE plugins 안의 arm-none-eabi-gcc / make 디렉터리 (make 모드용)."""
    root = ide_root(exe)
    out = {"gcc": None, "make": None}
    if not root:
        return out
    pl = os.path.join(root, "plugins")
    for pat, key in (
        (os.path.join(pl, "com.st.stm32cube.ide.mcu.externaltools.gnu-tools-for-stm32.*", "tools", "bin"), "gcc"),
        (os.path.join(pl, "com.st.stm32cube.ide.mcu.externaltools.make.*", "tools", "bin"), "make"),
    ):
        hits = sorted(glob.glob(pat), reverse=True)
        if hits:
            out[key] = hits[0]
    return out


def project_in_ws(ws, name):
    """워크스페이스에 프로젝트가 실제로 들어와 있는지."""
    return os.path.isfile(os.path.join(ws, name, ".project"))


def find_ide_workspaces(name):
    """이 프로젝트를 이미 import 해 둔 IDE 워크스페이스를 찾는다."""
    home = os.environ.get("USERPROFILE") or os.path.expanduser("~")
    pats = [os.path.join(home, "STM32CubeIDE", "workspace_*"),
            os.path.join(home, "Documents", "STM32CubeIDE", "workspace_*"),
            os.path.join(home, "workspace_*")]
    out = []
    for pat in pats:
        for w in glob.glob(pat):
            try:
                if project_in_ws(w, name):
                    out.append(os.path.abspath(w))
            except OSError:
                pass
    return sorted(set(out))


def dump_log_tail(path, n=12, prefix="       | "):
    try:
        with open(path, "r", encoding="utf-8", errors="replace") as fh:
            lines = [ln.rstrip("\r\n") for ln in fh]
    except OSError:
        return
    lines = [ln for ln in lines if ln.strip()]
    for ln in lines[-n:]:
        print(prefix + ln[:160])


def dump_ws_log(ws, n=12):
    p = os.path.join(ws, ".metadata", ".log")
    if os.path.isfile(p):
        print("       workspace log: " + p)
        dump_log_tail(p, n)


# ---------------------------------------------------------------------------
# map 파싱 - 플래시 사용량은 map 에서 직접 읽는다(구성별 링커 스크립트가 다름)
# ---------------------------------------------------------------------------
_SEC_RE = re.compile(r"^(\.\S+)\s+0x([0-9a-fA-F]+)\s+0x([0-9a-fA-F]+)")
_LOAD_RE = re.compile(r"load address\s+0x([0-9a-fA-F]+)")
_REG_RE = re.compile(r"^(\S+)\s+0x([0-9a-fA-F]+)\s+0x([0-9a-fA-F]+)")


def parse_map(path):
    """(regions, used_flash) 반환. regions={'FLASH':(origin,len)}, used_flash=바이트."""
    regions = {}
    allocs = []
    in_memcfg = False
    memrows = 0
    try:
        fh = open(path, "r", encoding="utf-8", errors="replace")
    except OSError:
        return None, None
    with fh:
        for ln in fh:
            if ln.startswith("Memory Configuration"):
                in_memcfg = True
                memrows = 0
                continue
            if in_memcfg:
                # CubeIDE map 은 CRLF 라서 헤더 직후 빈 줄이 먼저 온다.
                # 실제 region 행을 하나라도 읽은 뒤의 빈 줄에서만 표를 벗어난다.
                if not ln.strip():
                    if memrows:
                        in_memcfg = False
                    continue
                m = _REG_RE.match(ln)
                if m and m.group(1) != "Name" and not m.group(1).startswith("*"):
                    regions[m.group(1)] = (int(m.group(2), 16), int(m.group(3), 16))
                    memrows += 1
                continue
            m = _SEC_RE.match(ln)
            if not m:
                continue
            name = m.group(1)
            addr = int(m.group(2), 16)
            size = int(m.group(3), 16)
            if size == 0:
                continue
            # NOBITS/디버그 계열은 플래시를 차지하지 않는다.
            # (특히 .bss 는 "load address" 를 갖고 있어 그대로 더하면 과대 계산된다)
            if name.startswith((".bss", ".tbss", ".noinit", ".debug",
                               ".comment", ".note", ".stab", ".ARM.attributes")):
                continue
            lm = _LOAD_RE.search(ln)
            load = int(lm.group(1), 16) if lm else addr
            allocs.append((load, size, name))

    fl = regions.get("FLASH")
    if not fl or not allocs:
        return regions or None, None
    origin, length = fl
    used = 0
    for load, size, _name in allocs:
        if origin <= load < origin + length:
            used = max(used, load + size - origin)
    return regions, used


# ---------------------------------------------------------------------------
# 빌드 실행
# ---------------------------------------------------------------------------
def run_cmd(cmd, log_path, timeout, cwd=None, env=None):
    """명령 실행 + 로그 저장. (rc, seconds, timed_out) 반환."""
    t0 = time.time()
    os.makedirs(os.path.dirname(log_path), exist_ok=True)
    try:
        with open(log_path, "wb") as fh:
            proc = subprocess.run(cmd, stdout=fh, stderr=subprocess.STDOUT,
                                  cwd=cwd, timeout=timeout, env=env)
            rc = proc.returncode
        timed_out = False
    except subprocess.TimeoutExpired:
        rc = -9
        timed_out = True
    except OSError as exc:
        with open(log_path, "a", encoding="utf-8") as fh:
            fh.write("\n[build_all] OSError: %s\n" % exc)
        rc = -1
        timed_out = False
    return rc, time.time() - t0, timed_out


ERR_PATTERNS = [
    re.compile(r"\berror:", re.IGNORECASE),
    re.compile(r"Build Failed", re.IGNORECASE),
    re.compile(r"make(?:\[\d+\])?: \*\*\*"),
    re.compile(r"undefined reference"),
    re.compile(r"fatal error:"),
    re.compile(r"Project .* not found", re.IGNORECASE),
]


def scan_log(log_path):
    """(error_lines, has_publish, has_crc) 반환."""
    errs = []
    pub = crc = False
    try:
        with open(log_path, "r", encoding="utf-8", errors="replace") as fh:
            for ln in fh:
                s = ln.rstrip("\n")
                if "[COPY]" in s or "[OK  ] " in s:
                    pub = True
                if "[CRC" in s or "CRC32" in s:
                    crc = True
                for pat in ERR_PATTERNS:
                    if pat.search(s):
                        errs.append(s.strip())
                        break
    except OSError:
        pass
    return errs, pub, crc


def collect_artifacts(build_dir, since):
    """빌드 디렉토리의 elf/hex/bin/map 수집. since 이후 생성/갱신된 것만 is_fresh=True."""
    out = {}
    for ext in ("elf", "hex", "bin", "map"):
        best = None
        for p in glob.glob(os.path.join(build_dir, "*." + ext)):
            m = os.path.getmtime(p)
            if best is None or m > best[1]:
                best = (p, m)
        if best:
            out[ext] = {
                "path": best[0],
                "size": os.path.getsize(best[0]),
                "mtime": best[1],
                "fresh": best[1] >= since - 1.0,
            }
    return out


def md5_of(path):
    h = hashlib.md5()
    try:
        with open(path, "rb") as fh:
            for chunk in iter(lambda: fh.read(1 << 16), b""):
                h.update(chunk)
    except OSError:
        return None
    return h.hexdigest()


# ---------------------------------------------------------------------------
# 공용 요약 출력
# ---------------------------------------------------------------------------
def summarize(results, total, run_dir, log_dir, mode, args):
    print("")
    print("=" * 78)
    print(" SUMMARY  (%s mode)" % mode)
    print("=" * 78)
    print(" %-14s %-6s %8s %10s %10s %7s  %s"
          % ("CONFIG", "STATE", "TIME", "FLASH", "SLOT", "USE", "HEX"))
    print(" " + "-" * 76)
    for r in results:
        used = format(r["flash_used"], ",") if r["flash_used"] else "-"
        if used != "-" and r.get("stale"):
            used += "*"
        tot = format(r["flash_total"], ",") if r["flash_total"] else "-"
        pct = ("%4.1f%%" % r["flash_pct"]) if r["flash_pct"] is not None else "-"
        hexs = "yes" if "hex" in r["artifacts"] else "NO"
        print(" %-14s %-6s %7.1fs %10s %10s %7s  %s"
              % (r["name"], r["status"], r["seconds"], used, tot, pct, hexs))
    if any(r.get("stale") for r in results):
        print(" * stale - value comes from a map left by an EARLIER build")

    ok = sum(1 for r in results if r["status"] == "OK")
    warn = sum(1 for r in results if r["status"] == "WARN")
    fail = sum(1 for r in results if r["status"] == "FAIL")
    skip = sum(1 for r in results if r["status"] == "SKIP")
    print("=" * 78)
    print(" RESULT  %d OK / %d WARN / %d FAIL / %d SKIP   total %.1fs"
          % (ok, warn, fail, skip, total))
    for r in results:
        if r["status"] != "OK" and r.get("reason"):
            print("   %-14s %s" % (r["name"], r["reason"]))
            for e in r["error_lines"][:3]:
                print("       " + e[:110])
            if r["status"] == "FAIL":
                print("       log: " + r["log"])
                dump_log_tail(r["log"], args.tail)
    print(" LOG     " + log_dir)

    try:
        os.makedirs(run_dir, exist_ok=True)
        with open(os.path.join(run_dir, "summary.json"), "w", encoding="utf-8") as fh:
            json.dump({"mode": mode, "ok": ok, "warn": warn, "fail": fail,
                       "skip": skip, "total_seconds": round(total, 1),
                       "configs": results}, fh, indent=2, ensure_ascii=False)
        with open(os.path.join(run_dir, "summary.txt"), "w", encoding="utf-8") as fh:
            for r in results:
                fh.write("%-14s %-5s %7.1fs  %s/%s B  %s\n"
                         % (r["name"], r["status"], r["seconds"],
                            r["flash_used"], r["flash_total"], r.get("hex_md5") or "-"))
    except OSError as exc:
        print("[WARN] summary write failed: %s" % exc)
    return 0 if fail == 0 else 1


# ---------------------------------------------------------------------------
# make 모드 - JVM 을 쓰지 않고 생성된 makefile 을 직접 돌린다
# ---------------------------------------------------------------------------
def run_make_mode(exe, args, wanted, root, run_dir, log_dir, clean=True):
    bins = find_tool_bins(exe)
    print(" [GCC ] " + str(bins["gcc"]))
    print(" [MAKE] " + str(bins["make"]))
    if not bins["gcc"] or not bins["make"]:
        print("[ERR ] toolchain not found under the CubeIDE install.")
        print("       expected: <IDE>\\plugins\\com.st.stm32cube.ide.mcu.externaltools."
              "gnu-tools-for-stm32.*\\tools\\bin")
        print("       pass --cubeide <C:\\ST\\STM32CubeIDE_x.y.z\\STM32CubeIDE>")
        return 3

    env = dict(os.environ)
    env["PATH"] = bins["gcc"] + os.pathsep + bins["make"] + os.pathsep + env.get("PATH", "")
    jobs = args.jobs if args.jobs > 0 else (os.cpu_count() or 4)
    make_exe = os.path.join(bins["make"], "make.exe")
    if not os.path.isfile(make_exe):
        make_exe = "make"

    os.makedirs(log_dir, exist_ok=True)
    results = []
    t_all = time.time()

    for idx, (name, _art) in enumerate(wanted, 1):
        safe = name.replace("+", "_")
        bdir = os.path.join(root, name)
        log_path = os.path.join(log_dir, "%02d-%s.make.log" % (idx, safe))
        label = " [%d/%d] %-14s" % (idx, len(wanted), name)
        print(label + " building ...", end="")
        sys.stdout.flush()

        if not os.path.isfile(os.path.join(bdir, "makefile")):
            print("\r" + label + " %s  no makefile in %s"
                  % (TAG["skip"], bdir))
            print("       make mode needs <config>/makefile, which only the IDE "
                  "generates.")
            print("       if this config was never built here, build it once in "
                  "the IDE (or fix the JVM and use --mode ide).")
            results.append({"name": name, "status": "SKIP", "reason": "no makefile",
                            "seconds": 0.0, "flash_used": None, "flash_total": None,
                            "flash_pct": None, "error_lines": [], "log": log_path,
                            "artifacts": {}, "stale": True})
            continue

        if clean and os.path.isfile(os.path.join(bdir, "makefile")):
            clog = os.path.join(log_dir, "%02d-%s.clean.log" % (idx, safe))
            cstart = time.time()
            crc, csecs, cto = run_cmd([make_exe, "clean"], clog, 180,
                                      cwd=bdir, env=env)
            if crc != 0:
                cerrs, _a, _b = scan_log(clog)
                print("\r" + label + " %s  make clean rc=%d"
                      % (TAG["warn"], crc))
                for e in cerrs[:3]:
                    print("       " + e[:110])

        start = time.time()
        rc, secs, to = run_cmd([make_exe, "-j", str(jobs), "all"], log_path,
                               args.timeout, cwd=bdir, env=env)
        errs, _pub, _crc = scan_log(log_path)
        arts = collect_artifacts(bdir, start)
        elf = arts.get("elf")
        hexf = arts.get("hex")
        mapf = arts.get("map")

        if to:
            status, reason = "FAIL", "timeout %ds" % args.timeout
        elif rc != 0:
            status, reason = "FAIL", "make rc=%d" % rc
        elif errs:
            status, reason = "FAIL", "%d error line(s)" % len(errs)
        elif not elf:
            status, reason = "FAIL", "no .elf produced"
        elif not hexf:
            status, reason = "WARN", "elf ok, .hex missing (post-build failed?)"
        else:
            status, reason = "OK", ""
            if not elf["fresh"]:
                reason = "up-to-date, not relinked"

        regions, used = parse_map(mapf["path"]) if mapf else (None, None)
        fl_total = regions.get("FLASH", (0, 0))[1] if regions else None
        pct = (used * 100.0 / fl_total) if (used and fl_total) else None

        results.append({
            "name": name, "status": status, "reason": reason,
            "seconds": round(secs, 1), "rc": rc,
            "flash_used": used, "flash_total": fl_total,
            "flash_pct": round(pct, 1) if pct is not None else None,
            "error_lines": errs[:10], "log": log_path,
            "artifacts": {k: {"size": v["size"], "fresh": v["fresh"]}
                          for k, v in arts.items()},
            "hex_md5": md5_of(hexf["path"]) if hexf else None,
            "stale": not all(v["fresh"] for v in arts.values()) if arts else True,
        })

        if args.publish and hexf and status != "FAIL":
            script = os.path.join(root, "scripts", "publish_dist.py")
            if os.path.isfile(script):
                prc, _s, _t = run_cmd(
                    [sys.executable, script, name, "--build-dir", bdir,
                     "--dist-root", os.path.join(root, "Dist"), "--quiet"],
                    os.path.join(log_dir, "%02d-%s.publish.log" % (idx, safe)), 120)
                results[-1]["publish_rc"] = prc

        flash = "flash n/a"
        if used and fl_total:
            flash = "flash %s/%s B (%4.1f%%)" % (format(used, ","),
                                                 format(fl_total, ","), pct)
        print("\r" + label + " %s  %6.1fs  %-34s %s"
              % (TAG[status.lower()], secs, flash,
                 "" if not reason else "// " + reason))
        sys.stdout.flush()

        if status == "FAIL" and args.stop_on_error:
            print("       --stop-on-error: aborting")
            break

    return summarize(results, time.time() - t_all, run_dir, log_dir,
                     "make", args)


# ---------------------------------------------------------------------------
# diagnose
# ---------------------------------------------------------------------------
def run_diagnose(exe, ws, root, log_dir, args):
    os.makedirs(log_dir, exist_ok=True)
    print("[DIAG] python      : " + sys.version.split()[0])
    print("[DIAG] launcher    : " + str(exe))
    print("[DIAG] workspace   : " + ws)
    print("[DIAG] project root: " + root)
    print("[DIAG] project     : " + PROJECT_NAME)
    print("[DIAG] ws exists   : " + ("yes" if os.path.isdir(ws) else "no"))
    print("[DIAG] project in ws: " + ("yes" if project_in_ws(ws, PROJECT_NAME) else "no"))
    for a in find_ide_workspaces(PROJECT_NAME):
        print("[DIAG] IDE workspace has project: " + a)
    print("")
    if not exe:
        print("[DIAG] no launcher - pass --cubeide")
        return 3

    print("[DIAG] import, timeout %ds ..." % args.import_timeout)
    log = os.path.join(log_dir, "diagnose-import.log")
    cmd = [exe, "-nosplash", "-consoleLog", "-application", HEADLESS_APP,
           "-data", ws, "-import", root]
    rc, secs, to = run_cmd(cmd, log, args.import_timeout)
    print("[DIAG] rc=%d  %.1fs  timed_out=%s" % (rc, secs, to))
    print("[DIAG] project in ws now: " + ("yes" if project_in_ws(ws, PROJECT_NAME) else "no"))
    print("")
    print("[DIAG] launcher output (tail):")
    dump_log_tail(log, 30)
    print("[DIAG] workspace log (tail):")
    dump_ws_log(ws, 30)
    print("")
    print("[DIAG] log dir: " + log_dir)
    return 0


# ---------------------------------------------------------------------------
# 본체
# ---------------------------------------------------------------------------
def main(argv=None):
    ap = argparse.ArgumentParser(
        description="Build every STM32CubeIDE configuration in one go.")
    ap.add_argument("--configs", nargs="+", default=None,
                    metavar="NAME",
                    help='build only these, e.g. --configs App192 "Boot+App192"')
    ap.add_argument("--preset", choices=sorted(PRESETS), default="all",
                    help="all (default) | prod | verify")
    ap.add_argument("--import-timeout", type=int, default=900,
                    help="timeout for the one-time -import step (default 900s)")
    ap.add_argument("--force", action="store_true",
                    help="run the builds even if the project is not in the workspace")
    ap.add_argument("--diagnose", action="store_true",
                    help="check the environment and the import step only, then exit")
    ap.add_argument("--tail", type=int, default=12,
                    help="log lines to print for a failed configuration (default 12)")
    ap.add_argument("--mode", choices=("make", "ide"), default="make",
                    help="make (default) = drive the generated makefiles with "
                         "the bundled toolchain, no JVM at all; "
                         "ide = headless build via stm32cubeidec.exe (needs a "
                         "working JVM - fails with 'Java was started but "
                         "returned exit code=1' on this machine)")
    ap.add_argument("--ide", dest="mode", action="store_const", const="ide",
                    default=argparse.SUPPRESS,
                    help="shorthand for --mode ide")
    ap.add_argument("--vm", default="auto", metavar="auto|off|PATH",
                    help="pass -vm to the launcher: auto (default) picks the "
                         "bundled JRE, off disables it, PATH forces one")
    ap.add_argument("--jobs", type=int, default=0,
                    help="make -j level for --mode make (0 = CPU count)")
    ap.add_argument("--prod", dest="preset", action="store_const", const="prod",
                    default=argparse.SUPPRESS,
                    help="shorthand for --preset prod")
    ap.add_argument("--cubeide", default=None, help="path to stm32cubeide.exe")
    ap.add_argument("--workspace", default=None,
                    help="headless workspace (default: <project>/.build_all_ws)")
    ap.add_argument("--no-clean", action="store_true", help="incremental build")
    ap.add_argument("--reimport", action="store_true",
                    help="force -import before building")
    ap.add_argument("--stop-on-error", action="store_true",
                    help="stop at the first failing configuration")
    ap.add_argument("--timeout", type=int, default=1800,
                    help="per-configuration timeout in seconds (default 1800)")
    ap.add_argument("--publish", action="store_true",
                    help="copy .hex into Dist/<config>/ after each build")
    ap.add_argument("--dry-run", action="store_true", help="print commands only")
    ap.add_argument("--quiet", action="store_true", help="summary only")
    if argv is None:
        argv = sys.argv[1:]
    else:
        argv = list(argv)
    if argv and argv[0].lower() in PRESETS:
        argv = ["--preset", argv[0].lower()] + argv[1:]

    args = ap.parse_args(argv)

    root = project_root()
    build_root = os.path.join(root, "Dist", "_build_all")
    stamp = time.strftime("%Y%m%d-%H%M%S")
    run_dir = os.path.join(build_root, stamp)
    log_dir = os.path.join(run_dir, "log")
    ws = os.path.abspath(args.workspace or os.path.join(root, ".build_all_ws"))

    # ---- 구성 선택 -----------------------------------------------------
    wanted = [(n, a) for n, a in CONFIGS if n in PRESETS[args.preset]]
    if args.configs:
        index = {}
        for name, art in CONFIGS:
            index[name.lower()] = (name, art)
            index[art.lower()] = (name, art)
        picked = []
        for raw in args.configs:
            key = raw.strip().lower()
            if key not in index:
                print("[ERR ] unknown configuration: %s" % raw)
                print("       available: " + ", ".join(n for n, _ in CONFIGS))
                return 2
            if index[key] not in picked:
                picked.append(index[key])
        wanted = picked

    # ---- cubeide 실행 파일 ---------------------------------------------
    cubeide = find_cubeide(args.cubeide)
    if cubeide is None and not args.dry_run:
        print("[ERR ] stm32cubeide.exe not found.")
        print("       pass --cubeide <path> or set STM32CUBEIDE=<dir>")
        print("       expected e.g. C:\\ST\\STM32CubeIDE_2.1.1\\STM32CubeIDE\\stm32cubeide.exe")
        return 3

    cubeide = find_console_launcher(cubeide) or cubeide

    def vm_args():
        if args.vm == "off":
            return []
        target = args.vm if args.vm not in ("auto", "") else find_bundled_jre(cubeide)
        if not target:
            return []
        return ["-vm", target]

    def cfg_cmd(name, clean):
        verb = "-cleanBuild" if clean else "-build"
        return ([cubeide, "-nosplash"] + vm_args() +
                ["-application", HEADLESS_APP,
                 "-data", ws, verb, "%s/%s" % (PROJECT_NAME, name)])

    def import_cmd():
        return ([cubeide, "-nosplash"] + vm_args() +
                ["-application", HEADLESS_APP, "-data", ws, "-import", root])

    clean = not args.no_clean

    print("=" * 78)
    print(" BUILD ALL   project=%s" % PROJECT_NAME)
    print("=" * 78)
    print(" [ROOT] " + root)
    if args.mode == "ide":
        print(" [WS  ] " + ws)
    print(" [IDE ] " + (cubeide or "(dry-run)") + "   (toolchain root)")
    print(" [MODE] %s, preset=%s, backend=%s, %d configuration(s), timeout %ds"
          % ("clean" if clean else "incremental", args.preset, args.mode,
             len(wanted), args.timeout))
    print(" [LOG ] " + log_dir)
    print("")

    if args.mode == "make":
        if args.dry_run:
            bins = find_tool_bins(cubeide)
            print("[DRY ] mode=make  gcc=%s  make=%s"
                  % (bins["gcc"], bins["make"]))
            for name, _a in wanted:
                print("[DRY ] cd %s && make -j %d all"
                      % (os.path.join(root, name), args.jobs or (os.cpu_count() or 4)))
            print("")
            print("[DRY ] no build executed.")
            return 0
        return run_make_mode(cubeide, args, wanted, root, run_dir, log_dir, clean)

    if args.mode == "ide":
        print("[NOTE] --mode ide needs a working JVM. If the launcher reports")
        print("       'Java was started but returned exit code=1', use the default")
        print("       make mode instead:  build_all.bat prod")
        print("")

    if args.diagnose:
        return run_diagnose(cubeide, ws, root, log_dir, args)

    if args.dry_run:
        marker = os.path.join(ws, ".imported_stamp")
        if args.reimport or not os.path.isfile(marker):
            print("[DRY ] " + " ".join('"%s"' % p if " " in p else p
                                       for p in import_cmd()))
        for name, _art in wanted:
            print("[DRY ] " + " ".join('"%s"' % p if " " in p else p
                                       for p in cfg_cmd(name, clean)))
        print("")
        print("[DRY ] no build executed.")
        return 0

    os.makedirs(log_dir, exist_ok=True)

    # ---- 1회 import ----------------------------------------------------
    marker = os.path.join(ws, ".imported_stamp")
    need_import = (args.reimport
                   or not os.path.isfile(marker)
                   or not project_in_ws(ws, PROJECT_NAME))
    if need_import:
        print("[STEP] import project into headless workspace ...")
        import_log = os.path.join(log_dir, "00-import.log")
        rc, secs, to = run_cmd(import_cmd(), import_log, args.import_timeout)
        if to:
            print("%s import timed out after %.1fs (--import-timeout %d)"
                  % (TAG["warn"], secs, args.import_timeout))
        else:
            print("%s import rc=%d (%.1fs)"
                  % (TAG["ok"] if rc == 0 else TAG["warn"], rc, secs))

        if not project_in_ws(ws, PROJECT_NAME):
            print("%s project '%s' is NOT in the workspace: %s"
                  % (TAG["fail"], PROJECT_NAME, ws))
            print("       launcher output (tail):")
            dump_log_tail(import_log, args.tail)
            dump_ws_log(ws, args.tail)
            alts = find_ide_workspaces(PROJECT_NAME)
            for a in alts:
                print("       IDE workspace already holding this project: " + a)
            if alts:
                print("       retry with: --workspace \"%s\"   (close the IDE first)" % alts[0])
            print("       or run: build_all.bat --diagnose")
            if not args.force:
                print("[ABORT] the builds below would be silent no-ops.")
                print("        use --force to run them anyway.")
                return 4
            print("%s --force: continuing anyway" % TAG["warn"])
        else:
            try:
                os.makedirs(ws, exist_ok=True)
                with open(marker, "w", encoding="utf-8") as fh:
                    fh.write(stamp + "\n")
            except OSError:
                pass
        print("")

    # ---- 구성별 빌드 ---------------------------------------------------
    results = []
    total_t0 = time.time()

    for idx, (name, art) in enumerate(wanted, 1):
        safe = name.replace("+", "_")
        log_path = os.path.join(log_dir, "%02d-%s.log" % (idx, safe))
        build_dir = os.path.join(root, name)
        label = " [%d/%d] %-14s" % (idx, len(wanted), name)
        print(label + " building ...", end="")
        sys.stdout.flush()

        start = time.time()
        rc, secs, timed_out = run_cmd(cfg_cmd(name, clean), log_path, args.timeout)
        errs, pub, crc = scan_log(log_path)
        arts = collect_artifacts(build_dir, start)

        elf = arts.get("elf")
        hexf = arts.get("hex")
        mapf = arts.get("map")

        # 판정: elf 신선도 + 로그 오류 + hex 유무
        if timed_out:
            status = "FAIL"
            reason = "timeout %ds" % args.timeout
        elif errs:
            status = "FAIL"
            reason = "%d error line(s)" % len(errs)
        elif not elf or not elf["fresh"]:
            status = "FAIL"
            reason = "build produced no .elf (rc=%d) - did it run?" % rc
        elif not hexf or not hexf["fresh"]:
            status = "WARN"
            reason = "elf ok, .hex missing (post-build failed?)"
        elif rc != 0:
            status = "WARN"
            reason = "artifacts ok but rc=%d" % rc
        else:
            status = "OK"
            reason = ""

        regions, used = parse_map(mapf["path"]) if mapf else (None, None)
        fl_total = regions.get("FLASH", (0, 0))[1] if regions else None
        pct = (used * 100.0 / fl_total) if (used and fl_total) else None

        row = {
            "name": name,
            "artifact": art,
            "status": status,
            "reason": reason,
            "seconds": round(secs, 1),
            "rc": rc,
            "flash_used": used,
            "flash_total": fl_total,
            "flash_pct": round(pct, 1) if pct is not None else None,
            "error_lines": errs[:10],
            "postbuild_publish": pub,
            "postbuild_crc": crc,
            "artifacts": {k: {"size": v["size"], "fresh": v["fresh"]}
                          for k, v in arts.items()},
            "hex_md5": md5_of(hexf["path"]) if hexf else None,
            "log": log_path,
            "stale": not all(v["fresh"] for v in arts.values()) if arts else True,
        }

        # ---- Dist 발행 --------------------------------------------------
        if args.publish and hexf and status != "FAIL":
            script = os.path.join(root, "scripts", "publish_dist.py")
            if os.path.isfile(script):
                prc, _ps, _pto = run_cmd(
                    [sys.executable, script, name,
                     "--build-dir", build_dir,
                     "--dist-root", os.path.join(root, "Dist"),
                     "--quiet"],
                    os.path.join(log_dir, "%02d-%s.publish.log" % (idx, safe)), 120)
                row["publish_rc"] = prc

        results.append(row)

        # 한 줄 요약
        flash = ""
        if used and fl_total:
            flash = "flash %s/%s B (%4.1f%%)" % (format(used, ","),
                                                 format(fl_total, ","), pct)
        elif used:
            flash = "flash %s B" % format(used, ",")
        else:
            flash = "flash n/a"
        print("\r" + label + " %s  %6.1fs  %-34s %s"
              % (TAG[status.lower()], secs, flash,
                 "" if not reason else "// " + reason))
        sys.stdout.flush()

        if status == "FAIL" and args.stop_on_error:
            print("       --stop-on-error: aborting")
            break

    total = time.time() - total_t0

    # ---- 최종 표 -------------------------------------------------------
    print("")
    print("=" * 78)
    print(" SUMMARY")
    print("=" * 78)
    print(" %-14s %-6s %8s %10s %10s %7s  %s"
          % ("CONFIG", "STATE", "TIME", "FLASH", "SLOT", "USE", "HEX"))
    print(" " + "-" * 76)
    for r in results:
        used = format(r["flash_used"], ",") if r["flash_used"] else "-"
        if used != "-" and r.get("stale"):
            used += "*"
        tot = format(r["flash_total"], ",") if r["flash_total"] else "-"
        pct = ("%4.1f%%" % r["flash_pct"]) if r["flash_pct"] is not None else "-"
        hexs = "yes" if "hex" in r["artifacts"] else "NO"
        print(" %-14s %-6s %7.1fs %10s %10s %7s  %s"
              % (r["name"], r["status"], r["seconds"], used, tot, pct, hexs))

    ok = sum(1 for r in results if r["status"] == "OK")
    warn = sum(1 for r in results if r["status"] == "WARN")
    fail = sum(1 for r in results if r["status"] == "FAIL")
    print("=" * 78)
    if any(r.get("stale") for r in results):
        print(" * stale - the value comes from a map left by an EARLIER build")
    print(" RESULT  %d OK / %d WARN / %d FAIL   total %.1fs" % (ok, warn, fail, total))
    for r in results:
        if r["status"] != "OK" and r["reason"]:
            print("   %-14s %s" % (r["name"], r["reason"]))
            for e in r["error_lines"][:3]:
                print("       " + e[:110])
            if r["status"] == "FAIL":
                print("       log: " + r["log"])
                dump_log_tail(r["log"], args.tail)
    print(" LOG     " + log_dir)

    # ---- 산출물 --------------------------------------------------------
    summary = {
        "stamp": stamp,
        "project": PROJECT_NAME,
        "mode": "clean" if clean else "incremental",
        "total_seconds": round(total, 1),
        "ok": ok, "warn": warn, "fail": fail,
        "configs": results,
    }
    try:
        os.makedirs(run_dir, exist_ok=True)
        with open(os.path.join(run_dir, "summary.json"), "w", encoding="utf-8") as fh:
            json.dump(summary, fh, indent=2, ensure_ascii=False)
        with open(os.path.join(run_dir, "summary.txt"), "w", encoding="utf-8") as fh:
            for r in results:
                fh.write("%-14s %-5s %7.1fs  %s/%s B  %s\n"
                         % (r["name"], r["status"], r["seconds"],
                            r["flash_used"], r["flash_total"],
                            r["hex_md5"] or "-"))
    except OSError as exc:
        print("[WARN] summary write failed: %s" % exc)

    return 0 if fail == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
