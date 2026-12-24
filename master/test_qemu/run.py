#!/usr/bin/env python3
"""Run the master firmware in Espressif's QEMU (machine esp32s3) and check it.

    python master/test_qemu/run.py [--seconds 120] [--extra-ids 0] [--src DIR] [--keep]

Builds the test firmware (platformio.ini beside this file: the real sources
plus shim/qemu_shim.cpp), makes a 16 MB flash image, runs it for --seconds and
reads the serial log: no crash or restart, every identifier of the simulated
car in the census, the values the simulated ECU offers learned and verified,
and each task's least stack left. See README.md for what this does and does
not show.

QEMU: the qemu-system-xtensa of Espressif's fork, from $QEMU_ESP32S3 or PATH.
--src: another checkout's master/ directory (to compare two versions).
"""
import argparse
import bisect
import glob
import os
import re
import shutil
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
PIO_HOME = os.path.expanduser("~/.platformio")


def find_qemu():
    q = os.environ.get("QEMU_ESP32S3") or shutil.which("qemu-system-xtensa")
    if not q or not os.path.exists(q):
        sys.exit("qemu-system-xtensa (Espressif's fork) not found: set QEMU_ESP32S3 to it")
    machines = subprocess.run([q, "-machine", "help"], capture_output=True, text=True).stdout
    if "esp32s3" not in machines:
        sys.exit(f"{q} has no esp32s3 machine - it must be Espressif's fork of QEMU")
    return q


def convert_log(path, out):
    """A candump log -> shim/replay.bin, small enough for a long drive to fit the image:
    "RPL2", u16 identifiers, u16 0; per identifier u16 id, u8 dlc, u8 0; then per frame
    u8 identifier index, u8 time since the last frame in 50 us steps (255: a u32 follows),
    u8 mask of the payload bytes changed since that identifier's last frame, those bytes.
    Extended and remote frames, and the diagnostic range (0x7DF-0x7EF: the shim's own ECU
    answers there) are left out. A recording of the master's own (canrec.py) has its
    questions to the engine computer and the answers: those go in for that ECU to answer
    from (qemu_shim.cpp), each value's first answer at the start as well.
    Returns (frames, seconds, when each identifier first comes [s], bytes)."""
    import struct
    line_re = re.compile(r"\((\d+\.\d+)\)\s+\S+\s+([0-9A-Fa-f]{3})#([0-9A-Fa-f]{0,16})\s*$")
    index, dlcs, last_data, comes = {}, [], [], []
    body = bytearray()
    first, asked = {}, None                       # the engine computer's first answer to each question
    t0 = None
    tick = 0                                      # 50 us steps since the first frame
    n = 0
    with open(path, errors="replace") as f:
        for line in f:
            m = line_re.match(line)
            if not m:
                continue
            ident = int(m.group(2), 16)
            if ident not in (0x7E0, 0x7E8) and 0x7DF <= ident <= 0x7EF:
                continue
            hexd = m.group(3)
            data = bytes.fromhex(hexd if len(hexd) % 2 == 0 else hexd[:-1])
            t = float(m.group(1))
            if t0 is None:
                t0 = t
            if ident in (0x7E0, 0x7E8):
                d = data.ljust(8, b"\0")
                if ident == 0x7E0 and d[:2] == b"\x05\xA8":
                    asked = bytes([0]) + d
                    said = asked
                elif ident == 0x7E8 and 1 < d[0] < 8 and (d[1] == 0x41 or (d[1] == 0xE8 and asked)):
                    said = bytes([1]) + d
                    first.setdefault(d[2] if d[1] == 0x41 else asked[4:7], (asked if d[1] == 0xE8 else b"", said))
                else:
                    continue
                now = max(tick, int(round((t - t0) * 20000)))
                dt, tick = now - tick, now
                body += bytes([255, dt]) if dt < 255 else b"\xff\xff" + struct.pack("<I", dt)
                body += said
                continue
            if ident not in index:
                if len(index) >= 128:
                    continue                      # the shim's table: 128 identifiers at most
                index[ident] = len(index)
                dlcs.append(len(data))
                last_data.append(bytearray(8))
                comes.append(t - t0)
            i = index[ident]
            now = max(tick, int(round((t - t0) * 20000)))
            dt, tick = now - tick, now
            body.append(i)
            if dt < 255:
                body.append(dt)
            else:
                body.append(255)
                body += struct.pack("<I", dt)
            padded = data.ljust(8, b"\0")
            mask = 0
            changed = bytearray()
            for k in range(8):
                if padded[k] != last_data[i][k]:
                    mask |= 1 << k
                    changed.append(padded[k])
            last_data[i][:] = padded
            body.append(mask)
            body += changed
            end = len(body)
            n += 1
    if not n:
        sys.exit(f"{path}: no candump lines ('(time) can0 123#0011..') in it")
    with open(out, "wb") as o:
        o.write(b"RPL2" + struct.pack("<HH", len(index), 1 if first else 0))
        for ident, i in sorted(index.items(), key=lambda kv: kv[1]):
            o.write(struct.pack("<HBB", ident, min(dlcs[i], 8), 0))
        for q, said in first.values():
            for rec in (q, said):
                if rec:
                    o.write(b"\xff\x00" + rec)
        o.write(body[:end])                               # the last record is a frame
    return n, tick / 20000, comes, 8 + 4 * len(index) + len(body)


def namer(elf):
    """name(address) -> the function there, of the firmware @p elf or of the chip's ROM; and
    their starts, sorted, for whoever wants to know that one was entered."""
    nm = os.path.join(PIO_HOME, "packages", "toolchain-xtensa-esp32s3", "bin", "xtensa-esp32s3-elf-nm")
    syms = []
    for line in subprocess.run([nm, "-C", "-S", elf], capture_output=True, text=True).stdout.splitlines():
        f = line.split(None, 3)
        if len(f) == 4 and f[2] in "tTwWiV":
            syms.append((int(f[0], 16), int(f[1], 16), f[3]))
    # The assembler's own (the interrupt vectors, memcpy) have no size: up to the next one.
    sized = {s[0] for s in syms}
    for line in subprocess.run([nm, "-C", elf], capture_output=True, text=True).stdout.splitlines():
        f = line.split(None, 2)
        if len(f) == 3 and f[1] in "tTwW" and int(f[0], 16) not in sized:
            syms.append((int(f[0], 16), 0x400, f[2]))
    syms.sort()
    at = [s[0] for s in syms]
    # The chip's ROM (libgcc's 64-bit divisions, memcpy, the UART): a table of
    # jumps that the SDK's linker scripts name, each entry's target in the word
    # before it. Their lengths are not known: the nearest one below is the name.
    rom = []
    image = os.path.join(os.path.dirname(os.path.realpath(find_qemu())), "..", "share", "qemu", "esp32s3_rev0_rom.bin")
    if os.path.exists(image):
        with open(image, "rb") as f:
            data = f.read()
        for ld in glob.glob(os.path.join(PIO_HOME, "packages", "framework-arduinoespressif32", "tools", "sdk",
                                         "esp32s3", "ld", "esp32s3.rom*.ld")):
            with open(ld) as f:
                for sym, a in re.findall(r"(\w+)\s*=\s*0x(4000[0-9a-fA-F]{4})\s*;", f.read()):
                    a = int(a, 16) - 0x40000000
                    if 4 <= a < len(data) - 12:
                        rom.append((int.from_bytes(data[a - 4:a], "little"), sym))
    rom.sort()
    rom_at = [r[0] for r in rom]

    def name(pc):
        i = bisect.bisect_right(at, pc) - 1
        if i >= 0 and pc < syms[i][0] + max(syms[i][1], 4):
            return re.sub(r"\(anonymous namespace\)::", "", syms[i][2]).split("(")[0] or syms[i][2]
        if pc >= 0x40370000:
            return "0x%08x" % pc
        if pc < 0x40007000:
            return "ROM (its jump table)"
        i = bisect.bisect_right(rom_at, pc) - 1
        return "ROM " + rom[i][1] if i >= 0 and pc - rom_at[i] < 0x800 else "(ROM)"

    return name, at


def profile_report(log, elf, seconds, top=45):
    """The shim's samples ("[prof ]" lines) with the functions' names to them: how much of
    each core's time its tasks take, and which functions."""
    function = namer(elf)[0]

    def name(pc):
        return "(an interrupt)" if pc == 1 else function(pc)

    tasks = {int(t): n.strip() for t, n in re.findall(r"\[prof \] task (\d+) ([^\r\n]*)", log)}
    total = [0, 0]
    by_task, by_fn = {}, {}
    for k, n in re.findall(r"\[prof \] ([0-9A-F]{8}) (\d+)", log):
        k, n = int(k, 16), int(n)
        core, task, pc = k >> 31, tasks.get(k >> 26 & 31, "?"), k & 0x03FFFFFF
        if pc != 1:
            pc |= 0x40000000
        total[core] += n
        by_task[core, task] = by_task.get((core, task), 0) + n
        if not task.startswith("IDLE"):
            f = name(pc)
            by_fn[f, core, task] = by_fn.get((f, core, task), 0) + n
    if not total[0] or not total[1] or "[prof ] end" not in log:
        print("       profile: not in the log - did it get to the end?")
        return
    speed = re.search(r"\[prof \] speed: (\d+)", log)
    print(f"   where the time goes, from 10 s to {seconds} s (cores emulated at "
          f"{speed.group(1) if speed else '?'} million instructions a second)")
    for core in (0, 1):
        idle = sum(n for (c, t), n in by_task.items() if c == core and t.startswith("IDLE"))
        rest = sorted(((n, t) for (c, t), n in by_task.items() if c == core and not t.startswith("IDLE")), reverse=True)
        print(f"     core {core}: busy {100 - 100 * idle / total[core]:.1f} % - "
              + ", ".join(f"{t} {100 * n / total[core]:.1f}" for n, t in rest if n * 1000 > total[core]))
    for (f, core, task), n in sorted(by_fn.items(), key=lambda kv: -kv[1])[:top]:
        print(f"     {100 * n / total[core]:6.2f} %  core {core} {task:<10} {f[:90]}")


def forget_shim(project):
    """The shim embeds replay.bin and settings.json (.incbin), which the build does not see as
    inputs, and PlatformIO goes by content, not file times: the shim is compiled afresh every
    time, or a run would quietly use the last files."""
    for env in ("master-qemu", "master-qemu-ota", "master-qemu-psram"):
        obj = os.path.join(project, ".pio", "build", env, "test_qemu", "shim", "qemu_shim.cpp.o")
        if os.path.exists(obj):
            os.remove(obj)


def build(project, extra_ids, readers, replay, settings, ota=False, once=False, upload=False, psram=False,
          blackbox=False, profile=0):
    env = dict(os.environ)
    env["QEMU_SHIM_FLAGS"] = (f"-DQEMU_EXTRA_IDS={extra_ids} -DQEMU_READERS={1 if readers else 0} "
                              f"-DQEMU_REPLAY={1 if replay else 0} -DQEMU_SETTINGS={1 if settings else 0} "
                              f"-DQEMU_OTA={1 if ota else 0} -DQEMU_REPLAY_ONCE={1 if once else 0} "
                              f"-DQEMU_UPLOAD={1 if upload else 0} -DQEMU_BB={1 if blackbox else 0} "
                              f"-DQEMU_PROFILE={profile}")
    pio_env = "master-qemu-ota" if ota else "master-qemu-psram" if psram else "master-qemu"
    r = subprocess.run([sys.executable, "-m", "platformio", "run", "-d", project, "-e", pio_env],
                       capture_output=True, text=True, env=env)
    if r.returncode:
        sys.stdout.write(r.stdout[-4000:] + r.stderr[-4000:])
        sys.exit("build failed")
    for line in r.stdout.splitlines():
        if line.startswith("RAM:") or line.startswith("Flash:"):
            print("  build " + line)
    return os.path.join(project, ".pio", "build", pio_env)


def kept_ranges(project):
    """The data partitions a kept image carries from one run to the next (nvs, the
    settings, the core dump, the drive logs): (offset, size) from the test's table."""
    out = []
    for line in open(os.path.join(project, "partitions_qemu.csv")):
        f = [x.strip() for x in line.split("#")[0].split(",")]
        if len(f) >= 5 and f[1] == "data" and f[2] in ("nvs", "spiffs", "coredump"):
            out.append((int(f[3], 0), int(f[4], 0)))
    return out


def image(build_dir, out, keep_from=None, project=HERE):
    """The flash image; with @p keep_from (an image an earlier run left), its data
    partitions are kept and only the bootloader, the table and the app are new."""
    if keep_from:
        fresh = out + ".new"
        image(build_dir, fresh)
        with open(keep_from, "rb") as f:
            old = bytearray(f.read())
        new = bytearray(open(fresh, "rb").read())
        for off, size in kept_ranges(project):
            new[off:off + size] = old[off:off + size]
        open(out, "wb").write(new)
        os.remove(fresh)
        return
    boot_app0 = os.path.join(PIO_HOME, "packages", "framework-arduinoespressif32", "tools",
                             "partitions", "boot_app0.bin")
    esptool = os.path.join(PIO_HOME, "packages", "tool-esptoolpy", "esptool.py")
    r = subprocess.run([sys.executable, esptool, "--chip", "esp32s3", "merge_bin", "-o", out,
                        "--flash_mode", "dio", "--flash_freq", "80m", "--flash_size", "16MB",
                        "--fill-flash-size", "16MB",
                        "0x0", os.path.join(build_dir, "bootloader.bin"),
                        "0x8000", os.path.join(build_dir, "partitions.bin"),
                        "0xe000", boot_app0,
                        "0x10000", os.path.join(build_dir, "firmware.bin")],
                       capture_output=True, text=True)
    if r.returncode:
        sys.exit("merge_bin failed: " + r.stdout + r.stderr)


def ota_report(log, check):
    """--ota: four boots - the update, kept; a second update, a crash, rolled back."""
    parts = re.split(r"^(?=rst:0x)", log, flags=re.M)[1:]
    print(f"       {len(parts)} boot(s)")
    for i, p in enumerate(parts, 1):
        fw = re.search(r"firmware \S+, build (\w+), slot (\w+)([^\r\n]*)", p)
        cfg = re.search(r"config: loaded \((\d+) signals", p)
        print(f"       boot {i}: " + (f"{fw.group(2)}, build {fw.group(1)}{fw.group(3)}" if fw else "?")
              + (f"; settings loaded, {cfg.group(1)} signals" if cfg else ""))
        for line in re.findall(r"\[ota  \] ([^\r\n]*)", p):
            print("           " + line)
        for line in re.findall(r"update: ([^\r\n]*)", p):
            print("           update: " + line)
    slots = [m.group(1) for m in (re.search(r"firmware \S+, build \w+, slot (\w+)", p) for p in parts) if m]
    check(slots[:4] == ["app0", "app1", "app0", "app1"], "booted app0, app1 (update), app0 (update), app1 (rolled back)",
          " ".join(slots))
    check(len(parts) == 4, "four boots and no more", f"{len(parts)}")
    check(re.search(r"refused while moving: stop the car first", log), "the update refused while the car moved")
    check(len(re.findall(r"\[ota  \] \w+ update: .*checked - restarting into it", log)) == 2,
          "both uploads checked and switched to")
    check(len(parts) > 1 and "new, on trial" in parts[1] and
          re.search(r"update: the new firmware has run properly - kept", parts[1]),
          "the update booted on trial and was kept after 30 s")
    check(len(parts) > 2 and "new, on trial" in parts[2] and not re.search(r"run properly - kept", parts[2]),
          "the second update was on trial and never kept before its crash")
    check(len(parts) > 3 and re.search(r"the last update did not run properly - back on this firmware", parts[3]),
          "after the crash the bootloader went back to the kept firmware, and said so")
    sig = [int(x) for x in re.findall(r"config: loaded \((\d+) signals", log)]
    ver = [int(x) for x in re.findall(r"\[ota  \] boot in \w+, (\d+) verified signals", log)]
    # The first boot has nothing stored yet: "loaded" from the second on.
    check(len(sig) == len(parts) - 1 and len(set(sig)) == 1 and min(ver[1:] or [0]) >= 2,
          "the settings and the learned values kept through every restart",
          f"signals per boot {sig}, verified per boot {ver}")
    own = re.findall(r"log: drive logs on their own partition \((\d+) KB\)", log)
    check(own and all(x == own[0] for x in own) and int(own[0]) > 8000,
          "the drive logs on their own 8 MB partition at every boot", f"{own[0] if own else 0} KB")
    others = re.findall(r"Guru Meditation|stack overflow|assert failed|CORRUPT HEAP|out of memory", log)
    aborts = len(re.findall(r"abort\(\) was called", log))
    check(not others and aborts <= 1, "no crash but the one on purpose",
          (others[0] if others else "") + f" {aborts} abort(s)")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--seconds", type=int, default=120)
    ap.add_argument("--extra-ids", type=int, default=0, help="more identifiers on the simulated bus")
    ap.add_argument("--src", default=None, help="master/ directory of another checkout")
    ap.add_argument("--keep", default=None, help="write the serial log here")
    ap.add_argument("--replay", default=None, metavar="LOG",
                    help="a recorded candump log in place of the made-up car; the ECU's answers "
                         "are read off its frames with the Subaru 2005-2019 layout (see README)")
    ap.add_argument("--settings", default=None, metavar="JSON",
                    help="a settings file (the car's own, e.g. test_host/fixtures/...) applied at boot "
                         "as the portal's upload does")
    ap.add_argument("--psram", action="store_true",
                    help="the PSRAM build on a machine with 8 MB of octal PSRAM (Mem.h)")
    ap.add_argument("--blackbox", action="store_true",
                    help="with --psram: the black box kept at 60 s (the portal's Keep), the car standing "
                         "from 150 s - held, then saved to the logs partition through LittleFS "
                         "(240 s unless --seconds says otherwise)")
    ap.add_argument("--ota", action="store_true",
                    help="the firmware update over Wi-Fi as the portal does it, with the board's own "
                         "partition table: update, kept after its trial, update again, a crash before "
                         "it is kept, and the bootloader's rollback (about 4 minutes; not with --replay)")
    ap.add_argument("--once", action="store_true",
                    help="--replay: play the drive once, then a quiet bus (the car switched off)")
    ap.add_argument("--flash", default=None, metavar="IMAGE",
                    help="keep the flash image here: a later run on the same file boots with the "
                         "settings, learned signals and drive logs the earlier one left (a power cycle "
                         "between two drives); only its bootloader and app are rewritten")
    ap.add_argument("--upload", action="store_true",
                    help="with --settings: upload that file as the portal does now and as it did before "
                         "(the body in memory), with less heap free each time; prints what each needs")
    ap.add_argument("--profile", action="store_true",
                    help="with --psram: where each core's time goes, by task and function, from 10 s "
                         "after boot to 8 s before the end (sampled 5,000 times a second)")
    ap.add_argument("--readers", action="store_true",
                    help="a task on the other core reads the tables as the portal's pages do, "
                         "50 times a second, and checks them (needs the row readers: not for "
                         "versions before 2026-11-16)")
    a = ap.parse_args()
    if a.upload and not a.settings:
        sys.exit("--upload uploads the --settings file")
    if a.profile and (not a.psram or a.seconds < 30):
        sys.exit("--profile: its table is in PSRAM (--psram), and it wants 30 seconds or more")
    if a.blackbox and not a.psram:
        sys.exit("--blackbox: the black box is in PSRAM - add --psram")
    if a.blackbox and a.replay:
        sys.exit("--blackbox stops the made-up car at 150 s: not with --replay")
    if a.blackbox and a.seconds == 120:
        a.seconds = 240
    if a.ota and a.replay:
        sys.exit("--ota uses the board's partition table: a recorded drive does not fit it")
    if a.ota and a.seconds == 120:
        a.seconds = 300

    qemu = find_qemu()
    project = HERE
    tmp_project = None
    if a.src:                                    # the same shim against another version's sources
        tmp_project = os.path.join(os.path.abspath(a.src), "test_qemu")
        if os.path.abspath(tmp_project) != HERE:
            os.makedirs(os.path.join(tmp_project, "shim"), exist_ok=True)
            shutil.copy(os.path.join(HERE, "platformio.ini"), tmp_project)
            shutil.copy(os.path.join(HERE, "partitions_qemu.csv"), tmp_project)
            shutil.copy(os.path.join(HERE, "shim", "qemu_shim.cpp"), os.path.join(tmp_project, "shim"))
        project = tmp_project

    n_ids = by_then = 25 + a.extra_ids
    shim = os.path.join(project, "shim")
    if a.settings:
        shutil.copy(a.settings, os.path.join(shim, "settings.json"))
    if a.replay:
        frames, secs, comes, size = convert_log(a.replay, os.path.join(shim, "replay.bin"))
        n_ids, by_then = len(comes), sum(t < a.seconds - 30 for t in comes)   # some may come after this run's end
        print(f"== {os.path.relpath(project)}: {a.seconds} s of {os.path.basename(a.replay)} "
              f"({frames} frames, {secs:.0f} s, {n_ids} identifiers; {size / 1e6:.2f} MB in the image)")
    else:
        print(f"== {os.path.relpath(project)}: {a.seconds} s, {n_ids} identifiers")
    if a.settings:
        print(f"   with the settings of {os.path.basename(a.settings)}")
    forget_shim(project)
    if a.ota:
        print("   the firmware update test, on the board's partition table")
    if a.psram:
        print("   the PSRAM build, with 8 MB of octal PSRAM")
    if a.blackbox:
        print("   the black box kept at 60 s, the car standing from 150 s")
    build_dir = build(project, a.extra_ids, a.readers, a.replay, a.settings, a.ota, a.once, a.upload, a.psram,
                      a.blackbox, a.seconds - 8 if a.profile else 0)
    work = tempfile.mkdtemp(prefix="qemu_master_")
    flash = os.path.abspath(a.flash) if a.flash else os.path.join(work, "flash.bin")
    kept = bool(a.flash) and os.path.exists(flash)
    if kept:
        print("   on the flash image an earlier run left (settings, learned signals and logs kept)")
        keep_copy = os.path.join(work, "kept.bin")
        shutil.copy(flash, keep_copy)
    uart = os.path.join(work, "uart.log")
    # QEMU itself (not the firmware) now and then dies of a segmentation fault
    # in the first seconds of a boot (inside its generated code, on one of the
    # cores' threads): the run is made again, up to three times in all - five
    # with --ota, whose four boots each risk it.
    tries = 5 if a.ota else 3
    for attempt in range(1, tries + 1):
        image(build_dir, flash, keep_copy if kept else None, project)
        try:
            q = subprocess.run([qemu, "-nographic", "-machine", "esp32s3", *(["-m", "8M", "-global", "ssi_psram.is_octal=true"] if a.psram else []),
                                "-drive", f"file={flash},if=mtd,format=raw",
                                "-serial", f"file:{uart}", "-monitor", "none", "-display", "none"],
                               timeout=a.seconds, capture_output=True, text=True)
        except subprocess.TimeoutExpired:
            break
        tail = open(uart, errors="replace").read()[-1500:]
        if q.returncode == -11 and attempt < tries:
            print("   QEMU itself crashed (segmentation fault, an emulator fault) - running it again")
            continue
        sys.exit(f"QEMU ended by itself (exit {q.returncode}): {q.stderr[-800:]}\n--- serial log's end:\n{tail}")
    log = open(uart, errors="replace").read()
    if a.keep:
        shutil.copy(uart, a.keep)
    shutil.rmtree(work, ignore_errors=True)

    # ---- what the run says -------------------------------------------------
    ok = True

    def check(cond, what, info=""):
        nonlocal ok
        ok &= bool(cond)
        print(f"  {'ok  ' if cond else 'FAIL'} {what:<62} {info}")

    boots = len(re.findall(r"^rst:0x", log, re.M))
    crash = re.findall(r"Guru Meditation|abort\(\) was called|Backtrace:|stack overflow|Rebooting|"
                       r"assert failed|CORRUPT HEAP|out of memory",
                       re.sub(r"\[upld \][^\n]*", "", log))   # --upload's lines say it on purpose
    if a.ota:
        ota_report(log, check)
        print("PASSED" if ok else "FAILED")
        return 0 if ok else 1
    check(boots == 1 and not crash, "booted once: no panic, no restart",
          f"{boots} boot(s)" + (", " + crash[0] if crash else ""))

    if a.upload:
        for line in re.findall(r"\[upld \] ([^\r\n]*)", log):
            print("       " + line)
        need = re.search(r"least free heap that saved: now (-?\d+) KB, before (-?\d+) KB", log)
        check(need and int(need.group(1)) > 0, "the settings file saves as the portal takes it now",
              f"from {need.group(1)} KB free" if need else "not run")
        check(need and (int(need.group(2)) < 0 or int(need.group(1)) < int(need.group(2))),
              "with less free heap than the way it took it before",
              f"before: from {need.group(2)} KB" if need else "")
        check(re.search(r"\[upld \] after: \d+ signals, no upload left", log), "no upload left on the flash")
    # "(319 KB in PSRAM, 232 KB internal left)"; a firmware from before PSRAM (--src) says
    # "(76 KB, 87 KB left)", which is internal.
    m = re.search(r"learner started: (\d+) fields x \d+ values, (\d+) bits x \d+ switches "
                  r"\((\d+) KB(?: (in PSRAM|internal))?, (\d+) KB (?:internal )?left\)", log)
    where = (m.group(4) or "internal") if m else ""
    check(m and (where == "in PSRAM") == bool(a.psram), "the learner sized its tables "
          + ("in PSRAM" if a.psram else "from the internal heap"),
          f"{m.group(1)} fields, {m.group(2)} bits ({m.group(3)} KB {where}, {m.group(5)} KB internal left)"
          if m else "")
    if a.psram:
        ps = re.search(r"boot: PSRAM (\d+) KB", log)
        check(ps and int(ps.group(1)) >= 8000, "PSRAM found at boot", f"{ps.group(1)} KB" if ps else "not found")
        bb = re.search(r"rawrec: black box (\d+) KB in PSRAM", log)
        check(bb and int(bb.group(1)) >= 4096, "the black box in PSRAM beside the learner",
              f"{bb.group(1)} KB" if bb else "none")
    if a.blackbox:
        held = re.search(r"rawrec: black box held - (\d+) KB", log)
        check(held and int(held.group(1)) > 64, "kept at 60 s: the minute after it, then held",
              f"{held.group(1)} KB" if held else "not held")
        saving = re.search(r"rawrec: saving the black box \((\d+) KB\)", log)
        saved = re.search(r"rawrec: black box saved (\d+) KB at (\d+) s: ([^\r\n]*)", log)
        check(saving and saved and int(saved.group(2)) >= 155,
              "saved to the logs partition once the car stood still",
              f"{saved.group(1)} KB at {saved.group(2)} s ({saved.group(3)})" if saved
              else "saving, never finished" if saving else "never saved")
        bad = re.findall(r"rawrec: black box not saved[^\r\n]*", log)
        check(not bad, "no save given up", bad[0] if bad else "")

    ids = [int(x) for x in re.findall(r"\[bus \] (\d+) distinct IDs", log)]
    want, least = min(n_ids + 1, 128), min(by_then + 1, 128)      # + the ECU's answers (0x7E8)
    check(ids and least <= ids[-1] <= want, "every identifier on the bus is in the census",
          f"{ids[-1] if ids else 0} of {least if least == want else f'{least} to {want}'}")
    blocks = len(re.findall(r"census: more than \d+ identifiers", log))
    if a.extra_ids or a.replay:
        print(f"       census rows taken from the heap: {blocks} block(s) of 16")

    rx = [int(x) for x in re.findall(r"\[stats\] CAN rx: (\d+)", log)]
    check(len(rx) > 3 and rx[-1] > rx[0] and (rx[-1] - rx[0]) / (5 * (len(rx) - 1)) > 500,
          "frames keep arriving",
          f"{(rx[-1] - rx[0]) / (5 * (len(rx) - 1)):.0f} a second" if len(rx) > 3 else "")

    for line in re.findall(r"learner: (0x[0-9A-F]{4} found in .*?) - confirming", log):
        print("       " + line)
    for line in re.findall(r"signal '(learned [0-9A-F]{4}' \(0x[0-9A-F]+\) (?:VERIFIED|REJECTED)[^\r\n]*)", log):
        print("       " + line)
    found = set(re.findall(r"learner: (0x[0-9A-F]{4}) found in", log))
    verified = re.findall(r"signal 'learned ([0-9A-F]{4})' \(0x[0-9A-F]+\) VERIFIED", log)
    # A recorded drive is what it is: its slow values may not move far enough to be confirmed.
    # With a settings file, its learned signals already cover what the ECU offers (and with
    # another car's file their identifiers are not on this bus): nothing new need be learned.
    learned = f"found {len(found)}, verified {len(set(verified))}: " + " ".join(sorted(set(verified)))
    if a.settings:
        print(f"       learned (the settings' own signals cover the ECU's values): {learned}")
    elif kept:
        print(f"       learned now (an earlier run's learned signals already cover what it found): {learned}")
    else:
        check(len(set(verified)) >= (2 if a.replay else 3), "values learned from the bus and verified against the ECU",
              learned)
    rejected = re.findall(r"REJECTED", log)
    print(f"       rejected by the verifier: {len(rejected)}")

    heap = re.findall(r"heap: (\d+) \(lowest (\d+), largest block (\d+)\)", log)
    if heap:
        h = heap[-1]
        print(f"       heap at the end {int(h[0]) // 1024} KB, lowest {int(h[1]) // 1024} KB, "
              f"largest block {int(h[2]) // 1024} KB   (no Wi-Fi in QEMU: its share is not in this)")
        if a.upload:                             # taken on purpose, down to 16 KB
            print("       (--upload: the heap was run low on purpose)")
        else:
            check(int(h[1]) > 20 * 1024, "the heap never ran low", f"lowest {int(h[1])} bytes")

    if a.profile:
        profile_report(log, os.path.join(build_dir, "firmware.elf"), a.seconds - 8)

    if a.readers:
        rd = re.findall(r"\[read \] (\d+) passes \| (.*?) \| (\d+) inconsistencies(.*?) \| stack left (\d+)", log)
        check(rd and int(rd[-1][0]) > a.seconds * 20 and int(rd[-1][2]) == 0,
              "the tables read from the other core all along: all consistent",
              f"{rd[-1][0]} passes, {rd[-1][1]}{rd[-1][3]}" if rd else "no [read ] line")

    if a.settings:
        m = re.search(r"\[qemu \] the car's settings applied as the portal's upload does: (\w+) \((\d+) signals\)", log)
        import json
        want_sig = len(json.load(open(a.settings)).get("signals", []))
        check(m and m.group(1) == "saved" and int(m.group(2)) == want_sig,
              "the settings given applied and saved (not an older file)",
              f"{m.group(2)} of {want_sig} signals" if m else "")
        saves = len(re.findall(r"config: saved", log))
        # "wrote N of M bytes": the document changed under the save (config_doc_snapshot)
        fails = re.findall(r"config: .*(?:fail|could not|not saved|wrote \d+ of \d+ bytes)[^\r\n]*", log, re.I)
        check(not fails, "every settings save reached the flash",
              f"{saves} saves" + (", " + fails[0] if fails else ""))
    for line in re.findall(r"log: [^\r\n]*(?:partition|formatted|moved)[^\r\n]*", log)[:4]:
        print("       " + line.strip())
    opened = re.findall(r"log: recording [^\r\n]*", log)
    closed = re.findall(r"log: \S+ closed, \d+ rows[^\r\n]*", log)
    rotated = re.findall(r"log: deleted \S+ to make room", log)
    logerr = re.findall(r"log: [^\r\n]*(?:fail|could not|cannot|space full)[^\r\n]*", log, re.I)
    if opened or logerr:
        print(f"       drive log: {len(opened)} opened ({opened[0][5:].strip() if opened else ''}), "
              f"{len(closed)} closed, {len(rotated)} deleted to make room")
        dl = re.findall(r"\[dlog \] ([^\r\n]*)", log)
        if dl:
            print(f"       drive log at the end: {dl[-1]}")
        for line in logerr[:3]:
            print("       " + line.strip())

    stacks = re.findall(r"\[stack\] least left of size:(.*)", log)
    if stacks:
        last = re.findall(r"(\w+) (\d+)/(\d+)", stacks[-1])
        low = min(last, key=lambda t: int(t[1]))
        print("       least stack left: " + ", ".join(f"{n} {f}/{s}" for n, f, s in last))
        check(int(low[1]) >= 1024, "every task kept 1 KB of stack or more", f"least: {low[0]} {low[1]} bytes")
        if a.blackbox:
            rr = [t for t in last if t[0] == "rawrec"]
            check(rr and int(rr[0][2]) == 6144, "the recorder's stack watched (6 KB with a black box)",
                  f"{rr[0][1]}/{rr[0][2]} left after the save" if rr else "not in the list")
    else:
        m2 = re.findall(r"least stack left (\d+) B \((\w+)\)", log)
        if m2:
            print(f"       least stack left (this version reports one task only): {m2[-1][1]} {m2[-1][0]}")
            check(int(m2[-1][0]) >= 1024, "the watched tasks kept 1 KB of stack or more")

    print("PASSED" if ok else "FAILED")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
