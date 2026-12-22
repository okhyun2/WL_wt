#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
publish_dist.py  [0245]

Copies the .hex artifacts of the current build configuration into
    <project>/Dist/<config>/

Layout assumed by 0245:
    <project>/Build/<build-dir>/     <- cwd while CubeIDE runs this post-build step
    <project>/Dist/<config>/         <- output, created on demand
    <project>/scripts/publish_dist.py

Only *.hex files sitting directly in the build directory are copied.
Nothing else is touched: .bin/.elf/.map/.list stay in the build directory,
and files already in Dist that this build did not produce are reported,
never deleted.

Console output is ASCII only on purpose: the CubeIDE console is cp949 on
Windows, so UTF-8 Korean text comes out mojibake.

Usage (from the build directory):
    python ../../scripts/publish_dist.py App128
    python ../../scripts/publish_dist.py Boot+App128

Options:
    --build-dir DIR   source directory (default: current working directory)
    --dist-root DIR   destination root (default: <project>/Dist)
    --dry-run         print what would be copied, copy nothing
    --quiet           print the summary line only
"""

import argparse
import os
import shutil
import sys


def _fmt(n):
    return "{:,}".format(n)


def main(argv=None):
    ap = argparse.ArgumentParser(add_help=True)
    ap.add_argument("config", help="destination sub-directory name, e.g. App128 or Boot+App128")
    ap.add_argument("--build-dir", default=None, help="source directory (default: cwd)")
    ap.add_argument("--dist-root", default=None, help="destination root (default: <project>/Dist)")
    ap.add_argument("--dry-run", action="store_true")
    ap.add_argument("--quiet", action="store_true")
    args = ap.parse_args(argv)

    script_dir = os.path.dirname(os.path.abspath(__file__))
    project_root = os.path.dirname(script_dir)

    build_dir = os.path.abspath(args.build_dir or os.getcwd())
    dist_root = os.path.abspath(args.dist_root or os.path.join(project_root, "Dist"))
    dest_dir = os.path.join(dist_root, args.config)

    def say(msg):
        if not args.quiet:
            print(msg)

    print("=" * 56)
    print(" Dist publisher   config=" + args.config)
    print("=" * 56)
    print("[SRC ] " + build_dir)
    print("[DST ] " + dest_dir)

    if not os.path.isdir(build_dir):
        print("[ERR ] build directory not found: " + build_dir)
        return 2

    names = []
    for name in sorted(os.listdir(build_dir)):
        if not name.lower().endswith(".hex"):
            continue
        if not os.path.isfile(os.path.join(build_dir, name)):
            continue
        names.append(name)

    if not names:
        print("[ERR ] no .hex file in build directory - was the build completed?")
        return 3

    if not args.dry_run:
        os.makedirs(dest_dir, exist_ok=True)

    total = 0
    for name in names:
        src = os.path.join(build_dir, name)
        dst = os.path.join(dest_dir, name)
        size = os.path.getsize(src)
        total += size
        if args.dry_run:
            say("[DRY ] " + name + "  (" + _fmt(size) + " bytes)")
            continue
        shutil.copy2(src, dst)
        say("[COPY] " + name + "  (" + _fmt(size) + " bytes)")
        if os.path.getsize(dst) != size:
            print("[ERR ] size mismatch after copy: " + dst)
            return 4

    stale = []
    if os.path.isdir(dest_dir):
        for name in sorted(os.listdir(dest_dir)):
            if name.lower().endswith(".hex") and name not in names:
                stale.append(name)
    for name in stale:
        print("[WARN] not produced by this build, left in place: " + name)

    print("[OK  ] " + str(len(names)) + " file(s), " + _fmt(total) + " bytes -> Dist/" + args.config)
    return 0


if __name__ == "__main__":
    sys.exit(main())

