# Nazori — reference-matching pitch and timing correction (VST3 / AU, ARA 2)

기준 트랙을 하나 고르면, 다른 트랙의 박자와 음정과 크기를 거기에 맞춰 주는 플러그인입니다. (English below)

![Nazori, 간단히](docs/screenshot_simple.png)

## 한눈에 보기

| 컨트롤 | 하는 일 | 이럴 때 만집니다 |
|---|---|---|
| **박자 강도** | 기준 트랙의 박자에 얼마나 맞출지 정합니다. 0 %면 부른 그대로, 100 %면 기준에 맞춥니다. | 겹친 목소리가 너무 똑같이 붙어 한 사람처럼 들리면 내립니다. |
| **연동** | 박자 강도와 음정 강도가 함께 움직입니다. | 박자만, 또는 음정만 바꾸고 싶으면 끕니다. |
| **음정 강도** | 기준 트랙의 음정에 얼마나 맞출지 정합니다. | 보정한 티가 나면 내립니다. 음정은 그대로 두고 박자만 맞추려면 0 %로 둡니다. |
| **레벨 맞춤** | 구절마다 소리 크기를 기준 트랙에 맞춥니다. | 부른 사람의 세기를 그대로 두고 싶으면 내립니다. |
| **음 편집** | 음을 하나씩 손으로 고치는 화면을 열고 닫습니다. | 한두 음만 이상하게 들릴 때 씁니다. |
| 트랙 줄의 **기준 / 보정 대상** | 어느 트랙에 맞출지 고릅니다. | 고르지 않으면 맨 위 트랙이 기준입니다. 다른 트랙이 기준이면 그 트랙의 [기준]을 누릅니다. |
| 트랙 줄의 **음정 / 박자 / 레벨** 막대 | 그 트랙에만 덜 맞춥니다. 노브의 값에 이 비율을 곱합니다. | 여러 트랙 가운데 하나만 덜 맞추고 싶을 때 씁니다. |
| **원본 듣기 (A/B)** | 보정하기 전 소리를 들려줍니다. 한 번 더 누르면 보정한 소리로 돌아옵니다. | 보정이 나은지 비교할 때 누릅니다. |
| **간단히 / 전체** | 창에 얼마나 보여 줄지 고릅니다. 소리는 바뀌지 않습니다. | 조옮김, 디테일, 최대 이동 같은 설정이 필요하면 [전체]를 누릅니다. |

[전체]에서 바꾼 설정이 지금 소리에 영향을 주고 있으면, 간단히를 보는 동안 버튼에 "전체 (3)"처럼 개수가 나오고, 마우스를 올리면 무엇을
바꿨는지 보입니다.

## 이렇게 쓰세요

1. Studio One에서 기준이 될 이벤트와 맞출 이벤트를 함께 고르고, 오른쪽 클릭 > 이벤트 FX > Nazori를 넣습니다. 기준 이벤트에도 들어가야 합니다.
2. Nazori 창의 트랙 목록에서 기준 트랙의 [기준]을 누릅니다. 나머지 트랙 줄에 "완료"가 나오면 재생해서 들어 봅니다.
3. [원본 듣기]로 비교하면서 노브 세 개를 조절합니다. 그래도 이상한 음이 있으면 [음 편집]을 눌러 그 음만 고칩니다.

## 받기와 설치

[최신 버전 받기](https://github.com/Osamuyuu/nazori/releases/latest)

- Windows: 받은 압축을 풀고 `설치.bat`을 두 번 누릅니다. 관리자 권한을 한 번 묻습니다. 지울 때는 `제거.bat`입니다.
- macOS: 터미널에 아래 한 줄을 붙여 넣습니다. 암호는 묻지 않습니다.

  ```
  curl -fsSL https://raw.githubusercontent.com/Osamuyuu/nazori/main/install-mac.sh | bash
  ```

자세한 사용법은 압축 파일에 든 `사용법.txt`에 있습니다.

## Full view

![Nazori, the full view](docs/screenshot.png)

The window opens in the Simple view (간단히): the tracks, the curves or the note editor, and one row with the controls that are needed most. The
switch beside the gear shows everything (전체) and goes back. The choice is saved on the computer; it changes neither the sound nor the song. A
setting that only the full view shows, is not at its default and has an effect now, is counted on the switch while the Simple view is shown,
and the hint names it with its value. The rest of this page is about the full view.

| Simple, Dark theme | Full, Dark theme |
|---|---|
| ![Simple view, Dark theme](docs/screenshot_simple_dark.png) | ![Full view, Dark theme](docs/screenshot_dark.png) |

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
   click on [기준] or [보정 대상] changes it; the choice is stored with the song. It belongs to the track: its events can be
   deleted, replaced or added to and it stays the reference. While it is empty the targets play their recordings. Move all of
   its events to an empty track and the reference goes with them.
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

The Simple view has 박자 강도, 연동, 음정 강도 and 레벨 맞춤; the others are in the full view only. A knob is turned by dragging or with the wheel, a
double click brings the default back, a click on its value types one. Shift, Ctrl or Cmd held down turns it at a tenth.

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
In the Simple view [음 편집] opens the note editor; its row has 선택, 음높이, 박자 and 나누기, and [더 보기] holds everything else. The inspector at the
right is in the full view.
원본 / 자동 / 최종 compares the recording, the automatic correction and the result. The keys are in the hints and in the guide
(`packaging/*/사용법.txt`, Korean).

An event that the host stretches (Studio One: a Speedup other than 1.00) plays at its recorded speed with Nazori on it: the plug-in does not
offer ARA's time-stretch transformation, and Studio One neither stretches the result nor tells the plug-in. Bounce such an event first.

The window is resizable down to 900 × 330: below 440 px of height the full view's controls show one row at a time, for Studio One's edit panel
(the Simple view has one row at every size). It is drawn at the UI scale chosen in the gear menu; where the host's panel is too small for that,
at the largest scale at which 900 × 330 fit:

![Compact layout at 900 x 330](docs/screenshot_compact.png)

## Changes in 1.2.0

New:

- Two views, switched beside the gear: Simple (간단히, the default) shows the tracks, the curves or the notes, and one row with 박자
  강도, 연동, 음정 강도, 레벨 맞춤 and [음 편집], large and with a few words on what each does; Full (전체) shows everything, arranged as before.
  The choice is kept per computer. `전체 (3)` in the Simple view: three settings that only Full shows are changed and have an effect
  now; the hint bar names them. While the original, or the automatic correction alone, is what one hears, a red mark says so and
  ends it with a click.
- Larger letters. At 100 % and in em px, what a text program calls "15 px": names and values had 11.3, in the window and in the
  note editor; they have 14 in Full, 18 and 20 in Simple, the hint bar has 15, and nothing is under 13.
- Easier to read, measured on the picture of the window: every text has 4.6 : 1 or more against its background, a switched-off one
  3.3 : 1 (Sakura's grey had 2.7 : 1, white on a lit button 2.9 : 1). Curves, arcs, needles, the ruler's ticks, the limits of a
  drag and the edges of events and of protected areas have 3 : 1 or more in both themes. The notes of a very light or very dark
  track stand out from the background.
- The hint bar explains whatever name, number, scale or status text the mouse is over. In a window narrower than 1380 px it has
  two lines, and no hint is cut off.
- A click on a knob's number types it. Shift, Ctrl or Cmd held down moves knobs and the tracks' bars at a tenth, by drag and by
  wheel, and the note editor's values at a quarter.
- In a window too small for the chosen UI scale everything is drawn smaller, down to what fits, and the gear menu names the scale
  in use. The window does not open larger than the screen.
- With the note editor open the track list can be widened at every window size, to press [기준] there.
- The chosen reference belongs to its track: its events can be deleted, replaced, moved or copied and it stays the reference.
  While that track is empty the targets play their recordings, and the status line says why.
- The track view of a track with more than 256 events is faster.

Fixed (reproduced on 1.1.1 or shown by a test that fails with its code):

- Ctrl+Z or Ctrl+Y with the mouse button down on a note could end the host: the window kept a note that was gone.
- The wheel, H or Z during a note's drag moved the view under it, and the release applied another value than the one shown, 300
  cents more for one notch of the wheel.
- Track view: when the analysis of another event was done during a drag, the edit went to another note or was lost.
- An event with edits and no reference under it (or of the reference track itself) played the wrong part of the recording, or
  silence, after it was moved in a song of another sample rate than the recording's; at equal rates it did so in an export at
  another rate.
- The note editor opened just after a deleted reference event was brought back: the target was corrected against silence, and
  stayed so.
- Undo did nothing once for each edit of a deleted event. Undoing a note edit, or moving or pasting an event, could change the
  track's scale.
- Two edited events of the reference over each other: the earlier one's level stayed where the later one had none of its own.
- Where the pitch tracker was an octave off, the pitch lines were drawn an octave away from the notes. (The sound was right.)
- Typed values: `-1,5` was read as -15, and a dash instead of a minus lost the sign.
- With 연동 on, turning one amount to 0 and back changed the distance between the two.
- The track list did not scroll to the selected track.
- The ruler said 0:12.2 at 12.25 s, and 1:60.0 for two minutes.
- A touchpad, or a wheel without notches, moved knobs too far. A sideways wheel moved the note view in pitch; it moves the time
  now.
- A right or middle click turned knobs, moved bars and pressed buttons like a left one.
- Shift+click after a split began at the wrong note. The hint bar kept the text of the last drag over other notes.
- The marks above the highest note were cut off in a low window, the timing strips had stripes where the view was zoomed in or the
  event short, and from 100 events on the event's number was cut to `120/…`.
- `설치.bat` / `제거.bat`: an apostrophe in the folder's path no longer ends in "permission was not granted" without a prompt. From
  folders in which Windows cannot start a batch file as administrator (`&` or `^` in the path, `( , ; =` in a path without a
  blank, `@` in one with a blank) the scripts say so before the prompt, and what to do, instead of "in use". A path that is too
  long to copy from is refused before the installed version is touched.

What sounds different:

- 레벨 맞춤: a quiet take that follows a louder reference could go over -1 dBFS (sample peaks of the corrected sound); it does not any
  more. Such places are softer by as much as they were over, usually less than 1 dB in the takes measured, up to about 3 dB in
  takes transposed down.
- The moved, the overlapping and the brought back events named above sound as they should.
- Everything else is 1.1.1 bit for bit: 456 renders of 15 scripted songs (five pairs of sample rates, knobs, the tracks' shares, a
  key, note edits, undo, stored and opened again), the songs stored by 1.1.1 opened by both, and 276 renders of 23 sung pairs at
  their recorded levels.

Sessions saved with earlier versions open as they are: compared on songs stored by 1.1.1, and the reader of the stored data is
unchanged.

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
| `NazoriUiShot out_prefix [part]` | the real window with a fake model: pictures for both themes and every size, checks of the layout, of every control, and of the height and contrast of every text |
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
