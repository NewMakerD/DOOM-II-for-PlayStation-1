"""Convert a PsyQ .CPE file into a PlayStation PS-X EXE (replacement for the DOS-only CPE2X)."""
import struct
import sys


def read_cpe(path):
    data = open(path, "rb").read()
    if data[:4] != b"CPE\x01":
        raise ValueError("not a CPE file")
    pos = 4
    chunks = []
    registers = {}
    while pos < len(data):
        chunk = data[pos]
        pos += 1
        if chunk == 0x00:
            break
        elif chunk == 0x01:
            addr, length = struct.unpack_from("<II", data, pos)
            pos += 8
            chunks.append((addr, data[pos:pos + length]))
            pos += length
        elif chunk == 0x02:
            pos += 4
        elif chunk == 0x03:
            reg, value = struct.unpack_from("<HI", data, pos)
            pos += 6
            registers[reg] = value
        elif chunk == 0x04:
            pos += 4
        elif chunk == 0x05:
            pos += 3
        elif chunk == 0x06:
            pos += 5
        elif chunk == 0x07:
            pos += 4
        elif chunk == 0x08:
            pos += 1
        else:
            raise ValueError(f"unknown CPE chunk 0x{chunk:02x} at {pos - 1}")
    return chunks, registers


def build_exe(chunks, entry, extra_blobs=(), region="North America"):
    blobs = list(chunks) + list(extra_blobs)
    start = min(addr for addr, _ in blobs)
    end = max(addr + len(blob) for addr, blob in blobs)
    size = (end - start + 2047) & ~2047
    image = bytearray(size)
    for addr, blob in blobs:
        offset = addr - start
        image[offset:offset + len(blob)] = blob
    header = bytearray(2048)
    header[0:8] = b"PS-X EXE"
    struct.pack_into("<IIIIIIIIII", header, 0x10,
                     entry, 0, start, size, 0, 0, 0, 0, 0x801FFFF0, 0)
    marker = f"Sony Computer Entertainment Inc. for {region} area".encode()
    header[0x4C:0x4C + len(marker)] = marker
    return bytes(header) + bytes(image), start, size


def main():
    src, dst = sys.argv[1], sys.argv[2]
    chunks, registers = read_cpe(src)
    entry = registers.get(0x90)
    if entry is None:
        raise ValueError("CPE has no entry point register")
    exe, start, size = build_exe(chunks, entry)
    open(dst, "wb").write(exe)
    print(f"{dst}: entry=0x{entry:08x} load=0x{start:08x} size={size}")


if __name__ == "__main__":
    main()
