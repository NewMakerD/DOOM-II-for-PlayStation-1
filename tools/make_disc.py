r"""make_disc: build the DOOM II for PlayStation CD images from your own DOOM2.WAD.

No PlayStation SDK is needed: the game program comes ready-made in prebuilt\DOOM.EXE (built from the
sources in src\), and this script converts DOOM2.WAD into the game data (DOOM2.DAT) and writes the
CD images.

Usage:
  python tools/make_disc.py --wad "C:\Games\DOOM2.WAD" [--out out] [--license-dir cd_license]

Writes out\doom2psx.cue/.bin (US license data) and out\doom2psx_eu.cue/.bin (European license data);
the program is the same, the console's BIOS selects 50 or 60 Hz. The first run takes a few minutes;
slow steps are cached in out\cache.

License data: a PlayStation disc starts with Sony's license sectors, which real consoles check. They
are not included. Copy LICENSEA.DAT (America) and LICENSEE.DAT (Europe) from a PsyQ SDK
(cdgen\LCNSFILE) into the cd_license folder. Without them the images get an empty system area:
emulators that skip the BIOS intro (fast boot) start them, real consoles and the BIOS intro may not.

Needs Python 3.8 or newer with numpy, scipy and Pillow (pip install numpy scipy pillow).
"""
import argparse
import hashlib
import json
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools"))

KNOWN_WADS = {
    "25e1459ca71d321525f84628f45ca8cd": "DOOM II v1.9",
}


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--wad", required=True, help="your DOOM2.WAD (DOOM II v1.9)")
    parser.add_argument("--out", default=str(ROOT / "out"), help="output folder (default: out)")
    parser.add_argument("--license-dir", default=str(ROOT / "cd_license"),
                        help="folder with LICENSEA.DAT / LICENSEE.DAT (default: cd_license)")
    parser.add_argument("--exe", default=str(ROOT / "prebuilt" / "DOOM.EXE"),
                        help="game program (default: prebuilt\\DOOM.EXE)")
    args = parser.parse_args()

    missing = []
    for module in ("numpy", "scipy", "PIL"):
        try:
            __import__(module)
        except ImportError:
            missing.append("pillow" if module == "PIL" else module)
    if missing:
        raise SystemExit(f"missing Python packages: {', '.join(missing)}. Install them with: "
                         f"pip install {' '.join(missing)}")

    import convert
    import mkcd

    wad = Path(args.wad)
    if not wad.is_file():
        raise SystemExit(f"{wad}: no such file")
    md5 = hashlib.md5(wad.read_bytes()).hexdigest()
    if md5 in KNOWN_WADS:
        print(f"{wad}: {KNOWN_WADS[md5]}")
    else:
        print(f"{wad}: not the DOOM II v1.9 IWAD (md5 {md5}). It may still convert, but the demos are "
              "recorded for v1.9 and can go out of sync.")

    exe_path = Path(args.exe)
    info_path = exe_path.with_suffix(".json")
    if not exe_path.is_file() or not info_path.is_file():
        raise SystemExit(f"{exe_path} or {info_path} is missing")
    exe = exe_path.read_bytes()
    info = json.loads(info_path.read_text())
    if hashlib.sha256(exe).hexdigest() != info.get("sha256"):
        raise SystemExit(f"{info_path} does not belong to {exe_path} (rebuild with tools/build.py)")
    zone_kb = int(info["zone_kb"])

    out = Path(args.out)
    out.mkdir(parents=True, exist_ok=True)
    dat_path = out / "DOOM2.DAT"
    started = time.time()
    conv = convert.Converter(str(wad), ROOT / "src", out / "cache", zone_kb)
    conv.build_all(dat_path, list(range(1, 33)))
    print(f"game data converted in {time.time() - started:.0f} s")
    data = dat_path.read_bytes()

    license_dir = Path(args.license_dir)
    for suffix, license_name, region in (("", "LICENSEA.DAT", "US"), ("_eu", "LICENSEE.DAT", "European")):
        license_path = license_dir / license_name
        license_bytes = license_path.read_bytes() if license_path.is_file() else b""
        if not license_bytes:
            print(f"note: {license_path} not found, the {region} image has no license sectors")
        bin_path = out / f"doom2psx{suffix}.bin"
        total = mkcd.build_image([("DOOM.EXE", exe), ("DOOM2.DAT", data)], license_bytes, "DOOM2PSX",
                                 out_path=bin_path)
        cue_path = out / f"doom2psx{suffix}.cue"
        cue_path.write_text(f'FILE "{bin_path.name}" BINARY\n  TRACK 01 MODE2/2352\n    INDEX 01 00:00:00\n')
        kind = f"{region} license data" if license_bytes else "no license sectors"
        print(f"{cue_path}: {kind}, {total} sectors")


if __name__ == "__main__":
    main()
