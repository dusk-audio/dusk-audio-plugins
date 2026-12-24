# Multi-Comp 2, next release

Entries for the next release go here, above the released ones. The version number is set when that release is made.
The figures come from the music survey: 30 clips at every surveyed setting, one reading per clip and setting, the
critical band whose level differs most from the reference. "Over 1 dB" counts the readings whose worst band is more
than 1 dB off.

### Closer to the reference units

- **OPTO** is one feedback loop now, as in the hardware: the detector reads the audio behind the gain it sets. It
  replaces the tables the older cell was corrected with. Readings over 1 dB fall from 250 to 24 of 1,710; the typical
  reading goes from 0.36 to 0.09 dB. Low PEAK REDUCTION settings now start to work where the reference does, and the
  tone of heavy settings, the recovery after loud passages and low notes with treble on top all follow it more closely.
- **FET BLACK** and **FET BLUE** run one measured circuit. ALL and two RATIO buttons pressed together have timing of
  their own, as on the units: the reduction goes on growing behind a hit at slow releases and lets go at an almost
  constant rate. Both amplifiers' distortion is measured again.
- **BUS** runs the circuit of its reference's side chain. Loud kicks at the fast settings no longer come out up to 5 dB
  too bright between 1 and 3 kHz.
- **VCA** averages in the log domain at the host rate, as its reference does. OVERSAMPLING now only affects DRIVE in this
  mode and is greyed out while DRIVE is off.

Sessions made with 1.0.0 open with their settings, but OPTO, FET BLACK, FET BLUE, VCA and BUS can reduce by a different
amount, most of all FET BLACK at ALL, FET BLUE with two buttons, and OPTO below PEAK REDUCTION 30. Check the reduction on
the meter and trim the first knob if it matters. STUDIO VCA, DIGITAL and MULTIBAND keep their sound, except where a fix
below says otherwise.

### Factory presets

- Vocal Presence, Modern Pop Control, Room Nuke, Rock Bass Anchor, Vintage Pinned Bass, Funk Rhythm Guitar, EDM Pump,
  Classic Drum Glue and Console-Style Glue load at the level of the track and at the depth the manual describes. Several
  came out 20 to 40 dB too quiet, or held 11 to 23 dB of reduction where 1 to 4 was meant.

### Fixed

- Mode switches start the entered mode at its own Mix and without the old mode's Auto Makeup. Auto Makeup no longer
  stays 2 to 11 dB down for several seconds after playback starts.
- Changing to or from MID-SIDE, MULTIBAND's band buttons and DRIVE's curve no longer click.
- Output, input and make-up gains and DRIVE's AMOUNT ramp over 20 ms, so typed values and automation no longer click.
- TRUE PEAK reads tones at their real peak (it read 2.1 to 2.3 dB high), no longer opens the wrong MULTIBAND bands on an
  external key, and is greyed out where a mode does not use it.
- The sidechain EQ's shelves act in FET BLACK, FET BLUE and STUDIO VCA on the track's own signal too.
- An external key reaches OPTO and both FETs together with the audio. At 2X and 4X it acted up to 33 samples early.
- FET BLACK's TRANSIENT eases the reduction only. It no longer deepens the reduction after a hit or ripples on low notes.
- DIGITAL reads its key alike in every layout at 2X and 4X, and DIGITAL and MULTIBAND no longer clip above full scale.
- DRIVE HARD no longer gets quieter past full scale.
- Knobs: text such as "-18 dB", "8:1" or a decimal comma can be typed, and a right click during a drag no longer leaves
  automation recording open. The preset list refreshes when it opens.
- LV2 hosts with small event buffers no longer print a line every block. FET INPUT and OUTPUT carry no "dB" in host lists:
  they place the knobs.

### Known differences

- **OPTO:** 24 of 1,710 readings stay over 1 dB, the worst 3.4 dB, 16 of them on two kick drum clips and there in treble
  that is about 88 dB below full scale. One loud cycle on its own (1 ms at -4 dBFS or more) is reduced 0.5 to 0.8 dB too much.
- **FET BLUE:** 69 of 6,600 readings stay over 1 dB (3,873 in 1.0.0), the worst 7.9 dB: all with two RATIO
  buttons, most with ATTACK at its slow stop, in quiet treble behind bass and kick.
- **FET BLACK:** 21 of 3,300 readings stay over 1 dB (1,536 in 1.0.0), the worst 4.2 dB, all but one at ALL.
  The fifth harmonic of a 100 Hz tone is up to 0.46 dB off, 91 dB below the tone.
