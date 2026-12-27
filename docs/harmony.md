# Harmony voices and the keys of a song

Since 1.3.0 a track can be a harmony of the reference: a third above it, a sixth below, any interval that goes with it. Nazori finds which
interval each note was meant to be and corrects the note to that pitch instead of the reference's. For this it finds the key of the
song first, and where the song changes it.

Everything here is in the C++ alone; the Python reference the engine was ported from has none of it. A track that is no harmony is
corrected as it was in 1.2.0, bit for bit.

| File | |
|---|---|
| `core/harmony/Keys.*` | the key map: `findKeys` |
| `core/harmony/Harmony.*` | double or harmony, the semitone of every note, what the correction follows: `findHarmony` |
| `core/engine/EngineHarmony.cpp` | what both read from the analyses, and the curves and ghosts of the result |
| `core/plan/Planner.*` | `PlanOptions::harmony`: the question asked once the timing is known, `HarmonyFollow`: the answer |
| `core/Archive.*` | what a song stores of it (`TrackMix::harmony`, `SongKeys`, the blob `NZHM`) |
| `Source/DocumentController.*` | the song's keys, found from all its takes; what depends on them |

Pitches are MIDI cents (6000 = C4), likelihoods are in nats.

## 1. The key map

`findKeys` gets the notes of the song's voices (section 5) and gives a list of spans, each with a scale, and the song's tuning.

- **Frames.** The song is cut into frames of 0.1 s. In each one, every pitch class that sounds counts once, however many voices sing it.
  A note counts by its length, one unit per 0.25 s and not more than four, and by how steady it is.
- **How well a note fits a key.** The five nearest semitones, weighted by their distance (standard deviation 35 cents), times the share
  each degree has in a major or minor key. The shares are counted from the 909 songs of POP909, 0.7 times the melodies and 0.3 times
  all voices; a note from outside the scale has 0.005 to 0.011.
- **The way through the song.** The best path through the 24 keys, frame by frame. Another key costs 25 nats, 60 % of that after a rest of
  a second; the relative key (the same seven notes) costs 8 and is no change of the scale.
- **The tuning.** The search runs for 20 tunings from −50 to +45 cents and takes the likeliest, then the middle of what the notes are off.
  A tuning within 10 cents of A = 440 Hz is taken for the singers', not the song's.
- **What a span says.** Its scale, the next best scale (`other`) and how much better it is (`margin`). Below a margin of 6 the window
  puts a question mark behind the key: 1 in 3 of these is another scale, mostly the one a fifth away, and 1 in 9 of the others.
- **Evidence.** `KeyMap::evidence` says how much better these keys explain the notes than notes anywhere would: some 5 nats per second
  of singing, around 0 for speech however long it is.

## 2. Double, harmony or neither

A track has one of three modes: a double (더블), a harmony (화음), or found out (자동, the default of a new track). In the last one every
note of the take gets one of three states, again by the best path through them, where a change costs 9 nats inside a phrase and 4.5
over a rest:

- **double**: the interval to the reference is a unison or an octave, 45 cents of spread, 7 % of the notes anywhere;
- **harmony**: the interval is one that voices of pop songs sing together (thirds most, then fourths, sixths and fifths; seconds, sevenths
  and the tritone are rare), 35 cents of spread around each;
- **neither**: speech, another song, a voice that keeps to no pitch.

A double and a harmony both have to fit the keys of the song. It takes some evidence to believe in a harmony at all: 8 nats against it
where nothing is known of the keys, 3 in a song. Notes that are sung with the reference's syllables speak for a line that belongs to
it, in a song. "Neither" is corrected as a double is, as it was before 1.3.

A wrong note inside a double stays a wrong note of the double: one or two notes a third off do not pay for the change.

Where the reference rests there is nothing to compare. A line there counts as a harmony when the rest of its track sings one
(`Input::prior`, 6 nats for it). Otherwise, an ad-lib or a held note of its own, it stays as it was sung.

## 3. The semitone of a harmony's note

The best path through the notes of the harmony, five candidates for each (the nearest semitone and two on either side). Four things count:

1. how near the semitone is to what was sung (26 cents of spread, the singer's own constant offset taken out in a second pass);
2. how common it is in the key there, 0.004 at least for every note, so that a chromatic one stays possible;
3. how common its interval to the reference's note is, at half weight;
4. how far the number of scale steps to the reference is from the one before, 0.5 per step and 1.5 at most: a voice that sings
   thirds goes on singing thirds, major or minor as the key has them.

`margin` is how much better the choice is than the next one. Below 3 the note editor puts a question mark on the note: 1 note in 8, and
2 of 3 of the wrong ones are among them.

A note that is too short (80 ms) or too unsteady to have a pitch of its own, bound to its neighbour, goes with the notes beside it.

## 4. What the correction follows

- **With the reference, syllable by syllable** (the alignment is sure there, and 60 % of the note lies on one note of the reference): the
  reference's own pitch, moved by the interval in whole semitones. Its bends and drifts are followed as by a double, and 디테일 takes its
  fine movement. The interval counts from the reference as it sounds, after the edits of its notes.
- **At the same time, other words**: the centre of the reference's note, moved by the interval.
- **Alone, or while the reference changes its note**: the semitone itself, on the tuning of the song.

Transposition and fine tuning come on top. K, the key between two takes (`docs/engine.md`), and the octave search leave the harmony's
notes out. 음정 강도, 음정 허용 오차, 매칭 and the track's 음정 share work on what is followed like on a double's reference; edits of single
notes are applied last, as ever.

A take the reference does not reach or match at all is still corrected in pitch when it is a harmony (`Plan::pitchOnly`); its timing and
level stay as recorded.

The curves show the followed pitch as the reference's, the note editor shows the wanted notes as ghosts, and `음정 맞춤` and double clicks
go to the scale that holds where the note is.

## 5. The keys of the whole song

The keys are the song's, not a take's. `DocumentController::settleKeys` finds them on the message thread when the first corrections of
all takes are there, from the notes of the reference and then of the tracks on 자동 or 화음: a note of a later take counts only where none
of those before it sings, so a line that is doubled four times counts once. Of takes that begin together the one that sings the most goes first.
Below an evidence of 8 there is no music and no key.

- A track sings a harmony when it does so for 4 s at least and three times as long as it doubles; it stays one until it is a double for
  the most part.
- The map is rounded (tuning to 1 cent, margins to half a nat, borders to a millisecond) and kept as long as a new search gives the same one:
  the same keys, borders within half a second, the tuning within 4 cents. So an edit elsewhere does not recompute the song.
- A take gets the spans that reach into it (`KeyMap::window`), in its own time. Its correction depends on them when a line in it is a
  harmony or could become one with other keys (`Harmony::dependsOnKeys`), and on a track that sings a harmony always, down to an event of a
  single note: a song of doubles is corrected once and never again because of its keys. A take that turns out to depend on them is
  hashed with them from then on (`CorrectSpec::withKeys`).
- Keys set by hand in the window hold until 자동으로 다시 찾기. They are one step of the undo history. The tuning is found all the same.
- **A bounce** may start before the keys are known: right after a song was opened, or after an event was added. Every bounce makes the
  first corrections of all takes, finds the keys from them by the same search, and goes on by those (`settleSong`). It gives the
  same samples whether it starts at once or after everything was settled, one event after the other or all together
  (`tests/check_shell.py`, H87, H89).

Stored with every event: the track's mode, whether it was found to sing a harmony (of an event on several tracks: each of them), and the keys
(the blob `NZHM`, `core/Archive.h`), so a song that is opened again is corrected right the first time. A record without the blob is from before 1.3: its tracks are doubles, and the
song sounds as it did. An older Nazori reads the rest of a record that has it, and corrects everything as doubles.

## 6. Measured

**Songs as notes.** The melodies of POP909 (Wang et al., ISMIR 2020), sung with random errors; the last part moved to another key by 1, 2 or
−3 semitones. 373 songs that no constant was chosen on:

| | notes off by 25 cents | by 40 cents |
|---|---|---|
| one key: time in the right key | 99.8–99.9 % | 98.7–99.5 % |
| a change: time in the right key | 98.3–98.7 % | 96.4–97.4 % |
| a change: found | 96.5–97.8 % | 93.0–97.0 % |

Pieces of songs are harder. A change by −1 to 5 semitones in the middle third, notes off by 15 to 40 cents, 3,900 pieces:

| length | melody alone: time in the right key | change found within 3 s | melody and a harmony | change found within 3 s |
|---|---|---|---|---|
| 160 s | 94 % | 77 % | 97 % | 86 % |
| 80 s | 84 % | 70 % | 92 % | 83 % |
| 40 s | 67 % | 50 % | 81 % | 70 % |

Without a change the key is right 96 to 100 % of the time, and a change is found where there is none in 0.5 % of the pieces. A key a
fifth away differs in one note of seven; most of the errors are that one. What is not found, or found wrong, is set by hand in the
window.

**The semitones, as notes** (114 songs, harmonies a third above and below, a sixth below, mixed, and long held notes): wrong 3.0–4.7 % at a usual
error of singing (the nearest semitone: 8.4–8.6 %), 8.4–10.2 % for a bad singer (17–18 %). A double or an octave taken for a harmony: none.

**Real voices.** Solo recordings of vocadito (Bittner et al., 2021) as the lead; the harmony is the same recording with its notes moved, sung out of
tune on purpose (25 cents, one note in ten 55), and 30 ms late:

| | takes | notes | right | nearest semitone | off afterwards (median) |
|---|---|---|---|---|---|
| a third above, below | 26 | 1,231 | 94.3 % | 89.2 % | 2.6 cents (before 28) |
| a fourth, a sixth below | 26 | 1,122 | 85.4 % | 85.3 % | 3.0 cents (before 29) |

One of the 26 lower takes was not taken for a harmony at all (a singer who keeps to no scale in a piece of 25 s); without it 90.5 %. Setting the track
to 화음 does it.

- A change of the key (20 solos of VocalSet, Wilkins et al., ISMIR 2018, moved by −1 to 4 semitones from the middle on, after 19 to 53 s, with a
  harmony made in the same way): 94–95 % of the harmony's notes right, the right key 81–88 % of the time.
- What 자동 takes for a harmony: 99 % of 80 harmony takes; of 40 doubles, of 50 pairs of spoken takes and of 20 takes of talking over a song
  nothing; 4 % of the time in 32 second takes of the same song (places that were sung differently), 5 % with 12 unrelated songs.

**Time.** 8 to 15 ms for the keys of a song, 14 ms for the harmony of a take of three and a half minutes.

## 7. Tests

`tests/check_shell.py`: H84 (a chorus in a song that changes its key: found, heard on the right pitches, the track's modes, keys by hand,
stored, bit for bit `NazoriCli --harmony auto --keys ...`), H85 (songs from before 1.3), H86 (edits of the chorus and of the lead, as patches and
in full), H87 (bounces that start early, copies, a chorus without a reference under it, cut events), H88 (the window), H89 (the same keys and sound
whatever came before: events of a single note, bounces that begin inside an event, shared pieces, undo). `NazoriUiShot … harmony`: the
buttons, menus, key lines and marks in both themes and at every size.

Data: vocadito CC BY 4.0, VocalSet CC BY 4.0, POP909 MIT, the spoken takes from CMU ARCTIC. None of it is in this repository or in the plug-in;
the shares of the degrees in `Keys.cpp` and of the intervals in `Harmony.cpp` are counts.
