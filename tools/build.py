"""Build doom2psx: DOOM2.WAD -> DOOM2.DAT, PsyQ (ccpsx) -> PS-EXE, CD images (BIN/CUE).

Usage:
  python tools/build.py --wad PATH_TO_DOOM2.WAD [--maps 1-32] [--sdk PSYQ_ROOT] [--test N]

--wad     convert the WAD (otherwise the existing build/DOOM2.DAT is used)
--maps    which levels to convert (default 1-32; a partial set is only useful for testing)
--sdk     PsyQ root with bin/include/lib (default: ./sdk). Paths with spaces or non-ASCII characters are
          linked through a junction because the old PsyQ tools cannot handle them.
--test N  build an automated test variant (scripted input + screenshots), not for playing
"""
import argparse
import os
import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools"))

import cpe2exe  # noqa: E402
import mkcd  # noqa: E402

STACK_RESERVE = 48 * 1024


def ascii_sdk_path(sdk):
    text = str(sdk)
    if text.isascii() and " " not in text:
        return sdk
    link = ROOT / "sdk"
    if not link.exists():
        subprocess.run(["cmd", "/c", "mklink", "/J", str(link), str(sdk)], check=True, capture_output=True)
    return link


def run(cmd, cwd, env):
    result = subprocess.run(cmd, cwd=str(cwd), env=env, capture_output=True, text=True, errors="replace")
    output = (result.stdout + result.stderr).strip()
    if output:
        print(output)
    if result.returncode != 0:
        raise SystemExit(f"failed: {' '.join(cmd[:3])} ...")


def bss_end(map_path):
    end = 0
    for line in Path(map_path).read_text(errors="replace").splitlines():
        m = re.match(r"\s*([0-9A-F]{8})\s+([0-9A-F]{8})\s+([0-9A-F]{8})\s+[0-9A-F]{8}\s+bss", line)
        if m:
            end = max(end, int(m.group(2), 16) + 1)
    return end


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--wad")
    parser.add_argument("--maps", default="1-32")
    parser.add_argument("--sdk", default=str(ROOT / "sdk"))
    parser.add_argument("--test", type=int, default=0)
    args = parser.parse_args()

    build = ROOT / "build"
    build.mkdir(exist_ok=True)
    sdk = ascii_sdk_path(Path(args.sdk))
    (build / "PSYQ.INI").write_text(
        "[ccpsx]\n"
        "stdlib=libgs.lib libgte.lib libgpu.lib libspu.lib libsnd.lib libetc.lib libapi.lib libsn.lib "
        "libc.lib libcd.lib libmcrd.lib libcard.lib libmath.lib libpad.lib\n\n"
        f"compiler_path={sdk}\\bin\nassembler_path={sdk}\\bin\nlinker_path={sdk}\\bin\n"
        f"library_path={sdk}\\lib\nc_include_path={sdk}\\include\ncplus_include_path={sdk}\\include\n"
    )
    env = os.environ.copy()
    env.update({
        "PATH": f"{sdk}\\bin;" + env.get("PATH", ""),
        "PSX_PATH": f"{sdk}\\bin",
        "PSYQ_PATH": str(build),
        "LIBRARY_PATH": f"{sdk}\\lib",
        "C_INCLUDE_PATH": f"{sdk}\\include",
        "C_PLUS_INCLUDE_PATH": f"{sdk}\\include",
        "COMPILER_PATH": f"{sdk}\\bin",
    })

    name = f"doomtest{args.test}" if args.test else "doom2psx"
    sources = sorted(p.name for p in (ROOT / "src").glob("*.c"))
    print(f"compiling {len(sources)} files ...")
    cflags = ["-O2", "-fsigned-char"] + ([f"-DTEST={args.test}"] if args.test else [])
    run([f"{sdk}\\bin\\ccpsx.exe"] + cflags + ["-Xo$80010000", "-Xm"] + sources +
        [f"{sdk}\\lib\\2MBYTE.OBJ", f"-o{build}\\{name}.cpe,{build}\\{name}.sym,{build}\\{name}.map"],
        ROOT / "src", env)
    chunks, regs = cpe2exe.read_cpe(build / f"{name}.cpe")
    exe, start, size = cpe2exe.build_exe(chunks, regs[0x90])
    (build / f"{name}.exe").write_bytes(exe)
    heap_start = bss_end(build / f"{name}.map")
    zone_kb = (0x801FFFF0 - STACK_RESERVE - heap_start) // 1024 - 8
    print(f"{build / (name + '.exe')}: {len(exe)} bytes; memory after the program: {zone_kb} KB")
    if not args.test:
        # the ready-made program for tools/make_disc.py (no SDK needed there)
        import hashlib
        import json
        prebuilt = ROOT / "prebuilt"
        prebuilt.mkdir(exist_ok=True)
        (prebuilt / "DOOM.EXE").write_bytes(exe)
        (prebuilt / "DOOM.json").write_text(json.dumps({"zone_kb": zone_kb,
                                                        "sha256": hashlib.sha256(exe).hexdigest()}, indent=2) + "\n")

    dat = build / "DOOM2.DAT"
    if args.wad:
        import convert
        maps = []
        for part in args.maps.split(","):
            if "-" in part:
                a, b = part.split("-")
                maps += list(range(int(a), int(b) + 1))
            else:
                maps.append(int(part))
        conv = convert.Converter(args.wad, ROOT / "src", build / "convcache", zone_kb)
        conv.build_all(dat, maps)
        for r in conv.reports:
            print(r)
    if not dat.exists():
        raise SystemExit("build/DOOM2.DAT is missing: run with --wad <DOOM2.WAD>")

    cd = ROOT / "cd" if not args.test else build
    cd.mkdir(exist_ok=True)
    data = dat.read_bytes()
    images = (("", "LICENSEA.DAT"), ("_eu", "LICENSEE.DAT")) if not args.test else (("", "LICENSEA.DAT"),)
    for suffix, license_name in images:
        license_file = sdk / "cdgen" / "LCNSFILE" / license_name
        out = cd / f"{name}{suffix}.bin"
        total = mkcd.build_image([("DOOM.EXE", exe), ("DOOM2.DAT", data)], license_file.read_bytes(), "DOOM2PSX",
                                 out_path=out)
        (cd / f"{name}{suffix}.cue").write_text(
            f'FILE "{name}{suffix}.bin" BINARY\n  TRACK 01 MODE2/2352\n    INDEX 01 00:00:00\n')
        print(f"{cd / f'{name}{suffix}.cue'}: CD image ({license_name}), {total} sectors")


if __name__ == "__main__":
    main()
