"""The only independent check of the card formatter (review test 6): the prepared volume of each profile, at the
sizes where the layout changes, must pass `fsck.fat -n` and take a file through mtools (mcopy in, mdir, mcopy out,
byte-equal). Needs dosfstools and mtools; without them the test is SKIPPED (exit 77), never passed silently.

Usage: test_card_layout_fsck.py <test_card_layout binary>
"""
import os
import shutil
import subprocess
import sys
import tempfile

MIB = 1024 * 1024 // 512          # sectors per MiB
CASES = [                          # (profile, card sectors)
    (0, 64 * MIB), (0, 2000 * 1000 * 1000 // 512), (0, 4096 * MIB + MIB), (0, 32 * 1000 * 1000 * 1000 // 512),
    (1, 64 * MIB), (1, 1945 * MIB - 1), (1, 1945 * MIB), (1, 1945 * MIB + 1), (1, 32 * 1000 * 1000 * 1000 // 512),
]


def main(binary):
    if not shutil.which("fsck.fat") or not shutil.which("mcopy"):
        print("SKIP: fsck.fat and mcopy are not installed (dosfstools, mtools)")
        return 77
    fails = 0
    with tempfile.TemporaryDirectory() as d:
        src = os.path.join(d, "ROSE.JEF")
        with open(src, "wb") as f:
            f.write(os.urandom(70000))
        for prof, sectors in CASES:
            img = os.path.join(d, "vol.img")
            if subprocess.call([binary, "--volume", str(prof), str(sectors), img]) != 0:
                print("FAIL plan", prof, sectors); fails += 1; continue
            r = subprocess.run(["fsck.fat", "-n", img], capture_output=True, text=True)
            if r.returncode != 0:
                print("FAIL fsck", prof, sectors, r.stdout[-400:], r.stderr[-400:]); fails += 1; continue
            env = dict(os.environ, MTOOLS_SKIP_CHECK="1")
            back = os.path.join(d, "back.jef")
            ok = (subprocess.call(["mmd", "-i", img, "::EMB"], env=env) == 0 and
                  subprocess.call(["mcopy", "-i", img, src, "::EMB/ROSE.JEF"], env=env) == 0 and
                  subprocess.call(["mcopy", "-n", "-i", img, "::EMB/ROSE.JEF", back], env=env) == 0)
            if not ok or open(src, "rb").read() != open(back, "rb").read():
                print("FAIL mtools round trip", prof, sectors); fails += 1; continue
            r = subprocess.run(["fsck.fat", "-n", img], capture_output=True, text=True)
            if r.returncode != 0:
                print("FAIL fsck after write", prof, sectors); fails += 1
            os.remove(img)
    print("%d cases, %d failed" % (len(CASES), fails))
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1]))
