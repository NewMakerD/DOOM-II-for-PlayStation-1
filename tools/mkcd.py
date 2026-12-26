"""mkcd: build a bootable PlayStation CD image (BIN/CUE, Mode 2 / XA, 2352-byte sectors).

Usage: python mkcd.py <license.dat> <out.bin> FILE [FILE ...]

The image contains the PsyQ license sectors (0-11, empty when no license data is given), an ISO9660 file system with SYSTEM.CNF and the
given files in the root directory (the first file is the boot executable, stored as DOOM.EXE), and
correct EDC/ECC for every Mode 2 Form 1 sector (computed with numpy, many sectors at once).
"""
import struct
import sys
from pathlib import Path

import numpy as np

SECTOR = 2352
DATA = 2048

# --------------------------------------------------------------------------- EDC / ECC tables
ECC_F = np.zeros(256, dtype=np.uint8)
ECC_B = np.zeros(256, dtype=np.uint8)
EDC_LUT = np.zeros(256, dtype=np.uint32)
for i in range(256):
    j = ((i << 1) ^ (0x11D if i & 0x80 else 0)) & 0xFF
    ECC_F[i] = j
    ECC_B[i ^ j] = i
    edc = i
    for _ in range(8):
        edc = (edc >> 1) ^ (0xD8018001 if edc & 1 else 0)
    EDC_LUT[i] = edc


def edc_batch(block):
    """CRC (EDC) of every row of a uint8 array (N, L)."""
    edc = np.zeros(block.shape[0], dtype=np.uint32)
    for k in range(block.shape[1]):
        edc = (edc >> 8) ^ EDC_LUT[(edc ^ block[:, k]) & 0xFF]
    return edc


def ecc_batch(sectors, src_offset, major_count, minor_count, major_mult, minor_inc, dest_offset):
    size = major_count * minor_count
    n = sectors.shape[0]
    for major in range(major_count):
        index = (major >> 1) * major_mult + (major & 1)
        ecc_a = np.zeros(n, dtype=np.uint8)
        ecc_b = np.zeros(n, dtype=np.uint8)
        for _ in range(minor_count):
            temp = sectors[:, src_offset + index]
            index += minor_inc
            if index >= size:
                index -= size
            ecc_a ^= temp
            ecc_b ^= temp
            ecc_a = ECC_F[ecc_a]
        ecc_a = ECC_B[ECC_F[ecc_a] ^ ecc_b]
        sectors[:, dest_offset + major] = ecc_a
        sectors[:, dest_offset + major + major_count] = ecc_a ^ ecc_b


def bcd(value):
    return ((value // 10) << 4) | (value % 10)


def make_sectors(first_lba, payloads, submodes):
    """Mode 2 Form 1 sectors for consecutive LBAs. payloads: list of bytes (<= 2048 each)."""
    n = len(payloads)
    out = np.zeros((n, SECTOR), dtype=np.uint8)
    out[:, 1:11] = 0xFF
    for i in range(n):
        address = first_lba + i + 150
        out[i, 12] = bcd(address // (60 * 75))
        out[i, 13] = bcd((address // 75) % 60)
        out[i, 14] = bcd(address % 75)
        out[i, 15] = 2
        sub = (0, 0, submodes[i], 0)
        out[i, 16:20] = sub
        out[i, 20:24] = sub
        p = payloads[i]
        if p:
            out[i, 24:24 + len(p)] = np.frombuffer(bytes(p), dtype=np.uint8)
    edc = edc_batch(out[:, 0x10:0x818])
    out[:, 0x818:0x81C] = edc.view(np.uint8).reshape(n, 4) if edc.dtype.byteorder in ("<", "=") else \
        edc.astype("<u4").view(np.uint8).reshape(n, 4)
    header = out[:, 12:16].copy()
    out[:, 12:16] = 0                                 # Mode 2: header excluded from ECC
    ecc_batch(out, 0xC, 86, 24, 2, 86, 0x81C)
    ecc_batch(out, 0xC, 52, 43, 86, 88, 0x8C8)
    out[:, 12:16] = header
    return out.tobytes()


# --------------------------------------------------------------------------- ISO9660 helpers
def both16(v):
    return struct.pack("<H", v) + struct.pack(">H", v)


def both32(v):
    return struct.pack("<I", v) + struct.pack(">I", v)


def dir_record(name, lba, size, is_dir):
    name_bytes = name if isinstance(name, bytes) else name.encode("ascii")
    xa = struct.pack(">HHH", 0, 0, 0x8D55 if is_dir else 0x0D55) + b"XA" + b"\x00" * 6
    length = 33 + len(name_bytes)
    if length & 1:
        length += 1
    length += len(xa)
    record = bytearray()
    record.append(length)
    record.append(0)
    record += both32(lba)
    record += both32(size)
    record += bytes((99, 12, 22, 12, 0, 0, 0))
    record.append(2 if is_dir else 0)
    record += bytes((0, 0))
    record += both16(1)
    record.append(len(name_bytes))
    record += name_bytes
    if (33 + len(name_bytes)) & 1:
        record.append(0)
    record += xa
    assert len(record) == length
    return bytes(record)


def pad_str(text, size):
    return text.encode("ascii")[:size].ljust(size, b" ")


def build_image(files, license_bytes, volume_id="DOOM2PSX", out_path=None):
    """files: list of (iso_name, bytes); the first one is booted. Writes to out_path if given."""
    system_cnf = b"BOOT = cdrom:\\" + files[0][0].encode() + b";1\r\nTCB = 4\r\nEVENT = 10\r\nSTACK = 801FFFF0\r\n"
    entries = [("SYSTEM.CNF", system_cnf)] + list(files)
    lba_pvd, lba_term, lba_ptl, lba_ptm, lba_root = 16, 17, 18, 19, 22
    lba = 23
    placed = []
    for name, data in entries:
        nsec = max(1, (len(data) + DATA - 1) // DATA)
        placed.append((name, lba, data, nsec))
        lba += nsec
    total = lba + 150

    root = bytearray()
    root += dir_record(b"\x00", lba_root, DATA, True)
    root += dir_record(b"\x01", lba_root, DATA, True)
    for name, flba, data, nsec in sorted(placed, key=lambda e: e[0]):
        root += dir_record(name + ";1", flba, len(data), False)
    if len(root) > DATA:
        raise ValueError("root directory too large")

    path_l = bytes((1, 0)) + struct.pack("<I", lba_root) + struct.pack("<H", 1) + b"\x00\x00"
    path_m = bytes((1, 0)) + struct.pack(">I", lba_root) + struct.pack(">H", 1) + b"\x00\x00"

    pvd = bytearray(DATA)
    pvd[0] = 1
    pvd[1:6] = b"CD001"
    pvd[6] = 1
    pvd[8:40] = pad_str("PLAYSTATION", 32)
    pvd[40:72] = pad_str(volume_id, 32)
    pvd[80:88] = both32(total)
    pvd[120:124] = both16(1)
    pvd[124:128] = both16(1)
    pvd[128:132] = both16(DATA)
    pvd[132:140] = both32(len(path_l) - 2)
    struct.pack_into("<I", pvd, 140, lba_ptl)
    struct.pack_into(">I", pvd, 148, lba_ptm)
    root_rec = dir_record(b"\x00", lba_root, DATA, True)[:34]
    root_rec = bytes((34,)) + root_rec[1:]
    pvd[156:190] = root_rec
    pvd[190:318] = pad_str(volume_id, 128)
    pvd[318:446] = pad_str("", 128)
    pvd[446:574] = pad_str("DOOM2PSX", 128)
    pvd[574:702] = pad_str("PLAYSTATION", 128)
    for off in (813, 830, 847, 864):
        pvd[off:off + 17] = b"0000000000000000\x00"
    pvd[881] = 1
    pvd[1024:1032] = b"CD-XA001"

    term = bytearray(DATA)
    term[0] = 255
    term[1:6] = b"CD001"
    term[6] = 1

    payloads = []
    submodes = []
    for i in range(16):
        if i < 12 and len(license_bytes) >= (i + 1) * 2336:
            chunk = license_bytes[i * 2336:(i + 1) * 2336]
            payloads.append(chunk[8:8 + DATA])
            submodes.append(chunk[2])
        else:
            payloads.append(b"")            # no license data given: an empty system area
            submodes.append(0x08)
    for data, sm in ((pvd, 0x09), (term, 0x89), (path_l, 0x89), (path_m, 0x89), (b"", 0x08), (b"", 0x08),
                     (root, 0x89)):
        payloads.append(data)
        submodes.append(sm)
    out = open(out_path, "wb") if out_path else None
    image = bytearray() if not out else None

    def emit(first, pl, sm):
        blob = make_sectors(first, pl, sm)
        if out:
            out.write(blob)
        else:
            image.extend(blob)

    emit(0, payloads, submodes)
    for name, flba, data, nsec in placed:
        batch = 512
        for start in range(0, nsec, batch):
            pl = []
            sm = []
            for k in range(start, min(nsec, start + batch)):
                pl.append(data[k * DATA:(k + 1) * DATA])
                sm.append(0x89 if k == nsec - 1 else 0x08)
            emit(flba + start, pl, sm)
    emit(lba, [b""] * 150, [0x08] * 150)
    if out:
        out.close()
        return total
    return bytes(image)


def main():
    license_data = Path(sys.argv[1]).read_bytes()
    out = Path(sys.argv[2])
    files = [(Path(f).name.upper(), Path(f).read_bytes()) for f in sys.argv[3:]]
    files[0] = ("DOOM.EXE", files[0][1])
    total = build_image(files, license_data, out_path=out)
    cue = out.with_suffix(".cue")
    cue.write_text(f'FILE "{out.name}" BINARY\n  TRACK 01 MODE2/2352\n    INDEX 01 00:00:00\n')
    print(f"{out}: {total} sectors; {cue}")


if __name__ == "__main__":
    main()
