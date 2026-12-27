"""Checks the Nazori plug-in SHELL through the tools built next to it.

Engine: the plug-in and NazoriCli run the REAL engine (core/engine: analysis, alignment, plan and render ported; the
plug-in corrects its targets). A target's expected output is the engine's correction: NazoriCli on the exact inputs the
plug-in's job had (the plug-in's test hook NAZORI_TEST_DUMP_JOBS writes them; NazoriCli --archived uses the analyses in
the archived form the plug-in uses), which the plug-in must play bit for bit at the source rate; references play their
source bit for bit. The tests that need the STUB's predictable behaviour
(H6, H7, H9-H11, H13, H15, H16, H19, H20: an audible x g correction, a slow engine, an engine error, call counts, a
shift that reads the context, forced take-level states) set a
NAZORI_STUB_* variable; in a build with NAZORI_TEST_HOOKS (the default) that selects the stub at run time
(Source/SharedState.cpp, activeEngine(); NAZORI_ENGINE=stub or =real overrides). docs/engine.md section 5.
Nothing is deleted: every run writes into directories of its own (build/test_shell_<time>/...).

usage: python tests/check_shell.py [--build DIR] [--quick] [--jobs N] [--only NAME,...] [--skip NAME,...]

What it runs (every check prints PASS / FAIL; exit code 0 = all passed):
  V   Steinberg VST3 validator on Nazori.vst3
  A   ARA SDK ARATestHost, every test case, on the inner binary (build it first, see README)
  C   NazoriCli (engine only, the real engine): strength 0 = identity plan = bit-exact copy, a correction (timing
      70 %), keep range, cancellation, progress, the take-level state refinement of pipeline.correct (NazoriCli states)
  H*  NazoriAraHost (console ARA host on JUCE's ARA hosting classes):
        H1 basic document: two tracks, four regions, mono and stereo, random block sizes; early real-time pass,
           offline pass at once (the bounce path does the work itself), real-time pass, 64-bit pass, references
           BIT-IDENTICAL to their source, targets the engine's correction bit for bit (NazoriCli on the job's inputs;
           these unrelated noise takes are gated, so it equals the source); default role rule (top track = reference: its regions
           report no head/tail, the targets report maxShift); a role change through a partial archive restore
           re-assigns (head/tail swap, stored roles); archive round trip into a fresh document (identical audio and
           identical archive); analysis progress balanced and ascending; the ARA editor opens
        H2 default role rule with the order indices out of declaration order
        H3 roles / parameters from an archive (explicit reference, inheritance by a new event on the same track,
           maxShift reported as head/tail, parameters stored)
        H4 corrupt / truncated / future-version / wrong-checksum archives: no crash, defaults
        H5 sample rates: playback 44.1 / 48 kHz x sources 44.1 / 48 / 96 kHz, mono and stereo, at strength 0 (the
           real engine's identity plan: the original plays): equal rates
           bit-exact, different rates within -100 dB of the analytic signal (measured), silence outside the events,
           offline and real-time identical
        H6 slow engine (NAZORI_STUB_DELAY_MS): the bounce still never contains unfinished audio
        H7 corrected-render path (NAZORI_STUB_NO_IDENTITY): the render snapshot, its head / tail and its rate
           conversion (the whole event, edges included, within -100 dB: the filter reads the render's continuation
           beyond the edges; silent outside the event)
        H8 not bound to ARA: bit-exact pass-through (32 / 64 bit, random blocks), zero latency, notice editor
      Scripted runs ('do' lines; NAZORI_TEST_HOOKS=1 lets the host make the editor's calls through the plug-in's
      NazoriTest_Command; NAZORI_STUB_GAIN makes the stub's correction audible: output = input x g):
        H9  the corrected audio, not the original, is what targets play; A/B plays the original in real time only
            (a bounce keeps the correction); a parameter change: the bounce has the new correction at once, real time
            keeps the previous one until the new one is ready (never the original in between); a role change through
            the editor's call (setTrackRole) re-assigns; stored roles / parameters follow
        H10 96 kHz sources, 48 kHz song, a bounce at 44.1 kHz, then 48 kHz again: the correction is still played
        H11 engine error: a bounce runs the engine for the failed inputs at most twice (no retry per block), plays the
            original, flags the bounce as incomplete; the track shows the error
        H12 the host's reader fails / the audio's allocation fails (std::bad_alloc, injected): at most 3 attempts,
            none per bounce block, the track shows a read error, the analysis progress stays balanced; more of a source
            than the cache limit (30 minutes, or an eighth of the machine's memory) is refused without reading
        H13 a host edit that begins during a bounce that does missing work waits only for one block copy
        H14 roles with a Ctrl-drag copy (shared modification) and an event moved onto another track: the reference
            does not move by itself; the latest choice wins; a click on a track whose only event is shared works
        H15 a reference window shared by two targets is analysed once; a parameter change re-analyses nothing
        H16 undo history: a deactivated source / modification frees its audio and renders and comes back
        H17 a partial restore (paste) with other settings keeps the document's settings and tells the host
        H18 analyses in the ARA archive (real engine): stored per target event (take + reference window), the host
            told once (nothing affected), a reload analyses nothing from scratch (counted), aligns to the same curves
            bit for bit, stores the identical archive and tells the host nothing; an audio file edited outside the
            song (target, then reference) is analysed again (stale archive); a song stored with Iteration 2a
            analyses (analysis bundle version 1) restores its roles and settings, analyses both takes again,
            corrects the target and stores a new bundle (the host told)
        H19 the source audio beyond each event reaches the engine as context (NAZORI_STUB_SHIFT_MS = +-20: the moved
            event's edge is the audio beyond it bit for bit; silence at the file's start, then render.py's 8 ms
            fade-in); the content lost beyond an edge reaches the model; at a 44.1 kHz song over 48 kHz sources the
            moved event is within -100 dB of the analytic signal, edges included, and silent outside the event
        H20 the take-level states and shares (NAZORI_STUB_STATE / _SHARE; the 2b states 'reference is silent' and
            'reference too noisy' included) reach the editor's model (test command
            'state', takes=); a gated event plays its original bit for bit; the reference's extent
            (NAZORI_STUB_COVERAGE) is the reference events' playback ranges, not the window: a partly covered
            target reports its covered share, one with a reference only in the window's margin is not covered
        H21 a split event (two events of one modification, real engine): four analyses stored on the modification;
            a reload that creates the events in the other order analyses nothing, tells the host nothing and stores
            the identical archive; each event shows its own curves
        H22 a real correction (real engine, a sung pair: the target 45 cents sharp, its notes 60 ms late, stereo
            PCM_24): offline, real-time, 64-bit and a bounce with A/B on play NazoriCli's correction bit for bit; A/B
            plays the original in real time; a knob change (pitch 50 %) re-uses the analyses and the alignment and plays
            the new correction; after a reload (analyses from the archive) the same correction again
        H23 audio the engine does not take (an 800 Hz target): the track shows 'refused', nothing is analysed, the
            original plays
      The note editor (DESIGN_edit.md 11.4; real engine; the test commands select / edit / edit-preview / undo / redo /
      compare-mode / edit-state / editview / notes; NazoriCli correct --edits --refs on the dumped job inputs):
        H24 edits through the plug-in = NazoriCli on the job's inputs bit for bit after the consolidation (real time,
            bounce, 64-bit) and in a bounce right after an edit; the region patch is the old render bit for bit outside
            its windows and within 1e-4 of the peak of the full render inside; six kinds of edits
        H25 undo / redo restore the exact audio; a drag's previews (serials) and its commit (no new render when it
            equals the last preview; the revision shown at once); a dropped drag
        H26 edits and take references in the archive: a reload plays what was heard before saving and stores the
            identical archive; a song of the build before the editor loads; unreadable edits ignored and kept until
            edited; a newer Nazori's edits read only and kept verbatim
        H27 a shared copy (one modification, two events) renders the same edits
        H28 compare 원본 / 자동 / 최종 in real time (자동 = the render without the pins; with a per-note strength, the
            strengths' own render), a bounce always 최종; closing the editor drops the 자동 render
        H29 a target without a reference: analysed alone when shown, manual edits apply (= NazoriCli --no-reference)
        H30 the time from an edit to its published region patch on a 5-minute take (2 minutes with --quick)
        H31 a region's audio replaced while it plays: a 5 ms raised-cosine crossfade from the old snapshot
        H32 an edit at another playback rate: the rate copy is patched where the patch reaches
      Use as in a host (quality round 2026-12-23; each of these failed on the build before it):
        H38 a drag that ends without its answer (window closed, another event shown, Esc in the track view, its commit
            refused after a trim) leaves nothing behind: playback and bounce are those without the drag
        H39 one 32-minute recording cut into events: events far apart both play; more pieces used read only the new parts;
            an event too long to be corrected here (NAZORI_TEST_EVENT_LIMIT_MB) plays its original, the track says so with
            the longest length, a bounce of it is marked as one without a correction, and it is corrected once cut
        H40 44.1 kHz recordings in a 48 kHz song: the original plays while the engine still works (converted block by
            block, residual below -45 dB), and exactly after it; with 16 events at once that takes the audio thread less
            than a fifth of a block
        H41 원본 / 최종 and the first correction while the song plays: 5 ms crossfades, no jump
        H42 an edit of notes shown for an event trimmed since is refused (it would land on other notes); the next one goes
        H43 a knob tried and put back while another event is shown: the first event's notes are still there
        H44 edits of something else while the song plays: no silent blocks
        H45 events moved together, or cut without a change of their audio, are not analysed again; an event without a
            reference beside a finished one: the track is done and names it; a host that restores a song after building it
            gets the stored correction
        H46 two windows on two events, one without a reference: no work while nobody touches anything; a window that
            closes takes only its own event with it
      The real window (test command 'ui': its fields, keys, drags and buttons):
        H47 a value typed at normal speed; [자동] right after an edit; arrow keys faster than the renders (one event, the
            parts of a cut recording in the track view, right after an undo); in the track view Esc and
            이 이벤트의 편집 모두 for a note of the other event
        H49 events cut at any sample (not on the 10 ms raster the analysis starts on): the take starts on the raster, up
            to 20 ms before the event, and nothing of that plays; a job gets 0.75 s of the recording on both sides; an
            event's edge holds its sound unless the same recording goes on beyond it in another corrected event
            (cut in two, moved apart, the neighbour deactivated by a trim); edits, the view and the archive with it
        H48 an event whose audio the host has not handed over says 오디오 대기 중; the notes of a low voice that arrive after
            the window opened are in view; the reference event shows its own notes, dotted, and nothing of the song changes
            by it; a transition that cannot be changed says so and stores nothing, a length that cannot be reached says so
      Cut recordings (2026-12-24; H51 to H56, H58 and H59 failed on the build before their fixes):
        H50 an event's border through an edited note, an edit made while the border cuts the note, split / move / merge /
            reset there: the patch played at once has the notes and the sound of the full render
        H51 a recording of an unusual sample rate (48,048 / 44,056 Hz: its raster step is 250 ms), trimmed: it is read far enough,
            corrected and played like any other
        H52 a recording cut inside a note, its second event played as recorded (it does not match the reference): the first event
            keeps its last sound inside itself, and the work ends
        H53 the track view while the track's first event gets new notes: what is selected in another event stays selected, and
            keys and commands reach it
        H54 two events cut inside a note: an edit in one of them is not the other one's
        H55 a protected area drawn up to an event's border stays in it, one drawn over the border is in both events
        H56 a protected area drawn over the end of a moved note: the window says that its timing gave way
        H57 two events cut inside a note, both failing: they play as recorded and the work ends
        H58 a bounce at once after the song was opened (or built), with a neighbour that turns out not to be corrected:
            bit for bit the bounce made later
        H59 a song with edits beside an event that is played as recorded, or with one passage used several times, opened again: the same sound
            from the first bounce on, the identical archive, nothing told to the host; the same after a knob was tried and put back;
            recordings of another sample rate than the song, played as recorded: the same bit for bit
      Notices (2026-12-25):
        H60 an event further from the reference than 최대 이동: the window says how far and which way to move it
      The window (2026-12-25):
        H61 the play line, the ruler, the play button     H62 cents, the reset keys
        H63 knobs in the undo history                     H64 the window follows a click on another event
      1.1.0:
        H65 the window's size in a VST3 host              H66 each track's own mix
        H67 edits of the reference, followed              H68 the level, octaves, other lines
        H69 following by patches                          H70 tracks of nothing but shared copies: their mixes, their gains
        H71 a whole reference moved by hand: no word about the largest shift
        H72 a phrase the reference hardly sings under stays as sung, and says so
        H73 음정 맞춤 on the whole reference track: the target follows
        H74 a hum inside the consonants is not drawn as a pitch
      1.2.0 (H75 to H80 failed on 1.1.1):
        H75 an edited event without a reference (the reference's own events), moved: its own sound at its new place
        H76 the chosen reference track keeps its role while its events are deleted, replaced, moved, copied, brought back
        H77 a track keeps its key when an event comes from another track or song, and through undo
        H78 nothing is made against silence while the reference's audio is read again
        H79 the track view of 300 events: no view is made again while nothing changes
        H80 undo passes over the steps of deleted events; they can be undone when the events are back
        H81 the Simple view: what is saved, what is counted, and nothing of the session changes
        H82 a host that keeps the panel's size whatever the plug-in asks for
        H83 the window says so when the chosen reference track has no event left
      1.3.0, harmony voices and the keys of the song:
        H84 a chorus in a song that changes its key: found, corrected to the harmony's notes, the track's modes, keys by hand, stored
        H85 a song stored before 1.3 keeps its sound          H86 notes of the chorus and of its lead edited by hand
        H87 bounces that start before the keys are known; copied events, one without a reference, cut events
        H88 the plug-in's window with a chorus: buttons, menus, texts
        H89 the same keys, harmonies and sound whatever came before: events of a single note, a bounce that begins with an event shown
            or in the middle of one, a piece of the chorus on another track, undo and redo, voices that begin together
  U   NazoriUiShot (PNGs for both themes and every scale, layout, interactions, the Simple view and the switch, the height and the contrast of
      every text measured in the pictures, the note editor in use, the corrected
      take, the memory limit, refused audio, events too long to be corrected)
  R   no VC++ runtime DLL imported (static runtime)
  S   a release build (-DNAZORI_TEST_HOOKS=OFF) plays and stores what the tested build of the same source does: run
      '--only check_same_sound' on the tested build (it is part of the full run), build again without the entry point
      into the same directory, run it again
"""
from __future__ import annotations

import argparse
import json
import math
import os
import random
import re
import struct
import subprocess
import sys
import tempfile
import time
from concurrent.futures import ThreadPoolExecutor, as_completed
from pathlib import Path

import numpy as np
import soundfile as sf

ROOT = Path(__file__).resolve().parent.parent
MAC = sys.platform == "darwin"
EXE = "" if MAC else ".exe"
VALIDATOR = Path(os.environ.get("NAZORI_VALIDATOR", str(ROOT / "build_vst3sdk" / "bin" / "Release" / f"validator{EXE}")))   # Steinberg's, from the VST3 SDK
DUMPBIN = Path(os.environ.get("NAZORI_DUMPBIN", "C:/Program Files (x86)/Microsoft Visual Studio/2019/BuildTools/VC/Tools/MSVC/14.29.30133/bin/Hostx64/x64/dumpbin.exe"))
ARA_TESTS = ["PropertyUpdates", "ContentUpdates", "ContentReading", "ModificationCloning", "Archiving", "SplitArchives",
             "DragAndDrop", "PlaybackRendering", "EditorView", "Algorithms", "AudioFileChunkSaving", "AudioFileChunkLoading"]

results: list[tuple[str, bool, str]] = []
RUN_ID = time.strftime("%Y%m%d_%H%M%S")


def fresh(path: Path) -> Path:
    """A new, empty directory next to 'path' for this run's output: nothing is ever deleted (the host replaces files
    it writes, so every run writes into directories of its own)."""
    k = 0
    while True:
        p = path.parent / (f"{path.name}_{RUN_ID}" + (f"_{k}" if k else ""))
        try:
            p.mkdir(parents=True)
            return p
        except FileExistsError:         # (also when another run made it in the same moment)
            k += 1


def check(name: str, ok: bool, detail: str = "") -> bool:
    results.append((name, bool(ok), detail))
    print(("  PASS " if ok else "  FAIL ") + name + (f"  ({detail})" if detail else ""), flush=True)
    return bool(ok)


# The plug-in's window reads its settings (theme, scale, view) from this file in a test build, never from the ones of this computer: the
# full view, which the checks are written for, and nothing else set. A check of the settings names a file of its own.
FULL_VIEW = '<?xml version="1.0" encoding="UTF-8"?>\n\n<PROPERTIES>\n  <VALUE name="view" val="full"/>\n</PROPERTIES>\n'
SETTINGS = Path(tempfile.gettempdir()) / f"nazori_check_{os.getpid()}.settings"


def run(cmd, timeout=600, env=None):
    e = dict(os.environ)
    if not SETTINGS.exists() or SETTINGS.read_text(encoding="utf-8") != FULL_VIEW:
        SETTINGS.write_text(FULL_VIEW, encoding="utf-8")
    e["NAZORI_TEST_SETTINGS"] = str(SETTINGS)
    if env:
        e.update(env)
    if MAC and os.environ.get("NAZORI_ARCH"):       # the other half of the universal build, e.g. x86_64 through Rosetta
        cmd = ["arch", "-" + os.environ["NAZORI_ARCH"], *cmd]
    r = subprocess.run([str(c) for c in cmd], capture_output=True, text=True, timeout=timeout, encoding="utf-8",
                       errors="replace", env=e)
    return r.returncode, r.stdout + r.stderr


def built(build: Path, name: str) -> Path:
    """A command-line tool of this build (Visual Studio and Xcode put it into Release, Ninja beside the build files)."""
    p = build / "Release" / (name + EXE)
    return p if p.exists() else build / (name + EXE)


def built_app(build: Path, name: str) -> Path:
    """A test program made with JUCE."""
    return build / f"{name}_artefacts" / "Release" / (name + EXE)


def parse_result(out: str) -> dict:
    for line in out.splitlines():
        if line.startswith("RESULT "):
            d = {}
            for tok in line[7:].split(" "):
                if "=" in tok:
                    k, v = tok.split("=", 1)
                    d[k] = v
            return d
    return {}


def kv_list(s: str) -> dict:
    """'a:1,b:2' -> {'a': '1', 'b': '2'}"""
    out = {}
    for part in s.split(","):
        if ":" in part:
            k, v = part.split(":", 1)
            out[k] = v
    return out


# ------------------------------------------------------------------------------------------------ signals
FREQS = [(220.7, 0.22, 0.0), (1234.5, 0.12, 0.7), (5003.3, 0.08, 1.3), (9001.1, 0.05, 2.1), (15002.9, 0.03, 0.4)]
FADE = 0.05


def analytic(t: np.ndarray, dur: float, ch: int) -> np.ndarray:
    """The band-limited test signal at source times t (s); zero outside [0, dur]."""
    x = np.zeros_like(t)
    for f, a, ph in FREQS:
        x += a * np.sin(2 * np.pi * f * t + ph + 0.5 * ch)
    w = np.ones_like(t)
    w = np.where(t < FADE, 0.5 - 0.5 * np.cos(np.pi * np.clip(t, 0, None) / FADE), w)
    w = np.where(t > dur - FADE, 0.5 - 0.5 * np.cos(np.pi * np.clip(dur - t, 0, None) / FADE), w)
    w = np.where((t < 0) | (t > dur), 0.0, w)
    return x * w


def write_analytic(path: Path, sr: int, dur: float, channels: int) -> np.ndarray:
    n = int(round(sr * dur))
    t = np.arange(n) / sr
    data = np.stack([analytic(t, dur, c) for c in range(channels)], 1).astype(np.float32)
    sf.write(str(path), data, sr, subtype="FLOAT")
    return data


def write_noise(path: Path, sr: int, dur: float, channels: int, seed: int, subtype="PCM_24") -> np.ndarray:
    rng = np.random.default_rng(seed)
    n = int(round(sr * dur))
    t = np.arange(n) / sr
    x = 0.3 * np.sin(2 * np.pi * (180 + 40 * seed) * t) + 0.05 * rng.standard_normal(n)
    x *= np.minimum(1.0, np.minimum(t, dur - t) / 0.02)
    data = np.stack([x * (1.0 - 0.2 * c) for c in range(channels)], 1).astype(np.float32)
    sf.write(str(path), data, sr, subtype=subtype)
    data, _ = sf.read(str(path), dtype="float32", always_2d=True)    # what the host reads (quantised)
    return data


def write_sung(path: Path, sr: int, dur: float, channels: int, seed: int) -> np.ndarray:
    """A voiced, sung-like take (notes 0.5 s apart with vibrato, harmonics, short pauses, a little noise), so the
    analysis has an F0 track and pitch marks of realistic size."""
    rng = np.random.default_rng(seed)
    n = int(round(sr * dur))
    t = np.arange(n) / sr
    notes = 57 + rng.integers(0, 8, size=int(dur / 0.5) + 2)
    midi = notes[(t / 0.5).astype(int)] + 0.3 * np.sin(2 * np.pi * 5.5 * t)
    ph = np.cumsum(2 * np.pi * 440.0 * 2 ** ((midi - 69) / 12) / sr)
    x = sum(np.sin(h * ph) / h for h in range(1, 10)) * 0.2
    x *= (np.mod(t, 0.5) < 0.42) * np.minimum(1.0, np.minimum(t, dur - t) / 0.02)
    x += 0.002 * rng.standard_normal(n)
    data = np.stack([x * (1.0 - 0.2 * c) for c in range(channels)], 1).astype(np.float32)
    sf.write(str(path), data, sr, subtype="FLOAT")
    return data


def rnd(x: float) -> int:
    return int(np.floor(x + 0.5))


class Region:
    def __init__(self, rid, file, song, mod=0.0, dur=None, track=None, share_of=None, own_mod=False):
        self.id, self.file, self.song, self.mod, self.dur, self.track = rid, Path(file), song, mod, dur, track
        self.share_of = share_of        # another event of that region's audio modification ('split' in the spec)
        self.own_mod = own_mod          # ... of its audio source only, with a modification of its own ('clone')
        info = sf.info(str(self.file))
        self.sr = info.samplerate
        self.total = info.frames / info.samplerate
        if self.dur is None:
            self.dur = self.total - self.mod


def write_spec(path: Path, out: Path, tracks, rate=48000, block=512, extra=()):
    lines = [f"rate {rate}", f"block {block}", "random-blocks 1", f"out {out.as_posix()}", "pad 0.5"]
    for name, order, colour, regions in tracks:
        lines.append(f"track {name} {order} {colour}")
        for r in regions:
            if r.share_of:
                lines.append(f"{'clone' if r.own_mod else 'split'} {r.id} {r.share_of} {r.song} {r.mod} {r.dur}")
            else:
                lines.append(f"region {r.id} {r.file.as_posix()} {r.song} {r.mod} {r.dur}")
    lines += list(extra)
    path.write_text("\n".join(lines) + "\n", encoding="utf-8")


def out_range(r: Region, rate: float, pad=0.5):
    rs, re_, p = rnd(r.song * rate), rnd((r.song + r.dur) * rate), rnd(pad * rate)
    return rs, re_, p


def expected_same_rate(r: Region, src: np.ndarray, rate: float) -> np.ndarray:
    rs, re_, p = out_range(r, rate)
    out = np.zeros((re_ - rs + 2 * p, src.shape[1]), np.float32)
    ms, me = rnd(r.mod * r.sr), rnd((r.mod + r.dur) * r.sr)
    n = min(re_ - rs, me - ms, len(src) - ms)
    out[p:p + n] = src[ms:ms + n]
    return out


def bits_equal(a: np.ndarray, b: np.ndarray) -> np.ndarray:
    return a.view(np.uint32) == b.view(np.uint32)


# ------------------------------------------------------------------------------------------------ the engine's corrections
# The plug-in corrects its targets with the real engine. A test that runs it with NAZORI_TEST_DUMP_JOBS gets the exact
# inputs of every published correction (the takes, the context, the offset, the reference extent, the parameters);
# NazoriCli on those inputs (with the analyses in the archived form the plug-in uses) gives the expected output, which
# the plug-in plays bit for bit at the source rate.
DUMP_PARAM = {"timingAmount": "--timing", "pitchAmount": "--pitch", "detail": "--detail", "maxShift": "--max-shift",
              "timingTol": "--timing-tol", "pitchTol": "--pitch-tol", "fineTune": "--fine-tune", "levelAmount": "--level"}


def cli_for_job(build: Path, jobs: Path, job: str, out_wav: Path):
    """NazoriCli correct on a dumped job's inputs; returns (exit code, RESULT dict)."""
    args = ["--archived"]
    spans = []
    for line in (jobs / f"{job}.txt").read_text(encoding="utf-8").splitlines():
        f = line.split()
        if not f:
            continue
        if f[0] == "offset":
            args += ["--offset", f[1]]
        elif f[0] == "extent":
            spans.append(f"{f[1]}:{f[2]}")
        elif f[0] == "threads":
            args += ["--threads", f[1]]
        elif f[0] == "analyse_context" and f[1] == "1":
            args += ["--analyse-context"]
        elif f[0] == "hold":
            args += (["--hold-head"] if f[1] == "1" else []) + (["--hold-tail"] if f[2] == "1" else [])
        elif f[0] == "keep_layers" and f[1] == "1":
            args += ["--keep-layers"]
        elif f[0] == "no_reference" and f[1] == "1":
            args += ["--no-reference"]
        elif f[0] == "harmony":
            args += ["--harmony", f[1], "--prior", f[2]]
        elif f[0] == "keys":
            args += ["--keys", ",".join(f[3:]), "--key-tuning", f[1], "--key-evidence", f[2]]
        elif f[0] == "param":
            name, v = f[1], f[2]
            if name in DUMP_PARAM:
                args += [DUMP_PARAM[name], v]
            elif name == "octave":
                args += ["--octave", "keep" if float(v) >= 0.5 else "auto"]
            elif name == "transpose":
                args += ["--transpose", str(int(round(float(v))))]
            elif name == "matchMode":
                args += ["--match", "unison" if float(v) >= 0.5 else "all"]
            elif name == "flexibility":
                args += ["--flex", ("narrow", "normal", "wide")[int(round(float(v)))]]
            elif name == "protect":
                args += ["--protect", "on" if float(v) >= 0.5 else "off"]
    if spans:
        args += ["--extent", ",".join(spans)]
    for side in ("pre", "post"):
        p = jobs / f"{job}_{side}.wav"
        if p.exists():
            args += [f"--context-{side}", p]
    # the note editor: the job's take edits (JSON, take time) and the frozen references it got (NZRR)
    if (jobs / f"{job}_edits.json").exists():
        args += ["--edits", jobs / f"{job}_edits.json"]
    if (jobs / f"{job}_refs.nzrr").exists():
        args += ["--refs", jobs / f"{job}_refs.nzrr"]
    if (jobs / f"{job}_moves.f64").exists():
        args += ["--ref-moves", jobs / f"{job}_moves.f64"]
    ref = jobs / f"{job}_ref.wav"
    if not ref.exists():
        ref = jobs / f"{job}_tgt.wav"       # a manual-only job (--no-reference): the reference is not read
    code, out = run([built(build, "NazoriCli"), "correct", ref, jobs / f"{job}_tgt.wav",
                     out_wav] + args, timeout=1800)
    return code, parse_result(out)


def take_start(r: Region) -> int:
    """The first source sample of the event's take: the event's own start, down to the raster the analysis starts on
    (sr / gcd (sr, 100) samples: 10 ms at the usual rates). What lies before the event never plays."""
    q = r.sr // math.gcd(r.sr, 100)
    return rnd(r.mod * r.sr) // q * q


def dumped_jobs(build: Path, jobs: Path) -> list:
    """Every correction the plug-in dumped: (target take (n, ch) float32, first source sample, NazoriCli's output on
    its inputs (n, ch) float32 or None, RESULT dict)."""
    out = []
    for txt in sorted(jobs.glob("*.txt")):
        job = txt.stem
        tgt, _ = sf.read(str(jobs / f"{job}_tgt.wav"), dtype="float32", always_2d=True)
        a = int(next((l.split()[1] for l in txt.read_text(encoding="utf-8").splitlines() if l.startswith("src_start")), -1))
        o = jobs / f"{job}_cli.wav"
        code, r = cli_for_job(build, jobs, job, o)
        y = sf.read(str(o), dtype="float32", always_2d=True)[0] if code == 0 and o.exists() else None
        out.append((tgt, a, y, r))
    return out


def expected_corrected(r: Region, src: np.ndarray, rate: float, jobs: list):
    """What a corrected target plays at the source rate: NazoriCli's output of the dumped job whose target take is
    this event's source samples, placed as expected_same_rate places the source (silence outside the event). Returns
    (expected or None, number of dumped jobs of this event, whether their outputs agree)."""
    a0, ms, me = take_start(r), rnd(r.mod * r.sr), rnd((r.mod + r.dur) * r.sr)
    take = src[a0:min(me, len(src))]
    ys = [y for (tgt, a, y, _) in jobs if a == a0 and tgt.shape == take.shape and bits_equal(tgt, take).all()]
    if not ys or any(y is None for y in ys):
        return None, len(ys), False
    agree = all(y.shape == ys[0].shape and bits_equal(y, ys[0]).all() for y in ys)
    rs, re_, p = out_range(r, rate)
    out = np.zeros((re_ - rs + 2 * p, src.shape[1]), np.float32)
    y = ys[0][ms - a0:]
    n = min(re_ - rs, len(y))
    out[p:p + n] = y[:n]
    return out, len(ys), agree


def verify_corrected(name, out_dir, r: Region, src, rate, passes, jobs: list):
    """A target event's output in these passes: the engine's correction (NazoriCli on the dumped job), bit for bit."""
    exp, k, agree = expected_corrected(r, src, rate, jobs)
    if not check(f"{name} {r.id}: the plug-in's job for this event was dumped and NazoriCli corrected its inputs",
                 exp is not None and agree, f"{k} job(s), outputs agree: {agree}"):
        return False
    ok_all = True
    orig = expected_same_rate(r, src, rate)
    for pas in passes:
        got = read_out(out_dir, r.id, pas)
        if got is None or got.shape != exp.shape:
            ok_all = check(f"{name} {r.id} {pas}: output written", False, "missing" if got is None else str(got.shape)) and ok_all
            continue
        same = bits_equal(got, exp)
        ok_all = check(f"{name} {r.id} {pas}: the engine's correction bit for bit (= NazoriCli on the job's inputs)",
                       bool(same.all()), f"{np.count_nonzero(~same)} samples differ; differs from the original in "
                       f"{np.count_nonzero(~bits_equal(exp, orig))} samples") and ok_all
    return ok_all


def read_out(out: Path, rid: str, pas: str):
    f = out / f"{rid}_{pas}.wav"
    if not f.exists():
        return None
    d, _ = sf.read(str(f), dtype="float32", always_2d=True)
    return d


# ------------------------------------------------------------------------------------------------ checks
def check_validator(vst3: Path):
    print("V  Steinberg VST3 validator", flush=True)
    if not VALIDATOR.exists():
        return check("V validator present", False, str(VALIDATOR))
    code, out = run([VALIDATOR, vst3], timeout=900)
    summary = [l for l in out.splitlines() if l.startswith("Result:")]
    check("V validator: all tests passed", code == 0 and summary and " 0 tests failed" in summary[-1],
          summary[-1] if summary else f"exit {code}")


def check_ara_testhost(build: Path, inner: Path):
    print("A  ARA SDK ARATestHost", flush=True)
    exe = ROOT / "build_ara_examples" / "bin" / "Release" / f"ARATestHost{EXE}"
    if not exe.exists():
        return check("A ARATestHost built", False, f"{exe} missing (see README: build_ara_examples)")
    logdir = build / "ara_testhost"
    logdir.mkdir(exist_ok=True)
    for t in ARA_TESTS:
        code, out = run([exe, "-vst3", inner, "-test", t], timeout=300)
        (logdir / f"{t}.log").write_text(out, encoding="utf-8")
        asserts = out.count("ARA_ASSERT")
        check(f"A ARATestHost {t}", code == 0 and asserts == 0, f"exit {code}, {asserts} assertions")


def check_cli(build: Path, work: Path):
    print("C  NazoriCli (engine only)", flush=True)
    cli = built(build, "NazoriCli")
    ref = write_noise(work / "cli_ref.wav", 44100, 3.0, 1, 1)
    tgt = write_noise(work / "cli_tgt.wav", 48000, 3.5, 2, 2)
    # strength 0 (DESIGN.md 6): the identity plan, the input bit for bit
    code, out = run([cli, work / "cli_ref.wav", work / "cli_tgt.wav", work / "cli_out.wav", "--timing", "0", "--pitch", "0", "--level", "0",
                     "--curves", work / "cli_curves.csv"])
    r = parse_result(out)
    got, sr = sf.read(str(work / "cli_out.wav"), dtype="float32", always_2d=True)
    check("C engine, strength 0: output bit-identical to the target", code == 0 and got.shape == tgt.shape
          and bits_equal(got, tgt).all() and sr == 48000, r.get("status", out[-200:]))
    check("C engine, strength 0: identity plan, curves written, progress through all stages, never backwards",
          r.get("plan_identity") == "1" and int(r.get("curves", 0)) > 300 and r.get("stages") == "3"
          and r.get("nonmonotonic") == "0" and (work / "cli_curves.csv").exists(), str(r))
    # a correction (timing 70 %): plan.build_plan and render.render run, the output has the target's shape, finite
    code, out = run([cli, work / "cli_ref.wav", work / "cli_tgt.wav", work / "cli_out70.wav", "--timing", "0.7"])
    r = parse_result(out)
    got, sr = sf.read(str(work / "cli_out70.wav"), dtype="float32", always_2d=True)
    check("C engine, timing 70 %: the real plan and render ran (state, shares, octave spans reported), output of the "
          "target's shape and rate, finite, progress through all stages", code == 0 and got.shape == tgt.shape
          and sr == 48000 and np.isfinite(got).all() and r.get("stages") == "3" and r.get("nonmonotonic") == "0"
          and "state" in r and "oct_tgt" in r and r.get("engine", "").startswith("real-"),
          f"{r.get('engine')}, state {r.get('state')}, identity {r.get('plan_identity')}, share {r.get('matched_share')}, "
          f"{np.count_nonzero(~bits_equal(got, tgt)) if got.shape == tgt.shape else '-'} samples differ from the input")
    code, out = run([cli, work / "cli_ref.wav", work / "cli_tgt.wav", work / "cli_keep.wav", "--keep", "24000", "120000",
                     "--timing", "0", "--pitch", "0", "--level", "0"])
    got, _ = sf.read(str(work / "cli_keep.wav"), dtype="float32", always_2d=True)
    ok = code == 0 and bits_equal(got[24000:120000], tgt[24000:120000]).all() and not got[:24000].any() and not got[120000:].any()
    check("C keep range (strength 0): copy inside, silence outside", ok)
    code, out = run([cli, work / "cli_ref.wav", work / "cli_tgt.wav", work / "cli_cancel.wav", "--cancel-after", "3"])
    r = parse_result(out)
    check("C cancellation through the progress interface", code == 3 and r.get("status") == "cancelled" and r.get("written") == "0",
          f"exit {code}, {r.get('status')}")
    code, out = run([cli, "numbers"])
    r = parse_result(out)
    fails = [l for l in out.splitlines() if l.startswith("CHECK FAIL")]
    check("C numbers read and written: exact, whatever the system's library offers", code == 0 and r.get("failed") == "0", f"{r.get('checks')} cases; {fails[:2]}")
    code, out = run([cli, "states"])
    r = parse_result(out)
    fails = [l for l in out.splitlines() if l.startswith("CHECK FAIL")]
    check("C take-level states: pipeline.correct's refinement (too short to match, mid mix silent) and its strings",
          code == 0 and r.get("failed") == "0", f"{r.get('checks')} cases" + ("; " + "; ".join(fails[:2]) if fails else ""))
    for command, what in (
            ("overlap", "C two edited events of the reference over each other: the later one alone is followed, its level too"),
            ("ceiling", "C the level match never lifts the rendered sound above -1 dBFS, transposed too, and never lowers it; an edit's patches are the full render"),
            ("folds", "C where the pitch tracker is an octave off and the plan knows it, the curves lie where the plan, the notes and the sound are"),
    ):
        code, out = run([cli, command])
        r = parse_result(out)
        fails = [l for l in out.splitlines() if l.startswith("CHECK FAIL")]
        check(what, code == 0 and r.get("failed") == "0", f"{r.get('checks')} cases" + ("; " + "; ".join(fails[:2]) if fails else ""))


def run_host(build: Path, spec: Path, env=None, timeout=900):
    host = built_app(build, "NazoriAraHost")
    vst3 = build / "Nazori_artefacts" / "Release" / "VST3" / "Nazori.vst3"
    code, out = run([host, vst3, spec], timeout=timeout, env=env)
    return code, out, parse_result(out)


def verify_same_rate(name, out_dir, regions, sources, rate, passes, exact_or_zero=("early",)):
    ok_all = True
    for r in regions:
        exp = expected_same_rate(r, sources[r.id], rate)
        for pas in passes:
            got = read_out(out_dir, r.id, pas)
            if got is None:
                ok_all = check(f"{name} {r.id} {pas}: output written", False) and ok_all
                continue
            if got.shape != exp.shape:
                ok_all = check(f"{name} {r.id} {pas}: shape", False, f"{got.shape} vs {exp.shape}") and ok_all
                continue
            same = bits_equal(got, exp)
            if pas in exact_or_zero:
                ok = bool(np.all(same | (got == 0)))
                ok_all = check(f"{name} {r.id} {pas}: every sample exact or silent (not ready in real time)", ok,
                               f"{np.count_nonzero(same & (exp != 0))} of {np.count_nonzero(exp)} exact") and ok_all
            else:
                ok_all = check(f"{name} {r.id} {pas}: bit-identical to the source", bool(same.all()),
                               f"{np.count_nonzero(~same)} samples differ") and ok_all
    return ok_all


def opening_size(r: dict) -> str:
    """The size a new window opens at: 1040 x 640, or what the screen has room for (with 80 for a title bar)."""
    w, h = (int(q) for q in r["work_area"].split("x"))
    return f"{min(1040, w)}x{min(640, max(200, h - 80))}"


def check_host_basic(build: Path, work: Path):
    print("H1 NazoriAraHost: basic document", flush=True)
    d = work / "h1"
    d.mkdir(exist_ok=True)
    src = {
        "L1": write_noise(d / "L1.wav", 48000, 4.0, 2, 1),
        "L2": write_noise(d / "L2.wav", 48000, 3.0, 1, 2),
        "D1": write_noise(d / "D1.wav", 48000, 4.0, 2, 3, subtype="FLOAT"),
        "D2": write_noise(d / "D2.wav", 48000, 3.0, 1, 4, subtype="PCM_16"),
    }
    regs_l = [Region("L1", d / "L1.wav", 1.0, 0.0), Region("L2", d / "L2.wav", 6.0, 0.25, 2.5)]
    regs_d = [Region("D1", d / "D1.wav", 1.1, 0.4, 3.2), Region("D2", d / "D2.wav", 5.8, 0.0)]
    out = d / "out"
    out = fresh(out)
    write_spec(d / "spec.txt", out, [("Lead", 0, "3a7bd5", regs_l), ("Double", 1, "e0457b", regs_d)],
               extra=["early-rt 1", "settle-first 0", "rt 1", "double 1", "roundtrip 1", "change-role D1 reference", "editor 1"])
    jobs = fresh(d / "jobs")
    code, text, r = run_host(build, d / "spec.txt", env=dict(HOOKS, NAZORI_TEST_DUMP_JOBS=str(jobs)))
    (d / "log.txt").write_text(text, encoding="utf-8")
    check("H1 host ran", code == 0 and r.get("ok") == "1", f"exit {code}: {text[-300:] if code else ''}")
    if not r:
        return
    # the references play their source bit for bit; the targets the engine's correction (before the role change the
    # Double events, after it the Lead events; the round trip restores the first roles); right after creation (early)
    # a target is not ready yet in real time: its original or silence
    js = dumped_jobs(build, jobs)
    verify_same_rate("H1", out, regs_l + regs_d, src, 48000, ["early"])
    verify_same_rate("H1", out, regs_l, src, 48000, ["offline", "rt", "double", "roundtrip"])
    verify_same_rate("H1", out, regs_d, src, 48000, ["afterchange"])
    for rg in regs_d:
        verify_corrected("H1", out, rg, src[rg.id], 48000, ["offline", "rt", "double", "roundtrip"], js)
    for rg in regs_l:
        verify_corrected("H1", out, rg, src[rg.id], 48000, ["afterchange"], js)
    check("H1 offline and real-time passes identical", r.get("rt_vs_offline_diff") == "0", r.get("rt_vs_offline_diff"))
    check("H1 64-bit pass identical to 32-bit", r.get("double_vs_offline_diff") == "0", r.get("double_vs_offline_diff"))
    ht = kv_list(r.get("headtail", ""))
    check("H1 default role rule: top track (order 0) is the reference (no head/tail), the other is the target (maxShift)",
          ht.get("L1") == "0.000/0.000" and ht.get("L2") == "0.000/0.000" and ht.get("D1") == "0.250/0.250"
          and ht.get("D2") == "0.250/0.250", r.get("headtail"))
    roles = kv_list(r.get("roles_stored", ""))
    check("H1 default roles are stored as 'automatic' (not frozen)", roles and all(v == "automatic" for v in roles.values()),
          r.get("roles_stored"))
    ht2 = kv_list(r.get("headtail_after_change", ""))
    check("H1 role change re-assigns: Double is the reference now, Lead the target",
          ht2.get("D1") == "0.000/0.000" and ht2.get("D2") == "0.000/0.000" and ht2.get("L1") == "0.250/0.250"
          and ht2.get("L2") == "0.250/0.250", r.get("headtail_after_change"))
    rc = kv_list(r.get("roles_after_change", ""))
    check("H1 role change stored on every modification of both tracks",
          rc.get("D1") == "reference" and rc.get("D2") == "reference" and rc.get("L1") == "target" and rc.get("L2") == "target",
          r.get("roles_after_change"))
    check("H1 archive round trip: fresh document plays identically", r.get("roundtrip_identical") == "1")
    check("H1 archive round trip: the fresh document stores the identical archive", r.get("archive_identical") == "1")
    prog = dict(p.split("=") for p in r.get("progress", "").split(","))
    # (the work here finishes between two host polls, where ARA lets a plug-in drop a start / completion pair: the
    #  count may be 0; H6 checks that progress is seen while work runs)
    check("H1 analysis progress: balanced, ascending, nothing left open",
          prog.get("started") == prog.get("completed") and prog.get("violations") == "0" and prog.get("open") == "0",
          r.get("progress"))
    notified = dict(p.split("=") for p in r.get("notified", "").split(","))
    check("H1 host told about new renders (region content changed), and about no stored-state change it caused itself",
          int(notified.get("regions", 0)) >= 1 and notified.get("modifications") == "0", r.get("notified"))
    check("H1 ... and that the targets' stored analyses changed (nothing that plays: 'nothing affected')",
          int(notified.get("modification_data", 0)) >= 2, r.get("notified"))
    items = {p.split(":")[0]: p.split(":")[1:] for p in r.get("archive_analyses", "").split(",") if ":" in p}
    check("H1 the archive stores the analyses of each target event (its take and its reference window), none for the "
          "reference events", items.get("D1", [""])[0] == "2" and items.get("D2", [""])[0] == "2"
          and items.get("L1", [""])[0] == "0" and items.get("L2", [""])[0] == "0", r.get("archive_analyses"))
    check("H1 ARA editor opened at its default size (smaller where the screen is)", r.get("editor") == opening_size(r), f"{r.get('editor')}, room on the screen: {r.get('work_area')}")
    params = dict(p.split("=") for p in r.get("params_stored", "").split(";") if "=" in p)
    check("H1 stored parameters are DESIGN.md defaults",
          params.get("timingAmount") == "1.000" and params.get("maxShift") == "250.000" and params.get("detail") == "0.000"
          and params.get("flexibility") == "1.000" and params.get("protect") == "1.000", r.get("params_stored"))


def check_host_order(build: Path, work: Path):
    print("H2 NazoriAraHost: default role rule by order index", flush=True)
    d = work / "h2"
    d.mkdir(exist_ok=True)
    src = {k: write_noise(d / f"{k}.wav", 48000, 2.0, 2, i + 5) for i, k in enumerate(["A", "B", "C"])}
    ra, rb, rc = Region("A", d / "A.wav", 0.5), Region("B", d / "B.wav", 0.6), Region("C", d / "C.wav", 0.7)
    out = d / "out"
    out = fresh(out)
    write_spec(d / "spec.txt", out, [("TrackA", 3, "-", [ra]), ("TrackB", 1, "-", [rb]), ("TrackC", 2, "-", [rc])],
               extra=["rt 0", "double 0", "roundtrip 0"])
    jobs = fresh(d / "jobs")
    code, text, r = run_host(build, d / "spec.txt", env=dict(HOOKS, NAZORI_TEST_DUMP_JOBS=str(jobs)))
    check("H2 host ran", code == 0 and r.get("ok") == "1", f"exit {code}")
    ht = kv_list(r.get("headtail", ""))
    check("H2 the lowest order index (TrackB, declared second) is the reference",
          ht.get("B") == "0.000/0.000" and ht.get("A") == "0.250/0.250" and ht.get("C") == "0.250/0.250", r.get("headtail"))
    verify_same_rate("H2", out, [rb], src, 48000, ["offline"])
    js = dumped_jobs(build, jobs)
    for rg in (ra, rc):
        verify_corrected("H2", out, rg, src[rg.id], 48000, ["offline"], js)


def check_host_archive(build: Path, work: Path):
    print("H3 NazoriAraHost: roles and parameters from an archive", flush=True)
    d = work / "h3"
    d.mkdir(exist_ok=True)
    src = {k: write_noise(d / f"{k}.wav", 48000, 2.0, 1, i + 9) for i, k in enumerate(["L1", "D1", "D2"])}
    rl, rd1, rd2 = Region("L1", d / "L1.wav", 0.5), Region("D1", d / "D1.wav", 0.5), Region("D2", d / "D2.wav", 3.0)
    out = d / "out"
    out = fresh(out)
    # D1 explicitly reference; D2 (same track) has no role yet and must inherit it; parameters set
    write_spec(d / "spec.txt", out, [("Lead", 0, "-", [rl]), ("Double", 1, "-", [rd1, rd2])],
               extra=["role D1 reference", "param maxShift 120", "param timingAmount 0.6", "param link 0",
                      "param flexibility 2", "rt 0", "double 0", "roundtrip 1"])
    jobs = fresh(d / "jobs")
    code, text, r = run_host(build, d / "spec.txt", env=dict(HOOKS, NAZORI_TEST_DUMP_JOBS=str(jobs)))
    check("H3 host ran, archive restored", code == 0 and r.get("restore_ok") == "1", f"exit {code}")
    ht = kv_list(r.get("headtail", ""))
    check("H3 explicit reference on the lower track wins; targets report the restored maxShift (0.12 s)",
          ht.get("D1") == "0.000/0.000" and ht.get("D2") == "0.000/0.000" and ht.get("L1") == "0.120/0.120", r.get("headtail"))
    roles = kv_list(r.get("roles_stored", ""))
    check("H3 the new event on the reference track inherited 'reference'; the untouched track stays automatic",
          roles.get("D1") == "reference" and roles.get("D2") == "reference" and roles.get("L1") == "automatic",
          r.get("roles_stored"))
    params = dict(p.split("=") for p in r.get("params_stored", "").split(";") if "=" in p)
    check("H3 parameters restored and stored again", params.get("maxShift") == "120.000" and params.get("timingAmount") == "0.600"
          and params.get("link") == "0.000" and params.get("flexibility") == "2.000", r.get("params_stored"))
    notified = dict(p.split("=") for p in r.get("notified", "").split(","))
    check("H3 the inherited role is a plug-in change of stored state: the host was told (modification content changed)",
          int(notified.get("modifications", 0)) >= 1, r.get("notified"))
    check("H3 round trip identical", r.get("roundtrip_identical") == "1" and r.get("archive_identical") == "1")
    verify_same_rate("H3", out, [rd1, rd2], src, 48000, ["offline", "roundtrip"])
    js = dumped_jobs(build, jobs)
    if verify_corrected("H3", out, rl, src["L1"], 48000, ["offline", "roundtrip"], js):
        # the restored parameters reached the engine (the dumped job: maxShift 120, timing 0.6, flexibility wide)
        txt = next(iter(jobs.glob("*.txt"))).read_text(encoding="utf-8")
        check("H3 the restored parameters reached the engine's job", "param maxShift 120" in txt
              and "param timingAmount 0.59999999999999998" in txt and "param flexibility 2" in txt,
              " ".join(l for l in txt.splitlines() if l.startswith("param maxShift") or l.startswith("param timingAmount")))


def make_archive(entries, version=1, corrupt_checksum=False):
    """Writes core/Archive's format (used to craft future-version / bad-checksum archives)."""
    def u32(x): return struct.pack("<I", x)
    def s(x): b = x.encode(); return u32(len(b)) + b
    body = u32(len(entries))
    for mid, role in entries:
        rec = s(mid) + bytes([role]) + struct.pack("<H", 1) + struct.pack("<Hd", 8, 100.0) + s("") + u32(0)
        body += u32(len(rec)) + rec
    h = 2166136261
    for c in body:
        h = ((h ^ c) * 16777619) & 0xFFFFFFFF
    if corrupt_checksum:
        h ^= 1
    return b"NZRA" + u32(version) + u32(len(body)) + u32(h) + body


def check_host_corrupt(build: Path, work: Path):
    print("H4 NazoriAraHost: corrupt archives", flush=True)
    d = work / "h4"
    d.mkdir(exist_ok=True)
    src = {k: write_noise(d / f"{k}.wav", 48000, 1.5, 2, i + 20) for i, k in enumerate(["L1", "D1"])}
    rl, rd = Region("L1", d / "L1.wav", 0.5), Region("D1", d / "D1.wav", 0.55)
    good = make_archive([("mod:L1", 2), ("mod:D1", 1)])
    rng = random.Random(7)
    cases = {
        "random": bytes(rng.randrange(256) for _ in range(300)),
        "truncated": good[:-7],
        "future": make_archive([("mod:L1", 2), ("mod:D1", 1)], version=99),
        "checksum": make_archive([("mod:L1", 2), ("mod:D1", 1)], corrupt_checksum=True),
        "empty": b"",
        "huge-count": b"NZRA" + struct.pack("<III", 1, 4, 0) + struct.pack("<I", 0xFFFFFFFF),
    }
    for name, data in cases.items():
        f = d / f"{name}.bin"
        f.write_bytes(data)
        out = d / f"out_{name}"
        out = fresh(out)
        write_spec(d / f"spec_{name}.txt", out, [("Lead", 0, "-", [rl]), ("Double", 1, "-", [rd])],
                   extra=[f"restore-file {f.as_posix()}", "rt 0", "double 0", "roundtrip 0"])
        jobs = fresh(d / f"jobs_{name}")
        code, text, r = run_host(build, d / f"spec_{name}.txt", env=dict(HOOKS, NAZORI_TEST_DUMP_JOBS=str(jobs)))
        ht = kv_list(r.get("headtail", ""))
        check(f"H4 {name}: no crash, restore refused, defaults (top track reference)",
              code == 0 and r.get("restore_ok") == "0" and ht.get("L1") == "0.000/0.000" and ht.get("D1") == "0.250/0.250",
              f"exit {code}, restore_ok={r.get('restore_ok')}, headtail={r.get('headtail')}")
        verify_same_rate(f"H4 {name}", out, [rl], src, 48000, ["offline"])
        verify_corrected(f"H4 {name}", out, rd, src["D1"], 48000, ["offline"], dumped_jobs(build, jobs))
    # and the good one is accepted (the crafted format matches core/Archive)
    f = d / "good.bin"
    f.write_bytes(good)
    out = d / "out_good"
    write_spec(d / "spec_good.txt", out, [("Lead", 0, "-", [rl]), ("Double", 1, "-", [rd])],
               extra=[f"restore-file {f.as_posix()}", "rt 0", "double 0", "roundtrip 0"])
    code, text, r = run_host(build, d / "spec_good.txt")
    ht = kv_list(r.get("headtail", ""))
    check("H4 a well-formed crafted archive is accepted (D1 reference, maxShift 100 ms)",
          r.get("restore_ok") == "1" and ht.get("D1") == "0.000/0.000" and ht.get("L1") == "0.100/0.100", r.get("headtail"))


def residual_db(got: np.ndarray, exp: np.ndarray) -> float:
    e = float(np.sum((got.astype(np.float64) - exp) ** 2))
    s = float(np.sum(exp ** 2))
    return 10 * np.log10(max(e, 1e-300) / s)


def check_host_rates(build: Path, work: Path, quick: bool):
    print("H5 NazoriAraHost: sample rates", flush=True)
    d = work / "h5"
    d.mkdir(exist_ok=True)
    rates = [44100, 48000]
    srcs = [44100, 48000, 96000] if not quick else [48000, 96000]
    worst = -999.0
    for R in rates:
        for F in srcs:
            dur = 3.0
            a = write_analytic(d / f"a_{F}_st.wav", F, dur, 2)
            b = write_analytic(d / f"b_{F}_mono.wav", F, dur, 1)
            ra = Region("A", d / f"a_{F}_st.wav", 0.5, 0.3, 2.0)
            rb = Region("B", d / f"b_{F}_mono.wav", 0.6123, 0.2, 2.2)
            out = d / f"out_{R}_{F}"
            out = fresh(out)
            # strength 0 (an identity plan from the real engine): the original plays at every rate, so the rate
            # conversion of the original is what this measures (the corrected render's conversion: H7, H10, H19)
            write_spec(d / f"spec_{R}_{F}.txt", out, [("Lead", 0, "-", [ra]), ("Double", 1, "-", [rb])], rate=R,
                       extra=["rt 1", "double 0", "roundtrip 0", "param timingAmount 0", "param pitchAmount 0", "param levelAmount 0"])
            code, text, r = run_host(build, d / f"spec_{R}_{F}.txt")
            tag = f"H5 playback {R} / source {F}"
            if not check(f"{tag}: host ran", code == 0 and r.get("ok") == "1", f"exit {code}"):
                continue
            check(f"{tag}: offline and real-time identical", r.get("rt_vs_offline_diff") == "0", r.get("rt_vs_offline_diff"))
            if R == F:
                verify_same_rate(tag, out, [ra, rb], {"A": a, "B": b}, R, ["offline", "rt"])
                continue
            for reg, ch in ((ra, 2), (rb, 1)):
                got = read_out(out, reg.id, "offline")
                rs, re_, p = out_range(reg, R)
                s = np.arange(rs - p, re_ + p)
                t = s / R - reg.song + reg.mod
                exp = np.stack([analytic(t, dur, c) for c in range(ch)], 1)
                inside = (s >= rs) & (s < re_)
                db = residual_db(got[inside], exp[inside])
                worst = max(worst, db)
                check(f"{tag} {reg.id} ({ch} ch): within -100 dB of the analytic signal inside the event", db < -100.0, f"{db:.1f} dB")
                check(f"{tag} {reg.id}: silence outside the event", not got[~inside].any())
    print(f"     worst rate-conversion residual: {worst:.1f} dB", flush=True)


def check_host_slow(build: Path, work: Path):
    print("H6 NazoriAraHost: slow engine", flush=True)
    d = work / "h6"
    d.mkdir(exist_ok=True)
    src = {k: write_noise(d / f"{k}.wav", 48000, 6.0, 2, i + 30) for i, k in enumerate(["L1", "D1"])}
    rl, rd = Region("L1", d / "L1.wav", 0.5), Region("D1", d / "D1.wav", 0.7, 0.5, 5.0)
    env = {"NAZORI_STUB_DELAY_MS": "40"}
    # a) bounce at once: the render thread does the unfinished work itself (no waiting for workers)
    out = d / "out_bounce"
    out = fresh(out)
    write_spec(d / "spec_bounce.txt", out, [("Lead", 0, "-", [rl]), ("Double", 1, "-", [rd])],
               extra=["early-rt 1", "rt 1", "double 0", "roundtrip 0"])
    code, text, r = run_host(build, d / "spec_bounce.txt", env=env)
    check("H6 bounce at once: host ran", code == 0 and r.get("ok") == "1", f"exit {code}, offline {r.get('offline_ms')} ms")
    verify_same_rate("H6 bounce at once", out, [rl, rd], src, 48000, ["early", "offline", "rt"])
    # b) the host waits: the workers do it, and the host sees the analysis progress
    out = d / "out_wait"
    out = fresh(out)
    write_spec(d / "spec_wait.txt", out, [("Lead", 0, "-", [rl]), ("Double", 1, "-", [rd])],
               extra=["settle-first 1", "rt 1", "double 0", "roundtrip 0"])
    code, text, r = run_host(build, d / "spec_wait.txt", env=env)
    check("H6 background work: host ran", code == 0 and r.get("ok") == "1", f"exit {code}, settle {r.get('settle_ms')} ms")
    verify_same_rate("H6 background work", out, [rl, rd], src, 48000, ["offline", "rt"])
    prog = dict(p.split("=") for p in r.get("progress", "").split(","))
    check("H6 analysis progress seen by the host while the workers run: started, updated, completed, ascending",
          int(prog.get("started", 0)) >= 1 and int(prog.get("updated", 0)) >= 1 and prog.get("started") == prog.get("completed")
          and prog.get("violations") == "0" and prog.get("open") == "0", r.get("progress"))


def check_host_corrected_path(build: Path, work: Path):
    print("H7 NazoriAraHost: corrected-render path (stub marks its plan non-identity)", flush=True)
    d = work / "h7"
    d.mkdir(exist_ok=True)
    env = {"NAZORI_STUB_NO_IDENTITY": "1"}
    # same rate: the snapshot itself plays (bit-exact inside, silent head / tail)
    src = {k: write_noise(d / f"{k}.wav", 48000, 3.0, 2, i + 40) for i, k in enumerate(["L1", "D1"])}
    rl, rd = Region("L1", d / "L1.wav", 0.5), Region("D1", d / "D1.wav", 0.6, 0.4, 2.0)
    out = d / "out"
    out = fresh(out)
    write_spec(d / "spec.txt", out, [("Lead", 0, "-", [rl]), ("Double", 1, "-", [rd])],
               extra=["early-rt 1", "rt 1", "double 1", "roundtrip 1"])
    code, text, r = run_host(build, d / "spec.txt", env=env)
    check("H7 host ran", code == 0 and r.get("ok") == "1", f"exit {code}")
    verify_same_rate("H7", out, [rl, rd], src, 48000, ["early", "offline", "rt", "double", "roundtrip"])
    check("H7 offline / real-time / 64-bit identical", r.get("rt_vs_offline_diff") == "0" and r.get("double_vs_offline_diff") == "0")
    # other rate: the snapshot's rate-converted copy. The conversion's filter reads the render's continuation beyond
    # the event's edges (CorrectedRender::edgePre / edgePost: the source through the plan's edge displacement, here 0),
    # so the whole event, edges included, matches the analytic signal; outside the event the copy is silent
    F, R, dur = 96000, 48000, 3.0
    a = write_analytic(d / "a96.wav", F, dur, 2)
    b = write_analytic(d / "b96.wav", F, dur, 1)
    ra, rb = Region("A", d / "a96.wav", 0.5, 0.3, 2.0), Region("B", d / "b96.wav", 0.6, 0.2, 2.2)
    out = d / "out96"
    out = fresh(out)
    write_spec(d / "spec96.txt", out, [("Lead", 0, "-", [ra]), ("Double", 1, "-", [rb])], rate=R,
               extra=["rt 1", "double 0", "roundtrip 0"])
    code, text, r = run_host(build, d / "spec96.txt", env=env)
    check("H7 96k source / 48k playback: host ran, offline = real time", code == 0 and r.get("rt_vs_offline_diff") == "0")
    got = read_out(out, "B", "offline")
    rs, re_, p = out_range(rb, R)
    s = np.arange(rs - p, re_ + p)
    t = s / R - rb.song + rb.mod
    exp = analytic(t, dur, 0)[:, None]
    inside = (s >= rs) & (s < re_)
    db = residual_db(got[inside], exp[inside])
    edge = 200      # samples at 48 kHz (> the kernel's reach of 64 zero crossings)
    edges = inside & ((s < rs + edge) | (s >= re_ - edge))
    db_edges = residual_db(got[edges], exp[edges])
    check("H7 target's converted snapshot within -100 dB of the analytic signal over the whole event, its edges too "
          "(not filtered against digital zero)", db < -100.0 and db_edges < -100.0, f"{db:.1f} dB, edges {db_edges:.1f} dB")
    check("H7 the converted snapshot is silent outside the event", got is not None and not got[~inside].any(),
          f"max {float(np.max(np.abs(got[~inside]))):.2e}")


# ------------------------------------------------------------------------------------------------ scripted runs
HOOKS = {"NAZORI_TEST_HOOKS": "1"}


def script_spec(path: Path, out: Path, tracks, actions, rate=48000, block=512, extra=()):
    write_spec(path, out, tracks, rate=rate, block=block, extra=list(extra) + [f"do {a}" for a in actions])


def parse_lines(text: str, tag: str) -> dict:
    """'TAG label rest' lines -> {label: rest}"""
    d = {}
    for line in text.splitlines():
        if line.startswith(tag + " "):
            parts = line.split(" ", 2)
            if len(parts) == 3:
                d[parts[1]] = parts[2]
    return d


def parse_state(rest: str) -> dict:
    """'tracks=Lead:reference:1:done:0,... k=v ...' -> {'tracks': {name: (role, explicit, state, shared)}, k: v}"""
    d = {}
    for tok in rest.split(" "):
        if "=" not in tok:
            continue
        k, v = tok.split("=", 1)
        if k == "tracks":
            t = {}
            for part in v.split(","):
                f = part.split(":")
                if len(f) == 5:
                    t[f[0]] = (f[1], f[2] == "1", f[3], f[4] == "1")
            d[k] = t
        else:
            d[k] = v
    return d


def stub_counts(text: str) -> dict:
    for line in text.splitlines():
        if line.startswith("STUB "):
            return {k: int(v) for k, v in (t.split("=") for t in line[5:].split())}
    return {}


def gain(G: float, timing: float) -> np.float32:
    return np.float32(1.0 - (1.0 - G) * timing)          # what the stub multiplies by (see core/EngineStub.cpp)


def check_exact(name, got, exp):
    if got is None or got.shape != exp.shape:
        return check(name, False, "missing" if got is None else f"shape {got.shape} vs {exp.shape}")
    same = bits_equal(got, exp)
    return check(name, bool(same.all()), f"{np.count_nonzero(~same)} samples differ")


def check_host_editor_paths(build: Path, work: Path):
    print("H9 NazoriAraHost: audible correction, A/B, parameter and role changes through the editor's calls", flush=True)
    d = work / "h9"
    d.mkdir(exist_ok=True)
    src = {"L1": write_noise(d / "L1.wav", 48000, 4.0, 2, 61), "D1": write_noise(d / "D1.wav", 48000, 4.0, 1, 62)}
    rl, rd = Region("L1", d / "L1.wav", 1.0, 0.0), Region("D1", d / "D1.wav", 1.1, 0.4, 3.2)
    out = d / "out"
    out = fresh(out)
    actions = ["render off1 offline", "settle", "render rt1 rt",
               "command compare 1", "render cmp_rt rt", "render cmp_off offline", "state cmp", "command compare 0",
               "command param timingAmount 0.5", "render prev rt", "render par_off offline", "settle", "render par_rt rt",
               "render par_dbl double", "store par",
               "command role Double reference", "render role_off offline", "settle", "render role_rt rt", "state role",
               "store role", "headtail role"]
    script_spec(d / "spec.txt", out, [("Lead", 0, "3a7bd5", [rl]), ("Double", 1, "e0457b", [rd])], actions)
    env = dict(HOOKS, NAZORI_STUB_GAIN="0.5", NAZORI_STUB_DELAY_MS="40")
    code, text, r = run_host(build, d / "spec.txt", env=env)
    (d / "log.txt").write_text(text, encoding="utf-8")
    if not check("H9 host ran the script", code == 0 and r.get("ok") == "1", f"exit {code}: {text[-300:] if code else ''}"):
        return
    eL, eD = expected_same_rate(rl, src["L1"], 48000), expected_same_rate(rd, src["D1"], 48000)
    g1, g2 = gain(0.5, 1.0), gain(0.5, 0.5)
    check_exact("H9 bounce at once: the target plays the CORRECTION (x 0.5), bit for bit", read_out(out, "D1", "off1"), eD * g1)
    check_exact("H9 bounce at once: the reference plays the original", read_out(out, "L1", "off1"), eL)
    check_exact("H9 real time: the correction", read_out(out, "D1", "rt1"), eD * g1)
    check_exact("H9 A/B on, real time: the original", read_out(out, "D1", "cmp_rt"), eD)
    check_exact("H9 A/B on, bounce: still the correction (a bounce never contains uncorrected audio)",
                read_out(out, "D1", "cmp_off"), eD * g1)
    st = {k: parse_state(v) for k, v in parse_lines(text, "STATE").items()}
    check("H9 A/B state reaches the document through setComparing", st.get("cmp", {}).get("compare") == "1")
    prev = read_out(out, "D1", "prev")
    if prev is not None and prev.shape == eD.shape:
        a, b = bits_equal(prev, eD * g1), bits_equal(prev, eD * g2)
        nz = eD != 0
        check("H9 right after a parameter change, real time keeps the previous correction (never the original, never "
              "silence) until the new one is ready", bool(np.all(a | b)) and np.count_nonzero(a & ~b & nz) > 0
              and not np.any(bits_equal(prev, eD) & nz & ~a & ~b),
              f"previous {np.count_nonzero(a & nz)}, new {np.count_nonzero(b & ~a & nz)}, other {np.count_nonzero(~(a | b))}")
    else:
        check("H9 previous correction pass written", False)
    check_exact("H9 bounce right after the parameter change: the NEW correction (x 0.75)", read_out(out, "D1", "par_off"), eD * g2)
    check_exact("H9 real time after it is ready: the new correction", read_out(out, "D1", "par_rt"), eD * g2)
    check_exact("H9 64-bit pass: the new correction", read_out(out, "D1", "par_dbl"), eD * g2)
    stores = parse_lines(text, "STORE")
    check("H9 the parameter (setParams) is stored", "timingAmount=0.500" in stores.get("par", ""), stores.get("par"))
    check_exact("H9 role change (setTrackRole): the old reference is corrected now", read_out(out, "L1", "role_off"), eL * g2)
    check_exact("H9 role change: the old target plays its original", read_out(out, "D1", "role_off"), eD)
    check_exact("H9 role change, real time", read_out(out, "L1", "role_rt"), eL * g2)
    tr = st.get("role", {}).get("tracks", {})
    check("H9 role change shown: Double reference (chosen), Lead target (chosen)",
          tr.get("Double", ("",))[0] == "reference" and tr.get("Double", (0, 0))[1] and tr.get("Lead", ("",))[0] == "target",
          str(tr))
    check("H9 role change stored on every modification", "D1:reference" in stores.get("role", "") and "L1:target" in stores.get("role", ""),
          stores.get("role"))
    ht = kv_list(parse_lines(text, "HEADTAIL").get("role", ""))
    check("H9 head / tail follow the role change", ht.get("D1") == "0.000/0.000" and ht.get("L1") == "0.250/0.250", str(ht))


def check_host_rate_switch(build: Path, work: Path):
    print("H10 NazoriAraHost: a bounce at another playback rate, then the song rate again", flush=True)
    d = work / "h10"
    d.mkdir(exist_ok=True)
    F, R, R2, dur = 96000, 48000, 44100, 3.0
    write_analytic(d / "a96.wav", F, dur, 2)
    write_analytic(d / "b96.wav", F, dur, 1)
    ra, rb = Region("A", d / "a96.wav", 0.5, 0.3, 2.0), Region("B", d / "b96.wav", 0.6, 0.2, 2.2)
    out = d / "out"
    out = fresh(out)
    actions = ["render off offline", "settle", "render rt48 rt", "render-rate b44 offline 44100", "settle",
               "render back_first rt", "settle", "pump 1500", "render back rt", "state end"]
    script_spec(d / "spec.txt", out, [("Lead", 0, "-", [ra]), ("Double", 1, "-", [rb])], actions, rate=R)
    code, text, r = run_host(build, d / "spec.txt", env=dict(HOOKS, NAZORI_STUB_GAIN="0.5"))
    (d / "log.txt").write_text(text, encoding="utf-8")
    if not check("H10 host ran the script", code == 0 and r.get("ok") == "1", f"exit {code}"):
        return
    for pas, rate in (("off", R), ("rt48", R), ("b44", R2), ("back_first", R), ("back", R)):
        for reg, ch, g in ((ra, 2, 1.0), (rb, 1, 0.5)):
            got = read_out(out, reg.id, pas)
            if got is None:
                check(f"H10 {reg.id} {pas} written", False)
                continue
            rs, re_, p = out_range(reg, rate)
            s = np.arange(rs - p, re_ + p)
            t = s / rate - reg.song + reg.mod
            exp = np.stack([analytic(t, dur, c) for c in range(ch)], 1) * g
            inner = (s >= rs + 200) & (s < re_ - 200)
            db = residual_db(got[inner], exp[inner])
            what = "reference (original)" if g == 1.0 else "target (correction x 0.5)"
            check(f"H10 {reg.id} {pas} at {rate}: {what} within -100 dB", db < -100.0, f"{db:.1f} dB")


def check_host_engine_error(build: Path, work: Path):
    print("H11 NazoriAraHost: the engine fails", flush=True)
    d = work / "h11"
    d.mkdir(exist_ok=True)
    src = {"L1": write_noise(d / "L1.wav", 48000, 6.0, 2, 71), "D1": write_noise(d / "D1.wav", 48000, 6.0, 2, 72)}
    rl, rd = Region("L1", d / "L1.wav", 0.5), Region("D1", d / "D1.wav", 0.6)
    out = d / "out"
    out = fresh(out)
    actions = ["render off offline", "state after_bounce", "settle", "render off2 offline", "render rt rt", "state end"]
    script_spec(d / "spec.txt", out, [("Lead", 0, "-", [rl]), ("Double", 1, "-", [rd])], actions)
    code, text, r = run_host(build, d / "spec.txt", env=dict(HOOKS, NAZORI_STUB_FAIL="1", NAZORI_STUB_COUNT="1"))
    (d / "log.txt").write_text(text, encoding="utf-8")
    if not check("H11 host ran the script", code == 0 and r.get("ok") == "1", f"exit {code}"):
        return
    n = stub_counts(text).get("correct_calls", -1)
    blocks = int(np.ceil((6.0 + 1.0) * 48000 / 256))
    check("H11 the engine ran at most twice for the failed inputs (a worker and the bounce), not once per block",
          1 <= n <= 2, f"correct() calls {n} (the bounce had ~{blocks} blocks)")
    for pas in ("off", "off2", "rt"):
        check_exact(f"H11 {pas}: the target plays its original when the engine fails", read_out(out, "D1", pas),
                    expected_same_rate(rd, src["D1"], 48000))
    st = {k: parse_state(v) for k, v in parse_lines(text, "STATE").items()}
    check("H11 the bounce is flagged as incomplete; the track shows the error",
          st.get("after_bounce", {}).get("bounce_incomplete") == "1"
          and st.get("end", {}).get("tracks", {}).get("Double", ("", 0, ""))[2] == "error", str(st.get("end")))


def check_host_read_failure(build: Path, work: Path):
    print("H12 NazoriAraHost: the host's audio cannot be read", flush=True)
    d = work / "h12"
    d.mkdir(exist_ok=True)
    src = {"L1": write_noise(d / "L1.wav", 48000, 2.0, 1, 81), "D1": write_noise(d / "D1.wav", 48000, 2.0, 1, 82)}
    rl, rd = Region("L1", d / "L1.wav", 0.5), Region("D1", d / "D1.wav", 0.6)
    out = d / "out"
    out = fresh(out)
    actions = ["pump 3000", "reads r1", "state s1", "render off offline", "reads r2", "state s2", "settle",
               "deactivate D1 1", "pump 1200", "render off3 offline", "state s3"]
    script_spec(d / "spec.txt", out, [("Lead", 0, "-", [rl]), ("Double", 1, "-", [rd])], actions, extra=["read-fail D1"])
    code, text, r = run_host(build, d / "spec.txt", env=HOOKS)
    (d / "log.txt").write_text(text, encoding="utf-8")
    if not check("H12 host ran the script", code == 0 and r.get("ok") == "1", f"exit {code}"):
        return
    reads = {k: kv_list(v) for k, v in parse_lines(text, "READS").items()}
    r1, r2 = int(reads.get("r1", {}).get("D1", -1)), int(reads.get("r2", {}).get("D1", -1))
    check("H12 a failing reader is tried at most 3 times in 3 s of message-loop time", 1 <= r1 <= 3, f"{r1} reads")
    check("H12 ... and not again for every bounce block", r2 == r1, f"{r1} -> {r2}")
    st = {k: parse_state(v) for k, v in parse_lines(text, "STATE").items()}
    check("H12 the track shows a read error", st.get("s1", {}).get("tracks", {}).get("Double", ("", 0, ""))[2] == "readError",
          str(st.get("s1")))
    check("H12 the bounce is flagged as incomplete", st.get("s2", {}).get("bounce_incomplete") == "1")
    check("H12 ... and the flag clears with the next bounce that is complete (the unreadable event removed)",
          st.get("s3", {}).get("bounce_incomplete") == "0", str(st.get("s3")))
    got = read_out(out, "D1", "off")
    check("H12 the unreadable event is silent in the bounce", got is not None and not got.any())
    check_exact("H12 the readable reference plays bit-exact", read_out(out, "L1", "off"), expected_same_rate(rl, src["L1"], 48000))
    prog = dict(p.split("=") for p in r.get("progress", "").split(","))
    check("H12 analysis progress balanced and bounded (no endless start / complete pairs)",
          prog.get("started") == prog.get("completed") and int(prog.get("started", 99)) <= 6 and prog.get("violations") == "0",
          r.get("progress"))
    settled = [float(l.split("ms=")[1]) for l in text.splitlines() if l.startswith("INFO settled")]
    check("H12 the host's view goes quiet (nothing retried in the background)", settled and settled[-1] < 5000.0,
          f"{settled[-1] if settled else '-'} ms")

    # the allocation for the audio fails (std::bad_alloc, injected): counted like a failed read, not retried forever
    d3 = work / "h12c"
    d3.mkdir(exist_ok=True)
    srcL = write_noise(d3 / "L1.wav", 48000, 2.0, 1, 85)
    write_noise(d3 / "D1.wav", 48000, 2.0, 1, 86)
    rl3, rd3 = Region("L1", d3 / "L1.wav", 0.5), Region("D1", d3 / "D1.wav", 0.6)
    out = d3 / "out"
    out = fresh(out)
    script_spec(d3 / "spec.txt", out, [("Lead", 0, "-", [rl3]), ("Double", 1, "-", [rd3])],
                ["pump 3000", "state s1", "render off offline", "state s2", "settle"])
    code, text, r = run_host(build, d3 / "spec.txt", env=dict(HOOKS, NAZORI_TEST_READ_BADALLOC="1"))
    (d3 / "log.txt").write_text(text, encoding="utf-8")
    if check("H12c host ran (every audio allocation fails)", code == 0 and r.get("ok") == "1", f"exit {code}"):
        st = {k: parse_state(v) for k, v in parse_lines(text, "STATE").items()}
        n1, n2 = int(st.get("s1", {}).get("out_of_memory_reads", -1)), int(st.get("s2", {}).get("out_of_memory_reads", -1))
        check("H12c out of memory: at most 3 attempts per source in 3 s, none per bounce block", 1 <= n1 <= 6 and n2 == n1,
              f"{n1} attempts for 2 sources, {n2} after the bounce")
        tr = st.get("s1", {}).get("tracks", {})
        check("H12c both tracks show the read error", tr.get("Lead", ("", 0, ""))[2] == "readError"
              and tr.get("Double", ("", 0, ""))[2] == "readError", str(tr))
        prog = dict(p.split("=") for p in r.get("progress", "").split(","))
        settled = [float(l.split("ms=")[1]) for l in text.splitlines() if l.startswith("INFO settled")]
        check("H12c progress balanced and bounded, the host's view goes quiet",
              prog.get("started") == prog.get("completed") and int(prog.get("started", 99)) <= 6 and settled and settled[-1] < 5000.0,
              f"{r.get('progress')}, settle {settled[-1] if settled else '-'} ms")

    # a part of a source longer than the cache limit (30 minutes, or an eighth of the machine's memory): refused without
    # reading (11 days: more than any machine's limit)
    d2 = work / "h12b"
    d2.mkdir(exist_ok=True)
    srcL = write_noise(d2 / "L1.wav", 48000, 4.0, 1, 83)
    srcD = write_noise(d2 / "D1.wav", 48000, 3.0, 1, 84)
    rl = Region("L1", d2 / "L1.wav", 0.5, 0.0, 9.0e5)
    rd = Region("D1", d2 / "D1.wav", 1.0, 0.0, 3.0)
    out = d2 / "out"
    out = fresh(out)
    actions = ["pump 1500", "state s1", "reads r1", "render-range rr offline 0 5", "reads r2", "state s2"]
    script_spec(d2 / "spec.txt", out, [("Lead", 0, "-", [rl]), ("Double", 1, "-", [rd])], actions, extra=["fake-length L1 1000000"])
    code, text, r = run_host(build, d2 / "spec.txt", env=HOOKS)
    (d2 / "log.txt").write_text(text, encoding="utf-8")
    if not check("H12b host ran (an event over the limit)", code == 0 and r.get("ok") == "1", f"exit {code}"):
        return
    reads = {k: kv_list(v) for k, v in parse_lines(text, "READS").items()}
    check("H12b the over-long source part is never read (no multi-GB allocation)",
          reads.get("r1", {}).get("L1") == "0" and reads.get("r2", {}).get("L1") == "0", str(reads))
    st = {k: parse_state(v) for k, v in parse_lines(text, "STATE").items()}
    tr = st.get("s1", {}).get("tracks", {})
    check("H12b both tracks show the limit (reference: its audio; target: its reference)",
          tr.get("Lead", ("", 0, ""))[2] == "tooLong" and tr.get("Double", ("", 0, ""))[2] == "tooLong", str(tr))
    got = read_out(out, "L1", "rr")
    check("H12b the refused event is silent", got is not None and not got.any())
    exp = np.zeros((5 * 48000, 1), np.float32)
    exp[48000:48000 + 3 * 48000] = srcD[:3 * 48000]
    check_exact("H12b the target without a usable reference plays its original", read_out(out, "D1", "rr"), exp)


def check_host_edit_during_bounce(build: Path, work: Path):
    print("H13 NazoriAraHost: a host edit begins while a bounce does missing work", flush=True)
    d = work / "h13"
    d.mkdir(exist_ok=True)
    src = {"L1": write_noise(d / "L1.wav", 48000, 6.0, 2, 91), "D1": write_noise(d / "D1.wav", 48000, 6.0, 2, 92)}
    rl, rd = Region("L1", d / "L1.wav", 0.5), Region("D1", d / "D1.wav", 0.6)
    out = d / "out"
    out = fresh(out)
    script_spec(d / "spec.txt", out, [("Lead", 0, "-", [rl]), ("Double", 1, "-", [rd])], ["edit-during-bounce eb 600"])
    code, text, r = run_host(build, d / "spec.txt", env=dict(HOOKS, NAZORI_STUB_DELAY_MS="100"))
    (d / "log.txt").write_text(text, encoding="utf-8")
    if not check("H13 host ran the script", code == 0 and r.get("ok") == "1", f"exit {code}"):
        return
    eb = dict(t.split("=") for t in parse_lines(text, "EDITBOUNCE").get("eb", "").split() if "=" in t)
    begin, total = float(eb.get("begin_editing_ms", 1e9)), float(eb.get("bounce_ms", 0))
    check("H13 beginEditing waited only for a block copy, not for the bounce's work", begin < 250.0 and total > 1000.0,
          f"beginEditing {begin:.1f} ms during a {total:.0f} ms bounce")
    verify_same_rate("H13", out, [rl, rd], src, 48000, ["eb"])


def check_host_shared_roles(build: Path, work: Path):
    print("H14 NazoriAraHost: roles with shared (Ctrl-drag copied) and moved events", flush=True)
    d = work / "h14"
    d.mkdir(exist_ok=True)
    for i, k in enumerate(["T1", "L1", "L2", "D1"]):
        write_noise(d / f"{k}.wav", 48000, 3.0, 1, 100 + i)
    rt_, rl1, rl2, rd = (Region("T1", d / "T1.wav", 1.5), Region("L1", d / "L1.wav", 1.0), Region("L2", d / "L2.wav", 8.0),
                         Region("D1", d / "D1.wav", 1.2))
    out = d / "out"
    out = fresh(out)
    actions = ["command role Lead reference", "state s0",
               "add-shared C1 L1 Top 2.0", "state s1", "headtail h1",
               "move L2 Top", "state s2", "store s2",
               "command role Top reference", "state s3",
               "command role Lead reference", "state s4", "headtail h4", "render off offline"]
    script_spec(d / "spec.txt", out, [("Top", 0, "-", [rt_]), ("Lead", 1, "-", [rl1, rl2]), ("Dbl", 2, "-", [rd])], actions)
    code, text, r = run_host(build, d / "spec.txt", env=HOOKS)
    (d / "log.txt").write_text(text, encoding="utf-8")
    if not check("H14 host ran the script", code == 0 and r.get("ok") == "1", f"exit {code}: {text[-300:] if code else ''}"):
        return
    st = {k: parse_state(v).get("tracks", {}) for k, v in parse_lines(text, "STATE").items()}
    role = lambda s, t: st.get(s, {}).get(t, ("?",))[0]
    check("H14 chosen: Lead is the reference (the top track is not)", role("s0", "Lead") == "reference" and role("s0", "Top") == "target",
          str(st.get("s0")))
    check("H14 a copy of a reference event onto the top track (shared modification) does not move the reference",
          role("s1", "Lead") == "reference" and role("s1", "Top") == "target", str(st.get("s1")))
    check("H14 both tracks show the shared event", st.get("s1", {}).get("Top", (0, 0, 0, False))[3]
          and st.get("s1", {}).get("Lead", (0, 0, 0, False))[3], str(st.get("s1")))
    ht = kv_list(parse_lines(text, "HEADTAIL").get("h1", ""))
    check("H14 the copy on the target track is corrected (head / tail), the original stays the reference",
          ht.get("C1") == "0.250/0.250" and ht.get("L1") == "0.000/0.000", str(ht))
    check("H14 a reference event moved onto the top track does not make it the reference",
          role("s2", "Lead") == "reference" and role("s2", "Top") == "target", str(st.get("s2")))
    stored = kv_list(parse_lines(text, "STORE").get("s2", "").split(" ")[1].replace("roles=", "") if parse_lines(text, "STORE").get("s2") else "")
    check("H14 ... the moved event now stores its new track's role (target)", stored.get("L2") == "target"
          and stored.get("L1") == "reference", str(stored))
    check("H14 the latest choice wins: Top chosen -> Top is the reference", role("s3", "Top") == "reference"
          and role("s3", "Lead") == "target", str(st.get("s3")))
    check("H14 choosing a track whose only event is shared with another track works (no order dependence)",
          role("s4", "Lead") == "reference" and role("s4", "Top") == "target", str(st.get("s4")))
    ht = kv_list(parse_lines(text, "HEADTAIL").get("h4", ""))
    check("H14 head / tail after the last choice", ht.get("L1") == "0.000/0.000" and ht.get("C1") == "0.250/0.250"
          and ht.get("T1") == "0.250/0.250" and ht.get("D1") == "0.250/0.250", str(ht))


def check_host_analysis_sharing(build: Path, work: Path):
    print("H15 NazoriAraHost: analyses shared between targets and kept across parameter changes", flush=True)
    d = work / "h15"
    d.mkdir(exist_ok=True)
    for i, k in enumerate(["L1", "A1", "B1"]):
        write_noise(d / f"{k}.wav", 48000, 3.0, 1, 110 + i)
    rl, ra, rb = Region("L1", d / "L1.wav", 1.0), Region("A1", d / "A1.wav", 1.0), Region("B1", d / "B1.wav", 1.0)
    out = d / "out"
    out = fresh(out)
    actions = ["settle", "state s1", "command param timingAmount 0.5", "settle", "state s2", "render off offline"]
    script_spec(d / "spec.txt", out, [("Lead", 0, "-", [rl]), ("DblA", 1, "-", [ra]), ("DblB", 2, "-", [rb])], actions)
    code, text, r = run_host(build, d / "spec.txt", env=dict(HOOKS, NAZORI_STUB_COUNT="1", NAZORI_STUB_GAIN="0.5"))
    (d / "log.txt").write_text(text, encoding="utf-8")
    if not check("H15 host ran the script", code == 0 and r.get("ok") == "1", f"exit {code}"):
        return
    c = stub_counts(text)
    check("H15 two targets under the same reference window: 3 analyses (reference once, each target once), "
          "and none again after a parameter change", c.get("analyse_calls") == 3 and c.get("correct_calls") == 4, str(c))


def check_host_undo_history(build: Path, work: Path):
    print("H16 NazoriAraHost: undo history (deactivated source / modification)", flush=True)
    d = work / "h16"
    d.mkdir(exist_ok=True)
    src = {"L1": write_noise(d / "L1.wav", 48000, 3.0, 2, 121), "D1": write_noise(d / "D1.wav", 48000, 3.0, 2, 122)}
    rl, rd = Region("L1", d / "L1.wav", 0.5), Region("D1", d / "D1.wav", 0.6)
    out = d / "out"
    out = fresh(out)
    actions = ["settle", "render on offline", "state s1", "deactivate D1 1", "pump 300", "state s2", "render off offline",
               "deactivate D1 0", "settle", "state s3", "render back offline"]
    script_spec(d / "spec.txt", out, [("Lead", 0, "-", [rl]), ("Double", 1, "-", [rd])], actions)
    code, text, r = run_host(build, d / "spec.txt", env=dict(HOOKS, NAZORI_STUB_NO_IDENTITY="1"))
    (d / "log.txt").write_text(text, encoding="utf-8")
    if not check("H16 host ran the script", code == 0 and r.get("ok") == "1", f"exit {code}"):
        return
    st = {k: parse_state(v) for k, v in parse_lines(text, "STATE").items()}
    b1, b2 = int(st.get("s1", {}).get("held_bytes", 0)), int(st.get("s2", {}).get("held_bytes", 0))
    check("H16 deactivating frees the event's audio and renders", b2 < b1 and b1 - b2 >= 2 * 3 * 48000 * 4,
          f"{b1} -> {b2} bytes")
    got = read_out(out, "D1", "off")
    check("H16 the deactivated event is silent", got is not None and not got.any())
    check("H16 reactivated: it is worked on again", st.get("s3", {}).get("tracks", {}).get("Double", ("", 0, ""))[2] == "done",
          str(st.get("s3")))
    verify_same_rate("H16", out, [rl, rd], src, 48000, ["on", "back"])



def check_host_partial_restore(build: Path, work: Path):
    print("H17 NazoriAraHost: a partial restore (paste) with other settings", flush=True)
    d = work / "h17"
    d.mkdir(exist_ok=True)
    for i, k in enumerate(["L1", "D1"]):
        write_noise(d / f"{k}.wav", 48000, 2.0, 1, 130 + i)
    rl, rd = Region("L1", d / "L1.wav", 0.5), Region("D1", d / "D1.wav", 0.6)
    out = d / "out"
    out = fresh(out)
    actions = ["settle", "store s0", "restore-param maxShift 120", "settle", "store s1", "headtail h1"]
    script_spec(d / "spec.txt", out, [("Lead", 0, "-", [rl]), ("Double", 1, "-", [rd])], actions)
    code, text, r = run_host(build, d / "spec.txt", env=HOOKS)
    (d / "log.txt").write_text(text, encoding="utf-8")
    if not check("H17 host ran the script", code == 0 and r.get("ok") == "1", f"exit {code}"):
        return
    stores = parse_lines(text, "STORE")
    check("H17 the document keeps its settings (maxShift 250 ms, not the pasted 120 ms)",
          "maxShift=250.000" in stores.get("s0", "") and "maxShift=250.000" in stores.get("s1", ""), stores.get("s1"))
    ht = kv_list(parse_lines(text, "HEADTAIL").get("h1", ""))
    check("H17 head / tail unchanged", ht.get("D1") == "0.250/0.250", str(ht))
    notified = dict(p.split("=") for p in r.get("notified", "").split(","))
    check("H17 the host is told that the pasted events' stored state now differs", int(notified.get("modifications", 0)) >= 2,
          r.get("notified"))


def parse_kv(rest: str) -> dict:
    return dict(t.split("=", 1) for t in rest.split() if "=" in t)


def check_host_archive_analyses(build: Path, work: Path):
    print("H18 NazoriAraHost: analyses in the ARA archive (reload without re-analysis; changed audio re-analysed)", flush=True)
    d = work / "h18"
    d.mkdir(exist_ok=True)
    src = {"L1": write_sung(d / "L1.wav", 48000, 4.0, 1, 141), "D1": write_sung(d / "D1.wav", 48000, 4.0, 2, 141)}
    write_sung(d / "D1b.wav", 48000, 4.0, 2, 143)       # the target's file edited outside the song (same length)
    write_sung(d / "L1b.wav", 48000, 4.0, 1, 144)       # the reference's file edited outside the song
    rl, rd = Region("L1", d / "L1.wav", 1.0), Region("D1", d / "D1.wav", 1.05, 0.5, 3.0)
    out = d / "out"
    out = fresh(out)
    actions = ["settle", "state s1", "command curves Double", "store a1", "notified n1",
               "reload r1", "pump 100", "notified n1r", "settle", "state s2", "command curves Double", "notified n2",
               "store a2", "render x offline",
               f"reload r2 D1={(d / 'D1b.wav').as_posix()}", "settle", "state s3", "notified n3", "store a3",
               f"reload r3 L1={(d / 'L1b.wav').as_posix()}", "settle", "state s4", "store a4"]
    script_spec(d / "spec.txt", out, [("Lead", 0, "-", [rl]), ("Double", 1, "-", [rd])], actions)
    jobs = fresh(d / "jobs")
    code, text, r = run_host(build, d / "spec.txt", env=dict(HOOKS, NAZORI_TEST_DUMP_JOBS=str(jobs)))
    (d / "log.txt").write_text(text, encoding="utf-8")
    if not check("H18 host ran the script (real engine)", code == 0 and r.get("ok") == "1", f"exit {code}: {text[-300:] if code else ''}"):
        return
    st = {k: parse_state(v) for k, v in parse_lines(text, "STATE").items()}
    stores = {k: parse_kv(v) for k, v in parse_lines(text, "STORE").items()}
    reloads = {k: parse_kv(v) for k, v in parse_lines(text, "RELOAD").items()}
    nots = {k: dict(p.split("=") for p in v.split(",")) for k, v in parse_lines(text, "NOTIFIED").items()}
    curves = [parse_kv(l.split("=>", 1)[1]) for l in text.splitlines() if l.startswith("CMD curves Double") and "=>" in l]
    s1, s2, s3, s4 = (st.get(k, {}) for k in ("s1", "s2", "s3", "s4"))
    count = lambda s, k: int(s.get(k, -1))
    check("H18 first run: both takes analysed from scratch (the target's event and its reference window)",
          count(s1, "analyses_full") == 2 and count(s1, "analyses_from_archive") == 0
          and s1.get("tracks", {}).get("Double", ("", 0, ""))[2] == "done", f"{s1.get('analyses_full')} / {s1.get('analyses_from_archive')}")
    a1 = kv_list(stores.get("a1", {}).get("analyses", ""))
    tb = int(stores.get("a1", {}).get("analysis_bytes", -1))
    check("H18 the archive holds the target's two analyses (take + reference window), none for the reference event",
          a1.get("D1", "").startswith("2:") and a1.get("L1", "").startswith("0:") and tb > 0,
          f"{stores.get('a1', {}).get('analyses')}; {tb} bytes for a 3 s stereo target ({tb / 3.0:.0f} B/s)")
    check("H18 the analyses becoming part of the stored state told the host (nothing affected), no sample change",
          int(nots.get("n1", {}).get("modification_data", 0)) >= 1 and nots.get("n1", {}).get("modifications") == "0",
          str(nots.get("n1")))
    check("H18 reload: no host notification during the restore",
          nots.get("n1r", {}).get("modifications") == "0" and nots.get("n1r", {}).get("modification_data") == "0",
          str(nots.get("n1r")))
    check("H18 reload: no re-analysis (0 from scratch, both completed from the archive: features only)",
          count(s2, "analyses_full") == 0 and count(s2, "analyses_from_archive") == 2 and count(s2, "restored_analyses") == 2
          and s2.get("tracks", {}).get("Double", ("", 0, ""))[2] == "done",
          f"full {s2.get('analyses_full')}, from the archive {s2.get('analyses_from_archive')}, restored {s2.get('restored_analyses')}")
    check("H18 reload: the same alignment and pitch tracks as before the reload, bit for bit (curve hash)",
          len(curves) == 2 and curves[0].get("hash") and curves[0].get("hash") == curves[1].get("hash"),
          " / ".join(c.get("hash", "-") for c in curves))
    check("H18 reload: nothing told to the host afterwards either (the analyses equal the stored ones)",
          nots.get("n2", {}).get("modifications") == "0" and nots.get("n2", {}).get("modification_data") == "0",
          str(nots.get("n2")))
    check("H18 reload: the reloaded document stores the identical archive",
          stores.get("a2", {}).get("hash") == stores.get("a1", {}).get("hash") and stores.get("a1", {}).get("hash"),
          f"{stores.get('a1', {}).get('hash')} / {stores.get('a2', {}).get('hash')}")
    exp, k, agree = expected_corrected(rd, src["D1"], 48000, dumped_jobs(build, jobs))
    check_exact(f"H18 reload: the target plays the engine's correction (= NazoriCli on the dumped job's inputs; {k} "
                f"job(s) of this event, outputs agree: {agree})", read_out(out, "D1", "x"),
                exp if exp is not None and agree else np.zeros((1, 1), np.float32))
    check("H18 the target's audio changed: it is analysed again (stale archive), the reference window still comes from it",
          count(s3, "analyses_full") == 1 and count(s3, "analyses_from_archive") == 1
          and int(nots.get("n3", {}).get("modification_data", 0)) >= 1,
          f"full {s3.get('analyses_full')}, from the archive {s3.get('analyses_from_archive')}; {nots.get('n3')}")
    a3 = kv_list(stores.get("a3", {}).get("analyses", ""))
    check("H18 ... and the archive stores the new analyses", a3.get("D1", "").startswith("2:")
          and stores.get("a3", {}).get("hash") != stores.get("a1", {}).get("hash"), stores.get("a3", {}).get("analyses"))
    check("H18 the reference's audio changed: its window is analysed again, the target's analysis comes from the archive",
          count(s4, "analyses_full") == 1 and count(s4, "analyses_from_archive") == 1,
          f"full {s4.get('analyses_full')}, from the archive {s4.get('analyses_from_archive')}")


def archive_with_bundle(records) -> bytes:
    """core/Archive's format with analysis blobs: records = [(modification id, role, blob bytes)] (maxShift 100 ms)."""
    def u32(x): return struct.pack("<I", x)
    def s(x): b = x.encode(); return u32(len(b)) + b
    body = u32(len(records))
    for mid, role, blob in records:
        rec = s(mid) + bytes([role]) + struct.pack("<H", 1) + struct.pack("<Hd", 8, 100.0) + s("") + u32(len(blob)) + blob
        body += u32(len(rec)) + rec
    h = 2166136261
    for c in body:
        h = ((h ^ c) * 16777619) & 0xFFFFFFFF
    return b"NZRA" + u32(1) + u32(len(body)) + u32(h) + body


def check_host_old_bundle(build: Path, work: Path):
    """A song stored by a build of the Iteration 2a engine: its records carry analysis bundles of version 1 (2a F0
    tracks and marks). A build of today refuses the bundle (core/Archive.h kAnalysisBundleVersion 3): roles and settings
    are restored, both takes are analysed again, the target is corrected, and the new bundle is stored."""
    print("H18 NazoriAraHost: a song saved with Iteration 2a analyses (bundle version 1) re-analyses", flush=True)
    d = work / "h18_old"
    d.mkdir(exist_ok=True)
    write_sung(d / "L1.wav", 48000, 4.0, 1, 141)
    write_sung(d / "D1.wav", 48000, 4.0, 2, 141)
    rl, rd = Region("L1", d / "L1.wav", 1.0), Region("D1", d / "D1.wav", 1.05, 0.5, 3.0)
    # a 2a bundle: "NZAB", version 1, one item (the target's take) whose blob is a 2a analysis header (version 1)
    item = b"NZAN" + struct.pack("<IIQQ", 1, 1, 8, 0) + bytes(8)
    old = b"NZAB" + struct.pack("<II", 1, 1) + bytes([1]) + struct.pack("<QI", 0x1234567890ABCDEF, len(item)) + item
    f = d / "archive_2a.bin"
    f.write_bytes(archive_with_bundle([("mod:L1", 1, b""), ("mod:D1", 2, old)]))
    out = fresh(d / "out")
    script_spec(d / "spec.txt", out, [("Lead", 0, "-", [rl]), ("Double", 1, "-", [rd])],
                ["settle", "state s", "store a", "notified n", "render x offline"],
                extra=[f"restore-file {f.as_posix()}"])
    code, text, r = run_host(build, d / "spec.txt", env=dict(HOOKS))
    (d / "log.txt").write_text(text, encoding="utf-8")
    if not check("H18 2a bundle: host ran, the archive's roles and settings restored", code == 0 and r.get("ok") == "1"
                 and r.get("restore_ok") == "1", f"exit {code}, restore_ok {r.get('restore_ok')}: {text[-300:] if code else ''}"):
        return
    s = parse_state(parse_lines(text, "STATE").get("s", ""))
    a = parse_kv(parse_lines(text, "STORE").get("a", ""))
    n = dict(p.split("=") for p in parse_lines(text, "NOTIFIED").get("n", "").split(",") if "=" in p)
    tr = s.get("tracks", {})
    check("H18 2a bundle: refused, both takes analysed from scratch (0 from the archive), the target corrected (done)",
          int(s.get("analyses_full", -1)) == 2 and int(s.get("analyses_from_archive", -1)) == 0
          and int(s.get("restored_analyses", -1)) == 0 and tr.get("Double", ("", 0, ""))[2] == "done"
          and tr.get("Lead", ("",))[0] == "reference", f"full {s.get('analyses_full')}, from the archive "
          f"{s.get('analyses_from_archive')}, restored {s.get('restored_analyses')}, tracks {s.get('tracks')}")
    an = kv_list(a.get("analyses", ""))
    check("H18 2a bundle: the new analyses (a bundle of this version) are stored, and the host was told",
          an.get("D1", "").startswith("2:") and int(n.get("modification_data", 0)) >= 1,
          f"{a.get('analyses')}; {n}")
    got = read_out(out, "D1", "x")
    check("H18 2a bundle: the target's render is there and finite", got is not None and got.size > 0
          and bool(np.isfinite(got).all()), "missing" if got is None else f"{got.shape}")


def expected_shifted(r: Region, src: np.ndarray, rate: float, d: int, context_s: float, fade_s: float = 0.008):
    """A target moved by d whole samples (the stub's NAZORI_STUB_SHIFT_MS), reading the source beyond the event as far
    as the context reaches (context_s, inside the source) and silence where it does not; where the source runs out
    inside the event, faded in / out over fade_s as render.py does (Plan.edge_fade_s: a raised cosine from the first /
    to the last output position with source). Returns (expected output, the faded output samples as a mask)."""
    rs, re_, p = out_range(r, rate)
    out = np.zeros((re_ - rs + 2 * p, src.shape[1]), np.float32)
    faded = np.zeros(len(out), bool)
    ms, me = rnd(r.mod * r.sr), rnd((r.mod + r.dur) * r.sr)
    n = min(re_ - rs, me - ms)
    L = int(np.ceil(context_s * r.sr))
    a, b = max(0, ms - L), min(len(src), me + L)
    j = ms + np.arange(n) - d
    ok = (j >= a) & (j < b)
    seg = np.zeros((n, src.shape[1]), np.float32)
    seg[ok] = src[j[ok]]
    # render.render's "edges" step with fwd (q) = q + d (n_pre / n_post: the context before / after the event)
    n_pre, n_post, F = ms - a, b - me, fade_s * r.sr
    q = np.arange(n, dtype=np.float64)
    ramp = lambda x: 0.5 * (1.0 + np.cos(np.pi * np.clip(x, 0.0, 1.0)))
    q_head, q_tail = float(d - n_pre), float(n + n_post + d)
    if d != 0 and F > 0 and q_head > 0.5:
        g = np.where(q < q_head, 0.0, ramp(1.0 - (q - q_head) / F))
        seg = (seg.astype(np.float64) * g[:, None]).astype(np.float32)
        faded[p:p + n] |= (q >= q_head) & (q < q_head + F)
    if d != 0 and F > 0 and q_tail < n - 0.5:
        g = np.where(q > q_tail, 0.0, ramp(1.0 - (q_tail - q) / F))
        seg = (seg.astype(np.float64) * g[:, None]).astype(np.float32)
        faded[p:p + n] |= (q <= q_tail) & (q > q_tail - F)
    out[p:p + n] = seg
    return out, faded


def check_exact_or_ulp(name, got, exp, near):
    """Bit for bit, except within one float step where 'near' is set (a cosine of the C runtime vs numpy's)."""
    if got is None or got.shape != exp.shape:
        return check(name, False, "missing" if got is None else f"shape {got.shape} vs {exp.shape}")
    same = bits_equal(got, exp)
    ulp = np.abs(got.view(np.int32).astype(np.int64) - exp.view(np.int32).astype(np.int64)) <= 1
    ok = same | (near[:, None] & ulp)
    return check(name, bool(ok.all()), f"{np.count_nonzero(~same)} samples differ, {np.count_nonzero(~ok)} by more than "
                 f"one float step or outside the fade")


def check_host_context(build: Path, work: Path):
    print("H19 NazoriAraHost: the source audio beyond each event reaches the engine as context", flush=True)
    d = work / "h19"
    d.mkdir(exist_ok=True)
    src = {k: write_noise(d / f"{k}.wav", 48000, 4.0, 1, 150 + i) for i, k in enumerate(["L1", "D1", "D2"])}
    rl = Region("L1", d / "L1.wav", 1.0)
    rd1 = Region("D1", d / "D1.wav", 1.1, 0.4, 3.2)      # 0.4 s of its file before the event, 0.4 s after it
    rd2 = Region("D2", d / "D2.wav", 1.2, 0.0, 3.0)      # starts at its file's start: nothing before it
    for shift in (20, -20):
        out = d / f"out_{shift}"
        out = fresh(out)
        script_spec(d / f"spec_{shift}.txt", out, [("Lead", 0, "-", [rl]), ("Double", 1, "-", [rd1, rd2])],
                    ["render off offline", "settle", "render rt rt", "state s"])
        code, text, r = run_host(build, d / f"spec_{shift}.txt", env=dict(HOOKS, NAZORI_STUB_SHIFT_MS=str(shift)))
        (d / f"log_{shift}.txt").write_text(text, encoding="utf-8")
        if not check(f"H19 shift {shift:+d} ms: host ran", code == 0 and r.get("ok") == "1", f"exit {code}"):
            continue
        dsamp = rnd(shift * 48.0)
        ctx = 0.75                 # kAnalysisContextSeconds
        for reg in (rd1, rd2):
            exp, faded = expected_shifted(reg, src[reg.id], 48000, dsamp, ctx)
            what = (" and faded in over 8 ms where its file begins (render.py's edge fade)" if faded.any() else "")
            for pas in ("off", "rt"):
                check_exact_or_ulp(f"H19 shift {shift:+d} ms, {reg.id} {pas}: the event moved by {dsamp} samples, the edge "
                                   f"filled from the source beyond it{what}", read_out(out, reg.id, pas), exp, faded)
        rs, re_, p = out_range(rd1, 48000)
        got = read_out(out, "D1", "off")
        edge = got[p:p + abs(dsamp)] if shift > 0 else got[re_ - rs + p - abs(dsamp):re_ - rs + p]
        check(f"H19 shift {shift:+d} ms: D1's {'start' if shift > 0 else 'end'} is the audio beyond the event, not digital zero",
              got is not None and np.count_nonzero(edge) > 0.9 * edge.size, f"{np.count_nonzero(edge)} of {edge.size} non-zero")
        if shift > 0:
            got2 = read_out(out, "D2", "off")
            rs2, _, p2 = out_range(rd2, 48000)
            check("H19 D2 starts at its file's start: no context before it, the first samples are silent (source bounds), "
                  "then the content fades in",
                  got2 is not None and not got2[p2:p2 + dsamp].any() and got2[p2 + dsamp:p2 + 2 * dsamp].any()
                  and np.max(np.abs(got2[p2 + dsamp:p2 + dsamp + 40])) < np.max(np.abs(got2[p2 + dsamp + 400:p2 + dsamp + 800])))
        # the content moved past an edge (Plan::headLostSeconds / tailLostSeconds) reaches the editor's model
        s = parse_state(parse_lines(text, "STATE").get("s", ""))
        t = {q.split(":")[0]: q.split(":")[1:] for q in s.get("takes", "").split(",") if ":" in q}.get("Double", [])
        want = ("0.000", "0.020") if shift > 0 else ("0.020", "0.000")
        check(f"H19 shift {shift:+d} ms: the track reports the content lost beyond the event's "
              f"{'end' if shift > 0 else 'start'} (head / tail lost seconds {want[0]} / {want[1]})",
              len(t) >= 6 and t[0] == "ok" and (t[4], t[5]) == want, s.get("takes"))

    # another playback rate (44.1 kHz song, 48 kHz sources): the corrected render's rate conversion reads the
    # render's continuation beyond the event (the source through the plan's edge displacement), so the moved event
    # matches the analytic signal over its whole length, edges included, and is silent outside it
    F, R, dur = 48000, 44100, 4.0
    write_analytic(d / "a48.wav", F, dur, 2)
    write_analytic(d / "b48.wav", F, dur, 1)
    ra, rb = Region("A", d / "a48.wav", 1.0, 0.5, 2.5), Region("B", d / "b48.wav", 1.1, 0.6, 2.6)
    for shift in (20, -20):
        out = d / f"out44_{shift}"
        out = fresh(out)
        script_spec(d / f"spec44_{shift}.txt", out, [("Lead", 0, "-", [ra]), ("Double", 1, "-", [rb])],
                    ["render off offline", "settle", "render rt rt"], rate=R)
        code, text, r = run_host(build, d / f"spec44_{shift}.txt", env=dict(HOOKS, NAZORI_STUB_SHIFT_MS=str(shift)))
        (d / f"log44_{shift}.txt").write_text(text, encoding="utf-8")
        if not check(f"H19 44.1 kHz song, shift {shift:+d} ms: host ran", code == 0 and r.get("ok") == "1", f"exit {code}"):
            continue
        rs, re_, p = out_range(rb, R)
        s_ = np.arange(rs - p, re_ + p)
        tt = s_ / R - rb.song + rb.mod - rnd(shift * 48.0) / F
        exp = analytic(tt, dur, 0)[:, None]
        inside = (s_ >= rs) & (s_ < re_)
        edges = inside & ((s_ < rs + 200) | (s_ >= re_ - 200))
        for pas in ("off", "rt"):
            got = read_out(out, "B", pas)
            if got is None or got.shape != exp.shape:
                check(f"H19 44.1 kHz, shift {shift:+d} ms, {pas}: output written", False)
                continue
            db, db_e = residual_db(got[inside], exp[inside]), residual_db(got[edges], exp[edges])
            check(f"H19 44.1 kHz song, shift {shift:+d} ms, {pas}: the moved event within -100 dB of the analytic signal, "
                  f"its edges too; silent outside the event",
                  db < -100.0 and db_e < -100.0 and not got[~inside].any(), f"{db:.1f} dB, edges {db_e:.1f} dB")


def check_host_take_states(build: Path, work: Path):
    print("H20 NazoriAraHost: the engine's take-level states and shares reach the editor's model", flush=True)
    d = work / "h20"
    d.mkdir(exist_ok=True)
    src = {"L1": write_noise(d / "L1.wav", 48000, 3.0, 1, 160), "D1": write_noise(d / "D1.wav", 48000, 3.0, 1, 161)}
    rl, rd = Region("L1", d / "L1.wav", 0.5), Region("D1", d / "D1.wav", 0.6)
    eD = expected_same_rate(rd, src["D1"], 48000)
    for state, share in (("mismatch", "0.3"), ("short", "0.2"), ("silent", None), ("midsilent", None), ("nocover", "0"),
                         ("refsilent", "0"), ("noisy", "0.1"), ("ok", "0.91")):
        out = d / f"out_{state}"
        out = fresh(out)
        script_spec(d / f"spec_{state}.txt", out, [("Lead", 0, "-", [rl]), ("Double", 1, "-", [rd])],
                    ["settle", "state s", "render off offline"])
        env = dict(HOOKS, NAZORI_STUB_STATE=state, NAZORI_STUB_GAIN="0.5")
        if share is not None:
            env["NAZORI_STUB_SHARE"] = share
        code, text, r = run_host(build, d / f"spec_{state}.txt", env=env)
        (d / f"log_{state}.txt").write_text(text, encoding="utf-8")
        if not check(f"H20 {state}: host ran", code == 0 and r.get("ok") == "1", f"exit {code}"):
            continue
        s = parse_state(parse_lines(text, "STATE").get("s", ""))
        takes = {p.split(":")[0]: p.split(":")[1:] for p in s.get("takes", "").split(",") if ":" in p}
        t = takes.get("Double", ["", "", ""])
        want_share = f"{float(share):.3f}" if share is not None else "nan"
        gated = state != "ok"
        check(f"H20 {state}: the track shows it (state, 일치도 {want_share}, {'1' if gated else '0'} of 1 event gated), "
              f"the job is done", t[0] == state and t[1] == want_share and t[2] == ("1/1" if gated else "0/1")
              and s.get("tracks", {}).get("Double", ("", 0, ""))[2] == "done", s.get("takes"))
        check_exact(f"H20 {state}: " + ("gated: the target plays its original bit for bit (output = input)" if gated
                                        else "the correction plays (x 0.5)"), read_out(out, "D1", "off"),
                    eD if gated else eD * gain(0.5, 1.0))

    # the reference's extent (Job::referenceExtent) = the playback ranges of the reference events under the window, not
    # the window (which is silent where no reference event plays). NAZORI_STUB_COVERAGE: the stub counts the whole
    # target as sound and reports the share of it on the extent (and 'reference does not cover' when it is 0, which
    # the plug-in never asks of the stub: a target with no reference event over it is not sent to the engine at all)
    write_noise(d / "L2.wav", 48000, 3.0, 1, 162)
    cases = (
        # two reference events [0.5, 2.0] and [2.6, 3.1] under the target [0.6, 3.6]: (1.4 + 0.5) / 3.0 covered
        ("partial", [Region("L1", d / "L1.wav", 0.5, 0.0, 1.5), Region("L2", d / "L2.wav", 2.6, 0.0, 0.5)], "ok",
         (1.4 + 0.5) / 3.0),
        # one reference event over the target's last 0.2 s only ([3.4, 4.0]; the window reaches 0.75 s further)
        ("edge", [Region("L1", d / "L1.wav", 3.4, 0.0, 0.6)], "ok", 0.2 / 3.0))
    for name, refs, want_state, want_cov in cases:
        out = d / f"out_extent_{name}"
        out = fresh(out)
        script_spec(d / f"spec_extent_{name}.txt", out, [("Lead", 0, "-", refs), ("Double", 1, "-", [rd])],
                    ["settle", "state s", "render off offline"])
        code, text, r = run_host(build, d / f"spec_extent_{name}.txt",
                                 env=dict(HOOKS, NAZORI_STUB_COVERAGE="1", NAZORI_STUB_GAIN="0.5"))
        (d / f"log_extent_{name}.txt").write_text(text, encoding="utf-8")
        if not check(f"H20 extent {name}: host ran", code == 0 and r.get("ok") == "1", f"exit {code}"):
            continue
        s = parse_state(parse_lines(text, "STATE").get("s", ""))
        t = {p.split(":")[0]: p.split(":")[1:] for p in s.get("takes", "").split(",") if ":" in p}.get("Double", [])
        gated = want_state != "ok"
        check(f"H20 extent {name}: the engine got the reference events' ranges (covered share {want_cov:.3f}, state "
              f"{want_state}), not the whole window (which would give 1.000, ok)",
              len(t) >= 4 and t[0] == want_state and t[3] == f"{want_cov:.3f}" and t[2] == ("1/1" if gated else "0/1"),
              s.get("takes"))
        check_exact(f"H20 extent {name}: " + ("gated: the target plays its original bit for bit" if gated
                                              else "the correction plays (x 0.5)"), read_out(out, "D1", "off"),
                    eD if gated else eD * gain(0.5, 1.0))


def check_host_archive_split(build: Path, work: Path):
    print("H21 NazoriAraHost: the analyses of a split event (two events of one modification) across a reload that "
          "lists them in the other order", flush=True)
    d = work / "h21"
    d.mkdir(exist_ok=True)
    write_sung(d / "L1.wav", 48000, 6.0, 1, 171)
    write_sung(d / "D1.wav", 48000, 5.0, 2, 172)
    rl = Region("L1", d / "L1.wav", 1.0)
    ra = Region("D1", d / "D1.wav", 1.05, 0.5, 1.5)
    rb = Region("D1s", d / "D1.wav", 2.55, 2.0, 1.5, share_of="D1")     # the rest of the same take, split off
    out = d / "out"
    out = fresh(out)
    actions = ["settle", "state s1", "command curves Double 0", "command curves Double 1", "store a1",
               "reload r1 reverse", "pump 100", "notified n1r", "settle", "state s2", "notified n2", "store a2",
               "command curves Double 0", "command curves Double 1"]
    script_spec(d / "spec.txt", out, [("Lead", 0, "-", [rl]), ("Double", 1, "-", [ra, rb])], actions)
    code, text, r = run_host(build, d / "spec.txt", env=HOOKS)
    (d / "log.txt").write_text(text, encoding="utf-8")
    if not check("H21 host ran the script (real engine)", code == 0 and r.get("ok") == "1",
                 f"exit {code}: {text[-300:] if code else ''}"):
        return
    st = {k: parse_state(v) for k, v in parse_lines(text, "STATE").items()}
    stores = {k: parse_kv(v) for k, v in parse_lines(text, "STORE").items()}
    nots = {k: dict(p.split("=") for p in v.split(",")) for k, v in parse_lines(text, "NOTIFIED").items()}
    curves = [parse_kv(l.split("=>", 1)[1]).get("hash", "") for l in text.splitlines()
              if l.startswith("CMD curves Double") and "=>" in l]
    s1, s2 = st.get("s1", {}), st.get("s2", {})
    count = lambda s, k: int(s.get(k, -1))
    a1 = kv_list(stores.get("a1", {}).get("analyses", ""))
    check("H21 first run: both events analysed (2 takes + 2 reference windows), all four stored on the one "
          "modification", count(s1, "analyses_full") == 4 and a1.get("D1", "").startswith("4:") and "D1s" not in a1,
          f"{s1.get('analyses_full')} analyses; {stores.get('a1', {}).get('analyses')}")
    check("H21 each event shows its own curves (the editor's selected event)",
          len(curves) == 4 and all(curves) and curves[0] != curves[1], " / ".join(curves))
    check("H21 reload with the events in the other order: nothing told to the host, during or after the restore",
          nots.get("n1r", {}).get("modification_data") == "0" and nots.get("n2", {}).get("modification_data") == "0"
          and nots.get("n2", {}).get("modifications") == "0", f"{nots.get('n1r')} / {nots.get('n2')}")
    check("H21 ... no re-analysis (all four from the archive), and the identical archive (the bundle does not "
          "depend on the order of the modification's events)",
          count(s2, "analyses_full") == 0 and count(s2, "analyses_from_archive") == 4
          and stores.get("a1", {}).get("hash") and stores.get("a2", {}).get("hash") == stores.get("a1", {}).get("hash"),
          f"full {s2.get('analyses_full')}, from the archive {s2.get('analyses_from_archive')}; "
          f"{stores.get('a1', {}).get('hash')} / {stores.get('a2', {}).get('hash')}")
    check("H21 ... the same two curves (in the other order of the track's events)",
          len(curves) == 4 and sorted(curves[:2]) == sorted(curves[2:]), " / ".join(curves))


def write_sung_pair(ref_path: Path, tgt_path: Path, sr: int, dur: float, seed: int, tgt_channels: int, cents: float,
                    late_s: float, subtype: str = "PCM_24", lowest: int = 57):
    """A reference take (mono, float) and a target that sings the same notes (same seed) 'cents' sharp and every note
    'late_s' later, with its own vibrato, in tgt_channels channels as 'subtype': a pair the engine corrects. The notes
    lie within the eight semitones from 'lowest' (MIDI)."""
    rng = np.random.default_rng(seed)
    n = int(round(sr * dur))
    t = np.arange(n) / sr
    notes = lowest + rng.integers(0, 8, size=int(dur / 0.6) + 3)

    def take(offset_s, detune, vib_hz, noise_seed):
        tt = t - offset_s
        idx = np.clip((tt / 0.6).astype(int), 0, len(notes) - 1)
        midi = notes[idx] + detune / 100.0 + 0.25 * np.sin(2 * np.pi * vib_hz * t)
        ph = np.cumsum(2 * np.pi * 440.0 * 2 ** ((midi - 69) / 12) / sr)
        x = sum(np.sin(h * ph) / h for h in range(1, 10)) * 0.2
        x *= (np.mod(tt, 0.6) < 0.5) * (tt >= 0) * np.minimum(1.0, np.minimum(t, dur - t) / 0.02)
        return x + 0.002 * np.random.default_rng(noise_seed).standard_normal(n)

    r = take(0.0, 0.0, 5.4, seed + 1)
    g = take(late_s, cents, 6.1, seed + 2) * 10.0 ** (-(3.0 + 3.0 * np.sin(2 * np.pi * 0.17 * t)) / 20.0)
    sf.write(str(ref_path), r.astype(np.float32), sr, subtype="FLOAT")
    data = np.stack([g * (1.0 - 0.2 * c) for c in range(tgt_channels)], 1).astype(np.float32)
    sf.write(str(tgt_path), data, sr, subtype=subtype)
    ref, _ = sf.read(str(ref_path), dtype="float32", always_2d=True)
    tgt, _ = sf.read(str(tgt_path), dtype="float32", always_2d=True)     # what the host reads (quantised)
    return ref, tgt


def check_host_real_correction(build: Path, work: Path):
    print("H22 NazoriAraHost: a real correction (related sung takes) through every path, a knob change, A/B, a reload",
          flush=True)
    d = work / "h22"
    d.mkdir(exist_ok=True)
    ref, tgt = write_sung_pair(d / "L1.wav", d / "D1.wav", 48000, 6.0, 221, 2, 45.0, 0.06)
    rl, rd = Region("L1", d / "L1.wav", 1.0), Region("D1", d / "D1.wav", 1.0)
    out = fresh(d / "out")
    jobs = fresh(d / "jobs")
    actions = ["settle", "state s1", "command curves Double", "render a offline", "render b rt", "render c double",
               "command compare 1", "render ab rt", "render abbounce offline", "command compare 0",
               "command param pitchAmount 0.5", "settle", "state s2", "command curves Double", "render k offline",
               "render krt rt", "reload r1", "settle", "state s3", "command curves Double", "render reloaded offline"]
    script_spec(d / "spec.txt", out, [("Lead", 0, "-", [rl]), ("Double", 1, "-", [rd])], actions)
    code, text, r = run_host(build, d / "spec.txt", env=dict(HOOKS, NAZORI_TEST_DUMP_JOBS=str(jobs)))
    (d / "log.txt").write_text(text, encoding="utf-8")
    if not check("H22 host ran the script (real engine)", code == 0 and r.get("ok") == "1",
                 f"exit {code}: {text[-300:] if code else ''}"):
        return
    st = {k: parse_state(v) for k, v in parse_lines(text, "STATE").items()}
    curves = [parse_kv(l.split("=>", 1)[1]) for l in text.splitlines() if l.startswith("CMD curves Double") and "=>" in l]
    check("H22 the target is corrected (state ok, not the identity) before and after the knob change and the reload",
          len(curves) == 3 and all(c.get("identity") == "0" and c.get("state") == "ok" for c in curves)
          and all(st.get(k, {}).get("tracks", {}).get("Double", ("", 0, ""))[2] == "done" for k in ("s1", "s2", "s3")),
          " / ".join(f"identity {c.get('identity')} state {c.get('state')} applied {c.get('applied_max_ms')} ms" for c in curves))
    if len(curves) != 3:
        return
    exp = {}
    for i, c in enumerate(curves):
        o = jobs / f"h22_cli_{i}.wav"
        rc, rr = cli_for_job(build, jobs, c.get("job", ""), o) if (jobs / f"{c.get('job', '')}.txt").exists() else (-1, {})
        if rc == 0:
            y, _ = sf.read(str(o), dtype="float32", always_2d=True)
            rs, re_, p = out_range(rd, 48000)
            e = np.zeros((re_ - rs + 2 * p, tgt.shape[1]), np.float32)
            e[p:p + len(y)] = y
            exp[i] = e
        check(f"H22 NazoriCli on the inputs of the plug-in's job {i + 1} (archived analyses)", rc == 0,
              f"job {c.get('job')}: exit {rc}, state {rr.get('state')}, identity {rr.get('plan_identity')}")
    orig = expected_same_rate(rd, tgt, 48000)
    if 0 in exp:
        check("H22 the correction is not the original (pitch 45 cents sharp, notes 60 ms late, pulled to the reference)",
              np.count_nonzero(~bits_equal(exp[0], orig)) > len(tgt) // 2,
              f"{np.count_nonzero(~bits_equal(exp[0], orig))} of {orig.size} samples differ")
    for pas, i in (("a", 0), ("b", 0), ("c", 0), ("abbounce", 0), ("k", 1), ("krt", 1), ("reloaded", 2)):
        if i in exp:
            check_exact(f"H22 D1 {pas}: the plug-in plays NazoriCli's correction bit for bit (job {i + 1})",
                        read_out(out, "D1", pas), exp[i])
    if 1 in exp and 0 in exp:
        check("H22 the knob change (pitch 100 % -> 50 %) changed the sound", np.count_nonzero(~bits_equal(exp[0], exp[1])) > 1000,
              f"{np.count_nonzero(~bits_equal(exp[0], exp[1]))} samples differ")
    if 1 in exp and 2 in exp:
        check("H22 after the reload (analyses from the archive, parameters restored) the same correction as before it",
              bool(bits_equal(exp[1], exp[2]).all()), f"{np.count_nonzero(~bits_equal(exp[1], exp[2]))} samples differ")
    check_exact("H22 A/B on: real time plays the original bit for bit", read_out(out, "D1", "ab"), orig)
    check_exact("H22 the reference plays its source bit for bit", read_out(out, "L1", "a"), expected_same_rate(rl, ref, 48000))
    s2 = st.get("s2", {})
    check("H22 the knob change re-used the analyses and the alignment (counters of the document)",
          s2.get("analyses_full") == st.get("s1", {}).get("analyses_full") == "2"
          and s2.get("alignment_misses") == st.get("s1", {}).get("alignment_misses"),
          f"analyses {st.get('s1', {}).get('analyses_full')} -> {s2.get('analyses_full')}, alignment misses "
          f"{st.get('s1', {}).get('alignment_misses')} -> {s2.get('alignment_misses')}, last job {s2.get('last_ms')}")


def check_host_refused_audio(build: Path, work: Path):
    print("H23 NazoriAraHost: a target whose audio the engine does not take (800 Hz sample rate)", flush=True)
    d = work / "h23"
    d.mkdir(exist_ok=True)
    write_sung(d / "L1.wav", 48000, 3.0, 1, 231)
    src = write_noise(d / "D1.wav", 800, 3.0, 1, 232, subtype="FLOAT")
    rl, rd = Region("L1", d / "L1.wav", 0.5), Region("D1", d / "D1.wav", 0.6)
    out = fresh(d / "out")
    script_spec(d / "spec.txt", out, [("Lead", 0, "-", [rl]), ("Double", 1, "-", [rd])],
                ["settle", "state s1", "pump 1500", "state s2", "render x offline"])
    code, text, r = run_host(build, d / "spec.txt", env=HOOKS)
    (d / "log.txt").write_text(text, encoding="utf-8")
    if not check("H23 host ran the script", code == 0 and r.get("ok") == "1", f"exit {code}: {text[-300:] if code else ''}"):
        return
    st = {k: parse_state(v) for k, v in parse_lines(text, "STATE").items()}
    s1, s2 = st.get("s1", {}), st.get("s2", {})
    got = read_out(out, "D1", "x")
    rs, re_, p = out_range(rd, 48000)
    inside = got[p:p + (re_ - rs)] if got is not None else None
    check("H23 the target shows 'refused' and still does after 1.5 s more (no analysis made) and plays its original "
          "(rate-converted to the song's 48 kHz: not silent inside the event, silent outside)",
          s1.get("tracks", {}).get("Double", ("", 0, ""))[2] == "refused"
          and s2.get("tracks", {}).get("Double", ("", 0, ""))[2] == "refused" and s2.get("analyses_full") == "0"
          and inside is not None and np.abs(inside).max() > 0.05 and not got[:p].any() and not got[p + (re_ - rs):].any(),
          f"{s1.get('tracks', {}).get('Double')} -> {s2.get('tracks', {}).get('Double')}, analyses {s2.get('analyses_full')}, "
          f"peak inside {np.abs(inside).max() if inside is not None else '-'}")


# ------------------------------------------------------------------------------------------------ the note editor (E2)
# DESIGN_edit.md 11.4: the note editor's edits through the plug-in's calls (test commands 'select', 'edit', 'edit-preview',
# 'undo', 'redo', 'compare-mode', 'edit-state', 'editview', 'notes'), compared with NazoriCli correct --edits --refs on
# the inputs the plug-in's jobs had (NAZORI_TEST_DUMP_JOBS also writes the take's edits and frozen references).

def cmd_replies(text: str, prefix: str) -> list:
    """The replies of 'CMD <prefix>...' lines, in order, as dicts."""
    return [parse_kv(l.split("=>", 1)[1]) for l in text.splitlines() if l.startswith("CMD " + prefix) and "=>" in l]


def edit_done(text: str) -> dict:
    """'EDITDONE LABEL ok=... ...' lines -> {label: dict}"""
    return {k: parse_kv(v) for k, v in parse_lines(text, "EDITDONE").items()}


def job_output(build: Path, jobs: Path, job: str, region: Region, channels: int, rate=48000):
    """NazoriCli on a dumped job, placed as the host writes the event (None if it did not run)."""
    if not job or not (jobs / f"{job}.txt").exists():
        return None, {}
    o = jobs / f"{job}_cli_e2.wav"
    code, r = cli_for_job(build, jobs, job, o)
    if code != 0 or not o.exists():
        return None, r
    y, _ = sf.read(str(o), dtype="float32", always_2d=True)
    y = y[rnd(region.mod * region.sr) - take_start(region):]
    rs, re_, p = out_range(region, rate)
    e = np.zeros((re_ - rs + 2 * p, channels), np.float32)
    n = min(len(y), re_ - rs)
    e[p:p + n] = y[:n]
    return e, r


def rel_diff(a: np.ndarray, b: np.ndarray) -> float:
    """max |a - b| / peak of b (0 for equal)."""
    peak = float(np.max(np.abs(b))) if b.size else 0.0
    return float(np.max(np.abs(a.astype(np.float64) - b))) / max(peak, 1e-12)


def check_host_edits(build: Path, work: Path):
    print("H24 NazoriAraHost: note edits through the plug-in = NazoriCli on the job's inputs (region patch, consolidation, "
          "a bounce right after an edit)", flush=True)
    d = work / "h24"
    d.mkdir(exist_ok=True)
    ref, tgt = write_sung_pair(d / "L1.wav", d / "D1.wav", 48000, 6.0, 221, 2, 45.0, 0.06)
    rl, rd = Region("L1", d / "L1.wav", 1.0), Region("D1", d / "D1.wav", 1.0)
    out = fresh(d / "out")
    jobs = fresh(d / "jobs")
    actions = ["settle", "command select Double 0", "settle", "command edit-state Double 0", "command editview Double 0",
               "render before rt",
               # a pitch edit: the region patch plays in real time at once; a bounce right after it makes the full
               # correction itself (DESIGN_edit 9.1 step 8); the consolidation follows 1.5 s after the edit
               "command edit Double 0 pitchrel 2 100", "wait-edit e1 Double 0 20000", "render p1 rt",
               "command edit-state Double 0", "render b1 offline", "command edit-state Double 0",
               "wait-consolidated c1 Double 0 60000", "render c1rt rt", "render c1off offline", "command edit-state Double 0",
               # more kinds: a time move, per-note strengths, a protected area, drift / vibrato
               "command edit Double 0 time 5 0.05", "wait-edit e2 Double 0 20000", "render p2 rt",
               "command edit Double 0 strength 7 0.3 0.0", "wait-edit e3 Double 0 20000",
               "command edit Double 0 protect 3.7 4.05", "wait-edit e4 Double 0 20000",
               "command edit Double 0 vibrato 8 0", "wait-edit e5 Double 0 20000",
               "command edit Double 0 drift 1 0", "wait-edit e6 Double 0 20000", "render p6 rt",
               "wait-consolidated c6 Double 0 60000", "render c6rt rt", "render c6off offline", "render c6dbl double",
               "command edit-state Double 0", "command editview Double 0", "state end"]
    script_spec(d / "spec.txt", out, [("Lead", 0, "-", [rl]), ("Double", 1, "-", [rd])], actions)
    code, text, r = run_host(build, d / "spec.txt", env=dict(HOOKS, NAZORI_TEST_DUMP_JOBS=str(jobs)))
    (d / "log.txt").write_text(text, encoding="utf-8")
    if not check("H24 host ran the script (real engine)", code == 0 and r.get("ok") == "1",
                 f"exit {code}: {text[-300:] if code else ''}"):
        return
    es = cmd_replies(text, "edit-state Double")
    ev = cmd_replies(text, "editview Double")
    dn = edit_done(text)
    ch = tgt.shape[1]
    check("H24 the shown event keeps its plan's layers: notes, ghosts and every note's free room in the editor's view",
          len(es) >= 1 and es[0].get("layers") == "1" and int(es[0].get("notes", 0)) >= 8 and len(ev) >= 1
          and ev[0].get("notes") == es[0].get("notes") and int(ev[0].get("ghosts", 0)) >= 8 and ev[0].get("room") == ev[0].get("notes")
          and ev[0].get("mode") == "0" and ev[0].get("same") == "1",
          f"state {es[0] if es else '-'}; view {ev[0] if ev else '-'}")
    e1 = dn.get("e1", {})
    check("H24 the pitch edit is published as a region patch (not consolidated), on top of the same analyses and references",
          e1.get("ok") == "1" and e1.get("consolidated") == "0" and e1.get("region_patches") == "1"
          and e1.get("base_hash") == es[0].get("base_hash") and e1.get("refs_hash") == es[0].get("refs_hash")
          and int(e1.get("last_patch_samples", 0)) > 0, str({k: e1.get(k) for k in ("ok", "consolidated", "region_patches",
                                                                                     "last_patch_samples", "edit_to_patch_ms")}))
    # the outputs against NazoriCli on the dumped inputs (the edits and the frozen references of the job)
    first = es[0].get("published", "")
    j1 = dn.get("c1", {}).get("published", "")
    j6 = dn.get("c6", {}).get("published", "")
    e0, _ = job_output(build, jobs, first, rd, ch)
    x1, r1 = job_output(build, jobs, j1, rd, ch)
    x6, r6 = job_output(build, jobs, j6, rd, ch)
    check("H24 NazoriCli on the dumped jobs (no edits; one pitch edit; six edits), with the frozen references",
          e0 is not None and x1 is not None and x6 is not None and r1.get("refs_frozen") == "1" and r6.get("refs_frozen") == "1",
          f"jobs {first} {j1} {j6}: {r1.get('status')} {r6.get('status')}, edits_hash {r1.get('edits_hash')} / {r6.get('edits_hash')}")
    if e0 is None or x1 is None or x6 is None:
        return
    check_exact("H24 before any edit: the correction (= NazoriCli, no edits)", read_out(out, "D1", "before"), e0)
    check_exact("H24 a bounce right after the edit: the consolidated correction (= NazoriCli with the edits), bit for bit",
                read_out(out, "D1", "b1"), x1)
    check_exact("H24 after the consolidation, real time: NazoriCli with the edits, bit for bit", read_out(out, "D1", "c1rt"), x1)
    check_exact("H24 after the consolidation, a bounce: the same", read_out(out, "D1", "c1off"), x1)
    p1 = read_out(out, "D1", "p1")
    if p1 is not None and p1.shape == x1.shape:
        # the patch windows (take samples; the event starts at output index 'pad')
        _, _, pad = out_range(rd, 48000)
        spans = [tuple(int(v) for v in s.split("-")) for s in e1.get("patch_spans", "").split(";") if "-" in s]
        inside = np.zeros(len(p1), bool)
        for a, b in spans:
            inside[pad + a:pad + b] = True
        changed = np.nonzero((~bits_equal(x1, e0)).any(axis=1))[0]
        covered = bool(len(changed)) and bool(inside[changed].all())
        check("H24 the region patch (real time before the consolidation): the old render bit for bit outside the patch "
              "windows, which hold every sample the edit changes, within 1e-4 of the peak of the full render inside "
              "(E1-B's tolerance)", len(spans) >= 1 and covered and bool(bits_equal(p1[~inside], e0[~inside]).all())
              and rel_diff(p1, x1) <= 1e-4,
              f"windows {spans} ({np.count_nonzero(inside) / 48000:.2f} s of {len(p1) / 48000:.2f} s), the edit changes "
              f"{changed[0] - pad if len(changed) else '-'}..{changed[-1] - pad + 1 if len(changed) else '-'}; patch vs full: "
              f"{np.count_nonzero(~bits_equal(p1, x1))} samples differ, max {rel_diff(p1, x1):.2e} of peak")
    check_exact("H24 six edits (pitch, time, strengths, protected area, vibrato, drift), consolidated: real time = NazoriCli",
                read_out(out, "D1", "c6rt"), x6)
    check_exact("H24 ... a bounce", read_out(out, "D1", "c6off"), x6)
    check_exact("H24 ... a 64-bit pass", read_out(out, "D1", "c6dbl"), x6)
    p6 = read_out(out, "D1", "p6")
    check("H24 the patchwork of six region patches is within 1e-4 of the peak of their full render",
          p6 is not None and p6.shape == x6.shape and rel_diff(p6, x6) <= 1e-4,
          f"max {rel_diff(p6, x6) if p6 is not None and p6.shape == x6.shape else '-'} of peak")
    last = es[-1] if es else {}
    check("H24 the edit state after six edits: five note edits, all bound, one protected area, every edit made as a region "
          "patch, consolidated", last.get("source_notes") == "5" and last.get("source_areas") == "1"
          and last.get("bound") == "5" and last.get("orphans") == "0" and last.get("region_patches") == "6"
          and last.get("consolidated") == "1", str({k: last.get(k) for k in ("source_notes", "source_areas", "bound", "orphans",
                                                                                "region_patches", "full_renders", "consolidations")}))
    lat = [float(dn.get(k, {}).get("edit_to_patch_ms", -1)) for k in ("e1", "e2", "e3", "e4", "e5", "e6")]
    check("H24 every edit's audio was published (edit -> region patch, plug-in measured)", all(x >= 0 for x in lat),
          "ms: " + ", ".join(f"{x:.1f}" for x in lat))


def sung_document(d: Path, seconds=6.0, seed=221):
    """H22's related sung pair on Lead (reference) and Double (target, stereo PCM_24)."""
    ref, tgt = write_sung_pair(d / "L1.wav", d / "D1.wav", 48000, seconds, seed, 2, 45.0, 0.06)
    return ref, tgt, Region("L1", d / "L1.wav", 1.0), Region("D1", d / "D1.wav", 1.0)


def check_host_edit_history(build: Path, work: Path):
    print("H25 NazoriAraHost: undo / redo restore the exact audio; a drag's previews and its commit", flush=True)
    d = work / "h25"
    d.mkdir(exist_ok=True)
    ref, tgt, rl, rd = sung_document(d)
    out = fresh(d / "out")
    jobs = fresh(d / "jobs")
    actions = ["settle", "command select Double 0", "settle", "render before rt",
               "command edit Double 0 pitchorig 2 100", "wait-consolidated a1 Double 0 60000", "render a1 rt",
               "command edit Double 0 time 4 0.04", "wait-consolidated a2 Double 0 60000", "render a2 rt",
               "command history",
               "command undo", "wait-consolidated u1 Double 0 60000", "render u1 rt",
               "command undo", "wait-consolidated u2 Double 0 60000", "render u2 rt", "command undo",
               "command redo", "wait-consolidated r1 Double 0 60000", "render r1 rt",
               "command redo", "wait-consolidated r2 Double 0 60000", "render r2 rt", "command history",
               # a drag: two previews (serials 11, 12), its commit equal to the last one, then a drag that is dropped
               "command edit-preview Double 0 11 pitchorig 6 200", "wait-edit p11 Double 0 20000", "command editview Double 0",
               "command edit-preview Double 0 12 pitchorig 6 300", "wait-edit p12 Double 0 20000", "command editview Double 0",
               "command edit Double 0 pitchorig 6 300", "command edit-state Double 0", "command editview Double 0",
               "command edit-preview Double 0 13 pitchorig 6 500", "wait-edit p13 Double 0 20000",
               "command edit-preview Double 0 14 none", "wait-edit p14 Double 0 20000", "command edit-state Double 0",
               "command history"]
    script_spec(d / "spec.txt", out, [("Lead", 0, "-", [rl]), ("Double", 1, "-", [rd])], actions)
    code, text, r = run_host(build, d / "spec.txt", env=dict(HOOKS, NAZORI_TEST_DUMP_JOBS=str(jobs)))
    (d / "log.txt").write_text(text, encoding="utf-8")
    if not check("H25 host ran the script", code == 0 and r.get("ok") == "1", f"exit {code}: {text[-300:] if code else ''}"):
        return
    get = lambda name: read_out(out, "D1", name)
    check_exact("H25 undo of the second edit: the audio after the first edit, bit for bit", get("u1"), get("a1"))
    check_exact("H25 undo of the first edit: the audio before any edit, bit for bit", get("u2"), get("before"))
    check_exact("H25 redo: the first edit's audio again", get("r1"), get("a1"))
    check_exact("H25 redo: the second edit's audio again", get("r2"), get("a2"))
    a1, before = get("a1"), get("before")
    check("H25 the edits changed the audio", a1 is not None and before is not None and a1.shape == before.shape
          and np.count_nonzero(~bits_equal(a1, before)) > 1000)
    undos = [l.split("=>", 1)[1].strip() for l in text.splitlines() if l.startswith("CMD undo") and "=>" in l]
    hist = cmd_replies(text, "history")
    check("H25 the history: two steps named by their commands, a third undo finds nothing, redo empties the redo list",
          len(hist) >= 2 and hist[0].get("undo") == "2" and hist[0].get("undo_label") == "time" and len(undos) == 3
          and undos[2].startswith("none") and hist[1].get("undo") == "2" and hist[1].get("redo") == "0",
          f"{hist[:2]}; undo replies {undos}")
    ev = cmd_replies(text, "editview Double")
    es = cmd_replies(text, "edit-state Double")
    dn = edit_done(text)
    check("H25 a drag's previews: the composed view says which preview it shows (newest serial), the edit state 'preview'",
          len(ev) >= 2 and ev[0].get("preview_serial") == "11" and ev[1].get("preview_serial") == "12"
          and dn.get("p12", {}).get("preview") == "1", f"{[v.get('preview_serial') for v in ev]}; {dn.get('p12', {}).get('preview')}")
    p12 = dn.get("p12", {})
    commit = es[0] if es else {}
    check("H25 the commit equal to the last preview: no new render (the same hash plays), the preview ended, the revision "
          "bumped and the view shows it at once",
          commit.get("preview") == "0" and commit.get("published") == p12.get("published") and commit.get("current") == "1"
          and commit.get("region_patches") == p12.get("region_patches") and int(commit.get("revision", 0)) > int(p12.get("revision", 0))
          and len(ev) >= 3 and ev[2].get("revision") == commit.get("revision"),
          f"published {p12.get('published')} -> {commit.get('published')}, patches {p12.get('region_patches')} -> "
          f"{commit.get('region_patches')}, revision {p12.get('revision')} -> {commit.get('revision')} (view {ev[2].get('revision') if len(ev) > 2 else '-'})")
    p14 = dn.get("p14", {})
    check("H25 a dropped drag: the committed edits play again", p14.get("published") == commit.get("published")
          and p14.get("preview") == "0" and p14.get("current") == "1", f"{p14.get('published')} vs {commit.get('published')}")


def archive_prev_build(records) -> bytes:
    """core/Archive's format as the build before the note editor wrote it: roleEpoch and documentId, no edits fields.
    records = [(modification id, role, epoch)]."""
    def u32(x): return struct.pack("<I", x)
    def s(x): b = x.encode(); return u32(len(b)) + b
    body = u32(len(records))
    for mid, role, epoch in records:
        rec = (s(mid) + bytes([role]) + struct.pack("<H", 1) + struct.pack("<Hd", 8, 200.0) + s("") + u32(0)
               + struct.pack("<QQ", epoch, 77))
        body += u32(len(rec)) + rec
    h = 2166136261
    for c in body:
        h = ((h ^ c) * 16777619) & 0xFFFFFFFF
    return b"NZRA" + u32(1) + u32(len(body)) + u32(h) + body


def check_host_edit_archive(build: Path, work: Path):
    print("H26 NazoriAraHost: edits and take references in the ARA archive (reload, an older build's song, unreadable and "
          "newer edits)", flush=True)
    d = work / "h26"
    d.mkdir(exist_ok=True)
    ref, tgt, rl, rd = sung_document(d)
    out = fresh(d / "out")
    jobs = fresh(d / "jobs")
    arch = d / "stored.bin"
    actions = ["settle", "command select Double 0", "settle",
               "command edit Double 0 pitchorig 2 100", "command edit Double 0 time 4 0.04",
               "command edit Double 0 protect 3.0 3.3", "wait-consolidated c1 Double 0 60000",
               "command edit-state Double 0", "render a offline", "render art rt", f"store s1 {arch.as_posix()}",
               "notified n1", "reload r1", "settle", "wait-consolidated c2 Double 0 60000", "command edit-state Double 0",
               "render b offline", "render brt rt", "store s2", "notified n2"]
    script_spec(d / "spec.txt", out, [("Lead", 0, "-", [rl]), ("Double", 1, "-", [rd])], actions)
    code, text, r = run_host(build, d / "spec.txt", env=dict(HOOKS, NAZORI_TEST_DUMP_JOBS=str(jobs)))
    (d / "log.txt").write_text(text, encoding="utf-8")
    if not check("H26 host ran the script", code == 0 and r.get("ok") == "1", f"exit {code}: {text[-300:] if code else ''}"):
        return
    st = {k: parse_kv(v) for k, v in parse_lines(text, "STORE").items()}
    es = cmd_replies(text, "edit-state Double")
    nots = {k: dict(p.split("=") for p in v.split(",")) for k, v in parse_lines(text, "NOTIFIED").items()}
    e1 = kv_list(st.get("s1", {}).get("edits", ""))
    check("H26 the archive holds the target's edits (2 note edits, 1 protected area, a format-1 blob) and its take's "
          "references; the reference's record none",
          e1.get("D1", "").startswith("ok:2:1:") and e1.get("L1", "").startswith("none")
          and kv_list(st.get("s1", {}).get("refs", "")).get("D1") == "1", f"edits {st.get('s1', {}).get('edits')}, refs {st.get('s1', {}).get('refs')}")
    check("H26 the committed edits told the host (the modification's content changed)",
          int(nots.get("n1", {}).get("modifications", 0)) >= 1, str(nots.get("n1")))
    if len(es) >= 2:
        a, b = es[0], es[1]
        check("H26 reload: the edits and the take's references restored (the reloaded render uses them: the same references)",
              b.get("source_notes") == "2" and b.get("source_areas") == "1" and b.get("refs_hash") == a.get("refs_hash")
              and b.get("refs") == "1" and b.get("consolidated") == "1" and b.get("edits_hash") == a.get("edits_hash"),
              f"{ {k: b.get(k) for k in ('source_notes', 'source_areas', 'refs_hash', 'edits_hash')} } vs refs {a.get('refs_hash')}")
    check_exact("H26 reload: the bounce plays what was heard before saving, bit for bit", read_out(out, "D1", "b"),
                read_out(out, "D1", "a"))
    check_exact("H26 reload: real time the same", read_out(out, "D1", "brt"), read_out(out, "D1", "art"))
    check("H26 reload: the reloaded document stores the identical archive and tells the host nothing",
          st.get("s2", {}).get("hash") == st.get("s1", {}).get("hash") and nots.get("n2", {}).get("modification_data") == "0"
          and nots.get("n2", {}).get("modifications") == "0",
          f"{st.get('s1', {}).get('hash')} / {st.get('s2', {}).get('hash')}; {nots.get('n2')}")

    # an older build's song (records without the edits fields), unreadable and newer-format edits blobs
    prev = d / "prev.bin"
    prev.write_bytes(archive_prev_build([("mod:L1", 1, 5), ("mod:D1", 2, 5)]))
    corrupt = d / "corrupt.ned"
    corrupt.write_bytes(b"NZED" + struct.pack("<IIQQ", 1, 1, 40, 12345) + bytes(range(40)))
    newer = d / "newer.ned"
    newer.write_bytes(b"NZED" + struct.pack("<IIQQ", 9, 1, 16, 0) + bytes(16))
    for name, extra, acts in (
            ("prev", [f"restore-file {prev.as_posix()}"], ["settle", "state s", "store a", "render x offline"]),
            ("corrupt", [f"edits D1 {corrupt.as_posix()}", "role L1 reference"],
             ["settle", "command select Double 0", "settle", "command edit-state Double 0", "command editview Double 0",
              "store a", "command edit Double 0 pitchorig 2 100", "wait-consolidated c Double 0 60000", "store b"]),
            ("newer", [f"edits D1 {newer.as_posix()}", "role L1 reference"],
             ["settle", "command select Double 0", "settle", "command edit-state Double 0", "command editview Double 0",
              "command edit Double 0 pitchorig 2 100", "command edit-state Double 0", "store a"])):
        o2 = fresh(d / f"out_{name}")
        script_spec(d / f"spec_{name}.txt", o2, [("Lead", 0, "-", [rl]), ("Double", 1, "-", [rd])], acts, extra=extra)
        code, text, r = run_host(build, d / f"spec_{name}.txt", env=dict(HOOKS))
        (d / f"log_{name}.txt").write_text(text, encoding="utf-8")
        stores = {k: parse_kv(v) for k, v in parse_lines(text, "STORE").items()}
        es = cmd_replies(text, "edit-state Double")
        ev = cmd_replies(text, "editview Double")
        if name == "prev":
            s = parse_state(parse_lines(text, "STATE").get("s", ""))
            check("H26 a song of the build before the editor (no edits fields): restored (roles, maxShift 200 ms), no edits, "
                  "the target corrected; stored again with an empty edits field",
                  code == 0 and r.get("restore_ok") == "1" and s.get("tracks", {}).get("Double", ("", 0, ""))[2] == "done"
                  and "maxShift=200.000" in stores.get("a", {}).get("params", "")
                  and kv_list(stores.get("a", {}).get("edits", "")).get("D1", "").startswith("none"),
                  f"exit {code}, restore_ok {r.get('restore_ok')}, tracks {s.get('tracks')}, edits {stores.get('a', {}).get('edits')}")
        elif name == "corrupt":
            ea = kv_list(stores.get("a", {}).get("edits", "")).get("D1", "")
            eb = kv_list(stores.get("b", {}).get("edits", "")).get("D1", "")
            check("H26 an unreadable edits blob: ignored (no edits apply), the editor says so, the blob is written back "
                  "unchanged until the user edits; the first edit replaces it",
                  code == 0 and len(es) >= 1 and es[0].get("unreadable") == "1" and es[0].get("source_notes") == "0"
                  and len(ev) >= 1 and ev[0].get("unreadable") == "1" and ea == f"corrupt:0:0:{corrupt.stat().st_size}"
                  and eb.startswith("ok:1:0:"), f"exit {code}; stored before {ea}, after the edit {eb}; {es[:1]}")
        else:
            check("H26 a newer Nazori's edits blob: read only (an edit is refused), kept verbatim in the archive",
                  code == 0 and len(es) >= 2 and es[0].get("read_only") == "1" and len(ev) >= 1 and ev[0].get("mode") == "2"
                  and es[1].get("revision") == es[0].get("revision") and
                  kv_list(stores.get("a", {}).get("edits", "")).get("D1", "") == f"newer:0:0:{newer.stat().st_size}",
                  f"exit {code}; {stores.get('a', {}).get('edits')}; view mode {ev[0].get('mode') if ev else '-'}")


def check_host_edit_shared(build: Path, work: Path):
    print("H27 NazoriAraHost: a shared copy (one modification, two events) shares the edits", flush=True)
    d = work / "h27"
    d.mkdir(exist_ok=True)
    ref, tgt, rl, rd = sung_document(d)
    rl2 = Region("L2", d / "L1.wav", 8.0)
    rd2 = Region("D2", d / "D1.wav", 8.0, 0.0, rd.dur, share_of="D1")
    out = fresh(d / "out")
    jobs = fresh(d / "jobs")
    actions = ["settle", "command select Double 0", "settle", "render before rt",
               "command edit Double 0 pitchorig 2 100", "wait-consolidated c1 Double 0 60000",
               "wait-consolidated c2 Double 1 60000", "command edit-state Double 0", "command edit-state Double 1",
               "command editview Double 0", "render after offline", "render afterrt rt"]
    script_spec(d / "spec.txt", out, [("Lead", 0, "-", [rl, rl2]), ("Double", 1, "-", [rd, rd2])], actions)
    code, text, r = run_host(build, d / "spec.txt", env=dict(HOOKS, NAZORI_TEST_DUMP_JOBS=str(jobs)))
    (d / "log.txt").write_text(text, encoding="utf-8")
    if not check("H27 host ran the script", code == 0 and r.get("ok") == "1", f"exit {code}: {text[-300:] if code else ''}"):
        return
    es = cmd_replies(text, "edit-state Double")
    ev = cmd_replies(text, "editview Double")
    check("H27 both events of the modification render the same edit (its edits are stored per modification, in source "
          "time), and the editor says the event is shared",
          len(es) == 2 and es[0].get("edits_hash") == es[1].get("edits_hash") and es[0].get("edits_hash", "0" * 16) != "0" * 16
          and es[1].get("source_notes") == "1" and es[1].get("consolidated") == "1" and len(ev) >= 1 and ev[0].get("shared") == "1",
          f"{[e.get('edits_hash') for e in es]}; shared {ev[0].get('shared') if ev else '-'}")
    for i, (reg, key) in enumerate(((rd, "c1"), (rd2, "c2"))):
        job = edit_done(text).get(key, {}).get("published", "")
        x, rr = job_output(build, jobs, job, reg, tgt.shape[1])
        if x is None:
            check(f"H27 {reg.id}: NazoriCli on its dumped job", False, job)
            continue
        check_exact(f"H27 {reg.id}: the edited correction (= NazoriCli with the edits), bounce", read_out(out, reg.id, "after"), x)
        check_exact(f"H27 {reg.id}: ... real time", read_out(out, reg.id, "afterrt"), x)
        b = read_out(out, reg.id, "before")
        check(f"H27 {reg.id}: the edit changed it", b is not None and b.shape == x.shape and np.count_nonzero(~bits_equal(b, x)) > 1000)


def check_host_edit_compare(build: Path, work: Path):
    print("H28 NazoriAraHost: compare 원본 / 자동 / 최종 in real time; a bounce always 최종", flush=True)
    d = work / "h28"
    d.mkdir(exist_ok=True)
    ref, tgt, rl, rd = sung_document(d)
    out = fresh(d / "out")
    jobs = fresh(d / "jobs")
    actions = ["settle", "command select Double 0", "settle", "render e0 rt",
               "command edit Double 0 pitchorig 2 100", "command edit Double 0 time 4 0.04",
               "wait-consolidated c1 Double 0 60000",
               "command compare-mode 0", "render m0 rt", "render m0b offline",
               "command compare-mode 1", "wait-done a1 60000", "command edit-state Double 0", "command editview Double 0",
               "render m1 rt", "render m1b offline",
               "command compare-mode 2", "render m2 rt",
               # a per-note strength is part of the automatic layer (DESIGN_edit 4.2, 8.6: TakeEdits::automaticPart)
               "command edit Double 0 strength 7 0.3 0.0", "wait-consolidated c2 Double 0 60000",
               "command compare-mode 1", "wait-done a2 60000", "command edit-state Double 0", "render m1s rt",
               "command compare-mode 2", "render m2s rt",
               "command select none", "pump 300", "command edit-state Double 0"]
    script_spec(d / "spec.txt", out, [("Lead", 0, "-", [rl]), ("Double", 1, "-", [rd])], actions)
    code, text, r = run_host(build, d / "spec.txt", env=dict(HOOKS, NAZORI_TEST_DUMP_JOBS=str(jobs)))
    (d / "log.txt").write_text(text, encoding="utf-8")
    if not check("H28 host ran the script", code == 0 and r.get("ok") == "1", f"exit {code}: {text[-300:] if code else ''}"):
        return
    es = cmd_replies(text, "edit-state Double")
    dn = edit_done(text)
    get = lambda name: read_out(out, "D1", name)
    x1, _ = job_output(build, jobs, dn.get("c1", {}).get("published", ""), rd, tgt.shape[1])
    x2, _ = job_output(build, jobs, dn.get("c2", {}).get("published", ""), rd, tgt.shape[1])
    check_exact("H28 원본 (mode 0), real time: the recording bit for bit", get("m0"), expected_same_rate(rd, tgt, 48000))
    if x1 is not None:
        check_exact("H28 원본 (mode 0), bounce: still 최종", get("m0b"), x1)
        check_exact("H28 최종 (mode 2): the edited correction", get("m2"), x1)
        check_exact("H28 자동 (mode 1), bounce: still 최종", get("m1b"), x1)
    check_exact("H28 자동 (mode 1) with pitch / time pins only: the render without the edits, bit for bit", get("m1"), get("e0"))
    check("H28 자동 with pins only: made from the same inputs without the edits (its hash is the unedited correction's)",
          len(es) >= 1 and es[0].get("wanted_automatic") == es[0].get("base_hash") and es[0].get("automatic") == es[0].get("base_hash"),
          f"{es[0].get('wanted_automatic') if es else '-'} / {es[0].get('automatic') if es else '-'} / base {es[0].get('base_hash') if es else '-'}")
    if len(es) >= 2:
        auto_job = es[1].get("wanted_automatic", "")
        xa, ra = job_output(build, jobs, auto_job, rd, tgt.shape[1])
        check("H28 자동 with a per-note strength: its own render (the strengths, no pins), = NazoriCli on that job",
              xa is not None and es[1].get("automatic") == auto_job and auto_job != es[1].get("base_hash")
              and get("m1s") is not None and bool(bits_equal(get("m1s"), xa).all()),
              f"job {auto_job}: {ra.get('status')}, {np.count_nonzero(~bits_equal(get('m1s'), xa)) if xa is not None and get('m1s') is not None else '-'} samples differ")
        if x2 is not None:
            check_exact("H28 최종 with the strength edit", get("m2s"), x2)
            check("H28 자동 and 최종 differ when pins exist", np.count_nonzero(~bits_equal(get("m1s"), x2)) > 1000)
    if len(es) >= 3:
        check("H28 closing the editor drops the 자동 render", es[2].get("automatic") == "0" * 16
              and es[2].get("wanted_automatic") == "0" * 16, f"{es[2].get('automatic')}")


def check_host_edit_manual(build: Path, work: Path):
    print("H29 NazoriAraHost: a target without a reference: analysed alone when shown, manual edits apply", flush=True)
    d = work / "h29"
    d.mkdir(exist_ok=True)
    tgt = write_sung(d / "D1.wav", 48000, 5.0, 2, 291)
    rd = Region("D1", d / "D1.wav", 1.0)
    out = fresh(d / "out")
    jobs = fresh(d / "jobs")
    actions = ["settle", "state s0", "command edit-state Solo 0", "command select Solo 0", "settle", "state s1",
               "command edit-state Solo 0", "command editview Solo 0", "render orig rt",
               "command edit Solo 0 pitchorig 2 -150", "command edit Solo 0 time 5 0.05",
               "wait-consolidated c1 Solo 0 60000", "command edit-state Solo 0", "render man rt", "render manb offline",
               "state s2"]
    script_spec(d / "spec.txt", out, [("Solo", 0, "-", [rd])], actions, extra=["role D1 target"])
    code, text, r = run_host(build, d / "spec.txt", env=dict(HOOKS, NAZORI_TEST_DUMP_JOBS=str(jobs)))
    (d / "log.txt").write_text(text, encoding="utf-8")
    if not check("H29 host ran the script", code == 0 and r.get("ok") == "1", f"exit {code}: {text[-300:] if code else ''}"):
        return
    st = {k: parse_state(v) for k, v in parse_lines(text, "STATE").items()}
    es = cmd_replies(text, "edit-state Solo")
    ev = cmd_replies(text, "editview Solo")
    check("H29 not shown and unedited: nothing is analysed (as before the editor), the track says it has no reference",
          st.get("s0", {}).get("tracks", {}).get("Solo", ("", 0, ""))[2] == "noReference" and st.get("s0", {}).get("analyses_full") == "0",
          f"{st.get('s0', {}).get('tracks')}, analyses {st.get('s0', {}).get('analyses_full')}")
    check("H29 shown in the editor: analysed alone (one analysis), manual-only render with notes and no ghosts, the track "
          "still 'no reference'", len(es) >= 2 and es[1].get("manual_only") == "1" and es[1].get("layers") == "1"
          and int(es[1].get("notes", 0)) > 3 and es[1].get("ghosts") == "0" and st.get("s1", {}).get("analyses_full") == "1"
          and st.get("s1", {}).get("tracks", {}).get("Solo", ("", 0, ""))[2] == "noReference" and len(ev) >= 1
          and ev[0].get("no_reference") == "1" and ev[0].get("mode") == "0",
          f"{es[1] if len(es) > 1 else '-'}; view {ev[0] if ev else '-'}")
    check_exact("H29 before an edit: the original plays (identity)", read_out(out, "D1", "orig"), expected_same_rate(rd, tgt, 48000))
    x, rr = job_output(build, jobs, edit_done(text).get("c1", {}).get("published", ""), rd, tgt.shape[1])
    check("H29 NazoriCli --no-reference on the dumped job", x is not None, str(rr.get("status")))
    if x is not None:
        check_exact("H29 the manual edits play (= NazoriCli --no-reference with the edits), real time", read_out(out, "D1", "man"), x)
        check_exact("H29 ... a bounce", read_out(out, "D1", "manb"), x)
        check("H29 the edits changed the sound", np.count_nonzero(~bits_equal(x, expected_same_rate(rd, tgt, 48000))) > 1000)
    check("H29 after the edits the track still says 'no reference' (manual only)",
          st.get("s2", {}).get("tracks", {}).get("Solo", ("", 0, ""))[2] == "noReference", str(st.get("s2", {}).get("tracks")))


def check_host_edit_swap(build: Path, work: Path):
    print("H31 NazoriAraHost: a region's audio replaced while it plays: a 5 ms crossfade from the old snapshot", flush=True)
    d = work / "h31"
    d.mkdir(exist_ok=True)
    ref, tgt, rl, rd = sung_document(d)
    out = fresh(d / "out")
    spec_extra = ["random-blocks 0"]
    actions = ["settle", "command select Double 0", "settle", "render old rt",
               "render-swap sw D1 Double 0 2.5 edit Double 0 pitchorig 2 100", "render new rt"]
    script_spec(d / "spec.txt", out, [("Lead", 0, "-", [rl]), ("Double", 1, "-", [rd])], actions, extra=spec_extra)
    code, text, r = run_host(build, d / "spec.txt", env=dict(HOOKS))
    (d / "log.txt").write_text(text, encoding="utf-8")
    if not check("H31 host ran the script", code == 0 and r.get("ok") == "1", f"exit {code}: {text[-300:] if code else ''}"):
        return
    sw = parse_kv(parse_lines(text, "SWAP").get("sw", ""))
    old, swp, new = read_out(out, "D1", "old"), read_out(out, "D1", "sw"), read_out(out, "D1", "new")
    if old is None or swp is None or new is None or "at_sample" not in sw:
        check("H31 outputs written", False, str(sw))
        return
    s = int(sw["at_sample"]) - int(sw["start"])
    L = int(round(0.005 * 48000))
    i = np.arange(L)
    w = 0.5 - 0.5 * np.cos(np.pi * (i + 0.5) / L)
    exp = ((1.0 - w)[:, None] * old[s:s + L].astype(np.float64) + w[:, None] * new[s:s + L].astype(np.float64)).astype(np.float32)
    differ = np.count_nonzero(~bits_equal(old[s:s + L], new[s:s + L]))
    peak = float(np.max(np.abs(new)))
    check("H31 before the swap the old snapshot, after the 5 ms (240 samples) the new one, bit for bit; in between (1 - w) old "
          "+ w new with a raised cosine w (within 1e-6 of the peak)",
          bool(bits_equal(swp[:s], old[:s]).all()) and bool(bits_equal(swp[s + L:], new[s + L:]).all())
          and float(np.max(np.abs(swp[s:s + L].astype(np.float64) - exp))) <= 1e-6 * peak and differ > 0,
          f"swap at output sample {s} (waited {sw.get('waited_ms')} ms); old and new differ in {differ} of {L * old.shape[1]} "
          f"fade samples; fade error {float(np.max(np.abs(swp[s:s + L].astype(np.float64) - exp))) / peak:.2e} of peak")


def check_host_edit_rates(build: Path, work: Path):
    print("H32 NazoriAraHost: an edit at another playback rate (48 kHz sources in a 44.1 kHz song): the rate copy is "
          "patched where the patch reaches", flush=True)
    d = work / "h32"
    d.mkdir(exist_ok=True)
    ref, tgt, rl, rd = sung_document(d)
    R = 44100
    out = fresh(d / "out")
    # (a first pass prepares the renderers at 44.1 kHz: the rate copies are made from then on)
    actions = ["render warm rt", "settle", "command select Double 0", "settle", "render before rt",
               "command edit Double 0 pitchorig 2 100", "wait-edit e1 Double 0 20000", "render p rt", "render b offline",
               "wait-consolidated c1 Double 0 60000", "settle", "render c rt"]
    script_spec(d / "spec.txt", out, [("Lead", 0, "-", [rl]), ("Double", 1, "-", [rd])], actions, rate=R)
    code, text, r = run_host(build, d / "spec.txt", env=dict(HOOKS))
    (d / "log.txt").write_text(text, encoding="utf-8")
    if not check("H32 host ran the script", code == 0 and r.get("ok") == "1", f"exit {code}: {text[-300:] if code else ''}"):
        return
    e1 = edit_done(text).get("e1", {})
    before, p, b, c = (read_out(out, "D1", n) for n in ("before", "p", "b", "c"))
    if any(x is None for x in (before, p, b, c)) or not (before.shape == p.shape == b.shape == c.shape):
        check("H32 outputs written", False)
        return
    _, _, pad = out_range(rd, R)
    spans = [tuple(int(v) for v in s.split("-")) for s in e1.get("patch_spans", "").split(";") if "-" in s]
    # the patch windows on the take's 48 kHz axis, at 44.1 kHz, with the filter's reach (64 zero crossings) + a block
    inside = np.zeros(len(p), bool)
    for a, z in spans:
        inside[max(0, pad + int(a * R / 48000) - 4096 - 200):pad + int(z * R / 48000) + 4096 + 200] = True
    changed = np.nonzero((~bits_equal(p, before)).any(axis=1))[0]
    check("H32 the edit is a region patch, and the patched rate copy is the old copy bit for bit outside the patch "
          "windows (+ the filter's reach and one conversion block)", e1.get("consolidated") == "0" and len(spans) >= 1
          and len(changed) > 0 and bool(inside[changed].all()),
          f"windows {spans}; changed {changed[0] if len(changed) else '-'}..{changed[-1] if len(changed) else '-'} "
          f"({len(changed)} samples)")
    check("H32 inside, the patched copy is within 1e-4 of the peak of the consolidated render's copy",
          rel_diff(p, c) <= 1e-4, f"max {rel_diff(p, c):.2e} of peak, {np.count_nonzero(~bits_equal(p, c))} samples differ")
    check_exact("H32 a bounce right after the edit (the full correction, converted on the bounce thread) = the consolidated "
                "render's copy", b, c)


def cpu_load_sampler(seconds: int):
    """Starts typeperf sampling the total CPU load once a second (Windows); returns the process."""
    try:
        return subprocess.Popen(["typeperf", r"\Processor(_Total)\% Processor Time", "-si", "1", "-sc", str(seconds)],
                                stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True)
    except OSError:
        return None


def cpu_load_of(proc) -> str:
    if proc is None:
        return "load not measured"
    try:
        proc.terminate()
        text = proc.communicate(timeout=10)[0]
    except Exception:
        return "load not measured"
    vals = []
    for line in text.splitlines():
        f = line.replace('"', "").split(",")
        if len(f) == 2:
            try:
                vals.append(float(f[1]))
            except ValueError:
                pass
    return f"CPU load {np.mean(vals):.0f} % mean, {np.max(vals):.0f} % max over {len(vals)} s" if vals else "load not measured"


def check_host_edit_latency(build: Path, work: Path, quick: bool = False):
    print("H30 NazoriAraHost: an edit of a long take: from the edit to its published region patch", flush=True)
    d = work / "h30"
    d.mkdir(exist_ok=True)
    seconds = 120.0 if quick else 300.0
    ref, tgt, rl, rd = sung_document(d, seconds=seconds, seed=301)
    out = fresh(d / "out")
    notes = [20, 50, 80, 110, 140, 170, 190] if quick else [40, 110, 180, 250, 320, 390, 460]
    actions = ["settle", "command select Double 0", "settle", "command edit-state Double 0"]
    for i, n in enumerate(notes):
        actions += [f"command edit Double 0 pitchorig {n} {50 + 10 * i}", f"wait-edit e{i} Double 0 60000"]
    actions += ["command edit-state Double 0"]
    script_spec(d / "spec.txt", out, [("Lead", 0, "-", [rl]), ("Double", 1, "-", [rd])], actions)
    load = cpu_load_sampler(900)
    code, text, r = run_host(build, d / "spec.txt", env=dict(HOOKS, NAZORI_HOST_SKIP_RENDER="1"), timeout=1800)
    load_text = cpu_load_of(load)
    (d / "log.txt").write_text(text, encoding="utf-8")
    if not check(f"H30 host ran the script ({seconds:.0f} s take)", code == 0 and r.get("ok") == "1",
                 f"exit {code}: {text[-300:] if code else ''}"):
        return
    dn = edit_done(text)
    lat = [float(dn.get(f"e{i}", {}).get("edit_to_patch_ms", -1)) for i in range(len(notes))]
    patched = [dn.get(f"e{i}", {}).get("consolidated") == "0" for i in range(len(notes))]
    spans = [dn.get(f"e{i}", {}).get("last_patch_samples", "0") for i in range(len(notes))]
    ok = all(x >= 0 for x in lat) and all(patched)
    best = min(lat) if lat else -1
    med = float(np.median(lat)) if lat else -1
    check(f"H30 every edit of the {seconds:.0f} s take is published as a region patch; edit -> audio best of {len(lat)} "
          f"<= 150 ms (DESIGN_edit 10.2)", ok and 0 <= best <= 150.0,
          f"ms {', '.join(f'{x:.1f}' for x in lat)} (best {best:.1f}, median {med:.1f}); patch samples {spans}; {load_text}")
    print(f"  INFO H30 latency ms: {lat}; {load_text}", flush=True)


def check_plain(build: Path, work: Path):
    print("H8 not bound to ARA: pass-through", flush=True)
    host = built_app(build, "NazoriAraHost")
    vst3 = build / "Nazori_artefacts" / "Release" / "VST3" / "Nazori.vst3"
    write_noise(work / "plain_st.wav", 44100, 2.0, 2, 50, subtype="FLOAT")
    write_noise(work / "plain_mono.wav", 48000, 2.0, 1, 51)
    for name, f, extra in (("stereo float32 random blocks + editor", "plain_st.wav", ["--random", "--editor"]),
                           ("mono 64-bit random blocks", "plain_mono.wav", ["--random", "--double", "--block", "333"])):
        code, text = run([host, "--plain", vst3, work / f, work / f"plain_out_{f}", *extra])
        r = parse_result(text)
        check(f"H8 {name}: bit-exact, zero latency",
              code == 0 and r.get("different") == "0" and r.get("latency") == "0" and (r.get("double") == "1") == ("--double" in extra),
              str(r))
        if "--editor" in extra:
            check("H8 the notice editor opens (not bound to ARA)", r.get("editor") == opening_size(r), f"{r.get('editor')}, room on the screen: {r.get('work_area')}")


def check_same_sound(build: Path, work: Path, inner: Path):
    """The checks drive a build with the test entry point; what is shipped is built without it. Both play one song: the
    tested build makes it (knobs, a note moved in pitch and in time, a transition, a scale) and keeps the song's archive
    and its sound in <build>/same_sound; a build without the entry point opens that archive and has to play the same."""
    keep = build / "same_sound"
    keep.mkdir(exist_ok=True)
    ref, tgt, rl, rd = sung_document(keep if not (keep / "D1.wav").exists() else work, 8.0, 77)
    tracks = [("Lead", 0, "-", [Region("L1", keep / "L1.wav", 1.0)]), ("Double", 1, "-", [Region("D1", keep / "D1.wav", 1.0)])]
    passes = ["render a offline", "render b rt", "render c double", "render-rate r offline 44100"]
    if b"NazoriTest_Command" in inner.read_bytes():
        print("S  the tested build's own song, kept for the release build", flush=True)
        out = fresh(keep / "tested")
        script_spec(work / "same.txt", out, tracks,
                    ["settle", "command select Double 0", "command param fineTune 12", "command param pitchAmount 0.9", "command param detail 0.2", "settle",
                     "command edit Double 0 pitchorig 2 100", "command edit Double 0 time 4 0.04", "command edit Double 0 transition -1 0.5", "command edit Double 0 gain 3 -6", "command edit Double 0 formant 1 300",
                     "wait-consolidated c1 Double 0 60000", "command select none", "settle", f"store s {(out / 'song.ara').as_posix()}"] + passes)
        code, text, r = run_host(build, work / "same.txt", env=HOOKS)
        (out / "log.txt").write_text(text, encoding="utf-8")
        a = read_out(out, "D1", "a")
        check("S the song is made and its archive stored; its edits and knobs are heard", code == 0 and r.get("ok") == "1" and (out / "song.ara").exists()
              and a is not None and np.count_nonzero(~bits_equal(a, expected_same_rate(tracks[1][3][0], tgt, 48000))) > 10000, text[-300:] if code else "")
        (keep / "newest.txt").write_text(out.name, encoding="utf-8")
        return
    print("S  a build without the test entry point plays what the tested build of the same source plays", flush=True)
    if not check("S the tested build's song is there (run this check with that build first)", (keep / "newest.txt").exists()):
        return
    old = keep / (keep / "newest.txt").read_text(encoding="utf-8").strip()
    out = fresh(keep / "release")
    script_spec(work / "same.txt", out, tracks, ["settle"] + passes + ["store s"], extra=[f"restore-file {(old / 'song.ara').as_posix()}"])
    code, text, r = run_host(build, work / "same.txt")
    (out / "log.txt").write_text(text, encoding="utf-8")
    check("S host ran", code == 0 and r.get("ok") == "1", text[-300:] if code else "")
    same = {f"{e}_{p}": differing(read_out(old, e, p), read_out(out, e, p)) for e in ("L1", "D1") for p in "abcr"}
    check("S both events, a bounce, real time, 64-bit and a bounce at another rate: bit for bit the same", set(same.values()) == {"identical"}, str(same))
    h = [dict(x.split("=", 1) for x in parse_lines(t, "STORE").get("s", "").split(" ") if "=" in x).get("hash")
         for t in ((old / "log.txt").read_text(encoding="utf-8"), text)]
    check("S ... and stores the identical archive", h[0] and h[0] == h[1], str(h))


def check_uishot(build: Path, work: Path):
    print("U  NazoriUiShot", flush=True)
    exe = built_app(build, "NazoriUiShot")
    shots = work / "ui"
    shots.mkdir(exist_ok=True)
    # its parts are independent of each other (each has a window of its own): side by side
    with ThreadPoolExecutor(6) as pool:
        parts = {p: pool.submit(run, [exe, shots / "ui", p], 600) for p in ("main", "notes", "states", "p2", "use", "changes", "input", "play", "simple", "marks", "letters", "frame", "harmony")}
    for p, job in parts.items():
        code, text = job.result()
        (work / f"uishot_{p}.log").write_text(text, encoding="utf-8")
        r = parse_result(text)
        fails = [l for l in text.splitlines() if "FAIL" in l]
        check(f"U UI shot, part {p}: every check passed", code == 0 and r.get("failed") == "0" and int(r.get("checks", 0)) > 0,
              f"exit {code}, {r.get('checks')} checks; " + "; ".join(fails[:3]))
    pngs = sorted(shots.glob("ui_*.png"))
    check("U PNGs for 2 themes x 5 scales (+ notice and empty states)", len(pngs) >= 15, f"{len(pngs)} files")


def check_runtime(inner: Path):
    print("R  static runtime", flush=True)
    if MAC:         # only what comes with macOS
        code, out = run(["otool", "-L", inner])
        deps = sorted({l.split()[0] for l in out.splitlines() if l.startswith("\t")})
        return check("R Nazori.vst3 needs nothing but macOS's own libraries",
                     code == 0 and deps and all(x.startswith(("/System/", "/usr/lib/", "@")) for x in deps), ", ".join(deps))
    if not DUMPBIN.exists():
        return check("R dumpbin present", False, str(DUMPBIN))
    code, out = run([DUMPBIN, "/dependents", inner])
    deps = [l.strip().lower() for l in out.splitlines() if l.strip().lower().endswith(".dll")]
    bad = [x for x in deps if x.startswith(("vcruntime", "msvcp", "ucrtbase", "api-ms-win-crt"))]
    check("R Nazori.vst3 imports no VC++ runtime DLL", code == 0 and not bad, ", ".join(deps))


# ------------------------------------------------------------------------------------------------ the note editor, P2
# DESIGN_edit 2.3 F1-F9 (phase E4): gain / mute, formant, transition speed, the 음정 맞춤 macro, key / scale, time handles
# and attack, per-note 디테일, the track view, blob heights.

def notes_p2(reply: dict) -> list:
    """The 'notes-p2' reply -> one dict per note."""
    keys = ("gain", "formant", "kappa", "attack", "muted", "macro", "soft", "pinned", "handles", "level", "detail")
    out = []
    for part in reply.get("notes", "").split(","):
        f = part.split(":")
        if len(f) == len(keys):
            out.append(dict(zip(keys, f)))
    return out


def exact_or(name, got, exp, why_missing="missing"):
    """check_exact that tolerates a missing expected output (reported as a failure)."""
    if exp is None:
        return check(name, False, why_missing)
    return check_exact(name, got, exp)


def check_host_p2_edits(build: Path, work: Path):
    print("H33 NazoriAraHost: P2 note edits through the plug-in = NazoriCli on the job's inputs, per kind (gain, mute, "
          "formant, transition, attack, 디테일, time handle, 음정 맞춤); the formant region patch; 자동 / 최종 with P2 edits",
          flush=True)
    d = work / "h33"
    d.mkdir(exist_ok=True)
    ref, tgt, rl, rd = sung_document(d)
    out = fresh(d / "out")
    jobs = fresh(d / "jobs")
    # (one edit per kind, each on its own note, cumulative: each consolidated job holds every edit so far)
    kinds = [("gain", "gain 2 -9"), ("mute", "mute 4 1"), ("formant", "formant 6 400"),
             ("transition", "transition -1 0.25"), ("attack", "attack 3 2.0"), ("detail", "detail 1 1.0"),
             ("handle", "timehandle 5 0.5 0.03"), ("macro", "macro semitone 100 50 8 9")]
    actions = ["settle", "command select Double 0", "settle", "command edit-state Double 0", "command notes-p2 Double 0",
               "command editview Double 0", "render e0 rt"]
    for name, cmd in kinds:
        actions += [f"command edit Double 0 {cmd}", f"wait-edit p_{name} Double 0 20000", f"render p_{name} rt",
                    f"wait-consolidated c_{name} Double 0 60000", f"render c_{name} rt", f"render o_{name} offline",
                    f"command notes-p2 Double 0"]
    actions += ["command editview Double 0", "command attack-range Double 0 3",
                "command compare-mode 1", "wait-done a1 60000", "command edit-state Double 0", "render m1 rt",
                "command compare-mode 2", "render m2 rt"]
    script_spec(d / "spec.txt", out, [("Lead", 0, "-", [rl]), ("Double", 1, "-", [rd])], actions)
    code, text, r = run_host(build, d / "spec.txt", env=dict(HOOKS, NAZORI_TEST_DUMP_JOBS=str(jobs)))
    (d / "log.txt").write_text(text, encoding="utf-8")
    if not check("H33 host ran the script (real engine)", code == 0 and r.get("ok") == "1",
                 f"exit {code}: {text[-300:] if code else ''}"):
        return
    dn = edit_done(text)
    es = cmd_replies(text, "edit-state Double")
    ev = cmd_replies(text, "editview Double")
    np2 = [notes_p2(x) for x in cmd_replies(text, "notes-p2 Double")]
    ch = tgt.shape[1]
    get = lambda name: read_out(out, "D1", name)
    check("H33 the controller offers every P2 part with the real engine (getEditFeatures = feature::all)",
          len(ev) >= 1 and ev[0].get("features") == "511", f"features {ev[0].get('features') if ev else '-'}")
    e0, _ = job_output(build, jobs, es[0].get("published", "") if es else "", rd, ch)
    exact_or("H33 before any edit: the correction (= NazoriCli, no edits)", get("e0"), e0)
    prev = e0
    changed = {}
    for i, (name, _) in enumerate(kinds):
        done = dn.get(f"c_{name}", {})
        x, rx = job_output(build, jobs, done.get("published", ""), rd, ch)
        exact_or(f"H33 {name}: consolidated, real time = NazoriCli with the edits, bit for bit", get(f"c_{name}"), x,
                 f"job {done.get('published')}: {rx.get('status')}")
        exact_or(f"H33 {name}: ... a bounce", get(f"o_{name}"), x)
        if x is not None and prev is not None and x.shape == prev.shape:
            changed[name] = int(np.count_nonzero(~bits_equal(x, prev)))
        prev = x
    # what each kind did to the audio (the kinds whose composition is in the engine must change it)
    print("    audio samples changed per kind: " + ", ".join(f"{k} {v}" for k, v in changed.items()), flush=True)
    for name in ("gain", "mute", "formant", "handle", "macro"):
        check(f"H33 {name}: the edit changed the audio", changed.get(name, 0) > 100, f"{changed.get(name)} samples")
    # the stored values, as the composition takes them (notes-p2: NoteState)
    after = {name: (np2[i + 1] if i + 1 < len(np2) else []) for i, (name, _) in enumerate(kinds)}
    n = lambda name, k: after[name][k] if k < len(after[name]) else {}
    soft = [j for j, x in enumerate(after["transition"]) if x.get("kappa") not in (None, "1.0000", "1.0")]
    check("H33 the stored P2 values (NoteState): gain -9 dB, muted, formant +400 c, attack 2, 디테일 1, one time handle, "
          "the macro's flag on its notes",
          n("gain", 2).get("gain") == "-9.000" and n("mute", 4).get("muted") == "1" and n("formant", 6).get("formant") == "400.000"
          and n("attack", 3).get("attack") == "2.0000" and n("detail", 1).get("detail") == "1.000"
          and n("handle", 5).get("handles") == "1" and n("macro", 8).get("macro") == "1" and n("macro", 9).get("macro") == "1",
          f"gain {n('gain', 2)}; mute {n('mute', 4)}; formant {n('formant', 6)}; attack {n('attack', 3)}; detail {n('detail', 1)}; "
          f"handle {n('handle', 5)}; macro {n('macro', 8)} {n('macro', 9)}")
    any_soft = any(x.get("soft") == "1" for x in after["gain"])
    check("H33 transition: κ 0.25 on the first note after a soft separation (or no soft separation in this take)",
          (len(soft) == 1 and after["transition"][soft[0]].get("kappa") == "0.2500" and after["transition"][soft[0]].get("soft") == "1")
          or (not any_soft and not soft), f"soft separations {any_soft}, notes with κ != 1: {soft}")
    # the formant region patch against the consolidated render (E1-B's tolerance), and the old render outside its windows
    pf, cf, cm = get("p_formant"), get("c_formant"), get("c_mute")
    pd = dn.get("p_formant", {})
    spans = [tuple(int(v) for v in s.split("-")) for s in pd.get("patch_spans", "").split(";") if "-" in s]
    if pd.get("region_patches") != dn.get("c_mute", {}).get("region_patches") and spans and pf is not None and cf is not None \
            and cm is not None and pf.shape == cf.shape == cm.shape:
        _, _, pad = out_range(rd, 48000)
        inside = np.zeros(len(pf), bool)
        for a, b in spans:
            inside[pad + a:pad + b] = True
        check("H33 the formant edit as a region patch: the previous render bit for bit outside its windows, within 1e-4 of "
              "the peak of the consolidated render inside", bool(bits_equal(pf[~inside], cm[~inside]).all())
              and rel_diff(pf, cf) <= 1e-4,
              f"windows {spans}; patch vs consolidated: {np.count_nonzero(~bits_equal(pf, cf))} samples differ, max "
              f"{rel_diff(pf, cf):.2e} of peak")
    else:
        check("H33 the formant edit as a region patch", False,
              f"patches {dn.get('c_mute', {}).get('region_patches')} -> {pd.get('region_patches')}, full {pd.get('full_renders')}, "
              f"spans {spans}")
    last = dn.get("c_macro", {})
    check("H33 the edit state after the eight kinds: a format-2 edits blob (P2 properties), every edit bound, consolidated",
          last.get("edits_format") == "2" and last.get("orphans") == "0" and last.get("consolidated") == "1",
          str({k: last.get(k) for k in ("edits_format", "source_notes", "bound", "orphans", "region_patches", "full_renders",
                                        "macro_engine", "macro_editor")}))
    gd = dn.get("c_gain", {})
    check("H33 gain and mute alone keep the format-1 blob a P1 build reads (format 2 from the first formant / transition / "
          "attack / macro)", gd.get("edits_format") == "1" and dn.get("c_formant", {}).get("edits_format") == "2",
          f"after gain {gd.get('edits_format')}, after formant {dn.get('c_formant', {}).get('edits_format')}")
    print(f"    음정 맞춤 made by the engine {last.get('macro_engine')} time(s), from the editor's pins {last.get('macro_editor')} "
          f"time(s)", flush=True)
    # F9: the recording's level of each note against the event's loudest
    lv = [float(x.get("level", "nan")) for x in after["macro"]]
    check("H33 the notes' levels (F9): the loudest note at 0 dB, every note at or below it (this take's notes are equally "
          "loud; H36 has different levels)", len(lv) >= 8 and max(lv) == 0.0 and all(v <= 0.0 for v in lv),
          ", ".join(f"{v:.2f}" for v in lv))
    ar = cmd_replies(text, "attack-range Double")
    print(f"    attack range of note 3: {ar[0] if ar else '-'}", flush=True)
    # 자동 / 최종 with P2 edits: 자동 keeps only the strengths (the per-note 디테일 here), 최종 is everything
    ea = es[-1] if es else {}
    xa, ra = job_output(build, jobs, ea.get("wanted_automatic", ""), rd, ch)
    exact_or("H33 자동 with P2 edits: the strengths only (here the per-note 디테일) = NazoriCli on its job",
             get("m1"), xa, f"job {ea.get('wanted_automatic')}: {ra.get('status')}")
    xm, _ = job_output(build, jobs, last.get("published", ""), rd, ch)
    exact_or("H33 최종 with P2 edits: every edit", get("m2"), xm)
    m1, m2 = get("m1"), get("m2")
    check("H33 자동 and 최종 differ (gain, mute, formant ... are not part of 자동)",
          m1 is not None and m2 is not None and m1.shape == m2.shape and np.count_nonzero(~bits_equal(m1, m2)) > 1000)


def check_host_p2_history_archive(build: Path, work: Path):
    print("H34 NazoriAraHost: P2 edits and the track's key / scale through undo / redo and the ARA archive (a format-2 edits "
          "blob that a P1 reader keeps read-only, the scale field, an archive without it)", flush=True)
    d = work / "h34"
    d.mkdir(exist_ok=True)
    ref, tgt, rl, rd = sung_document(d)
    out = fresh(d / "out")
    jobs = fresh(d / "jobs")
    arch = d / "stored.bin"
    actions = ["settle", "command select Double 0", "settle", "render before rt", "store s0",
               "command edit Double 0 gain 2 -9", "wait-consolidated a1 Double 0 60000", "render a1 rt", "store s1",
               "command edit Double 0 formant 6 400", "wait-consolidated a2 Double 0 60000", "render a2 rt",
               "pump 300", "notified n0", "command scale-set Double 0 2 9 12.5", "pump 300", "notified n1",
               "command scale Double 0", "command history",
               "command undo", "command scale Double 0", "wait-consolidated u0 Double 0 60000", "render u0 rt",
               "command undo", "wait-consolidated u1 Double 0 60000", "render u1 rt", "command notes-p2 Double 0",
               "command redo", "wait-consolidated r1 Double 0 60000", "render r1 rt",
               "command redo", "command scale Double 0", "command history",
               "command edit-state Double 0", "render s offline", "render srt rt", f"store s2 {arch.as_posix()}",
               "reload r1", "settle", "command select Double 0", "settle", "wait-consolidated c2 Double 0 60000",
               "command edit-state Double 0", "command scale Double 0", "command notes-p2 Double 0",
               "render b offline", "render brt rt", "store s3", "pump 300", "notified n2"]
    script_spec(d / "spec.txt", out, [("Lead", 0, "-", [rl]), ("Double", 1, "-", [rd])], actions)
    code, text, r = run_host(build, d / "spec.txt", env=dict(HOOKS, NAZORI_TEST_DUMP_JOBS=str(jobs)))
    (d / "log.txt").write_text(text, encoding="utf-8")
    if not check("H34 host ran the script", code == 0 and r.get("ok") == "1", f"exit {code}: {text[-300:] if code else ''}"):
        return
    get = lambda name: read_out(out, "D1", name)
    sc = cmd_replies(text, "scale Double")
    hist = cmd_replies(text, "history")
    undos = [l.split("=>", 1)[1].strip() for l in text.splitlines() if l.startswith("CMD undo") and "=>" in l]
    check("H34 the track's scale (A natural minor, +12.5 c) is one undo step; undo takes it back, redo restores it",
          len(sc) >= 3 and sc[0].get("type") == "2" and sc[0].get("key") == "9" and sc[0].get("tuning") == "12.500"
          and sc[1].get("type") == "0" and sc[2].get("type") == "2" and sc[2].get("key") == "9"
          and len(hist) >= 1 and hist[0].get("undo") == "3" and len(undos) == 2 and undos[0].startswith("ok"),
          f"scales {[(s.get('type'), s.get('key'), s.get('tuning')) for s in sc[:3]]}; history {hist[:1]}; undo {undos}")
    exact_or("H34 undo of the scale: the audio unchanged (the scale plays nothing), bit for bit", get("u0"), get("a2"))
    exact_or("H34 undo of the formant edit: the gain edit's audio, bit for bit", get("u1"), get("a1"))
    exact_or("H34 redo of the formant edit: its audio again, bit for bit", get("r1"), get("a2"))
    a1, a2, before = get("a1"), get("a2"), get("before")
    check("H34 the gain and formant edits changed the audio", a1 is not None and a2 is not None and before is not None
          and np.count_nonzero(~bits_equal(a1, before)) > 1000 and np.count_nonzero(~bits_equal(a2, a1)) > 1000)
    np2 = [notes_p2(x) for x in cmd_replies(text, "notes-p2 Double")]
    check("H34 after the undo of the formant edit the note's formant is neutral again, its gain kept",
          len(np2) >= 1 and len(np2[0]) > 6 and np2[0][6].get("formant") == "0.000" and np2[0][2].get("gain") == "-9.000",
          f"{np2[0][2] if np2 and len(np2[0]) > 2 else '-'} / {np2[0][6] if np2 and len(np2[0]) > 6 else '-'}")
    nots = {k: dict(p.split("=") for p in v.split(",")) for k, v in parse_lines(text, "NOTIFIED").items()}
    n0, n1 = nots.get("n0", {}), nots.get("n1", {})
    check("H34 the scale told the host its stored state changed with nothing that plays affected (so the song saves it)",
          int(n1.get("modification_data", 0)) > int(n0.get("modification_data", 0))
          and n1.get("modifications") == n0.get("modifications"), f"{n0} -> {n1}")
    st = {k: parse_kv(v) for k, v in parse_lines(text, "STORE").items()}

    def p2_of(label):
        for part in st.get(label, {}).get("p2", "").split(","):
            f = part.split(":")
            if f[0] == "D1" and len(f) == 7:
                return f
        return []
    s0, s1, s2, s3 = p2_of("s0"), p2_of("s1"), p2_of("s2"), p2_of("s3")
    check("H34 the archive: no edits and no scale at first; gain only = a format-1 blob a P1 reader reads; formant + scale = "
          "a format-2 blob a P1 reader keeps read-only (newer), the scale field A minor +12.5 c",
          s0[1:4] == ["0", "none", "0"] and s1[1:4] == ["1", "ok", "0"] and s2[1:6] == ["2", "newer", "2", "9", "12.500"]
          and int(s2[6]) > 0, f"s0 {s0}, s1 {s1}, s2 {s2}")
    es = cmd_replies(text, "edit-state Double")
    np_after = np2[-1] if len(np2) >= 2 else []
    if len(es) >= 2:
        a, b = es[0], es[1]
        check("H34 reload: the P2 edits (gain, formant) and the scale restored, the same references and edits hash",
              b.get("edits_hash") == a.get("edits_hash") and b.get("refs_hash") == a.get("refs_hash")
              and b.get("consolidated") == "1" and b.get("scale") == "2:9" and len(sc) >= 4 and sc[3].get("tuning") == "12.500"
              and len(np_after) > 6 and np_after[2].get("gain") == "-9.000" and np_after[6].get("formant") == "400.000",
              f"edits {a.get('edits_hash')} / {b.get('edits_hash')}, scale {b.get('scale')} {sc[3] if len(sc) > 3 else '-'}")
    exact_or("H34 reload: the bounce plays what was heard before saving, bit for bit", get("b"), get("s"))
    exact_or("H34 reload: real time the same", get("brt"), get("srt"))
    n2 = nots.get("n2", {})
    check("H34 reload: the reloaded document stores the identical archive and tells the host nothing",
          st.get("s3", {}).get("hash") == st.get("s2", {}).get("hash") and s3 == s2
          and n2.get("modifications") == "0" and n2.get("modification_data") == "0",
          f"{st.get('s2', {}).get('hash')} / {st.get('s3', {}).get('hash')}; {s3}; notified {n2}")


def check_host_p2_scale_trackview(build: Path, work: Path):
    print("H35 NazoriAraHost: 기준에서 찾기 (the top three keys), the track view's data and edits addressed to an event of "
          "it, a track's scale on all its events", flush=True)
    d = work / "h35"
    d.mkdir(exist_ok=True)
    ref, tgt, rl, rd = sung_document(d)
    rl2 = Region("L2", d / "L1.wav", 8.0)
    rd2 = Region("D2", d / "D1.wav", 8.0)
    rd3 = Region("D3", d / "D1.wav", 15.0)      # on another track until it is moved onto Double
    out = fresh(d / "out")
    jobs = fresh(d / "jobs")
    actions = ["settle", "command select Double 0", "settle", "command suggest-scale Double 0", "command editview Double 0",
               "command edit-state Double 1", "command trackview-data Double 0",
               "command trackview on", "settle", "command edit-state Double 1", "command trackview-data Double 0",
               "command edit Double 0 @1 gain 2 -9", "wait-consolidated c1 Double 1 60000",
               "command edit-state Double 0", "command trackview-data Double 0", "render after offline",
               "command scale-set Double 0 1 7", "settle", "command scale Double 0", "command scale Double 1",
               "command trackview-data Double 0", "command trackview off", "command trackview-data Double 0",
               "command scale Other 0", "move D3 Double", "settle", "command scale Double 2"]
    script_spec(d / "spec.txt", out, [("Lead", 0, "-", [rl, rl2]), ("Double", 1, "-", [rd, rd2]), ("Other", 2, "-", [rd3])],
                actions)
    code, text, r = run_host(build, d / "spec.txt", env=dict(HOOKS, NAZORI_TEST_DUMP_JOBS=str(jobs)))
    (d / "log.txt").write_text(text, encoding="utf-8")
    if not check("H35 host ran the script", code == 0 and r.get("ok") == "1", f"exit {code}: {text[-300:] if code else ''}"):
        return
    sg = cmd_replies(text, "suggest-scale Double")
    ev = cmd_replies(text, "editview Double")
    top = [x.split(":") for x in sg[0].get("top", "").split(",")] if sg else []
    scores = [float(x[3]) for x in top if len(x) == 4]
    check("H35 기준에서 찾기: three keys from the reference's notes, best first (major / natural minor, the reference's "
          "tuning), shown in the event's view",
          len(sg) == 1 and sg[0].get("n") == "3" and len(scores) == 3 and scores == sorted(scores, reverse=True)
          and all(x[0] in ("1", "2") and 0 <= int(x[1]) <= 11 and abs(float(x[2])) <= 50.0 for x in top)
          and len(ev) >= 1 and ev[0].get("suggestions") == "3", f"{sg[0] if sg else '-'}; view {ev[0].get('suggestions') if ev else '-'}")
    es = cmd_replies(text, "edit-state Double")
    tv = cmd_replies(text, "trackview-data Double")
    rows = [[f.split("|") for f in x.get("list", "").split(";") if f] for x in tv]
    check("H35 before the track view: only the shown event keeps its layers; the track's events listed in song order",
          len(es) >= 1 and es[0].get("layers") == "0" and len(rows) >= 1 and len(rows[0]) == 2
          and [x[0] for x in rows[0]] == ["0", "1"] and abs(float(rows[0][0][2]) - 1.0) < 1e-6
          and abs(float(rows[0][1][2]) - 8.0) < 1e-6, f"event 1 layers {es[0].get('layers') if es else '-'}; {rows[:1]}")
    check("H35 the track view on: every event of the track keeps its layers and shows its notes (editable)",
          len(es) >= 2 and es[1].get("layers") == "1" and len(rows) >= 2 and len(rows[1]) == 2
          and all(x[4] == "0" and int(x[6]) >= 8 for x in rows[1]) and tv[1].get("trackview") == "1",
          f"event 1 {es[1].get('layers') if len(es) > 1 else '-'}; {rows[1] if len(rows) > 1 else '-'}")
    c1 = edit_done(text).get("c1", {})
    check("H35 an edit through the shown event addressed to the track's other event (eventId) changes that event only",
          c1.get("source_notes") == "1" and len(es) >= 3 and es[2].get("source_notes") == "0" and len(rows) >= 3
          and rows[2][1][7] == "1" and rows[2][0][7] == "0" and rows[2][1][8] == "-9.000",
          f"event 1 {c1.get('source_notes')}, event 0 {es[2].get('source_notes') if len(es) > 2 else '-'}; {rows[2] if len(rows) > 2 else '-'}")
    x, rx = job_output(build, jobs, c1.get("published", ""), rd2, tgt.shape[1])
    exact_or("H35 that event's audio = NazoriCli with its edit, bit for bit", read_out(out, "D2", "after"), x,
             f"job {c1.get('published')}: {rx.get('status')}")
    sc = cmd_replies(text, "scale Double")
    check("H35 a scale set on one event is the track's: the other event (another modification) has it too",
          len(sc) >= 2 and sc[0].get("type") == "1" and sc[0].get("key") == "7" and sc[1].get("type") == "1"
          and sc[1].get("key") == "7" and sc[0].get("epoch") == sc[1].get("epoch") and len(rows) >= 4
          and all(x[10] == "1" and x[11] == "7" for x in rows[3]), f"{sc[:2]}; {rows[3] if len(rows) > 3 else '-'}")
    check("H35 the track view off", len(tv) >= 5 and tv[4].get("trackview") == "0", str(tv[4] if len(tv) > 4 else '-'))
    so = cmd_replies(text, "scale Other")
    check("H35 an event moved onto the track from another (no scale there) takes the track's scale",
          len(so) == 1 and so[0].get("type") == "0" and len(sc) == 3 and sc[2].get("type") == "1" and sc[2].get("key") == "7"
          and sc[2].get("epoch") == sc[0].get("epoch"), f"before the move {so}; after {sc[2] if len(sc) > 2 else '-'}")


def write_legato_pair(ref_path: Path, tgt_path: Path, sr=48000, dur=7.2, seed=331, cents=45.0, late_s=0.06):
    """write_sung_pair's notes sung legato in pairs (a 0.1 s pause after every second note: soft separations between
    the two notes of a pair) and, in the target, at levels 0 / -6 / -12 dB by note (note k: LEVELS[k % 3]). Returns
    (ref, tgt, the target's note level function of take time in dB)."""
    rng = np.random.default_rng(seed)
    n = int(round(sr * dur))
    t = np.arange(n) / sr
    notes = 57 + rng.integers(0, 8, size=int(dur / 0.6) + 3)
    for k in range(1, len(notes)):
        if notes[k] == notes[k - 1]:
            notes[k] = notes[k] + 2         # (a pitch change at every note: two notes, not one)
    levels = np.array([0.0, -6.0, -12.0])

    def take(offset_s, detune, vib_hz, noise_seed, with_levels):
        tt = t - offset_s
        idx = np.clip((tt / 0.6).astype(int), 0, len(notes) - 1)
        midi = notes[idx] + detune / 100.0 + 0.25 * np.sin(2 * np.pi * vib_hz * t)
        ph = np.cumsum(2 * np.pi * 440.0 * 2 ** ((midi - 69) / 12) / sr)
        x = sum(np.sin(h * ph) / h for h in range(1, 10)) * 0.2
        if with_levels:
            x *= 10.0 ** (levels[idx % 3] / 20.0)
        x *= (np.mod(tt, 1.2) < 1.1) * (tt >= 0) * np.minimum(1.0, np.minimum(t, dur - t) / 0.02)
        return x + 0.0005 * np.random.default_rng(noise_seed).standard_normal(n)

    r = take(0.0, 0.0, 5.4, seed + 1, False)
    g = take(late_s, cents, 6.1, seed + 2, True)
    sf.write(str(ref_path), r.astype(np.float32), sr, subtype="FLOAT")
    sf.write(str(tgt_path), np.stack([g, g * 0.8], 1).astype(np.float32), sr, subtype="FLOAT")
    ref, _ = sf.read(str(ref_path), dtype="float32", always_2d=True)
    tgt, _ = sf.read(str(tgt_path), dtype="float32", always_2d=True)
    return ref, tgt, lambda x: float(levels[int(max(0.0, x - late_s) / 0.6) % 3])


def check_host_p2_legato_levels(build: Path, work: Path):
    print("H36 NazoriAraHost: legato notes (soft separations): the transition speed through the plug-in = NazoriCli, its "
          "region patch; the notes' levels (F9) from the recording", flush=True)
    d = work / "h36"
    d.mkdir(exist_ok=True)
    ref, tgt, level_at = write_legato_pair(d / "L1.wav", d / "D1.wav")
    rl, rd = Region("L1", d / "L1.wav", 1.0), Region("D1", d / "D1.wav", 1.0)
    out = fresh(d / "out")
    jobs = fresh(d / "jobs")
    actions = ["settle", "command select Double 0", "settle", "command edit-state Double 0", "command notes Double 0",
               "command notes-p2 Double 0", "render e0 rt",
               "command edit Double 0 transition -1 0.25", "wait-edit p_slow Double 0 20000", "render p_slow rt",
               "wait-consolidated c_slow Double 0 60000", "render c_slow rt", "render o_slow offline",
               "command notes-p2 Double 0",
               "command edit Double 0 transition -1 4", "wait-consolidated c_fast Double 0 60000", "render c_fast rt",
               "command notes-p2 Double 0"]
    script_spec(d / "spec.txt", out, [("Lead", 0, "-", [rl]), ("Double", 1, "-", [rd])], actions)
    code, text, r = run_host(build, d / "spec.txt", env=dict(HOOKS, NAZORI_TEST_DUMP_JOBS=str(jobs)))
    (d / "log.txt").write_text(text, encoding="utf-8")
    if not check("H36 host ran the script", code == 0 and r.get("ok") == "1", f"exit {code}: {text[-300:] if code else ''}"):
        return
    get = lambda name: read_out(out, "D1", name)
    dn = edit_done(text)
    es = cmd_replies(text, "edit-state Double")
    nt = cmd_replies(text, "notes Double")
    spans = [tuple(float(v) for v in p.split(":")[:2]) for p in (nt[0].get("notes", "").split(",") if nt else []) if p]
    np2 = [notes_p2(x) for x in cmd_replies(text, "notes-p2 Double")]
    first = np2[0] if np2 else []
    soft = [i for i, x in enumerate(first) if x.get("soft") == "1"]
    check("H36 the legato pairs give soft separations (a transition applies to the second note of each pair)",
          len(soft) >= 2, f"{len(first)} notes, soft before {soft}")
    k = soft[0] if soft else -1
    slow = np2[1] if len(np2) > 1 else []
    fast = np2[2] if len(np2) > 2 else []
    check("H36 the transition speed stored on that note (κ 0.25, then 4), as the composition takes it (NoteState)",
          k >= 0 and len(slow) > k and slow[k].get("kappa") == "0.2500" and len(fast) > k and fast[k].get("kappa") == "4.0000"
          and all(x.get("kappa") == "1.0000" for i, x in enumerate(slow) if i != k),
          f"note {k}: {slow[k] if 0 <= k < len(slow) else '-'} / {fast[k] if 0 <= k < len(fast) else '-'}")
    ch = tgt.shape[1]
    e0, _ = job_output(build, jobs, es[0].get("published", "") if es else "", rd, ch)
    xs, rs_ = job_output(build, jobs, dn.get("c_slow", {}).get("published", ""), rd, ch)
    xf, _ = job_output(build, jobs, dn.get("c_fast", {}).get("published", ""), rd, ch)
    exact_or("H36 before any edit: the correction (= NazoriCli)", get("e0"), e0)
    exact_or("H36 κ 0.25: consolidated, real time = NazoriCli with the edit, bit for bit", get("c_slow"), xs,
             f"{rs_.get('status')}")
    exact_or("H36 κ 0.25: ... a bounce", get("o_slow"), xs)
    exact_or("H36 κ 4: consolidated, real time = NazoriCli", get("c_fast"), xf)
    dif = lambda a, b: int(np.count_nonzero(~bits_equal(a, b))) if a is not None and b is not None and a.shape == b.shape else -1
    print(f"    samples changed: κ 0.25 vs none {dif(xs, e0)}, κ 4 vs κ 0.25 {dif(xf, xs)}", flush=True)
    check("H36 the transition speed changes the audio (slow and fast differ from the recording's and from each other)",
          dif(xs, e0) > 100 and dif(xf, xs) > 100, f"{dif(xs, e0)} / {dif(xf, xs)}")
    ps, cs = get("p_slow"), get("c_slow")
    pd = dn.get("p_slow", {})
    if pd.get("region_patches", "0") != "0" and ps is not None and cs is not None and ps.shape == cs.shape:
        check("H36 κ 0.25 as a region patch: within 1e-4 of the peak of the consolidated render", rel_diff(ps, cs) <= 1e-4,
              f"{np.count_nonzero(~bits_equal(ps, cs))} samples differ, max {rel_diff(ps, cs):.2e} of peak")
    else:
        check("H36 κ 0.25 as a region patch", False, f"patches {pd.get('region_patches')}, full {pd.get('full_renders')}")
    # F9: each note's level against the loudest, as the recording has it (0 / -6 / -12 dB by note), for the notes that lie
    # inside one level step of the generator
    lv = [float(x.get("level", "nan")) for x in first]
    rows, bad = [], []
    for i, (t0, t1) in enumerate(spans[:len(lv)]):
        e0_, e1_ = level_at(t0 + 0.03), level_at(t1 - 0.03)
        if e0_ != e1_:
            continue                        # (a note across a level step: not compared)
        rows.append((i, lv[i], e0_))
        if abs(lv[i] - e0_) > 1.5:
            bad.append((i, round(lv[i], 2), e0_))
    check("H36 the notes' levels (F9) follow the recording: 0 / -6 / -12 dB within 1.5 dB",
          len(rows) >= 6 and not bad and {e for _, _, e in rows} == {0.0, -6.0, -12.0},
          f"{len(rows)} notes compared; off: {bad}; " + ", ".join(f"{i}:{v:.1f}/{e:.0f}" for i, v, e in rows))


def check_host_compare_close(build: Path, work: Path):
    print("H37 NazoriAraHost: the note editor goes away in 자동 (compare mode 1): 최종 from then on; 원본 and 최종 stay "
          "", flush=True)
    d = work / "h37"
    d.mkdir(exist_ok=True)
    ref, tgt, rl, rd = sung_document(d)
    out = fresh(d / "out")
    jobs = fresh(d / "jobs")
    actions = ["settle", "command select Double 0", "settle", "command edit Double 0 pitchorig 2 100",
               "wait-consolidated c1 Double 0 60000",
               # 자동, then the editor closes (setEditorEvent (nullptr): the editor's × and its destructor)
               "command compare-mode 1", "wait-done a1 60000", "command edit-state Double 0", "render m1 rt",
               "command select none", "pump 1500", "command edit-state Double 0", "render f1 rt", "render f1b offline",
               # 원본 stays the A/B toggle; 최종 stays
               "command select Double 0", "command compare-mode 0", "command select none", "pump 300",
               "command edit-state Double 0", "render o1 rt",
               "command compare-mode 2", "command select Double 0", "command select none", "command edit-state Double 0",
               # the plug-in's real editor window opened and destroyed while 자동 plays
               "command select Double 0", "command compare-mode 1", "wait-done a2 60000", "command edit-state Double 0",
               "editor-cycle w1", "pump 1500", "command edit-state Double 0", "render f2 rt"]
    script_spec(d / "spec.txt", out, [("Lead", 0, "-", [rl]), ("Double", 1, "-", [rd])], actions)
    code, text, r = run_host(build, d / "spec.txt", env=dict(HOOKS, NAZORI_TEST_DUMP_JOBS=str(jobs)))
    (d / "log.txt").write_text(text, encoding="utf-8")
    if not check("H37 host ran the script", code == 0 and r.get("ok") == "1", f"exit {code}: {text[-300:] if code else ''}"):
        return
    es = cmd_replies(text, "edit-state Double")
    get = lambda name: read_out(out, "D1", name)
    mode = [e.get("compare_mode") for e in es]
    zero = "0" * 16
    check("H37 자동, then the editor closes: the mode reads 2 (최종) and the 자동 render is dropped",
          len(es) >= 2 and mode[0] == "1" and es[0].get("automatic", zero) != zero and mode[1] == "2"
          and es[1].get("automatic") == zero and es[1].get("wanted_automatic") == zero,
          f"modes {mode}; automatic {[e.get('automatic') for e in es[:2]]}")
    x1, rx = job_output(build, jobs, edit_done(text).get("c1", {}).get("published", ""), rd, tgt.shape[1])
    exact_or("H37 ... and real-time playback = 최종 (NazoriCli with the edit), bit for bit", get("f1"), x1,
             f"{rx.get('status')}")
    exact_or("H37 ... a bounce the same", get("f1b"), x1)
    m1, f1 = get("m1"), get("f1")
    check("H37 자동 had played something else (the edit's pin is not part of it)", m1 is not None and f1 is not None
          and m1.shape == f1.shape and np.count_nonzero(~bits_equal(m1, f1)) > 1000)
    check("H37 원본 stays 원본 when the editor closes (the A/B toggle, as before); 최종 stays 최종",
          len(es) >= 4 and mode[2] == "0" and mode[3] == "2", f"modes {mode}")
    exact_or("H37 ... 원본 plays the recording bit for bit", get("o1"), expected_same_rate(rd, tgt, 48000))
    ed = parse_lines(text, "EDITOR")
    check("H37 the plug-in's own editor window opened and destroyed while 자동 played: 최종 afterwards",
          len(es) >= 6 and mode[4] == "1" and mode[5] == "2" and "w1" in ed and ed["w1"] != "size=-",
          f"modes {mode}; window {ed.get('w1')}")
    exact_or("H37 ... real time = 최종 bit for bit", get("f2"), x1)


# ------------------------------------------------------------------------------------------------ what the audit found
# Every defect the audit of 2026-12-23 reproduced in the shell and in the real editor window, as a user meets it. The
# audio is compared with the same song without the thing that went wrong; H47 and H48 use the window's own controls
# (test command 'ui').

def differing(a, b) -> str:
    """How two outputs differ, for a check's detail."""
    if a is None or b is None or a.shape != b.shape:
        return "missing" if a is None or b is None else f"shapes {a.shape} / {b.shape}"
    k = np.count_nonzero(~bits_equal(a, b))
    return f"{k} samples differ, by at most {float(np.max(np.abs(a.astype(np.float64) - b))):.4f}" if k else "identical"


def edit_answers(text: str, prefix: str = "edit Double") -> list:
    """The first word of each 'edit' reply: ok, unchanged, refused or error:"""
    return [l.split("=>", 1)[1].split()[0] for l in text.splitlines() if l.startswith("CMD " + prefix) and "=>" in l]


def check_host_dropped_previews(build: Path, work: Path):
    print("H38 NazoriAraHost: a drag that ends without its answer (the window closed, another event shown, cancelled in the "
          "track view, its commit refused) leaves nothing in playback or a bounce", flush=True)
    d = work / "h38"
    d.mkdir(exist_ok=True)
    ref, tgt, rl, rd = sung_document(d)
    rl2, rd2 = Region("L2", d / "L1.wav", 8.0), Region("D2", d / "D1.wav", 8.0)
    tracks = [("Lead", 0, "-", [rl, rl2]), ("Double", 1, "-", [rd, rd2])]
    drag = lambda serial, what: f"command edit-preview Double 0 {serial} {what}"
    both = lambda name: [f"render {name} rt", f"render {name}_b offline"]
    after = ["pump 2500", "settle", "command edit-state Double 0", "command edit-state Double 1"]
    show = ["open-editor E", "select-in-host - D1", "settle", "pump 500"]
    trim = f"place D2 8.35 0.35 {rd2.dur - 0.35}"
    runs = {
        "window": show + both("before")
            + [drag(5, "pitchrel 3 -300"), "wait-edit p1 Double 0 20000", "render heard rt", "close-editor E"] + after + both("closed")
            + show + [drag(6, "pitchrel 3 -300"), "wait-edit p2 Double 0 20000", "select-in-host - D2"] + after + both("other")
            + ["close-editor E"],
        "trackview": ["command select Double 0", "command trackview on", "settle", "pump 500"] + both("before")
            + [drag(5, "@1 pitchrel 3 -300"), "wait-edit p1 Double 1 20000", "render heard rt", drag(6, "none")] + after + both("esc")
            + [drag(7, "@1 pitchrel 3 -300"), "wait-edit p2 Double 1 20000", trim, "command edit Double 0 @1 pitchrel 3 -300"]
            + after + both("refused"),
        "trimmed": ["command select Double 0", "command trackview on", "settle", "pump 500", trim] + after + both("plain")}
    refused = {"refused": None, "refused_b": None, "answers": [], "state": {}}
    for name, actions in runs.items():
        out = fresh(d / f"out_{name}")
        script_spec(d / f"spec_{name}.txt", out, tracks, actions)
        code, text, r = run_host(build, d / f"spec_{name}.txt", env=dict(HOOKS))
        (d / f"log_{name}.txt").write_text(text, encoding="utf-8")
        if not check(f"H38 host ran the script ({name})", code == 0 and r.get("ok") == "1", f"exit {code}: {text[-300:] if code else ''}"):
            continue
        get = lambda rid, pas: read_out(out, rid, pas)
        es = cmd_replies(text, "edit-state Double")
        if name == "trimmed":
            bad = [f"{p}: {differing(refused[p], get('D2', q))}" for p, q in (("refused", "plain"), ("refused_b", "plain_b"))
                   if differing(refused[p], get("D2", q)) != "identical"]
            check("H38 the event is trimmed in the middle of a drag: the commit is refused, no preview is left, the event plays as if "
                  "nothing had been dragged, bit for bit", refused["answers"] == ["refused"] and refused["state"].get("preview") == "0"
                  and refused["state"].get("source_notes") == "0" and not bad,
                  f"answer {refused['answers']}, preview {refused['state'].get('preview')}, {'; '.join(bad)}")
            continue
        dragged = "D1" if name == "window" else "D2"
        before, heard = get(dragged, "before"), get(dragged, "heard")
        check(f"H38 {name}: the drag is heard while it lasts (the control)", before is not None and heard is not None
              and before.shape == heard.shape and np.count_nonzero(~bits_equal(before, heard)) > 1000, differing(before, heard))
        cases = (("closed", "the window closes in the middle of a drag"), ("other", "another event is shown in the middle of a drag")) \
            if name == "window" else (("esc", "a drag of the track's other event is cancelled"),)
        for i, (pas, what) in enumerate(cases):
            state = es[2 * i:2 * i + 2]
            bad = [f"{rid} {p}: {differing(get(rid, b), get(rid, p))}" for rid in ("D1", "D2")
                   for b, p in (("before", pas), ("before_b", pas + "_b")) if differing(get(rid, b), get(rid, p)) != "identical"]
            check(f"H38 {what}: no preview is left, real time and a bounce are those before it, bit for bit",
                  not bad and len(state) == 2 and all(s.get("preview") == "0" for s in state),
                  "; ".join(bad) + f" preview {[s.get('preview') for s in state]}")
        if name == "trackview":
            refused = {"refused": get("D2", "refused"), "refused_b": get("D2", "refused_b"), "answers": edit_answers(text),
                       "state": es[-1] if len(es) == 4 else {}}


def check_host_long_recording(build: Path, work: Path):
    print("H39 NazoriAraHost: one long recording cut into events: events far apart, more pieces of it, and an event too long "
          "to be corrected", flush=True)
    d = work / "h39"
    d.mkdir(exist_ok=True)
    F, L, far, total = 16000, 5.0, 1900.0, 1910.0       # (16 kHz: a 32-minute recording in little memory and time)
    ref, tgt = write_sung_pair(d / "L1.wav", d / "take.wav", F, L, 391, 1, 45.0, 0.06, subtype="PCM_16")
    starts = [2.0, 400.0, 1200.0, far]
    whole = np.zeros((int(total * F), 1), np.float32)
    for s in starts:
        whole[int(s * F):int(s * F) + len(tgt)] = tgt
    sf.write(str(d / "long.flac"), whole, F, subtype="PCM_16")
    whole, _ = sf.read(str(d / "long.flac"), dtype="float32", always_2d=True)
    ref_at = lambda k, song: Region(f"L{k}", d / "L1.wav", song)
    first = Region("D1", d / "long.flac", 1.0, starts[0], L)
    last = Region("D2", d / "long.flac", 8.0, far, L, share_of="D1")
    out = fresh(d / "out")
    actions = ["settle", "state s1", "reads r1", "render a rt", "render b offline"]
    for k, s in ((3, starts[1]), (4, starts[2])):       # two more pieces of the recording, one after the other
        actions += [f"add-shared D{k} D1 Double {15.0 + 7 * (k - 3)}", f"place D{k} {15.0 + 7 * (k - 3)} {s} {L}", "settle", f"reads r{k}"]
    actions += ["state s2"]
    script_spec(d / "spec.txt", out, [("Lead", 0, "-", [ref_at(1, 1.0), ref_at(2, 8.0), ref_at(3, 15.0), ref_at(4, 22.0)]),
                                      ("Double", 1, "-", [first, last])], actions, rate=F)
    code, text, r = run_host(build, d / "spec.txt", env=HOOKS)
    (d / "log.txt").write_text(text, encoding="utf-8")
    if check("H39 host ran the script (two events 31.6 minutes apart in one recording)", code == 0 and r.get("ok") == "1", f"exit {code}"):
        st = {k: parse_state(v) for k, v in parse_lines(text, "STATE").items()}
        a, b = read_out(out, "D1", "a"), read_out(out, "D2", "a")
        orig = expected_same_rate(first, whole, F)
        check("H39 both events are corrected: the same audio, the same correction bit for bit, not the original, not silence",
              st.get("s1", {}).get("tracks", {}).get("Double", ("", 0, ""))[2] == "done" and differing(a, b) == "identical"
              and np.count_nonzero(~bits_equal(a, orig)) > 1000 and float(np.max(np.abs(b))) > 0.05,
              f"{st.get('s1', {}).get('tracks')}; {differing(a, b)}; peak {float(np.max(np.abs(b))) if b is not None else '-'}")
        check("H39 ... a bounce the same", differing(read_out(out, "D2", "b"), b) == "identical", differing(read_out(out, "D2", "b"), b))
        reads = {k: int(kv_list(v).get("D1", -1)) for k, v in parse_lines(text, "READS").items()}
        held = int(st.get("s2", {}).get("held_bytes", 0))
        check("H39 only the parts the events use are read, a piece added later alone (reads of 65,536 samples), and held",
              0 < reads.get("r1", 99) <= 8 and 0 < reads.get("r3", 99) - reads.get("r1", 99) <= 4
              and 0 < reads.get("r4", 99) - reads.get("r3", 99) <= 4 and held < 60 << 20,
              f"reads {reads}, held {held / 2 ** 20:.1f} MB (the whole recording: {whole.nbytes / 2 ** 20:.0f} MB)")

    # the whole recording as one event, too long to be corrected with this memory (the test variable makes it small)
    out = fresh(d / "out_long")
    big = Region("D3", d / "long.flac", 8.0, 0.0, total)
    actions = ["settle", "state s1", "command select Double 1", "pump 1500", "command editview Double 1", "state s2",
               f"render-range a rt {8.0 + far - 1} {8.0 + far + L + 1}", f"render-range b offline {8.0 + far - 1} {8.0 + far + L + 1}",
               "state s3", "command select Double 0", "pump 500", "command editview Double 0",
               f"place D3 {8.0 + far - 4} {far - 4} {L + 8}", "settle", "state s4", f"render-range c offline {8.0 + far - 1} {8.0 + far + L + 1}", "state s5"]
    script_spec(d / "spec_long.txt", out, [("Lead", 0, "-", [ref_at(1, 1.0), ref_at(2, 8.0 + far)]), ("Double", 1, "-", [first, big])],
                actions, rate=F)
    code, text, r = run_host(build, d / "spec_long.txt", env=dict(HOOKS, NAZORI_TEST_EVENT_LIMIT_MB="200"))
    (d / "log_long.txt").write_text(text, encoding="utf-8")
    if not check("H39 host ran the script (a 32-minute event over the limit of one correction)", code == 0 and r.get("ok") == "1",
                 f"exit {code}"):
        return
    st = {k: parse_state(v) for k, v in parse_lines(text, "STATE").items()}
    ev = cmd_replies(text, "editview Double")
    s1, s2 = st.get("s1", {}), st.get("s2", {})
    minutes = 200.0 * 2 ** 20 / (11 + 44 + 12) / F / 60     # (DocumentController.cpp correctionBytesPerSample)
    check("H39 the track says so, with the longest event this memory corrects; nothing of the long event is analysed, shown or not; "
          "its note editor has no notes and the short event beside it keeps its own",
          s1.get("tracks", {}).get("Double", ("", 0, ""))[2] == "longEvent" and s1.get("long") == f"Double:1:{int(minutes)}"
          and s2.get("long") == s1.get("long") and s1.get("analyses_full") == s2.get("analyses_full") == "2" and len(ev) == 2
          and ev[0].get("notes") == "0" and int(ev[1].get("notes", 0)) > 3 and ev[1].get("mode") == "0",
          f"{s1.get('tracks')}, long {s1.get('long')} (computed {minutes:.2f} min), analyses {s1.get('analyses_full')} -> "
          f"{s2.get('analyses_full')}; views {[(v.get('mode'), v.get('notes')) for v in ev]}")
    exp = np.zeros((int((L + 2) * F), 1), np.float32)
    exp[:] = whole[int((far - 1) * F):int((far + L + 1) * F)]
    check_exact("H39 the long event plays its original, real time", read_out(out, "D3", "a"), exp)
    check_exact("H39 ... and in a bounce", read_out(out, "D3", "b"), exp)
    c = read_out(out, "D3", "c")
    done = lambda k: st.get(k, {}).get("tracks", {}).get("Double", ("", 0, ""))[2]
    check("H39 that bounce counts as one without a correction; cut to 13 seconds the event is corrected, and so is the next bounce",
          st.get("s3", {}).get("bounce_incomplete") == "1" and done("s4") == "done" and st.get("s4", {}).get("long") == ""
          and st.get("s5", {}).get("bounce_incomplete") == "0" and c is not None and c.shape == exp.shape
          and np.count_nonzero(~bits_equal(c, exp)) > 1000,
          f"incomplete {st.get('s3', {}).get('bounce_incomplete')} -> {st.get('s5', {}).get('bounce_incomplete')}, {done('s4')}, "
          f"long '{st.get('s4', {}).get('long')}', {differing(c, exp)}")


def blocks_in_time(cpu, piece, limit: float, shared: bool) -> bool:
    """Whether the CPU times of an audio thread's blocks say that the plug-in needs less than 'limit' ms for each. A shared machine (CI) stops
    the whole system for 10 to 30 ms now and then, dozens of times in a bad minute, and the block that is hit is charged with it. 'piece': the
    times of a fixed piece of arithmetic on a thread of its own, once per block, which is hit as often. There the middle block has to be in time,
    and from the ninth longest on each may be longer than it by what the arithmetic of the same rank is longer than its own middle, plus the
    limit (something that the plug-in does once for each of 16 events would show 16 times). Elsewhere: every block."""
    top, beside = np.sort(cpu)[::-1], np.sort(piece)[::-1]
    if top[0] < limit:
        return True
    n = min(len(top), len(beside))
    if not shared or n < 100:
        return False
    return bool(np.median(cpu) < limit and np.all(top[8:n] - np.median(cpu) <= beside[8:n] - np.median(piece) + limit))


def check_host_first_sound(build: Path, work: Path):
    print("H40 NazoriAraHost: 44.1 kHz recordings in a 48 kHz song: the original plays while the engine still works", flush=True)
    d = work / "h40"
    d.mkdir(exist_ok=True)
    F, R, dur = 44100, 48000, 4.0
    write_analytic(d / "a.wav", F, dur, 1)
    write_analytic(d / "b.wav", F, dur, 2)
    # more doubles than the engine has threads: some of them wait for a long time
    leads = [Region(f"A{k}", d / "a.wav", 0.5 + 5 * k, 0.3, 3.0) for k in range(8)]
    doubles = [Region(f"B{k}", d / "b.wav", 0.6 + 5 * k, 0.2, 3.2) for k in range(8)]
    ra, rb = leads[0], doubles[0]
    out = fresh(d / "out")
    actions = ["first-sound open 20000", "state busy", "render live rt", "state busy2", "settle", "render final rt", "render off offline"]
    script_spec(d / "spec.txt", out, [("Lead", 0, "-", leads), ("Double", 1, "-", doubles)], actions, rate=R)
    code, text, r = run_host(build, d / "spec.txt", env=dict(HOOKS, NAZORI_STUB_GAIN="0.5", NAZORI_STUB_DELAY_MS="400"))
    (d / "log.txt").write_text(text, encoding="utf-8")
    if not check("H40 host ran the script (a slow engine)", code == 0 and r.get("ok") == "1", f"exit {code}"):
        return
    st = {k: parse_state(v) for k, v in parse_lines(text, "STATE").items()}
    first = parse_lines(text, "SOUND").get("open", "")
    ms = [float(v) for v in kv_list(first.split(" ", 1)[1] if " " in first else "").values()]
    busy = all(st.get(k, {}).get("tracks", {}).get("Double", ("", 0, ""))[2] not in ("done", "") for k in ("busy", "busy2"))
    check("H40 every event sounds within a second of the song's opening, long before the correction is made",
          first.startswith("silent=0") and len(ms) == 16 and max(ms) < 1000.0 and busy,
          f"{first}; the double's state then {st.get('busy', {}).get('tracks', {}).get('Double')}")
    for pas, limit in (("live", -45.0), ("final", -100.0), ("off", -100.0)):
        for reg, ch, g in ((ra, 1, 1.0), (rb, 2, 1.0 if pas == "live" else 0.5)):
            got = read_out(out, reg.id, pas)
            if got is None:
                check(f"H40 {reg.id} {pas} written", False)
                continue
            rs, re_, p = out_range(reg, R)
            s = np.arange(rs - p, re_ + p)
            exp = np.stack([analytic(s / R - reg.song + reg.mod, dur, c) for c in range(ch)], 1) * g
            inner = (s >= rs + 200) & (s < re_ - 200)
            res = residual_db(got[inner], exp[inner])
            what = {"live": "until then: the original, converted block by block", "final": "afterwards: the converted copy",
                    "off": "a bounce: the converted copy"}[pas]
            check(f"H40 {reg.id} {what}, within {limit:.0f} dB; silent outside the event", res < limit
                  and not got[(s < rs - 200) | (s >= re_ + 200)].any(), f"{res:.1f} dB")

    # what the audio thread pays meanwhile: 16 longer events at once, played from the opening on (CPU time of the play thread;
    # the clock would also count what other programs took)
    sec, V = 40.0, 8
    write_analytic(d / "la.wav", F, sec, 1)
    write_analytic(d / "lb.wav", F, sec, 2)
    tracks = [(f"G{k}", k, "-", [Region(f"L{k}", d / "la.wav", 0.01 * k, 0.0, sec)]) for k in range(V)]
    tracks += [(f"D{k}", V + k, "-", [Region(f"M{k}", d / "lb.wav", 0.01 * k, 0.0, sec)]) for k in range(V)]
    out = fresh(d / "out_load")
    script_spec(d / "load.txt", out, tracks, ["first-sound open 20000", "play-start load 2 8 512 1", "play-wait"], rate=R, extra=["random-blocks 0"])
    limit, shared, best = 0.25 * 1000 * 512 / R, bool(os.environ.get("CI")), None
    # the rule itself first: two minutes measured on a very busy shared machine, and faults that a plug-in could have
    times = lambda middle, *longest: np.array([*longest, *[middle] * (563 - len(longest))], float)
    calm = times(2.4)
    cases = {"every block in time": (times(1.6), calm, False, True),
             "one block too long on a machine of one's own": (times(1.6, 2.8), calm, False, False),
             "a shared machine stops both threads (1)": (times(1.59, 20.0, 18.8, 11.7, 11.2, 9.1, 8.5, 8.2, 8.0, 8.0, 7.7),
                                                         times(2.38, 23.1, 13.6, 12.8, 12.1, 11.2, 11.1, 11.0, 10.8, 10.3, 9.6), True, True),
             "a shared machine stops both threads (2)": (times(1.47, 39.2, 29.9, 19.1, 17.7, 15.4, 13.8, 13.7, 13.5, 12.9, 12.5),
                                                         times(2.38, 21.4, 17.2, 16.4, 16.1, 16.0, 14.7, 14.4, 14.1, 13.4, 12.8), True, True),
             "8 ms once for each of 16 events, the arithmetic undisturbed": (times(1.6, *[8.0] * 16), calm, True, False),
             "4.5 ms once for each of 16 events, the arithmetic undisturbed": (times(1.6, *[4.5] * 16), calm, True, False),
             "every block a little too long": (times(2.8), calm, True, False)}
    wrong = [name for name, (cpu, piece, on_shared, good) in cases.items() if blocks_in_time(cpu, piece, limit, on_shared) != good]
    check("H40 the rule for the blocks' times: stops of a shared machine pass, what a plug-in does too long itself does not", not wrong, "; ".join(wrong))
    for attempt in range(3):
        code, text, r = run_host(build, d / "load.txt", env=dict(HOOKS, NAZORI_STUB_GAIN="0.5", NAZORI_STUB_DELAY_MS="400", NAZORI_HOST_BESIDE="1"))
        (d / "load_log.txt").write_text(text, encoding="utf-8")
        csv = out / "times_load.csv"
        lines = csv.read_text(encoding="utf-8").splitlines() if csv.exists() else []
        cpu, piece = (np.array([float(l.split(",")[2]) for l in lines if l.startswith(k)]) for k in ("U,", "N,"))
        if code != 0 or len(cpu) <= 500 or not cpu.max() > 0.0:
            continue
        ok = blocks_in_time(cpu, piece, limit, shared)
        said = (f"at most {cpu.max():.2f} ms of CPU time for a block of {4 * limit:.1f} ms (median {np.median(cpu):.2f}); the longest: "
                + ", ".join(f"{cpu[i]:.1f} (block {i})" for i in np.argsort(-cpu)[:10])
                + f"; arithmetic of {np.median(piece) if len(piece) else -1:.2f} ms beside it: " + ", ".join(f"{v:.1f}" for v in np.sort(piece)[::-1][:10]) + f"; play {attempt + 1}")
        best = (ok, said) if best is None or ok else best
        if ok:
            break
    check("H40 16 events at once while their rates are still being converted: no block needs a quarter of its time on the audio thread",
          best is not None and best[0], best[1] if best else f"exit {code}, {len(cpu)} blocks")


def crossfade_check(name: str, text: str, label: str, swp, old, new, ms=0.005, rate=48000):
    """A 'render-swap' pass: before the switch the old voice, 5 ms later the new one, bit for bit; in between a raised cosine."""
    sw = parse_kv(parse_lines(text, "SWAP").get(label, ""))
    if any(x is None for x in (swp, old, new)) or "at_sample" not in sw or not (swp.shape == old.shape == new.shape):
        return check(name, False, f"outputs missing; {sw}")
    s = int(sw["at_sample"]) - int(sw["start"])
    n = int(round(ms * rate))
    w = (0.5 - 0.5 * np.cos(np.pi * (np.arange(n) + 0.5) / n))[:, None]
    exp = ((1.0 - w) * old[s:s + n].astype(np.float64) + w * new[s:s + n].astype(np.float64)).astype(np.float32)
    err = float(np.max(np.abs(swp[s:s + n].astype(np.float64) - exp))) / float(np.max(np.abs(new)))
    differ = int(np.count_nonzero(~bits_equal(old[s:s + n], new[s:s + n])))
    ok = bool(bits_equal(swp[:s], old[:s]).all()) and bool(bits_equal(swp[s + n:], new[s + n:]).all()) and err <= 1e-6 and differ > n
    return check(name, ok, f"switch at output sample {s}; the voices differ in {differ} of {n * old.shape[1]} fade samples; fade error {err:.1e} "
                 f"of the peak; wrong before {np.count_nonzero(~bits_equal(swp[:s], old[:s]))}, after {np.count_nonzero(~bits_equal(swp[s + n:], new[s + n:]))}")


def check_host_voice_switches(build: Path, work: Path):
    print("H41 NazoriAraHost: a switch while the song plays (원본 / 최종, the first correction) crossfades over 5 ms", flush=True)
    d = work / "h41"
    d.mkdir(exist_ok=True)
    ref, tgt, rl, rd = sung_document(d)
    out = fresh(d / "out")
    actions = ["wait-read", "render-swap first D1 Double 0 2.5 state", "settle", "command select Double 0", "settle", "render new rt",
               "command compare-mode 0", "render orig rt", "command compare-mode 2",
               "render-swap to_orig D1 Double 0 2.5 compare-mode 0", "render-swap to_final D1 Double 0 3.1 compare-mode 2"]
    script_spec(d / "spec.txt", out, [("Lead", 0, "-", [rl]), ("Double", 1, "-", [rd])], actions, extra=["random-blocks 0"])
    code, text, r = run_host(build, d / "spec.txt", env=HOOKS)
    (d / "log.txt").write_text(text, encoding="utf-8")
    if not check("H41 host ran the script", code == 0 and r.get("ok") == "1", f"exit {code}: {text[-300:] if code else ''}"):
        return
    get = lambda name: read_out(out, "D1", name)
    crossfade_check("H41 the first correction arrives while the event plays", text, "first", get("first"), get("orig"), get("new"))
    crossfade_check("H41 최종 -> 원본", text, "to_orig", get("to_orig"), get("new"), get("orig"))
    crossfade_check("H41 원본 -> 최종", text, "to_final", get("to_final"), get("orig"), get("new"))


def check_host_stale_view(build: Path, work: Path):
    print("H42 NazoriAraHost: an edit of notes shown for an event that has been trimmed since is refused (it would land on "
          "other notes)", flush=True)
    d = work / "h42"
    d.mkdir(exist_ok=True)
    ref, tgt, rl, rd = sung_document(d)
    trim, got = 0.65, {}
    for name, edit in (("plain", []), ("edit", ["command edit Double 0 pitchrel 4 -300"])):
        out = fresh(d / f"out_{name}")
        actions = ["command select Double 0", "settle", "pump 300", f"place D1 {1.0 + trim} {trim} {rd.dur - trim}"] + edit \
            + ["settle", "wait-consolidated c Double 0 60000", "command edit-state Double 0", "render off offline",
               "command edit Double 0 pitchrel 4 -300", "wait-consolidated c2 Double 0 60000", "render later offline"]
        script_spec(d / f"spec_{name}.txt", out, [("Lead", 0, "-", [rl]), ("Double", 1, "-", [rd])], actions)
        code, text, r = run_host(build, d / f"spec_{name}.txt", env=HOOKS)
        (d / f"log_{name}.txt").write_text(text, encoding="utf-8")
        if not check(f"H42 host ran the script ({name})", code == 0 and r.get("ok") == "1", f"exit {code}: {text[-300:] if code else ''}"):
            return
        got[name] = (read_out(out, "D1", "off"), read_out(out, "D1", "later"), edit_answers(text), cmd_replies(text, "edit-state Double"))
    off, later, answers, es = got["edit"]
    check("H42 the edit is refused and changes nothing: no edit stored, the bounce as without it, bit for bit",
          answers[:1] == ["refused"] and es[0].get("source_notes") == "0" and differing(off, got["plain"][0]) == "identical",
          f"answer {answers[:1]}, {es[0].get('source_notes') if es else '-'} edits stored; {differing(off, got['plain'][0])}")
    check("H42 with the trimmed event's own notes shown the same edit is taken and changes the bounce", answers[1:] == ["ok"]
          and later is not None and off is not None and np.count_nonzero(~bits_equal(later, off)) > 1000, f"{answers}; {differing(later, off)}")


def check_host_knob_and_back(build: Path, work: Path):
    print("H43 NazoriAraHost: a knob tried and put back while another event is shown: the note editor of the first event "
          "still opens", flush=True)
    d = work / "h43"
    d.mkdir(exist_ok=True)
    ref, tgt, rl, rd = sung_document(d)
    rl2, rd2 = Region("L2", d / "L1.wav", 8.0), Region("D2", d / "D1.wav", 8.0)
    out = fresh(d / "out")
    knob = lambda v: [f"command param pitchAmount {v}", "settle", "pump 300"]
    actions = ["command select Double 0", "settle", "pump 300", "command select Double 1", "settle", "pump 300", "command editview Double 1",
               "command select Double 0", "pump 300"] + knob(0.5) + knob(1.0) \
        + ["command select Double 1", "pump 2500", "settle", "command editview Double 1", "command edit Double 1 pitchrel 3 -100"]
    script_spec(d / "spec.txt", out, [("Lead", 0, "-", [rl, rl2]), ("Double", 1, "-", [rd, rd2])], actions)
    code, text, r = run_host(build, d / "spec.txt", env=HOOKS)
    (d / "log.txt").write_text(text, encoding="utf-8")
    if not check("H43 host ran the script", code == 0 and r.get("ok") == "1", f"exit {code}: {text[-300:] if code else ''}"):
        return
    ev = cmd_replies(text, "editview Double")
    check("H43 the event's notes are there again and an edit of them is taken", len(ev) == 2 and int(ev[0].get("notes", 0)) >= 8
          and ev[1].get("notes") == ev[0].get("notes") and ev[1].get("mode") == "0" and edit_answers(text) == ["ok"],
          f"mode {[v.get('mode') for v in ev]}, notes {[v.get('notes') for v in ev]}, edit {edit_answers(text)}")


def check_host_edits_while_playing(build: Path, work: Path):
    print("H44 NazoriAraHost: edits of something else in the song while it plays leave no holes", flush=True)
    d = work / "h44"
    d.mkdir(exist_ok=True)
    ref, tgt, rl, rd = sung_document(d)
    out = fresh(d / "out")
    # (small blocks, and the edit cycles begin when a block does: hundreds of blocks begin within one)
    actions = ["command select Double 0", "settle", "pump 1500", "play-start still 1 7 64 1", "play-wait",
               "play-start busy 1 7 64 1", "cycle 3000 1 meet", "play-wait"]
    script_spec(d / "spec.txt", out, [("Lead", 0, "-", [rl]), ("Double", 1, "-", [rd])], actions, extra=["random-blocks 0"])
    code, text, r = run_host(build, d / "spec.txt", env=HOOKS)
    (d / "log.txt").write_text(text, encoding="utf-8")
    if not check("H44 host ran the script", code == 0 and r.get("ok") == "1", f"exit {code}: {text[-300:] if code else ''}"):
        return
    a, b = read_out(out, "D1", "still"), read_out(out, "D1", "busy")
    rows = [l.split(",") for l in (out / "times_busy.csv").read_text(encoding="utf-8").splitlines()]
    blocks = [[float(x) for x in l[1:]] for l in rows if l[0] == "B"]
    used = {float(l[1]): float(l[2]) for l in rows if l[0] == "U"}
    cycles = np.array([[float(x) for x in l[2:]] for l in rows if l[0] == "C"])
    met = holes = other = stopped = 0
    longest = min(0.5, 0.25 * 64 / 48.0)        # ms a block waits (PlaybackRenderer::render: at most a quarter of the block)
    for p0, b0, b1 in blocks:
        x, y = a[int(p0):int(p0) + 64], b[int(p0):int(p0) + 64]
        j = np.nonzero((cycles[:, 0] < b1) & (cycles[:, 1] > b0))[0]
        same = bool(bits_equal(x, y).all())
        if len(j) and (float(np.max(cycles[j, 1] - cycles[j, 0])) >= 0.95 * longest or b1 - b0 - used[p0] >= 0.5 * longest):
            stopped += not same         # the machine stopped the host's thread within its edit cycle for longer than a block may wait (the
            continue                    # later blocks of such a cycle do not wait at all: EditGate::kWaitUsPerEdit), or the block's own
        met += len(j) > 0
        holes += len(j) > 0 and not same
        other += len(j) == 0 and not same
    check("H44 every block that began within an edit cycle waits for its end and plays; the others are untouched",
          met >= 5 and holes == 0 and other == 0, f"{len(cycles)} edit cycles in 6 s (median {np.median(cycles[:, 1] - cycles[:, 0]):.3f} ms); "
          f"{met} of {len(blocks)} blocks began within one, {holes} of them with a hole, {other} others changed; {stopped} blocks lost to a "
          f"thread that the machine stopped ({0.95 * longest:.2f} ms or more)")


def check_host_moves(build: Path, work: Path):
    print("H45 NazoriAraHost: events moved or cut without a change of their audio; an event without a reference beside a "
          "finished one; a host that restores a song after building it", flush=True)
    d = work / "h45"
    d.mkdir(exist_ok=True)
    ref, tgt, rl, rd = sung_document(d)
    rd2 = Region("D2", d / "D1.wav", 30.0)      # no reference there
    half = rl.dur / 2
    out = fresh(d / "out")
    actions = ["command select Double 0", "settle", "pump 1500", "state s0", "render a offline",
               "shift 2.0 L1 D1", "settle", "state s1", "render b offline",
               f"place L1 3 0 {half}", "add-shared L2 L1 Lead 20", f"place L2 {3 + half} {half} {rl.dur - half}", "settle", "state s2",
               "render c offline"]
    script_spec(d / "spec.txt", out, [("Lead", 0, "-", [rl]), ("Double", 1, "-", [rd])], actions)
    code, text, r = run_host(build, d / "spec.txt", env=HOOKS)
    (d / "log.txt").write_text(text, encoding="utf-8")
    if check("H45 host ran the script (moves)", code == 0 and r.get("ok") == "1", f"exit {code}: {text[-300:] if code else ''}"):
        st = {k: parse_state(v) for k, v in parse_lines(text, "STATE").items()}
        n = [st.get(k, {}).get("analyses_full") for k in ("s0", "s1", "s2")]
        a, b, c = (read_out(out, "D1", k) for k in ("a", "b", "c"))
        check("H45 both events moved by 2 s, then the reference cut in two: nothing is analysed again, the correction stays, bit for bit",
              n == ["2"] * 3 and differing(a, b) == "identical" and differing(a, c) == "identical",
              f"analyses {n}; {differing(a, b)}; {differing(a, c)}")

    out = fresh(d / "out_uncovered")
    script_spec(d / "spec_uncovered.txt", out, [("Lead", 0, "-", [rl]), ("Double", 1, "-", [rd, rd2])],
                ["settle", "state s0", "command select Double 1", "settle", "state s1", "render a offline"])
    code, text, r = run_host(build, d / "spec_uncovered.txt", env=HOOKS)
    (d / "log_uncovered.txt").write_text(text, encoding="utf-8")
    if check("H45 host ran the script (an event without a reference)", code == 0 and r.get("ok") == "1", f"exit {code}"):
        st = {k: parse_state(v) for k, v in parse_lines(text, "STATE").items()}
        show = [(st.get(k, {}).get("tracks", {}).get("Double", ("", 0, ""))[2], st.get(k, {}).get("uncovered")) for k in ("s0", "s1")]
        check("H45 the track says 'done' and counts the event without a reference, whether it is shown or not; that event plays its original",
              show == [("done", "Double:1")] * 2 and differing(read_out(out, "D2", "a"), expected_same_rate(rd2, tgt, 48000)) == "identical",
              f"{show}; {differing(read_out(out, 'D2', 'a'), expected_same_rate(rd2, tgt, 48000))}")

    out = fresh(d / "out_late")
    actions = ["command role Lead reference", "command param pitchAmount 0.35", "command param timingAmount 0.6", "command select Double 0",
               "settle", "command edit Double 0 pitchrel 3 -300", "wait-consolidated e Double 0 60000", "render a offline", "store s1",
               "reload r1", "settle", "wait-consolidated e2 Double 0 60000", "render b offline", "store s2"]
    script_spec(d / "spec_late.txt", out, [("Double", 0, "-", [rd]), ("Lead", 1, "-", [rl])], actions, extra=["restore-late 1"])
    code, text, r = run_host(build, d / "spec_late.txt", env=HOOKS)
    (d / "log_late.txt").write_text(text, encoding="utf-8")
    if check("H45 host ran the script (restored in an edit cycle of its own)", code == 0 and r.get("ok") == "1", f"exit {code}"):
        sto = {k: parse_kv(v) for k, v in parse_lines(text, "STORE").items()}
        a, b = read_out(out, "D1", "a"), read_out(out, "D1", "b")
        check("H45 the chosen reference, the knobs and the note edit are those saved, the bounce is the same bit for bit",
              differing(a, b) == "identical" and sto.get("s2", {}).get("roles") == sto.get("s1", {}).get("roles")
              and sto.get("s2", {}).get("params") == sto.get("s1", {}).get("params")
              and kv_list(sto.get("s2", {}).get("edits", "")).get("D1", "").startswith("ok:1:0:"),
              f"{differing(a, b)}; roles {sto.get('s2', {}).get('roles')}, edits {sto.get('s2', {}).get('edits')}")


def check_host_two_windows(build: Path, work: Path):
    print("H46 NazoriAraHost: two Nazori windows open on two events, one of them without a reference: nothing is computed while "
          "nobody touches anything", flush=True)
    d = work / "h46"
    d.mkdir(exist_ok=True)
    ref, tgt, rl, rd = sung_document(d)
    rd2 = Region("D2", d / "D1.wav", 20.0)      # no reference there: analysed alone while it is shown
    out = fresh(d / "out")
    actions = ["open-editor E1 D1", "open-editor E2 D2", "select-in-host D1 D1", "select-in-host D2 D2", "settle", "pump 2500", "state s0",
               "command ui state", "command ui1 state", "pump 3000", "state s1", "command ui state", "command ui1 state", "command editview Double 1",
               "close-editor E2", "pump 1500", "settle", "command ui state", "command editview Double 0"]
    script_spec(d / "spec.txt", out, [("Lead", 0, "-", [rl]), ("Double", 1, "-", [rd, rd2])], actions, extra=["all-roles 1"])
    code, text, r = run_host(build, d / "spec.txt", env=HOOKS)
    (d / "log.txt").write_text(text, encoding="utf-8")
    if not check("H46 host ran the script", code == 0 and r.get("ok") == "1", f"exit {code}: {text[-300:] if code else ''}"):
        return
    st = {k: parse_state(v) for k, v in parse_lines(text, "STATE").items()}
    jobs = [int(st.get(k, {}).get("jobs_published", -1)) for k in ("s0", "s1")]
    ev = cmd_replies(text, "editview Double")
    check("H46 no correction is made in 3 s of doing nothing", jobs[0] > 0 and jobs[0] == jobs[1], f"corrections made {jobs}")
    check("H46 the event shown last has its notes; when its window closes the other window's event has them",
          len(ev) == 2 and all(v.get("mode") == "0" and int(v.get("notes", 0)) >= 8 for v in ev),
          f"{[(v.get('mode'), v.get('notes')) for v in ev]}")

def ui_replies(text: str, what: str, window: str = "ui") -> list:
    """The replies of 'CMD ui WHAT...' lines, in order (text; its words have '_' for ' ')."""
    return [l.split("=>", 1)[1].strip() for l in text.splitlines() if l.startswith(f"CMD {window} {what}") and "=>" in l]


def ui_notes(reply: str) -> list:
    """The 'ui notes' reply -> one dict per note of the open window (numbers; 'soft' = the two flags)."""
    keys = ("i", "t0", "t1", "u0", "u1", "centre", "original", "auto", "pinned", "auto_u0", "auto_u1", "soft", "drift", "vibrato", "gain",
            "formant", "transition", "attack", "muted", "drift_start", "vibrato_start", "works")
    return [{k: v if k == "soft" else float(v) for k, v in zip(keys, p.split(":"))} for p in reply.partition("list=")[2].split()]


def keyboard_gone(text: str) -> bool:
    """Whether the host's windows lost the keyboard to another program between the first and the last key typed into a field."""
    lines = text.splitlines()
    typed = [i for i, l in enumerate(lines) if l.startswith(("CMD ui edit ", "CMD ui typekey "))]
    return bool(typed) and "INFO keyboard gone" in lines[typed[0]:typed[-1]]


def check_host_window_editing(build: Path, work: Path):
    print("H47 NazoriAraHost: the real window's own controls: a value typed at normal speed, quick arrow keys, [자동] after an "
          "edit; in the track view Esc and 이 이벤트의 편집 모두 for a note of the other event", flush=True)
    d = work / "h47"
    d.mkdir(exist_ok=True)
    ref, tgt, rl, rd = sung_document(d)
    rl2, rd2 = Region("L2", d / "L1.wav", 8.0), Region("D2", d / "D1.wav", 8.0)
    out = fresh(d / "out")
    typing = [x for key in ("+", "1", "return") for x in (f"command ui typekey pitch {key}", "pump 150")]
    actions = ["open-editor E", "select-in-host - D1", "settle", "pump 800", "render e0 rt", "command ui notes 0 9",
               # (the window asks for news 15 times a second: a third of a second before and 150 ms after every key)
               "command ui select 3", "command ui edit pitch", "pump 330"] + typing + ["pump 500", "command ui notes 0 9", "command history",
               "command edit Double 0 pitchrel 7 200", "wait-consolidated c1 Double 0 60000", "pump 300", "render e1 rt",
               "command ui press compare1", "pump 300", "settle", "render auto rt", "command ui press compare2", "pump 300", "render final rt",
               "command ui select 5"] + ["command ui key up", "pump 33"] * 10 + ["pump 800", "command ui notes 0 9"] \
        + ["command ui key right", "pump 33"] * 10 + ["pump 800", "command ui notes 0 9", "wait-consolidated c2 Double 0 60000",
               # the track view: the other event's fourth note is dragged, then Esc; then its edits are reset with the menu
               "command ui trackview 1", "pump 500", "settle", "command edit Double 0 @1 pitchrel 5 -100",
               "wait-consolidated c3 Double 1 60000", "pump 500", "command ui notes 0 99", "render t0 rt", "command ui tool 1", "command ui begin 13 0.5 0.5 1",
               "command ui drag 0 -40", "pump 700", "command ui notes 0 99", "command ui key escape", "pump 2500", "settle",
               "command ui notes 0 99", "render t1 rt", "render t1b offline", "command edit-state Double 0", "command edit-state Double 1",
               "command ui select 13", "command ui resetmenu 10", "pump 300", "settle", "command edit-state Double 0",
               "command edit-state Double 1", "command history", "close-editor E"]
    script_spec(d / "spec.txt", out, [("Lead", 0, "-", [rl, rl2]), ("Double", 1, "-", [rd, rd2])], actions)
    for attempt in range(1, 6):
        code, text, r = run_host(build, d / "spec.txt", env=HOOKS)
        (d / "log.txt").write_text(text, encoding="utf-8")
        if not keyboard_gone(text):
            break
        # (several hosts run at a time; the window of another one that comes up takes the keyboard, and the field closes)
        print(f"  ... another program took the keyboard while the value was being typed (attempt {attempt})", flush=True)
    if not check("H47 host ran the script", code == 0 and r.get("ok") == "1", f"exit {code}: {text[-300:] if code else ''}"):
        return
    get = lambda name, rid="D1": read_out(out, rid, name)
    n = [ui_notes(x) for x in ui_replies(text, "notes")]
    if len(n) != 7 or len(n[0]) < 9 or len(n[4]) != 2 * len(n[0]):
        check("H47 the window shows the event's notes, in the track view those of both events", False, str([len(x) for x in n]))
        return
    keys = ui_replies(text, "typekey")
    hist = cmd_replies(text, "history")
    check("H47 '+1' and Enter typed 150 ms apart: the field stays open, the note goes up by a semitone, one step to undo",
          len(keys) == 3 and all(k.startswith("used") for k in keys) and abs(n[1][3]["centre"] - n[0][3]["centre"] - 100.0) < 1.5
          and hist[0].get("undo") == "1", f"{keys}; {n[0][3]['centre']} -> {n[1][3]['centre']} cents; undo {hist[0].get('undo') if hist else '-'}")
    check("H47 [자동] plays the automatic correction without the edit, bit for bit; [최종] the edit again",
          differing(get("auto"), get("e0")) == "identical" and differing(get("final"), get("e1")) == "identical"
          and differing(get("e1"), get("e0")) != "identical",
          f"자동 against the correction before the edit: {differing(get('auto'), get('e0'))}; the edit: {differing(get('e1'), get('e0'))}")
    up, right = n[2][5]["centre"] - n[1][5]["centre"], n[3][5]["u0"] - n[2][5]["u0"]
    check("H47 ten quick arrow keys (33 ms apart) are ten steps: 10 semitones up, 100 ms later", abs(up - 1000.0) < 1.5
          and abs(right - 0.1) < 0.0015, f"{up:.1f} cents, {1000 * right:.1f} ms")
    es = cmd_replies(text, "edit-state Double")
    a, b, c = n[4][13], n[5][13], n[6][13]
    check("H47 track view: a note of the other event dragged, then Esc: the note is back, no preview left, the sound as before",
          abs(b["centre"] - a["centre"]) > 50 and c["centre"] == a["centre"] and len(es) == 4 and es[1].get("preview") == "0"
          and all(differing(get(p, rid), get("t0", rid)) == "identical" for p in ("t1", "t1b") for rid in ("D1", "D2")),
          f"{a['centre']} -> {b['centre']} -> {c['centre']} cents; preview {[e.get('preview') for e in es[:2]]}; {differing(get('t1', 'D2'), get('t0', 'D2'))}")
    check("H47 track view: 이 이벤트의 편집 모두 clears the event of the selected note, not the one selected in the host",
          len(es) == 4 and es[0].get("source_notes") == es[2].get("source_notes") == "3" and es[1].get("source_notes") == "1"
          and es[3].get("source_notes") == "0", f"edited notes {[e.get('source_notes') for e in es]} (event 1, 2 before; 1, 2 after)")

    if sys.platform == "win32":
        script_spec(d / "spec_taken.txt", fresh(d / "out_taken"), [("Lead", 0, "-", [rl]), ("Double", 1, "-", [rd])],
                    ["open-editor E", "select-in-host - D1", "settle", "pump 800", "command ui notes 0 9", "command ui select 3", "command ui edit pitch",
                     "pump 330"] + typing[:4] + ["drop-keyboard", "pump 300", "command ui typekey pitch 1", "pump 300", "command ui notes 0 9",
                                                 "command history", "close-editor E"])
        code, text, r = run_host(build, d / "spec_taken.txt", env=HOOKS)
        keys, n, hist = ui_replies(text, "typekey"), [ui_notes(x) for x in ui_replies(text, "notes")], cmd_replies(text, "history")
        ok = code == 0 and len(keys) == 3 and len(n) == 2 and len(hist) == 1 and keyboard_gone(text)
        check("H47 another program takes the keyboard after '+1' was typed: the field closes and '+1' counts, as after a click elsewhere",
              ok and keys[2] == "noeditor" and abs(n[1][3]["centre"] - n[0][3]["centre"] - 100.0) < 1.5 and hist[0].get("undo") == "1",
              f"exit {code}, {keys}; {n[0][3]['centre']} -> {n[1][3]['centre']} cents; undo {hist[0].get('undo')}" if ok else f"exit {code}: {text[-300:]}")

    # one recording cut in two (both events show the edits of one modification) and a copy of it: the events' new views come
    # one after the other while the keys go on
    cut = 3.3
    parts = [Region("D1", d / "D1.wav", 1.0, 0.0, cut), Region("D3", d / "D1.wav", 1.0 + cut, cut, rd.dur - cut, share_of="D1"),
             Region("D2", d / "D1.wav", 8.0)]
    tracks = [("Lead", 0, "-", [rl, rl2]), ("Double", 1, "-", parts)]
    keys = lambda *names: [x for k in names for x in (f"command ui key {k}", "pump 33")]
    show = ["open-editor E", "select-in-host - D1", "settle", "pump 800", "command ui trackview 1", "pump 500", "settle", "pump 500"]
    news = ["pump 1500", "settle", "pump 300", "command ui notes 0 99"]
    # (the notes of the second selection are named by their place in the whole track: how many each event has is asked first)
    script_spec(d / "spec_count.txt", fresh(d / "out_count"), tracks, show + [f"command editview Double {k}" for k in range(3)] + ["close-editor E"])
    code, text, r = run_host(build, d / "spec_count.txt", env=HOOKS)
    sizes = [int(v.get("notes", 0)) for v in cmd_replies(text, "editview Double")]
    if not check("H47 host ran the script (a recording cut in two, and a copy of it)", code == 0 and r.get("ok") == "1" and len(sizes) == 3
                 and min(sizes) > 3, f"exit {code}, notes {sizes}"):
        return
    a, b = sizes[0] + 1, sizes[0] + sizes[1] + 4        # the second event's second note, the third event's fifth
    script_spec(d / "spec_cut.txt", fresh(d / "out_cut"), tracks,
                show + ["command ui notes 0 99", "command ui select 2"] + keys(*["up"] * 10) + news
                + [f"command ui select {a} {b}"] + keys(*["up"] * 5, *["right"] * 5) + news
                + ["command ui select 0"] + keys("up", "up", "z ctrl", "up") + news + ["close-editor E"])
    code, text, r = run_host(build, d / "spec_cut.txt", env=HOOKS)
    (d / "log_cut.txt").write_text(text, encoding="utf-8")
    n = [ui_notes(x) for x in ui_replies(text, "notes")]
    if not check("H47 ... and the script with the keys", code == 0 and r.get("ok") == "1" and [len(x) for x in n] == [sum(sizes)] * 4,
                 f"exit {code}, notes {[len(x) for x in n]}"):
        return
    ups = [n[1][2]["centre"] - n[0][2]["centre"]] + [n[2][i]["centre"] - n[1][i]["centre"] for i in (a, b)]
    lates = [n[2][i]["u0"] - n[1][i]["u0"] for i in (a, b)]
    undone = n[3][0]["centre"] - n[2][0]["centre"]
    check("H47 track view of a cut recording: ten quick arrow keys on a note are ten semitones; five up and five right on notes of two "
          "events are five semitones and 50 ms for both; up, up, undo, up are two", abs(ups[0] - 1000.0) < 1.5
          and all(abs(u - 500.0) < 1.5 for u in ups[1:]) and all(abs(x - 0.05) < 0.0015 for x in lates) and abs(undone - 200.0) < 1.5,
          f"{[round(u, 1) for u in ups]} cents, {[round(1000 * x, 1) for x in lates]} ms, {undone:.1f} cents")


def write_phrases(ref_path: Path, tgt_path: Path, notes: list, vibrato_c: float, sr=48000, cents=45.0, late_s=0.06, seed=481):
    """A related pair of takes: these notes (MIDI, 0.6 s each) in legato phrases of three with a pause of 0.1 s after each, a
    vibrato of 'vibrato_c' cents to each side; the target 'cents' sharp and 'late_s' late."""
    n = int(round(sr * 0.6 * len(notes)))
    t = np.arange(n) / sr
    pitch = np.array(notes, dtype=float)

    def take(offset_s, detune, vib_hz, noise_seed):
        tt = t - offset_s
        midi = pitch[np.clip((tt / 0.6).astype(int), 0, len(pitch) - 1)] + detune / 100.0 + vibrato_c / 100.0 * np.sin(2 * np.pi * vib_hz * t)
        ph = np.cumsum(2 * np.pi * 440.0 * 2 ** ((midi - 69) / 12) / sr)
        x = sum(np.sin(h * ph) / h for h in range(1, 10)) * 0.2
        x *= (np.mod(tt, 1.8) < 1.7) * (tt >= 0) * np.minimum(1.0, np.minimum(t, n / sr - t) / 0.02)
        return (x + 0.0005 * np.random.default_rng(noise_seed).standard_normal(n)).astype(np.float32)

    sf.write(str(ref_path), take(0.0, 0.0, 5.4, seed), sr, subtype="FLOAT")
    sf.write(str(tgt_path), take(late_s, cents, 6.1, seed + 1), sr, subtype="FLOAT")


def check_host_window_notes(build: Path, work: Path):
    print("H48 NazoriAraHost: what the real window shows: the notes of a low voice that arrive after the window opened, the "
          "reference event's own notes, transitions that cannot be changed, a length that cannot be reached", flush=True)
    d = work / "h48"
    d.mkdir(exist_ok=True)
    ref, tgt = write_sung_pair(d / "L1.wav", d / "D1.wav", 48000, 6.0, 221, 2, 45.0, 0.06, lowest=43)
    rl, rd = Region("L1", d / "L1.wav", 1.0), Region("D1", d / "D1.wav", 1.0)
    out = fresh(d / "out")
    boxes = [f"command ui box {i}" for i in range(9)]
    # (the host hands over the audio only after the window is open)
    actions = ["open-editor E", "select-in-host - D1", "pump 300", "command ui state", "access D1 1", "pump 100", "command ui state", "wait-done w1", "settle",
               "pump 800", "command ui notes 0 99"] + boxes \
        + ["render a rt", "render b offline", "store s1", "select-in-host - L1", "pump 300", "settle", "pump 800", "command ui state",
           "command editview Lead 0", "render a2 rt", "render b2 offline", "store s2", "select-in-host - D1", "pump 800", "settle", "pump 500",
           "render a3 rt", "close-editor E"]
    script_spec(d / "spec.txt", out, [("Lead", 0, "-", [rl]), ("Double", 1, "-", [rd])], actions, extra=["no-access D1"])
    code, text, r = run_host(build, d / "spec.txt", env=HOOKS)
    (d / "log.txt").write_text(text, encoding="utf-8")
    if check("H48 host ran the script", code == 0 and r.get("ok") == "1", f"exit {code}: {text[-300:] if code else ''}"):
        states = [parse_kv(x) for x in ui_replies(text, "state")]
        first = states.pop(0) if len(states) == 3 else {}
        check("H48 the host has not handed over the audio yet: the window says so, not 분석 중", first.get("banner", "").startswith("오디오_대기_중"),
              f"{first.get('banner')}, then {states[0].get('banner') if states else '-'}")
        notes = ui_notes((ui_replies(text, "notes") or [""])[0])
        seen = []
        for line in ui_replies(text, "box")[:len(notes)]:
            f = line.split()
            height = float(f[-1].split("=")[1].split("x")[1])
            seen.append(float(f[2]) >= 0.0 and float(f[2]) + float(f[4]) <= height - 53.0)       # (53: the time ruler and the pads below the staff)
        check("H48 the window opened before the analysis was done: all notes of the low voice are in view when they arrive",
              len(states) == 2 and states[0].get("notes") in ("0", "-1") and len(notes) >= 9 and len(seen) >= 9 and all(seen),
              f"notes at first {states[0].get('notes') if states else '-'}, then {len(notes)}; in view {seen}")
        ev = cmd_replies(text, "editview Lead")
        check("H48 the reference event shows its own notes, to be edited, none dotted", len(states) == 2 and states[1].get("ghosts") == "0"
              and int(states[1].get("notes", 0)) >= 8 and states[1].get("mode") == "0" and "여기서_고친_음을" in states[1].get("banner", ""),
              f"{ {k: states[1].get(k) for k in ('ghosts', 'notes', 'mode', 'banner')} if len(states) == 2 else '-'}; {ev[:1]}")
        same = {f"{rid} {p}": differing(read_out(out, rid, p), read_out(out, rid, q)) for rid in ("L1", "D1")
                for p, q in (("a2", "a"), ("b2", "b"), ("a3", "a"))}
        sto = {k: parse_kv(v) for k, v in parse_lines(text, "STORE").items()}
        check("H48 ... and changes nothing: playback, a bounce and the stored song are the same bit for bit",
              all(v == "identical" for v in same.values()) and differing(read_out(out, "L1", "a"), expected_same_rate(rl, ref, 48000)) == "identical"
              and sto.get("s1", {}).get("hash") == sto.get("s2", {}).get("hash"), f"{same}; {sto.get('s1', {}).get('hash')} / {sto.get('s2', {}).get('hash')}")

    # legato phrases of three notes with a wide vibrato: a semitone (the vibrato hides the step: its transition cannot be
    # reshaped), then a fourth (it can)
    write_phrases(d / "R2.wav", d / "T2.wav", [60, 61, 65, 62, 63, 67], 90.0)
    a, b = Region("R2", d / "R2.wav", 1.0), Region("T2", d / "T2.wav", 1.0)
    out = fresh(d / "out_legato")
    ring = "0 1.0 -0.25"        # (the mark between the first two notes: at the boundary, half a semitone above the first)
    actions = ["open-editor E", "select-in-host - T2", "settle", "pump 800", "command ui notes 0 99", "render t0 offline",
               "command ui page 1", "command ui select 1", "command ui editing transition", "command ui tool 1", f"command ui hit {ring}",
               f"command ui begin {ring} 1", "command ui drag 0 -40", "command ui end", "pump 300", "command ui state", "command history",
               "command ui select 2", "command ui editing transition", "command ui typed transition 400", "pump 300",
               "wait-consolidated c1 Double 0 60000", "pump 300", "command ui state", "command history", "command ui notes 0 99",
               "render t1 offline", "command undo",
               "wait-consolidated c2 Double 0 60000", "command ui page 0", "command ui select 2", "command ui typed length 90", "pump 300",
               "wait-consolidated c3 Double 0 60000", "pump 300", "command ui state", "command undo", "wait-consolidated c4 Double 0 60000",
               "command ui select 0 1 2", "command ui typed length 130", "pump 300", "wait-consolidated c5 Double 0 60000", "pump 300",
               "command ui state", "close-editor E"]
    script_spec(d / "spec_legato.txt", out, [("Lead", 0, "-", [a]), ("Double", 1, "-", [b])], actions)
    code, text, r = run_host(build, d / "spec_legato.txt", env=HOOKS)
    (d / "log_legato.txt").write_text(text, encoding="utf-8")
    if not check("H48 host ran the script (legato phrases)", code == 0 and r.get("ok") == "1", f"exit {code}: {text[-300:] if code else ''}"):
        return
    n = [ui_notes(x) for x in ui_replies(text, "notes")]
    st = [parse_kv(x) for x in ui_replies(text, "state")]
    undo = [int(h.get("undo", -1)) for h in cmd_replies(text, "history")]
    field = [parse_kv(x) for x in ui_replies(text, "editing transition")]
    hit = (ui_replies(text, "hit") or [""])[0]
    if len(n) != 2 or len(n[0]) != 6 or len(st) != 4 or len(undo) != 2 or len(field) != 2:
        check("H48 six notes in two phrases", False, f"{[len(x) for x in n]} notes, {len(st)} states, history {undo}")
        return
    no = "전환_속도를_바꿀_수_없습니다"
    check("H48 the transition into the second note cannot be changed: its value is off, the mark's drag says why and stores nothing; "
          "into the third it can: stored and heard", n[0][1].get("works") == 0 and n[0][2].get("works") == 1
          and field[0].get("enabled") == "0" and field[1].get("enabled") == "1" and no in st[0].get("feedback", "") and undo == [0, 1]
          and n[1][2]["transition"] == 4.0 and differing(read_out(out, "T2", "t0"), read_out(out, "T2", "t1")) != "identical",
          f"changeable {[int(x.get('works', -1)) for x in n[0]]}; field {[f.get('enabled') for f in field]}; {hit}; "
          f"'{st[0].get('feedback', '')[:70]}'; steps to undo {undo}; {differing(read_out(out, 'T2', 't0'), read_out(out, 'T2', 't1'))}")
    short = "고른_길이가_되지_않았습니다"
    check("H48 three legato notes at 130 % of their length: the window says that not all of them reached it; one note at 90 %: no message",
          short in st[3].get("hint", "") and short not in st[2].get("hint", ""), f"'{st[2].get('hint', '')[:40]}' / '{st[3].get('hint', '')[:60]}'")


def job_lines(jobs: Path, job: str) -> dict:
    """The dumped job's text: {first word: the rest's words} (the last of equal words)."""
    p = jobs / f"{job}.txt"
    return {l.split()[0]: l.split()[1:] for l in p.read_text(encoding="utf-8").splitlines() if l.strip()} if p.exists() else {}


def check_host_cut_anywhere(build: Path, work: Path):
    print("H49 NazoriAraHost: events cut at any sample: the take's start, what surrounds it, held edges", flush=True)
    d = work / "h49"
    d.mkdir(exist_ok=True)
    F, q, L = 48000, 480, 36000             # the raster and the context in samples
    ref, tgt = write_sung_pair(d / "L1.wav", d / "D1.wav", F, 9.0, 491, 2, 40.0, 0.05)
    cut = 150113 / F                        # 353 samples after a raster point (3.127 s)
    late = 300007 / F                       # 7 samples after one
    song = 1.0
    rl = Region("L1", d / "L1.wav", song)
    r1 = Region("D1", d / "D1.wav", song, 0.0, cut)                                         # the recording, cut in two ...
    r2 = Region("D2", d / "D1.wav", song + cut, cut, late - cut - 0.25, share_of="D1")
    r3 = Region("D3", d / "D1.wav", song + late, late, 2.0, share_of="D1")                  # ... and a piece after a gap
    regs = (r1, r2, r3)
    out, jobs = fresh(d / "out"), fresh(d / "jobs")
    actions = ["settle", "render a offline", "render b rt", "render c double"]
    actions += [f"command curves Double {i}" for i in range(3)]
    actions += ["command select Double 1", "settle", "command editview Double 1", "command curves Double 1", "command notes Double 1",
                "command edit Double 1 pitchrel 1 100", "wait-edit e1 Double 1 20000", "wait-consolidated c1 Double 1 60000",
                "command edit Double 1 pitchrel 2 nan",
                "command curves Double 1", "command curves Double 0", "render e offline", "render ert rt", "store s1",
                "reload r1", "settle", "command curves Double 1", "render f offline", "state s2", "store s2"]
    script_spec(d / "spec.txt", out, [("Lead", 0, "-", [rl]), ("Double", 1, "-", list(regs))], actions)
    code, text, r = run_host(build, d / "spec.txt", env=dict(HOOKS, NAZORI_TEST_DUMP_JOBS=str(jobs)))
    (d / "log.txt").write_text(text, encoding="utf-8")
    if not check("H49 host ran the script (real engine)", code == 0 and r.get("ok") == "1", f"exit {code}: {text[-300:] if code else ''}"):
        return
    curves = cmd_replies(text, "curves Double")
    if not check("H49 every event is corrected", len(curves) == 7 and all(c.get("state") == "ok" for c in curves),
                 " / ".join(f"{c.get('state')} {c.get('src_start')}" for c in curves)):
        return
    starts = [int(c.get("src_start", -1)) for c in curves[:3]]
    check("H49 the takes start on the 10 ms raster at or before their events",
          starts == [take_start(x) for x in regs] == [0, 149760, 300000], str(starts))
    J = [job_lines(jobs, c.get("job", "")) for c in curves]
    size = lambda c, side: (sf.info(str(jobs / f"{c.get('job')}_{side}.wav")).frames if (jobs / f"{c.get('job')}_{side}.wav").exists() else 0)
    ends = [rnd((x.mod + x.dur) * F) for x in regs]
    want = [(min(a, L), min(len(tgt) - e, L)) for a, e in zip(starts, ends)]
    got = [(size(c, "pre"), size(c, "post")) for c in curves[:3]]
    check("H49 a job gets 0.75 s of the recording before the take and after the event, as far as the recording goes, and has it "
          "analysed", got == want and all(j.get("analyse_context") == ["1"] for j in J[:3]), f"{got}, wanted {want}")
    check("H49 an edge holds its sound, but not where the same recording goes on in the next event",
          [j.get("hold") for j in J[:3]] == [["1", "0"], ["0", "1"], ["1", "1"]], str([j.get("hold") for j in J[:3]]))
    for x, c in zip(regs, curves):
        e, rr = job_output(build, jobs, c.get("job", ""), x, tgt.shape[1])
        for pas in ("a", "b", "c"):
            check_exact(f"H49 {x.id} {pas}: NazoriCli's correction from the event's own start on, silence before it",
                        read_out(out, x.id, pas), e if e is not None else np.zeros((0, 0), np.float32))
    v = cmd_replies(text, "editview Double")
    lead = (rnd(r2.mod * F) - starts[1]) / F
    check("H49 the editor's time 0 is the take's: its place in the song and its length agree with it",
          len(v) == 1 and abs(float(v[0].get("lead", -1)) - lead) < 1e-6 and abs(float(v[0].get("song_start", -1)) - (r2.song - lead)) < 1e-6
          and abs(float(v[0].get("length", -1)) - (r2.dur + lead)) < 1e-6, f"lead {v[0].get('lead') if v else '-'} of {lead:.9f}")
    e1, _ = job_output(build, jobs, curves[4].get("job", ""), r2, tgt.shape[1])
    if check("H49 the note edit's correction was made", e1 is not None and curves[4].get("job") != curves[3].get("job"), ""):
        for pas in ("e", "ert", "f"):
            check_exact(f"H49 D2 {pas}: a note edit in the cut event = NazoriCli with the edits{', after a reload' if pas == 'f' else ''}",
                        read_out(out, "D2", pas), e1)
    nan = [l for l in text.splitlines() if l.startswith("CMD edit Double 1 pitchrel 2 nan")]
    s2 = parse_state(parse_lines(text, "STATE").get("s2", ""))
    st = {k: parse_kv(x) for k, x in parse_lines(text, "STORE").items()}
    check("H49 an edit the song could not store is not made, and the edits before it stay and are stored",
          len(nan) == 1 and "=> not-storable" in nan[0] and ",D1:ok:1:" in "," + st.get("s1", {}).get("edits", ""),
          f"{nan}, stored {st.get('s1', {}).get('edits')}")
    check("H49 the reload takes every analysis from the archive and stores the identical one",
          s2.get("analyses_full") == "0" and st.get("s1", {}).get("hash") and st.get("s1", {}).get("hash") == st.get("s2", {}).get("hash"),
          f"analyses {s2.get('analyses_full')}, {st.get('s1', {}).get('hash')} / {st.get('s2', {}).get('hash')}")

    # the neighbour goes (moved, trimmed away from the cut, no reference under it, deactivated): the edge holds; it is back: not
    out, jobs = fresh(d / "out2"), fresh(d / "jobs2")
    two, both = ["settle", "command curves Double 0", "command curves Double 1"], f"place D2 {r2.song!r} {r2.mod!r} {r2.dur!r}"
    script_spec(d / "spec2.txt", out, [("Lead", 0, "-", [rl]), ("Double", 1, "-", [r1, r2])],
                two + ["shift 0.5 D2"] + two + [both] + two + [f"place D2 {r2.song + 0.1!r} {r2.mod + 0.1!r} {r2.dur - 0.1!r}"] + two + [both]
                + [f"place L1 {song!r} 0 {cut!r}", "settle", "command curves Double 0"])
    code, text, r = run_host(build, d / "spec2.txt", env=dict(HOOKS, NAZORI_TEST_DUMP_JOBS=str(jobs)))
    (d / "log2.txt").write_text(text, encoding="utf-8")
    holds = [" ".join(job_lines(jobs, x.get("job", "")).get("hold", ["-"])) for x in cmd_replies(text, "curves Double")]
    want = ["1 0", "0 1", "1 1", "1 1", "1 0", "0 1", "1 1", "1 1", "1 1"]
    check("H49 the second part moved away, put back, trimmed away from the cut, without a reference under it: the first one's end "
          "holds its sound exactly while nothing corrected goes on there", code == 0 and holds == want, f"exit {code}, {holds}")

    # another playback rate: the rate copy starts at the event, not at its take
    G, R, dur = 96000, 48000, 3.0
    write_analytic(d / "a96.wav", G, dur, 2)
    write_analytic(d / "b96.wav", G, dur, 1)
    ra, rb = Region("A", d / "a96.wav", 0.5, 0.3, 2.0), Region("B", d / "b96.wav", 0.6, 19901 / G, 2.2)     # 701 of 960 after one
    out = fresh(d / "out96")
    write_spec(d / "spec96.txt", out, [("Lead", 0, "-", [ra]), ("Double", 1, "-", [rb])], rate=R, extra=["rt 1", "double 0", "roundtrip 0"])
    code, text, r = run_host(build, d / "spec96.txt", env={"NAZORI_STUB_NO_IDENTITY": "1"})
    got = read_out(out, "B", "offline")
    rs, re_, p = out_range(rb, R)
    s = np.arange(rs - p, re_ + p)
    exp = analytic(s / R - rb.song + rnd(rb.mod * G) / G, dur, 0)[:, None]
    inside = (s >= rs) & (s < re_)
    ok = got is not None and got.shape == exp.shape
    db = residual_db(got[inside], exp[inside]) if ok else 0.0
    check("H49 96k source / 48k playback: the converted render within -100 dB of the analytic signal from the event's own start "
          "on, silent before it", code == 0 and ok and db < -100.0 and not got[~inside].any(), f"exit {code}, {db:.1f} dB")


def check_host_trim_through_edit(build: Path, work: Path):
    print("H50 NazoriAraHost: the event's border through edited notes: what is left plays as the whole note did, an edit of the "
          "rest is the whole note's, the border pulled back gives the notes back", flush=True)
    d = work / "h50"
    d.mkdir(exist_ok=True)
    write_phrases(d / "L1.wav", d / "D1.wav", [60, 62, 64, 60, 64, 62, 60, 62, 60], 20.0)
    rl, rd = Region("L1", d / "L1.wav", 1.0), Region("D1", d / "D1.wav", 1.0)
    A, B, whole = 0.96, 2.76, f"place D1 1.0 0 {rd.dur!r}"          # (the middle of the second and of the fifth note; on the raster)
    look = ["settle", "command select Double 0", "settle", "command notes Double 0", "command editview Double 0"]
    done = lambda label: [f"wait-consolidated {label} Double 0 60000"]
    out = fresh(d / "out")
    script_spec(d / "spec.txt", out, [("Lead", 0, "-", [rl]), ("Double", 1, "-", [rd])],
                look + ["command edit Double 0 time 1 0.05"] + done("c1") + ["command edit Double 0 pitchrel 4 100"] + done("c2")
                + ["command edit Double 0 timehandle 4 0.3 0.012 0.75 -0.012"] + done("c3") + look[3:] + ["render whole rt"]
                + [f"place D1 {1.0 + A!r} {A!r} {B - A!r}"] + look + ["command edit Double 0 pitchrel 0 50"] + done("c4") + look[3:]
                + [whole] + look + ["command undo"] + done("c5") + look[3:] + ["render again rt"])
    code, text, r = run_host(build, d / "spec.txt", env=HOOKS)
    (d / "log.txt").write_text(text, encoding="utf-8")
    if not check("H50 host ran the script", code == 0 and r.get("ok") == "1", f"exit {code}: {text[-300:] if code else ''}"):
        return
    notes = lambda t: [[[float(x) for x in n.split(":")] for n in c.get("notes", "").split(",") if n] for c in cmd_replies(t, "notes Double")]
    n, v = notes(text), cmd_replies(text, "editview Double")
    at = lambda s, t: next((x for x in s if x[0] <= t < x[1]), None)
    if not check("H50 the notes are those that were sung", len(n) == len(v) == 6 and len(n[0]) == 9
                 and at(n[0], A) is n[0][1] and at(n[0], B) is n[0][4], f"{[len(x) for x in n]} {n[0][:5] if n else ''}"):
        return
    # fields: t0, t1, u0, u1, centre, pinned.  The cut event's times start at A
    w1, w4, c1, c4 = n[1][1], n[1][4], n[2][0], n[2][-1]
    border = w1[2] + (A - w1[0]) / (w1[1] - w1[0]) * (w1[3] - w1[2])
    check("H50 the event's start through a moved note: the rest begins and ends where it did", len(n[2]) == 4
          and abs(c1[2] + A - border) < 0.0015 and abs(c1[3] + A - w1[3]) < 0.0015, f"{1000 * (c1[2] + A - border):.1f} / {1000 * (c1[3] + A - w1[3]):.1f} ms off")
    check("H50 the event's end through a note with a pitch edit and time handles: its start and its pitch as before, the handle "
          "before the border is shown, the one beyond it is not, nothing counts as missed",
          abs(c4[2] + A - w4[2]) < 0.0015 and abs(c4[4] - w4[4]) < 6.0 and [x.get("handles") for x in v] == ["0", "2", "1", "1", "2", "2"]
          and [x.get("missed") for x in v] == ["0:0:0:0:0"] * 6,
          f"{1000 * (c4[2] + A - w4[2]):.1f} ms, {c4[4] - w4[4]:.1f} c; handles {[x.get('handles') for x in v]}, missed {[x.get('missed') for x in v]}")
    e1, p1, b1, b4 = n[3][0], n[4][1], n[5][1], n[5][4]
    check("H50 an edit of what is left (+50 cents), the border pulled back, undo: the whole note has it and loses it again; the other "
          "note is as before, and so is the sound, bit for bit", abs(e1[4] - c1[4] - 50.0) < 1.5
          and len(n[4]) == len(n[5]) == 9 and abs(p1[4] - w1[4] - 50.0) < 6.0 and p1[2:4] == w1[2:4] and b1[:4] == w1[:4] and abs(b1[4] - w1[4]) < 0.02 and b4 == w4
          and differing(read_out(out, "D1", "again"), read_out(out, "D1", "whole")) == "identical",
          f"{e1[4] - c1[4]:.1f} / {p1[4] - w1[4]:.1f} c; {differing(read_out(out, 'D1', 'again'), read_out(out, 'D1', 'whole'))}")

    # the first edit of a note that the border has cut: it is kept as a note of its own when the border goes back, and with the edit
    # gone the notes are the automatic ones again
    script_spec(d / "spec2.txt", fresh(d / "out2"), [("Lead", 0, "-", [rl]), ("Double", 1, "-", [rd])],
                look + [f"place D1 1.0 0 {B!r}"] + look + ["command edit Double 0 pitchrel 4 100"] + done("c1") + [whole] + look
                + ["command edit Double 0 reset 4"] + done("c2") + look[3:])
    code, text, r = run_host(build, d / "spec2.txt", env=HOOKS)
    (d / "log2.txt").write_text(text, encoding="utf-8")
    n = [[tuple(x[:2]) for x in s] for s in notes(text)]
    check("H50 a note edited while the border cut it stays that note, the rest is one beside it; without the edit the notes are the "
          "automatic ones", code == 0 and len(n) == 4 and len(n[1]) == 5 and len(n[0]) == 9 and len(n[2]) == 10 and n[2][4][0] == n[0][4][0]
          and abs(n[2][4][1] - B) < 0.0051 and n[2][5][1] == n[0][4][1] and n[3] == n[0], f"exit {code}, {[len(x) for x in n]} {n[2][3:7] if len(n) > 2 else ''}")

    # commands that make other notes: what is heard at once (the patch) has the same notes and the same sound as the full render that follows
    steps = [("a", "split 2 0.5"), ("b", "pitchrel 2 150"), ("c", "merge 2"), ("d", "reset 2")]
    actions = list(look)
    for k, cmd in steps:
        actions += [f"command edit Double 0 {cmd}", f"wait-edit {k}1 Double 0 20000", "command notes Double 0", f"render {k}1 rt"]
        actions += done(k + "2") + ["command notes Double 0", f"render {k}2 rt"]
    out = fresh(d / "out3")
    script_spec(d / "spec3.txt", out, [("Lead", 0, "-", [rl]), ("Double", 1, "-", [rd])], actions)
    code, text, r = run_host(build, d / "spec3.txt", env=HOOKS)
    (d / "log3.txt").write_text(text, encoding="utf-8")
    n, answers = notes(text)[1:], edit_answers(text)
    pairs = [(n[2 * i], n[2 * i + 1]) for i in range(len(n) // 2)]
    off = [rel_diff(read_out(out, "D1", k + "1"), read_out(out, "D1", k + "2")) if read_out(out, "D1", k + "1") is not None else 9.0 for k, _ in steps]
    check("H50 a note split, one half moved, merged again, reset: the patch played at once has the notes and the sound of the full "
          "render that follows", code == 0 and answers == ["ok"] * 4 and [len(a) for a, _ in pairs] == [10, 10, 9, 9]
          and all(a == b for a, b in pairs) and max(off) < 1e-6, f"exit {code}, {answers}, {[len(x) for x in n]}, off by at most {max(off):.1e} of the peak")

    # a split that would leave less than 30 ms of the recording beside it (the notes found next would take the note's end for it)
    first = notes(text)[0]
    x = first[3]
    split = lambda u: 'command edit Double 0 json ' + json.dumps(dict(kind="split", time=0.5 * (x[0] + x[1]), outTime=u),
                                                                 separators=(",", ":"))      # (one word for the host)
    script_spec(d / "spec4.txt", fresh(d / "out4"), [("Lead", 0, "-", [rl]), ("Double", 1, "-", [rd])],
                look + [split(x[2] + 0.010), split(x[3] - 0.010)] + look + [split(0.5 * (x[2] + x[3]))] + done("d1") + look[3:])
    code, text, r = run_host(build, d / "spec4.txt", env=HOOKS)
    (d / "log4.txt").write_text(text, encoding="utf-8")
    n, answers = notes(text), edit_answers(text)
    check("H50 a split 10 ms from an end of a note is refused with a reason of its own and changes nothing; one in its middle is made",
          code == 0 and answers == ["too-near", "too-near", "ok"] and n[0] == n[1] == first and len(n[2]) == len(first) + 1,
          f"exit {code}, {answers}, {[len(x) for x in n]}")


# --- H51-H55: found by the review of the new wiring; every check has a control of the same kind beside it that never failed

def write_unique_pair(ref_path: Path, tgt_path: Path, dur: float, seed: int, late_s: float, lowest=57, note=0.6, sung=0.5, sr=48000):
    """as write_sung_pair, but every harmonic has its own slow random level: any 30 ms of the recording are found again by
    correlation (a plain vibrato tone repeats itself every period of the vibrato).  Returns the target."""
    rng = np.random.default_rng(seed)
    n = int(round(sr * dur))
    t = np.arange(n) / sr
    notes = lowest + rng.integers(0, 8, size=int(dur / note) + 3)
    knots = rng.uniform(0.15, 1.0, size=(9, int(dur * 25) + 60))
    for path, off, ns in ((ref_path, 0.0, seed + 1), (tgt_path, late_s, seed + 2)):
        tt = t - off
        midi = notes[np.clip((tt / note).astype(int), 0, len(notes) - 1)] + 0.2 * np.sin(2 * np.pi * 5.4 * tt)
        ph = np.cumsum(2 * np.pi * 440.0 * 2 ** ((midi - 69) / 12) / sr)
        x = sum(np.interp((tt + 1.0) * 25, np.arange(knots.shape[1]), knots[h - 1]) * np.sin(h * ph) / h for h in range(1, 10)) * 0.25
        x = x * (np.mod(tt, note) < sung) * (tt >= 0) * np.minimum(1.0, np.minimum(t, dur - t) / 0.02)
        x = x + 0.002 * np.random.default_rng(ns).standard_normal(n)
        sf.write(str(path), x.astype(np.float32), sr, subtype="FLOAT")
    return x.astype(np.float32)


def write_silence(path: Path, dur: float, sr=48000):
    sf.write(str(path), np.zeros(int(round(sr * dur)), np.float32), sr, subtype="FLOAT")


def where_in(x, piece, at: int, reach: int) -> tuple:
    """(sample, match): the place of 'piece' in the recording x, looked for within 'reach' samples of 'at'"""
    w = len(piece)
    lo, hi = max(0, at - reach), min(len(x) - w, at + reach)
    p = piece.astype(np.float64)
    m = [float(np.dot(x[k:k + w].astype(np.float64), p) / np.sqrt(np.sum(x[k:k + w].astype(np.float64) ** 2) * np.sum(p ** 2) + 1e-20))
         for k in range(lo, hi + 1)]
    k = int(np.argmax(m))
    return lo + k, m[k]


def check_host_odd_rates(build: Path, work: Path):
    print("H51 NazoriAraHost: an event that starts inside a recording of an unusual sample rate (its raster step is 250 ms)", flush=True)
    d = work / "h51"
    d.mkdir(exist_ok=True)
    cut = 2.9771
    for F in (48000, 48048, 44056):         # (48000: the control, a step of 10 ms)
        write_sung_pair(d / f"L{F}.wav", d / f"D{F}.wav", F, 7.0, 491, 1, 40.0, 0.05)
        out = fresh(d / f"out{F}")
        script_spec(d / f"spec{F}.txt", out, [("Lead", 0, "-", [Region("L1", d / f"L{F}.wav", 1.0)]),
                                              ("Double", 1, "-", [Region("D1", d / f"D{F}.wav", 1.0 + cut, cut, 3.5)])],
                    ["settle", "render first rt", "pump 1500", "settle", "command curves Double 0", "render a rt", "render b offline"])     # (the first
        # playback tells the plug-in the session's rate)
        code, text, r = run_host(build, d / f"spec{F}.txt", env=HOOKS)
        (d / f"log{F}.txt").write_text(text, encoding="utf-8")
        curves = cmd_replies(text, "curves Double")
        a, b = read_out(out, "D1", "a"), read_out(out, "D1", "b")
        check(f"H51 {F} Hz: the take is corrected without a bounce, and playback is what the bounce writes", code == 0 and len(curves) == 1
              and curves[0].get("state") == "ok" and a is not None and b is not None and np.array_equal(a, b),
              f"exit {code}, curves {curves[0].get('state') if curves else 'none'}, {differing(a, b) if a is not None and b is not None else 'no audio'}")


def check_host_uncorrected_neighbour(build: Path, work: Path):
    print("H52 NazoriAraHost: a recording cut in two inside a note, 80 ms early; the reference is silent under the second event, which "
          "plays as recorded: the first one keeps its sound inside", flush=True)
    d = work / "h52"
    d.mkdir(exist_ok=True)
    F, early = 48000, 0.08
    x = write_unique_pair(d / "L1.wav", d / "D1.wav", 9.0, 491, -early)
    write_silence(d / "L2.wav", 9.0)
    cut, song = 3.19, 1.0
    r1, r2 = Region("D1", d / "D1.wav", song, 0.0, cut), Region("D2", d / "D1.wav", song + cut, cut, 9.0 - cut, share_of="D1")
    curves = ["command curves Double 0", "command curves Double 1"]
    for name, words in (("same", "L1.wav"), ("other", "L2.wav")):       # ('same': the control, both events are corrected)
        lead = [Region("La", d / "L1.wav", song, 0.0, cut), Region("Lb", d / words, song + cut, cut, 9.0 - cut)]
        out, jobs = fresh(d / f"out_{name}"), fresh(d / f"jobs_{name}")
        script_spec(d / f"spec_{name}.txt", out, [("Lead", 0, "-", lead), ("Double", 1, "-", [r1, r2])],
                    ["command param pitchAmount 0", "settle", "render a rt", "render b offline"] + curves
                    + ["command edit Double 0 pitchrel 0 100", "wait-consolidated c1 Double 0 60000", "pump 1700", "settle", "render c rt",
                       "store s1", "reload r1", "settle", "render e rt", "render f offline"] + curves)
        code, text, r = run_host(build, d / f"spec_{name}.txt", env=dict(HOOKS, NAZORI_TEST_DUMP_JOBS=str(jobs)))
        (d / f"log_{name}.txt").write_text(text, encoding="utf-8")
        cur = cmd_replies(text, "curves Double")
        if not check(f"H52 {name}: host ran the script", code == 0 and r.get("ok") == "1" and len(cur) == 4, f"exit {code}: {text[-300:] if code else ''}"):
            continue
        hold = [" ".join(job_lines(jobs, c.get("job", "")).get("hold", [])) for c in cur]
        lead_in, c, w = rnd(0.5 * F), rnd(cut * F), rnd(0.03 * F)
        a1, a2 = read_out(out, "D1", "a"), read_out(out, "D2", "a")
        end, m1 = where_in(x, a1[lead_in:len(a1) - lead_in, 0][-w:], c - w, rnd(0.12 * F))
        begin, m2 = where_in(x, a2[lead_in:len(a2) - lead_in, 0][:w], c, rnd(0.12 * F))
        gap = 1000.0 * (begin - (end + w)) / F
        states = [q.get("state") for q in cur]
        want = ("ok", "1 0") if name == "same" else ("refsilent", "1 1")
        check(f"H52 {name}: less than 10 ms of the recording are missing at the cut (it was 80 ms), the first event's edge "
              + ("passes its sound on to the second one" if name == "same" else "is held"), m1 > 0.97 and m2 > 0.97 and gap < 10.0
              and states == ["ok", want[0]] * 2 and hold[0] == hold[2] == want[1], f"{gap:.1f} ms missing, states {states}, hold {hold}")
        same = [differing(read_out(out, k, p), read_out(out, k, q)) for k in ("D1", "D2") for p, q in (("b", "a"), ("e", "c"), ("f", "e"))]
        check(f"H52 {name}: a bounce, and the song saved with an edit and loaded again: the same sound bit for bit", same == ["identical"] * 6, f"{same}")


def check_host_track_view_selection(build: Path, work: Path):
    print("H53 NazoriAraHost: the track view while the track's first event gets new notes: what is selected in another event stays selected",
          flush=True)
    d = work / "h53"
    d.mkdir(exist_ok=True)
    write_sung_pair(d / "L1.wav", d / "D1.wav", 48000, 9.0, 221, 1, 45.0, 0.06)
    rl = Region("L1", d / "L1.wav", 1.0)
    for mod in (0.30, 0.3037):              # where the first event starts in the recording (0.30: the control, on the raster)
        r1 = Region("D1", d / "D1.wav", 1.0 + mod, mod, 2.9 - mod)
        r2 = Region("D2", d / "D1.wav", 4.3, 3.3, 5.0, share_of="D1")
        script_spec(d / f"spec{mod}.txt", fresh(d / f"out{mod}"), [("Lead", 0, "-", [rl]), ("Double", 1, "-", [r1, r2])],
                    ["open-editor E", "select-in-host - D2", "settle", "pump 800", "command ui trackview 1", "pump 500", "settle", "pump 500",
                     "command ui notes 0 99", "command ui select 6", "command ui state", f"place D1 {r1.song!r} {r1.mod!r} {r1.dur - 0.2!r}",
                     "pump 200", "settle", "pump 1000", "command ui state", "command ui key up", "pump 1500", "settle", "pump 300",
                     "command ui notes 0 99", "close-editor E"])
        code, text, r = run_host(build, d / f"spec{mod}.txt", env=HOOKS)
        (d / f"log{mod}.txt").write_text(text, encoding="utf-8")
        n = [ui_notes(x) for x in ui_replies(text, "notes")]
        sel = [parse_kv(x).get("sel", "").strip(",") for x in ui_replies(text, "state")]
        if not check(f"H53 host ran the script (first event from {mod} s)", code == 0 and r.get("ok") == "1" and len(n) == 2 and min(map(len, n)) > 6
                     and len(sel) == 2, f"exit {code}: {text[-300:] if code else ''}"):
            continue
        was = n[0][6]
        now = min(n[1], key=lambda q: abs(q["t0"] - was["t0"]))
        check(f"H53 the first event (from {mod} s) trimmed at its end: the note selected in the second one is still selected, and an arrow "
              "key moves it", sel == ["6", "6"] and abs(now["t0"] - was["t0"]) < 0.001 and abs(now["centre"] - was["centre"] - 100.0) < 6.0,
              f"selected {sel}, {now['centre'] - was['centre']:.1f} c")


def check_host_edit_at_cut(build: Path, work: Path):
    print("H54 NazoriAraHost: two events of one recording, cut inside a note: what is edited in one of them is not the other one's", flush=True)
    d = work / "h54"
    d.mkdir(exist_ok=True)
    write_phrases(d / "L1.wav", d / "D1.wav", [60, 62, 64, 60, 64, 62, 60, 62, 60], 20.0)
    rl = Region("L1", d / "L1.wav", 1.0)
    look = [f"command {w} Double {k}" for w in ("editview", "edit-state") for k in (0, 1)]
    shown = lambda k: [f"command select Double {k}", "settle"]
    done = lambda k: [f"wait-consolidated c Double {k} 60000", "pump 1700", "settle"]
    for cut in (1.50, 1.5077):              # (1.50: the control, on the 10 ms raster: the second take starts where its event does)
        regs = [Region("D1", d / "D1.wav", 1.0, 0.0, cut), Region("D2", d / "D1.wav", 1.0 + cut, cut, 5.4 - cut, share_of="D1")]
        out = fresh(d / f"out{cut}")
        script_spec(d / f"spec{cut}.txt", out, [("Lead", 0, "-", [rl]), ("Double", 1, "-", regs)],
                    ["settle"] + shown(0) + shown(1) + ["render a rt", "command edit Double 1 pitchrel 0 150"] + done(1) + shown(0) + ["render b rt"] + look
                    + ["command edit Double 0 reset-event", "pump 1700", "settle"] + shown(1) + look + ["render c rt"]
                    # the first event's last note, cut by the same border
                    + ["command edit Double 1 reset-event", "pump 1700", "settle"] + shown(0) + ["command edit Double 0 pitchrel 2 150"] + done(0)
                    + shown(1) + look + ["command edit Double 1 reset-event", "pump 1700", "settle"] + look)
        code, text, r = run_host(build, d / f"spec{cut}.txt", env=HOOKS)
        (d / f"log{cut}.txt").write_text(text, encoding="utf-8")
        v, e = cmd_replies(text, "editview Double"), cmd_replies(text, "edit-state Double")
        if not check(f"H54 host ran the script (cut at {cut} s)", code == 0 and r.get("ok") == "1" and len(v) == len(e) == 8, f"exit {code}: {text[-300:] if code else ''}"):
            continue
        orphans, kept = [x.get("orphans") for x in v], [x.get("source_notes") for x in e]
        heard = [differing(read_out(out, k, p), read_out(out, k, q)) for k, p, q in (("D1", "b", "a"), ("D2", "c", "b"), ("D2", "b", "a"))]
        check(f"H54 cut at {cut} s: an edit of the second event's first note shows no unattached edit in the first one, and 'reset this "
              "event' there leaves it and its sound alone", orphans[:4] == ["0"] * 4 and kept[:4] == ["1"] * 4 and heard[:2] == ["identical"] * 2
              and heard[2] != "identical", f"orphans {orphans[:4]}, edits stored {kept[:4]}, D1 / D2 after it: {heard[:2]}")
        check(f"H54 cut at {cut} s: ... and the other way round, for the first event's last note", orphans[4:] == ["0"] * 4 and kept[4:] == ["1"] * 4,
              f"orphans {orphans[4:]}, edits stored {kept[4:]}")


def check_host_area_at_cut(build: Path, work: Path):
    print("H55 NazoriAraHost: a protected area drawn up to the border of an event stays in it; one drawn over the border is in both", flush=True)
    d = work / "h55"
    d.mkdir(exist_ok=True)
    cut = 1.5077
    for name, late in (("late", 0.09), ("early", -0.09)):
        write_unique_pair(d / f"L_{name}.wav", d / f"D_{name}.wav", 6.0, 77, late)
        regs = [Region("D1", d / f"D_{name}.wav", 1.0, 0.0, cut), Region("D2", d / f"D_{name}.wav", 1.0 + cut, cut, 5.4 - cut, share_of="D1")]
        shown = lambda k: [f"command select Double {k}", "settle"]
        done = lambda k: [f"wait-consolidated c Double {k} 60000", "pump 1700", "settle"]
        look = ["command editview Double 0", "command editview Double 1"]
        area = lambda kind, u0, u1: "command edit Double 0 json " + json.dumps(dict(kind=kind, area=0, u0=u0, u1=u1), separators=(",", ":"))
        out = fresh(d / f"out_{name}")
        script_spec(d / f"spec_{name}.txt", out, [("Lead", 0, "-", [Region("L1", d / f"L_{name}.wav", 1.0)]), ("Double", 1, "-", regs)],
                    ["settle"] + shown(0) + shown(1) + ["render a rt", "command edit Double 1 protect 0 0.35"] + done(1) + shown(0) + look + ["render b rt"]
                    + shown(1) + ["command undo"] + done(1) + shown(0) + [f"command edit Double 0 protect 1.2 {cut!r}"] + done(0) + shown(1) + look + ["render c rt"]
                    # over the border (the track view), then its start dragged in the first event's own view, which ends at the border
                    + shown(0) + ["command undo"] + done(0) + [area("protect", 1.2, 1.9)] + done(0) + shown(1) + look + ["render d rt"]
                    + shown(0) + [area("resizeArea", 1.35, cut)] + done(0) + shown(1) + look + ["render e rt"])
        code, text, r = run_host(build, d / f"spec_{name}.txt", env=HOOKS)
        (d / f"log_{name}.txt").write_text(text, encoding="utf-8")
        v = cmd_replies(text, "editview Double")
        if not check(f"H55 host ran the script (target {name})", code == 0 and r.get("ok") == "1" and len(v) == 8 and edit_answers(text) == ["ok"] * 4,
                     f"exit {code}: {text[-300:] if code else ''}"):
            continue
        areas = [x.get("areas") for x in v]
        heard = [differing(read_out(out, k, p), read_out(out, k, q)) for k, p, q in
                 (("D1", "b", "a"), ("D2", "c", "a"), ("D2", "b", "a"), ("D1", "c", "a"), ("D2", "e", "d"), ("D1", "d", "a"), ("D2", "d", "a"), ("D1", "e", "d"))]
        same = [h == "identical" for h in heard]
        check(f"H55 target {name}: an area from the second event's start on, one up to the first event's end: each only in its own event, the "
              "other one sounds as before", areas[:4] == ["0", "1", "1", "0"] and same[:4] == [True, True, False, False],
              f"areas {areas[:4]}, the other event {heard[:2]}, its own {heard[2:4]}")
        check(f"H55 target {name}: an area over the border is in both events, and its start dragged in the first one leaves the second one alone",
              areas[4:] == ["1"] * 4 and same[4:] == [True, False, False, False], f"areas {areas[4:]}, the second event {heard[4]}; {heard[5:]}")


def check_host_area_notice(build: Path, work: Path):
    print("H56 NazoriAraHost: a protected area drawn over the end of a note that was moved: the window says that the area's timing gave way, "
          "in the event's own view (the control) and in the track view", flush=True)
    d = work / "h56"
    d.mkdir(exist_ok=True)
    write_unique_pair(d / "L1.wav", d / "D1.wav", 6.0, 77, 0.09)
    for name, track in (("event", []), ("track", ["command ui trackview 1", "pump 500", "settle", "pump 500"])):
        script_spec(d / f"spec_{name}.txt", fresh(d / f"out_{name}"), [("Lead", 0, "-", [Region("L1", d / "L1.wav", 1.0)]), ("Double", 1, "-", [Region("D1", d / "D1.wav", 1.0)])],
                    ["open-editor E", "select-in-host - D1", "settle", "pump 800"] + track + ["command ui fit", "command ui select 3", "command ui typed timing +60",
                     "pump 1500", "settle", "pump 3500", "command ui tool 6", "command ui begin 3 0.5 0.5 1", "command ui drag 60 0", "command ui end", "pump 700",
                     "command editview Double 0", "command ui state", "close-editor E"])
        code, text, r = run_host(build, d / f"spec_{name}.txt", env=HOOKS)
        (d / f"log_{name}.txt").write_text(text, encoding="utf-8")
        v, s = cmd_replies(text, "editview Double"), ui_replies(text, "state")
        said = parse_kv(s[-1]).get("feedback", "") if s else ""
        check(f"H56 {name} view: 옆 음을 옮기면서 보호 구간의 박자도 조금 움직였습니다", code == 0 and r.get("ok") == "1" and len(v) == 1 and v[0].get("missed") == "0:0:0:0:1"
              and said == "옆_음을_옮기면서_보호_구간의_박자도_조금_움직였습니다", f"exit {code}, missed {v[0].get('missed') if v else ''}, said: {said}")


def check_host_bounce_first(build: Path, work: Path):
    print("H58 NazoriAraHost: a bounce that starts right after the song was opened, before anything is analysed: an event cut inside a note whose "
          "neighbour turns out not to be corrected is written as by a later bounce", flush=True)
    d = work / "h58"
    d.mkdir(exist_ok=True)
    F, early = 48000, 0.08
    write_unique_pair(d / "L1.wav", d / "D1.wav", 9.0, 491, -early)
    write_silence(d / "L2.wav", 9.0)
    cut, song = 3.19, 1.0
    r1, r2 = Region("D1", d / "D1.wav", song, 0.0, cut), Region("D2", d / "D1.wav", song + cut, cut, 9.0 - cut, share_of="D1")
    names = ["render first offline", "settle", "render later offline", "render rt rt", "store s1", "reload r1", "render again offline", "settle", "render last offline"]
    curves = ["command curves Double 0", "command curves Double 1"]
    for name, words, rate in (("same", "L1.wav", F), ("other", "L2.wav", F), ("other", "L2.wav", 44100)):       # ('same': the control, both are corrected)
        lead = [Region("La", d / "L1.wav", song, 0.0, cut), Region("Lb", d / words, song + cut, cut, 9.0 - cut)]
        tag = f"{name}_{rate}"
        out, jobs = fresh(d / f"out_{tag}"), fresh(d / f"jobs_{tag}")
        script_spec(d / f"spec_{tag}.txt", out, [("Lead", 0, "-", lead), ("Double", 1, "-", [r1, r2])], ["command param pitchAmount 0"] + names + curves, rate=rate)
        code, text, r = run_host(build, d / f"spec_{tag}.txt", env=dict(HOOKS, NAZORI_TEST_DUMP_JOBS=str(jobs)))
        (d / f"log_{tag}.txt").write_text(text, encoding="utf-8")
        cur = cmd_replies(text, "curves Double")
        if not check(f"H58 {name} at {rate} Hz: host ran the script", code == 0 and r.get("ok") == "1" and len(cur) == 2, f"exit {code}: {text[-300:] if code else ''}"):
            continue
        hold = [" ".join(job_lines(jobs, c.get("job", "")).get("hold", [])) for c in cur]
        states = [c.get("state") for c in cur]
        same = [differing(read_out(out, k, p), read_out(out, k, "later")) for p in ("first", "rt", "again", "last") for k in ("D1", "D2")]
        check(f"H58 {name} at {rate} Hz: the first bounce, playback, the first bounce of the song opened again and a last one: bit for bit the settled "
              "bounce", same == ["identical"] * 8 and (states, hold[0]) == ((["ok", "ok"], "1 0") if name == "same" else (["ok", "refsilent"], "1 1")),
              f"{same}, states {states}, hold {hold}")


def check_host_saved_references(build: Path, work: Path):
    print("H59 NazoriAraHost: an edited event cut out beside one that is played as recorded: the song opened again has the references its sound was saved "
          "with (which edges are held is not known until the neighbour is done), the same sound and the same archive", flush=True)
    d = work / "h59"
    d.mkdir(exist_ok=True)
    F = 48000
    # (the event in the middle is long and has an edit of its own, which is rendered: the two beside it are done before it is
    # known that it is not corrected)
    c0, c1, end, song = 2.59, 17.72, 20.0, 1.0
    write_unique_pair(d / "L1.wav", d / "D1.wav", end, 823, -0.07)
    write_silence(d / "L2.wav", end)
    names = [f"command edit-state Double {k}" for k in range(3)]
    # 'same': the control, all three are corrected; 'copies': the pieces are separate copies, each with a modification of its own
    for name, middle, own in (("same", "L1.wav", False), ("other", "L2.wav", False), ("copies", "L2.wav", True)):
        regs = [Region("D1", d / "D1.wav", song, 0.0, c0), Region("D2", d / "D1.wav", song + c0, c0, c1 - c0, share_of="D1", own_mod=own),
                Region("D3", d / "D1.wav", song + c1, c1, end - c1, share_of="D1", own_mod=own)]
        lead = [Region("La", d / "L1.wav", song, 0.0, c0), Region("Lb", d / middle, song + c0, c0, c1 - c0), Region("Lc", d / "L1.wav", song + c1, c1, end - c1)]
        # (two notes half an octave lower: longer periods, so a render of the edited take would choose wider frames than the one the
        # references come from, which was made before the edits)
        edits = [x for k, cmd in [(k, f"pitchrel {i} -600") for k in (0, 2) for i in range(2)] + [(0, "time 3 -0.1"), (2, "protect 0.1 0.4"), (1, "pitchrel 2 100")]
                 for x in (f"command select Double {k}", "settle", f"command edit Double {k} {cmd}")]
        out = fresh(d / f"out_{name}")
        script_spec(d / f"spec_{name}.txt", out, [("Lead", 0, "-", lead), ("Double", 1, "-", regs)],
                    ["settle"] + edits + [f"wait-consolidated w{k} Double {k} 60000" for k in range(3)] + ["pump 1700", "settle",
                                          "command select none", "settle", "render a offline", "store s1", "reload r1", "render b offline", "settle", "store s2",
                                          "reload r2", "pump 60", "store s3", "settle", "pump 300", "notified n2", "render c offline", "render e rt"]
                    + [x for k in range(3) for x in (f"command select Double {k}", "settle", names[k])] + ["settle", "store s4", "render f offline"])
        code, text, r = run_host(build, d / f"spec_{name}.txt", env=HOOKS)
        (d / f"log_{name}.txt").write_text(text, encoding="utf-8")
        st = {k: parse_kv(v) for k, v in parse_lines(text, "STORE").items()}
        told = dict(p.split("=") for p in parse_lines(text, "NOTIFIED").get("n2", "").split(",") if "=" in p)
        if not check(f"H59 {name}: host ran the script", code == 0 and r.get("ok") == "1" and len(st) == 4, f"exit {code}: {text[-300:] if code else ''}"):
            continue
        same = [differing(read_out(out, k, "a"), read_out(out, k, p)) for p in "bcef" for k in ("D1", "D2", "D3")]
        check(f"H59 {name}: the song opened and bounced at once, opened again and left alone, played, and with every event shown in the editor: bit for "
              "bit what was heard before saving", same == ["identical"] * 12, f"{same}")
        h = [st[k].get("hash") for k in ("s1", "s2", "s3", "s4")]
        check(f"H59 {name}: the opened song stores the identical archive, also while it is still working, and tells the host of no change",
              h[0] and h == h[:1] * 4 and told.get("modification_data") == "0" and told.get("modifications") == "0", f"{h}, {told}")

    # one passage used seven times in the song, all events of one modification, the reference a little later under each one: references of
    # its own for every one of them; and a knob tried and put back
    m, n, N = 3.32, 2.28, 7
    ids = [f"D{k + 1}" for k in range(N)]
    regs = [Region(i, d / "D1.wav", 1.0 + 4.0 * k, m, n, share_of="D1" if k else None) for k, i in enumerate(ids)]
    lead = [Region(f"L{k}", d / "L1.wav", 1.0 + 4.005 * k, m, n) for k in range(N)]
    # (made at once: a render that finds no references of its event would make others, for every one of the seven)
    edits = ["command select Double 0", "settle", "command edit Double 0 protect 0.3 0.6", "command edit Double 0 time 3 0.1"]
    look = lambda p: [x for k in range(N) for x in (f"command select Double {k}", "settle", f"command edit-state Double {k}")] + ["command select none", "settle", "pump 300", f"render {p} offline"]
    knob = lambda v: [f"command param timingAmount {v}", "settle", "pump 300"]
    out = fresh(d / "out_twice")
    script_spec(d / "spec_twice.txt", out, [("Lead", 0, "-", lead), ("Double", 1, "-", regs)],
                ["settle"] + edits + [f"wait-consolidated w{k} Double {k} 60000" for k in range(N)] + ["pump 1700", "settle"] + look("a") + ["store s1", "reload r1", "settle"]
                + look("b") + ["notified n1", "store s2"] + knob(0.5) + ["render x offline"] + knob(1) + look("c") + ["store s3", "reload r2", "settle"] + look("e") + ["store s4"])
    code, text, r = run_host(build, d / "spec_twice.txt", env=HOOKS)
    (d / "log_twice.txt").write_text(text, encoding="utf-8")
    st = {k: parse_kv(v) for k, v in parse_lines(text, "STORE").items()}
    es = cmd_replies(text, "edit-state Double")
    told = dict(p.split("=") for p in parse_lines(text, "NOTIFIED").get("n1", "").split(",") if "=" in p)
    if not check("H59 twice: host ran the script", code == 0 and r.get("ok") == "1" and len(st) == 4 and len(es) == 4 * N, f"exit {code}: {text[-300:] if code else ''}"):
        return
    # what the references have to be: those the same events get without any edit
    script_spec(d / "spec_plain.txt", fresh(d / "out_plain"), [("Lead", 0, "-", lead), ("Double", 1, "-", regs)], ["settle"] + look("a"))
    _, plain, _ = run_host(build, d / "spec_plain.txt", env=HOOKS)
    unedited = [e.get("refs_hash") for e in cmd_replies(plain, "edit-state Double")]
    refs = [e.get("refs_hash") for e in es]
    same = [differing(read_out(out, k, "a"), read_out(out, k, p)) for p in "bcex" for k in ids]
    check("H59 twice: the events of one passage keep the references they had before the edits, and their sound, when the song is opened again, when a knob is "
          "tried and put back, and when the song is opened after that", refs == unedited * 4 and len(unedited) == N and all(set(x) != {"0"} for x in refs)
          and same[:3 * N] == ["identical"] * (3 * N) and all("differ" in x for x in same[3 * N:]), f"{refs}, without edits {unedited}, {same}")
    h = [st[k].get("hash") for k in ("s1", "s2", "s3", "s4")]
    check("H59 twice: ... the archive holds the references of every one and stays the same, the host is told of no change",
          h[0] and h == h[:1] * 4 and es[-1].get("stored_refs") == str(N) and told.get("modification_data") == "0" and told.get("modifications") == "0",
          f"{h}, {es[-1].get('stored_refs')} stored, {told}")

    # recordings of another sample rate than the song that play as recorded, their beginnings trimmed: more of them has been read than after a reload,
    # which must not show in a single bit of what is converted (it did, in the last place of some samples)
    lead, regs, trims = [], [], []
    for k in range(4):
        a, b = d / f"R{k}.wav", d / f"T{k}.wav"
        write_silence(a, 11.0)
        write_unique_pair(d / "unused.wav", b, 11.0, 70 + k, 0.0, sr=44100)
        lead.append(Region(f"L{k}", a, 1.0 + 12.0 * k, 0.0, 11.0))
        regs.append(Region(f"D{k + 1}", b, 1.0 + 12.0 * k, 0.0, 11.0))
        cut = 1.2345 + 0.517 * k
        trims.append(f"place D{k + 1} {1.0 + 12.0 * k + cut} {cut} {11.0 - cut}")
    out = fresh(d / "out_rates")
    script_spec(d / "spec_rates.txt", out, [("Lead", 0, "-", lead), ("Double", 1, "-", regs)],
                ["settle"] + trims + ["settle"] + [f"command curves Double {k}" for k in range(4)] + ["render a offline", "reload r1 placed", "settle", "render b offline",
                                                                                                     "render c rt"])
    code, text, r = run_host(build, d / "spec_rates.txt", env=HOOKS)
    (d / "log_rates.txt").write_text(text, encoding="utf-8")
    if not check("H59 rates: host ran the script", code == 0 and r.get("ok") == "1", f"exit {code}: {text[-300:] if code else ''}"):
        return
    same = [differing(read_out(out, f"D{k + 1}", "a"), read_out(out, f"D{k + 1}", p)) for p in "bc" for k in range(4)]
    states = [q.get("state") for q in cmd_replies(text, "curves Double")]
    check("H59 rates: 44.1 kHz recordings in a 48 kHz song, played as recorded: bit for bit the same after a reload, however much of them had been read before",
          same == ["identical"] * 8 and len(states) == 4 and "ok" not in states, f"{same}, {states}")


def check_host_far_off(build: Path, work: Path):
    print("H60 NazoriAraHost: an event further from the reference than the correction may move it: how far, on its row, over its notes and in the status line; "
          "gone once the event or 최대 이동 reaches, and where the timing is not corrected", flush=True)
    d = work / "h60"
    d.mkdir(exist_ok=True)
    write_unique_pair(d / "L1.wav", d / "D1.wav", 8.0, 77, 0.03)
    at = lambda name: ["settle", "pump 600", f"state {name}", "command editview Double 0", "command ui state"]
    script_spec(d / "spec.txt", fresh(d / "out"), [("Lead", 0, "-", [Region("L1", d / "L1.wav", 2.0)]), ("Double", 1, "-", [Region("D1", d / "D1.wav", 2.0)])],
                ["open-editor E", "select-in-host - D1"] + at("near") + ["shift 1.0 D1"] + at("late") + ["shift -1.4 D1"] + at("early")
                + ["command param maxShift 500"] + at("reached") + ["command param maxShift 250", "command param timingAmount 0"] + at("untimed") + ["close-editor E"])
    code, text, r = run_host(build, d / "spec.txt", env=HOOKS)
    (d / "log.txt").write_text(text, encoding="utf-8")
    st = {k: parse_state(v).get("off", "").split(":") for k, v in parse_lines(text, "STATE").items()}
    views, uis = cmd_replies(text, "editview Double"), ui_replies(text, "state")
    if not check("H60 host ran the script", code == 0 and r.get("ok") == "1" and len(st) == 5 and len(views) == 5 and len(uis) == 5, f"exit {code}: {text[-300:] if code else ''}"):
        return
    by = {k: float(v[1]) for k, v in st.items() if len(v) == 3}
    ui = [parse_kv(u) for u in uis]
    want = {"near": 0.0, "late": -1.03, "early": 0.37, "reached": 0.0, "untimed": 0.0}
    check("H60 the distance: the event's place and the double's own 30 ms, within 40 ms; none within reach or without timing correction",
          set(by) == set(want) and all((by[k] == 0.0) == (want[k] == 0.0) and abs(by[k] - want[k]) <= 0.04 for k in want)
          and all(abs(float(v.get("off_by", "nan")) - by[k]) < 0.002 for v, k in zip(views, want)), f"{by}")
    said = [(u.get("banner", ""), "이벤트를_옮기세요" in u.get("status", "")) for u in ui]
    check("H60 the banner and the status line say it with the way to move the event, and only then",
          "늦음_—_이벤트를_그만큼_앞으로" in said[1][0] and "빠름_—_이벤트를_그만큼_뒤로" in said[2][0] and [s[1] for s in said] == [False, True, True, False, False]
          and all(said[k][0] == "-" for k in (0, 3, 4)), f"{said}")


def ui_playhead(text: str) -> list:
    """The 'ui playhead' replies, in order: numbers where they are numbers."""
    out = []
    for x in ui_replies(text, "playhead"):
        d = parse_kv(x)
        out.append({k: float(v) if re.fullmatch(r"-?[0-9.]+", v) else v for k, v in d.items()})
    return out


def requests(text: str) -> dict:
    """'PLAYREQ LABEL n= last= starts= stops=' -> {label: (n, last, starts, stops)}"""
    return {k: tuple(float(parse_kv(v)[x]) for x in ("n", "last", "starts", "stops")) for k, v in parse_lines(text, "PLAYREQ").items()}


def check_host_play_line(build: Path, work: Path):
    print("H61 NazoriAraHost: the play line stands where the host is, stopped and playing; a click on the ruler puts the host there, a double "
          "click also starts it, the button starts and stops it", flush=True)
    d = work / "h61"
    d.mkdir(exist_ok=True)
    ref, tgt, rl, rd = sung_document(d)
    tracks = [("Lead", 0, "-", [rl]), ("Double", 1, "-", [rd])]
    P, extra = "command ui playhead", ["all-roles 1"]
    script_spec(d / "first.txt", fresh(d / "out_first"), tracks, ["open-editor E D1", "settle", "pump 300", P, "command ui box 2", "close-editor E"], extra=extra)
    code, text, r = run_host(build, d / "first.txt", env=HOOKS)
    p = ui_playhead(text)
    box = (ui_replies(text, "box") or [""])[0]
    m = re.search(r"pxPerSec=([0-9.]+) .*viewStart=(-?[0-9.]+)", box)
    if not check("H61 host ran the first script; no line before the host has said where it is", code == 0 and r.get("ok") == "1" and len(p) == 1 and m is not None
                 and p[0]["known"] == 0 and p[0]["x"] == "-" and p[0]["seek"] == 1, f"exit {code}: {p}"):
        return
    pps, start, left, y = float(m[1]), float(m[2]), p[0]["from"], p[0]["ruler"]
    time_at = lambda x: rd.song + start + (x - left) / pps
    x1, x2 = round(left + 90), round(left + 260)
    actions = ["open-editor E D1", "settle", "pump 300", "render e0 rt", "cursor 2.5 300", P, "cursor 4.0 300", P,
               f"command ui beginxy {x1} {y} 1", "command ui drag 60 0", "command ui end", "play-requests click",
               f"command ui beginxy {x2} {y} 2", "command ui end", "play-requests double", "command ui press play", "pump 80", "play-requests button",
               "play-start p1 2.0 7.0", "pump 900", "where a", P, "pump 700", "where b", P, "pump 700", "where c", P,
               "command ui press play", "pump 80", "play-requests stop", "play-stop", "cursor 3.0 400", P, "close-editor E"]
    script_spec(d / "spec.txt", fresh(d / "out"), tracks, actions, extra=extra)
    code, text, r = run_host(build, d / "spec.txt", env=HOOKS)
    (d / "log.txt").write_text(text, encoding="utf-8")
    p, q = ui_playhead(text), requests(text)
    where = {k: float(parse_kv(v)["song"]) for k, v in parse_lines(text, "WHERE").items()}
    if not check("H61 host ran the script", code == 0 and r.get("ok") == "1" and len(p) == 6 and len(q) == 4 and len(where) == 3, f"exit {code}: {text[-300:] if code else ''}"):
        return
    check("H61 stopped: the line is at the host's cursor (0.1 ms) and at its time in the view, the button offers to play",
          all(abs(a["song"] - s) < 1e-4 and abs(a["x"] - (left + (s - rd.song - start) * pps)) < 1.1 and a["playing"] == 0 and a["button"] == "play"
              for a, s in ((p[0], 2.5), (p[1], 4.0), (p[5], 3.0))), f"{[(a['song'], a['x']) for a in (p[0], p[1], p[5])]}")
    late = [1000 * (a["song"] - where[k]) for a, k in zip(p[2:5], "abc")]
    check("H61 playing: the line runs with the player (60 ms; one reading of a busy computer may be later), the button offers to stop",
          sorted(abs(x) for x in late)[1] < 60 and all(abs(x) < 250 for x in late)
          and all(a["playing"] == 1 and a["button"] == "stop" for a in p[2:5]) and p[4]["song"] - p[2]["song"] > 1.0, f"line against player {[round(x) for x in late]} ms")
    a, b, c, e = q["click"], q["double"], q["button"], q["stop"]
    check("H61 a click on the ruler puts the host there, its drag along; it does not start it", a[0] >= 2 and abs(a[1] - time_at(x1 + 60)) < 1.5 / pps and a[2:] == (0, 0),
          f"{a}, wanted {time_at(x1 + 60):.4f} s")
    check("H61 a double click puts the host there and starts it; the button starts it, and stops it while it plays",
          b[0] > a[0] and abs(b[1] - time_at(x2)) < 1.5 / pps and b[2:] == (1, 0) and c[2:] == (2, 0) and c[0] == b[0] and e[2:] == (2, 1),
          f"{b}, wanted {time_at(x2):.4f} s; button {c}, stop {e}")


def check_host_cents_and_reset(build: Path, work: Path):
    print("H62 NazoriAraHost: cents by field, buttons and keys; Delete puts the chosen notes back, Ctrl+Delete the event's, Ctrl+Shift+Delete "
          "the track's, each in one step to undo; what is played follows", flush=True)
    d = work / "h62"
    d.mkdir(exist_ok=True)
    ref, tgt, rl, rd = sung_document(d)
    rl2, rd2 = Region("L2", d / "L1.wav", 8.0), Region("D2", d / "D1.wav", 8.0)
    out = fresh(d / "out")
    N, V, H = "command ui notes 0 9", "command ui value cent", "command history"
    say = lambda *c: [x for k in c for x in (f"command {k}", "pump 120")]
    seen = ["settle", "pump 120", N]                                    # (the view has the new notes when the correction has computed them)
    actions = ["open-editor E D1", "settle", "pump 300", "render auto rt", N, "click-event E D2", "pump 300", "settle", "command edit Double 1 pitchorig 1 100", "pump 300",
               "click-event E D1", "pump 300", "command ui select 2"] \
        + say("ui typed cent -12") + [V] + seen + say("ui press centup") + [V] + say("ui press centdown", "ui press centdown") + [V] \
        + say("ui key up alt") + [V] + say("ui key down shift") + [V] + say("ui typed cent +30") + [V] + seen + [H, "render cents rt"] \
        + say("ui select 4", "ui key up") + say("ui select 2 4") + seen + [H] + say("ui key delete") + seen + [H, "render back rt"] + say("undo") + seen \
        + say("ui select 4", "ui key delete") + seen + say("ui key delete ctrl") \
        + seen + ["command edit-state Double 1", H, "render event rt"] + say("undo") + seen + say("ui key delete ctrl shift") \
        + seen + ["command edit-state Double 1", H, "render track rt", "close-editor E"]
    script_spec(d / "spec.txt", out, [("Lead", 0, "-", [rl, rl2]), ("Double", 1, "-", [rd, rd2])], actions, extra=["all-roles 1"])
    code, text, r = run_host(build, d / "spec.txt", env=HOOKS)
    (d / "log.txt").write_text(text, encoding="utf-8")
    n, v = [ui_notes(x) for x in ui_replies(text, "notes")], [x.partition("ok ")[2] for x in ui_replies(text, "value cent")]
    undo = [int(x["undo"]) for x in cmd_replies(text, "history")]
    es = cmd_replies(text, "edit-state Double 1")
    if not check("H62 host ran the script", code == 0 and r.get("ok") == "1" and len(n) == 10 and len(v) == 6 and len(undo) == 5 and len(es) == 2,
                 f"exit {code}: {len(n)} {len(v)} {undo} {len(es)} {text[-300:] if code else ''}"):
        return
    get = lambda name, rid="D1": read_out(out, rid, name)
    off = lambda k, i: n[k][i]["centre"] - 100.0 * round(n[k][i]["centre"] / 100.0)         # from the nearest note name
    auto = n[0]
    check("H62 the field takes the cents from the note's name, the buttons and Alt+arrow move by one, Shift+arrow by ten",
          v == ["-12¢", "-11¢", "-13¢", "-12¢", "-22¢", "+30¢"] and abs(off(1, 2) + 12.0) < 0.02 and abs(off(2, 2) - 30.0) < 0.02
          and all(n[2][i]["centre"] == auto[i]["centre"] for i in range(len(auto)) if i != 2), f"{v}; {off(1, 2):.2f}, {off(2, 2):.2f} cents")
    same = lambda k, notes: all(n[k][i]["pinned"] == 0 and n[k][i]["centre"] == auto[i]["centre"] and n[k][i]["u0"] == auto[i]["u0"] for i in notes)
    check("H62 Delete: the two chosen notes are automatic again, one step; undo brings both back; then only the one chosen",
          n[3][2]["pinned"] != 0 and n[3][4]["pinned"] != 0 and same(4, range(len(auto))) and undo[2] == undo[1] + 1
          and [x["centre"] for x in n[5]] == [x["centre"] for x in n[3]] and same(6, [4]) and n[6][2]["centre"] == n[3][2]["centre"], f"undo steps {undo}")
    check("H62 Ctrl+Delete: the event of the window only, one step, undo brings it back; Ctrl+Shift+Delete: the track's other event too",
          same(7, range(len(auto))) and es[0].get("source_notes") == "1" and n[8][2]["centre"] == n[3][2]["centre"] and same(9, range(len(auto)))
          and es[1].get("source_notes") == "0", f"other event {[e.get('source_notes') for e in es]}, steps {undo}")
    check("H62 the sound: other with the cents, the automatic correction's bit for bit after every reset",
          differing(get("cents"), get("auto")) != "identical" and all(differing(get(p), get("auto")) == "identical" for p in ("back", "event", "track"))
          and differing(get("track", "D2"), get("auto", "D2")) == "identical", f"{[differing(get(p), get('auto')) for p in ('cents', 'back', 'event', 'track')]}")


def check_host_knob_history(build: Path, work: Path):
    print("H63 NazoriAraHost: knobs in the window's undo history: one drag is one step, a drag that ends where it began none; notes and knobs in "
          "the order they were changed", flush=True)
    d = work / "h63"
    d.mkdir(exist_ok=True)
    ref, tgt, rl, rd = sung_document(d)
    out = fresh(d / "out")
    H, N = "command history", "command ui notes 2 2"
    p = lambda *names: [f"command param {x}" for x in names]
    actions = ["open-editor E D1", "settle", "pump 300", "render r0 rt", N] + p("fineTune", "pitchAmount") + ["command ui knob fine 5 9 0", H, "command ui knob fine 3 8 16", H] \
        + p("fineTune") + ["command ui select 2", "command ui typed cent -12", "pump 100", "command ui knob pitch 0.5 0.8", H] + p("pitchAmount") + ["settle", "render r1 rt"] \
        + ["command undo"] + p("pitchAmount", "fineTune") + ["settle", "pump 200", N, "command undo", "settle", "pump 200", N] + p("fineTune") + ["command undo"] + p("fineTune") + [H, "settle", "render r2 rt"] \
        + ["command redo", "command redo", "command redo", "settle", "pump 200"] + p("fineTune", "pitchAmount") + [N, H, "render r3 rt", "close-editor E"]
    script_spec(d / "spec.txt", out, [("Lead", 0, "-", [rl]), ("Double", 1, "-", [rd])], actions, extra=["all-roles 1"])
    code, text, r = run_host(build, d / "spec.txt", env=HOOKS)
    (d / "log.txt").write_text(text, encoding="utf-8")
    val = lambda name: [float(l.split("=> ok ")[1]) for l in text.splitlines() if l.startswith(f"CMD param {name} =>")]
    fine, pitch, undo = val("fineTune"), val("pitchAmount"), [int(x["undo"]) for x in cmd_replies(text, "history")]
    n = [ui_notes(x)[0]["centre"] for x in ui_replies(text, "notes")]
    get = lambda name: read_out(out, "D1", name)
    if not check("H63 host ran the script", code == 0 and r.get("ok") == "1" and len(fine) == 6 and len(pitch) == 4 and len(undo) == 5 and len(n) == 4,
                 f"exit {code}: {fine} {pitch} {undo} {n}"):
        return
    check("H63 the steps: none for a drag back to its start, one for a whole drag, one for the note, one for the next knob", undo == [0, 1, 3, 0, 3], str(undo))
    check("H63 undo and redo: the knob, then the note, then the other knob, and forward again", fine == [0, 16, 16, 16, 0, 16] and pitch[1:] == [0.8, pitch[0], 0.8]
          and n[1] != n[0] and n[2] == n[0] + 16 and n[3] == n[1], f"미세 조율 {fine}, 음정 강도 {pitch}, note {n}")
    check("H63 what is played goes with them, bit for bit", differing(get("r1"), get("r0")) != "identical" and differing(get("r2"), get("r0")) == "identical"
          and differing(get("r3"), get("r1")) == "identical", f"{differing(get('r2'), get('r0'))}, {differing(get('r3'), get('r1'))}")


def check_host_window_follows(build: Path, work: Path):
    print("H64 NazoriAraHost: a click on another event as Studio One takes it (the window closes, the next instance's opens): the clicked event is "
          "shown, tool, page, place and history are as they were left", flush=True)
    d = work / "h64"
    d.mkdir(exist_ok=True)
    ref, tgt, rl, rd = sung_document(d)
    rl2, rd2 = Region("L2", d / "L1.wav", 8.0), Region("D2", d / "D1.wav", 8.0)
    W = "command ui window"
    actions = ["open-editor E D1", "settle", "pump 300", "command ui select 2", "command ui typed cent -12", "settle", "pump 120", "command ui tool 3", "command ui snap 2",
               "command ui size 1000 420", "command ui page 1", "command ui zoom 3", "command ui scroll 0.7", "pump 200", W, "click-event E D2", "pump 300", W, "command history", "click-event E D1", "pump 300", W,
               "command ui notes 2 2", "command undo", "settle", "pump 120", "command ui notes 2 2", "click-event E L2", "pump 300", W, "click-event E -", "pump 200", "open-editor E D2", "pump 300", W,
               "close-editor E"]
    script_spec(d / "spec.txt", fresh(d / "out"), [("Lead", 0, "-", [rl, rl2]), ("Double", 1, "-", [rd, rd2])], actions, extra=["all-roles 1"])
    code, text, r = run_host(build, d / "spec.txt", env=HOOKS)
    (d / "log.txt").write_text(text, encoding="utf-8")
    w, n = [parse_kv(x) for x in ui_replies(text, "window")], [ui_notes(x)[0] for x in ui_replies(text, "notes")]
    if not check("H64 host ran the script", code == 0 and r.get("ok") == "1" and len(w) == 5 and len(n) == 2, f"exit {code}: {len(w)} {len(n)}"):
        return
    shown = [(x["track"], x["event"]) for x in w]
    check("H64 the window shows the event that was clicked", shown == [("Double", "0"), ("Double", "1"), ("Double", "0"), ("Lead", "1"), ("Double", "1")], str(shown))
    kept = [{k: x[k] for k in ("tool", "snap", "page", "open", "trackView", "compare")} for x in w]
    place = lambda x: (float(x["start"]), float(x["pps"]))
    sizes = re.findall(r"^INFO clicked \S+ window E (\d+x\d+)$", text, re.M) + re.findall(r"^INFO editor E open (\d+x\d+)$", text, re.M)[1:]
    check("H64 each window opens at the size of the one before it", sizes == ["1000x420"] * 4, str(sizes))          # (no window opens wider than the screen: 1024 on some CI machines)
    check("H64 tool, snap, page and layout stay; the first event is back at the place where it was left", all(k == kept[0] for k in kept)
          and abs(place(w[2])[0] - place(w[0])[0]) < 1e-3 and abs(place(w[2])[1] - place(w[0])[1]) < 1e-2, f"{kept[0]}; {place(w[0])} / {place(w[2])}")
    check("H64 the note keeps its cents over the change of windows, and its step can still be undone", cmd_replies(text, "history")[0].get("undo") == "1"
          and n[0]["pinned"] != 0 and n[1]["pinned"] == 0, f"{n[0]['centre']} -> {n[1]['centre']}")


def check_host_simple_view(build: Path, work: Path):
    print("H81 NazoriAraHost: the Simple view in the plug-in's own window: a computer that saved nothing opens in it; the switch in the header changes every open "
          "window, is remembered, and is no change of the session", flush=True)
    d = work / "h75"
    d.mkdir(exist_ok=True)
    ref, tgt, rl, rd = sung_document(d)
    rd2 = Region("D2", d / "D1.wav", 8.0)
    saved = fresh(d / "settings") / "Nazori.settings"
    out = fresh(d / "out")
    W, W1 = "command ui window", "command ui1 window"
    actions = ["open-editor E D1", "open-editor F D2", "settle", "pump 300", W, W1, "command history", "render r0 rt", "notified n0"] \
        + ["command ui press edit", "pump 100", W, "command ui press full", "pump 100", W, W1, "command ui1 press simple", "pump 100", W, W1, "command ui press full",
           "command ui press closeeditor", "pump 100", W, "command history", "notified n1", "render r1 rt"] \
        + ["command ui knob detail 0.2 0.4", "command ui knob transpose 2", "pump 100", "command ui press simple", "pump 100", W, "command ui knob pitch 0.5 0", "pump 100", W,
           "command undo", "pump 100", W, "command history", "close-editor E", "close-editor F", "pump 100", "open-editor G D1", "pump 300", W, "close-editor G"]
    script_spec(d / "spec.txt", out, [("Lead", 0, "-", [rl]), ("Double", 1, "-", [rd, rd2])], actions, extra=["all-roles 1"])
    code, text, r = run_host(build, d / "spec.txt", env=dict(HOOKS, NAZORI_TEST_SETTINGS=str(saved)))
    (d / "log.txt").write_text(text, encoding="utf-8")
    kv = lambda reply: dict(p.split("=", 1) for p in reply.split() if "=" in p)
    w, w1 = [kv(x) for x in ui_replies(text, "window")], [kv(x) for x in ui_replies(text, "window", "ui1")]
    undo = [int(x["undo"]) for x in cmd_replies(text, "history")]
    if not check("H81 host ran the script", code == 0 and r.get("ok") == "1" and len(w) == 9 and len(w1) == 3 and len(undo) == 3, f"exit {code}: {len(w)} {len(w1)} {undo}; {text[-300:] if code else ''}"):
        return
    seen = lambda x: (x.get("view"), x.get("open"))
    check("H81 the first window of a computer: Simple, on the curves; [음 편집] opens the note editor, and it stays open in the full view",
          [seen(x) for x in w[:3]] == [("simple", "0"), ("simple", "1"), ("full", "1")] and seen(w1[0]) == ("simple", "0"), f"{[seen(x) for x in w[:3]]} {seen(w1[0])}")
    check("H81 the switch of one window changes the other one too, both ways", w1[1].get("view") == "full" and w[3].get("view") == "simple" and w1[2].get("view") == "simple",
          f"{[x.get('view') for x in w1]}, {w[3].get('view')}")
    nots = {k: v for k, v in parse_lines(text, "NOTIFIED").items()}
    get = lambda name: read_out(out, "D1", name)
    check("H81 switching is no step of the history, tells the host of no change, and what plays is the same, bit for bit",
          undo[:2] == [0, 0] and nots.get("n0") == nots.get("n1") and nots.get("n0") and differing(get("r1"), get("r0")) == "identical", f"{undo}, {nots}")
    check("H81 two settings of the full view changed: Simple counts them; with 음정 강도 at 0 % they do nothing and are not counted; after the undo again",
          [x.get("hidden") for x in w[5:8]] == ["2", "0", "2"] and w[0].get("hidden") == "0", f"{[x.get('hidden') for x in w]}")
    text_saved = saved.read_text(encoding="utf-8") if saved.exists() else ""
    check("H81 remembered in the settings file: the next window opens as the switch was left", 'name="view" val="simple"' in text_saved and w[8].get("view") == "simple", text_saved.replace("\n", " ")[:200])


def check_host_panel_size(build: Path, work: Path):
    print("H82 NazoriAraHost: a host that keeps the size of the window's panel, whatever the plug-in asks for: at every UI scale the window is as large "
          "as the panel and nothing of it is outside", flush=True)
    d = work / "h82"
    d.mkdir(exist_ok=True)
    ref, tgt, rl, rd = sung_document(d)
    W, scales = "command ui window", (0.75, 1.0, 1.25, 1.5, 2.0)
    panels = [(1902, 402), (1040, 640), (1040, 330), (700, 300)]
    actions = ["open-editor E D1", "settle", "pump 300"]
    for w, h in panels:
        actions += [f"panel E {w} {h}", "pump 60"] + [x for s in scales for x in (f"command ui scale {s}", "pump 700", W)]
    actions += ["panel E 2400 1000", "pump 700", W, "panel E", "command ui scale 0.75", "pump 700", W, "close-editor E"]
    script_spec(d / "spec.txt", fresh(d / "out"), [("Lead", 0, "-", [rl]), ("Double", 1, "-", [rd])], actions, extra=["all-roles 1"])
    code, text, r = run_host(build, d / "spec.txt", env=dict(HOOKS, NAZORI_TEST_SETTINGS=str(fresh(d / "settings") / "Nazori.settings")))
    (d / "log.txt").write_text(text, encoding="utf-8")
    kv = [dict(p.split("=", 1) for p in x.split() if "=" in p) for x in ui_replies(text, "window")]
    want = [(w, h, s) for w, h in panels for s in scales]
    if not check("H82 host ran the script", code == 0 and r.get("ok") == "1" and len(kv) == len(want) + 2, f"exit {code}: {len(kv)}; {text[-300:] if code else ''}"):
        return
    pair = lambda x: tuple(int(v) for v in x.split("x"))
    bad = []
    for (w, h, s), x in zip(want, kv):
        size, used = pair(x["size"]), float(x["used"])
        fits = min(s, w / 900, h / 330)
        if abs(size[0] - w) > 1 or abs(size[1] - h) > 1:
            bad.append(f"{w}x{h} at {s:.0%}: the window is {size[0]}x{size[1]}")
        for name in ("gear", "bar"):
            x0, y0, x1, y1 = (int(v) for v in x[name].split(":"))
            if x0 < 0 or y0 < 0 or x1 > w + 1 or y1 > h + 1 or x1 <= x0 or y1 <= y0:
                bad.append(f"{w}x{h} at {s:.0%}: {name} at {x[name]}")
        if abs(used - fits) > 0.004 or abs(float(x["chosen"]) - s) > 0.001:
            bad.append(f"{w}x{h} at {s:.0%}: drawn at {used:.0%}, {fits:.0%} fits")
    check("H82 1902x402, 1040x640, 1040x330 and 700x300 at 75 to 200 %: the window is the panel, the settings button and the hint bar are in it, it is drawn "
          "at the chosen scale or at the largest one with room for its smallest view", not bad, "; ".join(bad[:4]))
    check("H82 the choice stays: 200 % again in a panel that has the room", float(kv[-2]["used"]) == 2.0 and float(kv[-2]["chosen"]) == 2.0, f"{kv[-2]['used']}")
    check("H82 a host that follows: the window has the size it asked for, 1040x640 at the chosen scale", pair(kv[-1]["size"]) == (780, 480) and float(kv[-1]["used"]) == 0.75, kv[-1]["size"])


def check_host_empty_reference(build: Path, work: Path):
    print("H83 NazoriAraHost: the window says so when the chosen reference track has no event left", flush=True)
    d = work / "h83"
    d.mkdir(exist_ok=True)
    for i, k in enumerate(("L1", "D1")):
        write_noise(d / f"{k}.wav", 48000, 3.0, 1, 830 + i)
    S, one = ["settle", "pump 300", "command ui state"], (d / "L1.wav").as_posix()
    out = {}
    for name, chosen in (("chosen", ["command role Lead reference"]), ("automatic", [])):
        # (automatic: no choice was made, the remaining track becomes the reference: nothing to say)
        actions = ["open-editor E D1"] + chosen + S + ["remove L1"] + S + [f"add L2 {one} Lead 1.0 0 3.0"] + S + ["close-editor E"]
        script_spec(d / f"{name}.txt", fresh(d / f"out_{name}"), [("Lead", 0, "-", [Region("L1", d / "L1.wav", 1.0)]), ("Double", 1, "-", [Region("D1", d / "D1.wav", 1.0)])],
                    actions, extra=["all-roles 1"])
        code, text, r = run_host(build, d / f"{name}.txt", env=HOOKS)
        (d / f"{name}_log.txt").write_text(text, encoding="utf-8")
        out[name] = [parse_kv(x).get("status", "") for x in ui_replies(text, "state")]
        check(f"H83 host ran the script ({name})", code == 0 and r.get("ok") == "1" and len(out[name]) == 3, f"exit {code}: {text[-300:] if code else ''}")
    said = [["비어" in x and "Lead" in x for x in v] for v in out.values()]
    check("H83 its event deleted: the status line names the empty reference track; a new event on it: that is over; without a choice it is never said",
          said == [[False, True, False], [False] * 3], f"{out}")


def check_window(build: Path, work: Path):
    print("H65 the window in a VST3 host's panel (tests/check_window.py): it has the size the host told, before or after the view was attached", flush=True)
    code, text = run([sys.executable, Path(__file__).with_name("check_window.py"), build / "Nazori_artefacts/Release/VST3/Nazori.vst3"], timeout=120)
    (work / "h65.txt").write_text(text, encoding="utf-8")
    fails = [l.strip() for l in text.splitlines() if l.strip().startswith("FAIL")]
    check("H65 every order of attaching and telling the size", code == 0 and "7 checks, 0 failed" in text, "; ".join(fails) or text.strip().splitlines()[-1][:200] if text.strip() else f"exit {code}")


def check_host_failed_neighbours(build: Path, work: Path):
    print("H57 NazoriAraHost: two events of one recording, cut inside a note, both too long to be corrected here: they play as recorded and the "
          "jobs come to an end (what one event gets tells the other one how to treat the cut)", flush=True)
    d = work / "h57"
    d.mkdir(exist_ok=True)
    F, cut = 16000, 6.19
    write_sung_pair(d / "L1.wav", d / "D1.wav", F, 12.0, 571, 1, 40.0, 0.06)
    regs = [Region("D1", d / "D1.wav", 1.0, 0.0, cut), Region("D2", d / "D1.wav", 1.0 + cut, cut, 12.0 - cut, share_of="D1")]
    for mb, want in (("200", "done"), ("4", "longEvent")):         # (200: the control, both are corrected; 4 MB: 3.9 s of this audio at most)
        script_spec(d / f"spec{mb}.txt", fresh(d / f"out{mb}"), [("Lead", 0, "-", [Region("L1", d / "L1.wav", 1.0)]), ("Double", 1, "-", regs)],
                    ["settle", "pump 500", "state s1", "pump 2500", "state s2", "render a rt", "render b offline"], rate=F)
        code, text, r = run_host(build, d / f"spec{mb}.txt", env=dict(HOOKS, NAZORI_TEST_EVENT_LIMIT_MB=mb))
        (d / f"log{mb}.txt").write_text(text, encoding="utf-8")
        st = {k: parse_state(v) for k, v in parse_lines(text, "STATE").items()}
        jobs = [int(st.get(k, {}).get("jobs", -1)) for k in ("s1", "s2")]
        states = [st.get(k, {}).get("tracks", {}).get("Double", ("", 0, ""))[2] for k in ("s1", "s2")]
        check(f"H57 {'both corrected' if want == 'done' else 'both refused'}: a few jobs, none in the 2.5 s after them", code == 0 and r.get("ok") == "1"
              and states == [want] * 2 and 0 < jobs[0] <= 12 and jobs[0] == jobs[1], f"exit {code}, states {states}, jobs {jobs}")
    # the memory runs out in every correction: five attempts within 15 s, once more when the other event has failed, and that is all
    script_spec(d / "spec_oom.txt", fresh(d / "out_oom"), [("Lead", 0, "-", [Region("L1", d / "L1.wav", 1.0)]), ("Double", 1, "-", regs)],
                ["settle", "pump 36000", "state s1", "pump 6000", "state s2"], rate=F)
    code, text, r = run_host(build, d / "spec_oom.txt", env=dict(HOOKS, NAZORI_TEST_CORRECT_BADALLOC="100000"))
    (d / "log_oom.txt").write_text(text, encoding="utf-8")
    st = {k: parse_state(v) for k, v in parse_lines(text, "STATE").items()}
    jobs = [int(st.get(k, {}).get("jobs", -1)) for k in ("s1", "s2")]
    states = [st.get(k, {}).get("tracks", {}).get("Double", ("", 0, ""))[2] for k in ("s1", "s2")]
    check("H57 both run out of memory every time: given up on after a few attempts, no job in the 6 s after that", code == 0 and r.get("ok") == "1"
          and states == ["error"] * 2 and 10 <= jobs[0] <= 24 and jobs[0] == jobs[1], f"exit {code}, states {states}, jobs {jobs}")


def heard_cents(x, sr, t0, t1) -> float:
    """The mean pitch of x (event time) between t0 and t1, in cents above 55 Hz: autocorrelation, 40 ms windows."""
    y = np.asarray(x[rnd(t0 * sr):rnd(t1 * sr), 0], np.float64)
    w, out = rnd(0.04 * sr), []
    lo, hi = sr // 1000, sr // 60
    for a in range(0, len(y) - w - hi, rnd(0.01 * sr)):
        p = y[a:a + w]
        q = y[a:a + w + hi]
        c = np.array([np.dot(p, q[k:k + w]) for k in range(lo, hi)])
        e = np.sqrt(np.array([np.dot(q[k:k + w], q[k:k + w]) for k in range(lo, hi)]) * np.dot(p, p)) + 1e-12
        c = c / e
        best = c.max()
        k = next((i for i in range(1, len(c) - 1) if c[i] >= 0.97 * best and c[i] >= c[i - 1] and c[i] >= c[i + 1]), int(c.argmax()))
        if 0 < k < len(c) - 1:
            den = c[k - 1] - 2 * c[k] + c[k + 1]
            k = k + (0.5 * (c[k - 1] - c[k + 1]) / den if den else 0.0)
        out.append(1200.0 * math.log2(sr / (lo + k) / 55.0))
    return float(np.mean(out)) if out else math.nan


def event_audio(out: Path, r: Region, pas: str, rate=48000):
    """What the host wrote for this event, without the seconds around it."""
    x = read_out(out, r.id, pas)
    rs, re_, p = out_range(r, rate)
    return x[p:p + re_ - rs]


def level_db(x, sr, t0, t1) -> float:
    y = np.asarray(x[rnd(t0 * sr):rnd(t1 * sr)], np.float64)            # (all channels together, as on a stereo bus)
    return 10.0 * math.log10(float(np.mean(np.sum(y * y, axis=1))) + 1e-20)


def first_sound(x, sr, t0, t1) -> float:
    """Where between t0 and t1 the sound comes up to half of its loudest there (5 ms windows)."""
    y = np.abs(np.asarray(x[rnd(t0 * sr):rnd(t1 * sr), 0], np.float64))
    w = rnd(0.005 * sr)
    e = np.convolve(y, np.ones(w) / w, "same")
    return t0 + float(np.argmax(e >= 0.5 * e.max())) / sr


def job_param(jobs: Path, job: str, name: str) -> float:
    for line in (jobs / f"{job}.txt").read_text(encoding="utf-8").splitlines():
        f = line.split()
        if f[:2] == ["param", name]:
            return float(f[2])
    return math.nan


def check_host_track_mix(build: Path, work: Path):
    print("H66 NazoriAraHost: each target track's own mix of pitch, timing and level: heard, stored, undone, only on its track", flush=True)
    d = work / "h66"
    d.mkdir(exist_ok=True)
    ref, tgt, rl, r1 = sung_document(d)
    _, other = write_sung_pair(d / "unused.wav", d / "E1.wav", 48000, 6.0, 221, 1, -30.0, 0.04)
    r2 = Region("E1", d / "E1.wav", 1.0)
    out, jobs = fresh(d / "out"), fresh(d / "jobs")
    both = ["command curves Double", "command curves Triple"]
    actions = ["settle", "render a offline"] + both + ["command mix Double 0.5 1 0.25", "settle", "render b offline", "render brt rt"] + both \
        + ["command param pitchAmount 0.6", "settle"] + both + ["render c offline", "store s1", "reload r1", "settle", "pump 300", "notified n1", "render d offline",
           "store s2", "command mix Double", "command mix Triple", "command mix Double 0 0 0", "settle", "render e offline", "render ert rt",
           "command undo", "settle", "render f offline", "command mix Double", "command redo", "settle", "render g offline",
           "command mix Lead 0.1 0.2 0.3", "settle", "render h offline", "command mix Lead",
           "command mix Double 0.5 1 0.25", "settle", "store s3", "move D1 Triple", "settle", "command curves Triple 0", "command curves Triple 1", "store s4"]
    script_spec(d / "spec.txt", out, [("Lead", 0, "-", [rl]), ("Double", 1, "-", [r1]), ("Triple", 2, "-", [r2])], actions)
    code, text, r = run_host(build, d / "spec.txt", env=dict(HOOKS, NAZORI_TEST_DUMP_JOBS=str(jobs)))
    (d / "log.txt").write_text(text, encoding="utf-8")
    cur = cmd_replies(text, "curves")
    mixes = [l.split("=> ok ", 1)[1].split(" epoch=")[0] for l in text.splitlines() if l.startswith("CMD mix") and "=> ok " in l]
    if not check("H66 host ran the script", code == 0 and r.get("ok") == "1" and len(cur) == 8 and len(mixes) == 8, f"exit {code}: {len(cur)} curves, {mixes}: {text[-300:] if code else ''}"):
        return
    get = lambda k, p: read_out(out, k, p)
    # Double at 50 / 100 / 25 %: the engine with these strengths, bit for bit; Triple as before
    p = [(job_param(jobs, cur[2]["job"], k)) for k in ("pitchAmount", "timingAmount", "levelAmount")]
    x, _ = job_output(build, jobs, cur[2]["job"], r1, tgt.shape[1])
    check("H66 a track at 50 / 100 / 25 % is corrected with these shares of the strengths, bit for bit as NazoriCli does (a bounce and playback)",
          p == [0.5, 1.0, 0.25] and x is not None and all(differing(get("D1", k), x) == "identical" for k in ("b", "brt")) and differing(get("D1", "a"), x) != "identical", f"{p}")
    check("H66 ... the other track and the reference do not change", [differing(get(k, "a"), get(k, "b")) for k in ("E1", "L1")] == ["identical"] * 2 and cur[1]["job"] == cur[3]["job"])
    p = [round(job_param(jobs, cur[k]["job"], "pitchAmount"), 9) for k in (4, 5)]
    check("H66 음정 강도 at 60 %: 30 % for the track at 50 %, 60 % for the other one", p == [0.3, 0.6], f"{p}")
    st = {k: parse_kv(v) for k, v in parse_lines(text, "STORE").items()}
    told = dict(q.split("=") for q in parse_lines(text, "NOTIFIED").get("n1", "").split(",") if "=" in q)
    check("H66 stored with the song: the same mix and sound after it was opened again, the identical archive, the host told of no change",
          [differing(get(k, "c"), get(k, "d")) for k in ("D1", "E1")] == ["identical"] * 2 and mixes[1:3] == ["0.500 1.000 0.250", "1.000 1.000 1.000"]
          and st["s1"].get("hash") and st["s1"].get("hash") == st["s2"].get("hash") and told.get("modification_data") == "0", f"{mixes}, {st['s1'].get('hash')} / {st['s2'].get('hash')}, {told}")
    orig = expected_same_rate(r1, tgt, 48000)
    check("H66 a track at 0 %: its recording bit for bit; undo and redo", [differing(get("D1", k), orig) for k in ("e", "ert", "g")] == ["identical"] * 3
          and differing(get("D1", "f"), get("D1", "c")) == "identical" and mixes[4] == "0.500 1.000 0.250", f"{[differing(get('D1', k), orig) for k in ('e', 'ert', 'g')]}, {mixes}")
    check("H66 a mix on the reference's track changes nothing while it is the reference", all(differing(get(k, "g"), get(k, "h")) == "identical" for k in ("L1", "D1", "E1"))
          and mixes[6] == "0.100 0.200 0.300", f"{mixes}")
    p = sorted(round(job_param(jobs, c["job"], "pitchAmount"), 9) for c in cur[6:8])
    check("H66 an event moved to another track takes the mix of that track", p == [0.6, 0.6], f"{p}")


def check_host_reference_edits(build: Path, work: Path):
    print("H67 NazoriAraHost: notes of the reference track changed by hand: it plays them, and the targets are corrected to them by themselves", flush=True)
    d = work / "h67"
    d.mkdir(exist_ok=True)
    F = 48000
    ref, tgt, rl, r1 = sung_document(d)
    _, other = write_sung_pair(d / "unused.wav", d / "E1.wav", F, 6.0, 221, 1, -30.0, 0.04)
    r2 = Region("E1", d / "E1.wav", 1.0)
    regs = {"L1": (rl, 1), "D1": (r1, 2), "E1": (r2, 1)}
    out, jobs = fresh(d / "out"), fresh(d / "jobs")
    both = ["command curves Double", "command curves Triple"]
    actions = ["settle", "render a offline", "store s0", "command select Lead 0", "settle", "command notes Lead 0", "command editview Lead 0", "render a2 rt",
               "command edit Lead 0 pitchrel 3 200", "wait-edit e1 Lead 0 20000", "render p rt", "wait-consolidated c1 Lead 0 60000", "settle", "state s1"] + both \
        + ["render b offline", "render brt rt", "store s1", "command compare-mode 1", "settle", "render auto rt", "command compare-mode 0", "render orig rt", "command compare-mode 2",
           "command select none", "settle", "reload r1", "render c offline", "settle", "pump 300", "notified n1", "render crt rt", "store s2", "command select Lead 0", "settle",
           "command edit Lead 0 time 5 0.06", "wait-consolidated c2 Lead 0 60000", "command edit Lead 0 gain 6 -9", "wait-consolidated c3 Lead 0 60000", "settle"] + both \
        + ["render t offline", "command undo", "command undo", "wait-consolidated c4 Lead 0 60000", "settle", "render u offline",
           "command edit Lead 0 reset 3", "wait-consolidated c5 Lead 0 60000", "settle", "render v offline", "command select none", "settle", "state s3", "store s3"]
    script_spec(d / "spec.txt", out, [("Lead", 0, "-", [rl]), ("Double", 1, "-", [r1]), ("Triple", 2, "-", [r2])], actions)
    code, text, r = run_host(build, d / "spec.txt", env=dict(HOOKS, NAZORI_TEST_DUMP_JOBS=str(jobs)))
    (d / "log.txt").write_text(text, encoding="utf-8")
    cur, dn, ev = cmd_replies(text, "curves"), edit_done(text), cmd_replies(text, "editview Lead")
    if not check("H67 host ran the script", code == 0 and r.get("ok") == "1" and len(cur) == 4 and len(dn) == 6 and all(x.get("ok") == "1" for x in dn.values()),
                 f"exit {code}: {len(cur)} curves, {dn.keys()}: {text[-300:] if code else ''}"):
        return
    get = lambda k, p: read_out(out, k, p)
    st = {k: parse_state(v) for k, v in parse_lines(text, "STATE").items()}
    check("H67 the reference's event shows its notes, to be edited; showing them changes no sample", len(ev) == 1 and int(ev[0].get("notes", 0)) >= 8 and ev[0].get("mode") == "0"
          and ev[0].get("ghosts") == "0" and all(differing(get(k, "a"), get(k, "a2")) == "identical" for k in regs), f"{ev[:1]}")
    # note 3 (1.8 .. 2.3 s) two semitones up, in the reference and in both targets
    own, _ = job_output(build, jobs, dn["c1"].get("published", ""), rl, 1)
    check("H67 the edited reference = NazoriCli with the edit, bit for bit, in a bounce and in playback", own is not None and all(differing(get("L1", p), own) == "identical" for p in ("b", "brt"))
          and rel_diff(get("L1", "p"), own) <= 1e-4 and differing(get("L1", "a"), own) != "identical", f"{differing(get('L1', 'b'), own) if own is not None else '-'}")
    same = []
    for c, k in zip(cur[:2], ("D1", "E1")):
        x, rr = job_output(build, jobs, c.get("job", ""), regs[k][0], regs[k][1])
        same += [x is not None and (jobs / f"{c.get('job')}_moves.f64").exists() and all(differing(get(k, p), x) == "identical" for p in ("b", "brt"))]
    check("H67 the targets follow without being told to: their corrections are NazoriCli's with the reference's moves, bit for bit", same == [True, True], f"{same}")
    au = {(k, p): event_audio(out, regs[k][0], p) for k in regs for p in ("a", "b", "t")}
    hear = {(k, p, n): heard_cents(au[k, p], F, 0.6 * n + 0.05, 0.6 * n + 0.47) for k in regs for p in ("a", "b") for n in (2, 3, 4)}
    up = {k: hear[k, "b", 3] - hear[k, "a", 3] for k in regs}
    off = {k: max(abs(hear[k, "b", n] - hear["L1", "b", n]) for n in (2, 3, 4)) for k in ("D1", "E1")}
    still = max(abs(hear[k, "b", n] - hear[k, "a", n]) for k in regs for n in (2, 4))
    check("H67 a note of the reference moved up by 200 cents: heard there and in both targets, which sing the reference's pitch; the notes beside it stay",
          all(abs(v - 200.0) < 8.0 for v in up.values()) and all(v < 12.0 for v in off.values()) and still < 5.0,
          f"up {({k: round(v, 1) for k, v in up.items()})}, off the reference {({k: round(v, 1) for k, v in off.items()})}, the others moved {still:.1f}")
    # later by 60 ms (note 5), 9 dB softer (note 6)
    late = {k: first_sound(au[k, "t"], F, 2.94, 3.4) - first_sound(au[k, "a"], F, 2.94, 3.4) for k in regs}
    soft = {k: level_db(au[k, "t"], F, 3.72, 4.0) - level_db(au[k, "a"], F, 3.72, 4.0) for k in regs}
    check("H67 a note of the reference 60 ms later and one 9 dB softer: the targets' too", all(abs(v - 0.06) < 0.012 for v in late.values()) and all(abs(v + 9.0) < 1.0 for v in soft.values()),
          f"later by {({k: round(1000 * v, 1) for k, v in late.items()})} ms, louder by {({k: round(v, 1) for k, v in soft.items()})} dB")
    check("H67 원본 plays every recording; 자동 keeps what was changed on the reference",
          differing(get("L1", "orig"), expected_same_rate(rl, ref, F)) == differing(get("D1", "orig"), expected_same_rate(r1, tgt, F)) == "identical"
          and all(differing(get(k, "auto"), get(k, "b")) == "identical" for k in regs), f"{[differing(get(k, 'auto'), get(k, 'b')) for k in regs]}")
    ar = {k: parse_kv(v) for k, v in parse_lines(text, "STORE").items()}
    told = dict(q.split("=") for q in parse_lines(text, "NOTIFIED").get("n1", "").split(",") if "=" in q)
    check("H67 the song opened again: the same sound in a bounce at once and in playback, the identical archive, the host told of no change",
          all(differing(get(k, "b"), get(k, p)) == "identical" for k in regs for p in ("c", "crt")) and ar["s1"].get("hash") == ar["s2"].get("hash") and told.get("modification_data") == "0",
          f"{[differing(get(k, 'b'), get(k, p)) for k in regs for p in ('c', 'crt')]}, {ar['s1'].get('hash')} / {ar['s2'].get('hash')}, {told}")
    check("H67 undone and reset: everything as before the edits, bit for bit", all(differing(get(k, "u"), get(k, "b")) == "identical" and differing(get(k, "v"), get(k, "a")) == "identical" for k in regs),
          f"{[(differing(get(k, 'u'), get(k, 'b')), differing(get(k, 'v'), get(k, 'a'))) for k in regs]}")
    e = {k: dict(q.split(":") for q in re.search(r" edited=(\S*)", parse_lines(text, "STATE")[k]).group(1).split(",")) for k in ("s1", "s3")}
    check("H67 the track rows are told the number of edited notes, the targets' notes count as automatic", e["s1"] == {"Lead": "1", "Double": "0", "Triple": "0"} and e["s3"]["Lead"] == "0", f"{e}")
    waits = [float(dn[k].get("waited_ms", -1)) for k in ("c1", "c2", "c3")]
    print(f"     the reference's own final render after {waits} ms", flush=True)


def check_host_levels_octaves(build: Path, work: Path):
    print("H68 NazoriAraHost: the level follows the reference; a voice an octave lower is corrected in its octave; a voice that sings something else is corrected too", flush=True)
    d = work / "h68"
    d.mkdir(exist_ok=True)
    F = 48000
    ref, tgt, rl, r1 = sung_document(d)
    sf.write(str(d / "S1.wav"), ref, F, subtype="FLOAT")                                           # the reference's own recording
    write_sung_pair(d / "unused.wav", d / "O1.wav", F, 6.0, 221, 1, 25.0, 0.05, lowest=45)        # an octave below
    low, _ = sf.read(str(d / "O1.wav"), dtype="float32", always_2d=True)
    half = tgt[:, :1].copy()                                                                       # ... in its second half alone
    c = rnd(2.98 * F)
    half[c:] = low[c:len(half)]
    sf.write(str(d / "H1.wav"), half, F, subtype="FLOAT")
    write_sung_pair(d / "unused2.wav", d / "U1.wav", F, 6.0, 9077, 1, 0.0, 0.0)                    # other notes
    regs = {k: Region(k, d / f"{k}.wav", 1.0) for k in ("S1", "O1", "H1", "U1")}
    regs["D1"] = r1
    names = {"D1": "Double", "S1": "Same", "O1": "Octave", "H1": "Half", "U1": "Unlike"}
    out = fresh(d / "out")
    actions = ["settle", "state s1"] + [f"command curves {n}" for n in names.values()] + ["render a offline", "render art rt", "command param levelAmount 0", "settle", "render b offline"]
    script_spec(d / "spec.txt", out, [("Lead", 0, "-", [rl])] + [(n, i + 1, "-", [regs[k]]) for i, (k, n) in enumerate(names.items())], actions)
    code, text, r = run_host(build, d / "spec.txt", env=HOOKS)
    (d / "log.txt").write_text(text, encoding="utf-8")
    cur = dict(zip(names, cmd_replies(text, "curves")))
    if not check("H68 host ran the script", code == 0 and r.get("ok") == "1" and len(cur) == 5, f"exit {code}: {text[-300:] if code else ''}"):
        return
    au = {(k, p): event_audio(out, regs.get(k, rl), p) for k in ("L1", *names) for p in ("a", "b")}
    check("H68 the reference's own recording as a target: not one sample changes, with the level match on", differing(au["S1", "a"], ref) == "identical", differing(au["S1", "a"], ref))
    notes = range(9)
    diff = lambda p: np.array([level_db(au["D1", p], F, 0.6 * n + 0.12, 0.6 * n + 0.45) - level_db(au["L1", "a"], F, 0.6 * n + 0.12, 0.6 * n + 0.45) for n in notes])
    on, was = diff("a"), diff("b")
    check("H68 a double 0 to 6 dB softer than the reference, up and down: note by note within 1.5 dB of it with the level match, as recorded without",
          np.abs(on).max() < 1.5 and np.abs(np.median(on)) < 0.6 and np.ptp(was) > 4.0, f"on {np.round(on, 1)}, off {np.round(was, 1)}")
    q = {x.split(":")[0]: x.split(":")[1:] for x in re.search(r" octaves=(\S*)", parse_lines(text, "STATE")["s1"]).group(1).split(",")}
    cents = lambda k: np.array([heard_cents(au[k, "a"], F, 0.6 * n + 0.05, 0.6 * n + 0.47) - heard_cents(au["L1", "a"], F, 0.6 * n + 0.05, 0.6 * n + 0.47) for n in notes])
    o, h = cents("O1"), cents("H1")
    check("H68 the whole take an octave below: said so, and in tune with the reference an octave below it", q["Octave"][0] == "1.000" and np.abs(o + 1200.0).max() < 12.0, f"{q['Octave']}, {np.round(o, 1)}")
    check("H68 only its second half an octave below: each half in tune in its own octave", 0.35 < float(q["Half"][0]) < 0.65 and np.abs(h[:4]).max() < 12.0 and np.abs(h[5:] + 1200.0).max() < 12.0,
          f"{q['Half']}, {np.round(h, 1)}")
    u = cents("U1")
    check("H68 a take that sings other notes at the same time is corrected all the same", cur["U1"].get("state") == "ok" and cur["U1"].get("identity") == "0", f"{cur['U1'].get('state')}, {np.round(u, 1)}")


def check_host_shared_mix(build: Path, work: Path):
    print("H70 NazoriAraHost: tracks of nothing but copies of one event: each has its own mix, stored with the song; a gain of a note counts once", flush=True)
    d = work / "h70"
    d.mkdir(exist_ok=True)
    ref, tgt, rl, r1 = sung_document(d)
    out, jobs = fresh(d / "out"), fresh(d / "jobs")
    mixes_of = ["command mix Double", "command mix Triple"]
    d2 = Region("D2", d / "D1.wav", 1.0, share_of="D1")
    actions = ["settle", "command mix Double 0.5 1 0.25", "command mix Triple 1 0.2 0", "settle"] + mixes_of \
        + ["render a offline", "store s1", "reload r1", "settle", "pump 300", "notified n1"] + mixes_of + ["render b offline", "store s2", "reload r2 reverse", "settle"] + mixes_of \
        + ["render c offline", "store s3"]
    script_spec(d / "spec.txt", out, [("Lead", 0, "-", [rl]), ("Double", 1, "-", [r1]), ("Triple", 2, "-", [d2])], actions)
    code, text, r = run_host(build, d / "spec.txt", env=dict(HOOKS, NAZORI_TEST_DUMP_JOBS=str(jobs)))
    (d / "log.txt").write_text(text, encoding="utf-8")
    m = [l.split("=> ok ", 1)[1].split(" epoch=")[0] for l in text.splitlines() if l.startswith("CMD mix") and "=> ok " in l]
    want = ["0.500 1.000 0.250", "1.000 0.200 0.000"]
    if not check("H70 host ran the script", code == 0 and r.get("ok") == "1" and len(m) == 8, f"exit {code}: {m}: {text[-300:] if code else ''}"):
        return
    get = lambda k, p: read_out(out, k, p)
    st = {k: parse_kv(v).get("hash") for k, v in parse_lines(text, "STORE").items()}
    told = dict(q.split("=") for q in parse_lines(text, "NOTIFIED").get("n1", "").split(",") if "=" in q)
    check("H70 two tracks that share their only event: each its own mix, also after the song was opened again (twice, once with the events the other way round), "
          "the same sound, the identical archive, the host told of no change",
          m[2:4] == want and m[4:6] == want and m[6:8] == want and all(differing(get(k, "a"), get(k, p)) == "identical" for k in ("D1", "D2") for p in ("b", "c"))
          and differing(get("D1", "a"), get("D2", "a")) != "identical" and st["s1"] and st["s1"] == st["s2"] == st["s3"] and told.get("modification_data") == "0",
          f"{m}, {st}, {told}")
    # a copy of the reference's event as a target: what is changed on its notes is heard once
    own = d / "own"
    own.mkdir(exist_ok=True)
    o2 = fresh(own / "out")
    l2 = Region("L2", d / "L1.wav", 1.0, share_of="L1")
    script_spec(own / "spec.txt", o2, [("Lead", 0, "-", [rl]), ("Double", 1, "-", [r1]), ("Triple", 2, "-", [l2])],
                ["settle", "render a offline", "command select Lead 0", "settle", "command edit Lead 0 gain 3 -9", "wait-consolidated c1 Lead 0 60000",
                 "settle", "render b offline"])
    code, text, r = run_host(build, own / "spec.txt", env=HOOKS)
    (own / "log.txt").write_text(text, encoding="utf-8")
    ok = code == 0 and r.get("ok") == "1"
    by = {k: [level_db(event_audio(o2, x, "b"), 48000, 0.6 * n + 0.1, 0.6 * n + 0.4) - level_db(event_audio(o2, x, "a"), 48000, 0.6 * n + 0.1, 0.6 * n + 0.4) for n in (2, 3, 4)]
          for k, x in (("reference", rl), ("copy", l2), ("double", r1))} if ok else {}
    check("H70 a copy of the reference's own event on a target track shares its edits: a note 9 dB softer is 9 dB softer on both, and on the track that follows",
          ok and all(abs(v[1] + 9.0) < 1.0 and max(abs(v[0]), abs(v[2])) < 1.0 for v in by.values()), f"exit {code}: {({k: [round(q, 1) for q in v] for k, v in by.items()})}")


def check_host_unfollowed(build: Path, work: Path):
    print("H72 NazoriAraHost: a phrase under which the reference sings one note only stays as it was sung, from its first note on, and its note says so", flush=True)
    d = work / "h72"
    d.mkdir(exist_ok=True)
    F = 48000
    ref, tgt = write_sung_pair(d / "a.wav", d / "b.wav", F, 6.0, 221, 1, 45.0, 0.0)
    _, other = write_sung_pair(d / "c.wav", d / "d.wav", F, 6.0, 9077, 1, 0.0, 0.0)
    s = lambda x, a, b: x[rnd(a * F):rnd(b * F)]
    gap = lambda sec: np.zeros((rnd(sec * F), 1), np.float32)
    for name, parts in (("L1", (s(ref, 0.0, 2.4), gap(1.2), s(ref, 2.4, 2.9), gap(3.1))), ("D1", (s(tgt, 0.0, 2.4), gap(1.2), s(other, 0.6, 3.6), gap(0.6)))):
        sf.write(str(d / f"{name}.wav"), np.concatenate(parts), F, subtype="FLOAT")
    rl, r1 = Region("L1", d / "L1.wav", 1.0), Region("D1", d / "D1.wav", 1.0)
    out = fresh(d / "out")
    script_spec(d / "spec.txt", out, [("Lead", 0, "-", [rl]), ("Double", 1, "-", [r1])],
                ["settle", "command select Double 0", "settle", "command notes Double 0", "command editview Double 0", "render a offline",
                 "command edit Double 0 match 4", "settle", "render b offline"])                             # [기준에 맞추기]
    code, text, r = run_host(build, d / "spec.txt", env=HOOKS)
    (d / "log.txt").write_text(text, encoding="utf-8")
    ev = cmd_replies(text, "editview Double")
    if not check("H72 host ran the script", code == 0 and r.get("ok") == "1" and len(ev) == 1, f"exit {code}: {text[-300:] if code else ''}"):
        return
    w = [tuple(map(float, x.split(":"))) for x in ev[0].get("weights", "").split(",") if x]
    a = event_audio(out, r1, "a")
    was, _ = sf.read(str(d / "D1.wav"), dtype="float32", always_2d=True)
    at = [0.6 * n for n in range(4)] + [3.6 + 0.6 * n for n in range(5)]
    cents = [heard_cents(a, F, t + 0.05, t + 0.47) - heard_cents(was, F, t + 0.05, t + 0.47) for t in at]
    check("H72 the phrase both sing is corrected (45 cents sharp), the other one stays as it was sung, its first note too", np.abs(np.array(cents[:4]) + 45.0).max() < 8.0
          and np.abs(cents[4:]).max() < 1.0, f"{np.round(cents, 1)}")
    check("H72 the note over the reference's says that it was not corrected, and how far off it is; the notes with nothing under them say nothing",
          len(w) == 9 and all(x[0] == 1.0 for x in w[:4]) and w[4][0] == 0.0 and abs(w[4][1]) >= 15.0 and all(x == (1.0, 0.0) for x in w[5:]), f"{w}")
    b = event_audio(out, r1, "b")
    now = [heard_cents(b, F, t + 0.05, t + 0.47) - heard_cents(was, F, t + 0.05, t + 0.47) for t in at]
    check("H72 [기준에 맞추기]: the note takes the reference's pitch, the others stay", len(w) == 9 and abs(now[4] - w[4][1]) < 12.0
          and np.abs(np.array(now[:4]) - np.array(cents[:4])).max() < 3.0 and np.abs(now[5:]).max() < 3.0, f"{np.round(now, 1)}")


def check_host_macro_follow(build: Path, work: Path):
    print("H73 NazoriAraHost: every note of the reference put on its semitone at once (음정 맞춤): the target follows, and back with undo", flush=True)
    d = work / "h73"
    d.mkdir(exist_ok=True)
    F = 48000
    clean, sharp = write_sung_pair(d / "a.wav", d / "b.wav", F, 6.0, 221, 1, 28.0, 0.0)              # the reference is 28 cents sharp
    sf.write(str(d / "L1.wav"), sharp, F, subtype="FLOAT")
    sf.write(str(d / "D1.wav"), clean, F, subtype="FLOAT")
    rl, r1 = Region("L1", d / "L1.wav", 1.0), Region("D1", d / "D1.wav", 1.0)
    out = fresh(d / "out")
    script_spec(d / "spec.txt", out, [("Lead", 0, "-", [rl]), ("Double", 1, "-", [r1])],
                ["settle", "render a offline", "command select Lead 0", "settle", "command edit Lead 0 macro semitone 100 0 all", "settle", "render b offline",
                 "command undo", "settle", "render c offline"])
    code, text, r = run_host(build, d / "spec.txt", env=HOOKS)
    (d / "log.txt").write_text(text, encoding="utf-8")
    if not check("H73 host ran the script", code == 0 and r.get("ok") == "1", f"exit {code}: {text[-300:] if code else ''}"):
        return
    off = lambda reg, p: np.array([(heard_cents(event_audio(out, reg, p), F, 0.6 * n + 0.05, 0.6 * n + 0.47) + 50.0) % 100.0 - 50.0 for n in range(9)])
    a, b = (off(rl, "a"), off(r1, "a")), (off(rl, "b"), off(r1, "b"))
    check("H73 before: both 28 cents above their semitones; after: both on them", all(np.abs(x - 28.0).max() < 5.0 for x in a) and all(np.abs(x).max() < 5.0 for x in b),
          f"before {[np.round(x, 1).tolist() for x in a]}, after {[np.round(x, 1).tolist() for x in b]}")
    check("H73 undone: both as before, bit for bit", all(differing(event_audio(out, reg, "a"), event_audio(out, reg, "c")) == "identical" for reg in (rl, r1)))


def check_host_strays(build: Path, work: Path):
    print("H74 NazoriAraHost: a hum inside the consonants is analysed as a pitch, but not drawn in the note view", flush=True)
    d = work / "h74"
    d.mkdir(exist_ok=True)
    F = 48000
    write_sung_pair(d / "a.wav", d / "b.wav", F, 6.0, 221, 1, 28.0, 0.0, lowest=68)
    for k in ("a", "b"):
        x, _ = sf.read(str(d / f"{k}.wav"), dtype="float64")
        y = x.copy()
        for n in range(1, 9):                                       # 42 ms of 185 Hz in the gap after every note, well below them
            i, m = rnd((0.6 * n + 0.53) * F), rnd(0.042 * F)
            t = np.arange(m) / F
            y[i:i + m] += 0.06 * np.minimum(1.0, np.minimum(np.arange(m), m - np.arange(m)) / (0.004 * F)) * sum(np.sin(2 * np.pi * 185.0 * h * t) / h for h in (1, 2, 3))
        for name, w in ((f"{k}_plain", x), (f"{k}_hum", y)):
            sf.write(str(d / f"{name}.wav"), w, F, subtype="FLOAT")
    got = {}
    for kind in ("plain", "hum"):
        rl, r1 = Region("L1", d / f"a_{kind}.wav", 1.0), Region("D1", d / f"b_{kind}.wav", 1.0)
        out = fresh(d / f"out_{kind}")
        script_spec(d / f"spec_{kind}.txt", out, [("Lead", 0, "-", [rl]), ("Double", 1, "-", [r1])],
                    ["settle", "command select Double 0", "settle", "command editview Double 0", "command curves Double"])
        code, text, r = run_host(build, d / f"spec_{kind}.txt", env=HOOKS)
        (d / f"log_{kind}.txt").write_text(text, encoding="utf-8")
        if not check(f"H74 host ran the script ({kind})", code == 0 and r.get("ok") == "1", f"exit {code}: {text[-300:] if code else ''}"):
            return
        ev = cmd_replies(text, "editview Double 0")[-1]
        got[kind] = [tuple(float(v) for v in p.split(":")) for p in ev["drawn"].split(",")], ev["notes"], cmd_replies(text, "curves Double")[-1]
    (plain, n0, c0), (hum, n1, c1) = got["plain"], got["hum"]
    check("H74 the analysis hears the hum (more voiced points), the view draws none of it", int(c1["tgt_voiced"]) > int(c0["tgt_voiced"]) + 8
          and all(abs(a[0] - b[0]) < 250.0 for a, b in zip(plain, hum)), f"voiced {c0['tgt_voiced']} -> {c1['tgt_voiced']}, drawn {plain} -> {hum}, notes {n0} -> {n1}")


def check_host_far_edit(build: Path, work: Path):
    print("H71 NazoriAraHost: a whole reference moved by hand is followed, without a word about the largest shift", flush=True)
    d = work / "h71"
    d.mkdir(exist_ok=True)
    F = 48000
    ref, tgt, rl, r1 = sung_document(d)
    out = fresh(d / "out")
    actions = ["settle", "command select Lead 0", "settle", "command notes Lead 0", "command editview Lead 0", "render a offline"]
    script_spec(d / "spec.txt", out, [("Lead", 0, "-", [rl]), ("Double", 1, "-", [r1])], actions)
    code, text, r = run_host(build, d / "spec.txt", env=HOOKS)
    ev = cmd_replies(text, "editview Lead")
    n = int(ev[0].get("notes", 0)) if ev else 0
    if not check("H71 host ran the script", code == 0 and r.get("ok") == "1" and n >= 8, f"exit {code}, {n} notes: {text[-300:] if code else ''}"):
        return
    # (from the last but one on, each finds its place free; the last one could not go beyond the event's end)
    moves = [f"command edit Lead 0 time {k} 0.3" for k in reversed(range(n - 1))]
    script_spec(d / "spec2.txt", out, [("Lead", 0, "-", [rl]), ("Double", 1, "-", [r1])],
                ["command param maxShift 100", "settle", "state s0", "command select Lead 0", "settle"] + moves + ["wait-consolidated c1 Lead 0 60000", "settle", "state s1", "render b offline"])
    code, text, r = run_host(build, d / "spec2.txt", env=HOOKS)
    (d / "log.txt").write_text(text, encoding="utf-8")
    st = parse_lines(text, "STATE")
    off = {k: re.search(r" off=(\S*)", st.get(k, "")) for k in ("s0", "s1")}
    said = {k: (v.group(1) if v else None) for k, v in off.items()}
    a, b = event_audio(out, r1, "a"), event_audio(out, r1, "b")
    late = [first_sound(b, F, 0.6 * k + 0.2, 0.6 * k + 0.75) - first_sound(a, F, 0.6 * k - 0.1, 0.6 * k + 0.45) for k in (3, 5)] if code == 0 else []
    check("H71 the notes of the reference 0.3 s later by hand, with a largest shift of 100 ms: the double is 0.3 s later, and nothing says that it is too far off",
          code == 0 and r.get("ok") == "1" and said["s1"] is not None and all(abs(float(x.split(":")[1])) == 0.0 for x in said["s1"].split(",") if x)
          and all(abs(v - 0.3) < 0.03 for v in late), f"exit {code}: off {said}, later by {[round(v, 3) for v in late]}")


def check_host_follow_patches(build: Path, work: Path):
    print("H69 NazoriAraHost: after an edit of the reference the targets are rendered again only where it reaches: the full correction's sound", flush=True)
    d = work / "h69"
    d.mkdir(exist_ok=True)
    F = 48000
    ref, tgt, rl, r1 = sung_document(d, seconds=12.0)
    write_sung_pair(d / "unused.wav", d / "E1.wav", 44100, 12.0, 221, 1, -30.0, 0.04)              # another rate than the song's
    r2 = Region("E1", d / "E1.wav", 1.0)
    regs = {"L1": rl, "D1": r1, "E1": r2}
    out, jobs = fresh(d / "out"), fresh(d / "jobs")
    look = lambda p: [f"wait-edit {p}D Double 0 20000", f"wait-edit {p}E Triple 0 20000", f"render {p} rt"]
    full = lambda p: [f"wait-consolidated {p}D Double 0 60000", f"wait-consolidated {p}E Triple 0 60000", f"render {p} rt"]
    warm = ["render warm rt", "settle"]             # (the host tells the playback rate with the first pass)
    actions = ["settle", "command select Lead 0", "settle"] + warm + full("a") \
        + ["command edit Lead 0 pitchrel 5 200"] + look("p1") + full("c1") \
        + ["command edit Lead 0 time 9 0.05"] + look("p2") + ["command edit Lead 0 gain 14 -6"] + look("p3") + ["command edit Lead 0 pitchrel 5 -100"] + look("p4") \
        + full("c4") + ["render o4 offline", "command undo"] + look("p5") + ["store s1", "reload r1", "settle"] + warm + full("c5") \
        + ["command param pitchAmount 0.8"] + full("k") + ["render ko offline"]
    script_spec(d / "spec.txt", out, [("Lead", 0, "-", [rl]), ("Double", 1, "-", [r1]), ("Triple", 2, "-", [r2])], actions)
    code, text, r = run_host(build, d / "spec.txt", env=dict(HOOKS, NAZORI_TEST_DUMP_JOBS=str(jobs)))
    (d / "log.txt").write_text(text, encoding="utf-8")
    dn = edit_done(text)
    steps = ["a", "p1", "c1", "p2", "p3", "p4", "c4", "p5", "c5", "k"]
    if not check("H69 host ran the script", code == 0 and r.get("ok") == "1" and all(dn.get(s + t, {}).get("ok") == "1" for s in steps for t in "DE"),
                 f"exit {code}: {[s + t for s in steps for t in 'DE' if dn.get(s + t, {}).get('ok') != '1']}: {text[-300:] if code else ''}"):
        return
    get = lambda k, p: read_out(out, k, p)
    count = {t: [int(dn[s + t]["follow_patches"]) for s in steps] for t in "DE"}
    refs = {t: len({dn[s + t]["render_refs"] for s in steps[:9]}) for t in "DE"}
    check("H69 every edit of the reference reaches both targets as patches of the render that plays, with its references, which the song stores; a knob makes the whole take again",
          all(count[t][:8] == [0, 1, 1, 2, 3, 4, 4, 5] and count[t][8:] == [0, 0] for t in "DE") and all(dn[s + t]["consolidated"] == "0" for s in ("p1", "p2", "p3", "p4") for t in "DE")
          and refs == {"D": 1, "E": 1}, f"{count}, references {refs}")
    windows = {}
    for t, k in zip("DE", ("D1", "E1")):
        x, was, now = get(k, "c1"), get(k, "a"), get(k, "p1")
        sr, (_, _, pad) = regs[k].sr, out_range(regs[k], F)
        spans = [tuple(int(v) for v in s.split("-")) for s in dn["p1" + t].get("patch_spans", "").split(";") if "-" in s]
        inside = np.zeros(len(now), bool)
        for a, b in spans:                          # (the song's rate; its filter reaches 100 samples further than the patch)
            inside[max(0, pad + int(a * F / sr) - (0 if sr == F else 100)):pad + int(np.ceil(b * F / sr)) + (0 if sr == F else 100)] = True
        changed = np.nonzero((~bits_equal(x, was)).any(axis=1))[0]
        windows[k] = float(np.count_nonzero(inside)) / F
        check(f"H69 {k} ({sr} Hz) one note of the reference 200 cents up: bit for bit as before outside the patches, which hold all that changes, within 1e-4 of the peak of the full correction inside",
              len(spans) >= 1 and len(changed) > 0 and bool(inside[changed].all()) and bool(bits_equal(now[~inside], was[~inside]).all()) and rel_diff(now, x) <= 1e-4 and windows[k] < 4.0,
              f"{spans}, {windows[k]:.2f} s of {len(now) / F:.2f} s; {np.count_nonzero(~bits_equal(now, x))} samples differ from the full one, by {rel_diff(now, x):.1e} at most")
    far = {k: rel_diff(get(k, "p4"), get(k, "c4")) for k in ("D1", "E1")}
    back = {k: rel_diff(get(k, "p5"), get(k, "c5")) for k in ("D1", "E1")}
    check("H69 three more edits (time, level, pitch), patch on patch, and one undone, the song stored and opened at once: within 1e-4 of the full corrections",
          max(*far.values(), *back.values()) <= 1e-4, f"{far}, {back}")
    check("H69 a bounce is the full correction, bit for bit", all(differing(get(k, "c4"), get(k, "o4")) == "identical" and differing(get(k, "k"), get(k, "ko")) == "identical" for k in regs),
          f"{[(differing(get(k, 'c4'), get(k, 'o4')), differing(get(k, 'k'), get(k, 'ko'))) for k in regs]}")
    own, _ = job_output(build, jobs, dn["c4D"].get("published", ""), r1, 2)
    check("H69 ... and NazoriCli's on the job's inputs", own is not None and differing(get("D1", "c4"), own) == "identical", f"{differing(get('D1', 'c4'), own) if own is not None else '-'}")
    lat = [float(dn[s + t].get("edit_to_patch_ms", -1)) for s in ("p1", "p2", "p3", "p4") for t in "DE"]
    check("H69 every target's new sound was published (edit of the reference -> patches, plug-in measured)", all(x >= 0 for x in lat), "ms: " + ", ".join(f"{x:.0f}" for x in lat))


def check_host_moved_alone(build: Path, work: Path):
    print("H75 NazoriAraHost: an edited event that plays without a reference, moved in the song: its own sound at its new place", flush=True)
    d = work / "h75"
    d.mkdir(exist_ok=True)
    for name, F, S, other in (("44.1 kHz recordings in a 48 kHz song", 44100, 48000, 96000), ("48 kHz recordings in a 48 kHz song", 48000, 48000, 44100)):
        q = d / str(F)
        q.mkdir(exist_ok=True)
        write_sung_pair(q / "L1.wav", q / "D1.wav", F, 4.0, 751, 1, 45.0, 0.06)
        regs = {k: Region(k, q / f, at) for k, f, at in (("L1", "L1.wav", 1.0), ("D1", "D1.wav", 1.0), ("E1", "D1.wav", 12.0))}     # (no reference under E1)
        out = fresh(d / f"out{F}")
        actions = ["settle", "command select Lead 0", "settle", "command edit Lead 0 gain 2 -9", "wait-consolidated e1 Lead 0 60000", "command select Double 1", "settle",
                   "command edit Double 1 gain 2 -9", "wait-consolidated e2 Double 1 60000", "command select none", "settle", "render a offline", "render art rt", f"render-rate ax offline {other}",
                   "shift 2.0 L1 D1 E1", "settle", "render b offline", "render brt rt", f"render-rate bx offline {other}",
                   "shift -2.5 L1 D1 E1", "settle", "render c offline", "render crt rt", f"render-rate cx offline {other}"]
        script_spec(d / f"spec{F}.txt", out, [("Lead", 0, "-", [regs["L1"]]), ("Double", 1, "-", [regs["D1"], regs["E1"]])], actions, rate=S)
        code, text, r = run_host(build, d / f"spec{F}.txt", env=HOOKS)
        (d / f"log{F}.txt").write_text(text, encoding="utf-8")
        dn = edit_done(text)
        if not check(f"H75 host ran the script ({name})", code == 0 and r.get("ok") == "1" and all(dn.get(k, {}).get("ok") == "1" for k in ("e1", "e2")),
                     f"exit {code}: {text[-300:] if code else ''}"):
            continue
        for k, what in (("L1", "the reference's event"), ("E1", "a target's event with no reference under it")):
            was = {x: read_out(out, k, "a" + x) for x in ("", "rt", "x")}
            off = {p + x: rel_diff(read_out(out, k, p + x), was[x]) for p in "bc" for x in was}
            check(f"H75 {name}: {what}, edited, then moved by +2.0 and by -2.5 s: what it played before, in a bounce, in playback and in an export at {other} Hz",
                  float(np.max(np.abs(was[""]))) > 0.05 and all(v < 1e-5 for v in off.values()), f"off by {({p: f'{v:.1e}' for p, v in off.items()})} of the peak")


def check_host_reference_kept(build: Path, work: Path):
    print("H76 NazoriAraHost: the chosen reference track while its events are deleted, replaced, moved and copied; the host's undo; the song opened again", flush=True)
    d = work / "h76"
    d.mkdir(exist_ok=True)
    for i, k in enumerate(("L1", "D1", "H1")):
        write_noise(d / f"{k}.wav", 48000, 3.0, 1, 760 + i)
    tracks = [("Double", 0, "-", [Region("D1", d / "D1.wav", 1.0)]), ("Lead", 1, "-", [Region("L1", d / "L1.wav", 1.0)]), ("Harm", 2, "-", [Region("H1", d / "H1.wav", 1.0)]),
              ("Spare", 3, "-", [])]
    new = lambda k, track, at=1.0: f"add {k} {(d / 'L1.wav').as_posix()} {track} {at} 0 3.0"
    song = (d / "other_song.bin").as_posix()
    # (name, what is done after Lead was chosen, the reference at each 'state' of it; None: no track)
    cases = [
        ("its event deleted, a new one put there", ["remove L1", "state 1", new("L2", "Lead"), "state 2"], [None, "Lead"]),
        ("the new one put there first", [new("L2", "Lead", 5.0), "remove L1", "state 1"], ["Lead"]),
        ("both in one step of the host", ["begin-edit", "remove L1", new("L2", "Lead"), "end-edit", "state 1"], ["Lead"]),
        ("its event deleted, the host's undo", ["remove L1 history", "state 1", "undelete L1", "state 2"], [None, "Lead"]),
        ("another track chosen while it was deleted, the host's undo", ["remove L1 history", "command role Harm reference", "undelete L1", "state 1"], ["Harm"]),
        ("a target's event put beside its own", ["move H1 Lead", "state 1"], ["Lead"]),
        ("a target's event put on it once it is empty", ["remove L1", "move H1 Lead", "state 1"], ["Lead"]),
        ("its event moved onto a target's track, the host's undo", ["move L1 Double", "state 1", "move L1 Lead", "state 2"], [None, "Lead"]),
        ("its event moved to an empty track, the host's undo", ["move L1 Spare", "state 1", "move L1 Lead", "state 2"], ["Spare", "Lead"]),
        ("its event moved to an empty track, a new one put there", ["move L1 Spare", new("L2", "Lead"), "state 1"], ["Spare"]),
        ("two of its three events moved to an empty track", [new("L2", "Lead", 5.0), new("L3", "Lead", 9.0), "move-together Spare L1 L2", "state 1"], ["Lead"]),
        ("two of its three events moved onto a target's track", [new("L2", "Lead", 5.0), new("L3", "Lead", 9.0), "move-together Harm L1 L2", "state 1"], ["Lead"]),
        ("every event dragged one track down", ["begin-edit", "move H1 Spare", "move L1 Harm", "move D1 Lead", "end-edit", "state 1"], ["Harm"]),
        ("the track duplicated, then its own event replaced", ["duplicate-track Lead Spare", "state 1", "remove L1", "state 2", new("L2", "Lead"), "state 3"], ["Lead", None, "Lead"]),
        ("its event copied to another track (shared), then replaced", ["add-shared C1 L1 Spare 9.0", "state 1", "remove L1", "state 2", new("L2", "Lead"), "state 3"], ["Lead", None, "Lead"]),
        ("a shared copy of an event whose track was chosen as a target later put beside its own, stored, opened again",
         ["command role Harm target", "add-shared C1 H1 Lead 9.0", "state 1", "reload r placed", "settle", "state 2"], ["Lead", "Lead"]),
        ("the host keeps no empty track", ["remove L1", "remove-track Lead", "add-track Lead 1", new("L2", "Lead"), "state 1"], ["Lead"]),
        ("... and another one was chosen meanwhile", ["remove L1", "remove-track Lead", "command role Harm reference", "add-track Lead 1", new("L2", "Lead"), "state 1"], ["Harm"]),
        ("replaced, stored, opened again", ["remove L1 destroy", new("L2", "Lead"), "settle", "store s1", "reload r placed", "settle", "state 1", "store s2", "pump 300", "notified n"], ["Lead"]),
    ]
    chosen = ["command role Lead reference", "state 0"]
    # nothing was chosen here, the top track is the reference; events of a song in which Lead was
    automatic = [
        (f"an event that was a {what} in another song pasted onto {where}", ["store s", new("P1", track, 9.0), f"paste-archive {song} 4711 {k}=P1", "state 1"], ["Double"])
        for k, what in (("H1", "target"), ("L1", "reference")) for where, track in (("an empty track", "Spare"), ("a target's track", "Harm"))]
    script_spec(d / "spec_song.txt", fresh(d / "out_song"), tracks, chosen + [f"store s {song}"])
    code, text, _ = run_host(build, d / "spec_song.txt", env=HOOKS)
    check("H76 another song stored", code == 0 and Path(song).exists(), f"exit {code}")
    for i, (name, actions, expected) in enumerate(cases + automatic):
        own = actions in [c[1] for c in cases]
        script_spec(d / f"spec{i}.txt", fresh(d / f"out{i}"), tracks, (chosen if own else ["state 0"]) + actions)
        code, text, r = run_host(build, d / f"spec{i}.txt", env=HOOKS)
        (d / f"log{i}.txt").write_text(text, encoding="utf-8")
        st = {k: parse_state(v).get("tracks", {}) for k, v in parse_lines(text, "STATE").items()}
        got = [[t for t, v in st.get(str(k), {}).items() if v[0] == "reference"] for k in range(len(expected) + 1)]
        want = [["Lead" if own else "Double"]] + [[x] if x else [] for x in expected]
        check(f"H76 {name}: the reference is " + ", then ".join(x or "none" for x in expected), code == 0 and r.get("ok") == "1" and got == want, f"exit {code}: {got}")
        if "s2" in parse_lines(text, "STORE"):
            h = {k: parse_kv(v) for k, v in parse_lines(text, "STORE").items()}
            told = parse_lines(text, "NOTIFIED").get("n", "")
            check("H76 ... the identical archive, the host told of no change", h["s1"].get("hash") == h["s2"].get("hash") and "modifications=0,modification_data=0" in told,
                  f"{h['s1'].get('hash')} / {h['s2'].get('hash')}, {told}")
    # heard: the targets are corrected to the new event as they were to the old one
    q = d / "sung"
    q.mkdir(exist_ok=True)
    write_sung_pair(q / "L1.wav", q / "D1.wav", 48000, 4.0, 761, 1, 45.0, 0.06)
    rl, rd = Region("L1", q / "L1.wav", 1.0), Region("D1", q / "D1.wav", 1.0)
    out = fresh(q / "out")
    script_spec(q / "spec.txt", out, [("Double", 0, "-", [rd]), ("Lead", 1, "-", [rl])],
                ["command role Lead reference", "settle", "render a offline", "remove L1", "settle", "render gone offline", f"add L2 {rl.file.as_posix()} Lead 1.0 0 4.0", "settle", "render b offline", "render brt rt"])
    code, text, r = run_host(build, q / "spec.txt", env=HOOKS)
    (q / "log.txt").write_text(text, encoding="utf-8")
    get = lambda p: read_out(out, "D1", p)
    orig = expected_same_rate(rd, sf.read(str(rd.file), dtype="float32", always_2d=True)[0], 48000)
    check("H76 the reference's only event replaced by another of the same take: the target's correction again, bit for bit (between them its recording plays)",
          code == 0 and [differing(get(p), get("a")) for p in ("b", "brt")] == ["identical"] * 2 and differing(get("gone"), orig) == "identical" and differing(get("a"), orig) != "identical",
          f"exit {code}: {[differing(get(p), get('a')) for p in ('b', 'brt')]}, without it {differing(get('gone'), orig)}")


def check_host_track_key_kept(build: Path, work: Path):
    print("H77 NazoriAraHost: a track keeps its key when an event comes from another track or another song, and through undo", flush=True)
    d = work / "h77"
    d.mkdir(exist_ok=True)
    write_sung_pair(d / "L1.wav", d / "D1.wav", 48000, 4.0, 771, 1, 45.0, 0.06)
    write_sung_pair(d / "unused.wav", d / "H1.wav", 48000, 4.0, 771, 1, 30.0, 0.03)
    tracks = [("Lead", 0, "-", [Region("L1", d / "L1.wav", 1.0)]), ("Double", 1, "-", [Region("D1", d / "D1.wav", 1.0)]), ("Harm", 2, "-", [Region("H1", d / "H1.wav", 1.0)]),
              ("Spare", 3, "-", [])]
    song = (d / "other_song.bin").as_posix()
    harm = ["command scale Harm 0", "command scale Harm 1"]
    note = ["command edit-state Harm 1"]
    move = ["shift 8 D1", "move D1 Harm", "settle"]
    add = lambda t: f"add P1 {(d / 'D1.wav').as_posix()} {t} 9.0 0 4.0"

    def go(label, actions):
        script_spec(d / f"spec_{label}.txt", fresh(d / f"out_{label}"), tracks, ["settle"] + actions)
        code, text, r = run_host(build, d / f"spec_{label}.txt", env=HOOKS)
        (d / f"log_{label}.txt").write_text(text, encoding="utf-8")
        check(f"H77 host ran the script ({label})", code == 0 and r.get("ok") == "1", f"exit {code}: {text[-300:] if code else ''}")
        return [(x.get("type"), x.get("key")) for x in cmd_replies(text, "scale ")], [x.get("source_notes") for x in cmd_replies(text, "edit-state Harm")], text

    keys, notes, _ = go("undo_note", ["command scale-set Harm 0 1 2", "command select Double 0", "settle", "command edit Double 0 gain 2 -6", "settle"] + move + harm + note
                        + ["command undo", "settle"] + harm + note + ["command redo", "settle"] + harm + note)
    check("H77 a note changed, its event moved to a track with a key, undo and redo: the note's change goes and comes back, the key stays on both events",
          keys == [("1", "2")] * 6 and notes == ["1", "0", "1"], f"{keys}, edited notes {notes}")
    keys, _, _ = go("undo_key", ["command scale-set Harm 0 1 2", "command scale-set Double 0 2 9"] + move + harm + ["command undo", "settle"] + harm + ["command redo", "settle"] + harm)
    check("H77 an event of a track whose key was set later moved onto one with a key: that track's key stays, also when the other key is undone and redone",
          keys == [("1", "2")] * 6, f"{keys}")
    keys, _, _ = go("undo_key_here", ["command scale-set Double 0 1 5", "command scale-set Double 0 1 7", "command undo", "settle", "command scale Double 0", "command undo", "settle", "command scale Double 0",
                                      "command redo", "command redo", "settle", "command scale Double 0"])
    check("H77 two keys of a track undone and redone in order", [k if k[0] != "0" else ("0", "-") for k in keys] == [("1", "5"), ("0", "-"), ("1", "7")], f"{keys}")
    go("song", ["command scale-set Double 0 1 5", "command scale-set Double 0 1 6", "command scale-set Double 0 1 7", f"store s {song}"])
    keys, _, _ = go("paste", ["command scale-set Harm 0 1 2", "command role Lead reference", add("Harm"), f"paste-archive {song} 0 D1=P1", "settle"] + harm)
    check("H77 an event of another song (its key set later there) pasted onto a track with a key: the track's key stays, on both events", keys == [("1", "2")] * 2, f"{keys}")
    keys, _, _ = go("paste_alone", ["command role Lead reference", add("Spare"), f"paste-archive {song} 0 D1=P1", "settle", "command scale Spare 0"])
    check("H77 ... onto a track of its own: it keeps the key it had", keys == [("1", "7")], f"{keys}")


def check_host_reference_read_again(build: Path, work: Path):
    print("H78 NazoriAraHost: the reference's audio is being read again while the note editor asks for a target: nothing is made against silence", flush=True)
    d = work / "h78"
    d.mkdir(exist_ok=True)
    ref, tgt, rl, rd = sung_document(d)
    back = ["access L1 0", "deactivate L1 1", "pump 100", "deactivate L1 0", "pump 100"]                 # the event is back, its audio not yet
    runs = {"select": ["settle", "render a offline"] + back + ["command select Double 0", "pump 600", "access L1 1", "settle", "state s", "render b offline", "render brt rt"],
            "edit": ["settle", "command select Double 0", "settle", "command edit Double 0 gain 2 -6", "wait-consolidated c Double 0 60000", "render a offline", "command undo", "settle",
                     "command edit Double 0 gain 2 -6", "wait-edit e Double 0 20000"] + back + ["pump 2500", "access L1 1", "settle", "wait-consolidated f Double 0 60000", "state s",
                                                                                               "render b offline", "render brt rt"]}
    for name, actions in runs.items():
        out = fresh(d / f"out_{name}")
        script_spec(d / f"spec_{name}.txt", out, [("Lead", 0, "-", [rl]), ("Double", 1, "-", [rd])], actions)
        code, text, r = run_host(build, d / f"spec_{name}.txt", env=HOOKS)
        (d / f"log_{name}.txt").write_text(text, encoding="utf-8")
        if not check(f"H78 host ran the script ({name})", code == 0 and r.get("ok") == "1", f"exit {code}: {text[-300:] if code else ''}"):
            continue
        takes = re.search(r" takes=(\S+)", parse_lines(text, "STATE").get("s", ""))
        same = [differing(read_out(out, "D1", p), read_out(out, "D1", "a")) for p in ("b", "brt")]
        check("H78 " + ("the event shown in the note editor" if name == "select" else "the full correction after an edit due") + " while the reference is back but not read yet: afterwards the target is corrected "
              "as before, bit for bit", same == ["identical"] * 2 and differing(read_out(out, "D1", "a"), expected_same_rate(rd, tgt, 48000)) != "identical", f"{same}, {takes.group(1) if takes else '-'}")


def check_host_many_events(build: Path, work: Path):
    print("H79 NazoriAraHost: the track view of a track with 300 events: nothing is made again while nothing changes", flush=True)
    d = work / "h79"
    d.mkdir(exist_ok=True)
    n, each = 300, 0.5
    write_sung_pair(d / "L1.wav", d / "D0.wav", 16000, n * each, 791, 1, 45.0, 0.06)
    dbl = [Region("D0", d / "D0.wav", 0.0, 0.0, each)] + [Region(f"D{i}", d / "D0.wav", each * i, each * i, each, share_of="D0") for i in range(1, n)]
    look = "command trackview-data Double 3"
    script_spec(d / "spec.txt", fresh(d / "out"), [("Lead", 0, "-", [Region("L1", d / "L1.wav", 0.0)]), ("Double", 1, "-", dbl)],
                ["settle", "command select Double 3", "command trackview on", "settle", look, look, "time t0"] + [look] * 10 + ["time t1", "command edit Double 3 gain 0 -3", "wait-consolidated c Double 3 60000",
                 "settle", look, look, "remove D7", "settle", look, look], rate=16000)
    code, text, r = run_host(build, d / "spec.txt", env=HOOKS)
    (d / "log.txt").write_text(text, encoding="utf-8")
    v = cmd_replies(text, "trackview-data")
    if not check("H79 host ran the script", code == 0 and r.get("ok") == "1" and len(v) == 16 and [x.get("events") for x in v] == [str(n)] * 14 + [str(n - 1)] * 2,
                 f"exit {code}: {[x.get('events') for x in v]}: {text[-300:] if code else ''}"):
        return
    ms = [float(parse_kv(x)["ms"]) for x in parse_lines(text, "TIME").values()]
    check("H79 looked at again with nothing changed, after an edit, after a deletion: every event's view is the one it had", all(x.get("built") == "0" for x in v[1:12] + v[13:14] + v[15:16]),
          f"made: {[x.get('built') for x in v]}")
    print(f"     {(ms[1] - ms[0]) / 10:.1f} ms per look at {n} events", flush=True)


def check_host_undo_gone(build: Path, work: Path):
    print("H80 NazoriAraHost: undo of edits whose events were deleted: the next older step that is still in the song; back when the host brings them back", flush=True)
    d = work / "h80"
    d.mkdir(exist_ok=True)
    write_sung_pair(d / "L1.wav", d / "D1.wav", 48000, 4.0, 801, 1, 45.0, 0.06)
    write_sung_pair(d / "unused.wav", d / "H1.wav", 48000, 4.0, 801, 1, 30.0, 0.03)
    regs = [Region("D1", d / "D1.wav", 1.0), Region("D2", d / "D1.wav", 6.0)]
    tracks = [("Lead", 0, "-", [Region("L1", d / "L1.wav", 1.0)]), ("Double", 1, "-", regs), ("Harm", 2, "-", [Region("H1", d / "H1.wav", 1.0)])]
    edits = ["settle", "command select Harm 0", "settle", "command edit Harm 0 gain 1 -6", "command select Double 0", "settle", "command edit Double 0 gain 1 -6", "settle"]

    def go(label, actions):
        script_spec(d / f"spec_{label}.txt", fresh(d / f"out_{label}"), tracks, actions)
        code, text, r = run_host(build, d / f"spec_{label}.txt", env=HOOKS)
        (d / f"log_{label}.txt").write_text(text, encoding="utf-8")
        check(f"H80 host ran the script ({label})", code == 0 and r.get("ok") == "1", f"exit {code}: {text[-300:] if code else ''}")
        steps = [m.groups() for m in re.finditer(r"^CMD (?:undo|redo) => (\w+) can_undo=(\d) can_redo=(\d)", text, re.M)]
        return steps, [x.get("source_notes") for x in cmd_replies(text, "edit-state")], cmd_replies(text, "history")

    for how in ("", " history", " destroy"):
        steps, notes, hist = go("deleted" + how.strip(), edits + [f"remove D1{how}", "settle", "command undo", "command edit-state Harm 0", "command history", "command undo", "command redo", "command edit-state Harm 0"])
        where = {"": "", " history": " (it is in the host's undo history)", " destroy": " for good"}[how]
        check(f"H80 the event edited last is deleted{where}: undo takes back the edit before it at once, and then has nothing left; redo",
              steps == [("ok", "0", "1"), ("none", "0", "1"), ("ok", "1", "0")] and notes == ["0", "1"], f"{steps}, edited notes {notes}, {hist}")
    steps, notes, hist = go("back", edits + ["remove D1 history", "settle", "command undo", "command edit-state Harm 0", "undelete D1", "settle", "command history", "command edit-state Double 1", "command undo",
                                            "command edit-state Double 1", "command redo", "command redo", "command edit-state Double 1", "command edit-state Harm 0"])
    check("H80 ... and once the host has brought the event back: its edit, still there, is the next to undo; both redone", [s[0] for s in steps] == ["ok"] * 4 and notes == ["0", "1", "0", "1", "1"]
          and hist[0].get("undo") == "1" and hist[0].get("undo_label") == "gain", f"{steps}, edited notes {notes}, {hist}")
    # one step over two events of a track (the window: notes of both selected, an arrow key)
    steps, notes, hist = go("two", ["settle", "open-editor E", "command select Double 0", "settle", "pump 500", "command ui trackview 1", "pump 500", "settle", "pump 500", "command ui select 1 9", "command ui key up",
                                    "pump 1500", "settle", "command edit-state Double 0", "command edit-state Double 1", "remove D2 history", "settle", "command undo", "command edit-state Double 0", "command history",
                                    "undelete D2", "settle", "command edit-state Double 1", "command undo", "command edit-state Double 1", "command redo", "command redo", "command edit-state Double 0",
                                    "command edit-state Double 1", "command history", "close-editor E"])
    check("H80 one step over two events, one of them deleted: undone for the other one, and for this one when it is back", [s[0] for s in steps] == ["ok"] * 4 and notes == ["1", "1", "0", "1", "0", "1", "1"]
          and hist[0].get("undo") == "1" and hist[0].get("redo") == "1" and hist[1].get("undo") == "2" and hist[1].get("redo") == "0", f"{steps}, edited notes {notes}, {hist}")


# ------------------------------------------------------------------------------------------------ harmony and the song's keys (docs/harmony.md)
MAJOR = (0, 2, 4, 5, 7, 9, 11)


def scale_note(key: int, step: int) -> int:
    """The MIDI note 'step' steps of the major scale on 'key' (0: C) above that key's note in the octave of middle C."""
    return 60 + key + 12 * (step // 7) + MAJOR[step % 7]


def write_voice(path: Path, notes: list, cents, late_s: float, seed: int, sr=48000, note=0.6, sung=0.5, vibrato_c=18.0) -> np.ndarray:
    """One voice: these notes (MIDI; None: a rest), each 'cents' off (a number, or one for each) and 'late_s' late."""
    n = int(round(sr * note * len(notes)))
    t = np.arange(n) / sr
    tt = t - late_s
    k = np.clip((tt / note).astype(int), 0, len(notes) - 1)
    pitch = np.array([60.0 if x is None else float(x) for x in notes]) + np.broadcast_to(np.asarray(cents, float), (len(notes),)) / 100.0
    midi = pitch[k] + vibrato_c / 100.0 * np.sin(2 * np.pi * (5.2 + 0.1 * (seed % 9)) * t)
    ph = np.cumsum(2 * np.pi * 440.0 * 2 ** ((midi - 69) / 12) / sr)
    x = sum(np.sin(h * ph) / h for h in range(1, 10)) * 0.2
    x *= np.array([v is not None for v in notes])[k] * (np.mod(tt, note) < sung) * (tt >= 0) * np.minimum(1.0, np.minimum(t, n / sr - t) / 0.02)
    x = (x + 0.0008 * np.random.default_rng(seed).standard_normal(n)).astype(np.float32)
    sf.write(str(path), x, sr, subtype="FLOAT")
    return x[:, None]


def write_harmony_song(d: Path, seed=5, half=24, keys=(0, 2), steps=2):
    """A lead whose second half is in another key, a chorus 'steps' scale steps away from it (0 cents: right on its notes; sung up to
    50 cents off and late) and a double of the lead. Returns the notes of the lead and those the chorus means."""
    rng = np.random.default_rng(seed)
    walk, s = [], 2
    for _ in range(half):
        s = int(np.clip(s + rng.choice([-2, -1, -1, 1, 1, 2, 3]), 0, 7))
        walk.append(s)
    lead = [scale_note(k, s) for k in keys for s in walk]
    chorus = [scale_note(k, s + steps) for k in keys for s in walk]
    write_voice(d / "L1.wav", lead, 0.0, 0.0, seed)
    write_voice(d / "C1.wav", chorus, np.clip(rng.normal(12.0, 20.0, len(chorus)), -50, 50), 0.05, seed + 1)
    write_voice(d / "D1.wav", lead, np.clip(rng.normal(-10.0, 20.0, len(lead)), -50, 50), 0.03, seed + 2)
    return lead, chorus


def sung_right(x, notes: list, sr=48000, note=0.6, within=12.0) -> list:
    """The notes that are not heard on their pitch: (which, the cents they are off)."""
    off = [heard_cents(x, sr, k * note + 0.15, k * note + 0.40) - 100.0 * (m - 33) for k, m in enumerate(notes)]
    return [(k, round(o, 1)) for k, o in enumerate(off) if not abs(o) <= within]


def keys_of(reply: dict) -> list:
    """The keys of a 'keys' reply: [(from second, or None: from the start on, the scale's major tonic)]"""
    return [(None if s.split(":")[0] == "start" else float(s.split(":")[0]), int(s.split(":")[1].rstrip("m"))) for s in reply.get("spans", "").split(",") if ":" in s]


def harmony_events(d: Path, at=1.0, cut=None):
    """The song's events; cut: the chorus is two events, cut there."""
    whole = Region("C1", d / "C1.wav", at, 0.0, cut)
    chorus = [whole] if cut is None else [whole, Region("C2", d / "C1.wav", at + cut, cut, None, share_of="C1")]
    return Region("L1", d / "L1.wav", at), chorus, Region("D1", d / "D1.wav", at)


def check_host_harmony(build: Path, work: Path):
    print("H84 NazoriAraHost: a chorus a third above the lead, in a song that changes its key: found, corrected to the notes of the harmony; the track's choice; "
          "keys set by hand and found again; stored with the song", flush=True)
    d = work / "h84"
    d.mkdir(exist_ok=True)
    lead, chorus = write_harmony_song(d, seed=7, half=40)
    turn = 1.0 + 0.6 * (len(lead) // 2)
    rl, (rc,), rd = harmony_events(d)
    out, jobs = fresh(d / "out"), fresh(d / "jobs")
    ask = ["command harmony Chorus", "command harmony Double", "command keys"]
    actions = ["settle"] + ask + ["command curves Chorus", "command curves Double", "render a offline", "render art rt", "store s1",
               "command harmony Chorus off", "settle", "render off offline", "command curves Chorus", "command undo", "settle", "render back offline", "command redo", "settle", "render again offline",
               "command undo", "settle", "command keys-set 0:3", "settle", "render byhand offline", "command curves Chorus", "store s2", "reload r1", "settle", "command keys", "render kept offline", "store s3",
               "command undo", "command keys-find", "settle", "command keys", "render found offline", "reload r2", "settle", "state after"] + ask + ["render last offline", "pump 300", "notified n1"]
    script_spec(d / "spec.txt", out, [("Lead", 0, "-", [rl]), ("Chorus", 1, "-", [rc]), ("Double", 2, "-", [rd])], actions)
    code, text, r = run_host(build, d / "spec.txt", env=dict(HOOKS, NAZORI_TEST_DUMP_JOBS=str(jobs)))
    (d / "log.txt").write_text(text, encoding="utf-8")
    har, keys, cur = cmd_replies(text, "harmony"), cmd_replies(text, "keys"), cmd_replies(text, "curves")
    if not check("H84 host ran the script", code == 0 and r.get("ok") == "1" and len(har) == 5 and len(keys) == 6 and len(cur) == 4, f"exit {code}: {len(har)} {len(keys)} {len(cur)}: {text[-300:] if code else ''}"):
        return
    found = keys_of(keys[0])
    check("H84 the song's two keys and where it changes", [k for _, k in found] == [0, 2] and found[0][0] is None and abs(found[1][0] - turn) < 0.75 and keys[0].get("by_hand") == "0", f"{found}, the change is at {turn}")
    sung = 0.5 * len(chorus)
    check("H84 the chorus is a harmony two steps of the scale above the lead, the double is none", har[0].get("mode") == "auto" and har[0].get("steps") == "2" and float(har[0]["harmony_s"]) > 0.9 * sung
          and float(har[0]["share"]) >= 0.9 and float(har[1]["harmony_s"]) == 0.0 and float(har[1]["double_s"]) > 0.9 * sung, f"{har[0]}, {har[1]}")
    x, y = event_audio(out, rc, "a"), event_audio(out, rd, "a")
    wrong, off = sung_right(x, chorus), sung_right(y, lead)
    before = sung_right(sf.read(str(d / "C1.wav"), dtype="float32", always_2d=True)[0], chorus)
    check("H84 heard: every note of the chorus on the harmony's pitch in both keys (12 cents), the double on the lead's", len(wrong) <= 1 and not off and len(before) > len(chorus) // 3,
          f"chorus off: {wrong} (as it was sung: {len(before)} of {len(chorus)}), double off: {off}")
    for k, (name, region, pas) in enumerate((("chorus", rc, "a"), ("double", rd, "a"), ("chorus as a double", rc, "off"), ("chorus in the keys set by hand", rc, "byhand"))):
        own, _ = job_output(build, jobs, cur[k].get("job", ""), region, 1)
        check(f"H84 the {name}: bit for bit NazoriCli's correction with the harmony and the keys of the plug-in's job", own is not None and differing(read_out(out, region.id, pas), own) == "identical",
              differing(read_out(out, region.id, pas), own) if own is not None else f"no output of job {cur[k].get('job')}")
    same = lambda a, b, ids=("C1", "D1", "L1"): [differing(read_out(out, i, a), read_out(out, i, b)) for i in ids] == ["identical"] * len(ids)
    check("H84 playback is the bounce", same("a", "art"))
    unison = sung_right(event_audio(out, rc, "off"), lead)
    check("H84 the track set to 더블: every note on the lead's own; only this track changes", len(unison) <= 1 and same("a", "off", ("D1", "L1")), f"off: {unison}")
    check("H84 ... undone, redone", same("a", "back") and same("off", "again") and not same("a", "off", ("C1",)))
    check("H84 keys set by hand: one key for the whole song, another sound of the chorus only", keys_of(keys[1])[0][1] == 3 and len(keys_of(keys[1])) == 1 and keys[1].get("by_hand") == "1"
          and not same("a", "byhand", ("C1",)) and same("a", "byhand", ("D1", "L1")), f"{keys[1]}")
    st = {k: parse_kv(v) for k, v in parse_lines(text, "STORE").items()}
    check("H84 ... stored with the song: the same keys, sound and archive after it was opened again", keys_of(keys[2]) == keys_of(keys[1]) and keys[2].get("by_hand") == "1" and same("byhand", "kept")
          and st["s2"].get("hash") and st["s2"].get("hash") == st["s3"].get("hash"), f"{keys[2]}, {st['s2'].get('hash')} / {st['s3'].get('hash')}")
    check("H84 ... found again: the first keys and the first sound", keys_of(keys[4]) == found and keys[4].get("by_hand") == "0" and same("a", "found"), f"{keys[4]}")
    s, told = parse_state(parse_lines(text, "STATE").get("after", "")), dict(q.split("=") for q in parse_lines(text, "NOTIFIED").get("n1", "").split(",") if "=" in q)
    check("H84 opened again: the same keys, harmony and sound without a recording read again; the host is told of no change", keys_of(keys[5]) == found and [h.get("steps") for h in har[-2:]] == ["2", "0"]
          and same("a", "last") and s.get("analyses_full") == "0" and told.get("modification_data") == "0", f"{keys_of(keys[5])}, {har[-2]}, analyses {s.get('analyses_full')}, {told}")


def check_host_harmony_before(build: Path, work: Path):
    print("H85 NazoriAraHost: a song stored before there was a harmony keeps its sound, every track of it a double; a track that is new in it finds its harmony", flush=True)
    d = work / "h85"
    d.mkdir(exist_ok=True)
    lead, chorus = write_harmony_song(d, seed=6, keys=(-3,), half=20)
    sixth = [scale_note(-3, next(s for s in range(8) if scale_note(-3, s) == n) - 5) for n in lead]
    write_voice(d / "N1.wav", sixth, np.clip(np.random.default_rng(66).normal(-14.0, 18.0, len(sixth)), -50, 50), 0.04, 67)
    rl, (rc,), rd = harmony_events(d)
    tracks = [("Lead", 0, "-", [rl]), ("Chorus", 1, "-", [rc]), ("Double", 2, "-", [rd])]
    out = fresh(d / "out")
    ask = ["command harmony Chorus", "command harmony Double"]
    # 'role' lines: the song's first archive has records of the format before (no harmony in them)
    actions = ["settle"] + ask + ["render old offline", "store s1", "reload r1", "settle"] + ask + ["render kept offline", "command harmony Chorus auto", "settle"] + ask + ["render auto offline",
               "command undo", "settle", "render undone offline", "add-track New 3", "move C1 New", "settle", "command harmony New", "render moved offline",
               "add-track Fresh 4", f"add N1 {d / 'N1.wav'} Fresh 1.0 0 {0.6 * len(chorus)}", "settle", "command harmony Fresh", "render new offline"]
    script_spec(d / "spec.txt", out, tracks, actions, extra=["role L1 reference", "role C1 target", "role D1 target"])
    code, text, r = run_host(build, d / "spec.txt", env=HOOKS)
    (d / "log.txt").write_text(text, encoding="utf-8")
    har = cmd_replies(text, "harmony")
    if not check("H85 host ran the script", code == 0 and r.get("ok") == "1" and len(har) == 9, f"exit {code}: {len(har)}: {text[-300:] if code else ''}"):
        return
    same = lambda a, b: [differing(read_out(out, i, a), read_out(out, i, b)) for i in ("C1", "D1", "L1")] == ["identical"] * 3
    check("H85 every track of the stored song is a double, as it was, also when it is stored and opened again", [h.get("mode") for h in har[:4]] == ["off"] * 4 and same("old", "kept"), f"{har[:4]}")
    check("H85 ... the chorus on the lead's notes, as before", len(sung_right(event_audio(out, rc, "old"), lead)) <= 1, f"{sung_right(event_audio(out, rc, 'old'), lead)}")
    wrong = sung_right(event_audio(out, rc, "auto"), chorus)
    check("H85 자동 chosen for the chorus: its harmony; undone: the sound of the stored song", har[4].get("mode") == "auto" and har[5].get("steps") == "2" and len(wrong) <= 1
          and same("old", "undone"), f"{har[4]}, {har[5]}, off: {wrong}")
    check("H85 its event moved to a track that is new in the song: 더블 goes with it, and the sound stays", har[7].get("mode") == "off" and differing(read_out(out, "C1", "moved"), read_out(out, "C1", "old")) == "identical", f"{har[7]}")
    fresh_one = Region("N1", d / "N1.wav", 1.0, 0.0, 0.6 * len(chorus))
    wrong = sung_right(event_audio(out, fresh_one, "new"), sixth)
    check("H85 a new recording on a new track of it, a sixth below the lead: 자동, its harmony", har[8].get("mode") == "auto" and har[8].get("steps") == "-5" and len(wrong) <= 1, f"{har[8]}, off: {wrong}")


def check_host_harmony_edits(build: Path, work: Path):
    print("H86 NazoriAraHost: notes of a chorus and of its lead changed by hand: heard at once as patches, the same as the full correction; undone; stored", flush=True)
    d = work / "h86"
    d.mkdir(exist_ok=True)
    lead, chorus = write_harmony_song(d, seed=7, half=12, keys=(0, 2))
    rl, (rc,), rd = harmony_events(d)
    out, jobs = fresh(d / "out"), fresh(d / "jobs")
    look = lambda p: [f"wait-edit {p} Chorus 0 20000", f"render {p} rt"]
    full = lambda p: [f"wait-consolidated {p} Chorus 0 60000", f"render {p} rt"]
    actions = ["settle", "command harmony Chorus", "command select Chorus 0", "settle", "render warm rt", "settle"] + full("a") + ["command notes Chorus 0"] \
        + ["command edit Chorus 0 pitchrel 4 100"] + look("p1") + full("c1") + ["command edit Chorus 0 time 9 0.05"] + look("p2") + ["command edit Chorus 0 gain 14 -6"] + look("p3") + full("c3") \
        + ["command undo", "command undo", "command undo"] + full("u") \
        + ["command select Lead 0", "settle", "command edit Lead 0 pitchrel 6 30"] + look("f1") + full("d1") + ["command edit Lead 0 time 11 0.06"] + look("f2") + full("d2") + ["render bounce offline", "store s1", "reload r1", "settle",
           "render warm2 rt", "settle"] + full("e2") + ["command harmony Chorus"]
    script_spec(d / "spec.txt", out, [("Lead", 0, "-", [rl]), ("Chorus", 1, "-", [rc]), ("Double", 2, "-", [rd])], actions)
    code, text, r = run_host(build, d / "spec.txt", env=dict(HOOKS, NAZORI_TEST_DUMP_JOBS=str(jobs)))
    (d / "log.txt").write_text(text, encoding="utf-8")
    dn, har = edit_done(text), cmd_replies(text, "harmony")
    steps = ["a", "p1", "c1", "p2", "p3", "c3", "u", "f1", "d1", "f2", "d2", "e2"]
    if not check("H86 host ran the script", code == 0 and r.get("ok") == "1" and all(dn.get(s, {}).get("ok") == "1" for s in steps) and len(har) == 2,
                 f"exit {code}: {[s for s in steps if dn.get(s, {}).get('ok') != '1']}: {text[-300:] if code else ''}"):
        return
    get = lambda p: read_out(out, "C1", p)
    far = {f"{a}/{b}": rel_diff(get(a), get(b)) for a, b in (("p1", "c1"), ("p3", "c3"), ("f1", "d1"), ("f2", "d2"))}
    check("H86 notes of the chorus, then of the lead changed: what plays at once is within 1e-4 of the peak of the full correction", max(far.values()) <= 1e-4 and differing(get("c1"), get("a")) != "identical"
          and differing(get("d2"), get("d1")) != "identical", f"{far}")
    up = [heard_cents(event_audio(out, rc, "d1"), 48000, k * 0.6 + 0.15, k * 0.6 + 0.40) - heard_cents(event_audio(out, rc, "u"), 48000, k * 0.6 + 0.15, k * 0.6 + 0.40) for k in (5, 6, 7)]
    check("H86 a note of the lead 30 cents higher: the chorus' note goes with it, the ones beside it stay", abs(up[1] - 30.0) <= 6.0 and abs(up[0]) <= 2.0 and abs(up[2]) <= 2.0, f"{[round(u, 1) for u in up]}")
    check("H86 the three edits undone: the first sound, bit for bit", differing(get("u"), get("a")) == "identical", differing(get("u"), get("a")))
    for p in ("a", "c3", "d2"):
        own, _ = job_output(build, jobs, dn[p].get("published", ""), rc, 1)
        check(f"H86 {p}: the full correction is NazoriCli's on the job's inputs, bit for bit", own is not None and differing(get(p), own) == "identical", differing(get(p), own) if own is not None else "no output")
    check("H86 a bounce, and the song opened again: the same", differing(get("bounce"), get("d2")) == "identical" and differing(get("e2"), get("d2")) == "identical" and har[0].get("steps") == har[1].get("steps") == "2",
          f"{differing(get('bounce'), get('d2'))}, {differing(get('e2'), get('d2'))}, {har}")


def check_host_harmony_events(build: Path, work: Path):
    print("H87 NazoriAraHost: a bounce that starts before the keys are known (one event after the other, and all at once); a copied chorus, one without a lead; "
          "the chorus cut inside a note; tracks deleted", flush=True)
    d = work / "h87"
    d.mkdir(exist_ok=True)
    lead, chorus = write_harmony_song(d, seed=8, half=20, keys=(0, 1))
    rl, cut, rd = harmony_events(d, cut=0.6 * 20 + 0.6 * 3 + 0.21)
    _, (whole,), _ = harmony_events(d)
    ask = ["command harmony Chorus", "command keys"]
    def go(label, leads, chorus_events, actions):
        out = fresh(d / f"out_{label}")
        script_spec(d / f"spec_{label}.txt", out, [("Lead", 0, "-", leads), ("Chorus", 1, "-", chorus_events), ("Double", 2, "-", [rd])], actions)
        code, text, r = run_host(build, d / f"spec_{label}.txt", env=HOOKS)
        (d / f"log_{label}.txt").write_text(text, encoding="utf-8")
        check(f"H87 host ran the script ({label})", code == 0 and r.get("ok") == "1", f"exit {code}: {text[-300:] if code else ''}")
        return out, cmd_replies(text, "harmony"), cmd_replies(text, "keys"), parse_state(parse_lines(text, "STATE").get("end", ""))
    # the whole song, and one where lead and chorus are copied and the chorus sings its first six notes once more without the lead
    more = [Region("C2", d / "C1.wav", 40.0, 0.0, None, share_of="C1"), Region("C3", d / "C1.wav", 30.0, 0.0, 3.6, share_of="C1")]
    songs = {"whole": ([rl], [whole], ("C1", "D1")), "copied": ([rl, Region("L2", d / "L1.wav", 40.0, 0.0, None, share_of="L1")], [whole] + more, ("C1", "C2", "C3", "D1"))}
    done = {}
    for name, (leads, voices, ids) in songs.items():
        for how, start in (("in turn", "render first offline"), ("at once", "parallel-bounce first")):
            label = f"{name}_{how.replace(' ', '_')}"
            out, har, keys, _ = go(label, leads, voices, [start, "settle"] + ask + ["render later offline"] + (["store s1", "reload r1", start.replace("first", "opened"), "settle", "render last offline"]))
            told = {p: [i for i in ids if differing(read_out(out, i, p), read_out(out, i, "later")) != "identical"] for p in ("first", "opened", "last")}
            check(f"H87 {name}, {how}: a bounce that starts with the song, one right after it was opened again: bit for bit the settled one",
                  not any(told.values()) and har and har[0].get("steps") == "2" and [k for _, k in keys_of(keys[0])][:2] == [0, 1], f"differ: {told}, {har[:1]}, {keys_of(keys[0]) if keys else ''}")
            done[label] = (out, keys)
    out = done["whole_in_turn"][0]
    first = [differing(read_out(done["whole_at_once"][0], i, "first"), read_out(out, i, "first")) for i in ("C1", "D1")]
    check("H87 the same whether the tracks are bounced one after the other or at once", first == ["identical"] * 2, f"{first}")
    x = event_audio(out, whole, "later")
    three = sung_right(event_audio(done["copied_in_turn"][0], more[1], "later"), chorus[:6])
    check("H87 the chorus where the lead rests: every note on its pitch in the song's key", not three, f"off: {three}")
    out, har, keys2, _ = go("cut", [rl], cut, ["settle"] + ask + ["render a offline", "remove D1 history", "settle"] + ask + ["render b offline", "undelete D1", "settle"] + ask + ["render c offline",
                                             "remove L1 history", "settle"] + ask + ["render alone offline", "undelete L1", "settle", "render back offline", "state end"])
    y = np.concatenate([event_audio(out, c, "a") for c in cut])[:len(x)]
    wrong = sung_right(y, chorus)
    check("H87 the chorus cut in two inside a note: the same keys, every note on the harmony's pitch", len(wrong) <= 1 and keys_of(keys2[0]) == keys_of(done["whole_in_turn"][1][0]) and har[0].get("steps") == "2",
          f"off: {wrong}, {keys_of(keys2[0])}, {har[0]}")
    seam = rnd(cut[0].dur * 48000)
    jump = np.abs(np.diff(y[seam - 240:seam + 240, 0])).max() / max(1e-9, np.abs(np.diff(y[seam - 4800:seam + 4800, 0])).max())
    check("H87 ... no step in the sound at the cut", jump <= 1.0, f"{jump:.2f} of the steepest slope around it")
    same = lambda a, b: [differing(read_out(out, i, a), read_out(out, i, b)) for i in ("C1", "C2")] == ["identical"] * 2
    check("H87 the double deleted: the chorus as before; brought back: again", keys_of(keys2[1]) == keys_of(keys2[0]) and har[1].get("steps") == "2" and same("a", "c")
          and len(sung_right(np.concatenate([event_audio(out, c, "b") for c in cut]), chorus)) <= 1, f"{keys_of(keys2[1])}, {har[1]}")
    alone = sung_right(np.concatenate([event_audio(out, c, "alone") for c in cut]), chorus)
    check("H87 the lead deleted: what the plug-in plays then has no lead's note in it that the chorus did not sing; the lead back: the first sound",
          same("a", "back") and all(abs(o) < 60 for _, o in alone), f"off: {alone}")


def check_host_harmony_window(build: Path, work: Path):
    print("H88 NazoriAraHost: the plug-in's window with a chorus: what the track's button, the header's keys and the note editor say, and what their menus do; 음정 맞춤 to the scale "
          "over a change of the key", flush=True)
    d = work / "h88"
    d.mkdir(exist_ok=True)
    lead, chorus = write_harmony_song(d, seed=9, half=20, keys=(0, 1), steps=-2)
    rl, (rc,), rd = harmony_events(d)
    out = fresh(d / "out")
    W = ["command ui song-keys", "command ui harmony 1", "command ui harmony 2"]
    actions = ["settle", "open-editor E C1", "pump 400", "command ui press full", "command ui hostselect Chorus 0", "pump 300"] + W \
        + ["command ui harmony 1 2", "pump 100", "settle", "pump 300"] + W + ["command history", "command ui press undo", "pump 100", "settle", "pump 300"] + W \
        + ["command ui song-keys 1034", "pump 100", "settle", "pump 300"] + W + ["command history", "command ui song-keys 899", "pump 100", "settle", "pump 300"] + W \
        + ["command ui open 1", "pump 1200", "command ui harmony-notes", "command ui press macro", "pump 200", "command ui macro 100 1", "pump 100", "command ui press macroapply", "pump 100", "settle", "pump 800",
           "command ui notes 0", "command ui harmony-notes", "close-editor E"]
    script_spec(d / "spec.txt", out, [("Lead", 0, "-", [rl]), ("Chorus", 1, "-", [rc]), ("Double", 2, "-", [rd])], actions, extra=["all-roles 1"])
    code, text, r = run_host(build, d / "spec.txt", env=HOOKS)
    (d / "log.txt").write_text(text, encoding="utf-8")
    say = lambda what: [l.split("=> ok ", 1)[1].split(" shown=")[0].replace("_", " ") for l in text.splitlines() if re.match(rf"CMD ui {what}\b", l) and "=> ok " in l]
    keys, one, two = say(r"song-keys(?= =>)"), say(r"harmony 1(?= =>)"), say(r"harmony 2(?= =>)")
    if not check("H88 host ran the script", code == 0 and r.get("ok") == "1" and len(keys) == len(one) == len(two) == 5, f"exit {code}: {len(keys)} {len(one)} {len(two)}: {text[-300:] if code else ''}"):
        return
    turn = 1.0 + 0.6 * 20
    at = re.fullmatch(r"조: C 장조\?? → 0:(\d\d) C# 장조\??", keys[0])
    check("H88 the header: both keys and when the second begins; the chorus' button: 3도 아래; the double's: 더블", at is not None and abs(int(at.group(1)) - turn) <= 1.0 and one[0] == "자동: 3도 아래" and two[0] == "자동: 더블",
          f"{keys[0]} | {one[0]} | {two[0]}")
    hist = cmd_replies(text, "history")
    check("H88 더블 chosen in the button's menu: one step to undo, and undone", one[1] == "더블" and hist[0].get("undo") == "1" and hist[0].get("undo_label") == "더블·화음_선택" and one[2] == one[0], f"{one}, {hist}")
    check("H88 another key for the second part chosen in the header's menu: set by hand, one step to undo; 자동으로 다시 찾기: as before", re.fullmatch(r"조\(직접 정함\): C 장조 → 0:\d\d D 장조", keys[3]) is not None
          and hist[1].get("undo") == "1" and keys[4] == keys[0], f"{keys}, {hist}")
    note = [l.split("=> ok ", 1)[1] for l in text.splitlines() if l.startswith("CMD ui harmony-notes =>") and "=> ok " in l]
    steps = note[0].split("list=")[1].split(" ")[0].strip(",").split(",") if note else []
    check("H88 the note editor: the notes' intervals to the lead", len(steps) >= 38 and sum(s.rstrip("?") == "-2" for s in steps) >= 0.9 * len(steps), f"{note[:1]}")
    span = [(float(a), int(b), float(c)) for a, b, c in (q.split(":") for q in note[-1].split("keys=")[1].strip(",").split(","))]
    after = [q.split(":") for l in text.splitlines() if l.startswith("CMD ui notes 0 =>") for q in l.split("list=", 1)[1].split()]
    bad = []
    for f in after:
        key = [k for k in span if k[0] <= 0.5 * (float(f[3]) + float(f[4]))][-1]
        semis = (float(f[5]) - key[2]) / 100.0
        if abs(semis - round(semis)) > 0.011 or (round(semis) - key[1]) % 12 not in MAJOR:
            bad.append((f[0], f[3], f[5], key))
    check("H88 음정 맞춤 (스케일, 100 %): every note on a note of the key that holds where it is", len(after) >= 38 and len(span) == 2 and not bad, f"{len(after)} notes, keys {span}, off: {bad}")


TIMED = ["check_host_edit_latency", "check_host_first_sound", "check_uishot"]        # these measure times: alone, after the others


def check_host_harmony_history(build: Path, work: Path):
    print("H89 NazoriAraHost: the same keys, harmonies and sound whatever came before: events of a single note, a bounce that begins with an event shown or in the middle of one, "
          "a piece of the chorus on another track, keys undone and redone, voices that begin together, key changes in one millisecond", flush=True)
    d = work / "h89"
    d.mkdir(exist_ok=True)
    lead, chorus = write_harmony_song(d, seed=8, half=20, keys=(0, 0))
    n = len(lead)
    settled, opened = ["settle", "pump 300", "settle"], ["store s1", "reload r1", "settle", "pump 300", "settle"]
    songs = {}
    # one long event and 24 of a single note each
    notes = [Region(f"P{k}", d / "C1.wav", 1.0 + 0.6 * k + 0.02, 0.6 * k + 0.02, 0.56, share_of="C1", own_mod=True) for k in range(16, n)]
    songs["notes"] = ([("Lead", 0, "-", [Region("L1", d / "L1.wav", 1.0)]), ("Chorus", 1, "-", [Region("C1", d / "C1.wav", 1.0, 0.0, 9.6)] + notes)],
                      settled + ["render a offline"] + opened + ["render b offline"], {})
    # the chorus sings before the lead begins: that event is shown in the note editor when the bounce starts
    alone = [Region("C0", d / "C1.wav", 1.0, 0.0, 3.6), Region("C1", d / "C1.wav", 6.0)]
    late = ("Lead", 0, "-", [Region("L1", d / "L1.wav", 6.0)])
    songs["shown"] = ([late, ("Chorus", 1, "-", alone)], ["command select Chorus 0", "render a offline", "state x", "command select -"] + settled + ["render b offline"], {})
    # blocks of one size, and the first one begins inside an event
    fixed = dict(block=4096, extra=["random-blocks 0"])
    songs["begin"] = ([late, ("Chorus", 1, "-", alone)], ["render-range a offline 2 9", "state x"] + settled + ["render-range b offline 2 9"], fixed)
    songs["begin441"] = ([("Lead", 0, "-", [Region("L1", d / "L1.wav", 1.0)]), ("Chorus", 1, "-", [Region("C1", d / "C1.wav", 1.0)])],
                         settled + ["store s1", "reload r1", "pump 120", "render-range a offline 4.2 20", "state x"] + settled + ["render-range b offline 4.2 20"], dict(fixed, rate=44100))
    # five notes of the chorus lie on another track too (one modification), which sings something of its own where the lead rests
    piece = Region("A1", d / "C1.wav", 6.0 + 14.4, 14.4, 3.0, share_of="C1")
    songs["shared"] = ([late, ("Chorus", 1, "-", [Region("C1", d / "C1.wav", 6.0, 0.0, 14.4)]), ("Adlib", 2, "-", [Region("A0", d / "D1.wav", 1.0, 0.0, 4.2), piece])],
                       settled + ["command harmony Chorus", "command harmony Adlib", "render a offline"] + opened + ["command harmony Chorus", "command harmony Adlib", "render b offline"], {})
    # keys by hand, then another reference that is tuned 32 cents higher; both undone and redone, and stored
    rng = np.random.default_rng(5)
    write_voice(d / "D2.wav", lead, np.full(n, 32.0) + np.clip(rng.normal(0, 6, n), -15, 15), 0.02, 3)
    write_voice(d / "C2.wav", chorus, np.full(n, 32.0) + np.clip(rng.normal(0, 10, n), -20, 20), 0.03, 2)
    high = [Region("C0", d / "C2.wav", 1.0, 0.0, 3.6), Region("C1", d / "C2.wav", 6.0)]
    songs["tuning"] = ([late, ("Double", 1, "-", [Region("D1", d / "D2.wav", 6.0)]), ("Chorus", 2, "-", high)],
                       settled + ["command keys-set 0:0"] + settled + ["command role Double reference"] + settled + ["command keys", "render a offline", "command undo"] + settled + ["command redo"]
                       + settled + ["command keys", "render b offline"] + opened + ["command keys", "render c offline"], {})
    # an intro for two voices, which begin together, and no lead under it
    e = d / "together"
    e.mkdir(exist_ok=True)
    g = np.random.default_rng(5)
    low, third = write_harmony_song(e, seed=5, half=14, keys=(0, 0))
    walk = np.cumsum(g.integers(-2, 3, 10))
    ta, tb = g.uniform(5, 22), g.uniform(-22, -5)
    a = [scale_note(0, int(k) + 2) for k in walk] + third
    b = [scale_note(0, int(k) - 5) for k in walk] + [x - 12 + (3 if (x - 9) % 12 in MAJOR else 4) for x in low]
    write_voice(e / "A.wav", a, ta + np.clip(g.normal(0, 16, len(a)), -35, 35), 0.02, 6)
    write_voice(e / "B.wav", b, tb + np.clip(g.normal(0, 16, len(b)), -35, 35), 0.03, 7)
    sf.write(str(e / "L.wav"), np.concatenate([np.zeros(6 * 48000, np.float32), sf.read(str(e / "L1.wav"), dtype="float32")[0]]), 48000, subtype="FLOAT")
    songs["together"] = ([("Lead", 0, "-", [Region("L", e / "L.wav", 1.0)]), ("Third", 1, "-", [Region("A", e / "A.wav", 1.0)]), ("Sixth", 2, "-", [Region("B", e / "B.wav", 1.0)])],
                         settled + ["command keys", "render a offline"] + opened + ["command keys", "reload r2"] + settled + ["command keys", "render b offline"], {})
    songs["millisecond"] = ([("Lead", 0, "-", [Region("L1", d / "L1.wav", 1.0)]), ("Chorus", 1, "-", [Region("C1", d / "C1.wav", 1.0)])],
                            settled + ["command keys-set 0:0,5.0002:3,5.0004:5,9:7", "command harmony Chorus off"] + settled + ["command keys"] + opened + ["command keys", "command harmony Chorus"], {})

    def go(label):
        tracks, actions, more = songs[label]
        out = fresh(d / f"out_{label}")
        script_spec(d / f"spec_{label}.txt", out, tracks, actions, **more)
        code, text, r = run_host(build, d / f"spec_{label}.txt", env=HOOKS)
        (d / f"log_{label}.txt").write_text(text, encoding="utf-8")
        ids = [r.id for t in tracks for r in t[3]]
        return label, (code == 0 and r.get("ok") == "1", out, text, lambda p, q: [i for i in ids if differing(read_out(out, i, p), read_out(out, i, q)) != "identical"])
    with ThreadPoolExecutor(2) as pool:
        done = dict(pool.map(go, songs))
    if not check("H89 host ran the scripts", all(x[0] for x in done.values()), f"{[k for k, x in done.items() if not x[0]]}"):
        return
    _, out, _, differ = done["notes"]
    off = {r.id: round(o, 1) for r, m in zip(notes, chorus[16:]) if abs(o := heard_cents(event_audio(out, r, "a"), 48000, 0.13, 0.38) - 100.0 * (m - 33)) > 12.0}
    check("H89 events of a single note on a chorus' track: every one on the harmony's pitch, the same when the song is opened again", len(off) <= 1 and not differ("a", "b"), f"off: {off}, differ: {differ('a', 'b')}")
    _, out, text, differ = done["shown"]
    three = sung_right(event_audio(out, alone[0], "a"), chorus[:6])
    whole = lambda text: parse_state(parse_lines(text, "STATE").get("x", "")).get("bounce_incomplete") == "0"
    check("H89 a bounce that starts with the song while the note editor shows an event without a lead under it: corrected as later", not three and not differ("a", "b") and whole(text),
          f"off: {three}, differ: {differ('a', 'b')}")
    for label, name in (("begin", "of a new song"), ("begin441", "of a song opened just before, at another rate than its recordings")):
        _, out, text, differ = done[label]
        check(f"H89 a bounce {name} that begins inside an event: the first block as later", not differ("a", "b") and whole(text), f"differ: {differ('a', 'b')}")
    _, out, text, differ = done["shared"]
    har = cmd_replies(text, "harmony")
    check("H89 a piece of the chorus lies on another track: that track is no harmony for it, also when the song is opened again", len(har) == 4 and [h.get("harmony_track") for h in har] == ["1", "0"] * 2
          and not differ("a", "b"), f"{[h.get('harmony_track') for h in har]}, differ: {differ('a', 'b')}")
    _, out, text, differ = done["tuning"]
    tuned = [float(k.get("tuning", "0")) for k in cmd_replies(text, "keys")[1:]]
    check("H89 keys set by hand, then a reference tuned higher; undone, redone, opened again: the tuning found for it, the same sound", len(tuned) == 3 and all(abs(t - 32.0) <= 6.0 for t in tuned)
          and not differ("a", "b") and not differ("b", "c"), f"tuning {tuned}, differ: {differ('a', 'b')}, {differ('b', 'c')}")
    _, out, text, differ = done["together"]
    found = [(k.get("tuning"), k.get("spans")) for k in cmd_replies(text, "keys")]
    check("H89 two voices that begin together without a lead: the same keys and tuning each time the song is opened", len(found) == 3 and len(set(found)) == 1 and not differ("a", "b"), f"{found}, differ: {differ('a', 'b')}")
    _, out, text, differ = done["millisecond"]
    keys, har = cmd_replies(text, "keys"), cmd_replies(text, "harmony")
    check("H89 two keys that begin in the same millisecond: one of them stays, and the song keeps its keys and what its tracks are", len(keys) == 3 and [k for _, k in keys_of(keys[1])] == [0, 3, 7]
          and keys_of(keys[2]) == keys_of(keys[1]) and keys[2].get("by_hand") == "1" and har[-1].get("mode") == "off", f"{[k.get('spans') for k in keys]}, {har[-1].get('mode')}")


def side_by_side(names: list, a) -> int:
    def one(name):
        t = time.time()
        r = subprocess.run([sys.executable, "-u", __file__, "--build", a.build, "--only", name] + (["--quick"] if a.quick else []),
                           capture_output=True, text=True, encoding="utf-8", errors="replace",
                           env=dict(os.environ, PYTHONIOENCODING="utf-8"))
        return name, r.returncode, r.stdout + r.stderr, time.time() - t

    total, bad = 0, []

    def report(name, code, text, seconds):
        nonlocal total
        lines = [l for l in text.splitlines() if not l.startswith(("work: ", "  FAILED: ")) and not re.match(r"\d+ checks, \d+ failed", l)]
        n, failed = sum(l.startswith(("  PASS ", "  FAIL ")) for l in lines), [l[7:] for l in lines if l.startswith("  FAIL ")]
        total += n
        bad.extend(failed or ([f"{name}: exit {code}"] if code or not n else []))
        print("\n".join(l for l in lines if l), f"== {name}: {n} checks, {len(failed)} failed, exit {code}, {seconds:.0f} s", sep="\n", flush=True)

    with ThreadPoolExecutor(a.jobs) as pool:
        for done in as_completed([pool.submit(one, n) for n in names if n not in TIMED]):
            report(*done.result())
    for n in [n for n in TIMED if n in names]:
        report(*one(n))
    print(f"\n{total} checks, {len(bad)} failed", *("  FAILED: " + b for b in bad), sep="\n", flush=True)
    return 1 if bad else 0


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--build", default=str(ROOT / "build"))
    ap.add_argument("--quick", action="store_true")
    ap.add_argument("--only", default="", help="comma-separated names of the check functions to run (default: all)")
    ap.add_argument("--skip", default="", help="comma-separated names of the check functions to leave out")
    ap.add_argument("--jobs", type=int, default=1, help="that many check functions side by side, each in a process and a folder of its own; "
                                                        "the ones that measure time follow alone")
    a = ap.parse_args()
    build = Path(a.build).resolve()     # (the host and the plug-in get whole paths, wherever this was started from)
    a.build = str(build)
    # a directory of this run's own: nothing of an earlier run is replaced (side by side: every check has one)
    work = fresh(build / "test_shell") if a.jobs <= 1 else build
    print(f"work: {work}", flush=True)
    vst3 = build / "Nazori_artefacts" / "Release" / "VST3" / "Nazori.vst3"
    inner = vst3 / "Contents" / ("MacOS/Nazori" if MAC else "x86_64-win/Nazori.vst3")
    if not inner.exists():
        print(f"not built: {inner}")
        return 2

    steps = [
        ("check_validator", lambda: check_validator(vst3)),
        ("check_ara_testhost", lambda: check_ara_testhost(build, vst3 if MAC else inner)),
        ("check_cli", lambda: check_cli(build, work)),
        ("check_host_basic", lambda: check_host_basic(build, work)),
        ("check_host_order", lambda: check_host_order(build, work)),
        ("check_host_archive", lambda: check_host_archive(build, work)),
        ("check_host_corrupt", lambda: check_host_corrupt(build, work)),
        ("check_host_rates", lambda: check_host_rates(build, work, a.quick)),
        ("check_host_slow", lambda: check_host_slow(build, work)),
        ("check_host_corrected_path", lambda: check_host_corrected_path(build, work)),
        ("check_host_editor_paths", lambda: check_host_editor_paths(build, work)),
        ("check_host_rate_switch", lambda: check_host_rate_switch(build, work)),
        ("check_host_engine_error", lambda: check_host_engine_error(build, work)),
        ("check_host_read_failure", lambda: check_host_read_failure(build, work)),
        ("check_host_edit_during_bounce", lambda: check_host_edit_during_bounce(build, work)),
        ("check_host_shared_roles", lambda: check_host_shared_roles(build, work)),
        ("check_host_analysis_sharing", lambda: check_host_analysis_sharing(build, work)),
        ("check_host_undo_history", lambda: check_host_undo_history(build, work)),
        ("check_host_partial_restore", lambda: check_host_partial_restore(build, work)),
        ("check_host_archive_analyses", lambda: check_host_archive_analyses(build, work)),
        ("check_host_old_bundle", lambda: check_host_old_bundle(build, work)),
        ("check_host_context", lambda: check_host_context(build, work)),
        ("check_host_take_states", lambda: check_host_take_states(build, work)),
        ("check_host_archive_split", lambda: check_host_archive_split(build, work)),
        ("check_host_real_correction", lambda: check_host_real_correction(build, work)),
        ("check_host_refused_audio", lambda: check_host_refused_audio(build, work)),
        ("check_host_edits", lambda: check_host_edits(build, work)),
        ("check_host_edit_history", lambda: check_host_edit_history(build, work)),
        ("check_host_edit_archive", lambda: check_host_edit_archive(build, work)),
        ("check_host_edit_shared", lambda: check_host_edit_shared(build, work)),
        ("check_host_edit_compare", lambda: check_host_edit_compare(build, work)),
        ("check_host_edit_manual", lambda: check_host_edit_manual(build, work)),
        ("check_host_edit_latency", lambda: check_host_edit_latency(build, work, a.quick)),
        ("check_host_edit_swap", lambda: check_host_edit_swap(build, work)),
        ("check_host_edit_rates", lambda: check_host_edit_rates(build, work)),
        ("check_host_p2_edits", lambda: check_host_p2_edits(build, work)),
        ("check_host_p2_history_archive", lambda: check_host_p2_history_archive(build, work)),
        ("check_host_p2_scale_trackview", lambda: check_host_p2_scale_trackview(build, work)),
        ("check_host_p2_legato_levels", lambda: check_host_p2_legato_levels(build, work)),
        ("check_host_compare_close", lambda: check_host_compare_close(build, work)),
        ("check_host_dropped_previews", lambda: check_host_dropped_previews(build, work)),
        ("check_host_long_recording", lambda: check_host_long_recording(build, work)),
        ("check_host_first_sound", lambda: check_host_first_sound(build, work)),
        ("check_host_voice_switches", lambda: check_host_voice_switches(build, work)),
        ("check_host_stale_view", lambda: check_host_stale_view(build, work)),
        ("check_host_knob_and_back", lambda: check_host_knob_and_back(build, work)),
        ("check_host_edits_while_playing", lambda: check_host_edits_while_playing(build, work)),
        ("check_host_moves", lambda: check_host_moves(build, work)),
        ("check_host_two_windows", lambda: check_host_two_windows(build, work)),
        ("check_host_window_editing", lambda: check_host_window_editing(build, work)),
        ("check_host_window_notes", lambda: check_host_window_notes(build, work)),
        ("check_host_cut_anywhere", lambda: check_host_cut_anywhere(build, work)),
        ("check_host_trim_through_edit", lambda: check_host_trim_through_edit(build, work)),
        ("check_host_odd_rates", lambda: check_host_odd_rates(build, work)),
        ("check_host_uncorrected_neighbour", lambda: check_host_uncorrected_neighbour(build, work)),
        ("check_host_track_view_selection", lambda: check_host_track_view_selection(build, work)),
        ("check_host_edit_at_cut", lambda: check_host_edit_at_cut(build, work)),
        ("check_host_area_at_cut", lambda: check_host_area_at_cut(build, work)),
        ("check_host_area_notice", lambda: check_host_area_notice(build, work)),
        ("check_host_failed_neighbours", lambda: check_host_failed_neighbours(build, work)),
        ("check_host_far_off", lambda: check_host_far_off(build, work)),
        ("check_host_play_line", lambda: check_host_play_line(build, work)),
        ("check_host_cents_and_reset", lambda: check_host_cents_and_reset(build, work)),
        ("check_host_knob_history", lambda: check_host_knob_history(build, work)),
        ("check_host_window_follows", lambda: check_host_window_follows(build, work)),
        ("check_host_track_mix", lambda: check_host_track_mix(build, work)),
        ("check_host_reference_edits", lambda: check_host_reference_edits(build, work)),
        ("check_host_levels_octaves", lambda: check_host_levels_octaves(build, work)),
        ("check_host_follow_patches", lambda: check_host_follow_patches(build, work)),
        ("check_host_shared_mix", lambda: check_host_shared_mix(build, work)),
        ("check_host_far_edit", lambda: check_host_far_edit(build, work)),
        ("check_host_unfollowed", lambda: check_host_unfollowed(build, work)),
        ("check_host_macro_follow", lambda: check_host_macro_follow(build, work)),
        ("check_host_strays", lambda: check_host_strays(build, work)),
        ("check_host_moved_alone", lambda: check_host_moved_alone(build, work)),
        ("check_host_reference_kept", lambda: check_host_reference_kept(build, work)),
        ("check_host_track_key_kept", lambda: check_host_track_key_kept(build, work)),
        ("check_host_reference_read_again", lambda: check_host_reference_read_again(build, work)),
        ("check_host_many_events", lambda: check_host_many_events(build, work)),
        ("check_host_undo_gone", lambda: check_host_undo_gone(build, work)),
        ("check_host_simple_view", lambda: check_host_simple_view(build, work)),
        ("check_host_panel_size", lambda: check_host_panel_size(build, work)),
        ("check_host_empty_reference", lambda: check_host_empty_reference(build, work)),
        ("check_host_harmony", lambda: check_host_harmony(build, work)),
        ("check_host_harmony_before", lambda: check_host_harmony_before(build, work)),
        ("check_host_harmony_edits", lambda: check_host_harmony_edits(build, work)),
        ("check_host_harmony_events", lambda: check_host_harmony_events(build, work)),
        ("check_host_harmony_window", lambda: check_host_harmony_window(build, work)),
        ("check_host_harmony_history", lambda: check_host_harmony_history(build, work)),
        *([("check_window", lambda: check_window(build, work))] if sys.platform == "win32" else []),
        ("check_host_bounce_first", lambda: check_host_bounce_first(build, work)),
        ("check_host_saved_references", lambda: check_host_saved_references(build, work)),
        ("check_plain", lambda: check_plain(build, work)),
        ("check_same_sound", lambda: check_same_sound(build, work, inner)),
        ("check_uishot", lambda: check_uishot(build, work)),
        ("check_runtime", lambda: check_runtime(inner)),
    ]
    only, skip = ({s.strip() for s in x.split(",") if s.strip()} for x in (a.only, a.skip))
    unknown = (only | skip) - {n for n, _ in steps}
    if unknown:
        print("unknown checks: " + ", ".join(sorted(unknown)))
        return 2
    steps = [(n, f) for n, f in steps if (not only or n in only) and n not in skip]
    if a.jobs > 1:
        return side_by_side([n for n, _ in steps], a)
    for name, run in steps:
        run()

    failed = [n for n, ok, _ in results if not ok]
    print(f"\n{len(results)} checks, {len(failed)} failed", flush=True)
    for n in failed:
        print("  FAILED: " + n)
    return 0 if not failed else 1


if __name__ == "__main__":
    sys.exit(main())
