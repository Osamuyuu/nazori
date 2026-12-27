# Changes in earlier versions

The newest version's are in the [README](../README.md).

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
