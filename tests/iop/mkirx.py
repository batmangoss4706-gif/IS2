#!/usr/bin/env python3
"""Turns an ELF linked at 0 with --emit-relocs into an IRX module: mkirx.py in.elf out.irx module_name"""
import struct, sys
e = open(sys.argv[1], 'rb').read()
u = lambda f, o: struct.unpack_from('<' + f, e, o)
entry, phoff, shoff = u('3I', 24); shentsize, shnum, shstr = u('3H', 46)
secs = [u('10I', shoff + i * shentsize) for i in range(shnum)]
name = lambda s: e[secs[shstr][4] + s[0]:].split(b'\0')[0].decode()
end = max(s[3] + s[5] for s in secs if s[2] & 2)
img = bytearray((end + 15) & ~15)
for s in secs:
    if s[2] & 2 and s[1] != 8: img[s[3]:s[3] + s[5]] = e[s[4]:s[4] + s[5]]
rels = b''
for s in secs:                                       # SHT_REL for allocated sections
    if s[1] == 9 and secs[s[7]][2] & 2: rels += e[s[4]:s[4] + s[5]]
gp = 0
info = struct.pack('<6IH', 0xFFFFFFFF, entry, gp, len(img), 0, 0, 0x101) + sys.argv[3].encode() + b'\0'
info += b'\0' * (-len(info) % 16)
infoOff = 52 + 2 * 32 + 12; textOff = infoOff + len(info); relOff = textOff + len(img); shOff = relOff + len(rels)
hdr = b'\x7fELF\x01\x01\x01' + b'\0' * 9 + struct.pack('<2H5I6H', 0xFF80, 8, 1, entry, 52, shOff, 1, 52, 32, 2, 40, 2, 0)
ph = struct.pack('<8I', 0x70000080, infoOff, 0, 0, len(info), len(info), 4, 4) + struct.pack('<8I', 1, textOff, 0, 0, len(img), len(img), 7, 16)
sh = bytes(40) + struct.pack('<10I', 0, 9, 0, 0, relOff, len(rels), 0, 0, 4, 8)
open(sys.argv[2], 'wb').write((hdr + ph).ljust(infoOff, b'\0') + info + bytes(img) + rels + sh)
