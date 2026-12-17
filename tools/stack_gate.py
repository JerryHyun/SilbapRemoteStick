#!/usr/bin/env python3
"""Stack gate for the storage, recovery and app-link paths (review-3 M1).

Reads the real ESP32-S3 build: every object is compiled with -fstack-usage -fcallgraph-info=su (top-level
CMakeLists.txt), so next to each .obj there is a .ci file: the functions it defines with their frame sizes, and every
call they make. Frames of functions without a .ci (newlib, ROM-less libc pieces linked from the toolchain) are read
from the linked ELF: on Xtensa (windowed ABI) every function starts with `entry a1, N`, and N is its frame.

For each task below it walks the call graph from the task's entry function and finds the deepest chain of frames
(the worst case: every call taken at its deepest) among the chains that reach the storage code (fcommit, fsio_ff,
fsops, store_fs, FatFs, the FAT VFS, diskio, sdmmc). It fails when that depth, plus a fixed allowance for the
interrupt/context frame FreeRTOS keeps on the task stack, exceeds LIMIT (60 %) of the task's stack.

What it cannot see, and how it is handled:
  * indirect calls (function pointers): resolved from INDIRECT below, per calling function; an unresolved indirect
    call on a storage chain FAILS the gate (add the targets), elsewhere it is listed;
  * recursion: a cycle on a storage chain FAILS the gate (FatFs and our code have none);
  * dynamic frames (alloca, VLAs): FAIL on a storage chain;
  * functions in ROM or in binary blobs (no .ci, no ELF body): EXTERNAL below gives a frame, else DEFAULT_EXTERNAL.
The device check that backs this up is the high-water mark the firmware logs after boot and after every recovery
(docs/app-link/design.md "Stack"), which the owner reads on the board.

Usage: stack_gate.py <build dir> [--show N]
"""
import os
import re
import subprocess
import sys

LIMIT = 0.60
CONTEXT_ALLOWANCE = 512          # exception frame (XT_STK_FRMSZ) + FreeRTOS task start, on the task's own stack

# task name -> (entry function as it appears in the .ci, stack bytes, source of the size)
TASKS = {
    "main":    ("app_main", None, "CONFIG_ESP_MAIN_TASK_STACK_SIZE"),
    "refresh": ("refresh.c:refresh_task", 8192, "main/refresh.c xTaskCreatePinnedToCore"),
    "applink": ("applink.c:task", 8192, "main/applink.c APPLINK_STACK"),
    "wifilink": ("wifi_link.c:task", 6144, "main/wifi_link.c xTaskCreatePinnedToCore"),
    # USB MSC: READ10/WRITE10 run the card I/O (and the metadata journal's flush) on TinyUSB's task
    "TinyUSB": ("tusb_tasks.c:tusb_device_task", None, "CONFIG_TINYUSB_TASK_STACK_SIZE"),
}

# Files whose functions are "storage": a chain counts when it reaches one of them.
STORAGE = ("main/fcommit.c", "main/mjournal.c", "main/usb_msc.c", "main/fsio_ff.c", "main/fsops.c", "main/store_fs.c", "fatfs/src/ff.c",
           "fatfs/vfs/vfs_fat.c", "fatfs/vfs/vfs_fat_sdmmc.c", "fatfs/diskio/diskio.c",
           "fatfs/diskio/diskio_sdmmc.c", "fatfs/diskio/diskio_wl.c", "sdmmc/sdmmc_cmd.c", "sdmmc/sdmmc_common.c",
           "esp_driver_sdmmc/src/sdmmc_transaction.c", "esp_driver_sdmmc/src/sdmmc_host.c", "main/sdcard.c",
           "main/refresh.c", "main/stack_mark.c")   # stack_mark logs on these same tasks: its printf chain counts

# Indirect calls: calling function (suffix match on the .ci title) -> functions it may call through a pointer.
# Every one on a storage chain must be listed; the list is checked against the code by hand when the code changes.
INDIRECT = {
    "fsops.c:lock": ["sdcard_lock"], "fsops.c:unlock": ["sdcard_unlock"],
    "fsops.c:close_cat": ["refresh_close_data_files"], "fsops.c:changed": ["fsops_esp.c:changed"],
    "fsops.c:activity": ["fsops_esp.c:activity"], "fsops.c:now_s": ["timekeep_now"],
    "fs_claim": ["fsops_esp.c:claim"], "fs_release": ["fsops_esp.c:release"],
    "fs_upload_begin": ["fsops_esp.c:free_bytes"],
    "fsops.c:rm_tree": [], "fs_upload_read_back": ["store_fs.c:crc_step"],
    "fsio_list": ["fcommit.c:find_work", "fcommit.c:nth_dir"],
    "store_fs.c:lk": ["sdcard_lock"], "store_fs.c:ul": ["sdcard_unlock"],
    "store_fs.c:generation": ["refresh_generation"],
    "store_fs.c:space": ["applink.c:total_bytes", "applink.c:free_bytes"],
    "store_fs.c:up_commit": ["store_fs.c:crc_step"],
    # proto_cmd calls the store through pc_store_t (store_fs_bind) and the card through applink_dev
    "proto_cmd.c:": ["store_fs.c:dir_open", "store_fs.c:dir_next", "store_fs.c:dir_close", "store_fs.c:do_stat",
                     "store_fs.c:claim", "store_fs.c:release", "store_fs.c:do_remove", "store_fs.c:do_move",
                     "store_fs.c:up_begin", "store_fs.c:up_write", "store_fs.c:up_commit", "store_fs.c:up_abort",
                     "store_fs.c:generation", "store_fs.c:space", "card_prep.c:prepare",
                     "card_prep.c:read_test", "card_prep.c:info"],
    "pc_handle": ["store_fs.c:dir_open", "store_fs.c:dir_next", "store_fs.c:dir_close", "store_fs.c:do_stat",
                  "store_fs.c:claim", "store_fs.c:release", "store_fs.c:do_remove", "store_fs.c:do_move",
                  "store_fs.c:up_begin", "store_fs.c:up_write", "store_fs.c:up_commit", "store_fs.c:up_abort",
                  "store_fs.c:generation", "store_fs.c:space", "card_prep.c:prepare"],
    "pc_tick": ["store_fs.c:up_abort"], "pc_link_end": ["store_fs.c:up_abort"],
    "listing.c:": ["store_fs.c:dir_open", "store_fs.c:dir_next", "store_fs.c:dir_close"],
    # FatFs disk I/O: diskio.c dispatches to the driver sdcard.c registers (s_vol_impl: card window or wear levelling)
    "ff_disk_read": ["sdcard.c:vol_read"], "ff_disk_write": ["sdcard.c:vol_write"],
    "ff_disk_ioctl": ["sdcard.c:vol_ioctl"], "ff_disk_status": ["sdcard.c:vol_status"],
    "ff_disk_initialize": ["sdcard.c:vol_initialize"],
    # sdmmc_command_t.volt_switch_cb: set only by sdmmc_sd.c for UHS-I
    "handle_voltage_switch_stage2": ["sdmmc_sd.c:sdmmc_init_sd_uhs1_volt_sw_cb"],
    "sd_pwr_ctrl_set_io_voltage": [],   # no power-control driver is linked (no UHS-I on this board)
    # the metadata journal's device (sdcard.c binds it to the card)
    "mjournal.c:dev_read": ["sdcard.c:mj_dev_read"], "mjournal.c:dev_write": ["sdcard.c:mj_dev_write"],
    "mjournal.c:dev_sync": ["sdcard.c:mj_dev_sync"],
}

# Frames for functions with neither a .ci nor an `entry` in the ELF (ROM). Bytes.
EXTERNAL = {}
DEFAULT_EXTERNAL = 256

NODE = re.compile(r'^node: \{ title: "([^"]+)" label: "([^"]*)"')
EDGE = re.compile(r'^edge: \{ sourcename: "([^"]+)" targetname: "([^"]+)"')
SIZE = re.compile(r'\\n(\d+) bytes \(([a-z, ]+)\)')


def short(title):
    """'/abs/path/file.c:fn' -> 'file.c:fn'; a global 'fn' stays."""
    if ":" in title and title.startswith("/"):
        path, fn = title.rsplit(":", 1)
        return os.path.basename(path) + ":" + fn
    return title


def load(build, linked):
    """The .ci files of the objects that were linked: an object whose global functions are all missing from the ELF
    (a library member the linker did not pull, e.g. esp_tinyusb's own MSC storage, whose callbacks this project
    overrides) would otherwise lend its edges to the real functions of the same name."""
    frames, qual, files, edges = {}, {}, {}, {}
    for root, _, names in os.walk(build):
        for n in names:
            if not n.endswith(".ci"):
                continue
            nodes, es = [], []
            with open(os.path.join(root, n), errors="replace") as f:
                for line in f:
                    m = NODE.match(line)
                    if m:
                        t, label = m.group(1), m.group(2)
                        s = SIZE.search(label)
                        if s:
                            src = label.split("\\n")[1].rsplit(":", 2)[0] if "\\n" in label else ""
                            nodes.append((short(t), int(s.group(1)), s.group(2), src))
                        continue
                    m = EDGE.match(line)
                    if m:
                        es.append((short(m.group(1)), short(m.group(2))))
            gl = [k for k, _, _, _ in nodes if ":" not in k]
            if linked and gl and not any(k in linked for k in gl):
                continue
            for k, size, q, src in nodes:
                frames[k] = max(frames.get(k, 0), size)
                qual[k] = q
                files[k] = src
            for a, b in es:
                edges.setdefault(a, set()).add(b)
    return frames, qual, files, edges


def elf_frames(build):
    """name -> frame from `entry a1, N` at each function's start in the linked ELF."""
    elf = None
    for n in os.listdir(build):
        if n.endswith(".elf"):
            elf = os.path.join(build, n)
    out, names = {}, set()
    if not elf:
        return out, names
    tool = "xtensa-esp32s3-elf-objdump"
    try:
        txt = subprocess.run([tool, "-d", "--no-show-raw-insn", elf], capture_output=True, text=True, check=True).stdout
    except (OSError, subprocess.CalledProcessError):
        return out, names
    cur = None
    for line in txt.splitlines():
        m = re.match(r'^[0-9a-f]+ <([^>]+)>:$', line)
        if m:
            cur = m.group(1)
            names.add(cur)
            continue
        if cur is not None and line.strip():
            m = re.search(r'\bentry\s+a1,\s*(\d+)', line)
            if m:
                out[cur] = int(m.group(1))
            cur = None
    return out, names


def main():
    if len(sys.argv) < 2:
        print(__doc__)
        return 2
    build = sys.argv[1]
    show = int(sys.argv[sys.argv.index("--show") + 1]) if "--show" in sys.argv else 1
    elf, linked = elf_frames(build)
    if not elf:
        # Without the ELF the gate would merge objects the link dropped and miss frames only the ELF has, and still
        # print "ok" (self-attack: run outside export.sh it did). Refuse instead.
        print("stack_gate: no frames read from the ELF in %s (xtensa-esp32s3-elf-objdump on PATH? run under "
              "ESP-IDF's export.sh)" % build)
        return 2
    frames, qual, files, edges = load(build, linked)
    if not frames:
        print("stack_gate: no .ci files in %s (is -fcallgraph-info=su set in CMakeLists.txt?)" % build)
        return 2
    globals_ = {k for k in frames if ":" not in k}

    def is_storage(fn):
        return any(files.get(fn, "").endswith(s) for s in STORAGE)

    # The SD/MMC protocol layer reaches the host driver only through sdmmc_host_t's function pointers (and sdcard.c
    # through the same table): every sdmmc_host_* function is a possible target. An over-approximation, on purpose.
    host_fns = ["sdmmc_host_init", "sdmmc_host_set_bus_width", "sdmmc_host_get_slot_width",
                "sdmmc_host_set_bus_ddr_mode", "sdmmc_host_set_card_clk", "sdmmc_host_set_cclk_always_on",
                "sdmmc_host_do_transaction", "sdmmc_host_deinit_slot", "sdmmc_host_deinit", "sdmmc_host_io_int_enable",
                "sdmmc_host_io_int_wait", "sdmmc_host_get_real_freq", "sdmmc_host_set_input_delay",
                "sdmmc_host_check_buffer_alignment", "sdmmc_host_is_slot_set_to_uhs1"]   # SDMMC_HOST_DEFAULT()
    usb_fns = sorted(k for k in frames if k.split(":")[-1].startswith(("mscd_", "cdcd_", "tud_msc_")))
    sd_files = ("components/sdmmc/", "components/esp_driver_sdmmc/", "main/sdcard.c")

    def resolve(src, tgt):
        if tgt == "__indirect_call":
            for key, targets in INDIRECT.items():
                if src.endswith(key) or (key.endswith(":") and src.startswith(key)):
                    return [t for t in targets], True
            if any(s in files.get(src, "") for s in sd_files):
                return host_fns, True
            # TinyUSB's device stack calls its class drivers through a table (usbd.c): every class driver entry
            if "tinyusb/src/device/" in files.get(src, "") or "tinyusb/src/class/" in files.get(src, ""):
                return usb_fns, True
            return None, True
        return [tgt], False

    def frame(fn):
        if fn in frames:
            return frames[fn], qual.get(fn, "static")
        name = fn.split(":")[-1]
        if name in elf:
            return elf[name], "elf"
        return EXTERNAL.get(name, DEFAULT_EXTERNAL), "external"

    def node_key(fn):
        if fn in frames or fn in globals_:
            return fn
        # a static referenced by suffix ("refresh.c:refresh_task")
        hits = [k for k in frames if k.endswith(":" + fn.split(":")[-1]) and k.split(":")[0] == fn.split(":")[0]]
        return hits[0] if len(hits) == 1 else fn

    sdk = {}
    cfg = os.path.join(build, "config", "sdkconfig.h")
    if os.path.exists(cfg):
        for line in open(cfg):
            m = re.match(r'#define (CONFIG_\w+) (\d+)$', line.strip())
            if m:
                sdk[m.group(1)] = int(m.group(2))

    problems = []
    # the stack sizes above must still be the ones in the sources
    repo = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    for task, (entry, size, src) in TASKS.items():
        if size is None:
            continue
        path = os.path.join(repo, src.split()[0])
        text = open(path).read() if os.path.exists(path) else ""
        if not re.search(r'\b%d\b' % size, text) or ('"%s"' % task not in text):
            problems.append("task %s: %d B not found next to its xTaskCreate in %s (update TASKS)" % (task, size, path))
    memo = {}
    unresolved_elsewhere = set()

    def walk(fn, stack):
        """(depth, path, reaches_storage) of the deepest chain from fn that reaches storage (or the deepest at all)."""
        if fn in memo:
            return memo[fn]
        if fn in stack:
            if is_storage(fn) or any(is_storage(s) for s in stack[stack.index(fn):]):
                problems.append("recursion on a storage chain: " + " -> ".join(stack[stack.index(fn):] + [fn]))
            return (0, [], False)
        size, q = frame(fn)
        if "dynamic" in q and "bounded" not in q and is_storage(fn):
            problems.append("dynamic frame on a storage chain: %s (%s)" % (fn, q))
        best_s, best_any = None, None
        for tgt in sorted(edges.get(fn, ())):
            targets, indirect = resolve(fn, tgt)
            if targets is None:
                if is_storage(fn):
                    problems.append("unresolved indirect call in %s (add it to INDIRECT)" % fn)
                else:
                    unresolved_elsewhere.add(fn)
                continue
            for t in targets:
                if indirect and node_key(t) not in frames and t.split(":")[-1] not in elf:
                    problems.append("INDIRECT target %s of %s is not in the build (update INDIRECT)" % (t, fn))
                    continue
                d, p, st = walk(node_key(t), stack + [fn])
                cand = (d, p, st)
                if st and (best_s is None or d > best_s[0]):
                    best_s = cand
                if best_any is None or d > best_any[0]:
                    best_any = cand
        own_storage = is_storage(fn)
        if best_s is not None:
            res = (size + best_s[0], [(fn, size)] + best_s[1], True)
        elif own_storage:
            d, p = (best_any[0], best_any[1]) if best_any else (0, [])
            res = (size + d, [(fn, size)] + p, True)
        else:
            d, p = (best_any[0], best_any[1]) if best_any else (0, [])
            res = (size + d, [(fn, size)] + p, False)
        memo[fn] = res
        return res

    failed = False
    print("stack gate: %d functions with frames, %d from the ELF; limit %d%% of each task's stack, %d B context allowance"
          % (len(frames), len(elf), int(LIMIT * 100), CONTEXT_ALLOWANCE))
    for task, (entry, size, src) in TASKS.items():
        if size is None:
            size = sdk.get(src)
        key = node_key(entry)
        if key not in frames:
            hits = [k for k in frames if k.endswith(entry)]
            key = hits[0] if len(hits) == 1 else key
        if key not in frames or not size:
            print("  %-8s entry %s or its stack size not found" % (task, entry))
            failed = True
            continue
        d, path, st = walk(key, [])
        total = d + CONTEXT_ALLOWANCE
        pct = 100.0 * total / size
        ok = not st or total <= LIMIT * size
        failed |= not ok
        print("  %-8s %5d B stack  worst storage chain %5d B + %d = %5d B (%4.1f%%) %s"
              % (task, size, d, CONTEXT_ALLOWANCE, total, pct, "ok" if ok else "OVER %d%%" % int(LIMIT * 100)))
        for fn, sz in path[: max(show, 0) or len(path)] if show > 1 else []:
            print("      %5d  %s" % (sz, fn))
        if show == 1 or not ok:
            print("      " + " > ".join("%s(%d)" % (fn.split(":")[-1], sz) for fn, sz in path))
    for p in sorted(set(problems)):
        print("  FAIL " + p)
    if unresolved_elsewhere and "--verbose" in sys.argv:
        print("  (outside storage chains, unresolved indirect calls in: %s)" % ", ".join(sorted(unresolved_elsewhere)))
    return 1 if failed or problems else 0


if __name__ == "__main__":
    sys.exit(main())
