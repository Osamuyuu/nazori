# Nazori — reference-matching pitch and timing correction (VST3 / AU, ARA 2)

![Nazori](docs/screenshot.png)
![Nazori, Dark theme](docs/screenshot_dark.png)

**Nazori** (なぞり, *tracing*) makes one take follow another: pick a reference track, and every other track that
carries Nazori is corrected towards its pitch, timing and level, with adjustable strength, for all tracks together and for
each track on its own. On top of the automatic correction every note can be edited by hand, the reference's own notes too:
the other tracks then follow the changed reference by themselves. It is an ARA 2 plug-in: in Studio One it is an
**Event FX**, so it reads both takes directly and needs no real-time capture pass.

- Windows: VST3 · macOS (10.15 or later, Apple Silicon and Intel): VST3 and Audio Unit
- mono and stereo, any usual sample rate, no latency
- built with [JUCE](https://juce.com) 9.0.6 and the ARA SDK 2.3.0
- the window is in Korean; Sakura and Dark themes, 75 to 200 % size

## Using it in Studio One

1. Select the reference event(s) and the event(s) to correct, on their tracks.
2. Right-click one of the selected events → Event FX → Nazori, or drag Nazori from the browser onto them (without Alt).
   ARA only sees events that carry the plug-in, so the reference needs it too.
3. In the Nazori window, the track list shows every track with Nazori on it. One track is the **기준** (reference);
   all others are **보정 대상** (targets). Until you choose, the top-most track is the reference, marked "(자동)". One
   click on [기준] or [보정 대상] changes it; the choice is stored with the song.
4. The reference plays its recording, with the notes that were changed by hand; targets play their correction once it is
   computed (meanwhile the recording; after a change the previous correction until the new one is ready). A bounce or Event
   FX rendering never contains uncorrected audio: what is still missing is computed first.
5. The bars [음정] [박자] [레벨] on a target's row say how much of the correction this track gets (each multiplies the knob).
   A double click on a bar goes back to 100 %. In a narrow window one bar [믹스] stands for all three.

A take is corrected however well it matches; the 일치도 on its row is only a hint. A take, or a stretch of it, that was sung an
octave below or above the reference is recognised and corrected in its own octave. Where the reference has no sound, the
target stays as it was recorded. The window says so when an event lies further from the reference than the correction may
move it (how far, and which way to move it), and when a note was left as it was sung because the reference has little sound
there.

Loaded as an ordinary insert (Alt-drag), Nazori passes the audio through untouched and shows how to add it as an
Event FX instead:

![Notice when not bound to ARA](docs/screenshot_notice.png)

## Controls

| UI | ID | Range | Default | |
|---|---|---|---|---|
| 박자 강도 | timingAmount | 0–100 % | 100 % | how far the timing moves towards the reference |
| 음정 강도 | pitchAmount | 0–100 % | 100 % | how far the pitch moves towards the reference |
| 연동 | link | on/off | on | moving one amount moves the other by the same delta |
| 레벨 맞춤 | levelAmount | 0–100 % | 100 % | how far the level follows the reference's, phrase by phrase; breaths and pauses go with the phrases beside them, a boost never lifts a peak above −1 dBFS |
| 디테일 | detail | 0–100 % | 0 % | 0 = keep your own vibrato; 100 = take the reference's fine movement too |
| 조옮김 | transpose | −12…+12 st | 0 | moves the corrected take by that much; where the two takes are just that interval apart it names the reference's key instead |
| 미세 조율 | fineTune | −100…+100 cents | 0 | moves the corrected take by that much |
| 옥타브 | octave | 자동 / 그대로 | 자동 | nearest octave, or none |
| 매칭 | matchMode | 전부 / 유니즌만 | 전부 | differences above 700 / 100 cents count as intentional |
| 최대 이동 | maxShift | 20–500 ms | 250 ms | limit of the time shift; also the head/tail the plug-in reports |
| 박자 허용 오차 | timingTol | 0–100 ms | 15 ms | dead zone with a soft knee: below T/2 untouched, above 1.5 T fully corrected |
| 음정 허용 오차 | pitchTol | 0–50 cents | 10 cents | the same law on the slow pitch difference |
| 늘이기 범위 | flexibility | 좁게 / 보통 / 넓게 | 보통 | voiced slope limits 0.8–1.25 / 0.67–1.5 / 0.5–2.0 |
| 자음·숨 보호 | protect | on/off | on | consonants and breaths are moved, not stretched or shifted |

Settings are ARA state, stored with the song, not host parameters (Event FX are not automatable). A knob's change is a step
of Nazori's own undo history, like an edit.

## The note editor

![A note's inspector](docs/note_editor/ui_note_inspector.png)

The notes of the selected track, a target's on the reference's notes. By hand, at any strength of the automatic correction: pitch (semitones or
cents, typed or dragged), timing and length, drift, vibrato, the strengths of the automatic correction per note, protected areas,
splitting and merging, volume and mute, formant, transition speed, attack, 디테일 and time handles; many notes at once (음정 맞춤), scales,
a view of the whole track. The host's play position runs through the view; a click on the time ruler moves it, a double click plays from
there. Delete takes the chosen notes' edits back, Ctrl+Delete the event's, Ctrl+Shift+Delete the track's.
The reference's notes are edited the same way; every target follows in pitch, timing and level (a reference note that is muted
is not followed).
원본 / 자동 / 최종 compares the recording, the automatic correction and the result. The keys are in the hints and in the guide
(`packaging/*/사용법.txt`, Korean).

An event that the host stretches (Studio One: a Speedup other than 1.00) plays at its recorded speed with Nazori on it: the plug-in does not
offer ARA's time-stretch transformation, and Studio One neither stretches the result nor tells the plug-in. Bounce such an event first.

The window is resizable down to 900 × 330: below 440 px of height the controls show one row at a time, for Studio One's edit panel:

![Compact layout at 900 x 330](docs/screenshot_compact.png)

## Install

- Windows: `packaging/windows/설치.bat` next to a built `Nazori.vst3` copies it to `C:\Program Files\Common Files\VST3` (asks for
  administrator rights once, then compares the installed file byte for byte); `제거.bat` removes it.
- macOS: one line in Terminal, no administrator password:

  ```
  curl -fsSL https://raw.githubusercontent.com/Osamuyuu/nazori/main/install-mac.sh | bash
  ```

  It downloads `Nazori-mac.zip` from the latest release, copies both plug-ins into `~/Library/Audio/Plug-Ins` and removes the
  quarantine mark (the files are signed ad hoc, not notarized). `bash install.command` in the unpacked zip does the same;
  `uninstall.command` removes them.

## Build

Requirements: CMake 3.22 or later, Visual Studio 2019 or later / Xcode 12.4 or later. JUCE 9.0.6 is taken from
`-DNAZORI_JUCE_DIR=...`, else from `./JUCE`, else fetched. The ARA SDK 2.3.0 is in `third_party/ARA_SDK`.

```
cmake -S . -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release
```

On a Mac: `cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release` (or `-G Xcode`), universal by default. The plug-ins are in
`build/Nazori_artefacts/Release`. The default build has a test entry point that the tests drive the plug-in through (`docs/shell.md`);
`-DNAZORI_TEST_HOOKS=OFF` leaves it out, for a release. `-DNAZORI_BUILD_TOOLS=OFF` skips the tools:

| Tool | |
|---|---|
| `NazoriCli ref.wav tgt.wav out.wav [options]` | the engine alone, end to end (no JUCE); all options at the top of `tools/NazoriCli.cpp` |
| `NazoriAraHost Nazori.vst3 spec.txt` | a console ARA host: tracks, events, edits, bounces, archives, a window, from a script (format at the top of `tools/NazoriAraHost.cpp`) |
| `NazoriUiShot out_prefix [part]` | the real window with a fake model: pictures for both themes and every size, layout and interaction checks |
| `NazoriDump`, `NazoriOomTest`, `NazoriOomEngine` | the engine's building blocks for comparison with the Python reference it was ported from; allocation failures |

`.github/workflows/build.yml` builds, tests and packs the Mac version on GitHub; a version tag also builds and tests on Windows and
makes a release.

## Test

```
python tests/check_shell.py --jobs 6
```

The engine through its command line, the plug-in in a scripted ARA host (what is played, bounced, stored and opened again, edits, undo, sample
rates, failures: what each check does is at the top of the file), the window at every size, the ARA SDK's test host and
Steinberg's validator (`NAZORI_VALIDATOR=...`; build the test host into `build_ara_examples` from `third_party/ARA_SDK/ARA_Examples` with
`-DARA_SETUP_DEBUGGING=OFF -DARA_VST3_SDK_DIR=...`). The checks of plain corrections compare the plug-in with `NazoriCli` bit for bit.
`tests/check_install_bat.py` checks the Windows installer scripts.

The engine is a port of a Python reference that is not part of this repository; on Windows x64 both agree bit for bit in every decision
(notes, paths, pitch marks) and to 1e-7 in the audio (`docs/port*.md`, `docs/engine.md`). What 1.1.0 added (the level match, octaves
stretch by stretch, the reference's own edits, places without reference sound) is in the C++ alone (`docs/engine.md` 17).

How it works inside: `docs/engine.md` (the engine), `docs/edit.md` (the note edits), `docs/shell.md` (the plug-in around them),
`docs/shell_edits.md` (the note editor in the plug-in).

## License

AGPL-3.0 (see [LICENSE](LICENSE)). Nazori uses the JUCE framework under its AGPLv3 option; a closed-source build would
need a commercial JUCE licence instead.

The ARA Audio Random Access SDK in `third_party/ARA_SDK` is © Celemony Software GmbH, Apache License 2.0
(`third_party/ARA_SDK/ARA_API/LICENSE.txt`, `ARA_Library/LICENSE.txt`, `ARA_Examples/LICENSE.txt`). Its NOTICE
(`third_party/ARA_SDK/NOTICE.txt`) reads in part: "This module bundles the ARA API, ARA Library and ARA Examples by
Celemony Software GmbH as ARA Audio Random Access SDK, available under the Apache License 2.0." The plug-in binary
contains ARA Library code (compiled by JUCE); a distribution must carry the Apache licence text and that NOTICE. The
examples' bundled cpp-base64 (zlib), pugixml (MIT) and ICST AudioFile (2-clause BSD) are used only by the test host,
not by the plug-in. VST is a registered trademark of Steinberg Media Technologies GmbH.
