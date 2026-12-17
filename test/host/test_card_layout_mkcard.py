"""The MBR card_layout.c writes must be byte-equal to what tools/mkcard.py writes for the same entry.

mkcard.py lays out a 16 GiB partition 1 plus an archival partition 2; the firmware's default profile is 4 GiB
and leaves the rest unused (design D3). So the comparison builds mkcard's MBR from mkcard's own entry writer
(_put_entry, status 0, CHS zero) with the C plan's values, and checks mkcard's constants that the plan shares.

Usage: test_card_layout_mkcard.py <test_card_layout binary> <repo root>
"""
import subprocess
import sys

binary, root = sys.argv[1], sys.argv[2]
sys.dont_write_bytecode = True  # no __pycache__ in tools/
sys.path.insert(0, root + "/tools")
import mkcard  # noqa: E402

CARDS = [131072, 3906250, 15523840, 62333952, 33556480 + 1000000]
fail = 0

assert mkcard.PART1_START == 2048, "mkcard moved partition 1"
assert mkcard.SECTOR_SIZE == 512
assert mkcard.TYPE_FAT32_LBA == 0x0C

for sectors in CARDS:
    out = subprocess.run([binary, "--mbr", "0", str(sectors)], capture_output=True, text=True, check=True)
    head, hexmbr = out.stdout.split("\n")[:2]
    ptype, lba, count = (int(x) for x in head.split())
    got = bytes.fromhex(hexmbr)
    want = bytearray(mkcard.SECTOR_SIZE)
    mkcard._put_entry(want, 0, mkcard.TYPE_FAT32_LBA, mkcard.PART1_START, count)
    want[510] = mkcard.MBR_SIGNATURE >> 8
    want[511] = mkcard.MBR_SIGNATURE & 0xFF
    entries, sig = mkcard.decode_mbr(got)
    ok = (got == bytes(want) and ptype == 0x0C and lba == 2048 and sig == 0x55AA
          and entries[0]["sectors"] == count and entries[1]["type"] == 0)
    # mkcard's own MBR agrees on everything but entry 0's length and entry 1 (the archival partition).
    if sectors > mkcard.PART2_START:
        full = mkcard.build_mbr(sectors)
        ok = ok and full[:446 + 12] == got[:446 + 12] and full[510:] == got[510:]
    print("%s card %d sectors: partition %d sectors" % ("ok  " if ok else "FAIL", sectors, count))
    fail += not ok

print("%d cards, %d failed" % (len(CARDS), fail))
sys.exit(1 if fail else 0)
