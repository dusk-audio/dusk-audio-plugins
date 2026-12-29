---
slug: chord-analyzer-2
title: Chord Analyzer 2
version: 0.1.0
last_updated: 2026-12-28
tagline: MIDI chord detection, harmonic suggestions and chord recording
---

# Chord Analyzer 2

## Overview

Chord Analyzer 2 names the chord you play. It reads the MIDI notes that reach it. It shows the chord name, with its Roman numeral and harmonic function in your key. It also shows the notes on a keyboard and a staff, and up to six chords that often come next. It keeps a strip of the chords you played, records a progression, and saves a chord or a progression as a MIDI file.

It comes as two plugins with the same window and the same analysis. This manual covers both.

- **Chord Analyzer MIDI 2** is a MIDI effect. It has no audio ports. Load it in front of an instrument in hosts that load MIDI effects.
- **Chord Analyzer 2** is an instrument with a silent output. Use it in hosts that load only instruments and audio effects.

Neither adds latency. Both keep analysing while their window is closed.

It reads notes, not audio, so it cannot name the chords of a recording. It does not play or generate notes.

The Chord Analyzer 2 release also offers **Chord Analyzer Headless**, a separate download for Linux LV2 hosts that show no plugin windows. It is described at the end of the Parameter Reference.

## Quick Start

1. Choose the plugin that fits your MIDI routing. Keep the 1.x desktop plugins installed for older projects.

| Your host | Load | Where |
|---|---|---|
| Loads MIDI effects | Chord Analyzer MIDI 2 | A MIDI effect slot in front of your instrument |
| Loads only instruments and audio effects | Chord Analyzer 2 | An instrument track that receives the same MIDI as your instrument |

2. Install the format your host uses and rescan plugins if necessary. Both plugins come as VST3 and CLAP on Linux, macOS and Windows, LV2 on Linux and macOS, and AU on macOS. In AU, Chord Analyzer MIDI 2 is a MIDI processor and Chord Analyzer 2 is an instrument.
3. Set **KEY** to the key of your song: the root (default C) and Major or Minor (default Major).
4. Play three or more notes.

Hold C, E and G with KEY at C Major. The display reads C, with I and Tonic below it. Add B flat and it reads C7 and I7. The keyboard and the staff light the notes you hold, and **TRY NEXT** offers chords that often follow.

## Workflows

### Naming the chords of a song you are learning

Source: a MIDI keyboard, playing along with a song in A minor.

Target: a name for every chord, and a list of the chords you played.

Settings: KEY A, Minor. SUGGESTIONS Basic Only. Show inversions on. Respect sustain on.

Play each chord and hold it for a moment. The display names it, and each new chord joins **RECENT CHORDS**. Click a chip there to look at a chord again: the display, keyboard, staff and TRY NEXT show that chord, and the display reads HISTORY PREVIEW. Click **Return to live** to go back to what you play.

Why: Basic Only keeps TRY NEXT to the moves that stay in the key, which is what a plain song mostly does.

### Recording a progression as a MIDI clip

Source: a MIDI keyboard, with your host's tempo at 96 BPM.

Target: a MIDI clip of the progression at the song's tempo.

Settings: any. Press **Record**. It turns red and reads Stop recording. Play the chords. Press **Stop recording**, then **Save progression MIDI...** and choose a file, or drag **Drag MIDI** onto a MIDI track in your host.

The clip uses the tempo your host reported when you pressed Record. Its time starts at the first change you play after pressing Record, and every chord sits where you played it. The summary at the right of the row counts the recorded chords and shows the host tempo.

Why: Stop closes the chord you still hold, so the last chord keeps its full length.

### Keeping one voicing you like

Source: a five-note voicing you found while improvising.

Target: that exact voicing as a MIDI clip.

Settings: any. While you hold the chord, click **Save chord MIDI...**, or drag the chord display onto a MIDI track. For a voicing you played earlier, drag its chip from RECENT CHORDS, or click the chip and then Save chord MIDI....

The clip is one bar at 120 BPM, with every note at velocity 100.

Why: the clip keeps your octaves and doubled notes, which a chord symbol loses.

### Using a host that does not load MIDI effects

Source: a host that loads only instruments and audio effects, with a synth on an instrument track.

Target: chord names, with the synth track left as it is.

Load Chord Analyzer 2 on a second instrument track and give it the same MIDI input as the synth track. In FL Studio, put both plugins in Patcher. Route MIDI to both plugins in parallel and connect only the synth's audio output to the Patcher output. Chord Analyzer 2 outputs silence.

Why: hosts that cannot put a MIDI effect in front of an instrument can still send one MIDI source to two instruments.

### Showing the chord with the window closed

Source: a host that can show a plugin parameter as text, for example on a large screen or a control surface.

Target: the chord name on view while the plugin window stays closed.

Settings: show the **Detected Chord** parameter. It carries the name exactly as the display writes it, with the slash bass when Show inversions is on.

Why: analysis keeps running with the window closed, and the five detection outputs follow every chord. LV2 hosts show Detected Chord as a number, so use VST3, CLAP or AU for this.

## Parameter Reference

### The five controls

These are host parameters. Your host can automate them, and projects and host presets save them. None has a unit.

**Key Root** (the first KEY menu): C, C#/Db, D, D#/Eb, E, F, F#/Gb, G, G#/Ab, A, A#/Bb or B. Default C.

**Key Mode** (the second KEY menu): Major or Minor. Default Major.

Together they set the key for chord and note spellings, Roman numerals, harmonic functions and suggestions. Play C, E and G. The numeral is I in C Major, IV in G Major and V in F Major. In F Major, play D, Bb and F with D lowest. The chord reads Bb/D with Show inversions on. Changing the key also updates the names in RECENT CHORDS and any history preview. The original MIDI notes stay the same.

**Suggestion Level** (SUGGESTIONS): Basic Only, Basic + Intermediate or All (+ Advanced). Default All (+ Advanced).

Basic Only offers common next chords. Basic + Intermediate adds secondary dominants, borrowed chords and tritone substitutions. All (+ Advanced) adds options such as chromatic mediants and augmented sixth chords. When the suggestions outnumber the six TRY NEXT tiles, each level that has suggestions gets at least one tile. Try playing C major in the key of C Major with All (+ Advanced) selected. The last tile offers Ab (bVI).

**Show Inversions** (Show inversions): Off or On. Default On.

With E below G and C, the chord reads C/E when Show inversions is on and C when it is off. This applies to the main display, the RECENT CHORDS chips and the Detected Chord output. Detected Inversion reports the inversion either way.

**Respect Sustain** (Respect sustain): Off or On. Default On.

On, the sustain pedal (controller 64 at 64 or above) holds the keys you release until the pedal comes up, so a chord stays named while your hands move. The pedal holds only notes on its own MIDI channel. Off, a chord ends as soon as you release the keys, and turning the box off releases notes held only by the pedal. Common mistake: playing with the pedal down and wondering why the chord stays.

### Detection outputs

Five read-only host parameters report what the plugin detects. Hosts cannot set them, and nothing saves them.

| Output | Values |
|---|---|
| Detected Chord | The name in the chord display, such as C/E or C7(no5); C4 for one note; C+E (M3) for two |
| Detected Root | -, C, C#/Db, D, D#/Eb, E, F, F#/Gb, G, G#/Ab, A, A#/Bb, B |
| Detected Quality | -, maj, m, dim, aug, 7, maj7, m7, mMaj7, dim7, m7b5, aug7, augMaj7, sus2, sus4, 7sus4, add9, add11, 6, m6, maj9, m9, 9, maj11, m11, 11, maj13, m13, 13, 5, 7b5, 7#5, 7b9, 7#9 |
| Detected Bass | The same choices as Detected Root |
| Detected Inversion | -, Root, 1st, 2nd, 3rd, 4th, 5th, 6th, Slash |

All five read a dash (-) when nothing plays. Root, Quality, Bass and Inversion need a recognized chord. Detected Chord also names single notes and intervals. Detected Inversion counts the chord tone in the bass, with 1st for the third, 2nd for the fifth, 3rd for the seventh, and 4th, 5th and 6th for a ninth, eleventh and thirteenth. A bass note the chord does not contain reads Slash. VST3, CLAP and AU hosts show Detected Chord as its name. Desktop LV2 hosts show a number from 0 to 1181080.

### The window

**Top row.** A dark band carries the nameplate on the left: CHORD ANALYZER, the badge CA-2 (CA-2 MIDI in Chord Analyzer MIDI 2) and the version. DUSK AUDIO sits on the right. There are no preset controls. Click the nameplate to open the supporters panel, which thanks the people who support Dusk Audio. The window behind it dims and ignores clicks while the panel is open. Click anywhere outside the list of names to close it.

**Selector row.** KEY holds the Key Root and Key Mode menus, SUGGESTIONS the Suggestion Level menu, and two boxes set Show inversions and Respect sustain. Hover over any control for a short help text in a tooltip.

**Chord display.** The chord name is the large text. It reads Play some notes when nothing plays. Below it are the Roman numeral and the harmonic function: Tonic, Subdominant, Dominant, Secondary Dominant, Borrowed or Chromatic. Below those are the notes you hold, with octave numbers (C4 is middle C), or MIDI input / all channels when you hold none. One note or a two-note interval shows its name with a dash for the numeral. Three or more notes that fit no chord shape show a root with a question mark, such as C?, and no function. On the right, LIVE ANALYSIS changes to HISTORY PREVIEW while you look at an earlier chord. Below it are **Save chord MIDI...** and, while you preview, **Return to live**.

**HELD NOTES and STAFF.** The keyboard always shows C3 to B5. It grows by whole octaves to include any note outside that range, and the octave name sits under each C. Notes from middle C (C4) up sit on the treble staff and lower notes on the bass staff. The staff follows the note spellings in the chord display, including sharps and flats. While you preview, the keyboard heading reads PREVIEW VOICING.

**RECENT CHORDS.** The strip keeps up to 32 chords, oldest on the left. A scroll bar appears when they no longer fit. Repeating the last chord adds nothing. Changing the bass, for example from C to C/E, adds a chip even if you hide inversions. Click a chip to preview the original voicing with its numeral and suggestions in the current key. Drag it onto a MIDI track to export the voicing. **Clear history** ends the preview and empties the strip. Play another chord to start a new history. The recorded progression stays intact.

**TRY NEXT.** Six tiles, each a Roman numeral and a chord name. Hover over a tile for the reason behind it, or click it to show the reason in the status line. Tiles without a suggestion show a dash. Single notes, intervals and unnamed note groups get no suggestions.

**Recording row.** **Record** starts a recording and becomes **Stop recording**. **Clear** empties the recording; if it is running, it keeps running. **Save progression MIDI...** and **Drag MIDI** work once the recording holds at least one finished chord. The summary at the right reads READY or RECORDING, the number of recorded chords (events) and the host tempo. It shows 120 BPM when your host reports no tempo.

**Status line.** The band at the bottom shows help, the reason for a suggestion you click, and messages such as MIDI clip saved.

**Size.** The window opens at 960 x 720, which is also its smallest size. Drag a corner to enlarge it. It keeps its 4:3 shape, and the text grows with it.

### Saving and dragging MIDI

**Save chord MIDI...** works while the display shows a chord, live or previewed. It and **Save progression MIDI...** open your system's save dialog, with chord.mid or chord_progression.mid as the suggested name. On a Linux system without a desktop save dialog, the plugin opens its own: type a path into Destination (.mid) and press Save. It suggests the Documents folder in your home folder, or the home folder itself. If the file exists, it asks before replacing it: press Replace file, Back or Cancel.

To drag instead, drag the chord display, a chip in RECENT CHORDS or the Drag MIDI button onto a MIDI track. Each drag writes a small temporary MIDI file, which stays in place after the drag so your host can read it. If a drag cannot start, the status line says so; use the Save button instead.

A chord clip is one bar at 120 BPM with all notes at velocity 100. A progression clip uses the recording's tempo and places each finished chord where you played it, also at velocity 100. Both are standard MIDI files with one track.

### Chord Analyzer Headless

Chord Analyzer Headless is an LV2 plugin for Linux hosts that show no plugin windows. It comes as two separate archives on the Chord Analyzer 2 release: chord-analyzer-headless-linux.zip for x86_64 and chord-analyzer-headless-linux-arm64.zip for ARM systems. Copy the folder LV2/Chord Analyzer Headless.lv2 from the archive into your LV2 folder, keep its files together, and rescan plugins in your host.

It is the same plugin as the headless LV2 of the original Chord Analyzer, with the same name, URI and ports, so existing sessions keep their settings. Install only one copy. It has no window and no audio ports. It passes MIDI through unchanged and tracks the sustain pedal on each of the 16 MIDI channels. Recording, history and MIDI export are only in the two plugins above.

It has the five controls, four of the detection outputs (not Detected Chord), and four suggestion slots. Each slot gives the root and the quality of one of the first four suggestions, on the same scale as Detected Root and Detected Quality. A slot without a suggestion reads a dash (-).

| Index | Symbol | Direction | Carries |
|----------|----------------------|------|-------------------|
| 0 | `midi_in` | in | MIDI |
| 1 | `midi_out` | out | The same MIDI |
| 2 | `key_root` | in | Key Root |
| 3 | `key_mode` | in | Key Mode |
| 4 | `suggestion_level` | in | Suggestion Level |
| 5 | `show_inversions` | in | Show Inversions |
| 6 | `detected_root` | out | Detected Root |
| 7 | `detected_quality` | out | Detected Quality |
| 8 | `detected_bass` | out | Detected Bass |
| 9 | `detected_inversion` | out | Detected Inversion |
| 10 | `respect_sustain` | in | Respect Sustain |
| 11, 13, 15, 17 | `suggestion_N_root` | out | Root of suggestion N |
| 12, 14, 16, 18 | `suggestion_N_quality` | out | Quality of suggestion N |

## Tips and Traps

**Pitch classes decide the name.** C4, E4 and C5 still read as a major third. Most chord names need three different notes. Two notes a fifth apart are the exception: they read as a power chord (C5).

**Hold the chord.** The name follows the notes held at each moment. An arpeggio is named as it builds. With Respect sustain on, hold the pedal to keep a broken chord named.

**All 16 MIDI channels count as one.** Notes from different channels form one chord. The sustain pedal holds only notes on its own channel.

**Function labels depend on the key.** In A Minor, C major reads III and Tonic. Add Bb to play C7. The function changes to Secondary Dominant and TRY NEXT offers F major, the chord C7 resolves to in this key.

**Record replaces the last recording.** Pressing Record again starts an empty recording, so save or drag a recording you want to keep first. Press Record before you play the first chord. A chord you already hold is not recorded, and the recording's time starts at your first change, even if that change is letting go. A chord shorter than 50 ms is skipped.

**What a project saves.** Your project and your host's presets save the five controls only. RECENT CHORDS and the recording are not saved: a reopened project starts with an empty strip and no recording. Closing and reopening the plugin window keeps both, and so does a change of key.

**Host restarts.** Your host may restart the plugin, for example after a sample rate change. Held notes then clear, and a running recording stops and keeps the chord you were holding. RECENT CHORDS and the finished recording stay.

**MIDI pass-through.** Both plugins send the MIDI they receive on to their MIDI output at the same point in time. In LV2, every message passes unchanged. In VST3 and CLAP, notes, controllers including the sustain pedal, pitch bend and pressure pass, but system exclusive messages do not. CLAP also passes program changes, and a note that arrives as a CLAP note event leaves as a plain MIDI note. VST3 does not pass program changes. Many hosts do not route an instrument's MIDI output anywhere. With Chord Analyzer 2, feed your sound source from the same MIDI input, not through the analyzer.

<!-- Owner review before release: AU is left out of the pass-through paragraph on purpose.
     On the built 1.0.0 candidate, the AU MIDI processor dropped notes sent at a sample
     offset other than 0, and the instrument's AU MIDI output packet list was misaligned
     after its first message (see the release preparation report). Add AU here once the
     framework is fixed and the AU edition is verified. -->

**Audio.** Chord Analyzer 2 has a stereo input and output and also works as mono. It ignores the input and outputs silence. Chord Analyzer MIDI 2 has no audio ports.

**The original Chord Analyzer stays separate.** Chord Analyzer 2 and Chord Analyzer MIDI 2 have their own plugin identities. They do not replace the original Chord Analyzer in existing projects, and both generations can be installed side by side.

## Presets Explained

Chord Analyzer 2 has no factory presets. Your host's own presets store the five controls, and so does every project. Three settings of SUGGESTIONS make useful starting points:

- **Learning a song:** Basic Only. TRY NEXT stays inside the key.
- **Writing a song:** Basic + Intermediate. Secondary dominants and borrowed chords join the list.
- **Looking for colour:** All (+ Advanced), the default. Chromatic and substitute moves join the list, after the basic and intermediate ones.

## Troubleshooting

**The display reads Play some notes while you play.** No MIDI reaches the plugin. Chord Analyzer MIDI 2 must sit in a MIDI effect slot on the track you play. Chord Analyzer 2 needs a track that receives live MIDI from your keyboard; in many hosts that track must be armed or selected.

**The chord stays after you let go.** The sustain pedal holds it while Respect sustain is on. Lift the pedal, or turn Respect sustain off. A key still held on another MIDI channel also keeps notes in the chord.

**You cannot find the plugin.** Chord Analyzer MIDI 2 is listed with MIDI effects or note effects, and Chord Analyzer 2 with instruments. If neither shows, rescan plugins in your host.

**Save progression MIDI... and Drag MIDI stay grey.** The recording has no finished chord yet. Hold each chord for longer than 50 ms, and press Stop recording to finish the chord you still hold.
