#!/usr/bin/env python3
"""What the master costs the real chip: every instruction the emulated ESP32-S3 runs in a
short window, counted by task, function and source line, and the fetches from the flash
that the chip's code cache would need for it.

    export QEMU_ESP32S3=/path/to/qemu/bin/qemu-system-xtensa
    python master/test_qemu/trace.py --replay drive.log --settings cfg.json
    python master/test_qemu/trace.py ... --task twai_rx --task broadcast     # their functions
    python master/test_qemu/trace.py ... --function censusAdd                # by source line
    python master/test_qemu/trace.py ... --keep now.trace                    # ...and again without a run:
    python master/test_qemu/trace.py --trace now.trace --function storeDecoded
    python master/test_qemu/trace.py ... --src ../other-checkout/master      # another version

Why this and not a clock: QEMU's own time says little about the chip's. A read of a
register, a lock or a call costs it a hundred times an addition, and the flash nothing at
all - and on the chip a miss of the code cache (16 KB for both cores, 8 ways, 32-byte
lines) is a microsecond, as long as 180 instructions. So the instructions are counted,
the cache is modelled, and the estimate is 1.3 cycles an instruction and 240 a miss at
240 MHz. Not in it: Wi-Fi (there is none here, and its code wants the same cache), the
data cache (the learner's tables in PSRAM), the wait for a peripheral's register.

How: QEMU writes down every block of code it runs (its exec,in_asm log, switched on from
its console once the master is up), which makes it hundreds of times slower - so the
clock it sees is slowed as much meanwhile, by a library put in front of clock_gettime(),
and the firmware keeps up with it as it would on the chip.
"""
import argparse
import collections
import mmap
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import time

import run

CYCLES_INSTR, CYCLES_MISS, HZ = 1.3, 240, 240e6

SLOW_CLOCK = r"""
#define _GNU_SOURCE
#include <dlfcn.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdint.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>
/* The monotonic clock at the speed the file $CLOCK_SPEED holds (a double; 1 = real time). */
static int (*real_gettime)(clockid_t, struct timespec *);
static volatile double *speed;
static double now_at = 1;
static int64_t from_real, from_seen;
static pthread_mutex_t mux = PTHREAD_MUTEX_INITIALIZER;
__attribute__((constructor)) static void start(void) {
    real_gettime = dlsym(RTLD_NEXT, "clock_gettime");
    const char *path = getenv("CLOCK_SPEED");
    int fd = path ? open(path, O_RDONLY) : -1;
    if (fd < 0) return;
    void *m = mmap(0, 4096, PROT_READ, MAP_SHARED, fd, 0);
    if (m != MAP_FAILED) speed = m;
    close(fd);
}
int clock_gettime(clockid_t id, struct timespec *ts) {
    if (!real_gettime) real_gettime = dlsym(RTLD_NEXT, "clock_gettime");
    int r = real_gettime(id, ts);
    if (r || id != CLOCK_MONOTONIC || !speed) return r;
    int64_t t = ts->tv_sec * 1000000000LL + ts->tv_nsec;
    pthread_mutex_lock(&mux);
    if (!from_real) from_real = from_seen = t;
    double want = *speed;
    if (want != now_at) {
        from_seen += (int64_t)((t - from_real) * now_at);
        from_real = t;
        now_at = want;
    }
    int64_t seen = from_seen + (int64_t)((t - from_real) * now_at);
    pthread_mutex_unlock(&mux);
    ts->tv_sec = seen / 1000000000LL;
    ts->tv_nsec = seen % 1000000000LL;
    return 0;
}
"""


def record(build_dir, out, at_s, ms, slower, project):
    """Boot the image, and @p at_s seconds later write down what it runs for @p ms of its time."""
    work = tempfile.mkdtemp(prefix="qemu_trace_")
    try:
        lib = os.path.join(work, "slow.so")
        subprocess.run([shutil.which("cc") or "gcc", "-O2", "-shared", "-fPIC", "-x", "c", "-", "-o", lib,
                        "-ldl", "-lpthread"], input=SLOW_CLOCK, text=True, check=True)
        clock = os.path.join(work, "clock")
        with open(clock, "wb") as f:
            f.write(struct.pack("d", 1.0).ljust(4096, b"\0"))
        fd = os.open(clock, os.O_RDWR)
        view = mmap.mmap(fd, 4096)
        flash, uart = os.path.join(work, "flash.bin"), os.path.join(work, "uart.log")
        for _ in range(5):                       # QEMU itself now and then dies early in a boot
            view[0:8] = struct.pack("d", 1.0)
            run.image(build_dir, flash, None, project)
            q = subprocess.Popen(
                [run.find_qemu(), "-nographic", "-machine", "esp32s3", "-m", "8M", "-global",
                 "ssi_psram.is_octal=true", "-drive", f"file={flash},if=mtd,format=raw", "-serial", f"file:{uart}",
                 "-monitor", "stdio", "-display", "none"], stdin=subprocess.PIPE, stdout=subprocess.DEVNULL,
                stderr=subprocess.DEVNULL, env=dict(os.environ, LD_PRELOAD=lib, CLOCK_SPEED=clock))
            until = time.time() + at_s
            while time.time() < until and q.poll() is None:
                time.sleep(0.1)
            if q.poll() is None:
                break
            print("   QEMU itself crashed (an emulator fault) - running it again")
        else:
            sys.exit("QEMU did not stay up")

        def console(line):
            q.stdin.write((line + "\n").encode())
            q.stdin.flush()

        view[0:8] = struct.pack("d", 1.0 / slower)
        time.sleep(0.1)
        console("logfile " + out)
        console("log exec,in_asm,nochain")
        time.sleep(ms * slower / 1000)
        console("log none")
        time.sleep(0.3)
        q.kill()
        q.wait()
        with open(uart, errors="replace") as f:
            log = f.read()
        if len(re.findall(r"^rst:0x", log, re.M)) != 1 or "Guru Meditation" in log:
            sys.exit("the firmware restarted:\n" + log[-1500:])
    finally:
        shutil.rmtree(work, ignore_errors=True)


# What names a task in a stretch of its code; anything else is told by its neighbours.
TASKS = {"twaiRxTask": "twai_rx", "obdPollTask": "obd_poll", "broadcastTask": "broadcast",
         "housekeepingTask": "housekeep", "busGuardTask": "busguard", "loopTask": "loopTask", "loop": "loopTask",
         "ssm2Task": "ssm2", "ssm2PollOnce": "ssm2", "prepareBatch": "learner", "commitAnalog": "learner",
         "sampleAnalog": "learner", "discover": "learner", "work": "learner", "recTask": "rawrec",
         "movePages": "rawrec", "elmTask": "elm327", "elmSerialRead": "elm327", "logTask": "drivelog",
         "codesTask": "codes", "prvIdleTask": "idle", "esp_vApplicationIdleHook": "idle", "timer_task": "esp_timer",
         "ipc_task": "ipc", "prvTimerTask": "timers"}


class Trace:
    """The log read once: how often each block ran, on which core, and in which task."""

    def __init__(self, path, elf):
        self.elf = elf
        self.name, starts = run.namer(elf)
        starts = set(starts)
        self.blocks = {}                         # start -> addresses of its instructions
        self.count = collections.Counter()       # address -> times run
        self.instr = collections.Counter()       # (task, function) -> instructions
        self.miss = collections.Counter()        # (task, function) -> fetches from the flash
        self.miss_at = collections.Counter()     # first address of the line fetched
        self.calls = collections.Counter()       # function -> times entered
        cache = [[] for _ in range(16384 // 32 // 8)]
        info, at, stretch = {}, [None, None], [[], []]
        block = first = cut = None

        def account(core, upto=None):
            if at[core] is None:
                return
            pc, ins, lines, fn = at[core]
            if upto is not None and upto in ins:
                ins = ins[:ins.index(upto)]
            missed = 0
            for line in lines:
                ways = cache[line % len(cache)]
                if line in ways:
                    if ways[-1] != line:
                        ways.remove(line)
                        ways.append(line)
                    continue
                missed += 1
                self.miss_at[max(pc, line << 5)] += 1
                ways.append(line)
                if len(ways) > 8:
                    ways.pop(0)
            for a in ins:
                self.count[a] += 1
            stretch[core].append((fn, len(ins), missed))

        def close(core):                         # the scheduler goes to another task
            seen = {fn for fn, _, _ in stretch[core]}
            task = next((TASKS[fn] for fn, _, _ in stretch[core] if fn in TASKS), None)
            if task is None:
                task = ("learner" if seen & {"task", "lookup", "welfordAdd"} else
                        "ssm2" if any("ssm2" in fn.lower() for fn in seen) else "(others)")
            for fn, n, missed in stretch[core]:
                self.instr[task, fn] += n
                self.miss[task, fn] += missed
            stretch[core].clear()

        with open(path, errors="replace") as f:
            for l in f:
                if l.startswith("Trace "):
                    core, pc = int(l[6] == "1"), int(l.split("/", 2)[1], 16)
                    block = None
                    account(core, cut if pc == cut else None)
                    if pc == cut:
                        cut = None
                    if pc not in info:
                        ins = self.blocks.get(pc, [pc])
                        flash = 0x42000000 <= pc < 0x44000000
                        info[pc] = (pc, ins, range(pc >> 5, ((ins[-1] + 2) >> 5) + 1) if flash else (),
                                    self.name(pc))
                    at[core] = info[pc]
                    if pc in starts:
                        self.calls[info[pc][3]] += 1
                        if info[pc][3] == "vTaskSwitchContext":
                            close(core)
                elif l.startswith("IN:"):
                    block, first = [], None
                elif block is not None and l.startswith("0x"):
                    a = int(l[2:10], 16)
                    if first is None:
                        first = a
                        self.blocks[a] = block
                        info.pop(a, None)
                    block.append(a)
                elif l.startswith("cpu_io_recompile"):      # the block before was left at this address
                    cut = int(l.rsplit(None, 1)[1], 16)
        for core in (0, 1):
            close(core)
        self.ms = self.calls["xTaskIncrementTick"] / 2 or 1   # each core's tick, 1000 a second

    def lines(self, function):
        """A function's instructions by source line, inlined code to where it is written."""
        a2l = os.path.join(run.PIO_HOME, "packages", "toolchain-xtensa-esp32s3", "bin", "xtensa-esp32s3-elf-addr2line")
        mine = sorted(a for a in self.count if self.name(a) == function)
        if not mine:
            return []
        out = subprocess.run([a2l, "-e", self.elf] + ["0x%x" % a for a in mine], capture_output=True,
                             text=True).stdout.splitlines()
        by = collections.Counter()
        for a, where in zip(mine, out):
            by[re.sub(r" \(.*", "", where)] += self.count[a]
        return by.most_common()


def percent(instr, misses, ms):
    return (instr * CYCLES_INSTR + misses * CYCLES_MISS) / ms * 1000 / HZ * 100


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--replay", metavar="LOG", help="a recorded drive (candump), as run.py takes it")
    ap.add_argument("--settings", metavar="JSON", help="the car's settings file")
    ap.add_argument("--src", metavar="DIR", help="another checkout's master/")
    ap.add_argument("--at", type=float, default=14, help="seconds after the boot (14: the bus has settled)")
    ap.add_argument("--ms", type=float, default=400, help="how long, in the master's own time")
    ap.add_argument("--slower", type=float, default=90, help="how much slower the clock runs meanwhile")
    ap.add_argument("--keep", metavar="FILE", help="keep the trace (100 MB or so), and the firmware beside it")
    ap.add_argument("--trace", metavar="FILE", help="look into a kept one: no build, no run")
    ap.add_argument("--task", action="append", default=[], help="its functions (may be repeated)")
    ap.add_argument("--function", action="append", default=[], help="its source lines (may be repeated)")
    ap.add_argument("--top", type=int, default=25)
    a = ap.parse_args()

    tmp = None
    if a.trace:
        path, elf = a.trace, a.trace + ".elf"
    else:
        project = run.HERE
        if a.src:
            project = os.path.join(os.path.abspath(a.src), "test_qemu")
            os.makedirs(os.path.join(project, "shim"), exist_ok=True)
            for f in ("platformio.ini", "partitions_qemu.csv", os.path.join("shim", "qemu_shim.cpp")):
                if os.path.abspath(project) != run.HERE:
                    shutil.copy(os.path.join(run.HERE, f), os.path.join(project, f))
        shim = os.path.join(project, "shim")
        if a.settings:
            shutil.copy(a.settings, os.path.join(shim, "settings.json"))
        if a.replay:
            run.convert_log(a.replay, os.path.join(shim, "replay.bin"))
        run.forget_shim(project)
        build_dir = run.build(project, 0, False, a.replay, a.settings, psram=True)
        tmp = tempfile.mkdtemp(prefix="qemu_trace_")
        path = os.path.abspath(a.keep) if a.keep else os.path.join(tmp, "trace")
        elf = path + ".elf"
        shutil.copy(os.path.join(build_dir, "firmware.elf"), elf)
        record(build_dir, path, a.at, a.ms, a.slower, project)

    t = Trace(path, elf)
    frames = t.calls["rawRecRx"]
    print(f"   {t.ms:.0f} ms of the master's time, {frames} CAN frames; per cent of one core at 240 MHz "
          f"({CYCLES_INSTR} cycles an instruction, {CYCLES_MISS} a fetch from the flash)")
    tasks = collections.Counter()
    missed = collections.Counter()
    for (task, fn), n in t.instr.items():
        tasks[task] += n
        missed[task] += t.miss[task, fn]
    for task, n in sorted(tasks.items(), key=lambda kv: -percent(kv[1], missed[kv[0]], t.ms)):
        print(f"     {task:<12} {percent(n, missed[task], t.ms):5.2f} %   {n / t.ms / 1000:7.2f} M instructions a second, "
              f"{missed[task] / t.ms * 1000:6.0f} fetches")
    work = [k for k in tasks if k not in ("idle", "(others)")]
    print(f"     {'its tasks':<12} {sum(percent(tasks[k], missed[k], t.ms) for k in work):5.2f} %")
    for task in a.task:
        per, unit = (frames, "a CAN frame") if task == "twai_rx" and frames else (t.ms, "a millisecond")
        print(f"   {task}, {unit}: {tasks[task] / per:.0f} instructions, {missed[task] / per:.1f} fetches")
        mine = [(fn, n) for (k, fn), n in t.instr.items() if k == task]
        for fn, n in sorted(mine, key=lambda x: -(x[1] * CYCLES_INSTR + t.miss[task, x[0]] * CYCLES_MISS))[:a.top]:
            print(f"     {n / per:8.1f} instructions {t.miss[task, fn] / per:6.2f} fetches   {fn[:80]}")
    for fn in a.function:
        rows = t.lines(fn)
        calls = t.calls[fn]
        print(f"   {fn}: {sum(n for _, n in rows) / (calls or 1):.0f} instructions "
              + (f"each of {calls} calls" if calls else "in all (never entered in the window)"))
        for where, n in rows[:a.top]:
            f, _, line = where.partition(":")
            text = ""
            if line.isdigit() and os.path.exists(f):
                with open(f, errors="replace") as src:
                    text = src.read().split("\n")[int(line) - 1].strip()[:90]
            print(f"     {n / (calls or 1):8.1f}   {os.path.basename(where):<24} {text}")
    if tmp:
        shutil.rmtree(tmp, ignore_errors=True)
    return 0


if __name__ == "__main__":
    sys.exit(main())
