"""Render, assemble, validate and preview the floor art.

python art/build.py [--theme ID] [--only NAME[,NAME...]] [--jobs N] [--blend] [--draft]
"""
import argparse
import os
import subprocess
import sys
import tempfile
import time

import spec

BLENDER = os.environ.get(
    "NEXUS_BLENDER", "C:/Program Files (x86)/Steam/steamapps/common/Blender/blender.exe")


def script(name):
    return os.path.join(spec.ART, name)


def render(names, jobs, blend):
    """One Blender process per group, at most 'jobs' at once. First failing exit code, or 0."""
    waiting = []
    for group, members in spec.GROUPS.items():
        mine = [n for n in members if n in names]
        if mine:
            cmd = [BLENDER, "-b", "--factory-startup", "--python-exit-code", "1",
                   "--python", script("render.py"), "--",
                   "--theme", spec.THEME, "--only", ",".join(mine)]
            if blend:
                cmd += ["--save-blend", os.path.join(spec.BLEND_DIR, f"{group}.blend")]
            waiting.append((group, cmd))
    running, code = [], 0
    try:
        while running or (waiting and not code):
            while waiting and len(running) < jobs and not code:
                group, cmd = waiting.pop(0)
                log = tempfile.TemporaryFile(mode="w+", encoding="utf-8", errors="replace")
                running.append((group, time.time(), log, subprocess.Popen(
                    cmd, stdout=log, stderr=subprocess.STDOUT)))
            time.sleep(0.1)
            for job in running[:]:
                group, start, log, proc = job
                if proc.poll() is None:
                    continue
                running.remove(job)
                print(f"[build] render {group}: {time.time() - start:.1f} s, "
                      f"exit {proc.returncode}", flush=True)
                if proc.returncode:
                    log.seek(0)
                    print(log.read()[-4000:], file=sys.stderr)
                    code = code or proc.returncode
                log.close()
    finally:
        for _, _, _, proc in running:
            proc.kill()
    return code


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--theme", default="nexus")
    ap.add_argument("--only")
    ap.add_argument("--jobs", type=int, default=3, choices=range(1, 5))
    ap.add_argument("--blend", action="store_true")
    ap.add_argument("--draft", action="store_true")
    args = ap.parse_args()
    try:
        spec.use(args.theme)
        names = spec.select(args.only)
    except ValueError as e:
        print(e, file=sys.stderr)
        return 2
    if args.draft and spec.THEME == "nexus":
        print("--draft: requires a theme other than 'nexus'", file=sys.stderr)
        return 2
    if not os.path.isfile(BLENDER):
        print(f"build: no Blender at {BLENDER}; set NEXUS_BLENDER", file=sys.stderr)
        return 1

    start = time.time()
    code = render(names, args.jobs, args.blend)
    if code:
        return code
    theme_args = ["--theme", spec.THEME]
    assemble_args = [*theme_args, "--only", ",".join(names)]
    if args.draft:
        assemble_args.append("--draft")
    stages = [("assemble", assemble_args)]
    if not args.draft:
        stages.append(("validate", theme_args))
    stages.append(("preview", theme_args))
    for stage, extra in stages:
        t = time.time()
        code = subprocess.run([sys.executable, "-B", script(stage + ".py"), *extra]).returncode
        print(f"[build] {stage}: {time.time() - t:.1f} s, exit {code}", flush=True)
        if code:
            return code
    print(f"[build] {len(names)} strips in {time.time() - start:.1f} s")
    return 0


if __name__ == "__main__":
    sys.exit(main())
