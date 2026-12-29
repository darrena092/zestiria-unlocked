#!/usr/bin/env python3
"""
Make a test save from one of your own saves: same party and story progress, another place.

    tools/mint_save.py info  SAVE...
    tools/mint_save.py mint  BASE OUT --map MAP_IGR_D00 --pos 0 -41.4 6500 [--dir 3.14] [--label TEXT]

Use the result with run_test.sh:  SAVE=OUT ./run_test.sh script.txt

A .to12sav file (718,088 bytes, not compressed):
  0x000  place, short            (text shown in the load list)
  0x080  place, long
  0x100  "Sorey Lv.34\\nPlay Time: 18:06:18"
  0x500  two words the game keeps next to the data
  0x508  the data, 0xAF000 bytes:
           +0x00  version (101), number of sections (27), bytes in use
           +0x0C  SHA-1 checksum, 20 bytes
           +0x20  one row per section: id, offset from 0x508, size, 0
  The checksum (0x00527370 in the game) is SHA-1 over everything after the section rows up to
  "bytes in use" plus a 4-character word, then 100 more rounds of SHA-1 over the previous result plus one
  of eight 3-character words. The words are read from your copy of the game, not kept here.
  Section 0x46D3D6D1 is where the party stands:
           +0x00  map name, e.g. MAP_GNV_D02
           +0x40  x, y, z as floats; +0x4C the direction faced, in radians

Saves are the game's files: keep them out of the repository (test_saves/ is ignored).
"""
import argparse
import hashlib
import os
import struct
import sys

SAVE_SIZE = 718088
DATA = 0x508
DATA_SIZE = 0xAF000
PLACE_SECTION = 0x46D3D6D1
DEFAULT_EXE = os.path.expanduser("~/.local/share/Steam/steamapps/common/Tales of Zestiria/Tales of Zestiria.exe")

# Where the checksum words are in Tales of Zestiria.exe (the one version the patch supports)
FIRST_WORD_VA = 0x00D61028
ROUND_WORDS_VA = 0x00D62034
CHECKSUM_CODE_VA = 0x00527370
CHECKSUM_CODE = bytes.fromhex("558bec81ec80000000")


class Exe:
    def __init__(self, path):
        with open(path, "rb") as f:
            self.d = f.read()
        pe = struct.unpack_from("<I", self.d, 0x3C)[0]
        count = struct.unpack_from("<H", self.d, pe + 6)[0]
        self.base = struct.unpack_from("<I", self.d, pe + 24 + 28)[0]
        row = pe + 24 + struct.unpack_from("<H", self.d, pe + 20)[0]
        self.sections = [struct.unpack_from("<IIII", self.d, row + 40 * i + 8) for i in range(count)]

    def offset(self, va):
        for vsize, rva, rsize, raw in self.sections:
            if self.base + rva <= va < self.base + rva + rsize:
                return raw + va - self.base - rva
        raise ValueError("address 0x%08X is not in the file" % va)

    def text(self, va):
        o = self.offset(va)
        return self.d[o:self.d.index(b"\0", o)]

    def u32(self, va):
        return struct.unpack_from("<I", self.d, self.offset(va))[0]


def checksum_words(exe_path):
    exe = Exe(exe_path)
    o = exe.offset(CHECKSUM_CODE_VA)
    if exe.d[o:o + len(CHECKSUM_CODE)] != CHECKSUM_CODE:
        sys.exit("mint_save: %s is not the game version this was written for" % exe_path)
    return exe.text(FIRST_WORD_VA), [exe.text(exe.u32(ROUND_WORDS_VA + 4 * i)) for i in range(8)]


def sections(save):
    version, count, used = struct.unpack_from("<III", save, DATA)
    rows = [struct.unpack_from("<III", save, DATA + 0x20 + 16 * i) for i in range(count)]
    return version, count, used, rows


def checksum(save, words):
    first, rounds = words
    _, count, used, _ = sections(save)
    digest = hashlib.sha1(bytes(save[DATA + (count + 2) * 16:DATA + used]) + first).digest()
    for i in range(100):
        digest = hashlib.sha1(digest + rounds[i & 7]).digest()
    return digest


def place_offset(save):
    for ident, offset, _ in sections(save)[3]:
        if ident == PLACE_SECTION:
            return DATA + offset
    sys.exit("mint_save: this save has no section 0x%08X" % PLACE_SECTION)


def text_at(save, offset, size=0x80):
    return bytes(save[offset:offset + size]).split(b"\0")[0].decode("utf-8", "replace")


def put_text(save, offset, text, size=0x80):
    raw = text.encode("utf-8")[:size - 1]
    save[offset:offset + size] = raw + bytes(size - len(raw))


def load(path):
    with open(path, "rb") as f:
        save = bytearray(f.read())
    if len(save) != SAVE_SIZE or struct.unpack_from("<I", save, DATA)[0] != 101:
        sys.exit("mint_save: %s does not look like a Tales of Zestiria PC save" % path)
    return save


def info(args):
    words = checksum_words(args.exe)
    for path in args.saves:
        save = load(path)
        place = place_offset(save)
        x, y, z, facing = struct.unpack_from("<4f", save, place + 0x40)
        good = checksum(save, words) == bytes(save[DATA + 0x0C:DATA + 0x20])
        print("%s: %s | %s | map %s at (%.1f, %.1f, %.1f) facing %.3f | checksum %s" % (
            os.path.basename(path), text_at(save, 0x80), text_at(save, 0x100).replace("\n", ", "),
            text_at(save, place, 0x40), x, y, z, facing, "ok" if good else "WRONG"))


def mint(args):
    words = checksum_words(args.exe)
    save = load(args.base)
    if checksum(save, words) != bytes(save[DATA + 0x0C:DATA + 0x20]):
        sys.exit("mint_save: the checksum of %s is already wrong; not using it" % args.base)
    place = place_offset(save)
    if args.map:
        put_text(save, place, args.map, 0x40)
    if args.pos:
        struct.pack_into("<3f", save, place + 0x40, *args.pos)
    if args.dir is not None:
        struct.pack_into("<f", save, place + 0x4C, args.dir)
    label = args.label or "TEST %s" % text_at(save, place, 0x40)
    put_text(save, 0x00, label)
    put_text(save, 0x80, label)
    save[DATA + 0x0C:DATA + 0x20] = checksum(save, words)
    with open(args.out, "wb") as f:
        f.write(save)
    x, y, z, facing = struct.unpack_from("<4f", save, place + 0x40)
    print("mint_save: wrote %s: map %s at (%.1f, %.1f, %.1f) facing %.3f" % (
        args.out, text_at(save, place, 0x40), x, y, z, facing))


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0].strip())
    parser.add_argument("--exe", default=os.environ.get("GAME_EXE", DEFAULT_EXE), help="Tales of Zestiria.exe")
    sub = parser.add_subparsers(dest="command", required=True)
    p = sub.add_parser("info", help="show where a save is and whether its checksum is right")
    p.add_argument("saves", nargs="+")
    p.set_defaults(run=info)
    p = sub.add_parser("mint", help="copy a save to another place")
    p.add_argument("base")
    p.add_argument("out")
    p.add_argument("--map", help="map name, e.g. MAP_IGR_D00")
    p.add_argument("--pos", nargs=3, type=float, metavar=("X", "Y", "Z"))
    p.add_argument("--dir", type=float, help="direction faced, radians")
    p.add_argument("--label", help="text for the load list (default: TEST and the map name)")
    p.set_defaults(run=mint)
    args = parser.parse_args()
    args.run(args)


if __name__ == "__main__":
    main()
