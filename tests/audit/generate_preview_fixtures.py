#!/usr/bin/env python3
"""Generate valid synthetic RGBA PNGs with bounded memory (one row at a time)."""
import pathlib, struct, zlib, binascii, sys
root = pathlib.Path(sys.argv[1]); root.mkdir(parents=True, exist_ok=True)
def chunk(kind, data):
    return struct.pack('>I', len(data)) + kind + data + struct.pack('>I', binascii.crc32(kind + data) & 0xffffffff)
def png(name, w, h):
    comp = zlib.compressobj(6)
    row = b'\x00' + b'\x20\x80\xff\xff' * w
    blocks = [comp.compress(row) for _ in range(h)] + [comp.flush()]
    result = b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', w, h, 8, 6, 0, 0, 0))
    result += chunk(b'IDAT', b''.join(blocks)) + chunk(b'IEND', b'')
    (root/name).write_bytes(result)
png('thumbnail.png', 320, 240)
png('solid4096.png', 4096, 4096)
