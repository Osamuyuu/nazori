"""Peak memory of render::render / render::octaveSpans and of a region patch (regionFor, cutSubTake, render of the
sub-take) against render::estimateRenderBytes / estimateOctaveSpansBytes.

    python tools/oom/memcheck.py                       # the built-in takes (durations, rates, channels, context, threads)
    python tools/oom/memcheck.py --in a.nzd b.nzd      # also render inputs of tools/parity (e.g. the 5-minute take)
    python tools/oom/memcheck.py --before OLD.exe      # also the bytes of another build of the tool (before / after)

NazoriOomTest counts the bytes every allocation of the call asked for and reports the largest total that was live at
one moment (peak_bytes: the library's own working memory plus the output; the caller's arrays are not in it), next to
the estimate for the same call. A row passes if the estimate is not below the measured peak and not more than
MAX_OVER times it (takes of at least MIN_SECONDS; shorter ones, and calls whose estimate is within SMALL_BYTES of the
peak, only need estimate >= peak: fixed costs dominate).
Options: --exe PATH (default build/Release/NazoriOomTest.exe, or NAZORI_OOMTEST), --quick (fewer rows).
Exit code 0 if every row passed.
"""
import os
import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent.parent
MAX_OVER = 1.35
MIN_SECONDS = 10.0
SMALL_BYTES = 1 << 20


def find_exe(arg):
    for cand in (arg, os.environ.get("NAZORI_OOMTEST"), ROOT / "build" / "Release" / "NazoriOomTest.exe",
                 ROOT / "build" / "NazoriOomTest.exe", ROOT / "build" / "NazoriOomTest"):
        if cand and Path(cand).exists():
            return str(cand)
    raise FileNotFoundError("NazoriOomTest not found (build the target NazoriOomTest, or pass --exe)")


def run(exe, what, threads, seconds=None, extra=()):
    args = [exe, what, "0", "0", str(threads)] + ([str(seconds)] if seconds is not None else []) + list(extra)
    p = subprocess.run(args, capture_output=True, text=True, timeout=1800)
    m = re.search(r"status=(-?\d+) .*peak_bytes=(-?\d+) est_bytes=(-?\d+) samples=(\d+) channels=(\d+)", p.stdout)
    if p.returncode != 0 or not m:
        return None
    return dict(status=int(m.group(1)), peak=int(m.group(2)), est=int(m.group(3)), n=int(m.group(4)),
                C=int(m.group(5)))


def main(argv):
    exe_arg, before, files, quick = None, None, [], False
    i = 0
    while i < len(argv):
        if argv[i] == "--exe":
            exe_arg = argv[i + 1]
            i += 2
        elif argv[i] == "--before":
            before = argv[i + 1]
            i += 2
        elif argv[i] == "--quick":
            quick = True
            i += 1
        elif argv[i] == "--in":
            i += 1
            while i < len(argv) and not argv[i].startswith("--"):
                files.append(argv[i])
                i += 1
        else:
            print(__doc__)
            return 2
    exe = find_exe(exe_arg)
    rows = []
    # (label, seconds, extra arguments, thread counts[, calls])
    cases = [("44.1 kHz mono", s, [], (1, 4)) for s in ((3, 12, 60) if quick else (1, 3, 12, 60, 180))]
    cases += [(f"{sr // 1000} kHz mono", 30, ["--sr", str(sr)], (1,)) for sr in (8000, 16000, 96000, 192000)]
    cases += [(f"44.1 kHz, {c} channels", 30, ["--channels", str(c)], (1, 4)) for c in (2, 3, 6)]
    cases += [("44.1 kHz mono, 0.75 s context", 30, ["--context", "0.75"], (1,)),
              ("48 kHz stereo, 0.75 s context", 30, ["--sr", "48000", "--channels", "2", "--context", "0.75"], (1, 8)),
              # the output window: a quarter of the take; head and tail margins of 0.5 s; far outside
              ("window: second quarter", 60, ["--window", str(15 * 44100), str(15 * 44100)], (1,)),
              ("window: take +- 0.5 s", 60, ["--window", str(-22050), str(61 * 44100)], (1,)),
              ("window: empty", 60, ["--window", "0", "0"], (1,)),
              # content moved out of the window (lost-energy sums), the identity plan, options
              ("plan moved by +3 s", 60, ["--offset", "3"], (1,)),
              ("plan moved by -40 s", 60, ["--offset", "-40"], (1,)),
              ("identity plan", 60, ["--identity"], (1,)),
              ("identity plan, stereo, context", 60, ["--identity", "--channels", "2", "--context", "0.75"], (1,)),
              ("no LF split", 60, ["--opt", "lf_split_hz=0"], (1,)),
              ("no level match, no mark check", 60, ["--opt", "level_match=0", "--opt", "check_marks=0"], (1,)),
              ("fd_half 64", 60, ["--opt", "fd_half=64"], (1,)),
              ("wsola hop 2 ms", 60, ["--opt", "wsola_hop_s=0.002"], (1,)),
              # the harmonics' models; a formant curve; region patches
              ("harmonics up to 20 kHz", 60, ["--opt", "harm_fmax_hz=20000"], (1,), ("render",)),
              ("no harmonics", 60, ["--opt", "harm_fix=0"], (1,), ("render",)),
              ("all grains, no added marks", 60, ["--opt", "hf_split_hz=0", "--opt", "extend_marks=0"], (1,), ("render",)),
              ("formant curve", 60, ["--formant"], (1, 4, 14), ("render", "region")),
              ("formant curve, stereo, 0.75 s context", 30, ["--formant", "--channels", "2", "--context", "0.75"], (1, 8),
               ("render", "region")),
              ("region of 44.1 kHz mono", 60, [], (1, 4), ("region",)),
              ("region of 96 kHz stereo", 30, ["--sr", "96000", "--channels", "2"], (1, 4), ("region",))]
    bad = 0
    print(f"{'take':38s} {'what':7s} thr {'samples':>10s} {'peak bytes':>13s} {'/sample':>8s} {'estimate':>13s} "
          f"{'est/peak':>8s}" + ("  before: peak  /sample" if before else ""))
    both = ("render", "octave")
    todo = [(c[0], c[1], c[2], th, None, c[4] if len(c) > 4 else both) for c in cases for th in c[3]]
    todo += [(Path(f).name, None, ["--in", f], th, f, both) for f in files for th in (1, 4)]
    worst = [10.0, 0.0]
    for lab, s, ex, th, f, calls in todo:
        for what in calls:
            r = run(exe, what, th, s if f is None else None, ex)
            if r is None or r["status"] != 0:
                print(f"{lab:38s} {what:7s} {th:3d}  FAILED to run")
                bad += 1
                continue
            frames = r["n"]
            ratio = r["est"] / max(r["peak"], 1)
            seconds = s if s is not None else MIN_SECONDS
            small = r["est"] - r["peak"] <= SMALL_BYTES          # e.g. a call that returns at once
            ok = r["est"] >= r["peak"] and (seconds < MIN_SECONDS or ratio <= MAX_OVER or small)
            if seconds >= MIN_SECONDS and not small:
                worst = [min(worst[0], ratio), max(worst[1], ratio)]
            line = (f"{lab:38s} {what:7s} {th:3d} {frames:10d} {r['peak']:13d} {r['peak'] / max(frames, 1):8.1f} "
                    f"{r['est']:13d} {ratio:8.3f}")
            if before:
                b = run(before, what, th, s if f is None else None, ex)
                line += f"  {b['peak']:13d} {b['peak'] / max(frames, 1):8.1f}" if b else "  (failed)"
            print(line + ("" if ok else "   FAIL"), flush=True)
            bad += 0 if ok else 1
            rows.append((lab, what, th, r))
    print(f"estimate / measured peak over the takes of at least {MIN_SECONDS:g} s: {worst[0]:.3f} .. {worst[1]:.3f} "
          f"(required: >= 1 and <= {MAX_OVER})")
    print(f"== memory estimates: {'all rows passed' if bad == 0 else f'{bad} rows FAILED'}")
    return 0 if bad == 0 else 1


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
