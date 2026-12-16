#!/usr/bin/env python3
"""Writes small ISO9660 disc images for testing the disc reader.
usage: make_test_iso.py out.iso [--raw] [--ps1] [--nested] game.elf"""
import struct, sys

S = 2048

def both16(v): return struct.pack('<H', v) + struct.pack('>H', v)
def both32(v): return struct.pack('<I', v) + struct.pack('>I', v)

def record(name: bytes, lba, size, is_dir):
    rec = bytes([0, 0]) + both32(lba) + both32(size) + bytes(7) + bytes([2 if is_dir else 0, 0, 0]) \
          + both16(1) + bytes([len(name)]) + name
    if len(rec) % 2: rec += b'\0'
    return bytes([len(rec)]) + rec[1:]

def build(tree):
    """tree: {name: bytes | dict}. Returns the image bytes."""
    dirs, files = [], []        # dirs: (node, parent); files: (name, data)
    def walk(node, parent):
        entry = {'node': node, 'parent': parent}
        dirs.append(entry)
        for name, v in sorted(node.items()):
            if isinstance(v, dict): walk(v, entry)
    walk(tree, None)
    lba = 20
    def dir_records(entry):
        recs = [(b'\0', entry, True), (b'\1', entry['parent'] or entry, True)]
        for name, v in sorted(entry['node'].items()):
            recs.append((name.encode() + (b'' if isinstance(v, dict) else b';1'), v, isinstance(v, dict)))
        return recs
    for e in dirs:              # directory sizes depend only on names
        used, sectors = 0, 1
        for name, _, _ in dir_records(e):
            n = len(record(name, 0, 0, False))
            if used + n > S: sectors += 1; used = 0
            used += n
        e['lba'], e['size'] = lba, sectors * S
        lba += sectors
    file_pos = {}
    for e in dirs:
        for name, v in sorted(e['node'].items()):
            if not isinstance(v, dict):
                file_pos[id(v)] = lba; lba += max(1, (len(v) + S - 1) // S)
    img = bytearray(lba * S)
    by_node = {id(e['node']): e for e in dirs}
    for e in dirs:
        out, cur = bytearray(), bytearray()
        for name, v, is_dir in dir_records(e):
            if is_dir:
                t = v if isinstance(v, dict) and 'node' in v else by_node[id(v)]
                rec = record(name, t['lba'], t['size'], True)
            else:
                rec = record(name, file_pos[id(v)], len(v), False)
            if len(cur) + len(rec) > S: out += cur.ljust(S, b'\0'); cur = bytearray()
            cur += rec
        out += cur.ljust(S, b'\0')
        img[e['lba'] * S:e['lba'] * S + len(out)] = out
    for e in dirs:
        for name, v in e['node'].items():
            if not isinstance(v, dict):
                p = file_pos[id(v)] * S; img[p:p + len(v)] = v
    root = dirs[0]
    pvd = bytearray(S)
    pvd[0] = 1; pvd[1:6] = b'CD001'; pvd[6] = 1
    pvd[8:40] = b'PLAYSTATION'.ljust(32)
    pvd[40:72] = b'TEST_DISC'.ljust(32)
    pvd[80:88] = both32(lba)
    pvd[120:124] = both16(1); pvd[124:128] = both16(1); pvd[128:132] = both16(S)
    rr = record(b'\0', root['lba'], root['size'], True)
    pvd[156:156 + len(rr)] = rr
    img[16 * S:17 * S] = pvd
    term = bytearray(S); term[0] = 255; term[1:6] = b'CD001'; term[6] = 1
    img[17 * S:18 * S] = term
    return bytes(img)

def to_raw(img):
    out = bytearray()
    sync = b'\x00' + b'\xff' * 10 + b'\x00'
    for i in range(len(img) // S):
        m, s, f = (i + 150) // 4500, (i + 150) // 75 % 60, (i + 150) % 75
        bcd = lambda v: (v // 10) << 4 | v % 10
        sec = sync + bytes([bcd(m), bcd(s), bcd(f), 2]) + bytes(8) + img[i * S:(i + 1) * S] + bytes(280)
        out += sec
    return bytes(out)

if __name__ == '__main__':
    args = [a for a in sys.argv[1:] if not a.startswith('--')]
    flags = set(a for a in sys.argv[1:] if a.startswith('--'))
    out, elf = args[0], open(args[1], 'rb').read()
    filler = {f'FILE{i:03d}.DAT': bytes([i]) * 100 for i in range(80)}   # makes the root span sectors
    if '--ps1' in flags:
        tree = {'SYSTEM.CNF': b'BOOT = cdrom:\\SLUS_000.01;1\r\nTCB = 4\r\n', 'SLUS_000.01': elf}
    elif '--nested' in flags:
        tree = {'SYSTEM.CNF': b'BOOT2 = cdrom0:\\GAME\\MAIN.ELF;1\r\nVER = 1.00\r\nVMODE = PAL\r\n',
                'GAME': {'MAIN.ELF': elf, 'DATA': {'X.BIN': b'x' * 5000}}, **filler}
    else:
        tree = {'SYSTEM.CNF': b'BOOT2 = cdrom0:\\SLUS_999.99;1\r\nVER = 1.00\r\nVMODE = NTSC\r\n',
                'SLUS_999.99': elf, **filler}
    img = build(tree)
    open(out, 'wb').write(to_raw(img) if '--raw' in flags else img)
