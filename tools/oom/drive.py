"""Sweeps the failing allocation over render::render / render::octaveSpans / the note editor's patch (NazoriOomTest) and
classifies each run.

    python tools/oom/drive.py render 0 1 9            # what, mode, threads, step
    python tools/oom/drive.py render 0 4 19 --formant # 4 threads; a plan with a formant curve
    python tools/oom/drive.py octave 0 1 3
    python tools/oom/drive.py region 1 1 23           # mode 1: the k-th allocation and every later one fail
    python tools/oom/drive.py all [PART]              # the sweeps of ALL below (PART 1/3, 2/3 ..: a share of them)

what: render | octave | region (regionFor, cutSubTake, render, splice).  mode 0: the k-th allocation fails once; 1: the
k-th and every later one.  threads: RunOptions::numThreads.  step: every step-th allocation index is tried (plus the
first 40 and the last); 1 = all.  Options: --exe PATH (default build/Release/NazoriOomTest.exe; or the environment
variable NAZORI_OOMTEST), --seconds S (the built-in take, default 12), --jobs J (parallel runs, default 6), --channels C,
--context S, --formant, --in FILE (a render input instead of the built-in take).

A run passes if it ends in a clean outOfMemory (status 2), or in ok (status 0) with exactly the reference output
(a failed allocation the call can do without: a thread that could not be started, a sort's temporary buffer).
Everything else fails the sweep: a crash, ok with another output, 'cancelled' (status 3; the flag is never set
here), a failed patch that has touched the published samples (status 99), any other status.  Exit code 0 only if every
run of every sweep passed.
"""
import collections
import os
import re
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent.parent                    # nazori/plugin
STEREO = ["--channels", "2", "--context", "0.75"]
# what, mode, threads, step, further arguments
ALL = [("render", 0, 1, 9, []), ("render", 0, 4, 19, []), ("octave", 0, 1, 3, []), ("render", 1, 1, 23, []),
       ("render", 0, 1, 11, ["--formant"]), ("render", 0, 4, 29, ["--formant", *STEREO]), ("region", 0, 1, 7, []),
       ("region", 0, 4, 19, ["--formant", *STEREO]), ("region", 1, 1, 23, [])]


def find_exe(arg):
    for cand in (arg, os.environ.get("NAZORI_OOMTEST"), ROOT / "build" / "Release" / "NazoriOomTest.exe",
                 ROOT / "build" / "NazoriOomTest.exe", ROOT / "build" / "NazoriOomTest"):
        if cand and Path(cand).exists():
            return str(cand)
    raise FileNotFoundError("NazoriOomTest not found (build the target NazoriOomTest, or pass --exe)")


def sweep(exe, what, mode, threads, step, seconds, jobs, extra):
    def run(k):
        p = subprocess.run([exe, what, str(mode), str(k), str(threads), str(seconds), *extra], capture_output=True,
                           text=True, timeout=600)
        m = re.search(r"status=(-?\d+) allocs=(\d+) hash=(\w+)", p.stdout)
        return k, p.returncode & 0xffffffff, (int(m.group(1)), int(m.group(2)), m.group(3)) if m else None, \
            p.stdout.strip()

    _, code, ref, line = run(0)
    print("reference:", line, flush=True)
    if code != 0 or ref is None or ref[0] != 0:
        print("  the reference run itself failed")
        return {"FAILED: no reference": 1}, 1
    A, H = ref[1], ref[2]
    ks = sorted(set(list(range(1, min(A, 40) + 1)) + list(range(1, A + 1, max(1, step))) + [A]))
    cat = collections.Counter()
    examples = collections.defaultdict(list)
    with ThreadPoolExecutor(jobs) as ex:
        for k, code, r, line in ex.map(run, ks):
            if code != 0 or r is None:
                c = f"CRASH exit {code:#x}"
            elif r[0] == 2:
                c = "clean: status outOfMemory"
            elif r[0] == 0 and r[2] == H:
                c = "ok, output identical to the reference"
            elif r[0] == 0:
                c = "SILENT: status ok, output differs from the reference"
            elif r[0] == 3:
                c = "CANCELLED without the flag (status 3)"
            else:
                c = f"OTHER status {r[0]}"
            cat[c] += 1
            if len(examples[c]) < 6:
                examples[c].append(k)
    label = f"{what} mode={'fail once' if str(mode) == '0' else 'fail from k on'} threads={threads} {' '.join(extra)}".rstrip()
    print(f"{label}: {len(ks)} failing-allocation indices of {A}")
    bad = 0
    for c, nn in sorted(cat.items()):
        ok = c.startswith("clean") or c.startswith("ok,")
        bad += 0 if ok else nn
        print(f"  {nn:6d}  {c}   (e.g. k = {examples[c]})")
    print(f"  -> {'PASS' if bad == 0 else 'FAIL'}: {bad} runs that are neither a clean outOfMemory nor ok and identical",
          flush=True)
    return dict(cat, _label=label, _indices=len(ks), _allocations=A), bad


def main(argv):
    opts = {"--exe": None, "--seconds": "12", "--jobs": "6"}
    extra = []
    pos = []
    i = 0
    while i < len(argv):
        if argv[i] in opts and i + 1 < len(argv):
            opts[argv[i]] = argv[i + 1]
            i += 2
        elif argv[i] in ("--channels", "--context", "--in") and i + 1 < len(argv):
            extra += argv[i:i + 2]
            i += 2
        elif argv[i] == "--formant":
            extra.append(argv[i])
            i += 1
        else:
            pos.append(argv[i])
            i += 1
    exe = find_exe(opts["--exe"])
    if pos and pos[0] == "all":
        i, of = (int(v) for v in pos[1].split("/")) if len(pos) > 1 else (1, 1)
        runs = ALL[i - 1::of]
    elif len(pos) >= 4:
        runs = [(pos[0], int(pos[1]), int(pos[2]), int(pos[3]), extra)]
    else:
        print(__doc__)
        return 2
    total_bad = 0
    for what, mode, threads, step, more in runs:
        _, bad = sweep(exe, what, mode, threads, step, opts["--seconds"], int(opts["--jobs"]), more)
        total_bad += bad
    print(f"== allocation-failure sweeps: {'all passed' if total_bad == 0 else f'{total_bad} runs FAILED'}")
    return 0 if total_bad == 0 else 1


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
